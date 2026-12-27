#!/usr/bin/env python3
"""Run offline pkgcheck and publish diagnostics for the selected snapshot."""
from functools import lru_cache
import fcntl
import hashlib
from importlib.metadata import version
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile
import time
import uuid


# pkgcheck JsonReporter provides the result class, not its check module.
# Match specific names first, e.g. InvalidLicenseHeader is a style finding.
CAUSES = {
    "security": ("vulnerablepackage",),
    "accounts": ("accountidentifier",),
    "git": ("commit", "signoff"),
    "url": ("url", "homepage", "redirect", "https"),
    "manifest": ("manifest", "checksum", "chksum", "distfile", "digest"),
    "maintainers": ("maintainer", "proxy", "cconbugswithoutemail"),
    "style": ("copyright", "whitespace", "indent", "quote", "header", "newline", "tab",
              "emptyline", "linelength", "slash", "prefixinpath", "compressedmanpage", "compressedinfo"),
    "license": ("license",),
    "keywords": ("keyword", "unstableonly", "stablerequest", "droppedstable"),
    "use": ("useflag", "iuse", "requireduse", "useexpand", "usedep", "localuse", "globaluse"),
    "eapi": ("eapi",),
    "eclass": ("eclass", "inherit"),
    "profiles": ("profile", "packagebashrc", "packageuse", "archesoutofsync", "nonexistentcategories"),
    "fetch": ("srcuri", "fetchable", "mirror", "uri", "fetchrestrict", "badprotocol", "tarball", "distdir"),
    "patches": ("patch", "unusedfile", "emptyfile", "largedata", "binaryfile", "duplicatefiles", "sizeviolation"),
    "language": ("python", "ruby", "perl", "golang", "rust", "cargo", "crates", "distutils", "pytest", "pypi"),
    "deps": ("depend", "blocker", "slot", "atom", "unsolvable", "missingrevision", "virtualwithsingleprovider"),
    "metadata": ("metadata", "description", "remoteid", "longdesc", "upstream", "restrict", "properties"),
    "shell": ("bash", "command", "variable", "function", "phase", "shell", "ebuildsyntax", "assignment",
              "sourcingerror", "reservedname", "sandboxcall", "insinto", "dodir", "nonposix", "tarusage"),
    "repo": ("repo", "category", "symlink", "filename", "emptydir", "pkgdir", "packagedir", "packageupdate",
             "packageclobbered", "emptyproject", "bannedcharacter", "invalidutf8", "invalidpn", "mismatchedpn"),
    "versions": ("version", "packagerevision", "liveonlypackage", "visiblevcspkg", "oldpackagename", "missingmove"),
}


def cause(check):
    name = check.lower()
    if name.endswith(("dep", "deps")) and not name.endswith("usedep"):
        return "qa-deps"
    for group, words in CAUSES.items():
        if any(word in name for word in words):
            return "qa-" + group
    return "qa-check"


def public(text):
    text = re.sub(r"(://)[^/\s]+@", r"\1[redacted]@", text)
    text = re.sub(r"(https?://[^\s?#]+)[?#][^\s]*", r"\1[redacted]", text)
    text = re.sub(r"(?i)\b(password|token|secret|api[_-]?key)\s*[:=]\s*\S+", r"\1=[redacted]", text)
    return " ".join(text.split())[:1000]


def findings(repo, node, path=()):
    """JsonReporter nests repository, category, package and version scopes."""
    if not isinstance(node, dict) or len(path) > 3:
        raise ValueError("unexpected pkgcheck result")
    for key, value in node.items():
        if not key.startswith("_"):
            yield from findings(repo, value, (*path, key))
            continue
        atom = "/".join(path[:2]) if len(path) >= 2 else ""
        subject = "/".join(path[:2]) or "Repository"
        if len(path) == 3:
            subject += "-" + path[2]
        for check, message in value.items():
            yield dict(repo=repo, kind="qa", cause=cause(check), source="pkgcheck",
                       severity=key[1:], subject=subject, atom=atom,
                       message=check + ": " + public(message), action="Reported", log="")


def failure(repo, reason="did not finish", cause="qa-scan"):
    return dict(repo=repo, kind="unavailable", cause=cause, source="pkgcheck",
                severity="error", subject="Repository", atom="", action="Partial", log="",
                message=f"pkgcheck {reason}. Some findings may be missing.")


def environment(base, gentoo):
    """Use the synchronized master even if the host has its own Gentoo tree."""
    for name in ("pkgcore", "profiles/default", "vdb"):
        (base / name).mkdir(parents=True)
    (base / "profiles/default/make.defaults").write_text('ARCH="amd64"\n')
    (base / "base.conf").write_text(f"""[conf:gentoo]
class = pkgcore.ebuild.repo_objs.RepoConfig
location = {gentoo}
config_name = gentoo
[gentoo]
class = pkgcore.ebuild.repository.tree
repo_config = conf:gentoo
default = true
[profile]
class = pkgcore.ebuild.profiles.OnDiskProfile
basepath = {base}/profiles
profile = default
[vdb]
class = pkgcore.vdb.ondisk.tree
location = {base}/vdb
[local]
class = pkgcore.ebuild.domain.domain
repos = gentoo
default = true
vdb = vdb
profile = profile
root = {base}
config_dir = {base}

[ebuild-repo-common]
class = pkgcore.ebuild.repository.tree
inherit-only = true
""")
    return dict(PATH=os.environ["PATH"], HOME=str(base), TMPDIR=str(base),
                XDG_CONFIG_HOME=str(base), XDG_CACHE_HOME=str(base / "cache"),
                LANG="C.UTF-8", PYTHONDONTWRITEBYTECODE="1")


def masters(root):
    layout = root / "metadata/layout.conf"
    if layout.parent.is_symlink() or layout.is_symlink() or not layout.is_file():
        return []
    with layout.open(errors="replace") as stream:
        for line in stream:
            key, sep, value = line.partition("#")[0].partition("=")
            if sep and key.strip() == "masters":
                return value.split()
    return []


@lru_cache(maxsize=1)
def selected_names(registry, modified):
    # The registry also embeds news and GLSAs. Decode it once per published snapshot.
    return frozenset(json.loads(registry.read_bytes())["selected"])


def configure(root, env):
    """Expose only this scan's selected master chain to pkgcore."""
    base = Path(env["XDG_CONFIG_HOME"])
    config = (base / "base.conf").read_text()
    pending = masters(root)
    seen = {"gentoo"}
    selected = None
    while pending:
        name = pending.pop()
        if name in seen:
            continue
        if selected is None:
            registry = root.parent.parent / "registry.json"
            selected = selected_names(registry, registry.stat().st_mtime_ns) if registry.is_file() else set()
        if (not re.fullmatch(r"[a-zA-Z0-9_+][a-zA-Z0-9_.+-]*", name)
                or name in {"profile", "vdb", "local", "ebuild-repo-common"}):
            return "cannot register a master with an invalid or reserved name"
        path = root.parent / name
        if name not in selected or path.is_symlink() or not path.is_dir():
            return f"requires missing master {name}. Include it in GPO_REPOS and sync again"
        if path == root:
            return f"found a cyclic master reference to {name}"
        seen.add(name)
        pending.extend(masters(path))
        config += f"""
[conf:{name}]
class = pkgcore.ebuild.repo_objs.RepoConfig
location = {path}
config_name = {name}
[{name}]
class = pkgcore.ebuild.repository.tree
repo_config = conf:{name}
"""
    (base / "pkgcore/pkgcore.conf").write_text(config)
    return None


def scan(root, repo, env, timeout=None, extra=(), spool=None):
    try:
        problem = configure(root, env)
    except OSError as error:
        problem = f"cannot read master configuration ({error.strerror})"
    if problem:
        print(f"{repo}: pkgcheck {problem}", file=sys.stderr)
        yield failure(repo, problem, "masters")
        return
    command = ["pkgcheck", "scan", "--config", "false", "--repo", str(root),
               "-j1", "-t2", "-R", "JsonReporter", *extra]
    checks = []
    if not extra:
        command.extend(["-p", "stable,dev"])
        if os.environ.get("GPO_PKGCHECK_SANDBOX", "y") != "auto":
            command.append("--sandbox=y")
        if os.environ.get("GPO_PKGCHECK_PERL") == "1":
            checks.append("+PerlCheck")
    # Retry only the known pkgcheck collision-check crash. Discard its partial
    # output before retrying so earlier findings are not appended twice.
    deadline = None if timeout is None else time.monotonic() + timeout
    reason = None
    with tempfile.TemporaryFile(dir=spool) as output, tempfile.TemporaryFile(dir=spool) as errors:
        while True:
            options = ["--checks=" + ",".join(checks)] if checks else []
            with subprocess.Popen(command + options, env=env, stdout=output, stderr=errors,
                                  start_new_session=True) as process:
                try:
                    status = process.wait(None if deadline is None else max(0, deadline - time.monotonic()))
                except subprocess.TimeoutExpired:
                    reason = f"timed out after {timeout} seconds"
                    try:
                        os.killpg(process.pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
                    status = process.wait()
                if not reason and status < 0:
                    try:
                        signame = signal.Signals(-status).name
                    except ValueError:
                        signame = f"signal {-status}"
                    reason = f"was terminated by {signame}"
                    if status == -signal.SIGKILL:
                        reason += " before the timeout (check memory pressure)"
                elif not reason and status:
                    reason = f"exited with status {status}"
            errors.seek(0)
            if (status == 2 and not extra and "-ManifestCollisionCheck" not in checks
                    and (deadline is None or time.monotonic() < deadline)):
                trace = errors.read(65536)
                if (b"ParseChksumError" in trace and b"FileNotFoundError" in trace
                        and b"/Manifest" in trace and b"in _conflicts" in trace):
                    reason = None
                    checks.append("-ManifestCollisionCheck")
                    print(f"{repo}: missing Manifest, retrying without ManifestCollisionCheck", file=sys.stderr)
                    yield failure(repo, "skipped ManifestCollisionCheck because a Manifest was missing",
                                  "qa-manifest")
                    for stream in (output, errors):
                        stream.seek(0)
                        stream.truncate()
                    continue
                errors.seek(0)
            for line in errors:
                sys.stderr.write(line.decode(errors="replace"))
            break
        output.seek(0)
        for line in output:
            try:
                yield from findings(repo, json.loads(line))
            except (ValueError, TypeError, AttributeError):
                reason = reason or "produced invalid JSON"
        if reason:
            print(f"{repo}: incomplete pkgcheck scan ({reason})", file=sys.stderr)
            yield failure(repo, reason)


def revision(root, env):
    """Only reuse findings for a complete, clean Git checkout."""
    git = root / ".git"
    if root.is_symlink() or git.is_symlink() or not git.is_dir():
        return None

    def query(*args):
        return subprocess.check_output(
            ["git", "--no-optional-locks", "-C", str(root), *args],
            env=env, stderr=subprocess.DEVNULL, timeout=90, text=True)

    try:
        if query("status", "--porcelain", "--untracked-files=normal"):
            return None
        return query("rev-parse", "--verify", "HEAD").strip()
    except (OSError, subprocess.SubprocessError, UnicodeError):
        return None


def checkout_revisions(root, selected, get_revision):
    # The generated pkgcore domain always uses Gentoo, even for standalone trees.
    pending = [root.name, "gentoo"]
    revisions = {}
    while pending:
        name = pending.pop()
        if name in revisions:
            continue
        if name not in selected or not re.fullmatch(r"[a-zA-Z0-9_+][a-zA-Z0-9_.+-]*", name):
            return None
        path = root.parent / name
        commit = get_revision(path)
        if not commit:
            return None
        revisions[name] = commit
        try:
            pending.extend(masters(path))
        except OSError:
            return None
    return revisions


def cached_scan(cache, key, root, env, timeout, output):
    name = root.name
    path = cache / (name + ".jsonl")
    try:
        # Even unchanged checkouts can develop time-dependent findings.
        if 0 <= time.time() - path.stat().st_mtime < 7 * 86400:
            with path.open("rb") as stream:
                if json.loads(stream.readline()) == key:
                    print(f"{name}: reusing offline pkgcheck findings", file=sys.stderr)
                    yield from map(json.loads, stream)
                    return
    except FileNotFoundError:
        pass

    with tempfile.TemporaryDirectory(dir=cache) as work:
        staged = Path(work) / "results"
        complete = True
        with staged.open("w", encoding="utf-8") as stream:
            print(json.dumps(key), file=stream)
            for issue in scan(root, name, env, timeout=timeout, spool=output):
                if issue["action"] == "Partial":
                    complete = False
                print(json.dumps(issue, separators=(",", ":")), file=stream)
                yield issue
        if complete:
            staged.replace(path)


def offline(state, output):
    gentoo_timeout = int(os.environ.get("GPO_PKGCHECK_GENTOO_TIMEOUT", "7200"))
    if gentoo_timeout < 1:
        raise ValueError("GPO_PKGCHECK_GENTOO_TIMEOUT must be positive")
    registry = json.loads((state / "registry.json").read_bytes())
    with tempfile.TemporaryDirectory() as work:
        env = environment(Path(work), state / "repos/gentoo")

        @lru_cache(maxsize=None)
        def get_revision(path):
            return revision(path, env)

        cache = os.environ.get("GPO_PKGCHECK_CACHE")
        selected = set(registry["selected"])
        if cache:
            cache = Path(cache)
            cache.mkdir(parents=True, exist_ok=True)
            env["XDG_CACHE_HOME"] = str(cache / "xdg")
            settings = [hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
                        version("pkgcheck"), version("pkgcore"), os.environ.get("GPO_PKGCHECK_PERL"),
                        os.environ.get("GPO_PKGCHECK_SANDBOX", "y")]
        for pos, name in enumerate(registry["selected"], 1):
            print(f"{name}: offline pkgcheck ({pos}/{len(registry['selected'])})", file=sys.stderr)
            root = state / "repos" / name
            if name in ("", ".", "..") or "/" in name or root.is_symlink() or not root.is_dir():
                yield failure(name)
                continue
            timeout = gentoo_timeout if name == "gentoo" else None
            # The container's /tmp is RAM-backed. Spool large JSON reports on the output volume.
            revisions = checkout_revisions(root, selected, get_revision) if cache else None
            if revisions:
                yield from cached_scan(cache, [settings, revisions], root, env, timeout, output)
            else:
                yield from scan(root, name, env, timeout=timeout, spool=output)


def background(state, output):
    # The published report, not a possibly newer staged scan, owns this token.
    path = output / "issues.json"
    target = output / "issues.json.pkgcheck"
    registry = state / "registry.json"
    with path.open("rb") as source:
        fcntl.flock(source, fcntl.LOCK_EX)
        token = json.load(source).get("qa_pending")
        if not token or not os.path.samestat(os.fstat(source.fileno()), path.stat()):
            return
        if target.exists():
            with target.open("rb") as previous:
                if previous.readline(128) == token.encode() + b"\n":
                    return
        initial = registry.stat()
        os.nice(10)
        with tempfile.TemporaryDirectory(dir=output) as work:
            staged = Path(work) / "results"
            with staged.open("w", encoding="utf-8") as stream:
                stream.write(token + "\n[")
                for index, issue in enumerate(offline(state, output)):
                    if index:
                        stream.write(",")
                    json.dump(issue, stream, separators=(",", ":"))
                stream.write("]")
            if (os.path.samestat(os.fstat(source.fileno()), path.stat())
                    and os.path.samestat(initial, registry.stat())):
                staged.replace(target)
            else:
                print("Discarding pkgcheck results for a superseded snapshot", file=sys.stderr)


def main(state, output, mode="inline"):
    if mode == "background":
        background(state, output)
        return
    path = output / "packages.issues.json"
    report = json.loads(path.read_bytes())
    if mode == "prepare":
        report["qa_pending"] = uuid.uuid4().hex
    else:
        report["issues"].extend(offline(state, output))
    if os.environ.get("GPO_PKGCHECK_NET") == "1":
        from qa_network import published
        report["issues"].extend(published(state, output, Path(os.environ.get("GPO_QA_CACHE", "/qa/network.json"))))
    staged = path.with_suffix(".qa.tmp")
    with staged.open("w", encoding="utf-8") as stream:
        json.dump(report, stream, separators=(",", ":"))
    staged.replace(path)


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), *sys.argv[3:])

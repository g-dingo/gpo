#!/usr/bin/env python3
"""Append offline pkgcheck diagnostics to a staged scan report."""
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile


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


def failure(repo):
    return dict(repo=repo, kind="unavailable", cause="qa-scan", source="pkgcheck",
                severity="error", subject="Repository", atom="", action="Partial", log="",
                message="pkgcheck did not finish. Some findings may be missing.")


def environment(base, gentoo):
    """Use the synchronized master even if the host has its own Gentoo tree."""
    for name in ("pkgcore", "profiles/default", "vdb"):
        (base / name).mkdir(parents=True)
    (base / "profiles/default/make.defaults").write_text('ARCH="amd64"\n')
    (base / "pkgcore/pkgcore.conf").write_text(f"""[conf:gentoo]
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


def scan(root, repo, env, timeout=1800, extra=()):
    command = ["pkgcheck", "scan", "--config", "false", "--repo", str(root),
               "-j1", "-t2", "-R", "JsonReporter", *extra]
    # Bound process lifetime including worker children. Keep raw stderr private.
    with tempfile.TemporaryFile() as output:
        with subprocess.Popen(command, env=env, stdout=output, start_new_session=True) as process:
            try:
                status = process.wait(timeout)
            except subprocess.TimeoutExpired:
                os.killpg(process.pid, signal.SIGKILL)
                status = process.wait()
        output.seek(0)
        for line in output:
            try:
                yield from findings(repo, json.loads(line))
            except (ValueError, TypeError, AttributeError):
                status = 1
        if status:
            print(f"{repo}: incomplete pkgcheck scan ({status})", file=sys.stderr)
            yield failure(repo)


def main(state, output):
    registry = json.loads((state / "registry.json").read_bytes())
    path = output / "packages.issues.json"
    report = json.loads(path.read_bytes())
    with tempfile.TemporaryDirectory() as work:
        env = environment(Path(work), state / "repos/gentoo")
        for name in registry["selected"]:
            root = state / "repos" / name
            if name in ("", ".", "..") or "/" in name or root.is_symlink() or not root.is_dir():
                report["issues"].append(failure(name))
                continue
            report["issues"].extend(scan(root, name, env))
    if os.environ.get("GPO_PKGCHECK_NET") == "1":
        from qa_network import published
        report["issues"].extend(published(state, output, Path(os.environ.get("GPO_QA_CACHE", "/qa/network.json"))))
    staged = path.with_suffix(".qa.tmp")
    with staged.open("w", encoding="utf-8") as stream:
        json.dump(report, stream, separators=(",", ":"))
    staged.replace(path)


if __name__ == "__main__":
    main(*(Path(arg).resolve() for arg in sys.argv[1:]))

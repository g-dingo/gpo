"""Exercise the production clients against isolated loopback servers."""
import contextlib
import functools
import fcntl
import http.server
import json
import os
from pathlib import Path
import pwd
import shutil
import signal
import socket
import socketserver
import ssl
import subprocess
import tempfile
import threading
import time
from xml.sax.saxutils import escape

HOST = "127.0.0.1"
FIXTURES = Path(os.environ.get("GPO_FIXTURES", "fixtures")).resolve()
EBUILD = "app-editors/quill/quill-1.10.ebuild"
ENV = {key: value for key, value in os.environ.items()
       if not key.lower().endswith("_proxy") and not key.startswith("GPO_")}
ENV.update(HGPLAIN="1", GIT_AUTHOR_NAME="Fixture", GIT_COMMITTER_NAME="Fixture",
           GIT_AUTHOR_EMAIL="test@example.org", GIT_COMMITTER_EMAIL="test@example.org",
           GPO_SYNC_TIMEOUT="25", GPO_FEED_TIMEOUT="2", CVS_PASSFILE="/dev/null")


def run(directory, *args, **env):
    subprocess.run(args, cwd=directory, env={**ENV, **env}, check=True, timeout=100)


def port():
    with socket.socket() as sock:
        sock.bind((HOST, 0))
        return sock.getsockname()[1]


def fixture(base, name, original="local-kit"):
    dest = base / name
    shutil.copytree(FIXTURES / original, dest)
    (dest / "profiles/repo_name").write_text(name + "\n")
    return dest


def git_repo(tree, algorithm="sha1"):
    run(tree, "git", "init", "-q", "--object-format=" + algorithm)
    run(tree, "git", "add", "-f", ".")
    run(tree, "git", "commit", "-qm", "Initial", GIT_AUTHOR_DATE="@1600000000 +0000",
        GIT_COMMITTER_DATE="@1600000000 +0000")
    run(tree, "git", "update-server-info")


@contextlib.contextmanager
def daemon(directory, listen, *args):
    with subprocess.Popen(args, cwd=directory, env=ENV, stderr=subprocess.DEVNULL) as process:
        try:
            for _ in range(150):
                if process.poll() is not None:
                    raise RuntimeError(f"{args[0]} server exited early")
                try:
                    with socket.create_connection((HOST, listen), timeout=0.25):
                        break
                except OSError:
                    time.sleep(0.05)
            else:
                raise TimeoutError(args[0])
            yield
        finally:
            process.terminate()


@contextlib.contextmanager
def serving(server):
    with server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server.server_address[1]
        finally:
            server.shutdown()
            thread.join()


class Registry(http.server.SimpleHTTPRequestHandler):
    def do_GET(self):
        if self.path == "/feed":
            self.send_response(302)
            self.send_header("Location", "/feed.atom")
            self.end_headers()
        elif self.path in ("/bad-redirect", "/missing-location"):
            self.send_response(302)
            if self.path == "/bad-redirect":
                self.send_header("Location", "https://[")
            self.end_headers()
        elif self.path == "/too-big":
            self.send_response(200)
            self.send_header("Content-Length", str(4 * 1024 * 1024 + 1))
            self.end_headers()
        elif self.path == "/slow":
            time.sleep(3)
        elif self.path == "/private":
            self.send_response(302)
            self.send_header("Location", "http://127.0.0.1:9/feed")
            self.end_headers()
        elif self.path == "/downgrade":
            self.send_response(302)
            self.send_header("Location", "http://127.0.0.1/registry.xml")
            self.end_headers()
        elif self.path in ["/start", "/again", "/loop"]:
            self.send_response(302 if self.path != "/again" else 307)
            self.send_header("Location", {"/start": "again", "/again": "/registry.xml",
                                          "/loop": "/loop"}[self.path])
            self.end_headers()
        else:
            super().do_GET()

    def log_message(self, *_):
        pass


def git_head(path):
    return subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=path, env=ENV, text=True).strip()


def connection_timeout_test(base):
    # Accept TCP and read the TLS ClientHello, but never send a ServerHello.
    # The per-connection deadline must win before the overall transfer limit.
    class Silent(socketserver.BaseRequestHandler):
        def handle(self):
            self.request.settimeout(6)
            while self.request.recv(4096):
                pass

    with serving(socketserver.ThreadingTCPServer((HOST, 0), Silent)) as listener:
        result = subprocess.run(["gpo-sync", "--xml", f"https://{HOST}:{listener}/registry.xml",
                                 "--list", "--state", base / "tls-timeout", "--connect-timeout", "1",
                                 "--sync-timeout", "10"], capture_output=True, timeout=5, env=ENV)
    assert result.returncode and b"HTTP connection timed out" in result.stderr, result.stderr
    assert b"Exception handled" not in result.stderr, result.stderr


def process_timeout_test(base):
    # Exercise cancellation in both phases: a helper holding inherited pipes
    # after its parent exits, and a process sleeping after closing both pipes.
    tools = base / "commands"
    tools.mkdir()
    git = tools / "git"
    git.write_text("""#!/usr/bin/env python3
import fcntl, os, signal, sys, time
from pathlib import Path
assert os.getpgrp() == os.getpid()
mode = sys.argv[-2].rsplit("/", 1)[-1]
if mode == "status":
    os.write(1, b"x" * 100000)
    os.write(2, b"simulated error")
    sys.exit(124)
if mode in ("pipes", "shutdown"):
    if os.fork():
        if mode == "shutdown":
            time.sleep(20)
        sys.exit(0)
    signal.signal(signal.SIGTERM, signal.SIG_IGN)
else:
    os.close(1)
    os.close(2)
record = Path(os.environ["RECORD"], mode)
lock = record.with_suffix(".lock").open("w")
fcntl.flock(lock, fcntl.LOCK_EX)
record.write_text(str(os.getpid()))
time.sleep(20)
""")
    git.chmod(0o755)
    legacy = tools / "timeout"
    legacy.write_text("#!/bin/sh\nexit 42\n")
    legacy.chmod(0o755)
    manifest = base / "timeout.xml"
    sources = "".join(f'<source type="git">https://example.invalid/{mode}</source>'
                      for mode in ("pipes", "closed", "status"))
    manifest.write_text(f"<repositories><repo><name>gentoo</name>{sources}</repo></repositories>")
    start = time.monotonic()
    proc = subprocess.run(["gpo-sync", "--xml", manifest, "--state", base / "timeout-state",
                           "--sync-timeout", "1", "gentoo"], timeout=8, capture_output=True,
                          env={**ENV, "PATH": f"{tools}:{ENV['PATH']}", "RECORD": str(tools),
                               "GPO_SYNC_LOG_LEVEL": "trace_l2"})
    assert proc.returncode == 1 and proc.stderr.count(b"git clone (timed out)") == 2, proc.stderr
    assert b"stacktrace" not in proc.stderr, proc.stderr
    assert b"sync.git clone" in proc.stderr and b"stdout:" in proc.stderr and b"stderr:" in proc.stderr
    assert b"simulated error" in proc.stderr
    assert b"exit status 124" in proc.stderr and time.monotonic() - start < 7
    # Simulate a Compose stop while a helper is still holding both pipes.
    manifest.write_text('<repositories><repo><name>gentoo</name>'
                        '<source type="git">https://example.invalid/shutdown</source></repo></repositories>')
    with subprocess.Popen(["gpo-sync", "--xml", manifest, "--state", base / "stop-state", "gentoo"],
                          env={**ENV, "PATH": f"{tools}:{ENV['PATH']}", "RECORD": str(tools)}) as job:
        try:
            for _ in range(150):
                if (tools / "shutdown").exists():
                    break
                time.sleep(0.02)
            job.terminate()
            assert job.wait(timeout=4) == 128 + signal.SIGTERM
        finally:
            if job.poll() is None:
                job.kill()

    for mode in ("pipes", "closed", "shutdown"):
        pid = (tools / mode).read_text()
        # An exited child releases the lock even before the system reaps it.
        with (tools / (mode + ".lock")).open() as lock:
            for _ in range(25):
                try:
                    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    break
                except BlockingIOError:
                    time.sleep(0.02)
            else:
                raise AssertionError(f"Child {pid} survived cancellation")


def git_priority_test(base, sources):
    # Put a working Mercurial URL and rsync first and enable all transports.
    # Record the actual client invocations to detect even a discarded checkout.
    tools = base / "alternates"
    tools.mkdir()
    log = tools / "calls"
    for tool in ("hg", "rsync"):
        wrapper = tools / tool
        wrapper.write_text(f'#!/bin/sh\necho "{tool} $*" >> "$CALLS"\nexec "{shutil.which(tool)}" "$@"\n')
        wrapper.chmod(0o755)
    state = base / "preferred"
    manifest = base / "preferred.xml"
    git = sources["gentoo"][1]
    manifest.write_text(f'<repositories><repo><name>gentoo</name>'
                        f'<source type="rsync">{sources["rs-kit"][1]}</source>'
                        f'<source type="mercurial">{sources["hg-kit"][1]}</source>'
                        '<source type="git">git@example.org:gentoo</source>'
                        f'<source type="git">{git}-missing</source>'
                        f'<source type="git">{git}</source></repo></repositories>')
    run(base, "gpo-sync", "--xml", manifest, "--state", state, "--rsync", "gentoo",
        PATH=f"{tools}:{ENV['PATH']}", CALLS=str(log))
    entry = json.loads((state / "registry.json").read_text())["repos"]["gentoo"]
    assert entry["transport"] == "git" and entry["source_url"] == git
    assert [s["check"]["ok"] for s in entry["sources"]] == [True, True, False, False, True]
    assert entry["sources"][2]["check"]["skipped"] and not entry["sources"][3]["check"]["skipped"]
    assert sorted(line.split()[1] for line in log.read_text().splitlines()) == ["--list-only", "identify"]


def mirror_test(base, upstream):
    # The generated tree has different dates. Keep its caches and get dates
    # from a second full checkout of the development tree.
    generated = fixture(base / "gentoo-mirror", "gentoo", "gentoo")
    (generated / "generated-only").touch()
    git_repo(generated)
    run(generated, "git", "commit", "-q", "--amend", "--no-edit",
        GIT_COMMITTER_DATE="@1650000000 +0000")
    mirror = upstream.replace("/gentoo", "/gentoo-mirror/gentoo")
    manifest = base / "mirror.xml"
    manifest.write_text(f'<repositories><repo><name>gentoo</name><source type="git">{mirror}</source>'
                        f'<source type="git">{upstream}</source></repo></repositories>')
    state = base / "mirror-state"
    command = ("gpo-sync", "--xml", manifest, "--state", state, "gentoo")
    run(base, *command)
    dev = state / "history/gentoo.upstream"
    assert (state / "repos/gentoo/generated-only").is_file()
    assert not (dev / "generated-only").exists() and git_head(dev) == git_head(base / "gentoo")
    assert not (dev / ".git/shallow").exists()
    (dev / ".git/reused").touch()
    run(base, *command)
    assert (dev / ".git/reused").exists()
    report = json.loads((state / "registry.json").read_text())
    assert all(s["check"]["ok"] for s in report["repos"]["gentoo"]["sources"])
    history = json.loads((state / "history/gentoo.json").read_text())
    assert history["url"] == upstream and set(history["added"].values()) == {1600000000}
    run(base, "gpo-scan", "--state", state, "--output", "mirror.jsonl")
    assert all(json.loads(row)["added"] == 1600000000 for row in (base / "mirror.jsonl").read_text().splitlines())


def refresh_test(base, state, sources):
    remote = sources["gentoo"][1]
    # Rewrite history and rename the default branch. The existing clone should
    # keep its object database and reflect only the newly advertised HEAD.
    tree = state / "repos/gentoo"
    upstream = base / "gentoo"
    sentinel = tree / ".git/reused"
    sentinel.touch()
    (tree / "untracked").touch()
    (tree / "profiles/repo_name").write_text("dirty\n")
    run(tree, "git", "commit", "-qam", "Local edit")
    run(upstream, "git", "checkout", "-q", "--orphan", "rewritten")
    (upstream / "profiles/repo_name").write_text("gentoo\n")
    (upstream / "upstream-only").touch()
    run(upstream, "git", "add", "-f", ".")
    run(upstream, "git", "commit", "-qm", "Rewrite", GIT_AUTHOR_DATE="@1700000000 +0000",
        GIT_COMMITTER_DATE="@1700000000 +0000")
    probes = "".join(f'<source type="{kind}">{escape(url)}</source>' for kind, url in sources.values())
    manifest = base / "refresh.xml"
    manifest.write_text(f'<repositories><repo><name>gentoo</name><source type="git">{remote}</source>'
                        f'</repo><repo><name>unselected</name>{probes}'
                        f'<source type="git">{remote}-missing</source>'
                        '<source type="git">git@example.org:private</source></repo></repositories>')
    command = ("gpo-sync", "--xml", manifest, "--state", state, "--keep-going", "gentoo")
    run(base, *command)
    assert sentinel.exists() and not (tree / "untracked").exists()
    assert (tree / "upstream-only").exists() and (tree / "profiles/repo_name").read_text() == "gentoo\n"
    assert git_head(tree) == git_head(upstream)
    history = json.loads((state / "history/gentoo.json").read_text())
    assert history["head"] == git_head(tree)
    assert set(history["added"].values()) == {1700000000}
    assert not (state / "history/gentoo.git").exists()
    report = json.loads((state / "registry.json").read_text())
    assert all(s.get("check") is None for s in report["repos"]["unselected"]["sources"])
    assert not (state / "repos/unselected").exists()

    # The same URLs still receive checks when listed as alternate Gentoo sources.
    original = manifest.read_text()
    manifest.write_text(original.replace("</repo><repo><name>unselected</name>", ""))
    run(base, *command)
    manifest.write_text(original)
    report = json.loads((state / "registry.json").read_text())
    checks = [s["check"] for s in report["repos"]["gentoo"]["sources"][1:]]
    assert [c["ok"] for c in checks] == [True] * len(sources) + [False, False], checks
    assert "SSH" in checks[-1]["error"]
    assert not (state / "repos/unselected").exists()

    # Invalid remote revision must leave the last good tree and dates usable.
    run(upstream, "git", "rm", "-qr", "profiles")
    run(upstream, "git", "commit", "-qm", "Remove required files")
    run(base, *command)
    report = json.loads((state / "registry.json").read_text())
    assert "gentoo" in report["failed"] and "gentoo" in report["selected"]
    assert git_head(tree) == history["head"] and (tree / "profiles").is_dir()
    assert not report["repos"]["gentoo"]["sources"][0]["check"]["ok"]

    # A server that changes its object format needs a fresh full clone.
    upstream.rename(base / "old-gentoo")
    git_repo(fixture(base, "gentoo", "gentoo"), "sha256")
    run(base, *command)
    report = json.loads((state / "registry.json").read_text())
    assert not report["failed"], report["sync_errors"]
    assert git_head(tree) == git_head(upstream) and len(git_head(tree)) == 64
    assert not sentinel.exists() and not (tree / ".git/shallow").exists()
    assert json.loads((state / "history/gentoo.json").read_text())["head"] == git_head(tree)


def test(base, services):
    git_repo(fixture(base, "gentoo", "gentoo"))
    git_repo(fixture(base, "plain"))
    run(base / "gentoo", "git", "tag", "initial")
    run(base / "gentoo", "git", "branch", "extra-branch")
    git_port = port()
    services.enter_context(daemon(base, git_port, "git", "daemon", "--export-all",
                                 f"--base-path={base}", f"--listen={HOST}", f"--port={git_port}"))
    hg = fixture(base, "hg-kit")
    run(hg, "hg", "init")
    for date in (1610000000, 1620000000):
        with (hg / EBUILD).open("a") as source:
            source.write(f"\n# edited {date}\n")
        run(hg, "hg", "commit", "-qAm", "Test", "-u", "Test", "-d", f"{date} 0")
    hg_port = port()
    services.enter_context(daemon(hg, hg_port, "hg", "serve", "-a", HOST, "-p", str(hg_port),
                                   "--accesslog", os.devnull, "--errorlog", os.devnull))

    rs = fixture(base, "rs-kit")
    os.utime(rs / EBUILD, (1630000000, 1630000000))
    rs_port = port()
    config = base / "rsync.conf"
    config.write_text("use chroot = no\n"
                      f"[tree]\npath = {rs}\nread only = yes\n")
    services.enter_context(daemon(base, rs_port, "rsync", "--daemon", "--no-detach",
                                   f"--address={HOST}", f"--port={rs_port}", f"--config={config}"))

    # CVS pserver expects an inetd-style stdin/stdout socket pair.
    root = base / "cvsroot"
    cv = fixture(base, "cv-kit")
    run(base, "cvs", "-f", "-d", root, "init")
    (root / "CVSROOT/passwd").write_text(f"anonymous::{pwd.getpwuid(os.getuid()).pw_name}\n")
    os.utime(cv / EBUILD, (1640000000, 1640000000))
    run(cv, "cvs", "-f", "-Q", "-d", root, "import", "-d", "-m", "Seed", "overlay", "VENDOR", "V1")

    class Pserver(socketserver.BaseRequestHandler):
        def handle(self):
            subprocess.run(["cvs", "-f", f"--allow-root={root}", "pserver"], env=ENV,
                           stdin=self.request, stdout=self.request, timeout=30, cwd=base)

    cvs_port = services.enter_context(serving(socketserver.ThreadingTCPServer((HOST, 0), Pserver)))
    http_port = services.enter_context(serving(http.server.ThreadingHTTPServer(
        (HOST, 0), functools.partial(Registry, directory=str(base)))))
    base_url = f"http://{HOST}:{http_port}"
    sources = {
        "gentoo": ("git", f"git://{HOST}:{git_port}/gentoo"),
        "plain": ("git", base_url + "/plain/.git"),
        "hg-kit": ("mercurial", f"http://{HOST}:{hg_port}/"),
        "rs-kit": ("rsync", f"rsync://{HOST}:{rs_port}/tree"),
        "cv-kit": ("cvs", f"anonymous@{HOST}:{cvs_port}{root}/overlay"),
    }
    registry = base / "registry.xml"
    (base / "feed.atom").write_text('<feed xmlns="http://www.w3.org/2005/Atom"><title>Updates</title></feed>')
    (base / "feed.rss").write_text("<rss><channel><title>Updates</title></channel></rss>")
    (base / "not-xml").write_text("<html>Login</html>")
    feeds = "".join(f"<feed>{base_url}/{path}</feed>"
                    for path in ["feed", "feed.rss", "not-xml", "gone", "loop", "too-big", "slow", "private"])
    registry.write_text("<repositories>" + "".join(
        f'<repo><name>{name}</name><source type="{kind}">{escape(url)}</source>'
        + (feeds if name == "gentoo" else "") + "</repo>"
        for name, (kind, url) in sources.items()) + "</repositories>")
    state = base / "state"
    # The test CA is trusted for just one subprocess. Include a hostname SAN,
    # then try the same server under an IP address that is not in the cert.
    cert = base / "server.crt"
    private = base / "server.key"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                    "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost",
                    "-keyout", private, "-out", cert], check=True, stderr=subprocess.PIPE, timeout=15)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert, private)
    tls = http.server.ThreadingHTTPServer((HOST, 0), functools.partial(Registry, directory=str(base)))
    tls.socket = context.wrap_socket(tls.socket, server_side=True)
    tls_port = services.enter_context(serving(tls))
    https = f"https://localhost:{tls_port}"
    trusted = {**ENV, "SSL_CERT_FILE": str(cert)}
    for url, env, success in [(https + "/start", trusted, True),
                              (https + "/start", ENV, False),
                              (f"https://{HOST}:{tls_port}/registry.xml", trusted, False),
                              (https + "/downgrade", trusted, False)]:
        check = subprocess.run(["gpo-sync", "--xml", url, "--state", state, "--list"],
                               capture_output=True, env=env, timeout=15)
        assert (check.returncode == 0) == success, (url, check.stderr)
        assert check.returncode >= 0
        assert b"Exception handled" not in check.stderr, check.stderr
        if url.endswith("/downgrade"):
            assert b"Refused HTTPS downgrade" in check.stderr
    # Custom definitions use the same validated transports as the XML.
    extra = base / "custom.json"
    extra.write_text(json.dumps([
        {"name": "other-hg", "type": "hg", "url": sources["hg-kit"][1]},
        {"name": "other-cvs", "type": "cvs", "url": f":pserver:anonymous@{HOST}:{cvs_port}{root}",
         "module": "overlay"},
        {"name": "other-git", "url": sources["gentoo"][1]}]))
    custom = ["gpo-sync", "--xml", registry, "--state", state, "--list", "--custom-overlays", extra]
    listed = subprocess.check_output(custom, env=ENV, timeout=15)
    for level in ("trace_l3", "trace_l2", "trace_l1", "debug", "info", "notice", "warning", "error", "critical", "none"):
        assert subprocess.check_output(custom, env={**ENV, "GPO_LOG_LEVEL": "invalid",
                                                   "GPO_SYNC_LOG_LEVEL": level}, timeout=15) == listed
    for level in ("backtrace", "invalid"):
        assert subprocess.run(custom, env={**ENV, "GPO_LOG_LEVEL": level},
                              capture_output=True, timeout=15).returncode == 1
    assert all(name in listed for name in (b"other-cvs", b"other-hg", b"other-git"))
    # Validate the same flags that gpo-job passes, including precedence over
    # standalone environment defaults. --list keeps these checks offline.
    for key in ("SYNC", "CONNECT", "STALL", "FEED", "CHECK"):
        flag = "--" + key.lower() + "-timeout"
        var = f"GPO_{key}_TIMEOUT"
        override = {**ENV, var: "invalid"}
        assert subprocess.check_output([*custom, flag, "15"], env=override, timeout=15) == listed
        bad = subprocess.run([*custom, flag, "86401"], env=ENV, capture_output=True, timeout=15)
        assert bad.returncode == 1 and var.encode() in bad.stderr
    bad = subprocess.run([*custom, "--jobs", "17"], env=ENV, capture_output=True, timeout=15)
    assert bad.returncode == 1 and b"GPO_JOBS" in bad.stderr
    for bad in [{"name": "gentoo", "url": "https://example.org/kit"},
                {"name": "bad", "url": "https://example.org/kit", "url_homepage": "example.org/kit"},
                {"name": "bad", "url": "https://user:pass@example.org/kit"},
                {"name": "bad", "url": "file:///tmp/kit"},
                {"name": "bad", "type": "cvs", "url": "user@host:/root", "module": "../../escape"},
                {"name": "bad", "url": "https://example.org/kit", "typo": 0}]:
        extra.write_text(json.dumps([bad]))
        assert subprocess.run(custom, env=ENV, capture_output=True, timeout=15).returncode == 1

    args = ("gpo-sync", "--xml", base_url + "/start", "--state", state, "--rsync", "--jobs", "3", "all")
    logged = subprocess.run(args, cwd=base, env=ENV, capture_output=True, check=True, timeout=100)
    assert b"Syncing gentoo via git " in logged.stderr and b"Synced gentoo via git in " in logged.stderr
    result = json.loads((state / "registry.json").read_text())
    assert result["selected"][0] == "gentoo"
    assert not result["history_errors"], result["history_errors"]
    assert not any(b"feed_worker" in line and b"Exception handled" in line
                   for line in logged.stderr.splitlines()), logged.stderr
    checked = result["repos"]["gentoo"]["feeds"]
    assert [f["ok"] for f in checked] == [True, True] + [False] * 6, checked
    assert "valid RSS or Atom" in checked[2]["error"]
    assert checked[3]["error"] == "HTTP 404"
    assert "redirect" in checked[4]["error"]
    assert checked[5]["error"] == "Feed exceeds 4 MiB", checked[5]
    assert "timed out" in checked[6]["error"], checked[6]
    assert checked[7]["error"] == "Non-public feed address", checked[7]
    for name, (kind, url) in sources.items():
        repo = result["repos"][name]
        assert (repo["transport"], repo["source_url"]) == (kind, url)
        assert repo["sources"][0]["check"]["ok"]
    tree = state / "repos/gentoo"
    run(tree, "git", "show-ref", "--verify", "--quiet", "refs/remotes/origin/extra-branch")
    run(tree, "git", "show-ref", "--verify", "--quiet", "refs/tags/initial")
    assert not (tree / ".git/shallow").exists()
    # A second sync exercises the incremental Git and unchanged hg caches.
    run(base, *args)
    run(base, "gpo-scan", "--state", state, "--output", "1.jsonl", GPO_SCAN_JOBS="1")
    run(base, "gpo-scan", "--state", state, "--output", "4.jsonl", "--jobs", "4",
        GPO_SCAN_JOBS="invalid")
    bad = subprocess.run(["gpo-scan", "--state", state, "--output", base / "bad.jsonl", "--jobs", "0"],
                         capture_output=True, env=ENV, timeout=15)
    assert bad.returncode != 0 and b"GPO_SCAN_JOBS" in bad.stderr
    assert not (base / "bad.jsonl").exists()
    run(base, "gpo-scan", "--state", state, "--generate-auto", "--output", "auto.jsonl")
    for suffix in (".jsonl", ".issues.json"):
        assert (base / ("1" + suffix)).read_bytes() == (base / ("auto" + suffix)).read_bytes()
        assert (base / ("1" + suffix)).read_bytes() == (base / ("4" + suffix)).read_bytes()
    issues = json.loads((base / "4.issues.json").read_text())["issues"]
    assert len([i for i in issues if i["subject"] == "Repository feed"]) == 6
    rows = {r["repo"]: r for r in map(json.loads, (base / "4.jsonl").read_text().splitlines())}
    for name, expected in {"gentoo": 1600000000, "plain": 1600000000, "hg-kit": 1610000000,
                           "rs-kit": 1630000000, "cv-kit": 1640000000}.items():
        row = rows[name]
        assert row["date_source"] == sources[name][0]
        if name in ("rs-kit", "cv-kit"):
            assert row["added"] == int((state / "repos" / name / EBUILD).stat().st_mtime)
        assert row["added"] == expected, (name, row["added"], expected)

    assert rows["hg-kit"]["updated"] == 1620000000
    assert rows["rs-kit"]["updated"] == rows["rs-kit"]["added"]
    git_priority_test(base, sources)
    mirror_test(base, sources["gentoo"][1])
    refresh_test(base, state, sources)
    # Expected registry failures must preserve the published data and avoid exception logs.
    before = (state / "registry.json").read_bytes()
    for path, error in [("/loop", b"Too many HTTP redirects"), ("/gone", b"HTTP 404"),
                        ("/bad-redirect", b"Invalid HTTP redirect location"),
                        ("/missing-location", b"HTTP redirect without Location")]:
        failed = subprocess.run(["gpo-sync", "--xml", base_url + path, "--list", "--state", state],
                                env=ENV, capture_output=True, timeout=10)
        assert failed.returncode == 1 and error in failed.stderr, failed.stderr
        assert b"Exception handled" not in failed.stderr, failed.stderr
        assert (state / "registry.json").read_bytes() == before
    print("Verified git://, HTTP Git, Mercurial, CVS, rsync, TLS, feeds, dates, worker ordering, URL probes and rewritten Git history.")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temp, contextlib.ExitStack() as stack:
        connection_timeout_test(Path(temp))
        process_timeout_test(Path(temp))
        test(Path(temp), stack)

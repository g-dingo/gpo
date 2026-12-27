"""Network QA regression suite. All target URLs point at loopback."""
from http.client import HTTPConnection
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch
import subprocess

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from qa import background, cause, environment, offline, public, scan
from qa_network import DAY, published, update
from qa_proxy import Proxy, destination, public_address


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        self.server.urls.append(self.path)
        self.send_response(self.server.code)
        self.end_headers()


class Tests(unittest.TestCase):
    def test_pkgcheck_causes(self):
        for check, key in {"VulnerablePackage": "security", "ProxyWithoutProxied": "maintainers",
                           "InvalidLicenseHeader": "style", "NonsolvableDeps": "deps",
                           "MissingAccountIdentifier": "accounts", "InvalidCommitTag": "git",
                           "RedundantVersion": "versions", "MaintainerWithoutProxy": "maintainers", "MissingLicense": "license",
                           "InvalidRequiredUse": "use", "DeprecatedEapi": "eapi", "UnusedInherits": "eclass",
                           "InvalidSrcUri": "fetch", "MissingKeywords": "keywords", "DeadUrl": "url",
                           "MissingUnpackerDep": "deps", "UnknownCheck": "check"}.items():
            self.assertEqual(cause(check), "qa-" + key, check)


    def test_policy(self):
        for addr in ("127.0.0.1", "10.0.0.3", "172.20.1.1", "169.254.169.254", "0.0.0.0",
                     "192.168.1.2", "::1", "::ffff:127.0.0.1", "224.1.1.1"):
            self.assertFalse(public_address(addr))
        for url in ("http://example.org:9000/", "http://secret@example.org/", "file:///etc"):
            with self.assertRaises(ValueError):
                destination(url, False)
        with self.assertRaises(ValueError):
            destination("example.org:22", True)
        self.assertNotIn("secret", public("https://user:secret@example.org/foo?key=secret"))

    def test_proxy_blocks_local_destinations(self):
        with ThreadingHTTPServer(("127.0.0.1", 0), Proxy) as proxy:
            threading.Thread(target=proxy.serve_forever, daemon=True).start()
            try:
                for method, target in [("GET", "http://127.0.0.1/"), ("CONNECT", "127.0.0.1:443")]:
                    conn = HTTPConnection("127.0.0.1", proxy.server_port, timeout=3)
                    conn.request(method, target)
                    self.assertEqual(conn.getresponse().status, 403)
                    conn.close()
            finally:
                proxy.shutdown()

    def test_offline_cache(self):
        with tempfile.TemporaryDirectory() as work:
            state = Path(work)
            cache = state / "cache"
            names = ["gentoo", "guru", "child"]
            (state / "registry.json").write_text(json.dumps({"selected": names}))
            for name in names:
                root = state / "repos" / name
                root.mkdir(parents=True)
                (root / "metadata").mkdir()
                master = {"gentoo": "", "guru": "gentoo", "child": "guru"}[name]
                (root / "metadata/layout.conf").write_text(f"masters = {master}\n")
                subprocess.run(["git", "init", "-q", root], check=True)
                subprocess.run(["git", "-C", root, "add", "."], check=True)
                subprocess.run(["git", "-C", root, "-c", "user.name=test", "-c",
                                "user.email=t@example.org", "commit", "-qm", "seed"], check=True)

            with patch.dict(os.environ, GPO_PKGCHECK_CACHE=str(cache)), patch("qa.scan") as run:
                run.return_value = [{"action": "Reported"}]
                first = list(offline(state, state))
                self.assertEqual(len(first), 3)
                for call in run.call_args_list:
                    if call.args[1] == "gentoo":
                        self.assertGreater(call.kwargs["timeout"], 0)
                    else:
                        self.assertIsNone(call.kwargs["timeout"])
                run.reset_mock()
                self.assertEqual(list(offline(state, state)), first)
                run.assert_not_called()
                # Changing an intermediate master also invalidates its child.
                (state / "repos/guru/change").touch()
                list(offline(state, state))
                self.assertEqual([call.args[1] for call in run.call_args_list], ["guru", "child"])
                (state / "repos/guru/change").unlink()
                subprocess.run(["git", "-C", state / "repos/gentoo", "-c", "user.name=test",
                                "-c", "user.email=t@example.org", "commit", "--allow-empty",
                                "-qm", "update"], check=True)
                run.reset_mock()
                run.return_value = [{"action": "Partial"}]
                for _ in range(2):
                    self.assertEqual(list(offline(state, state)), [{"action": "Partial"}] * 3)
                self.assertEqual(run.call_count, 6)

    def test_background_publication(self):
        with tempfile.TemporaryDirectory() as work, patch("qa.os.nice"), patch("qa.offline") as run:
            root = Path(work)
            (root / "registry.json").write_text("{}")
            report = root / "issues.json"
            report.write_text('{"qa_pending":"first"}')
            target = root / "issues.json.pkgcheck"
            target.write_text("old\n[]")
            run.return_value = [{"repo": "gentoo"}]
            background(root, root)
            background(root, root)
            run.assert_called_once()
            self.assertEqual(target.read_text(), 'first\n[{"repo":"gentoo"}]')

            def supersede(*_):
                staged = root / "issues.next"
                staged.write_text('{"qa_pending":"third"}')
                staged.replace(report)
                return []

            report.write_text('{"qa_pending":"second"}')
            run.side_effect = supersede
            background(root, root)
            self.assertEqual(target.read_text(), 'first\n[{"repo":"gentoo"}]')

    def test_missing_manifest(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work) / "repos/gentoo"
            shutil.copytree(ROOT / "fixtures/gentoo", root)
            env = environment(Path(work) / "conf", root)
            ebuild = root / "app-editors/quill/quill-1.9-r2.ebuild"
            with ebuild.open("a") as stream:
                stream.write('\nSRC_URI="https://example.org/quill.tar.gz"\n')
            issues = list(scan(root, "gentoo", env))
            self.assertFalse((ebuild.parent / "Manifest").exists())
            self.assertEqual([i["cause"] for i in issues if i["action"] == "Partial"], ["qa-manifest"])
            self.assertEqual(sum(i["message"].startswith("MissingManifest:") for i in issues), 1)
            self.assertEqual(sum(i["message"].startswith("InvalidCopyright:") and
                                 "quill" in i["subject"] for i in issues), 1)

    def test_selected_masters(self):
        with tempfile.TemporaryDirectory() as work:
            state = Path(work)
            selected = ["gentoo", "guru", "2xsaiko"]
            for name in selected:
                root = state / "repos" / name
                template = "gentoo" if name == "gentoo" else "local-kit"
                shutil.copytree(ROOT / "fixtures" / template, root)
                (root / "profiles/repo_name").write_text(name + "\n")
                for ebuild in root.glob("*/*/*.ebuild"):
                    (ebuild.parent / "Manifest").touch()
            (root / "metadata/layout.conf").write_text("masters = gentoo guru # test\n")
            registry = state / "registry.json"
            registry.write_text(json.dumps({"selected": selected}))
            env = environment(state / "config", state / "repos/gentoo")
            issues = list(scan(root, "2xsaiko", env))
            self.assertTrue(any(i["kind"] == "qa" for i in issues), issues)
            self.assertFalse(any(i["kind"] == "unavailable" for i in issues), issues)
            # A checkout left over from an earlier selection must not be used.
            registry.write_text(json.dumps({"selected": ["gentoo", "2xsaiko"]}))
            missing, = scan(root, "2xsaiko", env)
            self.assertEqual(missing["cause"], "masters")
            self.assertIn("guru", missing["message"])

    def test_scan_kill_diagnostics(self):
        start = subprocess.Popen
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            env = environment(root / "config", root)
            for program, timeout, message in [
                ("import time; time.sleep(20)", 0.1, "timed out"),
                ("import os; os.kill(os.getpid(), 9)", 10, "SIGKILL"),
            ]:
                def launch(command, **kwargs):
                    return start([sys.executable, "-c", program], **kwargs)

                with patch("qa.subprocess.Popen", launch):
                    failure, = scan(root, "gentoo", env, timeout=timeout)
                self.assertEqual(failure["cause"], "qa-scan")
                self.assertIn(message, failure["message"])

    def test_versions_and_backoff(self):
        with tempfile.TemporaryDirectory() as work, ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
            server.urls = []
            server.code = 404
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            self.addCleanup(server.shutdown)
            work = Path(work)
            root = work / "repos/gentoo"
            shutil.copytree(ROOT / "fixtures/gentoo", root)
            (root / "app-editors/quill/Manifest").touch()
            # This role crashed pkgcheck 0.10.49 with the newer pkgcore schema.
            metadata = root / "app-editors/quill/metadata.xml"
            metadata.write_text(metadata.read_text().replace(
                '<maintainer type="person">', '<maintainer type="person" proxied="maintainer-and-proxy">'
            ).replace("editor@example.org", "editor@gentoo.org"))
            env = environment(work / "config", root)
            package = root / "dev-libs/ink"
            base = f"http://127.0.0.1:{server.server_port}"
            (package / "Manifest").touch()
            (package / "metadata.xml").write_text(
                f"<pkgmetadata><upstream><bugs-to>{base}/bugs</bugs-to></upstream></pkgmetadata>")
            template = (package / "ink-1.ebuild").read_text()
            rows = []
            for v in ("1", "2", "9999"):
                homepage = base + "/home" + v
                source = template.replace("https://example.org/ink", homepage) + f'\nSRC_URI="{base}/ink-{v}.tar.gz"\n'
                (package / f"ink-{v}.ebuild").write_text(source)
                rows.append(dict(repo="gentoo", atom="dev-libs/ink", version=v, source=source, homepage=homepage))
            snapshot = work / "packages.jsonl"
            snapshot.write_text("".join(json.dumps(row) + "\n" for row in rows))
            ordinary = list(scan(root, "gentoo", env))
            self.assertFalse(any(i["cause"] == "qa-scan" for i in ordinary))
            self.assertTrue(any(i["message"].startswith("ProxyWithoutProxied:") for i in ordinary))
            subjects = {issue["subject"] for issue in ordinary}
            self.assertTrue({"dev-libs/ink-1", "dev-libs/ink-2", "dev-libs/ink-9999"} <= subjects)
            self.assertFalse(server.urls)
            cache = work / "network.json"
            update(work, work, cache, env, 1, 100)
            original = list(published(work, work, cache))
            self.assertEqual(len(original), 7)
            self.assertIn("/home9999", server.urls)
            self.assertEqual(server.urls.count("/bugs"), 1)
            server.urls.clear()
            update(work, work, cache, env, 1, 101)
            self.assertFalse(server.urls)
            server.code = 429
            update(work, work, cache, env, 1, 100 + 31 * DAY)
            self.assertTrue(server.urls)
            self.assertEqual(original, list(published(work, work, cache)))
            snapshot.write_text(snapshot.read_text().replace("/home1", "/changed"))
            self.assertFalse(list(published(work, work, cache)))
            snapshot.write_text("")
            update(work, work, cache, env, 1, 102 + 31 * DAY)
            self.assertEqual(json.loads(cache.read_text()), {})


if __name__ == "__main__":
    unittest.main()

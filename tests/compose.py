"""Check Compose interpolation and the deployed job script without a Docker daemon."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
COMPOSE = ["docker", "compose"] if shutil.which("docker") else ["docker-compose"]


def services(tmp, settings="", *, fixtures=False, **overrides):
    env_file = tmp / "test.env"
    env_file.write_text(settings)
    # Avoid inheriting the caller's .env, CI overlay or deployment credentials.
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("COMPOSE_", "GPO_", "TYPESENSE_"))}
    args = [*COMPOSE, "--env-file", str(env_file), "-f", "compose.yaml"]
    if fixtures:
        args += ["-f", "compose.test.yaml"]
    raw = subprocess.check_output([*args, "config", "--format", "json"], cwd=ROOT,
                                  env={**env, **overrides}, timeout=15)
    return json.loads(raw)["services"]


def invoke(tmp, service, *, invalid=None, **extra):
    env = {"PATH": f"{tmp}:{os.environ['PATH']}", **service["environment"], **extra}
    result = subprocess.run(service["command"], cwd=tmp, env=env, capture_output=True, timeout=5)
    if invalid:
        assert result.returncode == 2 and invalid.encode() in result.stderr, result
        assert not result.stdout, "invalid options reached the executable"
        return
    result.check_returncode()
    return result.stdout.decode().split("\0")[:-1]


def test(tmp):
    shutil.copyfile(ROOT / "scripts/job.sh", tmp / "gpo-job")
    (tmp / "gpo-job").chmod(0o755)
    for program in ("gpo-sync", "gpo-scan", "gpo", "gpo-qa"):
        path = tmp / program
        path.write_text(f"#!/bin/sh\nprintf '%s\\0' {program} \"$@\"\n")
        path.chmod(0o755)
    curl = tmp / "curl"
    curl.write_text("""#!/bin/sh
test "$4" = http://typesense:8108/health || exit 1
echo '{"ok":true}'
""")
    curl.chmod(0o755)

    defaults = services(tmp)
    assert defaults["web"]["environment"]["GPO_PUBLIC_URL"] == "http://127.0.0.1:8080"
    public = services(tmp, "GPO_PUBLIC_URL=https://packages.example.org\n")
    assert public["web"]["environment"]["GPO_PUBLIC_URL"] == "https://packages.example.org"
    base = ["gpo-sync", "--state", "/state", "--jobs", "4", "--custom-overlays",
            "/etc/gpo-custom-overlays.json", "--sync-timeout", "900", "--connect-timeout", "45",
            "--stall-timeout", "240", "--feed-timeout", "15", "--check-timeout", "15", "--keep-going"]
    scan = ["gpo-scan", "--state", "/state", "--output", "/output/packages.jsonl", "--jobs"]
    qa = ["gpo-qa", "/state", "/output"]
    prepare = [*qa, "prepare"]
    assert invoke(tmp, defaults["sync"]) == [*base, "gentoo", "guru"]
    assert invoke(tmp, defaults["scan"]) == [*scan, "4", "--keep-going", "--generate-auto", *prepare]
    assert "GPO_REPOS" not in defaults["scan"]["environment"]
    assert defaults["scan"]["environment"]["GPO_PKGCHECK_GENTOO_TIMEOUT"] == "7200"
    assert defaults["scan"]["network_mode"] == "none"
    worker = defaults["qa-offline"]
    for job in (defaults["scan"], worker):
        assert job["environment"]["GPO_PKGCHECK_SANDBOX"] == "y"
        cache = job["environment"]["GPO_PKGCHECK_CACHE"]
        assert any(v["target"] == cache and v["source"] == "offline-qa" and not v.get("read_only")
                   for v in job["volumes"])
    assert worker["network_mode"] == "none"
    assert invoke(tmp, worker) == [*qa, "background"]
    assert invoke(tmp, worker, GPO_PKGCHECK="0") == []
    assert invoke(tmp, worker, GPO_PKGCHECK_BACKGROUND="0") == []
    for service in ("web", "index"):
        assert "qa-offline" not in defaults[service]["depends_on"]
    net = defaults["qa-net"]
    assert set(net["networks"]) == {"checks"}
    assert "TYPESENSE_API_KEY" not in net["environment"]
    assert "qa-net" not in defaults["web"]["depends_on"]
    assert not defaults["qa-proxy"].get("ports")
    assert not defaults["qa-proxy"].get("volumes")
    assert all(v.get("read_only") for v in net["volumes"] if v["target"] != "/qa")
    assert invoke(tmp, net, GPO_PKGCHECK_NET="0") == []
    assert invoke(tmp, defaults["sync"], GPO_REPOS="all", GPO_RSYNC="1",
                  GPO_HISTORY="0") == [*base, "--rsync", "--no-history", "--all"]

    custom = tmp / "local overlays.json"
    custom.write_text("[]")
    config = services(tmp, f"""
GPO_REPOS="gentoo, guru test-kit"
GPO_XML="/fixtures/custom list.xml"
GPO_CUSTOM_OVERLAYS="{custom}"
GPO_KEEP_GOING=false
GPO_RSYNC=true
GPO_HISTORY=off
GPO_GENERATE=yes
GPO_JOBS=6
GPO_SCAN_JOBS=2
GPO_SYNC_TIMEOUT=51
GPO_CONNECT_TIMEOUT=52
GPO_STALL_TIMEOUT=53
GPO_FEED_TIMEOUT=54
GPO_CHECK_TIMEOUT=55
GPO_PORT=18080
GPO_COLLECTION=custom_index
TYPESENSE_API_KEY=fixture-key
""", GPO_SCAN_JOBS="3")
    sync = config["sync"]
    mount = next(v for v in sync["volumes"] if v["type"] == "bind")
    assert mount["source"] == str(custom) and mount["read_only"]
    assert invoke(tmp, sync) == [
        "gpo-sync", "--state", "/state", "--jobs", "6", "--xml", "/fixtures/custom list.xml",
        "--custom-overlays", mount["target"], "--sync-timeout", "51", "--connect-timeout", "52",
        "--stall-timeout", "53", "--feed-timeout", "54", "--check-timeout", "55",
        "--rsync", "--no-history", "gentoo", "guru", "test-kit"]
    assert invoke(tmp, config["scan"]) == [*scan, "3", "--strict", "--generate", *prepare]
    assert invoke(tmp, config["scan"], GPO_KEEP_GOING="1",
                  GPO_GENERATE="0") == [*scan, "3", "--keep-going", *prepare]
    for job in ("sync", "scan"):
        invoke(tmp, config[job], invalid="GPO_KEEP_GOING", GPO_KEEP_GOING="typo")
    for key, value in [("GPO_REPOS", "gentoo --list"), ("GPO_REPOS", "*,"),
                       ("GPO_HISTORY", "auto"), ("GPO_RSYNC", "2")]:
        invoke(tmp, sync, invalid=key, **{key: value})
    invoke(tmp, config["scan"], invalid="GPO_GENERATE", GPO_GENERATE="sometimes")
    invoke(tmp, config["scan"], invalid="GPO_PKGCHECK", GPO_PKGCHECK="sometimes")

    for name in ("web", "index"):
        assert config[name]["environment"]["GPO_COLLECTION"] == "custom_index"
    for name in ("web", "index", "typesense"):
        assert config[name]["environment"]["TYPESENSE_API_KEY"] == "fixture-key"
    for name in ("sync", "scan"):
        assert "TYPESENSE_API_KEY" not in config[name]["environment"]
    assert config["web"]["environment"]["GPO_PUBLIC_URL"] == "http://127.0.0.1:18080"
    port = config["web"]["ports"][0]
    assert str(port["published"]) == "18080" and port["target"] == 8080
    output = tmp / "test output"
    output.mkdir()
    (output / "packages.issues.json").write_text("{}")
    assert invoke(tmp, config["index"], GPO_OUTPUT=str(output)) == [
        "gpo", "index", str(output / "packages.jsonl")]
    assert (output / "issues.json").read_text() == "{}"

    fixtures = services(tmp, fixtures=True, GPO_TEST_GENERATE="true")
    assert fixtures["sync"]["environment"]["GPO_XML"] == "/fixtures/repositories.xml"
    assert invoke(tmp, fixtures["scan"]) == [*scan, "4", "--keep-going", "--generate", *qa]


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        test(Path(tmp))
    print("Verified Compose settings, job arguments and test overrides.")

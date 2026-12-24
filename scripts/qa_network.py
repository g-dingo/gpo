"""Bounded post-publication pkgcheck network passes and snapshot reconciliation."""
from collections import defaultdict
import hashlib
import json
import os
from pathlib import Path
import re
import sys
import tempfile
import time

from qa import environment, scan, public

DAY = 86400
VERSION_CHECKS = "HomepageUrlCheck,FetchablesUrlCheck,PyPIAttestationAvailableCheck"
TRANSIENT = re.compile(r"\b(?:408|425|429|5\d\d) (?:client|server) error|timed? out|timeout|"
                       r"connection (?:failed|reset|aborted)|rate limit|temporary failure|proxy error", re.I)


def inventory(state, output):
    packages = defaultdict(dict)
    with (output / "packages.jsonl").open(encoding="utf-8") as rows:
        for row in map(json.loads, rows):
            repo, atom, version = row["repo"], row["atom"], row["version"]
            if atom.count("/") != 1 or any(
                not re.fullmatch(r"[a-zA-Z0-9_+][a-zA-Z0-9_.+-]*", part)
                for part in (repo, *atom.split("/"), version)
            ):
                continue
            key = repo + "/" + atom
            payload = json.dumps([row["source"], row["homepage"]], sort_keys=True)
            packages[key][version] = hashlib.sha256(payload.encode()).hexdigest()
    for key, versions in packages.items():
        path = state / "repos" / key / "metadata.xml"
        digest = hashlib.sha256(json.dumps(versions, sort_keys=True).encode())
        try:
            if path.is_file() and not path.is_symlink():
                with path.open("rb") as metadata:
                    digest.update(hashlib.file_digest(metadata, "sha256").digest())
        except OSError:
            continue
        yield key, digest.hexdigest(), sorted(versions)


def load(path):
    try:
        if path.is_symlink() or not path.is_file():
            return {}
        cache = json.loads(path.read_bytes())
        if not isinstance(cache, dict):
            return {}
        return {key: item for key, item in cache.items() if isinstance(item, dict)
                and isinstance(item.get("retry"), int) and isinstance(item.get("issues"), list)}
    except (OSError, ValueError):
        return {}


def published(state, output, path):
    cache = load(path)
    if not cache:
        return
    for key, fingerprint, _ in inventory(state, output):
        item = cache.get(key, {})
        if item.get("fingerprint") == fingerprint:
            repo, atom = key.split("/", 1)
            for issue in item["issues"]:
                if (isinstance(issue, dict) and isinstance(issue.get("checked"), int)
                        and 0 < issue["checked"] < 2**32
                        and all(isinstance(issue.get(k), str) for k in ("severity", "subject", "message"))):
                    yield dict(source="pkgcheck", repo=repo, atom=atom, cause="qa-url",
                               kind="qa", action="Reported", log="", checked=issue["checked"],
                               severity=public(issue["severity"]), subject=public(issue["subject"]),
                               message=public(issue["message"]))


def check_batch(root, repo, batch, env, timeout):
    exact = ["=" + atom + "-" + version for atom, versions in batch.items() for version in versions]
    results = defaultdict(list)
    for checks, targets in ((VERSION_CHECKS, exact), ("MetadataUrlCheck", list(batch))):
        extra = ["--net", "--timeout", "8", "-c", checks, *targets]
        for issue in scan(root, repo, env, timeout=timeout, extra=extra):
            if issue["cause"] == "qa-scan" or issue["atom"] not in batch:
                return None
            results[issue["atom"]].append(issue)
    return results


def update(state, output, path, env, limit, now, timeout=180):
    old = load(path)
    cache = {}
    pending = defaultdict(dict)
    for key, fingerprint, versions in inventory(state, output):
        previous = old.get(key, {})
        if previous.get("fingerprint") != fingerprint:
            previous = dict(fingerprint=fingerprint, issues=[], retry=0)
        if previous["retry"] <= now:
            repo, atom = key.split("/", 1)
            pending[repo][atom] = versions
        cache[key] = previous

    # Prioritize untouched inputs over periodic rechecks and failed attempts.
    def due(repo, atom):
        return cache[repo + "/" + atom]["retry"]

    deadline = time.monotonic() + 600
    for repo in sorted(pending, key=lambda r: min(due(r, a) for a in pending[r])):
        atoms = sorted(pending[repo], key=lambda a: due(repo, a))
        for start in range(0, len(atoms), 32):
            if not limit or time.monotonic() >= deadline:
                break
            batch = {a: pending[repo][a] for a in atoms[start:start + min(32, limit)]}
            limit -= len(batch)
            root = state / "repos" / repo
            # A missing exact target can silently succeed with no results.
            for atom, versions in list(batch.items()):
                if any(not (root / atom / (atom.split("/")[1] + "-" + v + ".ebuild")).is_file()
                       for v in versions):
                    cache[repo + "/" + atom]["retry"] = now + DAY
                    del batch[atom]
            if not batch:
                continue
            results = check_batch(root, repo, batch, env, timeout)
            for atom in batch:
                entry = cache[repo + "/" + atom]
                if results is None or any(TRANSIENT.search(i["message"]) for i in results[atom]):
                    entry["retry"] = now + DAY
                    continue
                entry["issues"] = [dict(i, checked=now) for i in results[atom]]
                entry["retry"] = now + 30 * DAY
            if results is None:
                print(f"{repo}: incomplete network checks, retaining cached results", file=sys.stderr)
                break
            if any(re.search(r"\b429 Client Error|rate limit", i["message"], re.I)
                   for findings in results.values() for i in findings):
                print("Network QA throttled, stopping this pass", file=sys.stderr)
                limit = 0
                break
        if not limit:
            break
    stage = path.with_suffix(".tmp")
    with stage.open("w") as stream:
        json.dump(cache, stream, separators=(",", ":"))
    stage.replace(path)


if __name__ == "__main__":
    state = Path("/state")
    with tempfile.TemporaryDirectory() as work:
        env = environment(Path(work), state / "repos/gentoo")
        env["HTTP_PROXY"] = env["HTTPS_PROXY"] = "http://qa-proxy:8081"
        update(state, Path("/output"), Path("/qa/network.json"), env,
               max(0, int(os.environ.get("GPO_QA_BATCH", "256"))), int(time.time()))

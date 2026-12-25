#!/usr/bin/env python3
"""Measure lossless full-history Git cache sizes using GPO's sync registry."""
import argparse
import csv
import fcntl
import filecmp
import hashlib
import re
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tmp/history-benchmark"
STATE = OUT / "state"
METHODS = {
    "zstd3": ["zstd", "-3", "-T1"],
    "zstd10": ["zstd", "-10", "-T1"],
    "zstd22": ["zstd", "--ultra", "-22", "-T1"],
    "xz9e": ["xz", "-9e", "-T1"],
    "plzip9": ["plzip", "-9", "-n1"],
    "zpaq3": ["zpaq", "-method", "3", "-threads", "1"],
    "zpaq511": ["zpaq", "-method", "511", "-threads", "1"],
}


def sync():
    env = dict(os.environ, GPO_REPOS="all", GPO_RSYNC="1", GPO_HISTORY="1", GPO_KEEP_GOING="1")
    if (ROOT / "build/gpo-sync").is_file():
        env["PATH"] = str(ROOT / "build") + os.pathsep + env["PATH"]
    if shutil.which("gpo-sync", path=env["PATH"]):
        env["GPO_STATE"] = str(STATE)
        command = ["sh", "scripts/job.sh", "sync"]
    else:
        # Use the project image when there is no native build.
        command = ["docker", "compose", "-p", "gpo-history-benchmark", "run", "--build",
                   "--rm", "--no-deps", "-T", "--user", f"{os.getuid()}:{os.getgid()}",
                   "-e", "HOME=/tmp", "-e", "GPO_STATE=/bench", "-v", f"{STATE}:/bench", "sync"]
    print("Synchronizing all overlays via", " ".join(command), flush=True)
    subprocess.run(command, cwd=ROOT, env=env, check=True)


def git(repo, *args):
    return subprocess.check_output(["git", "-C", repo, *args])


def make_bundle(repo, scratch, mode):
    source = repo
    if mode == "store":
        # Borrow the source objects read-only. Repack only the disposable mirror.
        source = scratch / "mirror"
        git(repo, "clone", "-q", "--mirror", "--shared", "--", str(repo), str(source))
        git(source, "-c", "pack.compression=0", "-c", "pack.threads=1", "repack", "-adFq")
    bundle = scratch / "history.bundle"
    git(source, "bundle", "create", str(bundle), "--all")
    if mode == "store":
        shutil.rmtree(source)
    # Verify against an empty repository so unresolved prerequisites cannot pass.
    empty = scratch / "verify"
    fmt = git(repo, "rev-parse", "--show-object-format").decode().strip()
    git(scratch, "init", "--bare", "-q", "--object-format=" + fmt, str(empty))
    subprocess.run(["git", "-C", empty, "bundle", "verify", "-q", bundle], check=True)
    heads = git(scratch, "bundle", "list-heads", str(bundle)).splitlines()
    if sorted(git(repo, "show-ref", "--head").splitlines()) != sorted(heads):
        raise ValueError("bundle refs differ from the checkout")
    return bundle


def measure(bundle, method):
    program, *flags = METHODS[method]
    with tempfile.TemporaryDirectory(dir=bundle.parent) as tmp:
        work = Path(tmp)
        os.link(bundle, work / bundle.name)
        archive = "cache.zpaq" if program == "zpaq" else "cache.bin"
        if program == "zpaq":
            compress = [program, "a", archive, bundle.name, *flags]
            extract = [program, "x", archive, "-threads", "1"]
        else:
            compress = [program, *flags, "-c", bundle.name]
            extract = [program, "-dc", archive]
            if program == "plzip":
                extract.insert(1, "-n1")
        with (work / "tool.log").open("wb") as log:
            def timed(command, output):
                start = time.monotonic()
                with output.open("wb") as stream:
                    subprocess.run(command, cwd=work, stdout=stream, stderr=log, check=True)
                return round(time.monotonic() - start, 4)

            try:
                pack = timed(compress, work / ("pack.log" if program == "zpaq" else archive))
                (work / bundle.name).unlink()
                unpack = timed(extract, work / ("unpack.log" if program == "zpaq" else bundle.name))
            except subprocess.CalledProcessError:
                print((work / "tool.log").read_text(errors="replace")[-800:], file=sys.stderr)
                raise
        if not filecmp.cmp(bundle, work / bundle.name, shallow=False):
            raise ValueError("decompressed bundle differs")
        return (work / archive).stat().st_size, pack, unpack


def report(rows, expected):
    for name in ("results", "summary"):
        staged = OUT / (name + ".tmp")
        with staged.open("w", newline="") as stream:
            writer = csv.writer(stream)
            if name == "results":
                writer.writerow(["repo", "refs_hash", "mode", "method", "bundle_bytes",
                                 "archive_bytes", "prepare_s", "compress_s", "decompress_s"])
                writer.writerows(rows.values())
            else:
                writer.writerow(["mode", "method", "verified", "git_repos", "archive_bytes",
                                 "archive_GiB", "prepare_s", "compress_s", "decompress_s"])
                groups = {}
                for row in rows.values():
                    totals = groups.setdefault(tuple(row[2:4]), [0, 0, 0, 0, 0])
                    for i, val in enumerate([1, *row[5:]]):
                        totals[i] += val
                for key, (count, size, *times) in sorted(groups.items()):
                    writer.writerow([*key, count, expected, size, round(size / 2**30, 5),
                                     *(round(t, 3) for t in times)])
        staged.replace(OUT / (name + ".csv"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--resume", action="store_true", help="reuse existing sync state without network")
    parser.add_argument("--methods", nargs="+", choices=METHODS, default=list(METHODS))
    parser.add_argument("--modes", nargs="+", choices=["normal", "store"], default=["normal", "store"])
    args = parser.parse_args()
    tools = {"git", *(METHODS[m][0] for m in args.methods)}
    missing = sorted(tool for tool in tools if not shutil.which(tool))
    if missing:
        parser.error("missing commands: " + ", ".join(missing))
    STATE.mkdir(parents=True, exist_ok=True)
    lock = (OUT / "lock").open("w")
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    os.environ["TMPDIR"] = str(OUT)
    tempfile.tempdir = str(OUT)
    if not args.resume:
        sync()
    if not (STATE / "registry.json").is_file():
        parser.error("no completed sync found. Run without --resume first")
    registry = json.loads((STATE / "registry.json").read_bytes())
    repos = {name: STATE / "repos" / name for name in registry["selected"]
             if registry["repos"][name]["transport"] == "git"}
    skipped = sorted(set(registry["selected"]) - repos.keys())
    print(f"{len(repos)} Git overlays. Non-Git: {skipped}. Sync failures: {registry['failed']}", flush=True)
    if not repos:
        parser.error("no Git checkouts selected")
    # Small atomic checkpoints avoid rewriting the entire report after each codec.
    checkpoints = OUT / "checkpoints"
    checkpoints.mkdir(exist_ok=True)
    rows = {}
    errors = []
    os.environ["GIT_NO_LAZY_FETCH"] = "1"
    for pos, (name, repo) in enumerate(repos.items(), 1):
        try:
            if (not re.fullmatch(r"[a-zA-Z0-9_+][a-zA-Z0-9_.+-]*", name) or repo.is_symlink()
                    or (repo / ".git").is_symlink() or not (repo / ".git").is_dir()):
                raise ValueError("invalid checkout")
            if git(repo, "rev-parse", "--is-shallow-repository").strip() != b"false":
                raise ValueError("shallow checkout")
            refs = hashlib.sha256(git(repo, "show-ref", "--head")).hexdigest()
        except (ValueError, subprocess.CalledProcessError) as error:
            errors.append(f"{name}: {error}")
            print(errors[-1], file=sys.stderr)
            continue
        checkpoint = checkpoints / (name + ".json")
        saved = {}
        if checkpoint.exists():
            for row in json.loads(checkpoint.read_text()):
                if row[:2] == [name, refs]:
                    saved[tuple(row[:4])] = row
        rows.update(saved)
        for mode in args.modes:
            todo = [m for m in args.methods if (name, refs, mode, m) not in rows]
            if not todo:
                continue
            print(f"[{pos}/{len(repos)}] {name} {mode}", flush=True)
            with tempfile.TemporaryDirectory(dir=OUT) as tmp:
                start = time.monotonic()
                try:
                    bundle = make_bundle(repo, Path(tmp), mode)
                except (ValueError, subprocess.CalledProcessError) as error:
                    errors.append(f"{name} {mode}: {error}")
                    print(errors[-1], file=sys.stderr)
                    continue
                prepare = round(time.monotonic() - start, 4)
                for method in todo:
                    print(f"  {method}", end=" ", flush=True)
                    try:
                        stats = measure(bundle, method)
                    except (ValueError, subprocess.CalledProcessError) as error:
                        errors.append(f"{name} {mode} {method}: {error}")
                        print(errors[-1], file=sys.stderr)
                        continue
                    key = (name, refs, mode, method)
                    row = [*key, bundle.stat().st_size, stats[0], prepare, *stats[1:]]
                    rows[key] = row
                    saved[key] = row
                    staged = checkpoint.with_suffix(".tmp")
                    staged.write_text(json.dumps(list(saved.values())))
                    staged.replace(checkpoint)
                    print(f"{stats[0]:,} bytes, {stats[1]}s encode, {stats[2]}s decode", flush=True)
        if pos % 10 == 0 or pos == 1:
            report(rows, len(repos))
    report(rows, len(repos))
    print((OUT / "summary.csv").read_text())
    if errors:
        sys.exit("\n".join(errors))


if __name__ == "__main__":
    main()

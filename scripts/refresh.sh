#!/bin/sh
# Cron and manual runs share a lock on hosts with util-linux.
set -eu
if command -v flock >/dev/null 2>&1; then
    exec 9<"$0"
    flock -n 9 || { echo "A refresh is already running." >&2; exit 1; }
fi
cd "$(dirname "$0")/.."
docker compose run --rm --no-deps sync
docker compose run --rm --no-deps scan
docker compose run --rm --no-deps index
docker compose restart web
docker compose run --rm --no-deps qa-offline
docker compose up -d --wait --no-deps qa-proxy
docker compose run --rm --no-deps qa-net

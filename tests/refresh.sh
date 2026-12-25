#!/bin/sh
# Exercise the host entry point without contacting a Docker daemon.
set -eu
project=$(cd "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
export CALLS="$tmp/calls" PATH="$tmp:$PATH"
cat > docker <<'EOF'
#!/bin/sh
echo "$*" >> "$CALLS"
if [ "$*" = "compose run --rm --no-deps scan" ] && [ "$FAIL_SCAN" = 1 ]; then exit 7; fi
EOF
chmod +x docker
cat > expected <<'EOF'
compose run --rm --no-deps sync
compose run --rm --no-deps scan
compose run --rm --no-deps index
compose restart web
compose run --rm --no-deps qa-offline
compose up -d --wait --no-deps qa-proxy
compose run --rm --no-deps qa-net
EOF
FAIL_SCAN=0 sh "$project/scripts/refresh.sh"
diff -u expected calls
: > calls
if FAIL_SCAN=1 sh "$project/scripts/refresh.sh"; then exit 1; fi
head -n 2 expected | diff -u - calls
if command -v flock >/dev/null 2>&1; then
    : > calls
    exec 8<"$project/scripts/refresh.sh"
    flock -n 8
    if sh "$project/scripts/refresh.sh" 2>log; then exit 1; fi
    grep -q 'already running' log
    test ! -s calls
fi

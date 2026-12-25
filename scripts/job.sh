#!/bin/sh
set -eu
set -f
state=${GPO_STATE:-/state}
output=${GPO_OUTPUT:-/output}

# Normalize once for both jobs. The optional third argument defines "auto".
job_switch() {
    case "$(printf '%s' "$2" | tr '[:upper:]' '[:lower:]')" in
      1|true|yes|on) echo 1; return;;
      0|false|no|off) echo 0; return;;
      auto) if [ "$#" = 3 ]; then echo "$3"; return; fi;;
    esac
    echo "$1 must be 0 or 1 (false/true, no/yes, off/on)${3:+ or auto}" >&2
    exit 2
}

case "${1:-}" in
  sync|scan)
    keep=$(job_switch GPO_KEEP_GOING "${GPO_KEEP_GOING:-auto}" 1);;
esac
case "${1:-}" in
  sync)
    rsync=$(job_switch GPO_RSYNC "${GPO_RSYNC:-0}")
    history=$(job_switch GPO_HISTORY "${GPO_HISTORY:-1}")
    set -- --state "$state" --jobs "${GPO_JOBS:-4}"
    if [ -n "${GPO_XML:-}" ]; then set -- "$@" --xml "$GPO_XML"; fi
    if [ -n "${GPO_CUSTOM_OVERLAYS:-}" ]; then
        set -- "$@" --custom-overlays "$GPO_CUSTOM_OVERLAYS"
    elif [ -f ./custom-overlays.json ]; then
        set -- "$@" --custom-overlays ./custom-overlays.json
    fi
    if [ -n "${GPO_SYNC_TIMEOUT:-}" ]; then set -- "$@" --sync-timeout "$GPO_SYNC_TIMEOUT"; fi
    if [ -n "${GPO_CONNECT_TIMEOUT:-}" ]; then set -- "$@" --connect-timeout "$GPO_CONNECT_TIMEOUT"; fi
    if [ -n "${GPO_STALL_TIMEOUT:-}" ]; then set -- "$@" --stall-timeout "$GPO_STALL_TIMEOUT"; fi
    if [ -n "${GPO_FEED_TIMEOUT:-}" ]; then set -- "$@" --feed-timeout "$GPO_FEED_TIMEOUT"; fi
    if [ -n "${GPO_CHECK_TIMEOUT:-}" ]; then set -- "$@" --check-timeout "$GPO_CHECK_TIMEOUT"; fi
    if [ "$keep" = 1 ]; then set -- "$@" --keep-going; fi
    if [ "$rsync" = 1 ]; then set -- "$@" --rsync; fi
    if [ "$history" = 0 ]; then set -- "$@" --no-history; fi

    # Only the repository list is split. Never let a name introduce an option.
    repos=$(printf '%s' "${GPO_REPOS:-gentoo guru}" | tr ',' ' ')
    name=
    for name in $repos; do
      case "$name" in
        all) set -- "$@" --all;;
        [-.]*|*[!A-Za-z0-9._+-]*) echo "Invalid repository name in GPO_REPOS" >&2; exit 2;;
        *) set -- "$@" "$name";;
      esac
    done
    if [ -z "$name" ]; then echo "GPO_REPOS must include a repository name or all" >&2; exit 2; fi
    exec gpo-sync "$@";;
  scan)
    generate=$(job_switch GPO_GENERATE "${GPO_GENERATE:-auto}" auto)
    set -- --state "$state" --output "$output/packages.jsonl" --jobs "${GPO_SCAN_JOBS:-4}"
    if [ "$keep" = 0 ]; then set -- "$@" --strict; else set -- "$@" --keep-going; fi
    case "$generate" in
      0) ;;
      1) set -- "$@" --generate;;
      auto) set -- "$@" --generate-auto;;
    esac
    qa=$(job_switch GPO_PKGCHECK "${GPO_PKGCHECK:-0}")
    GPO_PKGCHECK_NET=$(job_switch GPO_PKGCHECK_NET "${GPO_PKGCHECK_NET:-0}")
    export GPO_PKGCHECK_NET
    gpo-scan "$@"
    if [ "$qa" = 1 ]; then
      if [ "$(job_switch GPO_PKGCHECK_BACKGROUND "${GPO_PKGCHECK_BACKGROUND:-0}")" = 1 ]; then
        gpo-qa "$state" "$output" prepare
      else
        gpo-qa "$state" "$output"
      fi
    fi;;
  qa-offline)
    [ "$(job_switch GPO_PKGCHECK "${GPO_PKGCHECK:-0}")" = 1 ] || exit 0
    [ "$(job_switch GPO_PKGCHECK_BACKGROUND "${GPO_PKGCHECK_BACKGROUND:-0}")" = 1 ] || exit 0
    exec gpo-qa "$state" "$output" background;;
  qa-net)
    [ "$(job_switch GPO_PKGCHECK "${GPO_PKGCHECK:-0}")" = 1 ] || exit 0
    [ "$(job_switch GPO_PKGCHECK_NET "${GPO_PKGCHECK_NET:-0}")" = 1 ] || exit 0
    exec python3 /usr/local/bin/qa_network.py;;
  index)
    url="http://${TYPESENSE_HOST:-127.0.0.1}:${TYPESENSE_PORT:-8108}/health"
    attempts=0
    until curl --max-time 3 -fs "$url" | grep -Eq '"ok"[[:space:]]*:[[:space:]]*true'; do
      attempts=$((attempts+1))
      if [ "$attempts" -ge 180 ]; then echo "Typesense not ready" >&2; exit 1; fi
      sleep 2
    done
    # Keep the published report unchanged if Typesense rejects the new build.
    test -s "$output/packages.issues.json"
    cp "$output/packages.issues.json" "$output/issues.next"
    gpo index "$output/packages.jsonl"
    mv -f "$output/issues.next" "$output/issues.json";;
  *) echo "usage: gpo-job sync|scan|index|qa-offline|qa-net" >&2; exit 2;;
esac

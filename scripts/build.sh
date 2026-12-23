#!/bin/sh
# Supply the revision without copying Git history into the build context.
set -eu
cd "$(dirname "$0")/.."
GPO_REVISION=$(git rev-parse HEAD)
GPO_REVISION_DATE=$(git show -s --format=%cs HEAD)
export GPO_REVISION GPO_REVISION_DATE
exec docker compose build "$@"

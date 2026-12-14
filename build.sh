#!/usr/bin/env bash
# Build entry point (Git Bash on Windows or any Linux with Docker).
#   bash build.sh          -> out/ps5-twitch-live.elf
#   bash build.sh test     -> host-side unit tests (tests/)
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IMAGE="ps5-payload-build:v0.50"

docker image inspect "$IMAGE" >/dev/null 2>&1 || docker build -t "$IMAGE" "$ROOT/build-env"
SRC="$(cygpath -m "$ROOT" 2>/dev/null || echo "$ROOT")"
run() { MSYS_NO_PATHCONV=1 docker run --rm -v "$SRC:/work" -w /work "$IMAGE" "$@"; }

case "${1:-payload}" in
    payload) run bash src/build_payload.sh ;;
    test)    run bash tests/run_tests.sh ;;
    *) echo "usage: bash build.sh [payload|test]" >&2; exit 2 ;;
esac

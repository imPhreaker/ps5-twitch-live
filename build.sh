#!/usr/bin/env bash
# Build entry point (Git Bash on Windows or any Linux with Docker).
#   bash build.sh          -> out/ps5-twitch-live.elf
#   bash build.sh test     -> host-side unit tests (tests/)
#   bash build.sh e2e      -> RTMP tests against a throwaway MediaMTX container
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IMAGE="ps5-payload-build:v0.50"

docker image inspect "$IMAGE" >/dev/null 2>&1 || docker build -t "$IMAGE" "$ROOT/build-env"
SRC="$(cygpath -m "$ROOT" 2>/dev/null || echo "$ROOT")"
run() { MSYS_NO_PATHCONV=1 docker run --rm -v "$SRC:/work" -w /work "$IMAGE" "$@"; }

case "${1:-payload}" in
    payload) run bash src/build_payload.sh ;;
    test)    run bash tests/run_tests.sh ;;
    e2e)
        docker network create ptl-net >/dev/null 2>&1 || true
        docker rm -f mediamtx >/dev/null 2>&1 || true
        docker run -d --rm --name mediamtx --network ptl-net bluenviron/mediamtx:latest >/dev/null
        sleep 2
        trap 'docker stop mediamtx >/dev/null 2>&1 || true' EXIT
        net() { MSYS_NO_PATHCONV=1 docker run --rm --network ptl-net -v "$SRC:/work" -w /work "$IMAGE" "$@"; }
        net bash tests/test_rtmp.sh
        net bash tests/test_e2e.sh
        # pipeline test; the server is restarted ~20 s in to exercise reconnection
        ( sleep 20; docker restart -t 0 mediamtx >/dev/null ) &
        net bash tests/test_stream.sh
        wait ;;
    *) echo "usage: bash build.sh [payload|test|e2e]" >&2; exit 2 ;;
esac

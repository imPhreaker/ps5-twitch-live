#!/usr/bin/env bash
# Builds the untouched upstream ps5-discord-ng inside the Docker build image.
# Usage (Git Bash on Windows):  bash build-env/build-upstream.sh [deps]
#   deps  -> (re)build the DAVE/BoringSSL/opus prefix into the ps5-dave-cache volume first
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
IMAGE="ps5-payload-build:v0.50"

docker image inspect "$IMAGE" >/dev/null 2>&1 || docker build -t "$IMAGE" "$HERE"

UP="$(cygpath -m "$ROOT/../upstream" 2>/dev/null || echo "$ROOT/../upstream")"
run() { MSYS_NO_PATHCONV=1 docker run --rm -v "$UP:/work" -v ps5-dave-cache:/root/dave-ps5-test "$IMAGE" "$@"; }

if [ "${1:-}" = "deps" ]; then
    run bash probes/build_dave_test.sh
fi
run bash src/build_payload.sh

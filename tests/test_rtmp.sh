#!/usr/bin/env bash
# Runs inside the Docker image; needs a MediaMTX server at host "mediamtx" port 1935.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
T="/tmp/ptl-rtmp-test"
rm -rf "$T" && mkdir -p "$T"
gcc -std=c11 -D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O1 -I"$ROOT/src" \
    "$ROOT/src/rtmp.c" "$ROOT/src/amf.c" "$ROOT/tests/host_log.c" "$ROOT/tests/test_rtmp.c" \
    -o "$T/test_rtmp" -lpthread
"$T/test_rtmp" rtmp://mediamtx:1935/live test

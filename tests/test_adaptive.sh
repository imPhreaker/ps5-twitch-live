#!/usr/bin/env bash
# Adaptive bitrate: the container's uplink is throttled to 2 Mbit/s while the (fake) capture
# produces ~3 Mbit/s; the pipeline must lower its target bitrate (and reopen the capture to
# apply it) while staying connected. The fake capture ignores the bitrate, so this checks the
# control logic only. Needs --cap-add NET_ADMIN.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
T=/tmp/ptl-adaptive
URL="${E2E_URL:-rtmp://mediamtx:1935/live}"
rm -rf "$T" && mkdir -p "$T"
command -v tc >/dev/null || { apt-get update -qq >/dev/null && apt-get install -y -qq iproute2 >/dev/null; }
ffmpeg -loglevel error -f lavfi -i testsrc2=size=1280x720:rate=60 -t 10 -c:v libx264 -profile:v main -bf 0 \
    -g 120 -keyint_min 120 -sc_threshold 0 -x264-params slices=1:aud=1 -b:v 3000k -f h264 "$T/in.h264"
ffmpeg -loglevel error -f lavfi -i sine=frequency=440:sample_rate=48000 -t 10 -ac 2 -c:a aac -b:a 128k -f adts "$T/in.aac"
gcc -std=c11 -D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O1 -I"$ROOT/src" \
    "$ROOT/tests/host_stream.c" "$ROOT/src/stream.c" "$ROOT/src/recorder.c" "$ROOT/tests/fake_avcap.c" "$ROOT/src/rtmp.c" \
    "$ROOT/src/flv.c" "$ROOT/src/amf.c" "$ROOT/src/h264.c" "$ROOT/tests/host_log.c" -lpthread -o "$T/hs"
tc qdisc add dev eth0 root tbf rate 2mbit burst 32kbit latency 400ms
PTL_ADAPTIVE=1 PTL_FAKE_H264="$T/in.h264" PTL_FAKE_AAC="$T/in.aac" "$T/hs" "$URL" adaptive 60 > "$T/log" 2>&1 || true
tc qdisc del dev eth0 root || true
grep -E "adaptive bitrate|reopening|reopened|overload|LIVE \(|server closed|send failed" "$T/log" | head -20
fail=0
grep -q "adaptive bitrate: 3000 -> 2200" "$T/log" || { echo "FAIL no step down"; fail=1; }
[ "$(grep -c 'LIVE (connection' "$T/log")" = 1 ] || { echo "FAIL the connection dropped"; fail=1; }
[ $fail = 0 ] && echo "ADAPTIVE TEST PASSED" || { echo "ADAPTIVE TEST FAILED"; tail -15 "$T/log"; exit 1; }

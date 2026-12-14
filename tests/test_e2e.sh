#!/usr/bin/env bash
# End-to-end: push 12 s of 720p60 H.264 + AAC to MediaMTX through src/flv.c + src/rtmp.c,
# pull it back with ffmpeg while it is live, and check the result decodes cleanly.
# Runs inside the build image on a docker network with a container named "mediamtx".
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
T=/tmp/ptl-e2e
URL="${E2E_URL:-rtmp://mediamtx:1935/live}"
KEY="${E2E_KEY:-e2e}"
rm -rf "$T" && mkdir -p "$T"

ffmpeg -loglevel error -f lavfi -i testsrc2=size=1280x720:rate=60 -t 12 \
    -c:v libx264 -profile:v main -bf 0 -g 120 -keyint_min 120 -sc_threshold 0 \
    -x264-params slices=1:aud=1 -b:v 3000k -f h264 "$T/in.h264"
ffmpeg -loglevel error -f lavfi -i sine=frequency=440:sample_rate=48000 -t 12 \
    -ac 2 -c:a aac -b:a 128k -f adts "$T/in.aac"

gcc -std=c11 -D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O1 -I"$ROOT/src" \
    "$ROOT/tests/host_push.c" "$ROOT/src/rtmp.c" "$ROOT/src/flv.c" "$ROOT/src/amf.c" \
    "$ROOT/src/h264.c" "$ROOT/tests/host_log.c" -lpthread -o "$T/host_push"

"$T/host_push" "$URL" "$KEY" "$T/in.h264" "$T/in.aac" 60 > "$T/push.log" 2>&1 &
PUSH=$!
sleep 2
# pull 6 s back from the server while the push is live
ffmpeg -loglevel error -rw_timeout 8000000 -i "$URL/$KEY" -t 6 -c copy -y "$T/pulled.flv"
wait $PUSH && PUSH_RC=0 || PUSH_RC=$?
grep -E "\[rtmp\] (publish started|<- onStatus)|\[push\]" "$T/push.log" || true

echo "== pulled stream"
ffprobe -v error -show_entries stream=codec_name,profile,width,height,sample_rate,channels \
    -of compact=p=0 "$T/pulled.flv"
ERRS=$(ffmpeg -v error -i "$T/pulled.flv" -f null - 2>&1 | wc -l)
DUR=$(ffprobe -v error -show_entries format=duration -of csv=p=0 "$T/pulled.flv")
KEYS=$(ffprobe -v error -select_streams v -skip_frame nokey -show_entries frame=pts_time -of csv=p=0 "$T/pulled.flv" | tr '\n' ' ')
echo "decode errors: $ERRS  duration: $DUR  keyframes at: $KEYS"

fail=0
[ "$PUSH_RC" = 0 ] || { echo "FAIL: host_push exit $PUSH_RC"; fail=1; }
[ "$ERRS" = 0 ] || { echo "FAIL: decode errors"; fail=1; }
ffprobe -v error -show_entries stream=codec_name -of csv=p=0 "$T/pulled.flv" | grep -q h264 || { echo "FAIL: no video"; fail=1; }
ffprobe -v error -show_entries stream=codec_name -of csv=p=0 "$T/pulled.flv" | grep -q aac || { echo "FAIL: no audio"; fail=1; }
[ $fail = 0 ] && echo "E2E PASSED" || { echo "E2E FAILED"; exit 1; }

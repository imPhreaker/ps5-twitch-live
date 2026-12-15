#!/usr/bin/env bash
# Runs the real src/stream.c pipeline on Linux with a fake Avcap2 (tests/fake_avcap.c):
# 35 s stream, audio "busy" (silence) for the first 6 s, and the caller restarts the
# MediaMTX container around t=15 s to exercise reconnection. Pulls the stream back.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
T=/tmp/ptl-stream
URL="${E2E_URL:-rtmp://mediamtx:1935/live}"
KEY="${E2E_KEY:-pipeline}"
rm -rf "$T" && mkdir -p "$T"

ffmpeg -loglevel error -f lavfi -i testsrc2=size=1280x720:rate=60 -t 10 \
    -c:v libx264 -profile:v main -bf 0 -g 120 -keyint_min 120 -sc_threshold 0 \
    -x264-params slices=1:aud=1 -b:v 3000k -f h264 "$T/in.h264"
ffmpeg -loglevel error -f lavfi -i sine=frequency=440:sample_rate=48000 -t 10 \
    -ac 2 -c:a aac -b:a 128k -f adts "$T/in.aac"

gcc -std=c11 -D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O1 -I"$ROOT/src" \
    "$ROOT/tests/host_stream.c" "$ROOT/src/stream.c" "$ROOT/src/recorder.c" "$ROOT/tests/fake_avcap.c" "$ROOT/src/rtmp.c" \
    "$ROOT/src/flv.c" "$ROOT/src/amf.c" "$ROOT/src/h264.c" "$ROOT/tests/host_log.c" \
    -lpthread -o "$T/host_stream"

export PTL_FAKE_H264="$T/in.h264" PTL_FAKE_AAC="$T/in.aac" PTL_FAKE_AUDIO_BUSY_S=6 PTL_HOME_AT_S=26
"$T/host_stream" "$URL" "$KEY" 35 "$T/dump.flv" > "$T/stream.log" 2>&1 &
PID=$!
sleep 5
ffmpeg -loglevel error -rw_timeout 8000000 -i "$URL/$KEY" -t 6 -c copy -y "$T/pulled1.flv" || true
# the caller restarts MediaMTX around t=15 s; wait until the pipeline is live again
for i in $(seq 1 60); do grep -q "LIVE (connection #2)" "$T/stream.log" && break; sleep 0.5; done
sleep 4
ffmpeg -loglevel error -rw_timeout 15000000 -i "$URL/$KEY" -t 6 -c copy -y "$T/pulled2.flv" || true
wait $PID && RC=0 || RC=$?

grep -vE "^\[ *[0-9.]+\] \[rtmp\] (<- (Window|Set)|->)" "$T/stream.log" | tail -45
for f in "$T/dump.flv" "$T/pulled1.flv" "$T/pulled2.flv"; do
    echo "== $f"
    [ -s "$f" ] || { echo "missing"; continue; }
    ffprobe -v error -show_entries stream=codec_name,width,height,sample_rate -show_entries format=duration -of compact=p=0 "$f"
    # a capture gap (home switch) makes ffmpeg's null muxer warn about dts; not a decode error
    echo "decode errors: $(ffmpeg -v error -i "$f" -f null - 2>&1 | grep -vc 'non monotonically increasing dts to muxer')"
    ffmpeg -hide_banner -i "$f" -af volumedetect -vn -f null - 2>&1 | grep -E "max_volume" || true
done
echo "host_stream exit: $RC"
grep -q "no game: showing the whole screen" "$T/stream.log" && grep -q "game running: game only" "$T/stream.log" && echo "PASS home switch" || echo "FAIL home switch"

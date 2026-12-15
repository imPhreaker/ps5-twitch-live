#!/usr/bin/env bash
# Two destinations at once: the same stream goes to live/first and live/second (and a third
# run sends the second copy to a dead server: the first must be unaffected).
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
T=/tmp/ptl-dest2
rm -rf "$T" && mkdir -p "$T"
ffmpeg -loglevel error -f lavfi -i testsrc2=size=1280x720:rate=60 -t 10 -c:v libx264 -profile:v main -bf 0 \
    -g 120 -keyint_min 120 -sc_threshold 0 -x264-params slices=1:aud=1 -b:v 3000k -f h264 "$T/in.h264"
ffmpeg -loglevel error -f lavfi -i sine=frequency=440:sample_rate=48000 -t 10 -ac 2 -c:a aac -b:a 128k -f adts "$T/in.aac"
gcc -std=c11 -D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O1 -I"$ROOT/src" \
    "$ROOT/tests/host_stream.c" "$ROOT/src/stream.c" "$ROOT/src/recorder.c" "$ROOT/tests/fake_avcap.c" "$ROOT/src/rtmp.c" \
    "$ROOT/src/flv.c" "$ROOT/src/amf.c" "$ROOT/src/h264.c" "$ROOT/tests/host_log.c" -lpthread -o "$T/hs"
export PTL_FAKE_H264="$T/in.h264" PTL_FAKE_AAC="$T/in.aac"
fail=0
PTL_DEST2_URL=rtmp://mediamtx:1935/live PTL_DEST2_KEY=second "$T/hs" rtmp://mediamtx:1935/live first 16 > "$T/log" 2>&1 &
P=$!
sleep 5
ffmpeg -loglevel error -rw_timeout 8000000 -i rtmp://mediamtx:1935/live/first -t 5 -c copy -y "$T/first.flv" &
ffmpeg -loglevel error -rw_timeout 8000000 -i rtmp://mediamtx:1935/live/second -t 5 -c copy -y "$T/second.flv" || true
wait
for f in first second; do
    E=$(ffmpeg -v error -i "$T/$f.flv" -f null - 2>&1 | grep -vc "non monotonically" || true)
    S=$(ffprobe -v error -show_entries stream=codec_name -of csv=p=0 "$T/$f.flv" 2>/dev/null | tr '\n' ' ')
    echo "$f: streams [$S] decode errors $E"
    [[ "$S" == *h264* && "$S" == *aac* && "$E" == 0 ]] || fail=1
done
grep -E "destination 2|sender 2" "$T/log" | head -4
# dead second server: the first stays live
PTL_DEST2_URL=rtmp://mediamtx:1999/live PTL_DEST2_KEY=x "$T/hs" rtmp://mediamtx:1935/live alone 12 > "$T/log2" 2>&1 &
P=$!
sleep 4
ffmpeg -loglevel error -rw_timeout 8000000 -i rtmp://mediamtx:1935/live/alone -t 4 -c copy -y "$T/alone.flv" || true
wait $P || true
E=$(ffmpeg -v error -i "$T/alone.flv" -f null - 2>&1 | grep -vc "non monotonically" || true)
echo "primary with a dead second server: decode errors $E, rtmp2 failures: $(grep -c 'rtmp2\] connect failed' "$T/log2")"
[ "$E" = 0 ] && [ -s "$T/alone.flv" ] || fail=1
[ $fail = 0 ] && echo "DEST2 TEST PASSED" || { echo "DEST2 TEST FAILED"; tail -20 "$T/log"; exit 1; }

#!/usr/bin/env bash
# Capture loss in the middle of a live stream (like launching a game): the fake ReadVideo
# starts failing at t=8 s; the pipeline must reopen the capture, keep the RTMP connection,
# resend the AVC sequence header and keep one monotonic timeline.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
T=/tmp/ptl-recovery
URL="${E2E_URL:-rtmp://mediamtx:1935/live}"
rm -rf "$T" && mkdir -p "$T"
ffmpeg -loglevel error -f lavfi -i testsrc2=size=1280x720:rate=60 -t 10 -c:v libx264 -profile:v main -bf 0 \
    -g 120 -keyint_min 120 -sc_threshold 0 -x264-params slices=1:aud=1 -b:v 3000k -f h264 "$T/in.h264"
ffmpeg -loglevel error -f lavfi -i sine=frequency=440:sample_rate=48000 -t 10 -ac 2 -c:a aac -b:a 128k -f adts "$T/in.aac"
gcc -std=c11 -D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O1 -I"$ROOT/src" \
    "$ROOT/tests/host_stream.c" "$ROOT/src/stream.c" "$ROOT/src/recorder.c" "$ROOT/tests/fake_avcap.c" "$ROOT/src/rtmp.c" \
    "$ROOT/src/flv.c" "$ROOT/src/amf.c" "$ROOT/src/h264.c" "$ROOT/tests/host_log.c" -lpthread -o "$T/hs"
export PTL_FAKE_H264="$T/in.h264" PTL_FAKE_AAC="$T/in.aac" PTL_FAKE_VIDEO_FAIL_AT_S=8
# also record, with a small split size to exercise file splitting across the reopen
export PTL_RECORD_DIR="$T/vods" PTL_RECORD_SPLIT_MB=4
"$T/hs" "$URL" recovery 24 "$T/dump.flv" > "$T/log" 2>&1 &
P=$!
sleep 12
ffmpeg -loglevel error -rw_timeout 8000000 -i "$URL/recovery" -t 6 -c copy -y "$T/pulled.flv" || true
wait $P && RC=0 || RC=$?
grep -E "capture lost|reopen|sequence header|resumes|shifted|LIVE \(|connection|abandon" "$T/log" | head -20
fail=0
grep -q "capture reopened" "$T/log" || { echo "FAIL no reopen"; fail=1; }
grep -q "video resumes on a keyframe" "$T/log" || { echo "FAIL video did not resume"; fail=1; }
[ "$(grep -c 'LIVE (connection' "$T/log")" = 1 ] || { echo "FAIL RTMP reconnected (should stay connected)"; fail=1; }
NREC=$(ls "$T"/vods/*.flv 2>/dev/null | wc -l)
echo "recorded files: $NREC"; [ "$NREC" -ge 2 ] || { echo "FAIL recording did not split"; fail=1; }
for f in "$T/dump.flv" "$T/pulled.flv" "$T"/vods/*.flv; do
    # ffmpeg's null muxer warns about "non monotonically increasing dts" after the gap of a
    # capture reopen even though every frame timestamp increases; those lines are not
    # decode errors, so they are filtered and the frame timestamps are checked directly.
    E=$(ffmpeg -v error -i "$f" -f null - 2>&1 | grep -vc "non monotonically increasing dts to muxer" || true)
    PK=$(ffprobe -v error -select_streams v -show_entries packet=pts -of csv=p=0 "$f" | wc -l)
    FR=$(ffprobe -v error -count_frames -select_streams v -show_entries stream=nb_read_frames -of csv=p=0 "$f")
    BACK=$(ffprobe -v error -select_streams v -show_entries frame=pts -of csv=p=0 "$f" | awk 'NR>1 && $1<=p {n++} {p=$1} END {print n+0}')
    echo "$f: decode errors $E, video packets $PK decoded frames $FR, frame pts not increasing $BACK"
    [ "$E" = 0 ] && [ "$BACK" = 0 ] && [ "$PK" = "$FR" ] || fail=1
done
[ "$RC" = 0 ] || fail=1
[ $fail = 0 ] && echo "RECOVERY TEST PASSED" || { echo "RECOVERY TEST FAILED"; tail -30 "$T/log"; exit 1; }

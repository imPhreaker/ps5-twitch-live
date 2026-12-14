#!/usr/bin/env bash
# FLV muxer test (run inside the Docker build image). Media goes to /tmp.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
T="/tmp/ptl-flv-test"
rm -rf "$T" && mkdir -p "$T"

gcc -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O1 -I"$ROOT/src" \
    "$ROOT/src/flv.c" "$ROOT/src/amf.c" "$ROOT/src/h264.c" "$ROOT/tests/host_log.c" \
    "$ROOT/tests/test_flv.c" -o "$T/test_flv"

ffmpeg -loglevel error -f lavfi -i testsrc2=size=1280x720:rate=60 -t 6 \
    -c:v libx264 -profile:v main -bf 0 -g 120 -keyint_min 120 -sc_threshold 0 \
    -x264-params slices=1:aud=1 -f h264 "$T/in.h264"
ffmpeg -loglevel error -f lavfi -i sine=frequency=440:sample_rate=48000 -t 6 \
    -c:a aac -ac 2 -b:a 128k -f adts "$T/in.aac"

"$T/test_flv" "$T/in.h264" "$T/in.aac" "$T/out.flv"

fail=0
chk() { if [ "$2" = "$3" ]; then echo "ok   $1 ($2)"; else echo "FAIL $1: got '$2', want '$3'"; fail=1; fi; }

v=$(ffprobe -v error -select_streams v -show_entries stream=codec_name,width,height -of csv=p=0 "$T/out.flv")
chk video "$v" "h264,1280,720"
a=$(ffprobe -v error -select_streams a -show_entries stream=codec_name,sample_rate,channels -of csv=p=0 "$T/out.flv")
chk audio "$a" "aac,48000,2"

errs=$(ffmpeg -v error -i "$T/out.flv" -f null - 2>&1 || true)
chk "decode errors" "${errs:-none}" "none"

dur=$(ffprobe -v error -show_entries format=duration -of csv=p=0 "$T/out.flv")
if awk -v d="$dur" 'BEGIN{exit !(d>=5.8 && d<=6.3)}'; then echo "ok   duration ($dur)"; else echo "FAIL duration $dur"; fail=1; fi

keys=$(ffprobe -v error -select_streams v -show_frames -show_entries frame=key_frame,pts_time -of csv=p=0 "$T/out.flv" | awk -F, '$1==1' | wc -l)
chk keyframes "$keys" "3"
kt=$(ffprobe -v error -select_streams v -show_frames -show_entries frame=key_frame,pts_time -of csv=p=0 "$T/out.flv" | awk -F, '$1==1{printf "%.1f ", $2}')
echo "keyframe times: $kt"
chk "keyframe interval" "$kt" "0.0 2.0 4.0 "

[ $fail = 0 ] && echo "FLV TEST PASSED" || { echo "FLV TEST FAILED"; exit 1; }

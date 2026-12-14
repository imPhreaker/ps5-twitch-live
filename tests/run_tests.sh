#!/usr/bin/env bash
# Host-side tests (run inside the Docker build image: bash build.sh test).
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
T="/tmp/ptl-tests"
rm -rf "$T" && mkdir -p "$T"

gcc -std=c11 -Wall -Wextra -Werror -O1 -I"$ROOT/src" "$ROOT/tests/test_h264.c" "$ROOT/src/h264.c" -o "$T/test_h264"

gen() { # name size profile bframes gop frames
    ffmpeg -loglevel error -f lavfi -i "testsrc2=size=$2:rate=60" -frames:v "$6" \
        -c:v libx264 -profile:v "$3" -bf "$4" -g "$5" -keyint_min "$5" -sc_threshold 0 \
        -x264-params "slices=1" -f h264 "$T/$1.h264"
}

gen main_nob   1280x720  main 0 120 360   # 6 s @60, IDR every 2 s, no B-frames
gen high_b     1920x1080 high 2 120 240   # 4 s @60, B-frames
gen base_crop  1920x1080 baseline 0 60 90 # 1080 needs cropping (1088 coded)

fail=0
"$T/test_h264" "$T/main_nob.h264"  1280 720  77  0 3 || fail=1
"$T/test_h264" "$T/high_b.h264"    1920 1080 100 1 2 || fail=1
"$T/test_h264" "$T/base_crop.h264" 1920 1080 66  0 2 || fail=1
bash "$ROOT/tests/test_flv.sh" > /tmp/ptl-tests/flv.log 2>&1 && echo "test_flv: PASS" || { echo "test_flv: FAIL"; tail -20 /tmp/ptl-tests/flv.log; fail=1; }
[ $fail = 0 ] && echo "ALL TESTS PASSED" || { echo "SOME TESTS FAILED"; exit 1; }

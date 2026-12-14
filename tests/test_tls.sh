#!/usr/bin/env bash
# TLS checks on Linux (OpenSSL backend of src/tls.c). Needs internet for the Twitch check.
# With a "mediamtx-tls" container on the ptl-net network (started by build.sh e2e) it also
# pushes a full RTMPS stream and pulls it back.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
T=/tmp/ptl-tls
mkdir -p "$T"
CF="-std=c11 -D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L -D_GNU_SOURCE -Wall -Wextra -Werror -O1 -I$ROOT/src"
gcc $CF "$ROOT/tests/test_tls.c" "$ROOT/src/tls.c" "$ROOT/src/vault.c" "$ROOT/src/rtmp.c" "$ROOT/src/amf.c" \
    "$ROOT/tests/host_log.c" -lssl -lcrypto -lpthread -o "$T/test_tls"
fail=0
"$T/test_tls" vault "$T" || fail=1
# real Twitch ingest must verify with ONLY the embedded roots
"$T/test_tls" connect ingest.global-contribute.live-video.net 443 ok || fail=1
"$T/test_tls" connect use10.contribute.live-video.net 443 ok || fail=1
# a site that does not chain to Amazon/Starfield must be rejected
"$T/test_tls" connect www.google.com 443 reject || fail=1

if getent hosts mediamtx-tls >/dev/null 2>&1; then
    gcc $CF -DPTL_WITH_TLS "$ROOT/tests/host_push.c" "$ROOT/src/tls.c" "$ROOT/src/rtmp.c" "$ROOT/src/flv.c" \
        "$ROOT/src/amf.c" "$ROOT/src/h264.c" "$ROOT/tests/host_log.c" -lssl -lcrypto -lpthread -o "$T/host_push_tls"
    ffmpeg -loglevel error -y -f lavfi -i testsrc2=size=1280x720:rate=60 -t 8 -c:v libx264 -profile:v main -bf 0 \
        -g 120 -keyint_min 120 -sc_threshold 0 -x264-params slices=1:aud=1 -b:v 3000k -f h264 "$T/in.h264"
    ffmpeg -loglevel error -y -f lavfi -i sine=frequency=440:sample_rate=48000 -t 8 -ac 2 -c:a aac -b:a 128k -f adts "$T/in.aac"
    # without the test CA the self-signed server must be refused
    if "$T/host_push_tls" rtmps://mediamtx-tls:1936/live tlsno "$T/in.h264" "$T/in.aac" 60 > "$T/no_ca.log" 2>&1; then
        echo "FAIL rtmps accepted an untrusted certificate"; fail=1
    else
        grep -o "certificado do servidor rejeitado[^\"]*" "$T/no_ca.log" | head -1 | sed 's/^/PASS untrusted rtmps refused: /'
    fi
    PTL_TEST_CA=/certs/ca.crt "$T/host_push_tls" rtmps://mediamtx-tls:1936/live tls "$T/in.h264" "$T/in.aac" 60 > "$T/push.log" 2>&1 &
    P=$!
    sleep 2
    ffmpeg -loglevel error -rw_timeout 8000000 -i rtmp://mediamtx-tls:1935/live/tls -t 4 -c copy -y "$T/pulled.flv" || true
    wait $P && PR=0 || PR=$?
    grep -E "\[tls\] connected|publish started" "$T/push.log" || true
    ERRS=$(ffmpeg -v error -i "$T/pulled.flv" -f null - 2>&1 | wc -l)
    STREAMS=$(ffprobe -v error -show_entries stream=codec_name -of csv=p=0 "$T/pulled.flv" | tr '\n' ' ')
    if [ "$PR" = 0 ] && [ "$ERRS" = 0 ] && [[ "$STREAMS" == *h264* ]] && [[ "$STREAMS" == *aac* ]]; then
        echo "PASS rtmps push (streams: $STREAMS, decode errors 0)"
    else
        echo "FAIL rtmps push rc=$PR errors=$ERRS streams=$STREAMS"; tail -20 "$T/push.log"; fail=1
    fi
else
    echo "SKIP rtmps push (no mediamtx-tls container)"
fi
[ $fail = 0 ] && echo "TLS TESTS PASSED" || { echo "TLS TESTS FAILED"; exit 1; }

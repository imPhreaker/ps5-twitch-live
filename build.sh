#!/usr/bin/env bash
# Build entry point (Git Bash on Windows or any Linux with Docker).
#   bash build.sh          -> out/ps5-twitch-live.elf
#   bash build.sh test     -> host-side unit tests (tests/)
#   bash build.sh e2e      -> RTMP tests against a throwaway MediaMTX container
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IMAGE="ps5-payload-build:v0.50"

docker image inspect "$IMAGE" >/dev/null 2>&1 || docker build -t "$IMAGE" "$ROOT/build-env"
SRC="$(cygpath -m "$ROOT" 2>/dev/null || echo "$ROOT")"
run() { MSYS_NO_PATHCONV=1 docker run --rm -v "$SRC:/work" -w /work "$IMAGE" "$@"; }

case "${1:-payload}" in
    payload) run bash src/build_payload.sh ;;
    test)    run bash tests/run_tests.sh ;;
    e2e)
        docker network create ptl-net >/dev/null 2>&1 || true
        docker rm -f mediamtx >/dev/null 2>&1 || true
        docker run -d --rm --name mediamtx --network ptl-net bluenviron/mediamtx:latest >/dev/null
        sleep 2
        trap 'docker stop mediamtx >/dev/null 2>&1 || true' EXIT
        net() { MSYS_NO_PATHCONV=1 docker run --rm --network ptl-net -v "$SRC:/work" -w /work "$IMAGE" "$@"; }
        net bash tests/test_rtmp.sh
        net bash tests/test_e2e.sh
        # pipeline test; the server is restarted ~20 s in to exercise reconnection
        ( sleep 20; docker restart -t 0 mediamtx >/dev/null ) &
        net bash tests/test_stream.sh
        wait
        net bash tests/test_recovery.sh
        net bash tests/test_dest2.sh
        MSYS_NO_PATHCONV=1 docker run --rm --cap-add NET_ADMIN --network ptl-net -v "$SRC:/work" -w /work "$IMAGE" bash tests/test_adaptive.sh
        # RTMPS: test CA + server certificate for "mediamtx-tls", MediaMTX with RTMPS on 1936
        docker volume create ptl-certs >/dev/null
        MSYS_NO_PATHCONV=1 docker run --rm -v ptl-certs:/certs "$IMAGE" bash -c '
            cd /certs && rm -f * &&
            openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj "/CN=ptl test CA" -keyout ca.key -out ca.crt 2>/dev/null &&
            openssl req -newkey rsa:2048 -nodes -subj "/CN=mediamtx-tls" -keyout server.key -out server.csr 2>/dev/null &&
            printf "subjectAltName=DNS:mediamtx-tls\n" > ext.cnf &&
            openssl x509 -req -in server.csr -CA ca.crt -CAkey ca.key -CAcreateserial -days 2 -extfile ext.cnf -out server.crt 2>/dev/null &&
            chmod 644 *'
        docker rm -f mediamtx-tls >/dev/null 2>&1 || true
        MSYS_NO_PATHCONV=1 docker run -d --rm --name mediamtx-tls --network ptl-net -v ptl-certs:/certs:ro \
            -e MTX_RTMPENCRYPTION=optional -e MTX_RTMPSADDRESS=:1936 \
            -e MTX_RTMPSERVERKEY=/certs/server.key -e MTX_RTMPSERVERCERT=/certs/server.crt \
            bluenviron/mediamtx:latest >/dev/null
        trap 'docker stop mediamtx mediamtx-tls >/dev/null 2>&1 || true' EXIT
        sleep 2
        MSYS_NO_PATHCONV=1 docker run --rm --network ptl-net -v ptl-certs:/certs:ro -v "$SRC:/work" -w /work "$IMAGE" bash tests/test_tls.sh
        MSYS_NO_PATHCONV=1 docker run --rm -v "$SRC:/work" -w /work "$IMAGE" bash tests/test_http.sh
        MSYS_NO_PATHCONV=1 docker run --rm -v "$SRC:/work" -w /work "$IMAGE" bash tests/test_twitch.sh ;;
    *) echo "usage: bash build.sh [payload|test|e2e]" >&2; exit 2 ;;
esac

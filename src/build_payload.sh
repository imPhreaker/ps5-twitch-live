#!/usr/bin/env bash
# Builds out/ps5-twitch-live.elf. Runs inside the Docker build image (see ../build.sh).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
OUT="$ROOT/out"
BUILD="/tmp/ps5-twitch-live-build"

export PS5_PAYLOAD_SDK="${PS5_PAYLOAD_SDK:-/opt/ps5-payload-sdk}"
CC="$PS5_PAYLOAD_SDK/bin/prospero-clang"

rm -rf "$BUILD"
mkdir -p "$OUT" "$BUILD"

GIT_SHA="$(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo dev)"
if [ -n "$(git -C "$ROOT" status --porcelain -- src 2>/dev/null)" ]; then GIT_SHA="$GIT_SHA-dirty"; fi
CFLAGS="-Wall -Wextra -O2 -DPTL_GIT_SHA=\"$GIT_SHA\" -I$HERE"

OBJS=()
bash "$ROOT/web/embed.sh"
for f in main capture_test stream control http tls vault game recorder https ingest twitch mic log avcap h264 amf flv rtmp; do
    "$CC" $CFLAGS -c "$HERE/$f.c" -o "$BUILD/$f.o"
    OBJS+=("$BUILD/$f.o")
done

"$CC" "${OBJS[@]}" -lpthread -lkernel_sys -o "$OUT/ps5-twitch-live.elf"
strip --strip-debug "$OUT/ps5-twitch-live.elf"
echo "OK -> out/ps5-twitch-live.elf ($(stat -c %s "$OUT/ps5-twitch-live.elf") bytes, $GIT_SHA)"

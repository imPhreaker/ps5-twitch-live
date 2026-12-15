#!/usr/bin/env bash
# Twitch module against tests/mock_twitch.py (local http://127.0.0.1:18200). Runs in the build image.
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
T=/tmp/ptl-twitch
mkdir -p "$T"
CF="-std=c11 -D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L -D_GNU_SOURCE -Wall -Wextra -Werror -O1 -I$ROOT/src"
gcc $CF "$ROOT/tests/test_twitch.c" "$ROOT/src/twitch.c" "$ROOT/src/https.c" "$ROOT/src/vault.c" "$ROOT/src/tls.c" \
    "$ROOT/src/rtmp.c" "$ROOT/src/amf.c" "$ROOT/tests/host_log.c" -lssl -lcrypto -lpthread -o "$T/test_twitch" || exit 1
fail=0
BASE=http://127.0.0.1:18200
LOG="$T/mock.log"

run() { # name mode mockflags...
    local name=$1 mode=$2; shift 2
    python3 "$ROOT/tests/mock_twitch.py" 18200 "$LOG" "$@" > "$T/mock.out" 2>&1 &
    local mp=$!
    sleep 1
    echo "== $name"
    "$T/test_twitch" "$mode" "$T/vault.bin" "$BASE" > "$T/$name.out" 2>&1 || fail=1
    grep -E "^(PASS|FAIL|TWITCH)" "$T/$name.out"
    kill $mp 2>/dev/null; wait $mp 2>/dev/null
    # secrets must never reach the program output
    if grep -Eq "at-one|at-two|rt-one|rt-two|dc-secret" "$T/$name.out"; then echo "FAIL token leaked to stdout ($name)"; fail=1
    else echo "PASS no token in stdout ($name)"; fi
}
expect() { # name pattern
    if grep -Eq "$2" "$LOG"; then echo "PASS mock saw: $1"; else echo "FAIL mock did not see: $1 ($2)"; cat "$LOG"; fail=1; fi
}

run full full
expect "device poll x3" "poll=3"
expect "validate" "GET validate tok=1"
expect "games lookup" "GET games name=Grand Theft Auto VI found=1 tok=1"
expect "PATCH game_id 5555" "PATCH channels broadcaster=4242 game_id=5555 tok=1 -> 204"
expect "search fallback" "GET search name=Jogo Inexistente first=1 found=1"
expect "PATCH game_id 7777" "game_id=7777 .* 204"
[ "$(grep -c 'game_id=5555' "$LOG")" = 1 ] && echo "PASS same name did not PATCH twice" || { echo "FAIL duplicate PATCH"; fail=1; }

run refresh cat --401-first
expect "401 first" "401 tok=revoked"
expect "refresh" "grant=refresh_token ok=1"
expect "retry with new token" "PATCH channels broadcaster=4242 game_id=5555 tok=2 -> 204"

run reauth reauth --401-first --refresh-fail
expect "refresh refused" "grant=refresh_token ok=0"

[ $fail = 0 ] && echo "TWITCH TESTS PASSED" || { echo "TWITCH TESTS FAILED"; exit 1; }

#!/usr/bin/env bash
# Builds src/http.c against tests/fake_control.c and exercises every route.
# Runs inside the ps5-payload-build image (needs gcc and python3).
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

bash web/embed.sh
gcc -std=c11 -D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O1 -pthread \
    src/http.c tests/fake_control.c tests/host_log.c tests/host_http.c -Isrc -o /tmp/host_http

PORT=18099
export PTL_FAKE_KEYFILE=/tmp/ptl_fake_key.txt
rm -f "$PTL_FAKE_KEYFILE"
/tmp/host_http $PORT >/tmp/host_http.log 2>&1 &
PID=$!
trap 'kill $PID 2>/dev/null || true' EXIT
sleep 0.5

python3 - "$PORT" "$PTL_FAKE_KEYFILE" <<'PY'
import sys, json, socket, urllib.request, urllib.error, urllib.parse
port, keyfile = sys.argv[1], sys.argv[2]
base = "http://127.0.0.1:%s" % port
fails = []
def check(name, cond):
    print(("PASS " if cond else "FAIL ") + name)
    if not cond: fails.append(name)
def req(path, method="GET", data=None, hdr=None):
    h = dict(hdr or {})
    r = urllib.request.Request(base + path, data=data, method=method, headers=h)
    try:
        with urllib.request.urlopen(r, timeout=5) as f:
            return f.status, f.read(), dict(f.headers)
    except urllib.error.HTTPError as e:
        return e.code, e.read(), dict(e.headers)
PTL = {"X-PTL": "1", "Content-Type": "application/x-www-form-urlencoded"}
def status(): return json.loads(req("/api/status")[1].decode())

responses = []
c, b, h = req("/"); responses.append(b)
check("GET / 200 contains PS5", c == 200 and b"PS5" in b)
# a hidden invalid field (step/min mismatch) silently blocked "Salvar" in 1.1.0-rc2
check("panel form has novalidate", b'<form id="form" autocomplete="off" novalidate>' in b)
check("GET / content-type html", h.get("Content-Type", "").startswith("text/html"))
check("security headers", h.get("Cache-Control") == "no-store" and h.get("X-Content-Type-Options") == "nosniff"
      and h.get("Connection") == "close" and not any(k.lower().startswith("access-control") for k in h))
c, b, h = req("/api/status"); responses.append(b)
st = json.loads(b.decode())
check("status parses, key_set false", c == 200 and st["key_set"] is False and st["state_name"] == "idle")
check("status string escaping", st["version"] == 'fake-test "1"')

body = urllib.parse.urlencode({"url": "rtmps://example.com/app", "key": "", "preset": "720p60",
                               "video_kbps": 4500, "audio_kbps": 160, "full_screen": 1, "autostart": 0}).encode()
c, b, _ = req("/api/settings", "POST", body, {"Content-Type": PTL["Content-Type"]})
check("POST settings without X-PTL -> 403", c == 403)
c, b, _ = req("/api/settings", "POST", body, PTL)
check("POST settings ok", c == 200 and json.loads(b.decode()) == {"ok": True})
st = status()
check("settings applied", st["settings"]["preset"] == "720p60" and st["settings"]["audio_kbps"] == 160
      and st["settings"]["full_screen"] is True and st["settings"]["autostart"] is False)
c, b, _ = req("/api/settings", "POST", urllib.parse.urlencode({"url": "http://x", "key": ""}).encode(), PTL)
j = json.loads(b.decode())
check("invalid url -> ok:false + error", c == 200 and j["ok"] is False and "URL" in j["error"])
c, b, _ = req("/api/settings", "POST", b"url=%zz&key=", PTL)
check("malformed percent -> 400", c == 400)
for k, t in (("target_kbps", int), ("adaptations", int), ("capture_restarts", int), ("pad_state", int),
             ("pad_state_name", str), ("pad_msg", str), ("game_running", bool), ("game_id", str), ("game_title", str)):
    check("status." + k + " type", type(st[k]) is t)
for k, t in (("autostart_game", bool), ("adaptive", bool), ("shortcut", bool),
             ("shortcut_mask", int), ("shortcut_ms", int)):
    check("settings." + k + " type", type(st["settings"][k]) is t)
for k, t in (("showing_home", bool), ("recording", bool), ("record_file", str), ("record_bytes", int),
             ("record_free_mb", int), ("record_error", str)):
    check("status." + k + " type", type(st[k]) is t)
for k, t in (("home_when_idle", bool), ("record", bool), ("record_dir", str),
             ("record_split_mb", int), ("record_min_free_mb", int)):
    check("settings." + k + " type", type(st["settings"][k]) is t)
check("record defaults", st["settings"]["record"] is False and st["settings"]["record_split_mb"] == 3800
      and st["settings"]["record_min_free_mb"] == 2048)
check("record_error escaped", st["record_error"] == 'Sem espa\u00e7o "x"')
check("pad off by default", st["pad_state_name"] == "off" and st["game_running"] is False)

MASK = 0x800 | 0x200 | 0x10
body = urllib.parse.urlencode({"url": "rtmps://example.com/app", "key": "", "adaptive": 0, "autostart_game": 1,
                               "shortcut": 1, "shortcut_mask": MASK, "shortcut_ms": 1500}).encode()
c, b, _ = req("/api/settings", "POST", body, PTL)
st = status()
check("new settings round-trip", c == 200 and st["settings"]["shortcut_mask"] == MASK
      and st["settings"]["shortcut_ms"] == 1500 and st["settings"]["adaptive"] is False
      and st["settings"]["autostart_game"] is True and st["settings"]["shortcut"] is True)
check("old settings kept when fields omitted", st["settings"]["preset"] == "720p60" and st["settings"]["audio_kbps"] == 160)
check("pad active + escaped msg", st["pad_state_name"] == "active" and st["pad_msg"] == 'teste "pad"')
c, b, _ = req("/api/settings", "POST", b"shortcut_mask=abc", PTL)
check("bad shortcut_mask -> 400", c == 400)

RD = "/mnt/usb0/Lives PS5 \u00e7"
body = urllib.parse.urlencode({"home_when_idle": 1, "record": 1, "record_dir": RD,
                               "record_split_mb": 1234, "record_min_free_mb": 999}).encode()
c, b, _ = req("/api/settings", "POST", body, PTL)
st = status()
check("record settings round-trip", c == 200 and json.loads(b.decode())["ok"] is True
      and st["settings"]["record"] is True and st["settings"]["home_when_idle"] is True
      and st["settings"]["record_dir"] == RD and st["settings"]["record_split_mb"] == 1234
      and st["settings"]["record_min_free_mb"] == 999)
check("recording status + file", st["recording"] is True and st["record_file"].startswith(RD + "/"))
c, b, _ = req("/api/settings", "POST", urllib.parse.urlencode({"record": 0}).encode(), PTL)
st = status()
check("record_dir kept when omitted", st["settings"]["record"] is False and st["settings"]["record_dir"] == RD)
c, b, _ = req("/api/settings", "POST", urllib.parse.urlencode({"record_dir": "/" + "a" * 191}).encode(), PTL)
check("record_dir too long (192) -> 400", c == 400)
c, b, _ = req("/api/settings", "POST", urllib.parse.urlencode({"record_dir": "/" + "a" * 190}).encode(), PTL)
check("record_dir 191 bytes ok", c == 200)
c, b, _ = req("/api/settings", "POST", b"record_split_mb=abc", PTL)
check("bad record_split_mb -> 400", c == 400)
c, b, h = req("/api/storage")
sj = json.loads(b.decode())
check("storage 200 json", c == 200 and h.get("Content-Type", "").startswith("application/json"))
check("storage shape", len(sj["volumes"]) == 3 and all(
    set(v) == {"path", "fs", "total_mb", "free_mb", "writable"} and type(v["total_mb"]) is int
    and type(v["free_mb"]) is int and type(v["writable"]) is bool and type(v["path"]) is str
    for v in sj["volumes"]))
check("storage read-only + msdosfs", [v["writable"] for v in sj["volumes"]] == [True, True, False]
      and sj["volumes"][1]["fs"] == "msdosfs")
check("storage POST -> 404", req("/api/storage", "POST", b"", PTL)[0] == 404)

key = "live_123+ab%41&c d=e/\u00e7 z9k2"
body = ("url=rtmps%3A%2F%2Fexample.com%2Fapp&key=" + urllib.parse.quote_plus(key)).encode()
c, b, _ = req("/api/settings", "POST", body, PTL)
check("save key ok", c == 200 and json.loads(b.decode())["ok"] is True)
st = status()
check("key_set true, hint = last 4", st["key_set"] is True and st["key_hint"] == "****" + key[-4:])
check("key round-trips URL decoding", open(keyfile, "rb").read().decode("utf-8") == key)
for p in ("/", "/api/status", "/api/log"):
    responses.append(req(p)[1])
check("key never in GET responses", all(key.encode() not in r and b"live_123" not in r for r in responses))

c, b, _ = req("/api/start", "POST", b"", PTL)
check("start ok", c == 200 and json.loads(b.decode())["ok"] is True)
check("state live", status()["state_name"] == "live")
lst = status()
check("live game fields", lst["game_running"] is True and lst["game_id"] == "PPSA01234" and lst["game_title"] == "Astro \"Bot\" \u00e7" and lst["target_kbps"] > 0)
c, b, _ = req("/api/start", "POST", b"", PTL)
check("second start -> ok:false", json.loads(b.decode())["ok"] is False)
c, b, _ = req("/api/stop", "POST", b"", PTL)
check("stop ok", c == 200 and json.loads(b.decode())["ok"] is True)
check("state idle", status()["state_name"] == "idle")
c, b, _ = req("/api/stop", "POST", b"", {})
check("stop without X-PTL -> 403", c == 403)
c, b, _ = req("/api/key/clear", "POST", b"", PTL)
check("key clear", c == 200 and status()["key_set"] is False)

c, b, h = req("/api/log")
check("log text", c == 200 and b"fake log line" in b and h.get("Content-Type", "").startswith("text/plain"))
check("unknown path 404", req("/nope")[0] == 404 and req("/nope", "POST", b"", PTL)[0] == 404)
check("OPTIONS 405", req("/api/start", "OPTIONS")[0] == 405)

def raw(data, shut=False):
    s = socket.create_connection(("127.0.0.1", int(port)), timeout=5)
    try:
        s.sendall(data)
    except OSError:
        pass
    out = b""
    try:
        while True:
            d = s.recv(4096)
            if not d: break
            out += d
    except OSError:
        pass
    s.close()
    return out
big = b"POST /api/settings HTTP/1.1\r\nHost: x\r\nX-PTL: 1\r\nContent-Length: 40000\r\n\r\n" + b"a" * 20000
check("oversized body -> 413", raw(big).startswith(b"HTTP/1.1 413"))
check("oversized headers -> 413", raw(b"GET / HTTP/1.1\r\nX: " + b"a" * 20000).startswith(b"HTTP/1.1 413"))
check("lowercase header accepted", raw(b"POST /api/stop HTTP/1.1\r\nx-ptl: 1\r\nContent-Length: 0\r\n\r\n").startswith(b"HTTP/1.1 200"))

c, b, _ = req("/api/quit", "POST", b"", {})
check("quit without X-PTL -> 403", c == 403)
c, b, _ = req("/api/quit", "POST", b"", PTL)
check("quit with X-PTL -> ok:true", c == 200 and json.loads(b.decode()) == {"ok": True})

print("%d failure(s)" % len(fails))
sys.exit(1 if fails else 0)
PY
for i in $(seq 1 40); do kill -0 $PID 2>/dev/null || break; sleep 0.05; done
if kill -0 $PID 2>/dev/null; then echo "FAIL server did not exit after quit"; exit 1; fi
echo "PASS server exited after quit"
echo "test_http: OK"

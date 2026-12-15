#!/usr/bin/env bash
# Builds src/http.c against tests/fake_control.c and exercises every route.
# Runs inside the ps5-payload-build image (needs gcc and python3).
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

bash web/embed.sh
gcc -std=c11 -D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L -D_GNU_SOURCE -Wall -Wextra -Werror -O1 -pthread \
    src/http.c src/tls.c src/rtmp.c src/amf.c tests/fake_control.c tests/host_log.c tests/host_http.c -Isrc -lssl -lcrypto \
    -o /tmp/host_http

PORT=18099
export PTL_FAKE_KEYFILE=/tmp/ptl_fake_key.txt
export PTL_FAKE_KEY2FILE=/tmp/ptl_fake_key2.txt
rm -f "$PTL_FAKE_KEYFILE" "$PTL_FAKE_KEY2FILE"
/tmp/host_http $PORT >/tmp/host_http.log 2>&1 &
PID=$!
trap 'kill $PID 2>/dev/null || true' EXIT
sleep 0.5

python3 - "$PORT" "$PTL_FAKE_KEYFILE" "$PTL_FAKE_KEY2FILE" <<'PY'
import sys, json, socket, urllib.request, urllib.error, urllib.parse
port, keyfile, key2file = sys.argv[1], sys.argv[2], sys.argv[3]
import time, re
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
def status(cookie=None): return json.loads(req("/api/status", hdr={"Cookie": cookie} if cookie else None)[1].decode())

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

# ---- 1.2 fields ----
for k, t in (("dest2_state", int), ("dest2_sent_kbps", int), ("dest2_reconnects", int), ("dest2_error", str),
             ("key2_set", bool), ("key2_hint", str), ("twitch_state", int), ("twitch_login", str),
             ("twitch_user_code", str), ("twitch_verify_url", str), ("twitch_msg", str),
             ("password_set", bool), ("mic_state", int), ("mic_msg", str)):
    check("status." + k + " type", type(st[k]) is t)
for k, t in (("dest2", bool), ("dest2_url", str), ("twitch_auto", bool), ("twitch_client_id", str)):
    check("settings." + k + " type", type(st["settings"][k]) is t)
check("1.2 defaults off", st["settings"]["dest2"] is False and st["key2_set"] is False and st["twitch_state"] == 0
      and st["password_set"] is False and st["mic_state"] == 0 and st["dest2_state"] == 0)
c, b, _ = req("/api/twitch/connect", "POST", b"", PTL)
check("twitch connect without client id -> ok:false", c == 200 and json.loads(b.decode())["ok"] is False
      and "Client ID" in json.loads(b.decode())["error"])
body = urllib.parse.urlencode({"dest2": 1, "dest2_url": "rtmp://live2.example.com/app", "twitch_auto": 1,
                               "twitch_client_id": "abc123clientid"}).encode()
c, b, _ = req("/api/settings", "POST", body, PTL)
st = status()
check("1.2 settings round-trip", c == 200 and st["settings"]["dest2"] is True
      and st["settings"]["dest2_url"] == "rtmp://live2.example.com/app" and st["settings"]["twitch_auto"] is True
      and st["settings"]["twitch_client_id"] == "abc123clientid")
check("1.2 settings: other fields kept", st["settings"]["preset"] == "720p60" and st["settings"]["audio_kbps"] == 160)
check("dest2_error escaped", st["dest2_error"] == 'Erro "d2" \u00e7')
c, b, _ = req("/api/settings", "POST", urllib.parse.urlencode({"dest2": 0, "twitch_auto": 0}).encode(), PTL)
st = status()
check("1.2 flags off, strings kept", st["settings"]["dest2"] is False and st["settings"]["twitch_auto"] is False
      and st["settings"]["dest2_url"] == "rtmp://live2.example.com/app" and st["settings"]["twitch_client_id"] == "abc123clientid")
c, b, _ = req("/api/settings", "POST", urllib.parse.urlencode({"twitch_client_id": "x" * 64}).encode(), PTL)
check("client id too long (64) -> 400", c == 400)
c, b, _ = req("/api/settings", "POST", urllib.parse.urlencode({"dest2_url": "r" * 256}).encode(), PTL)
check("dest2_url too long (256) -> 400", c == 400)

# second key
key2 = "sec2_k&y+%41 \u00e7 q7w9"
c, b, _ = req("/api/key2", "POST", urllib.parse.urlencode({"key": key2}).encode(), {"Content-Type": PTL["Content-Type"]})
check("key2 without X-PTL -> 403", c == 403)
c, b, _ = req("/api/key2", "POST", urllib.parse.urlencode({"key": key2}).encode(), PTL)
check("key2 set ok, not echoed", c == 200 and json.loads(b.decode()) == {"ok": True} and key2.encode() not in b)
st = status()
check("key2_set + hint", st["key2_set"] is True and st["key2_hint"] == "****" + key2[-4:])
check("key2 round-trips decoding", open(key2file, "rb").read().decode("utf-8") == key2)
r2 = [req(p)[1] for p in ("/", "/api/status", "/api/log", "/api/ingests")]
check("key2 never in GET responses", all(key2.encode() not in r and b"sec2_k" not in r for r in r2))
check("key2 missing field -> 400", req("/api/key2", "POST", b"", PTL)[0] == 400)
c, b, _ = req("/api/key2", "POST", b"key=", PTL)
check("key2 empty deletes", c == 200 and json.loads(b.decode())["ok"] is True and status()["key2_set"] is False
      and status()["key2_hint"] == "")

# ingests
c, b, h = req("/api/ingests")
ij = json.loads(b.decode())
check("ingests 200 json", c == 200 and h.get("Content-Type", "").startswith("application/json"))
check("ingests shape", len(ij["ingests"]) == 3 and all(set(i) == {"name", "url", "rtt_ms"} and type(i["name"]) is str
      and type(i["url"]) is str and type(i["rtt_ms"]) is int for i in ij["ingests"]))
check("ingests values", ij["ingests"][0]["rtt_ms"] == 23 and ij["ingests"][2]["rtt_ms"] == -1
      and ij["ingests"][2]["name"] == 'Asia: "Tokyo" \u00e7' and ij["ingests"][0]["url"].startswith("rtmps://"))
check("ingests POST -> 404", req("/api/ingests", "POST", b"", PTL)[0] == 404)

# twitch connect flow
c, b, _ = req("/api/twitch/connect", "POST", b"", {})
check("twitch connect without X-PTL -> 403", c == 403)
c, b, _ = req("/api/twitch/connect", "POST", b"", PTL)
check("twitch connect ok", c == 200 and json.loads(b.decode())["ok"] is True)
st = status()
check("twitch waiting for code", st["twitch_state"] == 1 and st["twitch_user_code"] == "ABCD1234"
      and st["twitch_verify_url"].startswith("https://") and st["twitch_login"] == "")
st = status()
check("twitch connected", st["twitch_state"] == 2 and st["twitch_login"] == "fake" and st["twitch_user_code"] == ""
      and st["twitch_msg"] == 'Categoria: "Astro"')
c, b, _ = req("/api/twitch/disconnect", "POST", b"", PTL)
check("twitch disconnect", c == 200 and json.loads(b.decode())["ok"] is True and status()["twitch_state"] == 0
      and status()["twitch_login"] == "")
check("twitch disconnect without X-PTL -> 403", req("/api/twitch/disconnect", "POST", b"", {})[0] == 403)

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
c, b, _ = req("/api/settings", "POST", urllib.parse.urlencode({"dest2": 1}).encode(), PTL)
lst = status()
check("dest2 live status", lst["dest2_state"] == 3 and lst["dest2_sent_kbps"] == 1500 and lst["dest2_reconnects"] == 2)
c, b, _ = req("/api/mic_probe", "POST", b"", PTL)
check("mic probe while live -> ok:false", c == 200 and json.loads(b.decode())["ok"] is False
      and "live" in json.loads(b.decode())["error"])
c, b, _ = req("/api/stop", "POST", b"", PTL)
check("stop ok", c == 200 and json.loads(b.decode())["ok"] is True)
check("state idle", status()["state_name"] == "idle")
check("mic probe without X-PTL -> 403", req("/api/mic_probe", "POST", b"", {})[0] == 403)
c, b, _ = req("/api/mic_probe", "POST", b"", PTL)
st = status()
check("mic probe ok + result", c == 200 and json.loads(b.decode())["ok"] is True and st["mic_state"] == 2
      and st["mic_msg"] == 'Microfone "ok" \u00e7')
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


# ---- optional panel password ----
def post(path, data, cookie=None, ptl=True):
    h = dict(PTL) if ptl else {"Content-Type": PTL["Content-Type"]}
    if cookie: h["Cookie"] = cookie
    return req(path, "POST", urllib.parse.urlencode(data).encode(), h)
def ck(h):
    sc = h.get("Set-Cookie", "")
    m = re.match(r"ptl_s=([0-9a-f]{32});", sc)
    return ("ptl_s=" + m.group(1)) if m else None
c, b, _ = post("/api/login", {"password": "whatever"})
check("login with no password set -> ok", c == 200 and json.loads(b.decode())["ok"] is True)
c, b, _ = post("/api/password", {"password": "abc"})
check("password too short -> ok:false", c == 200 and json.loads(b.decode())["ok"] is False and status()["password_set"] is False)
check("password missing field -> 400", req("/api/password", "POST", b"", PTL)[0] == 400)
c, b, h = post("/api/password", {"password": "hunter22"})
c0 = ck(h)
check("set password ok + session cookie", c == 200 and json.loads(b.decode())["ok"] is True and c0 is not None
      and b"hunter22" not in b)
c, b, h = req("/api/status")
check("status without cookie -> 401 login", c == 401 and json.loads(b.decode()) == {"ok": False, "login": True}
      and h.get("Content-Type", "").startswith("application/json"))
check("GET / still open", req("/")[0] == 200)
check("other GET routes need login", all(req(p)[0] == 401 for p in ("/api/log", "/api/log/prev", "/api/storage", "/api/ingests")))
check("POST routes need login", all(post(p, {})[0] == 401 for p in ("/api/start", "/api/stop", "/api/settings", "/api/key2",
      "/api/key/clear", "/api/twitch/connect", "/api/mic_probe", "/api/quit", "/api/logout", "/api/password")))
check("status with first cookie -> 200", req("/api/status", hdr={"Cookie": c0})[0] == 200 and status(c0)["password_set"] is True)
check("password never in status/GET /", all(b"hunter22" not in req(p, hdr={"Cookie": c0})[1] for p in ("/", "/api/status", "/api/log")))
c, b, h = post("/api/login", {"password": "wrong"}, ptl=False)
check("login without X-PTL -> 403 (CSRF)", c == 403)
c, b, h = post("/api/login", {"password": "wrong"})
j = json.loads(b.decode())
check("login wrong -> 401 ok:false, no cookie", c == 401 and j["ok"] is False and "login" not in j and "Set-Cookie" not in h)
for i in range(4): post("/api/login", {"password": "wrong%d" % i})
t0 = time.time(); c, b, h = post("/api/login", {"password": "wrong-again"}); dt = time.time() - t0
check("6th failure is delayed >= 1 s", c == 401 and dt >= 0.9)
c, b, h = post("/api/login", {"password": "hunter22"})
c1 = ck(h)
sc = h.get("Set-Cookie", "")
check("login right -> cookie", c == 200 and json.loads(b.decode())["ok"] is True and c1 is not None and c1 != c0)
check("cookie attributes", all(a in sc for a in ("HttpOnly", "SameSite=Strict", "Path=/", "Max-Age=2592000")))
t0 = time.time(); post("/api/login", {"password": "wrong"}); dt = time.time() - t0
check("failure counter reset by success", dt < 0.5)
check("status with cookie -> 200", req("/api/status", hdr={"Cookie": c1})[0] == 200)
check("other cookie parts ignored", req("/api/status", hdr={"Cookie": "a=1; " + c1 + "; z=2"})[0] == 200)
check("unknown token -> 401", req("/api/status", hdr={"Cookie": "ptl_s=" + "a" * 32})[0] == 401)
check("short/garbage token -> 401", req("/api/status", hdr={"Cookie": c1[:-1]})[0] == 401
      and req("/api/status", hdr={"Cookie": c1 + "0"})[0] == 401 and req("/api/status", hdr={"Cookie": "xptl_s=" + c1[6:]})[0] == 401)
# change the password: the current session survives, the old password stops working
c, b, h = post("/api/password", {"password": "newpass1"})
check("change password without cookie -> 401", c == 401)
c, b, h = post("/api/password", {"password": "newpass1"}, c1)
check("change password ok", c == 200 and json.loads(b.decode())["ok"] is True)
check("current session kept after change", req("/api/status", hdr={"Cookie": c1})[0] == 200)
check("other sessions ended after change", req("/api/status", hdr={"Cookie": c0})[0] == 401)
check("old password rejected", post("/api/login", {"password": "hunter22"})[0] == 401)
c, b, h = post("/api/login", {"password": "newpass1"})
c2 = ck(h)
check("new password accepted", c == 200 and c2 is not None)
# logout
c, b, h = post("/api/logout", {}, c2)
check("logout ok + cookie cleared", c == 200 and json.loads(b.decode())["ok"] is True and "Max-Age=0" in h.get("Set-Cookie", ""))
check("session dead after logout", req("/api/status", hdr={"Cookie": c2})[0] == 401)
# at most 8 sessions: the oldest is evicted
cks = []
for i in range(9):
    cks.append(ck(post("/api/login", {"password": "newpass1"})[2]))
check("9 logins -> 9 distinct cookies", None not in cks and len(set(cks)) == 9)
check("oldest session evicted", req("/api/status", hdr={"Cookie": cks[0]})[0] == 401
      and all(req("/api/status", hdr={"Cookie": x})[0] == 200 for x in cks[1:]))
# remove the password
c, b, h = post("/api/password", {"password": ""}, cks[-1])
check("remove password ok", c == 200 and json.loads(b.decode())["ok"] is True)
st = status()
check("open again without cookie", st["password_set"] is False and req("/api/log")[0] == 200)
c, b, _ = post("/api/password", {"password": "hunter22"})
c3 = ck(_)
check("set again from open state gives a cookie", c == 200 and c3 is not None and status(c3)["password_set"] is True)
c, b, _ = post("/api/password", {"password": ""}, c3)
check("removed again", c == 200 and status()["password_set"] is False)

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

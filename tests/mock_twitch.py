#!/usr/bin/env python3
"""Mock of the Twitch endpoints used by src/twitch.c (id.twitch.tv + api.twitch.tv in one server).
usage: mock_twitch.py PORT LOGFILE [--401-first] [--refresh-fail]
  --401-first    the first helix request answers 401 (and revokes access token 1) -> exercises refresh
  --refresh-fail refresh requests are refused (400 Invalid refresh token)
The log has one line per request (tokens are logged as tok=1/tok=2/tok=bad, never the value)."""
import json
import sys
import threading
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

PORT = int(sys.argv[1])
LOG = sys.argv[2]
FLAGS = set(sys.argv[3:])
CLIENT = "testclientid"
AT = {"at-one-0123456789abcdef": "1", "at-two-0123456789abcdef": "2"}
RT = {"1": "rt-one-0123456789abcdefghijklmnopqrstuvwxyz", "2": "rt-two-0123456789abcdefghijklmnopqrstuvwxyz"}
DEVICE_CODE = "dc-secret-0123456789abcdef"
GAMES = {"Grand Theft Auto VI": "5555"}
SEARCH = {"Jogo Inexistente": "7777"}

lock = threading.Lock()
state = {"polls": 0, "revoked": set(), "helix_seen": 0, "rt_valid": RT["1"]}


def log(line):
    with lock, open(LOG, "a") as f:
        f.write(line + "\n")


class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"

    def log_message(self, *a):
        pass

    def send_json(self, code, obj):
        b = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def body(self):
        n = int(self.headers.get("Content-Length") or 0)
        return self.rfile.read(n).decode() if n else ""

    def token_label(self, scheme):
        h = self.headers.get("Authorization", "")
        if not h.startswith(scheme + " "):
            return "bad"
        t = AT.get(h[len(scheme) + 1:])
        return t if t and t not in state["revoked"] else "bad"

    def helix_auth(self):
        """True if the request may proceed; otherwise a 401 was sent."""
        with lock:
            state["helix_seen"] += 1
            first = state["helix_seen"] == 1
            if first and "--401-first" in FLAGS:
                state["revoked"].add("1")
                tok = "revoked"
            else:
                tok = None
        if tok is None:
            tok = self.token_label("Bearer")
        if tok == "bad" or tok == "revoked" or self.headers.get("Client-Id") != CLIENT:
            log("%s %s -> 401 tok=%s" % (self.command, self.path.split("?")[0], tok))
            self.send_json(401, {"status": 401, "message": "Invalid OAuth token"})
            return None
        return tok

    def do_POST(self):
        form = urllib.parse.parse_qs(self.body())
        f = lambda k: (form.get(k) or [""])[0]
        if self.path == "/oauth2/device":
            ok = f("client_id") == CLIENT and f("scopes") == "channel:manage:broadcast"
            log("POST device ok=%d" % ok)
            if not ok:
                return self.send_json(400, {"status": 400, "message": "invalid client"})
            return self.send_json(200, {"device_code": DEVICE_CODE, "expires_in": 1800, "interval": 1,
                                        "user_code": "ABCD1234",
                                        "verification_uri": "https://www.twitch.tv/activate?public=true"})
        if self.path == "/oauth2/token":
            g = f("grant_type")
            if g == "urn:ietf:params:oauth:grant-type:device_code":
                good = f("device_code") == DEVICE_CODE and f("client_id") == CLIENT
                with lock:
                    state["polls"] += 1
                    n = state["polls"]
                log("POST token grant=device_code poll=%d" % n)
                if not good:
                    return self.send_json(400, {"status": 400, "message": "invalid device code"})
                if n <= 2:
                    return self.send_json(400, {"status": 400, "message": "authorization_pending"})
                return self.send_json(200, {"access_token": "at-one-0123456789abcdef", "expires_in": 14400,
                                            "refresh_token": RT["1"], "scope": ["channel:manage:broadcast"],
                                            "token_type": "bearer"})
            if g == "refresh_token":
                with lock:
                    good = f("refresh_token") == state["rt_valid"] and f("client_id") == CLIENT \
                        and "--refresh-fail" not in FLAGS
                    if good:
                        state["rt_valid"] = RT["2"]
                log("POST token grant=refresh_token ok=%d" % good)
                if not good:
                    return self.send_json(400, {"status": 400, "message": "Invalid refresh token"})
                return self.send_json(200, {"access_token": "at-two-0123456789abcdef", "expires_in": 14400,
                                            "refresh_token": RT["2"], "scope": ["channel:manage:broadcast"],
                                            "token_type": "bearer"})
        self.send_json(404, {"status": 404, "message": "not found"})

    def do_GET(self):
        u = urllib.parse.urlparse(self.path)
        q = urllib.parse.parse_qs(u.query)
        if u.path == "/oauth2/validate":
            tok = self.token_label("OAuth")
            log("GET validate tok=%s" % tok)
            if tok == "bad":
                return self.send_json(401, {"status": 401, "message": "invalid access token"})
            return self.send_json(200, {"client_id": CLIENT, "login": "testuser", "scopes": [],
                                        "user_id": "4242", "expires_in": 14000})
        if u.path in ("/helix/games", "/helix/search/categories"):
            tok = self.helix_auth()
            if tok is None:
                return
            if u.path == "/helix/games":
                name = (q.get("name") or [""])[0]
                gid = GAMES.get(name)
                log("GET games name=%s found=%d tok=%s" % (name, gid is not None, tok))
                data = [{"id": gid, "name": name, "box_art_url": "x", "igdb_id": "1"}] if gid else []
            else:
                name = (q.get("query") or [""])[0]
                gid = SEARCH.get(name)
                log("GET search name=%s first=%s found=%d tok=%s" % (name, (q.get("first") or [""])[0],
                                                                    gid is not None, tok))
                data = [{"id": gid, "name": name, "box_art_url": "x"}] if gid else []
            return self.send_json(200, {"data": data})
        self.send_json(404, {"status": 404, "message": "not found"})

    def do_PATCH(self):
        u = urllib.parse.urlparse(self.path)
        body = self.body()
        if u.path == "/helix/channels":
            tok = self.helix_auth()
            if tok is None:
                return
            bid = (urllib.parse.parse_qs(u.query).get("broadcaster_id") or [""])[0]
            try:
                gid = json.loads(body).get("game_id")
            except Exception:
                gid = None
            ok = bid == "4242" and gid is not None
            log("PATCH channels broadcaster=%s game_id=%s tok=%s -> %d" % (bid, gid, tok, 204 if ok else 400))
            if not ok:
                return self.send_json(400, {"status": 400, "message": "bad request"})
            self.send_response(204)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        self.send_json(404, {"status": 404, "message": "not found"})


if __name__ == "__main__":
    open(LOG, "w").close()
    ThreadingHTTPServer(("127.0.0.1", PORT), H).serve_forever()

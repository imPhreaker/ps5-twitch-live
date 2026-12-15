/* HTTP server for the web control panel. One request per connection, handled inline.
 * Talks to the streaming core only through control.h. Never logs the stream key. */
#include "http.h"

#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#include "control.h"
#include "log.h"
#include "tls.h"
#include "web_panel.h"

#define MAX_REQ (16 * 1024)
#define LOG_TAIL (256 * 1024)
#define MAX_SESS 8
#define TOK_LEN 32 /* hex chars of a session token (16 random bytes) */
#define MAX_INGESTS 64

#ifdef MSG_NOSIGNAL
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0
#endif

static int g_quit_after;

static void wipe(void *p, size_t n) {
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
}

/* ---------- output ---------- */

static int send_all(int fd, const char *p, size_t n) {
    while (n) {
        ssize_t w = send(fd, p, n, SEND_FLAGS);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static const char *reason(int code) {
    switch (code) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Payload Too Large";
    default: return "Error";
    }
}

static void respond_h(int fd, int code, const char *ctype, const char *body, size_t len,
                      const char *extra) {
    char hdr[640];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %zu\r\n"
                     "Connection: close\r\n"
                     "Cache-Control: no-store\r\n"
                     "X-Content-Type-Options: nosniff\r\n"
                     "%s%s"
                     "\r\n",
                     code, reason(code), ctype, len, code == 405 ? "Allow: GET, POST\r\n" : "",
                     extra ? extra : "");
    if (n < 0 || (size_t)n >= sizeof(hdr)) return;
    if (send_all(fd, hdr, (size_t)n) < 0) return;
    if (len) send_all(fd, body, len);
}

static void respond(int fd, int code, const char *ctype, const char *body, size_t len) {
    respond_h(fd, code, ctype, body, len, NULL);
}

static void respond_text(int fd, int code, const char *msg) {
    respond(fd, code, "text/plain; charset=utf-8", msg, strlen(msg));
}

/* ---------- JSON builder ---------- */

typedef struct {
    char *p;
    size_t cap, len;
} jb_t;

static void jb_raw(jb_t *j, const char *s) {
    size_t n = strlen(s);
    if (j->len + n + 1 > j->cap) n = j->cap > j->len + 1 ? j->cap - j->len - 1 : 0;
    memcpy(j->p + j->len, s, n);
    j->len += n;
    j->p[j->len] = 0;
}

static void jb_fmt(jb_t *j, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void jb_fmt(jb_t *j, const char *fmt, ...) {
    char tmp[320];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    jb_raw(j, tmp);
}

static void jb_str(jb_t *j, const char *s) {
    jb_raw(j, "\"");
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        char tmp[8];
        switch (c) {
        case '"': jb_raw(j, "\\\""); break;
        case '\\': jb_raw(j, "\\\\"); break;
        case '\n': jb_raw(j, "\\n"); break;
        case '\r': jb_raw(j, "\\r"); break;
        case '\t': jb_raw(j, "\\t"); break;
        default:
            if (c < 0x20) {
                snprintf(tmp, sizeof(tmp), "\\u%04x", c);
                jb_raw(j, tmp);
            } else {
                tmp[0] = (char)c;
                tmp[1] = 0;
                jb_raw(j, tmp);
            }
        }
    }
    jb_raw(j, "\"");
}

static const char *state_name(int s) {
    switch (s) {
    case PTL_IDLE: return "idle";
    case PTL_STARTING: return "starting";
    case PTL_CONNECTING: return "connecting";
    case PTL_LIVE: return "live";
    case PTL_RECONNECTING: return "reconnecting";
    case PTL_ERROR: return "error";
    default: return "idle";
    }
}

/* pre: a status snapshot the caller already took for this request, or NULL to take one. */
static void send_status(int fd, const ptl_status_t *pre) {
    ptl_status_t st;
    if (pre) {
        st = *pre;
    } else {
        memset(&st, 0, sizeof(st));
        ctl_get_status(&st);
    }
    static char buf[12288];
    jb_t j = {buf, sizeof(buf), 0};
    buf[0] = 0;
    jb_fmt(&j, "{\"state\":%d,\"state_name\":", st.state);
    jb_str(&j, state_name(st.state));
    jb_raw(&j, ",\"last_error\":");
    jb_str(&j, st.last_error);
    jb_fmt(&j, ",\"live_seconds\":%llu,\"video_kbps\":%u,\"sent_kbps\":%u,\"fps\":%u,\"audio_mode\":%d",
           (unsigned long long)st.live_seconds, (unsigned)st.video_kbps, (unsigned)st.sent_kbps,
           (unsigned)st.fps, st.audio_mode);
    jb_fmt(&j, ",\"reconnects\":%llu,\"overloads\":%llu,\"dropped\":%llu,\"queue_ms\":%u",
           (unsigned long long)st.reconnects, (unsigned long long)st.overloads,
           (unsigned long long)st.dropped, (unsigned)st.queue_ms);
    jb_fmt(&j, ",\"tls\":%s,\"tls_verified\":%s,\"key_set\":%s,\"key_hint\":", st.tls ? "true" : "false",
           st.tls_verified ? "true" : "false", st.key_set ? "true" : "false");
    jb_str(&j, st.key_hint);
    jb_fmt(&j, ",\"target_kbps\":%u,\"adaptations\":%u,\"capture_restarts\":%u,\"game_running\":%s",
           (unsigned)st.target_kbps, (unsigned)st.adaptations, (unsigned)st.capture_restarts,
           st.game_running ? "true" : "false");
    jb_raw(&j, ",\"game_id\":");
    jb_str(&j, st.game_id);
    jb_raw(&j, ",\"game_title\":");
    jb_str(&j, st.game_title);
    jb_fmt(&j, ",\"pad_state\":%d,\"pad_state_name\":", st.pad_state);
    jb_str(&j, st.pad_state == 1 ? "active" : (st.pad_state == 2 ? "unavailable" : "off"));
    jb_raw(&j, ",\"pad_msg\":");
    jb_str(&j, st.pad_msg);
    jb_fmt(&j, ",\"showing_home\":%s,\"recording\":%s,\"record_file\":", st.showing_home ? "true" : "false",
           st.recording ? "true" : "false");
    jb_str(&j, st.record_file);
    jb_fmt(&j, ",\"record_bytes\":%llu,\"record_free_mb\":%llu,\"record_error\":",
           (unsigned long long)st.record_bytes, (unsigned long long)st.record_free_mb);
    jb_str(&j, st.record_error);
    jb_fmt(&j, ",\"dest2_state\":%d,\"dest2_sent_kbps\":%u,\"dest2_reconnects\":%llu,\"dest2_error\":",
           st.dest2_state, (unsigned)st.dest2_sent_kbps, (unsigned long long)st.dest2_reconnects);
    jb_str(&j, st.dest2_error);
    jb_fmt(&j, ",\"key2_set\":%s,\"key2_hint\":", st.key2_set ? "true" : "false");
    jb_str(&j, st.key2_hint);
    jb_fmt(&j, ",\"twitch_state\":%d,\"twitch_login\":", st.twitch_state);
    jb_str(&j, st.twitch_login);
    jb_raw(&j, ",\"twitch_user_code\":");
    jb_str(&j, st.twitch_user_code);
    jb_raw(&j, ",\"twitch_verify_url\":");
    jb_str(&j, st.twitch_verify_url);
    jb_raw(&j, ",\"twitch_msg\":");
    jb_str(&j, st.twitch_msg);
    jb_fmt(&j, ",\"password_set\":%s,\"mic_state\":%d,\"mic_msg\":", st.password_set ? "true" : "false",
           st.mic_state);
    jb_str(&j, st.mic_msg);
    jb_raw(&j, ",\"settings\":{\"url\":");
    jb_str(&j, st.settings.url);
    jb_raw(&j, ",\"preset\":");
    jb_str(&j, st.settings.preset);
    jb_fmt(&j, ",\"video_kbps\":%u,\"audio_kbps\":%u,\"full_screen\":%s,\"autostart\":%s",
           (unsigned)st.settings.video_kbps, (unsigned)st.settings.audio_kbps,
           st.settings.full_screen ? "true" : "false", st.settings.autostart ? "true" : "false");
    jb_fmt(&j, ",\"autostart_game\":%s,\"adaptive\":%s,\"shortcut\":%s,\"shortcut_mask\":%u,\"shortcut_ms\":%u,\"home_when_idle\":%s,\"record\":%s,\"record_dir\":",
           st.settings.autostart_game ? "true" : "false", st.settings.adaptive ? "true" : "false",
           st.settings.shortcut ? "true" : "false", (unsigned)st.settings.shortcut_mask,
           (unsigned)st.settings.shortcut_ms, st.settings.home_when_idle ? "true" : "false",
           st.settings.record ? "true" : "false");
    jb_str(&j, st.settings.record_dir);
    jb_fmt(&j, ",\"record_split_mb\":%u,\"record_min_free_mb\":%u,\"dest2\":%s,\"dest2_url\":",
           (unsigned)st.settings.record_split_mb, (unsigned)st.settings.record_min_free_mb,
           st.settings.dest2 ? "true" : "false");
    jb_str(&j, st.settings.dest2_url);
    jb_fmt(&j, ",\"twitch_auto\":%s,\"twitch_client_id\":", st.settings.twitch_auto ? "true" : "false");
    jb_str(&j, st.settings.twitch_client_id);
    jb_raw(&j, "},\"version\":");
    jb_str(&j, st.version);
    jb_raw(&j, "}");
    respond(fd, 200, "application/json; charset=utf-8", buf, j.len);
}

static void send_storage(int fd) {
    ptl_volume_t vols[32];
    memset(vols, 0, sizeof(vols));
    int n = ctl_list_storage(vols, 32);
    if (n < 0) n = 0;
    if (n > 32) n = 32;
    char buf[8192];
    jb_t j = {buf, sizeof(buf), 0};
    buf[0] = 0;
    jb_raw(&j, "{\"volumes\":[");
    for (int i = 0; i < n; i++) {
        if (i) jb_raw(&j, ",");
        jb_raw(&j, "{\"path\":");
        jb_str(&j, vols[i].path);
        jb_raw(&j, ",\"fs\":");
        jb_str(&j, vols[i].fs);
        jb_fmt(&j, ",\"total_mb\":%llu,\"free_mb\":%llu,\"writable\":%s}",
               (unsigned long long)vols[i].total_mb, (unsigned long long)vols[i].free_mb,
               vols[i].writable ? "true" : "false");
    }
    jb_raw(&j, "]}");
    respond(fd, 200, "application/json; charset=utf-8", buf, j.len);
}

static void send_result_h(int fd, int rc, const char *err, const char *extra) {
    char buf[1024];
    jb_t j = {buf, sizeof(buf), 0};
    buf[0] = 0;
    if (rc >= 0) {
        jb_raw(&j, "{\"ok\":true}");
    } else {
        jb_raw(&j, "{\"ok\":false,\"error\":");
        jb_str(&j, err && err[0] ? err : "Erro desconhecido.");
        jb_raw(&j, "}");
    }
    respond_h(fd, 200, "application/json; charset=utf-8", buf, j.len, extra);
}

static void send_result(int fd, int rc, const char *err) { send_result_h(fd, rc, err, NULL); }

static void send_ingests(int fd) {
    static ptl_ingest_t ing[MAX_INGESTS];
    static char buf[32768];
    memset(ing, 0, sizeof(ing));
    int n = ctl_list_ingests(ing, MAX_INGESTS);
    if (n < 0) n = 0;
    if (n > MAX_INGESTS) n = MAX_INGESTS;
    jb_t j = {buf, sizeof(buf), 0};
    buf[0] = 0;
    jb_raw(&j, "{\"ingests\":[");
    for (int i = 0; i < n; i++) {
        if (i) jb_raw(&j, ",");
        jb_raw(&j, "{\"name\":");
        jb_str(&j, ing[i].name);
        jb_raw(&j, ",\"url\":");
        jb_str(&j, ing[i].url);
        jb_fmt(&j, ",\"rtt_ms\":%d}", ing[i].rtt_ms);
    }
    jb_raw(&j, "]}");
    respond(fd, 200, "application/json; charset=utf-8", buf, j.len);
}

/* ---------- request parsing ---------- */

static int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

/* Finds header `name` (lowercase, with colon) in the header block; returns pointer to its value. */
static const char *header_get(const char *hdrs, const char *end, const char *name) {
    size_t nl = strlen(name);
    const char *p = hdrs;
    while (p < end) {
        const char *eol = memchr(p, '\n', (size_t)(end - p));
        if (!eol) eol = end;
        if ((size_t)(eol - p) > nl) {
            size_t i = 0;
            while (i < nl && lc((unsigned char)p[i]) == name[i]) i++;
            if (i == nl) {
                const char *v = p + nl;
                while (v < eol && (*v == ' ' || *v == '\t')) v++;
                return v;
            }
        }
        p = eol + 1;
    }
    return NULL;
}

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Decodes the value of `name` from an urlencoded body. Returns 1 found, 0 absent, -1 too long/bad. */
static int form_get(const char *body, size_t blen, const char *name, char *out, size_t cap) {
    size_t nl = strlen(name);
    size_t i = 0;
    while (i <= blen) {
        size_t e = i;
        while (e < blen && body[e] != '&') e++;
        if (e - i > nl && memcmp(body + i, name, nl) == 0 && body[i + nl] == '=') {
            size_t o = 0;
            for (size_t k = i + nl + 1; k < e; k++) {
                char c = body[k];
                if (c == '+') {
                    c = ' ';
                } else if (c == '%') {
                    int h1, h2;
                    if (k + 2 >= e) return -1;
                    h1 = hexval((unsigned char)body[k + 1]);
                    h2 = hexval((unsigned char)body[k + 2]);
                    if (h1 < 0 || h2 < 0) return -1;
                    c = (char)(h1 * 16 + h2);
                    k += 2;
                }
                if (o + 1 >= cap) {
                    wipe(out, cap);
                    return -1;
                }
                out[o++] = c;
            }
            out[o] = 0;
            return 1;
        }
        i = e + 1;
    }
    out[0] = 0;
    return 0;
}

static int parse_uint(const char *s, uint32_t *out) {
    if (!*s) return -1;
    uint64_t v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return -1;
        v = v * 10 + (uint64_t)(*s - '0');
        if (v > 1000000) return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

/* ---------- sessions (optional panel password) ---------- */

static struct {
    char tok[TOK_LEN + 1];
    int used;
    unsigned long seq;
} g_sess[MAX_SESS];
static unsigned long g_sess_seq;
static unsigned g_login_fails;

static int ct_eq(const char *a, const char *b, size_t n) {
    unsigned char d = 0;
    for (size_t i = 0; i < n; i++) d |= (unsigned char)(a[i] ^ b[i]);
    return d == 0;
}

/* Index of the session with this token, or -1. Compares against every slot (no early exit). */
static int sess_find(const char *tok) {
    int found = -1;
    for (int i = 0; i < MAX_SESS; i++) {
        int eq = ct_eq(g_sess[i].tok, tok, TOK_LEN);
        if (eq && g_sess[i].used) found = i;
    }
    return found;
}

/* Creates a session (evicting the oldest when full); tok gets TOK_LEN hex chars. 0 or -1. */
static int sess_new(char *tok) {
    uint8_t rnd[TOK_LEN / 2];
    static const char hx[] = "0123456789abcdef";
    if (crypto_random(rnd, sizeof(rnd)) != 0) return -1;
    for (size_t i = 0; i < sizeof(rnd); i++) {
        tok[2 * i] = hx[rnd[i] >> 4];
        tok[2 * i + 1] = hx[rnd[i] & 15];
    }
    tok[TOK_LEN] = 0;
    wipe(rnd, sizeof(rnd));
    int slot = -1;
    for (int i = 0; i < MAX_SESS; i++) {
        if (!g_sess[i].used) { slot = i; break; }
        if (slot < 0 || g_sess[i].seq < g_sess[slot].seq) slot = i;
    }
    memcpy(g_sess[slot].tok, tok, TOK_LEN + 1);
    g_sess[slot].used = 1;
    g_sess[slot].seq = ++g_sess_seq;
    return 0;
}

static void sess_clear_except(int keep) {
    for (int i = 0; i < MAX_SESS; i++) {
        if (i == keep) continue;
        wipe(&g_sess[i], sizeof(g_sess[i]));
    }
}

/* Reads the ptl_s cookie of the request; returns the session index or -1. */
static int sess_from_req(const char *hdrs, const char *end) {
    const char *v = header_get(hdrs, end, "cookie:");
    if (!v) return -1;
    const char *eol = memchr(v, '\n', (size_t)(end - v));
    if (!eol) eol = end;
    for (const char *p = v; p + 6 + TOK_LEN <= eol; p++) {
        if (memcmp(p, "ptl_s=", 6) != 0) continue;
        if (p != v && p[-1] != ' ' && p[-1] != ';') continue;
        char tok[TOK_LEN + 1];
        int ok = 1;
        for (int i = 0; i < TOK_LEN; i++) {
            if (hexval((unsigned char)p[6 + i]) < 0) { ok = 0; break; }
            tok[i] = p[6 + i];
        }
        tok[TOK_LEN] = 0;
        const char *after = p + 6 + TOK_LEN;
        if (ok && after < eol && hexval((unsigned char)*after) >= 0) ok = 0;
        if (ok) return sess_find(tok);
    }
    return -1;
}

static void cookie_hdr(char *out, size_t cap, const char *tok) {
    snprintf(out, cap, "Set-Cookie: ptl_s=%s; HttpOnly; SameSite=Strict; Path=/; Max-Age=%d\r\n", tok,
             tok[0] ? 2592000 : 0);
}

static int password_is_set(ptl_status_t *st) {
    memset(st, 0, sizeof(*st));
    ctl_get_status(st);
    return st->password_set ? 1 : 0;
}

/* ---------- routes ---------- */

static void send_bad_request(int fd) {
    const char *m = "{\"ok\":false,\"error\":\"Requisi\\u00e7\\u00e3o inv\\u00e1lida.\"}";
    respond(fd, 400, "application/json; charset=utf-8", m, strlen(m));
}

static void route_settings(int fd, const char *body, size_t blen) {
    ptl_status_t st;
    memset(&st, 0, sizeof(st));
    ctl_get_status(&st);
    ptl_settings_t s = st.settings;
    char key[512];
    char tmp[300];
    char err[200] = "";
    int bad = 0, rc;
    key[0] = 0;

    char nurl[sizeof(s.url)], npre[sizeof(s.preset)];
    int r = form_get(body, blen, "url", nurl, sizeof(nurl));
    if (r < 0) bad = 1;
    if (r == 1) memcpy(s.url, nurl, sizeof(s.url));
    r = form_get(body, blen, "preset", npre, sizeof(npre));
    if (r < 0) bad = 1;
    if (r == 1) memcpy(s.preset, npre, sizeof(s.preset));
    r = form_get(body, blen, "video_kbps", tmp, sizeof(tmp));
    if (r < 0 || (r == 1 && parse_uint(tmp, &s.video_kbps) < 0)) bad = 1;
    r = form_get(body, blen, "audio_kbps", tmp, sizeof(tmp));
    if (r < 0 || (r == 1 && parse_uint(tmp, &s.audio_kbps) < 0)) bad = 1;
    r = form_get(body, blen, "full_screen", tmp, sizeof(tmp));
    if (r < 0) bad = 1;
    if (r == 1) s.full_screen = (tmp[0] == '1' || tmp[0] == 't' || tmp[0] == 'o') ? 1 : 0;
    r = form_get(body, blen, "autostart", tmp, sizeof(tmp));
    if (r < 0) bad = 1;
    if (r == 1) s.autostart = (tmp[0] == '1' || tmp[0] == 't' || tmp[0] == 'o') ? 1 : 0;
    r = form_get(body, blen, "autostart_game", tmp, sizeof(tmp));
    if (r < 0) bad = 1;
    if (r == 1) s.autostart_game = (tmp[0] == '1' || tmp[0] == 't' || tmp[0] == 'o') ? 1 : 0;
    r = form_get(body, blen, "adaptive", tmp, sizeof(tmp));
    if (r < 0) bad = 1;
    if (r == 1) s.adaptive = (tmp[0] == '1' || tmp[0] == 't' || tmp[0] == 'o') ? 1 : 0;
    r = form_get(body, blen, "shortcut", tmp, sizeof(tmp));
    if (r < 0) bad = 1;
    if (r == 1) s.shortcut = (tmp[0] == '1' || tmp[0] == 't' || tmp[0] == 'o') ? 1 : 0;
    r = form_get(body, blen, "shortcut_mask", tmp, sizeof(tmp));
    if (r < 0 || (r == 1 && parse_uint(tmp, &s.shortcut_mask) < 0)) bad = 1;
    r = form_get(body, blen, "shortcut_ms", tmp, sizeof(tmp));
    if (r < 0 || (r == 1 && parse_uint(tmp, &s.shortcut_ms) < 0)) bad = 1;
    r = form_get(body, blen, "home_when_idle", tmp, sizeof(tmp));
    if (r < 0) bad = 1;
    if (r == 1) s.home_when_idle = (tmp[0] == '1' || tmp[0] == 't' || tmp[0] == 'o') ? 1 : 0;
    r = form_get(body, blen, "record", tmp, sizeof(tmp));
    if (r < 0) bad = 1;
    if (r == 1) s.record = (tmp[0] == '1' || tmp[0] == 't' || tmp[0] == 'o') ? 1 : 0;
    char ndir[sizeof(s.record_dir)];
    r = form_get(body, blen, "record_dir", ndir, sizeof(ndir));
    if (r < 0) bad = 1;
    if (r == 1) memcpy(s.record_dir, ndir, sizeof(s.record_dir));
    r = form_get(body, blen, "record_split_mb", tmp, sizeof(tmp));
    if (r < 0 || (r == 1 && parse_uint(tmp, &s.record_split_mb) < 0)) bad = 1;
    r = form_get(body, blen, "record_min_free_mb", tmp, sizeof(tmp));
    if (r < 0 || (r == 1 && parse_uint(tmp, &s.record_min_free_mb) < 0)) bad = 1;
    r = form_get(body, blen, "dest2", tmp, sizeof(tmp));
    if (r < 0) bad = 1;
    if (r == 1) s.dest2 = (tmp[0] == '1' || tmp[0] == 't' || tmp[0] == 'o') ? 1 : 0;
    char nd2[sizeof(s.dest2_url)];
    r = form_get(body, blen, "dest2_url", nd2, sizeof(nd2));
    if (r < 0) bad = 1;
    if (r == 1) memcpy(s.dest2_url, nd2, sizeof(s.dest2_url));
    r = form_get(body, blen, "twitch_auto", tmp, sizeof(tmp));
    if (r < 0) bad = 1;
    if (r == 1) s.twitch_auto = (tmp[0] == '1' || tmp[0] == 't' || tmp[0] == 'o') ? 1 : 0;
    char ncid[sizeof(s.twitch_client_id)];
    r = form_get(body, blen, "twitch_client_id", ncid, sizeof(ncid));
    if (r < 0) bad = 1;
    if (r == 1) memcpy(s.twitch_client_id, ncid, sizeof(s.twitch_client_id));
    r = form_get(body, blen, "key", key, sizeof(key));
    if (r < 0) bad = 1;

    if (bad) {
        wipe(key, sizeof(key));
        send_bad_request(fd);
        return;
    }
    rc = ctl_save(&s, key[0] ? key : NULL, err, sizeof(err));
    wipe(key, sizeof(key));
    plog("[http] settings saved rc=%d", rc);
    send_result(fd, rc, err);
}

static void route_key2(int fd, const char *body, size_t blen) {
    char key[512];
    char err[200] = "";
    int r = form_get(body, blen, "key", key, sizeof(key));
    if (r != 1) {
        wipe(key, sizeof(key));
        send_bad_request(fd);
        return;
    }
    int rc = ctl_set_key2(key[0] ? key : NULL, err, sizeof(err));
    wipe(key, sizeof(key));
    plog("[http] key2 %s rc=%d", r == 1 && rc >= 0 ? "updated" : "update failed", rc);
    send_result(fd, rc, err);
}

static void route_login(int fd, const char *body, size_t blen) {
    char pw[128];
    int r = form_get(body, blen, "password", pw, sizeof(pw));
    if (r < 0) {
        wipe(pw, sizeof(pw));
        send_bad_request(fd);
        return;
    }
    ptl_status_t pst;
    if (!password_is_set(&pst)) {
        wipe(pw, sizeof(pw));
        send_result(fd, 0, "");
        return;
    }
    int good = r == 1 && pw[0] && ctl_password_check(pw) == 1;
    wipe(pw, sizeof(pw));
    if (good) {
        char tok[TOK_LEN + 1], ck[160];
        g_login_fails = 0;
        if (sess_new(tok) < 0) {
            send_result(fd, -1, "Falha ao criar a sess\xc3\xa3o.");
            return;
        }
        cookie_hdr(ck, sizeof(ck), tok);
        plog("[http] login ok");
        send_result_h(fd, 0, "", ck);
        return;
    }
    if (g_login_fails >= 5) sleep(1); /* brute-force brake */
    if (g_login_fails < 1000000) g_login_fails++;
    plog("[http] login failed (%u)", g_login_fails);
    const char *m = "{\"ok\":false,\"error\":\"Senha incorreta.\"}";
    respond(fd, 401, "application/json; charset=utf-8", m, strlen(m));
}

static void route_password(int fd, const char *body, size_t blen, int sidx) {
    char pw[128], err[200] = "", ck[160];
    int r = form_get(body, blen, "password", pw, sizeof(pw));
    if (r != 1) {
        wipe(pw, sizeof(pw));
        send_bad_request(fd);
        return;
    }
    int has = pw[0] != 0;
    int rc = ctl_password_set(pw, err, sizeof(err));
    wipe(pw, sizeof(pw));
    plog("[http] password %s rc=%d", has ? "set" : "removed", rc);
    if (rc < 0) {
        send_result(fd, rc, err);
        return;
    }
    if (!has) {
        sess_clear_except(-1);
        cookie_hdr(ck, sizeof(ck), "");
        send_result_h(fd, 0, "", ck);
    } else if (sidx >= 0) {
        sess_clear_except(sidx); /* other sessions end; the current one stays valid */
        send_result(fd, 0, "");
    } else {
        char tok[TOK_LEN + 1];
        sess_clear_except(-1);
        if (sess_new(tok) == 0) {
            cookie_hdr(ck, sizeof(ck), tok);
            send_result_h(fd, 0, "", ck);
        } else {
            send_result(fd, 0, "");
        }
    }
}

static void route_log(int fd, int prev) {
    char pbuf[300];
    const char *path = ctl_log_path();
    if (path && prev) { snprintf(pbuf, sizeof(pbuf), "%s.prev", path); path = pbuf; }
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (!f) {
        respond_text(fd, 404, "log nao encontrado\n");
        return;
    }
    long size = 0;
    if (fseek(f, 0, SEEK_END) == 0) size = ftell(f);
    if (size < 0) size = 0;
    long start = size > LOG_TAIL ? size - LOG_TAIL : 0;
    char *buf = (char *)malloc((size_t)(size - start) + 1);
    if (!buf || fseek(f, start, SEEK_SET) != 0) {
        free(buf);
        fclose(f);
        respond_text(fd, 404, "log nao encontrado\n");
        return;
    }
    size_t n = fread(buf, 1, (size_t)(size - start), f);
    fclose(f);
    respond(fd, 200, "text/plain; charset=utf-8", buf, n);
    free(buf);
}

static void handle(int fd) {
    static char req[MAX_REQ + 1];
    size_t got = 0;
    char *hend = NULL;
    int too_big = 0;

    while (!hend) {
        if (got >= MAX_REQ) {
            too_big = 1;
            break;
        }
        ssize_t n = recv(fd, req + got, MAX_REQ - got, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        got += (size_t)n;
        req[got] = 0;
        hend = strstr(req, "\r\n\r\n");
    }
    if (too_big) {
        respond_text(fd, 413, "pedido grande demais\n");
        return;
    }
    size_t hlen = (size_t)(hend - req) + 4;
    const char *hdr_end = req + hlen;

    /* request line */
    char method[8] = "", path[128] = "";
    {
        const char *p = req;
        size_t i = 0;
        while (*p && *p != ' ' && i < sizeof(method) - 1) method[i++] = *p++;
        method[i] = 0;
        if (*p != ' ') {
            respond_text(fd, 400, "pedido invalido\n");
            return;
        }
        p++;
        i = 0;
        while (*p && *p != ' ' && *p != '?' && *p != '\r' && i < sizeof(path) - 1) path[i++] = *p++;
        path[i] = 0;
    }

    if (strcmp(method, "OPTIONS") == 0) {
        respond_text(fd, 405, "metodo nao permitido\n");
        return;
    }
    int is_post = strcmp(method, "POST") == 0;
    if (!is_post && strcmp(method, "GET") != 0) {
        respond_text(fd, 405, "metodo nao permitido\n");
        return;
    }

    size_t clen = 0;
    if (is_post) {
        const char *ptl = header_get(req, hdr_end, "x-ptl:");
        if (!ptl || ptl[0] != '1') {
            respond_text(fd, 403, "proibido\n");
            return;
        }
        const char *cl = header_get(req, hdr_end, "content-length:");
        if (cl) {
            unsigned long long v = 0;
            while (*cl >= '0' && *cl <= '9') {
                v = v * 10 + (unsigned)(*cl - '0');
                cl++;
                if (v > 10000000ULL) break;
            }
            clen = (size_t)v;
        }
        if (clen > MAX_REQ - (hlen < MAX_REQ ? hlen : MAX_REQ)) {
            respond_text(fd, 413, "pedido grande demais\n");
            return;
        }
        while (got < hlen + clen) {
            ssize_t n = recv(fd, req + got, hlen + clen - got, 0);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                respond_text(fd, 400, "pedido incompleto\n");
                return;
            }
            got += (size_t)n;
        }
        req[hlen + clen] = 0;
    }
    const char *body = req + hlen;

    /* optional panel password: everything but the page itself and the login needs a session */
    int sidx = -1;
    static ptl_status_t gst;
    int have_gst = 0;
    if (!(is_post ? strcmp(path, "/api/login") == 0 : strcmp(path, "/") == 0)) {
        have_gst = 1;
        if (password_is_set(&gst)) sidx = -2;
    }
    if (sidx == -2) {
        sidx = sess_from_req(req, hdr_end);
        if (sidx < 0) {
            const char *m = "{\"ok\":false,\"login\":true}";
            respond(fd, 401, "application/json; charset=utf-8", m, strlen(m));
            return;
        }
    }

    if (!is_post) {
        if (strcmp(path, "/") == 0) {
            respond(fd, 200, "text/html; charset=utf-8", WEB_PANEL_HTML, sizeof(WEB_PANEL_HTML) - 1);
        } else if (strcmp(path, "/api/status") == 0) {
            send_status(fd, have_gst ? &gst : NULL);
        } else if (strcmp(path, "/api/storage") == 0) {
            send_storage(fd);
        } else if (strcmp(path, "/api/ingests") == 0) {
            send_ingests(fd);
        } else if (strcmp(path, "/api/log") == 0) {
            route_log(fd, 0);
        } else if (strcmp(path, "/api/log/prev") == 0) {
            route_log(fd, 1);
        } else {
            respond_text(fd, 404, "nao encontrado\n");
        }
        return;
    }

    if (strcmp(path, "/api/settings") == 0) {
        route_settings(fd, body, clen);
    } else if (strcmp(path, "/api/key2") == 0) {
        route_key2(fd, body, clen);
    } else if (strcmp(path, "/api/login") == 0) {
        route_login(fd, body, clen);
    } else if (strcmp(path, "/api/logout") == 0) {
        char ck[160];
        if (sidx >= 0) wipe(&g_sess[sidx], sizeof(g_sess[sidx]));
        cookie_hdr(ck, sizeof(ck), "");
        send_result_h(fd, 0, "", ck);
    } else if (strcmp(path, "/api/password") == 0) {
        route_password(fd, body, clen, sidx);
    } else if (strcmp(path, "/api/twitch/connect") == 0) {
        char err[200] = "";
        int rc = ctl_twitch_connect(err, sizeof(err));
        plog("[http] twitch connect rc=%d", rc);
        send_result(fd, rc, err);
    } else if (strcmp(path, "/api/twitch/disconnect") == 0) {
        int rc = ctl_twitch_disconnect();
        plog("[http] twitch disconnect rc=%d", rc);
        send_result(fd, rc, "Nao foi possivel desconectar.");
    } else if (strcmp(path, "/api/mic_probe") == 0) {
        char err[200] = "";
        int rc = ctl_mic_probe(err, sizeof(err));
        plog("[http] mic probe rc=%d", rc);
        send_result(fd, rc, err);
    } else if (strcmp(path, "/api/key/clear") == 0) {
        int rc = ctl_clear_key();
        plog("[http] key cleared rc=%d", rc);
        send_result(fd, rc, "Nao foi possivel apagar a chave.");
    } else if (strcmp(path, "/api/start") == 0) {
        char err[200] = "";
        int rc = ctl_start(err, sizeof(err));
        plog("[http] start rc=%d", rc);
        send_result(fd, rc, err);
    } else if (strcmp(path, "/api/quit") == 0) {
        plog("[http] quit requested");
        send_result(fd, 0, "");
        g_quit_after = 1; /* ctl_quit() runs after the reply is sent and the socket closed */
    } else if (strcmp(path, "/api/stop") == 0) {
        int rc = ctl_stop();
        plog("[http] stop rc=%d", rc);
        send_result(fd, rc, "Nao foi possivel parar.");
    } else {
        respond_text(fd, 404, "nao encontrado\n");
    }
    wipe(req, got < sizeof(req) ? got : sizeof(req));
}

/* ---------- server ---------- */

static void drain_close(int fd) {
    shutdown(fd, SHUT_WR);
    char tmp[2048];
    struct timeval tv = {0, 200000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    for (int i = 0; i < 64; i++) {
        ssize_t n = recv(fd, tmp, sizeof(tmp), 0);
        if (n <= 0) break;
    }
    close(fd);
}

int http_listen(int first_port, int last_port, int *bound_port) {
    for (int port = first_port; port <= last_port; port++) {
        int ls = socket(AF_INET, SOCK_STREAM, 0);
        if (ls < 0) {
            plog("[http] socket: %s", strerror(errno));
            return -1;
        }
        int one = 1;
        setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        struct sockaddr_in a;
        memset(&a, 0, sizeof(a));
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        a.sin_port = htons((uint16_t)port);
        if (bind(ls, (struct sockaddr *)&a, sizeof(a)) == 0 && listen(ls, 8) == 0) {
            plog("[http] listening on port %d", port);
            if (bound_port) *bound_port = port;
            return ls;
        }
        plog("[http] port %d unavailable: %s", port, strerror(errno));
        close(ls);
    }
    return -1;
}

int http_loop(int ls, volatile int *stop) {
    int one = 1;
    while (!*stop) {
        struct pollfd pf = {ls, POLLIN, 0};
        int pr = poll(&pf, 1, 500);
        if (pr <= 0) continue;
        int fd = accept(ls, NULL, NULL);
        if (fd < 0) continue;
        struct timeval tv = {5, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#ifdef SO_NOSIGPIPE
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
        handle(fd);
        drain_close(fd);
        if (g_quit_after) {
            g_quit_after = 0;
            ctl_quit();
        }
    }
    (void)one;
    close(ls);
    plog("[http] stopped");
    return 0;
}

int http_serve(int port, volatile int *stop) {
    int ls = http_listen(port, port, NULL);
    if (ls < 0) return -1;
    return http_loop(ls, stop);
}

void http_lan_ip(char *out, size_t cap) {
    if (!cap) return;
    snprintf(out, cap, "<ps5-ip>");
    struct ifaddrs *ifa = NULL, *p;
    if (getifaddrs(&ifa) != 0) return;
    for (p = ifa; p; p = p->ifa_next) {
        if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
        if (p->ifa_flags & IFF_LOOPBACK) continue;
        struct sockaddr_in *sin = (struct sockaddr_in *)(void *)p->ifa_addr;
        char tmp[INET_ADDRSTRLEN];
        if (inet_ntop(AF_INET, &sin->sin_addr, tmp, sizeof(tmp))) {
            snprintf(out, cap, "%s", tmp);
            break;
        }
    }
    freeifaddrs(ifa);
}

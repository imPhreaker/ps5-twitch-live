/* Minimal RTMP publish client. Portable C11 + POSIX sockets/pthreads. */
#include "rtmp.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include "amf.h"
#include "bytebuf.h"
#include "log.h"

#ifdef MSG_NOSIGNAL
#define PTL_SEND_FLAGS MSG_NOSIGNAL
#else
#define PTL_SEND_FLAGS 0
#endif

#define RTMP_MAX_MSG (4u * 1024u * 1024u)
#define RTMP_CS_MAX 320
#define RTMP_HS_SIZE 1536

/* ------------------------------------------------------------------ URL */

int rtmp_parse_url(const char *url, rtmp_url_t *out) {
    if (!url || !out) return -1;
    memset(out, 0, sizeof(*out));
    const char *sep = strstr(url, "://");
    if (!sep) return -1;
    size_t sl = (size_t)(sep - url);
    if (sl == 0 || sl >= sizeof(out->scheme)) return -1;
    memcpy(out->scheme, url, sl);
    if (strcmp(out->scheme, "rtmp") != 0 && strcmp(out->scheme, "rtmps") != 0) return -1;
    out->port = strcmp(out->scheme, "rtmps") == 0 ? 443 : 1935;

    const char *h = sep + 3;
    const char *slash = strchr(h, '/');
    if (!slash) return -1;
    const char *hend = slash;
    const char *colon = NULL;
    if (*h == '[') { /* IPv6 literal */
        const char *rb = memchr(h, ']', (size_t)(slash - h));
        if (!rb) return -1;
        size_t hl = (size_t)(rb - h - 1);
        if (hl == 0 || hl >= sizeof(out->host)) return -1;
        memcpy(out->host, h + 1, hl);
        if (rb + 1 < slash) {
            if (rb[1] != ':') return -1;
            colon = rb + 1;
        }
    } else {
        for (const char *p = h; p < slash; p++) if (*p == ':') colon = p;
        const char *he = colon ? colon : hend;
        size_t hl = (size_t)(he - h);
        if (hl == 0 || hl >= sizeof(out->host)) return -1;
        memcpy(out->host, h, hl);
    }
    if (colon) {
        long port = 0;
        const char *p = colon + 1;
        if (p == slash) return -1;
        for (; p < slash; p++) {
            if (*p < '0' || *p > '9') return -1;
            port = port * 10 + (*p - '0');
            if (port > 65535) return -1;
        }
        if (port <= 0) return -1;
        out->port = (int)port;
    }

    const char *app = slash + 1;
    size_t al = strlen(app);
    while (al > 0 && app[al - 1] == '/') al--;
    if (al == 0 || al >= sizeof(out->app)) return -1;
    memcpy(out->app, app, al);
    out->app[al] = '\0';

    size_t tl = (size_t)(app - url) + al;
    if (tl >= sizeof(out->tc_url)) return -1;
    memcpy(out->tc_url, url, tl);
    out->tc_url[tl] = '\0';
    return 0;
}

/* ------------------------------------------------------------ TCP transport */

typedef struct tcp_ctx { int fd; } tcp_ctx_t;

static int tcp_send(void *ctx, const void *buf, size_t len) {
    tcp_ctx_t *t = ctx;
    for (;;) {
        ssize_t n = send(t->fd, buf, len, PTL_SEND_FLAGS);
        if (n < 0 && errno == EINTR) continue;
        return n < 0 ? -1 : (int)n;
    }
}

static int tcp_recv(void *ctx, void *buf, size_t len) {
    tcp_ctx_t *t = ctx;
    for (;;) {
        ssize_t n = recv(t->fd, buf, len, 0);
        if (n < 0 && errno == EINTR) continue;
        return n < 0 ? -1 : (int)n;
    }
}

static int tcp_readable(void *ctx, int timeout_ms) {
    tcp_ctx_t *t = ctx;
    struct pollfd p = { .fd = t->fd, .events = POLLIN, .revents = 0 };
    for (;;) {
        int n = poll(&p, 1, timeout_ms);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return -1;
        return n > 0 ? 1 : 0;
    }
}

static void tcp_close(void *ctx) {
    tcp_ctx_t *t = ctx;
    if (!t) return;
    if (t->fd >= 0) close(t->fd);
    free(t);
}

static int connect_timeout(int fd, const struct sockaddr *sa, socklen_t sl, int timeout_ms) {
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) return -1;
    int rc = connect(fd, sa, sl);
    if (rc < 0 && errno != EINPROGRESS && errno != EINTR) return -1;
    if (rc < 0) {
        struct pollfd p = { .fd = fd, .events = POLLOUT, .revents = 0 };
        int n;
        do { n = poll(&p, 1, timeout_ms); } while (n < 0 && errno == EINTR);
        if (n == 0) { errno = ETIMEDOUT; return -1; }
        if (n < 0) return -1;
        int soerr = 0;
        socklen_t el = sizeof(soerr);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &el) < 0) return -1;
        if (soerr) { errno = soerr; return -1; }
    }
    if (fcntl(fd, F_SETFL, fl) < 0) return -1;
    return 0;
}

int rtmp_tcp_connect(const char *host, int port, int connect_timeout_ms, int io_timeout_ms) {
    char portstr[16];
    snprintf(portstr, sizeof(portstr), "%d", port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int gr = getaddrinfo(host, portstr, &hints, &res);
    if (gr != 0 || !res) {
        plog("[rtmp] DNS lookup of %s failed: %s", host, gai_strerror(gr));
        errno = EHOSTUNREACH;
        return -1;
    }
    int fd = -1;
    int last_errno = 0;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        char ip[64] = "?";
        if (getnameinfo(ai->ai_addr, ai->ai_addrlen, ip, sizeof(ip), NULL, 0, NI_NUMERICHOST) != 0)
            snprintf(ip, sizeof(ip), "?");
        plog("[rtmp] %s -> %s, connecting to port %d", host, ip, port);
        int s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s < 0) { last_errno = errno; continue; }
        if (connect_timeout(s, ai->ai_addr, ai->ai_addrlen, connect_timeout_ms) == 0) { fd = s; break; }
        last_errno = errno;
        plog("[rtmp] TCP connect to %s failed: errno=%d (%s)", ip, last_errno, strerror(last_errno));
        close(s);
    }
    freeaddrinfo(res);
    if (fd < 0) {
        plog("[rtmp] TCP connect failed (last errno=%d)", last_errno);
        errno = last_errno;
        return -1;
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    if (io_timeout_ms > 0) {
        struct timeval tv;
        tv.tv_sec = io_timeout_ms / 1000;
        tv.tv_usec = (io_timeout_ms % 1000) * 1000;
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }
    plog("[rtmp] TCP connected");
    return fd;
}

int rtmp_tcp_open(const char *host, int port, int connect_timeout_ms, int io_timeout_ms, rtmp_io_t *out) {
    int fd = rtmp_tcp_connect(host, port, connect_timeout_ms, io_timeout_ms);
    if (fd < 0) return -1;
    tcp_ctx_t *t = calloc(1, sizeof(*t));
    if (!t) { close(fd); return -1; }
    t->fd = fd;
    out->ctx = t;
    out->send = tcp_send;
    out->recv = tcp_recv;
    out->readable = tcp_readable;
    out->close = tcp_close;
    return 0;
}

/* ------------------------------------------------------------------ state */

typedef struct cstate {
    uint32_t ts, ts_delta, len, stream_id;
    uint8_t type;
    int have;  /* a header was seen */
    int ext;   /* last header used an extended timestamp */
    uint8_t *buf;
    size_t cap, got;
} cstate_t;

typedef struct rmsg {
    uint8_t type;
    uint32_t stream_id, ts;
    const uint8_t *p;
    size_t len;
} rmsg_t;

struct rtmp {
    rtmp_io_t io;
    rtmp_opts_t opts;
    pthread_mutex_t mu;
    char *key;
    int dead;
    int counting; /* count inbound bytes (after handshake) */
    uint32_t stream_id;
    uint32_t in_chunk, out_chunk;
    uint32_t ack_window;
    uint64_t bytes_in, last_ack, bytes_sent;
    cstate_t *cs;
    bytebuf_t wbuf, cbuf;
    /* command replies */
    int res_done[8], res_ok[8];
    char res_msg[300];
    double res_num;
    int pub_state; /* 0 pending, 1 started, -1 failed */
    char pub_msg[300];
};

static uint64_t now_ms(void) { return mono_us() / 1000u; }

static void set_err(char *err, size_t cap, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void set_err(char *err, size_t cap, const char *fmt, ...) {
    if (!err || !cap) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, cap, fmt, ap);
    va_end(ap);
}

/* ------------------------------------------------------------ raw I/O */

static int send_all(rtmp_t *r, const uint8_t *p, size_t n) {
    size_t off = 0;
    while (off < n) {
        int k = r->io.send(r->io.ctx, p + off, n - off);
        if (k <= 0) {
            plog("[rtmp] send failed: errno=%d (%s)", errno, k == 0 ? "peer closed" : strerror(errno));
            r->dead = 1;
            return -1;
        }
        off += (size_t)k;
    }
    r->bytes_sent += n;
    return 0;
}

static int read_full(rtmp_t *r, uint8_t *p, size_t n) {
    size_t off = 0;
    while (off < n) {
        int k = r->io.recv(r->io.ctx, p + off, n - off);
        if (k <= 0) {
            plog("[rtmp] recv failed: errno=%d (%s)", errno, k == 0 ? "peer closed" : strerror(errno));
            r->dead = 1;
            return -1;
        }
        off += (size_t)k;
        if (r->counting) r->bytes_in += (uint64_t)k;
    }
    return 0;
}

/* Builds one chunked message in r->wbuf and sends it. Caller holds the mutex (or is single-threaded). */
static int send_msg(rtmp_t *r, uint32_t csid, uint8_t type, uint32_t stream_id, uint32_t ts,
                    const uint8_t *body, size_t len) {
    bytebuf_t *b = &r->wbuf;
    bb_reset(b);
    int ext = ts >= 0xFFFFFFu;
    bb_u8(b, (uint8_t)(csid & 63));
    bb_be24(b, ext ? 0xFFFFFFu : ts);
    bb_be24(b, (uint32_t)len);
    bb_u8(b, type);
    uint8_t sid[4] = { (uint8_t)stream_id, (uint8_t)(stream_id >> 8), (uint8_t)(stream_id >> 16), (uint8_t)(stream_id >> 24) };
    bb_put(b, sid, 4);
    if (ext) bb_be32(b, ts);
    size_t off = 0;
    size_t chunk = r->out_chunk;
    for (;;) {
        size_t n = len - off < chunk ? len - off : chunk;
        if (n) bb_put(b, body + off, n);
        off += n;
        if (off >= len) break;
        bb_u8(b, (uint8_t)(0xC0 | (csid & 63)));
        if (ext) bb_be32(b, ts);
    }
    if (b->oom) { plog("[rtmp] out of memory building message"); r->dead = 1; return -1; }
    return send_all(r, b->p, b->len);
}

static int send_proto(rtmp_t *r, uint8_t type, const uint8_t *body, size_t len) {
    return send_msg(r, 2, type, 0, 0, body, len);
}

static int send_u32_proto(rtmp_t *r, uint8_t type, uint32_t v) {
    uint8_t t[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    return send_proto(r, type, t, 4);
}

static int send_cmd(rtmp_t *r, uint32_t csid, uint32_t stream_id, bytebuf_t *amf) {
    if (amf->oom) { plog("[rtmp] out of memory building command"); return -1; }
    return send_msg(r, csid, 20, stream_id, 0, amf->p, amf->len);
}

/* ------------------------------------------------------------ message handling */

static void handle_command(rtmp_t *r, const rmsg_t *m) {
    const uint8_t *p = m->p;
    size_t len = m->len;
    if (m->type == 17) { if (len < 1) return; p++; len--; }
    amf_reader_t ar;
    amf_reader_init(&ar, p, len);
    char name[64];
    double txn = 0;
    if (amf_read_string(&ar, name, sizeof(name)) || amf_read_number(&ar, &txn)) {
        plog("[rtmp] unparsable command message");
        return;
    }
    if (!strcmp(name, "_result") || !strcmp(name, "_error")) {
        int ok = name[1] == 'r';
        int t = (int)txn;
        amf_reader_t a2 = ar;
        char code[128] = "", desc[160] = "";
        if (amf_skip(&a2) == 0) { /* command object / null */
            if (ok) {
                if (t == 4) {
                    double sid;
                    if (amf_read_number(&a2, &sid) == 0) r->res_num = sid;
                }
            } else {
                amf_reader_t a3 = a2;
                amf_read_object_string(&a2, "code", code, sizeof(code));
                amf_read_object_string(&a3, "description", desc, sizeof(desc));
            }
        }
        if (t >= 0 && t < 8) {
            r->res_done[t] = 1;
            r->res_ok[t] = ok;
            if (!ok) snprintf(r->res_msg, sizeof(r->res_msg), "%s%s%s", code, desc[0] ? ": " : "", desc);
        }
        if (ok) plog("[rtmp] <- _result txn=%d", t);
        else plog("[rtmp] <- _error txn=%d code=%s description=%s", t, code, desc);
    } else if (!strcmp(name, "onStatus")) {
        amf_reader_t a2 = ar;
        char code[128] = "", level[32] = "", desc[160] = "";
        if (amf_skip(&a2) == 0) { /* null */
            amf_reader_t a3 = a2, a4 = a2;
            amf_read_object_string(&a2, "code", code, sizeof(code));
            amf_read_object_string(&a3, "level", level, sizeof(level));
            amf_read_object_string(&a4, "description", desc, sizeof(desc));
        }
        plog("[rtmp] <- onStatus code=%s level=%s description=%s", code, level, desc);
        if (!strcmp(code, "NetStream.Publish.Start")) {
            r->pub_state = 1;
        } else if (!strcmp(level, "error") || strstr(code, "Failed") || strstr(code, "BadName") ||
                   strstr(code, "Rejected") || strstr(code, "Unpublish")) {
            r->pub_state = -1;
            snprintf(r->pub_msg, sizeof(r->pub_msg), "%s%s%s", code, desc[0] ? ": " : "", desc);
        }
    } else {
        plog("[rtmp] <- command %s (ignored)", name);
    }
}

static void handle_msg(rtmp_t *r, const rmsg_t *m) {
    switch (m->type) {
    case 1: /* Set Chunk Size */
        if (m->len >= 4) {
            uint32_t sz = rd_be32(m->p) & 0x7FFFFFFFu;
            if (sz >= 1 && sz <= RTMP_MAX_MSG) r->in_chunk = sz;
            plog("[rtmp] <- Set Chunk Size %u", (unsigned)sz);
        }
        break;
    case 2: /* Abort */
        if (m->len >= 4) {
            uint32_t c = rd_be32(m->p);
            if (c < RTMP_CS_MAX) r->cs[c].got = 0;
        }
        break;
    case 3: /* Acknowledgement */
        break;
    case 4: /* User Control */
        if (m->len >= 2) {
            unsigned ev = rd_be16(m->p);
            if (ev == 6 && m->len >= 6) {
                uint8_t t[6] = { 0, 7, m->p[2], m->p[3], m->p[4], m->p[5] };
                plog("[rtmp] <- PingRequest, replying");
                send_proto(r, 4, t, 6);
            } else {
                plog("[rtmp] <- User Control event %u", ev);
            }
        }
        break;
    case 5: /* Window Ack Size */
        if (m->len >= 4) {
            r->ack_window = rd_be32(m->p);
            plog("[rtmp] <- Window Ack Size %u", (unsigned)r->ack_window);
        }
        break;
    case 6: /* Set Peer Bandwidth */
        if (m->len >= 4) {
            uint32_t bw = rd_be32(m->p);
            plog("[rtmp] <- Set Peer Bandwidth %u (limit type %u)", (unsigned)bw, m->len >= 5 ? m->p[4] : 0u);
            send_u32_proto(r, 5, bw);
        }
        break;
    case 20: case 17:
        handle_command(r, m);
        break;
    default:
        break; /* audio/video/data from the server are ignored */
    }
}

/* Reads exactly one chunk. Returns 0 on success, -1 on error. */
static int read_chunk(rtmp_t *r) {
    uint8_t b;
    if (read_full(r, &b, 1)) return -1;
    unsigned fmt = b >> 6;
    uint32_t csid = b & 63u;
    if (csid == 0) {
        uint8_t x;
        if (read_full(r, &x, 1)) return -1;
        csid = 64u + x;
    } else if (csid == 1) {
        uint8_t x[2];
        if (read_full(r, x, 2)) return -1;
        csid = 64u + x[0] + ((uint32_t)x[1] << 8);
    }
    if (csid >= RTMP_CS_MAX) {
        plog("[rtmp] unsupported chunk stream id %u", (unsigned)csid);
        r->dead = 1;
        return -1;
    }
    cstate_t *cs = &r->cs[csid];
    uint8_t h[11];
    int new_msg = (cs->got == 0);
    if (fmt == 0) {
        if (read_full(r, h, 11)) return -1;
        cs->ts = rd_be24(h);
        cs->ts_delta = 0;
        cs->len = rd_be24(h + 3);
        cs->type = h[6];
        cs->stream_id = (uint32_t)h[7] | ((uint32_t)h[8] << 8) | ((uint32_t)h[9] << 16) | ((uint32_t)h[10] << 24);
        cs->ext = (cs->ts == 0xFFFFFFu);
        cs->have = 1;
        cs->got = 0;
        new_msg = 1;
    } else if (fmt == 1 || fmt == 2) {
        size_t hl = fmt == 1 ? 7 : 3;
        if (!cs->have) { plog("[rtmp] chunk fmt %u without previous header", fmt); r->dead = 1; return -1; }
        if (read_full(r, h, hl)) return -1;
        cs->ts_delta = rd_be24(h);
        if (fmt == 1) {
            cs->len = rd_be24(h + 3);
            cs->type = h[6];
        }
        cs->ext = (cs->ts_delta == 0xFFFFFFu);
        cs->got = 0;
        new_msg = 1;
    } else if (!cs->have) {
        plog("[rtmp] chunk fmt 3 without previous header");
        r->dead = 1;
        return -1;
    }
    if (cs->ext) {
        uint8_t e[4];
        if (read_full(r, e, 4)) return -1;
        uint32_t v = rd_be32(e);
        if (fmt == 0) cs->ts = v;
        else if (new_msg) cs->ts_delta = v;
    }
    if (new_msg && fmt != 0) cs->ts += cs->ts_delta;
    if (new_msg) {
        if (cs->len > RTMP_MAX_MSG) {
            plog("[rtmp] message too large (%u bytes)", (unsigned)cs->len);
            r->dead = 1;
            return -1;
        }
        if (cs->cap < cs->len || !cs->buf) {
            size_t nc = cs->len ? cs->len : 1;
            uint8_t *nb = realloc(cs->buf, nc);
            if (!nb) { r->dead = 1; return -1; }
            cs->buf = nb;
            cs->cap = nc;
        }
    }
    size_t n = cs->len - cs->got;
    if (n > r->in_chunk) n = r->in_chunk;
    if (n && read_full(r, cs->buf + cs->got, n)) return -1;
    cs->got += n;
    if (cs->got >= cs->len) {
        rmsg_t m = { cs->type, cs->stream_id, cs->ts, cs->buf, cs->len };
        cs->got = 0;
        handle_msg(r, &m);
    }
    if (r->ack_window && r->bytes_in - r->last_ack >= r->ack_window) {
        r->last_ack = r->bytes_in;
        send_u32_proto(r, 3, (uint32_t)r->bytes_in);
    }
    return r->dead ? -1 : 0;
}

/* Waits until cond() is true. Returns 0 ok, -1 error/dead, -2 timeout. */
static int wait_until(rtmp_t *r, int (*cond)(rtmp_t *, int), int arg, int timeout_ms) {
    uint64_t deadline = now_ms() + (uint64_t)timeout_ms;
    for (;;) {
        if (cond(r, arg)) return 0;
        if (r->dead) return -1;
        uint64_t t = now_ms();
        if (t >= deadline) return -2;
        uint64_t left = deadline - t;
        int rd = r->io.readable(r->io.ctx, left > 200 ? 200 : (int)left);
        if (rd < 0) { plog("[rtmp] poll failed: errno=%d", errno); r->dead = 1; return -1; }
        if (rd > 0 && read_chunk(r)) return -1;
    }
}

static int cond_txn(rtmp_t *r, int txn) { return r->res_done[txn]; }
static int cond_pub(rtmp_t *r, int unused) { (void)unused; return r->pub_state != 0; }

/* ------------------------------------------------------------ handshake & publish */

static int handshake(rtmp_t *r) {
    uint8_t c0c1[1 + RTMP_HS_SIZE];
    uint8_t s0s1[1 + RTMP_HS_SIZE], s2[RTMP_HS_SIZE];
    uint64_t seed = mono_us() ^ 0x9E3779B97F4A7C15ull;
    c0c1[0] = 3;
    uint8_t *c1 = c0c1 + 1;
    uint32_t t = (uint32_t)now_ms();
    c1[0] = (uint8_t)(t >> 24); c1[1] = (uint8_t)(t >> 16); c1[2] = (uint8_t)(t >> 8); c1[3] = (uint8_t)t;
    memset(c1 + 4, 0, 4);
    for (size_t i = 8; i < RTMP_HS_SIZE; i++) {
        seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
        c1[i] = (uint8_t)(seed >> 24);
    }
    if (send_all(r, c0c1, sizeof(c0c1))) return -1;
    if (read_full(r, s0s1, sizeof(s0s1))) return -1;
    if (s0s1[0] != 3) { plog("[rtmp] bad server version byte %u", s0s1[0]); return -1; }
    if (send_all(r, s0s1 + 1, RTMP_HS_SIZE)) return -1;
    if (read_full(r, s2, sizeof(s2))) return -1;
    plog("[rtmp] handshake done");
    return 0;
}

static void free_rtmp(rtmp_t *r) {
    if (!r) return;
    if (r->cs) {
        for (int i = 0; i < RTMP_CS_MAX; i++) free(r->cs[i].buf);
        free(r->cs);
    }
    bb_free(&r->wbuf);
    bb_free(&r->cbuf);
    free(r->key);
    pthread_mutex_destroy(&r->mu);
    free(r);
}

static int fail_publish(rtmp_t *r, char *err, size_t cap, const char *what, int rc) {
    if (rc == -2) set_err(err, cap, "timeout waiting for %s", what);
    else if (r->pub_state < 0 && r->pub_msg[0]) set_err(err, cap, "publish rejected: %s", r->pub_msg);
    else set_err(err, cap, "connection lost while waiting for %s", what);
    return -1;
}

rtmp_t *rtmp_publish_io(const rtmp_url_t *url, rtmp_io_t io, const char *key,
                        const rtmp_opts_t *opts, char *err, size_t err_cap) {
    rtmp_t *r = calloc(1, sizeof(*r));
    if (!r) { if (io.close) io.close(io.ctx); set_err(err, err_cap, "out of memory"); return NULL; }
    r->io = io;
    r->opts.connect_timeout_ms = 5000;
    r->opts.io_timeout_ms = 5000;
    r->opts.reply_timeout_ms = 8000;
    r->opts.out_chunk_size = 4096;
    if (opts) {
        if (opts->connect_timeout_ms > 0) r->opts.connect_timeout_ms = opts->connect_timeout_ms;
        if (opts->io_timeout_ms > 0) r->opts.io_timeout_ms = opts->io_timeout_ms;
        if (opts->reply_timeout_ms > 0) r->opts.reply_timeout_ms = opts->reply_timeout_ms;
        if (opts->out_chunk_size > 0) r->opts.out_chunk_size = opts->out_chunk_size;
    }
    if (r->opts.out_chunk_size > 0x7FFFFFu) r->opts.out_chunk_size = 0x7FFFFFu;
    pthread_mutex_init(&r->mu, NULL);
    r->cs = calloc(RTMP_CS_MAX, sizeof(cstate_t));
    r->key = strdup(key ? key : "");
    r->in_chunk = 128;
    r->out_chunk = 128;
    bb_init(&r->wbuf);
    bb_init(&r->cbuf);
    if (!r->cs || !r->key) {
        set_err(err, err_cap, "out of memory");
        goto fail;
    }
    plog("[rtmp] publishing to %s app=%s key=<%zu chars>", url->tc_url, url->app, strlen(r->key));

    int rc;
    if (handshake(r)) { set_err(err, err_cap, "RTMP handshake failed"); goto fail; }
    r->counting = 1;

    /* Set Chunk Size */
    if (send_u32_proto(r, 1, r->opts.out_chunk_size)) { set_err(err, err_cap, "send failed"); goto fail; }
    r->out_chunk = r->opts.out_chunk_size;
    plog("[rtmp] -> Set Chunk Size %u", (unsigned)r->out_chunk);

    /* connect */
    bb_reset(&r->cbuf);
    amf_string(&r->cbuf, "connect");
    amf_number(&r->cbuf, 1);
    amf_object_begin(&r->cbuf);
    amf_prop_string(&r->cbuf, "app", url->app);
    amf_prop_string(&r->cbuf, "type", "nonprivate");
    amf_prop_string(&r->cbuf, "flashVer", "FMLE/3.0 (compatible; FMSc/1.0)");
    amf_prop_string(&r->cbuf, "tcUrl", url->tc_url);
    amf_object_end(&r->cbuf);
    if (send_cmd(r, 3, 0, &r->cbuf)) { set_err(err, err_cap, "send failed"); goto fail; }
    plog("[rtmp] -> connect app=%s", url->app);
    rc = wait_until(r, cond_txn, 1, r->opts.reply_timeout_ms);
    if (rc) { fail_publish(r, err, err_cap, "connect reply", rc); goto fail; }
    if (!r->res_ok[1]) { set_err(err, err_cap, "connect rejected: %s", r->res_msg); goto fail; }

    /* releaseStream, FCPublish, createStream */
    bb_reset(&r->cbuf);
    amf_string(&r->cbuf, "releaseStream"); amf_number(&r->cbuf, 2); amf_null(&r->cbuf); amf_string(&r->cbuf, r->key);
    if (send_cmd(r, 3, 0, &r->cbuf)) { set_err(err, err_cap, "send failed"); goto fail; }
    plog("[rtmp] -> releaseStream key=<%zu chars>", strlen(r->key));
    bb_reset(&r->cbuf);
    amf_string(&r->cbuf, "FCPublish"); amf_number(&r->cbuf, 3); amf_null(&r->cbuf); amf_string(&r->cbuf, r->key);
    if (send_cmd(r, 3, 0, &r->cbuf)) { set_err(err, err_cap, "send failed"); goto fail; }
    plog("[rtmp] -> FCPublish key=<%zu chars>", strlen(r->key));
    bb_reset(&r->cbuf);
    amf_string(&r->cbuf, "createStream"); amf_number(&r->cbuf, 4); amf_null(&r->cbuf);
    if (send_cmd(r, 3, 0, &r->cbuf)) { set_err(err, err_cap, "send failed"); goto fail; }
    plog("[rtmp] -> createStream");
    rc = wait_until(r, cond_txn, 4, r->opts.reply_timeout_ms);
    if (rc) { fail_publish(r, err, err_cap, "createStream reply", rc); goto fail; }
    if (!r->res_ok[4]) { set_err(err, err_cap, "createStream rejected: %s", r->res_msg); goto fail; }
    r->stream_id = (uint32_t)r->res_num;
    plog("[rtmp] stream id %u", (unsigned)r->stream_id);

    /* publish */
    bb_reset(&r->cbuf);
    amf_string(&r->cbuf, "publish"); amf_number(&r->cbuf, 5); amf_null(&r->cbuf);
    amf_string(&r->cbuf, r->key); amf_string(&r->cbuf, "live");
    if (send_cmd(r, 8, r->stream_id, &r->cbuf)) { set_err(err, err_cap, "send failed"); goto fail; }
    plog("[rtmp] -> publish key=<%zu chars> live", strlen(r->key));
    rc = wait_until(r, cond_pub, 0, r->opts.reply_timeout_ms);
    if (rc) { fail_publish(r, err, err_cap, "publish status", rc); goto fail; }
    if (r->pub_state < 0) { set_err(err, err_cap, "publish rejected: %s", r->pub_msg); goto fail; }
    plog("[rtmp] publish started");
    return r;

fail:
    plog("[rtmp] publish failed: %s", err && err[0] ? err : "(error)");
    if (r->io.close) r->io.close(r->io.ctx);
    free_rtmp(r);
    return NULL;
}

static rtmp_tls_open_fn g_tls_open;
void rtmp_set_tls_opener(rtmp_tls_open_fn fn) { g_tls_open = fn; }

rtmp_t *rtmp_publish(const char *url, const char *key, const rtmp_opts_t *opts,
                     char *err, size_t err_cap) {
    if (err && err_cap) err[0] = '\0';
    rtmp_url_t u;
    if (!url || !key || rtmp_parse_url(url, &u) != 0) {
        set_err(err, err_cap, "invalid RTMP URL");
        return NULL;
    }
    int ct = opts && opts->connect_timeout_ms > 0 ? opts->connect_timeout_ms : 5000;
    int it = opts && opts->io_timeout_ms > 0 ? opts->io_timeout_ms : 5000;
    rtmp_io_t io;
    memset(&io, 0, sizeof(io));
    if (!strcmp(u.scheme, "rtmps")) {
        if (!g_tls_open) {
            set_err(err, err_cap, "rtmps not available (no TLS opener)");
            plog("[rtmp] rtmps requested but no TLS opener registered");
            return NULL;
        }
        if (g_tls_open(u.host, u.port, opts, &io, err, err_cap) != 0) return NULL;
        return rtmp_publish_io(&u, io, key, opts, err, err_cap);
    }
    if (rtmp_tcp_open(u.host, u.port, ct, it, &io) != 0) {
        set_err(err, err_cap, "cannot connect to %s:%d (errno=%d %s)", u.host, u.port, errno, strerror(errno));
        return NULL;
    }
    return rtmp_publish_io(&u, io, key, opts, err, err_cap);
}

/* ------------------------------------------------------------ public runtime API */

int rtmp_send(rtmp_t *r, uint8_t type, uint32_t ts_ms, const uint8_t *body, size_t len) {
    if (!r) return -1;
    uint32_t csid;
    switch (type) {
    case 8: csid = 4; break;
    case 9: csid = 6; break;
    case 18: csid = 5; break;
    default: return -1;
    }
    if (len > 0xFFFFFFu) return -1;
    pthread_mutex_lock(&r->mu);
    int rc = r->dead ? -1 : send_msg(r, csid, type, r->stream_id, ts_ms, body, len);
    pthread_mutex_unlock(&r->mu);
    return rc;
}

int rtmp_poll(rtmp_t *r) {
    if (!r) return -1;
    pthread_mutex_lock(&r->mu);
    int rc = 0;
    for (int i = 0; i < 256 && !r->dead; i++) {
        int rd = r->io.readable(r->io.ctx, 0);
        if (rd < 0) { plog("[rtmp] poll failed: errno=%d", errno); r->dead = 1; break; }
        if (rd == 0) break;
        if (read_chunk(r)) break;
    }
    if (r->dead) rc = -1;
    else if (r->pub_state < 0) {
        plog("[rtmp] server ended the publish: %s", r->pub_msg);
        r->dead = 1;
        rc = -1;
    }
    pthread_mutex_unlock(&r->mu);
    return rc;
}

uint64_t rtmp_bytes_sent(const rtmp_t *r) { return r ? r->bytes_sent : 0; }

void rtmp_close(rtmp_t *r) {
    if (!r) return;
    pthread_mutex_lock(&r->mu);
    if (!r->dead) {
        bb_reset(&r->cbuf);
        amf_string(&r->cbuf, "FCUnpublish"); amf_number(&r->cbuf, 6); amf_null(&r->cbuf); amf_string(&r->cbuf, r->key);
        if (send_cmd(r, 3, 0, &r->cbuf) == 0) {
            bb_reset(&r->cbuf);
            amf_string(&r->cbuf, "deleteStream"); amf_number(&r->cbuf, 7); amf_null(&r->cbuf);
            amf_number(&r->cbuf, (double)r->stream_id);
            send_cmd(r, 3, 0, &r->cbuf);
        }
    }
    pthread_mutex_unlock(&r->mu);
    plog("[rtmp] closed (sent %llu bytes)", (unsigned long long)r->bytes_sent);
    if (r->io.close) r->io.close(r->io.ctx);
    free_rtmp(r);
}

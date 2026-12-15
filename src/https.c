#include "https.h"

#include "log.h"
#include "rtmp.h"
#include "tls.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define MAX_BODY (1u << 20)

int https_urlencode(const char *s, char *out, size_t cap) {
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        int plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '-' || c == '_' || c == '.' || c == '~';
        if (plain) {
            if (o + 1 >= cap) return -1;
            out[o++] = (char)c;
        } else {
            if (o + 3 >= cap) return -1;
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        }
    }
    if (o >= cap) return -1;
    out[o] = '\0';
    return 0;
}

void https_resp_free(https_resp_t *r) {
    if (!r) return;
    free(r->body);
    r->body = NULL;
    r->len = 0;
}

static int parse_url(const char *url, int *tls, char *host, size_t hcap, int *port, const char **path) {
    const char *p;
    if (!strncmp(url, "https://", 8)) { *tls = 1; *port = 443; p = url + 8; }
    else if (!strncmp(url, "http://", 7)) { *tls = 0; *port = 80; p = url + 7; }
    else return -1;
    const char *slash = strchr(p, '/');
    const char *end = slash ? slash : p + strlen(p);
    const char *colon = memchr(p, ':', (size_t)(end - p));
    size_t hl = (size_t)((colon ? colon : end) - p);
    if (!hl || hl >= hcap) return -1;
    memcpy(host, p, hl);
    host[hl] = '\0';
    if (colon) *port = atoi(colon + 1);
    *path = slash ? slash : "/";
    return 0;
}

static int io_write_all(rtmp_io_t *io, const char *b, size_t n) {
    while (n) {
        int k = io->send(io->ctx, b, n);
        if (k <= 0) return -1;
        b += k;
        n -= (size_t)k;
    }
    return 0;
}

/* Decodes a chunked body in place. Returns the decoded length or -1. */
static long dechunk(char *b, size_t n) {
    size_t r = 0, w = 0;
    for (;;) {
        char *eol = NULL;
        for (size_t i = r; i + 1 < n; i++) if (b[i] == '\r' && b[i + 1] == '\n') { eol = b + i; break; }
        if (!eol) return -1;
        unsigned long sz = strtoul(b + r, NULL, 16);
        r = (size_t)(eol - b) + 2;
        if (sz == 0) return (long)w;
        if (r + sz > n) return -1;
        memmove(b + w, b + r, sz);
        w += sz;
        r += sz + 2;
    }
}

int https_request(const char *method, const char *url, const char *extra_headers,
                  const char *body, size_t body_len, int timeout_ms,
                  https_resp_t *out, char *err, size_t err_cap) {
    memset(out, 0, sizeof(*out));
    int tls = 0, port = 0;
    char host[128];
    const char *path;
    if (parse_url(url, &tls, host, sizeof(host), &port, &path) != 0) {
        snprintf(err, err_cap, "URL invalida");
        return -1;
    }
    rtmp_io_t io;
    memset(&io, 0, sizeof(io));
    rtmp_opts_t o = { timeout_ms, timeout_ms, timeout_ms, 4096 };
    if (tls) {
        if (tls_open(host, port, &o, &io, err, err_cap) != 0) return -1;
    } else if (rtmp_tcp_open(host, port, timeout_ms, timeout_ms, &io) != 0) {
        snprintf(err, err_cap, "nao conectou em %s:%d", host, port);
        return -1;
    }

    char req[1536];
    int hl = snprintf(req, sizeof(req),
                      "%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: ps5-twitch-live\r\nAccept: */*\r\n"
                      "Connection: close\r\n%s\r\n",
                      method, path, host, extra_headers ? extra_headers : "");
    if (hl < 0 || (size_t)hl >= sizeof(req) - 64) { io.close(io.ctx); snprintf(err, err_cap, "pedido grande demais"); return -1; }
    if (body) { /* insert Content-Length before the blank line */
        hl -= 2;
        hl += snprintf(req + hl, sizeof(req) - (size_t)hl, "Content-Length: %zu\r\n\r\n", body_len);
    }
    int rc = -1;
    char *buf = NULL;
    size_t got = 0, cap = 0;
    if (io_write_all(&io, req, (size_t)hl) != 0 || (body && body_len && io_write_all(&io, body, body_len) != 0)) {
        snprintf(err, err_cap, "falha ao enviar o pedido");
        goto done;
    }
    for (;;) {
        if (got + 4096 + 1 > cap) {
            size_t nc = cap ? cap * 2 : 16384;
            if (nc > MAX_BODY + 16384) { snprintf(err, err_cap, "resposta grande demais"); goto done; }
            char *nb = realloc(buf, nc);
            if (!nb) { snprintf(err, err_cap, "sem memoria"); goto done; }
            buf = nb;
            cap = nc;
        }
        int k = io.recv(io.ctx, buf + got, cap - got - 1);
        if (k < 0) { if (got) break; snprintf(err, err_cap, "falha ao ler a resposta"); goto done; }
        if (k == 0) break;
        got += (size_t)k;
    }
    if (!buf) { snprintf(err, err_cap, "resposta vazia"); goto done; }
    buf[got] = '\0';
    char *hend = strstr(buf, "\r\n\r\n");
    if (strncmp(buf, "HTTP/1.", 7) || !hend) { snprintf(err, err_cap, "resposta HTTP invalida"); goto done; }
    out->status = atoi(buf + 9);
    *hend = '\0';
    int chunked = 0;
    for (char *l = strstr(buf, "\r\n"); l; l = strstr(l + 2, "\r\n")) {
        if (!strncasecmp(l + 2, "transfer-encoding:", 18) && strstr(l + 2, "chunked")) chunked = 1;
    }
    char *b = hend + 4;
    size_t bl = got - (size_t)(b - buf);
    if (chunked) {
        long dl = dechunk(b, bl);
        if (dl < 0) { snprintf(err, err_cap, "corpo chunked invalido"); goto done; }
        bl = (size_t)dl;
    }
    out->body = malloc(bl + 1);
    if (!out->body) { snprintf(err, err_cap, "sem memoria"); goto done; }
    memcpy(out->body, b, bl);
    out->body[bl] = '\0';
    out->len = bl;
    rc = 0;
done:
    free(buf);
    io.close(io.ctx);
    return rc;
}

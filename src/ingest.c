/* Twitch ingest servers: official list (https://ingest.twitch.tv/ingests) + TCP connect time
 * to each host on port 443, fastest first. Log tag: [ingest]. */
#include "ingest.h"

#include "https.h"
#include "log.h"
#include "rtmp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Copies the JSON string value of `key` found after p (no unescaping beyond \" and \\/). */
static const char *json_str(const char *p, const char *key, char *out, size_t cap) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *k = strstr(p, pat);
    if (!k) return NULL;
    k = strchr(k + strlen(pat), ':');
    if (!k) return NULL;
    while (*++k == ' ' || *k == '\t' || *k == '\n' || *k == '\r') {}
    if (*k != '"') return NULL;
    size_t o = 0;
    for (k++; *k && *k != '"'; k++) {
        char c = *k;
        if (c == '\\' && k[1]) c = *++k;
        if (o + 1 < cap) out[o++] = c;
    }
    out[o] = '\0';
    return k;
}

int ingest_list(ptl_ingest_t *out, int max) {
    char err[200] = "";
    https_resp_t r;
    if (https_request("GET", "https://ingest.twitch.tv/ingests", NULL, NULL, 0, 8000, &r, err, sizeof(err)) != 0 ||
        r.status != 200 || !r.body) {
        plog("[ingest] could not fetch the server list: %s (HTTP %d)\n", err, r.status);
        https_resp_free(&r);
        return -1;
    }
    int n = 0;
    const char *p = r.body;
    for (;;) {
        const char *obj = strstr(p, "\"_id\"");
        if (!obj || n >= max) break;
        char name[64] = "", tmpl[160] = "";
        const char *e1 = json_str(obj, "name", name, sizeof(name));
        const char *e2 = json_str(obj, "url_template_secure", tmpl, sizeof(tmpl));
        p = obj + 5;
        if (!e1 || !e2 || strncmp(tmpl, "rtmps://", 8)) continue;
        char *sk = strstr(tmpl, "/{stream_key}");
        if (sk) *sk = '\0';
        ptl_ingest_t *g = &out[n++];
        snprintf(g->name, sizeof(g->name), "%s", name);
        memcpy(g->url, tmpl, sizeof(g->url));
        g->rtt_ms = -1;
    }
    https_resp_free(&r);

    for (int i = 0; i < n; i++) {
        rtmp_url_t u;
        if (rtmp_parse_url(out[i].url, &u) != 0) continue;
        uint64_t t0 = mono_us();
        int fd = rtmp_tcp_connect(u.host, u.port, 1500, 1500);
        if (fd >= 0) {
            out[i].rtt_ms = (int)((mono_us() - t0) / 1000ULL);
            close(fd);
        }
    }
    for (int i = 0; i < n; i++) /* fastest first, unreachable last */
        for (int j = i + 1; j < n; j++) {
            int a = out[i].rtt_ms < 0 ? 1 << 30 : out[i].rtt_ms, b = out[j].rtt_ms < 0 ? 1 << 30 : out[j].rtt_ms;
            if (b < a) { ptl_ingest_t t = out[i]; out[i] = out[j]; out[j] = t; }
        }
    plog("[ingest] %d servers measured; fastest %s (%d ms)\n", n, n ? out[0].name : "-", n ? out[0].rtt_ms : -1);
    return n;
}

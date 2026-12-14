/* Host-side RTMP push of sample media through the same FLV/RTMP code the payload uses.
 * usage: host_push <rtmp url> <key> <in.h264 annex-b with AUDs> <in.aac ADTS> <fps>
 * Paces video at <fps> and AAC at 48 kHz/1024 in real time; sends metadata and sequence
 * headers first, like src/stream.c. Exits 0 when everything was sent. */
#include "flv.h"
#include "h264.h"
#include "log.h"
#include "rtmp.h"
#ifdef PTL_WITH_TLS
#include "tls.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint8_t *slurp(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)n);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) exit(2);
    fclose(f);
    *len = (size_t)n;
    return b;
}

typedef struct { const uint8_t *p; size_t len; int key; } unit_t;

int main(int argc, char **argv) {
    if (argc != 6) { fprintf(stderr, "usage: host_push url key in.h264 in.aac fps\n"); return 2; }
    int fps = atoi(argv[5]);
    size_t vlen, alen;
    uint8_t *v = slurp(argv[3], &vlen), *a = slurp(argv[4], &alen);

    /* access units: split on AUD (type 9) */
    int maxn = 200000;
    h264_nal_t *nals = malloc(sizeof(*nals) * (size_t)maxn);
    int nn = h264_split_annexb(v, vlen, nals, maxn);
    unit_t *au = calloc((size_t)nn + 1, sizeof(*au));
    int nau = 0;
    const uint8_t *sps = NULL, *pps = NULL;
    size_t sps_len = 0, pps_len = 0;
    for (int i = 0; i < nn; i++) {
        if (nals[i].type == H264_NAL_SPS && !sps) { sps = nals[i].data; sps_len = nals[i].len; }
        if (nals[i].type == H264_NAL_PPS && !pps) { pps = nals[i].data; pps_len = nals[i].len; }
        if (nals[i].type == H264_NAL_AUD || nau == 0) {
            if (nals[i].type == H264_NAL_AUD || nau == 0) { au[nau].p = nals[i].data - 3; nau++; }
        }
        if (nals[i].type == H264_NAL_IDR) au[nau - 1].key = 1;
    }
    for (int i = 0; i < nau; i++) {
        const uint8_t *end = (i + 1 < nau) ? au[i + 1].p : v + vlen;
        au[i].len = (size_t)(end - au[i].p);
    }

    /* ADTS frames */
    int naf = 0;
    unit_t *af = calloc(alen / 7 + 1, sizeof(*af));
    for (size_t pos = 0; pos + 7 <= alen;) {
        size_t fl = ((size_t)(a[pos + 3] & 3) << 11) | ((size_t)a[pos + 4] << 3) | (a[pos + 5] >> 5);
        if (a[pos] != 0xFF || fl < 7 || pos + fl > alen) break;
        af[naf].p = a + pos;
        af[naf].len = fl;
        naf++;
        pos += fl;
    }
    plog("[push] %d video access units, %d AAC frames, SPS %zu B PPS %zu B\n", nau, naf, sps_len, pps_len);
    if (!nau || !naf || !sps || !pps) return 2;

    char err[256];
#ifdef PTL_WITH_TLS
    /* RTMPS tests: trust the test CA in $PTL_TEST_CA besides the embedded roots */
    static char ca[16384];
    const char *ca_path = getenv("PTL_TEST_CA");
    if (ca_path) {
        FILE *cf = fopen(ca_path, "rb");
        size_t cn = cf ? fread(ca, 1, sizeof(ca) - 1, cf) : 0;
        if (cf) fclose(cf);
        ca[cn] = 0;
        tls_set_extra_ca(ca);
    }
    rtmp_set_tls_opener(tls_open);
#endif
    rtmp_t *r = rtmp_publish(argv[1], argv[2], NULL, err, sizeof(err));
    if (!r) { plog("[push] publish failed: %s\n", err); return 1; }

    bytebuf_t bb;
    bb_init(&bb);
    flv_meta_t m = { 1280, 720, (double)fps, 3000, 128, 48000, 2, 1, "host_push" };
    int rc = 0;
    rc |= flv_setdataframe(&bb, &m) || rtmp_send(r, FLV_TAG_SCRIPT, 0, bb.p, bb.len);
    rc |= flv_avc_seq_header(&bb, sps, sps_len, pps, pps_len) || rtmp_send(r, FLV_TAG_VIDEO, 0, bb.p, bb.len);
    rc |= flv_aac_seq_header(&bb, 48000, 2) || rtmp_send(r, FLV_TAG_AUDIO, 0, bb.p, bb.len);

    uint64_t t0 = mono_us();
    int vi = 0, ai = 0;
    while (!rc && (vi < nau || ai < naf)) {
        uint64_t vts = vi < nau ? (uint64_t)vi * 1000 / (uint64_t)fps : UINT64_MAX;
        uint64_t ats = ai < naf ? (uint64_t)ai * 1024 * 1000 / 48000 : UINT64_MAX;
        uint64_t ts = vts < ats ? vts : ats;
        uint64_t now_ms = (mono_us() - t0) / 1000;
        if (ts > now_ms) usleep((useconds_t)((ts - now_ms) * 1000));
        if (vts <= ats) {
            if (flv_avc_frame(&bb, au[vi].p, au[vi].len, au[vi].key, 0) == 0)
                rc |= rtmp_send(r, FLV_TAG_VIDEO, (uint32_t)vts, bb.p, bb.len);
            vi++;
        } else {
            if (flv_aac_frame(&bb, af[ai].p, af[ai].len) == 0)
                rc |= rtmp_send(r, FLV_TAG_AUDIO, (uint32_t)ats, bb.p, bb.len);
            ai++;
        }
        if (rtmp_poll(r) < 0) rc = -1;
    }
    plog("[push] sent %d video + %d audio, rc=%d, %llu bytes\n", vi, ai, rc,
         (unsigned long long)rtmp_bytes_sent(r));
    rtmp_close(r);
    bb_free(&bb);
    return rc ? 1 : 0;
}

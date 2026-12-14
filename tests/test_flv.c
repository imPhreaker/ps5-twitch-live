/* test_flv <in.h264 annex-b> <in.aac ADTS> <out.flv>
 * Muxes a raw H.264 + ADTS AAC pair into an .flv with src/flv.c, after unit byte checks. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "flv.h"
#include "h264.h"

static uint8_t *slurp(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); return NULL; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)n + 1);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return NULL; }
    fclose(f);
    *len = (size_t)n;
    return b;
}

typedef struct { size_t off, len; int key; } au_t;
typedef struct { size_t off, len; } af_t;

static int fails;
#define CHECK(c, msg) do { if (!(c)) { fprintf(stderr, "FAIL: %s\n", msg); fails++; } } while (0)

static void unit_checks(void) {
    bytebuf_t b;
    bb_init(&b);
    static const uint8_t want[] = { 0xAF, 0x00, 0x11, 0x90 };
    CHECK(flv_aac_seq_header(&b, 48000, 2) == 0 && b.len == 4 && !memcmp(b.p, want, 4),
          "aac seq header 48000/2 == AF 00 11 90");
    static const uint8_t sps[] = { 0, 0, 0, 1, 0x67, 0x4D, 0x40, 0x1F, 0xAA, 0xBB };
    static const uint8_t pps[] = { 0, 0, 1, 0x68, 0xEE, 0x3C, 0x80 };
    static const uint8_t avc[] = { 0x17, 0, 0, 0, 0, 1, 0x4D, 0x40, 0x1F, 0xFF, 0xE1, 0, 6,
                                   0x67, 0x4D, 0x40, 0x1F, 0xAA, 0xBB, 1, 0, 4, 0x68, 0xEE, 0x3C, 0x80 };
    CHECK(flv_avc_seq_header(&b, sps, sizeof sps, pps, sizeof pps) == 0 && b.len == sizeof avc &&
          !memcmp(b.p, avc, sizeof avc), "avc seq header bytes");
    /* ADTS strip: 7-byte header (protection_absent=1) and 9-byte (=0) */
    static const uint8_t adts7[] = { 0xFF, 0xF1, 0x4C, 0x80, 0x01, 0x3F, 0xFC, 0xAA, 0xBB };
    CHECK(flv_aac_frame(&b, adts7, sizeof adts7) == 0 && b.len == 4 && b.p[0] == 0xAF &&
          b.p[1] == 1 && b.p[2] == 0xAA, "adts 7-byte strip");
    static const uint8_t adts9[] = { 0xFF, 0xF0, 0x4C, 0x80, 0x01, 0x3F, 0xFC, 0x11, 0x22, 0xAA, 0xBB };
    CHECK(flv_aac_frame(&b, adts9, sizeof adts9) == 0 && b.len == 4 && b.p[2] == 0xAA, "adts 9-byte strip");
    /* AVC frame: drop AUD/SPS/PPS, keep slice */
    static const uint8_t au[] = { 0, 0, 0, 1, 0x09, 0xF0, 0, 0, 0, 1, 0x67, 1, 2, 3, 0, 0, 1, 0x68, 4,
                                  0, 0, 0, 1, 0x65, 0x88, 0x99 };
    CHECK(flv_avc_frame(&b, au, sizeof au, 1, -2) == 0 && b.len == 5 + 4 + 3 && b.p[0] == 0x17 &&
          b.p[1] == 1 && b.p[2] == 0xFF && b.p[3] == 0xFF && b.p[4] == 0xFE && b.p[8] == 3 &&
          b.p[9] == 0x65, "avc frame strip + signed cts");
    bb_free(&b);
}

int main(int argc, char **argv) {
    unit_checks();
    if (fails) { fprintf(stderr, "unit checks failed\n"); return 1; }
    printf("unit checks OK\n");
    if (argc < 4) { fprintf(stderr, "usage: %s in.h264 in.aac out.flv\n", argv[0]); return 2; }

    size_t vlen = 0, alen = 0;
    uint8_t *v = slurp(argv[1], &vlen);
    uint8_t *a = slurp(argv[2], &alen);
    if (!v || !a) return 1;

    /* --- split the video into access units --- */
    size_t cap = 1024, nau = 0;
    au_t *aus = malloc(cap * sizeof(au_t));
    h264_nal_t *nals = malloc(sizeof(h264_nal_t) * 1000000);
    int nn = h264_split_annexb(v, vlen, nals, 1000000);
    if (nn > 1000000 || nn <= 0) { fprintf(stderr, "bad NAL count %d\n", nn); return 1; }
    int has_aud = 0;
    for (int i = 0; i < nn; i++) if (nals[i].type == H264_NAL_AUD) { has_aud = 1; break; }
    const uint8_t *sps = NULL, *pps = NULL;
    size_t sps_len = 0, pps_len = 0;
    int cur_open = 0;
    for (int i = 0; i < nn; i++) {
        int t = nals[i].type;
        if (t == H264_NAL_SPS && !sps) { sps = nals[i].data; sps_len = nals[i].len; }
        if (t == H264_NAL_PPS && !pps) { pps = nals[i].data; pps_len = nals[i].len; }
        /* start offset of this NAL's start code: walk back over 00 00 (00) 01 */
        size_t s = (size_t)(nals[i].data - v);
        size_t sc = s;
        while (sc > 0 && s - sc < 4 && (v[sc - 1] == 0 || (sc == s && v[sc - 1] == 1))) sc--;
        int starts = has_aud ? (t == H264_NAL_AUD)
                             : ((t == H264_NAL_SLICE || t == H264_NAL_IDR) && !cur_open);
        if (!has_aud && (t == H264_NAL_SLICE || t == H264_NAL_IDR)) cur_open = 1;
        if (!has_aud && t != H264_NAL_SLICE && t != H264_NAL_IDR) cur_open = 0;
        if (starts) {
            if (nau == cap) { cap *= 2; aus = realloc(aus, cap * sizeof(au_t)); }
            aus[nau].off = sc;
            aus[nau].len = 0;
            aus[nau].key = 0;
            nau++;
        }
        if (nau && t == H264_NAL_IDR) aus[nau - 1].key = 1;
    }
    if (!sps || !pps || !nau) { fprintf(stderr, "no SPS/PPS/frames\n"); return 1; }
    for (size_t i = 0; i < nau; i++)
        aus[i].len = (i + 1 < nau ? aus[i + 1].off : vlen) - aus[i].off;

    /* --- ADTS frames --- */
    size_t acap = 1024, naf = 0, pos = 0;
    af_t *afs = malloc(acap * sizeof(af_t));
    while (pos + 7 <= alen) {
        if (a[pos] != 0xFF || (a[pos + 1] & 0xF0) != 0xF0) { fprintf(stderr, "ADTS sync lost at %zu\n", pos); return 1; }
        size_t fl = ((size_t)(a[pos + 3] & 3) << 11) | ((size_t)a[pos + 4] << 3) | (a[pos + 5] >> 5);
        if (fl < 7 || pos + fl > alen) break;
        if (naf == acap) { acap *= 2; afs = realloc(afs, acap * sizeof(af_t)); }
        afs[naf].off = pos; afs[naf].len = fl; naf++;
        pos += fl;
    }

    flv_file_t *f = flv_file_open(argv[3], 1, 1);
    if (!f) return 1;
    bytebuf_t b;
    bb_init(&b);
    flv_meta_t m = { 1280, 720, 60.0, 4000, 128, 48000, 2, 1, "test_flv" };
    int rc = 0;
    rc |= flv_onmetadata(&b, &m) || flv_file_write(f, FLV_TAG_SCRIPT, 0, b.p, b.len);
    rc |= flv_avc_seq_header(&b, sps, sps_len, pps, pps_len) || flv_file_write(f, FLV_TAG_VIDEO, 0, b.p, b.len);
    rc |= flv_aac_seq_header(&b, 48000, 2) || flv_file_write(f, FLV_TAG_AUDIO, 0, b.p, b.len);

    size_t vi = 0, ai = 0, keys = 0;
    while (vi < nau || ai < naf) {
        uint32_t vts = vi < nau ? (uint32_t)((vi * 1000 + 30) / 60) : 0xFFFFFFFFu;
        uint32_t ats = ai < naf ? (uint32_t)((ai * 1024ull * 1000 + 24000) / 48000) : 0xFFFFFFFFu;
        if (vi < nau && vts <= ats) {
            int r = flv_avc_frame(&b, v + aus[vi].off, aus[vi].len, aus[vi].key, 0);
            if (r) { fprintf(stderr, "avc_frame %zu rc=%d\n", vi, r); rc = 1; }
            else rc |= flv_file_write(f, FLV_TAG_VIDEO, vts, b.p, b.len);
            keys += aus[vi].key;
            vi++;
        } else {
            rc |= flv_aac_frame(&b, a + afs[ai].off, afs[ai].len) ||
                  flv_file_write(f, FLV_TAG_AUDIO, ats, b.p, b.len);
            ai++;
        }
    }
    flv_file_close(f);
    bb_free(&b);
    printf("video frames: %zu (keyframes %zu)\naudio frames: %zu\nsps %zu bytes, pps %zu bytes\n",
           nau, keys, naf, sps_len, pps_len);
    if (rc) { fprintf(stderr, "write errors\n"); return 1; }
    return 0;
}

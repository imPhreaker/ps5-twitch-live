/* Host stand-in for src/avcap.c, so src/stream.c can run on Linux.
 * Env: PTL_FAKE_H264 (Annex-B with AUDs), PTL_FAKE_AAC (ADTS), PTL_FAKE_FPS (default 60),
 *      PTL_FAKE_AUDIO_BUSY_S (OpenAudio returns BUSY for this many seconds, default 0),
 *      PTL_FAKE_VIDEO_FAIL_AT_S (ReadVideo starts failing at this second, like a game
 *      launch; the next avcap_open works again).
 * Video loops the file, paced in real time, PTS on a 240 kHz clock at info+0x08 like the
 * real Avcap2. Audio returns raw AAC (ADTS stripped) with PTS on the same clock. */
#include "avcap.h"
#include "h264.h"
#include "log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct avcap {
    uint8_t *v, *a;
    size_t vlen, alen;
    size_t *au_off, *au_len;
    int nau, vi;
    size_t *af_off, *af_len;
    int naf, ai;
    int fps;
    uint64_t t0_us, pts0, apts;
    int audio_open;
    uint64_t fail_at_us; /* 0 = never */
    uint64_t audio_ok_at;
    uint8_t sps[64], pps[64];
    size_t sps_len, pps_len;
    unsigned long long kf_req;
};

static uint8_t *slurp(const char *path, size_t *len) {
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)n);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    fclose(f);
    *len = (size_t)n;
    return b;
}

static uint64_t g_first_t0;

int avcap_global_init(void) { return 0; }
void avcap_log_support(void) {}

avcap_t *avcap_open(const avcap_cfg_t *cfg) {
    avcap_t *c = calloc(1, sizeof(*c));
    c->v = slurp(getenv("PTL_FAKE_H264"), &c->vlen);
    c->a = slurp(getenv("PTL_FAKE_AAC"), &c->alen);
    if (!c->v || !c->a) { plog("[avcap] fake: set PTL_FAKE_H264 / PTL_FAKE_AAC\n"); free(c); return NULL; }
    c->fps = getenv("PTL_FAKE_FPS") ? atoi(getenv("PTL_FAKE_FPS")) : (int)cfg->fps;
    int maxn = 200000;
    h264_nal_t *nals = malloc(sizeof(*nals) * (size_t)maxn);
    int nn = h264_split_annexb(c->v, c->vlen, nals, maxn);
    c->au_off = calloc((size_t)nn + 1, sizeof(size_t));
    c->au_len = calloc((size_t)nn + 1, sizeof(size_t));
    for (int i = 0; i < nn; i++) {
        if (nals[i].type == H264_NAL_SPS && !c->sps_len && nals[i].len <= 64) { memcpy(c->sps, nals[i].data, nals[i].len); c->sps_len = nals[i].len; }
        if (nals[i].type == H264_NAL_PPS && !c->pps_len && nals[i].len <= 64) { memcpy(c->pps, nals[i].data, nals[i].len); c->pps_len = nals[i].len; }
        if (nals[i].type == H264_NAL_AUD) c->au_off[c->nau++] = (size_t)(nals[i].data - 3 - c->v);
    }
    for (int i = 0; i < c->nau; i++)
        c->au_len[i] = (i + 1 < c->nau ? c->au_off[i + 1] : c->vlen) - c->au_off[i];
    free(nals);
    c->af_off = calloc(c->alen / 7 + 1, sizeof(size_t));
    c->af_len = calloc(c->alen / 7 + 1, sizeof(size_t));
    for (size_t pos = 0; pos + 7 <= c->alen;) {
        size_t fl = ((size_t)(c->a[pos + 3] & 3) << 11) | ((size_t)c->a[pos + 4] << 3) | (c->a[pos + 5] >> 5);
        if (c->a[pos] != 0xFF || fl < 7 || pos + fl > c->alen) break;
        c->af_off[c->naf] = pos + 7;
        c->af_len[c->naf] = fl - 7;
        c->naf++;
        pos += fl;
    }
    c->t0_us = mono_us();
    c->pts0 = 2389000000ULL; /* arbitrary large start, like the console */
    double busy = getenv("PTL_FAKE_AUDIO_BUSY_S") ? atof(getenv("PTL_FAKE_AUDIO_BUSY_S")) : 0;
    c->audio_ok_at = c->t0_us + (uint64_t)(busy * 1e6);
    static int opens;
    const char *fa = getenv("PTL_FAKE_VIDEO_FAIL_AT_S");
    if (fa && opens == 0) c->fail_at_us = c->t0_us + (uint64_t)(atof(fa) * 1e6);
    if (opens > 0) { /* reopened capture: continue on the same 240 kHz clock */
        c->pts0 += (c->t0_us - g_first_t0) * 240ULL / 1000ULL;
    } else {
        g_first_t0 = c->t0_us;
    }
    opens++;
    plog("[avcap] fake: %d AUs @%d fps, %d AAC frames, audio busy %.1f s\n", c->nau, c->fps, c->naf, busy);
    return c;
}

void avcap_close(avcap_t *c) {
    if (!c) return;
    plog("[avcap] fake closed (%llu keyframe requests)\n", c->kf_req);
    free(c->v); free(c->a); free(c->au_off); free(c->au_len); free(c->af_off); free(c->af_len);
    free(c);
}

void avcap_abandon(avcap_t *c) {
    plog("[avcap] fake abandoned\n");
    c->audio_open = 0;
}

void avcap_request_keyframe(avcap_t *c) { c->kf_req++; }

void avcap_get_sps_pps(const avcap_t *c, const uint8_t **sps, size_t *sps_len,
                       const uint8_t **pps, size_t *pps_len) {
    *sps = c->sps; *sps_len = c->sps_len; *pps = c->pps; *pps_len = c->pps_len;
}

static void sleep_until(uint64_t t_us) {
    uint64_t now = mono_us();
    if (t_us > now) usleep((useconds_t)(t_us - now));
}

int avcap_read_video(avcap_t *c, const uint8_t **data, uint8_t info[AVCAP_VINFO_SIZE]) {
    if (c->fail_at_us && mono_us() >= c->fail_at_us) {
        usleep(16000);
        return (int)0x80020003; /* any non-privacy error */
    }
    uint64_t frame = (uint64_t)c->vi;
    sleep_until(c->t0_us + frame * 1000000ULL / (uint64_t)c->fps);
    int i = c->vi % c->nau;
    c->vi++;
    memset(info, 0, AVCAP_VINFO_SIZE);
    uint64_t pts = c->pts0 + frame * 240000ULL / (uint64_t)c->fps;
    memcpy(info + 0x08, &pts, 8);
    *data = c->v + c->au_off[i];
    return (int)c->au_len[i];
}

int avcap_audio_open(avcap_t *c, uint32_t format, uint32_t bps) {
    (void)bps;
    if (format != 1) return -1;
    if (mono_us() < c->audio_ok_at) return AVCAP_ERR_BUSY;
    c->audio_open = 1;
    /* start audio PTS at "now" on the shared clock */
    c->apts = c->pts0 + (mono_us() - c->t0_us) * 240ULL / 1000ULL;
    c->ai = 0;
    return 0;
}

void avcap_audio_close(avcap_t *c) { c->audio_open = 0; }
int avcap_audio_is_open(const avcap_t *c) { return c->audio_open; }

int avcap_read_audio(avcap_t *c, const uint8_t **data, uint8_t info[AVCAP_AINFO_SIZE]) {
    if (!c->audio_open) return -1;
    uint64_t pts = c->apts + (uint64_t)c->ai * 5120ULL;
    uint64_t due = c->t0_us + (pts - c->pts0) * 1000ULL / 240ULL;
    sleep_until(due);
    int i = c->ai % c->naf;
    c->ai++;
    memset(info, 0, AVCAP_AINFO_SIZE);
    memcpy(info + 0x08, &pts, 8);
    *data = c->a + c->af_off[i];
    return (int)c->af_len[i];
}

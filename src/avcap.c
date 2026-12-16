/* Derived from stream/stream_avcap.c of ps5-discord-ng (c) 2026 geodox, MIT.
 * Kept: profile 5 (ShareScreen) video up to 1080p60 and audio OpenAudio.
 * Dropped: Remote Play 4K path (1440p/4K), libopus and the system Opus reader. */
#include "avcap.h"
#include "log.h"

#include <ps5/kernel.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern int sceKernelLoadStartModule(const char *path, size_t args, const void *argp,
                                    uint32_t flags, const void *opts, int *res);

typedef int (*fn_init_t)(void);
typedef int (*fn_term_t)(void);
typedef int (*fn_get_support_t)(void *info32);
typedef int (*fn_get_vout_mode_t)(uint32_t *mode);
typedef int (*fn_query_mem_t)(const void *q90, uint64_t *size_a, uint64_t *size_b);
typedef int (*fn_alloc_mem_t)(uint64_t size_a, uint64_t size_b, void *out_a, void *out_b);
typedef int (*fn_free_mem_t)(void *a, void *b);
typedef int (*fn_open_video_t)(uint64_t *handle, const void *block, uint32_t flags);
typedef int (*fn_open_audio_t)(uint64_t *handle, const void *params, uint32_t flags);
typedef int (*fn_handle_t)(uint64_t handle);
typedef int (*fn_get_non_vcl2_t)(const void *req28, void *out1a8);
typedef int (*fn_read_video_t)(uint64_t handle, void *buf, uint64_t cap, void *info70, int flags);
typedef int (*fn_read_audio_t)(uint64_t handle, void *buf, uint64_t cap, void *info10, int flags);
typedef int (*fn_ra_slot_t)(uint32_t fid, uint32_t *slot, uint32_t *x);
typedef int (*fn_ra_change_state_t)(uint32_t fid, const char *state, uint32_t arg3, uint32_t pid);

#define RA_FID_SCREEN_SHARE 165u /* 0xa5: SCE_RESOURCE_ARBITRATOR_FEATURE_ID_SCREEN_SHARE */
#define VBUF_CAP 0x17e800u       /* largest encoded frame up to 1080p (upstream value) */
#define ABUF_CAP 0x2000u

static struct {
    int loaded;
    int is_1360;
    fn_init_t            Initialize;
    fn_term_t            Terminate;
    fn_get_support_t     GetSupportInformation;
    fn_get_vout_mode_t   GetVideoOutMode;
    fn_query_mem_t       QueryVideoEncoderMemorySize;
    fn_alloc_mem_t       AllocateVideoEncoderMemory;
    fn_free_mem_t        FreeEncoderVideoMemory;
    fn_open_video_t      OpenVideo;
    fn_open_audio_t      OpenAudio;
    fn_handle_t          Start;
    fn_handle_t          Stop;
    fn_handle_t          Close;
    fn_get_non_vcl2_t    GetNonVclNalUnitStream2;
    fn_read_video_t      ReadVideo;
    fn_read_audio_t      ReadAudio;
    fn_handle_t          RequestKeyFrame;
    fn_ra_slot_t         ra_slot;
    fn_ra_change_state_t ra_change_state;
} g_av;

struct avcap {
    avcap_cfg_t cfg;
    uint64_t vh, ah;
    int av_inited, ra_started, have_enc_mem, v_started, a_started;
    uint8_t enc_mem[0x50];
    uint8_t sps[0x80]; size_t sps_len;
    uint8_t pps[0x80]; size_t pps_len;
    uint8_t *vbuf;
    uint8_t *abuf;
    unsigned nothing_episodes;
};

static inline void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static inline uint64_t get64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

int avcap_global_init(void) {
    if (g_av.loaded) return 0;

    uint32_t fw_raw = kernel_get_fw_version();
    g_av.is_1360 = (((fw_raw >> 16) & 0xffff) >= 0x1340);
    plog("[avcap] fw=%#x is_1360=%d pid=%d\n", fw_raw, g_av.is_1360, (int)getpid());

    int res = 0;
    pid_t me = getpid();
    int h_libc = sceKernelLoadStartModule("/system/common/lib/libSceLibcInternal.sprx", 0, NULL, 0, NULL, &res);
    int h_ipmi = sceKernelLoadStartModule("/system/common/lib/libSceIpmi.sprx", 0, NULL, 0, NULL, &res);
    int h_avs  = sceKernelLoadStartModule("/system/common/lib/libSceAvSetting.sprx", 0, NULL, 0, NULL, &res);
    int h_ra   = sceKernelLoadStartModule("/system/common/lib/libSceResourceArbitrator.sprx", 0, NULL, 0, NULL, &res);
    plog("[avcap] preload libc=%#x ipmi=%#x avsetting=%#x ra=%#x\n", h_libc, h_ipmi, h_avs, h_ra);
    if (h_ra >= 0) {
        g_av.ra_slot         = (fn_ra_slot_t)kernel_dynlib_resolve(me, (uint32_t)h_ra, "rMJnXXj6GIo");
        g_av.ra_change_state = (fn_ra_change_state_t)kernel_dynlib_resolve(me, (uint32_t)h_ra, "CYjfezkWcaE");
    }

    int h = sceKernelLoadStartModule("/system/common/lib/libSceAvcap2.sprx", 0, NULL, 0, NULL, &res);
    if (h < 0) {
        plog("[avcap] LoadStart libSceAvcap2.sprx failed: %#x\n", h);
        return -1;
    }

#define R(field, nid) do { \
        g_av.field = (void *)kernel_dynlib_resolve(me, (uint32_t)h, nid); \
        if (!g_av.field) { plog("[avcap] FAIL resolve %s (%s)\n", #field, nid); return -1; } \
    } while (0)
    R(Initialize,                  "svzPXluOz8U");
    R(Terminate,                   "gojqghDU+1Y");
    R(GetSupportInformation,       "RW88AiwmL+Y");
    R(GetVideoOutMode,             "DHFDHdKAr9U");
    R(QueryVideoEncoderMemorySize, "Dht3tcbRoEY");
    R(AllocateVideoEncoderMemory,  "CYgd06bO5q0");
    R(FreeEncoderVideoMemory,      "96UQhNnBlxc");
    R(OpenVideo,                   "4jwUgirLFrA");
    R(OpenAudio,                   "3nHpE7Dp5SE");
    R(Start,                       "8CGNCwBsItI");
    R(Stop,                        "Z5dKK0xnQ8g");
    R(Close,                       "tR7gPe1i8hw");
    R(GetNonVclNalUnitStream2,     "VAFgNc0Pfp8");
    R(ReadVideo,                   "pN0hIQZsMzc");
    R(ReadAudio,                   "WhsHggqdwcg");
    R(RequestKeyFrame,             "YaXDckFygvw");
#undef R

    g_av.loaded = 1;
    plog("[avcap] resolved libSceAvcap2 NIDs (ra slot=%p change_state=%p)\n",
         (void *)g_av.ra_slot, (void *)g_av.ra_change_state);
    return 0;
}

void avcap_log_support(void) {
    if (!g_av.loaded) return;
    /* Same call as upstream probes/avcap2_probe.c (32-byte buffer). */
    uint8_t sup[32] = {0};
    int rc = g_av.GetSupportInformation(sup);
    char hex[3 * 32 + 1];
    for (int i = 0; i < 32; i++) {
        static const char d[] = "0123456789abcdef";
        hex[i * 3] = d[sup[i] >> 4];
        hex[i * 3 + 1] = d[sup[i] & 15];
        hex[i * 3 + 2] = ' ';
    }
    hex[sizeof(hex) - 1] = '\0';
    plog("[avcap] GetSupportInformation -> %#x: %s\n", rc, hex);
}

avcap_t *avcap_open(const avcap_cfg_t *cfg) {
    if (!g_av.loaded && avcap_global_init() != 0) return NULL;

    avcap_t *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->cfg = *cfg;

    const int delta = g_av.is_1360 ? 8 : 0;
    const uint32_t res_code = (cfg->height >= 1080) ? 4u : 3u;  /* 3=1280x720, 4=1920x1080 */
    const uint32_t fps_code = (cfg->fps >= 60) ? 1u : 0u;      /* 0=30fps, 1=60fps */
    const uint32_t fps_num  = (cfg->fps >= 60) ? 60u : 30u;
    const uint32_t bitrate  = cfg->bitrate ? cfg->bitrate : 4500000u;
    const uint32_t per_frame = (uint32_t)(((uint64_t)bitrate * 1001ULL) / ((uint64_t)fps_num * 1000ULL));
    int rc;

    plog("[avcap] open %ux%u@%u bitrate=%u per_frame=%u res_code=%u fps_code=%u full_screen=%u\n",
         cfg->width, cfg->height, fps_num, bitrate, per_frame, res_code, fps_code, cfg->full_screen);

    rc = g_av.Initialize();
    plog("[avcap] Initialize -> %#x\n", rc);
    if (rc < 0) goto fail;
    c->av_inited = 1;

    uint32_t vout_mode = 0;
    rc = g_av.GetVideoOutMode(&vout_mode);
    plog("[avcap] GetVideoOutMode -> %#x mode=%#x\n", rc, vout_mode);
    if (rc < 0) goto fail;

    if (g_av.ra_change_state) {
        rc = g_av.ra_change_state(RA_FID_SCREEN_SHARE, "RUNNING", 0, (uint32_t)getpid());
        plog("[avcap] RA ChangeState(165, RUNNING) -> %#x\n", rc);
        if (rc >= 0) c->ra_started = 1;
    }
    if (g_av.ra_slot) {
        uint32_t slot = 0xffffffffu, x = 0;
        rc = g_av.ra_slot(RA_FID_SCREEN_SHARE, &slot, &x);
        plog("[avcap] RA slot(165) -> rc=%#x slot=%#x x=%#x\n", rc, slot, x);
    }

    /* SPS / PPS */
    {
        uint8_t nreq[0x28] = {0}, nout[0x1a8] = {0};
        put64(nreq + 0x00, 0x28);
        put32(nreq + 0x08, 0);
        put32(nreq + 0x0c, 5); /* profile 5 = ShareScreen */
        put32(nreq + 0x10, res_code);
        put32(nreq + 0x14, fps_code);
        put32(nreq + 0x1c, 0); /* codec 0 = H.264 */
        put32(nreq + 0x20, RA_FID_SCREEN_SHARE);
        rc = g_av.GetNonVclNalUnitStream2(nreq, nout);
        plog("[avcap] GetNonVclNalUnitStream2 -> %#x\n", rc);
        if (rc >= 0) {
            uint64_t sl = get64(nout + 0x10), pl = get64(nout + 0x98);
            if (sl > 0 && sl <= sizeof(c->sps)) { memcpy(c->sps, nout + 0x18, (size_t)sl); c->sps_len = (size_t)sl; }
            if (pl > 0 && pl <= sizeof(c->pps)) { memcpy(c->pps, nout + 0xa0, (size_t)pl); c->pps_len = (size_t)pl; }
            plog("[avcap] SPS=%zu B PPS=%zu B (raw lens %llu/%llu)\n", c->sps_len, c->pps_len,
                 (unsigned long long)sl, (unsigned long long)pl);
        }
    }

    /* Encoder memory */
    {
        uint8_t q[0x90];
        memset(q, 0, sizeof(q));
        put64(q + 0x00, 0x90);
        put64(q + 0x08, 0x28);
        put32(q + 0x10, 0);
        put32(q + 0x14, 5);
        put32(q + 0x18, res_code);
        put32(q + 0x1c, fps_code);
        put32(q + 0x24, 0);
        put32(q + 0x28, RA_FID_SCREEN_SHARE);
        put64(q + 0x30, 0x58);
        put64(q + 0x38, 0x18);
        put64(q + 0x50, 0x10);
        q[0x58] = 1;
        put32(q + 0x5c, 9);
        put64(q + 0x60, 0x18);
        q[0x68] = 1;
        put32(q + 0x6c, 0xdc);

        uint64_t size_a = 0, size_b = 0;
        rc = g_av.QueryVideoEncoderMemorySize(q, &size_a, &size_b);
        plog("[avcap] QueryVideoEncoderMemorySize -> %#x a=%#llx b=%#llx\n", rc,
             (unsigned long long)size_a, (unsigned long long)size_b);
        if (rc < 0 || size_a == 0) goto fail;

        put64(c->enc_mem + 0x00, 0x50);
        put32(c->enc_mem + 0x08, 1);
        rc = g_av.AllocateVideoEncoderMemory(size_a, size_b, c->enc_mem + 0x10, c->enc_mem + 0x30);
        plog("[avcap] AllocateVideoEncoderMemory -> %#x\n", rc);
        if (rc < 0) goto fail;
        c->have_enc_mem = 1;
    }

    /* OpenVideo — block layout copied verbatim from upstream */
    uint32_t vsource;
    {
        uint8_t blk[0x300];
        memset(blk, 0, sizeof(blk));
        put64(blk + 0x000, (uint64_t)(0x2e0 + delta));
        put64(blk + 0x008, 0x28);
        put32(blk + 0x010, 0);
        put32(blk + 0x014, 5);
        put32(blk + 0x018, res_code);
        put32(blk + 0x01c, fps_code);
        put32(blk + 0x024, 0);
        put32(blk + 0x028, RA_FID_SCREEN_SHARE);

        put64(blk + 0x030, 0x58);
        put64(blk + 0x038, 0x18);
        put64(blk + 0x050, 0x10);
        blk[0x058] = 1;
        put32(blk + 0x05c, 9);
        put64(blk + 0x060, 0x18);
        blk[0x068] = 1;
        put32(blk + 0x06c, 0xdc);

        put64(blk + 0x088, 0x30);
        put32(blk + 0x090, 0xdc);

        put64(blk + 0x0b8, (uint64_t)(0xe0 + delta));
        put64(blk + 0x0c0, 0x20);
        put32(blk + 0x0c8, bitrate);
        put32(blk + 0x0cc, bitrate);
        put32(blk + 0x0d0, per_frame);
        put32(blk + 0x0d4, 0x23); /* unknown (upstream value) */
        put32(blk + 0x0d8, 0x33); /* unknown (upstream value) */
        put64(blk + 0x100, 0x20);
        blk[0x108] = 0;
        put32(blk + 0x10c, per_frame >> 3);

        memcpy(blk + 0x198 + delta, c->enc_mem, 0x50);
        put64(blk + 0x1e8 + delta, 8);
        put32(blk + 0x2a0 + delta, vout_mode);
        /* 1/5/7 = game layer only; +1 = whole screen incl. Home (upstream comment) */
        vsource = (vout_mode & 1) ? 5u : ((vout_mode & 2) ? 7u : 1u);
        if (cfg->full_screen) vsource++;
        put32(blk + 0x2a4 + delta, vsource);
        blk[0x2b4 + delta] = 1;

        rc = g_av.OpenVideo(&c->vh, blk, 0);
        plog("[avcap] OpenVideo(source=%u) -> %#x vh=%#llx\n", vsource, rc, (unsigned long long)c->vh);
        if (rc < 0) goto fail;
    }

    rc = g_av.Start(c->vh);
    plog("[avcap] Start(video) -> %#x\n", rc);
    if (rc < 0) goto fail;
    c->v_started = 1;
    rc = g_av.RequestKeyFrame(c->vh);
    plog("[avcap] RequestKeyFrame(initial) -> %#x\n", rc);

    c->vbuf = aligned_alloc(64, VBUF_CAP);
    c->abuf = aligned_alloc(64, ABUF_CAP);
    if (!c->vbuf || !c->abuf) { plog("[avcap] out of memory for buffers\n"); goto fail; }
    return c;

fail:
    plog("[avcap] open failed (last rc=%#x)\n", rc);
    avcap_close(c);
    return NULL;
}

void avcap_audio_close(avcap_t *c) {
    if (!c || !c->ah) return;
    if (c->a_started) g_av.Stop(c->ah);
    g_av.Close(c->ah);
    c->ah = 0;
    c->a_started = 0;
}

static void release(avcap_t *c) {
    avcap_audio_close(c);
    if (c->v_started && c->vh) g_av.Stop(c->vh);
    if (c->vh) g_av.Close(c->vh);
    if (c->have_enc_mem) g_av.FreeEncoderVideoMemory(c->enc_mem + 0x10, c->enc_mem + 0x30);
    if (c->av_inited) g_av.Terminate();
    if (c->ra_started && g_av.ra_change_state) {
        int rc = g_av.ra_change_state(RA_FID_SCREEN_SHARE, "STOP", 0, (uint32_t)getpid());
        plog("[avcap] RA ChangeState(165, STOP) -> %#x\n", rc);
    }
    c->vh = 0;
    c->v_started = c->have_enc_mem = c->av_inited = c->ra_started = 0;
}

void avcap_close(avcap_t *c) {
    if (!c) return;
    release(c);
    free(c->vbuf);
    free(c->abuf);
    free(c);
    plog("[avcap] closed\n");
}

void avcap_abandon(avcap_t *c) {
    if (!c) return;
    release(c);
    plog("[avcap] closed (object kept: a reader may still be blocked on it)\n");
}

void avcap_request_keyframe(avcap_t *c) {
    if (c && c->v_started && c->vh) g_av.RequestKeyFrame(c->vh);
}

void avcap_get_sps_pps(const avcap_t *c, const uint8_t **sps, size_t *sps_len,
                       const uint8_t **pps, size_t *pps_len) {
    *sps = c->sps; *sps_len = c->sps_len;
    *pps = c->pps; *pps_len = c->pps_len;
}

int avcap_read_video(avcap_t *c, const uint8_t **data, uint8_t info[AVCAP_VINFO_SIZE]) {
    if (!c || !c->v_started) return -1;
    memset(info, 0, AVCAP_VINFO_SIZE);
    int n = g_av.ReadVideo(c->vh, c->vbuf, VBUF_CAP, info, 0 /* blocking */);
    /* 0x81950002 = "nothing to read yet", not the end of the capture: on 13.60 it follows a
     * keyframe request. Read again; give up only after 2 s of nothing else. (Finding and
     * approach from ps5-discord-ng 1.0.1, (c) 2026 geodox, MIT.) */
    if (n == AVCAP_ERR_NOTHING_YET) {
        uint64_t t0 = mono_us();
        unsigned reads = 0;
        do {
            reads++;
            usleep(1000);
            memset(info, 0, AVCAP_VINFO_SIZE);
            n = g_av.ReadVideo(c->vh, c->vbuf, VBUF_CAP, info, 0);
        } while (n == AVCAP_ERR_NOTHING_YET && mono_us() - t0 < 2000000ULL);
        c->nothing_episodes++;
        if (n == AVCAP_ERR_NOTHING_YET)
            plog("[avcap] ReadVideo: only 0x81950002 for 2 s (%u reads)\n", reads);
        else if (c->nothing_episodes <= 3 || c->nothing_episodes % 100 == 0)
            plog("[avcap] ReadVideo: nothing to read yet x%u, then %#x (episode %u)\n", reads, (unsigned)n,
                 c->nothing_episodes);
    }
    *data = c->vbuf;
    return n;
}

int avcap_audio_open(avcap_t *c, uint32_t format, uint32_t bps) {
    if (!c) return -1;
    if (c->ah) avcap_audio_close(c);
    uint8_t ap[0x38] = {0};
    put64(ap + 0x00, 0x38);
    put64(ap + 0x08, 0x18);
    put32(ap + 0x10, 0);
    put32(ap + 0x14, 5); /* profile 5 = share ring */
    put32(ap + 0x18, format);
    if (format != AVCAP_AUDIO_PCM) {
        /* Upstream fills these for format 2 (Opus). Using them for other encoded
         * formats is an ASSUMPTION. */
        put32(ap + 0x1c, RA_FID_SCREEN_SHARE);
        put32(ap + 0x28, bps ? bps : 128000u);
        put32(ap + 0x30, 0);
    }
    uint64_t ah = 0;
    int rc = g_av.OpenAudio(&ah, ap, 0);
    if (rc < 0) return rc;
    c->ah = ah;
    rc = g_av.Start(ah);
    if (rc < 0) {
        g_av.Close(ah);
        c->ah = 0;
        return rc;
    }
    c->a_started = 1;
    return 0;
}

int avcap_audio_is_open(const avcap_t *c) { return c && c->a_started; }

int avcap_read_audio(avcap_t *c, const uint8_t **data, uint8_t info[AVCAP_AINFO_SIZE]) {
    if (!c || !c->a_started) return -1;
    memset(info, 0, AVCAP_AINFO_SIZE);
    int n = g_av.ReadAudio(c->ah, c->abuf, ABUF_CAP, info, 0 /* blocking */);
    *data = c->abuf;
    return n;
}


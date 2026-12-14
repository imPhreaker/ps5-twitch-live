/* ps5-twitch-live — phase 1: isolated capture test.
 *
 * Captures hardware H.264 + PCM audio for N seconds into /data/ps5-twitch-live/:
 *   capture.h264        Annex-B elementary stream (SPS/PPS added before IDRs when missing)
 *   capture.wav         48 kHz stereo s16 (converted from Avcap2 float32)
 *   video_frames.csv    one line per video frame (timing, raw info fields, NAL/slice types)
 *   audio_chunks.csv    one line per ReadAudio chunk
 *   ps5-twitch-live.log detailed log
 * Optional settings in /data/ps5-twitch-live/capture.ini (see README).
 *
 * Based on ps5-discord-ng (c) 2026 geodox, MIT. */
#include "avcap.h"
#include "h264.h"
#include "log.h"
#include "version.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define DATA_DIR   "/data/ps5-twitch-live"
#define LOG_PATH   DATA_DIR "/ps5-twitch-live.log"
#define INI_PATH   DATA_DIR "/capture.ini"
#define H264_PATH  DATA_DIR "/capture.h264"
#define WAV_PATH   DATA_DIR "/capture.wav"
#define VCSV_PATH  DATA_DIR "/video_frames.csv"
#define ACSV_PATH  DATA_DIR "/audio_chunks.csv"
#define FMT1_PATH  DATA_DIR "/probe_audio_fmt1.bin"

/* ---- Settings -------------------------------------------------------------- */
static struct {
    uint32_t seconds;
    uint32_t width, height, fps, bitrate_kbps;
    uint32_t full_screen;
    uint32_t force_idr_after_s;  /* 0 = never force; else force IDRs from this second on */
    uint32_t idr_interval_ms;
    uint32_t probe_audio_fmt1;
} S = { 30, 1920, 1080, 60, 6000, 0, 15, 2000, 1 };

static void apply_preset(const char *v) {
    if (!strcmp(v, "720p30"))       { S.width = 1280; S.height = 720;  S.fps = 30; S.bitrate_kbps = 3000; }
    else if (!strcmp(v, "720p60"))  { S.width = 1280; S.height = 720;  S.fps = 60; S.bitrate_kbps = 4500; }
    else if (!strcmp(v, "1080p30")) { S.width = 1920; S.height = 1080; S.fps = 30; S.bitrate_kbps = 4500; }
    else if (!strcmp(v, "1080p60")) { S.width = 1920; S.height = 1080; S.fps = 60; S.bitrate_kbps = 6000; }
    else plog("[main] ini: unknown preset '%s' ignored\n", v);
}

static void load_ini(void) {
    FILE *f = fopen(INI_PATH, "rb");
    if (!f) { plog("[main] no %s, using defaults\n", INI_PATH); return; }
    char line[160];
    /* preset first, so explicit keys after it override */
    while (fgets(line, sizeof(line), f)) {
        char k[64], v[64];
        if (line[0] == '#' || line[0] == ';') continue;
        if (sscanf(line, " %63[^= ] = %63s", k, v) != 2) continue;
        if (!strcmp(k, "preset")) apply_preset(v);
    }
    rewind(f);
    while (fgets(line, sizeof(line), f)) {
        char k[64], v[64];
        if (line[0] == '#' || line[0] == ';') continue;
        if (sscanf(line, " %63[^= ] = %63s", k, v) != 2) continue;
        unsigned long n = strtoul(v, NULL, 10);
        if      (!strcmp(k, "preset")) continue;
        else if (!strcmp(k, "seconds")) S.seconds = (uint32_t)n;
        else if (!strcmp(k, "bitrate_kbps")) S.bitrate_kbps = (uint32_t)n;
        else if (!strcmp(k, "full_screen")) S.full_screen = (uint32_t)n;
        else if (!strcmp(k, "force_idr_after_s")) S.force_idr_after_s = (uint32_t)n;
        else if (!strcmp(k, "idr_interval_ms")) S.idr_interval_ms = (uint32_t)n;
        else if (!strcmp(k, "probe_audio_fmt1")) S.probe_audio_fmt1 = (uint32_t)n;
        else plog("[main] ini: unknown key '%s' ignored\n", k);
    }
    fclose(f);
    if (S.seconds < 5) S.seconds = 5;
    if (S.seconds > 600) S.seconds = 600;
    if (S.idr_interval_ms < 500) S.idr_interval_ms = 500;
}

/* ---- Shared state -------------------------------------------------------------- */
static avcap_t *g_cap;
static uint64_t g_t_start, g_t_end;
static atomic_int g_video_done, g_audio_done;

static void hex_dump(char *out, size_t cap, const uint8_t *p, size_t n) {
    static const char d[] = "0123456789abcdef";
    size_t o = 0;
    for (size_t i = 0; i < n && o + 3 < cap; i++) {
        out[o++] = d[p[i] >> 4];
        out[o++] = d[p[i] & 15];
        if ((i & 7) == 7 && i + 1 < n) out[o++] = ' ';
    }
    out[o] = '\0';
}

static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

/* ---- Video -------------------------------------------------------------------- */
typedef struct {
    uint64_t n, min, max, sum;
} stat_t;

static void stat_add(stat_t *s, uint64_t v) {
    if (!s->n || v < s->min) s->min = v;
    if (!s->n || v > s->max) s->max = v;
    s->sum += v;
    s->n++;
}

static void stat_log(const char *tag, const char *what, const stat_t *s, const char *unit) {
    if (!s->n) { plog("%s %s: no samples\n", tag, what); return; }
    plog("%s %s: n=%llu min=%llu avg=%llu max=%llu %s\n", tag, what,
         (unsigned long long)s->n, (unsigned long long)s->min,
         (unsigned long long)(s->sum / s->n), (unsigned long long)s->max, unit);
}

static void log_sps(const uint8_t *sps_raw, size_t sps_len) {
    size_t l = 0;
    const uint8_t *nal = h264_skip_start_code(sps_raw, sps_len, &l);
    h264_sps_info_t si;
    int rc = h264_parse_sps(nal, l, &si);
    char hex[300];
    hex_dump(hex, sizeof(hex), sps_raw, sps_len > 64 ? 64 : sps_len);
    plog("[avcap] SPS bytes: %s\n", hex);
    if (rc != 0) { plog("[avcap] SPS parse failed (%d)\n", rc); return; }
    plog("[avcap] SPS profile=%d constraints=%#x level=%d chroma=%d %dx%d frame_mbs_only=%d "
         "poc_type=%d ref_frames=%d log2_max_frame_num=%d\n",
         si.profile_idc, si.constraint_flags, si.level_idc, si.chroma_format_idc,
         si.width, si.height, si.frame_mbs_only, si.poc_type, si.max_num_ref_frames,
         si.log2_max_frame_num);
    plog("[avcap] SPS vui=%d timing=%d (units_in_tick=%u time_scale=%u) restriction=%d "
         "max_num_reorder_frames=%d max_dec_frame_buffering=%d\n",
         si.vui_present, si.timing_info_present, si.num_units_in_tick, si.time_scale,
         si.bitstream_restriction, si.max_num_reorder_frames, si.max_dec_frame_buffering);
}

static void *video_thread(void *arg) {
    (void)arg;
    FILE *vf = fopen(H264_PATH, "wb");
    FILE *csv = fopen(VCSV_PATH, "wb");
    if (!vf || !csv) plog("[avcap] cannot open output files (errno %d)\n", errno);
    if (csv) fprintf(csv, "idx,mono_us,info_u64_00,info_u64_08,info_u32_14,info_u32_18,"
                          "size,nals,slice_type,idr,inband_sps,forced_req\n");

    const uint8_t *sps, *pps;
    size_t sps_len, pps_len;
    avcap_get_sps_pps(g_cap, &sps, &sps_len, &pps, &pps_len);
    static const uint8_t sc[4] = {0, 0, 0, 1};

    uint64_t idx = 0, privacy = 0, bytes = 0, idr_count = 0, prepended = 0, slice_hist[6] = {0};
    uint64_t last_idr_us = 0, last_idr_idx = 0, last_info0 = 0, last_mono = 0;
    stat_t idr_nat_ms = {0}, idr_nat_frames = {0}, idr_frc_ms = {0}, idr_frc_frames = {0};
    stat_t frame_dt_us = {0}, info0_dt = {0}, size_idr = {0}, size_p = {0}, req_latency = {0};
    uint64_t force_from = S.force_idr_after_s ? g_t_start + (uint64_t)S.force_idr_after_s * 1000000ULL : 0;
    uint64_t next_force = force_from;
    uint64_t pending_req_us = 0;
    int forced_phase_logged = 0;
    uint64_t win_t = g_t_start, win_frames = 0, win_bytes = 0, win_idr = 0;
    h264_nal_t nals[32];

    plog("[avcap] video thread started (force IDR every %u ms from t=%us; 0=never)\n",
         S.idr_interval_ms, S.force_idr_after_s);

    while (mono_us() < g_t_end) {
        uint64_t now = mono_us();
        int forced_req = 0;
        if (force_from && now >= next_force) {
            if (!forced_phase_logged) { plog("[avcap] --- forced-IDR phase starts ---\n"); forced_phase_logged = 1; }
            avcap_request_keyframe(g_cap);
            forced_req = 1;
            if (!pending_req_us) pending_req_us = now;
            next_force += (uint64_t)S.idr_interval_ms * 1000ULL;
        }

        uint8_t info[AVCAP_VINFO_SIZE];
        const uint8_t *data = NULL;
        int n = avcap_read_video(g_cap, &data, info);
        uint64_t t = mono_us();
        if (n == AVCAP_ERR_PRIVACY) {
            if (privacy++ == 0) plog("[avcap] ReadVideo: privacy-guarded screen (%#x), skipping\n", n);
            usleep(10000);
            continue;
        }
        if (n < 0) { plog("[avcap] ReadVideo error %#x, stopping video\n", n); break; }
        if (n == 0) continue;

        int cnt = h264_split_annexb(data, (size_t)n, nals, 32);
        int is_idr = 0, inband_sps = 0, st = -1;
        char types[96];
        size_t tl = 0;
        types[0] = '\0';
        for (int i = 0; i < cnt && i < 32; i++) {
            if (nals[i].type == H264_NAL_IDR) is_idr = 1;
            if (nals[i].type == H264_NAL_SPS) inband_sps = 1;
            if (st < 0 && (nals[i].type == H264_NAL_SLICE || nals[i].type == H264_NAL_IDR))
                st = h264_slice_type(&nals[i]);
            if (tl + 5 < sizeof(types))
                tl += (size_t)snprintf(types + tl, sizeof(types) - tl, "%s%d", i ? "-" : "", nals[i].type);
        }
        if (st >= 0 && st < 5) slice_hist[st]++; else slice_hist[5]++;

        uint64_t info0 = rd64(info);
        if (idx > 0) {
            stat_add(&frame_dt_us, t - last_mono);
            if (info0 >= last_info0) stat_add(&info0_dt, info0 - last_info0);
        }
        last_info0 = info0;
        last_mono = t;

        if (idx < 5 || (is_idr && idr_count < 6)) {
            char hex[AVCAP_VINFO_SIZE * 2 + 16];
            hex_dump(hex, sizeof(hex), info, AVCAP_VINFO_SIZE);
            plog("[avcap] frame %llu: %d B nals=%s slice=%s idr=%d info=%s\n",
                 (unsigned long long)idx, n, types, h264_slice_type_name(st), is_idr, hex);
        }

        if (is_idr) {
            idr_count++;
            win_idr++;
            stat_add(&size_idr, (uint64_t)n);
            int forced_phase = force_from && t >= force_from;
            if (last_idr_us) {
                uint64_t dms = (t - last_idr_us) / 1000ULL, dfr = idx - last_idr_idx;
                if (forced_phase) { stat_add(&idr_frc_ms, dms); stat_add(&idr_frc_frames, dfr); }
                else { stat_add(&idr_nat_ms, dms); stat_add(&idr_nat_frames, dfr); }
                plog("[avcap] IDR #%llu at frame %llu: +%llu ms / +%llu frames since previous (%s)\n",
                     (unsigned long long)idr_count, (unsigned long long)idx,
                     (unsigned long long)dms, (unsigned long long)dfr, forced_phase ? "forced phase" : "natural");
            } else {
                plog("[avcap] first IDR at frame %llu (%llu ms after start)\n",
                     (unsigned long long)idx, (unsigned long long)((t - g_t_start) / 1000ULL));
            }
            if (pending_req_us) { stat_add(&req_latency, (t - pending_req_us) / 1000ULL); pending_req_us = 0; }
            last_idr_us = t;
            last_idr_idx = idx;
        } else {
            stat_add(&size_p, (uint64_t)n);
        }

        if (vf) {
            if (is_idr && !inband_sps && sps_len && pps_len) {
                /* sps/pps from Avcap2 may already carry a start code: write as-is if so */
                size_t sl, pl;
                const uint8_t *s = h264_skip_start_code(sps, sps_len, &sl);
                const uint8_t *p = h264_skip_start_code(pps, pps_len, &pl);
                fwrite(sc, 1, 4, vf); fwrite(s, 1, sl, vf);
                fwrite(sc, 1, 4, vf); fwrite(p, 1, pl, vf);
                prepended++;
            }
            fwrite(data, 1, (size_t)n, vf);
        }
        if (csv) fprintf(csv, "%llu,%llu,%llu,%llu,%u,%u,%d,%s,%s,%d,%d,%d\n",
                         (unsigned long long)idx, (unsigned long long)(t - g_t_start),
                         (unsigned long long)info0, (unsigned long long)rd64(info + 8),
                         rd32(info + 0x14), rd32(info + 0x18), n, types,
                         h264_slice_type_name(st), is_idr, inband_sps, forced_req);

        bytes += (uint64_t)n;
        win_frames++;
        win_bytes += (uint64_t)n;
        idx++;
        if (t - win_t >= 5000000ULL) {
            uint64_t dt = t - win_t;
            plog("[avcap] video last %.1fs: %.1f fps, %llu kbps, %llu IDR\n", (double)dt / 1e6,
                 (double)win_frames * 1e6 / (double)dt,
                 (unsigned long long)(win_bytes * 8ULL * 1000ULL / dt), (unsigned long long)win_idr);
            win_t = t; win_frames = win_bytes = win_idr = 0;
        }
    }

    double secs = (double)(mono_us() - g_t_start) / 1e6;
    plog("[avcap] ===== video summary =====\n");
    plog("[avcap] frames=%llu (%.2f fps avg) bytes=%llu (%.0f kbps avg) privacy_skips=%llu\n",
         (unsigned long long)idx, (double)idx / secs, (unsigned long long)bytes,
         (double)bytes * 8.0 / secs / 1000.0, (unsigned long long)privacy);
    plog("[avcap] IDR frames=%llu, SPS/PPS prepended by us=%llu\n",
         (unsigned long long)idr_count, (unsigned long long)prepended);
    plog("[avcap] slice types of first slice: P=%llu B=%llu I=%llu SP=%llu SI=%llu unparsed=%llu\n",
         (unsigned long long)slice_hist[0], (unsigned long long)slice_hist[1],
         (unsigned long long)slice_hist[2], (unsigned long long)slice_hist[3],
         (unsigned long long)slice_hist[4], (unsigned long long)slice_hist[5]);
    stat_log("[avcap]", "natural IDR interval", &idr_nat_ms, "ms");
    stat_log("[avcap]", "natural IDR interval", &idr_nat_frames, "frames");
    stat_log("[avcap]", "forced IDR interval", &idr_frc_ms, "ms");
    stat_log("[avcap]", "forced IDR interval", &idr_frc_frames, "frames");
    stat_log("[avcap]", "RequestKeyFrame -> IDR latency", &req_latency, "ms");
    stat_log("[avcap]", "frame arrival delta (mono)", &frame_dt_us, "us");
    stat_log("[avcap]", "info+0x00 delta (unit unknown)", &info0_dt, "units");
    if (frame_dt_us.n && info0_dt.n && frame_dt_us.sum)
        plog("[avcap] info+0x00 units per mono microsecond ~ %.4f (1.0 => us, 0.09 => 90 kHz, 0.001 => ms)\n",
             (double)info0_dt.sum / (double)info0_dt.n / ((double)frame_dt_us.sum / (double)frame_dt_us.n));
    stat_log("[avcap]", "IDR frame size", &size_idr, "bytes");
    stat_log("[avcap]", "non-IDR frame size", &size_p, "bytes");

    if (vf) fclose(vf);
    if (csv) fclose(csv);
    atomic_store(&g_video_done, 1);
    return NULL;
}

/* ---- Audio -------------------------------------------------------------------- */
static void wav_header(FILE *f, uint32_t data_bytes) {
    uint8_t h[44];
    const uint32_t rate = 48000, ch = 2, bits = 16, byte_rate = rate * ch * bits / 8;
    memcpy(h, "RIFF", 4);
    uint32_t v = 36 + data_bytes; memcpy(h + 4, &v, 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    v = 16; memcpy(h + 16, &v, 4);
    uint16_t s = 1; memcpy(h + 20, &s, 2);              /* PCM */
    s = (uint16_t)ch; memcpy(h + 22, &s, 2);
    memcpy(h + 24, &rate, 4);
    memcpy(h + 28, &byte_rate, 4);
    s = (uint16_t)(ch * bits / 8); memcpy(h + 32, &s, 2);
    s = (uint16_t)bits; memcpy(h + 34, &s, 2);
    memcpy(h + 36, "data", 4);
    memcpy(h + 40, &data_bytes, 4);
    fseek(f, 0, SEEK_SET);
    fwrite(h, 1, sizeof(h), f);
}

static void *audio_thread(void *arg) {
    (void)arg;
    FILE *wf = fopen(WAV_PATH, "wb");
    FILE *csv = fopen(ACSV_PATH, "wb");
    if (wf) wav_header(wf, 0);
    if (csv) fprintf(csv, "idx,mono_us,bytes,info_u64_00,info_u64_08,peak\n");

    uint64_t idx = 0, frames = 0, nonzero = 0, open_attempts = 0, first_us = 0;
    uint64_t last_info0 = 0, last_mono = 0;
    stat_t chunk_bytes = {0}, chunk_dt = {0}, info0_dt = {0};
    float peak_all = 0.0f;
    int16_t pcm16[ (0x2000 / 4) ];

    plog("[aac] audio thread started (PCM float32 capture; AAC comes in phase 2)\n");
    while (mono_us() < g_t_end) {
        if (!avcap_audio_is_open(g_cap)) {
            int rc = avcap_audio_open(g_cap, AVCAP_AUDIO_PCM, 0);
            open_attempts++;
            if (rc == 0) {
                plog("[avcap] OpenAudio(PCM) ok after %llu attempt(s)\n", (unsigned long long)open_attempts);
            } else {
                if (open_attempts == 1 || open_attempts % 5 == 0)
                    plog("[avcap] OpenAudio(PCM) -> %#x%s (attempt %llu)\n", rc,
                         rc == AVCAP_ERR_BUSY ? " busy: no game running?" : "",
                         (unsigned long long)open_attempts);
                usleep(1000000);
                continue;
            }
        }
        uint8_t info[AVCAP_AINFO_SIZE];
        const uint8_t *data = NULL;
        int n = avcap_read_audio(g_cap, &data, info);
        uint64_t t = mono_us();
        if (n < 0) { plog("[avcap] ReadAudio error %#x, stopping audio\n", n); break; }
        if (n == 0) continue;
        if (!first_us) first_us = t;

        const float *f = (const float *)data;
        size_t samples = (size_t)n / sizeof(float);
        float peak = 0.0f;
        for (size_t i = 0; i < samples && i < sizeof(pcm16) / sizeof(pcm16[0]); i++) {
            float x = f[i];
            float a = fabsf(x);
            if (a > peak) peak = a;
            if (a > 1e-6f) nonzero++;
            if (x > 1.0f) x = 1.0f;
            if (x < -1.0f) x = -1.0f;
            pcm16[i] = (int16_t)lrintf(x * 32767.0f);
        }
        if (peak > peak_all) peak_all = peak;
        if (wf) fwrite(pcm16, sizeof(int16_t), samples, wf);
        frames += samples / 2;

        uint64_t info0 = rd64(info);
        if (idx < 5) {
            char hex[64];
            hex_dump(hex, sizeof(hex), info, AVCAP_AINFO_SIZE);
            plog("[avcap] audio chunk %llu: %d B (%zu frames) info=%s peak=%.4f\n",
                 (unsigned long long)idx, n, samples / 2, hex, (double)peak);
        }
        stat_add(&chunk_bytes, (uint64_t)n);
        if (idx > 0) {
            stat_add(&chunk_dt, t - last_mono);
            if (info0 >= last_info0) stat_add(&info0_dt, info0 - last_info0);
        }
        last_info0 = info0;
        last_mono = t;
        if (csv) fprintf(csv, "%llu,%llu,%d,%llu,%llu,%.5f\n", (unsigned long long)idx,
                         (unsigned long long)(t - g_t_start), n, (unsigned long long)info0,
                         (unsigned long long)rd64(info + 8), (double)peak);
        idx++;
    }
    avcap_audio_close(g_cap);

    plog("[avcap] ===== audio summary =====\n");
    plog("[avcap] chunks=%llu frames=%llu (%.2f s at 48 kHz) nonzero_samples=%llu peak=%.4f\n",
         (unsigned long long)idx, (unsigned long long)frames, (double)frames / 48000.0,
         (unsigned long long)nonzero, (double)peak_all);
    if (first_us && last_mono > first_us && frames)
        plog("[avcap] measured audio rate ~ %.0f frames/s (expect 48000)\n",
             (double)frames * 1e6 / (double)(last_mono - first_us));
    stat_log("[avcap]", "audio chunk size", &chunk_bytes, "bytes");
    stat_log("[avcap]", "audio chunk arrival delta", &chunk_dt, "us");
    stat_log("[avcap]", "audio info+0x00 delta (unit unknown)", &info0_dt, "units");

    if (wf) {
        wav_header(wf, (uint32_t)(frames * 4));
        fclose(wf);
    }
    if (csv) fclose(csv);
    atomic_store(&g_audio_done, 1);
    return NULL;
}

/* ---- Audio format 1 probe (ASSUMPTION: format 1 might be AAC) -------------------- */
static atomic_int g_probe_done;

static void *fmt1_probe_thread(void *arg) {
    (void)arg;
    int rc = avcap_audio_open(g_cap, 1u, 128000u);
    plog("[avcap] PROBE OpenAudio(format=1, 128 kbps) -> %#x\n", rc);
    if (rc == AVCAP_ERR_BUSY) plog("[avcap] PROBE: busy (no game running?) — inconclusive\n");
    if (rc == 0) {
        FILE *f = fopen(FMT1_PATH, "wb");
        for (int i = 0; i < 20; i++) {
            uint8_t info[AVCAP_AINFO_SIZE];
            const uint8_t *data = NULL;
            int n = avcap_read_audio(g_cap, &data, info);
            if (n < 0) { plog("[avcap] PROBE ReadAudio[%d] -> %#x\n", i, n); break; }
            char head[64], ih[64];
            hex_dump(head, sizeof(head), data, n > 16 ? 16 : (size_t)n);
            hex_dump(ih, sizeof(ih), info, AVCAP_AINFO_SIZE);
            plog("[avcap] PROBE chunk %d: %d B head=%s info=%s%s\n", i, n, head, ih,
                 (n >= 2 && data[0] == 0xff && (data[1] & 0xf0) == 0xf0) ? "  <- ADTS sync word (AAC?)" : "");
            if (f && n > 0) {
                uint32_t len = (uint32_t)n;
                fwrite(&len, 4, 1, f); /* length-prefixed chunks */
                fwrite(data, 1, (size_t)n, f);
            }
        }
        if (f) fclose(f);
        avcap_audio_close(g_cap);
    }
    atomic_store(&g_probe_done, 1);
    return NULL;
}

static int wait_flag(atomic_int *flag, int ms) {
    for (int t = 0; t < ms; t += 50) {
        if (atomic_load(flag)) return 1;
        usleep(50000);
    }
    return atomic_load(flag);
}

int main(void) {
    mkdir(DATA_DIR, 0755);
    log_open(LOG_PATH);
    plog("[main] ps5-twitch-live %s phase-1 capture test, pid %d\n", PTL_VERSION_FULL, (int)getpid());
    load_ini();
    plog("[main] settings: %ux%u@%u %u kbps, %u s, full_screen=%u, force_idr_after_s=%u, "
         "idr_interval_ms=%u, probe_audio_fmt1=%u\n",
         S.width, S.height, S.fps, S.bitrate_kbps, S.seconds, S.full_screen,
         S.force_idr_after_s, S.idr_interval_ms, S.probe_audio_fmt1);

    if (avcap_global_init() != 0) {
        notify("ps5-twitch-live: falha ao carregar libSceAvcap2 (veja o log)");
        log_close();
        return 1;
    }
    avcap_log_support();

    avcap_cfg_t cfg = { S.width, S.height, S.fps, S.bitrate_kbps * 1000u, S.full_screen };
    g_cap = avcap_open(&cfg);
    if (!g_cap) {
        notify("ps5-twitch-live: falha ao abrir a captura (veja o log)");
        log_close();
        return 1;
    }

    const uint8_t *sps, *pps;
    size_t sps_len, pps_len;
    avcap_get_sps_pps(g_cap, &sps, &sps_len, &pps, &pps_len);
    if (sps_len) log_sps(sps, sps_len);
    else plog("[avcap] WARNING: no SPS from GetNonVclNalUnitStream2\n");

    notify("ps5-twitch-live: capturando %u s...", S.seconds);
    g_t_start = mono_us();
    g_t_end = g_t_start + (uint64_t)S.seconds * 1000000ULL;

    pthread_t vt, at;
    int v_ok = pthread_create(&vt, NULL, video_thread, NULL) == 0;
    int a_ok = pthread_create(&at, NULL, audio_thread, NULL) == 0;
    if (!v_ok) atomic_store(&g_video_done, 1);
    if (!a_ok) atomic_store(&g_audio_done, 1);

    /* Threads end at the deadline; a blocked Read gets 5 extra seconds. */
    int wait_ms = (int)S.seconds * 1000 + 5000;
    int vdone = wait_flag(&g_video_done, wait_ms);
    int adone = wait_flag(&g_audio_done, 3000);
    if (vdone && v_ok) pthread_join(vt, NULL);
    if (adone && a_ok) pthread_join(at, NULL);
    if (!vdone) plog("[main] WARNING: video thread still blocked in ReadVideo\n");
    if (!adone) plog("[main] WARNING: audio thread still blocked in ReadAudio\n");

    if (S.probe_audio_fmt1 && adone) {
        pthread_t pt;
        if (pthread_create(&pt, NULL, fmt1_probe_thread, NULL) == 0) {
            if (wait_flag(&g_probe_done, 5000)) {
                pthread_join(pt, NULL);
            } else {
                plog("[avcap] PROBE: format 1 opened but ReadAudio blocked for 5 s — exiting without close\n");
                notify("ps5-twitch-live: captura salva (probe de audio travou; reinicie se a captura falhar)");
                log_close();
                _exit(0);
            }
        }
    }

    if (vdone && adone) avcap_close(g_cap);
    notify("ps5-twitch-live: captura concluida. Arquivos em %s", DATA_DIR);
    plog("[main] done\n");
    log_close();
    return 0;
}

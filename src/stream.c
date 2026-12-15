/* Capture -> FLV -> RTMP pipeline.
 *
 * video thread : ReadVideo -> FLV AVC body -> queue      (requests an IDR every 2 s)
 * audio thread : hardware AAC (OpenAudio format 1) -> FLV AAC body -> queue;
 *                while no game runs (OpenAudio busy) it sends silent AAC frames
 * sender thread: owns the RTMP connection, (re)connects, sends headers, drops
 *                everything until a keyframe after each (re)connect or overload.
 *
 * Timestamps: video and audio info+0x08 are PTS on one 240 kHz clock (phase 1).
 * FLV ms = (pts - base) / 240, where base is the first keyframe of each connection. */
#include "stream.h"

#include "avcap.h"
#include "bytebuf.h"
#include "flv.h"
#include "h264.h"
#include "log.h"
#include "recorder.h"
#include "rtmp.h"
#include "version.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define AVCAP_AUDIO_AAC   1u      /* phase 1: format 1 = raw AAC-LC 48 kHz stereo */
#define HW_HZ             240000u /* Avcap2 PTS clock */
#define AAC_FRAME_TICKS   5120u   /* 1024 samples at 48 kHz in 240 kHz ticks */
#define IDR_INTERVAL_TICKS (2u * HW_HZ)
#define IDR_EARLY_TICKS   6000u   /* ask 25 ms early: the IDR arrives 1-2 frames later */
#define QUEUE_MAX_MS      4000
#define QUEUE_MAX_BYTES   (16u << 20)

/* Silent AAC-LC stereo frame (ffmpeg aac encoder, decodes to -91 dB). */
static const uint8_t AAC_SILENCE[] = { 0x21, 0x10, 0x04, 0x60, 0x8c, 0x1c };

/* ---- packet queue ------------------------------------------------------------- */
typedef struct pkt {
    struct pkt *next;
    uint8_t type;
    uint8_t key;
    uint32_t gen;  /* capture generation (bumped on every reopen) */
    int64_t ts_ms; /* absolute: pts / 240 */
    size_t len;
    uint8_t data[];
} pkt_t;

static struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    pkt_t *head, *tail;
    size_t bytes;
    unsigned count;
} Q = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, NULL, NULL, 0, 0 };

static const stream_cfg_t *g_cfg;
static avcap_t *_Atomic g_cap;
/* Capture recovery: the video thread (or the watchdog) sets g_cap_lost; both readers
 * park; the supervisor in stream_run closes and reopens the capture. */
static atomic_int g_cap_lost, g_video_parked, g_audio_parked;
static atomic_uint g_cap_gen;
static atomic_int g_show_home, g_gave_up;

void stream_set_show_home(int on) { atomic_store(&g_show_home, on ? 1 : 0); }
static atomic_ullong g_cap_opened_us, st_cap_restarts;
static volatile int *g_stop;
static atomic_int g_quit;          /* internal stop for worker threads */
static atomic_int g_want_idr;      /* sender asks the video thread for an IDR */
static atomic_int g_flushed;       /* queue was flushed: sender must wait for a keyframe */

/* clock mapping, updated by the video thread */
static pthread_mutex_t g_clk_m = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_clk_pts, g_clk_mono;

/* stats */
static atomic_ullong st_v_frames, st_v_bytes, st_v_idr, st_a_pkts, st_a_silence, st_sent_bytes;
static atomic_ullong st_dropped, st_reconnects, st_congestion;
static atomic_int st_connected, st_audio_live;

static pthread_mutex_t g_stats_m = PTHREAD_MUTEX_INITIALIZER;
static stream_stats_t g_stats;

static void set_phase(int phase, const char *err) {
    pthread_mutex_lock(&g_stats_m);
    g_stats.phase = phase;
    if (err) snprintf(g_stats.last_error, sizeof(g_stats.last_error), "%s", err);
    else if (phase == STREAM_LIVE) g_stats.last_error[0] = '\0';
    pthread_mutex_unlock(&g_stats_m);
}

void stream_get_stats(stream_stats_t *out) {
    pthread_mutex_lock(&g_stats_m);
    *out = g_stats;
    pthread_mutex_unlock(&g_stats_m);
}

static int stopping(void) { return atomic_load(&g_quit) || (g_stop && *g_stop); }

static void queue_drain_locked(void) {
    while (Q.head) {
        pkt_t *p = Q.head;
        Q.head = p->next;
        free(p);
        atomic_fetch_add(&st_dropped, 1);
    }
    Q.tail = NULL;
    Q.bytes = 0;
    Q.count = 0;
}

static void queue_drain(void) {
    pthread_mutex_lock(&Q.m);
    queue_drain_locked();
    pthread_mutex_unlock(&Q.m);
}

static void enqueue(uint8_t type, int key, uint32_t gen, int64_t ts_ms, const bytebuf_t *body) {
    recorder_push(type, key, gen, ts_ms, body->p, body->len); /* before any network-side drop */
    pkt_t *p = malloc(sizeof(*p) + body->len);
    if (!p) return;
    p->next = NULL;
    p->type = type;
    p->key = (uint8_t)key;
    p->gen = gen;
    p->ts_ms = ts_ms;
    p->len = body->len;
    memcpy(p->data, body->p, body->len);

    pthread_mutex_lock(&Q.m);
    if (Q.head && (Q.bytes > QUEUE_MAX_BYTES || ts_ms - Q.head->ts_ms > QUEUE_MAX_MS)) {
        unsigned n = Q.count;
        queue_drain_locked();
        atomic_store(&g_flushed, 1);
        atomic_store(&g_want_idr, 1);
        unsigned long long c = atomic_fetch_add(&st_congestion, 1) + 1;
        plog("[queue] overload (>%d ms or >%u MB queued): dropped %u packets, waiting for a keyframe (#%llu)\n",
             QUEUE_MAX_MS, QUEUE_MAX_BYTES >> 20, n, c);
    }
    if (Q.tail) Q.tail->next = p; else Q.head = p;
    Q.tail = p;
    Q.bytes += p->len;
    Q.count++;
    pthread_cond_signal(&Q.c);
    pthread_mutex_unlock(&Q.m);
}

static pkt_t *dequeue(int timeout_ms) {
    pthread_mutex_lock(&Q.m);
    if (!Q.head) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += (long)timeout_ms * 1000000L;
        ts.tv_sec += ts.tv_nsec / 1000000000L;
        ts.tv_nsec %= 1000000000L;
        pthread_cond_timedwait(&Q.c, &Q.m, &ts);
    }
    pkt_t *p = Q.head;
    if (p) {
        Q.head = p->next;
        if (!Q.head) Q.tail = NULL;
        Q.bytes -= p->len;
        Q.count--;
    }
    pthread_mutex_unlock(&Q.m);
    return p;
}

static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

/* ---- video ------------------------------------------------------------------- */
static void *video_thread(void *arg) {
    (void)arg;
    bytebuf_t bb;
    bb_init(&bb);
    h264_nal_t nals[32];
    uint64_t last_idr_pts = 0, req_pts = 0, privacy = 0;
    int errors = 0;

    plog("[video] thread started\n");
    while (!stopping()) {
        if (atomic_load(&g_cap_lost)) {
            atomic_store(&g_video_parked, 1);
            last_idr_pts = req_pts = 0;
            errors = 0;
            usleep(20000);
            continue;
        }
        avcap_t *cap = atomic_load(&g_cap);
        uint32_t gen = atomic_load(&g_cap_gen);
        uint8_t info[AVCAP_VINFO_SIZE];
        const uint8_t *data = NULL;
        int n = avcap_read_video(cap, &data, info);
        if (n == AVCAP_ERR_PRIVACY) {
            if (privacy++ % 600 == 0) plog("[video] privacy-guarded screen (%llu frames skipped)\n",
                                           (unsigned long long)privacy);
            usleep(10000);
            continue;
        }
        if (n < 0) {
            if (atomic_load(&g_cap_lost)) continue; /* supervisor already reopening */
            plog("[video] ReadVideo error %#x (%d in a row)\n", n, errors + 1);
            if (++errors >= 3) {
                plog("[video] capture lost (%#x): asking for a reopen\n", n);
                atomic_store(&g_cap_lost, 1);
            }
            usleep(20000);
            continue;
        }
        errors = 0;
        if (n == 0) continue;

        uint64_t pts = rd64(info + 0x08);
        pthread_mutex_lock(&g_clk_m);
        g_clk_pts = pts;
        g_clk_mono = mono_us();
        pthread_mutex_unlock(&g_clk_m);

        int idr = 0, cnt = h264_split_annexb(data, (size_t)n, nals, 32);
        for (int i = 0; i < cnt && i < 32; i++) if (nals[i].type == H264_NAL_IDR) idr = 1;

        if (idr) {
            last_idr_pts = pts;
            req_pts = 0;
            atomic_fetch_add(&st_v_idr, 1);
        }
        int want = atomic_exchange(&g_want_idr, 0);
        if (req_pts && pts - req_pts > HW_HZ / 4) req_pts = 0; /* request lost: allow another */
        if (!req_pts && (want || !last_idr_pts || pts - last_idr_pts >= IDR_INTERVAL_TICKS - IDR_EARLY_TICKS)) {
            avcap_request_keyframe(cap);
            req_pts = pts;
        }

        if (flv_avc_frame(&bb, data, (size_t)n, idr, 0) == 0)
            enqueue(FLV_TAG_VIDEO, idr, gen, (int64_t)(pts / (HW_HZ / 1000)), &bb);
        atomic_fetch_add(&st_v_frames, 1);
        atomic_fetch_add(&st_v_bytes, (unsigned long long)n);
    }
    bb_free(&bb);
    plog("[video] thread stopped\n");
    return NULL;
}

/* ---- audio ------------------------------------------------------------------- */
static int clock_now(uint64_t *ticks) {
    pthread_mutex_lock(&g_clk_m);
    uint64_t p = g_clk_pts, m = g_clk_mono;
    pthread_mutex_unlock(&g_clk_m);
    if (!p) return -1;
    *ticks = p + (mono_us() - m) * (HW_HZ / 1000) / 1000;
    return 0;
}

static void *audio_thread(void *arg) {
    (void)arg;
    bytebuf_t bb;
    bb_init(&bb);
    int aac_open = 0, busy_logged = 0;
    uint64_t next_try = 0, last_ticks = 0, silence_next = 0, real_pkts = 0;
    const uint32_t bps = g_cfg->audio_kbps * 1000u;

    plog("[audio] thread started (hardware AAC %u kbps; silence while no game runs)\n", g_cfg->audio_kbps);
    avcap_t *cap = NULL;
    while (!stopping()) {
        uint64_t now = mono_us();
        if (atomic_load(&g_cap_lost)) {
            if (aac_open) {
                avcap_audio_close(cap);
                aac_open = 0;
                atomic_store(&st_audio_live, 0);
                plog("[audio] capture lost: audio closed, sending silence\n");
            }
            atomic_store(&g_audio_parked, 1);
            next_try = 0;
        } else if (!aac_open && now >= next_try) {
            cap = atomic_load(&g_cap);
            int rc = avcap_audio_open(cap, AVCAP_AUDIO_AAC, bps);
            if (rc == 0) {
                aac_open = 1;
                busy_logged = 0;
                silence_next = 0;
                real_pkts = 0;
                atomic_store(&st_audio_live, 1);
                plog("[audio] hardware AAC opened (%u bps)\n", bps);
            } else {
                if (rc != AVCAP_ERR_BUSY || !busy_logged)
                    plog("[audio] OpenAudio(AAC) -> %#x%s; sending silence, retrying\n", rc,
                         rc == AVCAP_ERR_BUSY ? " (busy: no game running)" : "");
                if (rc == AVCAP_ERR_BUSY) busy_logged = 1;
                next_try = now + (rc == AVCAP_ERR_BUSY ? 2000000ULL : 10000000ULL);
            }
        }

        if (aac_open) {
            uint8_t info[AVCAP_AINFO_SIZE];
            const uint8_t *data = NULL;
            int n = avcap_read_audio(cap, &data, info);
            if (n < 0) {
                plog("[audio] ReadAudio error %#x after %llu packets; back to silence\n", n,
                     (unsigned long long)real_pkts);
                avcap_audio_close(cap);
                aac_open = 0;
                atomic_store(&st_audio_live, 0);
                next_try = mono_us() + 2000000ULL;
                continue;
            }
            if (n == 0) continue;
            uint64_t ticks = rd64(info + 0x08);
            if (real_pkts++ < 3) plog("[audio] AAC packet %d B pts=%llu\n", n, (unsigned long long)ticks);
            if (last_ticks && ticks <= last_ticks) continue; /* already covered by silence */
            if (flv_aac_frame(&bb, data, (size_t)n) == 0)
                enqueue(FLV_TAG_AUDIO, 0, 0, (int64_t)(ticks / (HW_HZ / 1000)), &bb);
            last_ticks = ticks;
            atomic_fetch_add(&st_a_pkts, 1);
            continue;
        }

        /* silence, paced on the video clock */
        uint64_t est;
        if (clock_now(&est) != 0) { usleep(20000); continue; }
        if (!silence_next) silence_next = last_ticks ? last_ticks + AAC_FRAME_TICKS : est;
        if (silence_next + HW_HZ / 2 < est) silence_next = est; /* long gap: jump ahead */
        if (silence_next <= est) {
            if (flv_aac_frame(&bb, AAC_SILENCE, sizeof(AAC_SILENCE)) == 0)
                enqueue(FLV_TAG_AUDIO, 0, 0, (int64_t)(silence_next / (HW_HZ / 1000)), &bb);
            last_ticks = silence_next;
            silence_next += AAC_FRAME_TICKS;
            atomic_fetch_add(&st_a_silence, 1);
        } else {
            uint64_t wait_us = (silence_next - est) * 1000ULL / (HW_HZ / 1000);
            usleep((useconds_t)(wait_us > 25000 ? 25000 : wait_us));
        }
    }
    if (aac_open) avcap_audio_close(cap);
    bb_free(&bb);
    plog("[audio] thread stopped\n");
    return NULL;
}

/* ---- sender ------------------------------------------------------------------ */
static int send_headers(rtmp_t *r, flv_file_t *dump) {
    const uint8_t *sps, *pps;
    size_t sl, pl;
    avcap_get_sps_pps(atomic_load(&g_cap), &sps, &sl, &pps, &pl);
    flv_meta_t m = {
        g_cfg->width, g_cfg->height, g_cfg->fps >= 60 ? 59.94 : 29.97,
        g_cfg->video_kbps, g_cfg->audio_kbps, 48000, 2, 1, "ps5-twitch-live " PTL_VERSION
    };
    bytebuf_t bb;
    bb_init(&bb);
    int rc = 0;
    if (flv_setdataframe(&bb, &m) || rtmp_send(r, FLV_TAG_SCRIPT, 0, bb.p, bb.len)) rc = -1;
    if (!rc && dump && flv_onmetadata(&bb, &m) == 0) flv_file_write(dump, FLV_TAG_SCRIPT, 0, bb.p, bb.len);
    if (!rc && (flv_avc_seq_header(&bb, sps, sl, pps, pl) || rtmp_send(r, FLV_TAG_VIDEO, 0, bb.p, bb.len))) rc = -2;
    if (!rc && dump) flv_file_write(dump, FLV_TAG_VIDEO, 0, bb.p, bb.len);
    if (!rc && (flv_aac_seq_header(&bb, 48000, 2) || rtmp_send(r, FLV_TAG_AUDIO, 0, bb.p, bb.len))) rc = -3;
    if (!rc && dump) flv_file_write(dump, FLV_TAG_AUDIO, 0, bb.p, bb.len);
    bb_free(&bb);
    if (rc) plog("[stream] sending headers failed (%d)\n", rc);
    else plog("[stream] sent metadata + AVC (SPS %zu B, PPS %zu B) + AAC sequence headers\n", sl, pl);
    return rc;
}

static void *sender_thread(void *arg) {
    (void)arg;
    rtmp_t *conn = NULL;
    flv_file_t *dump = NULL;
    int dump_done = 0, need_rebase = 1, need_key = 0, backoff_s = 2;
    uint32_t sent_gen = 0; /* capture generation whose SPS/PPS the server has */
    unsigned connections = 0, attempts = 0;
    uint64_t next_connect = 0;
    int64_t base_ms = 0, last_v = -1, last_a = -1;
    rtmp_opts_t opts = { 5000, 5000, 8000, 4096 };

    plog("[stream] sender started, target %s key=<%zu chars>\n", g_cfg->url, strlen(g_cfg->key));
    while (!stopping()) {
        if (!conn) {
            uint64_t now = mono_us();
            if (now < next_connect) { queue_drain(); usleep(100000); continue; }
            char err[256] = "";
            attempts++;
            plog("[rtmp] connecting (attempt %u)...\n", attempts);
            conn = rtmp_publish(g_cfg->url, g_cfg->key, &opts, err, sizeof(err));
            if (!conn) {
                plog("[rtmp] connect failed: %s; retry in %d s\n", err, backoff_s);
                set_phase(connections ? STREAM_RECONNECTING : STREAM_CONNECTING, err);
                next_connect = mono_us() + (uint64_t)backoff_s * 1000000ULL;
                backoff_s = backoff_s * 2 > 10 ? 10 : backoff_s * 2; /* LAN and Twitch: retry at least every 10 s */
                queue_drain();
                continue;
            }
            connections++;
            backoff_s = 2;
            if (connections > 1) atomic_fetch_add(&st_reconnects, 1);
            if (connections == 1 && g_cfg->dump_flv_s && g_cfg->dump_path) {
                dump = flv_file_open(g_cfg->dump_path, 1, 1);
                plog("[flv] dump %s for %u s: %s\n", g_cfg->dump_path, g_cfg->dump_flv_s, dump ? "open" : "FAILED");
            }
            if (send_headers(conn, dump) != 0) {
                rtmp_close(conn);
                conn = NULL;
                next_connect = mono_us() + 2000000ULL;
                continue;
            }
            atomic_store(&st_connected, 1);
            set_phase(STREAM_LIVE, NULL);
            if (connections == 1) notify("ps5-twitch-live: AO VIVO");
            else notify("ps5-twitch-live: reconectado (#%u)", connections - 1);
            plog("[stream] LIVE (connection #%u); waiting for a keyframe\n", connections);
            queue_drain();
            need_rebase = 1;
            need_key = 0;
            atomic_store(&g_flushed, 0);
            sent_gen = atomic_load(&g_cap_gen); /* send_headers just sent the current SPS/PPS */
            atomic_store(&g_want_idr, 1);
        }

        if (rtmp_poll(conn) < 0) {
            plog("[rtmp] server closed the connection; reconnecting\n");
            goto drop_conn;
        }
        if (atomic_exchange(&g_flushed, 0)) need_key = 1;
        pkt_t *p = dequeue(100);
        if (!p) continue;
        if (p->type == FLV_TAG_VIDEO && p->gen != sent_gen && !need_rebase) {
            /* first frame of a reopened capture: it must be a keyframe, preceded by the
             * new AVC sequence header at the same timestamp */
            if (!p->key) { free(p); atomic_fetch_add(&st_dropped, 1); continue; }
            int64_t r = p->ts_ms - base_ms;
            if (r <= last_v) { /* clock went backwards across the reopen: stay monotonic */
                base_ms -= (last_v + 17) - r;
                plog("[stream] video timestamps shifted by %lld ms to stay monotonic\n", (long long)((last_v + 17) - r));
                r = p->ts_ms - base_ms;
            }
            const uint8_t *sps, *pps;
            size_t sl, pl;
            avcap_t *cap = atomic_load(&g_cap);
            bytebuf_t hb;
            bb_init(&hb);
            int hrc = -1;
            if (cap) {
                avcap_get_sps_pps(cap, &sps, &sl, &pps, &pl);
                if (flv_avc_seq_header(&hb, sps, sl, pps, pl) == 0) {
                    hrc = rtmp_send(conn, FLV_TAG_VIDEO, (uint32_t)r, hb.p, hb.len);
                    if (hrc == 0 && dump && !dump_done) flv_file_write(dump, FLV_TAG_VIDEO, (uint32_t)r, hb.p, hb.len);
                }
            }
            bb_free(&hb);
            if (hrc != 0) { free(p); goto drop_conn; }
            sent_gen = p->gen;
            need_key = 0;
            plog("[stream] capture reopened: new AVC sequence header sent, video resumes on a keyframe\n");
        }
        if (need_rebase) {
            if (p->type != FLV_TAG_VIDEO || !p->key) { free(p); atomic_fetch_add(&st_dropped, 1); continue; }
            need_rebase = need_key = 0;
            sent_gen = p->gen;
            base_ms = p->ts_ms;
            last_v = last_a = -1;
            plog("[stream] keyframe found, timeline starts\n");
        } else if (need_key && p->type == FLV_TAG_VIDEO) {
            if (!p->key) { free(p); atomic_fetch_add(&st_dropped, 1); continue; }
            need_key = 0;
            plog("[stream] keyframe found, video resumes\n");
        }
        int64_t rel = p->ts_ms - base_ms;
        int64_t *last = p->type == FLV_TAG_VIDEO ? &last_v : &last_a;
        if (rel < 0 || rel < *last) { free(p); atomic_fetch_add(&st_dropped, 1); continue; }
        *last = rel;

        if (dump && !dump_done) {
            if (rel < (int64_t)g_cfg->dump_flv_s * 1000) {
                flv_file_write(dump, p->type, (uint32_t)rel, p->data, p->len);
            } else {
                flv_file_close(dump);
                dump = NULL;
                dump_done = 1;
                plog("[flv] dump closed after %u s\n", g_cfg->dump_flv_s);
            }
        }

        int rc = rtmp_send(conn, p->type, (uint32_t)rel, p->data, p->len);
        if (rc == 0) atomic_fetch_add(&st_sent_bytes, p->len);
        free(p);
        if (rc == 0) continue;
        plog("[rtmp] send failed (%d); reconnecting\n", rc);
drop_conn:
        set_phase(STREAM_RECONNECTING, "conexao com o servidor perdida, reconectando");
        notify("ps5-twitch-live: conexao perdida, reconectando...");
        if (dump) { flv_file_close(dump); dump = NULL; dump_done = 1; plog("[flv] dump closed (connection lost)\n"); }
        rtmp_close(conn);
        conn = NULL;
        atomic_store(&st_connected, 0);
        next_connect = mono_us() + 1000000ULL;
    }
    if (dump) { flv_file_close(dump); plog("[flv] dump closed\n"); }
    if (conn) rtmp_close(conn);
    atomic_store(&st_connected, 0);
    plog("[stream] sender stopped (%u connections, %u attempts)\n", connections, attempts);
    return NULL;
}

/* SPS/PPS of the current capture, for the recorder. */
static int rec_sps(uint8_t *sps, size_t *sl, uint8_t *pps, size_t *pl) {
    avcap_t *c = atomic_load(&g_cap);
    if (!c) return -1;
    const uint8_t *s0, *p0;
    size_t s0l, p0l;
    avcap_get_sps_pps(c, &s0, &s0l, &p0, &p0l);
    if (!s0l || !p0l || s0l > *sl || p0l > *pl) return -1;
    memcpy(sps, s0, s0l);
    memcpy(pps, p0, p0l);
    *sl = s0l;
    *pl = p0l;
    return 0;
}

/* ---- capture recovery ----------------------------------------------------------- */
static int wait_flag_ms(atomic_int *f, int ms) {
    for (int t = 0; t < ms && !atomic_load(f); t += 20) usleep(20000);
    return atomic_load(f);
}

/* Runs on the stream_run thread while g_cap_lost is set (game start/exit, source change). */
#define CAPTURE_GIVE_UP_US 60000000ULL /* capture gone this long (rest mode, crash): end the stream */

static int reopen_capture(const avcap_cfg_t *ac, const char *why) {
    unsigned long long n = atomic_fetch_add(&st_cap_restarts, 1) + 1;
    plog("[stream] %s: reopening the capture (#%llu)\n", why, n);
    int vp = wait_flag_ms(&g_video_parked, 1000);
    int ap = wait_flag_ms(&g_audio_parked, 2000);
    avcap_t *old = atomic_exchange(&g_cap, NULL);
    if (vp && ap) avcap_close(old);
    else {
        plog("[stream] reader still blocked (video parked=%d audio parked=%d): abandoning the old capture\n", vp, ap);
        avcap_abandon(old);
    }
    avcap_t *c = NULL;
    uint64_t t_begin = mono_us();
    for (unsigned attempt = 1; !stopping(); attempt++) {
        c = avcap_open(ac);
        if (c) break;
        if (mono_us() - t_begin > CAPTURE_GIVE_UP_US) {
            plog("[stream] capture unavailable for %llu s: ending the stream\n", CAPTURE_GIVE_UP_US / 1000000ULL);
            set_phase(STREAM_LIVE, "captura indisponivel por mais de 1 minuto (console em repouso?); live encerrada");
            atomic_store(&g_gave_up, 1);
            atomic_store(&g_quit, 1);
            return -1;
        }
        if (attempt == 1) set_phase(atomic_load(&st_connected) ? STREAM_LIVE : STREAM_CONNECTING,
                                    "captura de video indisponivel, tentando reabrir");
        /* the capture usually comes back within a second after a game switch */
        int wait_steps = attempt <= 8 ? 1 : 8; /* 250 ms, later 2 s */
        if (attempt <= 3 || attempt == 9 || attempt % 30 == 0)
            plog("[stream] reopen attempt %u failed, retrying in %d ms\n", attempt, wait_steps * 250);
        for (int i = 0; i < wait_steps && !stopping(); i++) usleep(250000);
    }
    if (!c) return -1; /* stopping */
    atomic_store(&g_cap, c);
    atomic_store(&g_cap_opened_us, mono_us());
    atomic_store(&g_video_parked, 0);
    atomic_store(&g_audio_parked, 0);
    atomic_fetch_add(&g_cap_gen, 1);
    atomic_store(&g_want_idr, 1);
    atomic_store(&g_cap_lost, 0);
    pthread_mutex_lock(&g_stats_m);
    g_stats.last_error[0] = '\0';
    pthread_mutex_unlock(&g_stats_m);
    pthread_mutex_lock(&g_stats_m);
    g_stats.capture_restarts = (uint32_t)n;
    pthread_mutex_unlock(&g_stats_m);
    plog("[stream] capture reopened (#%llu) at %u kbps, %s\n", n, ac->bitrate / 1000u,
         ac->full_screen ? "whole screen" : "game only");
    return 0;
}

/* ---- run --------------------------------------------------------------------- */
int stream_run(const stream_cfg_t *cfg, volatile int *stop) {
    g_cfg = cfg;
    g_stop = stop;
    atomic_store(&g_quit, 0);
    pthread_mutex_lock(&g_stats_m);
    memset(&g_stats, 0, sizeof(g_stats));
    g_stats.phase = STREAM_STARTING;
    g_stats.started_us = mono_us();
    pthread_mutex_unlock(&g_stats_m);
    atomic_store(&st_v_frames, 0); atomic_store(&st_v_bytes, 0); atomic_store(&st_v_idr, 0);
    atomic_store(&st_a_pkts, 0); atomic_store(&st_a_silence, 0); atomic_store(&st_sent_bytes, 0);
    atomic_store(&st_dropped, 0); atomic_store(&st_reconnects, 0); atomic_store(&st_congestion, 0);
    atomic_store(&st_connected, 0); atomic_store(&st_audio_live, 0);

    if (avcap_global_init() != 0) { set_phase(STREAM_IDLE, "falha ao carregar a captura (libSceAvcap2)"); return -1; }
    int want_full0 = cfg->full_screen || atomic_load(&g_show_home);
    avcap_cfg_t ac = { cfg->width, cfg->height, cfg->fps, cfg->video_kbps * 1000u, (uint32_t)want_full0 };
    avcap_t *first = avcap_open(&ac);
    if (!first) { set_phase(STREAM_IDLE, "falha ao abrir a captura de video (reinicie o console se persistir)"); return -2; }
    atomic_store(&g_cap, first);
    atomic_store(&g_cap_lost, 0);
    atomic_store(&g_video_parked, 0);
    atomic_store(&g_audio_parked, 0);
    atomic_store(&g_cap_gen, 0);
    atomic_store(&g_gave_up, 0);
    atomic_store(&st_cap_restarts, 0);
    atomic_store(&g_cap_opened_us, mono_us());
    pthread_mutex_lock(&g_clk_m);
    g_clk_pts = g_clk_mono = 0;
    pthread_mutex_unlock(&g_clk_m);

    if (cfg->record) {
        rec_cfg_t rc;
        memset(&rc, 0, sizeof(rc));
        snprintf(rc.dir, sizeof(rc.dir), "%s", cfg->record_dir);
        rc.split_mb = cfg->record_split_mb;
        rc.min_free_mb = cfg->record_min_free_mb;
        flv_meta_t m = { cfg->width, cfg->height, cfg->fps >= 60 ? 59.94 : 29.97, cfg->video_kbps,
                         cfg->audio_kbps, 48000, 2, 1, "ps5-twitch-live " PTL_VERSION };
        if (recorder_start(&rc, &m, rec_sps) != 0) notify("ps5-twitch-live: gravacao indisponivel (pasta inacessivel)");
    }
    set_phase(STREAM_CONNECTING, NULL);

    pthread_t vt, at, st;
    int v_ok = pthread_create(&vt, NULL, video_thread, NULL) == 0;
    int a_ok = pthread_create(&at, NULL, audio_thread, NULL) == 0;
    int s_ok = pthread_create(&st, NULL, sender_thread, NULL) == 0;
    if (!v_ok || !a_ok || !s_ok) {
        plog("[stream] thread creation failed\n");
        atomic_store(&g_quit, 1);
    }

    /* adaptive bitrate */
    const uint32_t max_kbps = cfg->video_kbps;
    uint32_t min_kbps = max_kbps / 3;
    if (min_kbps < 1500) min_kbps = max_kbps < 1500 ? max_kbps : 1500;
    uint32_t cur_kbps = max_kbps, adaptations = 0, high_queue_s = 0;
    /* the first reduction may happen right away; later ones wait 20 s for the last one to show */
    uint64_t last_change = mono_us() - 20000000ULL, calm_since = mono_us();
    unsigned long long last_overloads = 0;
    pthread_mutex_lock(&g_stats_m);
    g_stats.target_kbps = cur_kbps;
    pthread_mutex_unlock(&g_stats_m);

    uint64_t t0 = mono_us(), last = t0, last_log = t0;
    unsigned long long pf = 0, pb = 0, pa = 0, ps = 0, psb = 0;
    unsigned long long lf = 0, lb = 0, la = 0, ls = 0, lsb = 0;
    while (!stopping()) {
        usleep(250000);
        uint64_t now = mono_us();
        if (cfg->seconds && now - t0 >= (uint64_t)cfg->seconds * 1000000ULL) {
            plog("[stream] %u s elapsed, stopping\n", cfg->seconds);
            break;
        }
        if (!atomic_load(&g_cap_lost)) {
            /* watchdog: a blocked ReadVideo never returns an error */
            pthread_mutex_lock(&g_clk_m);
            uint64_t lastf = g_clk_mono;
            pthread_mutex_unlock(&g_clk_m);
            uint64_t opened = atomic_load(&g_cap_opened_us);
            uint64_t ref = lastf > opened ? lastf : opened;
            if (now - ref > 5000000ULL) {
                plog("[video] no frame for %llu ms: asking for a reopen\n", (unsigned long long)((now - ref) / 1000));
                atomic_store(&g_cap_lost, 1);
            }
        }
        uint32_t want_full = (cfg->full_screen || atomic_load(&g_show_home)) ? 1u : 0u;
        if (!atomic_load(&g_cap_lost) && ac.full_screen != want_full) {
            plog("[stream] %s\n", want_full ? "no game: showing the whole screen" : "game running: game only");
            ac.full_screen = want_full;
            atomic_store(&g_cap_lost, 1);
            if (reopen_capture(&ac, "source change") != 0) break;
            continue;
        }
        if (atomic_load(&g_cap_lost)) {
            ac.full_screen = want_full;
            if (reopen_capture(&ac, "capture lost") != 0) break;
            continue;
        }
        pthread_mutex_lock(&g_stats_m);
        g_stats.showing_home = !cfg->full_screen && ac.full_screen;
        pthread_mutex_unlock(&g_stats_m);
        unsigned long long f = atomic_load(&st_v_frames), b = atomic_load(&st_v_bytes);
        unsigned long long a = atomic_load(&st_a_pkts), s_ = atomic_load(&st_a_silence);
        unsigned long long sb = atomic_load(&st_sent_bytes);
        pthread_mutex_lock(&Q.m);
        unsigned qn = Q.count;
        size_t qb = Q.bytes;
        int64_t qms = (Q.head && Q.tail) ? Q.tail->ts_ms - Q.head->ts_ms : 0;
        pthread_mutex_unlock(&Q.m);

        if (now - last >= 1000000ULL) { /* per-second numbers for the panel */
            double dt = (double)(now - last) / 1e6;
            pthread_mutex_lock(&g_stats_m);
            g_stats.fps = (uint32_t)((double)(f - pf) / dt + 0.5);
            g_stats.video_kbps = (uint32_t)((double)(b - pb) * 8.0 / dt / 1000.0);
            g_stats.sent_kbps = (uint32_t)((double)(sb - psb) * 8.0 / dt / 1000.0);
            g_stats.queue_ms = (uint32_t)(qms > 0 ? qms : 0);
            g_stats.audio_mode = atomic_load(&st_audio_live) ? 1 : ((s_ - ps) ? 2 : 0);
            g_stats.reconnects = atomic_load(&st_reconnects);
            g_stats.overloads = atomic_load(&st_congestion);
            g_stats.dropped = atomic_load(&st_dropped);
            pthread_mutex_unlock(&g_stats_m);
            pf = f; pb = b; pa = a; ps = s_; psb = sb;
            last = now;

            if (cfg->adaptive && atomic_load(&st_connected)) {
                unsigned long long ov = atomic_load(&st_congestion);
                high_queue_s = qms > 1500 ? high_queue_s + 1 : 0;
                if (qms > 300) calm_since = now;
                uint32_t next = cur_kbps;
                const char *why = NULL;
                if ((high_queue_s >= 3 || ov > last_overloads) && now - last_change > 20000000ULL &&
                    cur_kbps > min_kbps) {
                    next = cur_kbps * 3 / 4 / 100 * 100;
                    if (next < min_kbps) next = min_kbps;
                    why = ov > last_overloads ? "network overload" : "send queue growing";
                } else if (cur_kbps < max_kbps && now - calm_since > 120000000ULL &&
                           now - last_change > 120000000ULL) {
                    next = cur_kbps * 115 / 100 / 100 * 100;
                    if (next > max_kbps) next = max_kbps;
                    why = "network stable";
                }
                last_overloads = ov;
                if (why && next != cur_kbps) {
                    plog("[stream] adaptive bitrate: %u -> %u kbps (%s, queue %lld ms)\n", cur_kbps, next, why,
                         (long long)qms);
                    if (next < cur_kbps) notify("ps5-twitch-live: rede lenta, bitrate %u.%u Mbps", next / 1000, next % 1000 / 100);
                    cur_kbps = next;
                    adaptations++;
                    last_change = now;
                    calm_since = now;
                    high_queue_s = 0;
                    ac.bitrate = cur_kbps * 1000u;
                    pthread_mutex_lock(&g_stats_m);
                    g_stats.target_kbps = cur_kbps;
                    g_stats.adaptations = adaptations;
                    pthread_mutex_unlock(&g_stats_m);
                    atomic_store(&g_cap_lost, 1); /* the encoder bitrate is set when the capture opens */
                    if (reopen_capture(&ac, "bitrate change") != 0) break;
                    continue;
                }
            }
        }
        if (now - last_log >= 5000000ULL) {
            double dt = (double)(now - last_log) / 1e6;
            plog("[stream] %s | video %.1f fps %.0f kbps idr=%llu | audio %s %.1f pkt/s (silence %.1f/s) | "
                 "sent %.0f kbps | queue %u pkts %zu KB %lld ms | dropped %llu reconnects %llu overloads %llu\n",
                 atomic_load(&st_connected) ? "LIVE" : "OFFLINE",
                 (double)(f - lf) / dt, (double)(b - lb) * 8.0 / dt / 1000.0, atomic_load(&st_v_idr),
                 atomic_load(&st_audio_live) ? "AAC" : "silence", (double)(a - la) / dt, (double)(s_ - ls) / dt,
                 (double)(sb - lsb) * 8.0 / dt / 1000.0, qn, qb / 1024, (long long)qms,
                 atomic_load(&st_dropped), atomic_load(&st_reconnects), atomic_load(&st_congestion));
            lf = f; lb = b; la = a; ls = s_; lsb = sb;
            last_log = now;
        }
    }
    (void)pa;

    atomic_store(&g_quit, 1);
    pthread_cond_broadcast(&Q.c);
    if (s_ok) pthread_join(st, NULL);
    if (v_ok) pthread_join(vt, NULL); /* ReadVideo returns within one frame */
    /* ReadAudio blocks up to one packet (21 ms) while a game runs; with no game the
     * audio thread only sleeps, so joining is safe. */
    if (a_ok) pthread_join(at, NULL);
    queue_drain();
    recorder_stop();
    avcap_close(atomic_load(&g_cap));
    atomic_store(&g_cap, NULL);
    pthread_mutex_lock(&g_stats_m);
    g_stats.phase = STREAM_IDLE;
    g_stats.started_us = 0;
    pthread_mutex_unlock(&g_stats_m);
    plog("[stream] stopped\n");
    return atomic_load(&g_gave_up) ? -3 : 0;
}

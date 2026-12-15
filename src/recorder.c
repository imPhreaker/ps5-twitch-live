#include "recorder.h"

#include "log.h"

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef __PROSPERO__
#include <sys/param.h>
#include <sys/mount.h>
#else
#include <sys/statvfs.h>
#endif
#include <time.h>
#include <unistd.h>

#define REC_QUEUE_MAX (48u << 20) /* bytes waiting for the disk before dropping */

typedef struct rpkt {
    struct rpkt *next;
    uint8_t type, key;
    uint32_t gen;
    int64_t ts_ms;
    size_t len;
    uint8_t data[];
} rpkt_t;

static struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    rpkt_t *head, *tail;
    size_t bytes;
    int dropping;            /* overflow: drop video until a keyframe */
} Q = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, NULL, NULL, 0, 0 };

static rec_cfg_t g_cfg;
static flv_meta_t g_meta;
static char g_encoder[64];
static rec_sps_fn g_sps_fn;
static pthread_t g_thr;
static atomic_int g_running, g_quit;

static pthread_mutex_t g_st_m = PTHREAD_MUTEX_INITIALIZER;
static rec_stats_t g_st;

static void set_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void set_error(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    pthread_mutex_lock(&g_st_m);
    vsnprintf(g_st.error, sizeof(g_st.error), fmt, ap);
    pthread_mutex_unlock(&g_st_m);
    va_end(ap);
}

/* Free space in MB, or UINT64_MAX when unknown (never stop recording for an unknown value).
 * The PS5 uses statfs (statvfs may report zeros there). */
static uint64_t free_mb(const char *dir) {
#ifdef __PROSPERO__
    struct statfs v;
    if (statfs(dir, &v) != 0 || !v.f_bsize || !v.f_blocks) return UINT64_MAX;
    return (uint64_t)v.f_bavail * (uint64_t)v.f_bsize / (1024u * 1024u);
#else
    struct statvfs v;
    if (statvfs(dir, &v) != 0 || !v.f_frsize || !v.f_blocks) return UINT64_MAX;
    return (uint64_t)v.f_bavail * (uint64_t)v.f_frsize / (1024u * 1024u);
#endif
}

void recorder_push(uint8_t type, int key, uint32_t gen, int64_t ts_ms, const uint8_t *body, size_t len) {
    if (!atomic_load(&g_running)) return;
    pthread_mutex_lock(&Q.m);
    if (Q.dropping && type == FLV_TAG_VIDEO && key) Q.dropping = 0;
    if (Q.bytes + len > REC_QUEUE_MAX) {
        if (!Q.dropping) plog("[rec] disk too slow: queue over %u MB, dropping video until a keyframe\n", REC_QUEUE_MAX >> 20);
        Q.dropping = 1;
    }
    if (Q.dropping && type == FLV_TAG_VIDEO) { pthread_mutex_unlock(&Q.m); return; }
    rpkt_t *p = malloc(sizeof(*p) + len);
    if (p) {
        p->next = NULL;
        p->type = type;
        p->key = (uint8_t)key;
        p->gen = gen;
        p->ts_ms = ts_ms;
        p->len = len;
        memcpy(p->data, body, len);
        if (Q.tail) Q.tail->next = p; else Q.head = p;
        Q.tail = p;
        Q.bytes += len;
        pthread_cond_signal(&Q.c);
    }
    pthread_mutex_unlock(&Q.m);
}

static rpkt_t *pop(int timeout_ms) {
    pthread_mutex_lock(&Q.m);
    if (!Q.head) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += (long)timeout_ms * 1000000L;
        ts.tv_sec += ts.tv_nsec / 1000000000L;
        ts.tv_nsec %= 1000000000L;
        pthread_cond_timedwait(&Q.c, &Q.m, &ts);
    }
    rpkt_t *p = Q.head;
    if (p) {
        Q.head = p->next;
        if (!Q.head) Q.tail = NULL;
        Q.bytes -= p->len;
    }
    pthread_mutex_unlock(&Q.m);
    return p;
}

static void drain(void) {
    pthread_mutex_lock(&Q.m);
    while (Q.head) { rpkt_t *p = Q.head; Q.head = p->next; free(p); }
    Q.tail = NULL;
    Q.bytes = 0;
    Q.dropping = 0;
    pthread_mutex_unlock(&Q.m);
}

/* ---- one output file ---- */
typedef struct {
    FILE *f;
    char path[320];
    uint64_t bytes;
    int64_t base, last_v, last_a;
    uint32_t gen;
    int need_key;
} out_t;

static int write_tag(out_t *o, uint8_t type, uint32_t ts, const uint8_t *body, size_t len) {
    uint8_t h[11] = { type, (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len,
                      (uint8_t)(ts >> 16), (uint8_t)(ts >> 8), (uint8_t)ts, (uint8_t)(ts >> 24), 0, 0, 0 };
    uint32_t prev = (uint32_t)(11 + len);
    uint8_t t[4] = { (uint8_t)(prev >> 24), (uint8_t)(prev >> 16), (uint8_t)(prev >> 8), (uint8_t)prev };
    if (fwrite(h, 1, 11, o->f) != 11 || (len && fwrite(body, 1, len, o->f) != len) || fwrite(t, 1, 4, o->f) != 4)
        return -1;
    o->bytes += 15 + len;
    return 0;
}

static int write_avc_header(out_t *o, uint32_t ts) {
    uint8_t sps[256], pps[256];
    size_t sl = sizeof(sps), pl = sizeof(pps);
    if (!g_sps_fn || g_sps_fn(sps, &sl, pps, &pl) != 0) return -1;
    bytebuf_t bb;
    bb_init(&bb);
    int rc = flv_avc_seq_header(&bb, sps, sl, pps, pl) == 0 ? write_tag(o, FLV_TAG_VIDEO, ts, bb.p, bb.len) : -1;
    bb_free(&bb);
    return rc;
}

static int open_file(out_t *o, int part, const char *stamp, const rpkt_t *first) {
    int pn = part == 1 ? snprintf(o->path, sizeof(o->path), "%s/ps5-live_%s.flv", g_cfg.dir, stamp)
                       : snprintf(o->path, sizeof(o->path), "%s/ps5-live_%s_parte%d.flv", g_cfg.dir, stamp, part);
    if (pn < 0 || (size_t)pn >= sizeof(o->path)) {
        set_error("caminho da pasta de gravacao longo demais");
        return -1;
    }
    o->f = fopen(o->path, "wb");
    if (!o->f) {
        int e = errno;
        plog("[rec] cannot create %s: %s\n", o->path, strerror(e));
        set_error("nao foi possivel criar o arquivo (%s)", strerror(e));
        return -1;
    }
    setvbuf(o->f, NULL, _IOFBF, 1u << 20);
    static const uint8_t hdr[13] = { 'F', 'L', 'V', 1, 0x05, 0, 0, 0, 9, 0, 0, 0, 0 };
    o->bytes = 0;
    int rc = fwrite(hdr, 1, sizeof(hdr), o->f) == sizeof(hdr) ? 0 : -1;
    o->bytes += sizeof(hdr);
    bytebuf_t bb;
    bb_init(&bb);
    if (!rc && flv_onmetadata(&bb, &g_meta) == 0) rc = write_tag(o, FLV_TAG_SCRIPT, 0, bb.p, bb.len);
    if (!rc) rc = write_avc_header(o, 0);
    if (!rc && flv_aac_seq_header(&bb, 48000, 2) == 0) rc = write_tag(o, FLV_TAG_AUDIO, 0, bb.p, bb.len);
    bb_free(&bb);
    if (rc) {
        set_error("erro ao gravar no disco");
        fclose(o->f);
        o->f = NULL;
        return -1;
    }
    o->base = first->ts_ms;
    o->last_v = o->last_a = -1;
    o->gen = first->gen;
    o->need_key = 0;
    pthread_mutex_lock(&g_st_m);
    g_st.active = 1;
    snprintf(g_st.file, sizeof(g_st.file), "%s", o->path);
    g_st.bytes = o->bytes;
    g_st.error[0] = '\0';
    pthread_mutex_unlock(&g_st_m);
    plog("[rec] recording to %s\n", o->path);
    return 0;
}

static void close_file(out_t *o, const char *why) {
    if (!o->f) return;
    int rc = fclose(o->f);
    o->f = NULL;
    plog("[rec] closed %s (%llu MB, %s)%s\n", o->path, (unsigned long long)(o->bytes >> 20), why,
         rc ? " — close failed" : "");
    pthread_mutex_lock(&g_st_m);
    g_st.active = 0;
    pthread_mutex_unlock(&g_st_m);
}

static void *rec_thread(void *arg) {
    (void)arg;
    out_t o;
    memset(&o, 0, sizeof(o));
    int part = 0, stopped = 0;
    char stamp[32];
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H-%M-%S", &tmv);
    uint64_t last_check = 0;

    for (;;) {
        rpkt_t *p = pop(200);
        if (!p && atomic_load(&g_quit)) break; /* writes what was queued before stopping */
        uint64_t t = mono_us();
        if (t - last_check > 5000000ULL) {
            last_check = t;
            uint64_t fm = free_mb(g_cfg.dir);
            pthread_mutex_lock(&g_st_m);
            g_st.free_mb = fm == UINT64_MAX ? 0 : fm;
            if (o.f) g_st.bytes = o.bytes;
            pthread_mutex_unlock(&g_st_m);
            if (!stopped && fm != UINT64_MAX && fm < g_cfg.min_free_mb) {
                close_file(&o, "low disk space");
                set_error("gravacao parada: menos de %u MB livres", g_cfg.min_free_mb);
                notify("ps5-twitch-live: gravacao parada (disco quase cheio)");
                stopped = 1;
            }
        }
        if (!p) continue;
        if (stopped) { free(p); continue; }

        if (!o.f) { /* files start on a video keyframe */
            if (p->type != FLV_TAG_VIDEO || !p->key) { free(p); continue; }
            if (open_file(&o, ++part, stamp, p) != 0) {
                stopped = 1;
                notify("ps5-twitch-live: nao foi possivel gravar no disco escolhido");
                free(p);
                continue;
            }
        } else if (p->type == FLV_TAG_VIDEO && p->key && o.bytes >= (uint64_t)g_cfg.split_mb << 20) {
            close_file(&o, "size limit");
            if (open_file(&o, ++part, stamp, p) != 0) { stopped = 1; free(p); continue; }
        }

        int rc = 0;
        if (p->type == FLV_TAG_VIDEO && p->gen != o.gen) { /* capture reopened */
            if (!p->key) { free(p); continue; }
            int64_t r = p->ts_ms - o.base;
            if (r <= o.last_v) { o.base -= (o.last_v + 17) - r; r = p->ts_ms - o.base; }
            rc = write_avc_header(&o, (uint32_t)r);
            o.gen = p->gen;
        }
        int64_t rel = p->ts_ms - o.base;
        int64_t *last = p->type == FLV_TAG_VIDEO ? &o.last_v : &o.last_a;
        if (!rc && rel >= 0 && rel >= *last) {
            *last = rel;
            rc = write_tag(&o, p->type, (uint32_t)rel, p->data, p->len);
        }
        free(p);
        if (rc) {
            int e = errno;
            plog("[rec] write failed: %s\n", strerror(e));
            close_file(&o, "write error");
            set_error("erro ao gravar no disco (%s)", strerror(e));
            notify("ps5-twitch-live: gravacao parada (erro no disco)");
            stopped = 1;
        }
    }
    close_file(&o, "stream ended");
    drain();
    return NULL;
}

int recorder_start(const rec_cfg_t *cfg, const flv_meta_t *meta, rec_sps_fn sps_fn) {
    if (atomic_load(&g_running)) return 0;
    g_cfg = *cfg;
    if (!g_cfg.split_mb) g_cfg.split_mb = 3800; /* the panel enforces 500..3900; tests use less */
    if (!g_cfg.min_free_mb) g_cfg.min_free_mb = 2048;
    g_meta = *meta;
    snprintf(g_encoder, sizeof(g_encoder), "%s", meta->encoder ? meta->encoder : "");
    g_meta.encoder = g_encoder;
    g_sps_fn = sps_fn;
    pthread_mutex_lock(&g_st_m);
    memset(&g_st, 0, sizeof(g_st));
    pthread_mutex_unlock(&g_st_m);

    mkdir(g_cfg.dir, 0777);
    struct stat st;
    if (stat(g_cfg.dir, &st) != 0 || !S_ISDIR(st.st_mode) || access(g_cfg.dir, W_OK) != 0) {
        plog("[rec] folder %s is not usable: %s\n", g_cfg.dir, strerror(errno));
        set_error("pasta de gravacao inacessivel: %s", g_cfg.dir);
        return -1;
    }
    uint64_t fm = free_mb(g_cfg.dir);
    plog("[rec] recording enabled: %s (free %llu MB, split %u MB, stop below %u MB)\n", g_cfg.dir,
         (unsigned long long)(fm == UINT64_MAX ? 0 : fm), g_cfg.split_mb, g_cfg.min_free_mb);
    atomic_store(&g_quit, 0);
    atomic_store(&g_running, 1);
    if (pthread_create(&g_thr, NULL, rec_thread, NULL) != 0) {
        atomic_store(&g_running, 0);
        set_error("nao foi possivel iniciar a gravacao");
        return -1;
    }
    return 0;
}

void recorder_stop(void) {
    if (!atomic_load(&g_running)) return;
    atomic_store(&g_running, 0); /* no more pushes */
    atomic_store(&g_quit, 1);
    pthread_cond_broadcast(&Q.c);
    pthread_join(g_thr, NULL);
}

void recorder_get_stats(rec_stats_t *out) {
    pthread_mutex_lock(&g_st_m);
    *out = g_st;
    pthread_mutex_unlock(&g_st_m);
}

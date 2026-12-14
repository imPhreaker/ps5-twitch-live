/* ps5-twitch-live entry point.
 *
 * With /data/ps5-twitch-live/stream.ini (url + key): streams to the RTMP server until
 * stopped (seconds= elapses, the file /data/ps5-twitch-live/stop appears, or a newer
 * copy of the payload is launched). Without it: runs the phase 1 capture test.
 *
 * Based on ps5-discord-ng (c) 2026 geodox, MIT. */
#include "capture_test.h"
#include "log.h"
#include "stream.h"
#include "version.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <unistd.h>

#define DATA_DIR   "/data/ps5-twitch-live"
#define LOG_PATH   DATA_DIR "/ps5-twitch-live.log"
#define INI_PATH   DATA_DIR "/stream.ini"
#define PID_PATH   DATA_DIR "/pid"
#define STOP_PATH  DATA_DIR "/stop"
#define DUMP_PATH  DATA_DIR "/dump.flv"

static volatile int g_stop;

/* ---- single instance ------------------------------------------------------------
 * The pid file holds "pid boot_time". A pid from an earlier boot is stale. A live
 * copy is asked to stop through STOP_PATH; it is never killed (pids get reused). */
static long boot_time(void) {
    struct timeval tv;
    size_t len = sizeof(tv);
    if (sysctlbyname("kern.boottime", &tv, &len, NULL, 0) != 0) return 0;
    return (long)tv.tv_sec;
}

static int pid_alive(int pid) { return kill(pid, 0) == 0 || errno == EPERM; }

static int take_over_instance(void) {
    long bt = boot_time();
    FILE *f = fopen(PID_PATH, "rb");
    if (f) {
        int old = 0;
        long old_bt = 0;
        int n = fscanf(f, "%d %ld", &old, &old_bt);
        fclose(f);
        if (n == 2 && old > 1 && old != (int)getpid() && old_bt == bt && bt && pid_alive(old)) {
            plog("[main] previous copy pid %d is running: asking it to stop\n", old);
            FILE *s = fopen(STOP_PATH, "wb");
            if (s) { fprintf(s, "%d\n", old); fclose(s); }
            int gone = 0;
            for (int i = 0; i < 150 && !gone; i++) { usleep(100000); gone = !pid_alive(old); }
            unlink(STOP_PATH);
            if (!gone) {
                plog("[main] previous copy pid %d did not stop within 15 s\n", old);
                return -1;
            }
            plog("[main] previous copy stopped\n");
        }
    }
    f = fopen(PID_PATH, "wb");
    if (f) { fprintf(f, "%d %ld\n", (int)getpid(), bt); fclose(f); }
    return 0;
}

static void *stop_watcher(void *arg) {
    (void)arg;
    while (!g_stop) {
        usleep(500000);
        FILE *f = fopen(STOP_PATH, "rb");
        if (!f) continue;
        int pid = 0;
        int n = fscanf(f, "%d", &pid);
        fclose(f);
        if (n != 1 || pid == (int)getpid()) {
            plog("[main] stop requested (%s)\n", n == 1 ? "newer copy" : "stop file");
            if (n != 1) unlink(STOP_PATH);
            g_stop = 1;
        }
    }
    return NULL;
}

/* ---- stream.ini ------------------------------------------------------------------- */
static void apply_preset(stream_cfg_t *c, const char *v) {
    if (!strcmp(v, "720p30"))       { c->width = 1280; c->height = 720;  c->fps = 30; c->video_kbps = 3000; }
    else if (!strcmp(v, "720p60"))  { c->width = 1280; c->height = 720;  c->fps = 60; c->video_kbps = 4500; }
    else if (!strcmp(v, "1080p30")) { c->width = 1920; c->height = 1080; c->fps = 30; c->video_kbps = 4500; }
    else if (!strcmp(v, "1080p60")) { c->width = 1920; c->height = 1080; c->fps = 60; c->video_kbps = 6000; }
    else plog("[main] stream.ini: unknown preset '%s' ignored\n", v);
}

static int load_stream_ini(stream_cfg_t *c) {
    FILE *f = fopen(INI_PATH, "rb");
    if (!f) return -1;
    memset(c, 0, sizeof(*c));
    apply_preset(c, "720p60");
    c->audio_kbps = 128;
    char line[600];
    for (int pass = 0; pass < 2; pass++) { /* preset first, then keys that override it */
        rewind(f);
        while (fgets(line, sizeof(line), f)) {
            char k[64], v[512];
            if (line[0] == '#' || line[0] == ';') continue;
            if (sscanf(line, " %63[^= ] = %511s", k, v) != 2) continue;
            unsigned long n = strtoul(v, NULL, 10);
            if (pass == 0) { if (!strcmp(k, "preset")) apply_preset(c, v); continue; }
            if      (!strcmp(k, "preset")) continue;
            else if (!strcmp(k, "url")) snprintf(c->url, sizeof(c->url), "%s", v);
            else if (!strcmp(k, "key")) snprintf(c->key, sizeof(c->key), "%s", v);
            else if (!strcmp(k, "video_kbps")) c->video_kbps = (uint32_t)n;
            else if (!strcmp(k, "audio_kbps")) c->audio_kbps = (uint32_t)n;
            else if (!strcmp(k, "seconds")) c->seconds = (uint32_t)n;
            else if (!strcmp(k, "full_screen")) c->full_screen = (uint32_t)n;
            else if (!strcmp(k, "dump_flv_s")) c->dump_flv_s = (uint32_t)n;
            else plog("[main] stream.ini: unknown key '%s' ignored\n", k);
        }
    }
    fclose(f);
    if (c->video_kbps < 500) c->video_kbps = 500;
    if (c->video_kbps > 8000) c->video_kbps = 8000;
    if (c->audio_kbps < 64) c->audio_kbps = 64;
    if (c->audio_kbps > 160) c->audio_kbps = 160; /* Twitch maximum */
    if (c->dump_flv_s > 120) c->dump_flv_s = 120;
    c->dump_path = DUMP_PATH;
    return (c->url[0] && c->key[0]) ? 0 : -2;
}

int main(void) {
    mkdir(DATA_DIR, 0755);
    log_open(LOG_PATH);
    plog("[main] ps5-twitch-live %s pid %d\n", PTL_VERSION_FULL, (int)getpid());

    stream_cfg_t cfg;
    int ini = load_stream_ini(&cfg);
    if (ini == -1) {
        plog("[main] no %s: running the phase 1 capture test\n", INI_PATH);
        int rc = capture_test_run();
        log_close();
        return rc;
    }
    if (ini != 0) {
        plog("[main] %s needs both url= and key=\n", INI_PATH);
        notify("ps5-twitch-live: stream.ini sem url= ou key=");
        log_close();
        return 1;
    }

    if (take_over_instance() != 0) {
        notify("ps5-twitch-live: a copia anterior nao parou. Reinicie o console.");
        log_close();
        return 1;
    }
    unlink(STOP_PATH);

    plog("[main] stream: %ux%u@%u video %u kbps audio %u kbps, url=%s key=<%zu chars>, seconds=%u, "
         "full_screen=%u dump_flv_s=%u\n", cfg.width, cfg.height, cfg.fps, cfg.video_kbps, cfg.audio_kbps,
         cfg.url, strlen(cfg.key), cfg.seconds, cfg.full_screen, cfg.dump_flv_s);

    pthread_t w;
    if (pthread_create(&w, NULL, stop_watcher, NULL) == 0) pthread_detach(w);

    notify("ps5-twitch-live: transmitindo para %s", cfg.url);
    int rc = stream_run(&cfg, &g_stop);
    g_stop = 1;
    memset(cfg.key, 0, sizeof(cfg.key));
    if (rc != 0) notify("ps5-twitch-live: falha ao iniciar a captura (%d), veja o log", rc);
    else notify("ps5-twitch-live: transmissao encerrada");

    FILE *f = fopen(PID_PATH, "rb");
    if (f) {
        int pid = 0;
        int n = fscanf(f, "%d", &pid);
        fclose(f);
        if (n == 1 && pid == (int)getpid()) unlink(PID_PATH);
    }
    plog("[main] exit\n");
    log_close();
    return rc ? 1 : 0;
}

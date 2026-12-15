/* ps5-twitch-live entry point.
 *
 * Resident payload: web panel on :8100 (settings, stream key, start/stop, status),
 * streaming to Twitch over RTMPS (or any RTMP/RTMPS server). Stops when the file
 * /data/ps5-twitch-live/stop appears or a newer copy of the payload is launched.
 * With /data/ps5-twitch-live/capture.ini present it runs the phase 1 capture test instead.
 *
 * Based on ps5-discord-ng (c) 2026 geodox, MIT. */
#include "capture_test.h"
#include "control.h"
#include "http.h"
#include "log.h"
#include "pad.h"
#include "rtmp.h"
#include "tls.h"
#include "version.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <ucontext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/thr.h>
#include <sys/time.h>
#include <unistd.h>

#define DATA_DIR   "/data/ps5-twitch-live"
#define LOG_PATH   DATA_DIR "/ps5-twitch-live.log"
#define INI_PATH   DATA_DIR "/stream.ini"   /* phase 2 file, imported once */
#define CAPTURE_INI DATA_DIR "/capture.ini"
#define HTTP_PORT_FIRST 8100     /* ps5-discord-ng owns 8099 */
#define HTTP_PORT_LAST  8109
#define PROC_NAME  "twitchjb.elf"
#define PID_PATH   DATA_DIR "/pid"
#define STOP_PATH  DATA_DIR "/stop"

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

/* ---- crash report ---------------------------------------------------------------
 * Best effort: writes the signal, fault address and instruction pointer to the log so a
 * crash can be located (rip - &main gives the offset inside our code). Not async-signal-
 * safe in theory (plog takes a mutex), acceptable for a last message before exiting. */
int main(void);

static void crash_handler(int sig, siginfo_t *si, void *uc_) {
    uintptr_t rip = 0;
#if defined(__x86_64__)
    ucontext_t *uc = uc_;
    rip = (uintptr_t)uc->uc_mcontext.mc_rip;
#else
    (void)uc_;
#endif
    plog("[main] CRASH: signal %d at address %p, rip %p (main at %p, offset %#lx)\n", sig,
         si ? si->si_addr : NULL, (void *)rip, (void *)&main, (unsigned long)(rip - (uintptr_t)&main));
    log_close();
    unlink(PID_PATH);
    _exit(128 + sig);
}

static void install_crash_handler(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
    for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++) sigaction(sigs[i], &sa, NULL);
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

static int g_http_fd = -1;

static void *http_thread(void *arg) {
    (void)arg;
    http_loop(g_http_fd, &g_stop);
    return NULL;
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    install_crash_handler();
    /* Same call elfldr makes to name payload processes (otherwise "payload.elf"). */
    thr_set_name(-1, PROC_NAME);
    mkdir(DATA_DIR, 0755);
    log_open(LOG_PATH);
    plog("[main] ps5-twitch-live %s pid %d\n", PTL_VERSION_FULL, (int)getpid());

    if (access(CAPTURE_INI, F_OK) == 0) {
        plog("[main] %s present: running the phase 1 capture test\n", CAPTURE_INI);
        int rc = capture_test_run();
        log_close();
        return rc;
    }

    if (take_over_instance() != 0) {
        notify("ps5-twitch-live: a copia anterior nao parou. Reinicie o console.");
        log_close();
        return 1;
    }
    unlink(STOP_PATH);

    char err[160] = "";
    if (tls_init(err, sizeof(err)) != 0) {
        plog("[main] TLS unavailable: %s (rtmps and the key vault will not work)\n", err);
        notify("ps5-twitch-live: TLS indisponivel (%s)", err);
    }
    rtmp_set_tls_opener(tls_open);
    ctl_init(DATA_DIR, LOG_PATH, INI_PATH);

    pthread_t ht, w;
    int port = 0, http_ok = 0;
    g_http_fd = http_listen(HTTP_PORT_FIRST, HTTP_PORT_LAST, &port);
    if (g_http_fd >= 0 && pthread_create(&ht, NULL, http_thread, NULL) == 0) http_ok = 1;
    if (pthread_create(&w, NULL, stop_watcher, NULL) == 0) pthread_detach(w);

    char ip[64];
    http_lan_ip(ip, sizeof(ip));
    if (http_ok) {
        plog("[main] panel: http://%s:%d/\n", ip, port);
        notify("ps5-twitch-live: painel em http://%s:%d", ip, port);
    } else {
        plog("[main] web panel unavailable: ports %d-%d busy\n", HTTP_PORT_FIRST, HTTP_PORT_LAST);
        notify("ps5-twitch-live: portas %d-%d ocupadas, painel indisponivel", HTTP_PORT_FIRST, HTTP_PORT_LAST);
    }

    pad_start(ctl_toggle);
    ctl_apply_pad_settings();

    if (ctl_autostart_enabled()) {
        plog("[main] autostart\n");
        if (ctl_start(err, sizeof(err)) != 0) plog("[main] autostart failed: %s\n", err);
    }

    for (int tick = 0; !g_stop; tick++) {
        usleep(250000);
        if (ctl_quit_requested()) g_stop = 1;
        if (tick % 8 == 0) ctl_tick();
    }

    plog("[main] shutting down\n");
    ctl_stop();
    pad_stop();
    if (http_ok) pthread_join(ht, NULL);

    FILE *f = fopen(PID_PATH, "rb");
    if (f) {
        int pid = 0;
        int n = fscanf(f, "%d", &pid);
        fclose(f);
        if (n == 1 && pid == (int)getpid()) unlink(PID_PATH);
    }
    plog("[main] exit\n");
    log_close();
    return 0;
}

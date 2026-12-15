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
#include "rtmp.h"
#include "stream.h"
#include "tls.h"
#include "version.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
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
#include <time.h>
#include <ps5/mdbg.h>

#define DATA_DIR   "/data/ps5-twitch-live"
#define LOG_PATH   DATA_DIR "/ps5-twitch-live.log"
#define INI_PATH   DATA_DIR "/stream.ini"   /* phase 2 file, imported once */
#define CAPTURE_INI DATA_DIR "/capture.ini"
#define HTTP_PORT_FIRST 8100     /* ps5-discord-ng owns 8099 */
#define HTTP_PORT_LAST  8109
#define PROC_NAME  "twitchjb.elf"
#define PID_PATH   DATA_DIR "/pid"
#define STOP_PATH  DATA_DIR "/stop"
#define PAD_GUARD  DATA_DIR "/pad_opening"   /* left by 1.0.0-rc1; removed on start */

static volatile int g_stop;

/* ---- single instance ------------------------------------------------------------
 * Same scheme as ps5-discord-ng (c) 2026 geodox, MIT: the pid file holds "pid addr m0 m1".
 * A newer copy reads m0/m1 back from the old pid at addr (mdbg_copyout) before touching it:
 * pids are reused across reboots and other payloads get the same low pids, so a bare pid
 * proves nothing. Only a verified copy is asked to stop, and killed if it does not. */
static volatile uint64_t g_instance_marker[2];

static int pid_alive(int pid) { return kill(pid, 0) == 0 || errno == EPERM; }

static int wait_pid_gone(int pid, int ms) {
    for (int t = 0; t < ms; t += 100) {
        if (!pid_alive(pid)) return 1;
        usleep(100000);
    }
    return !pid_alive(pid);
}

static int take_over_instance(void) {
    FILE *f = fopen(PID_PATH, "rb");
    if (f) {
        int old = 0;
        unsigned long addr = 0;
        unsigned long long m0 = 0, m1 = 0;
        int n = fscanf(f, "%d %lx %llx %llx", &old, &addr, &m0, &m1);
        fclose(f);
        if (n >= 1 && old > 1 && old != (int)getpid() && pid_alive(old)) {
            uint64_t seen[2] = {0, 0};
            if (n != 4 || !addr || mdbg_copyout(old, (intptr_t)addr, seen, sizeof(seen)) != 0 ||
                seen[0] != m0 || seen[1] != m1) {
                plog("[main] pid file names pid %d, which is not a running ps5-twitch-live: left alone\n", old);
            } else {
                plog("[main] previous copy pid %d is running: asking it to stop\n", old);
                FILE *st = fopen(STOP_PATH, "wb");
                if (st) { fprintf(st, "%d\n", old); fclose(st); }
                int gone = wait_pid_gone(old, 10000);
                if (!gone) {
                    plog("[main] previous copy pid %d did not stop: killing it\n", old);
                    kill(old, SIGKILL);
                    gone = wait_pid_gone(old, 5000);
                }
                unlink(STOP_PATH);
                if (!gone) {
                    plog("[main] previous copy pid %d is still alive after SIGKILL\n", old);
                    return -1;
                }
                plog("[main] previous copy stopped\n");
            }
        }
    }
    return 0;
}

/* ---- crash report ---------------------------------------------------------------
 * Best effort: writes the signal, fault address and instruction pointer to the log so a
 * crash can be located (rip - &main gives the offset inside our code). Not async-signal-
 * safe in theory (plog takes a mutex), acceptable for a last message before exiting. */
static void write_pid_file(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    g_instance_marker[0] = ((uint64_t)ts.tv_sec << 32) ^ (uint64_t)ts.tv_nsec ^ 0x50544c49u;
    g_instance_marker[1] = ((uint64_t)getpid() << 40) ^ (uint64_t)time(NULL) ^ (uintptr_t)&ts;
    FILE *f = fopen(PID_PATH, "wb");
    if (f) {
        fprintf(f, "%d %lx %llx %llx\n", (int)getpid(), (unsigned long)(uintptr_t)g_instance_marker,
                (unsigned long long)g_instance_marker[0], (unsigned long long)g_instance_marker[1]);
        fclose(f);
    }
}

/* The previous copy may be stuck inside a system call; reading its memory or killing it
 * can then block the caller too. Run the check on a helper thread with a deadline. */
static atomic_int g_takeover_rc = 99;

static void *takeover_thread(void *arg) {
    (void)arg;
    atomic_store(&g_takeover_rc, take_over_instance());
    return NULL;
}

static int take_over_with_deadline(int ms) {
    pthread_t t;
    if (pthread_create(&t, NULL, takeover_thread, NULL) != 0) return take_over_instance();
    pthread_detach(t);
    for (int waited = 0; waited < ms; waited += 100) {
        int rc = atomic_load(&g_takeover_rc);
        if (rc != 99) return rc;
        usleep(100000);
    }
    plog("[main] checking the previous copy did not finish in %d ms (it is probably stuck in the system): "
         "continuing without it — reboot the console to clear it\n", ms);
    return 1;
}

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

    int to = take_over_with_deadline(20000);
    if (to != 0) /* a stuck copy cannot be removed without a reboot; run anyway (next free port) */
        notify("ps5-twitch-live: uma copia anterior travada continua rodando; reinicie o console quando puder");
    write_pid_file();
    unlink(STOP_PATH);

    char err[160] = "";
    if (tls_init(err, sizeof(err)) != 0) {
        plog("[main] TLS unavailable: %s (rtmps and the key vault will not work)\n", err);
        notify("ps5-twitch-live: TLS indisponivel (%s)", err);
    }
    rtmp_set_tls_opener(tls_open);
    ctl_init(DATA_DIR, LOG_PATH, INI_PATH);
    stream_set_home_query(ctl_home_query);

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

    unlink(PAD_GUARD);

    if (ctl_autostart_enabled()) {
        plog("[main] autostart\n");
        if (ctl_start(err, sizeof(err)) != 0) plog("[main] autostart failed: %s\n", err);
    }

    struct timespec rt0;
    clock_gettime(CLOCK_REALTIME, &rt0);
    uint64_t mono_prev = mono_us(), real_prev = (uint64_t)rt0.tv_sec * 1000000ULL + (uint64_t)rt0.tv_nsec / 1000ULL;
    for (int tick = 0; !g_stop; tick++) {
        usleep(250000);
        /* rest mode: this loop wakes every 250 ms; a much longer gap on either clock means the
         * console froze the payload (CLOCK_MONOTONIC may or may not count the suspended time) */
        struct timespec rt;
        clock_gettime(CLOCK_REALTIME, &rt);
        uint64_t mono_now = mono_us(), real_now = (uint64_t)rt.tv_sec * 1000000ULL + (uint64_t)rt.tv_nsec / 1000ULL;
        uint64_t gap_m = mono_now - mono_prev, gap_r = real_now > real_prev ? real_now - real_prev : 0;
        mono_prev = mono_now;
        real_prev = real_now;
        /* only the monotonic clock ends a stream: a wall-clock jump alone may be a time sync */
        if (gap_m > 15000000ULL) ctl_on_resume(gap_m / 1000ULL);
        else if (gap_r > 15000000ULL)
            plog("[main] wall clock jumped %llu s while the monotonic clock moved %llu ms (time sync or rest)\n",
                 (unsigned long long)(gap_r / 1000000ULL), (unsigned long long)(gap_m / 1000ULL));
        if (ctl_quit_requested()) g_stop = 1;
        if (tick % 8 == 0) ctl_tick();
    }

    plog("[main] shutting down\n");
    ctl_stop();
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

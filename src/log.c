/* Based on stream/stream_log.c from ps5-discord-ng (c) 2026 geodox, MIT.
 * The Discord-specific redaction was dropped: nothing secret is logged here.
 * The stream key, once it exists (phase 3), must never be passed to plog(). */
#include "log.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static FILE *g_fp;
static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_t0;
static char g_path[256];
static size_t g_written;
#define LOG_ROTATE_BYTES (4u << 20)

uint64_t mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
}

void log_open(const char *path) {
    pthread_mutex_lock(&g_mtx);
    if (g_fp) fclose(g_fp);
    /* keep the last runs (they may hold the reason of a crash, a hang or a drop):
     * .prev is the previous run, .prev2 .. .prev5 older ones */
    char from[280], to[280];
    for (int i = 5; i >= 2; i--) {
        if (i == 2) snprintf(from, sizeof(from), "%s.prev", path);
        else snprintf(from, sizeof(from), "%s.prev%d", path, i - 1);
        snprintf(to, sizeof(to), "%s.prev%d", path, i);
        rename(from, to);
    }
    snprintf(to, sizeof(to), "%s.prev", path);
    rename(path, to);
    g_fp = fopen(path, "wb");
    snprintf(g_path, sizeof(g_path), "%s", path);
    g_written = 0;
    if (!g_t0) g_t0 = mono_us();
    pthread_mutex_unlock(&g_mtx);
}

void log_close(void) {
    pthread_mutex_lock(&g_mtx);
    if (g_fp) { fclose(g_fp); g_fp = NULL; }
    pthread_mutex_unlock(&g_mtx);
}

static void log_line(const char *msg) {
    uint64_t t = mono_us() - g_t0;
    char line[1200];
    size_t len = strlen(msg);
    snprintf(line, sizeof(line), "[%5llu.%03llu] %s%s",
             (unsigned long long)(t / 1000000ULL), (unsigned long long)((t / 1000ULL) % 1000ULL),
             msg, (len && msg[len - 1] == '\n') ? "" : "\n");
    pthread_mutex_lock(&g_mtx);
    fputs(line, stdout);
    fflush(stdout);
    if (g_fp) {
        fputs(line, g_fp);
        fflush(g_fp);
        g_written += strlen(line);
        if (g_written > LOG_ROTATE_BYTES && g_path[0]) { /* resident payload: keep the log bounded */
            char old[270];
            snprintf(old, sizeof(old), "%s.1", g_path);
            fclose(g_fp);
            rename(g_path, old);
            g_fp = fopen(g_path, "wb");
            g_written = 0;
        }
    }
    pthread_mutex_unlock(&g_mtx);
}

void plog(const char *fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    log_line(msg);
}

typedef struct notify_req { char u[45]; char message[3075]; } notify_req_t;
extern int sceKernelSendNotificationRequest(int, notify_req_t *, size_t, int);

void notify(const char *fmt, ...) {
    notify_req_t req;
    memset(&req, 0, sizeof(req));
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(req.message, sizeof(req.message), fmt, ap);
    va_end(ap);
    char msg[1100];
    snprintf(msg, sizeof(msg), "[notify] %s", req.message);
    log_line(msg);
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

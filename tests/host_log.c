/* Host (Linux) replacement for src/log.c: same API, stdout only, no PS5 notifications. */
#include "log.h"

#include <stdarg.h>
#include <stdio.h>
#include <time.h>

static uint64_t g_t0;

uint64_t mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
}

void log_open(const char *path) { (void)path; g_t0 = mono_us(); }
void log_close(void) {}

void plog(const char *fmt, ...) {
    if (!g_t0) g_t0 = mono_us();
    uint64_t t = mono_us() - g_t0;
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    size_t n = 0;
    while (msg[n]) n++;
    printf("[%5llu.%03llu] %s%s", (unsigned long long)(t / 1000000ULL),
           (unsigned long long)((t / 1000ULL) % 1000ULL), msg, (n && msg[n - 1] == '\n') ? "" : "\n");
    fflush(stdout);
}

void notify(const char *fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    plog("[notify] %s", msg);
}

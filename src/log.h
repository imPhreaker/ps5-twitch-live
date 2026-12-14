/* Logging for ps5-twitch-live.
 * Every line goes to the log file (flushed per line) and stdout, prefixed with
 * seconds.milliseconds since the payload started. Callers put a subsystem tag
 * at the start of the message: [main] [avcap] [aac] [flv] [rtmp] ... */
#ifndef PTL_LOG_H
#define PTL_LOG_H

#include <stdint.h>

void log_open(const char *path);
void log_close(void);
void plog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Microseconds on CLOCK_MONOTONIC (shared clock for video, audio and logs). */
uint64_t mono_us(void);

/* PS5 system notification (also logged). */
void notify(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif

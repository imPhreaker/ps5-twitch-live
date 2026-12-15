/* Experimental microphone probe (see mic.c for the safety rules). PS5 only. */
#ifndef PTL_MIC_H
#define PTL_MIC_H

#include <stddef.h>

/* Blocks the probe for good if guard_path survived the previous run. */
void mic_init(const char *guard_path, const char *wav_path);

/* Starts the probe in the background. 0 or <0 + Portuguese reason. */
int mic_probe_start(char *err, size_t cap);

/* 0 never run, 1 running, 2 finished, 3 blocked; msg gets the result. */
int mic_status(char *msg, size_t cap);

#endif

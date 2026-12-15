/* Local recording of the stream (FLV files), independent of the network: everything the
 * capture produces is written, even what the sender drops on congestion. Own thread and
 * queue so a slow disk never stalls the capture. Portable C (PS5 + Linux). Log tag: [rec]. */
#ifndef PTL_RECORDER_H
#define PTL_RECORDER_H

#include <stddef.h>
#include <stdint.h>

#include "flv.h"

typedef struct rec_cfg {
    char dir[192];           /* created if missing (one level) */
    uint32_t split_mb;       /* new file after this size, at a keyframe */
    uint32_t min_free_mb;    /* stop below this free space */
} rec_cfg_t;

/* Returns the current SPS/PPS (Annex-B or raw NAL). Called on the recorder thread. */
typedef int (*rec_sps_fn)(uint8_t *sps, size_t *sps_len, uint8_t *pps, size_t *pps_len);

typedef struct rec_stats {
    int active;              /* a file is open */
    char file[320];          /* current/last file */
    uint64_t bytes;          /* bytes in the current file */
    uint64_t free_mb;        /* free space in dir */
    char error[128];         /* why it stopped (Portuguese), "" when fine */
} rec_stats_t;

/* Starts the recorder (no file is created until the first keyframe). 0 or <0 + error. */
int recorder_start(const rec_cfg_t *cfg, const flv_meta_t *meta, rec_sps_fn sps_fn);

/* Queues one packet (copy). gen = capture generation (a change triggers a new AVC header). */
void recorder_push(uint8_t type, int key, uint32_t gen, int64_t ts_ms, const uint8_t *body, size_t len);

/* Flushes and closes the current file, stops the thread. */
void recorder_stop(void);

void recorder_get_stats(rec_stats_t *out);

#endif

/* Capture -> FLV -> RTMP pipeline. Log tags: [stream] [video] [audio] [queue]. */
#ifndef PTL_STREAM_H
#define PTL_STREAM_H

#include <stdint.h>

typedef struct stream_cfg {
    char url[256];          /* rtmp://host[:port]/app */
    char key[256];          /* stream key: never logged */
    uint32_t width, height, fps;
    uint32_t video_kbps;
    uint32_t audio_kbps;    /* hardware AAC bitrate request */
    uint32_t full_screen;
    uint32_t seconds;       /* 0 = until stopped */
    uint32_t dump_flv_s;    /* >0: also write the first N seconds sent to dump.flv */
    uint32_t adaptive;      /* lower/raise the encoder bitrate with the network */
    uint32_t dest2;         /* also stream to dest2_url with dest2_key */
    char dest2_url[256];
    char dest2_key[256];    /* never logged */
    uint32_t record;        /* also record to record_dir (FLV files) */
    char record_dir[192];
    uint32_t record_split_mb, record_min_free_mb;
    const char *dump_path;
} stream_cfg_t;

enum { STREAM_IDLE = 0, STREAM_STARTING, STREAM_CONNECTING, STREAM_LIVE, STREAM_RECONNECTING };

typedef struct stream_stats {
    int phase;                  /* STREAM_* */
    uint64_t started_us;        /* mono_us() when stream_run began, 0 when idle */
    uint32_t video_kbps, sent_kbps, fps, queue_ms; /* last second */
    int audio_mode;             /* 0 none, 1 AAC, 2 silence */
    uint64_t reconnects, overloads, dropped;
    uint32_t target_kbps;       /* encoder bitrate in use */
    uint32_t adaptations;       /* adaptive bitrate changes */
    uint32_t capture_restarts;  /* captures reopened */
    int showing_home;           /* game-only mode switched to the whole screen (no game) */
    int dest2_phase;            /* STREAM_* of the second destination */
    uint32_t dest2_sent_kbps;
    uint64_t dest2_reconnects;
    char dest2_error[160];
    char last_error[160];       /* last connection error, cleared when live */
} stream_stats_t;

/* Snapshot of the running stream (thread-safe; zeroed phase when idle). */
void stream_get_stats(stream_stats_t *out);

/* Game-only mode: show the whole screen while no game runs (applied with a capture reopen). */
void stream_set_show_home(int on);

/* Optional: asked on every capture (re)open attempt whether no game runs (1 = show the
 * whole screen), so a game launch reopens the capture once, already in the right mode. */
typedef int (*stream_home_query_fn)(void);
void stream_set_home_query(stream_home_query_fn fn);

/* Runs until *stop becomes non-zero or cfg->seconds elapse. Returns 0, or <0 if the
 * capture could not start. Reconnects to the server on its own. */
int stream_run(const stream_cfg_t *cfg, volatile int *stop);

#endif

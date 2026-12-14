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
    const char *dump_path;
} stream_cfg_t;

/* Runs until *stop becomes non-zero or cfg->seconds elapse. Returns 0, or <0 if the
 * capture could not start. Reconnects to the server on its own. */
int stream_run(const stream_cfg_t *cfg, volatile int *stop);

#endif

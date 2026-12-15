/* Runs src/stream.c on Linux against tests/fake_avcap.c.
 * usage: host_stream <rtmp url> <key> <seconds> [dump.flv] */
#include "log.h"
#include "stream.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: host_stream url key seconds [dump.flv]\n"); return 2; }
    stream_cfg_t c;
    memset(&c, 0, sizeof(c));
    snprintf(c.url, sizeof(c.url), "%s", argv[1]);
    snprintf(c.key, sizeof(c.key), "%s", argv[2]);
    c.width = 1280; c.height = 720; c.fps = 60;
    c.video_kbps = 3000; c.audio_kbps = 128;
    c.seconds = (uint32_t)atoi(argv[3]);
    if (argc > 4) { c.dump_flv_s = 20; c.dump_path = argv[4]; }
    c.adaptive = getenv("PTL_ADAPTIVE") ? 1 : 0;
    volatile int stop = 0;
    return stream_run(&c, &stop) == 0 ? 0 : 1;
}

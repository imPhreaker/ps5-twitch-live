/* Runs src/stream.c on Linux against tests/fake_avcap.c.
 * usage: host_stream <rtmp url> <key> <seconds> [dump.flv] */
#include "log.h"
#include "stream.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>

/* PTL_HOME_AT_S=N: "no game" at second N (whole screen), "game" again 5 s later. */
static void *home_toggle(void *arg) {
    int at = *(int *)arg;
    sleep((unsigned)at);
    stream_set_show_home(1);
    sleep(5);
    stream_set_show_home(0);
    return NULL;
}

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
    if (getenv("PTL_DEST2_URL") && getenv("PTL_DEST2_KEY")) {
        c.dest2 = 1;
        snprintf(c.dest2_url, sizeof(c.dest2_url), "%s", getenv("PTL_DEST2_URL"));
        snprintf(c.dest2_key, sizeof(c.dest2_key), "%s", getenv("PTL_DEST2_KEY"));
    }
    if (getenv("PTL_RECORD_DIR")) {
        c.record = 1;
        snprintf(c.record_dir, sizeof(c.record_dir), "%s", getenv("PTL_RECORD_DIR"));
        c.record_split_mb = getenv("PTL_RECORD_SPLIT_MB") ? (uint32_t)atoi(getenv("PTL_RECORD_SPLIT_MB")) : 3800;
        c.record_min_free_mb = 100;
    }
    static int home_at;
    if (getenv("PTL_HOME_AT_S")) {
        home_at = atoi(getenv("PTL_HOME_AT_S"));
        pthread_t t;
        pthread_create(&t, NULL, home_toggle, &home_at);
        pthread_detach(t);
    }
    volatile int stop = 0;
    return stream_run(&c, &stop) == 0 ? 0 : 1;
}

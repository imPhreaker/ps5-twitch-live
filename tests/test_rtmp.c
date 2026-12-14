/* test_rtmp <rtmp url> <key>: publishes dummy metadata/audio, then checks a dead port fails cleanly. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "amf.h"
#include "bytebuf.h"
#include "rtmp.h"

static int fail(const char *m) { fprintf(stderr, "FAIL: %s\n", m); return 1; }

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: %s <rtmp url> <key>\n", argv[0]); return 2; }
    char err[256] = "";
    rtmp_t *r = rtmp_publish(argv[1], argv[2], NULL, err, sizeof(err));
    if (!r) { fprintf(stderr, "FAIL: publish: %s\n", err); return 1; }

    bytebuf_t b;
    bb_init(&b);
    amf_string(&b, "@setDataFrame");
    amf_string(&b, "onMetaData");
    amf_ecma_begin(&b, 2);
    amf_prop_number(&b, "width", 1280);
    amf_prop_number(&b, "height", 720);
    amf_object_end(&b);
    if (rtmp_send(r, 18, 0, b.p, b.len)) return fail("send metadata");
    bb_free(&b);

    const uint8_t seq[4] = { 0xAF, 0x00, 0x11, 0x90 };
    if (rtmp_send(r, 8, 0, seq, sizeof(seq))) return fail("send aac config");
    uint8_t frame[200];
    memset(frame, 0, sizeof(frame));
    frame[0] = 0xAF; frame[1] = 0x01;
    for (int i = 1; i <= 20; i++) {
        if (rtmp_send(r, 8, (uint32_t)(i * 100), frame, sizeof(frame))) return fail("send audio");
        if (rtmp_poll(r)) return fail("poll");
        struct timespec ts = { 0, 100 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    /* large message with extended timestamp and multi-chunk split */
    uint8_t *big = calloc(1, 20000);
    big[0] = 0xAF; big[1] = 0x01;
    int rc = rtmp_send(r, 8, 0x01000000u, big, 20000);
    free(big);
    if (rc) return fail("send big/ext-ts");
    printf("bytes sent: %llu\n", (unsigned long long)rtmp_bytes_sent(r));
    rtmp_close(r);
    printf("PASS publish\n");

    /* unreachable port must fail cleanly within the timeout */
    rtmp_url_t u;
    if (rtmp_parse_url(argv[1], &u)) return fail("parse");
    char bad[400];
    snprintf(bad, sizeof(bad), "rtmp://%s:1/%s", u.host, u.app);
    time_t t0 = time(NULL);
    rtmp_t *r2 = rtmp_publish(bad, argv[2], NULL, err, sizeof(err));
    long dt = (long)(time(NULL) - t0);
    if (r2) { rtmp_close(r2); return fail("unreachable port unexpectedly connected"); }
    printf("unreachable port failed in %lds: %s\n", dt, err);
    if (dt > 12 || !err[0]) return fail("unreachable case slow or no message");
    printf("PASS unreachable\n");
    return 0;
}

/* Growable byte buffer with big-endian writers (RTMP/FLV/AMF are big-endian). */
#ifndef PTL_BYTEBUF_H
#define PTL_BYTEBUF_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct bytebuf {
    uint8_t *p;
    size_t len, cap;
    int oom; /* set when an allocation failed; writes become no-ops */
} bytebuf_t;

static inline void bb_init(bytebuf_t *b) { memset(b, 0, sizeof(*b)); }
static inline void bb_free(bytebuf_t *b) { free(b->p); bb_init(b); }
static inline void bb_reset(bytebuf_t *b) { b->len = 0; b->oom = 0; }

static inline int bb_reserve(bytebuf_t *b, size_t extra) {
    if (b->oom) return -1;
    if (b->len + extra <= b->cap) return 0;
    size_t ncap = b->cap ? b->cap : 256;
    while (ncap < b->len + extra) ncap *= 2;
    uint8_t *np = realloc(b->p, ncap);
    if (!np) { b->oom = 1; return -1; }
    b->p = np;
    b->cap = ncap;
    return 0;
}

static inline void bb_put(bytebuf_t *b, const void *src, size_t n) {
    if (bb_reserve(b, n) == 0) { memcpy(b->p + b->len, src, n); b->len += n; }
}
static inline void bb_u8(bytebuf_t *b, uint8_t v) { bb_put(b, &v, 1); }
static inline void bb_be16(bytebuf_t *b, uint16_t v) { uint8_t t[2] = { (uint8_t)(v >> 8), (uint8_t)v }; bb_put(b, t, 2); }
static inline void bb_be24(bytebuf_t *b, uint32_t v) { uint8_t t[3] = { (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v }; bb_put(b, t, 3); }
static inline void bb_be32(bytebuf_t *b, uint32_t v) {
    uint8_t t[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    bb_put(b, t, 4);
}

static inline uint32_t rd_be16(const uint8_t *p) { return ((uint32_t)p[0] << 8) | p[1]; }
static inline uint32_t rd_be24(const uint8_t *p) { return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2]; }
static inline uint32_t rd_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

#endif

#include "amf.h"

static void put_double_be(bytebuf_t *b, double v) {
    uint64_t u;
    memcpy(&u, &v, 8);
    uint8_t t[8];
    for (int i = 0; i < 8; i++) t[i] = (uint8_t)(u >> (56 - 8 * i));
    bb_put(b, t, 8);
}

static void put_str16(bytebuf_t *b, const char *s) {
    size_t n = strlen(s);
    if (n > 0xffff) n = 0xffff;
    bb_be16(b, (uint16_t)n);
    bb_put(b, s, n);
}

void amf_number(bytebuf_t *b, double v) { bb_u8(b, AMF0_NUMBER); put_double_be(b, v); }
void amf_bool(bytebuf_t *b, int v) { bb_u8(b, AMF0_BOOLEAN); bb_u8(b, v ? 1 : 0); }
void amf_string(bytebuf_t *b, const char *s) { bb_u8(b, AMF0_STRING); put_str16(b, s); }
void amf_null(bytebuf_t *b) { bb_u8(b, AMF0_NULL); }
void amf_object_begin(bytebuf_t *b) { bb_u8(b, AMF0_OBJECT); }
void amf_ecma_begin(bytebuf_t *b, uint32_t count) { bb_u8(b, AMF0_ECMA_ARRAY); bb_be32(b, count); }
void amf_key(bytebuf_t *b, const char *key) { put_str16(b, key); }
void amf_object_end(bytebuf_t *b) { bb_be16(b, 0); bb_u8(b, AMF0_OBJECT_END); }
void amf_prop_number(bytebuf_t *b, const char *k, double v) { amf_key(b, k); amf_number(b, v); }
void amf_prop_string(bytebuf_t *b, const char *k, const char *v) { amf_key(b, k); amf_string(b, v); }
void amf_prop_bool(bytebuf_t *b, const char *k, int v) { amf_key(b, k); amf_bool(b, v); }

void amf_reader_init(amf_reader_t *r, const uint8_t *p, size_t len) {
    r->p = p;
    r->len = len;
    r->pos = 0;
    r->err = 0;
}

int amf_peek_type(const amf_reader_t *r) { return r->pos < r->len ? r->p[r->pos] : -1; }

static int need(amf_reader_t *r, size_t n) {
    if (r->pos + n > r->len) { r->err = 1; return -1; }
    return 0;
}

int amf_read_string(amf_reader_t *r, char *out, size_t cap) {
    if (amf_peek_type(r) != AMF0_STRING || need(r, 3)) return -1;
    size_t n = rd_be16(r->p + r->pos + 1);
    if (need(r, 3 + n)) return -1;
    if (cap) {
        size_t c = n < cap - 1 ? n : cap - 1;
        memcpy(out, r->p + r->pos + 3, c);
        out[c] = '\0';
    }
    r->pos += 3 + n;
    return 0;
}

int amf_read_number(amf_reader_t *r, double *out) {
    if (amf_peek_type(r) != AMF0_NUMBER || need(r, 9)) return -1;
    uint64_t u = 0;
    for (int i = 0; i < 8; i++) u = (u << 8) | r->p[r->pos + 1 + i];
    memcpy(out, &u, 8);
    r->pos += 9;
    return 0;
}

static int skip_props(amf_reader_t *r, int depth);

static int skip_value(amf_reader_t *r, int depth) {
    if (depth > 16 || need(r, 1)) return -1;
    uint8_t t = r->p[r->pos++];
    switch (t) {
    case AMF0_NUMBER: if (need(r, 8)) return -1; r->pos += 8; return 0;
    case AMF0_BOOLEAN: if (need(r, 1)) return -1; r->pos += 1; return 0;
    case AMF0_STRING: {
        if (need(r, 2)) return -1;
        size_t n = rd_be16(r->p + r->pos);
        if (need(r, 2 + n)) return -1;
        r->pos += 2 + n;
        return 0;
    }
    case AMF0_LONG_STRING: {
        if (need(r, 4)) return -1;
        size_t n = rd_be32(r->p + r->pos);
        if (need(r, 4 + n)) return -1;
        r->pos += 4 + n;
        return 0;
    }
    case AMF0_NULL: case AMF0_UNDEFINED: return 0;
    case AMF0_DATE: if (need(r, 10)) return -1; r->pos += 10; return 0;
    case AMF0_OBJECT: return skip_props(r, depth);
    case AMF0_ECMA_ARRAY: if (need(r, 4)) return -1; r->pos += 4; return skip_props(r, depth);
    case AMF0_STRICT_ARRAY: {
        if (need(r, 4)) return -1;
        uint32_t n = rd_be32(r->p + r->pos);
        r->pos += 4;
        for (uint32_t i = 0; i < n; i++) if (skip_value(r, depth + 1)) return -1;
        return 0;
    }
    default: r->err = 1; return -1;
    }
}

static int skip_props(amf_reader_t *r, int depth) {
    for (;;) {
        if (need(r, 2)) return -1;
        size_t kl = rd_be16(r->p + r->pos);
        if (need(r, 2 + kl)) return -1;
        r->pos += 2 + kl;
        if (kl == 0 && r->pos < r->len && r->p[r->pos] == AMF0_OBJECT_END) { r->pos++; return 0; }
        if (skip_value(r, depth + 1)) return -1;
    }
}

int amf_skip(amf_reader_t *r) { return skip_value(r, 0); }

int amf_read_object_string(amf_reader_t *r, const char *key, char *out, size_t cap) {
    if (cap) out[0] = '\0';
    int t = amf_peek_type(r);
    if (t != AMF0_OBJECT && t != AMF0_ECMA_ARRAY) return -1;
    r->pos += 1 + (t == AMF0_ECMA_ARRAY ? 4 : 0);
    size_t klen = strlen(key);
    for (;;) {
        if (need(r, 2)) return -1;
        size_t kl = rd_be16(r->p + r->pos);
        if (need(r, 2 + kl)) return -1;
        const uint8_t *k = r->p + r->pos + 2;
        r->pos += 2 + kl;
        if (kl == 0 && r->pos < r->len && r->p[r->pos] == AMF0_OBJECT_END) { r->pos++; return 0; }
        if (kl == klen && !memcmp(k, key, kl) && amf_peek_type(r) == AMF0_STRING) {
            if (amf_read_string(r, out, cap)) return -1;
        } else if (skip_value(r, 1)) {
            return -1;
        }
    }
}

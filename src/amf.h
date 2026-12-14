/* Minimal AMF0 encoder/decoder for RTMP commands and FLV metadata. */
#ifndef PTL_AMF_H
#define PTL_AMF_H

#include "bytebuf.h"

enum {
    AMF0_NUMBER = 0x00, AMF0_BOOLEAN = 0x01, AMF0_STRING = 0x02, AMF0_OBJECT = 0x03,
    AMF0_NULL = 0x05, AMF0_UNDEFINED = 0x06, AMF0_ECMA_ARRAY = 0x08, AMF0_OBJECT_END = 0x09,
    AMF0_STRICT_ARRAY = 0x0a, AMF0_DATE = 0x0b, AMF0_LONG_STRING = 0x0c,
};

/* ---- writing ---- */
void amf_number(bytebuf_t *b, double v);
void amf_bool(bytebuf_t *b, int v);
void amf_string(bytebuf_t *b, const char *s);
void amf_null(bytebuf_t *b);
void amf_object_begin(bytebuf_t *b);
void amf_ecma_begin(bytebuf_t *b, uint32_t count);
/* key inside an object / ECMA array (no type marker), followed by one value */
void amf_key(bytebuf_t *b, const char *key);
void amf_object_end(bytebuf_t *b); /* also ends an ECMA array */
void amf_prop_number(bytebuf_t *b, const char *key, double v);
void amf_prop_string(bytebuf_t *b, const char *key, const char *v);
void amf_prop_bool(bytebuf_t *b, const char *key, int v);

/* ---- reading (cursor over one message payload) ---- */
typedef struct amf_reader {
    const uint8_t *p;
    size_t len, pos;
    int err;
} amf_reader_t;

void amf_reader_init(amf_reader_t *r, const uint8_t *p, size_t len);
int amf_peek_type(const amf_reader_t *r); /* -1 at end */
/* Each reader returns 0 on success; on a type mismatch it returns -1 and does not move. */
int amf_read_string(amf_reader_t *r, char *out, size_t cap);
int amf_read_number(amf_reader_t *r, double *out);
/* Skips any one value (objects/arrays recursively). */
int amf_skip(amf_reader_t *r);
/* Looks inside the next value if it is an object/ECMA array: copies the string
 * property `key` into out (empty if absent) and consumes the whole value. */
int amf_read_object_string(amf_reader_t *r, const char *key, char *out, size_t cap);

#endif

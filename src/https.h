/* Minimal HTTP/1.1 client over the TLS transport (https://) or plain TCP (http://, tests).
 * One request per connection. Portable (PS5 + Linux). Log tag: [https]. Never logs headers
 * or bodies (they carry tokens). */
#ifndef PTL_HTTPS_H
#define PTL_HTTPS_H

#include <stddef.h>

typedef struct https_resp {
    int status;   /* HTTP status code, 0 if none */
    char *body;   /* NUL-terminated, malloc'd (may be NULL) */
    size_t len;
} https_resp_t;

/* method: "GET" "POST" "PATCH"...; url: http(s)://host[:port]/path?query;
 * extra_headers: zero or more "Name: value\r\n" lines (may be NULL);
 * body may be NULL. Returns 0 when a response was read (any status), <0 on transport errors
 * with a reason in err. Response bodies are capped at 1 MB. */
int https_request(const char *method, const char *url, const char *extra_headers,
                  const char *body, size_t body_len, int timeout_ms,
                  https_resp_t *out, char *err, size_t err_cap);

void https_resp_free(https_resp_t *r);

/* application/x-www-form-urlencoded escaping of s into out. Returns 0, -1 if it did not fit. */
int https_urlencode(const char *s, char *out, size_t cap);

#endif

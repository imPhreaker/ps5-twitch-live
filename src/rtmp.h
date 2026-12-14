/* Minimal RTMP publish client (Adobe RTMP 1.0 spec), portable C (PS5 + Linux).
 * Log tag: [rtmp]. The stream key must never be logged: log "key=<N chars>" instead.
 * Transport is pluggable so RTMPS (phase 3) only has to provide another rtmp_io_t. */
#ifndef PTL_RTMP_H
#define PTL_RTMP_H

#include <stddef.h>
#include <stdint.h>

typedef struct rtmp_io {
    void *ctx;
    /* Return bytes moved (>0), 0 when the peer closed, <0 on error/timeout. May be partial. */
    int (*send)(void *ctx, const void *buf, size_t len);
    int (*recv)(void *ctx, void *buf, size_t len);
    /* Returns 1 if recv would not block (data or EOF pending), 0 if not, <0 on error. */
    int (*readable)(void *ctx, int timeout_ms);
    void (*close)(void *ctx);
} rtmp_io_t;

typedef struct rtmp_url {
    char scheme[8];   /* "rtmp" or "rtmps" */
    char host[128];
    int port;         /* default 1935 for rtmp, 443 for rtmps */
    char app[128];    /* path after the host, without leading '/', e.g. "app" or "live" */
    char tc_url[300]; /* scheme://host[:port]/app as given */
} rtmp_url_t;

/* Parses scheme://host[:port]/app[/more]. A trailing '/' is ignored. Returns 0 or -1. */
int rtmp_parse_url(const char *url, rtmp_url_t *out);

/* Plain TCP transport (TCP_NODELAY, send/recv timeouts of io_timeout_ms). Returns 0 or <0. */
int rtmp_tcp_open(const char *host, int port, int connect_timeout_ms, int io_timeout_ms, rtmp_io_t *out);

/* Same connection setup, returning the raw blocking socket (for TLS). <0 on error (errno set). */
int rtmp_tcp_connect(const char *host, int port, int connect_timeout_ms, int io_timeout_ms);

typedef struct rtmp rtmp_t;

typedef struct rtmp_opts {
    int connect_timeout_ms; /* TCP connect, default 5000 */
    int io_timeout_ms;      /* socket send/recv timeout, default 5000 */
    int reply_timeout_ms;   /* waiting for _result / onStatus, default 8000 */
    uint32_t out_chunk_size;/* sent with Set Chunk Size, default 4096 */
} rtmp_opts_t;

/* Opener for rtmps:// transports (src/tls.c provides tls_open). Without one, rtmps fails. */
typedef int (*rtmp_tls_open_fn)(const char *host, int port, const rtmp_opts_t *opts, rtmp_io_t *out,
                                char *err, size_t err_cap);
void rtmp_set_tls_opener(rtmp_tls_open_fn fn);

/* Opens the transport (rtmp: TCP; rtmps: the registered TLS opener), does the
 * handshake (C0/C1/C2), Set Chunk Size, connect, releaseStream, FCPublish,
 * createStream and publish(key, "live"), and waits for NetStream.Publish.Start.
 * opts may be NULL. On failure returns NULL and a human-readable reason in err. */
rtmp_t *rtmp_publish(const char *url, const char *key, const rtmp_opts_t *opts,
                     char *err, size_t err_cap);

/* Same, over an already-open transport (used by tests and by RTMPS later). Takes
 * ownership of io (closes it on failure and in rtmp_close). */
rtmp_t *rtmp_publish_io(const rtmp_url_t *url, rtmp_io_t io, const char *key,
                        const rtmp_opts_t *opts, char *err, size_t err_cap);

/* Sends one message on the publish stream: type 8 audio (csid 4), 9 video (csid 6),
 * 18 data (csid 5). Splits into chunks of out_chunk_size, uses the extended timestamp
 * when ts >= 0xFFFFFF. Thread-safe (internal mutex). Returns 0 or <0 (connection dead). */
int rtmp_send(rtmp_t *r, uint8_t type, uint32_t ts_ms, const uint8_t *body, size_t len);

/* Reads and handles whatever the server sent, without blocking: Set Chunk Size,
 * Window Ack Size (and sends Acknowledgements when due), Set Peer Bandwidth,
 * User Control PingRequest -> PingResponse, Abort, onStatus (logs errors,
 * e.g. NetStream.Publish.BadName). Returns 0, or <0 when the connection is dead
 * or the server ended the publish. Thread-safe with rtmp_send. */
int rtmp_poll(rtmp_t *r);

uint64_t rtmp_bytes_sent(const rtmp_t *r);

/* Best-effort FCUnpublish + deleteStream, then closes the transport and frees. */
void rtmp_close(rtmp_t *r);

#endif

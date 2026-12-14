/* TLS transport for RTMPS and small crypto helpers (vault).
 * PS5: the system LibreSSL (libSceLibreSsl3.sprx) resolved by NID — the same module
 *      ps5-discord-ng (c) 2026 geodox, MIT, uses; the loader is derived from its
 *      src/libressl_dyn.c. NIDs of functions upstream did not use are computed from
 *      the symbol names (same scheme that reproduces upstream's NIDs); if Sony's build
 *      does not export one, it resolves to NULL and the feature degrades (logged).
 * Linux: the same code over the system OpenSSL, for tests.
 * Log tag: [tls]. */
#ifndef PTL_TLS_H
#define PTL_TLS_H

#include <stddef.h>
#include <stdint.h>

#include "rtmp.h"

/* Loads and resolves the TLS library once. Returns 0 or <0 (reason in err). */
int tls_init(char *err, size_t err_cap);

/* 1 when certificate + hostname verification functions are available. */
int tls_can_verify(void);

/* Opens TCP + TLS to host:port with SNI and verification against the embedded
 * Amazon/Starfield roots (src/tls_roots.h) plus extra_ca_pem (may be NULL, tests).
 * If verification functions are missing it connects unverified (logged, *verified=0);
 * if verification runs and fails, the connection is refused.
 * Matches rtmp_tls_open_fn so it can be handed to rtmp_set_tls_opener(). */
int tls_open(const char *host, int port, const rtmp_opts_t *opts, rtmp_io_t *out,
             char *err, size_t err_cap);

/* Verification result of the last successful tls_open (1 verified, 0 not). */
int tls_last_verified(void);

/* Extra trusted PEM roots (tests only). NULL to clear. */
void tls_set_extra_ca(const char *pem);

/* ---- crypto helpers (need tls_init) ---- */
int crypto_random(void *buf, size_t n);                            /* 0 ok */
int crypto_sha256(const void *data, size_t n, uint8_t out[32]);    /* 0 ok */
int crypto_gcm_encrypt(const uint8_t key[32], const uint8_t iv[12],
                       const uint8_t *in, size_t n, uint8_t *out, uint8_t tag[16]);
int crypto_gcm_decrypt(const uint8_t key[32], const uint8_t iv[12],
                       const uint8_t *in, size_t n, uint8_t *out, const uint8_t tag[16]);

#endif

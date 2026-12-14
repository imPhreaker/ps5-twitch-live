#include "tls.h"

#include "log.h"
#include "tls_roots.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SSL_VERIFY_PEER_       0x01
#define SSL_CTRL_SNI_          55   /* SSL_CTRL_SET_TLSEXT_HOSTNAME */
#define TLSEXT_NAMETYPE_HOST_  0
#define SSL_ERROR_WANT_READ_   2
#define SSL_ERROR_WANT_WRITE_  3
#define SSL_ERROR_ZERO_RETURN_ 6
#define EVP_CTRL_GCM_SET_IVLEN_ 0x9
#define EVP_CTRL_GCM_GET_TAG_   0x10
#define EVP_CTRL_GCM_SET_TAG_   0x11

static struct {
    int loaded;
    const void *(*TLS_client_method)(void);
    void *(*SSL_CTX_new)(const void *);
    void  (*SSL_CTX_free)(void *);
    void *(*SSL_new)(void *);
    void  (*SSL_free)(void *);
    int   (*SSL_set_fd)(void *, int);
    long  (*SSL_ctrl)(void *, int, long, void *);
    int   (*SSL_connect)(void *);
    int   (*SSL_read)(void *, void *, int);
    int   (*SSL_write)(void *, const void *, int);
    int   (*SSL_pending)(const void *);
    int   (*SSL_get_error)(const void *, int);
    int   (*SSL_shutdown)(void *);
    int   (*RAND_bytes)(unsigned char *, int);
    unsigned char *(*SHA256)(const unsigned char *, size_t, unsigned char *);
    void *(*EVP_CIPHER_CTX_new)(void);
    void  (*EVP_CIPHER_CTX_free)(void *);
    const void *(*EVP_aes_256_gcm)(void);
    int   (*EVP_EncryptInit_ex)(void *, const void *, void *, const unsigned char *, const unsigned char *);
    int   (*EVP_EncryptUpdate)(void *, unsigned char *, int *, const unsigned char *, int);
    int   (*EVP_EncryptFinal_ex)(void *, unsigned char *, int *);
    int   (*EVP_DecryptInit_ex)(void *, const void *, void *, const unsigned char *, const unsigned char *);
    int   (*EVP_DecryptUpdate)(void *, unsigned char *, int *, const unsigned char *, int);
    int   (*EVP_DecryptFinal_ex)(void *, unsigned char *, int *);
    int   (*EVP_CIPHER_CTX_ctrl)(void *, int, int, void *);
    /* verification (optional) */
    void *(*BIO_new_mem_buf)(const void *, int);
    int   (*BIO_free)(void *);
    void *(*PEM_read_bio_X509)(void *, void **, void *, void *);
    void  (*X509_free)(void *);
    void *(*SSL_CTX_get_cert_store)(const void *);
    int   (*X509_STORE_add_cert)(void *, void *);
    void  (*SSL_CTX_set_verify)(void *, int, void *);
    long  (*SSL_get_verify_result)(const void *);
    void *(*SSL_get0_param)(void *);
    int   (*X509_VERIFY_PARAM_set1_host)(void *, const char *, size_t);
    const char *(*X509_verify_cert_error_string)(long);
    /* diagnostics (optional) */
    unsigned long (*ERR_get_error)(void);
    void  (*ERR_error_string_n)(unsigned long, char *, size_t);
    void  (*ERR_clear_error)(void);
    const char *(*SSL_get_version)(const void *);
    const void *(*SSL_get_current_cipher)(const void *);
    const char *(*SSL_CIPHER_get_name)(const void *);
} S;

static pthread_mutex_t g_init_mtx = PTHREAD_MUTEX_INITIALIZER;
static int g_can_verify, g_last_verified;
static const char *g_extra_ca;

#ifdef __PROSPERO__
/* ------------------------------------------------------------------ PS5 */
#include <ps5/kernel.h>

extern int sceKernelLoadStartModule(const char *path, size_t args, const void *argp,
                                    uint32_t flags, const void *opts, int *res);

static int resolve(int h, void **slot, const char *name, const char *nid, int required,
                   char *err, size_t cap) {
    *slot = (void *)kernel_dynlib_resolve(getpid(), (uint32_t)h, nid);
    if (*slot) return 0;
    plog("[tls] %s %s (NID %s) not exported\n", required ? "MISSING" : "optional", name, nid);
    if (required) { snprintf(err, cap, "LibreSSL: %s ausente", name); return -1; }
    return 0;
}

static int load_backend(char *err, size_t cap) {
    int res = 0;
    /* Dependencies first (upstream order), then the library itself. */
    sceKernelLoadStartModule("/system/common/lib/libSceRandom.sprx", 0, NULL, 0, NULL, &res);
    sceKernelLoadStartModule("/system/common/lib/libSceNet.sprx", 0, NULL, 0, NULL, &res);
    sceKernelLoadStartModule("/system/common/lib/libSceRegMgr.sprx", 0, NULL, 0, NULL, &res);
    int h = sceKernelLoadStartModule("/system/common/lib/libSceLibreSsl3.sprx", 0, NULL, 0, NULL, &res);
    if (h < 0) {
        snprintf(err, cap, "libSceLibreSsl3.sprx nao carregou (%#x)", h);
        return -1;
    }
    int (*lssl_init)(size_t) = (int (*)(size_t))kernel_dynlib_resolve(getpid(), (uint32_t)h, "DWzAHSX9KW8");
    if (lssl_init) plog("[tls] sceLibreSslInit(4M) -> %#x\n", lssl_init(4 * 1024 * 1024));
    int (*lib_init)(void) = (int (*)(void))kernel_dynlib_resolve(getpid(), (uint32_t)h, "8Ad6pf9G7cY");
    if (lib_init) lib_init();

#define R(f, nid, req) if (resolve(h, (void **)&S.f, #f, nid, req, err, cap)) return -1
    R(TLS_client_method, "R3LE7Aiw2io", 1);
    R(SSL_CTX_new, "lhgt7StD7RM", 1);
    R(SSL_CTX_free, "rCPCMV9J+kw", 1);
    R(SSL_new, "D8Br9BnZoqo", 1);
    R(SSL_free, "gOmQbOkqJBE", 1);
    R(SSL_set_fd, "VLvKI1JQntk", 1);
    R(SSL_ctrl, "iGuym9i4NcU", 1);
    R(SSL_connect, "i9AvJK-l5Jk", 1);
    R(SSL_read, "lg5Z+eVXA-A", 1);
    R(SSL_write, "RG8VRsQoTls", 1);
    R(SSL_pending, "JlVFd422fsQ", 1);
    R(SSL_get_error, "0wGjbW+tVlc", 0);
    R(SSL_shutdown, "-UDxVMs9h9M", 0);
    R(RAND_bytes, "iM-jh22O6cI", 1);
    R(SHA256, "ZUoKWZ2dJVo", 1);
    R(EVP_CIPHER_CTX_new, "BZCFjYmSXCg", 1);
    R(EVP_CIPHER_CTX_free, "2q1DC47z1JM", 1);
    R(EVP_aes_256_gcm, "BCvXipfsDpg", 1);
    R(EVP_EncryptInit_ex, "SKlr+nCivO4", 1);
    R(EVP_EncryptUpdate, "OnoZKqFGNjA", 1);
    R(EVP_EncryptFinal_ex, "9x78-Zpc+XE", 1);
    R(EVP_DecryptInit_ex, "v6+-XI7oasY", 1);
    R(EVP_DecryptUpdate, "IXiXAHDFjeU", 1);
    R(EVP_DecryptFinal_ex, "urpDB9rHb4s", 1);
    R(EVP_CIPHER_CTX_ctrl, "loEDv3wwKmc", 1);
    R(BIO_new_mem_buf, "GMzjS9jvyDQ", 0);
    R(BIO_free, "lpJ3zhgftCg", 0);
    R(PEM_read_bio_X509, "r2ChuXgZiXQ", 0);
    R(X509_free, "YgfU8FqE-38", 0);
    R(SSL_CTX_get_cert_store, "MsfV1B5yOIQ", 0);
    R(X509_STORE_add_cert, "vfV2r97B45A", 0);
    R(SSL_CTX_set_verify, "WgKbCCA4IHY", 0);
    R(SSL_get_verify_result, "A9aDQi3tJMI", 0);
    R(SSL_get0_param, "OjlHVH8jjsw", 0);
    R(X509_VERIFY_PARAM_set1_host, "dE6EbLNjC3A", 0);
    R(X509_verify_cert_error_string, "dKG2qYSn0Sc", 0);
    R(ERR_get_error, "DJg+qWX1rwY", 0);
    R(ERR_error_string_n, "g2Dgo0zmHL8", 0);
    R(ERR_clear_error, "sieQ--PINWg", 0);
    R(SSL_get_version, "dL2V0os4TZ4", 0);
    R(SSL_get_current_cipher, "GYYIk8cGKzw", 0);
    R(SSL_CIPHER_get_name, "HBqaZUMi6wU", 0);
#undef R
    return 0;
}

#else
/* ------------------------------------------------------------------ Linux (tests) */
#define OPENSSL_SUPPRESS_DEPRECATED
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

static int load_backend(char *err, size_t cap) {
    (void)err; (void)cap;
#define A(f) S.f = (void *)f
    A(TLS_client_method); A(SSL_CTX_new); A(SSL_CTX_free); A(SSL_new); A(SSL_free);
    A(SSL_set_fd); A(SSL_ctrl); A(SSL_connect); A(SSL_read); A(SSL_write); A(SSL_pending);
    A(SSL_get_error); A(SSL_shutdown); A(RAND_bytes); A(SHA256);
    A(EVP_CIPHER_CTX_new); A(EVP_CIPHER_CTX_free); A(EVP_aes_256_gcm);
    A(EVP_EncryptInit_ex); A(EVP_EncryptUpdate); A(EVP_EncryptFinal_ex);
    A(EVP_DecryptInit_ex); A(EVP_DecryptUpdate); A(EVP_DecryptFinal_ex); A(EVP_CIPHER_CTX_ctrl);
    A(BIO_new_mem_buf); A(BIO_free); A(PEM_read_bio_X509); A(X509_free);
    A(SSL_CTX_get_cert_store); A(X509_STORE_add_cert); A(SSL_CTX_set_verify);
    A(SSL_get_verify_result); A(SSL_get0_param); A(X509_VERIFY_PARAM_set1_host);
    A(X509_verify_cert_error_string); A(ERR_get_error); A(ERR_error_string_n); A(ERR_clear_error);
    A(SSL_get_version); A(SSL_get_current_cipher); A(SSL_CIPHER_get_name);
#undef A
    return 0;
}
#endif

int tls_init(char *err, size_t err_cap) {
    char dummy[8];
    if (!err) { err = dummy; err_cap = sizeof(dummy); }
    pthread_mutex_lock(&g_init_mtx);
    int rc = 0;
    if (!S.loaded) {
        rc = load_backend(err, err_cap);
        if (rc == 0) {
            S.loaded = 1;
            g_can_verify = S.BIO_new_mem_buf && S.BIO_free && S.PEM_read_bio_X509 && S.X509_free &&
                           S.SSL_CTX_get_cert_store && S.X509_STORE_add_cert && S.SSL_CTX_set_verify &&
                           S.SSL_get_verify_result && S.SSL_get0_param && S.X509_VERIFY_PARAM_set1_host;
            plog("[tls] library ready; certificate verification %s\n",
                 g_can_verify ? "available" : "NOT available (connections will be unverified)");
        } else {
            plog("[tls] init failed: %s\n", err);
        }
    }
    pthread_mutex_unlock(&g_init_mtx);
    return rc;
}

int tls_can_verify(void) { return S.loaded && g_can_verify; }
int tls_last_verified(void) { return g_last_verified; }
void tls_set_extra_ca(const char *pem) { g_extra_ca = pem; }

static void ssl_errors(char *out, size_t cap) {
    out[0] = '\0';
    if (!S.ERR_get_error || !S.ERR_error_string_n) return;
    size_t used = 0;
    unsigned long e;
    while ((e = S.ERR_get_error()) != 0 && used + 2 < cap) {
        char one[160];
        S.ERR_error_string_n(e, one, sizeof(one));
        int n = snprintf(out + used, cap - used, "%s%s", used ? " | " : "", one);
        if (n < 0) break;
        used += (size_t)n;
    }
}

static int add_pem_roots(void *ctx, const char *pem) {
    void *bio = S.BIO_new_mem_buf(pem, -1);
    if (!bio) return 0;
    void *store = S.SSL_CTX_get_cert_store(ctx);
    int n = 0;
    void *x;
    while ((x = S.PEM_read_bio_X509(bio, NULL, NULL, NULL)) != NULL) {
        if (S.X509_STORE_add_cert(store, x) == 1) n++;
        S.X509_free(x);
    }
    if (S.ERR_clear_error) S.ERR_clear_error(); /* PEM end-of-data leaves an error queued */
    S.BIO_free(bio);
    return n;
}

/* ---- rtmp_io_t over TLS ---- */
typedef struct tls_conn {
    int fd;
    void *ctx, *ssl;
} tls_conn_t;

static int tio_send(void *c_, const void *buf, size_t len) {
    tls_conn_t *c = c_;
    int n = S.SSL_write(c->ssl, buf, len > 0x7fffffff ? 0x7fffffff : (int)len);
    if (n > 0) return n;
    int e = S.SSL_get_error ? S.SSL_get_error(c->ssl, n) : -1;
    if (e == SSL_ERROR_ZERO_RETURN_) return 0;
    if (e == SSL_ERROR_WANT_WRITE_ || e == SSL_ERROR_WANT_READ_) errno = ETIMEDOUT;
    return -1;
}

static int tio_recv(void *c_, void *buf, size_t len) {
    tls_conn_t *c = c_;
    int n = S.SSL_read(c->ssl, buf, len > 0x7fffffff ? 0x7fffffff : (int)len);
    if (n > 0) return n;
    int e = S.SSL_get_error ? S.SSL_get_error(c->ssl, n) : -1;
    if (e == SSL_ERROR_ZERO_RETURN_) return 0;
    if (e == SSL_ERROR_WANT_WRITE_ || e == SSL_ERROR_WANT_READ_) errno = ETIMEDOUT;
    return -1;
}

static int tio_readable(void *c_, int timeout_ms) {
    tls_conn_t *c = c_;
    if (S.SSL_pending(c->ssl) > 0) return 1;
    struct pollfd p = { c->fd, POLLIN, 0 };
    int n;
    do { n = poll(&p, 1, timeout_ms); } while (n < 0 && errno == EINTR);
    return n < 0 ? -1 : (n > 0);
}

static void tio_close(void *c_) {
    tls_conn_t *c = c_;
    if (!c) return;
    if (c->ssl) {
        if (S.SSL_shutdown) S.SSL_shutdown(c->ssl);
        S.SSL_free(c->ssl);
    }
    if (c->ctx) S.SSL_CTX_free(c->ctx);
    if (c->fd >= 0) close(c->fd);
    free(c);
}

int tls_open(const char *host, int port, const rtmp_opts_t *opts, rtmp_io_t *out,
             char *err, size_t err_cap) {
    if (tls_init(err, err_cap) != 0) return -1;
    int ct = opts && opts->connect_timeout_ms > 0 ? opts->connect_timeout_ms : 5000;
    int it = opts && opts->io_timeout_ms > 0 ? opts->io_timeout_ms : 5000;

    tls_conn_t *c = calloc(1, sizeof(*c));
    if (!c) { snprintf(err, err_cap, "sem memoria"); return -1; }
    c->fd = rtmp_tcp_connect(host, port, ct, it);
    if (c->fd < 0) {
        snprintf(err, err_cap, "nao conectou em %s:%d (errno %d %s)", host, port, errno, strerror(errno));
        free(c);
        return -1;
    }

    char e2[400];
    int verify = tls_can_verify();
    c->ctx = S.SSL_CTX_new(S.TLS_client_method());
    if (!c->ctx) { ssl_errors(e2, sizeof(e2)); snprintf(err, err_cap, "SSL_CTX_new falhou %s", e2); goto fail; }
    if (verify) {
        int n = add_pem_roots(c->ctx, TLS_ROOTS_PEM);
        if (g_extra_ca) n += add_pem_roots(c->ctx, g_extra_ca);
        S.SSL_CTX_set_verify(c->ctx, SSL_VERIFY_PEER_, NULL);
        plog("[tls] %d trusted roots loaded\n", n);
        if (n == 0) { snprintf(err, err_cap, "nenhum certificado raiz carregado"); goto fail; }
    } else {
        plog("[tls] WARNING: connecting to %s WITHOUT certificate verification\n", host);
    }
    c->ssl = S.SSL_new(c->ctx);
    if (!c->ssl || S.SSL_set_fd(c->ssl, c->fd) != 1) { snprintf(err, err_cap, "SSL_new/set_fd falhou"); goto fail; }
    S.SSL_ctrl(c->ssl, SSL_CTRL_SNI_, TLSEXT_NAMETYPE_HOST_, (void *)host);
    if (verify && S.X509_VERIFY_PARAM_set1_host(S.SSL_get0_param(c->ssl), host, 0) != 1) {
        snprintf(err, err_cap, "nao foi possivel definir o host para verificacao");
        goto fail;
    }

    uint64_t t0 = mono_us();
    int rc = S.SSL_connect(c->ssl);
    if (rc != 1) {
        int se = S.SSL_get_error ? S.SSL_get_error(c->ssl, rc) : -1;
        ssl_errors(e2, sizeof(e2));
        long vr = verify ? S.SSL_get_verify_result(c->ssl) : 0;
        if (verify && vr != 0) {
            snprintf(err, err_cap, "certificado do servidor rejeitado: %s (%ld)",
                     S.X509_verify_cert_error_string ? S.X509_verify_cert_error_string(vr) : "?", vr);
        } else {
            snprintf(err, err_cap, "handshake TLS falhou (ssl_error %d, errno %d) %s", se, errno, e2);
        }
        goto fail;
    }
    if (verify) {
        long vr = S.SSL_get_verify_result(c->ssl);
        if (vr != 0) {
            snprintf(err, err_cap, "certificado do servidor rejeitado (%ld)", vr);
            goto fail;
        }
    }
    const char *ver = S.SSL_get_version ? S.SSL_get_version(c->ssl) : "?";
    const char *cipher = (S.SSL_get_current_cipher && S.SSL_CIPHER_get_name)
                             ? S.SSL_CIPHER_get_name(S.SSL_get_current_cipher(c->ssl)) : "?";
    plog("[tls] connected to %s:%d %s %s in %llu ms, certificate %s\n", host, port, ver ? ver : "?",
         cipher ? cipher : "?", (unsigned long long)((mono_us() - t0) / 1000),
         verify ? "VERIFIED" : "NOT verified");
    g_last_verified = verify;

    out->ctx = c;
    out->send = tio_send;
    out->recv = tio_recv;
    out->readable = tio_readable;
    out->close = tio_close;
    return 0;

fail:
    plog("[tls] %s\n", err);
    tio_close(c);
    return -1;
}

/* ---- crypto ---- */
int crypto_random(void *buf, size_t n) {
    if (!S.loaded || n > 0x7fffffff) return -1;
    return S.RAND_bytes(buf, (int)n) == 1 ? 0 : -1;
}

int crypto_sha256(const void *data, size_t n, uint8_t out[32]) {
    if (!S.loaded) return -1;
    return S.SHA256(data, n, out) ? 0 : -1;
}

static int gcm(int enc, const uint8_t key[32], const uint8_t iv[12], const uint8_t *in, size_t n,
               uint8_t *out, uint8_t tag[16]) {
    if (!S.loaded || n > 0x7fffffff) return -1;
    void *ctx = S.EVP_CIPHER_CTX_new();
    if (!ctx) return -1;
    int l1 = 0, l2 = 0, ok;
    if (enc) {
        ok = S.EVP_EncryptInit_ex(ctx, S.EVP_aes_256_gcm(), NULL, NULL, NULL) == 1 &&
             S.EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN_, 12, NULL) == 1 &&
             S.EVP_EncryptInit_ex(ctx, NULL, NULL, key, iv) == 1 &&
             S.EVP_EncryptUpdate(ctx, out, &l1, in, (int)n) == 1 &&
             S.EVP_EncryptFinal_ex(ctx, out + l1, &l2) == 1 &&
             S.EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG_, 16, tag) == 1;
    } else {
        ok = S.EVP_DecryptInit_ex(ctx, S.EVP_aes_256_gcm(), NULL, NULL, NULL) == 1 &&
             S.EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN_, 12, NULL) == 1 &&
             S.EVP_DecryptInit_ex(ctx, NULL, NULL, key, iv) == 1 &&
             S.EVP_DecryptUpdate(ctx, out, &l1, in, (int)n) == 1 &&
             S.EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG_, 16, tag) == 1 &&
             S.EVP_DecryptFinal_ex(ctx, out + l1, &l2) == 1;
    }
    S.EVP_CIPHER_CTX_free(ctx);
    return (ok && (size_t)(l1 + l2) == n) ? 0 : -1;
}

int crypto_gcm_encrypt(const uint8_t key[32], const uint8_t iv[12], const uint8_t *in, size_t n,
                       uint8_t *out, uint8_t tag[16]) {
    return gcm(1, key, iv, in, n, out, tag);
}

int crypto_gcm_decrypt(const uint8_t key[32], const uint8_t iv[12], const uint8_t *in, size_t n,
                       uint8_t *out, const uint8_t tag[16]) {
    uint8_t t[16];
    memcpy(t, tag, 16);
    return gcm(0, key, iv, in, n, out, t);
}

/* Derived from src/vault.c of ps5-discord-ng (c) 2026 geodox, MIT. */
#include "vault.h"

#include "tls.h"

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __PROSPERO__
#include <sys/sysctl.h>
int sceKernelGetOpenPsId(uint8_t out[16]) __attribute__((weak));
#endif

#define SECRET_SIZE 256

static const uint8_t MAGIC[8] = { 'P', 'T', 'L', 'V', 'L', 'T', '0', '1' };

typedef struct {
    uint8_t magic[8];
    uint8_t salt[16];
    uint8_t iv[12];
    uint32_t ct_len;
    uint8_t tag[16];
} hdr_t;

static void console_id(uint8_t out[16]) {
    memset(out, 0, 16);
#ifdef __PROSPERO__
    if (sceKernelGetOpenPsId && sceKernelGetOpenPsId(out) == 0) {
        int nz = 0;
        for (int i = 0; i < 16; i++) nz |= out[i];
        if (nz) return;
    }
    char uuid[64] = {0};
    size_t sz = sizeof(uuid);
    if (sysctlbyname("kern.hostuuid", uuid, &sz, NULL, 0) == 0 && sz > 0) {
        uint8_t h[32];
        if (crypto_sha256(uuid, sz, h) == 0) memcpy(out, h, 16);
    }
#else
    FILE *f = fopen("/etc/machine-id", "rb");
    if (f) {
        char id[64] = {0};
        size_t n = fread(id, 1, sizeof(id) - 1, f);
        fclose(f);
        uint8_t h[32];
        if (n && crypto_sha256(id, n, h) == 0) memcpy(out, h, 16);
    }
#endif
}

static int derive(const uint8_t salt[16], uint8_t key[32]) {
    static const char domain[] = "ps5-twitch-live-vault-v1";
    uint8_t m[sizeof(domain) - 1 + 32];
    memcpy(m, domain, sizeof(domain) - 1);
    console_id(m + sizeof(domain) - 1);
    memcpy(m + sizeof(domain) - 1 + 16, salt, 16);
    int rc = crypto_sha256(m, sizeof(m), key);
    memset(m, 0, sizeof(m));
    return rc;
}

int vault_save_key(const char *path, const char *key) {
    size_t kl = strlen(key);
    if (kl >= SECRET_SIZE) return -2;
    uint8_t plain[SECRET_SIZE] = {0}, ct[SECRET_SIZE], k[32];
    memcpy(plain, key, kl);
    hdr_t h;
    memset(&h, 0, sizeof(h));
    memcpy(h.magic, MAGIC, 8);
    int rc = -1;
    if (crypto_random(h.salt, 16) == 0 && crypto_random(h.iv, 12) == 0 && derive(h.salt, k) == 0 &&
        crypto_gcm_encrypt(k, h.iv, plain, SECRET_SIZE, ct, h.tag) == 0) {
        h.ct_len = SECRET_SIZE;
        char tmp[300];
        snprintf(tmp, sizeof(tmp), "%s.tmp", path);
        int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0) {
            int ok = write(fd, &h, sizeof(h)) == (ssize_t)sizeof(h) &&
                     write(fd, ct, SECRET_SIZE) == (ssize_t)SECRET_SIZE;
            close(fd);
            if (ok && rename(tmp, path) == 0) { chmod(path, 0600); rc = 0; }
            else unlink(tmp);
        }
    }
    memset(plain, 0, sizeof(plain));
    memset(k, 0, sizeof(k));
    return rc;
}

int vault_load_key(const char *path, char *out, size_t cap) {
    if (cap) out[0] = '\0';
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    hdr_t h;
    uint8_t ct[SECRET_SIZE], plain[SECRET_SIZE], k[32];
    int ok = read(fd, &h, sizeof(h)) == (ssize_t)sizeof(h) && !memcmp(h.magic, MAGIC, 8) &&
             h.ct_len == SECRET_SIZE && read(fd, ct, SECRET_SIZE) == (ssize_t)SECRET_SIZE;
    close(fd);
    if (!ok) return -2;
    int rc = -3;
    if (derive(h.salt, k) == 0 && crypto_gcm_decrypt(k, h.iv, ct, SECRET_SIZE, plain, h.tag) == 0) {
        plain[SECRET_SIZE - 1] = 0;
        if (cap && strlen((char *)plain) < cap) {
            memcpy(out, plain, strlen((char *)plain) + 1);
            rc = 0;
        }
    }
    memset(plain, 0, sizeof(plain));
    memset(k, 0, sizeof(k));
    return rc;
}

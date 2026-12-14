/* TLS + vault checks over the Linux OpenSSL backend of src/tls.c.
 * usage: test_tls vault <dir>            -> save/load/tamper round trip
 *        test_tls connect <host> <port> <expect: ok|reject> */
#include "log.h"
#include "tls.h"
#include "vault.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    char err[256] = "";
    if (tls_init(err, sizeof(err)) != 0) { printf("FAIL tls_init: %s\n", err); return 1; }

    if (argc == 3 && !strcmp(argv[1], "vault")) {
        char path[300], out[256];
        snprintf(path, sizeof(path), "%s/vault.bin", argv[2]);
        const char *key = "live_123456789_AbCdEfGhIjKlMnOpQrStUvWxYz";
        if (vault_save_key(path, key) != 0) { puts("FAIL save"); return 1; }
        if (vault_load_key(path, out, sizeof(out)) != 0 || strcmp(out, key)) { puts("FAIL load"); return 1; }
        FILE *f = fopen(path, "rb");
        char raw[1024];
        size_t n = fread(raw, 1, sizeof(raw), f);
        fclose(f);
        if (memmem(raw, n, "live_123", 8)) { puts("FAIL key visible in file"); return 1; }
        f = fopen(path, "r+b");
        fseek(f, 60, SEEK_SET);
        fputc(raw[60] ^ 0x55, f);
        fclose(f);
        if (vault_load_key(path, out, sizeof(out)) == 0) { puts("FAIL tampered file accepted"); return 1; }
        if (vault_load_key("/nonexistent/vault.bin", out, sizeof(out)) != -1) { puts("FAIL missing file"); return 1; }
        puts("PASS vault (round trip, not plain text, tamper rejected)");
        return 0;
    }

    if (argc == 5 && !strcmp(argv[1], "connect")) {
        rtmp_io_t io;
        rtmp_opts_t o = { 8000, 8000, 8000, 4096 };
        int rc = tls_open(argv[2], atoi(argv[3]), &o, &io, err, sizeof(err));
        int want_ok = !strcmp(argv[4], "ok");
        if (rc == 0) io.close(io.ctx);
        if ((rc == 0) == want_ok && (!want_ok || tls_last_verified())) {
            printf("PASS %s:%s %s%s%s\n", argv[2], argv[3], rc == 0 ? "verified" : "rejected",
                   rc ? ": " : "", rc ? err : "");
            return 0;
        }
        printf("FAIL %s:%s rc=%d verified=%d err=%s\n", argv[2], argv[3], rc, tls_last_verified(), err);
        return 1;
    }
    fprintf(stderr, "usage\n");
    return 2;
}

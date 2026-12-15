/* usage: test_https <url> — prints status and the first bytes of the body. */
#include "https.h"
#include "log.h"
#include "tls.h"

#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    char err[256] = "";
    if (argc != 2 || tls_init(err, sizeof(err)) != 0) { printf("FAIL init %s\n", err); return 2; }
    https_resp_t r;
    if (https_request("GET", argv[1], NULL, NULL, 0, 8000, &r, err, sizeof(err)) != 0) {
        printf("FAIL %s\n", err);
        return 1;
    }
    printf("status %d, %zu bytes: %.120s\n", r.status, r.len, r.body ? r.body : "");
    int ok = r.status == 200 && r.len > 0;
    https_resp_free(&r);
    puts(ok ? "PASS https" : "FAIL https");
    return ok ? 0 : 1;
}

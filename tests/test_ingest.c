/* Fetches and measures the real Twitch ingest list (needs internet). */
#include "ingest.h"
#include "log.h"
#include "tls.h"

#include <stdio.h>

int main(void) {
    char err[200];
    if (tls_init(err, sizeof(err)) != 0) { printf("FAIL tls %s\n", err); return 2; }
    ptl_ingest_t g[64];
    int n = ingest_list(g, 64);
    for (int i = 0; i < n && i < 5; i++) printf("%4d ms  %s  %s\n", g[i].rtt_ms, g[i].name, g[i].url);
    int ok = n > 3 && g[0].rtt_ms >= 0;
    puts(ok ? "PASS ingest" : "FAIL ingest");
    return ok ? 0 : 1;
}

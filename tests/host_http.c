/* Host (Linux) harness: runs the panel HTTP server on the port given in argv[1]. */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>

#include "http.h"
#include "log.h"

static volatile int g_stop;
static void on_sig(int s) { (void)s; g_stop = 1; }

int main(int argc, char **argv) {
    int port = argc > 1 ? atoi(argv[1]) : 8099;
    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);
    char ip[64];
    http_lan_ip(ip, sizeof(ip));
    plog("[host_http] lan ip %s", ip);
    return http_serve(port, &g_stop) < 0 ? 1 : 0;
}

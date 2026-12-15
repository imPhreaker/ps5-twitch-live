/* Host (Linux) harness: runs the panel HTTP server on the port given in argv[1].
 * Exits when ctl_quit() was called (POST /api/quit), after the reply was sent. */
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "control.h"
#include "http.h"
#include "log.h"
#include "tls.h"

static volatile int g_stop;
static void on_sig(int s) { (void)s; g_stop = 1; }

static void *watch_quit(void *arg) {
    (void)arg;
    while (!g_stop) {
        if (ctl_quit_requested()) g_stop = 1;
        usleep(20000);
    }
    return NULL;
}

int main(int argc, char **argv) {
    int port = argc > 1 ? atoi(argv[1]) : 8099;
    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);
    char ip[64], err[200];
    if (tls_init(err, sizeof(err)) != 0) {
        fprintf(stderr, "tls_init: %s\n", err);
        return 2;
    }
    http_lan_ip(ip, sizeof(ip));
    plog("[host_http] lan ip %s", ip);
    pthread_t t;
    pthread_create(&t, NULL, watch_quit, NULL);
    int rc = http_serve(port, &g_stop) < 0 ? 1 : 0;
    g_stop = 1;
    pthread_join(t, NULL);
    return rc;
}

/* Minimal HTTP server for the web control panel (port 8099 by default). */
#ifndef PTL_HTTP_H
#define PTL_HTTP_H

#include <stddef.h>

/* Blocking accept loop on 0.0.0.0:port. Returns 0 when *stop becomes non-zero,
 * or <0 if the listening socket could not be set up. */
int http_serve(int port, volatile int *stop);

/* First non-loopback IPv4 address as text, or "<ps5-ip>". */
void http_lan_ip(char *out, size_t cap);

#endif

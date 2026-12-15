/* Minimal HTTP server for the web control panel (port 8100 by default; ps5-discord-ng uses 8099). */
#ifndef PTL_HTTP_H
#define PTL_HTTP_H

#include <stddef.h>

/* Blocking accept loop on 0.0.0.0:port. Returns 0 when *stop becomes non-zero,
 * or <0 if the listening socket could not be set up. */
int http_serve(int port, volatile int *stop);

/* Binds the first free port in [first_port, last_port]; returns the listening socket and
 * the port in *bound_port, or <0 when none is free. */
int http_listen(int first_port, int last_port, int *bound_port);

/* Serves on a socket from http_listen until *stop becomes non-zero, then closes it. */
int http_loop(int listen_fd, volatile int *stop);

/* First non-loopback IPv4 address as text, or "<ps5-ip>". */
void http_lan_ip(char *out, size_t cap);

#endif

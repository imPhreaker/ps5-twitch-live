/* Twitch account link + channel category (Device Code Grant, public client, no secret).
 * Tokens live in the console-bound vault as "access\trefresh\tuser_id\tlogin".
 * Never logs tokens, device codes or the user code itself. Log tag: [twitch].
 * Portable C11 (PS5 + Linux). All functions are thread-safe. */
#ifndef PTL_TWITCH_H
#define PTL_TWITCH_H

#include <stddef.h>

enum { TWITCH_OFF = 0, TWITCH_WAIT_CODE = 1, TWITCH_CONNECTED = 2, TWITCH_ERROR = 3 };

typedef struct twitch_info {
    int state;              /* 0 not connected, 1 waiting for the user to enter the code, 2 connected, 3 error */
    char login[64];
    char user_code[16];
    char verify_url[96];
    char msg[160];          /* Portuguese, e.g. "Conectado como foo", "Categoria: Grand Theft Auto VI", errors */
} twitch_info_t;

/* Loads saved tokens from the vault (state 2 if present; no network). Needs tls_init() earlier. */
int  twitch_init(const char *vault_path);
/* Tests: override the base URLs, e.g. "http://127.0.0.1:18200". NULL keeps the default. */
void twitch_set_endpoints(const char *id_base, const char *api_base);
/* Starts the device flow in a background thread. Returns 0, <0 with a reason in err. */
int  twitch_connect_start(const char *client_id, char *err, size_t cap);
/* Forgets the tokens (deletes the vault file) and cancels a running device flow. */
void twitch_disconnect(void);
void twitch_get(twitch_info_t *out);
/* Async (worker thread, latest request wins). No-op if not connected or same name as the last success. */
void twitch_set_category(const char *client_id, const char *game_name);
/* Cancels background work and waits for the threads to end. */
void twitch_shutdown(void);

#endif

/* usage: test_twitch <full|cat|reauth> <vault_path> <base_url>
 * full:   device flow -> connected, category (known + search fallback), persistence, disconnect.
 * cat:    device flow -> set_category must succeed (mock answers 401 first -> refresh -> retry).
 * reauth: like cat, but the refresh is refused -> must end "not connected" asking to reconnect. */
#include "log.h"
#include "tls.h"
#include "twitch.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define CID "testclientid"
static int fails;

#define CHECK(c, what) do { if (c) printf("PASS %s\n", what); else { printf("FAIL %s\n", what); fails++; } } while (0)

static int wait_msg(const char *needle, int want_state, int secs) {
    for (int i = 0; i < secs * 20; i++) {
        twitch_info_t t;
        twitch_get(&t);
        if (t.state == want_state && (!needle || strstr(t.msg, needle))) return 1;
        usleep(50000);
    }
    return 0;
}

static int connect_flow(void) {
    char err[128] = "";
    if (twitch_connect_start(CID, err, sizeof(err)) != 0) { printf("FAIL connect_start: %s\n", err); return 0; }
    int code = 0;
    for (int i = 0; i < 100 && !code; i++) {
        twitch_info_t t;
        twitch_get(&t);
        if (t.state == 1 && t.user_code[0]) {
            code = 1;
            CHECK(!strcmp(t.user_code, "ABCD1234"), "user_code exposed");
            CHECK(strstr(t.verify_url, "twitch.tv/activate"), "verify_url exposed");
        }
        usleep(50000);
    }
    CHECK(code, "state 1 with code");
    int ok = wait_msg("Conectado como testuser", 2, 20);
    CHECK(ok, "connected as testuser after authorization_pending x2");
    return ok;
}

int main(int argc, char **argv) {
    char err[256] = "";
    if (argc != 4 || tls_init(err, sizeof(err)) != 0) { printf("FAIL init %s\n", err); return 2; }
    const char *mode = argv[1], *vault = argv[2];
    unlink(vault);
    twitch_set_endpoints(argv[3], argv[3]);
    twitch_init(vault);
    twitch_info_t t;
    twitch_get(&t);
    CHECK(t.state == 0, "starts not connected");
    if (!connect_flow()) return 1;

    if (!strcmp(mode, "full")) {
        CHECK(access(vault, F_OK) == 0, "vault written");
        twitch_set_category(CID, "Grand Theft Auto VI");
        CHECK(wait_msg("Categoria: Grand Theft Auto VI", 2, 10), "category by games lookup");
        twitch_set_category(CID, "Grand Theft Auto VI");   /* same name: no-op */
        twitch_set_category(CID, "Jogo Inexistente");
        CHECK(wait_msg("Categoria: Jogo Inexistente", 2, 10), "category by search fallback");
        twitch_set_category(CID, "Sem Resultado Nenhum");
        CHECK(wait_msg("nao encontrada", 2, 10), "unknown everywhere reports not found");
        twitch_shutdown();
        twitch_init(vault);
        twitch_get(&t);
        CHECK(t.state == 2 && !strcmp(t.login, "testuser"), "tokens persist across twitch_init");
        twitch_disconnect();
        twitch_get(&t);
        CHECK(t.state == 0, "disconnect -> not connected");
        CHECK(access(vault, F_OK) != 0, "disconnect deleted the vault file");
        twitch_init(vault);
        twitch_get(&t);
        CHECK(t.state == 0, "after disconnect init stays not connected");
    } else if (!strcmp(mode, "cat")) {
        twitch_set_category(CID, "Grand Theft Auto VI");
        CHECK(wait_msg("Categoria: Grand Theft Auto VI", 2, 10), "401 -> refresh -> retry sets the category");
        twitch_shutdown();
        twitch_init(vault);
        twitch_get(&t);
        CHECK(t.state == 2, "refreshed tokens persisted");
    } else {
        twitch_set_category(CID, "Grand Theft Auto VI");
        CHECK(wait_msg("econect", 0, 10), "refresh failure -> not connected, asks to reconnect");
        CHECK(access(vault, F_OK) != 0, "dead session removed from the vault");
    }
    twitch_shutdown();
    puts(fails ? "TWITCH TEST FAILED" : "TWITCH TEST OK");
    return fails ? 1 : 0;
}

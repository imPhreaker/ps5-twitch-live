/* Twitch API: device code login, token refresh, category (game) update. See twitch.h. */
#include "twitch.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "https.h"
#include "log.h"
#include "vault.h"

#define ID_DEFAULT "https://id.twitch.tv"
#define API_DEFAULT "https://api.twitch.tv"
#define SCOPE "channel:manage:broadcast"
#define HTTP_TIMEOUT_MS 10000

static struct {
    pthread_mutex_t mu;
    char vault[256];
    char id_base[96], api_base[96];
    char access[96], refresh[128], user_id[32], login[64];
    char client_id[96];        /* of the device flow in progress / last category call */
    char last_game[128];       /* last name applied with success */
    char pending_cid[96], pending_game[128];
    int has_pending, worker_running, pollers, shutting;
    unsigned gen;              /* bumped to cancel the device flow */
    twitch_info_t info;
} g = { .mu = PTHREAD_MUTEX_INITIALIZER };

/* ---- small helpers ---- */
static void cpy(char *dst, size_t cap, const char *src) {
    size_t n = src ? strlen(src) : 0;
    if (!cap) return;
    if (n >= cap) n = cap - 1;
    if (n) memcpy(dst, src, n);
    dst[n] = '\0';
}

static void sleep_ms(int ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

/* g.mu held */
static void set_msg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void set_msg(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g.info.msg, sizeof(g.info.msg), fmt, ap);
    va_end(ap);
}

/* Tolerant extractor: first "key": value anywhere (string or bare number/literal). Returns 1 if found. */
static int json_str(const char *j, const char *key, char *out, size_t cap) {
    if (cap) out[0] = '\0';
    if (!j || !cap) return 0;
    size_t kl = strlen(key);
    const char *p = j;
    while ((p = strchr(p, '"')) != NULL) {
        if (!strncmp(p + 1, key, kl) && p[1 + kl] == '"') {
            const char *q = p + kl + 2;
            while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
            if (*q == ':') {
                q++;
                while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
                size_t n = 0;
                if (*q == '"') {
                    q++;
                    while (*q && *q != '"') {
                        char c = *q++;
                        if (c == '\\' && *q) {
                            c = *q++;
                            if (c == 'n') c = '\n';
                            else if (c == 't') c = '\t';
                            else if (c == 'u') { for (int i = 0; i < 4 && *q; i++) q++; c = '?'; }
                        }
                        if (n + 1 < cap) out[n++] = c;
                    }
                } else {
                    while (*q && *q != ',' && *q != '}' && *q != ']' && *q != ' ' && *q != '\r' && *q != '\n') {
                        if (n + 1 < cap) out[n++] = *q;
                        q++;
                    }
                }
                out[n] = '\0';
                return 1;
            }
        }
        p++;                                   /* skip this string literal as a whole */
        while (*p && *p != '"') { if (*p == '\\' && p[1]) p++; p++; }
        if (*p) p++;
    }
    return 0;
}

static void json_escape(const char *s, char *out, size_t cap) {
    size_t n = 0;
    for (; *s && n + 7 < cap; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { out[n++] = '\\'; out[n++] = (char)c; }
        else if (c < 0x20) n += (size_t)snprintf(out + n, cap - n, "\\u%04x", c);
        else out[n++] = (char)c;
    }
    out[n] = '\0';
}

static void bases(char *idb, size_t icap, char *apib, size_t acap) {
    pthread_mutex_lock(&g.mu);
    cpy(idb, icap, g.id_base[0] ? g.id_base : ID_DEFAULT);
    cpy(apib, acap, g.api_base[0] ? g.api_base : API_DEFAULT);
    pthread_mutex_unlock(&g.mu);
}

/* returns 0 when a response arrived (status in r->status), <0 on transport failure */
static int req(const char *method, const char *label, const char *url, const char *hdrs, const char *body,
               https_resp_t *r) {
    char err[128] = "";
    int rc = https_request(method, url, hdrs, body, body ? strlen(body) : 0, HTTP_TIMEOUT_MS, r, err, sizeof(err));
    if (rc != 0) plog("[twitch] %s %s: falha de rede (%s)", method, label, err);
    else plog("[twitch] %s %s -> HTTP %d", method, label, r->status);
    return rc;
}

#define FORM_HDR "Content-Type: application/x-www-form-urlencoded\r\n"

/* g.mu held: writes the 4-field string to the vault */
static void save_tokens_locked(void) {
    char buf[512];
    int n = snprintf(buf, sizeof(buf), "%s\t%s\t%s\t%s", g.access, g.refresh, g.user_id, g.login);
    if (!g.vault[0]) return;
    if (n < 0 || n >= 256) { plog("[twitch] tokens grandes demais para o cofre (%d)", n); return; }
    if (vault_save_key(g.vault, buf) != 0) plog("[twitch] nao consegui gravar os tokens no cofre");
    memset(buf, 0, sizeof(buf));
}

/* g.mu held */
static void clear_session_locked(int delete_file) {
    memset(g.access, 0, sizeof(g.access));
    memset(g.refresh, 0, sizeof(g.refresh));
    g.user_id[0] = g.login[0] = g.last_game[0] = '\0';
    g.has_pending = 0;
    g.info.state = TWITCH_OFF;
    g.info.login[0] = g.info.user_code[0] = g.info.verify_url[0] = '\0';
    if (delete_file && g.vault[0]) unlink(g.vault);
}

/* ---- token refresh / validate ---- */
static int refresh_tokens(const char *client_id) {
    char idb[96], apib[96], rt[128], enc[400], url[200], body[1024];
    bases(idb, sizeof(idb), apib, sizeof(apib));
    pthread_mutex_lock(&g.mu);
    cpy(rt, sizeof(rt), g.refresh);
    pthread_mutex_unlock(&g.mu);
    if (!rt[0] || https_urlencode(rt, enc, sizeof(enc)) != 0) return -1;
    char cid[300];
    if (https_urlencode(client_id, cid, sizeof(cid)) != 0) return -1;
    snprintf(url, sizeof(url), "%s/oauth2/token", idb);
    snprintf(body, sizeof(body), "client_id=%s&grant_type=refresh_token&refresh_token=%s", cid, enc);
    https_resp_t r;
    int rc = req("POST", "oauth2/token (refresh)", url, FORM_HDR, body, &r);
    memset(body, 0, sizeof(body));
    memset(rt, 0, sizeof(rt));
    memset(enc, 0, sizeof(enc));
    if (rc != 0) return -1;
    int ok = -1;
    char at[96], nrt[128];
    if (r.status == 200 && json_str(r.body, "access_token", at, sizeof(at)) && at[0]) {
        json_str(r.body, "refresh_token", nrt, sizeof(nrt));
        pthread_mutex_lock(&g.mu);
        cpy(g.access, sizeof(g.access), at);
        if (nrt[0]) cpy(g.refresh, sizeof(g.refresh), nrt);
        save_tokens_locked();
        pthread_mutex_unlock(&g.mu);
        ok = 0;
    }
    memset(at, 0, sizeof(at));
    memset(nrt, 0, sizeof(nrt));
    https_resp_free(&r);
    return ok;
}

/* Helix call with one refresh+retry on 401. Returns 0 (r filled), -1 transport, -2 session lost. */
static int helix(const char *method, const char *path, const char *client_id, const char *body, https_resp_t *r) {
    char idb[96], apib[96], url[640], hdrs[512], tok[96], cid[300];
    if (https_urlencode(client_id, cid, sizeof(cid)) != 0) return -1;
    for (int attempt = 0; attempt < 2; attempt++) {
        bases(idb, sizeof(idb), apib, sizeof(apib));
        pthread_mutex_lock(&g.mu);
        cpy(tok, sizeof(tok), g.access);
        int st = g.info.state;
        pthread_mutex_unlock(&g.mu);
        if (st != TWITCH_CONNECTED) return -2;
        snprintf(url, sizeof(url), "%s%s", apib, path);
        snprintf(hdrs, sizeof(hdrs), "Authorization: Bearer %s\r\nClient-Id: %s\r\n%s", tok, client_id,
                 body ? "Content-Type: application/json\r\n" : "");
        int rc = req(method, "helix", url, hdrs, body, r);
        memset(tok, 0, sizeof(tok));
        memset(hdrs, 0, sizeof(hdrs));
        if (rc != 0) return -1;
        if (r->status == 401 && attempt == 0) {
            https_resp_free(r);
            if (refresh_tokens(client_id) == 0) continue;
            pthread_mutex_lock(&g.mu);
            clear_session_locked(1);
            set_msg("Sessao Twitch expirada, reconecte a conta");
            pthread_mutex_unlock(&g.mu);
            plog("[twitch] refresh falhou; sessao descartada");
            return -2;
        }
        return 0;
    }
    return -1;
}

static int lookup_game_id(const char *client_id, const char *enc_name, char *id, size_t cap) {
    char path[512];
    https_resp_t r;
    id[0] = '\0';
    snprintf(path, sizeof(path), "/helix/games?name=%s", enc_name);
    int rc = helix("GET", path, client_id, NULL, &r);
    if (rc != 0) return rc;
    if (r.status == 200) json_str(r.body, "id", id, cap);
    https_resp_free(&r);
    if (id[0]) return 0;
    snprintf(path, sizeof(path), "/helix/search/categories?query=%s&first=1", enc_name);
    rc = helix("GET", path, client_id, NULL, &r);
    if (rc != 0) return rc;
    if (r.status == 200) json_str(r.body, "id", id, cap);
    https_resp_free(&r);
    return 0;
}

static void apply_category(const char *client_id, const char *name) {
    char enc[400], gid[48], gesc[96], body[160], path[128], uid[32], uenc[96];
    if (https_urlencode(name, enc, sizeof(enc)) != 0) return;
    int rc = lookup_game_id(client_id, enc, gid, sizeof(gid));
    if (rc == -2) return;                          /* session lost: message already set */
    pthread_mutex_lock(&g.mu);
    int connected = g.info.state == TWITCH_CONNECTED;
    cpy(uid, sizeof(uid), g.user_id);
    if (connected && rc != 0) set_msg("Falha de rede ao buscar a categoria");
    else if (connected && !gid[0]) set_msg("Categoria nao encontrada: %.100s", name);
    pthread_mutex_unlock(&g.mu);
    if (!connected || rc != 0 || !gid[0]) return;

    json_escape(gid, gesc, sizeof(gesc));
    snprintf(body, sizeof(body), "{\"game_id\":\"%s\"}", gesc);
    if (https_urlencode(uid, uenc, sizeof(uenc)) != 0) return;
    snprintf(path, sizeof(path), "/helix/channels?broadcaster_id=%s", uenc);
    https_resp_t r;
    rc = helix("PATCH", path, client_id, body, &r);
    if (rc == -2) return;
    pthread_mutex_lock(&g.mu);
    if (g.info.state == TWITCH_CONNECTED) {
        if (rc == 0 && r.status == 204) {
            cpy(g.last_game, sizeof(g.last_game), name);
            set_msg("Categoria: %.140s", name);
        } else if (rc == 0) {
            set_msg("Falha ao definir a categoria (HTTP %d)", r.status);
        } else {
            set_msg("Falha de rede ao definir a categoria");
        }
    }
    pthread_mutex_unlock(&g.mu);
    if (rc == 0) https_resp_free(&r);
}

static void *worker_main(void *arg) {
    (void)arg;
    for (;;) {
        char cid[96], name[128];
        pthread_mutex_lock(&g.mu);
        if (!g.has_pending || g.shutting) { g.worker_running = 0; pthread_mutex_unlock(&g.mu); return NULL; }
        cpy(cid, sizeof(cid), g.pending_cid);
        cpy(name, sizeof(name), g.pending_game);
        g.has_pending = 0;
        pthread_mutex_unlock(&g.mu);
        apply_category(cid, name);
    }
}

/* ---- device flow ---- */
static void poller_fail(unsigned mygen, const char *fmt, const char *detail) {
    pthread_mutex_lock(&g.mu);
    if (g.gen == mygen) {
        g.info.state = TWITCH_ERROR;
        set_msg(fmt, detail);
    }
    pthread_mutex_unlock(&g.mu);
}

static int validate_token(const char *tok, char *login, size_t lcap, char *uid, size_t ucap) {
    char idb[96], apib[96], url[160], hdrs[256];
    bases(idb, sizeof(idb), apib, sizeof(apib));
    snprintf(url, sizeof(url), "%s/oauth2/validate", idb);
    snprintf(hdrs, sizeof(hdrs), "Authorization: OAuth %s\r\n", tok);
    https_resp_t r;
    int rc = req("GET", "oauth2/validate", url, hdrs, NULL, &r);
    memset(hdrs, 0, sizeof(hdrs));
    if (rc != 0) return -1;
    int ok = -1;
    if (r.status == 200 && json_str(r.body, "login", login, lcap) && login[0] &&
        json_str(r.body, "user_id", uid, ucap) && uid[0])
        ok = 0;
    https_resp_free(&r);
    return ok;
}

static void *poller_main(void *arg) {
    unsigned mygen = (unsigned)(size_t)arg;
    char idb[96], apib[96], cid[96], cide[300], scope[64], url[160], body[1024];
    bases(idb, sizeof(idb), apib, sizeof(apib));
    pthread_mutex_lock(&g.mu);
    cpy(cid, sizeof(cid), g.client_id);
    pthread_mutex_unlock(&g.mu);
    if (https_urlencode(cid, cide, sizeof(cide)) != 0 || https_urlencode(SCOPE, scope, sizeof(scope)) != 0) {
        poller_fail(mygen, "Client ID invalido%s", "");
        goto done;
    }
    char dcode[160], ucode[16], vurl[96], tmp[32];
    https_resp_t r;
    snprintf(url, sizeof(url), "%s/oauth2/device", idb);
    snprintf(body, sizeof(body), "client_id=%s&scopes=%s", cide, scope);
    if (req("POST", "oauth2/device", url, FORM_HDR, body, &r) != 0) {
        poller_fail(mygen, "Nao consegui falar com a Twitch%s", "");
        goto done;
    }
    int ok = r.status == 200 && json_str(r.body, "device_code", dcode, sizeof(dcode)) && dcode[0] &&
             json_str(r.body, "user_code", ucode, sizeof(ucode)) && ucode[0];
    json_str(r.body, "verification_uri", vurl, sizeof(vurl));
    long expires = 1800, interval = 5;
    if (json_str(r.body, "expires_in", tmp, sizeof(tmp))) expires = atol(tmp);
    if (json_str(r.body, "interval", tmp, sizeof(tmp))) interval = atol(tmp);
    int status = r.status;
    https_resp_free(&r);
    if (!ok) {
        char d[24];
        snprintf(d, sizeof(d), "HTTP %d", status);
        poller_fail(mygen, "Twitch recusou o pedido de codigo (%s)", d);
        goto done;
    }
    if (interval < 1) interval = 1;
    if (interval > 30) interval = 30;
    if (expires < 30 || expires > 3600) expires = 1800;
    plog("[twitch] codigo recebido (%zu caracteres), expira em %lds", strlen(ucode), expires);
    pthread_mutex_lock(&g.mu);
    if (g.gen != mygen) { pthread_mutex_unlock(&g.mu); goto done; }
    cpy(g.info.user_code, sizeof(g.info.user_code), ucode);
    cpy(g.info.verify_url, sizeof(g.info.verify_url), vurl);
    set_msg("Abra %.80s e digite o codigo", vurl);
    pthread_mutex_unlock(&g.mu);

    time_t t0 = time(NULL);
    int net_fail = 0;
    snprintf(url, sizeof(url), "%s/oauth2/token", idb);
    snprintf(body, sizeof(body), "client_id=%s&scopes=%s&device_code=%s&grant_type=%s", cide, scope, dcode,
             "urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Adevice_code");
    for (;;) {
        for (long ms = 0; ms < interval * 1000; ms += 100) {
            sleep_ms(100);
            pthread_mutex_lock(&g.mu);
            int stop = g.gen != mygen || g.shutting;
            pthread_mutex_unlock(&g.mu);
            if (stop) goto done;
        }
        if (time(NULL) - t0 > expires) { poller_fail(mygen, "Codigo expirado, tente conectar de novo%s", ""); goto done; }
        if (req("POST", "oauth2/token (device)", url, FORM_HDR, body, &r) != 0) {
            if (++net_fail >= 6) { poller_fail(mygen, "Sem rede para falar com a Twitch%s", ""); goto done; }
            continue;
        }
        net_fail = 0;
        if (r.status == 200) {
            char at[96] = "", rt[128] = "", login[64] = "", uid[32] = "";
            json_str(r.body, "access_token", at, sizeof(at));
            json_str(r.body, "refresh_token", rt, sizeof(rt));
            https_resp_free(&r);
            if (!at[0] || validate_token(at, login, sizeof(login), uid, sizeof(uid)) != 0) {
                poller_fail(mygen, "Nao consegui validar o token da Twitch%s", "");
                goto done;
            }
            pthread_mutex_lock(&g.mu);
            if (g.gen == mygen) {
                cpy(g.access, sizeof(g.access), at);
                cpy(g.refresh, sizeof(g.refresh), rt);
                cpy(g.user_id, sizeof(g.user_id), uid);
                cpy(g.login, sizeof(g.login), login);
                g.last_game[0] = '\0';
                save_tokens_locked();
                g.info.state = TWITCH_CONNECTED;
                cpy(g.info.login, sizeof(g.info.login), login);
                g.info.user_code[0] = g.info.verify_url[0] = '\0';
                set_msg("Conectado como %.100s", login);
            }
            pthread_mutex_unlock(&g.mu);
            memset(at, 0, sizeof(at));
            memset(rt, 0, sizeof(rt));
            plog("[twitch] conectado");
            goto done;
        }
        char m[96] = "", e[96] = "";
        json_str(r.body, "message", m, sizeof(m));
        json_str(r.body, "error", e, sizeof(e));
        https_resp_free(&r);
        if (strstr(m, "authorization_pending") || strstr(e, "authorization_pending")) continue;
        if (strstr(m, "slow_down") || strstr(e, "slow_down")) { interval += 5; continue; }
        poller_fail(mygen, "Autorizacao falhou: %s", m[0] ? m : (e[0] ? e : "erro"));
        goto done;
    }
done:
    memset(body, 0, sizeof(body));
    pthread_mutex_lock(&g.mu);
    g.pollers--;
    pthread_mutex_unlock(&g.mu);
    return NULL;
}

static int spawn(void *(*fn)(void *), void *arg) {
    pthread_attr_t at;
    pthread_t th;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(&th, &at, fn, arg);
    pthread_attr_destroy(&at);
    return rc;
}

/* ---- public API ---- */
int twitch_init(const char *vault_path) {
    char buf[256];
    pthread_mutex_lock(&g.mu);
    g.shutting = 0;
    g.gen++;
    clear_session_locked(0);
    cpy(g.vault, sizeof(g.vault), vault_path);
    set_msg("Nao conectado");
    pthread_mutex_unlock(&g.mu);
    if (!vault_path || vault_load_key(vault_path, buf, sizeof(buf)) != 0) return 0;
    char *f[4] = { buf, NULL, NULL, NULL };
    int n = 1;
    for (char *p = buf; *p && n < 4; p++)
        if (*p == '\t') { *p = '\0'; f[n++] = p + 1; }
    pthread_mutex_lock(&g.mu);
    if (n == 4 && f[0][0] && f[2][0]) {
        cpy(g.access, sizeof(g.access), f[0]);
        cpy(g.refresh, sizeof(g.refresh), f[1]);
        cpy(g.user_id, sizeof(g.user_id), f[2]);
        cpy(g.login, sizeof(g.login), f[3]);
        g.info.state = TWITCH_CONNECTED;
        cpy(g.info.login, sizeof(g.info.login), f[3]);
        set_msg("Conectado como %.100s", f[3]);
        plog("[twitch] sessao restaurada do cofre");
    } else {
        plog("[twitch] cofre com formato desconhecido; ignorado");
    }
    pthread_mutex_unlock(&g.mu);
    memset(buf, 0, sizeof(buf));
    return 0;
}

void twitch_set_endpoints(const char *id_base, const char *api_base) {
    pthread_mutex_lock(&g.mu);
    cpy(g.id_base, sizeof(g.id_base), id_base);
    cpy(g.api_base, sizeof(g.api_base), api_base);
    pthread_mutex_unlock(&g.mu);
}

int twitch_connect_start(const char *client_id, char *err, size_t cap) {
    if (!client_id || !client_id[0]) {
        if (cap) snprintf(err, cap, "Client ID da Twitch nao configurado");
        return -1;
    }
    pthread_mutex_lock(&g.mu);
    g.gen++;
    unsigned mygen = g.gen;
    clear_session_locked(0);
    cpy(g.client_id, sizeof(g.client_id), client_id);
    g.info.state = TWITCH_WAIT_CODE;
    set_msg("Pedindo o codigo a Twitch...");
    g.pollers++;
    pthread_mutex_unlock(&g.mu);
    if (spawn(poller_main, (void *)(size_t)mygen) != 0) {
        pthread_mutex_lock(&g.mu);
        g.pollers--;
        g.info.state = TWITCH_ERROR;
        set_msg("Nao consegui iniciar a conexao");
        pthread_mutex_unlock(&g.mu);
        if (cap) snprintf(err, cap, "falha ao criar a thread");
        return -1;
    }
    return 0;
}

void twitch_disconnect(void) {
    pthread_mutex_lock(&g.mu);
    g.gen++;
    clear_session_locked(1);
    set_msg("Desconectado");
    pthread_mutex_unlock(&g.mu);
    plog("[twitch] desconectado; tokens apagados");
}

void twitch_get(twitch_info_t *out) {
    pthread_mutex_lock(&g.mu);
    *out = g.info;
    pthread_mutex_unlock(&g.mu);
}

void twitch_set_category(const char *client_id, const char *game_name) {
    if (!client_id || !client_id[0] || !game_name || !game_name[0]) return;
    pthread_mutex_lock(&g.mu);
    if (g.info.state != TWITCH_CONNECTED || g.shutting) { pthread_mutex_unlock(&g.mu); return; }
    if (!strcmp(game_name, g.last_game)) {         /* back to the applied name: drop anything pending */
        g.has_pending = 0;
        pthread_mutex_unlock(&g.mu);
        return;
    }
    cpy(g.pending_cid, sizeof(g.pending_cid), client_id);
    cpy(g.pending_game, sizeof(g.pending_game), game_name);
    g.has_pending = 1;
    if (!g.worker_running) {
        g.worker_running = 1;
        if (spawn(worker_main, NULL) != 0) { g.worker_running = 0; g.has_pending = 0; }
    }
    pthread_mutex_unlock(&g.mu);
}

void twitch_shutdown(void) {
    pthread_mutex_lock(&g.mu);
    g.shutting = 1;
    g.gen++;
    g.has_pending = 0;
    pthread_mutex_unlock(&g.mu);
    for (int i = 0; i < 1500; i++) {               /* up to ~30 s: one HTTP timeout plus slack */
        pthread_mutex_lock(&g.mu);
        int busy = g.worker_running || g.pollers > 0;
        pthread_mutex_unlock(&g.mu);
        if (!busy) return;
        sleep_ms(20);
    }
    plog("[twitch] shutdown: threads ainda ocupadas");
}

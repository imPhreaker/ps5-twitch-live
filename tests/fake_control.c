/* In-memory implementation of control.h for Linux tests of src/http.c.
 * If PTL_FAKE_KEYFILE is set, every ctl_save with a new key writes it to that file
 * (test hook: lets the test verify URL-decoding round trips). */
#include "control.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static ptl_settings_t g_set = {"rtmps://ingest.global-contribute.live-video.net/app", "720p30", 3000, 128, 0, 0, 0, 1, 0, 0, 1000,
                                0, 0, "/mnt/usb0/ps5-twitch-live", 3800, 2048, 0, "", 0, ""};
static volatile int g_quit;
static char g_key[512];
static int g_state = PTL_IDLE;
static char g_log[64];
static char g_key2[512];
static char g_pw[128];
static int g_tw, g_tw_seen; /* 0 off, 1 waiting for the code, 2 connected */
static int g_mic;

static void fill_hint(char *out, size_t cap) {
    size_t n = strlen(g_key);
    if (!n) { out[0] = 0; return; }
    snprintf(out, cap, "****%.4s", n > 4 ? g_key + n - 4 : g_key);
}

static void fill_hint2(char *out, size_t cap) {
    size_t n = strlen(g_key2);
    if (!n) { out[0] = 0; return; }
    snprintf(out, cap, "****%.4s", n > 4 ? g_key2 + n - 4 : g_key2);
}

void ctl_get_status(ptl_status_t *o) {
    memset(o, 0, sizeof(*o));
    pthread_mutex_lock(&g_mu);
    if (g_tw == 1 && g_tw_seen) g_tw = 2; /* the user "typed the code" between two polls */
    else if (g_tw == 1) g_tw_seen = 1;
    o->state = g_state;
    if (g_state == PTL_LIVE) {
        o->live_seconds = 3725;
        o->video_kbps = 2950;
        o->sent_kbps = 3010;
        o->fps = 30;
        o->audio_mode = 1;
        o->tls = 1;
        o->tls_verified = 1;
        o->queue_ms = 12;
        o->target_kbps = g_set.video_kbps;
        o->game_running = 1;
        snprintf(o->game_id, sizeof(o->game_id), "PPSA01234");
        snprintf(o->game_title, sizeof(o->game_title), "Astro \"Bot\" \xc3\xa7");
    }
    o->showing_home = (g_state == PTL_LIVE && !g_set.full_screen && g_set.home_when_idle) ? 1 : 0;
    o->recording = g_set.record ? 1 : 0;
    snprintf(o->record_file, sizeof(o->record_file), "%.150s/live \"1\" \xc3\xa7.flv", g_set.record_dir);
    o->record_bytes = 123456789ULL;
    o->record_free_mb = 54321;
    snprintf(o->record_error, sizeof(o->record_error), "Sem espa\xc3\xa7o \"x\"");
    o->adaptations = 2;
    o->capture_restarts = 1;
    o->pad_state = g_set.shortcut ? 1 : 0;
    if (g_set.shortcut) snprintf(o->pad_msg, sizeof(o->pad_msg), "teste \"pad\"");
    o->key_set = g_key[0] != 0;
    fill_hint(o->key_hint, sizeof(o->key_hint));
    o->dest2_state = (g_set.dest2 && g_state == PTL_LIVE) ? PTL_LIVE : PTL_IDLE;
    if (o->dest2_state == PTL_LIVE) { o->dest2_sent_kbps = 1500; o->dest2_reconnects = 2; }
    if (g_set.dest2) snprintf(o->dest2_error, sizeof(o->dest2_error), "Erro \"d2\" \xc3\xa7");
    o->key2_set = g_key2[0] != 0;
    fill_hint2(o->key2_hint, sizeof(o->key2_hint));
    o->twitch_state = g_tw;
    if (g_tw == 1) {
        snprintf(o->twitch_user_code, sizeof(o->twitch_user_code), "ABCD1234");
        snprintf(o->twitch_verify_url, sizeof(o->twitch_verify_url), "https://www.twitch.tv/activate");
        snprintf(o->twitch_msg, sizeof(o->twitch_msg), "Aguardando o c\xc3\xb3" "digo");
    } else if (g_tw == 2) {
        snprintf(o->twitch_login, sizeof(o->twitch_login), "fake");
        snprintf(o->twitch_msg, sizeof(o->twitch_msg), "Categoria: \"Astro\"");
    }
    o->password_set = g_pw[0] != 0;
    o->mic_state = g_mic;
    if (g_mic == 2) snprintf(o->mic_msg, sizeof(o->mic_msg), "Microfone \"ok\" \xc3\xa7");
    o->settings = g_set;
    snprintf(o->version, sizeof(o->version), "fake-test \"1\"");
    pthread_mutex_unlock(&g_mu);
}

int ctl_save(const ptl_settings_t *s, const char *new_key, char *err, size_t cap) {
    if (strncmp(s->url, "rtmp://", 7) && strncmp(s->url, "rtmps://", 8)) {
        snprintf(err, cap, "URL inv\xc3\xa1lida: use rtmp:// ou rtmps://");
        return -1;
    }
    if (s->video_kbps < 500 || s->video_kbps > 8000) {
        snprintf(err, cap, "Bitrate de v\xc3\xad" "deo fora do limite.");
        return -1;
    }
    pthread_mutex_lock(&g_mu);
    g_set = *s;
    if (new_key && *new_key) {
        snprintf(g_key, sizeof(g_key), "%s", new_key);
        const char *kf = getenv("PTL_FAKE_KEYFILE");
        if (kf) {
            FILE *f = fopen(kf, "wb");
            if (f) { fwrite(g_key, 1, strlen(g_key), f); fclose(f); }
        }
    }
    pthread_mutex_unlock(&g_mu);
    return 0;
}

int ctl_clear_key(void) {
    pthread_mutex_lock(&g_mu);
    memset(g_key, 0, sizeof(g_key));
    pthread_mutex_unlock(&g_mu);
    return 0;
}

int ctl_start(char *err, size_t cap) {
    int rc = 0;
    pthread_mutex_lock(&g_mu);
    if (!g_key[0]) { snprintf(err, cap, "Configure a chave da transmiss\xc3\xa3o."); rc = -1; }
    else if (g_state != PTL_IDLE && g_state != PTL_ERROR) { snprintf(err, cap, "J\xc3\xa1 est\xc3\xa1 transmitindo."); rc = -1; }
    else g_state = PTL_LIVE;
    pthread_mutex_unlock(&g_mu);
    return rc;
}

int ctl_stop(void) {
    pthread_mutex_lock(&g_mu);
    g_state = PTL_IDLE;
    pthread_mutex_unlock(&g_mu);
    return 0;
}

int ctl_set_key2(const char *key, char *err, size_t cap) {
    (void)err; (void)cap;
    pthread_mutex_lock(&g_mu);
    memset(g_key2, 0, sizeof(g_key2));
    if (key && *key) {
        snprintf(g_key2, sizeof(g_key2), "%s", key);
        const char *kf = getenv("PTL_FAKE_KEY2FILE");
        if (kf) {
            FILE *f = fopen(kf, "wb");
            if (f) { fwrite(g_key2, 1, strlen(g_key2), f); fclose(f); }
        }
    }
    pthread_mutex_unlock(&g_mu);
    return 0;
}

int ctl_list_ingests(ptl_ingest_t *out, int max) {
    static const struct { const char *n, *u; int rtt; } v[3] = {
        {"South America: Sao Paulo, Brazil", "rtmps://sao03.contribute.live-video.net/app", 23},
        {"US East: Miami, FL", "rtmps://mia04.contribute.live-video.net/app", 80},
        {"Asia: \"Tokyo\" \xc3\xa7", "rtmps://tyo03.contribute.live-video.net/app", -1},
    };
    int n = max < 3 ? max : 3;
    for (int i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        snprintf(out[i].name, sizeof(out[i].name), "%s", v[i].n);
        snprintf(out[i].url, sizeof(out[i].url), "%s", v[i].u);
        out[i].rtt_ms = v[i].rtt;
    }
    return n;
}

int ctl_twitch_connect(char *err, size_t cap) {
    int rc = 0;
    pthread_mutex_lock(&g_mu);
    if (!g_set.twitch_client_id[0]) { snprintf(err, cap, "Informe o Client ID."); rc = -1; }
    else { g_tw = 1; g_tw_seen = 0; }
    pthread_mutex_unlock(&g_mu);
    return rc;
}

int ctl_twitch_disconnect(void) {
    pthread_mutex_lock(&g_mu);
    g_tw = 0;
    pthread_mutex_unlock(&g_mu);
    return 0;
}

int ctl_password_set(const char *pw, char *err, size_t cap) {
    if (pw && *pw && strlen(pw) < 4) {
        snprintf(err, cap, "Senha curta demais.");
        return -1;
    }
    pthread_mutex_lock(&g_mu);
    snprintf(g_pw, sizeof(g_pw), "%s", pw ? pw : "");
    pthread_mutex_unlock(&g_mu);
    return 0;
}

int ctl_password_check(const char *pw) {
    pthread_mutex_lock(&g_mu);
    int ok = g_pw[0] && pw && strcmp(pw, g_pw) == 0;
    pthread_mutex_unlock(&g_mu);
    return ok;
}

int ctl_mic_probe(char *err, size_t cap) {
    int rc = 0;
    pthread_mutex_lock(&g_mu);
    if (g_state != PTL_IDLE && g_state != PTL_ERROR) { snprintf(err, cap, "Pare a live antes de testar."); rc = -1; }
    else g_mic = 2;
    pthread_mutex_unlock(&g_mu);
    return rc;
}

int ctl_list_storage(ptl_volume_t *out, int max) {
    static const struct { const char *p, *fs; uint64_t t, f; int w; } v[3] = {
        {"/mnt/usb0", "exfatfs", 953344, 800000, 1},
        {"/mnt/usb1", "msdosfs", 30000, 12000, 1},
        {"/mnt/disc", "cd9660", 8000, 0, 0},
    };
    int n = max < 3 ? max : 3;
    for (int i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        snprintf(out[i].path, sizeof(out[i].path), "%s", v[i].p);
        snprintf(out[i].fs, sizeof(out[i].fs), "%s", v[i].fs);
        out[i].total_mb = v[i].t;
        out[i].free_mb = v[i].f;
        out[i].writable = v[i].w;
    }
    return n;
}

const char *ctl_log_path(void) {
    if (!g_log[0]) {
        strcpy(g_log, "/tmp/ptl_fake_log_XXXXXX");
        int fd = mkstemp(g_log);
        if (fd < 0) return NULL;
        const char *t = "[    0.001] [main] fake log line 1\n[    0.002] [http] fake log line 2\n";
        if (write(fd, t, strlen(t)) < 0) { /* ignore */ }
        close(fd);
    }
    return g_log;
}

int ctl_quit(void) {
    g_quit = 1;
    return 0;
}

int ctl_quit_requested(void) {
    return g_quit;
}

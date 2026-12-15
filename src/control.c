/* Settings, stream key and the streaming thread, driven by the web panel. */
#include "control.h"

#include "game.h"
#include "log.h"
#include "pad.h"
#include "stream.h"
#include "tls.h"
#include "vault.h"
#include "version.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;
static ptl_settings_t g_set;
static char g_key[256];
static char g_dir[200], g_settings_path[260], g_vault_path[260], g_log_path[260];

static pthread_t g_thr;
static volatile int g_quit;
/* game detection (refreshed by ctl_tick) */
static int g_game_running;
static char g_game_id[16], g_game_title[128];
static int g_running;              /* stream thread exists (until joined) */
static volatile int g_stop_flag;
static char g_err[160];            /* error from the last run (start failure) */

#define TWITCH_DEFAULT_URL "rtmps://ingest.global-contribute.live-video.net/app"

static int preset_ok(const char *p) {
    return !strcmp(p, "720p30") || !strcmp(p, "720p60") || !strcmp(p, "1080p30") || !strcmp(p, "1080p60");
}

static void defaults(ptl_settings_t *s) {
    memset(s, 0, sizeof(*s));
    snprintf(s->url, sizeof(s->url), "%s", TWITCH_DEFAULT_URL);
    snprintf(s->preset, sizeof(s->preset), "720p60");
    s->video_kbps = 4500;
    s->audio_kbps = 128;
    s->adaptive = 1;
    s->shortcut_mask = PTL_BTN_R1 | PTL_BTN_R2 | PTL_BTN_UP;
    s->shortcut_ms = 1000;
}

/* key = value lines; unknown keys ignored. Values have no spaces. */
static void parse_ini(const char *path, ptl_settings_t *s, char *key_out, size_t key_cap) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char line[600];
    while (fgets(line, sizeof(line), f)) {
        char k[64], v[512];
        if (line[0] == '#' || line[0] == ';') continue;
        if (sscanf(line, " %63[^= ] = %511s", k, v) != 2) continue;
        unsigned long n = strtoul(v, NULL, 10);
        if (!strcmp(k, "url")) snprintf(s->url, sizeof(s->url), "%s", v);
        else if (!strcmp(k, "preset") && preset_ok(v)) snprintf(s->preset, sizeof(s->preset), "%s", v);
        else if (!strcmp(k, "video_kbps")) s->video_kbps = (uint32_t)n;
        else if (!strcmp(k, "audio_kbps")) s->audio_kbps = (uint32_t)n;
        else if (!strcmp(k, "full_screen")) s->full_screen = n ? 1 : 0;
        else if (!strcmp(k, "autostart")) s->autostart = n ? 1 : 0;
        else if (!strcmp(k, "autostart_game")) s->autostart_game = n ? 1 : 0;
        else if (!strcmp(k, "adaptive")) s->adaptive = n ? 1 : 0;
        else if (!strcmp(k, "shortcut")) s->shortcut = n ? 1 : 0;
        else if (!strcmp(k, "shortcut_mask")) s->shortcut_mask = (uint32_t)strtoul(v, NULL, 0);
        else if (!strcmp(k, "shortcut_ms")) s->shortcut_ms = (uint32_t)n;
        else if (!strcmp(k, "key") && key_out) snprintf(key_out, key_cap, "%s", v);
    }
    fclose(f);
}

static int write_settings(const ptl_settings_t *s) {
    char tmp[280];
    snprintf(tmp, sizeof(tmp), "%s.tmp", g_settings_path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    fprintf(f, "# ps5-twitch-live settings (the stream key is in vault.bin)\n"
               "url = %s\npreset = %s\nvideo_kbps = %u\naudio_kbps = %u\nfull_screen = %u\nautostart = %u\n"
               "autostart_game = %u\nadaptive = %u\nshortcut = %u\nshortcut_mask = %#x\nshortcut_ms = %u\n",
            s->url, s->preset, s->video_kbps, s->audio_kbps, s->full_screen, s->autostart,
            s->autostart_game, s->adaptive, s->shortcut, s->shortcut_mask, s->shortcut_ms);
    int ok = fclose(f) == 0;
    if (!ok || rename(tmp, g_settings_path) != 0) { unlink(tmp); return -1; }
    return 0;
}

static int validate(const ptl_settings_t *s, char *err, size_t cap) {
    rtmp_url_t u;
    if (rtmp_parse_url(s->url, &u) != 0) { snprintf(err, cap, "URL invalida (use rtmp:// ou rtmps://host/app)"); return -1; }
    if (!preset_ok(s->preset)) { snprintf(err, cap, "qualidade invalida"); return -1; }
    if (s->video_kbps < 500 || s->video_kbps > 8000) { snprintf(err, cap, "bitrate de video deve ficar entre 500 e 8000 kbps"); return -1; }
    if (s->audio_kbps < 64 || s->audio_kbps > 160) { snprintf(err, cap, "bitrate de audio deve ficar entre 64 e 160 kbps"); return -1; }
    if (s->shortcut) {
        uint32_t m = s->shortcut_mask & PTL_BTN_ALL;
        int bits = 0;
        for (uint32_t b = m; b; b &= b - 1) bits++;
        if (m != s->shortcut_mask || bits < 2) { snprintf(err, cap, "o atalho precisa de pelo menos 2 botoes"); return -1; }
        if (s->shortcut_ms < 300 || s->shortcut_ms > 3000) { snprintf(err, cap, "tempo do atalho entre 0,3 e 3 s"); return -1; }
    }
    return 0;
}

int ctl_init(const char *data_dir, const char *log_path, const char *legacy_ini) {
    snprintf(g_dir, sizeof(g_dir), "%s", data_dir);
    snprintf(g_settings_path, sizeof(g_settings_path), "%s/settings.ini", data_dir);
    snprintf(g_vault_path, sizeof(g_vault_path), "%s/vault.bin", data_dir);
    snprintf(g_log_path, sizeof(g_log_path), "%s", log_path);

    pthread_mutex_lock(&g_m);
    defaults(&g_set);
    parse_ini(g_settings_path, &g_set, NULL, 0);
    int rc = vault_load_key(g_vault_path, g_key, sizeof(g_key));
    if (rc == 0) plog("[main] stream key loaded from vault (%zu chars)\n", strlen(g_key));
    else if (rc == -1) plog("[main] no stream key saved yet\n");
    else plog("[main] vault unreadable (%d): key must be entered again\n", rc);

    /* One-time import of the phase 2 stream.ini (it holds the key in plain text). */
    if (legacy_ini && access(legacy_ini, F_OK) == 0) {
        char key[256] = "";
        ptl_settings_t s = g_set;
        parse_ini(legacy_ini, &s, key, sizeof(key));
        if (s.video_kbps == g_set.video_kbps && strcmp(s.preset, g_set.preset)) {
            /* preset changed without an explicit bitrate: use the preset default */
            s.video_kbps = !strcmp(s.preset, "720p30") ? 3000 : !strcmp(s.preset, "1080p60") ? 6000 : 4500;
        }
        char err[160];
        if (validate(&s, err, sizeof(err)) == 0) g_set = s;
        else plog("[main] stream.ini import: %s (settings ignored)\n", err);
        int saved = key[0] ? vault_save_key(g_vault_path, key) : 0;
        if (key[0] && saved == 0) snprintf(g_key, sizeof(g_key), "%s", key);
        memset(key, 0, sizeof(key));
        write_settings(&g_set);
        if (saved == 0) {
            unlink(legacy_ini);
            plog("[main] imported and deleted %s (key moved to the encrypted vault)\n", legacy_ini);
        } else {
            plog("[main] stream.ini import: could not save the key to the vault (%d); file kept\n", saved);
        }
    }
    pthread_mutex_unlock(&g_m);
    return 0;
}

const char *ctl_log_path(void) { return g_log_path; }

static uint32_t preset_dims(const char *p, uint32_t *w, uint32_t *h) {
    int hd = !strncmp(p, "1080", 4);
    *w = hd ? 1920 : 1280;
    *h = hd ? 1080 : 720;
    return strstr(p, "p60") ? 60 : 30;
}

static void *stream_thread(void *arg) {
    stream_cfg_t *cfg = arg;
    int rc = stream_run(cfg, &g_stop_flag);
    memset(cfg->key, 0, sizeof(cfg->key));
    free(cfg);
    pthread_mutex_lock(&g_m);
    if (rc != 0) {
        stream_stats_t st;
        stream_get_stats(&st);
        snprintf(g_err, sizeof(g_err), "%s", st.last_error[0] ? st.last_error : "falha ao iniciar a captura");
        notify("ps5-twitch-live: %s", g_err);
    }
    pthread_mutex_unlock(&g_m);
    plog("[main] stream thread finished (%d)\n", rc);
    return NULL;
}

int ctl_start(char *err, size_t cap) {
    pthread_mutex_lock(&g_m);
    stream_stats_t st;
    stream_get_stats(&st);
    if (g_running && st.phase != STREAM_IDLE) {
        pthread_mutex_unlock(&g_m);
        snprintf(err, cap, "a transmissao ja esta ativa");
        return -1;
    }
    if (g_running) { /* previous run ended: collect it */
        pthread_mutex_unlock(&g_m);
        pthread_join(g_thr, NULL);
        pthread_mutex_lock(&g_m);
        g_running = 0;
    }
    if (!g_key[0]) { pthread_mutex_unlock(&g_m); snprintf(err, cap, "configure a chave da transmissao"); return -1; }
    if (validate(&g_set, err, cap)) { pthread_mutex_unlock(&g_m); return -1; }

    stream_cfg_t *cfg = calloc(1, sizeof(*cfg));
    if (!cfg) { pthread_mutex_unlock(&g_m); snprintf(err, cap, "sem memoria"); return -1; }
    snprintf(cfg->url, sizeof(cfg->url), "%s", g_set.url);
    snprintf(cfg->key, sizeof(cfg->key), "%s", g_key);
    cfg->fps = preset_dims(g_set.preset, &cfg->width, &cfg->height);
    cfg->video_kbps = g_set.video_kbps;
    cfg->audio_kbps = g_set.audio_kbps;
    cfg->full_screen = g_set.full_screen;
    cfg->adaptive = g_set.adaptive;
    g_stop_flag = 0;
    g_err[0] = '\0';
    if (pthread_create(&g_thr, NULL, stream_thread, cfg) != 0) {
        memset(cfg->key, 0, sizeof(cfg->key));
        free(cfg);
        pthread_mutex_unlock(&g_m);
        snprintf(err, cap, "nao foi possivel criar a thread");
        return -1;
    }
    g_running = 1;
    plog("[main] start: %s %s %u kbps, url=%s key=<%zu chars>\n", g_set.preset,
         g_set.full_screen ? "full screen" : "game only", g_set.video_kbps, g_set.url, strlen(g_key));
    pthread_mutex_unlock(&g_m);
    return 0;
}

int ctl_stop(void) {
    pthread_mutex_lock(&g_m);
    int running = g_running;
    g_stop_flag = 1;
    pthread_mutex_unlock(&g_m);
    if (!running) return 0;
    plog("[main] stop requested\n");
    pthread_join(g_thr, NULL);
    pthread_mutex_lock(&g_m);
    g_running = 0;
    pthread_mutex_unlock(&g_m);
    notify("ps5-twitch-live: transmissao encerrada");
    return 0;
}

int ctl_save(const ptl_settings_t *s, const char *new_key, char *err, size_t cap) {
    if (validate(s, err, cap)) return -1;
    if (new_key && new_key[0]) {
        size_t kl = strlen(new_key);
        if (kl >= sizeof(g_key)) { snprintf(err, cap, "chave longa demais"); return -1; }
        for (size_t i = 0; i < kl; i++) {
            if ((unsigned char)new_key[i] <= ' ') { snprintf(err, cap, "a chave nao pode ter espacos"); return -1; }
        }
    }
    pthread_mutex_lock(&g_m);
    ptl_settings_t n = *s;
    n.full_screen = n.full_screen ? 1 : 0;
    n.autostart = n.autostart ? 1 : 0;
    if (new_key && new_key[0]) {
        if (vault_save_key(g_vault_path, new_key) != 0) {
            pthread_mutex_unlock(&g_m);
            snprintf(err, cap, "nao foi possivel gravar a chave");
            return -1;
        }
        snprintf(g_key, sizeof(g_key), "%s", new_key);
        plog("[main] new stream key saved (%zu chars)\n", strlen(g_key));
    }
    if (write_settings(&n) != 0) {
        pthread_mutex_unlock(&g_m);
        snprintf(err, cap, "nao foi possivel gravar settings.ini");
        return -1;
    }
    g_set = n;
    pad_configure((int)n.shortcut, n.shortcut_mask, n.shortcut_ms);
    plog("[main] settings saved: url=%s preset=%s video=%u audio=%u full_screen=%u autostart=%u "
         "autostart_game=%u adaptive=%u shortcut=%u mask=%#x hold=%u\n",
         n.url, n.preset, n.video_kbps, n.audio_kbps, n.full_screen, n.autostart,
         n.autostart_game, n.adaptive, n.shortcut, n.shortcut_mask, n.shortcut_ms);
    pthread_mutex_unlock(&g_m);
    return 0;
}

int ctl_clear_key(void) {
    pthread_mutex_lock(&g_m);
    memset(g_key, 0, sizeof(g_key));
    unlink(g_vault_path);
    pthread_mutex_unlock(&g_m);
    plog("[main] stream key deleted\n");
    return 0;
}

int ctl_autostart_enabled(void) {
    pthread_mutex_lock(&g_m);
    int a = g_set.autostart && g_key[0];
    pthread_mutex_unlock(&g_m);
    return a;
}

void ctl_get_status(ptl_status_t *o) {
    memset(o, 0, sizeof(*o));
    stream_stats_t st;
    stream_get_stats(&st);
    pthread_mutex_lock(&g_m);
    switch (st.phase) {
    case STREAM_STARTING:     o->state = PTL_STARTING; break;
    case STREAM_CONNECTING:   o->state = PTL_CONNECTING; break;
    case STREAM_LIVE:         o->state = PTL_LIVE; break;
    case STREAM_RECONNECTING: o->state = PTL_RECONNECTING; break;
    default:                  o->state = g_err[0] ? PTL_ERROR : PTL_IDLE; break;
    }
    snprintf(o->last_error, sizeof(o->last_error), "%s", st.phase != STREAM_IDLE ? st.last_error : g_err);
    if (st.started_us) o->live_seconds = (mono_us() - st.started_us) / 1000000ULL;
    o->video_kbps = st.video_kbps;
    o->sent_kbps = st.sent_kbps;
    o->fps = st.fps;
    o->audio_mode = st.audio_mode;
    o->reconnects = st.reconnects;
    o->overloads = st.overloads;
    o->dropped = st.dropped;
    o->queue_ms = st.queue_ms;
    o->tls = !strncmp(g_set.url, "rtmps://", 8);
    o->tls_verified = o->tls && st.phase == STREAM_LIVE && tls_last_verified();
    o->key_set = g_key[0] != 0;
    if (o->key_set) {
        size_t kl = strlen(g_key);
        snprintf(o->key_hint, sizeof(o->key_hint), "****%s", kl > 4 ? g_key + kl - 4 : "");
    }
    o->target_kbps = st.phase != STREAM_IDLE ? st.target_kbps : g_set.video_kbps;
    o->adaptations = st.adaptations;
    o->capture_restarts = st.capture_restarts;
    o->game_running = g_game_running;
    snprintf(o->game_id, sizeof(o->game_id), "%s", g_game_id);
    snprintf(o->game_title, sizeof(o->game_title), "%s", g_game_title);
    o->pad_state = pad_status(o->pad_msg, sizeof(o->pad_msg));
    o->settings = g_set;
    snprintf(o->version, sizeof(o->version), "%s", PTL_VERSION_FULL);
    pthread_mutex_unlock(&g_m);
}

int ctl_quit(void) {
    plog("[main] quit requested from the panel\n");
    g_quit = 1;
    return 0;
}

int ctl_quit_requested(void) { return g_quit; }

static int streaming_now(void) {
    stream_stats_t st;
    stream_get_stats(&st);
    return st.phase != STREAM_IDLE;
}

/* Controller shortcut: toggle the stream (runs on the pad thread). */
void ctl_toggle(void) {
    if (streaming_now()) {
        notify("ps5-twitch-live: encerrando a live...");
        ctl_stop();
    } else {
        char err[160];
        if (ctl_start(err, sizeof(err)) == 0) notify("ps5-twitch-live: iniciando a live...");
        else notify("ps5-twitch-live: %s", err);
    }
}

/* Called about every 2 s by main(): game detection and "start when a game opens". */
void ctl_tick(void) {
    char tid[16] = "", name[128] = "";
    uint32_t app = 0;
    int running = game_detect(tid, sizeof(tid), name, sizeof(name), &app);
    pthread_mutex_lock(&g_m);
    int was = g_game_running, changed = strcmp(tid, g_game_id) != 0;
    g_game_running = running;
    snprintf(g_game_id, sizeof(g_game_id), "%s", tid);
    snprintf(g_game_title, sizeof(g_game_title), "%s", name);
    int want = g_set.autostart_game && g_key[0];
    pthread_mutex_unlock(&g_m);
    if (changed) plog("[main] game: %s%s%s\n", running ? tid : "(none)", running ? " " : "", running ? name : "");
    if (running && (!was || changed) && want && !streaming_now()) {
        char err[160];
        plog("[main] a game started: autostart\n");
        if (ctl_start(err, sizeof(err)) == 0) notify("ps5-twitch-live: jogo aberto, iniciando a live");
        else plog("[main] autostart on game failed: %s\n", err);
    }
}

void ctl_apply_pad_settings(void) {
    pthread_mutex_lock(&g_m);
    ptl_settings_t s = g_set;
    pthread_mutex_unlock(&g_m);
    pad_configure((int)s.shortcut, s.shortcut_mask, s.shortcut_ms);
}

/* The previous run hung while opening the controller: turn the shortcut off for good. */
void ctl_disable_shortcut(const char *reason) {
    pthread_mutex_lock(&g_m);
    g_set.shortcut = 0;
    write_settings(&g_set);
    pthread_mutex_unlock(&g_m);
    pad_block(reason);
    plog("[main] controller shortcut disabled: %s\n", reason);
}

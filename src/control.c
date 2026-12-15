/* Settings, stream key and the streaming thread, driven by the web panel. */
#include "control.h"

#include "game.h"
#include "ingest.h"
#include "mic.h"
#include "twitch.h"
#include "log.h"
#include "recorder.h"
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
static char g_vault2_path[260], g_pass_path[260], g_twitch_path[260];
static char g_key2[256];
static char g_pass[160]; /* "salt_hex:sha256_hex" of the panel password, "" = none */
static char g_last_category[128];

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
    s->home_when_idle = 1;
    snprintf(s->record_dir, sizeof(s->record_dir), "/data/ps5-twitch-live/vods");
    s->record_split_mb = 3800;
    s->record_min_free_mb = 2048;
    s->twitch_auto = 1;
}

/* key = value lines; unknown keys ignored. Values have no spaces. */
static void parse_ini(const char *path, ptl_settings_t *s, char *key_out, size_t key_cap) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char line[600];
    while (fgets(line, sizeof(line), f)) {
        char k[64], v[512];
        if (line[0] == '#' || line[0] == ';') continue;
        if (!strncmp(line, "record_dir", 10)) { /* the only value that may contain spaces */
            char *eq = strchr(line, '=');
            if (eq) {
                eq++;
                while (*eq == ' ') eq++;
                size_t l = strcspn(eq, "\r\n");
                if (l < sizeof(s->record_dir)) { memcpy(s->record_dir, eq, l); s->record_dir[l] = '\0'; }
            }
            continue;
        }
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
        else if (!strcmp(k, "home_when_idle")) s->home_when_idle = n ? 1 : 0;
        else if (!strcmp(k, "record")) s->record = n ? 1 : 0;
        else if (!strcmp(k, "record_split_mb")) s->record_split_mb = (uint32_t)n;
        else if (!strcmp(k, "record_min_free_mb")) s->record_min_free_mb = (uint32_t)n;
        else if (!strcmp(k, "dest2")) s->dest2 = n ? 1 : 0;
        else if (!strcmp(k, "dest2_url")) snprintf(s->dest2_url, sizeof(s->dest2_url), "%s", v);
        else if (!strcmp(k, "twitch_auto")) s->twitch_auto = n ? 1 : 0;
        else if (!strcmp(k, "twitch_client_id")) snprintf(s->twitch_client_id, sizeof(s->twitch_client_id), "%s", v);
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
               "autostart_game = %u\nadaptive = %u\nshortcut = %u\nshortcut_mask = %#x\nshortcut_ms = %u\n"
               "home_when_idle = %u\nrecord = %u\nrecord_dir = %s\nrecord_split_mb = %u\nrecord_min_free_mb = %u\n"
               "dest2 = %u\ndest2_url = %s\ntwitch_auto = %u\ntwitch_client_id = %s\n",
            s->url, s->preset, s->video_kbps, s->audio_kbps, s->full_screen, s->autostart,
            s->autostart_game, s->adaptive, s->shortcut, s->shortcut_mask, s->shortcut_ms,
            s->home_when_idle, s->record, s->record_dir, s->record_split_mb, s->record_min_free_mb,
            s->dest2, s->dest2_url[0] ? s->dest2_url : "", s->twitch_auto, s->twitch_client_id);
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
    if (s->record) {
        if (s->record_dir[0] != '/' || strstr(s->record_dir, "..") || strpbrk(s->record_dir, "\r\n")) {
            snprintf(err, cap, "pasta de gravacao invalida (use um caminho absoluto, ex.: /mnt/usb0/lives)");
            return -1;
        }
        if (s->record_split_mb < 500 || s->record_split_mb > 3900) { snprintf(err, cap, "divisao dos arquivos entre 500 e 3900 MB"); return -1; }
        if (s->record_min_free_mb < 500 || s->record_min_free_mb > 100000) { snprintf(err, cap, "espaco livre minimo entre 500 e 100000 MB"); return -1; }
    }
    if (s->dest2) {
        rtmp_url_t u2;
        if (rtmp_parse_url(s->dest2_url, &u2) != 0) { snprintf(err, cap, "URL do segundo destino invalida"); return -1; }
    }
    for (const char *c = s->twitch_client_id; *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || (*c >= 'A' && *c <= 'Z'))) {
            snprintf(err, cap, "Client ID da Twitch invalido (so letras e numeros)");
            return -1;
        }
    if (0) { /* shortcut removed */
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
    snprintf(g_vault2_path, sizeof(g_vault2_path), "%s/vault2.bin", data_dir);
    snprintf(g_pass_path, sizeof(g_pass_path), "%s/panel_pass.bin", data_dir);
    snprintf(g_twitch_path, sizeof(g_twitch_path), "%s/twitch.bin", data_dir);

    pthread_mutex_lock(&g_m);
    defaults(&g_set);
    parse_ini(g_settings_path, &g_set, NULL, 0);
    g_set.shortcut = 0; /* removed in 1.0.0-rc2: loading libScePad froze the whole payload */
    if (vault_load_key(g_vault2_path, g_key2, sizeof(g_key2)) == 0)
        plog("[main] second destination key loaded (%zu chars)\n", strlen(g_key2));
    if (vault_load_key(g_pass_path, g_pass, sizeof(g_pass)) == 0) plog("[main] panel password is set\n");
    char mg[300], mw[300];
    snprintf(mg, sizeof(mg), "%s/mic_probe_running", data_dir);
    snprintf(mw, sizeof(mw), "%s/mic_probe.wav", data_dir);
    mic_init(mg, mw);
    twitch_init(g_twitch_path);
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
    memset(cfg->dest2_key, 0, sizeof(cfg->dest2_key));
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
    cfg->dest2 = g_set.dest2 && g_key2[0];
    snprintf(cfg->dest2_url, sizeof(cfg->dest2_url), "%s", g_set.dest2_url);
    snprintf(cfg->dest2_key, sizeof(cfg->dest2_key), "%s", g_key2);
    cfg->record = g_set.record;
    snprintf(cfg->record_dir, sizeof(cfg->record_dir), "%s", g_set.record_dir);
    cfg->record_split_mb = g_set.record_split_mb;
    cfg->record_min_free_mb = g_set.record_min_free_mb;
    stream_set_show_home(!g_set.full_screen && g_set.home_when_idle && !g_game_running);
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
    n.shortcut = 0; /* removed in 1.0.0-rc2 */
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
    o->pad_state = 0; /* controller shortcut removed: libScePad froze the payload */
    o->showing_home = st.phase != STREAM_IDLE && st.showing_home;
    int live2 = st.phase != STREAM_IDLE && g_set.dest2 && g_key2[0];
    o->dest2_state = !live2 ? PTL_IDLE : st.dest2_phase == STREAM_LIVE ? PTL_LIVE
                   : st.dest2_phase == STREAM_RECONNECTING ? PTL_RECONNECTING : PTL_CONNECTING;
    o->dest2_sent_kbps = live2 ? st.dest2_sent_kbps : 0;
    o->dest2_reconnects = st.dest2_reconnects;
    snprintf(o->dest2_error, sizeof(o->dest2_error), "%s", live2 ? st.dest2_error : "");
    o->key2_set = g_key2[0] != 0;
    if (o->key2_set) {
        size_t kl = strlen(g_key2);
        snprintf(o->key2_hint, sizeof(o->key2_hint), "****%s", kl > 4 ? g_key2 + kl - 4 : "");
    }
    twitch_info_t ti;
    twitch_get(&ti);
    o->twitch_state = ti.state;
    snprintf(o->twitch_login, sizeof(o->twitch_login), "%s", ti.login);
    snprintf(o->twitch_user_code, sizeof(o->twitch_user_code), "%s", ti.user_code);
    snprintf(o->twitch_verify_url, sizeof(o->twitch_verify_url), "%s", ti.verify_url);
    snprintf(o->twitch_msg, sizeof(o->twitch_msg), "%s", ti.msg);
    o->password_set = g_pass[0] != 0;
    o->mic_state = mic_status(o->mic_msg, sizeof(o->mic_msg));
    rec_stats_t rs;
    recorder_get_stats(&rs);
    o->recording = rs.active;
    snprintf(o->record_file, sizeof(o->record_file), "%s", rs.file);
    o->record_bytes = rs.bytes;
    o->record_free_mb = rs.free_mb;
    snprintf(o->record_error, sizeof(o->record_error), "%s", rs.error);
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
    int show_home = !g_set.full_screen && g_set.home_when_idle && !running;
    pthread_mutex_unlock(&g_m);
    stream_set_show_home(show_home);
    if (changed) plog("[main] game: %s%s%s\n", running ? tid : "(none)", running ? " " : "", running ? name : "");
    pthread_mutex_lock(&g_m);
    int tw = g_set.twitch_auto && g_set.twitch_client_id[0];
    char cid[64];
    snprintf(cid, sizeof(cid), "%s", g_set.twitch_client_id);
    int new_cat = running && name[0] && strcmp(name, g_last_category) != 0;
    if (tw && new_cat) snprintf(g_last_category, sizeof(g_last_category), "%s", name);
    pthread_mutex_unlock(&g_m);
    if (tw && new_cat && streaming_now()) {
        plog("[main] twitch: setting the category to the running game\n");
        twitch_set_category(cid, name);
    } else if (tw && new_cat) {
        pthread_mutex_lock(&g_m);
        g_last_category[0] = '\0'; /* not live: set it when the stream starts */
        pthread_mutex_unlock(&g_m);
    }
    if (running && (!was || changed) && want && !streaming_now()) {
        char err[160];
        plog("[main] a game started: autostart\n");
        if (ctl_start(err, sizeof(err)) == 0) notify("ps5-twitch-live: jogo aberto, iniciando a live");
        else plog("[main] autostart on game failed: %s\n", err);
    }
}

/* Called by main() when the payload notices it was frozen for a long time (rest mode). */
void ctl_on_resume(uint64_t frozen_ms) {
    plog("[main] the console was suspended for ~%llu s (rest mode)\n", (unsigned long long)(frozen_ms / 1000));
    if (streaming_now()) {
        plog("[main] ending the stream after rest mode\n");
        ctl_stop();
        pthread_mutex_lock(&g_m);
        snprintf(g_err, sizeof(g_err), "live encerrada: o console entrou em repouso");
        pthread_mutex_unlock(&g_m);
        notify("ps5-twitch-live: live encerrada (o console entrou em repouso)");
    }
}

#ifdef __PROSPERO__
#include <sys/param.h>
#include <sys/mount.h>
#endif

/* Recording destinations on the PS5: the internal SSD and the external storage mount points
 * (M.2 extended storage /mnt/ext1, USB extended storage /mnt/ext0, USB drives /mnt/usb0..7).
 * The payload also sees dozens of system sandbox mounts; those are never offered. */
static const char *const STORAGE_PATHS[] = {
    "/data", "/mnt/ext1", "/mnt/ext0", "/mnt/usb0", "/mnt/usb1", "/mnt/usb2", "/mnt/usb3",
    "/mnt/usb4", "/mnt/usb5", "/mnt/usb6", "/mnt/usb7",
};

int ctl_list_storage(ptl_volume_t *out, int max) {
    int n = 0;
#ifdef __PROSPERO__
    for (size_t i = 0; i < sizeof(STORAGE_PATHS) / sizeof(STORAGE_PATHS[0]) && n < max; i++) {
        struct statfs fs;
        if (statfs(STORAGE_PATHS[i], &fs) != 0) continue;
        /* a bare folder on the parent filesystem is not a mounted drive (except /data) */
        if (strcmp(STORAGE_PATHS[i], "/data") && strcmp(fs.f_mntonname, STORAGE_PATHS[i])) continue;
        uint64_t total = (uint64_t)fs.f_blocks * fs.f_bsize / (1024u * 1024u);
        if (!total) continue;
        ptl_volume_t *v = &out[n++];
        snprintf(v->path, sizeof(v->path), "%s", STORAGE_PATHS[i]);
        snprintf(v->fs, sizeof(v->fs), "%s", fs.f_fstypename);
        v->total_mb = total;
        v->free_mb = (uint64_t)fs.f_bavail * fs.f_bsize / (1024u * 1024u);
        v->writable = !(fs.f_flags & MNT_RDONLY);
    }
    plog("[main] storage: %d recording destination(s) found\n", n);
#else
    (void)out; (void)max;
#endif
    return n;
}

/* ---- 1.2 ---- */
int ctl_set_key2(const char *key, char *err, size_t cap) {
    pthread_mutex_lock(&g_m);
    int rc = 0;
    if (!key || !key[0]) {
        memset(g_key2, 0, sizeof(g_key2));
        unlink(g_vault2_path);
        plog("[main] second destination key deleted\n");
    } else if (strlen(key) >= sizeof(g_key2) || strpbrk(key, " \t\r\n")) {
        snprintf(err, cap, "chave invalida");
        rc = -1;
    } else if (vault_save_key(g_vault2_path, key) != 0) {
        snprintf(err, cap, "nao foi possivel gravar a chave");
        rc = -1;
    } else {
        snprintf(g_key2, sizeof(g_key2), "%s", key);
        plog("[main] second destination key saved (%zu chars)\n", strlen(g_key2));
    }
    pthread_mutex_unlock(&g_m);
    return rc;
}

int ctl_list_ingests(ptl_ingest_t *out, int max) {
    int n = ingest_list(out, max);
    return n < 0 ? 0 : n;
}

int ctl_twitch_connect(char *err, size_t cap) {
    pthread_mutex_lock(&g_m);
    char cid[64];
    snprintf(cid, sizeof(cid), "%s", g_set.twitch_client_id);
    pthread_mutex_unlock(&g_m);
    if (!cid[0]) { snprintf(err, cap, "informe o Client ID do seu app da Twitch e salve"); return -1; }
    return twitch_connect_start(cid, err, cap);
}

int ctl_twitch_disconnect(void) {
    twitch_disconnect();
    return 0;
}

static void hexs(const uint8_t *b, size_t n, char *out) {
    static const char d[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) { out[2 * i] = d[b[i] >> 4]; out[2 * i + 1] = d[b[i] & 15]; }
    out[2 * n] = '\0';
}

static int pass_hash(const char *salt_hex, const char *pw, char out_hex[65]) {
    char buf[256];
    int n = snprintf(buf, sizeof(buf), "ps5-twitch-live:%s:%s", salt_hex, pw);
    if (n < 0 || (size_t)n >= sizeof(buf)) return -1;
    uint8_t h[32];
    int rc = crypto_sha256(buf, (size_t)n, h);
    memset(buf, 0, sizeof(buf));
    if (rc) return -1;
    hexs(h, 32, out_hex);
    return 0;
}

int ctl_password_set(const char *pw, char *err, size_t cap) {
    pthread_mutex_lock(&g_m);
    int rc = 0;
    if (!pw || !pw[0]) {
        memset(g_pass, 0, sizeof(g_pass));
        unlink(g_pass_path);
        plog("[main] panel password removed\n");
    } else if (strlen(pw) < 4 || strlen(pw) > 128) {
        snprintf(err, cap, "a senha precisa ter de 4 a 128 caracteres");
        rc = -1;
    } else {
        uint8_t salt[16];
        char salt_hex[33], h[65], rec[160];
        if (crypto_random(salt, sizeof(salt)) != 0) { rc = -1; snprintf(err, cap, "sem gerador aleatorio"); }
        else {
            hexs(salt, sizeof(salt), salt_hex);
            if (pass_hash(salt_hex, pw, h) != 0) { rc = -1; snprintf(err, cap, "falha ao calcular a senha"); }
            else {
                snprintf(rec, sizeof(rec), "%s:%s", salt_hex, h);
                if (vault_save_key(g_pass_path, rec) != 0) { rc = -1; snprintf(err, cap, "nao foi possivel gravar a senha"); }
                else { snprintf(g_pass, sizeof(g_pass), "%s", rec); plog("[main] panel password set\n"); }
            }
        }
    }
    pthread_mutex_unlock(&g_m);
    return rc;
}

int ctl_password_check(const char *pw) {
    pthread_mutex_lock(&g_m);
    char rec[160];
    snprintf(rec, sizeof(rec), "%s", g_pass);
    pthread_mutex_unlock(&g_m);
    if (!rec[0]) return 1;
    char *colon = strchr(rec, ':');
    if (!colon || !pw) return 0;
    *colon = '\0';
    char h[65];
    if (pass_hash(rec, pw, h) != 0) return 0;
    const char *want = colon + 1;
    unsigned diff = (unsigned)(strlen(want) ^ 64u);
    for (size_t i = 0; i < 64 && want[i]; i++) diff |= (unsigned)(want[i] ^ h[i]);
    return diff == 0;
}

int ctl_mic_probe(char *err, size_t cap) {
    if (streaming_now()) { snprintf(err, cap, "pare a live antes de testar o microfone"); return -1; }
    return mic_probe_start(err, cap);
}

/* Capture (re)open: is there no game, i.e. should game-only mode show the whole screen? */
int ctl_home_query(void) {
    char tid[16] = "", name[128] = "";
    uint32_t app = 0;
    int running = game_detect(tid, sizeof(tid), name, sizeof(name), &app);
    pthread_mutex_lock(&g_m);
    int home = g_set.home_when_idle && !g_set.full_screen && !running;
    pthread_mutex_unlock(&g_m);
    return home;
}

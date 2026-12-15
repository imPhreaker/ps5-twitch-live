/* Control surface used by the web panel (src/http.c). Implemented in src/control.c on
 * the PS5 and in tests/fake_control.c on Linux. All functions are thread-safe. */
#ifndef PTL_CONTROL_H
#define PTL_CONTROL_H

#include <stddef.h>
#include <stdint.h>

/* Persistent, non-secret settings. The stream key lives in the encrypted vault. */
typedef struct ptl_settings {
    char url[256];          /* rtmp:// or rtmps://host[:port]/app */
    char preset[16];        /* "720p30" | "720p60" | "1080p30" | "1080p60" */
    uint32_t video_kbps;    /* 500..8000 */
    uint32_t audio_kbps;    /* 64..160 */
    uint32_t full_screen;   /* 0/1: include system UI / Home */
    uint32_t autostart;     /* 0/1: start streaming when the payload loads */
    uint32_t autostart_game;/* 0/1: start streaming when a game starts (if idle) */
    uint32_t adaptive;      /* 0/1: lower the bitrate on its own when the network can't keep up */
    uint32_t shortcut;      /* always 0: the controller shortcut was removed (libScePad froze the
                             * payload in scePadInit); kept for settings/API compatibility */
    uint32_t shortcut_mask; /* PTL_BTN_* bits that must be held together (>= 2 buttons) */
    uint32_t shortcut_ms;   /* hold time: 300..3000 ms */
    uint32_t home_when_idle;/* 0/1: in game-only mode, show the whole screen while no game runs */
    uint32_t record;        /* 0/1: also record what is streamed to record_dir */
    char record_dir[192];   /* absolute path of an existing writable folder */
    uint32_t record_split_mb; /* start a new file after this size (FAT32 limit: keep < 4096) */
    uint32_t record_min_free_mb; /* stop recording below this free space */
} ptl_settings_t;

/* A mounted filesystem, for picking the recording folder. */
typedef struct ptl_volume {
    char path[128];         /* mount point, e.g. "/mnt/usb0" */
    char fs[16];            /* filesystem type, e.g. "exfatfs", "msdosfs", "ufs" */
    uint64_t total_mb, free_mb;
    int writable;           /* not mounted read-only */
} ptl_volume_t;

/* Controller buttons for shortcut_mask (DualSense bit layout as read by libScePad;
 * ASSUMPTION taken from the PS4 SDK layout, confirmed on the console via the log). */
#define PTL_BTN_L3       0x00000002u
#define PTL_BTN_R3       0x00000004u
#define PTL_BTN_OPTIONS  0x00000008u
#define PTL_BTN_UP       0x00000010u
#define PTL_BTN_RIGHT    0x00000020u
#define PTL_BTN_DOWN     0x00000040u
#define PTL_BTN_LEFT     0x00000080u
#define PTL_BTN_L2       0x00000100u
#define PTL_BTN_R2       0x00000200u
#define PTL_BTN_L1       0x00000400u
#define PTL_BTN_R1       0x00000800u
#define PTL_BTN_TRIANGLE 0x00001000u
#define PTL_BTN_CIRCLE   0x00002000u
#define PTL_BTN_CROSS    0x00004000u
#define PTL_BTN_SQUARE   0x00008000u
#define PTL_BTN_TOUCHPAD 0x00100000u
#define PTL_BTN_ALL      0x0010fffeu

enum {
    PTL_IDLE = 0,           /* not streaming */
    PTL_STARTING,           /* opening the capture */
    PTL_CONNECTING,         /* connecting to the server (first time) */
    PTL_LIVE,               /* publishing */
    PTL_RECONNECTING,       /* lost the server, retrying */
    PTL_ERROR,              /* stopped because of an error (see last_error) */
};

typedef struct ptl_status {
    int state;                /* PTL_* */
    char last_error[160];     /* human-readable, Portuguese, may be empty */
    uint64_t live_seconds;    /* time since the stream started (0 when idle) */
    uint32_t video_kbps;      /* encoder output, last 5 s */
    uint32_t sent_kbps;       /* sent to the server, last 5 s */
    uint32_t fps;             /* last 5 s */
    int audio_mode;           /* 0 none, 1 game audio (AAC), 2 silence (no game) */
    uint64_t reconnects, overloads, dropped;
    uint32_t queue_ms;
    int tls;                  /* current/last connection uses rtmps */
    int tls_verified;         /* certificate verified against the embedded roots */
    int key_set;              /* a stream key is stored */
    char key_hint[16];        /* e.g. "****a1b2" (last 4 chars) or "" */
    uint32_t target_kbps;     /* encoder bitrate in use (lower than settings when adapted) */
    uint32_t adaptations;     /* bitrate changes made by the adaptive mode */
    uint32_t capture_restarts;/* captures reopened (game start/exit) */
    int game_running;         /* a game process was found */
    char game_id[16];         /* e.g. "PPSA01234" or "" */
    char game_title[128];     /* e.g. "Astro Bot" (UTF-8) or "" */
    int showing_home;         /* game-only mode temporarily switched to the whole screen */
    int recording;            /* a recording file is being written */
    char record_file[192];    /* current (or last) recording file path */
    uint64_t record_bytes;    /* bytes written to the current file */
    uint64_t record_free_mb;  /* free space where it records */
    char record_error[128];   /* why recording stopped/failed, Portuguese, may be empty */
    int pad_state;            /* 0 shortcut off, 1 reading the controller, 2 unavailable */
    char pad_msg[96];         /* Portuguese detail for pad_state 2 */
    ptl_settings_t settings;
    char version[48];
} ptl_status_t;

void ctl_get_status(ptl_status_t *out);

/* Validates and saves settings. new_key: NULL or "" keeps the stored key.
 * Returns 0, or <0 with a Portuguese message in err. Takes effect on the next start. */
int ctl_save(const ptl_settings_t *s, const char *new_key, char *err, size_t err_cap);

/* Deletes the stored key. */
int ctl_clear_key(void);

/* Starts / stops streaming. Start fails (with err) without a key or URL, or if already running. */
int ctl_start(char *err, size_t err_cap);
int ctl_stop(void);

/* Ends the whole payload (stream, panel, process). The reply is sent before it exits. */
int ctl_quit(void);

/* Lists mounted filesystems (largest first). Returns the count (<= max). */
int ctl_list_storage(ptl_volume_t *out, int max);

/* Path of the log file served at /api/log. */
const char *ctl_log_path(void);

/* ---- core only (src/control.c; not used by http.c) ---- */
/* Loads settings.ini and the vault from data_dir; imports and deletes legacy_ini (the
 * phase 2 stream.ini with a plain-text key) when present. Needs tls_init() first. */
int ctl_init(const char *data_dir, const char *log_path, const char *legacy_ini);
/* 1 when autostart is on and a key is stored. */
int ctl_autostart_enabled(void);
/* Set by ctl_quit(); main() watches it. */
int ctl_quit_requested(void);
/* main() noticed a long freeze (rest mode): ends a running stream. */
void ctl_on_resume(uint64_t frozen_ms);
/* Game detection + autostart when a game opens; call every ~2 s. */
void ctl_tick(void);

#endif

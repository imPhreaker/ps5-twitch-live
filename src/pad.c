#include "pad.h"

#include "log.h"

#include <ps5/kernel.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

extern int sceKernelLoadStartModule(const char *path, size_t args, const void *argp,
                                    uint32_t flags, const void *opts, int *res);

/* PS4 SDK signatures (ASSUMPTION, see pad.h). */
static int (*us_init)(const void *params);
static int (*us_get_foreground)(int32_t *uid);
static int (*us_get_initial)(int32_t *uid);
static int (*pad_init)(void);
static int (*pad_open)(int32_t uid, int32_t type, int32_t index, const void *param);
static int (*pad_get_handle)(int32_t uid, int32_t type, int32_t index);
static int (*pad_read_state)(int32_t handle, void *data);
static int (*pad_close)(int32_t handle);

static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;
static int g_enabled, g_state;           /* g_state: 0 off, 1 active, 2 unavailable */
static uint32_t g_mask, g_hold_ms = 1000;
static char g_msg[96];
static pad_shortcut_fn g_fn;
static atomic_int g_quit;
static pthread_t g_thr;
static int g_started;
static char g_guard[256];
static int g_blocked;
static char g_block_msg[96];

static void guard_set(int on) {
    if (!g_guard[0]) return;
    if (on) {
        FILE *f = fopen(g_guard, "wb");
        if (f) { fputs("opening the controller\n", f); fclose(f); }
    } else {
        unlink(g_guard);
    }
}

int pad_guard_tripped(const char *guard_path) {
    if (!guard_path || access(guard_path, F_OK) != 0) return 0;
    unlink(guard_path);
    return 1;
}

void pad_block(const char *reason) {
    pthread_mutex_lock(&g_m);
    g_blocked = 1;
    snprintf(g_block_msg, sizeof(g_block_msg), "%s", reason);
    pthread_mutex_unlock(&g_m);
}

static void set_state(int st, const char *msg) {
    pthread_mutex_lock(&g_m);
    g_state = st;
    snprintf(g_msg, sizeof(g_msg), "%s", msg ? msg : "");
    pthread_mutex_unlock(&g_m);
}

static int resolve_all(char *why, size_t cap) {
    int res = 0;
    pid_t me = getpid();
    plog("[pad] loading libSceUserService.sprx...\n");
    int hu = sceKernelLoadStartModule("/system/common/lib/libSceUserService.sprx", 0, NULL, 0, NULL, &res);
    plog("[pad] libSceUserService -> %#x; loading libScePad.sprx...\n", hu);
    int hp = sceKernelLoadStartModule("/system/common/lib/libScePad.sprx", 0, NULL, 0, NULL, &res);
    plog("[pad] modules: UserService=%#x Pad=%#x\n", hu, hp);
    if (hu < 0 || hp < 0) { snprintf(why, cap, "modulos do sistema nao carregaram"); return -1; }
#define R(var, h, nid) var = (void *)kernel_dynlib_resolve(me, (uint32_t)(h), nid)
    R(us_init, hu, "j3YMu1MVNNo");
    R(us_get_foreground, hu, "eNb53LQJmIM");
    R(us_get_initial, hu, "CdWp0oHWGr0");
    R(pad_init, hp, "hv1luiJrqQM");
    R(pad_open, hp, "xk0AcarP3V4");
    R(pad_get_handle, hp, "u1GRHp+oWoY");
    R(pad_read_state, hp, "YndgXqQVV7c");
    R(pad_close, hp, "6ncge5+l5Qs");
#undef R
    plog("[pad] resolved: us_init=%p fg=%p initial=%p pad_init=%p open=%p get_handle=%p read_state=%p close=%p\n",
         (void *)us_init, (void *)us_get_foreground, (void *)us_get_initial, (void *)pad_init,
         (void *)pad_open, (void *)pad_get_handle, (void *)pad_read_state, (void *)pad_close);
    if (!pad_init || !pad_read_state || (!pad_open && !pad_get_handle) ||
        (!us_get_foreground && !us_get_initial)) {
        snprintf(why, cap, "funcoes do controle nao encontradas no sistema");
        return -1;
    }
    return 0;
}

static int open_pad(int32_t *out_uid, char *why, size_t cap) {
    int32_t uid = -1;
    int rc = -1;
    plog("[pad] calling sceUserServiceGetForegroundUser...\n");
    if (us_get_foreground) rc = us_get_foreground(&uid);
    if ((rc != 0 || uid < 0) && us_get_initial) {
        plog("[pad] calling sceUserServiceGetInitialUser...\n");
        rc = us_get_initial(&uid);
    }
    plog("[pad] user id %d (rc %#x)\n", (int)uid, rc);
    if (rc != 0 || uid < 0) { snprintf(why, cap, "nenhum usuario logado (%#x)", rc); return -1; }
    plog("[pad] calling scePadGetHandle...\n");
    int h = pad_get_handle ? pad_get_handle(uid, 0, 0) : -1;
    plog("[pad] scePadGetHandle -> %#x\n", h);
    if (h < 0 && pad_open) {
        plog("[pad] calling scePadOpen...\n");
        h = pad_open(uid, 0, 0, NULL);
        plog("[pad] scePadOpen -> %#x\n", h);
    }
    if (h < 0) { snprintf(why, cap, "o sistema recusou abrir o controle (%#x)", h); return -1; }
    *out_uid = uid;
    return h;
}

static const char *btn_names(uint32_t b, char *out, size_t cap) {
    static const struct { uint32_t bit; const char *n; } T[] = {
        {0x800, "R1"}, {0x200, "R2"}, {0x400, "L1"}, {0x100, "L2"}, {0x10, "UP"}, {0x40, "DOWN"},
        {0x80, "LEFT"}, {0x20, "RIGHT"}, {0x1000, "TRI"}, {0x2000, "CIR"}, {0x4000, "X"},
        {0x8000, "SQR"}, {0x2, "L3"}, {0x4, "R3"}, {0x8, "OPT"}, {0x100000, "TPAD"},
    };
    size_t o = 0;
    out[0] = '\0';
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]) && o + 6 < cap; i++)
        if (b & T[i].bit) o += (size_t)snprintf(out + o, cap - o, "%s%s", o ? "+" : "", T[i].n);
    return out;
}

static void *pad_thread(void *arg) {
    (void)arg;
    char why[96];
    int ready = 0, handle = -1, logged_changes = 0, read_errors = 0, first_read_logged = 0;
    int32_t uid = -1;
    uint32_t prev = 0, held_since_ms = 0, fired = 0;
    uint8_t data[0x200]; /* ScePadData is 0x68 bytes on PS4; extra room in case PS5 differs */

    while (!atomic_load(&g_quit)) {
        pthread_mutex_lock(&g_m);
        int en = g_enabled;
        uint32_t mask = g_mask, hold = g_hold_ms;
        pthread_mutex_unlock(&g_m);
        if (!en) { set_state(0, NULL); usleep(250000); continue; }

        pthread_mutex_lock(&g_m);
        int blocked = g_blocked;
        pthread_mutex_unlock(&g_m);
        if (blocked) { usleep(250000); continue; }

        if (!ready) {
            guard_set(1); /* removed below once a controller is open; survives a hang */
            if (resolve_all(why, sizeof(why)) != 0) { guard_set(0); set_state(2, why); usleep(5000000); continue; }
            if (us_init) {
                plog("[pad] calling sceUserServiceInitialize...\n");
                plog("[pad] sceUserServiceInitialize -> %#x\n", us_init(NULL));
            }
            plog("[pad] calling scePadInit...\n");
            plog("[pad] scePadInit -> %#x\n", pad_init());
            ready = 1;
        }
        if (handle < 0) {
            guard_set(1);
            handle = open_pad(&uid, why, sizeof(why));
            guard_set(0);
            if (handle < 0) { set_state(2, why); usleep(5000000); continue; }
            set_state(1, NULL);
            plog("[pad] reading controller of user %d (handle %#x)\n", (int)uid, handle);
            read_errors = 0;
        }

        memset(data, 0, sizeof(data));
        if (logged_changes == 0 && read_errors == 0 && prev == 0 && held_since_ms == 0 && !first_read_logged) {
            plog("[pad] first scePadReadState...\n");
            first_read_logged = 1;
        }
        int rc = pad_read_state(handle, data);
        if (rc != 0) {
            if (read_errors++ % 100 == 0) plog("[pad] scePadReadState -> %#x\n", rc);
            if (read_errors >= 50) { /* controller gone or user switched: reopen */
                if (pad_close) pad_close(handle);
                handle = -1;
                set_state(2, "controle desconectado");
            }
            usleep(100000);
            continue;
        }
        read_errors = 0;
        uint32_t buttons;
        memcpy(&buttons, data, 4);
        buttons &= 0x0010fffeu;
        if (buttons != prev && logged_changes < 40) { /* lets the log confirm the bit layout */
            char nb[96];
            plog("[pad] buttons %#07x %s\n", buttons, btn_names(buttons, nb, sizeof(nb)));
            logged_changes++;
        }
        prev = buttons;

        uint32_t now_ms = (uint32_t)(mono_us() / 1000ULL);
        if (mask && (buttons & mask) == mask) {
            if (!held_since_ms) held_since_ms = now_ms ? now_ms : 1;
            if (!fired && now_ms - held_since_ms >= hold) {
                fired = 1;
                char nb[96];
                plog("[pad] shortcut %s held %u ms: toggling the stream\n", btn_names(mask, nb, sizeof(nb)), hold);
                if (g_fn) g_fn();
            }
        } else {
            held_since_ms = 0;
            fired = 0;
        }
        usleep(30000);
    }
    if (handle >= 0 && pad_close) pad_close(handle);
    return NULL;
}

void pad_start(pad_shortcut_fn fn, const char *guard_path) {
    if (g_started) return;
    g_fn = fn;
    snprintf(g_guard, sizeof(g_guard), "%s", guard_path ? guard_path : "");
    atomic_store(&g_quit, 0);
    if (pthread_create(&g_thr, NULL, pad_thread, NULL) == 0) g_started = 1;
}

void pad_configure(int enabled, uint32_t mask, uint32_t hold_ms) {
    pthread_mutex_lock(&g_m);
    g_enabled = enabled && mask;
    g_mask = mask;
    g_hold_ms = hold_ms < 300 ? 300 : hold_ms > 3000 ? 3000 : hold_ms;
    pthread_mutex_unlock(&g_m);
}

int pad_status(char *msg, size_t cap) {
    pthread_mutex_lock(&g_m);
    int st = g_blocked ? 2 : g_state;
    if (msg && cap) snprintf(msg, cap, "%s", g_blocked ? g_block_msg : g_msg);
    pthread_mutex_unlock(&g_m);
    return st;
}

void pad_stop(void) {
    if (!g_started) return;
    atomic_store(&g_quit, 1);
    pthread_join(g_thr, NULL);
    g_started = 0;
}

/* Microphone probe (experimental). PS5 only. Log tag: [mic].
 *
 * ASSUMPTION: libSceAudioIn / libSceUserService entry points and signatures follow the PS4
 * SDK (sceAudioInOpen(userId, type, index, len, freq, param), sceAudioInInput(handle, buf));
 * neither ps5-payload-sdk nor upstream uses them. NIDs are computed from the names.
 * Opening the controller library (scePadInit) once froze the whole payload, so this probe:
 *  - only runs on request, with no stream running;
 *  - writes a guard file before the first risky call and removes it when done: if it is
 *    still there at the next start, the probe froze the payload and is blocked for good;
 *  - logs every call before making it. */
#include "mic.h"

#include "log.h"

#include <ps5/kernel.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern int sceKernelLoadStartModule(const char *path, size_t args, const void *argp,
                                    uint32_t flags, const void *opts, int *res);

static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;
static int g_state;            /* 0 never run, 1 running, 2 finished, 3 blocked */
static char g_msg[200];
static char g_guard[256], g_wav[256];
static atomic_int g_running;

static void set(int st, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void set(int st, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    pthread_mutex_lock(&g_m);
    g_state = st;
    vsnprintf(g_msg, sizeof(g_msg), fmt, ap);
    pthread_mutex_unlock(&g_m);
    va_end(ap);
}

void mic_init(const char *guard_path, const char *wav_path) {
    snprintf(g_guard, sizeof(g_guard), "%s", guard_path);
    snprintf(g_wav, sizeof(g_wav), "%s", wav_path);
    if (access(g_guard, F_OK) == 0) {
        plog("[mic] the previous microphone probe froze the payload (guard file left): probe blocked\n");
        set(3, "o teste anterior travou o payload; teste bloqueado para nao travar de novo "
               "(apague %s por FTP para liberar)", g_guard);
    }
}

int mic_status(char *msg, size_t cap) {
    pthread_mutex_lock(&g_m);
    int st = g_state;
    if (msg && cap) snprintf(msg, cap, "%s", g_msg);
    pthread_mutex_unlock(&g_m);
    return st;
}

static void write_wav(const int16_t *s, size_t n, unsigned rate) {
    FILE *f = fopen(g_wav, "wb");
    if (!f) return;
    uint32_t data = (uint32_t)(n * 2), riff = 36 + data, fmt = 16, br = rate * 2;
    uint16_t pcm = 1, ch = 1, ba = 2, bits = 16;
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    fwrite(&fmt, 4, 1, f); fwrite(&pcm, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&rate, 4, 1, f);
    fwrite(&br, 4, 1, f); fwrite(&ba, 2, 1, f); fwrite(&bits, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f); fwrite(s, 2, n, f);
    fclose(f);
}

static void *probe_thread(void *arg) {
    (void)arg;
    FILE *gf = fopen(g_guard, "wb");
    if (gf) { fputs("microphone probe running\n", gf); fclose(gf); }
    pid_t me = getpid();
    int res = 0;

    plog("[mic] loading libSceUserService.sprx...\n");
    int hu = sceKernelLoadStartModule("/system/common/lib/libSceUserService.sprx", 0, NULL, 0, NULL, &res);
    plog("[mic] libSceUserService -> %#x; loading libSceAudioIn.sprx...\n", hu);
    int ha = sceKernelLoadStartModule("/system/common/lib/libSceAudioIn.sprx", 0, NULL, 0, NULL, &res);
    plog("[mic] libSceAudioIn -> %#x\n", ha);
    if (hu < 0 || ha < 0) {
        set(2, "modulos de audio do sistema nao carregaram (%#x / %#x)", hu, ha);
        goto out;
    }
    int (*us_init)(const void *) = (void *)kernel_dynlib_resolve(me, (uint32_t)hu, "j3YMu1MVNNo");
    int (*us_fg)(int32_t *) = (void *)kernel_dynlib_resolve(me, (uint32_t)hu, "eNb53LQJmIM");
    int (*ai_open)(int32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) =
        (void *)kernel_dynlib_resolve(me, (uint32_t)ha, "5NE8Sjc7VC8");
    int (*ai_input)(int32_t, void *) = (void *)kernel_dynlib_resolve(me, (uint32_t)ha, "LozEOU8+anM");
    int (*ai_close)(int32_t) = (void *)kernel_dynlib_resolve(me, (uint32_t)ha, "Jh6WbHhnI68");
    plog("[mic] resolved: us_init=%p fg=%p open=%p input=%p close=%p\n", (void *)us_init, (void *)us_fg,
         (void *)ai_open, (void *)ai_input, (void *)ai_close);
    if (!us_fg || !ai_open || !ai_input) {
        set(2, "funcoes de microfone nao encontradas no sistema");
        goto out;
    }
    if (us_init) {
        plog("[mic] calling sceUserServiceInitialize...\n");
        plog("[mic] sceUserServiceInitialize -> %#x\n", us_init(NULL));
    }
    int32_t uid = -1;
    plog("[mic] calling sceUserServiceGetForegroundUser...\n");
    int rc = us_fg(&uid);
    plog("[mic] user %d (rc %#x)\n", (int)uid, rc);
    if (rc != 0 || uid < 0) { set(2, "nenhum usuario logado (%#x)", rc); goto out; }

    const unsigned rate = 16000, len = 256;
    int h = -1;
    unsigned used_type = 0;
    for (unsigned type = 0; type <= 1 && h < 0; type++) { /* PS4: 0 voice chat, 1 general */
        plog("[mic] calling sceAudioInOpen(type %u, %u Hz, %u samples, s16 mono)...\n", type, rate, len);
        h = ai_open(uid, type, 0, len, rate, 0);
        plog("[mic] sceAudioInOpen(type %u) -> %#x\n", type, h);
        used_type = type;
    }
    if (h < 0) { set(2, "o sistema recusou abrir o microfone (%#x)", h); goto out; }

    size_t total = rate * 3, got = 0;
    int16_t *pcm = calloc(total + len, sizeof(int16_t));
    int peak = 0, reads = 0;
    plog("[mic] reading 3 s...\n");
    while (pcm && got < total) {
        int n = ai_input(h, pcm + got);
        if (reads++ < 3) plog("[mic] sceAudioInInput -> %d\n", n);
        if (n < 0) { plog("[mic] input error %#x\n", n); break; }
        got += len;
    }
    for (size_t i = 0; pcm && i < got; i++) {
        int a = pcm[i] < 0 ? -pcm[i] : pcm[i];
        if (a > peak) peak = a;
    }
    if (ai_close) plog("[mic] sceAudioInClose -> %#x\n", ai_close(h));
    if (pcm && got) write_wav(pcm, got, rate);
    free(pcm);
    plog("[mic] done: %zu samples, peak %d\n", got, peak);
    set(2, "microfone aberto (tipo %u): %.1f s lidos, volume maximo %d%%%s; audio salvo em %s",
        used_type, (double)got / rate, peak * 100 / 32767,
        peak < 300 ? " (quase silencio: fale perto do controle e teste de novo)" : "", g_wav);
out:
    unlink(g_guard);
    atomic_store(&g_running, 0);
    return NULL;
}

int mic_probe_start(char *err, size_t cap) {
    if (mic_status(NULL, 0) == 3) { snprintf(err, cap, "teste bloqueado: a tentativa anterior travou o payload"); return -1; }
    if (atomic_exchange(&g_running, 1)) { snprintf(err, cap, "o teste ja esta rodando"); return -1; }
    set(1, "testando o microfone...");
    pthread_t t;
    if (pthread_create(&t, NULL, probe_thread, NULL) != 0) {
        atomic_store(&g_running, 0);
        set(2, "nao foi possivel iniciar o teste");
        snprintf(err, cap, "nao foi possivel iniciar o teste");
        return -1;
    }
    pthread_detach(t);
    plog("[mic] probe started\n");
    return 0;
}

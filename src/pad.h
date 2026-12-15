/* Controller shortcut. Log tag: [pad]. PS5 only.
 * ASSUMPTION: libScePad / libSceUserService entry points and the button layout follow the
 * PS4 SDK (not part of ps5-payload-sdk nor upstream); NIDs are computed from the names.
 * Every return code is logged so the console log confirms or refutes it. */
#ifndef PTL_PAD_H
#define PTL_PAD_H

#include <stddef.h>
#include <stdint.h>

/* Called (from the pad thread) when the shortcut fires. */
typedef void (*pad_shortcut_fn)(void);

/* Starts the pad thread once. Safe to call when disabled. */
void pad_start(pad_shortcut_fn fn);

/* Applies settings (enabled, PTL_BTN_* mask, hold time in ms). Thread-safe. */
void pad_configure(int enabled, uint32_t mask, uint32_t hold_ms);

/* 0 off, 1 reading the controller, 2 unavailable (msg says why). */
int pad_status(char *msg, size_t cap);

void pad_stop(void);

#endif

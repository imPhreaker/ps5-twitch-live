/* Foreground game detection (see game.c). PS5 only. */
#ifndef PTL_GAME_H
#define PTL_GAME_H

#include <stddef.h>
#include <stdint.h>

/* Finds a running game. Returns 1 and fills the title id / name, or 0 when none. */
int game_detect(char *tid_out, size_t tid_cap, char *name_out, size_t name_cap, uint32_t *app_id_out);

#endif

/* Console-bound encrypted storage for the stream key.
 * Derived from src/vault.c of ps5-discord-ng (c) 2026 geodox, MIT: AES-256-GCM with a
 * key from SHA-256(domain || console id || random salt), so a copied file cannot be
 * decrypted on another console. */
#ifndef PTL_VAULT_H
#define PTL_VAULT_H

#include <stddef.h>

/* Saves key (NUL-terminated, < 256 chars) to path. Returns 0 or <0. Needs tls_init(). */
int vault_save_key(const char *path, const char *key);

/* Loads the key into out (cap >= 256). Returns 0, -1 if absent, <-1 if unreadable. */
int vault_load_key(const char *path, char *out, size_t cap);

#endif

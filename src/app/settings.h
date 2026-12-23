/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Runtime settings: loaded from the config table once, kept in memory, and
 * replaced in place when an admin saves them. Readers copy under a mutex,
 * so worker threads (FSD auth needs the JWT secret) and the loop can both
 * read. Key names match main's config table.
 */
#ifndef OPENFSD_APP_SETTINGS_H
#define OPENFSD_APP_SETTINGS_H

#include "store/store.h"

#define SETTINGS_KEY_JWT_SECRET "JWT_SECRET_KEY"
#define SETTINGS_KEY_WELCOME "WELCOME_MESSAGE"
#define SETTINGS_KEY_IDENT "FSD_SERVER_IDENT"
#define SETTINGS_KEY_HOSTNAME "FSD_SERVER_HOSTNAME"
#define SETTINGS_KEY_LOCATION "FSD_SERVER_LOCATION"
#define SETTINGS_KEY_BASE_URL "API_SERVER_BASE_URL"

/* Shortest JWT secret accepted, at load or when set. main generated 32 hex
 * characters (128 bits); we generate 64. */
#define SETTINGS_JWT_SECRET_MIN 32

typedef struct {
    char jwt_secret[129];
    char welcome_message[2048];
    char server_ident[64];
    char server_hostname[256];
    char server_location[128];
    char api_base_url[256];
} settings_data;

typedef struct settings settings;

/* Load from the DB, filling and persisting defaults (random JWT secret). A
 * stored JWT secret shorter than SETTINGS_JWT_SECRET_MIN is replaced. */
settings *settings_load(store *d);
void settings_free(settings *s);

/* Copy the current values. Any thread. */
void settings_get(settings *s, settings_data *out);
/* Copy only the JWT secret (NUL-terminated). Any thread. */
void settings_jwt_secret(settings *s, char out[129]);

/* Look up a value by its config key; NULL if the key is unknown. */
const char *settings_field(const settings_data *d, const char *key, size_t *cap);
/* Set one key in memory and in the DB. Worker threads (writes the DB).
 * Returns 0, -1 on DB error, or -2 for an unknown key, a value too long, or
 * the JWT secret (which only settings_rotate_secret changes). */
int settings_set(settings *s, const char *key, const char *value);
/* New random JWT secret: invalidates every issued token. Worker threads. */
int settings_rotate_secret(settings *s);
/* Re-read every key from the store (a replicated store changed them on
 * another node). Keeps the current value of a key that cannot be read.
 * Any thread; reads the store. */
void settings_reload(settings *s);

#endif

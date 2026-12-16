/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "app/settings.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/thread.h"
#include "crypto/crypto.h"

struct settings {
    store *d;
    mutex_t mu;
    settings_data cur;
};

#define FIELD(k, m) {k, offsetof(settings_data, m), sizeof(((settings_data *)0)->m)}
static const struct {
    const char *key;
    size_t off, cap;
} fields[] = {
    FIELD(SETTINGS_KEY_JWT_SECRET, jwt_secret),  FIELD(SETTINGS_KEY_WELCOME, welcome_message),
    FIELD(SETTINGS_KEY_IDENT, server_ident),     FIELD(SETTINGS_KEY_HOSTNAME, server_hostname),
    FIELD(SETTINGS_KEY_LOCATION, server_location), FIELD(SETTINGS_KEY_BASE_URL, api_base_url),
};
#define N_FIELDS (sizeof fields / sizeof fields[0])

static int find_field(const char *key)
{
    size_t i;
    for (i = 0; i < N_FIELDS; i++)
        if (strcmp(fields[i].key, key) == 0)
            return (int)i;
    return -1;
}

const char *settings_field(const settings_data *d, const char *key, size_t *cap)
{
    int i = find_field(key);
    if (i < 0)
        return NULL;
    if (cap)
        *cap = fields[i].cap;
    return (const char *)d + fields[i].off;
}

static char *field_mut(settings_data *d, size_t i) { return (char *)d + fields[i].off; }

static int put(settings_data *d, const char *key, const char *value)
{
    int i = find_field(key);
    size_t n = strlen(value);
    if (i < 0 || n >= fields[i].cap)
        return -2;
    memcpy(field_mut(d, (size_t)i), value, n + 1);
    return 0;
}

static int random_secret(char out[65])
{
    unsigned char raw[32];
    if (crypto_random(raw, sizeof raw) != 0)
        return -1;
    hex_encode(raw, sizeof raw, out);
    out[64] = '\0';
    return 0;
}

settings *settings_load(store *d)
{
    settings *s = calloc(1, sizeof *s);
    size_t i;
    if (s == NULL)
        return NULL;
    s->d = d;
    mutex_init(&s->mu);
    for (i = 0; i < N_FIELDS; i++) {
        const char *key = fields[i].key;
        int rc = store_config_get(d, key, field_mut(&s->cur, i), fields[i].cap);
        if (rc < 0)
            goto fail;
        if (rc == 0 && strcmp(key, SETTINGS_KEY_JWT_SECRET) == 0 &&
            strlen(field_mut(&s->cur, i)) < SETTINGS_JWT_SECRET_MIN) {
            /* main's config update accepted any value, so a migrated DB may
             * hold an empty or guessable key that would let anyone mint
             * admin tokens. Replace it (the value itself is never logged). */
            log_warn("settings: stored JWT secret is shorter than %d characters; generated a new one, "
                     "existing tokens are now invalid",
                     SETTINGS_JWT_SECRET_MIN);
            rc = STORE_NOT_FOUND;
        }
        if (rc == STORE_NOT_FOUND) {
            const char *def = "";
            char secret[65];
            if (strcmp(key, SETTINGS_KEY_JWT_SECRET) == 0) {
                if (random_secret(secret) != 0)
                    goto fail;
                def = secret;
            } else if (strcmp(key, SETTINGS_KEY_IDENT) == 0) {
                def = "OPENFSD";
            } else if (strcmp(key, SETTINGS_KEY_HOSTNAME) == 0) {
                def = "localhost";
            } else if (strcmp(key, SETTINGS_KEY_LOCATION) == 0) {
                def = "Earth";
            }
            put(&s->cur, key, def);
            if (store_config_set(d, key, def) != 0)
                goto fail;
        }
    }
    return s;
fail:
    settings_free(s);
    return NULL;
}

void settings_free(settings *s)
{
    if (s == NULL)
        return;
    mutex_destroy(&s->mu);
    free(s);
}

void settings_get(settings *s, settings_data *out)
{
    mutex_lock(&s->mu);
    *out = s->cur;
    mutex_unlock(&s->mu);
}

void settings_jwt_secret(settings *s, char out[129])
{
    mutex_lock(&s->mu);
    memcpy(out, s->cur.jwt_secret, sizeof s->cur.jwt_secret);
    mutex_unlock(&s->mu);
}

static int store_value_set(settings *s, const char *key, const char *value)
{
    settings_data tmp;
    mutex_lock(&s->mu);
    tmp = s->cur;
    mutex_unlock(&s->mu);
    if (put(&tmp, key, value) != 0)
        return -2;
    if (store_config_set(s->d, key, value) != 0)
        return -1;
    mutex_lock(&s->mu);
    put(&s->cur, key, value);
    mutex_unlock(&s->mu);
    return 0;
}

int settings_set(settings *s, const char *key, const char *value)
{
    /* The JWT secret only changes by rotation to a fresh random value: a
     * caller-chosen secret would let whoever set it (say, a stolen admin
     * session) keep minting tokens after that session is revoked. */
    if (strcmp(key, SETTINGS_KEY_JWT_SECRET) == 0)
        return -2;
    return store_value_set(s, key, value);
}

void settings_reload(settings *s)
{
    settings_data tmp;
    size_t i;
    mutex_lock(&s->mu);
    tmp = s->cur;
    mutex_unlock(&s->mu);
    for (i = 0; i < N_FIELDS; i++) {
        char *v = field_mut(&tmp, i);
        char old[2048];
        size_t cap = fields[i].cap < sizeof old ? fields[i].cap : sizeof old;
        memcpy(old, v, cap);
        if (store_config_get(s->d, fields[i].key, v, fields[i].cap) != 0)
            memcpy(v, old, cap);
        else if (strcmp(fields[i].key, SETTINGS_KEY_JWT_SECRET) == 0 && strlen(v) < SETTINGS_JWT_SECRET_MIN)
            memcpy(v, old, cap);
    }
    mutex_lock(&s->mu);
    s->cur = tmp;
    mutex_unlock(&s->mu);
}

int settings_rotate_secret(settings *s)
{
    char secret[65];
    int rc;
    if (random_secret(secret) != 0)
        return -1;
    rc = store_value_set(s, SETTINGS_KEY_JWT_SECRET, secret);
    memset(secret, 0, sizeof secret);
    if (rc == 0)
        log_info("settings: JWT secret rotated; existing tokens are now invalid");
    return rc;
}

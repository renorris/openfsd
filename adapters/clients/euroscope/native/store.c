/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* EuroScope glue: the user's saved session stays as it is.
 *
 * EuroScope keeps callsign, name, certificate, password, server and the rest
 * of the last session in its settings, and writes them on every connect.
 * With the adapter those writes do not happen: our own values go into a file
 * in our state directory. The function that writes them also sets the own
 * position from the callsign, so it runs, and the two setters drop what it
 * writes. Loading them for the dialog gives our values; the
 * certificate, password and server are never read there at all.
 *
 * All of these are gates (client.h): they hold for the life of the process.
 * With the adapter off the user's account must not come up in a window, and a
 * last write on the way out must not land in their file. But the program also
 * reads its settings, and fills them from the user's file, long before we are
 * up: a refusal lets through all but the account in those two functions.
 *
 * The getter is overridden only inside that one loader. The program copies the
 * same keys once at start for its settings file: an empty answer there would
 * end up in the user's file. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "glue.h"
#include "text/euroscope.h"
#include "winutil.h"

int(OAN_THISCALL *o_save_last_session)(void *, void *);
void(OAN_THISCALL *o_dialog_load_last)(void *);
const char *(OAN_THISCALL *o_settings_get_str)(void *, const char *, const char *, const char *);
const char *(OAN_THISCALL *x_settings_get_str)(void *, const char *, const char *, const char *);
int(OAN_THISCALL *o_settings_get_int)(void *, const char *, const char *, int);
int(OAN_THISCALL *x_settings_get_int)(void *, const char *, const char *, int);
void(OAN_THISCALL *o_settings_set_int)(void *, const char *, const char *, const char *, int);
void(OAN_THISCALL *x_settings_set_int)(void *, const char *, const char *, const char *, int);
void(OAN_THISCALL *o_settings_set_str)(void *, const char *, const char *, const char *, const char *);
void(OAN_THISCALL *x_settings_set_str)(void *, const char *, const char *, const char *, const char *);

enum { K_CALLSIGN, K_ATIS2, K_ATIS3, K_ATIS4, K_FACILITY, K_RATING, K_RANGE, K_N };
static const char *const KEYS[K_N] = {"callsign", "atis2", "atis3", "atis4", "facility", "rating", "range"};
static char vals[K_N][256];
static int have[K_N];
static int loading; /* inside the dialog's loader */
static int saving;  /* inside the function that saves the session */

static FILE *open_store(const wchar_t *mode)
{
    wchar_t *dir = oan_wide(oan_get_settings()->state_dir), *path = dir ? oan_join(dir, L"last-session.txt") : NULL;
    FILE *f = path ? _wfopen(path, mode) : NULL;
    free(path);
    free(dir);
    return f;
}

int es_store_load(void)
{
    char line[400];
    FILE *f = open_store(L"rb");
    int k;
    while (f && fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        line[strcspn(line, "\r\n")] = '\0';
        if (!eq)
            continue;
        *eq = '\0';
        for (k = 0; k < K_N; k++)
            if (strcmp(line, KEYS[k]) == 0) {
                es_clean(vals[k], sizeof vals[k], eq + 1, 0);
                have[k] = 1;
            }
    }
    if (f)
        fclose(f);
    return 0;
}

static void keep(int k, const char *v)
{
    es_clean(vals[k], sizeof vals[k], v, 0);
    have[k] = 1;
}

static void keep_int(int k, int v)
{
    char t[16];
    snprintf(t, sizeof t, "%d", v);
    keep(k, t);
}

static void store(const char *conn)
{
    FILE *f;
    int k;
    keep(K_CALLSIGN, es_std(conn + ES_C_CALLSIGN));
    keep(K_ATIS2, es_std(conn + ES_C_ATIS2));
    keep(K_ATIS3, es_std(conn + ES_C_ATIS3));
    keep(K_ATIS4, es_std(conn + ES_C_ATIS4));
    keep_int(K_FACILITY, *(const int *)(conn + ES_C_FACILITY));
    keep_int(K_RATING, *(const int *)(conn + ES_C_RATING) - 1); /* the loader adds one */
    keep_int(K_RANGE, *(const int *)(conn + ES_C_RANGE));
    f = open_store(L"wb");
    if (!f) {
        oan_log(TE(euroscope_log_session_not_saved));
        return;
    }
    for (k = 0; k < K_N; k++)
        fprintf(f, "%s=%s\n", KEYS[k], vals[k]);
    fclose(f);
}

/* The only writer of the account and the last position in these settings. */
int OAN_THISCALL d_save_last_session(void *st, void *conn)
{
    int r, was = saving;
    saving = 1;
    OAN_TRY {
        store(conn);
    } OAN_END;
    r = o_save_last_session(st, conn);
    saving = was;
    return r;
}

/* Nothing connects any more, so there is no session to save. */
int OAN_THISCALL r_save_last_session(void *st, void *conn)
{
    (void)st, (void)conn;
    return 0;
}

/* No question whether we are on: nothing gets through, also after a fault in our own work. */
static int dropped(const char *group, const char *key)
{
    /* the dialog saves the kind of connection on OK */
    return strcmp(group, "LastSession") == 0 && (saving || strcmp(key, "connecttype") == 0);
}

void OAN_THISCALL d_settings_set_str(void *set, const char *group, const char *key, const char *label, const char *value)
{
    if (!dropped(group, key))
        o_settings_set_str(set, group, key, label, value);
}
void OAN_THISCALL r_settings_set_str(void *set, const char *group, const char *key, const char *label, const char *value)
{
    if (!dropped(group, key))
        x_settings_set_str(set, group, key, label, value);
}

void OAN_THISCALL d_settings_set_int(void *set, const char *group, const char *key, const char *label, int value)
{
    if (!dropped(group, key))
        o_settings_set_int(set, group, key, label, value);
}
void OAN_THISCALL r_settings_set_int(void *set, const char *group, const char *key, const char *label, int value)
{
    if (!dropped(group, key))
        x_settings_set_int(set, group, key, label, value);
}

void OAN_THISCALL d_dialog_load_last(void *st)
{
    loading = 1;
    o_dialog_load_last(st);
    loading = 0;
}
/* The program loads the last session only once, while it starts: before we are
 * up, so the gate refuses. Then it is made up for as soon as the gates are
 * open. Never up, or off: the window would stay empty, and it does not open. */
static void *missed;
static int up;
void OAN_THISCALL r_dialog_load_last(void *st)
{
    if (!up) {
        missed = st;
        es_web_no_new_version(); /* here already: it holds if we never get up */
    }
}
static void load_missed(void *st) { d_dialog_load_last(st); }
void es_store_started(void)
{
    up = 1;
    if (missed)
        oan_post(load_missed, missed);
    missed = NULL;
}

static int key_of(const char *key)
{
    int k;
    for (k = 0; k < K_N; k++)
        if (strcmp(key, KEYS[k]) == 0)
            return k;
    return -1;
}

const char *OAN_THISCALL d_settings_get_str(void *set, const char *group, const char *key, const char *def)
{
    int k;
    if (!loading || strcmp(group, "LastSession") != 0)
        return o_settings_get_str(set, group, key, def);
    if (strcmp(key, "certificate") == 0 || strcmp(key, "password") == 0 || strcmp(key, "server") == 0)
        return "";
    if (strcmp(key, "realname") == 0)
        return oan_get_settings()->real_name;
    k = key_of(key);
    if (k >= 0) /* nothing of ours yet: empty, not what the user's last session elsewhere was */
        return have[k] ? vals[k] : "";
    return o_settings_get_str(set, group, key, def);
}

int OAN_THISCALL d_settings_get_int(void *set, const char *group, const char *key, int def)
{
    int k;
    if (strcmp(group, "LastSession") == 0) {
        if (strcmp(key, "connecttype") == 0 || (loading && strcmp(key, "tovatsim") == 0))
            return 0; /* the first type: connect directly; and no token */
        k = key_of(key);
        if (loading && k >= 0)
            return have[k] ? (int)strtol(vals[k], NULL, 10) : def;
    }
    return o_settings_get_int(set, group, key, def);
}

/* Off: nothing at all of the last session into a window. Outside the loader the program copies its settings at the start. */
const char *OAN_THISCALL r_settings_get_str(void *set, const char *group, const char *key, const char *def)
{
    if (loading && strcmp(group, "LastSession") == 0)
        return "";
    return x_settings_get_str(set, group, key, def);
}
int OAN_THISCALL r_settings_get_int(void *set, const char *group, const char *key, int def)
{
    if (strcmp(group, "LastSession") == 0 && (loading || strcmp(key, "connecttype") == 0))
        return loading ? def : 0;
    return x_settings_get_int(set, group, key, def);
}

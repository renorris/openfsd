/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Reader for the v2 golden fixtures. Test code: plain stdio, static storage. */
#include <stdio.h>
#include <string.h>

#include "harness.h"
#include "v2/msg.h"
#include "v2_fixture.h"

#define MAX_SESSIONS 128

static struct {
    char cs[16];
    uint64_t id;
} g_sess[MAX_SESSIONS];
static size_t g_nsess;
static int g_loaded;

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static void load_sessions(void)
{
    char line[256];
    FILE *fp;
    if (g_loaded)
        return;
    g_loaded = 1;
    fp = fopen(V2FX_DIR "sessions.txt", "rb");
    if (fp == NULL) {
        t_fail(__FILE__, __LINE__, "cannot open " V2FX_DIR "sessions.txt");
        return;
    }
    while (fgets(line, sizeof line, fp) != NULL && g_nsess < MAX_SESSIONS) {
        char *tab = strchr(line, '\t');
        uint64_t v = 0;
        size_t i;
        if (line[0] == '#' || tab == NULL || (size_t)(tab - line) >= sizeof g_sess[0].cs)
            continue;
        memcpy(g_sess[g_nsess].cs, line, (size_t)(tab - line));
        g_sess[g_nsess].cs[tab - line] = '\0';
        for (i = 1; tab[i] && hexval(tab[i]) >= 0; i++)
            v = (v << 4) | (uint64_t)hexval(tab[i]);
        g_sess[g_nsess++].id = v;
    }
    fclose(fp);
}

uint64_t v2fx_session(const char *callsign)
{
    size_t i;
    load_sessions();
    for (i = 0; i < g_nsess; i++)
        if (strcmp(g_sess[i].cs, callsign) == 0)
            return g_sess[i].id;
    return 0;
}

int v2fx_to_session(void *user, slice callsign, uint64_t *out)
{
    size_t i;
    (void)user;
    load_sessions();
    for (i = 0; i < g_nsess; i++) {
        if (slice_eq_cstr(callsign, g_sess[i].cs)) {
            *out = g_sess[i].id;
            return 0;
        }
    }
    return -1;
}

int v2fx_to_callsign(void *user, uint64_t session, char *out, size_t cap)
{
    size_t i, n;
    (void)user;
    load_sessions();
    for (i = 0; i < g_nsess; i++) {
        if (g_sess[i].id == session) {
            n = strlen(g_sess[i].cs);
            if (n > cap)
                return -1;
            memcpy(out, g_sess[i].cs, n);
            return (int)n;
        }
    }
    return -1;
}

/* FSD values use \xNN for raw bytes and \\ for a backslash. */
static size_t unescape(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    while (*in && n < cap) {
        if (in[0] == '\\' && in[1] == 'x' && hexval(in[2]) >= 0 && hexval(in[3]) >= 0) {
            out[n++] = (char)(hexval(in[2]) * 16 + hexval(in[3]));
            in += 4;
        } else if (in[0] == '\\' && in[1] == '\\') {
            out[n++] = '\\';
            in += 2;
        } else {
            out[n++] = *in++;
        }
    }
    return n;
}

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap)
        n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static v2_fixture g_fx;

static int read_file(const char *name, uint32_t type, void (*fn)(const v2_fixture *, void *), void *user)
{
    static char line[V2FX_MAX + 64];
    char path[160];
    FILE *fp;
    int count = 0, open_rec = 0;
    snprintf(path, sizeof path, V2FX_DIR "messages/%s", name);
    fp = fopen(path, "rb");
    if (fp == NULL) {
        t_fail(__FILE__, __LINE__, "missing fixture file %s", path);
        return -1;
    }
    memset(&g_fx, 0, sizeof g_fx);
    for (;;) {
        char *got = fgets(line, sizeof line, fp), *val;
        size_t n;
        if (got != NULL) {
            n = strcspn(line, "\r\n");
            line[n] = '\0';
        }
        if (got == NULL || line[0] == '\0') {
            if (open_rec) {
                copy_str(g_fx.file, sizeof g_fx.file, name);
                g_fx.file_type = type;
                fn(&g_fx, user);
                count++;
            }
            open_rec = 0;
            memset(&g_fx, 0, sizeof g_fx);
            if (got == NULL)
                break;
            continue;
        }
        if (line[0] == '#')
            continue;
        val = line + strcspn(line, " ");
        while (*val == ' ')
            *val++ = '\0';
        open_rec = 1;
        if (strcmp(line, "name") == 0) {
            copy_str(g_fx.name, sizeof g_fx.name, val);
        } else if (strcmp(line, "desc") == 0) {
            copy_str(g_fx.desc, sizeof g_fx.desc, val);
        } else if (strcmp(line, "self") == 0) {
            copy_str(g_fx.self, sizeof g_fx.self, val);
        } else if (strcmp(line, "di") == 0) {
            copy_str(g_fx.di, sizeof g_fx.di, val);
        } else if (strcmp(line, "dir") == 0) {
            copy_str(g_fx.dir, sizeof g_fx.dir, val);
        } else if (strcmp(line, "fsd") == 0) {
            g_fx.has_fsd = 1;
            g_fx.fsd_n = unescape(val, g_fx.fsd, sizeof g_fx.fsd);
        } else if (strcmp(line, "fsd-out") == 0) {
            g_fx.has_fsd_out = 1;
            g_fx.fsd_out_n = unescape(val, g_fx.fsd_out, sizeof g_fx.fsd_out);
        } else if (strcmp(line, "hex") == 0) {
            const char *h = val;
            while (*h) {
                if (*h == ' ') {
                    h++;
                    continue;
                }
                if (hexval(h[0]) < 0 || hexval(h[1]) < 0 || g_fx.hex_n >= sizeof g_fx.hex) {
                    t_fail(__FILE__, __LINE__, "%s: bad hex", path);
                    break;
                }
                g_fx.hex[g_fx.hex_n++] = (unsigned char)(hexval(h[0]) * 16 + hexval(h[1]));
                h += 2;
            }
        } else {
            t_fail(__FILE__, __LINE__, "%s: unknown key %s", path, line);
        }
    }
    fclose(fp);
    return count;
}

int v2fx_each(void (*fn)(const v2_fixture *fx, void *user), void *user)
{
    size_t i;
    int total = 0;
    uint32_t type;
    load_sessions();
    for (i = 0; (type = v2_msg_type_at(i)) != 0; i++) {
        char name[64];
        const char *mn = v2_msg_name(type);
        size_t k, off;
        int r;
        off = (size_t)snprintf(name, sizeof name, "%02x-", (unsigned)type);
        for (k = 0; mn[k] && off + k + 5 < sizeof name; k++)
            name[off + k] = mn[k] == '_' ? '-' : (char)(mn[k] >= 'A' && mn[k] <= 'Z' ? mn[k] - 'A' + 'a' : mn[k]);
        memcpy(name + off + k, ".txt", 5);
        r = read_file(name, type, fn, user);
        if (r < 0)
            return -1;
        if (r == 0)
            t_fail(__FILE__, __LINE__, "no fixtures in %s", name);
        total += r;
    }
    return total;
}

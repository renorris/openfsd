/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Status and command files between the launcher and its maps (mapstat.h). */
#include "gui/mapstat.h"

#include <string.h>

#include "core/buf.h"
#include "core/json.h"
#include "core/slice.h"

#ifdef _WIN32
#define SEP "\\"
#else
#define SEP "/"
#endif

static const char *const STATES[] = {"none", "connecting", "online", "reconnecting", "failed", "closed", "slow"};
static const char *const CMDS[] = {"none", "show", "close"};

static int is_hex(const char *z, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (!((z[i] >= '0' && z[i] <= '9') || (z[i] >= 'a' && z[i] <= 'f')))
            return 0;
    return 1;
}

static int put(char *out, size_t cap, size_t *at, const char *z)
{
    size_t n = strlen(z);
    if (*at + n + 1u > cap)
        return -1;
    memcpy(out + *at, z, n + 1u);
    *at += n;
    return 0;
}

static int path_of(const char *kind, const char *dir, const char *network, uint32_t cid, const char *suffix, char *out,
                   size_t cap)
{
    size_t at = 0;
    char num[12], tail[24];
    int k = 0, i;
    if (cap == 0)
        return -1;
    out[0] = '\0';
    if (put(out, cap, &at, dir) != 0 || put(out, cap, &at, SEP "run") != 0)
        return -1;
    if (suffix[0] == '\0')
        return 0;
    if (network == NULL || strlen(network) != 64u || !is_hex(network, 64u))
        return -1;
    memcpy(tail, network, 16u);
    tail[16] = '\0';
    do
        num[k++] = (char)('0' + cid % 10u);
    while ((cid /= 10u) != 0u && k < 11);
    if (put(out, cap, &at, SEP) != 0 || put(out, cap, &at, kind) != 0 || put(out, cap, &at, tail) != 0 || put(out, cap, &at, "-") != 0)
        return -1;
    for (i = k - 1; i >= 0; i--) {
        char d[2] = {num[i], '\0'};
        if (put(out, cap, &at, d) != 0)
            return -1;
    }
    return put(out, cap, &at, suffix);
}

int gms_path(const char *dir, const char *network, uint32_t cid, const char *suffix, char *out, size_t cap)
{
    return path_of("map-", dir, network, cid, suffix, out, cap);
}

int gms_path_sbx(const char *dir, const char *network, uint32_t cid, const char *suffix, char *out, size_t cap)
{
    return path_of("sbx-", dir, network, cid, suffix, out, cap);
}

const char *gms_state_name(int state)
{
    return state >= 0 && state < (int)(sizeof STATES / sizeof STATES[0]) ? STATES[state] : "none";
}

const char *gms_cmd_name(int cmd) { return cmd >= 0 && cmd < (int)(sizeof CMDS / sizeof CMDS[0]) ? CMDS[cmd] : "none"; }

static void put_u(buf *b, unsigned v)
{
    char num[24];
    int k = 0;
    do
        num[k++] = (char)('0' + v % 10u);
    while ((v /= 10u) != 0u);
    while (k > 0)
        buf_putc(b, num[--k]);
}

int gms_format(const gms_status *s, char *out, size_t cap)
{
    buf b;
    int n;
    buf_init(&b, cap > 1u ? cap - 1u : 1u);
    buf_puts(&b, "{\"state\":");
    json_put_string(&b, gms_state_name(s->state));
    buf_puts(&b, ",\"callsign\":");
    json_put_string(&b, s->label);
    buf_puts(&b, ",\"auth\":");
    json_put_string(&b, s->auth == V2_AUTH_DEVICE ? "device" : s->auth == V2_AUTH_PASSWORD ? "password" : "");
    buf_puts(&b, ",\"traffic\":");
    put_u(&b, s->traffic);
    if (s->draw_ms > 0) {
        buf_puts(&b, ",\"draw_ms\":");
        put_u(&b, s->draw_ms);
    }
    if (s->p2p_offered >= 0)
        buf_puts(&b, s->p2p_offered ? ",\"p2p_offered\":true" : ",\"p2p_offered\":false");
    if (s->sweatbox >= 0)
        buf_puts(&b, s->sweatbox ? ",\"sweatbox\":true" : ",\"sweatbox\":false");
    if (s->network[0]) {
        buf_puts(&b, ",\"network\":");
        json_put_string(&b, s->network);
    }
    if (s->language_said) {
        buf_puts(&b, ",\"language\":");
        json_put_string(&b, s->language);
    }
    if (s->wrong_password)
        buf_puts(&b, ",\"wrong_password\":true");
    buf_puts(&b, ",\"reason\":");
    json_put_string(&b, s->reason);
    buf_puts(&b, "}\n");
    if (b.err || b.len + 1u > cap) {
        buf_free(&b);
        return -1;
    }
    memcpy(out, b.p, b.len);
    out[b.len] = '\0';
    n = (int)b.len;
    buf_free(&b);
    return n;
}

int gms_parse(gms_status *s, const char *text, size_t n)
{
    json_tok t[26];
    char z[24];
    int nt, k, i;
    memset(s, 0, sizeof *s);
    s->auth = s->p2p_offered = s->sweatbox = -1;
    nt = json_parse(slice_make(text, n), t, (int)(sizeof t / sizeof t[0]));
    if (nt <= 0 || (k = json_get(t, 0, "state")) < 0 || json_string(&t[k], z, sizeof z) != 0)
        return -1;
    for (i = 1; i < (int)(sizeof STATES / sizeof STATES[0]); i++)
        if (strcmp(z, STATES[i]) == 0)
            s->state = i;
    if (s->state == GMS_NONE)
        return -1;
    if ((k = json_get(t, 0, "callsign")) >= 0)
        (void)json_string(&t[k], s->label, sizeof s->label);
    if ((k = json_get(t, 0, "auth")) >= 0 && json_string(&t[k], z, sizeof z) == 0)
        s->auth = strcmp(z, "device") == 0 ? V2_AUTH_DEVICE : strcmp(z, "password") == 0 ? V2_AUTH_PASSWORD : -1;
    if ((k = json_get(t, 0, "traffic")) >= 0) {
        int64_t v = 0;
        if (json_int(&t[k], 0, 0xFFFFFFFF, &v) == 0)
            s->traffic = (unsigned)v;
    }
    if ((k = json_get(t, 0, "draw_ms")) >= 0) {
        int64_t v = 0;
        if (json_int(&t[k], 0, 0xFFFFFFFF, &v) == 0)
            s->draw_ms = (unsigned)v;
    }
    if ((k = json_get(t, 0, "p2p_offered")) >= 0) {
        int on = 0;
        if (json_bool(&t[k], &on) == 0)
            s->p2p_offered = on;
    }
    if ((k = json_get(t, 0, "sweatbox")) >= 0) {
        int on = 0;
        if (json_bool(&t[k], &on) == 0)
            s->sweatbox = on;
    }
    if ((k = json_get(t, 0, "network")) >= 0 && json_string(&t[k], s->network, sizeof s->network) != 0)
        s->network[0] = '\0';
    if ((k = json_get(t, 0, "language")) >= 0)
        s->language_said = json_string(&t[k], s->language, sizeof s->language) == 0;
    if ((k = json_get(t, 0, "wrong_password")) >= 0)
        (void)json_bool(&t[k], &s->wrong_password);
    if ((k = json_get(t, 0, "reason")) >= 0)
        (void)json_string(&t[k], s->reason, sizeof s->reason);
    return 0;
}

int gms_cmd_parse(const char *text, size_t n)
{
    int i;
    while (n > 0 && (text[n - 1] == '\n' || text[n - 1] == '\r' || text[n - 1] == ' '))
        n--;
    for (i = 1; i < (int)(sizeof CMDS / sizeof CMDS[0]); i++)
        if (strlen(CMDS[i]) == n && memcmp(text, CMDS[i], n) == 0)
            return i;
    return GMS_CMD_NONE;
}

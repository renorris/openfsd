/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's settings directory (see settings.h). */
#include "gui/settings.h"

#include <string.h>

#include "app/keys.h"
#include "core/log.h"
#include "core/slice.h"
#include "crypto/crypto.h"
#include "crypto/keytext.h"
#include "gui/model.h"
#include "gui/update.h"
#include "net/fs.h"

void gset_defaults(gset *s)
{
    memset(s, 0, sizeof *s);
    s->p2p = V2_P2P_OFF;
    s->range_nm = 60.0;
    s->updates = 1;
    s->update_channel = -1;
}

int gset_p2p_parse(const char *z)
{
    if (strcmp(z, "off") == 0)
        return V2_P2P_OFF;
    if (strcmp(z, "group") == 0)
        return V2_P2P_GROUP;
    if (strcmp(z, "nearby") == 0)
        return V2_P2P_NEARBY;
    return -1;
}

const char *gset_p2p_name(int p2p)
{
    return p2p == V2_P2P_GROUP ? "group" : p2p == V2_P2P_NEARBY ? "nearby" : "off";
}

int gset_network_of(const char *link, char out[65])
{
    joinlink jl;
    if (joinlink_parse(slice_cstr(link), &jl) != 0)
        return -1;
    hex_encode(jl.pub, 32, out);
    out[64] = '\0';
    return 0;
}

/* Printable ASCII without spaces (labels, group codes, links). */
static int token_ok(slice v, size_t max)
{
    size_t i;
    if (v.n == 0 || v.n > max)
        return 0;
    for (i = 0; i < v.n; i++)
        if ((unsigned char)v.p[i] < 0x21 || (unsigned char)v.p[i] > 0x7e)
            return 0;
    return 1;
}

static void put_z(char *dst, size_t cap, slice v)
{
    gm_str s;
    gm_str_init(&s, dst, cap);
    gm_str_text(&s, v.p, v.n);
}

/* Split off the next space-separated word of *rest. */
static slice word(slice *rest)
{
    size_t i = 0;
    slice w;
    while (i < rest->n && rest->p[i] == ' ')
        i++;
    *rest = slice_drop(*rest, i);
    for (i = 0; i < rest->n && rest->p[i] != ' '; i++) {
    }
    w = slice_make(rest->p, i);
    *rest = slice_drop(*rest, i);
    while (rest->n > 0 && rest->p[0] == ' ')
        *rest = slice_drop(*rest, 1);
    return w;
}

static void parse_line(gset *s, slice line)
{
    slice rest = line, key = word(&rest);
    uint64_t u;
    if (key.n == 0 || key.p[0] == '#')
        return;
    if (slice_eq_cstr(key, "link")) {
        if (token_ok(rest, sizeof s->link - 1u))
            put_z(s->link, sizeof s->link, rest);
    } else if (slice_eq_cstr(key, "cid")) {
        if (slice_to_u64(rest, 10, &u) == 0 && u >= 1u && u <= 0x7fffffffu)
            s->cid = (uint32_t)u;
    } else if (slice_eq_cstr(key, "label")) {
        if (v2_label_valid(rest))
            put_z(s->label, sizeof s->label, rest);
    } else if (slice_eq_cstr(key, "name")) {
        if (rest.n < sizeof s->real_name && v2_text_valid(rest))
            put_z(s->real_name, sizeof s->real_name, rest);
    } else if (slice_eq_cstr(key, "p2p")) {
        char z[16];
        int p;
        put_z(z, sizeof z, rest);
        p = gset_p2p_parse(z);
        if (p >= 0)
            s->p2p = p;
    } else if (slice_eq_cstr(key, "p2p-group")) {
        if (token_ok(rest, V2_P2P_GROUP_MAX))
            put_z(s->p2p_group, sizeof s->p2p_group, rest);
    } else if (slice_eq_cstr(key, "view")) {
        slice a = word(&rest), b = word(&rest), c = word(&rest);
        double lat, lon, r;
        if (slice_to_double(a, &lat) == 0 && slice_to_double(b, &lon) == 0 && slice_to_double(c, &r) == 0 &&
            lat >= -89.0 && lat <= 89.0 && lon >= -180.0 && lon <= 180.0 && r >= 0.1 && r <= 12000.0) {
            s->have_view = 1;
            s->lat = lat;
            s->lon = lon;
            s->range_nm = r;
        }
    } else if (slice_eq_cstr(key, "updates")) {
        if (slice_eq_cstr(rest, "on") || slice_eq_cstr(rest, "off"))
            s->updates = slice_eq_cstr(rest, "on");
    } else if (slice_eq_cstr(key, "update-channel")) {
        char z[16];
        put_z(z, sizeof z, rest);
        if (gup_channel_parse(z) >= 0)
            s->update_channel = gup_channel_parse(z);
    } else if (slice_eq_cstr(key, "update-skip")) {
        char z[64];
        put_z(z, sizeof z, rest);
        if (gup_is_version(z))
            memcpy(s->update_skip, z, strlen(z) + 1u);
    } else if (slice_eq_cstr(key, "device")) {
        slice net = word(&rest), cid = word(&rest);
        if (net.n == 64 && slice_to_u64(cid, 10, &u) == 0 && u >= 1u && u <= 0x7fffffffu) {
            char z[65];
            put_z(z, sizeof z, net);
            gset_set_device(s, z, (uint32_t)u, 1);
        }
    }
}

int gset_parse(gset *s, const char *text, size_t n)
{
    size_t off = 0;
    if (n > GSET_MAX)
        return -1;
    while (off < n) {
        size_t e = off;
        slice line;
        while (e < n && text[e] != '\n')
            e++;
        line = slice_make(text + off, e - off);
        if (line.n > 0 && line.p[line.n - 1u] == '\r')
            line.n--;
        parse_line(s, line);
        off = e + 1u;
    }
    return 0;
}

int gset_format(const gset *s, char *out, size_t cap)
{
    gm_str t;
    size_t i;
    gm_str_init(&t, out, cap);
    gm_str_puts(&t, "# openfsd client settings (docs/client.md). No password is kept here.\n");
    if (s->link[0]) {
        gm_str_puts(&t, "link ");
        gm_str_puts(&t, s->link);
        gm_str_putc(&t, '\n');
    }
    if (s->cid) {
        gm_str_puts(&t, "cid ");
        gm_str_u64(&t, s->cid);
        gm_str_putc(&t, '\n');
    }
    if (s->label[0]) {
        gm_str_puts(&t, "label ");
        gm_str_puts(&t, s->label);
        gm_str_putc(&t, '\n');
    }
    if (s->real_name[0]) {
        gm_str_puts(&t, "name ");
        gm_str_puts(&t, s->real_name);
        gm_str_putc(&t, '\n');
    }
    gm_str_puts(&t, "p2p ");
    gm_str_puts(&t, gset_p2p_name(s->p2p));
    gm_str_putc(&t, '\n');
    if (s->p2p_group[0]) {
        gm_str_puts(&t, "p2p-group ");
        gm_str_puts(&t, s->p2p_group);
        gm_str_putc(&t, '\n');
    }
    if (s->have_view) {
        gm_str_puts(&t, "view ");
        gm_str_fixed(&t, s->lat, 5);
        gm_str_putc(&t, ' ');
        gm_str_fixed(&t, s->lon, 5);
        gm_str_putc(&t, ' ');
        gm_str_fixed(&t, s->range_nm, 2);
        gm_str_putc(&t, '\n');
    }
    if (!s->updates)
        gm_str_puts(&t, "updates off\n");
    if (s->update_channel >= 0) {
        gm_str_puts(&t, "update-channel ");
        gm_str_puts(&t, gup_channel_name(s->update_channel));
        gm_str_putc(&t, '\n');
    }
    if (s->update_skip[0]) {
        gm_str_puts(&t, "update-skip ");
        gm_str_puts(&t, s->update_skip);
        gm_str_putc(&t, '\n');
    }
    for (i = 0; i < s->ndev; i++) {
        gm_str_puts(&t, "device ");
        gm_str_puts(&t, s->dev[i].network);
        gm_str_putc(&t, ' ');
        gm_str_u64(&t, s->dev[i].cid);
        gm_str_putc(&t, '\n');
    }
    if (cap == 0 || t.n + 1u >= cap)
        return -1; /* filled up: may be cut */
    return (int)t.n;
}

int gset_device_registered(const gset *s, const char *network, uint32_t cid)
{
    size_t i;
    for (i = 0; i < s->ndev; i++)
        if (s->dev[i].cid == cid && strcmp(s->dev[i].network, network) == 0)
            return 1;
    return 0;
}

void gset_set_device(gset *s, const char *network, uint32_t cid, int registered)
{
    size_t i;
    for (i = 0; i < s->ndev; i++)
        if (s->dev[i].cid == cid && strcmp(s->dev[i].network, network) == 0)
            break;
    if (!registered) {
        if (i < s->ndev)
            s->dev[i] = s->dev[--s->ndev];
        return;
    }
    if (i < s->ndev)
        return;
    if (s->ndev == GSET_DEVICES) {
        /* the oldest goes */
        memmove(&s->dev[0], &s->dev[1], (GSET_DEVICES - 1u) * sizeof s->dev[0]);
        s->ndev--;
    }
    {
        gm_str t;
        gm_str_init(&t, s->dev[s->ndev].network, sizeof s->dev[s->ndev].network);
        gm_str_puts(&t, network);
    }
    s->dev[s->ndev].cid = cid;
    s->ndev++;
}

/* ---- the disk ----------------------------------------------------------------------- */

static int path_of(const char *dir, const char *leaf, char *out, size_t cap)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, dir);
    gm_str_putc(&s, '/'); /* Windows takes '/' too */
    gm_str_puts(&s, leaf);
    return s.n + 1u < cap ? 0 : -1;
}

int gset_load(gset *s, const char *dir)
{
    char path[1100], text[GSET_MAX];
    size_t n = 0;
    int r;
    if (path_of(dir, "client.conf", path, sizeof path) != 0)
        return -1;
    r = keys_private_read(path, text, sizeof text, &n);
    if (r == 1)
        return 0;
    if (r != 0)
        return -1;
    return gset_parse(s, text, n);
}

int gset_save(const gset *s, const char *dir)
{
    char path[1100], text[GSET_MAX];
    int n;
    if (fs_mkdir(dir) != 0 || path_of(dir, "client.conf", path, sizeof path) != 0)
        return -1;
    n = gset_format(s, text, sizeof text);
    if (n < 0)
        return -1;
    return keys_private_write(path, text, (size_t)n);
}

int gset_device_key(const char *dir, uint8_t secret[64])
{
    char path[1100];
    uint8_t pub[32];
    int created = 0;
    if (fs_mkdir(dir) != 0) {
        log_error("client: cannot create %s", dir);
        return -1;
    }
    if (path_of(dir, "device.key", path, sizeof path) != 0)
        return -1;
    if (keys_load_or_create_identity(path, pub, secret, &created) != 0)
        return -1;
    if (created)
        log_info("client: new device key in %s", path);
    return 0;
}

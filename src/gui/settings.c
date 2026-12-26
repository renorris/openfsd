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
#include "text/gui.h"

/* The name of a network without one, as clients before the languages wrote it into their files. */
#define OLD_NO_NAME "New network"

static void no_name(gset_net *n) { text_snprintf(n->title, sizeof n->title, "%s", T(gui_settings_new_network)); }

void gset_defaults(gset *s)
{
    memset(s, 0, sizeof *s);
    s->p2p = V2_P2P_OFF;
    s->range_nm = 60.0;
    s->updates = 1;
    s->update_channel = -1;
    s->sel = -1;
}

/* ---- a network's name --------------------------------------------------------------------- */

/* openfsd://HOST:port#key: the host (without an IPv6 address's brackets),
 * with_port: as the link has it, up to the key. Its length, 0 when the link
 * is not one. */
static size_t link_host(const char *link, int with_port, const char **at)
{
    joinlink jl;
    const char *h;
    if (joinlink_parse(slice_cstr(link), &jl) != 0)
        return 0;
    h = link + strlen("openfsd://");
    if (*h == '[' && !with_port) {
        *at = ++h;
        return strcspn(h, "]");
    }
    *at = h;
    return strcspn(h, with_port ? "/#" : ":/#");
}

/* The title of a network nobody has named. 0, or -1 without a (short enough)
 * host: out as it was. */
static int host_title(const char *link, char out[GSET_TITLE_MAX + 1])
{
    const char *h;
    size_t n = link_host(link, 0, &h);
    if (n == 0 || n > GSET_TITLE_MAX)
        return -1;
    memcpy(out, h, n);
    out[n] = '\0';
    return 0;
}

void gset_net_init(gset_net *n, const char *link)
{
    memset(n, 0, sizeof *n);
    n->p2p = V2_P2P_OFF;
    no_name(n);
    if (link == NULL || link[0] == '\0')
        return;
    if (strlen(link) < sizeof n->link)
        memcpy(n->link, link, strlen(link) + 1u);
    (void)host_title(link, n->title);
}

/* One UTF-8 character of valid text: its length, or 0. */
static size_t one_char(const unsigned char *p, uint32_t *cp)
{
    size_t n = p[0] < 0x80u ? 1u : p[0] < 0xe0u ? 2u : p[0] < 0xf0u ? 3u : 4u, i;
    for (i = 1; i < n; i++)
        if (p[i] == '\0')
            return 0;
    if (n > 1u && !v2_text_valid(slice_make((const char *)p, n)))
        return 0;
    *cp = n == 1u ? p[0] : p[0] & (0xffu >> (n + 1u));
    for (i = 1; i < n; i++)
        *cp = *cp << 6 | (p[i] & 0x3fu);
    return n;
}

/* Shows nothing, or turns the text around it: controls, joiners, direction
 * marks, fillers, variation selectors, tags. */
static int unseen(uint32_t c)
{
    static const uint32_t r[][2] = {{0x00, 0x1f},     {0x7f, 0x9f},     {0xad, 0xad},     {0x34f, 0x34f},
                                    {0x61c, 0x61c},   {0x115f, 0x1160}, {0x17b4, 0x17b5}, {0x180b, 0x180f},
                                    {0x200b, 0x200f}, {0x202a, 0x202e}, {0x2060, 0x206f}, {0x2800, 0x2800},
                                    {0x3164, 0x3164}, {0xfe00, 0xfe0f}, {0xfeff, 0xfeff}, {0xffa0, 0xffa0},
                                    {0xfff0, 0xfffb}, {0xe0000, 0xe0fff}};
    size_t i;
    for (i = 0; i < sizeof r / sizeof r[0]; i++)
        if (c >= r[i][0] && c <= r[i][1])
            return 1;
    return (c & 0xfffeu) == 0xfffeu;
}

static int blank(uint32_t c)
{
    return c == ' ' || (c >= 0x09u && c <= 0x0du) || c == 0x85u || c == 0xa0u || c == 0x1680u ||
           (c >= 0x2000u && c <= 0x200au) || c == 0x2028u || c == 0x2029u || c == 0x202fu || c == 0x205fu ||
           c == 0x3000u;
}

size_t gset_name_clean(const char *in, char *out, size_t cap)
{
    const unsigned char *p = (const unsigned char *)in;
    size_t n = 0, k;
    int gap = 0;
    for (; *p; p += k) {
        uint32_t c = 0;
        k = one_char(p, &c);
        if (k == 0) {
            k = 1;
        } else if (blank(c)) {
            gap = n > 0;
        } else if (!unseen(c)) {
            if (n + (size_t)gap + k + 1u > cap)
                break;
            if (gap)
                out[n++] = ' ';
            gap = 0;
            memcpy(out + n, p, k);
            n += k;
        }
    }
    if (cap > 0)
        out[n] = '\0';
    return n;
}

int gset_net_named(gset_net *n, const char *name)
{
    char z[GSET_TITLE_MAX + 1];
    if (n->own_title || gset_name_clean(name, z, sizeof z) == 0 || strcmp(z, "openfsd") == 0 ||
        strcmp(z, n->title) == 0)
        return 0;
    memcpy(n->title, z, sizeof z);
    return 1;
}

void gset_net_typed(gset_net *n, const char *title)
{
    size_t len = strlen(title);
    n->own_title = 0;
    if (len == 0) {
        if (host_title(n->link, n->title) != 0 && n->link[0])
            no_name(n);
    } else if (len <= GSET_TITLE_MAX) {
        memcpy(n->title, title, len + 1u);
        n->own_title = 1;
    }
}

void gset_net_set_link(gset_net *n, const char *link)
{
    char was[65], is[65], host[GSET_TITLE_MAX + 1];
    int moved = gset_network_of(n->link, was) == 0 && gset_network_of(link, is) == 0 && strcmp(was, is) == 0;
    int by_host = host_title(n->link, host) == 0 && strcmp(host, n->title) == 0;
    if (strlen(link) >= sizeof n->link || strcmp(n->link, link) == 0)
        return;
    memcpy(n->link, link, strlen(link) + 1u);
    if (!n->own_title && (!moved || by_host) && host_title(link, n->title) != 0)
        no_name(n);
}

static char fold(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

static int same_name(const char *a, const char *b)
{
    for (; *a && fold(*a) == fold(*b); a++, b++) {
    }
    return *a == *b;
}

void gset_net_where(const gset *s, size_t i, char out[GSET_WHERE_MAX])
{
    const char *h, *g;
    size_t j, n, m, k;
    int twin = 0, port = 0;
    out[0] = '\0';
    if (i >= s->nnet || (n = link_host(s->net[i].link, 0, &h)) == 0)
        return;
    for (j = 0; j < s->nnet; j++) {
        if (j == i || !same_name(s->net[j].title, s->net[i].title) ||
            (m = link_host(s->net[j].link, 0, &g)) == 0)
            continue;
        twin = 1;
        for (k = 0; m == n && k < n && fold(g[k]) == fold(h[k]); k++) {
        }
        port |= m == n && k == n;
    }
    if (!twin)
        return;
    if (port)
        n = link_host(s->net[i].link, 1, &h);
    if (n < GSET_WHERE_MAX) {
        memcpy(out, h, n);
        out[n] = '\0';
    } else { /* both ends of a very long one */
        memcpy(out, h, 60);
        memcpy(out + 60, "...", 3);
        memcpy(out + 63, h + n - 60, 60);
        out[123] = '\0';
    }
}

void gset_net_shown(const gset *s, size_t i, char out[GSET_TITLE_MAX + 1])
{
    char where[GSET_WHERE_MAX], host[GSET_TITLE_MAX + 1];
    const char *z;
    gm_str t;
    size_t n, w, head = 0, tail = 0;
    out[0] = '\0';
    if (i >= s->nnet)
        return;
    gset_net_where(s, i, where);
    w = strlen(where);
    if (w > 30u) { /* both ends of it */
        head = 13u;
        tail = 14u;
        w = head + 3u + tail;
    }
    for (z = s->net[i].title; *z == '-' || *z == ' '; z++) {
    }
    n = gset_name_clean(z, out, GSET_TITLE_MAX + 1u - (w > 0 ? w + 3u : 0u));
    if (n == 0) {
        if (host_title(s->net[i].link, host) == 0)
            memcpy(out, host, sizeof host);
        return;
    }
    if (w == 0)
        return;
    gm_str_init(&t, out + n, GSET_TITLE_MAX + 1u - n);
    gm_str_puts(&t, " (");
    if (tail > 0) {
        gm_str_putn(&t, where, head);
        gm_str_puts(&t, "...");
        gm_str_puts(&t, where + strlen(where) - tail);
    } else {
        gm_str_puts(&t, where);
    }
    gm_str_putc(&t, ')');
}

/* ---- the networks ------------------------------------------------------------------------- */

int gset_net_add(gset *s, const gset_net *n)
{
    if (s->nnet >= GSET_NETS)
        return -1;
    s->net[s->nnet] = *n;
    return (int)s->nnet++;
}

void gset_net_remove(gset *s, size_t i)
{
    if (i >= s->nnet)
        return;
    memmove(&s->net[i], &s->net[i + 1u], (s->nnet - i - 1u) * sizeof s->net[0]);
    s->nnet--;
    memset(&s->net[s->nnet], 0, sizeof s->net[0]);
    if (s->sel == (int)i)
        s->sel = s->nnet > 0 ? (int)(i < s->nnet ? i : s->nnet - 1u) : -1;
    else if (s->sel > (int)i)
        s->sel--;
    gset_net_select(s, s->sel);
}

void gset_net_select(gset *s, int i)
{
    const gset_net *n;
    if (i < 0 || (size_t)i >= s->nnet) {
        s->sel = -1;
        return;
    }
    s->sel = i;
    n = &s->net[i];
    memcpy(s->link, n->link, sizeof s->link);
    s->cid = n->cid;
    memcpy(s->label, n->label, sizeof s->label);
    memcpy(s->real_name, n->real_name, sizeof s->real_name);
    s->p2p = n->p2p;
    memcpy(s->p2p_group, n->p2p_group, sizeof s->p2p_group);
}

int gset_secret_account(const gset_net *n, char out[80])
{
    char net[65];
    gm_str t;
    if (n->cid == 0 || gset_network_of(n->link, net) != 0)
        return -1;
    gm_str_init(&t, out, 80);
    gm_str_puts(&t, net);
    gm_str_putc(&t, ':');
    gm_str_u64(&t, n->cid);
    return 0;
}

int gset_adapter_key(const gset *s, int client, const char *network, uint32_t cid)
{
    size_t i;
    for (i = 0; i < s->nadkey; i++)
        if (s->adkey[i].client == client && s->adkey[i].cid == cid && strcmp(s->adkey[i].network, network) == 0)
            return 1;
    return 0;
}

void gset_set_adapter_key(gset *s, int client, const char *network, uint32_t cid)
{
    if (client < 0 || client >= GAD_COUNT || strlen(network) != 64u || gset_adapter_key(s, client, network, cid))
        return;
    if (s->nadkey == GSET_ADKEYS) {
        memmove(&s->adkey[0], &s->adkey[1], (GSET_ADKEYS - 1u) * sizeof s->adkey[0]);
        s->nadkey--;
    }
    s->adkey[s->nadkey].client = client;
    memcpy(s->adkey[s->nadkey].network, network, 65u);
    s->adkey[s->nadkey].cid = cid;
    s->nadkey++;
}

void gset_migrate(gset *s)
{
    gset_net n;
    if (s->nnet > 0) {
        if (s->sel < 0 || (size_t)s->sel >= s->nnet)
            s->sel = 0;
        gset_net_select(s, s->sel);
        return;
    }
    s->sel = -1;
    if (s->link[0] == '\0')
        return;
    gset_net_init(&n, s->link);
    n.cid = s->cid;
    memcpy(n.label, s->label, sizeof n.label);
    memcpy(n.real_name, s->real_name, sizeof n.real_name);
    n.p2p = s->p2p;
    memcpy(n.p2p_group, s->p2p_group, sizeof n.p2p_group);
    s->sel = gset_net_add(s, &n);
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
    } else if (slice_eq_cstr(key, "language")) {
        if (token_ok(rest, V2_LANGUAGE_MAX))
            put_z(s->language, sizeof s->language, rest);
    } else if (slice_eq_cstr(key, "language-account")) {
        if (token_ok(rest, V2_LANGUAGE_MAX))
            put_z(s->account_language, sizeof s->account_language, rest);
    } else if (slice_eq_cstr(key, "net-selected")) {
        if (slice_to_u64(rest, 10, &u) == 0 && u >= 1u && u <= GSET_NETS)
            s->sel = (int)u - 1;
    } else if (slice_eq_cstr(key, "net")) {
        slice num = word(&rest), k = word(&rest);
        gset_net *n;
        if (slice_to_u64(num, 10, &u) != 0 || u < 1u || u > GSET_NETS)
            return;
        while (s->nnet < u) { /* net 3 before net 2: the gap fills in */
            gset_net_init(&s->net[s->nnet], NULL);
            s->net[s->nnet].own_title = -1; /* until its line says */
            s->nnet++;
        }
        n = &s->net[u - 1u];
        if (slice_eq_cstr(k, "title")) {
            if (rest.n > 0 && rest.n <= GSET_TITLE_MAX && v2_text_valid(rest))
                put_z(n->title, sizeof n->title, rest);
        } else if (slice_eq_cstr(k, "title-own")) {
            if (slice_eq_cstr(rest, "on") || slice_eq_cstr(rest, "off"))
                n->own_title = slice_eq_cstr(rest, "on");
        } else if (slice_eq_cstr(k, "link")) {
            if (token_ok(rest, sizeof n->link - 1u))
                put_z(n->link, sizeof n->link, rest);
        } else if (slice_eq_cstr(k, "cid")) {
            if (slice_to_u64(rest, 10, &u) == 0 && u >= 1u && u <= 0x7fffffffu)
                n->cid = (uint32_t)u;
        } else if (slice_eq_cstr(k, "label")) {
            if (v2_label_valid(rest))
                put_z(n->label, sizeof n->label, rest);
        } else if (slice_eq_cstr(k, "name")) {
            if (rest.n < sizeof n->real_name && v2_text_valid(rest))
                put_z(n->real_name, sizeof n->real_name, rest);
        } else if (slice_eq_cstr(k, "p2p")) {
            char z[16];
            int p;
            put_z(z, sizeof z, rest);
            p = gset_p2p_parse(z);
            if (p >= 0)
                n->p2p = p;
        } else if (slice_eq_cstr(k, "p2p-group")) {
            if (token_ok(rest, V2_P2P_GROUP_MAX))
                put_z(n->p2p_group, sizeof n->p2p_group, rest);
        } else if (slice_eq_cstr(k, "remember")) {
            if (slice_eq_cstr(rest, "on") || slice_eq_cstr(rest, "off"))
                n->remember = slice_eq_cstr(rest, "on");
        } else if (slice_eq_cstr(k, "saved")) {
            if (slice_eq_cstr(rest, "on") || slice_eq_cstr(rest, "off"))
                n->saved = slice_eq_cstr(rest, "on");
        } else if (slice_eq_cstr(k, "p2p-offered")) {
            if (slice_eq_cstr(rest, "on") || slice_eq_cstr(rest, "off"))
                n->p2p_there = slice_eq_cstr(rest, "on") ? 1 : -1;
        } else if (slice_eq_cstr(k, "sweatbox")) {
            if (slice_eq_cstr(rest, "on") || slice_eq_cstr(rest, "off"))
                n->sbx_there = slice_eq_cstr(rest, "on") ? 1 : -1;
        } else if (slice_eq_cstr(k, "signed")) {
            if (slice_eq_cstr(rest, "on") || slice_eq_cstr(rest, "off"))
                n->signed_in = slice_eq_cstr(rest, "on") ? 1 : -1;
        }
    } else if (slice_eq_cstr(key, "device")) {
        slice net = word(&rest), cid = word(&rest);
        if (net.n == 64 && slice_to_u64(cid, 10, &u) == 0 && u >= 1u && u <= 0x7fffffffu) {
            char z[65];
            put_z(z, sizeof z, net);
            gset_set_device(s, z, (uint32_t)u, 1);
        }
    } else if (slice_eq_cstr(key, "client-dir") || slice_eq_cstr(key, "adapter-key")) {
        slice id = word(&rest);
        char z[GAD_DIR_MAX];
        int c;
        put_z(z, 16u, id);
        c = gad_index(z);
        if (c < 0)
            return;
        if (slice_eq_cstr(key, "client-dir")) {
            if (rest.n == 0 || rest.n >= sizeof z)
                return;
            memcpy(z, rest.p, rest.n);
            z[rest.n] = '\0';
            (void)gad_dir_clean(gad_at((size_t)c), z, s->client_dir[c]);
        } else {
            slice net = word(&rest), cid = word(&rest);
            if (net.n == 64 && slice_to_u64(cid, 10, &u) == 0 && u >= 1u && u <= 0x7fffffffu) {
                put_z(z, 65u, net);
                gset_set_adapter_key(s, c, z, (uint32_t)u);
            }
        }
    }
}

int gset_parse(gset *s, const char *text, size_t n)
{
    size_t off = 0, i;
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
    for (i = 0; i < s->nnet; i++) {
        /* from a client that did not say: its launcher only ever used the host */
        gset_net *t = &s->net[i];
        char host[GSET_TITLE_MAX + 1];
        if (t->own_title < 0)
            t->own_title = t->title[0] != '\0' && strcmp(t->title, OLD_NO_NAME) != 0 &&
                           (host_title(t->link, host) != 0 || strcmp(host, t->title) != 0);
    }
    return 0;
}

int gset_format(const gset *s, char *out, size_t cap)
{
    gm_str t;
    size_t i;
    gm_str_init(&t, out, cap);
    gm_str_puts(&t, "# ");
    gm_str_puts(&t, T(gui_settings_header));
    gm_str_putc(&t, '\n');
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
    if (s->language[0]) {
        gm_str_puts(&t, "language ");
        gm_str_puts(&t, s->language);
        gm_str_putc(&t, '\n');
    }
    if (s->account_language[0]) {
        gm_str_puts(&t, "language-account ");
        gm_str_puts(&t, s->account_language);
        gm_str_putc(&t, '\n');
    }
    for (i = 0; i < s->nnet; i++) {
        const gset_net *n = &s->net[i];
        char head[16], z[16];
        gm_str h;
        gm_str_init(&h, head, sizeof head);
        gm_str_puts(&h, "net ");
        gm_str_u64(&h, (uint64_t)i + 1u);
        gm_str_putc(&h, ' ');
#define NET_LINE(k, v)                                                                                                 \
    do {                                                                                                               \
        gm_str_puts(&t, head);                                                                                         \
        gm_str_puts(&t, k);                                                                                            \
        gm_str_putc(&t, ' ');                                                                                          \
        gm_str_puts(&t, v);                                                                                            \
        gm_str_putc(&t, '\n');                                                                                         \
    } while (0)
        if (n->title[0]) {
            NET_LINE("title", n->title);
            NET_LINE("title-own", n->own_title ? "on" : "off");
        }
        if (n->link[0])
            NET_LINE("link", n->link);
        if (n->cid) {
            gm_str_init(&h, z, sizeof z);
            gm_str_u64(&h, n->cid);
            NET_LINE("cid", z);
        }
        if (n->real_name[0])
            NET_LINE("name", n->real_name);
        if (n->label[0])
            NET_LINE("label", n->label);
        NET_LINE("p2p", gset_p2p_name(n->p2p));
        if (n->p2p_group[0])
            NET_LINE("p2p-group", n->p2p_group);
        NET_LINE("remember", n->remember ? "on" : "off");
        if (n->saved)
            NET_LINE("saved", "on");
        if (n->signed_in)
            NET_LINE("signed", n->signed_in > 0 ? "on" : "off");
        if (n->p2p_there)
            NET_LINE("p2p-offered", n->p2p_there > 0 ? "on" : "off");
        if (n->sbx_there)
            NET_LINE("sweatbox", n->sbx_there > 0 ? "on" : "off");
#undef NET_LINE
    }
    if (s->sel >= 0 && (size_t)s->sel < s->nnet) {
        gm_str_puts(&t, "net-selected ");
        gm_str_u64(&t, (uint64_t)s->sel + 1u);
        gm_str_putc(&t, '\n');
    }
    for (i = 0; i < GAD_COUNT; i++) {
        if (s->client_dir[i][0]) {
            gm_str_puts(&t, "client-dir ");
            gm_str_puts(&t, gad_at(i)->id);
            gm_str_putc(&t, ' ');
            gm_str_puts(&t, s->client_dir[i]);
            gm_str_putc(&t, '\n');
        }
    }
    for (i = 0; i < s->nadkey; i++) {
        gm_str_puts(&t, "adapter-key ");
        gm_str_puts(&t, gad_at((size_t)s->adkey[i].client)->id);
        gm_str_putc(&t, ' ');
        gm_str_puts(&t, s->adkey[i].network);
        gm_str_putc(&t, ' ');
        gm_str_u64(&t, s->adkey[i].cid);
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
        log_error(TE(gui_log_cannot_create), dir);
        return -1;
    }
    if (path_of(dir, "device.key", path, sizeof path) != 0)
        return -1;
    if (keys_load_or_create_identity(path, pub, secret, &created) != 0)
        return -1;
    if (created)
        log_info(TE(gui_log_new_device_key), path);
    return 0;
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* See rcc.h. */
#include "rcc.h"
#include "text/xpilot.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { NODE = 22, F_ZLIB = 1, F_DIR = 2, FILE_MAX_ = 4 << 20, NODES_MAX = 4096 };

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

/* ---- inflate (RFC 1951), one bit at a time: the files are small ---------- */

typedef struct { const uint8_t *in; size_t n, at; uint32_t bits; int nbits, bad; } br;
static uint32_t get(br *b, int n)
{
    uint32_t v;
    while (b->nbits < n) {
        if (b->at >= b->n) { b->bad = 1; return 0; }
        b->bits |= (uint32_t)b->in[b->at++] << b->nbits;
        b->nbits += 8;
    }
    v = b->bits & ((1u << n) - 1);
    b->bits >>= n;
    b->nbits -= n;
    return v;
}
typedef struct { uint16_t count[16], sym[288]; } huff;
static void build(huff *h, const uint8_t *len, int n)
{
    uint16_t at[16];
    int i;
    memset(h, 0, sizeof *h);
    for (i = 0; i < n; i++) h->count[len[i]]++;
    h->count[0] = 0;
    at[0] = at[1] = 0;
    for (i = 1; i < 15; i++) at[i + 1] = (uint16_t)(at[i] + h->count[i]);
    for (i = 0; i < n; i++) if (len[i]) h->sym[at[len[i]]++] = (uint16_t)i;
}
static int decode(br *b, const huff *h)
{
    int code = 0, first = 0, index = 0, len;
    for (len = 1; len < 16; len++) {
        code |= (int)get(b, 1);
        if (code - first < h->count[len]) return h->sym[index + code - first];
        index += h->count[len];
        first = (first + h->count[len]) << 1;
        code <<= 1;
        if (b->bad) break;
    }
    b->bad = 1;
    return 0;
}
int inflate_zlib(const uint8_t *in, size_t n, uint8_t *out, size_t out_n)
{
    static const uint16_t LB[] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
    static const uint8_t LX[] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
    static const uint16_t DB[] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
    static const uint8_t DX[] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
    static const uint8_t ORDER[] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
    br b;
    size_t o = 0;
    int last = 0;
    memset(&b, 0, sizeof b);
    if (n < 2 || (in[0] & 15) != 8 || (in[1] & 32)) return -1;
    b.in = in;
    b.n = n;
    b.at = 2;
    while (!last && !b.bad) {
        int type;
        last = (int)get(&b, 1);
        type = (int)get(&b, 2);
        if (type == 0) {
            size_t k;
            b.bits = 0;
            b.nbits = 0;
            if (b.at + 4 > n) return -1;
            k = in[b.at] | (size_t)in[b.at + 1] << 8;
            b.at += 4;
            if (k > n - b.at || k > out_n - o) return -1;
            memcpy(out + o, in + b.at, k);
            b.at += k;
            o += k;
        } else if (type < 3) {
            uint8_t len[320];
            huff lit, dist;
            int nl = 288, nd = 30, i;
            if (type == 1) {
                for (i = 0; i < 288; i++) len[i] = (uint8_t)(i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8);
                for (i = 0; i < 30; i++) len[288 + i] = 5;
            } else {
                huff cl;
                uint8_t c[19] = {0};
                int nc;
                nl = (int)get(&b, 5) + 257;
                nd = (int)get(&b, 5) + 1;
                nc = (int)get(&b, 4) + 4;
                if (nl > 286 || nd > 30) return -1;
                for (i = 0; i < nc; i++) c[ORDER[i]] = (uint8_t)get(&b, 3);
                build(&cl, c, 19);
                for (i = 0; i < nl + nd && !b.bad;) {
                    int s = decode(&b, &cl), v = 0, rep;
                    if (s < 16) { len[i++] = (uint8_t)s; continue; }
                    if (s == 16) { if (i == 0) return -1; v = len[i - 1]; rep = 3 + (int)get(&b, 2); }
                    else rep = s == 17 ? 3 + (int)get(&b, 3) : 11 + (int)get(&b, 7);
                    if (i + rep > nl + nd) return -1;
                    while (rep-- > 0) len[i++] = (uint8_t)v;
                }
            }
            build(&lit, len, nl);
            build(&dist, len + nl, nd);
            while (!b.bad) {
                int s = decode(&b, &lit);
                size_t k, d;
                if (b.bad || s == 256) break;
                if (s < 256) { if (o >= out_n) return -1; out[o++] = (uint8_t)s; continue; }
                s -= 257;
                if (s > 28) return -1;
                k = LB[s] + get(&b, LX[s]);
                s = decode(&b, &dist);
                if (s > 29) return -1;
                d = DB[s] + get(&b, DX[s]);
                if (d > o || k > out_n - o) return -1;
                while (k-- > 0) { out[o] = out[o - d]; o++; }
            }
        } else
            return -1;
    }
    return !b.bad && o == out_n ? 0 : -1;
}

/* ---- the table ----------------------------------------------------------- */

static int name_is(const rcc *r, uint32_t node, const char *s, size_t n)
{
    const uint8_t *p = r->names + be32(r->tree + node * NODE);
    size_t i;
    if (be16(p) != n) return 0;
    for (i = 0; i < n; i++) if (be16(p + 6 + 2 * i) != (uint8_t)s[i]) return 0;
    return 1;
}
int rcc_find(const rcc *r, const char *path)
{
    uint32_t node = 0;
    while (*path) {
        const uint8_t *t = r->tree + node * NODE;
        size_t n = strcspn(path, "/");
        uint32_t i, count, first;
        if (!(be16(t + 4) & F_DIR)) return -1;
        count = be32(t + 6);
        first = be32(t + 10);
        for (i = 0; i < count; i++) if (name_is(r, first + i, path, n)) break;
        if (i == count) return -1;
        node = first + i;
        path += n;
        if (*path == '/') path++;
    }
    return be16(r->tree + node * NODE + 4) & F_DIR ? -1 : (int)node;
}
size_t rcc_nodes(const rcc *r)
{
    size_t n = 1, i;
    for (i = 0; i < n && n < NODES_MAX; i++) {
        const uint8_t *t = r->tree + i * NODE;
        if ((be16(t + 4) & F_DIR) && be32(t + 6) > 0 && (size_t)be32(t + 10) + be32(t + 6) > n)
            n = (size_t)be32(t + 10) + be32(t + 6);
    }
    return n;
}
size_t rcc_data_size(const rcc *r)
{
    size_t n = rcc_nodes(r), i, max = 0;
    for (i = 0; i < n; i++) {
        const uint8_t *t = r->tree + i * NODE;
        size_t at = be32(t + 10);
        if (be16(t + 4) & F_DIR) continue;
        at += 4 + (size_t)be32(r->data + at);
        if (at > max) max = at;
    }
    return max;
}
int rcc_read(const rcc *r, int node, buf *out)
{
    const uint8_t *t = r->tree + (size_t)node * NODE, *d = r->data + be32(t + 10);
    uint32_t flags = be16(t + 4), n = be32(d);
    d += 4;
    if (flags == 0) {
        buf_put(out, d, n);
        return out->err ? -1 : 0;
    }
    if (flags != F_ZLIB || n < 4 || be32(d) > FILE_MAX_ || buf_reserve(out, be32(d)) != 0) return -1;
    if (inflate_zlib(d + 4, n - 4, (uint8_t *)out->p + out->len, be32(d)) != 0) return -1;
    out->len += be32(d);
    return 0;
}

/* ---- edits --------------------------------------------------------------- */

static const char *find(const char *p, size_t n, const char *s)
{
    size_t k = strlen(s), i;
    if (k == 0 || k > n) return NULL;
    for (i = 0; i + k <= n; i++) if (p[i] == s[0] && memcmp(p + i, s, k) == 0) return p + i;
    return NULL;
}
/* For a string literal: quotes and backslashes escaped, no control characters, everything above ASCII as \uXXXX. */
static void put_literal(buf *b, const char *s, int left)
{
    const uint8_t *p = (const uint8_t *)s;
    char hex[16];
    while (*p && left-- > 0) {
        uint32_t c = *p++;
        int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
        if (c >= 0x80) {
            if (more == 0) continue;
            c &= 0x3fu >> more;
            for (; more > 0 && (*p & 0xc0) == 0x80; more--) c = c << 6 | (*p++ & 0x3f);
            if (more > 0) continue;
            if (c >= 0x10000) {
                c -= 0x10000;
                (void)snprintf(hex, sizeof hex, "\\u%04x\\u%04x", 0xd800 + (c >> 10), 0xdc00 + (c & 0x3ff));
            } else
                (void)snprintf(hex, sizeof hex, "\\u%04x", c);
            buf_puts(b, hex);
        } else if (c == '"' || c == '\\') {
            buf_putc(b, '\\');
            buf_putc(b, (char)c);
        } else if (c >= 0x20 && c != 0x7f)
            buf_putc(b, (char)c);
    }
}
static size_t put_word(buf *b, const char *s) /* the length of its mark; 0: none is here */
{
    size_t i, n;
    for (i = 0; i < UI_NWORDS; i++) {
        n = strlen(UI_WORDS[i].mark);
        if (strncmp(s, UI_WORDS[i].mark, n) == 0) {
            put_literal(b, text_get(text_lang_now, UI_WORDS[i].text), 4096);
            return n;
        }
    }
    return 0;
}
static void put_text(buf *b, const char *s, const ui_names *who)
{
    enum { NAME_MAX_ = 48 };
    while (*s) {
        size_t n = *s == '@' ? put_word(b, s) : 0;
        if (n > 0) s += n;
        else if (strncmp(s, "@NET@", 5) == 0) { put_literal(b, who->network, NAME_MAX_); s += 5; }
        else if (strncmp(s, "@NAME@", 6) == 0) { put_literal(b, who->name, NAME_MAX_); s += 6; }
        else if (strncmp(s, "@CID@", 5) == 0) { put_literal(b, who->cid, NAME_MAX_); s += 5; }
        else buf_putc(b, *s++);
    }
}
static int edit(buf *f, const ui_edit *e, const ui_names *who)
{
    const char *at = f->p ? find(f->p, f->len, e->scope) : NULL, *a = e->scope;
    size_t from, to;
    buf out;
    if (at == NULL || find(at + 1, f->len - (size_t)(at + 1 - f->p), e->scope) != NULL) return -1;
    if (e->anchor != NULL) {
        at += strlen(e->scope);
        a = e->anchor;
        at = find(at, f->len - (size_t)(at - f->p), a);
        if (at == NULL) return -1;
    }
    from = (size_t)(at - f->p);
    to = from + strlen(a);
    if (e->op == ED_AFTER) from = to;
    if (e->op == ED_BEFORE) to = from;
    buf_init(&out, FILE_MAX_);
    buf_put(&out, f->p, from);
    put_text(&out, e->text, who);
    buf_put(&out, f->p + to, f->len - to);
    if (out.err) { buf_free(&out); return -1; }
    buf_free(f);
    *f = out;
    return 0;
}

int ui_patch(const rcc *r, const ui_edit *e, size_t n, const ui_names *who, uint8_t **tree, uint8_t **data,
             char *err, size_t err_cap)
{
    size_t tn = rcc_nodes(r) * NODE, dn = rcc_data_size(r), i, k;
    uint8_t *t = malloc(tn);
    buf d;
    buf_init(&d, dn + FILE_MAX_);
    if (t == NULL || tn >= (size_t)NODES_MAX * NODE) goto fail;
    memcpy(t, r->tree, tn);
    buf_put(&d, r->data, dn);
    for (i = 0; i < n; i++) {
        uint8_t len[4];
        buf f;
        int node;
        for (k = 0; k < i; k++) if (strcmp(e[k].file, e[i].file) == 0) break;
        if (k < i) continue; /* the file is done */
        node = rcc_find(r, e[i].file);
        buf_init(&f, FILE_MAX_);
        if (node < 0 || rcc_read(r, node, &f) != 0) {
            text_snprintf(err, err_cap, TE(xpilot_log_screen_unreadable), e[i].file);
            buf_free(&f);
            goto done;
        }
        for (k = i; k < n; k++)
            if (strcmp(e[k].file, e[i].file) == 0 && edit(&f, &e[k], who) != 0) {
                text_snprintf(err, err_cap, TE(xpilot_log_screen_edit), (unsigned)k, e[k].file);
                buf_free(&f);
                goto done;
            }
        wr32(t + (size_t)node * NODE + 10, (uint32_t)d.len);
        t[(size_t)node * NODE + 4] = t[(size_t)node * NODE + 5] = 0;
        wr32(len, (uint32_t)f.len);
        buf_put(&d, len, 4);
        buf_put(&d, f.p, f.len);
        buf_free(&f);
    }
    if (d.err) goto fail;
    *tree = t;
    *data = (uint8_t *)d.p;
    return 0;
fail:
    text_snprintf(err, err_cap, TE(xpilot_log_no_memory));
done:
    free(t);
    buf_free(&d);
    return -1;
}

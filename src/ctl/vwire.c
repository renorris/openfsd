/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice between edges on the wire: see vwire.h. */
#include "ctl/vwire.h"

#include <string.h>

#include "ctl/wire.h"

#define HEIGHT_CM 15240 /* 500 ft */

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

void vw_head_put(uint8_t out[VW_HEAD], uint32_t inc, uint16_t number)
{
    put32(out, inc);
    out[4] = (uint8_t)(number >> 8);
    out[5] = (uint8_t)number;
}

int vw_head_get(const uint8_t *p, size_t n, uint32_t *inc, uint16_t *number)
{
    if (n < VW_HEAD)
        return -1;
    *inc = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    *number = (uint16_t)(p[4] << 8 | p[5]);
    return 0;
}

void vw_rec_put(uint8_t out[VW_REC], unsigned kind, uint16_t tx, size_t len)
{
    out[0] = (uint8_t)(kind << 6 | (unsigned)(len >> 8 & 0x3fu));
    out[1] = (uint8_t)len;
    out[2] = (uint8_t)(tx >> 8);
    out[3] = (uint8_t)tx;
}

int vw_rec_get(const uint8_t *p, size_t n, size_t *pos, vw_rec *r)
{
    const uint8_t *q;
    if (*pos == n)
        return 0;
    if (n - *pos < VW_REC)
        return -1;
    q = p + *pos;
    r->kind = (unsigned)q[0] >> 6;
    r->n = (size_t)(q[0] & 0x3fu) << 8 | q[1];
    r->tx = (uint16_t)(q[2] << 8 | q[3]);
    r->body = q + VW_REC;
    if (r->n > n - *pos - VW_REC)
        return -1;
    *pos += VW_REC + r->n;
    return 1;
}

/* Writes into the caller's buffer; too little room leaves len > cap. */
typedef struct {
    uint8_t *p;
    size_t len, cap;
} room_buf;

static void put_fix(room_buf *b, const void *p, size_t n)
{
    if (n > 0 && b->len + n <= b->cap)
        memcpy(b->p + b->len, p, n);
    b->len += n;
}

static void put_u8(room_buf *b, unsigned v)
{
    uint8_t c = (uint8_t)v;
    put_fix(b, &c, 1);
}

static void put_u32(room_buf *b, uint32_t v)
{
    uint8_t c[4];
    put32(c, v);
    put_fix(b, c, 4);
}

static void put_radios(room_buf *b, const v2srv_voice_radio *r, size_t n)
{
    v2srv_voice_place at[VW_PLACES];
    uint64_t mask[VW_RADIOS];
    uint8_t slot[4u * VW_PLACES]; /* of at, + 1, by a hash of the place */
    size_t nat = 0, i, k, j;
    n = n > VW_RADIOS ? VW_RADIOS : n;
    memset(mask, 0, sizeof mask);
    memset(slot, 0, sizeof slot);
    for (i = 0; i < n; i++) {
        if (i > 0 && r[i].place == r[i - 1u].place && r[i].nplaces == r[i - 1u].nplaces) {
            mask[i] = mask[i - 1u];
            continue;
        }
        for (k = 0; k < r[i].nplaces; k++) {
            const v2srv_voice_place *q = &r[i].place[k];
            size_t h = (size_t)((q->lat * 0x9e3779b1u ^ q->lon * 0x85ebca77u ^ (uint32_t)q->alt_cm * 0xc2b2ae3du) >> 24);
            for (; (j = slot[h]) != 0; h = (h + 1u) % sizeof slot)
                if (at[j - 1u].lat == q->lat && at[j - 1u].lon == q->lon && at[j - 1u].alt_cm == q->alt_cm)
                    break;
            if (j == 0) {
                if (nat == VW_PLACES)
                    continue;
                at[nat++] = *q;
                slot[h] = (uint8_t)(j = nat);
            }
            mask[i] |= (uint64_t)1u << (j - 1u);
        }
    }
    put_u8(b, (unsigned)nat);
    for (j = 0; j < nat; j++) {
        put_u32(b, at[j].lat);
        put_u32(b, at[j].lon);
        put_u32(b, (uint32_t)at[j].alt_cm);
    }
    put_u8(b, (unsigned)n);
    for (i = 0; i < n; i++) {
        put_u8(b, r[i].freq_khz >> 16);
        put_u8(b, r[i].freq_khz >> 8);
        put_u8(b, r[i].freq_khz);
        put_u8(b, (r[i].flags & (V2SRV_VOICE_RX | V2SRV_VOICE_TX)) | (r[i].ground ? 4u : 0u));
        put_u8(b, r[i].group);
        put_u32(b, (uint32_t)(mask[i] >> 32));
        put_u32(b, (uint32_t)mask[i]);
    }
}

size_t vw_radios_put(uint8_t *to, size_t cap, const v2srv_voice_radio *r, size_t n)
{
    room_buf b = {to, 0, cap};
    put_radios(&b, r, n);
    return b.len <= cap ? b.len : 0;
}

size_t vw_info_put(uint8_t *to, size_t cap, const v2srv_voice_tx *t)
{
    size_t l = t->label != NULL ? strlen(t->label) : 0;
    room_buf b = {to, 0, cap};
    l = l > V2_LABEL_MAX ? V2_LABEL_MAX : l;
    put_u32(&b, (uint32_t)(t->session >> 32));
    put_u32(&b, (uint32_t)t->session);
    put_u8(&b, t->recording ? VW_F_RECORDING : 0u);
    put_u8(&b, t->kind);
    put_u8(&b, (unsigned)l);
    put_fix(&b, t->label, l);
    put_radios(&b, t->radio, t->nradios);
    return b.len <= cap ? b.len : 0;
}

static int get_table(cr *r, vw_table *t)
{
    size_t i;
    t->nplaces = cr_u8(r);
    if (r->err || t->nplaces > VW_PLACES)
        return -1;
    for (i = 0; i < t->nplaces; i++) {
        t->place[i].lat = cr_u32(r);
        t->place[i].lon = cr_u32(r);
        t->place[i].alt_cm = (int32_t)cr_u32(r);
    }
    t->nradios = cr_u8(r);
    if (r->err || t->nradios > VW_RADIOS)
        return -1;
    for (i = 0; i < t->nradios; i++) {
        vw_radio *a = &t->radio[i];
        unsigned f;
        a->freq_khz = (uint32_t)cr_u8(r) << 16;
        a->freq_khz |= cr_u16(r);
        f = cr_u8(r);
        a->flags = (uint8_t)(f & (V2SRV_VOICE_RX | V2SRV_VOICE_TX));
        a->ground = (f & 4u) != 0;
        a->group = (uint8_t)cr_u8(r);
        a->at = cr_u64(r);
        if (r->err || a->freq_khz == 0 || (t->nplaces < VW_PLACES && a->at >> t->nplaces != 0))
            return -1;
    }
    return 0;
}

static int get_radios(cr *r, vw_room *to, size_t *n)
{
    vw_table t;
    size_t i, k, j, used = 0;
    if (get_table(r, &t) != 0)
        return -1;
    *n = t.nradios;
    for (i = 0; i < t.nradios; i++) {
        v2srv_voice_radio *a = &to->radio[i];
        memset(a, 0, sizeof *a);
        a->freq_khz = t.radio[i].freq_khz;
        a->flags = t.radio[i].flags;
        a->ground = t.radio[i].ground;
        a->group = t.radio[i].group;
        for (j = 0; j < i && t.radio[j].at != t.radio[i].at; j++) {
        }
        if (j < i) {
            a->place = to->radio[j].place;
            a->nplaces = to->radio[j].nplaces;
            continue;
        }
        a->place = &to->place[used];
        for (k = 0; k < t.nplaces; k++)
            if (t.radio[i].at >> k & 1u)
                to->place[used++] = t.place[k];
        a->nplaces = (uint8_t)(&to->place[used] - a->place);
    }
    return 0;
}

int vw_radios_table(const uint8_t *p, size_t len, vw_table *t)
{
    cr r;
    cr_init(&r, p, len);
    return get_table(&r, t);
}

int vw_info_table(const uint8_t *p, size_t len, vw_table *t)
{
    cr r;
    char label[V2_LABEL_MAX];
    size_t l;
    cr_init(&r, p, len);
    (void)cr_u64(&r);
    (void)cr_u16(&r);
    l = cr_u8(&r);
    if (r.err || l > V2_LABEL_MAX)
        return -1;
    if (l > 0)
        cr_fix(&r, label, l);
    return r.err ? -1 : get_table(&r, t);
}

int vw_radios_get(const uint8_t *p, size_t len, vw_room *to, size_t *n)
{
    cr r;
    cr_init(&r, p, len);
    return get_radios(&r, to, n);
}

int vw_info_get(const uint8_t *p, size_t len, vw_room *to, v2srv_voice_tx *t)
{
    cr r;
    size_t l, n = 0;
    cr_init(&r, p, len);
    memset(t, 0, sizeof *t);
    t->session = cr_u64(&r);
    t->recording = (cr_u8(&r) & VW_F_RECORDING) != 0;
    t->kind = (uint8_t)cr_u8(&r);
    l = cr_u8(&r);
    if (r.err || l > V2_LABEL_MAX)
        return -1;
    memset(to->label, 0, sizeof to->label);
    if (l > 0)
        cr_fix(&r, to->label, l);
    if (r.err || get_radios(&r, to, &n) != 0 || n == 0 || t->session == 0 || memchr(to->label, 0, l) != NULL)
        return -1;
    t->label = l > 0 ? to->label : NULL;
    t->nradios = (uint8_t)n;
    t->radio = to->radio;
    return 0;
}

void vw_cell_put(uint8_t out[VW_CELL], const vw_cell *c)
{
    out[0] = (uint8_t)(c->khz >> 16);
    out[1] = (uint8_t)(c->khz >> 8);
    out[2] = (uint8_t)c->khz;
    out[3] = c->lat;
    out[4] = c->lon;
    out[5] = c->height;
}

void vw_cell_get(const uint8_t p[VW_CELL], vw_cell *c)
{
    c->khz = (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
    c->lat = p[3];
    c->lon = p[4];
    c->height = p[5];
}

uint8_t vw_height(int32_t alt_cm)
{
    static const uint8_t step[] = {1, 2, 4, 6, 8, 12, 16, 24, 32, 48, 64, 80, 100, 130, 170, 220};
    size_t i;
    for (i = 0; i < sizeof step; i++)
        if (alt_cm <= (int32_t)step[i] * HEIGHT_CM)
            return step[i];
    return 255;
}

int32_t vw_height_cm(uint8_t h) { return (int32_t)h * HEIGHT_CM; }

void vw_mute_put(uint8_t out[VW_MUTE], const vw_mute *m)
{
    put32(out, m->cid);
    put32(out + 4, m->version);
    out[8] = (uint8_t)(m->by >> 8);
    out[9] = (uint8_t)m->by;
    put32(out + 10, m->left_s);
    put32(out + 14, m->keep_s);
}

void vw_mute_get(const uint8_t p[VW_MUTE], vw_mute *m)
{
    cr r;
    cr_init(&r, p, VW_MUTE);
    m->cid = cr_u32(&r);
    m->version = cr_u32(&r);
    m->by = (uint16_t)cr_u16(&r);
    m->left_s = cr_u32(&r);
    m->keep_s = cr_u32(&r);
}

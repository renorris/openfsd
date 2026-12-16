/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* STATE and DEMAND bodies, baselines, latest-state reliability (state.h). */
#include "v2/state.h"

#include <string.h>

/* ---- byte writer (bounded, sticky) --------------------------------------------- */

typedef struct {
    uint8_t *p;
    size_t cap, len;
    int err;
} wr;

static void put8(wr *w, uint32_t v)
{
    if (w->len >= w->cap) {
        w->err = 1;
        return;
    }
    w->p[w->len++] = (uint8_t)(v & 0xffu);
}

static void put16(wr *w, uint32_t v)
{
    put8(w, v);
    put8(w, v >> 8);
}

static void put24(wr *w, uint32_t v)
{
    put16(w, v);
    put8(w, v >> 16);
}

static void put32(wr *w, uint32_t v)
{
    put16(w, v);
    put16(w, v >> 16);
}

static void putv(wr *w, uint32_t v)
{
    while (v >= 0x80u) {
        put8(w, (v & 0x7fu) | 0x80u);
        v >>= 7;
    }
    put8(w, v);
}

static uint32_t zz(int32_t v) { return v < 0 ? ((~(uint32_t)v) << 1) | 1u : (uint32_t)v << 1; }

static void putz(wr *w, int32_t v) { putv(w, zz(v)); }

/* ---- byte reader (bounded) ----------------------------------------------------- */

typedef struct {
    const uint8_t *p;
    size_t n, pos;
    int err;
} rd;

static uint32_t get8(rd *r)
{
    if (r->pos >= r->n) {
        r->err = 1;
        return 0;
    }
    return r->p[r->pos++];
}

static uint32_t get16(rd *r)
{
    uint32_t lo = get8(r);
    return lo | get8(r) << 8;
}

static uint32_t get32(rd *r)
{
    uint32_t lo = get16(r);
    return lo | get16(r) << 16;
}

/* Unsigned LEB128, at most 5 bytes, value < 2^32, minimal (no trailing zero
 * groups), so every value has exactly one encoding. */
static uint32_t getv(rd *r)
{
    uint64_t v = 0;
    unsigned i;
    for (i = 0; i < 5u; i++) {
        uint32_t b = get8(r);
        if (r->err)
            return 0;
        v |= (uint64_t)(b & 0x7fu) << (7u * i);
        if ((b & 0x80u) == 0) {
            if ((b == 0 && i > 0) || v > 0xffffffffu)
                break;
            return (uint32_t)v;
        }
    }
    r->err = 1;
    return 0;
}

static int32_t getz(rd *r)
{
    uint32_t u = getv(r);
    if (u & 1u)
        return -(int32_t)(u >> 1) - 1;
    return (int32_t)(u >> 1);
}

/* ---- shared pieces ---------------------------------------------------------------- */

static void put_disc(wr *w, const v2_discrete *d)
{
    put8(w, d->lights);
    put8(w, d->config);
    put8(w, d->flaps);
    put8(w, d->engines);
    put16(w, (uint32_t)d->xpdr_code | (uint32_t)d->xpdr_mode << 12);
}

static int get_disc(rd *r, v2_discrete *d)
{
    uint32_t x;
    d->lights = (uint8_t)get8(r);
    d->config = (uint8_t)get8(r);
    d->flaps = (uint8_t)get8(r);
    d->engines = (uint8_t)get8(r);
    x = get16(r);
    d->xpdr_code = (uint16_t)(x & 0xfffu);
    d->xpdr_mode = (uint8_t)((x >> 12) & 3u);
    if (r->err || (x & 0xc000u) != 0 || (d->config & ~V2_CFG_ALL) != 0 || d->flaps > V2_FLAPS_MAX ||
        d->xpdr_mode > V2_XPDR_MODE_MAX)
        return -1;
    return 0;
}

static int fits16(int32_t v) { return v >= -32768 && v <= 32767; }

static int16_t to16(int32_t v) { return (int16_t)v; } /* callers check fits16 */

static uint8_t rec_hdr(const v2_motion *m, int delta, int disc)
{
    uint32_t h = (uint32_t)(m->kind & V2_REC_KIND_MASK);
    if (delta)
        h |= V2_REC_DELTA;
    if (disc)
        h |= V2_REC_DISCRETE;
    if (m->flags & V2_MF_ON_GROUND)
        h |= V2_REC_ON_GROUND;
    if (m->flags & V2_MF_PAUSED)
        h |= V2_REC_PAUSED;
    if (m->flags & V2_MF_TELEPORT)
        h |= V2_REC_TELEPORT;
    return (uint8_t)h;
}

/* ---- STATE: writing ------------------------------------------------------------- */

void v2_state_begin(v2_state_writer *w, uint8_t *p, size_t cap, uint32_t tref)
{
    w->p = p;
    w->cap = cap;
    w->len = 0;
    w->count = 0;
    w->err = cap < V2_STATE_HEADER;
    if (!w->err) {
        p[0] = (uint8_t)(tref & 0xffu);
        p[1] = (uint8_t)((tref >> 8) & 0xffu);
        p[2] = (uint8_t)((tref >> 16) & 0xffu);
        p[3] = (uint8_t)((tref >> 24) & 0xffu);
        p[4] = 0;
        w->len = V2_STATE_HEADER;
    }
}

static uint32_t writer_tref(const v2_state_writer *w)
{
    return (uint32_t)w->p[0] | (uint32_t)w->p[1] << 8 | (uint32_t)w->p[2] << 16 | (uint32_t)w->p[3] << 24;
}

/* Copy a finished record in if it fits. */
static int commit_rec(v2_state_writer *w, const wr *rec)
{
    if (rec->err || w->err || w->count >= V2_STATE_MAX_RECORDS || rec->len > w->cap - w->len)
        return -1;
    memcpy(w->p + w->len, rec->p, rec->len);
    w->len += rec->len;
    w->count++;
    w->p[4] = (uint8_t)w->count;
    return 0;
}

static void rec_start(wr *r, uint8_t *scratch, uint32_t handle, const v2_motion *m,
                      int delta, int disc)
{
    r->p = scratch;
    r->cap = V2_STATE_RECORD_MAX;
    r->len = 0;
    r->err = 0;
    putv(r, handle);
    put8(r, rec_hdr(m, delta, disc));
    put16(r, m->seq);
}

int v2_state_put_full(v2_state_writer *w, uint32_t handle, const v2_motion *m, int with_discrete)
{
    uint8_t scratch[V2_STATE_RECORD_MAX];
    wr r;
    int ground = (m->flags & V2_MF_ON_GROUND) != 0;
    if (w->err || handle > V2_HANDLE_MAX || !v2_motion_valid(m))
        return -1;
    rec_start(&r, scratch, handle, m, 0, with_discrete);
    putz(&r, v2_time_diff(m->t0, writer_tref(w)));
    put32(&r, m->lat);
    put32(&r, m->lon);
    put24(&r, (uint32_t)m->alt);
    put16(&r, m->hdg);
    putz(&r, m->pitch);
    putz(&r, m->bank);
    if (m->kind >= V2_MODEL_LINEAR) {
        putz(&r, m->vn);
        putz(&r, m->ve);
        if (!ground)
            putz(&r, m->vu);
    }
    if (m->kind >= V2_MODEL_TURN)
        putz(&r, m->yaw_rate);
    if (m->kind == V2_MODEL_FULL) {
        putz(&r, m->acc_along);
        if (!ground)
            putz(&r, m->acc_vert);
        putz(&r, m->roll_rate);
        putz(&r, m->pitch_rate);
    }
    if (with_discrete)
        put_disc(&r, &m->disc);
    return commit_rec(w, &r);
}

/* A baseline's higher-order term (zero where its kind has none). */
static int32_t base_term(const v2_motion *b, int i)
{
    int ground = (b->flags & V2_MF_ON_GROUND) != 0;
    switch (i) {
    case V2_D_YAW: return b->kind >= V2_MODEL_TURN ? b->yaw_rate : 0;
    case V2_D_ACC_ALONG: return b->kind == V2_MODEL_FULL ? b->acc_along : 0;
    case V2_D_ACC_VERT: return b->kind == V2_MODEL_FULL && !ground ? b->acc_vert : 0;
    case V2_D_ROLL: return b->kind == V2_MODEL_FULL ? b->roll_rate : 0;
    default: return b->kind == V2_MODEL_FULL ? b->pitch_rate : 0;
    }
}

/* Mask bits a state of this kind and ground flag may carry. */
static uint32_t allowed_mask(uint32_t kind, int ground)
{
    uint32_t a = (1u << V2_D_LAT) | (1u << V2_D_LON) | (1u << V2_D_ALT) | (1u << V2_D_HDG) | (1u << V2_D_PITCH) |
                 (1u << V2_D_BANK);
    if (kind >= V2_MODEL_LINEAR)
        a |= (1u << V2_D_VN) | (1u << V2_D_VE) | (ground ? 0u : 1u << V2_D_VU);
    if (kind >= V2_MODEL_TURN)
        a |= 1u << V2_D_YAW;
    if (kind == V2_MODEL_FULL)
        a |= (1u << V2_D_ACC_ALONG) | (ground ? 0u : 1u << V2_D_ACC_VERT) | (1u << V2_D_ROLL) |
             (1u << V2_D_PITCH_RATE);
    return a;
}

int v2_state_put_delta(v2_state_writer *w, uint32_t handle, const v2_motion *m, const v2_motion *base,
                       int force_discrete)
{
    uint8_t scratch[V2_STATE_RECORD_MAX];
    wr r;
    v2_pose pr;
    int64_t res[V2_D_COUNT];
    uint32_t allow, mask = 0;
    int32_t back = v2_seq_diff(m->seq, base->seq);
    int i, disc = force_discrete || !v2_discrete_eq(&m->disc, &base->disc);
    int ground = (m->flags & V2_MF_ON_GROUND) != 0;

    if (w->err || handle > V2_HANDLE_MAX || !v2_motion_valid(m) || !v2_motion_valid(base))
        return -1;
    if (back < 1 || back > 255)
        return -2;
    v2_model(base, m->t0, &pr);
    memset(res, 0, sizeof res);
    res[V2_D_LAT] = (int64_t)m->lat - (int64_t)pr.lat;
    res[V2_D_LON] = v2_lon_diff(m->lon, pr.lon);
    res[V2_D_ALT] = (int64_t)m->alt - (int64_t)pr.alt;
    res[V2_D_HDG] = v2_ang16_diff(m->hdg, pr.hdg);
    res[V2_D_PITCH] = v2_ang16_diff((uint16_t)m->pitch, (uint16_t)pr.pitch);
    res[V2_D_BANK] = v2_ang16_diff((uint16_t)m->bank, (uint16_t)pr.bank);
    res[V2_D_VN] = (int64_t)m->vn - pr.vn;
    res[V2_D_VE] = (int64_t)m->ve - pr.ve;
    res[V2_D_VU] = (int64_t)m->vu - pr.vu;
    res[V2_D_YAW] = (int64_t)m->yaw_rate - base_term(base, V2_D_YAW);
    res[V2_D_ACC_ALONG] = (int64_t)m->acc_along - base_term(base, V2_D_ACC_ALONG);
    res[V2_D_ACC_VERT] = (int64_t)m->acc_vert - base_term(base, V2_D_ACC_VERT);
    res[V2_D_ROLL] = (int64_t)m->roll_rate - base_term(base, V2_D_ROLL);
    res[V2_D_PITCH_RATE] = (int64_t)m->pitch_rate - base_term(base, V2_D_PITCH_RATE);
    allow = allowed_mask(m->kind, ground);
    for (i = 0; i < V2_D_COUNT; i++) {
        if (!(allow & (1u << i)) || res[i] == 0)
            continue;
        if (res[i] < INT32_MIN || res[i] > INT32_MAX)
            return -2;
        mask |= 1u << i;
    }

    rec_start(&r, scratch, handle, m, 1, disc);
    put8(&r, (uint32_t)back);
    putz(&r, v2_time_diff(m->t0, writer_tref(w)));
    putv(&r, mask);
    for (i = 0; i < V2_D_COUNT; i++)
        if (mask & (1u << i))
            putz(&r, (int32_t)res[i]);
    if (disc)
        put_disc(&r, &m->disc);
    return commit_rec(w, &r);
}

size_t v2_state_end(v2_state_writer *w) { return w->err || w->count == 0 ? 0 : w->len; }

/* ---- STATE: reading ------------------------------------------------------------- */

int v2_state_open(v2_state_reader *r, const uint8_t *p, size_t n)
{
    if (n < V2_STATE_HEADER || p[4] == 0)
        return -1;
    r->p = p;
    r->n = n;
    r->tref = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    r->left = p[4];
    r->pos = V2_STATE_HEADER;
    return 0;
}

int v2_state_next(v2_state_reader *sr, v2_state_rec *rec)
{
    rd r;
    uint32_t hdr, kind;
    int ground;
    v2_motion *m = &rec->m;

    if (sr->left == 0)
        return sr->pos == sr->n ? 0 : -1; /* trailing bytes are malformed */
    r.p = sr->p;
    r.n = sr->n;
    r.pos = sr->pos;
    r.err = 0;
    memset(rec, 0, sizeof *rec);

    rec->handle = getv(&r);
    hdr = get8(&r);
    m->seq = (uint16_t)get16(&r);
    if (r.err || rec->handle > V2_HANDLE_MAX || (hdr & 0x80u))
        return -1;
    kind = hdr & V2_REC_KIND_MASK;
    m->kind = (uint8_t)kind;
    m->flags = (uint8_t)(((hdr & V2_REC_ON_GROUND) ? V2_MF_ON_GROUND : 0u) |
                         ((hdr & V2_REC_PAUSED) ? V2_MF_PAUSED : 0u) |
                         ((hdr & V2_REC_TELEPORT) ? V2_MF_TELEPORT : 0u));
    ground = (hdr & V2_REC_ON_GROUND) != 0;
    if ((hdr & V2_REC_PAUSED) && kind != V2_MODEL_STATIC)
        return -1;
    rec->delta = (hdr & V2_REC_DELTA) != 0;
    rec->has_disc = (hdr & V2_REC_DISCRETE) != 0;

    if (rec->delta) {
        uint32_t back = get8(&r), mask;
        int i;
        if (back == 0)
            return -1;
        rec->base_seq = (uint16_t)((m->seq - back) & 0xffffu);
        m->t0 = sr->tref + (uint32_t)getz(&r);
        mask = getv(&r);
        if (r.err || (mask & ~allowed_mask(kind, ground)) != 0)
            return -1;
        rec->mask = (uint16_t)mask;
        for (i = 0; i < V2_D_COUNT; i++) {
            if (!(mask & (1u << i)))
                continue;
            rec->res[i] = getz(&r);
            if (rec->res[i] == 0) /* a zero residual is never coded */
                return -1;
            /* angle residuals are wrapped differences: one encoding each */
            if ((i == V2_D_HDG || i == V2_D_PITCH || i == V2_D_BANK) && !fits16(rec->res[i]))
                return -1;
        }
    } else {
        int32_t pitch, bank;
        uint32_t alt;
        m->t0 = sr->tref + (uint32_t)getz(&r);
        m->lat = get32(&r);
        m->lon = get32(&r);
        alt = get16(&r);
        alt |= get8(&r) << 16;
        m->alt = (alt & 0x800000u) ? (int32_t)alt - 0x1000000 : (int32_t)alt;
        m->hdg = (uint16_t)get16(&r);
        pitch = getz(&r);
        bank = getz(&r);
        if (!fits16(pitch) || !fits16(bank))
            return -1;
        m->pitch = to16(pitch);
        m->bank = to16(bank);
        if (kind >= V2_MODEL_LINEAR) {
            m->vn = getz(&r);
            m->ve = getz(&r);
            if (!ground)
                m->vu = getz(&r);
        }
        if (kind >= V2_MODEL_TURN)
            m->yaw_rate = getz(&r);
        if (kind == V2_MODEL_FULL) {
            m->acc_along = getz(&r);
            if (!ground)
                m->acc_vert = getz(&r);
            m->roll_rate = getz(&r);
            m->pitch_rate = getz(&r);
        }
    }
    if (rec->has_disc && get_disc(&r, &m->disc) != 0)
        return -1;
    if (r.err || (!rec->delta && !v2_motion_valid(m)))
        return -1;
    sr->pos = r.pos;
    sr->left--;
    return 1;
}

int v2_state_resolve(const v2_state_rec *rec, const v2_motion *base, const v2_discrete *prev_disc, v2_motion *out)
{
    const int32_t *res = rec->res;
    v2_pose pr;
    int64_t lat, ground;
    *out = rec->m;
    if (!rec->delta) {
        if (!rec->has_disc) {
            if (prev_disc != NULL)
                out->disc = *prev_disc;
            else
                memset(&out->disc, 0, sizeof out->disc);
        }
        return v2_motion_valid(out) ? 0 : -1;
    }
    if (base == NULL || base->seq != rec->base_seq || !v2_motion_valid(base))
        return -1;
    ground = (out->flags & V2_MF_ON_GROUND) != 0;
    v2_model(base, out->t0, &pr);
    lat = (int64_t)pr.lat + res[V2_D_LAT];
    if (lat < 0 || lat > (int64_t)V2_LAT_MAX)
        return -1;
    out->lat = (uint32_t)lat;
    out->lon = pr.lon + (uint32_t)res[V2_D_LON];
    {
        int64_t alt = (int64_t)pr.alt + res[V2_D_ALT];
        if (alt < V2_ALT_MIN || alt > V2_ALT_MAX)
            return -1;
        out->alt = (int32_t)alt;
    }
    out->hdg = (uint16_t)((pr.hdg + (uint32_t)res[V2_D_HDG]) & 0xffffu);
    {
        uint32_t p = ((uint32_t)(uint16_t)pr.pitch + (uint32_t)res[V2_D_PITCH]) & 0xffffu;
        uint32_t b = ((uint32_t)(uint16_t)pr.bank + (uint32_t)res[V2_D_BANK]) & 0xffffu;
        out->pitch = (int16_t)(p >= 0x8000u ? (int32_t)p - 65536 : (int32_t)p);
        out->bank = (int16_t)(b >= 0x8000u ? (int32_t)b - 65536 : (int32_t)b);
    }
    out->vn = out->ve = out->vu = out->yaw_rate = 0;
    out->acc_along = out->acc_vert = out->roll_rate = out->pitch_rate = 0;
    /* The terms of the new kind: predicted value (velocity) or the baseline's
     * (higher-order terms), plus the residual. Range checks follow in
     * v2_motion_valid; int64 sums cannot overflow. */
    {
        int64_t v[V2_D_COUNT];
        int i;
        uint32_t allow = allowed_mask(out->kind, (int)ground);
        v[V2_D_VN] = (int64_t)pr.vn + res[V2_D_VN];
        v[V2_D_VE] = (int64_t)pr.ve + res[V2_D_VE];
        v[V2_D_VU] = (int64_t)pr.vu + res[V2_D_VU];
        for (i = V2_D_YAW; i < V2_D_COUNT; i++)
            v[i] = (int64_t)base_term(base, i) + res[i];
        for (i = V2_D_VN; i < V2_D_COUNT; i++) {
            if (!(allow & (1u << i)))
                v[i] = 0;
            if (v[i] < INT32_MIN || v[i] > INT32_MAX)
                return -1;
        }
        out->vn = (int32_t)v[V2_D_VN];
        out->ve = (int32_t)v[V2_D_VE];
        out->vu = (int32_t)v[V2_D_VU];
        out->yaw_rate = (int32_t)v[V2_D_YAW];
        out->acc_along = (int32_t)v[V2_D_ACC_ALONG];
        out->acc_vert = (int32_t)v[V2_D_ACC_VERT];
        out->roll_rate = (int32_t)v[V2_D_ROLL];
        out->pitch_rate = (int32_t)v[V2_D_PITCH_RATE];
    }
    if (!rec->has_disc)
        out->disc = base->disc;
    return v2_motion_valid(out) ? 0 : -1;
}

/* ---- DEMAND ----------------------------------------------------------------------- */

void v2_demand_begin(v2_demand_writer *w, uint8_t *p, size_t cap)
{
    w->p = p;
    w->cap = cap;
    w->len = 0;
    w->count = 0;
    w->err = cap < 1u;
    if (!w->err) {
        p[0] = 0;
        w->len = 1;
    }
}

int v2_demand_put(v2_demand_writer *w, uint32_t handle, const v2_demand *d)
{
    uint8_t scratch[V2_DEMAND_RECORD_MAX];
    wr r;
    if (w->err || handle > V2_HANDLE_MAX || !v2_demand_valid(d) || w->count >= 255u)
        return -1;
    r.p = scratch;
    r.cap = sizeof scratch;
    r.len = 0;
    r.err = 0;
    putv(&r, handle);
    put16(&r, d->seq);
    put8(&r, d->tier);
    put8(&r, d->flags);
    putv(&r, d->ceiling_mhz);
    putv(&r, d->pos_cm);
    putv(&r, d->att);
    putv(&r, d->onset_rate);
    putv(&r, d->onset_acc);
    putv(&r, d->refresh_ms);
    if (r.err || r.len > w->cap - w->len)
        return -1;
    memcpy(w->p + w->len, scratch, r.len);
    w->len += r.len;
    w->count++;
    w->p[0] = (uint8_t)w->count;
    return 0;
}

size_t v2_demand_end(v2_demand_writer *w) { return w->err || w->count == 0 ? 0 : w->len; }

int v2_demand_open(v2_demand_reader *r, const uint8_t *p, size_t n)
{
    if (n < 1u || p[0] == 0)
        return -1;
    r->p = p;
    r->n = n;
    r->pos = 1;
    r->left = p[0];
    return 0;
}

int v2_demand_next(v2_demand_reader *dr, uint32_t *handle, v2_demand *d)
{
    rd r;
    if (dr->left == 0)
        return dr->pos == dr->n ? 0 : -1;
    r.p = dr->p;
    r.n = dr->n;
    r.pos = dr->pos;
    r.err = 0;
    memset(d, 0, sizeof *d);
    *handle = getv(&r);
    d->seq = (uint16_t)get16(&r);
    d->tier = (uint8_t)get8(&r);
    d->flags = (uint8_t)get8(&r);
    d->ceiling_mhz = getv(&r);
    d->pos_cm = getv(&r);
    d->att = getv(&r);
    d->onset_rate = getv(&r);
    d->onset_acc = getv(&r);
    d->refresh_ms = getv(&r);
    if (r.err || *handle > V2_HANDLE_MAX || !v2_demand_valid(d))
        return -1;
    dr->pos = r.pos;
    dr->left--;
    return 1;
}

/* ---- baselines --------------------------------------------------------------------- */

void v2_hist_init(v2_hist *h) { memset(h, 0, sizeof *h); }

void v2_hist_put(v2_hist *h, const v2_motion *m)
{
    unsigned i;
    for (i = 0; i < h->n; i++) {
        if (h->s[i].seq == m->seq) {
            h->s[i] = *m;
            return;
        }
    }
    h->head = (uint8_t)(h->n == 0 ? 0u : (h->head + 1u) % V2_HIST_N);
    h->s[h->head] = *m;
    if (h->n < V2_HIST_N)
        h->n++;
}

const v2_motion *v2_hist_find(const v2_hist *h, uint16_t seq)
{
    unsigned i;
    for (i = 0; i < h->n; i++)
        if (h->s[i].seq == seq)
            return &h->s[i];
    return NULL;
}

const v2_motion *v2_hist_newest(const v2_hist *h) { return h->n ? &h->s[h->head] : NULL; }

/* ---- latest-state reliability ---------------------------------------------------- */

#define NO_SLOT 0xffffffffu

void v2_lsr_init(v2_lsr *l, v2_lsr_entry *ent, size_t nent, v2_lsr_rec *ring, size_t cap)
{
    l->ent = ent;
    l->nent = nent;
    l->ring = ring;
    l->cap = cap;
    l->head = l->len = 0;
    if (nent)
        memset(ent, 0, nent * sizeof *ent);
}

static v2_lsr_rec *ring_at(const v2_lsr *l, size_t i) { return &l->ring[(l->head + i) % l->cap]; }

void v2_lsr_clear(v2_lsr *l, size_t slot)
{
    size_t i;
    if (slot >= l->nent)
        return;
    memset(&l->ent[slot], 0, sizeof l->ent[slot]);
    for (i = 0; i < l->len; i++)
        if (ring_at(l, i)->slot == slot)
            ring_at(l, i)->slot = NO_SLOT;
}

int v2_lsr_new_state(v2_lsr *l, size_t slot, uint16_t seq)
{
    v2_lsr_entry *e;
    if (slot >= l->nent)
        return -1;
    e = &l->ent[slot];
    if ((e->flags & V2_LSR_HAVE_NEWEST) && v2_seq_diff(seq, e->newest) <= 0)
        return -1;
    e->newest = seq;
    e->flags = (uint8_t)((e->flags | V2_LSR_HAVE_NEWEST | V2_LSR_NEEDS_SEND) & ~V2_LSR_IN_FLIGHT);
    return 0;
}

/* The record's packet is gone: if it carried the newest, unacknowledged
 * state that has not been sent again since, it must be sent again. */
static void rec_lost(v2_lsr *l, const v2_lsr_rec *r)
{
    v2_lsr_entry *e;
    if (r->slot == NO_SLOT || r->slot >= l->nent)
        return;
    e = &l->ent[r->slot];
    if ((e->flags & V2_LSR_IN_FLIGHT) && e->newest == r->seq && e->pkt == r->pkt)
        e->flags = (uint8_t)((e->flags & ~V2_LSR_IN_FLIGHT) | V2_LSR_NEEDS_SEND);
}

static void rec_acked(v2_lsr *l, const v2_lsr_rec *r)
{
    v2_lsr_entry *e;
    if (r->slot == NO_SLOT || r->slot >= l->nent)
        return;
    e = &l->ent[r->slot];
    if (!(e->flags & V2_LSR_HAVE_ACKED) || v2_seq_diff(r->seq, e->acked) > 0) {
        e->acked = r->seq;
        e->flags |= V2_LSR_HAVE_ACKED;
    }
    if ((e->flags & V2_LSR_HAVE_NEWEST) && e->newest == r->seq)
        e->flags = (uint8_t)(e->flags & ~(V2_LSR_IN_FLIGHT | V2_LSR_NEEDS_SEND));
}

static void ring_trim(v2_lsr *l)
{
    while (l->len > 0 && l->ring[l->head].slot == NO_SLOT) {
        l->head = (l->head + 1u) % l->cap;
        l->len--;
    }
}

int v2_lsr_sent(v2_lsr *l, size_t slot, uint64_t pkt)
{
    v2_lsr_entry *e;
    v2_lsr_rec *r;
    if (slot >= l->nent || l->cap == 0)
        return -1;
    e = &l->ent[slot];
    if (!(e->flags & V2_LSR_HAVE_NEWEST) || (l->len > 0 && ring_at(l, l->len - 1u)->pkt > pkt))
        return -1;
    if (l->len == l->cap) {
        v2_lsr_rec old = l->ring[l->head];
        l->head = (l->head + 1u) % l->cap;
        l->len--;
        rec_lost(l, &old);
        ring_trim(l);
    }
    r = ring_at(l, l->len);
    r->pkt = pkt;
    r->slot = (uint32_t)slot;
    r->seq = e->newest;
    l->len++;
    e->pkt = pkt;
    e->flags = (uint8_t)((e->flags | V2_LSR_IN_FLIGHT) & ~V2_LSR_NEEDS_SEND);
    return 0;
}

/* Apply fn to every live record of packet pkt (records are in send order). */
static void for_pkt(v2_lsr *l, uint64_t pkt, void (*fn)(v2_lsr *, const v2_lsr_rec *))
{
    size_t lo = 0, hi = l->len;
    while (lo < hi) { /* first record with r->pkt >= pkt */
        size_t mid = lo + (hi - lo) / 2u;
        if (ring_at(l, mid)->pkt < pkt)
            lo = mid + 1u;
        else
            hi = mid;
    }
    for (; lo < l->len && ring_at(l, lo)->pkt == pkt; lo++) {
        v2_lsr_rec *r = ring_at(l, lo);
        fn(l, r);
        r->slot = NO_SLOT;
    }
    ring_trim(l);
}

void v2_lsr_acked(v2_lsr *l, uint64_t pkt) { for_pkt(l, pkt, rec_acked); }

void v2_lsr_lost(v2_lsr *l, uint64_t pkt) { for_pkt(l, pkt, rec_lost); }

int v2_lsr_needs_send(const v2_lsr *l, size_t slot)
{
    return slot < l->nent && (l->ent[slot].flags & V2_LSR_NEEDS_SEND) != 0;
}

int v2_lsr_acked_seq(const v2_lsr *l, size_t slot, uint16_t *seq)
{
    if (slot >= l->nent || !(l->ent[slot].flags & V2_LSR_HAVE_ACKED))
        return 0;
    *seq = l->ent[slot].acked;
    return 1;
}

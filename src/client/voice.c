/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice in the client core (docs/protocol-v2-voice.md): what the owner wants
 * (radios, sites, recordings) is kept here and told to each server the
 * session comes to; audio goes out at once and comes in through a callback.
 * No codec, no buffer: that is the owner's (src/voice/). Single thread, like
 * the rest of the client core. */
#include <stdlib.h>
#include <string.h>

#include "client/internal.h"

/* The server allows 20 messages a second and bursts of 100, of all kinds.
 * Those of voice (a knob that is turned gives many sets, a recording many
 * parts) leave most of it to the others. */
#define SAY_US 100000u
#define SAY_BURST 24u
#define FULL_US 50000u           /* the send buffer is full: again after this */

/* Whether the own datagrams get lost: counted in slots of so many, whenever
 * the user talks, over the last SLOTS of them (five to ten seconds). */
#define LOOK_US 500000u
#define TALKING_US 2000000u      /* acknowledgments of the last ones come within this */
#define SLOT_MIN 25u
#define SLOTS 10u

typedef struct {
    uint8_t *data;               /* framed as in LOOP_PUT; NULL: none */
    size_t n, sent;
    uint32_t freq_khz;
    uint8_t nsites, site[V2_MAX_SITES];
    uint8_t there;               /* this connection's server was given some of it, or of one before */
    uint8_t drop;                /* LOOP_DROP is due */
} vloop;

struct v2c_voice {
    /* wanted */
    v2c_radio radio[V2_MAX_RADIOS];
    size_t nradios;
    v2_site_set sites;
    vloop loop[V2_MAX_LOOPS];
    uint8_t gen;
    /* what this server does not have yet */
    int radios_due, sites_due;
    uint64_t said_at;            /* the time that the messages sent so far stand for */
    /* what it said */
    int state;                   /* V2_VOICE_*, -1: nothing on this connection */
    int shown;                   /* and the last one said, for while the owner is told nothing; -1: none */
    uint32_t seconds;
    uint64_t state_at;
    uint8_t max_radios;
    /* loss */
    uint64_t sent_at, look_at;
    uint64_t acked, lost;        /* the connection's counters when last looked at */
    struct { uint32_t acked, lost; } slot[SLOTS];
    unsigned at;
    uint32_t loss;               /* per mille */
    int copies;
};

int v2c_voice_new(v2c *c)
{
    c->voice = calloc(1, sizeof *c->voice);
    if (c->voice == NULL)
        return -1;
    c->voice->state = c->voice->shown = -1;
    return 0;
}

void v2c_voice_free(v2c *c)
{
    size_t i;
    if (c->voice == NULL)
        return;
    for (i = 0; i < V2_MAX_LOOPS; i++)
        free(c->voice->loop[i].data);
    free(c->voice);
    c->voice = NULL;
}

static int both_have(const v2c *c) { return c->voice != NULL && (c->cfg.caps & c->server_caps & V2_CAP_VOICE) != 0; }

int v2c_voice_on(const v2c *c) { return v2c_up(c) && both_have(c); }

/* ---- telling the server ------------------------------------------------------------ */

static void fill_radios(const struct v2c_voice *v, int pilot, v2_msg *m)
{
    size_t i, n = v->nradios;
    if (v->max_radios != 0 && n > v->max_radios)
        n = v->max_radios;
    v2_msg_init(m, V2_MSG_RADIO_SET);
    m->u.radio_set.gen = v->gen;
    m->u.radio_set.count = (uint8_t)n;
    for (i = 0; i < n; i++) {
        const v2c_radio *r = &v->radio[i];
        v2_radio *o = &m->u.radio_set.r[i];
        o->index = r->index;
        o->freq_khz = r->freq_khz;
        o->flags = r->flags;
        o->group = r->group;
        o->sites = pilot ? slice_cstr("") : slice_make((const char *)r->site, r->nsites);
    }
}

/* Something may be said now; it counts once it is. */
static int may_say(struct v2c_voice *v, uint64_t now)
{
    if (v->said_at + (uint64_t)SAY_BURST * SAY_US < now)
        v->said_at = now - (uint64_t)SAY_BURST * SAY_US;
    return v->said_at + SAY_US <= now;
}

/* LOOP_DROP, or the next part of a recording. */
static int say_loop(v2c *c, uint8_t i)
{
    vloop *l = &c->voice->loop[i];
    size_t k;
    v2_msg m;
    if (l->drop) {
        v2_msg_init(&m, V2_MSG_LOOP_DROP);
        m.u.loop_drop.loop = i;
        if (v2c_send_msg(c, &m) != 0)
            return -1;
        l->drop = l->there = 0;
        return 0;
    }
    k = l->n - l->sent < V2_LOOP_CHUNK_MAX ? l->n - l->sent : V2_LOOP_CHUNK_MAX;
    v2_msg_init(&m, V2_MSG_LOOP_PUT);
    m.u.loop_put.loop = i;
    m.u.loop_put.freq_khz = l->freq_khz;
    m.u.loop_put.sites = slice_make((const char *)l->site, l->nsites);
    m.u.loop_put.total = (uint32_t)l->n;
    m.u.loop_put.offset = (uint32_t)l->sent;
    m.u.loop_put.data = slice_make((const char *)l->data + l->sent, k);
    if (v2c_send_msg(c, &m) != 0)
        return -1;
    l->sent += k;
    l->there = 1;
    return 0;
}

/* The next thing this server does not know yet, in the order the page asks
 * for: sites, the radios on them, recordings. 1 sent, 0 it knows all of it,
 * -1 no room now. */
static int say_next(v2c *c)
{
    struct v2c_voice *v = c->voice;
    uint8_t i;
    v2_msg m;
    if (v->sites_due) {
        v2_msg_init(&m, V2_MSG_SITE_SET);
        m.u.site_set = v->sites;
        if (v2c_send_msg(c, &m) != 0)
            return -1;
        v->sites_due = 0;
        return 1;
    }
    if (v->radios_due) {
        fill_radios(v, c->cfg.role == V2_ROLE_PILOT, &m);
        if (v2c_send_msg(c, &m) != 0)
            return -1;
        v->radios_due = 0;
        return 1;
    }
    for (i = 0; i < V2_MAX_LOOPS; i++)
        if (v->loop[i].drop || (v->loop[i].data != NULL && v->loop[i].sent < v->loop[i].n))
            return say_loop(c, i) == 0 ? 1 : -1;
    return 0;
}

static int all_said(const struct v2c_voice *v)
{
    unsigned i;
    for (i = 0; i < V2_MAX_LOOPS; i++)
        if (v->loop[i].drop || (v->loop[i].data != NULL && v->loop[i].sent < v->loop[i].n))
            return 0;
    return !v->sites_due && !v->radios_due;
}

/* Tell the server what it may be told now. When to go on, UINT64_MAX: it
 * knows everything. */
static uint64_t tell(v2c *c, uint64_t now)
{
    struct v2c_voice *v = c->voice;
    if (!v2c_voice_on(c))
        return UINT64_MAX;
    if (c->cfg.role == V2_ROLE_PILOT)
        v->sites_due = 0; /* they have none */
    while (!all_said(v)) {
        if (!may_say(v, now))
            return v->said_at + SAY_US;
        if (say_next(c) < 0)
            return now + FULL_US;
        v->said_at += SAY_US;
    }
    return UINT64_MAX;
}

/* A new connection: its server knows nothing. */
void v2c_voice_reset(v2c *c)
{
    struct v2c_voice *v = c->voice;
    size_t i;
    if (v == NULL)
        return;
    v->state = -1;
    if (c->quiet_until == 0)
        v2c_voice_forget(c);
    v->max_radios = 0;
    v->radios_due = v->nradios > 0;
    v->sites_due = v->sites.count > 0;
    for (i = 0; i < V2_MAX_LOOPS; i++) {
        v->loop[i].sent = 0;
        v->loop[i].drop = v->loop[i].there = 0;
    }
    v->acked = v->lost = 0;
}

void v2c_voice_forget(v2c *c)
{
    if (c->voice != NULL) {
        c->voice->shown = -1;
        c->voice->seconds = 0;
    }
}

void v2c_voice_tell(v2c *c, uint64_t now)
{
    if (c->voice != NULL)
        (void)tell(c, now);
}

/* ---- what the owner wants ---------------------------------------------------------- */

static int same_radio(const v2c_radio *a, const v2c_radio *b)
{
    return a->index == b->index && a->flags == b->flags && a->group == b->group && a->freq_khz == b->freq_khz &&
           a->nsites == b->nsites && memcmp(a->site, b->site, a->nsites) == 0;
}

/* a has a radio that may transmit and that is not in b as it is. */
static int another_tx(const v2c_radio *a, size_t na, const v2c_radio *b, size_t nb)
{
    size_t i, k;
    for (i = 0; i < na; i++) {
        if (!(a[i].flags & V2_RADIO_TX))
            continue;
        for (k = 0; k < nb && !same_radio(&a[i], &b[k]); k++) {
        }
        if (k == nb)
            return 1;
    }
    return 0;
}

int v2c_voice_radios(v2c *c, const v2c_radio *r, size_t n, uint64_t now)
{
    struct v2c_voice *v = c->voice;
    struct v2c_voice *t;
    v2_msg m;
    size_t i;
    int ok, same;
    if (v == NULL || n > V2_MAX_RADIOS)
        return -1;
    for (i = 0; i < n; i++)
        if (r[i].nsites > V2_MAX_SITES)
            return -1;
    t = calloc(1, sizeof *t); /* the message borrows from it */
    if (t == NULL)
        return -1;
    if (n)
        memcpy(t->radio, r, n * sizeof *r);
    t->nradios = n;
    fill_radios(t, 0, &m);
    ok = v2_msg_check(&m, NULL) == V2_MSG_OK;
    same = n == v->nradios;
    for (i = 0; i < n && same; i++)
        same = same_radio(&r[i], &v->radio[i]);
    if (ok && !same) {
        if (another_tx(r, n, v->radio, v->nradios) || another_tx(v->radio, v->nradios, r, n))
            v->gen++;
        memcpy(v->radio, t->radio, sizeof v->radio);
        v->nradios = n;
        v->radios_due = 1;
        (void)tell(c, now);
    }
    free(t);
    return ok ? 0 : -1;
}

int v2c_voice_sites(v2c *c, const v2_site *s, size_t n, uint64_t now)
{
    struct v2c_voice *v = c->voice;
    v2_msg m;
    if (v == NULL || n > V2_MAX_SITES)
        return -1;
    v2_msg_init(&m, V2_MSG_SITE_SET);
    m.u.site_set.count = (uint8_t)n;
    if (n)
        memcpy(m.u.site_set.s, s, n * sizeof *s);
    if (v2_msg_check(&m, NULL) != V2_MSG_OK)
        return -1;
    v->sites = m.u.site_set;
    v->sites_due = 1;
    (void)tell(c, now);
    return 0;
}

int v2c_voice_loop(v2c *c, unsigned nth, uint32_t freq_khz, const uint8_t *site, size_t nsites, slice rec,
                   uint64_t now)
{
    struct v2c_voice *v = c->voice;
    vloop *l;
    uint8_t *copy;
    v2_msg m;
    if (v == NULL || nth >= V2_MAX_LOOPS)
        return -1;
    l = &v->loop[nth];
    if (rec.n == 0) {
        l->drop = l->there;
        free(l->data);
        l->data = NULL;
        l->n = l->sent = 0;
        (void)tell(c, now);
        return 0;
    }
    v2_msg_init(&m, V2_MSG_LOOP_PUT);
    m.u.loop_put.loop = (uint8_t)nth;
    m.u.loop_put.freq_khz = freq_khz;
    m.u.loop_put.sites = slice_make((const char *)site, nsites);
    m.u.loop_put.total = rec.n <= V2_LOOP_MAX ? (uint32_t)rec.n : 0u;
    m.u.loop_put.data = slice_make(rec.p, rec.n < V2_LOOP_CHUNK_MAX ? rec.n : V2_LOOP_CHUNK_MAX);
    if (nsites > V2_MAX_SITES || v2_msg_check(&m, NULL) != V2_MSG_OK || (copy = malloc(rec.n)) == NULL)
        return -1;
    memcpy(copy, rec.p, rec.n);
    free(l->data);
    l->data = copy;
    l->n = rec.n;
    l->sent = 0;
    l->drop = 0; /* the server goes on with the one before until it has all of this one */
    l->freq_khz = freq_khz;
    l->nsites = (uint8_t)nsites;
    if (nsites)
        memcpy(l->site, site, nsites);
    (void)tell(c, now);
    return 0;
}

void v2c_voice_get(const v2c *c, v2c_voice_info *out)
{
    const struct v2c_voice *v = c->voice;
    tp_conn_stats cs;
    memset(out, 0, sizeof *out);
    out->offered = c->voice_offered;
    out->state = -1;
    if (v == NULL)
        return;
    out->state = v2c_voice_on(c) && v->state >= 0 ? v->state : v2c_online(c) ? v->shown : -1;
    out->seconds = v->seconds;
    out->said_at = v->state_at;
    out->loss = v->loss;
    out->copies = v->copies;
    out->gen = v->gen;
    if (v2c_conn_stats(c, &cs) == 0)
        out->rtt_us = cs.srtt_us < 0xffffffffu ? (uint32_t)cs.srtt_us : 0xffffffffu;
}

/* ---- audio ------------------------------------------------------------------------- */

int v2c_voice_send(v2c *c, uint32_t radios, uint8_t gen, const v2_voice_audio *a, uint64_t now)
{
    uint8_t body[V2_VOICE_UP_MAX];
    size_t n;
    int sent = 0;
    if (!v2c_voice_on(c) || (n = v2_voice_up_encode(body, sizeof body, gen, radios, a)) == 0)
        return 0;
    if (c->drv != NULL) {
        sent = tp_driver_voice(c->drv, c->conn, V2_DGRAM_VOICE, body, n);
    } else if (c->cfg.voice_out != NULL) {
        uint8_t out[V2_MAX_PACKET];
        tp_addr to;
        size_t k = tp_conn_voice(c->conn, now, V2_DGRAM_VOICE, body, n, out, sizeof out, &to);
        if (k > 0)
            c->cfg.voice_out(c->cfg.ud, &to, out, k);
        sent = k > 0;
    }
    if (sent) {
        if (now - c->voice->sent_at > TALKING_US)
            c->voice->look_at = now + LOOK_US;
        c->voice->sent_at = now;
    }
    return sent;
}

static void on_frame(v2c *c, const tp_voice_rx *v)
{
    v2_voice_down d;
    /* A peer on a direct path has no business with voice (docs/p2p.md). */
    if (v->conn != c->conn || v->type != V2_DGRAM_VOICE || !v2c_voice_on(c) || c->cfg.on_voice == NULL)
        return;
    if (v2_voice_down_decode(v->data, v->len, &d) == 0)
        c->cfg.on_voice(c->cfg.ud, c, &d, tp_endpoint_now(c->ep));
}

void v2c_voice_own(void *ud, const tp_voice_rx *v) { on_frame(ud, v); }

void v2c_voice_dispatch(void *ud, const tp_voice_rx *v)
{
    (void)ud;
    if (v->user != NULL)
        on_frame(v->user, v);
}

/* ---- loss on the way out ------------------------------------------------------------- */

/* Copies cost as many bytes again, and cure what they can only while datagrams
 * get lost: on over 1 %, off under 0.5 %. */
static void look_at_loss(v2c *c)
{
    struct v2c_voice *v = c->voice;
    tp_conn_stats cs;
    uint64_t acked = 0, lost = 0;
    unsigned i;
    if (v2c_conn_stats(c, &cs) != 0)
        return;
    if (cs.voice_acked < v->acked || cs.voice_lost < v->lost)
        v->acked = v->lost = 0; /* another connection */
    if (v->slot[v->at].acked + v->slot[v->at].lost >= SLOT_MIN) {
        v->at = (v->at + 1u) % SLOTS;
        v->slot[v->at].acked = v->slot[v->at].lost = 0;
    }
    v->slot[v->at].acked += (uint32_t)(cs.voice_acked - v->acked);
    v->slot[v->at].lost += (uint32_t)(cs.voice_lost - v->lost);
    v->acked = cs.voice_acked;
    v->lost = cs.voice_lost;
    for (i = 0; i < SLOTS; i++) {
        acked += v->slot[i].acked;
        lost += v->slot[i].lost;
    }
    if (acked + lost == 0)
        return;
    v->loss = (uint32_t)(lost * 1000u / (acked + lost));
    if (lost >= 2u && lost * 100u > acked + lost)
        v->copies = 1;
    else if (acked + lost >= (uint64_t)SLOT_MIN * (SLOTS - 2u) && lost * 200u < acked + lost)
        v->copies = 0;
}

uint64_t v2c_voice_poll(v2c *c, uint64_t now)
{
    struct v2c_voice *v = c->voice;
    uint64_t next;
    if (v == NULL)
        return UINT64_MAX;
    next = tell(c, now);
    if (v->sent_at != 0 && now - v->sent_at <= TALKING_US) {
        if (now >= v->look_at) {
            v->look_at = now + LOOK_US;
            look_at_loss(c);
        }
        if (v->look_at < next)
            next = v->look_at;
    }
    return next;
}

/* ---- what the server says ----------------------------------------------------------- */

void v2c_voice_said(v2c *c, const v2_voice_state *s, uint64_t now)
{
    struct v2c_voice *v = c->voice;
    if (v == NULL)
        return;
    v->state = v->shown = s->state;
    v->seconds = s->seconds;
    v->state_at = now;
    if (s->max_radios != v->max_radios) {
        /* It takes fewer than it was told of (or more than last time). */
        if (v->nradios > s->max_radios || (v->max_radios != 0 && v->nradios > v->max_radios))
            v->radios_due = 1;
        v->max_radios = s->max_radios;
        (void)tell(c, now);
    }
}

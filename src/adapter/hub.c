/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The state the client's threads and the library's share (see hub.h). */
#include "adapter/hub.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "adapter/sbxhelp.h"
#include "adapter/track.h"
#include "core/buf.h"
#include "core/log.h"
#include "core/thread.h"
#include "crypto/aead.h"
#include "text/adapter.h"

#define BUCKETS 4096u
#define REWAKE_US 250000u
#define TELEPORT_CM 100000u
#define REVERSE_MIN_CMS 100.0 /* slower than this, backing up is not visible */
#define REVERSE_MARGIN 1.5
#define REVERSE_MAX_MS 1500.0

/* How much of the caller's struct there is (see "ABI" in adapter.h). */
static size_t theirs(uint32_t size, size_t first, size_t ours)
{
    if (size == 0)
        return first;
    return size < ours ? size : ours;
}

struct hub_node {
    hub_node *prev, *next;
    hub_node *mnext;       /* messages and voice: the next of its kind */
    int type;
    int code, error, flags;
    unsigned gen;          /* OFFLINE: which oa_connect it ends */
    uint64_t session;
    hub_peer *p;           /* peer events */
    oa_msg *msg;           /* messages (one allocation), voice */
    oa_peer *who;          /* voice: who talks */
    size_t bytes;
    char text[1];
};

struct hub {
    mutex_t mu;
    void (*poke)(void *ud);
    void *ud;
    int poked;
    /* events */
    hub_node *head, *tail;
    hub_node *mhead, *mtail;
    hub_node *vhead, *vtail;       /* voice */
    size_t nvoice;
    int offered;           /* the network has voice */
    size_t nmsgs, msg_bytes, nq, ends;
    unsigned lost;         /* events there was no memory for; logged without the mutex */
    log_limit dropping;
    hub_node *link_down, *link_up; /* a RECONNECTING, and the ONLINE after it, not taken yet */
    int woken;
    uint64_t woken_at;
    /* what the last hub_next returned */
    hub_node *cur;
    char names[3][16];
    char old_name[16];
    /* peers */
    hub_peer *first, *last;
    hub_peer *bucket[BUCKETS];
    /* calls */
    int up;
    unsigned gen;
    hub_cmd *chead, *ctail;
    size_t out_bytes;
    /* Where the client is, as it said last: about the login `mine` as far as
     * it knew, 0: about the next one. Another login must not start with it. */
    unsigned mine, own_gen, ctl_gen;
    oa_own own;
    uint64_t own_t;
    int own_new;
    oa_controller ctl;
    int ctl_new;
    /* time */
    v2c_clock clk;
    uint64_t rx_at;        /* the last datagram; 0: none in this session */
    oa_status st;
    /* the sweatbox */
    int sbx_on;
    sbxhub *sbx;           /* from the first hub_sbx_enable on */
    int sbx_told, sbx_state, sbx_flags; /* what the newest OA_EV_SWEATBOX says; told 0: none in this session */
    hub_node *n_sbx;       /* one that is not taken yet */
};

hub *hub_new(void (*poke)(void *ud), void *ud)
{
    hub *h = calloc(1, sizeof *h);
    if (h == NULL)
        return NULL;
    mutex_init(&h->mu);
    h->poke = poke;
    h->ud = ud;
    h->st.size = sizeof h->st;
    h->offered = -1;
    return h;
}

/* A call waits for the library (the mutex is held). */
static void poke(hub *h)
{
    if (h->poked)
        return;
    h->poked = 1;
    if (h->poke)
        h->poke(h->ud);
}

/* ---- the queue -------------------------------------------------------------- */

static hub_node *node_new(int type, const char *text)
{
    size_t n = text ? strlen(text) : 0u;
    hub_node *e = calloc(1, sizeof *e + n);
    if (e == NULL)
        return NULL;
    e->type = type;
    if (n)
        memcpy(e->text, text, n);
    return e;
}

static void node_free(hub_node *e)
{
    if (e == NULL)
        return;
    free(e->msg);
    free(e->who);
    free(e);
}

static void push(hub *h, hub_node *e)
{
    e->prev = h->tail;
    if (h->tail)
        h->tail->next = e;
    else
        h->head = e;
    h->tail = e;
    h->nq++;
}

static void unlink_node(hub *h, hub_node *e)
{
    if (e->prev)
        e->prev->next = e->next;
    else
        h->head = e->next;
    if (e->next)
        e->next->prev = e->prev;
    else
        h->tail = e->prev;
    e->prev = e->next = NULL;
    h->nq--;
}

/* Take back an event the client has not seen. */
static void cancel(hub *h, hub_node **slot)
{
    if (*slot == NULL)
        return;
    unlink_node(h, *slot);
    node_free(*slot);
    *slot = NULL;
}

/* A peer event, unless one of its kind is queued already. */
static void peer_event(hub *h, hub_peer *p, hub_node **slot, int type)
{
    hub_node *e;
    if (*slot != NULL)
        return;
    e = node_new(type, NULL);
    if (e == NULL) {
        h->lost++;
        return;
    }
    e->p = p;
    push(h, e);
    *slot = e;
}

/* ---- peers ------------------------------------------------------------------ */

static size_t bucket_of(uint64_t id) { return (size_t)((id * 0x9e3779b97f4a7c15u) >> 52) & (BUCKETS - 1u); }

static void unhash(hub *h, hub_peer *p)
{
    hub_peer **at = &h->bucket[bucket_of(p->info.session)];
    while (*at != NULL && *at != p)
        at = &(*at)->hnext;
    if (*at != NULL)
        *at = p->hnext;
}

static void unlist(hub *h, hub_peer *p)
{
    if (p->prev)
        p->prev->next = p->next;
    else
        h->first = p->next;
    if (p->next)
        p->next->prev = p->prev;
    else
        h->last = p->prev;
    p->prev = p->next = NULL;
}

static void peer_free(hub *h, hub_peer *p)
{
    unhash(h, p);
    free(p);
}

/* The peer the client means by id: one that is there, else one whose LEAVE it
 * has not taken yet. */
static hub_peer *visible(hub *h, uint64_t id)
{
    hub_peer *p, *old = NULL;
    for (p = h->bucket[bucket_of(id)]; p != NULL; p = p->hnext) {
        if (p->info.session != id)
            continue;
        if (!p->gone && p->shown)
            return p;
        if (p->is_told)
            old = p;
    }
    return old;
}

hub_peer *hub_first(hub *h) { return h->first; }

hub_peer *hub_peer_by_id(hub *h, uint64_t id)
{
    hub_peer *p;
    for (p = h->bucket[bucket_of(id)]; p != NULL; p = p->hnext)
        if (p->info.session == id && !p->gone)
            return p;
    return NULL;
}

hub_peer *hub_peer_add(hub *h, const oa_peer *info, uint64_t sid)
{
    hub_peer *p = calloc(1, sizeof *p);
    size_t b = bucket_of(info->session);
    if (p == NULL)
        return NULL;
    p->info = *info;
    p->sid = sid;
    p->bound = 1;
    mutex_lock(&h->mu);
    p->prev = h->last;
    if (h->last)
        h->last->next = p;
    else
        h->first = p;
    h->last = p;
    p->hnext = h->bucket[b];
    h->bucket[b] = p;
    mutex_unlock(&h->mu);
    return p;
}

static int same_info(const oa_peer *a, const oa_peer *b)
{
    return a->cid == b->cid && a->sim_type == b->sim_type && a->kind == b->kind && a->rating == b->rating &&
           a->verified == b->verified && strcmp(a->label, b->label) == 0 && strcmp(a->aircraft, b->aircraft) == 0 &&
           strcmp(a->real_name, b->real_name) == 0;
}

/* Something about p differs from what the client was (or will be) told. */
static void note_change(hub *h, hub_peer *p)
{
    if (p->is_told && !p->gone && (strcmp(p->info.callsign, p->told.callsign) != 0 || !same_info(&p->info, &p->told)))
        peer_event(h, p, &p->n_update, OA_EV_PEER_CHANGED);
}

void hub_peer_update(hub *h, hub_peer *p, const oa_peer *info)
{
    uint64_t id = p->info.session;
    mutex_lock(&h->mu);
    p->info = *info;
    p->info.session = id;
    note_change(h, p);
    mutex_unlock(&h->mu);
}

/* The moment p is shown at: now, or when it stopped for want of news. */
static uint64_t shown_at(const hub *h, const hub_peer *p, uint64_t now)
{
    uint64_t end = p->still ? p->still_at : h->rx_at + HUB_STAND_US;
    return h->rx_at != 0 && end < now ? end : now;
}

static uint64_t net_us(const hub *h, uint64_t t) { return (uint64_t)((int64_t)t + v2c_clock_at(&h->clk, t)); }

/* The blend is the client core's (v2c_pose), with one addition for clients
 * that draw the aircraft: a correction backwards along the course takes at
 * least so long that the aircraft slows down instead of backing up. */
static void no_reverse(v2_blend *b, const v2_motion *m, uint32_t now)
{
    v2_pose p;
    double v, ahead, ms;
    if (b->dur_ms == 0)
        return;
    v2_model(m, now, &p);
    v = hypot(p.vn, p.ve); /* cm/s */
    if (v < REVERSE_MIN_CMS)
        return;
    ahead = ((double)b->dn * p.vn + (double)b->de * p.ve) / v;
    ms = ahead / v * 1000.0 * REVERSE_MARGIN;
    if (ms > (double)b->dur_ms)
        b->dur_ms = ms < REVERSE_MAX_MS ? (uint32_t)ms : (uint32_t)REVERSE_MAX_MS;
}

/* p, shown until now as it was at from_ms, goes on by m from now_ms. stood: it
 * had stopped meanwhile, so whatever the blend does not cover is a jump. */
/* again: the first one after the server was away (V2C_EV_STATE code 1). They
 * flew on meanwhile, here by the last one before: eased in over a longer way. */
static void go_on(hub_peer *p, const v2_motion *m, uint32_t from_ms, uint32_t now_ms, int stood, int again)
{
    v2_pose shown, to;
    uint32_t d;
    int flagged = (m->flags & V2_MF_TELEPORT) != 0;
    v2_blend_pose(&p->blend, &p->m, from_ms, &shown);
    v2_model(m, now_ms, &to);
    d = v2_dist_cm(&shown, &to, 0);
    if (again && !flagged && d <= V2_SOFT_CM) {
        v2_blend_soft(&p->blend, &shown, m, now_ms);
        return;
    }
    /* The flag rides on every update for a while after a jump. */
    if (d > TELEPORT_CM || (stood && d > V2_SNAP_CM) ||
        (flagged && (!(p->m.flags & V2_MF_TELEPORT) || d > V2_SNAP_CM)))
        p->teleported = 1;
    v2_blend_start(&p->blend, &shown, m, now_ms, 50u, 30u);
    no_reverse(&p->blend, m, now_ms);
}

int hub_peer_state(hub *h, hub_peer *p, const v2_motion *m, uint32_t arrived_ms, int again)
{
    int placed = p->info.kind == OA_ATC && (!p->have_state || p->m.lat != m->lat || p->m.lon != m->lon);
    mutex_lock(&h->mu);
    if (p->have_state) {
        uint32_t from = arrived_ms;
        if (h->rx_at != 0) {
            uint64_t end = p->still ? p->still_at : h->rx_at + HUB_STAND_US;
            uint32_t end_ms = (uint32_t)(net_us(h, end) / 1000u);
            if (v2_time_diff(arrived_ms, end_ms) > 0)
                from = end_ms;
        }
        go_on(p, m, from, arrived_ms, from != arrived_ms, again);
    } else {
        memset(&p->blend, 0, sizeof p->blend);
    }
    p->m = *m;
    p->have_state = 1;
    p->still = 0;
    p->last_ms = arrived_ms;
    mutex_unlock(&h->mu);
    return placed;
}

void hub_peer_pressure(hub *h, hub_peer *p, const v2c_pdelta *d)
{
    const v2c_pdelta *o = &p->pdelta; /* only this thread writes it */
    if (o->known == d->known && o->to == d->to && o->t0 == d->t0)
        return;
    mutex_lock(&h->mu);
    p->pdelta = *d;
    mutex_unlock(&h->mu);
}

void hub_peer_ground(hub *h, hub_peer *p, const v2c_ground *g)
{
    const v2c_ground *o = &p->ground; /* only this thread writes it */
    v2c_ground n = *g;
    if (o->known == n.known && o->to == n.to && o->t0 == n.t0)
        return;
    if (o->known && n.known && n.from == n.to) /* the first since a reconnect: from what was shown */
        (void)v2c_ground_at(o, n.t0, &n.from);
    mutex_lock(&h->mu);
    p->ground = n;
    mutex_unlock(&h->mu);
}

void hub_heard(hub *h, uint64_t t)
{
    if (t <= h->rx_at) /* only this thread writes it */
        return;
    mutex_lock(&h->mu);
    if (h->rx_at != 0 && t > h->rx_at + HUB_STAND_US) {
        /* News again on the same connection: those that stood go on. */
        uint32_t from = (uint32_t)(net_us(h, h->rx_at + HUB_STAND_US) / 1000u);
        uint32_t to = (uint32_t)(net_us(h, t) / 1000u);
        hub_peer *p;
        for (p = h->first; p != NULL; p = p->next)
            if (p->have_state && !p->still)
                go_on(p, &p->m, from, to, 1, 0);
    }
    h->rx_at = t;
    mutex_unlock(&h->mu);
}

void hub_lost(hub *h)
{
    hub_peer *p;
    mutex_lock(&h->mu);
    for (p = h->first; p != NULL; p = p->next)
        if (!p->still && h->rx_at != 0) {
            p->still = 1;
            p->still_at = h->rx_at + HUB_STAND_US;
        }
    mutex_unlock(&h->mu);
}

void hub_peer_show(hub *h, hub_peer *p)
{
    hub_peer *q;
    if (p->shown)
        return;
    mutex_lock(&h->mu);
    p->shown = 1;
    for (q = h->bucket[bucket_of(p->info.session)]; q != NULL; q = q->hnext)
        if (q != p && q->info.session == p->info.session && q->gone && !q->sealed && q->n_leave != NULL &&
            strcmp(q->told.callsign, p->info.callsign) == 0)
            break;
    if (q != NULL) { /* back before the client was told it left */
        cancel(h, &q->n_leave);
        p->told = q->told;
        p->is_told = 1;
        p->teleported = p->have_state;
        peer_free(h, q);
        note_change(h, p);
    } else {
        peer_event(h, p, &p->n_appear, OA_EV_PEER_APPEAR);
    }
    mutex_unlock(&h->mu);
}

void hub_peer_position(hub *h, hub_peer *p)
{
    mutex_lock(&h->mu);
    peer_event(h, p, &p->n_pos, OA_EV_POSITION);
    mutex_unlock(&h->mu);
}

static void drop(hub *h, hub_peer *p, int code)
{
    unlist(h, p);
    cancel(h, &p->n_update);
    cancel(h, &p->n_pos);
    cancel(h, &p->n_atc);
    if (!p->is_told) {
        cancel(h, &p->n_appear);
        peer_free(h, p);
        return;
    }
    p->gone = 1;
    peer_event(h, p, &p->n_leave, OA_EV_PEER_LEAVE);
    if (p->n_leave != NULL)
        p->n_leave->code = code;
}

void hub_peer_drop(hub *h, hub_peer *p, int code)
{
    mutex_lock(&h->mu);
    drop(h, p, code);
    mutex_unlock(&h->mu);
}

/* ---- session events ----------------------------------------------------------- */

static void set_callsign(hub *h, const char *cs)
{
    memset(h->st.callsign, 0, sizeof h->st.callsign);
    memcpy(h->st.callsign, cs, strlen(cs));
}

void hub_session(hub *h, int type, int flags, uint64_t session, const char *text)
{
    hub_node *e = node_new(type, text);
    mutex_lock(&h->mu);
    if (h->up || type != OA_EV_CONNECTING) /* a disconnect already waits: oa_status shows that */
        h->st.state = !h->up                       ? 0
                      : type == OA_EV_CONNECTING   ? 1
                      : type == OA_EV_RECONNECTING ? 3
                                                   : 2;
    if (type == OA_EV_RECONNECTING && h->link_down != NULL) {
        /* Down again and the client has not seen it come up: once is enough. */
        cancel(h, &h->link_up);
        cancel(h, &h->link_down);
    }
    if (e != NULL) {
        e->flags = flags;
        e->session = session;
        push(h, e);
        if (type == OA_EV_RECONNECTING) {
            h->link_down = e;
            h->link_up = NULL;
        } else if (type == OA_EV_ONLINE && h->link_down != NULL)
            h->link_up = e;
    } else {
        h->lost++;
    }
    mutex_unlock(&h->mu);
}

void hub_language(hub *h, const char *tag)
{
    hub_node *e = node_new(OA_EV_LANGUAGE, tag);
    mutex_lock(&h->mu);
    if (e != NULL)
        push(h, e);
    else
        h->lost++;
    mutex_unlock(&h->mu);
}

void hub_end(hub *h, unsigned gen, int code, int error, const char *text)
{
    hub_node *e = node_new(OA_EV_OFFLINE, text);
    sbxsnap *old = NULL;
    hub_peer *p;
    size_t i;
    mutex_lock(&h->mu);
    cancel(h, &h->n_sbx);
    h->sbx_told = 0;
    if (h->sbx != NULL)
        old = sbxhub_view(h->sbx, NULL);
    while (h->last != NULL)
        drop(h, h->last, V2_UNBIND_OUT_OF_VIEW);
    for (i = 0; i < BUCKETS; i++)
        for (p = h->bucket[i]; p != NULL; p = p->hnext)
            p->sealed = 1;
    h->link_down = h->link_up = NULL;
    h->rx_at = 0;
    if (h->gen == gen) {
        h->up = 0;
        h->st.state = 0;
    }
    if (e != NULL) {
        e->code = code;
        e->error = error;
        e->gen = gen;
        push(h, e);
        h->ends++;
    } else {
        h->lost++;
        if (h->mine == gen)
            h->mine = 0;
    }
    mutex_unlock(&h->mu);
    sbxsnap_free(old);
}

/* ---- messages to the client ------------------------------------------------------ */

static void drop_oldest(hub *h)
{
    hub_node *e = h->mhead;
    h->mhead = e->mnext;
    if (h->mhead == NULL)
        h->mtail = NULL;
    h->nmsgs--;
    h->msg_bytes -= e->bytes;
    unlink_node(h, e);
    node_free(e);
}

void hub_message(hub *h, const oa_msg *m, hub_peer *atc_of)
{
    size_t bytes = 0;
    oa_msg *copy = conv_dup(m, &bytes);
    hub_node *e = copy ? node_new(OA_EV_MESSAGE, NULL) : NULL;
    unsigned long dropped = 0;
    if (e == NULL) {
        free(copy);
        log_error(TE(adapter_log_message_lost));
        return;
    }
    e->msg = copy;
    e->bytes = bytes;
    mutex_lock(&h->mu);
    if (atc_of != NULL) {
        if (atc_of->n_atc != NULL) {
            free(atc_of->n_atc->msg);
            atc_of->n_atc->msg = copy;
            e->msg = NULL;
            node_free(e);
        } else {
            e->p = atc_of;
            push(h, e);
            atc_of->n_atc = e;
        }
    } else {
        while (h->mhead != NULL && (h->nmsgs >= HUB_MSGS_MAX || h->msg_bytes + bytes > HUB_MSG_BYTES_MAX)) {
            drop_oldest(h);
            dropped++;
        }
        push(h, e);
        if (h->mtail)
            h->mtail->mnext = e;
        else
            h->mhead = e;
        h->mtail = e;
        h->nmsgs++;
        h->msg_bytes += bytes;
    }
    mutex_unlock(&h->mu);
    if (dropped > 0)
        log_limited(&h->dropping, LOG_WARN, (long long)(h->woken_at / 1000u),
                    TE(adapter_log_messages_dropped));
}

/* ---- voice ------------------------------------------------------------------------ */

/* The oldest one is taken, or there are too many: off its list. */
static void voice_off(hub *h)
{
    h->vhead = h->vhead->mnext;
    if (h->vhead == NULL)
        h->vtail = NULL;
    h->nvoice--;
}

void hub_voice(hub *h, const oa_event *ev)
{
    size_t bytes = 0;
    hub_node *e = node_new(ev->type, ev->text), *old = NULL;
    if (e != NULL) {
        e->code = ev->code;
        e->flags = ev->flags;
        e->session = ev->session;
        e->msg = conv_dup(&ev->msg, &bytes);
        if (ev->peer.session != 0 && (e->who = malloc(sizeof *e->who)) != NULL)
            *e->who = ev->peer;
    }
    mutex_lock(&h->mu);
    if (e == NULL || e->msg == NULL) {
        h->lost++;
        old = e;
    } else {
        if (h->nvoice >= HUB_VOICE_MAX) {
            old = h->vhead;
            voice_off(h);
            unlink_node(h, old);
        }
        push(h, e);
        if (h->vtail)
            h->vtail->mnext = e;
        else
            h->vhead = e;
        h->vtail = e;
        h->nvoice++;
    }
    mutex_unlock(&h->mu);
    node_free(old);
}

void hub_set_offered(hub *h, int offered)
{
    mutex_lock(&h->mu);
    h->offered = offered;
    mutex_unlock(&h->mu);
}

/* ---- time and poses ---------------------------------------------------------------- */

void hub_clock(hub *h, const v2c_clock *k, int shift_ms)
{
    const uint32_t ms = (uint32_t)shift_ms;
    hub_peer *p;
    size_t i;
    mutex_lock(&h->mu);
    h->clk = *k;
    for (i = 0; i < BUCKETS && ms != 0; i++) /* also those with events still to take */
        for (p = h->bucket[i]; p != NULL; p = p->hnext) {
            p->m.t0 += ms;
            p->blend.start += ms;
            p->pdelta.t0 += ms;
            p->ground.t0 += ms;
            p->last_ms += ms;
        }
    mutex_unlock(&h->mu);
}

typedef struct {
    v2_motion m;
    v2_blend b;
    v2c_pdelta pd;
    v2c_ground gr;
    uint64_t net_us;
    uint32_t age_ms;
    int teleported, place, stands;
} pose_src;

/* With the mutex held; the arithmetic is done after it. */
static void pose_take(hub *h, hub_peer *p, uint64_t now, pose_src *s)
{
    uint64_t at = shown_at(h, p, now);
    int32_t age = v2_time_diff((uint32_t)(net_us(h, now) / 1000u), p->last_ms);
    s->m = p->m;
    s->b = p->blend;
    s->pd = p->pdelta;
    s->gr = p->ground;
    s->net_us = net_us(h, at);
    s->age_ms = age > 0 ? (uint32_t)age : 0u;
    s->stands = at != now;
    s->teleported = p->teleported;
    s->place = p->info.kind == OA_ATC;
    p->teleported = 0;
}

static void pose_make(const pose_src *s, oa_pose *out)
{
    if (s->place) {
        track_place(&s->m, out);
        return;
    }
    track_pose(&s->m, &s->b, s->net_us, out);
    out->pressure_alt_ft += v2c_pdelta_at(&s->pd, (uint32_t)(s->net_us / 1000u));
    out->have_ground = v2c_ground_at(&s->gr, (uint32_t)(s->net_us / 1000u), &out->ground_alt_ft);
    out->teleported = s->teleported;
    out->age_ms = s->age_ms;
    if (s->stands) {
        out->vn = out->ve = out->vu = out->gs_kt = 0.0;
        out->pitch_rate = out->bank_rate = out->yaw_rate = 0.0;
    }
}

int hub_pose(hub *h, uint64_t id, uint64_t now, oa_pose *out)
{
    pose_src s;
    hub_peer *p;
    int ok;
    mutex_lock(&h->mu);
    p = visible(h, id);
    ok = p != NULL && p->have_state;
    if (ok)
        pose_take(h, p, now, &s);
    mutex_unlock(&h->mu);
    if (!ok)
        return -1;
    pose_make(&s, out);
    return 0;
}

static const oa_peer *known_as(const hub_peer *p) { return p->is_told ? &p->told : &p->info; }

size_t hub_peers(hub *h, oa_peer *out, size_t cap)
{
    size_t n = 0;
    const hub_peer *p;
    mutex_lock(&h->mu);
    for (p = h->first; p != NULL; p = p->next) {
        if (!p->shown)
            continue;
        if (n < cap)
            out[n] = *known_as(p);
        n++;
    }
    mutex_unlock(&h->mu);
    return n;
}

int hub_find(hub *h, const char *callsign, oa_peer *out)
{
    const hub_peer *p;
    if (callsign == NULL)
        return -1;
    mutex_lock(&h->mu);
    for (p = h->first; p != NULL; p = p->next)
        if (p->shown && strcmp(known_as(p)->callsign, callsign) == 0) {
            *out = *known_as(p);
            break;
        }
    mutex_unlock(&h->mu);
    return p != NULL ? 0 : -1;
}

/* ---- draining ------------------------------------------------------------------------ */

/* The name of somebody the client knows is the one it was told last; of a
 * peer that is yet to appear, the one it will appear under. */
static const char *told_name(hub *h, uint64_t id, const char *name, char out[16])
{
    const hub_peer *p, *next = NULL;
    if (id == 0)
        return name;
    for (p = h->bucket[bucket_of(id)]; p != NULL; p = p->hnext)
        if (p->info.session == id) {
            if (p->is_told)
                break;
            if (!p->gone)
                next = p;
        }
    if (p == NULL && next == NULL)
        return name;
    memcpy(out, p != NULL ? p->told.callsign : next->info.callsign, 16);
    return out;
}

/* Who is heard: in view, as the client was told; else what voice knows. */
static void talks(hub *h, const oa_peer *who, oa_peer *out)
{
    const hub_peer *p;
    char name[16];
    *out = *who;
    memcpy(out->callsign, told_name(h, who->session, who->callsign, name), sizeof out->callsign);
    for (p = h->bucket[bucket_of(who->session)]; p != NULL; p = p->hnext)
        if (p->info.session == who->session && p->is_told) {
            *out = p->told;
            return;
        }
}

/* One event from the head of the queue into *ev. 1 returned, 0 this node held
 * nothing new (it is gone; try the next). */
static int take(hub *h, uint64_t now, oa_event *ev, pose_src *ps, int *with_pose)
{
    hub_node *e = h->head;
    hub_peer *p = e->p;
    int keep = 0, r = 1;
    ev->type = e->type;
    ev->code = e->code;
    ev->error = e->error;
    ev->flags = e->flags;
    ev->session = e->session;
    ev->text = e->text;
    switch (e->type) {
    case OA_EV_PEER_APPEAR:
        p->n_appear = NULL;
        p->told = p->info;
        p->is_told = 1;
        break;
    case OA_EV_PEER_CHANGED:
        if (strcmp(p->told.callsign, p->info.callsign) != 0) {
            ev->type = OA_EV_PEER_RENAMED;
            memcpy(h->old_name, p->told.callsign, sizeof h->old_name);
            ev->text = h->old_name;
            memcpy(p->told.callsign, p->info.callsign, sizeof p->told.callsign);
            memcpy(p->told.label, p->info.label, sizeof p->told.label);
            keep = !same_info(&p->told, &p->info); /* the rest as an event of its own */
        } else if (!same_info(&p->told, &p->info)) {
            p->told = p->info;
        } else {
            r = 0;
        }
        if (!keep)
            p->n_update = NULL;
        break;
    case OA_EV_POSITION: p->n_pos = NULL; break;
    case OA_EV_MESSAGE:
        ev->msg = *e->msg;
        ev->msg.from_name = told_name(h, ev->msg.from, ev->msg.from_name, h->names[0]);
        ev->msg.to_name = told_name(h, ev->msg.to, ev->msg.to_name, h->names[1]);
        ev->msg.target_name = told_name(h, ev->msg.target, ev->msg.target_name, h->names[2]);
        if (p != NULL) {
            p->n_atc = NULL;
        } else {
            h->mhead = e->mnext;
            if (h->mhead == NULL)
                h->mtail = NULL;
            h->nmsgs--;
            h->msg_bytes -= e->bytes;
        }
        p = NULL;
        break;
    case OA_EV_VOICE:
    case OA_EV_TALK:
    case OA_EV_TRANSMIT:
    case OA_EV_VOICE_KEY:
    case OA_EV_VOICE_DEVICES:
        voice_off(h);
        ev->msg = *e->msg;
        if (e->who != NULL)
            talks(h, e->who, &ev->peer);
        break;
    case OA_EV_OFFLINE:
        h->ends--;
        if (h->mine == e->gen)
            h->mine = 0; /* now the client knows */
        break;
    default: break;
    }
    if (e == h->n_sbx)
        h->n_sbx = NULL;
    if (e == h->link_down)
        h->link_down = NULL;
    if (e == h->link_up)
        h->link_up = NULL;
    if (p != NULL) {
        ev->peer = p->told;
        ev->session = p->told.session;
        if ((e->type == OA_EV_PEER_APPEAR || e->type == OA_EV_POSITION) && p->have_state) {
            pose_take(h, p, now, ps);
            *with_pose = 1;
            if (e->type == OA_EV_PEER_APPEAR)
                ps->teleported = 0;
        }
        if (e->type == OA_EV_PEER_LEAVE)
            peer_free(h, p);
    }
    if (!keep) {
        unlink_node(h, e);
        h->cur = e;
    }
    return r;
}

int hub_next(hub *h, uint64_t now, oa_event *out)
{
    oa_event ev;
    pose_src ps;
    int got = 0, with_pose = 0;
    size_t n = theirs(out->size, offsetof(oa_event, msg) + HUB_FIRST(oa_msg, argv), sizeof ev);
    memset(&ev, 0, sizeof ev);
    mutex_lock(&h->mu);
    while (!got && h->head != NULL) {
        node_free(h->cur);
        h->cur = NULL;
        got = take(h, now, &ev, &ps, &with_pose);
    }
    if (!got) {
        node_free(h->cur);
        h->cur = NULL;
        h->woken = 0;
    }
    mutex_unlock(&h->mu);
    if (!got)
        return 0;
    if (with_pose)
        pose_make(&ps, &ev.pose);
    if (ev.type != OA_EV_MESSAGE)
        ev.msg.size = sizeof ev.msg;
    ev.size = (uint32_t)n;
    memcpy(out, &ev, n);
    return 1;
}

int hub_wake_due(hub *h, uint64_t now)
{
    int due;
    unsigned lost;
    mutex_lock(&h->mu);
    lost = h->lost;
    h->lost = 0;
    due = h->head != NULL && (!h->woken || now - h->woken_at >= REWAKE_US);
    if (due) {
        h->woken = 1;
        h->woken_at = now;
    }
    mutex_unlock(&h->mu);
    if (lost > 0)
        log_error(TE(adapter_log_events_lost), lost);
    return due;
}

size_t hub_queued(hub *h, size_t *bytes)
{
    size_t n;
    mutex_lock(&h->mu);
    n = h->nq;
    if (bytes)
        *bytes = h->msg_bytes;
    mutex_unlock(&h->mu);
    return n;
}

/* ---- the calls ------------------------------------------------------------------------ */

static hub_cmd *cmd_new(int type, size_t n)
{
    hub_cmd *c = calloc(1, sizeof *c + n);
    if (c != NULL) {
        c->type = type;
        c->n = n;
    }
    return c;
}

static void cmd_push(hub *h, hub_cmd *c)
{
    c->next = NULL;
    if (h->ctail)
        h->ctail->next = c;
    else
        h->chead = c;
    h->ctail = c;
    poke(h);
}

void hub_cmd_free(hub *h, hub_cmd *c)
{
    if (c == NULL)
        return;
    if (c->type == HUB_SEND) {
        mutex_lock(&h->mu);
        h->out_bytes -= sizeof *c + c->n;
        mutex_unlock(&h->mu);
    }
    if (c->login != NULL) {
        crypto_wipe_mem(c->login, sizeof *c->login);
        free(c->login);
    }
    free(c);
}

hub_cmd *hub_take(hub *h)
{
    hub_cmd *c;
    mutex_lock(&h->mu);
    c = h->chead;
    h->chead = h->ctail = NULL;
    h->poked = 0;
    mutex_unlock(&h->mu);
    return c;
}

int hub_connect(hub *h, const oa_login *in)
{
    oa_login l;
    hub_cmd *c;
    size_t pn;
    int r = -1;
    if (in == NULL)
        return -1;
    memset(&l, 0, sizeof l);
    memcpy(&l, in, theirs(in->size, HUB_FIRST(oa_login, reserved), sizeof l));
    pn = l.password ? strlen(l.password) : 0u;
    if (l.role < OA_PILOT || l.role > OA_OBSERVER || l.callsign == NULL || !v2_label_valid(slice_cstr(l.callsign)) ||
        l.cid == 0 || pn >= HUB_PASSWORD_MAX || l.rating < -1 || l.rating > 255)
        return -1;
    c = cmd_new(HUB_CONNECT, 0);
    if (c == NULL)
        return -1;
    c->login = calloc(1, sizeof *c->login);
    if (c->login == NULL) {
        free(c);
        return -1;
    }
    c->login->role = l.role;
    c->login->rating = l.rating > 0 ? l.rating : 1; /* 0 would ask for "suspended" */
    c->login->cid = l.cid;
    c->login->sim_type = l.sim_type;
    memcpy(c->login->callsign, l.callsign, strlen(l.callsign) + 1u);
    conv_clean(c->login->real_name, sizeof c->login->real_name, l.real_name ? l.real_name : "");
    if (pn)
        memcpy(c->login->password, l.password, pn);
    c->login->password_n = pn;
    mutex_lock(&h->mu);
    if (!h->up && h->ends < HUB_ENDS_MAX) {
        h->up = 1;
        c->gen = ++h->gen;
        if (h->gen == 0) /* 0: no session */
            c->gen = h->gen = 1;
        h->st.state = 1;
        h->mine = h->gen;
        /* What the client said since the last login ended is about this one;
         * what is left of that login is not. */
        h->own_new = h->own_new && h->own_gen == 0;
        h->ctl_new = h->ctl_new && h->ctl_gen == 0;
        h->own_gen = h->ctl_gen = h->gen;
        set_callsign(h, l.callsign);
        if (h->sbx != NULL)
            sbxhub_forget(h->sbx);
        cmd_push(h, c);
        c = NULL;
        r = 0;
    }
    mutex_unlock(&h->mu);
    hub_cmd_free(h, c);
    return r;
}

static void end_call(hub *h, int type)
{
    hub_cmd *c = cmd_new(type, 0);
    if (c == NULL)
        return;
    mutex_lock(&h->mu);
    c->gen = h->up ? h->gen : 0u;
    h->up = 0;
    h->mine = 0;
    h->st.state = 0;
    cmd_push(h, c);
    mutex_unlock(&h->mu);
}

void hub_disconnect(hub *h) { end_call(h, HUB_DISCONNECT); }
void hub_abandon(hub *h) { end_call(h, HUB_ABANDON); }

int hub_send(hub *h, const oa_msg *m)
{
    v2_msg v;
    conv_ref to, target;
    hub_cmd *c;
    buf b;
    int r = -1;
    if (m == NULL || conv_out(m, &v, &to, &target) != 0)
        return -1;
    if (m->type == OA_MSG_VOICE_MUTE) {
        int offered;
        mutex_lock(&h->mu);
        offered = h->offered;
        mutex_unlock(&h->mu);
        if (offered != 1)
            return -1;
    }
    buf_init(&b, V2_MSG_MAX);
    if (v2_msg_encode(&b, &v) != V2_MSG_OK || b.err || (c = cmd_new(HUB_SEND, b.len)) == NULL) {
        buf_free(&b);
        return -1;
    }
    memcpy(c->bytes, b.p, b.len);
    buf_free(&b);
    c->to = to;
    c->target = target;
    c->msg_type = m->type;
    mutex_lock(&h->mu);
    h->out_bytes += sizeof *c + c->n;
    if (h->up && h->st.state >= 2 && h->out_bytes <= HUB_OUT_MAX) {
        c->gen = h->gen;
        cmd_push(h, c);
        c = NULL;
        r = 0;
    }
    mutex_unlock(&h->mu);
    hub_cmd_free(h, c);
    return r;
}

int hub_set_own(hub *h, const oa_own *own, uint64_t now)
{
    oa_own o;
    if (own == NULL)
        return -1;
    memset(&o, 0, sizeof o);
    memcpy(&o, own, theirs(own->size, HUB_FIRST(oa_own, reserved), sizeof o));
    if (!track_finite(o.lat) || !track_finite(o.lon) || !track_finite(o.alt_ft) || o.lat < -90.0 || o.lat > 90.0)
        return -1;
    mutex_lock(&h->mu);
    if (h->own_new && h->own_gen == h->mine && h->own.teleported)
        o.teleported = 1; /* the frame it replaces said so */
    h->own = o;
    h->own_t = now;
    h->own_new = 1;
    h->own_gen = h->mine;
    poke(h);
    mutex_unlock(&h->mu);
    return 0;
}

int hub_take_own(hub *h, unsigned gen, oa_own *out, uint64_t *t)
{
    int r;
    mutex_lock(&h->mu);
    r = h->own_new && h->own_gen == gen;
    if (r) {
        *out = h->own;
        *t = h->own_t;
        h->own_new = 0;
    }
    mutex_unlock(&h->mu);
    return r;
}

int hub_set_controller(hub *h, const oa_controller *in)
{
    oa_controller c;
    uint32_t i;
    if (in == NULL)
        return -1;
    memset(&c, 0, sizeof c);
    memcpy(&c, in, theirs(in->size, HUB_FIRST(oa_controller, lon), sizeof c));
    if (c.facility < 0 || c.facility > 6 || c.nfreq > 8u || c.ncentres < 1u || c.ncentres > 4u)
        return -1;
    for (i = 0; i < c.nfreq; i++)
        if (c.freq_khz[i] == 0 || c.freq_khz[i] > V2_MAX_FREQ_KHZ)
            return -1;
    for (i = 0; i < c.ncentres; i++)
        if (!track_finite(c.lat[i]) || !track_finite(c.lon[i]) || c.lat[i] < -90.0 || c.lat[i] > 90.0 || c.lon[i] < -360.0 ||
            c.lon[i] > 360.0)
            return -1;
    mutex_lock(&h->mu);
    h->ctl = c;
    h->ctl_new = 1;
    h->ctl_gen = h->mine;
    poke(h);
    mutex_unlock(&h->mu);
    return 0;
}

int hub_take_controller(hub *h, unsigned gen, oa_controller *out)
{
    int r;
    mutex_lock(&h->mu);
    r = h->ctl_new && h->ctl_gen == gen;
    if (r) {
        *out = h->ctl;
        h->ctl_new = 0;
    }
    mutex_unlock(&h->mu);
    return r;
}

/* ---- status ----------------------------------------------------------------------------- */

void hub_set_status(hub *h, const oa_status *st)
{
    oa_status keep;
    mutex_lock(&h->mu);
    keep = h->st;
    h->st = *st;
    h->st.size = sizeof h->st;
    h->st.state = keep.state;
    h->st.holding = keep.holding;
    memcpy(h->st.callsign, keep.callsign, sizeof keep.callsign);
    mutex_unlock(&h->mu);
}

void hub_set_holding(hub *h, int holding)
{
    mutex_lock(&h->mu);
    h->st.holding = holding;
    mutex_unlock(&h->mu);
}

void hub_get_status(hub *h, oa_status *out)
{
    size_t n = theirs(out->size, HUB_FIRST(oa_status, callsign), sizeof *out);
    mutex_lock(&h->mu);
    h->st.size = (uint32_t)n;
    memcpy(out, &h->st, n);
    mutex_unlock(&h->mu);
}

/* ---- the sweatbox ------------------------------------------------------------------------------ */

void hub_sbx_enable(hub *h, int on)
{
    sbxhub *x = on ? sbxhub_new() : NULL;
    mutex_lock(&h->mu);
    if (h->sbx == NULL) {
        h->sbx = x;
        x = NULL;
    }
    h->sbx_on = on && h->sbx != NULL;
    mutex_unlock(&h->mu);
    sbxhub_free(x);
}

int hub_sbx_wanted(hub *h)
{
    int r;
    mutex_lock(&h->mu);
    r = h->sbx_on;
    mutex_unlock(&h->mu);
    return r;
}

void hub_sbx_view(hub *h, sbxsnap *s)
{
    sbxsnap *old = s;
    int state = s ? s->state : OA_SBX_UNKNOWN;
    int flags = (s && s->server.may_operate ? OA_SBX_MAY_OPERATE : 0) | (s && s->server.may_admin ? OA_SBX_MAY_ADMIN : 0);
    mutex_lock(&h->mu);
    if (h->sbx != NULL)
        old = sbxhub_view(h->sbx, s);
    /* Not known again for a moment after a reconnect: that is nothing to tell. */
    if (h->sbx != NULL && state != OA_SBX_UNKNOWN && (!h->sbx_told || state != h->sbx_state || flags != h->sbx_flags)) {
        hub_node *e = h->n_sbx;
        if (e == NULL && (e = node_new(OA_EV_SWEATBOX, NULL)) != NULL) {
            push(h, e);
            h->n_sbx = e;
        }
        if (e != NULL) {
            e->code = h->sbx_state = state;
            e->flags = h->sbx_flags = flags;
            h->sbx_told = 1;
        } /* else: at the next change of anything */
    }
    mutex_unlock(&h->mu);
    sbxsnap_free(old);
}

void hub_sbx_line(hub *h, const oa_sbx_line *l)
{
    mutex_lock(&h->mu);
    if (h->sbx != NULL)
        sbxhub_line(h->sbx, l);
    mutex_unlock(&h->mu);
}

void hub_sbx_moved(hub *h, uint32_t cmd, size_t done, size_t all)
{
    mutex_lock(&h->mu);
    if (h->sbx != NULL)
        sbxhub_moved(h->sbx, cmd, done, all);
    mutex_unlock(&h->mu);
}

void hub_sbx_fetched(hub *h, uint32_t cmd, char *data, size_t n)
{
    mutex_lock(&h->mu);
    if (h->sbx != NULL) {
        sbxhub_fetched(h->sbx, cmd, data, n);
        data = NULL;
    }
    mutex_unlock(&h->mu);
    free(data);
}

void hub_sbx_status(hub *h, oa_sbx_status *out)
{
    size_t n = theirs(out->size, HUB_FIRST(oa_sbx_status, last_line), sizeof *out);
    oa_sbx_status s;
    memset(&s, 0, sizeof s);
    s.size = (uint32_t)n;
    mutex_lock(&h->mu);
    if (h->sbx != NULL)
        sbxhub_status(h->sbx, &s);
    mutex_unlock(&h->mu);
    memcpy(out, &s, n);
}

size_t hub_sbx_sessions(hub *h, oa_sbx_session *out, size_t item, size_t cap)
{
    size_t n = 0;
    mutex_lock(&h->mu);
    if (h->sbx != NULL)
        n = sbxhub_sessions(h->sbx, out, item, cap);
    mutex_unlock(&h->mu);
    return n;
}

size_t hub_sbx_aircraft(hub *h, oa_sbx_aircraft *out, size_t item, size_t cap)
{
    size_t n = 0;
    mutex_lock(&h->mu);
    if (h->sbx != NULL)
        n = sbxhub_aircraft(h->sbx, out, item, cap);
    mutex_unlock(&h->mu);
    return n;
}

size_t hub_sbx_files(hub *h, oa_sbx_file *out, size_t item, size_t cap)
{
    size_t n = 0;
    mutex_lock(&h->mu);
    if (h->sbx != NULL)
        n = sbxhub_files(h->sbx, out, item, cap);
    mutex_unlock(&h->mu);
    return n;
}

size_t hub_sbx_lines(hub *h, uint64_t after, oa_sbx_line *out, size_t item, size_t cap)
{
    size_t n = 0;
    mutex_lock(&h->mu);
    if (h->sbx != NULL)
        n = sbxhub_lines(h->sbx, after, out, item, cap);
    mutex_unlock(&h->mu);
    return n;
}

void hub_sbx_progress(hub *h, uint32_t cmd, oa_sbx_progress *out)
{
    size_t n = theirs(out->size, HUB_FIRST(oa_sbx_progress, all), sizeof *out);
    oa_sbx_progress p;
    memset(&p, 0, sizeof p);
    p.size = (uint32_t)n;
    mutex_lock(&h->mu);
    if (h->sbx != NULL)
        sbxhub_progress(h->sbx, cmd, &p);
    mutex_unlock(&h->mu);
    memcpy(out, &p, n);
}

int hub_sbx_take(hub *h, uint32_t cmd, void *out, size_t cap, size_t *n)
{
    size_t have = 0;
    int r = 0;
    mutex_lock(&h->mu);
    if (h->sbx != NULL)
        r = sbxhub_take(h->sbx, cmd, out, cap, &have);
    mutex_unlock(&h->mu);
    if (n != NULL)
        *n = have;
    return r;
}

/* Hand c over under a number: the number, or 0 and c is gone. */
static uint32_t sbx_push(hub *h, hub_cmd *c)
{
    const sbxsnap *s;
    uint32_t num = 0;
    if (c == NULL)
        return 0;
    mutex_lock(&h->mu);
    s = h->sbx != NULL ? sbxhub_now(h->sbx) : NULL;
    if (h->up && h->st.state == 2 && s != NULL && s->state >= OA_SBX_OFF)
        num = c->type == HUB_SBX_PUT   ? sbxhub_number(h->sbx, 1, c->n)
              : c->type == HUB_SBX_GET ? sbxhub_number(h->sbx, 2, 0)
                                       : sbxhub_number(h->sbx, 0, 0);
    if (num != 0) {
        c->num = num;
        c->gen = h->gen;
        cmd_push(h, c);
        c = NULL;
    }
    mutex_unlock(&h->mu);
    hub_cmd_free(h, c);
    return num;
}

uint32_t hub_sbx_command(hub *h, uint64_t aircraft, const char *line)
{
    slice l = slice_cstr(line ? line : "");
    hub_cmd *c;
    while (l.n > 0 && l.p[0] == ' ')
        l = slice_drop(l, 1);
    while (l.n > 0 && l.p[l.n - 1u] == ' ')
        l.n--;
    if (l.n == 0 || l.n > OA_SBX_LINE_MAX || !v2_text_valid(l) || (c = cmd_new(HUB_SBX_COMMAND, l.n)) == NULL)
        return 0;
    memcpy(c->bytes, l.p, l.n);
    c->aircraft = aircraft;
    return sbx_push(h, c);
}

static hub_cmd *file_cmd(int type, int kind, const char *name, size_t n)
{
    slice s = slice_cstr(name ? name : "");
    hub_cmd *c;
    if (kind < OA_SBX_AIRPORT || kind > OA_SBX_SAVED || s.n > OA_SBX_NAME_MAX || !v2_sbx_filename_ok(s) ||
        (c = cmd_new(type, n)) == NULL)
        return NULL;
    c->kind = kind;
    memcpy(c->name, s.p, s.n);
    return c;
}

uint32_t hub_sbx_upload(hub *h, int kind, const char *name, const void *data, size_t n)
{
    hub_cmd *c = data != NULL && n > 0 && n <= OA_SBX_FILE_MAX ? file_cmd(HUB_SBX_PUT, kind, name, n) : NULL;
    if (c != NULL)
        memcpy(c->bytes, data, n);
    return sbx_push(h, c);
}

uint32_t hub_sbx_download(hub *h, int kind, const char *name)
{
    return sbx_push(h, file_cmd(HUB_SBX_GET, kind, name, 0));
}

void hub_sbx_cancel(hub *h, uint32_t cmd)
{
    hub_cmd *c = cmd_new(HUB_SBX_CANCEL, 0);
    if (c == NULL)
        return;
    c->num = cmd;
    mutex_lock(&h->mu);
    if (h->sbx != NULL && sbxhub_running(h->sbx, cmd) == 2) {
        c->gen = h->gen;
        cmd_push(h, c);
        c = NULL;
    }
    mutex_unlock(&h->mu);
    hub_cmd_free(h, c);
}

size_t hub_sbx_complete(hub *h, uint64_t aircraft, const char *line, size_t cursor, oa_sbx_completion *out, size_t item,
                        size_t cap)
{
    oa_sbx_completion got[32];
    sbxhelp_ctx x;
    const sbxsnap *s;
    size_t n;
    if (line == NULL || out == NULL)
        return 0;
    n = strlen(line);
    memset(&x, 0, sizeof x);
    x.have_aircraft = aircraft != 0;
    mutex_lock(&h->mu);
    s = h->sbx != NULL ? sbxhub_now(h->sbx) : NULL;
    if (s != NULL) {
        x.sessions = s->sessions;
        x.nsessions = s->nsessions;
        x.ac = s->ac;
        x.nac = s->nac;
        x.files = s->files;
        x.nfiles = s->nfiles;
        x.admin = s->server.may_admin != 0;
    }
    n = sbxhelp_complete(&x, line, cursor < n ? cursor : n, got, cap < 32u ? cap : 32u);
    mutex_unlock(&h->mu);
    return sbx_copy_out(out, item, cap, got, sizeof got[0], n);
}

/* ---- the end ------------------------------------------------------------------------------- */

void hub_free(hub *h)
{
    hub_cmd *c, *nc;
    size_t i;
    if (h == NULL)
        return;
    for (c = h->chead; c != NULL; c = nc) {
        nc = c->next;
        hub_cmd_free(h, c);
    }
    while (h->head != NULL) {
        hub_node *e = h->head;
        unlink_node(h, e);
        node_free(e);
    }
    node_free(h->cur);
    for (i = 0; i < BUCKETS; i++)
        while (h->bucket[i] != NULL) {
            hub_peer *p = h->bucket[i];
            h->bucket[i] = p->hnext;
            free(p);
        }
    sbxhub_free(h->sbx);
    mutex_destroy(&h->mu);
    free(h);
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The v2 client core. See client.h. */
#include "client/client.h"
#include "client/internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/buf.h"
#include "core/log.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "crypto/keytext.h"
#include "net/srv.h"
#include "net/udp.h"
#include "text/client.h"
#include "transport/driver.h"

/* ---- config ----------------------------------------------------------------------- */

void v2c_config_defaults(v2c_config *c)
{
    memset(c, 0, sizeof *c);
    c->role = V2_ROLE_PILOT;
    c->auth = V2_AUTH_PASSWORD;
    c->rating = 1;
    c->client_name = "openfsd-client";
    c->client_version = 1;
    c->reconnect = 1;
    c->reconnect_min_us = 500000u;
    c->reconnect_max_us = 8000000u;
    c->max_aircraft = 8192;
    c->caps = V2C_CAPS;
}

/* Bounded copy that always terminates (AGENTS.md: snprintf only for logs). */
static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap)
        n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

void v2c_home_look(v2c_home *h)
{
    udp_addr ua[V2C_HOME_ADDRS];
    int guess = h->guess, n, i;
    n = srv_resolve(ua, V2C_HOME_ADDRS, h->link.host, h->link.port, JOINLINK_PORT, &guess);
    for (i = 0; i < n; i++)
        tp_addr_from_udp(&h->addr[i], &ua[i]);
    h->n = (uint8_t)n;
    h->guess = guess != 0;
}

int v2c_config_link(v2c_config *cfg, const char *link)
{
    v2c_home h;
    udp_addr literal;
    size_t i;
    memset(&h, 0, sizeof h);
    if (link == NULL || joinlink_parse(slice_cstr(link), &h.link) != 0)
        return -1;
    h.guess = 1; /* will do, there is nothing better yet */
    v2c_home_look(&h);
    if (h.n == 0 || cfg->nservers == V2C_MAX_SERVERS)
        return -1;
    for (i = 0; i < h.n && cfg->nservers < V2C_MAX_SERVERS; i++) {
        tp_peer *p = &cfg->servers[cfg->nservers++];
        memset(p, 0, sizeof *p);
        p->addr = h.addr[i];
        memcpy(p->pub, h.link.pub, 32);
    }
    if (cfg->nhomes < V2C_MAX_SERVERS && udp_addr_parse(&literal, h.link.host, 0) != 0)
        cfg->homes[cfg->nhomes++] = h;
    return 0;
}

/* ---- events ----------------------------------------------------------------------- */

static void emit(v2c *c, v2c_event *ev)
{
    if (c->cfg.on_event)
        c->cfg.on_event(c->cfg.ud, c, ev);
}

void v2c_emit(v2c *c, v2c_event *ev) { emit(c, ev); }

static void emit_simple(v2c *c, v2c_event_type t, int code, const char *text)
{
    v2c_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = t;
    ev.code = code;
    ev.text = text;
    ev.session = c->session;
    emit(c, &ev);
}

/* ---- the view ----------------------------------------------------------------------- */

static size_t hh(uint32_t h, size_t cap) { return (size_t)(h * 2654435761u) & (cap - 1u); }

static int handles_rebuild(v2c *c, size_t cap)
{
    uint32_t *nk = calloc(cap, sizeof *nk);
    size_t i;
    if (nk == NULL)
        return -1;
    for (i = 0; i < c->nac; i++) {
        size_t j;
        if (c->ac[i]->stale)
            continue; /* no handle yet */
        for (j = hh(c->ac[i]->handle, cap); nk[j] != 0; j = (j + 1u) & (cap - 1u)) {
        }
        nk[j] = (uint32_t)i + 1u;
    }
    free(c->hk);
    c->hk = nk;
    c->hcap = cap;
    return 0;
}

v2c_aircraft *v2c_find_handle(v2c *c, uint32_t handle)
{
    size_t j;
    if (c->hcap == 0)
        return NULL;
    for (j = hh(handle, c->hcap); c->hk[j] != 0; j = (j + 1u) & (c->hcap - 1u))
        if (c->ac[c->hk[j] - 1u]->handle == handle)
            return c->ac[c->hk[j] - 1u];
    return NULL;
}

v2c_aircraft *v2c_find_session(v2c *c, uint64_t session)
{
    size_t i;
    for (i = 0; i < c->nac; i++)
        if (c->ac[i]->session == session)
            return c->ac[i];
    return NULL;
}

size_t v2c_count(const v2c *c) { return c->nac; }

void v2c_each(v2c *c, void (*fn)(void *ctx, v2c_aircraft *ac), void *ctx)
{
    size_t i;
    for (i = 0; i < c->nac; i++)
        fn(ctx, c->ac[i]);
}

static void copy_slice(char *dst, size_t cap, slice v)
{
    size_t n = v.n < cap - 1u ? v.n : cap - 1u;
    memcpy(dst, v.p, n);
    dst[n] = '\0';
}

static void handle_add(v2c *c, uint32_t handle, size_t i)
{
    size_t j;
    for (j = hh(handle, c->hcap); c->hk[j] != 0; j = (j + 1u) & (c->hcap - 1u)) {
    }
    c->hk[j] = (uint32_t)i + 1u;
}

/* After a resume the server binds everyone again, with other handles. When the
 * owner is not told of it, those who were in view stay in view meanwhile. */
#define STALE_US 5000000u      /* nobody was bound for so long: the rest has left */
#define STALE_MAX_US 30000000u /* or so long in all */

static void view_again(v2c *c, uint64_t now)
{
    size_t i;
    for (i = 0; i < c->nac; i++) {
        v2c_aircraft *a = c->ac[i];
        a->stale = a->again = 1;
        a->handle = 0;
        a->waiting = a->have_next = 0;
        v2_hist_init(&a->hist);
    }
    c->nstale = c->nac;
    c->stale_at = now + STALE_US;
    c->stale_end = now + STALE_MAX_US;
    if (c->hcap > 0)
        memset(c->hk, 0, c->hcap * sizeof *c->hk);
}

static int same_identity(const v2c_aircraft *a, const v2_handle_bind *b)
{
    return a->kind == b->kind && a->flags == b->flags && a->cid == b->cid && a->rating == b->rating &&
           a->sim_type == b->sim_type && slice_eq_cstr(b->label, a->label) &&
           slice_eq_cstr(b->aircraft, a->aircraft) && slice_eq_cstr(b->real_name, a->real_name);
}

/* Someone from before the resume: 1 if that is who b names. */
static int bound_again(v2c *c, const v2_handle_bind *b, v2c_aircraft **out)
{
    size_t i;
    for (i = 0; i < c->nac && c->nstale > 0; i++) {
        v2c_aircraft *a = c->ac[i];
        if (!a->stale || a->session != b->session)
            continue;
        a->stale = 0;
        a->handle = b->handle;
        handle_add(c, a->handle, i);
        c->nstale--;
        c->stale_at = tp_endpoint_now(c->ep) + STALE_US;
        *out = a;
        return 1;
    }
    return 0;
}

static void on_bind(v2c *c, const v2_handle_bind *b)
{
    v2c_aircraft *a = v2c_find_handle(c, b->handle);
    v2c_event ev;
    if (a == NULL && bound_again(c, b, &a) && same_identity(a, b)) {
        c->st.binds++;
        return; /* nothing new for the owner */
    }
    if (a == NULL) {
        if (c->nac >= c->cfg.max_aircraft)
            return;
        if (c->nac == c->capac) {
            size_t ncap = c->capac ? c->capac * 2u : 64u;
            v2c_aircraft **na = realloc(c->ac, ncap * sizeof *na);
            if (na == NULL)
                return;
            c->ac = na;
            c->capac = ncap;
        }
        if ((c->nac + 1u) * 2u > c->hcap && handles_rebuild(c, c->hcap ? c->hcap * 2u : 128u) != 0)
            return;
        a = calloc(1, sizeof *a);
        if (a == NULL)
            return;
        a->handle = b->handle;
        v2_hist_init(&a->hist);
        c->ac[c->nac++] = a;
        handle_add(c, a->handle, c->nac - 1u);
    } else if (a->session != b->session) {
        /* A handle rebound to someone else: forget the old state. */
        a->have_state = a->waiting = 0;
        a->again = a->have_next = 0;
        v2_hist_init(&a->hist);
        memset(&a->pdelta, 0, sizeof a->pdelta);
        memset(&a->ground, 0, sizeof a->ground);
    }
    a->session = b->session;
    a->kind = b->kind;
    a->flags = b->flags;
    copy_slice(a->label, sizeof a->label, b->label);
    a->cid = b->cid;
    a->rating = b->rating;
    a->sim_type = b->sim_type;
    copy_slice(a->aircraft, sizeof a->aircraft, b->aircraft);
    copy_slice(a->real_name, sizeof a->real_name, b->real_name);
    c->st.binds++;
    memset(&ev, 0, sizeof ev);
    ev.type = V2C_EV_BIND;
    ev.ac = a;
    emit(c, &ev);
}

/* SESSION_NAME: who someone out of view is. The newest V2C_NAMES are kept,
 * also over a reconnect: ids are never given to someone else. */
static void on_name(v2c *c, const v2_session_name *n)
{
    v2c_aircraft *a = v2c_find_session(c, n->session);
    size_t i, k = 0;
    if (a != NULL && !slice_eq_cstr(n->label, a->label)) {
        /* In view, and its new HANDLE_BIND is still on the way. */
        v2c_event ev;
        copy_slice(a->label, sizeof a->label, n->label);
        memset(&ev, 0, sizeof ev);
        ev.type = V2C_EV_BIND;
        ev.ac = a;
        emit(c, &ev);
    }
    if (c->names == NULL && (c->names = calloc(V2C_NAMES, sizeof *c->names)) == NULL)
        return;
    for (i = 0; i < V2C_NAMES; i++) {
        if (c->names[i].session == n->session) {
            k = i;
            break;
        }
        if (c->names[i].at < c->names[k].at)
            k = i;
    }
    c->names[k].session = n->session;
    c->names[k].kind = n->kind;
    c->names[k].at = ++c->name_at;
    copy_slice(c->names[k].label, sizeof c->names[k].label, n->label);
}

const char *v2c_callsign(v2c *c, uint64_t session, uint8_t *kind)
{
    const v2c_aircraft *a;
    size_t i;
    uint8_t none;
    if (kind == NULL)
        kind = &none;
    if (session == 0)
        return NULL;
    if (session == c->session) {
        *kind = c->cfg.role;
        return c->label;
    }
    if ((a = v2c_find_session(c, session)) != NULL) {
        *kind = a->kind;
        return a->label;
    }
    for (i = 0; c->names != NULL && i < V2C_NAMES; i++)
        if (c->names[i].session == session) {
            *kind = c->names[i].kind;
            return c->names[i].label;
        }
    return NULL;
}

static void drop_aircraft(v2c *c, size_t i, int reason, int quiet)
{
    v2c_aircraft *a = c->ac[i];
    if (!quiet) {
        v2c_event ev;
        memset(&ev, 0, sizeof ev);
        ev.type = V2C_EV_UNBIND;
        ev.ac = a;
        ev.code = reason;
        emit(c, &ev);
    }
    c->ac[i] = c->ac[--c->nac];
    c->nstale -= a->stale;
    free(a);
    (void)handles_rebuild(c, c->hcap ? c->hcap : 128u);
    c->st.unbinds++;
}

static void on_unbind(v2c *c, const v2_handle_unbind *u)
{
    size_t i;
    for (i = 0; i < c->nac; i++)
        if (c->ac[i]->handle == u->handle && !c->ac[i]->stale) {
            drop_aircraft(c, i, u->reason, 0);
            return;
        }
}

static void clear_view(v2c *c)
{
    while (c->nac > 0)
        drop_aircraft(c, c->nac - 1u, V2_UNBIND_OUT_OF_VIEW, 0);
}

/* Who was not bound again has left meanwhile. Returns when to look again. */
static uint64_t stale_drop(v2c *c, uint64_t now)
{
    uint64_t due = c->stale_at < c->stale_end ? c->stale_at : c->stale_end;
    size_t i;
    if (c->nstale == 0 || !v2c_up(c))
        return UINT64_MAX; /* without a server nobody knows */
    if (now < due)
        return due;
    for (i = c->nac; i-- > 0;)
        if (c->ac[i]->stale)
            drop_aircraft(c, i, V2_UNBIND_OUT_OF_VIEW, 0);
    return UINT64_MAX;
}

int v2c_pose(const v2c *c, const v2c_aircraft *a, uint64_t now, v2_pose *out)
{
    if (!a->have_state)
        return -1;
    v2_blend_pose(&a->blend, &a->m, v2c_network_ms(c, now), out);
    return 0;
}

/* ---- time --------------------------------------------------------------------------- */

/* A sample of the server's clock is wrong by at most half its round trip
 * (docs/protocol-v2-transport.md, "Network time"), so an estimate is an
 * interval, and grows with its age as the two clocks drift apart.
 *
 * A new connection (reconnect, resume, failover) may lead to a server whose
 * network time differs from the last one's. Its time is settled once, before
 * the first state is stamped with it or shown by it: if the old estimate is
 * the narrower interval and the two overlap, it stays; otherwise the new one
 * counts, and every time kept from before moves by the difference, so that
 * no aircraft does. After that the server's time is one and the same, and
 * what a better sample corrects is eased in. */
#define EASE_US 1000000   /* a small correction takes this long ... */
#define EASE_RATE 20      /* ... a larger one runs at 1/20 */
#define DRIFT_DIV 5000u   /* 200 ppm */

int64_t v2c_clock_at(const v2c_clock *k, uint64_t now)
{
    int64_t d = k->to_us - k->from_us, a = d < 0 ? -d : d, m;
    int64_t el = now > k->at ? (int64_t)(now - k->at) : 0;
    if (a > EASE_US / EASE_RATE)
        m = el / EASE_RATE;
    else
        m = el < EASE_US ? a * el / EASE_US : a;
    return m >= a ? k->to_us : k->from_us + (d < 0 ? -m : m);
}

const v2c_clock *v2c_clock_of(const v2c *c) { return &c->clk; }

uint32_t v2c_network_ms(const v2c *c, uint64_t now)
{
    return (uint32_t)((uint64_t)((int64_t)now + v2c_clock_at(&c->clk, now)) / 1000u);
}

int v2c_time_valid(const v2c *c) { return c->time_set || (c->quiet_until != 0 && c->time_known); }

/* The time own states are stamped with: the same, but while a large
 * correction is eased in never so far off that the server refuses them. */
static uint32_t own_ms(const v2c *c, uint64_t now)
{
    const int64_t ahead = V2_T0_AHEAD_MS * 1000 / 2, behind = V2_T0_BEHIND_MS * 1000 / 2;
    int64_t off = v2c_clock_at(&c->clk, now), to = c->clk.to_us;
    off = off > to + ahead ? to + ahead : off < to - behind ? to - behind : off;
    return (uint32_t)((uint64_t)((int64_t)now + off) / 1000u);
}

/* The offset is off from now on: eased in, or (move) at once, with
 * everything timed by the old one moved along. */
static void set_clock(v2c *c, int64_t off, int move, uint64_t now)
{
    int64_t cur = c->time_known ? v2c_clock_at(&c->clk, now) : off;
    uint32_t ms = 0;
    v2c_event ev;
    size_t i;
    if (move) {
        int64_t d = v2_rdiv(off - cur, 1000);
        cur += d * 1000;
        ms = (uint32_t)(uint64_t)d;
    }
    c->clk.from_us = cur;
    c->clk.to_us = off;
    c->clk.at = now;
    for (i = 0; i < c->nac && ms != 0; i++) {
        v2c_aircraft *a = c->ac[i];
        a->pdelta.t0 += ms;
        a->ground.t0 += ms;
        if (a->have_state) {
            a->m.t0 += ms;
            a->blend.start += ms;
            a->last_ms += ms;
        }
    }
    memset(&ev, 0, sizeof ev);
    ev.type = V2C_EV_TIME;
    ev.code = v2_time_diff(ms, 0);
    emit(c, &ev);
}

static void shown_first(v2c *c, v2c_aircraft *a, uint32_t nowms);

static void on_time_sample(v2c *c, const tp_event *ev, uint64_t now)
{
    uint64_t err = ev->rtt_us / 2u, old = c->time_err_us + (now - c->time_at) / DRIFT_DIV;
    int64_t d = ev->offset_us - c->clk.to_us;
    int settled = c->time_set;
    size_t i;
    c->time_samples++;
    if (!settled && ev->sample_rtt_us > TP_TIME_SLOW_US && c->time_samples < 2)
        return; /* maybe far off: the better of two, and the transport asks again at once */
    c->time_set = 1;
    if (!c->time_kept || old > err || (uint64_t)(d < 0 ? -d : d) > old + err) {
        if (!c->time_known || c->time_kept || d != 0) {
            set_clock(c, ev->offset_us, !settled, now);
            c->time_at = now;
        }
        c->time_err_us = err;
        c->time_known = 1;
        c->time_kept = 0;
    }
    for (i = 0; i < c->nac && !settled; i++) {
        v2c_aircraft *a = c->ac[i];
        if (a->waiting) {
            shown_first(c, a, v2c_network_ms(c, now));
        } else if (a->have_next) {
            v2_motion m = a->next;
            a->have_next = 0;
            (void)v2c_apply_state(c, a, &m, v2c_network_ms(c, now));
        }
    }
}

/* ---- datagrams in ------------------------------------------------------------------- */

static void on_state(v2c *c, const uint8_t *p, size_t n, uint64_t now)
{
    v2_state_reader r;
    v2_state_rec rec;
    uint32_t nowms = v2c_network_ms(c, now);
    int k;
    if (v2_state_open(&r, p, n) != 0)
        return;
    c->st.states_rx++;
    while ((k = v2_state_next(&r, &rec)) == 1) {
        v2c_aircraft *a = v2c_find_handle(c, rec.handle);
        v2_motion m;
        const v2_motion *newest;
        (void)newest;
        c->st.records_rx++;
        if (a == NULL) {
            c->st.records_dropped++; /* unknown handle: dropped (its bind is on the way) */
            continue;
        }
        if (rec.delta) {
            const v2_motion *base = v2_hist_find(&a->hist, rec.base_seq);
            if (base == NULL || v2_state_resolve(&rec, base, NULL, &m) != 0) {
                c->st.records_dropped++;
                continue;
            }
        } else if (v2_state_resolve(&rec, NULL, a->have_state || a->waiting ? &a->m.disc : NULL, &m) != 0) {
            c->st.records_dropped++;
            continue;
        }
        newest = v2_hist_newest(&a->hist);
        v2_hist_put(&a->hist, &m);
        /* An older one (reordered, or a peer sent it directly first) is
         * kept as a baseline only. */
        (void)v2c_apply_state(c, a, &m, nowms);
    }
}

static void emit_state(v2c *c, v2c_aircraft *a, uint32_t nowms, int soft)
{
    v2c_event ev;
    a->last_ms = nowms;
    a->updates++;
    memset(&ev, 0, sizeof ev);
    ev.type = V2C_EV_STATE;
    ev.ac = a;
    ev.code = soft;
    emit(c, &ev);
}

static void shown_first(v2c *c, v2c_aircraft *a, uint32_t nowms)
{
    memset(&a->blend, 0, sizeof a->blend);
    a->waiting = 0;
    a->have_state = 1;
    emit_state(c, a, nowms, 0);
}

/* Whether m says something newer of a than what a shows. A server that was
 * started again may number the states of its own aircraft afresh, so the first
 * one after a resume goes by its time as well. */
static int is_newer(const v2c_aircraft *a, const v2_motion *m)
{
    return v2_seq_diff(m->seq, a->m.seq) > 0 || (a->again && v2_time_diff(m->t0, a->m.t0) > 0);
}

int v2c_apply_state(v2c *c, v2c_aircraft *a, const v2_motion *m, uint32_t nowms)
{
    if (a->again && a->have_state && !c->time_set) {
        a->next = *m; /* its time means nothing yet: on_time_sample */
        a->have_next = 1;
        return 0;
    }
    if ((a->have_state || a->waiting) && !is_newer(a, m))
        return 1;
    if (a->have_state) {
        v2_pose shown;
        int soft = a->again;
        v2_blend_pose(&a->blend, &a->m, nowms, &shown);
        if (soft)
            v2_blend_soft(&a->blend, &shown, m, nowms);
        else
            v2_blend_start(&a->blend, &shown, m, nowms, 50u, 30u);
        a->again = 0;
        a->m = *m;
        emit_state(c, a, nowms, soft);
    } else {
        a->again = 0;
        a->m = *m;
        if (c->time_set)
            shown_first(c, a, nowms);
        else
            a->waiting = 1; /* m.t0 means nothing yet: on_time_sample */
    }
    return 0;
}

static void on_demand(v2c *c, const uint8_t *p, size_t n)
{
    v2_demand_reader r;
    uint32_t handle;
    v2_demand d;
    if (v2_demand_open(&r, p, n) != 0)
        return;
    while (v2_demand_next(&r, &handle, &d) == 1) {
        if (handle != 0)
            continue;
        if (c->have_demand_seq && v2_seq_diff(d.seq, c->demand_seq) <= 0)
            continue;
        c->demand = d;
        c->demand_seq = d.seq;
        c->have_demand = 1;
        c->have_demand_seq = 1;
        v2_filter_set_demand(&c->f, &d);
        c->st.demands_rx++;
        emit_simple(c, V2C_EV_DEMAND, 0, NULL);
    }
}

const v2_demand *v2c_demand(const v2c *c) { return &c->demand; }

/* ---- own state out ----------------------------------------------------------------- */

static int send_state(v2c *c, const v2_motion *m)
{
    uint8_t body[V2_STATE_HEADER + V2_STATE_RECORD_MAX];
    v2_state_writer w;
    size_t len;
    int with_disc = !c->have_acked_disc || !v2_discrete_eq(&c->acked_disc, &m->disc);
    v2_state_begin(&w, body, sizeof body, m->t0);
    if (v2_state_put_full(&w, 0, m, with_disc) != 0)
        return -1;
    len = v2_state_end(&w);
    if (tp_conn_queue_datagram(c->conn, V2_DGRAM_STATE, body, len, 0, V2C_COOKIE(V2C_COOKIE_STATE, m->seq)) != 0)
        return -1;
    c->sent[m->seq % SENT_RING].used = 1;
    c->sent[m->seq % SENT_RING].m = *m;
    return 0;
}

static int own_uplink(v2c *c, const v2_motion *truth);

int v2c_set_own(v2c *c, const v2_motion *truth, uint64_t now)
{
    v2_motion t = *truth;
    int r;
    if (!v2c_online(c) || !v2c_time_valid(c))
        return -1;
    t.t0 = own_ms(c, now);
    if (!v2c_up(c) || !c->time_set) {
        v2c_p2p_frame(c, &t, 0, now); /* no server right now; peers are still there */
        return 0;
    }
    r = own_uplink(c, &t);
    v2c_p2p_frame(c, &t, r == 1, now); /* each peer has a filter of its own */
    return r;
}

int v2c_own_arrived(const v2c *c, v2_motion *out)
{
    if (!c->f.have_got)
        return -1;
    *out = c->f.got;
    return 0;
}

/* The uplink's filter (the edge is one destination; each peer another). */
static int own_uplink(v2c *c, const v2_motion *truth)
{
    v2_motion t = *truth, out;
    if (c->newest_lost) {
        /* Latest-state reliability: the newest state was lost and nothing
         * newer replaced it. A copy would be stale by now, so the filter
         * starts over and sends the current state in full. */
        v2_filter_lost(&c->f);
        c->newest_lost = 0;
        c->st.states_resent++;
    }
    if (v2_filter_step(&c->f, &t, &out) == 0)
        return 0;
    out.seq = ++c->seq;
    if (send_state(c, &out) != 0)
        return 0; /* the filter fires again next frame */
    v2_filter_commit(&c->f, &out);
    c->newest = out;
    c->have_newest = 1;
    c->newest_lost = 0;
    c->st.states_sent++;
    return 1;
}

static void on_dgram_outcome(v2c *c, uint64_t cookie, int acked)
{
    uint16_t seq = (uint16_t)cookie;
    if (V2C_COOKIE_KIND(cookie) != V2C_COOKIE_STATE)
        return; /* not a state: says nothing about what the server knows of us */
    if (acked) {
        const sent_rec *s = &c->sent[seq % SENT_RING];
        if (s->used && s->m.seq == seq) {
            c->acked_disc = s->m.disc;
            c->have_acked_disc = 1;
            v2_filter_arrived(&c->f, &s->m);
        }
        return;
    }
    if (c->have_newest && seq == c->newest.seq)
        c->newest_lost = 1; /* the next frame sends the current state in full */
}

/* ---- the connection ------------------------------------------------------------------ */

int v2c_up(const v2c *c) { return c->state == C_ONLINE && c->conn != NULL; }

int v2c_send_msg(v2c *c, const v2_msg *m)
{
    buf_reset(&c->mb);
    if (c->away && m->type != V2_MSG_SERVER_AWAY)
        return -1; /* we said that nothing more comes */
    if (c->conn == NULL || v2_msg_encode(&c->mb, m) != V2_MSG_OK || c->mb.err)
        return -1;
    if (tp_conn_send_message(c->conn, c->mb.p, c->mb.len) != 0)
        return -1;
    c->st.messages_tx++;
    return 0;
}

/* What the user reads. A user who chose nothing in the program goes on with
 * the language of their account on a server that has not read it. */
static void send_language(v2c *c)
{
    v2_msg m;
    const char *account = c->account_known ? c->account_language : "";
    if (c->language[0] == '\0' || c->conn == NULL || !(c->server_caps & V2_CAP_LANGUAGE))
        return;
    v2_msg_init(&m, V2_MSG_LANGUAGE);
    m.u.language.chosen = c->language_chosen;
    m.u.language.tag = slice_cstr(!c->language_chosen && account[0] != '\0' ? account : c->language);
    (void)v2c_send_msg(c, &m);
}

void v2c_set_language(v2c *c, const char *tag, int chosen)
{
    copy_str(c->language, sizeof c->language, tag != NULL ? tag : "");
    c->language_chosen = chosen != 0;
    if (!c->login_due)
        send_language(c);
}

const char *v2c_account_language(const v2c *c) { return c->account_known ? c->account_language : NULL; }

static void send_login(v2c *c)
{
    v2_msg m;
    uint8_t hash[64], dsec[96];
    v2_msg_init(&m, V2_MSG_CLIENT_INFO);
    m.u.client_info.name = slice_cstr(c->client_name);
    m.u.client_info.version = c->cfg.client_version;
    m.u.client_info.cid = c->cfg.cid;
    m.u.client_info.caps = c->cfg.caps;
    (void)v2c_send_msg(c, &m);
    c->login_due = 0;
    send_language(c); /* before the login: its answer is in it */
    v2_msg_init(&m, V2_MSG_LOGIN);
    m.u.login.role = c->cfg.role;
    m.u.login.cid = c->cfg.cid;
    m.u.login.label = slice_cstr(c->label);
    m.u.login.real_name = slice_cstr(c->real_name);
    m.u.login.rating = c->cfg.rating;
    m.u.login.sim_type = c->cfg.sim_type;
    m.u.login.fsd_rev = c->cfg.fsd_rev;
    if (c->token_len > 0 && !c->token_refused) {
        m.u.login.auth = V2_AUTH_RESUME;
        m.u.login.secret = slice_make((const char *)c->token, c->token_len);
    } else if (c->have_dev && c->dev_login && !c->dev_refused && c->conn != NULL &&
               tp_conn_handshake_hash(c->conn, hash) == 0) {
        /* Device key: the public key, then a signature over this
         * connection's handshake hash (no password leaves the machine). */
        memcpy(dsec, c->dev_secret + 32, 32);
        ed25519_sign(dsec + 32, c->dev_secret, hash, sizeof hash);
        m.u.login.auth = V2_AUTH_DEVICE;
        m.u.login.secret = slice_make((const char *)dsec, sizeof dsec);
    } else {
        m.u.login.auth = c->cfg.auth;
        m.u.login.secret = slice_make(c->secret, c->secret_len);
    }
    c->login_auth = m.u.login.auth;
    (void)v2c_send_msg(c, &m);
    crypto_wipe_mem(dsec, sizeof dsec);
    c->state = C_LOGIN;
}

/* ---- a server that restarts or moves ---------------------------------------------------- */

/* Tries to reach a server that is away, on average so often: it may be back at
 * any moment, and a new one takes everybody within a second or two. */
#define QUIET_TRY_US 500000u
#define AWAY_SILENT_US 1500000u /* one that said it goes, and is silent for so long, has gone */
/* The server takes 20 messages a second and bursts of 100 (see voice.c). */
#define LATER_US 100000u
#define LATER_BURST 50u
#define LATER_FULL_US 50000u    /* the send buffer is full: again after this */
#define LATER_WAIT_US 150000u  /* after a login: some of its ticks */

static uint64_t jitter(v2c *c, uint64_t d);

/* From now on the owner is told nothing for s seconds, if we can come back. */
static void quiet_begin(v2c *c, unsigned s, uint64_t now)
{
    uint64_t until = now + (uint64_t)(s < V2C_QUIET_MAX_S ? s : V2C_QUIET_MAX_S) * 1000000u;
    if (s == 0 || !c->cfg.reconnect || c->token_len == 0 || c->token_refused || !v2c_up(c))
        return;
    if (until > c->quiet_until)
        c->quiet_until = until;
    if (tp_conn_established(c->conn)) {
        tp_conn_get_stats(c->conn, &c->last);
        c->have_last = 1;
    }
}

static void later_drop(v2c *c)
{
    buf_free(&c->later);
    buf_init(&c->later, 2u * V2C_LATER_MAX);
    c->later_off = 0;
}

/* It has not come back in time, or not to our session: the owner hears of it. */
static void quiet_over(v2c *c)
{
    if (c->quiet_until == 0)
        return;
    c->quiet_until = 0;
    c->shown_caps = 0;
    c->have_last = 0;
    v2c_voice_forget(c);
    v2c_p2p_offline(c);
    emit_simple(c, V2C_EV_OFFLINE, 1, "");
}

/* SERVER_AWAY. What we sent before the answer has reached the server when the
 * answer has. */
static void on_away(v2c *c, const v2_server_away *a, uint64_t now)
{
    v2_msg m;
    if (!v2c_up(c))
        return;
    if (a->kind == V2_AWAY_STAYS) {
        c->away = 0;
        c->quiet_until = 0;
        return; /* v2c_poll sends what has waited */
    }
    v2_msg_init(&m, V2_MSG_SERVER_AWAY);
    m.u.away = *a;
    (void)v2c_send_msg(c, &m);
    c->away = 1;
    quiet_begin(c, a->quiet_s, now);
}

/* For the server that comes next. */
static int put_by(v2c *c, const v2_msg *m)
{
    unsigned char n[4];
    size_t left = c->later.len - c->later_off, i;
    buf_reset(&c->mb);
    if (v2_msg_encode(&c->mb, m) != V2_MSG_OK || c->mb.err || left + sizeof n + c->mb.len > V2C_LATER_MAX)
        return -1;
    buf_consume(&c->later, c->later_off);
    c->later_off = 0;
    for (i = 0; i < sizeof n; i++)
        n[i] = (unsigned char)(c->mb.len >> (24u - 8u * i));
    buf_put(&c->later, n, sizeof n);
    buf_put(&c->later, c->mb.p, c->mb.len);
    if (c->later.err) {
        c->later.err = 0;
        c->later.len = left;
        return -1;
    }
    return 0;
}

static int has_later(const v2c *c) { return c->later_off < c->later.len; }

/* Sends what has waited, in its order. Returns when to go on. */
static uint64_t later_send(v2c *c, uint64_t now)
{
    if (!v2c_up(c) || c->away || !has_later(c))
        return UINT64_MAX;
    if (now < c->later_from)
        return c->later_from;
    if (c->later_at + (uint64_t)LATER_BURST * LATER_US < now)
        c->later_at = now - (uint64_t)LATER_BURST * LATER_US;
    while (has_later(c)) {
        const unsigned char *p = (const unsigned char *)c->later.p + c->later_off;
        size_t n = (size_t)p[0] << 24 | (size_t)p[1] << 16 | (size_t)p[2] << 8 | p[3];
        if (c->later_at + LATER_US > now)
            return c->later_at + LATER_US;
        if (tp_conn_send_message(c->conn, p + 4, n) != 0)
            return now + LATER_FULL_US;
        c->st.messages_tx++;
        c->later_off += 4u + n;
        c->later_at += LATER_US;
    }
    buf_reset(&c->later);
    c->later_off = 0;
    return UINT64_MAX;
}

/* What is due while the server is away, or about to go. Returns when to look
 * again. */
static uint64_t quiet_poll(v2c *c, uint64_t now)
{
    uint64_t next = UINT64_MAX;
    if (c->away && v2c_up(c)) {
        tp_conn_stats cs;
        tp_conn_get_stats(c->conn, &cs);
        next = cs.last_rx_us + AWAY_SILENT_US;
        if (now >= next) {
            tp_conn_migrate(c->conn, now); /* its goodbye was lost */
            next = now;
        }
    }
    if (c->quiet_until == 0)
        return next;
    if (now >= c->quiet_until && v2c_up(c)) { /* it is still there after all */
        c->away = 0;
        c->quiet_until = 0;
        return UINT64_MAX;
    }
    if (now >= c->quiet_until) {
        quiet_over(c);
        return UINT64_MAX;
    }
    if (c->state == C_CONNECTING && c->conn != NULL) {
        if (now >= c->kick_at) {
            tp_conn_kick(c->conn, now);
            c->kick_at = now + jitter(c, QUIET_TRY_US);
        }
        next = c->kick_at < next ? c->kick_at : next;
    }
    return c->quiet_until < next ? c->quiet_until : next;
}

/* ---- names of servers ---------------------------------------------------------------- */

#define HOME_FIRST_US 1000000u /* a server that only restarted is back by then */
#define HOME_WAIT_US 2000000u
#define HOME_WAIT_MAX_US 30000000u
#define HOME_WAIT_QUIET_US 4000000u /* the server said that it moves: its name will say where to */

/* Nobody answers, from now on. */
static void home_watch(v2c *c, uint64_t now)
{
    if (c->cfg.nhomes == 0 || c->home_at != 0)
        return;
    c->home_at = now + HOME_FIRST_US;
    c->home_wait = HOME_WAIT_US;
}

uint64_t v2c_home_next(const v2c *c)
{
    return c->home_at != 0 && (c->state == C_CONNECTING || c->state == C_WAIT) ? c->home_at : UINT64_MAX;
}

int v2c_home_due(const v2c *c, uint64_t now) { return now >= v2c_home_next(c); }

void v2c_home_asked(v2c *c, uint64_t now)
{
    uint64_t most = c->quiet_until != 0 ? HOME_WAIT_QUIET_US : HOME_WAIT_MAX_US;
    c->home_at = now + (c->home_wait < most ? c->home_wait : most);
    c->home_wait = c->home_wait * 2u > most ? most : c->home_wait * 2u;
}

/* A server's address, as we reach it. 0, or -1: this host cannot. */
static int place(v2c *c, tp_addr *a)
{
    int via = v2c_net_via(c, a->family);
    a->via = (uint16_t)(via > 0 ? via : 0);
    return via < 0 ? -1 : 0;
}

/* Whichever of our sockets it is reached by. */
static int same_place(const tp_addr *a, const tp_addr *b)
{
    return a->family == b->family && a->port == b->port && memcmp(a->ip, b->ip, sizeof a->ip) == 0;
}

static int among(const tp_addr *a, const tp_addr *l, size_t n)
{
    while (n > 0)
        if (same_place(a, &l[--n]))
            return 1;
    return 0;
}

/* Takes a server out of the list. Whether it was there. */
static int drop_server(v2c *c, const tp_addr *a, const uint8_t pub[32])
{
    size_t i;
    for (i = 0; i < c->cfg.nservers; i++) {
        if (!same_place(&c->cfg.servers[i].addr, a) || memcmp(c->cfg.servers[i].pub, pub, 32) != 0)
            continue;
        c->cfg.nservers--;
        memmove(&c->cfg.servers[i], &c->cfg.servers[i + 1u], (c->cfg.nservers - i) * sizeof c->cfg.servers[0]);
        return 1;
    }
    return 0;
}

void v2c_home_found(v2c *c, size_t i, const tp_addr *a, size_t n, uint64_t now)
{
    v2c_home *h;
    tp_peer fresh[V2C_HOME_ADDRS];
    size_t k, nf = 0;
    int less = 0;
    if (i >= c->cfg.nhomes || n == 0 || v2c_home_next(c) == UINT64_MAX)
        return; /* a server answered meanwhile */
    if (n > V2C_HOME_ADDRS)
        n = V2C_HOME_ADDRS;
    h = &c->cfg.homes[i];
    for (k = 0; k < n; k++) {
        if (among(&a[k], h->addr, h->n))
            continue;
        memset(&fresh[nf], 0, sizeof fresh[nf]);
        fresh[nf].addr = a[k];
        memcpy(fresh[nf].pub, h->link.pub, 32);
        if (place(c, &fresh[nf].addr) == 0)
            nf++;
    }
    /* Where the name pointed before is out of date. */
    for (k = 0; k < h->n; k++)
        if (!among(&h->addr[k], a, n) && (nf > 0 || c->cfg.nservers > 1u))
            less |= drop_server(c, &h->addr[k], h->link.pub);
    memcpy(h->addr, a, n * sizeof *a);
    h->n = (uint8_t)n;
    if (nf == 0) {
        if (less && c->conn != NULL)
            (void)tp_conn_set_servers(c->conn, c->cfg.servers, c->cfg.nservers);
        return;
    }
    for (k = nf; k-- > 0;) { /* to the front, in their order */
        (void)drop_server(c, &fresh[k].addr, h->link.pub); /* a server had told us already: it only comes first now */
        if (c->cfg.nservers == V2C_MAX_SERVERS)
            c->cfg.nservers--;
        memmove(&c->cfg.servers[1], &c->cfg.servers[0], c->cfg.nservers * sizeof c->cfg.servers[0]);
        c->cfg.servers[0] = fresh[k];
        c->cfg.nservers++;
    }
    log_info(TE(client_log_server_moved), h->link.host);
    c->retry_us = c->cfg.reconnect_min_us;
    if (c->state == C_WAIT) {
        c->retry_at = now;
    } else if (c->conn != NULL) {
        /* A list of one, and it is next whichever was tried so far. */
        (void)tp_conn_set_servers(c->conn, &fresh[0], 1);
        tp_conn_migrate(c->conn, now);
        if (c->conn != NULL)
            (void)tp_conn_set_servers(c->conn, c->cfg.servers, c->cfg.nservers);
    }
}

/* ---- connecting ------------------------------------------------------------------------ */

/* A delay of d scaled by a random factor in [0.5, 1.5): clients dropped
 * together (a server restart) must not come back together. */
static uint64_t jitter(v2c *c, uint64_t d)
{
    uint32_t r = 0;
    if (c->cfg.random)
        c->cfg.random(c->cfg.random_ud, &r, sizeof r);
    else
        (void)crypto_random(&r, sizeof r);
    return d / 2u + (uint64_t)((double)d * ((double)r / 4294967296.0));
}

static void connect_now(v2c *c, uint64_t now)
{
    home_watch(c, now);
    c->conn = tp_endpoint_connect(c->ep, now, c->cfg.servers, c->cfg.nservers, NULL, 0, NULL, 0, c);
    c->server_caps = 0;
    if (c->quiet_until == 0)
        c->shown_caps = 0;
    c->login_due = 0;
    c->away = 0;
    c->kick_at = now + jitter(c, QUIET_TRY_US);
    v2c_voice_reset(c);
    if (c->conn == NULL) {
        c->state = C_WAIT;
        c->retry_at = now + c->retry_us;
        return;
    }
    c->state = C_CONNECTING;
}

static void schedule_retry(v2c *c, uint64_t now)
{
    c->state = C_WAIT;
    if (c->quiet_until != 0) { /* soon, and at a steady rate; a busy server is given time */
        c->retry_at = now + jitter(c, (uint64_t)QUIET_TRY_US * (1u + (c->busy < 5u ? c->busy : 5u)));
        return;
    }
    c->retry_at = now + jitter(c, c->retry_us);
    c->retry_us *= 2u;
    if (c->retry_us > c->cfg.reconnect_max_us)
        c->retry_us = c->cfg.reconnect_max_us;
}

/* Tell the server the own pressure altitude difference if it is due.
 * Returns when to look again. */
static uint64_t pdelta_send(v2c *c, uint64_t now)
{
    int32_t d = c->pd_want - c->pd_sent;
    v2_msg m;
    if (c->state != C_ONLINE || c->cfg.role != V2_ROLE_PILOT || !(c->server_caps & V2_CAP_PRESSURE_DELTA))
        return UINT64_MAX;
    if (c->pd_known && (d == 0 || (d > -V2_PDELTA_STEP_FT && d < V2_PDELTA_STEP_FT && c->pd_want != 0)))
        return UINT64_MAX;
    if (c->pd_at != 0 && now < c->pd_at + V2_PDELTA_MIN_MS * 1000u)
        return c->pd_at + V2_PDELTA_MIN_MS * 1000u;
    v2_msg_init(&m, V2_MSG_PRESSURE_DELTA);
    m.u.pdelta.delta_ft = c->pd_want;
    c->pd_at = now;
    if (v2c_send_msg(c, &m) != 0)
        return now + V2_PDELTA_MIN_MS * 1000u; /* the send buffer is full: later */
    c->pd_sent = c->pd_want;
    c->pd_known = 1;
    return UINT64_MAX;
}

void v2c_set_pressure_delta(v2c *c, double delta_ft, uint64_t now)
{
    c->pd_want = 0;
    if (delta_ft >= -V2_PDELTA_MAX_FT && delta_ft <= V2_PDELTA_MAX_FT) /* false for NaN */
        c->pd_want = (int32_t)(delta_ft + (delta_ft < 0 ? -0.5 : 0.5));
    (void)pdelta_send(c, now);
}

/* The same for the terrain below it. */
static uint64_t ground_send(v2c *c, uint64_t now)
{
    int32_t d = c->gr_want - c->gr_sent;
    v2_msg m;
    if (c->state != C_ONLINE || c->cfg.role != V2_ROLE_PILOT || !(c->server_caps & V2_CAP_GROUND))
        return UINT64_MAX;
    if (c->gr_known && c->gr_want_known == c->gr_sent_known &&
        (!c->gr_want_known || (d > -V2_GROUND_STEP_FT && d < V2_GROUND_STEP_FT)))
        return UINT64_MAX;
    if (c->gr_at != 0 && now < c->gr_at + V2_GROUND_MIN_MS * 1000u)
        return c->gr_at + V2_GROUND_MIN_MS * 1000u;
    v2_msg_init(&m, V2_MSG_GROUND);
    m.u.ground.known = (uint8_t)c->gr_want_known;
    m.u.ground.ground_ft = c->gr_want;
    c->gr_at = now;
    if (v2c_send_msg(c, &m) != 0)
        return now + V2_GROUND_MIN_MS * 1000u; /* the send buffer is full: later */
    c->gr_sent = c->gr_want;
    c->gr_sent_known = c->gr_want_known;
    c->gr_known = 1;
    return UINT64_MAX;
}

void v2c_set_ground(v2c *c, int known, double ground_ft, double alt_ft, uint64_t now)
{
    c->gr_want = 0;
    /* false for NaN; far below its ground: the two do not belong together */
    c->gr_want_known = known && ground_ft >= -V2_GROUND_MAX_FT && ground_ft <= V2_GROUND_MAX_FT &&
                       alt_ft - ground_ft < V2_GROUND_LOW_FT && alt_ft - ground_ft > -V2_GROUND_LOW_FT;
    if (c->gr_want_known)
        c->gr_want = (int32_t)(ground_ft + (ground_ft < 0 ? -0.5 : 0.5));
    (void)ground_send(c, now);
}

static double eased(const v2c_pdelta *d, uint32_t net_ms, uint32_t over_ms)
{
    int32_t el = v2_time_diff(net_ms, d->t0);
    if (el < 0 && el > -(int32_t)over_ms)
        el = 0; /* the clock was set back a little */
    if (el < 0 || el >= (int32_t)over_ms)
        return d->to;
    return d->from + (d->to - d->from) * el / over_ms;
}

double v2c_pdelta_at(const v2c_pdelta *d, uint32_t net_ms) { return eased(d, net_ms, V2C_PDELTA_EASE_MS); }

int v2c_ground_at(const v2c_ground *g, uint32_t net_ms, double *ft)
{
    *ft = g->known ? eased(g, net_ms, V2C_GROUND_EASE_MS) : 0;
    return g->known;
}

static void on_ground(v2c *c, const v2_ground *p, uint64_t now)
{
    v2c_aircraft *a = v2c_find_handle(c, p->handle);
    uint32_t t = v2c_network_ms(c, now);
    v2c_event ev;
    if (a == NULL)
        return;
    a->ground.from = a->ground.known ? eased(&a->ground, t, V2C_GROUND_EASE_MS) : p->ground_ft;
    a->ground.to = p->ground_ft;
    a->ground.t0 = t;
    a->ground.known = p->known;
    memset(&ev, 0, sizeof ev);
    ev.type = V2C_EV_GROUND;
    ev.ac = a;
    emit(c, &ev);
}

static void on_pressure_delta(v2c *c, const v2_pressure_delta *p, uint64_t now)
{
    v2c_aircraft *a = v2c_find_handle(c, p->handle);
    uint32_t t = v2c_network_ms(c, now);
    v2c_event ev;
    if (a == NULL)
        return;
    a->pdelta.from = a->pdelta.known ? v2c_pdelta_at(&a->pdelta, t) : p->delta_ft;
    a->pdelta.to = p->delta_ft;
    a->pdelta.t0 = t;
    a->pdelta.known = 1;
    memset(&ev, 0, sizeof ev);
    ev.type = V2C_EV_PRESSURE_DELTA;
    ev.ac = a;
    emit(c, &ev);
}

static void went_online(v2c *c, const v2_login_result *r, int resumed, uint64_t now)
{
    v2c_event ev;
    int again = resumed && c->session == r->session, quiet = again && c->quiet_until != 0;
    if (quiet)
        view_again(c, now);
    else
        clear_view(c); /* the server binds everyone again after a resume */
    if (!again && c->quiet_until == 0)
        later_drop(c);
    if (!again)
        quiet_over(c); /* another session: that cannot be hidden */
    c->quiet_until = 0;
    c->away = 0;
    c->session = r->session;
    c->state = C_ONLINE;
    c->retry_us = c->cfg.reconnect_min_us;
    c->token_refused = 0;
    c->lost_at = 0;
    c->busy = 0;
    c->have_acked_disc = 0;
    /* A new session has none; a resumed one may still have the last. */
    c->pd_sent = 0;
    c->pd_known = !resumed;
    c->pd_at = 0;
    c->gr_sent = 0;
    c->gr_sent_known = 0;
    c->gr_known = !resumed;
    c->gr_at = 0;
    if (resumed)
        c->st.resumes++;
    else
        c->st.logins++;
    /* Tier A until told; the newest state goes again at once. The demand
     * we had stays until this server sends its own, whatever its sequence
     * number (a new copy of the session, on another server or after this
     * one lost it, numbers its demands afresh). */
    c->have_demand_seq = 0;
    if (!c->have_demand) {
        v2_demand_default(V2_TIER_A, 0, &c->demand);
        v2_filter_set_demand(&c->f, &c->demand);
    }
    c->newest_lost = c->have_newest;
    if (resumed && !c->have_newest) /* another run of this program sent the last one */
        v2_filter_elsewhere(&c->f);
    if (c->login_auth == V2_AUTH_DEVICE)
        c->dev_refused = 0;
    c->dev_sent = 0;
    if (!resumed && c->dev_register)
        (void)v2c_register_device(c);
    memset(&ev, 0, sizeof ev);
    ev.type = V2C_EV_ONLINE;
    ev.session = c->session;
    ev.resumed = resumed;
    ev.quiet = quiet;
    ev.code = c->login_auth;
    emit(c, &ev);
    (void)pdelta_send(c, now);
    (void)ground_send(c, now);
    v2c_p2p_online(c, now);
    v2c_voice_tell(c, now);
    c->later_from = now + LATER_WAIT_US;
}

#define MIGRATE_WAIT_US 500000u /* for what was sent to the old server to arrive */

/* EDGE_LIST: fail over through the nodes the network names (numeric
 * addresses only: no blocking lookups here), skipping draining ones; leave
 * a draining current one. The list arrives over the pinned session, which
 * already authenticates it (the signature is for lists passed around
 * out of band). */
static void on_edge_list(v2c *c, const v2_edge_list *el, uint64_t now)
{
    tp_peer ps[V2C_MAX_SERVERS];
    size_t n = 0, i;
    int cur_draining = 0;
    if (c->have_edges && (int32_t)(el->serial - c->edge_serial) <= 0)
        return;
    for (i = 0; i < el->count; i++) {
        const v2_edge *e = &el->e[i];
        udp_addr ua;
        char host[256];
        if (e->key.n != 32 || (e->flags & V2_EDGE_RELAY) || v2_edge_host_get(host, sizeof host, e->host) != 0 ||
            udp_addr_parse(&ua, host, e->port) != 0)
            continue;
        if (memcmp(e->key.p, c->cur.pub, 32) == 0 && (e->flags & V2_EDGE_DRAINING))
            cur_draining = 1;
        if ((e->flags & V2_EDGE_DRAINING) || n >= V2C_MAX_SERVERS)
            continue;
        memset(&ps[n], 0, sizeof ps[n]);
        tp_addr_from_udp(&ps[n].addr, &ua);
        memcpy(ps[n].pub, e->key.p, 32);
        if (place(c, &ps[n].addr) != 0)
            continue;
        /* One server at two addresses: first the one of the kind that works for us now. */
        if (n > 0 && memcmp(ps[n - 1u].pub, ps[n].pub, 32) == 0 && ps[n - 1u].addr.family != ps[n].addr.family &&
            ps[n].addr.family == c->cur.addr.family) {
            tp_peer p = ps[n];
            ps[n] = ps[n - 1u];
            ps[n - 1u] = p;
        }
        n++;
    }
    c->edge_serial = el->serial;
    c->have_edges = 1;
    if (n == 0)
        return;
    memcpy(c->cfg.servers, ps, n * sizeof ps[0]);
    c->cfg.nservers = n;
    if (c->conn != NULL)
        (void)tp_conn_set_servers(c->conn, ps, n);
    if (cur_draining) {
        c->migrate = 1;
        c->migrate_by = now + MIGRATE_WAIT_US;
        quiet_begin(c, V2C_QUIET_MOVE_S, now);
        c->away = 1; /* what the owner sends now goes to the next one */
    }
}

static void on_message(v2c *c, const uint8_t *p, size_t n, uint64_t now)
{
    v2_msg m;
    v2c_event ev;
    if (v2_msg_decode(slice_make((const char *)p, n), &m) != V2_MSG_OK)
        return;
    c->st.messages_rx++;
    switch (m.type) {
    case V2_MSG_LOGIN_RESULT:
        if (m.u.login_result.result == V2_EC_OK) {
            went_online(c, &m.u.login_result, c->token_len > 0 && !c->token_refused, now);
            return;
        }
        if ((m.u.login_result.result == V2_EC_UNAVAILABLE && c->cfg.reconnect && c->busy < V2C_BUSY_TRIES) ||
            (c->quiet_until != 0 && (m.u.login_result.result == V2_EC_UNAVAILABLE ||
                                     m.u.login_result.result == V2_EC_SERVER_FULL))) {
            /* The server is busy (its password checks are full, or it is
             * overloaded) or cannot reach its core: it closes this
             * connection, and we try again later, never at once. */
            c->busy++;
            c->st.busy_retries++;
            if (c->retry_us < V2C_BUSY_MIN_US)
                c->retry_us = V2C_BUSY_MIN_US;
            return;
        }
        if (m.u.login_result.result == V2_EC_RESUME_EXPIRED && !c->token_refused) {
            /* Log in afresh on a new connection (the server closes this one). */
            c->token_refused = 1;
            c->token_len = 0;
            return;
        }
        if (c->login_auth == V2_AUTH_DEVICE && c->secret_len > 0 && !c->dev_refused) {
            /* The key is unknown here (or no longer valid): the password,
             * on a new connection, and the key is registered again. */
            c->dev_refused = 1;
            emit_simple(c, V2C_EV_DEVICE_REFUSED, m.u.login_result.result, NULL);
            return;
        }
        quiet_over(c);
        later_drop(c);
        c->state = C_STOPPED;
        {
            char t[257];
            copy_slice(t, sizeof t, m.u.login_result.message);
            emit_simple(c, V2C_EV_LOGIN_FAILED, m.u.login_result.result, t);
        }
        return;
    case V2_MSG_RESUME_TOKEN:
        if (m.u.resume_token.token.n <= sizeof c->token && m.u.resume_token.token.n > 0) {
            memcpy(c->token, m.u.resume_token.token.p, m.u.resume_token.token.n);
            c->token_len = m.u.resume_token.token.n;
            c->token_life_s = m.u.resume_token.lifetime_s;
            c->token_at = now;
            c->token_peer = c->cur;
            emit_simple(c, V2C_EV_TOKEN, 0, NULL);
        }
        return;
    case V2_MSG_HANDLE_BIND: on_bind(c, &m.u.bind); return;
    case V2_MSG_HANDLE_UNBIND: on_unbind(c, &m.u.unbind); return;
    case V2_MSG_SESSION_NAME: on_name(c, &m.u.name); return;
    case V2_MSG_PRESSURE_DELTA: on_pressure_delta(c, &m.u.pdelta, now); return;
    case V2_MSG_GROUND: on_ground(c, &m.u.ground, now); return;
    case V2_MSG_SERVER_AWAY: on_away(c, &m.u.away, now); return;
    case V2_MSG_VOICE_STATE:
        v2c_voice_said(c, &m.u.voice_state, now);
        emit_simple(c, V2C_EV_VOICE, m.u.voice_state.state, NULL);
        return;
    case V2_MSG_VOICE_TALK:
        memset(&ev, 0, sizeof ev);
        ev.type = V2C_EV_TALK;
        ev.msg = &m;
        ev.session = m.u.voice_talk.session;
        ev.code = m.u.voice_talk.on;
        emit(c, &ev);
        return;
    case V2_MSG_SERVER_INFO:
        c->server_caps = c->shown_caps = m.u.server_info.caps;
        (void)tp_conn_set_caps(c->conn, c->cfg.caps, c->server_caps);
        c->p2p_offered = (m.u.server_info.caps & V2_CAP_P2P) != 0; /* kept while reconnecting */
        c->voice_offered = (m.u.server_info.caps & V2_CAP_VOICE) != 0;
        v2c_voice_tell(c, now);
        copy_slice(c->network, sizeof c->network, m.u.server_info.network);
        break;
    case V2_MSG_LANGUAGE:
        copy_slice(c->account_language, sizeof c->account_language, m.u.language.tag);
        c->account_known = 1;
        emit_simple(c, V2C_EV_LANGUAGE, 0, NULL);
        return;
    case V2_MSG_KILL:
        if (m.u.kill.target == c->session || m.u.kill.target == 0) {
            char t[257];
            copy_slice(t, sizeof t, m.u.kill.reason);
            c->state = C_STOPPED;
            c->token_len = 0;
            c->quiet_until = 0;
            later_drop(c);
            memset(&ev, 0, sizeof ev);
            ev.type = V2C_EV_KILLED;
            ev.text = t;
            ev.msg = &m;
            ev.session = c->session;
            emit(c, &ev);
            return;
        }
        break;
    case V2_MSG_ERROR:
        if (m.u.error.flags & V2_ERROR_FATAL) {
            c->token_len = 0; /* a fatal error ends the session: no resume */
            c->cfg.reconnect = 0;
            c->quiet_until = 0;
        }
        (void)v2c_p2p_on_message(c, &m, now);
        break;
    case V2_MSG_LABEL_SET:
        copy_slice(c->label, sizeof c->label, m.u.label_set.label);
        break;
    case V2_MSG_EDGE_LIST:
        on_edge_list(c, &m.u.edge_list, now);
        break;
    default:
        /* Peer to peer; the owner sees these messages too. */
        (void)v2c_p2p_on_message(c, &m, now);
        break;
    }
    memset(&ev, 0, sizeof ev);
    ev.type = V2C_EV_MESSAGE;
    ev.msg = &m;
    emit(c, &ev);
}

static void handle_event(v2c *c, const tp_event *ev, uint64_t now)
{
    switch (ev->type) {
    case TP_EV_ESTABLISHED:
        if (ev->server_index < c->cfg.nservers)
            c->cur = c->cfg.servers[ev->server_index];
        if (ev->remote_static != NULL)
            memcpy(c->cur.pub, ev->remote_static, 32);
        c->migrate = 0;
        c->away = 0;
        c->time_set = 0;
        c->time_kept = c->time_known;
        c->time_samples = 0;
        c->home_at = 0;
        /* What a server says first is SERVER_INFO, at once. Whether it takes
         * LANGUAGE is in there, and that comes before the login. */
        c->login_due = !c->cfg.look && c->language[0] != '\0';
        if (!c->cfg.look && !c->login_due)
            send_login(c);
        break;
    case TP_EV_MESSAGE:
        on_message(c, ev->data, ev->len, now);
        if (c->login_due && c->conn != NULL)
            send_login(c);
        break;
    case TP_EV_DATAGRAM:
        if (ev->dgram_type == V2_DGRAM_STATE)
            on_state(c, ev->data, ev->len, now);
        else if (ev->dgram_type == V2_DGRAM_DEMAND)
            on_demand(c, ev->data, ev->len);
        break;
    case TP_EV_DGRAM_ACKED:
    case TP_EV_DGRAM_LOST:
        on_dgram_outcome(c, ev->cookie, ev->type == TP_EV_DGRAM_ACKED);
        break;
    case TP_EV_TIME_SAMPLE: on_time_sample(c, ev, now); break;
    case TP_EV_RESUME_TOKEN:
        break; /* the transport keeps it for failover */
    case TP_EV_FAILOVER:
        /* The stream was reset: log in again (resume) once established. */
        home_watch(c, now);
        if (c->state == C_ONLINE && c->lost_at == 0)
            c->lost_at = now != 0 ? now : 1u;
        c->server_caps = 0; /* the other server says its own */
        c->login_due = 0;
        c->away = 0;
        v2c_voice_reset(c);
        c->state = C_CONNECTING;
        c->kick_at = now + jitter(c, QUIET_TRY_US);
        if (c->quiet_until != 0)
            break;
        c->shown_caps = 0;
        v2c_p2p_offline(c);
        emit_simple(c, V2C_EV_FAILOVER, (int)ev->server_index, NULL);
        break;
    case TP_EV_CLOSED: {
        int was_online = c->state == C_ONLINE;
        int retry;
        c->conn = NULL;
        c->away = 0;
        if (was_online && c->lost_at == 0)
            c->lost_at = now != 0 ? now : 1u;
        retry = c->state != C_STOPPED && c->cfg.reconnect &&
                (c->token_len > 0 || c->token_refused || !was_online);
        if (!retry)
            c->quiet_until = 0;
        if (c->quiet_until == 0)
            v2c_p2p_offline(c);
        if (c->state == C_STOPPED)
            break;
        if (was_online)
            c->st.reconnects += (unsigned long long)retry;
        if (retry) {
            schedule_retry(c, now);
            home_watch(c, now);
        } else {
            c->state = C_STOPPED;
        }
        if (c->quiet_until == 0) {
            char t[257];
            size_t k = ev->len < sizeof t - 1u ? ev->len : sizeof t - 1u;
            memcpy(t, ev->data ? (const char *)ev->data : "", ev->data ? k : 0u);
            t[ev->data ? k : 0u] = '\0';
            emit_simple(c, V2C_EV_OFFLINE, retry, t);
        }
        break;
    }
    default: break;
    }
}

void v2c_dispatch(void *ud, const tp_event *ev)
{
    v2c *c = ev->user;
    (void)ud;
    if (c == NULL)
        return;
    handle_event(c, ev, tp_endpoint_now(c->ep));
}

static void own_event(void *ud, const tp_event *ev)
{
    v2c *c = ud;
    if (ev->user != NULL && ev->user != (void *)c)
        v2c_p2p_event(c, ev, tp_endpoint_now(c->ep)); /* a peer link */
    else if (ev->user == (void *)c || ev->conn == c->conn)
        handle_event(c, ev, tp_endpoint_now(c->ep));
}

/* ---- lifecycle -------------------------------------------------------------------- */


/* OPENFSD_KEYLOG=<file>: append "OPENFSD_V2 <dcid> <key>" (hex) for every
 * connection this client makes, so a packet capture of it can be decrypted
 * (tools/wireshark/openfsd.lua). For debugging only: whoever reads the file
 * can read and forge those sessions' traffic, so keep it private and delete
 * it afterwards. Turned on when the client is created. */
static void v2c_keylog(void *ud, uint64_t dcid, const uint8_t key[32])
{
    static const char hx[] = "0123456789abcdef";
    const char *path = getenv("OPENFSD_KEYLOG");
    char line[11 + 16 + 1 + 64 + 2];
    size_t n = 0, i;
    FILE *f;
    (void)ud;
    if (path == NULL || path[0] == '\0')
        return;
    memcpy(line, "OPENFSD_V2 ", 11);
    n = 11;
    for (i = 0; i < 16; i++)
        line[n++] = hx[(dcid >> (60 - 4 * i)) & 0xf];
    line[n++] = ' ';
    for (i = 0; i < 32; i++) {
        line[n++] = hx[key[i] >> 4];
        line[n++] = hx[key[i] & 0xf];
    }
    line[n++] = '\n';
    f = fopen(path, "a");
    if (f == NULL) {
        log_warn(TE(client_log_keylog_cannot_open), path);
        return;
    }
    if (fwrite(line, 1, n, f) != n)
        log_warn(TE(client_log_keylog_cannot_write), path);
    fclose(f);
    crypto_wipe_mem(line, sizeof line);
}

v2c *v2c_new(const v2c_config *cfg, uint64_t now)
{
    v2c *c = calloc(1, sizeof *c);
    v2_filter_params fp;
    if (c == NULL)
        return NULL;
    c->cfg = *cfg;
    c->p2p_offered = -1;
    c->voice_offered = -1;
    if (cfg->on_voice != NULL)
        c->cfg.caps |= V2_CAP_VOICE | V2_CAP_SESSION_NAMES;
    else
        c->cfg.caps &= ~(uint64_t)V2_CAP_VOICE;
    if (cfg->secret) {
        c->secret_len = strlen(cfg->secret);
        if (c->secret_len >= sizeof c->secret)
            c->secret_len = sizeof c->secret - 1u;
        memcpy(c->secret, cfg->secret, c->secret_len);
    }
    copy_str(c->label, sizeof c->label, cfg->label ? cfg->label : "");
    copy_str(c->real_name, sizeof c->real_name, cfg->real_name ? cfg->real_name : "");
    copy_str(c->client_name, sizeof c->client_name, cfg->client_name ? cfg->client_name : "");
    copy_str(c->language, sizeof c->language, cfg->language ? cfg->language : "");
    c->language_chosen = cfg->language_chosen != 0;
    v2c_set_device(c, cfg->device_secret, cfg->device_name, cfg->device_login, cfg->device_register);
    c->cfg.device_secret = NULL;
    c->cfg.device_name = NULL;
    c->cfg.secret = NULL;
    c->cfg.label = NULL;
    c->cfg.real_name = NULL;
    c->cfg.client_name = NULL;
    c->cfg.language = NULL;
    if (c->cfg.max_aircraft == 0)
        c->cfg.max_aircraft = 8192;
    if (c->cfg.reconnect_min_us == 0)
        c->cfg.reconnect_min_us = 500000u;
    if (c->cfg.reconnect_max_us < c->cfg.reconnect_min_us)
        c->cfg.reconnect_max_us = c->cfg.reconnect_min_us;
    c->retry_us = c->cfg.reconnect_min_us;
    buf_init(&c->mb, V2_MSG_MAX + 64u);
    buf_init(&c->later, 2u * V2C_LATER_MAX);
    v2_filter_params_default(&fp);
    v2_filter_init(&c->f, &fp);
    v2_demand_default(V2_TIER_A, 0, &c->demand);
    c->retry_at = now;
    if (cfg->endpoint) {
        c->ep = cfg->endpoint;
    } else {
        tp_config tc;
        if (cfg->tp)
            tc = *cfg->tp;
        else
            tp_config_default(&tc);
        if (cfg->random) {
            uint8_t priv[32];
            cfg->random(cfg->random_ud, priv, sizeof priv);
            noise_keypair_from_private(&tc.static_key, priv);
        } else if (noise_keypair_generate(&tc.static_key) != 0) {
            v2c_free(c);
            return NULL;
        }
        /* A fresh transport key per client instance: peers see only this,
         * never a long-lived identity. */
        memcpy(c->own_pub, tc.static_key.pub, 32);
        c->have_own_pub = 1;
        /* Peers (and only ticketed ones: v2c_p2p_accept) may connect to us. */
        tc.accept_incoming = 1;            /* refused unless a ticketed peer */
        tc.hidden = 0;                     /* peers of releases before the knock have none */
        tc.unknown_per_s = 0;              /* strangers get no answer */
        tc.on_accept = v2c_p2p_accept;
        tc.on_event = own_event;
        tc.on_voice = cfg->on_voice != NULL ? v2c_voice_own : NULL;
        tc.ud = c;
        tc.random = cfg->random;
        tc.random_ud = cfg->random_ud;
        {
            const char *kl = getenv("OPENFSD_KEYLOG");
            if (kl != NULL && kl[0] != '\0') {
                tc.keylog = v2c_keylog;
                log_warn(TE(client_log_keylog_on), kl);
            }
        }
        c->ep = tp_endpoint_new(&tc, now);
        c->own_ep = 1;
        if (c->ep == NULL) {
            v2c_free(c);
            return NULL;
        }
    }
    if (v2c_p2p_new(c) != 0 || (cfg->on_voice != NULL && v2c_voice_new(c) != 0)) {
        v2c_free(c);
        return NULL;
    }
    c->state = C_IDLE;
    return c;
}

void v2c_free(v2c *c)
{
    if (c == NULL)
        return;
    c->cfg.on_event = NULL; /* closing the connection below would still report it */
    v2c_p2p_free(c);
    v2c_voice_free(c);
    if (c->conn) {
        tp_conn_set_user(c->conn, NULL);
        tp_conn_close(c->conn, TP_CLOSE_NORMAL, "bye");
        c->conn = NULL;
    }
    while (c->nac > 0)
        drop_aircraft(c, c->nac - 1u, 0, 1);
    free(c->ac);
    free(c->hk);
    free(c->names);
    v2c_net_free(c);
    if (c->drv)
        tp_driver_free(c->drv);
    if (c->own_ep)
        tp_endpoint_free(c->ep);
    buf_free(&c->mb);
    buf_free(&c->later);
    crypto_wipe_mem(c->secret, sizeof c->secret);
    crypto_wipe_mem(c->dev_secret, sizeof c->dev_secret);
    crypto_wipe_mem(c->token, sizeof c->token);
    free(c);
}

int v2c_start(v2c *c, uint64_t now)
{
    if (c->cfg.nservers == 0 || c->state != C_IDLE)
        return -1;
    c->retry_at = now;
    connect_now(c, now);
    return c->conn ? 0 : -1;
}

void v2c_stop(v2c *c, uint64_t now)
{
    (void)now;
    c->quiet_until = 0;
    if (c->conn == NULL)
        v2c_p2p_offline(c);
    if (c->conn && c->state == C_ONLINE) {
        v2_msg m;
        c->away = 0; /* also to a server that is about to go */
        v2_msg_init(&m, V2_MSG_LOGOFF);
        m.u.logoff.cid = c->cfg.cid;
        m.u.logoff.role = c->cfg.role;
        (void)v2c_send_msg(c, &m);
    }
    c->state = C_STOPPED;
    c->token_len = 0;
    crypto_wipe_mem(c->token, sizeof c->token);
}

tp_endpoint *v2c_endpoint(v2c *c) { return c->ep; }

uint64_t v2c_poll(v2c *c, uint64_t now)
{
    uint64_t next = v2c_p2p_poll(c, now), pd = pdelta_send(c, now), gr = ground_send(c, now);
    uint64_t vo = v2c_voice_poll(c, now), at;
    if (vo < next)
        next = vo;
    if (pd < next)
        next = pd;
    if (gr < next)
        next = gr;
    if (c->migrate && c->conn != NULL) {
        /* Our edge is draining: resume on the next one, once it has all we sent. */
        if (tp_conn_stream_pending(c->conn) == 0 || now >= c->migrate_by) {
            c->migrate = 0;
            tp_conn_migrate(c->conn, now);
        } else if (now + 10000u < next) {
            next = now + 10000u;
        }
    }
    if (c->state == C_WAIT) {
        if (now >= c->retry_at) {
            connect_now(c, now);
            if (c->state == C_WAIT && c->retry_at < next)
                next = c->retry_at;
        } else if (c->retry_at < next) {
            next = c->retry_at;
        }
    }
    at = quiet_poll(c, now);
    next = at < next ? at : next;
    at = later_send(c, now);
    next = at < next ? at : next;
    at = stale_drop(c, now);
    next = at < next ? at : next;
    c->next_poll = next;
    return next;
}

int v2c_register_device(v2c *c)
{
    uint8_t hash[64], proof[64];
    v2_msg m;
    if (!c->have_dev || c->dev_sent || c->conn == NULL ||
        (c->login_auth != V2_AUTH_PASSWORD && c->login_auth != V2_AUTH_TOKEN) ||
        tp_conn_handshake_hash(c->conn, hash) != 0)
        return -1;
    ed25519_sign(proof, c->dev_secret, hash, sizeof hash);
    v2_msg_init(&m, V2_MSG_DEVICE_KEY_REGISTER);
    m.u.device_key.key = slice_make((const char *)c->dev_secret + 32, 32);
    m.u.device_key.name = slice_cstr(c->dev_name);
    m.u.device_key.proof = slice_make((const char *)proof, sizeof proof);
    if (v2c_send_msg(c, &m) != 0)
        return -1;
    c->dev_sent = 1;
    return 0;
}

void v2c_set_device(v2c *c, const uint8_t *secret, const char *name, int login, int reg)
{
    if (secret != NULL) {
        memcpy(c->dev_secret, secret, sizeof c->dev_secret);
        c->have_dev = 1;
    } else {
        crypto_wipe_mem(c->dev_secret, sizeof c->dev_secret);
        c->have_dev = 0;
    }
    copy_str(c->dev_name, sizeof c->dev_name, name ? name : "");
    c->dev_login = login;
    c->dev_register = reg;
    c->dev_refused = 0;
}

/* ---- resume across a restart of the host ------------------------------------------------ */

int v2c_resume_get(const v2c *c, uint64_t now, long long unix_now, v2c_resume *out)
{
    uint64_t from;
    if (c->token_len == 0 || c->token_refused || c->state == C_STOPPED || c->session == 0)
        return -1;
    memset(out, 0, sizeof *out);
    memcpy(out->token, c->token, c->token_len);
    out->len = c->token_len;
    out->server = c->token_peer;
    out->session = c->session;
    out->cid = c->cfg.cid;
    out->role = c->cfg.role;
    copy_str(out->label, sizeof out->label, c->label);
    /* The lifetime counts from the drop; while online, from now. */
    from = c->lost_at != 0 && c->lost_at <= now ? c->lost_at : now;
    out->seq = c->seq;
    out->expires = unix_now - (long long)((now - from) / 1000000u) + (long long)c->token_life_s;
    out->server.addr.via = 0; /* a socket of ours */
    return 0;
}

int v2c_resume_set(v2c *c, const v2c_resume *r, long long unix_now)
{
    size_t i, at = c->cfg.nservers;
    tp_peer from = r->server;
    if (c->state != C_IDLE || r->len < 16u || r->len > sizeof c->token || r->expires <= unix_now ||
        r->cid != c->cfg.cid || r->role != c->cfg.role || r->session == 0 || place(c, &from.addr) != 0)
        return -1;
    for (i = 0; i < c->cfg.nservers; i++)
        if (crypto_ct_equal(c->cfg.servers[i].pub, from.pub, 32) &&
            tp_addr_eq(&c->cfg.servers[i].addr, &from.addr)) {
            at = i;
            break;
        }
    if (at == c->cfg.nservers) {
        /* Issued by a server we do not list (one we failed over to, or ours
         * that has moved to another address): try it first, then the
         * configured ones. */
        if (c->cfg.nservers == V2C_MAX_SERVERS)
            at = --c->cfg.nservers;
        else
            at = c->cfg.nservers;
        c->cfg.servers[at] = from;
        c->cfg.nservers++;
    }
    if (at > 0) {
        tp_peer p = c->cfg.servers[at];
        memmove(&c->cfg.servers[1], &c->cfg.servers[0], at * sizeof c->cfg.servers[0]);
        c->cfg.servers[0] = p;
    }
    memcpy(c->token, r->token, r->len);
    c->token_len = r->len;
    c->token_refused = 0;
    c->token_peer = from;
    c->session = r->session;
    c->seq = (uint16_t)(r->seq + V2C_SEQ_SKIP);
    return 0;
}

int v2c_online(const v2c *c) { return v2c_up(c) || c->quiet_until != 0; }
int v2c_quiet(const v2c *c) { return c->quiet_until != 0; }
uint64_t v2c_session(const v2c *c) { return c->session; }
const char *v2c_label(const v2c *c) { return c->label; }

int v2c_send(v2c *c, v2_msg *m)
{
    if (!v2c_online(c))
        return -1;
    if (m->type >= V2_MSG_RADIO_SET && m->type <= V2_MSG_LOOP_DROP &&
        (c->cfg.caps & c->shown_caps & V2_CAP_VOICE) == 0)
        return -1; /* a server without voice does not know them */
    if (!v2c_up(c) || c->away || has_later(c))
        return put_by(c, m);
    return v2c_send_msg(c, m);
}

int v2c_text_to(v2c *c, uint64_t session, const char *text)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_TEXT);
    m.u.text.to.kind = V2_DEST_SESSION;
    m.u.text.to.session = session;
    m.u.text.text = slice_cstr(text);
    return v2c_send(c, &m);
}

void v2c_get_stats(const v2c *c, v2c_stats *out) { *out = c->st; }

int v2c_conn_stats(const v2c *c, tp_conn_stats *out)
{
    if (c->conn != NULL && tp_conn_established(c->conn)) {
        tp_conn_get_stats(c->conn, out);
        return 0;
    }
    if (c->quiet_until == 0 || !c->have_last)
        return -1;
    *out = c->last;
    return 0;
}

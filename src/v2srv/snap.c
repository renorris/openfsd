/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: motion. STATE from senders (validated into the world), DEMAND
 * to senders, the interest pass with its binds and unbinds, and the
 * per-tick snapshot builders.
 *
 * Snapshot builders (AGENTS.md, fork-join): each tick the loop thread lists
 * the sessions with a tier bucket due, then the pool splits the list. A
 * builder, for each of its sessions, starts packets with
 * tp_conn_packet_begin_mt, fills them with STATE bodies from
 * world_build_obs, encrypts them into its own buffer and (on a socket)
 * sends them with udp_send_batch. It reads the world store and writes only
 * its own buffers, its sessions' observer tables and their connections'
 * packet state. After the join the loop thread settles every connection. */
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/text.h"
#include "text/server.h"
#include "v2srv/internal.h"
#include "v2srv/p2p.h"

#define MAX_PACKETS_PER_TICK 16 /* per session: a big first view is spread over ticks */

/* ---- STATE in ----------------------------------------------------------------------- */

void v2s_on_state(v2s_sess *s, const uint8_t *p, size_t n)
{
    v2srv *v = s->srv;
    v2_state_reader r;
    v2_state_rec rec;
    int k;
    if (s->slot == WORLD_NONE || v2_state_open(&r, p, n) != 0) {
        v->st.states_rejected++;
        return;
    }
    while ((k = v2_state_next(&r, &rec)) == 1) {
        v2_motion m;
        int disc = 0;
        v2_val_result vr;
        if (rec.handle != 0)
            continue; /* a sender reports only its own aircraft */
        if (rec.delta) {
            const v2_motion *base = v2_hist_find(&s->hist, rec.base_seq);
            if (base == NULL || v2_state_resolve(&rec, base, NULL, &m) != 0) {
                v->st.states_rejected++;
                continue;
            }
        } else if (v2_state_resolve(&rec, NULL, s->have_disc ? &s->last_disc : NULL, &m) != 0) {
            v->st.states_rejected++;
            continue;
        }
        vr = v2_validate(&s->val, &m, v2s_now_ms(v), &disc);
        if (vr == V2_VAL_ACCEPT) {
            v2_hist_put(&s->hist, &m);
            s->last_disc = m.disc;
            s->have_disc = 1;
            world_update(v->wd, s->slot, &m);
            v->st.states_in++;
        } else {
            v->st.states_rejected++;
        }
        if (disc) {
            v->st.abuse_closes++;
            log_warn(TE(server_v2_log_dropped_bad_states), s->label, (unsigned long long)s->id, s->ip);
            v2s_fatal(s, V2_EC_RATE_LIMITED, 0, TR(server_v2_error_too_many_bad_states));
            return;
        }
    }
    if (k < 0)
        v->st.states_rejected++;
    if (s->voice != NULL)
        v2s_voice_position(s);
}

/* ---- DEMAND out ----------------------------------------------------------------------- */

static void send_demand(v2s_sess *s, const v2_demand *d)
{
    v2srv *v = s->srv;
    v2_demand_writer w;
    uint8_t body[64];
    size_t len;
    uint64_t cookie;
    if (!v2s_online(s))
        return;
    v2_demand_begin(&w, body, sizeof body);
    if (v2_demand_put(&w, 0, d) != 0)
        return;
    len = v2_demand_end(&w);
    cookie = V2S_DEMAND_COOKIE | ++s->demand_seq;
    if (tp_conn_queue_datagram(s->conn, V2_DGRAM_DEMAND, body, len, 0, cookie) == 0) {
        s->demand_cookie = cookie;
        v->st.demands_out++;
    }
    v2_validator_set_ceiling(&s->val, d->ceiling_mhz, v2s_now_ms(v));
}

void v2s_demand_resume(v2s_sess *s)
{
    /* It may be a new run of the program, which would go on at tier A's rate. */
    world_ent *e = s->slot != WORLD_NONE ? world_get(s->srv->wd, s->slot) : NULL;
    if (e != NULL)
        send_demand(s, &e->demand);
}

static void on_demand_change(void *ud, uint32_t slot, world_ent *e)
{
    (void)ud;
    (void)slot;
    if ((e->flags & WE_V2) && e->user != NULL)
        send_demand(e->user, &e->next);
}

void v2s_on_dgram_outcome(v2s_sess *s, uint64_t cookie, int acked)
{
    v2srv *v = s->srv;
    world_ent *e;
    if (s->slot == WORLD_NONE || (e = world_get(v->wd, s->slot)) == NULL)
        return;
    if (cookie & V2S_DEMAND_COOKIE) {
        if (cookie != s->demand_cookie)
            return;
        s->demand_cookie = 0;
        if (!acked) /* the newest demand was lost: send it again */
            send_demand(s, &e->demand);
        return;
    }
    if (e->obs == NULL)
        return;
    if (acked)
        world_obs_acked(e->obs, cookie);
    else
        world_obs_lost(e->obs, cookie);
}

/* ---- the interest pass ------------------------------------------------------------------- */

static void send_atc_config(v2s_sess *to, const v2s_sess *atc)
{
    v2_msg m;
    if (atc->role == V2_ROLE_PILOT || (atc->facility == 0 && atc->range_nm == 0 && atc->nfreq == 0))
        return;
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    m.u.atc_config.from = atc->id;
    m.u.atc_config.facility = atc->facility;
    m.u.atc_config.range_nm = atc->range_nm;
    m.u.atc_config.nfreq = atc->nfreq;
    memcpy(m.u.atc_config.freq_khz, atc->freq_khz, sizeof m.u.atc_config.freq_khz);
    (void)v2s_send(to, &m);
}

/* PRESSURE_DELTA and GROUND, if the entity's are not what s was told. */
static void send_slow(v2s_sess *s, world_obs *o, uint32_t idx, const world_vis *vis, const world_ent *x)
{
    v2_msg m;
    world_slow was = vis->slow, now = x->slow;
    if (now.pdelta_ft != was.pdelta_ft && (s->client_caps & V2_CAP_PRESSURE_DELTA)) {
        v2_msg_init(&m, V2_MSG_PRESSURE_DELTA);
        m.u.pdelta.handle = vis->handle;
        m.u.pdelta.delta_ft = now.pdelta_ft;
        if (v2s_send(s, &m) != 0)
            return; /* tried again after the next pass */
    }
    was.pdelta_ft = now.pdelta_ft;
    if (!world_slow_eq(&was, &now) && (s->client_caps & V2_CAP_GROUND)) {
        v2_msg_init(&m, V2_MSG_GROUND);
        m.u.ground.handle = vis->handle;
        m.u.ground.known = now.ground_known;
        m.u.ground.ground_ft = now.ground_known ? now.ground_ft : 0;
        if (v2s_send(s, &m) != 0)
            return;
    }
    world_obs_told_slow(o, idx, &now);
}

void v2s_ground_set(v2srv *v, uint32_t slot, int known, int32_t ft)
{
    const world_ent *x = world_get(v->wd, slot);
    world_slow s;
    int32_t d;
    if (x == NULL)
        return;
    s = x->slow;
    d = ft - s.ground_ft;
    if (s.ground_known == (known != 0) && (!known || (d > -V2_GROUND_STEP_FT && d < V2_GROUND_STEP_FT)))
        return;
    s.ground_known = known != 0;
    s.ground_ft = known ? ft : 0;
    world_set_slow(v->wd, slot, &s);
}

void v2s_pdelta_set(v2srv *v, uint32_t slot, v2s_pdelta *pd, int32_t ft)
{
    const world_ent *x = world_get(v->wd, slot);
    int32_t d;
    pd->want = ft;
    pd->due = 0;
    if (x == NULL || ft == x->slow.pdelta_ft)
        return;
    d = ft - x->slow.pdelta_ft;
    if (d > -V2_PDELTA_STEP_FT && d < V2_PDELTA_STEP_FT && ft != 0)
        return;
    if (pd->set && v->now_ms - pd->at < V2_PDELTA_MIN_MS) {
        pd->due = 1; /* the latest value, once it may change again */
        return;
    }
    pd->set = 1;
    pd->at = v->now_ms;
    world_set_pdelta(v->wd, slot, ft);
}

static void on_change(void *ud, uint32_t obs_slot, world_obs *o, uint32_t idx, world_vis *vis)
{
    v2srv *v = ud;
    world_ent *oe = world_get(v->wd, obs_slot);
    v2s_sess *s = oe ? oe->user : NULL;
    v2_msg m;
    if (s == NULL || !v2s_online(s)) {
        /* Nobody to tell: keep the table consistent, nothing flows. */
        if (vis->flags & WV_GONE)
            world_obs_unbound(o, idx, v->now_ms);
        else
            world_obs_bound(o, idx, UINT64_MAX);
        world_obs_told_slow(o, idx, &vis->slow);
        return;
    }
    if (vis->flags & WV_GONE) {
        v2_msg_init(&m, V2_MSG_HANDLE_UNBIND);
        m.u.unbind.handle = vis->handle;
        m.u.unbind.session = vis->session;
        m.u.unbind.reason = vis->reason ? vis->reason : V2_UNBIND_OUT_OF_VIEW;
        m.u.unbind.kind = vis->kind ? vis->kind : V2_ROLE_PILOT;
        if (v2s_send(s, &m) == 0)
            world_obs_unbound(o, idx, v->now_ms);
        return;
    }
    {
        world_ent *x = world_get(v->wd, vis->slot);
        if (x == NULL || x->gen != vis->gen)
            return; /* gone already: the next pass unbinds it */
        /* Pace binds by the reliable backlog: an observer arriving at a busy
         * airport has thousands to learn, and the stream must not fill (a
         * full stream ends the session). The rest stay new for later passes. */
        if (tp_conn_stream_pending(s->conn) > V2S_BIND_BACKLOG) {
            v->st.binds_deferred++;
            return;
        }
        if (!(vis->flags & (WV_NEW | WV_REBIND))) {
            send_slow(s, o, idx, vis, x);
            return;
        }
        v2_msg_init(&m, V2_MSG_HANDLE_BIND);
        m.u.bind.handle = vis->handle;
        m.u.bind.session = x->session;
        m.u.bind.kind = x->info.kind ? x->info.kind : V2_ROLE_PILOT;
        m.u.bind.flags = x->info.flags;
        m.u.bind.label = slice_cstr(x->info.label);
        m.u.bind.cid = x->info.cid;
        m.u.bind.rating = x->info.rating;
        m.u.bind.sim_type = x->info.sim_type;
        m.u.bind.aircraft = slice_cstr(x->info.aircraft);
        m.u.bind.real_name = slice_cstr(x->info.real_name);
        if (v2s_send(s, &m) != 0)
            return; /* stays new: tried again after the next pass */
        vis->info_gen = x->info_gen;
        world_obs_bound(o, idx, s->written);
        if ((x->flags & WE_V2) && x->user != NULL)
            send_atc_config(s, x->user);
        else if ((x->flags & WE_REMOTE) && x->info.kind != V2_ROLE_PILOT && v->cfg.hooks.remote_atc != NULL) {
            v2_msg_init(&m, V2_MSG_ATC_CONFIG);
            m.u.atc_config.from = x->session;
            if (v->cfg.hooks.remote_atc(v->cfg.hooks.ud, x->session, &m.u.atc_config.facility,
                                        &m.u.atc_config.range_nm, &m.u.atc_config.nfreq, m.u.atc_config.freq_khz))
                (void)v2s_send(s, &m);
        }
        send_slow(s, o, idx, vis, x);
    }
}

/* A step of the interest pass, every tick: a round (pass_ms) is spread
 * over the ticks, so the loop never stops for a whole pass. */
void v2s_pass(v2srv *v)
{
    world_stats ws;
    world_pass_step(v->wd, v->pool, v->now_ms, v->cfg.pass_ms);
    world_each_change(v->wd, on_change, v);
    world_each_demand_change(v->wd, on_demand_change, v);
    if (!world_round_done(v->wd))
        return;
    world_get_stats(v->wd, &ws);
    v->st.pass_ms = ws.pass_ms;
    v->st.pass_step_ms = ws.step_ms_max;
    v->st.visible_pairs = ws.pairs;
    if (v->cfg.hooks.pass != NULL)
        v->cfg.hooks.pass(v->cfg.hooks.ud);
    v2s_p2p_pass(v);
}

/* ---- snapshot builders ---------------------------------------------------------------------- */

static int out_reserve(v2s_out *o, size_t n)
{
    if (n <= o->cap)
        return 0;
    {
        size_t ncap = o->cap ? o->cap * 2u : 64u;
        uint8_t(*np)[V2_MAX_PACKET];
        udp_msg *nm;
        tp_addr *nt;
        while (ncap < n)
            ncap *= 2u;
        np = realloc(o->pk, ncap * sizeof *np);
        if (np == NULL)
            return -1;
        o->pk = np;
        nm = realloc(o->msgs, ncap * sizeof *nm);
        if (nm == NULL)
            return -1;
        o->msgs = nm;
        nt = realloc(o->to, ncap * sizeof *nt);
        if (nt == NULL)
            return -1;
        o->to = nt;
        o->cap = ncap;
    }
    return 0;
}

/* Builder thread: send what this builder holds (socket mode). */
static void out_flush(v2srv *v, v2s_out *o)
{
    size_t i = 0;
    if (v->cfg.external || o->n == 0)
        return;
    while (i < o->n) {
        size_t k, batch = o->n - i < UDP_BATCH ? o->n - i : UDP_BATCH;
        int sent;
        for (k = 0; k < batch; k++) {
            o->msgs[i + k].buf = o->pk[i + k];
            tp_addr_to_udp(&o->msgs[i + k].addr, &o->to[i + k]);
        }
        sent = udp_send_batch(&v->sock, o->msgs + i, (int)batch);
        if (sent <= 0) {
            /* Socket buffer full: these are lost, which the transport sees
             * and latest-state reliability repairs. */
            o->dropped += o->n - i;
            break;
        }
        i += (size_t)sent;
    }
    o->n = 0;
}

typedef struct {
    v2srv *v;
    v2s_sess *s;
    world_obs *obs;
    v2s_out *out;
    tp_packet pk;
    int open, npk, began;
    uint64_t now_us;
} build_sink;

static void sink_finish(build_sink *b)
{
    v2s_out *o = b->out;
    size_t len;
    if (!b->open)
        return;
    b->open = 0;
    if (out_reserve(o, o->n + 1u) != 0)
        return; /* the packet is lost: its datagrams are reported lost */
    len = tp_conn_packet_finish(&b->pk, o->pk[o->n], V2_MAX_PACKET, &o->to[o->n]);
    if (len == 0)
        return;
    o->msgs[o->n].len = len;
    o->n++;
    o->packets++;
    o->bytes += len;
    b->npk++;
    if (!b->v->cfg.external && o->n >= UDP_BATCH)
        out_flush(b->v, o);
}

static size_t sink_begin(void *ud)
{
    build_sink *b = ud;
    size_t room;
    int tries;
    for (tries = 0; tries < 2; tries++) {
        if (!b->open) {
            if (b->npk >= MAX_PACKETS_PER_TICK || tp_conn_packet_begin_mt(b->s->conn, b->now_us, &b->pk) != 0)
                return 0;
            b->open = 1;
            b->began = 1;
        }
        room = tp_packet_room(&b->pk);
        if (room >= 8u + V2_STATE_HEADER + V2_STATE_RECORD_MAX)
            return room - 8u < WORLD_BODY_MAX ? room - 8u : WORLD_BODY_MAX;
        /* Full, or congestion control allows no data now: what the packet
         * holds goes out. */
        sink_finish(b);
        if (room == 0)
            return 0;
    }
    return 0;
}

static int sink_commit(void *ud, const uint8_t *body, size_t len, uint64_t *cookie)
{
    build_sink *b = ud;
    uint64_t c = b->obs->next_cookie;
    if (!b->open || tp_packet_add_datagram(&b->pk, V2_DGRAM_STATE, body, len, c) != 0)
        return -1;
    b->obs->next_cookie++;
    *cookie = c;
    return 0;
}

typedef struct {
    v2srv *v;
    size_t n;
    uint64_t now_us;
    uint32_t now_ms;
} build_ctx;

static void build_task(void *vctx, size_t a, size_t bnd, unsigned worker)
{
    build_ctx *c = vctx;
    v2srv *v = c->v;
    v2s_out *o = &v->out[worker];
    size_t i;
    for (i = a; i < bnd; i++) {
        v2s_sess *s = v->slist[i];
        world_ent *e = world_get(v->wd, s->slot);
        build_sink b;
        world_sink sk;
        v->sbuilt[i] = 0;
        if (e == NULL || e->obs == NULL)
            continue;
        /* What the client has acknowledged of the reliable stream: binds
         * before that offset are known to it. (Its own observer, and the
         * session and connection are read-only while the builders run.) */
        e->obs->acked_off = s->written - tp_conn_stream_pending(s->conn);
        memset(&b, 0, sizeof b);
        b.v = v;
        b.s = s;
        b.obs = e->obs;
        b.out = o;
        b.now_us = c->now_us;
        sk.begin = sink_begin;
        sk.commit = sink_commit;
        sk.ud = &b;
        o->records += world_build_obs(v->wd, s->slot, c->now_ms, &sk);
        sink_finish(&b);
        v->sbuilt[i] = (uint8_t)b.began;
    }
    out_flush(v, o);
}

#define SLICE_US 5000.0 /* builders run about this long between two looks at the socket */
#define SLICE_MIN 256u

static void build(v2srv *v)
{
    build_ctx c;
    const uint32_t *due;
    size_t n, i, ndue, at, step, built = 0;
    unsigned w;
    long long t0 = loop_last_us(v->l), t1 = t0, busy = 0; /* LOOP_T_SNAPSHOT just began */
    /* Only the observers with a tier due this tick (world_due): the loop
     * thread never walks the sessions that have nothing to build. */
    ndue = world_due(v->wd, v->now_ms, &due);
    if (ndue > v->slist_cap) {
        size_t ncap = v->slist_cap ? v->slist_cap : 256u;
        v2s_sess **nl;
        uint8_t *nb;
        while (ncap < ndue)
            ncap *= 2u;
        nl = realloc(v->slist, ncap * sizeof *nl);
        if (nl != NULL)
            v->slist = nl;
        nb = realloc(v->sbuilt, ncap * sizeof *nb);
        if (nb != NULL)
            v->sbuilt = nb;
        if (nl == NULL || nb == NULL)
            return;
        v->slist_cap = ncap;
    }
    /* While someone talks, a large build is done in slices, and what was said
     * meanwhile goes out between them (v2s_voice_serve). Each slice is
     * complete in itself: gathered, built, joined, settled. */
    step = ndue;
    if (v->drv != NULL && v2s_voice_active(v) && v->build_us > 0) {
        double fit = SLICE_US / v->build_us;
        if (fit < (double)ndue)
            step = fit > (double)SLICE_MIN ? (size_t)fit : SLICE_MIN;
    }
    c.v = v;
    c.now_ms = v->now_ms;
    for (at = 0; at < ndue; at += step) {
        size_t end = ndue - at < step ? ndue : at + step;
        if (at > 0)
            v2s_voice_serve(v);
        /* Not the tick's time: connections may have heard something since, in
         * the steps before this one too. */
        t1 = loop_now_us();
        c.now_us = v->cfg.external ? v2s_clock_us(v) : (uint64_t)t1;
        for (n = 0, i = at; i < end; i++) {
            world_ent *e = world_get(v->wd, due[i]);
            v2s_sess *s;
            if (e == NULL || e->obs == NULL || !(e->flags & WE_V2) || (s = e->user) == NULL || !v2s_online(s) ||
                s->slot != due[i])
                continue;
            v->slist[n++] = s;
        }
        if (n == 0)
            continue;
        c.n = n;
        fj_run(v->pool, build_task, &c, n, 16);
        /* Joined: book the packets of the connections built for, then
         * (simulated network) hand them out. */
        for (i = 0; i < n; i++)
            if (v->sbuilt[i])
                tp_conn_packet_settle(v->slist[i]->conn);
        for (w = 0; w <= FJ_MAX_HELPERS; w++) {
            v2s_out *o = &v->out[w];
            v->st.state_records_out += o->records;
            o->records = 0;
            if (v->cfg.external && v->cfg.emit) {
                for (i = 0; i < o->n; i++)
                    v->cfg.emit(v->cfg.emit_ud, &o->to[i], o->pk[i], o->msgs[i].len);
            }
            o->n = 0;
        }
        built += n;
        busy -= t1;
        t1 = loop_now_us();
        busy += t1;
    }
    v->ticks[v->ntick % V2SRV_TICKS].sessions = (uint32_t)built;
    if (built == 0)
        return;
    v->build_us = v->build_us > 0 ? v->build_us * 0.75 + (double)busy / (double)built * 0.25
                                  : (double)busy / (double)built;
    v->st.build_ms = (double)(t1 - t0) / 1000.0;
}

/* The last tick is over, with all that the loop did since it began. */
static void tick_over(v2srv *v, long long now)
{
    v2srv_tick *t = &v->ticks[v->ntick % V2SRV_TICKS];
    uint32_t wait = v2s_voice_wait_take(v);
    loop_times lt;
    unsigned i;
    loop_get_times(v->l, &lt);
    if (v->ntick > 0 && !v->tick_over) {
        t->period_us = (uint32_t)(now - t->at_us);
        for (i = 0; i < LOOP_T_N; i++)
            t->part_us[i] = (uint32_t)(lt.us[i] - v->tick_times.us[i]);
        t->records = (uint32_t)(v->st.state_records_out - v->tick_records);
        t->voice_wait_us = wait;
    }
    v->tick_times = lt;
    v->tick_records = v->st.state_records_out;
}

void v2s_tick_end(v2srv *v)
{
    tick_over(v, loop_time_us(v->l));
    v->tick_over = v->ntick > 0;
}

static void tick_begin(v2srv *v, long long now)
{
    v2srv_tick *t;
    tick_over(v, now);
    v->tick_over = 0;
    v->ntick++;
    t = &v->ticks[v->ntick % V2SRV_TICKS];
    memset(t, 0, sizeof *t);
    t->n = v->ntick;
    t->at_us = now;
    t->late_us = v->now_us > v->next_tick_us ? (uint32_t)(v->now_us - v->next_tick_us) : 0;
}

uint64_t v2srv_tick_last(const v2srv *v) { return v->ntick > 0 && !v->tick_over ? v->ntick - 1u : v->ntick; }

const v2srv_tick *v2srv_tick_get(const v2srv *v, uint64_t n)
{
    const v2srv_tick *t = &v->ticks[n % V2SRV_TICKS];
    return n > 0 && n <= v2srv_tick_last(v) && t->n == n ? t : NULL;
}

void v2s_tick(v2srv *v)
{
    unsigned was = loop_part(v->l, LOOP_T_OTHER);
    long long t0 = loop_time_us(v->l);
    tick_begin(v, t0);
    /* Between the steps nothing points at a session or an entity, so the
     * loop may run there and pass voice on (v2s_voice_serve). */
    v2s_voice_served(v);
    v2s_virtual_run(v);
    if (v->away != V2_AWAY_STAYS) { /* nobody is sent anything now (held.c) */
        v2s_sbx_listen(v);
        (void)loop_part(v->l, was);
        return;
    }
    v2s_demo_step(v);
    (void)loop_look(v->l); /* after work in the part that t0 began in: else it is counted to the next one */
    (void)loop_part(v->l, LOOP_T_SWEATBOX);
    v2s_sbx_step(v);
    v2s_voice_serve(v);
    (void)loop_part(v->l, LOOP_T_INTEREST);
    world_forward(v->wd, v->now_ms);
    v2s_voice_serve(v);
    v2s_pass(v);
    v2s_voice_serve(v);
    (void)loop_part(v->l, LOOP_T_FSD);
    v2s_bridge_positions(v);
    v2s_acc_step(v);
    v2s_voice_serve(v);
    (void)loop_part(v->l, LOOP_T_SNAPSHOT);
    build(v);
    (void)loop_part(v->l, LOOP_T_SEND);
    if (v->cfg.hooks.tick != NULL) /* positions to the other edges */
        v->cfg.hooks.tick(v->cfg.hooks.ud);
    (void)loop_part(v->l, was);
    t0 = loop_last_us(v->l) - t0;
    v->ticks[v->ntick % V2SRV_TICKS].tick_us = (uint32_t)t0;
    metric_hist_observe(&v->st.tick_time, (double)t0 / 1e6);
    v->st.tick_ms = (double)t0 / 1000.0;
    if (v->st.tick_ms > v->st.tick_ms_max)
        v->st.tick_ms_max = v->st.tick_ms;
}

int v2s_snap_init(v2srv *v)
{
    unsigned helpers;
    if (v->cfg.build_threads < 0)
        helpers = fj_auto_helpers(7); /* like the FSD write pool: beyond 8 threads the loop thread is the limit */
    else
        helpers = (unsigned)v->cfg.build_threads;
    v->pool = helpers ? fj_start(helpers) : NULL;
    return 0;
}

/* The scratch of the builders from w on. */
static void out_free(v2srv *v, unsigned w)
{
    for (; w <= FJ_MAX_HELPERS; w++) {
        v2s_out *o = &v->out[w];
        free(o->pk);
        free(o->msgs);
        free(o->to);
        o->pk = NULL;
        o->msgs = NULL;
        o->to = NULL;
        o->n = o->cap = 0;
    }
}

void v2s_snap_threads(v2srv *v)
{
    out_free(v, fj_helpers(v->pool) + 1u);
    v2s_voice_threads(v);
}

void v2s_snap_free(v2srv *v)
{
    fj_stop(v->pool);
    v->pool = NULL;
    out_free(v, 0);
}

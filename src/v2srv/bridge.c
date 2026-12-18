/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: interop with the plaintext FSD server in the same process.
 *
 * Each v2 session has an FSD peer (src/fsd/peer.h): an FSD session without
 * a socket, registered under a unique alias (its label, or label_2 ... when
 * the label is taken), so plaintext clients never see two identical
 * callsigns. Both directions go through the FSD <-> v2 mapping (fsdmap):
 *
 *   v2 -> FSD  a message a v2 session sends is rendered as an FSD line from
 *              its peer and handed to the FSD server, which routes it to
 *              plaintext clients only (v2 receivers already got it
 *              natively). Positions are synthesized from the world's model:
 *              `@` / `%` every 5 s, `^` at 5 Hz once a plaintext client sent
 *              `$SF`, and every 30 s while nobody plaintext is online (to
 *              keep the web view current).
 *   FSD -> v2  lines FSD delivers to a peer are mapped and sent to that v2
 *              session. Plaintext clients' positions enter the world through
 *              a server-side sender filter (they get handles, tiers and
 *              STATE like anyone else).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "v2/fsdmotion.h"
#include "v2srv/internal.h"

#define FAST_TIMEOUT_MS 30000u /* $SF 1 lasts this long without a refresh */

/* ---- resolver ---------------------------------------------------------------------- */

/* A callsign nobody online uses may still name a kept plan (aplan.c). */
static int aplan_session(v2srv *v, slice callsign, uint64_t *session)
{
    uint64_t id = v2s_aplan_id(v, callsign);
    if (id == 0)
        return -1;
    *session = id;
    return 0;
}

static int aplan_callsign(v2srv *v, uint64_t session, char *out, size_t cap)
{
    const char *l = v2s_aplan_label(v, session);
    size_t n = l ? strlen(l) : 0;
    if (l == NULL || n > cap)
        return -1;
    memcpy(out, l, n);
    return (int)n;
}

static int r_to_session(void *user, slice callsign, uint64_t *session)
{
    v2s_sess *s = user;
    v2s_sess *t;
    if (s->srv->fsd != NULL)
        return fsd_id_of(s->srv->fsd, callsign, session) == 0 ? 0 : aplan_session(s->srv, callsign, session);
    /* No FSD server: labels (the session itself first). */
    if (slice_eq_cstr(callsign, s->label)) {
        *session = s->id;
        return 0;
    }
    for (t = s->srv->all; t; t = t->all_next)
        if (t->state == VS_ONLINE && slice_eq_cstr(callsign, t->label)) {
            *session = t->id;
            return 0;
        }
    return aplan_session(s->srv, callsign, session);
}

static int r_to_callsign(void *user, uint64_t session, char *out, size_t cap)
{
    v2s_sess *s = user;
    v2s_sess *t;
    size_t n;
    if (s->srv->fsd != NULL) {
        int k = fsd_callsign_of(s->srv->fsd, session, out, cap);
        return k >= 0 ? k : aplan_callsign(s->srv, session, out, cap);
    }
    /* No FSD server: v2 sessions go by their labels (stored plan text). */
    t = session == s->id ? s : v2s_find(s->srv, session);
    if (t == NULL || (n = strlen(t->label)) > cap)
        return aplan_callsign(s->srv, session, out, cap);
    memcpy(out, t->label, n);
    return (int)n;
}

void v2s_resolver(v2s_sess *s, v2_resolver *r)
{
    r->user = s;
    r->to_session = r_to_session;
    r->to_callsign = r_to_callsign;
    r->self = s->id;
}

static int rs_to_session(void *user, slice callsign, uint64_t *session)
{
    v2srv *v = user;
    if (v->fsd != NULL && fsd_id_of(v->fsd, callsign, session) == 0)
        return 0;
    return aplan_session(v, callsign, session);
}

static int rs_to_callsign(void *user, uint64_t session, char *out, size_t cap)
{
    v2srv *v = user;
    int k = v->fsd != NULL ? fsd_callsign_of(v->fsd, session, out, cap) : -1;
    return k >= 0 ? k : aplan_callsign(v, session, out, cap);
}

void v2s_fsd_resolver(v2srv *v, v2_resolver *r)
{
    r->user = v;
    r->to_session = rs_to_session;
    r->to_callsign = rs_to_callsign;
    r->self = 0;
}

int v2s_is_fsd(v2srv *v, uint64_t id) { return v->fsd != NULL && fsd_id_is_real(v->fsd, id); }

/* ---- v2 -> FSD ----------------------------------------------------------------------- */

void v2s_bridge_lines(fsd_peer *peer, const char *p, size_t n)
{
    while (n > 0) {
        const char *nl = memchr(p, '\n', n);
        size_t k = nl ? (size_t)(nl - p) : n, line = k;
        if (line > 0 && p[line - 1u] == '\r')
            line--;
        if (line > 0 && peer != NULL)
            fsd_peer_input(peer, slice_make(p, line));
        if (nl == NULL)
            break;
        p += k + 1u;
        n -= k + 1u;
    }
}

void v2s_bridge_send(v2s_sess *s, const v2_msg *m)
{
    v2srv *v = s->srv;
    v2_fsdmap map;
    v2_resolver r;
    int rc;
    if (v->fsd == NULL || s->peer == NULL)
        return;
    if (m->type == V2_MSG_ATC_CONFIG && m->u.atc_config.nfreq == 0) {
        fsd_peer_set_atc(s->peer, m->u.atc_config.facility, "199.998");
        return;
    }
    if (m->type == V2_MSG_ATC_CONFIG) {
        char f[16];
        uint32_t k = m->u.atc_config.freq_khz[0];
        if (k >= 100000u && k < 200000u) {
            size_t n = v2s_putu(f, sizeof f, 0, k / 1000u, 10); /* 1xx.yyy: k is 100000..199999 */
            f[n++] = '.';
            f[n++] = (char)('0' + k % 1000u / 100u);
            f[n++] = (char)('0' + k % 100u / 10u);
            f[n++] = (char)('0' + k % 10u);
            f[n] = '\0';
            fsd_peer_set_atc(s->peer, m->u.atc_config.facility, f);
        }
        return; /* the next % carries it */
    }
    if (fsd_real_online(v->fsd) == 0)
        return;
    v2s_resolver(s, &r);
    v2_fsdmap_init(&map, &r, &v->vb);
    buf_reset(&v->lb);
    rc = v2_fsd_from_v2(&map, m, &v->lb);
    if (rc != 1 || v->lb.err) {
        log_debug("v2: %s from %016llx has no FSD form: %s", v2_msg_name(m->type), (unsigned long long)s->id,
                  v2_fsd_result_name(rc));
        return;
    }
    v2s_bridge_lines(s->peer, v->lb.p, v->lb.len);
}

static void position_line(v2srv *v, v2s_sess *s, const v2_motion *m, int fast)
{
    v2_fsd_position p;
    const char *alias = fsd_peer_alias(s->peer);
    if (v2_fsd_from_motion(m, v->now_ms, fast ? V2_POS_FAST : V2_POS_PILOT, &p) != 0)
        return;
    p.rating = s->rating;
    if (s->role != V2_ROLE_PILOT) {
        p.kind = V2_POS_ATC;
        p.flags = 0;
        p.facility = s->facility;
        p.vis_range_nm = (uint16_t)(s->range_nm > 65535u ? 65535u : s->range_nm);
        p.nfreq = s->nfreq;
        memcpy(p.freq_khz, s->freq_khz, sizeof p.freq_khz);
        if (p.nfreq == 0) {
            p.nfreq = 1;
            p.freq_khz[0] = 199998u;
        }
        p.elevation = 0;
    }
    buf_reset(&v->lb);
    if (v2_fsd_put_position(&v->lb, slice_cstr(alias), &p) != 0 || v->lb.err)
        return;
    v2s_bridge_lines(s->peer, v->lb.p, v->lb.len);
}

void v2s_bridge_positions(v2srv *v)
{
    v2s_sess *s;
    uint32_t now = v->now_ms;
    int real;
    if (v->fsd == NULL)
        return;
    real = fsd_real_online(v->fsd) > 0;
    for (s = v->all; s; s = s->all_next) {
        const v2_motion *m;
        int fast;
        if (s->state != VS_ONLINE || s->peer == NULL || s->slot == WORLD_NONE)
            continue;
        if (v2_time_diff(now, s->next_fsd_pos) < 0 &&
            !(s->fsd_fast && real && v2_time_diff(now, s->next_fsd_fast) >= 0))
            continue;
        m = world_latest(v->wd, s->slot);
        if (m == NULL)
            continue;
        if (s->fsd_fast && v2_time_diff(now, s->fast_until) >= 0)
            s->fsd_fast = 0;
        fast = s->fsd_fast && real && s->role == V2_ROLE_PILOT && v2_time_diff(now, s->next_fsd_pos) < 0;
        position_line(v, s, m, fast);
        if (fast) {
            s->next_fsd_fast = now + V2S_FSD_FAST_MS;
        } else {
            s->next_fsd_pos = now + (real ? V2S_FSD_POS_MS : V2S_FSD_IDLE_POS_MS);
            s->next_fsd_fast = now + V2S_FSD_FAST_MS;
        }
    }
}

/* ---- FSD -> v2 ----------------------------------------------------------------------- */

static void on_peer_line(void *ud, void *user, const char *line, size_t n)
{
    v2srv *v = ud;
    v2s_sess *s = user;
    v2_fsdmap map;
    v2_resolver r;
    v2_fsd_result res;
    slice l = slice_make(line, n);
    fsd_type t;
    int rc;
    if (s == NULL || s->magic != V2S_SESS_MAGIC || s->state != VS_ONLINE)
        return; /* a demo aircraft (demo.c) hears nothing */
    t = fsd_type_of(l);
    switch (t) {
    case FSD_PILOT_POSITION:
    case FSD_FAST_POSITION:
    case FSD_SLOW_POSITION:
    case FSD_STOPPED_POSITION:
    case FSD_ATC_POSITION:
    case FSD_SECONDARY_VIS:
    case FSD_ADD_ATC:
    case FSD_ADD_PILOT:
    case FSD_DELETE_ATC:
    case FSD_DELETE_PILOT:
    case FSD_ERROR:
        return; /* the world and the v2 server tell v2 sessions these */
    default:
        break;
    }
    v2s_resolver(s, &r);
    v2_fsdmap_init(&map, &r, NULL);
    rc = v2_fsd_to_v2(&map, l, &res);
    if (t == FSD_SEND_FAST) {
        slice on = fsd_field(&res.pkt, 2);
        s->fsd_fast = on.n == 1 && on.p[0] == '1';
        s->fast_until = v->now_ms + FAST_TIMEOUT_MS;
        return;
    }
    if (rc != V2_FSD_MSG)
        return;
    if (res.msg.type == V2_MSG_FLIGHT_PLAN && v2s_aplan_label(v, res.msg.u.fp.subject) != NULL)
        return; /* a kept plan: the v2 server told its sessions itself */
    (void)v2s_send(s, &res.msg);
}

static void on_peer_closed(void *ud, void *user, const char *why)
{
    v2s_sess *s = user;
    if (s == NULL)
        return;
    if (s->magic != V2S_SESS_MAGIC) {
        v2s_demo_peer_closed(ud, user);
        return;
    }
    s->peer = NULL;
    if (s->state == VS_ONLINE) {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_KILL);
        m.u.kill.target = s->id;
        m.u.kill.reason = slice_cstr(why ? why : "");
        (void)v2s_send(s, &m);
        s->srv->st.kicks++;
        v2s_close(s, V2_UNBIND_KILLED, why ? why : "removed by FSD");
    }
}

static void on_client_login(void *ud, uint64_t id, const fsd_online *o)
{
    v2srv *v = ud;
    v2s_fsdc *c;
    world_info in;
    v2_filter_params fp;
    if (v2s_idmap_get(&v->fsdc, id) != NULL)
        return;
    c = calloc(1, sizeof *c);
    if (c == NULL)
        return;
    memset(&in, 0, sizeof in);
    in.kind = o->is_atc ? V2_ROLE_ATC : V2_ROLE_PILOT;
    v2s_strcpy(in.label, sizeof in.label, o->callsign);
    in.cid = (uint32_t)o->cid;
    in.rating = (uint8_t)o->rating;
    v2s_strcpy(in.real_name, sizeof in.real_name, o->real_name ? o->real_name : "");
    c->id = id;
    c->slot = world_add(v->wd, id, WE_FSD, &in, c);
    if (c->slot == WORLD_NONE || v2s_idmap_add(&v->fsdc, id, c) != 0) {
        if (c->slot != WORLD_NONE)
            world_remove(v->wd, c->slot, V2_UNBIND_LOGOFF);
        free(c);
        return;
    }
    v2_filter_params_default(&fp);
    v2_filter_init(&c->f, &fp);
    if (!o->is_atc)
        v2s_aplan_fsd_login(v, id); /* a plan kept for its callsign attaches */
}

static void on_client_logout(void *ud, uint64_t id)
{
    v2srv *v = ud;
    v2s_fsdc *c = v2s_idmap_get(&v->fsdc, id);
    if (c == NULL)
        return;
    v2s_idmap_del(&v->fsdc, id, c);
    if (c->slot != WORLD_NONE)
        world_remove(v->wd, c->slot, V2_UNBIND_LOGOFF);
    free(c);
    v2s_track_session_down(v, id, 0); /* plaintext clients do not resume */
}

/* A plaintext controller's handoff, track data or #PC CCP: the shared
 * track learns it like a v2 controller's message. */
static void on_client_atc(void *ud, uint64_t id, slice line) { v2s_track_fsd_line(ud, id, line); }

static void on_client_position(void *ud, uint64_t id, slice line)
{
    v2srv *v = ud;
    v2s_fsdc *c = v2s_idmap_get(&v->fsdc, id);
    v2_fsdmap map;
    v2_resolver r;
    v2_fsd_result res;
    v2_motion out;
    world_ent *e;
    if (c == NULL || (e = world_get(v->wd, c->slot)) == NULL)
        return;
    memset(&r, 0, sizeof r);
    v2_fsdmap_init(&map, &r, NULL);
    if (v2_fsd_to_v2(&map, line, &res) != V2_FSD_POSITION)
        return;
    if (v2_motion_from_fsd(&res.pos, v->now_ms, &c->truth) != 0)
        return;
    c->have_truth = 1;
    if (res.pos.kind == V2_POS_ATC) {
        world_scope sc;
        v2_msg config;
        v2_fsd_atc_config(&res.pos, id, &config);
        if (memcmp(&c->atc, &config.u.atc_config, sizeof c->atc) != 0) {
            c->atc = config.u.atc_config;
            /* Refresh the binding in every receiver's view, including on other edges. */
            world_set_info(v->wd, c->slot, &e->info);
        }
        world_scope_default(&sc, res.pos.facility, (uint32_t)res.pos.vis_range_nm * V2_NM_CM);
        world_set_scope(v->wd, c->slot, &sc);
    }
    v2_filter_set_demand(&c->f, &e->demand);
    if (v2_filter_step(&c->f, &c->truth, &out) == 0)
        return;
    out.seq = ++c->seq;
    v2_filter_commit(&c->f, &out);
    world_update(v->wd, c->slot, &out);
    v->st.states_in++;
}

/* A plaintext controller amended a v2 pilot's plan: FSD relayed the $AM
 * to every controller (v2 ones through their peers); the pilot's session
 * keeps the new plan and stores it. */
static void on_peer_plan(void *ud, void *user, slice fields)
{
    v2s_sess *s = user;
    (void)ud;
    if (s == NULL || s->magic != V2S_SESS_MAGIC || s->state != VS_ONLINE || s->role != V2_ROLE_PILOT)
        return;
    if (v2s_fp_set_fields(s, fields, s->fp_rev + 1u) != 0)
        return;
    v2s_fp_changed(s);
    /* The pilot's write allowance: a flood of amendments is stored at
     * most once a second (the latest), never refused. */
    if (v2s_write_take(s)) {
        s->fp_store_due = 0;
        v2s_fp_store(s);
    } else {
        s->fp_store_due = 1;
    }
}

/* $AM to a callsign nobody online uses (the FSD server asks). From a peer:
 * the v2 server already made the change (aplan.c), only say whether it
 * keeps that plan. From a plaintext controller: keep (or change) it. */
static int on_plan_absent(void *ud, uint64_t from, int from_peer, slice callsign, slice fields)
{
    v2srv *v = ud;
    v2_plan pl;
    slice *dst[14];
    size_t i, at = 0;
    if (from_peer)
        return v2s_aplan_id(v, callsign) != 0 ? 0 : -1;
    memset(&pl, 0, sizeof pl);
    dst[0] = &pl.rules;
    dst[1] = &pl.aircraft;
    dst[2] = &pl.tas;
    dst[3] = &pl.dep;
    dst[4] = &pl.dep_time;
    dst[5] = &pl.act_dep_time;
    dst[6] = &pl.alt;
    dst[7] = &pl.dest;
    dst[8] = &pl.hrs_enroute;
    dst[9] = &pl.min_enroute;
    dst[10] = &pl.hrs_fuel;
    dst[11] = &pl.min_fuel;
    dst[12] = &pl.alternate;
    dst[13] = &pl.remarks;
    for (i = 0; i < 14; i++) {
        const char *c = at < fields.n ? memchr(fields.p + at, ':', fields.n - at) : NULL;
        if (c == NULL)
            return -1; /* fewer than the 15 fields of a plan */
        *dst[i] = slice_make(fields.p + at, (size_t)(c - fields.p) - at);
        at = (size_t)(c - fields.p) + 1u;
    }
    pl.route = slice_make(fields.p + at, fields.n - at);
    return v2s_aplan_put(v, from, callsign, &pl, 0, NULL);
}

static void add_existing(void *ctx, const fsd_online *o)
{
    if (!o->v2)
        on_client_login(ctx, o->id, o);
}

void v2s_bridge_init(v2srv *v)
{
    fsd_peer_hooks h;
    if (v->fsd == NULL)
        return;
    memset(&h, 0, sizeof h);
    h.ud = v;
    h.line = on_peer_line;
    h.closed = on_peer_closed;
    h.client_login = on_client_login;
    h.client_logout = on_client_logout;
    h.client_position = on_client_position;
    h.plan = on_peer_plan;
    h.atc = on_client_atc;
    h.plan_absent = on_plan_absent;
    h.plan_lookup = v2s_aplan_lookup;
    fsd_set_peer_hooks(v->fsd, &h);
    /* Plaintext clients already online (the v2 server started late). */
    fsd_each_online(v->fsd, add_existing, v);
}

void v2s_bridge_join(v2s_sess *s)
{
    v2srv *v = s->srv;
    fsd_peer_info in;
    if (v->fsd == NULL || s->peer != NULL)
        return;
    memset(&in, 0, sizeof in);
    in.id = s->id;
    in.label = s->label;
    in.cid = s->cid;
    in.real_name = s->real_name;
    in.rating = s->rating;
    in.max_rating = s->max_rating;
    in.is_atc = s->role != V2_ROLE_PILOT;
    in.sim_type = (int)s->sim_type;
    in.client_name = s->client_name;
    in.ip = s->ip;
    in.user = s;
    s->peer = fsd_peer_add(v->fsd, &in);
    if (s->peer == NULL)
        log_warn("v2: %s (%016llx) has no FSD alias: plaintext clients will not see it", s->label,
                 (unsigned long long)s->id);
    s->next_fsd_pos = v->now_ms;
}

void v2s_bridge_leave(v2s_sess *s)
{
    if (s->peer != NULL) {
        fsd_peer_remove(s->peer, s->close_why);
        s->peer = NULL;
    }
}

void v2s_bridge_stop(v2srv *v)
{
    if (v->fsd)
        fsd_set_peer_hooks(v->fsd, NULL);
}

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
#include "core/text.h"
#include "text/server.h"
#include "v2/fsdmotion.h"
#include "v2srv/internal.h"

/* ---- resolver ---------------------------------------------------------------------- */

static int r_to_session(void *user, slice callsign, uint64_t *session)
{
    v2s_sess *s = user;
    v2s_sess *t;
    if (s->srv->fsd != NULL)
        return fsd_id_of(s->srv->fsd, callsign, session);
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
    return -1;
}

static int r_to_callsign(void *user, uint64_t session, char *out, size_t cap)
{
    v2s_sess *s = user;
    v2s_sess *t;
    size_t n;
    if (s->srv->fsd != NULL)
        return fsd_callsign_of(s->srv->fsd, session, out, cap);
    /* No FSD server: v2 sessions go by their labels (stored plan text). */
    t = session == s->id ? s : v2s_find(s->srv, session);
    if (t == NULL || (n = strlen(t->label)) > cap)
        return -1;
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
    if (m->type == V2_MSG_ATC_CONFIG && m->u.atc_config.nfreq > 0) {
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
    /* Nobody plaintext: only the plan of a virtual session, for the web pages
     * and whoever comes later. */
    if (fsd_real_online(v->fsd) == 0 && !(s->virt != NULL && m->type == V2_MSG_FLIGHT_PLAN))
        return;
    v2s_resolver(s, &r);
    v2_fsdmap_init(&map, &r, &v->vb);
    buf_reset(&v->lb);
    rc = v2_fsd_from_v2(&map, m, &v->lb);
    if (rc != 1 || v->lb.err) {
        log_debug(TE(server_v2_log_no_fsd_form), v2_msg_name(m->type), (unsigned long long)s->id,
                  v2_fsd_result_name(rc));
        return;
    }
    v2s_bridge_lines(s->peer, v->lb.p, v->lb.len);
}

static void position_line(v2srv *v, v2s_sess *s, const v2_motion *m, int fast)
{
    v2_fsd_position p;
    const char *alias = fsd_peer_alias(s->peer);
    const world_ent *x = world_get(v->wd, s->slot);
    if (v2_fsd_from_motion(m, v->now_ms, fast ? V2_POS_FAST : V2_POS_PILOT, &p) != 0)
        return;
    p.rating = s->rating;
    if (!fast) {
        /* the last field of @, always there: 0 if the client gave none */
        p.flags |= V2_POS_HAS_PDELTA;
        p.pdelta_ft = x != NULL ? x->slow.pdelta_ft : 0;
    } else if (x != NULL && x->slow.ground_known) {
        v2_fsd_set_ground(&p, x->slow.ground_ft);
    }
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

/* How often FSD hears where a v2 aircraft is. With no plaintext client online
 * (real) that is for the overview page and the data feeds: as often, unless so
 * many are online that it would cost the server for nobody's benefit. */
uint32_t v2s_fsd_pos_ms(const v2srv *v, int real)
{
    uint32_t ms = (uint32_t)(((uint64_t)v->nonline + v->nvirtual + v->ndemo_up) * 1000u / V2S_FSD_IDLE_POS_PER_S);
    if (real || ms < V2S_FSD_POS_MS)
        return V2S_FSD_POS_MS;
    return ms < V2S_FSD_IDLE_POS_MAX_MS ? ms : V2S_FSD_IDLE_POS_MAX_MS;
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
        fast = s->fsd_fast && real && s->role == V2_ROLE_PILOT && v2_time_diff(now, s->next_fsd_pos) < 0;
        position_line(v, s, m, fast);
        if (fast) {
            s->next_fsd_fast = now + V2S_FSD_FAST_MS;
        } else {
            s->next_fsd_pos = now + v2s_fsd_pos_ms(v, real);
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
    if (s == NULL || s->magic != V2S_SESS_MAGIC || s->state != VS_ONLINE) {
        /* A demo aircraft (demo.c) hears nothing, but has a configuration. */
        uint64_t demo = v2s_demo_id(user);
        if (demo != 0)
            (void)v2s_acc_query(v, demo, l);
        return;
    }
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
    if (s->role == V2_ROLE_PILOT && (s->client_caps & V2_CAP_AIRCRAFT_CONFIG) && v2s_acc_query(v, s->id, l))
        return;
    v2s_resolver(s, &r);
    v2_fsdmap_init(&map, &r, NULL);
    rc = v2_fsd_to_v2(&map, l, &res);
    if (t == FSD_SEND_FAST) {
        slice on = fsd_field(&res.pkt, 2);
        s->fsd_fast = on.n == 1 && on.p[0] == '1'; /* until FSD says otherwise: it tells changes only */
        return;
    }
    if (rc != V2_FSD_MSG)
        return;
    (void)v2s_send(s, &res.msg);
}

/* The website or the API wrote to a session, or to everyone. A line break or
 * tab becomes a space: a v2 text is one line, and has no control bytes. */
static int on_peer_text(void *ud, void *user, const char *text)
{
    v2srv *v = ud;
    v2s_sess *s = user;
    v2_msg m;
    if (s == NULL || s->magic != V2S_SESS_MAGIC || s->state != VS_ONLINE)
        return 0; /* a demo aircraft hears nothing */
    buf_reset(&v->lb);
    for (; *text; text++)
        buf_putc(&v->lb, (unsigned char)*text < 0x20 || *text == 0x7F ? ' ' : *text);
    v2_msg_init(&m, V2_MSG_TEXT);
    m.u.text.from = 0; /* the server */
    m.u.text.to.kind = V2_DEST_SESSION;
    m.u.text.to.session = s->id;
    m.u.text.text = slice_make(v->lb.p, v->lb.len);
    if (v->lb.err || !v2_text_valid(m.u.text.text))
        return -1;
    (void)v2s_send(s, &m);
    return 0;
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
        if (!v2_text_valid(m.u.kill.reason))
            m.u.kill.reason = slice_cstr("");
        (void)v2s_send(s, &m);
        s->srv->st.kicks++;
        v2s_close(s, V2_UNBIND_KILLED, TE(server_v2_log_closed_kicked)); /* why does not outlive this call */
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
}

static void on_client_logout(void *ud, uint64_t id)
{
    v2srv *v = ud;
    v2s_fsdc *c = v2s_idmap_get(&v->fsdc, id);
    if (c == NULL)
        return;
    v2s_sbx_left(v, id);
    v2s_idmap_del(&v->fsdc, id, c);
    if (c->slot != WORLD_NONE)
        world_remove(v->wd, c->slot, V2_UNBIND_LOGOFF);
    free(c);
}

/* What c does now, t, into the world, if anyone should hear of it: 1 if so. */
static int client_state(v2srv *v, v2s_fsdc *c, const world_ent *e, const v2_motion *t)
{
    v2_motion out;
    v2_filter_set_demand(&c->f, &e->demand);
    if (v2_filter_step(&c->f, t, &out) == 0)
        return 0;
    out.seq = ++c->seq;
    v2_filter_commit(&c->f, &out);
    world_update(v->wd, c->slot, &out);
    v->st.states_in++;
    return 1;
}

/* A new configuration does not wait for the next position, which may be 5 s
 * away: it goes out now, with where the last position says the aircraft is
 * by now. 0 if the sender filter wants it later. */
int v2s_bridge_client_now(v2srv *v, v2s_fsdc *c)
{
    const world_ent *e = world_get(v->wd, c->slot);
    v2_motion t = c->truth;
    v2_pose p;
    v2_rates r;
    const v2_discrete *d = &c->truth.disc, *told = &c->f.last.disc;
    if (e == NULL || !c->have_truth ||
        (c->f.have_last && d->lights == told->lights && d->config == told->config && d->flaps == told->flaps &&
         d->engines == told->engines))
        return 1; /* nothing to tell, or a position took it along */
    v2_model(&c->truth, v->now_ms, &p);
    v2_model_rates(&c->truth, v->now_ms, &r);
    t.t0 = v->now_ms;
    t.lat = p.lat;
    t.lon = p.lon;
    t.alt = p.alt;
    t.hdg = p.hdg;
    t.pitch = p.pitch;
    t.bank = p.bank;
    t.vn = p.vn;
    t.ve = p.ve;
    t.vu = p.vu;
    t.yaw_rate = r.yaw;
    t.roll_rate = r.roll;
    t.pitch_rate = r.pitch;
    t.acc_along = r.acc_along;
    t.acc_vert = r.acc_vert;
    v2_motion_canon(&t);
    return client_state(v, c, e, &t);
}

/* A plaintext client sent someone its aircraft's configuration. */
static void on_client_config(void *ud, uint64_t id, slice json)
{
    v2srv *v = ud;
    v2s_fsdc *c = v2s_idmap_get(&v->fsdc, id);
    const world_ent *e;
    if (c != NULL && (e = world_get(v->wd, c->slot)) != NULL && e->info.kind == V2_ROLE_PILOT)
        v2s_acc_client(v, c, json);
}

static void on_client_position(void *ud, uint64_t id, slice line)
{
    v2srv *v = ud;
    v2s_fsdc *c = v2s_idmap_get(&v->fsdc, id);
    v2_fsdmap map;
    v2_resolver r;
    v2_fsd_result res;
    world_ent *e;
    int32_t ground = 0;
    int low;
    if (c == NULL || (e = world_get(v->wd, c->slot)) == NULL)
        return;
    memset(&r, 0, sizeof r);
    v2_fsdmap_init(&map, &r, NULL);
    if (v2_fsd_to_v2(&map, line, &res) != V2_FSD_POSITION)
        return;
    if (v2_motion_from_fsd(&res.pos, v->now_ms, &c->truth) != 0)
        return;
    c->have_truth = 1;
    if (e->info.kind == V2_ROLE_PILOT) {
        v2s_acc_apply(c);
        v2s_acc_want(v, c, e);
    }
    /* An impossible difference is no difference: the last one stays. */
    if (res.pos.kind == V2_POS_PILOT && (res.pos.flags & V2_POS_HAS_PDELTA) &&
        res.pos.pdelta_ft >= -V2_PDELTA_MAX_FT && res.pos.pdelta_ft <= V2_PDELTA_MAX_FT)
        v2s_pdelta_set(v, c->slot, &c->pd, res.pos.pdelta_ft);
    if ((low = v2_fsd_ground(&res.pos, &ground)) >= 0)
        v2s_ground_set(v, c->slot, low, ground);
    if (res.pos.kind == V2_POS_ATC) {
        world_scope sc;
        world_scope_default(&sc, res.pos.facility, (uint32_t)res.pos.vis_range_nm * V2_NM_CM);
        world_set_scope(v->wd, c->slot, &sc);
        c->nfreq = res.pos.nfreq;
        memcpy(c->freq_khz, res.pos.freq_khz, sizeof c->freq_khz);
    }
    (void)client_state(v, c, e, &c->truth);
}

/* A plaintext controller amended a v2 pilot's plan: FSD relayed the $AM
 * to every controller (v2 ones through their peers); the pilot's session
 * keeps the new plan and stores it. */
static void on_peer_plan(void *ud, void *user, uint64_t by, slice fields)
{
    v2s_sess *s = user;
    (void)ud;
    if (s == NULL || s->magic != V2S_SESS_MAGIC || s->state != VS_ONLINE || s->role != V2_ROLE_PILOT)
        return;
    if (v2s_fp_set_fields(s, fields, s->fp_rev + 1u) != 0)
        return;
    v2s_fp_changed(s);
    if (s->virt != NULL) {
        v2s_virtual_amended(s, by);
        return;
    }
    /* The pilot's write allowance: a flood of amendments is stored at
     * most once a second (the latest), never refused. */
    if (v2s_write_take(s)) {
        s->fp_store_due = 0;
        v2s_fp_store(s);
    } else {
        s->fp_store_due = 1;
    }
}

/* What a plaintext controller entered about a v2 pilot. Only the sweatbox has a use for it here. */
static void on_peer_entry(void *ud, void *user, uint64_t by, char what, slice value)
{
    v2s_sess *s = user;
    v2_msg m;
    if (s == NULL || s->magic != V2S_SESS_MAGIC || s->state != VS_ONLINE)
        return;
    v2_msg_init(&m, V2_MSG_ATC_DATA);
    m.u.atc_data.from = by;
    m.u.atc_data.target = s->id;
    m.u.atc_data.op = what == 'B' ? V2_ATC_BEACON : what == 'T' ? V2_ATC_TEMP_ALT : V2_ATC_FINAL_ALT;
    m.u.atc_data.argc = 1;
    m.u.atc_data.argv[0] = value;
    v2s_sbx_entered(ud, &m);
}

/* "@99997", "@22800&@99997": the frequencies. How many, 0: none. */
static size_t freqs_of(slice to, uint32_t *khz, size_t cap)
{
    size_t i = 0, n = 0;
    while (i < to.n) {
        uint32_t v = 0;
        size_t k;
        if (to.p[i] == '&')
            i++;
        if (i >= to.n || to.p[i] != '@' || to.n - i < 6u || n == cap)
            return 0;
        for (k = 1; k <= 5u; k++) {
            if (to.p[i + k] < '0' || to.p[i + k] > '9')
                return 0;
            v = v * 10u + (uint32_t)(to.p[i + k] - '0');
        }
        khz[n++] = 100000u + v;
        i += 6u;
        if (i < to.n && to.p[i] != '&')
            return 0;
    }
    return n;
}

/* Text of a plaintext client that may be for the sweatbox. */
static int on_client_text(void *ud, uint64_t id, slice to, slice text)
{
    v2srv *v = ud;
    uint32_t khz[V2_MAX_FREQS];
    size_t n = freqs_of(to, khz, V2_MAX_FREQS), i;
    char b[2u * FSD_MAX_LINE];
    slice u;
    size_t k = 0;
    if (v->sbx == NULL || text.n > FSD_MAX_LINE)
        return 0;
    for (i = 0; i < text.n; i++) { /* Latin-1 to UTF-8 */
        unsigned char c = (unsigned char)text.p[i];
        if (c >= 0x80) {
            b[k++] = (char)(0xC0u | (c >> 6));
            b[k++] = (char)(0x80u | (c & 0x3Fu));
        } else {
            b[k++] = c < 0x20 || c == 0x7F ? ' ' : (char)c;
        }
    }
    u = slice_make(b, k);
    return n > 0 ? v2s_sbx_radio(v, id, khz, n, u) : v2s_sbx_call(v, id, to, u);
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
    h.text = on_peer_text;
    h.client_login = on_client_login;
    h.client_logout = on_client_logout;
    h.client_position = on_client_position;
    h.client_config = on_client_config;
    h.plan = on_peer_plan;
    h.entry = on_peer_entry;
    h.client_text = on_client_text;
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
    in.lang = s->lang;
    in.user = s;
    s->fsd_fast = 0; /* the new peer has not been asked */
    s->acc_told = 0;
    s->peer = fsd_peer_add(v->fsd, &in);
    if (s->peer == NULL)
        log_warn(TE(server_v2_log_no_fsd_alias), s->label, (unsigned long long)s->id);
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

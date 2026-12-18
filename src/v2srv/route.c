/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: the reliable catalog. Every message from a client is checked
 * (state, `from`, role, rate), then routed natively to v2 sessions and,
 * through the session's FSD peer, to plaintext clients. */
#include <stdlib.h>
#include <string.h>

#include "atc/kinds.h"
#include "atc/posrec.h"
#include "core/log.h"
#include "v2srv/internal.h"
#include "v2srv/p2p.h"

#define MSG_RATE_PER_S 20.0
#define MSG_BURST 100.0
#define SEARCH_RATE_PER_S 1.0
#define SEARCH_BURST 5.0
#define LABEL_SET_MIN_MS 5000
#define BAD_LIMIT 50 /* refused or malformed messages (decaying 1/s) before the session is dropped */

/* ---- helpers ------------------------------------------------------------------- */

static int is_supervisor(const v2s_sess *s) { return s->rating >= FSD_RATING_SUPERVISOR; }
static int is_atc(const v2s_sess *s) { return s->role == V2_ROLE_ATC; }
/* The controller audience (ALL_ATC, ATC chat, nearby controllers): the
 * observers listen too, as on FSD. Sending as a controller needs is_atc. */
static int hears_atc(const v2s_sess *s) { return s->role != V2_ROLE_PILOT; }

/* A position client can subscribe, read and send private messages before
 * activating. The session's own position is how it activates. */
static int needs_position(const v2s_sess *s, const v2_msg *m)
{
    if (!(s->client_caps & V2_CAP_POSITION) || !hears_atc(s) ||
        (is_atc(s) && s->position_active && s->facility > 0))
        return 0;
    switch (m->type) {
    case V2_MSG_HANDOFF:
    case V2_MSG_POINTOUT:
    case V2_MSG_SQUAWK_ASSIGN:
    case V2_MSG_ATC_DATA:
    case V2_MSG_CODE_REQUEST:
    case V2_MSG_SECTOR_CLAIM:
    case V2_MSG_FLIGHT_PLAN:
    case V2_MSG_TUNNEL: return 1;
    case V2_MSG_FACILITY_DATA: return m->u.facdata.kind != NAS_FK_POSITION;
    case V2_MSG_TEXT: return m->u.text.to.kind == V2_DEST_FREQUENCY || m->u.text.to.kind == V2_DEST_ALL_PILOTS;
    default: return 0;
    }
}

static void strike(v2s_sess *s, int n)
{
    v2srv *v = s->srv;
    if (s->bad == 0)
        s->bad_t = v2s_wall_ms(v);
    s->bad += n;
    if (s->bad > BAD_LIMIT && s->state != VS_CLOSING) {
        v->st.abuse_closes++;
        log_warn("v2: %s (%016llx) from %s dropped: too many refused messages", s->label, (unsigned long long)s->id,
                 s->ip);
        v2s_fatal(s, V2_EC_RATE_LIMITED, 0, "Too many refused messages");
    }
}

static void refuse(v2s_sess *s, uint8_t code, uint32_t type, uint64_t subject, const char *msg)
{
    v2s_error(s, code, type, subject, NULL, msg);
    strike(s, 1);
}

static int rate_ok(double *tokens, long long *t, long long now, double per_s, double burst);

int v2s_write_take(v2s_sess *s)
{
    int tracks = s->role != V2_ROLE_PILOT && (s->client_caps & V2_CAP_ATC_TRACKS);
    return rate_ok(&s->write_tokens, &s->write_t, v2s_wall_ms(s->srv), tracks ? V2S_WRITE_TRACKS_PER_S : V2S_WRITE_PER_S,
                   tracks ? V2S_WRITE_TRACKS_BURST : V2S_WRITE_BURST);
}

int v2s_write_ok(v2s_sess *s, uint32_t type, uint64_t subject)
{
    v2srv *v = s->srv;
    if (v2s_write_take(s))
        return 1;
    /* Refused, not dropped: a strike each, so only a sustained flood (well
     * over the burst, faster than strikes decay) ends the session. */
    v->st.rate_limited++;
    v->st.writes_limited++;
    refuse(s, V2_EC_RATE_LIMITED, type, subject, "Too many changes; try again shortly");
    return 0;
}

int v2s_facdata_ok(v2s_sess *s, uint32_t type, uint64_t subject)
{
    v2srv *v = s->srv;
    if (rate_ok(&s->fd_tokens, &s->fd_t, v2s_wall_ms(v), V2S_FACDATA_PER_S, V2S_FACDATA_BURST))
        return 1;
    v->st.rate_limited++;
    v->st.writes_limited++;
    refuse(s, V2_EC_RATE_LIMITED, type, subject, "Too many changes; try again shortly");
    return 0;
}

/* The `from` a client wrote: its own id or 0. 1 ok (now its id), 0 refused. */
static int fix_from(v2s_sess *s, uint64_t *from, uint32_t type)
{
    if (*from != 0 && *from != s->id) {
        refuse(s, V2_EC_SOURCE_INVALID, type, 0, "Source invalid");
        return 0;
    }
    *from = s->id;
    return 1;
}

static int rate_ok(double *tokens, long long *t, long long now, double per_s, double burst)
{
    *tokens += (double)(now - *t) * per_s / 1000.0;
    if (*tokens > burst)
        *tokens = burst;
    *t = now;
    if (*tokens < 1.0)
        return 0;
    *tokens -= 1.0;
    return 1;
}

/* The message, encoded once for the control plane (hooks.route,
 * hooks.broadcast). NULL if it does not encode. */
static const uint8_t *encode_for_hooks(v2srv *v, const v2_msg *m, size_t *n)
{
    buf_reset(&v->hb);
    if (v2_msg_encode(&v->hb, m) != V2_MSG_OK || v->hb.err)
        return NULL;
    *n = v->hb.len;
    return (const uint8_t *)v->hb.p;
}

/* A session on another edge (hooks.route). 0 routed, -1 unknown. */
static int to_remote(v2srv *v, uint64_t to, const v2_msg *m)
{
    const uint8_t *p;
    size_t n;
    if (v->cfg.hooks.route == NULL || (p = encode_for_hooks(v, m, &n)) == NULL)
        return -1;
    return v->cfg.hooks.route(v->cfg.hooks.ud, to, p, n);
}

static void to_remote_all(v2srv *v, int who, const v2_msg *m)
{
    const uint8_t *p;
    size_t n;
    if (v->cfg.hooks.broadcast == NULL || (p = encode_for_hooks(v, m, &n)) == NULL)
        return;
    v->cfg.hooks.broadcast(v->cfg.hooks.ud, who, p, n);
}

void v2s_remote_all(v2srv *v, int who, const v2_msg *m) { to_remote_all(v, who, m); }

int v2s_server_text(v2srv *v, uint64_t to, const char *text)
{
    v2_msg m;
    if (to == 0 || !v2_text_valid(slice_cstr(text)))
        return -1;
    if (v->fsd != NULL && v2s_is_fsd(v, to))
        return fsd_message_id(v->fsd, to, text) == 0 ? 0 : -1;
    v2_msg_init(&m, V2_MSG_TEXT);
    m.u.text.from = 0;
    m.u.text.to.kind = V2_DEST_SESSION;
    m.u.text.to.session = to;
    m.u.text.text = slice_cstr(text);
    if (v2s_find(v, to) != NULL)
        return v2s_deliver(v, to, &m);
    return to_remote(v, to, &m);
}

int v2s_deliver(v2srv *v, uint64_t to, const v2_msg *m)
{
    v2s_sess *t = v2s_find(v, to);
    if (t == NULL || !v2s_online(t))
        return -1;
    return v2s_send(t, m);
}

/* v2 sessions this one sees (its visible table): the radio and "nearby"
 * audience. need_atc: controllers only. */
static void deliver_in_view(v2s_sess *s, const v2_msg *m, int need_atc)
{
    v2srv *v = s->srv;
    world_ent *e = s->slot != WORLD_NONE ? world_get(v->wd, s->slot) : NULL;
    uint32_t i;
    if (e == NULL || e->obs == NULL)
        return;
    for (i = 0; i < e->obs->nsorted; i++) {
        const world_vis *vis = &e->obs->v[e->obs->sorted[i]];
        world_ent *x = world_get(v->wd, vis->slot);
        v2s_sess *t;
        if (x == NULL || x->gen != vis->gen)
            continue;
        if (x->flags & WE_REMOTE) {
            /* Someone on another edge in view. */
            if (!need_atc || x->info.kind != V2_ROLE_PILOT)
                (void)to_remote(v, x->session, m);
            continue;
        }
        if (!(x->flags & WE_V2))
            continue;
        t = x->user;
        if (t == NULL || !v2s_online(t) || (need_atc && !hears_atc(t)))
            continue;
        (void)v2s_send(t, m);
    }
}

enum {
    ALL_ANY = V2SRV_TO_ALL,
    ALL_ATC = V2SRV_TO_ATC,
    ALL_PILOTS = V2SRV_TO_PILOTS,
    ALL_SUP = V2SRV_TO_SUP,
    ALL_NAS = V2SRV_TO_NAS
};

static int in_audience(const v2s_sess *t, int who)
{
    switch (who) {
    case ALL_ANY: return 1;
    case ALL_ATC: return hears_atc(t);
    case ALL_PILOTS: return t->role == V2_ROLE_PILOT;
    case ALL_SUP: return is_supervisor(t);
    case ALL_NAS: return (t->client_caps & V2_CAP_NAS) != 0;
    default: return 0;
    }
}

static void deliver_local(v2srv *v, uint64_t from, const v2_msg *m, int who)
{
    v2s_sess *t;
    for (t = v->all; t; t = t->all_next)
        if (t->id != from && v2s_online(t) && in_audience(t, who))
            (void)v2s_send(t, m);
}

static void deliver_all(v2s_sess *from, const v2_msg *m, int who)
{
    v2s_sess *t;
    to_remote_all(from->srv, who, m);
    for (t = from->srv->all; t; t = t->all_next)
        if (t != from && v2s_online(t) && in_audience(t, who))
            (void)v2s_send(t, m);
}

/* A message for one session: a v2 session gets it here, a plaintext
 * client through FSD. -1 if nobody has that id. */
static int to_session(v2s_sess *s, uint64_t to, const v2_msg *m)
{
    v2srv *v = s->srv;
    if (v2s_find(v, to) != NULL)
        return v2s_deliver(v, to, m) == 0 ? 0 : -1;
    if (v2s_is_fsd(v, to)) {
        v2s_bridge_send(s, m);
        return 0;
    }
    return to_remote(v, to, m);
}

/* Route by dest (TEXT, QUERY, REPLY, ATC_DATA, TUNNEL). 0, or an error
 * code already sent. */
static int route_dest(v2s_sess *s, const v2_dest *d, const v2_msg *m)
{
    switch (d->kind) {
    case V2_DEST_SERVER:
        return 0;
    case V2_DEST_SESSION:
        if (to_session(s, d->session, m) != 0) {
            v2s_error(s, V2_EC_NO_SUCH_SESSION, m->type, d->session, NULL, "No such session");
            return V2_EC_NO_SUCH_SESSION;
        }
        return 0;
    case V2_DEST_ALL:
        if (!is_supervisor(s)) {
            refuse(s, V2_EC_NOT_AUTHORIZED, m->type, 0, "Broadcasts need a supervisor");
            return V2_EC_NOT_AUTHORIZED;
        }
        deliver_all(s, m, ALL_ANY);
        break;
    case V2_DEST_SUPERVISORS:
        deliver_all(s, m, ALL_SUP);
        break;
    case V2_DEST_ALL_ATC:
        if (m->type != V2_MSG_TEXT && !is_atc(s)) {
            refuse(s, V2_EC_NOT_AUTHORIZED, m->type, 0, "Controllers only");
            return V2_EC_NOT_AUTHORIZED;
        }
        deliver_all(s, m, ALL_ATC);
        break;
    case V2_DEST_ALL_PILOTS:
        if (!is_atc(s) && !is_supervisor(s)) {
            refuse(s, V2_EC_NOT_AUTHORIZED, m->type, 0, "Controllers only");
            return V2_EC_NOT_AUTHORIZED;
        }
        deliver_all(s, m, ALL_PILOTS);
        break;
    case V2_DEST_ATC_CHAT:
        if (!is_atc(s)) {
            refuse(s, V2_EC_NOT_AUTHORIZED, m->type, 0, "Controllers only");
            return V2_EC_NOT_AUTHORIZED;
        }
        deliver_in_view(s, m, 1);
        break;
    case V2_DEST_ATC_NEARBY:
        deliver_in_view(s, m, 1);
        break;
    case V2_DEST_FREQUENCY:
    case V2_DEST_NEARBY:
        deliver_in_view(s, m, 0);
        break;
    case V2_DEST_NAS:
        /* A broadcast to every NAS-family client: supervisors only; it has
         * no FSD form. */
        if (m->type != V2_MSG_TEXT || !is_supervisor(s)) {
            refuse(s, V2_EC_NOT_AUTHORIZED, m->type, 0, "Broadcasts need a supervisor");
            return V2_EC_NOT_AUTHORIZED;
        }
        deliver_all(s, m, ALL_NAS);
        return 0;
    default:
        return 0;
    }
    v2s_bridge_send(s, m);
    return 0;
}

void v2s_route_atc_data(v2s_sess *s, const v2_msg *m) { (void)route_dest(s, &m->u.atc_data.to, m); }

/* ---- handlers ------------------------------------------------------------------------ */

static void on_text(v2s_sess *s, v2_msg *m)
{
    if (!fix_from(s, &m->u.text.from, m->type))
        return;
    (void)route_dest(s, &m->u.text.to, m);
}

/* QUERY VERSION about target, answered for a local or plaintext target:
 * REPLY (from the server) with the client's software name and "major.minor".
 * to: the asker (a session here, or elsewhere through hooks.route). 0, or -1
 * if target is not one of this server's. */
static int answer_version(v2srv *v, uint64_t asker, uint64_t target)
{
    v2s_sess *t = v2s_find(v, target);
    char ver[16];
    const char *name = NULL;
    fsd_online o;
    v2_msg r;
    ver[0] = '\0';
    if (t != NULL && t->state == VS_ONLINE) {
        size_t n = v2s_putu(ver, sizeof ver, 0, t->client_major, 10);
        if (n + 1u < sizeof ver) {
            ver[n++] = '.';
            ver[n] = '\0';
            (void)v2s_putu(ver, sizeof ver, n, t->client_minor, 10);
        }
        name = t->client_name;
    } else if (v->fsd != NULL && v2s_is_fsd(v, target) && fsd_find_id(v->fsd, target, &o) == 0) {
        name = o.client_name;
        v2s_strcpy(ver, sizeof ver, o.client_version ? o.client_version : "");
    } else {
        return -1;
    }
    v2_msg_init(&r, V2_MSG_REPLY);
    r.u.query.from = 0;
    r.u.query.to.kind = V2_DEST_SESSION;
    r.u.query.to.session = asker;
    r.u.query.kind = V2_Q_VERSION;
    r.u.query.target = target;
    r.u.query.argc = 2;
    r.u.query.argv[0] = slice_cstr(name ? name : "");
    r.u.query.argv[1] = slice_cstr(ver);
    if (v2s_find(v, asker) != NULL)
        (void)v2s_deliver(v, asker, &r);
    else
        (void)to_remote(v, asker, &r);
    return 0;
}

static void on_query(v2s_sess *s, v2_msg *m)
{
    v2_query *q = &m->u.query;
    if (!fix_from(s, &q->from, m->type))
        return;
    if (m->type == V2_MSG_QUERY && q->kind == V2_Q_INFO && !is_supervisor(s)) {
        /* as the FSD server: client information is for supervisors */
        v2s_error(s, V2_EC_NOT_AUTHORIZED, m->type, q->target, NULL, "Supervisors only");
        return;
    }
    if (q->to.kind == V2_DEST_SERVER) {
        v2srv *v = s->srv;
        if (m->type == V2_MSG_QUERY && q->kind == V2_Q_FP) {
            v2_msg fq;
            v2s_sess *t = v2s_find(v, q->target);
            v2_msg_init(&fq, V2_MSG_FLIGHT_PLAN_QUERY);
            fq.u.fp_query.from = s->id;
            fq.u.fp_query.subject = q->target;
            if (t == NULL && v2s_is_fsd(v, q->target)) {
                v2s_bridge_send(s, m);
                return;
            }
            if (t == NULL && to_remote(v, q->target, &fq) == 0)
                return; /* the subject's edge answers */
            if (t == NULL || t->fp == NULL) {
                v2s_error(s, V2_EC_NO_FLIGHT_PLAN, m->type, q->target, NULL, "No flightplan");
                return;
            }
            {
                v2_msg fp;
                if (v2_msg_decode(slice_make((const char *)t->fp, t->fp_len), &fp) == V2_MSG_OK) {
                    fp.u.fp.op = V2_FP_RESULT;
                    fp.u.fp.to.kind = V2_DEST_SESSION;
                    fp.u.fp.to.session = s->id;
                    (void)v2s_send(s, &fp);
                }
            }
            return;
        }
        if (m->type == V2_MSG_QUERY && q->kind == V2_Q_ATC) {
            /* Is the target an active controller? */
            v2s_sess *t = v2s_find(v, q->target);
            v2_msg r = *m;
            r.type = V2_MSG_REPLY;
            r.u.query.from = 0;
            r.u.query.to.kind = V2_DEST_SESSION;
            r.u.query.to.session = s->id;
            r.u.query.argc = 1;
            /* As the FSD server: a controller rated S1 or above, staffing
             * a facility, or not yet positioned (no ATC_CONFIG yet). */
            r.u.query.argv[0] = slice_cstr(t != NULL && is_atc(t) && t->rating >= FSD_RATING_S1 &&
                                                   (t->facility > 0 || (!(t->client_caps & V2_CAP_POSITION) &&
                                                                         t->nfreq == 0 && t->range_nm == 0))
                                               ? "Y"
                                               : "N");
            if (t == NULL && v->cfg.hooks.remote_info != NULL && v->cfg.hooks.remote_atc != NULL) {
                /* A controller on another edge: the same rule, from what
                 * this edge sees of it. */
                uint8_t role = 0, rating = 0, fac = 0, nf = 0;
                uint32_t rng = 0, fr[V2_MAX_FREQS];
                if (v->cfg.hooks.remote_info(v->cfg.hooks.ud, q->target, &role, &rating) && role == V2_ROLE_ATC &&
                    rating >= FSD_RATING_S1 &&
                    (!v->cfg.hooks.remote_atc(v->cfg.hooks.ud, q->target, &fac, &rng, &nf, fr) || fac > 0))
                    r.u.query.argv[0] = slice_cstr("Y");
            }
            if (t != NULL || !v2s_is_fsd(v, q->target)) {
                (void)v2s_send(s, &r);
                return;
            }
        }
        if (m->type == V2_MSG_QUERY && q->kind == V2_Q_VERSION) {
            if (answer_version(v, s->id, q->target) == 0 || to_remote(v, q->target, m) == 0)
                return; /* answered here, or by the target's edge */
            v2s_error(s, V2_EC_NO_SUCH_SESSION, m->type, q->target, NULL, "No such session");
            return;
        }
        if (m->type == V2_MSG_QUERY && (q->kind == V2_Q_IP || q->kind == V2_Q_CAPS)) {
            /* Answered here, as the FSD server answers them (FSD clients
             * behind a link ask; docs/link.md). */
            v2_msg r = *m;
            r.type = V2_MSG_REPLY;
            r.u.query.from = 0;
            r.u.query.to.kind = V2_DEST_SESSION;
            r.u.query.to.session = s->id;
            r.u.query.target = 0;
            if (q->kind == V2_Q_IP) {
                /* the bare address: "1.2.3.4:5" or "[::1]:5" */
                const char *colon = strrchr(s->ip, ':');
                slice ip = slice_cstr(s->ip);
                if (s->ip[0] == '[') {
                    const char *rb = strchr(s->ip, ']');
                    ip = slice_make(s->ip + 1, rb ? (size_t)(rb - s->ip - 1) : 0u);
                } else if (colon != NULL) {
                    ip = slice_make(s->ip, (size_t)(colon - s->ip));
                }
                r.u.query.argc = 1;
                r.u.query.argv[0] = ip;
            } else {
                r.u.query.argc = 4;
                r.u.query.argv[0] = slice_cstr("ATCINFO=1");
                r.u.query.argv[1] = slice_cstr("SECPOS=1");
                r.u.query.argv[2] = slice_cstr("MODELDESC=1");
                r.u.query.argv[3] = slice_cstr("ICAOEQ=1");
            }
            (void)v2s_send(s, &r);
            return;
        }
        v2s_bridge_send(s, m); /* the FSD server answers the rest */
        return;
    }
    if (q->to.kind == V2_DEST_ALL && m->type == V2_MSG_QUERY && !is_atc(s)) {
        refuse(s, V2_EC_NOT_AUTHORIZED, m->type, 0, "Controllers only");
        return;
    }
    if (q->to.kind == V2_DEST_ALL && m->type == V2_MSG_QUERY) {
        deliver_all(s, m, ALL_ANY);
        v2s_bridge_send(s, m);
        return;
    }
    (void)route_dest(s, &q->to, m);
}

static void on_peer_to_peer(v2s_sess *s, v2_msg *m, uint64_t *from, uint64_t to)
{
    if (!fix_from(s, from, m->type))
        return;
    if (to_session(s, to, m) != 0)
        v2s_error(s, V2_EC_NO_SUCH_SESSION, m->type, to, NULL, "No such session");
}

static void apply_config(v2s_sess *s, v2_msg *m)
{
    v2srv *v = s->srv;
    v2_atc_config *c = &m->u.atc_config;
    world_scope sc;
    uint32_t range = c->range_nm;
    if ((s->client_caps & V2_CAP_POSITION) && !s->position_active) {
        c->facility = 0;
        c->nfreq = 0;
        memset(c->freq_khz, 0, sizeof c->freq_khz);
    }
    s->facility = c->facility;
    s->range_nm = range;
    s->nfreq = c->nfreq;
    memcpy(s->freq_khz, c->freq_khz, sizeof s->freq_khz);
    world_scope_default(&sc, c->facility, range * V2_NM_CM);
    if (s->slot != WORLD_NONE)
        world_set_scope(v->wd, s->slot, &sc);
    v2s_session_changed(s);
    /* Controllers in view hear of it (the rest when they bind). */
    deliver_in_view(s, m, 0);
    v2s_bridge_send(s, m);
}

static void on_atc_config(v2s_sess *s, v2_msg *m)
{
    v2_atc_config *c = &m->u.atc_config;
    if (!fix_from(s, &c->from, m->type))
        return;
    if (!hears_atc(s)) {
        refuse(s, V2_EC_NOT_AUTHORIZED, m->type, 0, "Controllers only");
        return;
    }
    if (!fsd_facility_allowed(s->rating, c->facility)) {
        v2s_fatal(s, V2_EC_POSITION_NOT_ALLOWED, m->type, "Invalid position for rating");
        return;
    }
    if (c->range_nm > (uint32_t)s->srv->cfg.max_vis_range_nm)
        c->range_nm = (uint32_t)s->srv->cfg.max_vis_range_nm;
    if (s->client_caps & V2_CAP_POSITION) {
        if (!is_atc(s) && c->facility > 0) {
            v2s_error(s, V2_EC_NOT_AUTHORIZED, m->type, 0, NULL, "Observers cannot activate");
            return;
        }
        if (c->facility == 0)
            s->position_active = 0;
        s->position_config = *c;
        v2s_bridge_join(s);
    }
    apply_config(s, m);
}

/* One position record per session. An inactive update or deletion
 * withdraws its effective facility immediately. A failed write never
 * activates the session. */
static void on_position(v2s_sess *s, const v2_facility_data *d)
{
    char key[17];
    nas_posrec r;
    int del = (d->flags & V2_FACDATA_DELETE) != 0;
    int active = 0;
    nas_hex64(key, s->id);
    if (!v2s_facdata_own(s, d) || !slice_eq_cstr(d->key, key) ||
        (s->position_artcc[0] && !slice_eq_cstr(d->facility, s->position_artcc)))
        goto invalid;
    if (!del) {
        if (nas_read_posrec(d->value, &r) != 0 || strcmp(r.callsign, s->label) != 0 ||
            (r.role == NAS_ROLE_OBSERVER) != !is_atc(s) || r.active != r.pos[0].active ||
            (r.active && (!is_atc(s) || s->position_config.facility == 0)))
            goto invalid;
        active = r.active;
    }
    if (v2s_facdata_msg(s, d) != 0) {
        refuse(s, V2_EC_RATE_LIMITED, V2_MSG_FACILITY_DATA, d->subject, "Too many facility records");
        return;
    }
    if (del)
        s->position_artcc[0] = '\0';
    else {
        memcpy(s->position_artcc, d->facility.p, d->facility.n);
        s->position_artcc[d->facility.n] = '\0';
    }
    if (active != s->position_active) {
        v2_msg m;
        s->position_active = active;
        v2_msg_init(&m, V2_MSG_ATC_CONFIG);
        m.u.atc_config = s->position_config;
        apply_config(s, &m);
    }
    return;
invalid:
    v2s_error(s, V2_EC_NOT_AUTHORIZED, V2_MSG_FACILITY_DATA, d->subject, NULL, "Invalid controller position");
}

static void on_vis_center(v2s_sess *s, v2_msg *m)
{
    v2_vis_center *c = &m->u.vis_center;
    if (!fix_from(s, &c->from, m->type))
        return;
    if (s->role == V2_ROLE_PILOT) {
        refuse(s, V2_EC_NOT_AUTHORIZED, m->type, 0, "Controllers only");
        return;
    }
    if (c->index >= WORLD_MAX_VIS) {
        v2s_error(s, V2_EC_SYNTAX, m->type, 0, NULL, "Visibility centre index out of range");
        return;
    }
    if (s->slot != WORLD_NONE) {
        int64_t la = ((int64_t)c->lat_e7 + 900000000) * 4294967296LL / 3600000000LL;
        int64_t lo = (int64_t)c->lon_e7 * 4294967296LL / 3600000000LL;
        world_set_vis(s->srv->wd, s->slot, c->index, (uint32_t)la, (uint32_t)(int32_t)lo);
    }
    v2s_bridge_send(s, m);
}

static void on_flight_plan(v2s_sess *s, v2_msg *m)
{
    v2srv *v = s->srv;
    v2_flight_plan *fp = &m->u.fp;
    v2s_sess *subj;
    if (!fix_from(s, &fp->from, m->type))
        return;
    if (fp->op == V2_FP_FILE) {
        if (s->role != V2_ROLE_PILOT || (fp->subject != 0 && fp->subject != s->id)) {
            refuse(s, V2_EC_NOT_AUTHORIZED, m->type, fp->subject, "Only the pilot files a plan");
            return;
        }
        fp->subject = s->id;
        subj = s;
    } else if (fp->op == V2_FP_AMEND) {
        if (!is_atc(s)) {
            refuse(s, V2_EC_NOT_AUTHORIZED, m->type, fp->subject, "Amendments need a controller");
            return;
        }
        subj = fp->subject != 0 ? v2s_find(v, fp->subject) : NULL;
        if (fp->subject == 0 && fp->label.n > 0) {
            /* By callsign: a pilot here, a plaintext pilot, else a plan kept
             * for an aircraft not connected (made now if there is none). */
            uint64_t id;
            v2s_sess *t;
            for (t = v->all; t != NULL && subj == NULL; t = t->all_next)
                if (t->state == VS_ONLINE && t->role == V2_ROLE_PILOT && slice_eq_cstr(fp->label, t->label))
                    subj = t;
            if (subj != NULL)
                fp->subject = subj->id;
            else if (v->fsd != NULL && fsd_id_of(v->fsd, fp->label, &id) == 0 && fsd_id_is_real(v->fsd, id))
                fp->subject = id;
        }
        if (subj == NULL) {
            const char *kept = v2s_aplan_label(v, fp->subject);
            /* Kept elsewhere, and written there: the same allowance. */
            if (!v2s_write_ok(s, m->type, fp->subject))
                return;
            if (kept != NULL || fp->subject == 0) {
                slice label = kept != NULL ? slice_cstr(kept) : fp->label;
                if (!v2_label_valid(label)) {
                    refuse(s, V2_EC_SYNTAX, m->type, 0, "A plan needs its aircraft or a callsign");
                    return;
                }
                if (v2s_aplan_put(v, s->id, label, &fp->plan, 1, s) != 0)
                    v2s_error(s, V2_EC_SERVER_FULL, m->type, fp->subject, NULL, "No room for another flight plan");
                return;
            }
            if (v2s_is_fsd(v, fp->subject)) {
                v2s_bridge_send(s, m); /* the FSD server keeps that plan */
                return;
            }
            if (to_remote(v, fp->subject, m) == 0)
                return; /* the subject's edge keeps the plan and tells every controller */
            v2s_error(s, V2_EC_NO_SUCH_SESSION, m->type, fp->subject, NULL, "No such session");
            return;
        }
    } else {
        refuse(s, V2_EC_SYNTAX, m->type, 0, "Clients file or amend");
        return;
    }
    if (!v2s_write_ok(s, m->type, fp->subject))
        return;
    fp->revision = ++subj->fp_rev;
    fp->to.kind = V2_DEST_ALL_ATC;
    fp->label = slice_cstr(subj->label);
    buf_reset(&v->mb);
    if (v2_msg_encode(&v->mb, m) == V2_MSG_OK && !v->mb.err) {
        uint8_t *copy = malloc(v->mb.len);
        if (copy != NULL) {
            memcpy(copy, v->mb.p, v->mb.len);
            free(subj->fp);
            subj->fp = copy;
            subj->fp_len = v->mb.len;
            v2s_fp_changed(subj);
            v2s_fp_store(subj);
        }
    }
    if (subj->slot != WORLD_NONE) {
        /* The aircraft type rides in HANDLE_BIND. */
        const char *a = fp->plan.aircraft.p;
        size_t n = fp->plan.aircraft.n, i, start = 0, end = n;
        char ac[17];
        world_info in;
        for (i = 0; i < n; i++)
            if (a[i] == '/') {
                if (start == 0 && i <= 2)
                    start = i + 1u;
                else {
                    end = i;
                    break;
                }
            }
        if (end > start && end - start < sizeof ac) {
            size_t k, ok = 1;
            for (k = start; k < end; k++)
                ok &= (a[k] >= 'A' && a[k] <= 'Z') || (a[k] >= '0' && a[k] <= '9');
            if (ok) {
                memcpy(ac, a + start, end - start);
                ac[end - start] = '\0';
                if (strcmp(ac, subj->aircraft) != 0) {
                    memcpy(subj->aircraft, ac, sizeof ac);
                    v2s_world_info(subj, &in);
                    world_set_info(v->wd, subj->slot, &in);
                }
            }
        }
    }
    deliver_all(s, m, ALL_ATC);
    v2s_bridge_send(s, m);
}

/* A plan as a delivery (op RESULT) to session `to`, here or elsewhere. */
static void send_plan(v2srv *v, uint64_t to, v2_msg *fp)
{
    fp->u.fp.op = V2_FP_RESULT;
    fp->u.fp.to.kind = V2_DEST_SESSION;
    fp->u.fp.to.session = to;
    if (v2s_find(v, to) != NULL)
        (void)v2s_deliver(v, to, fp);
    else
        (void)to_remote(v, to, fp);
}

typedef struct {
    v2srv *v;
    uint64_t to;
} plans_ctx;

static void fsd_plan_of(void *ctx, const fsd_online *o)
{
    plans_ctx *c = ctx;
    v2_resolver r;
    v2_fsdmap map;
    v2_fsd_result res;
    buf line;
    if (o->v2 || o->is_atc || o->flight_plan == NULL)
        return;
    buf_init(&line, FSD_MAX_LINE + 64u);
    buf_puts(&line, "$FP");
    buf_puts(&line, o->callsign);
    buf_puts(&line, ":*A:");
    buf_puts(&line, o->flight_plan);
    memset(&r, 0, sizeof r);
    v2s_fsd_resolver(c->v, &r);
    v2_fsdmap_init(&map, &r, NULL);
    if (!line.err && v2_fsd_to_v2(&map, slice_make(line.p, line.len), &res) == V2_FSD_MSG &&
        res.msg.type == V2_MSG_FLIGHT_PLAN) {
        res.msg.u.fp.label = slice_cstr(o->callsign);
        send_plan(c->v, c->to, &res.msg);
    }
    buf_free(&line);
}

/* Every plan this server keeps (its pilots', its plaintext pilots', and the
 * plans for aircraft not connected; elsewhere: only those made here), each
 * as a delivery to `to`. */
static void send_all_plans(v2srv *v, uint64_t to, int remote)
{
    v2s_sess *t;
    plans_ctx c;
    size_t i;
    for (t = v->all; t; t = t->all_next) {
        v2_msg fp;
        if (t->state != VS_ONLINE || t->fp == NULL ||
            v2_msg_decode(slice_make((const char *)t->fp, t->fp_len), &fp) != V2_MSG_OK)
            continue;
        fp.u.fp.label = slice_cstr(t->label);
        send_plan(v, to, &fp);
    }
    c.v = v;
    c.to = to;
    if (v->fsd != NULL)
        fsd_each_online(v->fsd, fsd_plan_of, &c);
    if (!remote) {
        v2s_sess *s = v2s_find(v, to);
        if (s != NULL)
            v2s_aplan_each(v, s);
        return;
    }
    for (i = 0; i < v->naplans; i++)
        if (v2s_aplan_local_at(v, i)) {
            v2_msg fp;
            if (v2s_aplan_msg_at(v, i, &fp) == 0)
                send_plan(v, to, &fp);
        }
}

/* Every plan of this server's aircraft to the other edges' facility
 * automation (FLIGHT_PLAN result to SERVER). */
static void send_plans_to_servers(v2srv *v)
{
    v2s_sess *t;
    for (t = v->all; t; t = t->all_next) {
        v2_msg fp;
        if (t->state != VS_ONLINE || t->fp == NULL ||
            v2_msg_decode(slice_make((const char *)t->fp, t->fp_len), &fp) != V2_MSG_OK)
            continue;
        fp.u.fp.op = V2_FP_RESULT;
        fp.u.fp.to.kind = V2_DEST_SERVER;
        fp.u.fp.label = slice_cstr(t->label);
        to_remote_all(v, ALL_ATC, &fp);
    }
}

void v2s_auto_ask_plans(v2srv *v)
{
    v2_msg q;
    v2_msg_init(&q, V2_MSG_FLIGHT_PLAN_QUERY);
    q.u.fp_query.from = 0;
    q.u.fp_query.subject = 0;
    to_remote_all(v, ALL_NAS, &q);
}

static void on_fp_query(v2s_sess *s, v2_msg *m)
{
    v2srv *v = s->srv;
    v2_fp_query *q = &m->u.fp_query;
    v2s_sess *t;
    if (!fix_from(s, &q->from, m->type))
        return;
    if (q->subject == 0 && (s->client_caps & V2_CAP_NAS) && hears_atc(s)) {
        /* Every plan on the network: a store-sized search, limited like a write. */
        if (!v2s_write_ok(s, m->type, 0))
            return;
        send_all_plans(v, s->id, 0);
        to_remote_all(v, ALL_NAS, m); /* the other edges answer for theirs */
        return;
    }
    if (q->subject != 0 && v2s_aplan_label(v, q->subject) != NULL) {
        size_t i;
        for (i = 0; i < v->naplans; i++) {
            v2_msg fp;
            if (v2s_aplan_msg_at(v, i, &fp) == 0 && fp.u.fp.subject == q->subject) {
                send_plan(v, s->id, &fp);
                return;
            }
        }
    }
    t = v2s_find(v, q->subject);
    if (t == NULL && v2s_is_fsd(v, q->subject)) {
        v2s_bridge_send(s, m); /* FSD answers through the peer */
        return;
    }
    if (t == NULL && to_remote(v, q->subject, m) == 0)
        return; /* the subject's edge answers */
    if (t == NULL || t->fp == NULL) {
        v2s_error(s, V2_EC_NO_FLIGHT_PLAN, m->type, q->subject, NULL, "No flightplan");
        return;
    }
    {
        v2_msg fp;
        if (v2_msg_decode(slice_make((const char *)t->fp, t->fp_len), &fp) == V2_MSG_OK) {
            fp.u.fp.op = V2_FP_RESULT;
            fp.u.fp.to.kind = V2_DEST_SESSION;
            fp.u.fp.to.session = s->id;
            fp.u.fp.label = slice_cstr(t->label);
            (void)v2s_send(s, &fp);
        }
    }
}

static void on_kill(v2s_sess *s, v2_msg *m)
{
    v2srv *v = s->srv;
    v2_kill *k = &m->u.kill;
    v2s_sess *t;
    if (!fix_from(s, &k->from, m->type))
        return;
    if (!is_supervisor(s)) {
        refuse(s, V2_EC_NOT_AUTHORIZED, m->type, k->target, "Kills need a supervisor");
        return;
    }
    t = v2s_find(v, k->target);
    if (t != NULL && v2s_online(t)) {
        log_info("v2: %s (%016llx) killed %s (%016llx)", s->label, (unsigned long long)s->id, t->label,
                 (unsigned long long)t->id);
        (void)v2s_send(t, m);
        v->st.kicks++;
        v2s_close(t, V2_UNBIND_KILLED, "killed");
        return;
    }
    if (v2s_is_fsd(v, k->target)) {
        v2s_bridge_send(s, m);
        return;
    }
    if (to_remote(v, k->target, m) == 0) {
        log_info("v2: %s (%016llx) killed %016llx on another edge", s->label, (unsigned long long)s->id,
                 (unsigned long long)k->target);
        v->st.kicks++;
        return;
    }
    v2s_error(s, V2_EC_NO_SUCH_SESSION, m->type, k->target, NULL, "No such session");
}

typedef struct {
    uint64_t id;
    uint8_t kind;
    uint32_t dist;
    char label[V2_LABEL_MAX + 1];
} cand;

static int cand_cmp(const void *a, const void *b)
{
    const cand *x = a, *y = b;
    return x->dist < y->dist ? -1 : x->dist > y->dist;
}

static void fsd_candidate(void *ctx, const fsd_online *o);

typedef struct {
    v2s_sess *s;
    slice label;
    cand *c;
    size_t n, cap;
    uint32_t lat, lon;
    int have_pos;
} search_ctx;

static uint32_t dnm_to(const search_ctx *sc, uint32_t lat, uint32_t lon)
{
    uint32_t cm;
    if (!sc->have_pos)
        return 0xffffffffu;
    cm = world_dist_cm(sc->lat, sc->lon, 0, lat, lon, 0);
    return cm == UINT32_MAX ? 0xfffffffeu : cm / (V2_NM_CM / 10u);
}

static void add_cand(search_ctx *sc, uint64_t id, uint8_t kind, uint32_t dist, const char *label)
{
    if (sc->n == sc->cap) {
        size_t ncap = sc->cap ? sc->cap * 2u : 16u;
        cand *nc = realloc(sc->c, ncap * sizeof *nc);
        if (nc == NULL)
            return;
        sc->c = nc;
        sc->cap = ncap;
    }
    sc->c[sc->n].id = id;
    sc->c[sc->n].kind = kind;
    sc->c[sc->n].dist = dist;
    memcpy(sc->c[sc->n].label, label, strlen(label) + 1u);
    sc->n++;
}

static void fsd_candidate(void *ctx, const fsd_online *o)
{
    search_ctx *sc = ctx;
    int64_t la, lo;
    if (o->v2 || !slice_eq_cstr(sc->label, o->callsign))
        return;
    la = (int64_t)((o->lat + 90.0) * 4294967296.0 / 360.0);
    lo = (int64_t)(o->lon * 4294967296.0 / 360.0);
    add_cand(sc, o->id, o->is_atc ? V2_ROLE_ATC : V2_ROLE_PILOT,
             (o->lat != 0.0 || o->lon != 0.0) ? dnm_to(sc, (uint32_t)la, (uint32_t)(int32_t)lo) : 0xffffffffu,
             o->callsign);
}

static void on_label_search(v2s_sess *s, v2_msg *m)
{
    v2srv *v = s->srv;
    v2_label_search *q = &m->u.search;
    search_ctx sc;
    v2s_sess *t;
    v2_msg r;
    size_t i;
    int32_t alt;
    if (!rate_ok(&s->search_tokens, &s->search_t, v2s_wall_ms(v), SEARCH_RATE_PER_S, SEARCH_BURST)) {
        v->st.rate_limited++;
        refuse(s, V2_EC_RATE_LIMITED, m->type, 0, "Too many searches");
        return;
    }
    memset(&sc, 0, sizeof sc);
    sc.s = s;
    sc.label = q->label;
    sc.have_pos = s->slot != WORLD_NONE && world_pass_pos(v->wd, s->slot, &sc.lat, &sc.lon, &alt);
    for (t = v->all; t; t = t->all_next) {
        uint32_t la, lo;
        int32_t al;
        if (t->state != VS_ONLINE || !slice_eq_cstr(q->label, t->label))
            continue;
        add_cand(&sc, t->id, t->role,
                 t->slot != WORLD_NONE && world_pass_pos(v->wd, t->slot, &la, &lo, &al) ? dnm_to(&sc, la, lo)
                                                                                         : 0xffffffffu,
                 t->label);
    }
    if (v->fsd)
        fsd_each_online(v->fsd, fsd_candidate, &sc);
    if (sc.n > 1)
        qsort(sc.c, sc.n, sizeof *sc.c, cand_cmp);
    if (v->cfg.hooks.search != NULL) {
        /* Sessions on other edges too: the core's label index. */
        char lb[V2_LABEL_MAX + 1];
        v2srv_candidate *lc = calloc(sc.n ? sc.n : 1u, sizeof *lc);
        size_t k = q->label.n < V2_LABEL_MAX ? q->label.n : V2_LABEL_MAX;
        memcpy(lb, q->label.p, k);
        lb[k] = '\0';
        for (i = 0; lc != NULL && i < sc.n; i++) {
            lc[i].id = sc.c[i].id;
            lc[i].kind = sc.c[i].kind;
            lc[i].dist_dnm = sc.c[i].dist;
            memcpy(lc[i].label, sc.c[i].label, sizeof lc[i].label);
        }
        v->cfg.hooks.search(v->cfg.hooks.ud, s->id, q->query_id, lb, q->max, lc, lc ? sc.n : 0, sc.have_pos,
                            sc.lat, sc.lon);
        free(lc);
        free(sc.c);
        return;
    }
    v2_msg_init(&r, V2_MSG_LABEL_RESULT);
    r.u.result.query_id = q->query_id;
    for (i = 0; i < sc.n && i < q->max && i < V2_MAX_CANDIDATES; i++) {
        r.u.result.c[i].session = sc.c[i].id;
        r.u.result.c[i].kind = sc.c[i].kind;
        r.u.result.c[i].distance_dnm = sc.c[i].dist;
        r.u.result.c[i].label = slice_cstr(sc.c[i].label);
    }
    r.u.result.count = (uint8_t)i;
    (void)v2s_send(s, &r);
    free(sc.c);
}

static void on_label_set(v2s_sess *s, v2_msg *m)
{
    v2srv *v = s->srv;
    long long now = v2s_wall_ms(v);
    world_info in;
    if (s->label_t != 0 && now - s->label_t < LABEL_SET_MIN_MS) {
        v->st.rate_limited++;
        refuse(s, V2_EC_RATE_LIMITED, m->type, 0, "Label changed too recently");
        return;
    }
    s->label_t = now;
    /* The plan stays stored under the old label (its window starts now);
     * the session takes the plan of its new label, if there is one. */
    v2s_fp_detach(s);
    s->fp_seq++;
    memcpy(s->label, m->u.label_set.label.p, m->u.label_set.label.n);
    s->label[m->u.label_set.label.n] = '\0';
    v2s_world_info(s, &in);
    if (s->slot != WORLD_NONE)
        world_set_info(v->wd, s->slot, &in);
    if (s->peer)
        (void)fsd_peer_relabel(s->peer, s->label);
    v2s_session_changed(s);
    (void)v2s_send(s, m); /* the accepted label */
    v2s_fp_lookup(s);
}

void v2s_fp_announce(v2s_sess *s)
{
    v2_msg m;
    if (s->fp == NULL || v2_msg_decode(slice_make((const char *)s->fp, s->fp_len), &m) != V2_MSG_OK)
        return;
    /* As if just filed: every controller, here, elsewhere and plaintext. */
    m.u.fp.op = V2_FP_FILE;
    m.u.fp.from = s->id;
    m.u.fp.subject = s->id;
    m.u.fp.to.kind = V2_DEST_ALL_ATC;
    m.u.fp.label = slice_cstr(s->label);
    deliver_all(s, &m, ALL_ATC);
    v2s_bridge_send(s, &m);
    /* And the pilot itself, as a delivery: its client may not know it. */
    m.u.fp.op = V2_FP_RESULT;
    m.u.fp.from = 0;
    m.u.fp.to.kind = V2_DEST_SESSION;
    m.u.fp.to.session = s->id;
    (void)v2s_send(s, &m);
}

static void on_metar_done(v2s_sess *s, const char *station, int ok, const char *text);

typedef struct {
    job base;
    v2s_sess *s;
    fsd_metar_fn fn;
    void *ctx;
    char station[16];
    char out[2048];
    int ok;
} metar_job;

static void metar_run(job *j)
{
    metar_job *mj = (metar_job *)j;
    mj->ok = mj->fn && mj->fn(mj->ctx, mj->station, mj->out, sizeof mj->out) == 0;
}

static void metar_done(job *j)
{
    metar_job *mj = (metar_job *)j;
    v2s_sess *s = mj->s;
    s->pending_jobs--;
    s->metar_jobs--;
    s->srv->metar_inflight--;
    if (v2s_online(s))
        on_metar_done(s, mj->station, mj->ok, mj->out);
    free(mj);
}

static void on_metar_done(v2s_sess *s, const char *station, int ok, const char *text)
{
    v2_msg m;
    if (!ok || !v2_text_valid(slice_cstr(text))) {
        v2s_error(s, V2_EC_NO_WEATHER, V2_MSG_METAR_REQUEST, 0, station, "No weather profile");
        return;
    }
    v2_msg_init(&m, V2_MSG_METAR);
    m.u.metar.station = slice_cstr(station);
    m.u.metar.text = slice_cstr(text);
    (void)v2s_send(s, &m);
}

static void on_metar_request(v2s_sess *s, v2_msg *m)
{
    v2srv *v = s->srv;
    metar_job *mj;
    char st[16];
    size_t n = m->u.metar_request.station.n < sizeof st - 1u ? m->u.metar_request.station.n : sizeof st - 1u;
    memcpy(st, m->u.metar_request.station.p, n);
    st[n] = '\0';
    if (v->cfg.metar == NULL || s->metar_jobs >= V2S_METAR_PER_SESSION || v->metar_inflight >= V2S_METAR_TOTAL) {
        v2s_error(s, V2_EC_NO_WEATHER, m->type, 0, st, "No weather profile");
        return;
    }
    mj = calloc(1, sizeof *mj);
    if (mj == NULL)
        return;
    mj->base.run = metar_run;
    mj->base.done = metar_done;
    mj->s = s;
    mj->fn = v->cfg.metar;
    mj->ctx = v->cfg.metar_ctx;
    memcpy(mj->station, st, n + 1u);
    s->pending_jobs++;
    s->metar_jobs++;
    v->metar_inflight++;
    if (v->w) {
        workers_submit(v->w, &mj->base);
    } else {
        metar_run(&mj->base);
        metar_done(&mj->base);
    }
}

static void on_logoff(v2s_sess *s)
{
    s->release_sectors = 1;
    v2s_close(s, V2_UNBIND_LOGOFF, "logoff");
}

/* ---- dispatch -------------------------------------------------------------------------------- */

void v2s_on_message(v2s_sess *s, const uint8_t *p, size_t n)
{
    v2srv *v = s->srv;
    v2_msg m;
    int r;
    v->st.messages_in++;
    if (n > V2_MSG_MAX) {
        refuse(s, V2_EC_TOO_LARGE, 0, 0, "Message too large");
        return;
    }
    r = v2_msg_decode(slice_make((const char *)p, n), &m);
    if (r == V2_MSG_UNKNOWN) {
        refuse(s, V2_EC_UNKNOWN_MESSAGE, m.type, 0, "Unknown message");
        return;
    }
    if (r != V2_MSG_OK) {
        refuse(s, V2_EC_SYNTAX, 0, 0, v2_status_name(r));
        return;
    }
    if (s->state == VS_HELLO) {
        if (m.type == V2_MSG_CLIENT_INFO) {
            size_t k = m.u.client_info.name.n < sizeof s->client_name - 1u ? m.u.client_info.name.n
                                                                            : sizeof s->client_name - 1u;
            memcpy(s->client_name, m.u.client_info.name.p, k);
            s->client_name[k] = '\0';
            s->client_proto = m.u.client_info.version;
            s->client_caps = m.u.client_info.caps;
            s->client_major = (uint16_t)m.u.client_info.ver_major;
            s->client_minor = (uint16_t)m.u.client_info.ver_minor;
            return;
        }
        if (m.type == V2_MSG_LOGIN) {
            v2s_login(s, &m);
            return;
        }
        if (m.type == V2_MSG_FILE_REQUEST && (s->client_caps & V2_CAP_FACILITY_FILES)) {
            v2s_fac_file_request(s, &m.u.file_request);
            return;
        }
        refuse(s, V2_EC_NOT_AUTHORIZED, m.type, 0, "Log in first");
        return;
    }
    if (s->state == VS_AUTH) {
        /* Nothing but LOGIN is meaningful before the answer; a second one is refused. */
        if (m.type == V2_MSG_LOGIN)
            v2s_fatal(s, V2_EC_ALREADY_LOGGED_IN, m.type, "Already logged in");
        return;
    }
    if (s->state != VS_ONLINE)
        return;
    if (!rate_ok(&s->msg_tokens, &s->msg_t, v2s_wall_ms(v), MSG_RATE_PER_S, MSG_BURST)) {
        v->st.rate_limited++;
        refuse(s, V2_EC_RATE_LIMITED, m.type, 0, "Slow down");
        return;
    }
    if (needs_position(s, &m)) {
        v2s_error(s, V2_EC_NOT_AUTHORIZED, m.type, 0, NULL, "Activate a controller position first");
        return;
    }
    switch (m.type) {
    case V2_MSG_CLIENT_INFO: break;
    case V2_MSG_LOGIN: v2s_fatal(s, V2_EC_ALREADY_LOGGED_IN, m.type, "Already logged in"); break;
    case V2_MSG_LOGOFF: on_logoff(s); break;
    case V2_MSG_LABEL_SET: on_label_set(s, &m); break;
    case V2_MSG_LABEL_SEARCH: on_label_search(s, &m); break;
    case V2_MSG_DEVICE_KEY_REGISTER: v2s_devkey_register(s, &m); break;
    case V2_MSG_TEXT: on_text(s, &m); break;
    case V2_MSG_QUERY:
    case V2_MSG_REPLY: on_query(s, &m); break;
    case V2_MSG_PLANE_INFO_REQUEST: on_peer_to_peer(s, &m, &m.u.pir.from, m.u.pir.to); break;
    case V2_MSG_PLANE_INFO: on_peer_to_peer(s, &m, &m.u.plane_info.from, m.u.plane_info.to); break;
    case V2_MSG_ATIS: on_peer_to_peer(s, &m, &m.u.atis.from, m.u.atis.to); break;
    case V2_MSG_ATC_CONFIG: on_atc_config(s, &m); break;
    case V2_MSG_VIS_CENTER: on_vis_center(s, &m); break;
    case V2_MSG_SECTOR_CLAIM:
        if (!is_atc(s)) {
            refuse(s, V2_EC_NOT_AUTHORIZED, m.type, 0, "Controllers only");
            break;
        }
        v2s_sector_claim(s, &m.u.sector_claim);
        break;
    case V2_MSG_SECTOR_RELEASE: {
        char name[V2S_SECTOR_MAX + 1];
        size_t k = m.u.sector_release.sector.n < V2S_SECTOR_MAX ? m.u.sector_release.sector.n : V2S_SECTOR_MAX;
        memcpy(name, m.u.sector_release.sector.p, k);
        name[k] = '\0';
        v2s_sector_release(s, name, 1);
        break;
    }
    case V2_MSG_HANDOFF:
        if (!is_atc(s)) {
            refuse(s, V2_EC_NOT_AUTHORIZED, m.type, 0, "Controllers only");
            break;
        }
        on_peer_to_peer(s, &m, &m.u.handoff.from, m.u.handoff.to);
        v2s_track_msg(v, s->id, &m);
        break;
    case V2_MSG_POINTOUT:
        if (!is_atc(s)) {
            refuse(s, V2_EC_NOT_AUTHORIZED, m.type, 0, "Controllers only");
            break;
        }
        on_peer_to_peer(s, &m, &m.u.pointout.from, m.u.pointout.to);
        v2s_track_msg(v, s->id, &m);
        break;
    case V2_MSG_SQUAWK_ASSIGN:
        if (!is_atc(s)) {
            refuse(s, V2_EC_NOT_AUTHORIZED, m.type, 0, "Controllers only");
            break;
        }
        on_peer_to_peer(s, &m, &m.u.squawk.from, m.u.squawk.to);
        break;
    case V2_MSG_ATC_DATA:
        if (!is_atc(s)) {
            refuse(s, V2_EC_NOT_AUTHORIZED, m.type, 0, "Controllers only");
            break;
        }
        if (fix_from(s, &m.u.atc_data.from, m.type)) {
            if (m.u.atc_data.op >= V2_ATC_SCRATCHPAD2 && !(s->client_caps & V2_CAP_ATC_TRACKS)) {
                refuse(s, V2_EC_UNKNOWN_MESSAGE, m.type, 0, "Operation needs the ATC_TRACKS capability");
                break;
            }
            (void)route_dest(s, &m.u.atc_data.to, &m);
            v2s_track_msg(v, s->id, &m);
        }
        break;
    case V2_MSG_CODE_REQUEST:
        if (!is_atc(s)) {
            refuse(s, V2_EC_NOT_AUTHORIZED, m.type, 0, "Controllers only");
            break;
        }
        /* A search of every code and aircraft: limited like a store write. */
        if (!v2s_write_ok(s, m.type, m.u.code_request.target))
            break;
        v2s_track_code_request(s, &m.u.code_request);
        break;
    case V2_MSG_FACILITY_DATA:
        /* observers keep records about themselves only (who they are) */
        if (!is_atc(s) && !(hears_atc(s) && v2s_facdata_own(s, &m.u.facdata))) {
            refuse(s, V2_EC_NOT_AUTHORIZED, m.type, 0, "Controllers only");
            break;
        }
        if (!(s->client_caps & V2_CAP_FACILITY_DATA)) {
            refuse(s, V2_EC_UNKNOWN_MESSAGE, m.type, 0, "Needs the FACILITY_DATA capability");
            break;
        }
        if (!v2s_facdata_ok(s, m.type, m.u.facdata.subject))
            break;
        if (m.u.facdata.kind == NAS_FK_POSITION) {
            if (s->client_caps & V2_CAP_POSITION) {
                on_position(s, &m.u.facdata);
                break;
            }
            if (!v2s_facdata_own(s, &m.u.facdata)) {
                refuse(s, V2_EC_NOT_AUTHORIZED, m.type, m.u.facdata.subject, "Only your own position");
                break;
            }
        }
        {
            char fac[V2S_FACID_MAX + 1];
            size_t k = m.u.facdata.facility.n < V2S_FACID_MAX ? m.u.facdata.facility.n : V2S_FACID_MAX;
            memcpy(fac, m.u.facdata.facility.p, k);
            fac[k] = '\0';
            if (v2s_auto_owns(v, fac, m.u.facdata.kind)) {
                /* the server's automation writes these: an engine of an
                 * older release tries every pass, which is no misconduct
                 * (no strike) */
                v2s_error(s, V2_EC_NOT_AUTHORIZED, m.type, m.u.facdata.subject, NULL, "Written by the server");
                break;
            }
        }
        if (v2s_facdata_msg(s, &m.u.facdata) != 0)
            refuse(s, V2_EC_RATE_LIMITED, m.type, m.u.facdata.subject, "Too many facility records");
        break;
    case V2_MSG_FACILITY_SUBSCRIBE:
        if (!hears_atc(s)) { /* observers read them too */
            refuse(s, V2_EC_NOT_AUTHORIZED, m.type, 0, "Controllers only");
            break;
        }
        if (!(s->client_caps & V2_CAP_FACILITY_DATA)) {
            refuse(s, V2_EC_UNKNOWN_MESSAGE, m.type, 0, "Needs the FACILITY_DATA capability");
            break;
        }
        v2s_facdata_subscribe(s, &m.u.facsub);
        break;
    case V2_MSG_FILE_REQUEST:
        if (!(s->client_caps & V2_CAP_FACILITY_FILES)) {
            refuse(s, V2_EC_UNKNOWN_MESSAGE, m.type, 0, "Needs the FACILITY_FILES capability");
            break;
        }
        v2s_fac_file_request(s, &m.u.file_request);
        break;
    case V2_MSG_FLIGHT_PLAN: on_flight_plan(s, &m); break;
    case V2_MSG_FLIGHT_PLAN_QUERY: on_fp_query(s, &m); break;
    case V2_MSG_METAR_REQUEST: on_metar_request(s, &m); break;
    case V2_MSG_KILL: on_kill(s, &m); break;
    case V2_MSG_TUNNEL:
        if (fix_from(s, &m.u.tunnel.from, m.type)) {
            /* Native receivers get the tunnel as is; plaintext clients the
             * line, checked by FSD like one of their own. */
            if (m.u.tunnel.to.kind == V2_DEST_SESSION) {
                if (v2s_find(v, m.u.tunnel.to.session) != NULL)
                    (void)v2s_deliver(v, m.u.tunnel.to.session, &m);
                else
                    v2s_bridge_send(s, &m);
            } else {
                (void)route_dest(s, &m.u.tunnel.to, &m);
            }
        }
        break;
    default:
        /* Peer to peer (p2p.c), then server-to-client types. */
        if (!v2s_p2p_on_message(s, &m))
            refuse(s, V2_EC_UNKNOWN_MESSAGE, m.type, 0, "Not supported by this server");
        break;
    }
}

/* ---- from other edges (src/ctl) ---------------------------------------------------------- */

static int cand_cmp2(const void *a, const void *b)
{
    const v2srv_candidate *x = a, *y = b;
    return x->dist_dnm < y->dist_dnm ? -1 : x->dist_dnm > y->dist_dnm;
}

void v2srv_label_result(v2srv *v, uint64_t session, uint32_t query_id, const v2srv_candidate *c, size_t n,
                        uint8_t max)
{
    v2s_sess *s = v2s_find(v, session);
    v2srv_candidate *sorted;
    v2_msg r;
    size_t i;
    if (s == NULL || !v2s_online(s))
        return;
    sorted = malloc((n ? n : 1u) * sizeof *sorted);
    if (sorted == NULL)
        return;
    if (n > 0)
        memcpy(sorted, c, n * sizeof *c);
    if (n > 1)
        qsort(sorted, n, sizeof *sorted, cand_cmp2);
    v2_msg_init(&r, V2_MSG_LABEL_RESULT);
    r.u.result.query_id = query_id;
    for (i = 0; i < n && i < max && i < V2_MAX_CANDIDATES; i++) {
        r.u.result.c[i].session = sorted[i].id;
        r.u.result.c[i].kind = sorted[i].kind;
        r.u.result.c[i].distance_dnm = sorted[i].dist_dnm;
        r.u.result.c[i].label = slice_cstr(sorted[i].label);
    }
    r.u.result.count = (uint8_t)i;
    (void)v2s_send(s, &r);
    free(sorted);
}

/* Reply on behalf of a local subject to a session elsewhere. */
static void fp_reply_remote(v2srv *v, v2s_sess *t, uint64_t to, uint32_t ref_type)
{
    v2_msg fp;
    if (t->fp == NULL || v2_msg_decode(slice_make((const char *)t->fp, t->fp_len), &fp) != V2_MSG_OK) {
        v2_msg e;
        v2_msg_init(&e, V2_MSG_ERROR);
        e.u.error.code = V2_EC_NO_FLIGHT_PLAN;
        e.u.error.ref_type = ref_type;
        e.u.error.subject = t->id;
        e.u.error.message = slice_cstr("No flightplan");
        (void)to_remote(v, to, &e);
        return;
    }
    fp.u.fp.op = V2_FP_RESULT;
    fp.u.fp.to.kind = V2_DEST_SESSION;
    fp.u.fp.to.session = to;
    fp.u.fp.label = slice_cstr(t->label);
    (void)to_remote(v, to, &fp);
}

void v2srv_plan_code_in(v2srv *v, const v2srv_plan_code *request)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_CODE_RESULT);
    m.u.code_result.req_id = request->q.req_id;
    m.u.code_result.target = request->q.target;
    m.u.code_result.code = v2s_track_code_issue(v, request);
    (void)to_remote(v, request->by, &m);
}

int v2srv_route_in(v2srv *v, uint64_t to, int who, const uint8_t *p, size_t n)
{
    v2_msg m;
    v2s_sess *t;
    if (n > V2_MSG_MAX || v2_msg_decode(slice_make((const char *)p, n), &m) != V2_MSG_OK)
        return -1;
    if (to == 0) {
        uint64_t from = 0;
        if (m.type == V2_MSG_TRACK) {
            v2s_track_remote(v, &m.u.track);
            return 0;
        }
        if (m.type == V2_MSG_FACILITY_DATA) {
            v2s_facdata_remote(v, &m.u.facdata);
            return 0;
        }
        if (m.type == V2_MSG_ATC_DATA && m.u.atc_data.to.kind == V2_DEST_ATC_NEARBY && m.u.atc_data.target != 0) {
            /* An edge's automation acting for a controller (v2s_atc_as):
             * the controllers here that see the target, and that
             * controller if it is here (it did not send it). */
            v2s_sess *as = v2s_find(v, m.u.atc_data.from);
            v2s_atc_deliver_seeing(v, &m);
            if (as != NULL && v2s_online(as) && as->role != V2_ROLE_PILOT)
                (void)v2s_send(as, &m);
            return 0;
        }
        if (m.type == V2_MSG_FLIGHT_PLAN && m.u.fp.op == V2_FP_RESULT && m.u.fp.to.kind == V2_DEST_ALL_ATC &&
            m.u.fp.label.n > 0) {
            v2s_aplan_remote(v, &m.u.fp); /* a plan for an aircraft not connected */
            return 0;
        }
        if (m.type == V2_MSG_FLIGHT_PLAN && m.u.fp.op == V2_FP_WITHDRAWN) {
            if (m.u.fp.label.n > 0)
                v2s_aplan_withdrawn_remote(v, m.u.fp.subject);
            deliver_local(v, 0, &m, ALL_NAS);
            return 0;
        }
        if (m.type == V2_MSG_FLIGHT_PLAN_QUERY && m.u.fp_query.subject == 0 && m.u.fp_query.from == 0) {
            /* an edge's facility automation asks for every plan */
            send_plans_to_servers(v);
            return 0;
        }
        if (m.type == V2_MSG_FLIGHT_PLAN_QUERY && m.u.fp_query.subject == 0) {
            send_all_plans(v, m.u.fp_query.from, 1);
            return 0;
        }
        if (m.type == V2_MSG_FLIGHT_PLAN) {
            v2s_auto_plan_remote(v, &m, p, n);
            if (m.u.fp.to.kind == V2_DEST_SERVER)
                return 0; /* for the servers' automation only */
        }
        if (m.type == V2_MSG_TEXT)
            from = m.u.text.from;
        else if (m.type == V2_MSG_QUERY || m.type == V2_MSG_REPLY)
            from = m.u.query.from;
        else if (m.type == V2_MSG_FLIGHT_PLAN)
            from = m.u.fp.from;
        deliver_local(v, from, &m, who);
        return 0;
    }
    t = v2s_find(v, to);
    if (t == NULL || !v2s_online(t))
        return -1;
    switch (m.type) {
    case V2_MSG_CODE_RESULT:
        v2s_track_code_result(t, &m.u.code_result);
        return 0;
    case V2_MSG_QUERY:
        if (m.u.query.kind == V2_Q_VERSION && m.u.query.to.kind == V2_DEST_SERVER && m.u.query.target == to) {
            (void)answer_version(v, m.u.query.from, to);
            return 0;
        }
        break;
    case V2_MSG_FLIGHT_PLAN_QUERY:
        if (m.u.fp_query.subject == to) {
            fp_reply_remote(v, t, m.u.fp_query.from, m.type);
            return 0;
        }
        break;
    case V2_MSG_FLIGHT_PLAN:
        if (m.u.fp.op == V2_FP_AMEND && m.u.fp.subject == to) {
            /* A controller elsewhere amends a plan this edge keeps. */
            v2_flight_plan *fp = &m.u.fp;
            fp->revision = ++t->fp_rev;
            fp->to.kind = V2_DEST_ALL_ATC;
            buf_reset(&v->mb);
            if (v2_msg_encode(&v->mb, &m) == V2_MSG_OK && !v->mb.err) {
                uint8_t *copy = malloc(v->mb.len);
                if (copy != NULL) {
                    memcpy(copy, v->mb.p, v->mb.len);
                    free(t->fp);
                    t->fp = copy;
                    t->fp_len = v->mb.len;
                    v2s_fp_changed(t);
                    v2s_fp_store(t);
                }
            }
            deliver_local(v, fp->from, &m, ALL_ATC);
            to_remote_all(v, ALL_ATC, &m);
            v2s_bridge_send(t, &m);
            return 0;
        }
        break;
    case V2_MSG_KILL:
        if (m.u.kill.target == to) {
            log_info("v2: %s (%016llx) killed from another edge by %016llx", t->label, (unsigned long long)t->id,
                     (unsigned long long)m.u.kill.from);
            (void)v2s_send(t, &m);
            v->st.kicks++;
            v2s_close(t, V2_UNBIND_KILLED, "killed");
            return 0;
        }
        break;
    default:
        break;
    }
    return v2s_send(t, &m);
}

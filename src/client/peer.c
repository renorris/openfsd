/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Peer to peer in the client core (docs/p2p.md): the device key, the user's
 * choice, tickets, per-peer sender filters, receiving peers' states, the
 * spot-check samples and the fallback to the server path. Single thread, like
 * the rest of the client core.
 *
 * Every peer link is a ticket the server issued to both sides. direct.c finds
 * a direct connection for it (a Noise IK handshake with the key the ticket
 * names, the ticket id as the hello). While there is none the link is
 * "relayed": the edge keeps serving the peer's state on the normal path. */
#include <stdlib.h>
#include <string.h>

#include "client/p2p.h"
#include "core/log.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"

#define P2P_SAMPLE_US 10000000ull  /* one spot-check sample per peer per 10 s */
#define P2P_REJECT_LIMIT 50u       /* refused datagrams before a peer link is dropped */

/* ---- helpers ------------------------------------------------------------------------ */

static uint64_t get_u64(const uint8_t *p)
{
    uint64_t v = 0;
    int i;
    for (i = 0; i < 8; i++)
        v = v << 8 | p[i];
    return v;
}

static int group_valid(const char *g, size_t n)
{
    size_t i;
    if (n > V2_P2P_GROUP_MAX)
        return 0;
    for (i = 0; i < n; i++)
        if ((unsigned char)g[i] < 0x21 || (unsigned char)g[i] > 0x7E || g[i] == ':')
            return 0;
    return 1;
}

/* A device key (the core's, client.c) and the own endpoint: peers connect to it. */
static int p2p_usable(const v2c *c) { return c->p2p != NULL && c->have_dev && c->own_ep && c->have_own_pub; }

static void peer_event(v2c *c, v2c_peer *p, const char *what)
{
    v2c_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = V2C_EV_PEER;
    ev.session = p->session;
    ev.code = p->path;
    ev.text = what;
    v2c_emit(c, &ev);
}

static void send_status(v2c *c, v2c_peer *p)
{
    v2_msg m;
    if (p->reported == p->path || !v2c_online(c))
        return;
    v2_msg_init(&m, V2_MSG_PEER_STATUS);
    m.u.peer_status.ticket_id = p->ticket_id;
    m.u.peer_status.path = (uint8_t)p->path;
    if (v2c_send_msg(c, &m) == 0)
        p->reported = p->path;
}

void p2p_set_path(v2c *c, v2c_peer *p, int path, uint64_t now)
{
    if (p->path == path)
        return;
    p->path = path;
    if (path == V2_PATH_DIRECT) {
        c->st.p2p_direct++;
        if (p->direct_us == 0 && p->rdv_us != 0)
            p->direct_us = now > p->rdv_us ? now - p->rdv_us : 1u;
    } else if (path == V2_PATH_RELAYED) {
        c->st.p2p_relayed++;
    }
    send_status(c, p);
    peer_event(c, p, path == V2_PATH_DIRECT ? "direct" : path == V2_PATH_RELAYED ? "relayed" : "connecting");
}

/* ---- connections --------------------------------------------------------------------- */

void p2p_close_try(v2c_peer *p, unsigned i, const char *why)
{
    tp_conn *conn = p->tries[i].conn;
    if (p->conn == conn)
        p->conn = NULL;
    p->tries[i] = p->tries[--p->ntries];
    tp_conn_set_user(conn, NULL);
    tp_conn_close(conn, TP_CLOSE_NORMAL, why);
}

static void close_all(v2c_peer *p)
{
    while (p->ntries > 0)
        p2p_close_try(p, p->ntries - 1u, "peer link closed");
    p->conn = NULL;
}

static int find_try(const v2c_peer *p, const tp_conn *conn)
{
    unsigned i;
    for (i = 0; i < p->ntries; i++)
        if (p->tries[i].conn == conn)
            return (int)i;
    return -1;
}

/* ---- peers --------------------------------------------------------------------------- */

static v2c_peer *peer_by_ticket(const v2c *c, uint64_t id)
{
    unsigned i;
    for (i = 0; c->p2p && i < c->p2p->npeers; i++)
        if (c->p2p->peers[i]->ticket_id == id)
            return c->p2p->peers[i];
    return NULL;
}

static int peer_live(const v2c *c, const v2c_peer *p)
{
    unsigned i;
    for (i = 0; c->p2p && i < c->p2p->npeers; i++)
        if (c->p2p->peers[i] == p)
            return 1;
    return 0;
}

static void drop_peer(v2c *c, v2c_peer *p, int notify)
{
    struct v2c_p2p *pp = c->p2p;
    unsigned i;
    direct_end(c, p);
    close_all(p);
    for (i = 0; i < pp->npeers; i++)
        if (pp->peers[i] == p) {
            pp->peers[i] = pp->peers[--pp->npeers];
            break;
        }
    if (notify) {
        p->path = V2_PATH_CLOSED;
        peer_event(c, p, "closed");
    }
    crypto_wipe_mem(p, sizeof *p);
    free(p);
}

static void drop_all(v2c *c, int notify)
{
    while (c->p2p && c->p2p->npeers > 0)
        drop_peer(c, c->p2p->peers[c->p2p->npeers - 1u], notify);
}

static void on_ticket(v2c *c, const v2_ticket *t, uint64_t now)
{
    struct v2c_p2p *pp = c->p2p;
    v2c_peer *p;
    int a;
    if (!p2p_usable(c) || pp->mode == V2_P2P_OFF || t->ticket_id == 0 || !(t->allowed & V2_P2P_ALLOWED_STATE))
        return;
    if (t->session_a == c->session && memcmp(t->key_a.p, c->own_pub, 32) == 0)
        a = 1;
    else if (t->session_b == c->session && memcmp(t->key_b.p, c->own_pub, 32) == 0)
        a = 0;
    else
        return; /* not ours, or for a transport key this client no longer has */
    p = peer_by_ticket(c, t->ticket_id);
    if (p != NULL) {
        p->not_after = t->not_after; /* renewed */
        return;
    }
    if (pp->npeers >= P2P_MAX_PEERS || (p = calloc(1, sizeof *p)) == NULL)
        return;
    {
        v2_filter_params fp;
        v2_filter_params_default(&fp);
        v2_filter_init(&p->f, &fp);
    }
    p->c = c;
    p->ticket_id = t->ticket_id;
    p->initiator = a;
    p->session = a ? t->session_b : t->session_a;
    memcpy(p->key, a ? t->key_b.p : t->key_a.p, 32);
    p->not_after = t->not_after;
    p->path = V2_PATH_CONNECTING;
    p->reported = -1;
    v2_demand_default(V2_TIER_A, 0, &p->demand);
    v2_filter_set_demand(&p->f, &p->demand);
    v2_validator_init(&p->val, p->demand.ceiling_mhz);
    pp->peers[pp->npeers++] = p;
    c->st.p2p_tickets++;
    direct_new_peer(c, now);
    peer_event(c, p, "ticket");
}

static void on_rendezvous(v2c *c, const v2_rendezvous *r, uint64_t now)
{
    v2c_peer *p = r->ticket_id != 0 ? peer_by_ticket(c, r->ticket_id) : NULL;
    if (p == NULL)
        return;
    direct_rendezvous(c, p, r, now);
    send_status(c, p);
}

/* ---- the server's messages -------------------------------------------------------------- */

int v2c_p2p_on_message(v2c *c, const v2_msg *m, uint64_t now)
{
    switch (m->type) {
    case V2_MSG_PEER_TICKET: on_ticket(c, &m->u.ticket, now); return 1;
    case V2_MSG_PEER_TICKET_REVOKE: {
        v2c_peer *p = peer_by_ticket(c, m->u.ticket_revoke.ticket_id);
        if (p != NULL) {
            c->st.p2p_revoked++;
            drop_peer(c, p, 1);
        }
        return 1;
    }
    case V2_MSG_RENDEZVOUS: on_rendezvous(c, &m->u.rendezvous, now); return 1;
    case V2_MSG_ERROR:
        if (c->p2p != NULL && m->u.error.code == V2_EC_RATE_LIMITED && m->u.error.ref_type == V2_MSG_RENDEZVOUS)
            direct_refused(c, now);
        return 0;
    case V2_MSG_DEVICE_KEY_RESULT:
        if (m->u.device_key_result.result != V2_EC_OK) {
            const char *why = v2_error_name(m->u.device_key_result.result);
            log_warn("v2: the server refused this device's key (%s%s): no peer to peer this session",
                     why ? why : "error",
                     m->u.device_key_result.result == V2_EC_SERVER_FULL ? ", the account holds the most keys it keeps"
                                                                         : "");
        }
        return 0; /* the owner may want to show it */
    default: return 0;
    }
}

static void send_prefs(v2c *c)
{
    struct v2c_p2p *pp = c->p2p;
    v2_msg m;
    /* The server needs a device key proven in this session: a device-key
     * login did that; after a password or token login, register it (only
     * once the user takes part: someone who chose Off sends nothing P2P
     * beyond the choice itself). A resumed session keeps its proof. */
    if (pp->mode != V2_P2P_OFF)
        (void)v2c_register_device(c);
    v2_msg_init(&m, V2_MSG_P2P_PREFS);
    m.u.p2p_prefs.mode = pp->mode;
    m.u.p2p_prefs.group = slice_cstr(pp->group);
    (void)v2c_send_msg(c, &m);
    if (pp->mode != V2_P2P_OFF)
        direct_online(c, tp_endpoint_now(c->ep));
}

void v2c_p2p_online(v2c *c, uint64_t now)
{
    (void)now;
    drop_all(c, 0);
    if (!p2p_usable(c) || c->conn == NULL)
        return;
    if (c->p2p->mode != V2_P2P_OFF)
        send_prefs(c);
}

void v2c_p2p_offline(v2c *c) { drop_all(c, 1); }

/* ---- the owner's API -------------------------------------------------------------------- */

int v2c_p2p_set(v2c *c, uint8_t mode, const char *group)
{
    struct v2c_p2p *pp = c->p2p;
    size_t n = group ? strlen(group) : 0u;
    if (pp == NULL || mode > V2_P2P_NEARBY || !group_valid(group ? group : "", n) ||
        (mode == V2_P2P_GROUP && n == 0))
        return -1;
    pp->mode = mode;
    memcpy(pp->group, group ? group : "", n);
    pp->group[n] = '\0';
    if (mode == V2_P2P_OFF)
        drop_all(c, 1);
    if (v2c_online(c))
        send_prefs(c);
    return 0;
}

int v2c_p2p_offered(const v2c *c) { return c->p2p_offered; }
const char *v2c_network_name(const v2c *c) { return c->network; }
uint64_t v2c_server_caps(const v2c *c) { return c->server_caps; }

uint8_t v2c_p2p_mode(const v2c *c) { return c->p2p ? c->p2p->mode : V2_P2P_OFF; }

int v2c_block(v2c *c, uint64_t session, int on)
{
    v2_msg m;
    if (!v2c_online(c))
        return -1;
    v2_msg_init(&m, V2_MSG_USER_BLOCK);
    m.u.user_block.subject = session;
    m.u.user_block.block = (uint8_t)(on != 0);
    return v2c_send_msg(c, &m);
}

size_t v2c_peers(const v2c *c, v2c_peer_info *out, size_t cap)
{
    size_t n = 0;
    unsigned i;
    for (i = 0; c->p2p && i < c->p2p->npeers && n < cap; i++) {
        const v2c_peer *p = c->p2p->peers[i];
        v2c_peer_info *o = &out[n++];
        memset(o, 0, sizeof *o);
        o->ticket_id = p->ticket_id;
        o->session = p->session;
        o->path = p->path;
        o->initiator = p->initiator;
        if (p->conn) {
            tp_conn_stats cs;
            tp_conn_get_stats(p->conn, &cs);
            o->addr = cs.addr;
        }
        o->established_us = p->direct_us;
        o->states_tx = p->states_tx;
        o->states_rx = p->states_rx;
        o->rejected = p->rejected;
        o->attempts = p->attempts;
        o->demand = p->demand;
    }
    return n;
}

/* ---- the transport ----------------------------------------------------------------------- */

int v2c_p2p_accept(void *ud, const tp_accept_info *info, uint8_t *reply, size_t cap, size_t *reply_len,
                   void **user)
{
    v2c *c = ud;
    v2c_peer *p;
    (void)reply;
    (void)cap;
    *reply_len = 0;
    if (!p2p_usable(c) || info->len != 8 || info->remote_static == NULL)
        return -1;
    p = peer_by_ticket(c, get_u64(info->payload));
    /* No trust on first use: the key must be the one the ticket names. */
    if (p == NULL || !crypto_ct_equal(info->remote_static, p->key, 32) || p->ntries >= P2P_MAX_TRIES ||
        p->retry_at == UINT64_MAX) /* we ended this link for good */
        return -1;
    *user = p;
    return 0;
}

static void on_peer_state(v2c *c, v2c_peer *p, const uint8_t *body, size_t n, uint64_t now)
{
    v2_state_reader r;
    v2_state_rec rec;
    uint32_t nowms = v2c_network_ms(c, now);
    if (v2_p2p_state_check(body, n) < 0 || v2_state_open(&r, body, n) != 0) {
        /* Another aircraft, a delta, or garbage: a peer reports only its own. */
        p->rejected++;
        c->st.p2p_rejected++;
        return;
    }
    while (v2_state_next(&r, &rec) == 1) {
        v2_motion m;
        int disc = 0;
        v2c_aircraft *a;
        if (v2_state_resolve(&rec, NULL, p->have_rx ? &p->rx.disc : NULL, &m) != 0 ||
            v2_validate(&p->val, &m, nowms, &disc) != V2_VAL_ACCEPT) {
            p->rejected++;
            c->st.p2p_rejected++;
            continue;
        }
        p->rx = m;
        p->have_rx = 1;
        p->states_rx++;
        c->st.p2p_states_rx++;
        a = v2c_find_session(c, p->session);
        if (a != NULL && v2c_apply_state(c, a, &m, nowms) == 0)
            c->st.p2p_fresher++;
        if (now >= p->sample_at) {
            /* Spot check: the server compares it with the peer's own uplink. */
            uint8_t sb[V2_STATE_HEADER + V2_STATE_RECORD_MAX];
            v2_state_writer w;
            v2_msg msg;
            v2_state_begin(&w, sb, sizeof sb, m.t0);
            if (v2_state_put_full(&w, 0, &m, 1) == 0) {
                v2_msg_init(&msg, V2_MSG_PEER_SAMPLE);
                msg.u.peer_sample.ticket_id = p->ticket_id;
                msg.u.peer_sample.state = slice_make((const char *)sb, v2_state_end(&w));
                (void)v2c_send_msg(c, &msg);
            }
            p->sample_at = now + P2P_SAMPLE_US;
        }
    }
}

void v2c_p2p_event(v2c *c, const tp_event *ev, uint64_t now)
{
    v2c_peer *p = ev->user;
    int ti;
    if (c->p2p == NULL || !peer_live(c, p))
        return;
    ti = find_try(p, ev->conn);
    switch (ev->type) {
    case TP_EV_ESTABLISHED:
        if (ti < 0) {
            /* An incoming connection the accept callback let in. */
            if (p->ntries >= P2P_MAX_TRIES || p->retry_at == UINT64_MAX) {
                tp_conn_set_user(ev->conn, NULL);
                tp_conn_close(ev->conn, TP_CLOSE_BUSY, "too many");
                return;
            }
            ti = (int)p->ntries++;
            memset(&p->tries[ti], 0, sizeof p->tries[ti]);
            p->tries[ti].conn = ev->conn;
            p->tries[ti].addr = ev->addr;
        }
        if (ev->remote_static != NULL && !crypto_ct_equal(ev->remote_static, p->key, 32)) {
            p2p_close_try(p, (unsigned)ti, "wrong key");
            return;
        }
        p->tries[ti].established = 1;
        direct_found(c, p, (unsigned)ti, now);
        break;
    case TP_EV_DATAGRAM:
        if (ti < 0 || !p->tries[ti].established)
            return;
        if (ev->dgram_type >= 64 || !(V2_P2P_ALLOWED_STATE & (1ull << ev->dgram_type))) {
            p->rejected++; /* only what the ticket allows */
            c->st.p2p_rejected++;
        } else {
            on_peer_state(c, p, ev->data, ev->len, now);
        }
        if (p->rejected > P2P_REJECT_LIMIT) {
            log_warn("v2: p2p: dropping the link to %016llx: too many refused datagrams",
                     (unsigned long long)p->session);
            direct_end(c, p); /* not again for this ticket */
            close_all(p);
            p2p_set_path(c, p, V2_PATH_RELAYED, now);
        }
        break;
    case TP_EV_MESSAGE:
        /* Peers exchange state datagrams only. */
        if (ti >= 0) {
            p->rejected++;
            c->st.p2p_rejected++;
            p2p_close_try(p, (unsigned)ti, "no messages between peers");
            if (p->conn == NULL)
                direct_lost(c, p, now);
        }
        break;
    case TP_EV_DGRAM_LOST:
        if (ev->conn == p->conn && V2C_COOKIE_KIND(ev->cookie) == V2C_COOKIE_STATE && p->have_newest &&
            (uint16_t)ev->cookie == p->newest.seq)
            p->newest_lost = 1; /* latest-state reliability: the next frame sends the current state */
        break;
    case TP_EV_FAILOVER:
        /* A direct path that went silent (one still in its handshake goes
         * on until the attempt ends). */
        if (ti >= 0 && p->tries[ti].established) {
            p2p_close_try(p, (unsigned)ti, "silent");
            if (p->conn == NULL)
                direct_lost(c, p, now);
        }
        break;
    case TP_EV_CLOSED:
        if (ti >= 0) {
            if (p->conn == ev->conn)
                p->conn = NULL;
            p->tries[ti] = p->tries[--p->ntries];
            if (p->conn == NULL)
                direct_lost(c, p, now);
        }
        break;
    default:
        break;
    }
}

/* ---- sending ------------------------------------------------------------------------------- */

void v2c_p2p_frame(v2c *c, const v2_motion *truth, int uplinked, uint64_t now)
{
    struct v2c_p2p *pp = c->p2p;
    unsigned i;
    v2_pose me;
    (void)now;
    if (pp == NULL || pp->npeers == 0)
        return;
    v2_pose_of(truth, &me);
    for (i = 0; i < pp->npeers; i++) {
        v2c_peer *p = pp->peers[i];
        const v2_motion *pm = NULL;
        v2c_aircraft *a;
        v2_demand d;
        v2_motion out;
        uint8_t body[V2_STATE_HEADER + V2_STATE_RECORD_MAX];
        v2_state_writer w;
        size_t len;
        if (p->conn == NULL || p->path != V2_PATH_DIRECT)
            continue;
        /* Demand from the peer's distance, by the sender itself (its newest model). */
        a = v2c_find_session(c, p->session);
        if (a != NULL && a->have_state)
            pm = &a->m;
        if (p->have_rx && (pm == NULL || v2_seq_diff(p->rx.seq, pm->seq) > 0))
            pm = &p->rx;
        if (pm != NULL) {
            v2_pose them;
            uint32_t dist;
            v2_model(pm, truth->t0, &them);
            dist = v2_dist_cm(&me, &them, 0);
            v2_demand_default(v2_tier_select(dist, 0, p->demand.tier), dist, &d);
        } else {
            v2_demand_default(V2_TIER_A, 0, &d);
        }
        d.seq = p->demand.seq;
        if (v2_demand_changed(&p->demand, &d)) {
            p->demand = d;
            v2_filter_set_demand(&p->f, &d);
        }
        if (p->newest_lost) {
            v2_filter_lost(&p->f);
            p->newest_lost = 0;
        }
        if (v2_filter_step(&p->f, truth, &out) == 0)
            continue;
        /* One sequence for every destination, so receivers and the
         * server's spot check compare: the uplink's number when it sent
         * this frame too (the same truth gives the same record). */
        if (!uplinked) {
            c->seq++;
            uplinked = 1;
        }
        out.seq = c->seq;
        v2_state_begin(&w, body, sizeof body, truth->t0);
        if (v2_state_put_full(&w, 0, &out, 1) != 0)
            continue;
        len = v2_state_end(&w);
        if (tp_conn_queue_datagram(p->conn, V2_DGRAM_STATE, body, len, 0, V2C_COOKIE(V2C_COOKIE_STATE, out.seq)) != 0)
            continue;
        v2_filter_commit(&p->f, &out);
        p->newest = out;
        p->have_newest = 1;
        p->states_tx++;
        c->st.p2p_states_tx++;
    }
}

uint64_t v2c_p2p_poll(v2c *c, uint64_t now) { return c->p2p != NULL ? direct_poll(c, now) : UINT64_MAX; }

int v2c_p2p_send_raw(v2c *c, uint64_t session, uint8_t type, const void *body, size_t n)
{
    unsigned i;
    for (i = 0; c->p2p && i < c->p2p->npeers; i++) {
        v2c_peer *p = c->p2p->peers[i];
        if (p->session == session && p->conn != NULL)
            return tp_conn_queue_datagram(p->conn, type, body, n, 0, V2C_COOKIE(V2C_COOKIE_NONE, 0));
    }
    return -1;
}

/* ---- lifecycle ------------------------------------------------------------------------------- */

int v2c_p2p_new(v2c *c)
{
    struct v2c_p2p *pp = calloc(1, sizeof *pp);
    if (pp == NULL)
        return -1;
    c->p2p = pp;
    if (v2c_p2p_set(c, c->cfg.p2p_mode, c->cfg.p2p_group) != 0)
        pp->mode = V2_P2P_OFF;
    c->cfg.p2p_group = NULL;
    return 0;
}

void v2c_p2p_free(v2c *c)
{
    if (c->p2p == NULL)
        return;
    drop_all(c, 0);
    direct_free(c);
    crypto_wipe_mem(c->p2p, sizeof *c->p2p);
    free(c->p2p);
    c->p2p = NULL;
}

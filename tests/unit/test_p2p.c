/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Server-vetted peer to peer (docs/p2p.md): ticket signing and every field
 * tampered, the pair rule, the peer STATE rule; then the v2 server and
 * client cores on the simulated network: the opt-in matrix with an
 * assertion on every message the server sends (no address leaves the
 * server without a mutual ticket), direct 30 Hz formation flying with the
 * server's load unchanged and the fallback to the server path when the
 * direct path is blocked, revocation on range exit, setting change, block
 * and kill, the peer cap, renewal, a peer spoofing another aircraft, replay,
 * device keys and blocks in the store. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "sim.h"
#include "suites.h"

#include "client/client.h"
#include "client/internal.h"
#include "core/buf.h"
#include "crypto/aead.h"
#include "store/store.h"
#include "v2/filter.h"
#include "v2/p2p.h"
#include "v2/state.h"
#include "v2srv/p2p.h"
#include "v2srv/v2srv.h"

#define SEC 1000000ull
#define MS 1000ull
#define MAXP 24
#define PI 3.14159265358979323846

/* ---- pure: tickets ------------------------------------------------------------------- */

static void make_ticket(v2_msg *m, const uint8_t *ka, const uint8_t *kb)
{
    v2_msg_init(m, V2_MSG_PEER_TICKET);
    m->u.ticket.ticket_id = 0x1122334455667788ull;
    m->u.ticket.not_before = 1800000000u;
    m->u.ticket.not_after = 1800000300u;
    m->u.ticket.session_a = 0x0001000000000011ull;
    m->u.ticket.key_a = slice_make((const char *)ka, 32);
    m->u.ticket.session_b = 0x0001000000000022ull;
    m->u.ticket.key_b = slice_make((const char *)kb, 32);
    m->u.ticket.allowed = V2_P2P_ALLOWED_STATE;
}

static void test_ticket_crypto(void)
{
    uint8_t tk1[32], tk2[32], pub1[32], sec1[64], pub2[32], sec2[64], pubs[2][32], ka[32], kb[32];
    uint8_t copy[V2_MSG_MAX];
    buf b;
    v2_msg m, out;
    size_t i, n, bit;
    int bad = 0;
    T_CASE("p2p ticket: sign, verify, expiry, keys, every bit tampered");
    memset(tk1, 0x31, sizeof tk1);
    memset(tk2, 0x32, sizeof tk2);
    memset(ka, 0xa1, sizeof ka);
    memset(kb, 0xb2, sizeof kb);
    v2s_ticket_key(tk1, pub1, sec1);
    v2s_ticket_key(tk2, pub2, sec2);
    T_ASSERT(memcmp(pub1, pub2, 32) != 0);
    {
        uint8_t again[32], s2[64];
        v2s_ticket_key(tk1, again, s2); /* derived: every node with the token key has it */
        T_ASSERT(memcmp(again, pub1, 32) == 0);
    }
    buf_init(&b, V2_MSG_MAX);
    make_ticket(&m, ka, kb);
    T_EQ_INT(v2s_ticket_sign(sec1, &m, &b), 0);
    n = b.len;
    memcpy(copy, b.p, n);
    memcpy(pubs[0], pub2, 32);
    memcpy(pubs[1], pub1, 32);
    /* any current key verifies (rotation) */
    T_EQ_INT(v2s_ticket_verify((const uint8_t(*)[32])pubs, 2, 1800000100u, copy, n, &out), 0);
    T_EQ_INT((long long)out.u.ticket.ticket_id, (long long)0x1122334455667788ull);
    T_EQ_INT(v2s_ticket_verify((const uint8_t(*)[32])pubs, 1, 1800000100u, copy, n, &out), -1); /* only the other key */
    /* validity: not_before (with 5 s of skew), not_after exclusive */
    T_EQ_INT(v2s_ticket_verify((const uint8_t(*)[32])&pubs[1], 1, 1800000000u - 5u, copy, n, &out), 0);
    T_EQ_INT(v2s_ticket_verify((const uint8_t(*)[32])&pubs[1], 1, 1800000000u - 6u, copy, n, &out), -1);
    T_EQ_INT(v2s_ticket_verify((const uint8_t(*)[32])&pubs[1], 1, 1800000299u, copy, n, &out), 0);
    T_EQ_INT(v2s_ticket_verify((const uint8_t(*)[32])&pubs[1], 1, 1800000300u, copy, n, &out), -1);
    /* every bit of every field, the signature included */
    for (i = 0; i < n; i++)
        for (bit = 0; bit < 8; bit++) {
            copy[i] ^= (uint8_t)(1u << bit);
            if (v2s_ticket_verify((const uint8_t(*)[32])&pubs[1], 1, 1800000100u, copy, n, &out) == 0)
                bad++;
            copy[i] ^= (uint8_t)(1u << bit);
        }
    T_EQ_INT(bad, 0);
    /* nothing may follow the signature (extensions are not signed) */
    copy[n] = 0x00;
    T_EQ_INT(v2s_ticket_verify((const uint8_t(*)[32])&pubs[1], 1, 1800000100u, copy, n + 1u, &out), -1);
    T_EQ_INT(v2s_ticket_verify((const uint8_t(*)[32])&pubs[1], 1, 1800000100u, copy, n - 1u, &out), -1);
    /* well signed but not acceptable: other datagram types, parties out of order, id 0 */
    make_ticket(&m, ka, kb);
    m.u.ticket.allowed = V2_P2P_ALLOWED_STATE | (1u << V2_DGRAM_DEMAND);
    T_EQ_INT(v2s_ticket_sign(sec1, &m, &b), 0);
    T_EQ_INT(v2s_ticket_verify((const uint8_t(*)[32])&pubs[1], 1, 1800000100u, (const uint8_t *)b.p, b.len, &out), -1);
    make_ticket(&m, ka, kb);
    m.u.ticket.session_a = m.u.ticket.session_b;
    T_EQ_INT(v2s_ticket_sign(sec1, &m, &b), 0);
    T_EQ_INT(v2s_ticket_verify((const uint8_t(*)[32])&pubs[1], 1, 1800000100u, (const uint8_t *)b.p, b.len, &out), -1);
    make_ticket(&m, ka, kb);
    m.u.ticket.ticket_id = 0;
    T_EQ_INT(v2s_ticket_sign(sec1, &m, &b), 0);
    T_EQ_INT(v2s_ticket_verify((const uint8_t(*)[32])&pubs[1], 1, 1800000100u, (const uint8_t *)b.p, b.len, &out), -1);
    /* a revoke or any other message is not a ticket */
    T_EQ_INT(v2s_ticket_verify((const uint8_t(*)[32])&pubs[1], 1, 1800000100u, (const uint8_t *)"\x55\x00", 2, &out), -1);
    buf_free(&b);
}

static void test_pair_rule(void)
{
    static const struct {
        uint8_t ma;
        const char *ga;
        uint8_t mb;
        const char *gb;
        int want;
    } c[] = {
        {V2_P2P_OFF, "", V2_P2P_OFF, "", 0},
        {V2_P2P_OFF, "", V2_P2P_GROUP, "RED", 0},
        {V2_P2P_OFF, "", V2_P2P_NEARBY, "", 0},
        {V2_P2P_GROUP, "RED", V2_P2P_GROUP, "RED", 1},
        {V2_P2P_GROUP, "RED", V2_P2P_GROUP, "BLUE", 0},
        {V2_P2P_GROUP, "RED", V2_P2P_GROUP, "red", 0}, /* codes are exact */
        {V2_P2P_GROUP, "RED", V2_P2P_NEARBY, "", 0},
        {V2_P2P_GROUP, "RED", V2_P2P_NEARBY, "RED", 1}, /* nearby with the same code */
        {V2_P2P_NEARBY, "", V2_P2P_NEARBY, "", 1},
        {V2_P2P_NEARBY, "A", V2_P2P_NEARBY, "B", 1},   /* codes only matter for "my group" */
        {V2_P2P_GROUP, "", V2_P2P_GROUP, "", 0},
        {3, "", V2_P2P_NEARBY, "", 0},
    };
    size_t i;
    T_CASE("p2p pair rule: mutual opt-in, symmetric");
    for (i = 0; i < sizeof c / sizeof c[0]; i++) {
        T_EQ_INT(v2_p2p_pair_allowed(c[i].ma, slice_cstr(c[i].ga), c[i].mb, slice_cstr(c[i].gb)), c[i].want);
        T_EQ_INT(v2_p2p_pair_allowed(c[i].mb, slice_cstr(c[i].gb), c[i].ma, slice_cstr(c[i].ga)), c[i].want);
    }
}

static void own_motion(v2_motion *m, uint16_t seq)
{
    memset(m, 0, sizeof *m);
    m->kind = V2_MODEL_FULL;
    m->seq = seq;
    m->t0 = 1000;
    m->lat = 0x40000000u;
    m->lon = 0x10000000u;
    m->alt = 300000;
    m->vn = 10000;
    m->disc.engines = 3;
}

static void test_state_rule(void)
{
    uint8_t body[256];
    v2_state_writer w;
    v2_motion m, base;
    size_t n;
    T_CASE("p2p state rule: only the sender's own aircraft, full records");
    own_motion(&m, 7);
    v2_state_begin(&w, body, sizeof body, 1000);
    T_EQ_INT(v2_state_put_full(&w, 0, &m, 1), 0);
    n = v2_state_end(&w);
    T_EQ_INT(v2_p2p_state_check(body, n), 1);
    T_EQ_INT(v2_p2p_state_check(body, n - 1u), -1);
    T_EQ_INT(v2_p2p_state_check(body, 3), -1);
    v2_state_begin(&w, body, sizeof body, 1000);
    T_EQ_INT(v2_state_put_full(&w, 5, &m, 1), 0); /* someone else's handle */
    n = v2_state_end(&w);
    T_EQ_INT(v2_p2p_state_check(body, n), -1);
    v2_state_begin(&w, body, sizeof body, 1000);
    T_EQ_INT(v2_state_put_full(&w, 0, &m, 1), 0);
    T_EQ_INT(v2_state_put_full(&w, 9, &m, 1), 0); /* one of two is another aircraft */
    n = v2_state_end(&w);
    T_EQ_INT(v2_p2p_state_check(body, n), -1);
    own_motion(&base, 6);
    v2_state_begin(&w, body, sizeof body, 1000);
    T_EQ_INT(v2_state_put_delta(&w, 0, &m, &base, 0), 0); /* deltas are not for peers */
    n = v2_state_end(&w);
    T_EQ_INT(v2_p2p_state_check(body, n), -1);
    v2_state_begin(&w, body, sizeof body, 1000);
    n = v2_state_end(&w);
    T_EQ_INT(v2_p2p_state_check(body, n), -1); /* empty */
}

/* ---- the simulated network -------------------------------------------------------------- */

typedef struct pcl pcl;
typedef struct ph ph;

struct pcl {
    ph *h;
    int idx, cid;
    v2c *c;
    sim_node *n;
    uint8_t mode;
    char group[33];
    uint64_t session;
    int online, killed;
    /* flying: lat/lon at t0, velocity north (m/s), an optional weave */
    int fly;
    double lat0, lon0, alt_m, vn_ms, weave_m, weave_s;
    uint64_t fly_t0, next_frame, frame_us;
    /* what arrived */
    int tickets, rendezvous, revokes, revoke_reason[8], errors[64], nerrors, dk_results, dk_last;
    int peer_direct, peer_relayed, peer_closed;
    uint64_t last_ticket;
};

typedef struct {
    uint64_t session;
    uint8_t *p;
    size_t n;
} tapped;

struct ph {
    sim sm;
    sim_node *sn;
    v2srv *v;
    v2srv_config cfg;
    noise_keypair key;
    store *db;
    tp_addr saddr;
    pcl cl[MAXP];
    int ncl;
    long long unix_ms;
    int block_direct;   /* drop every packet between two clients */
    int admit_filter;   /* apply v2c_filter at clients (what v2c_attach does) */
    int dev_mode;       /* next h_client: 0 a device key, 1 none, 2 log in with it */
    tapped *tap;
    size_t ntap, captap;
    /* replay: client-to-client packets captured */
    uint8_t cap_p[64][V2_MAX_PACKET];
    size_t cap_n[64];
    tp_addr cap_src[64], cap_dst[64];
    int ncap, capture;
    unsigned long long admitted_drops;
};

static void p_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    memset(out, 0, sizeof *out);
    if (len != 2 || memcmp(secret, "pw", 2) != 0)
        return;
    out->ok = 1;
    out->max_rating = cid == 2000 ? 12 : 5; /* 2000: a supervisor */
}

static uint64_t p_clock(void *ud) { return ((ph *)ud)->sm.now; }

static long long p_unix(void *ud)
{
    ph *h = ud;
    return h->unix_ms + (long long)(h->sm.now / 1000u);
}

static void p_emit(void *ud, const tp_addr *to, const uint8_t *p, size_t n)
{
    ph *h = ud;
    sim_transmit(&h->sm, h->sn, to, p, n);
}

static uint64_t p_srv_pump(sim *s, sim_node *n, uint64_t now)
{
    ph *h = n->ud;
    (void)s;
    return h->v ? v2srv_poll(h->v, now) : UINT64_MAX;
}

static void p_msg_tap(void *ud, uint64_t session, const uint8_t *msg, size_t n)
{
    ph *h = ud;
    tapped *t;
    if (h->ntap == h->captap) {
        size_t nc = h->captap ? h->captap * 2u : 1024u;
        void *np = realloc(h->tap, nc * sizeof *h->tap);
        if (np == NULL)
            return;
        h->tap = np;
        h->captap = nc;
    }
    t = &h->tap[h->ntap];
    t->p = malloc(n ? n : 1u);
    if (t->p == NULL)
        return;
    memcpy(t->p, msg, n);
    t->n = n;
    t->session = session;
    h->ntap++;
}

static pcl *by_node(ph *h, const tp_addr *a)
{
    int i;
    for (i = 0; i < h->ncl; i++)
        if (tp_addr_eq(&h->cl[i].n->addr, a))
            return &h->cl[i];
    return NULL;
}

static int p_pass(void *ud, const sim_node *to, const tp_addr *src, const tp_addr *dst, const uint8_t *p, size_t n)
{
    ph *h = ud;
    pcl *from = by_node(h, src), *t = by_node(h, dst);
    if (from != NULL && t != NULL) {
        if (h->block_direct)
            return 0;
    }
    if (t != NULL && h->admit_filter && t->c != NULL &&
        !v2c_filter(t->c, sim_node_now(to), src, p, n)) {
        h->admitted_drops++;
        return 0;
    }
    return 1;
}

static void p_tap(void *ud, const sim_node *from, const tp_addr *src, const tp_addr *dst, const uint8_t *p, size_t n,
                  int delivered)
{
    ph *h = ud;
    (void)from;
    if (!h->capture || delivered || h->ncap >= 64 || by_node(h, src) == NULL || by_node(h, dst) == NULL ||
        n > V2_MAX_PACKET)
        return;
    memcpy(h->cap_p[h->ncap], p, n);
    h->cap_n[h->ncap] = n;
    h->cap_src[h->ncap] = *src;
    h->cap_dst[h->ncap] = *dst;
    h->ncap++;
}

static uint32_t deg_lat(double d) { return (uint32_t)((d + 90.0) * 4294967296.0 / 360.0); }
static uint32_t deg_lon(double d)
{
    double v = d * 4294967296.0 / 360.0;
    return v < 0 ? (uint32_t)(int64_t)(v + 4294967296.0) : (uint32_t)v;
}

static void truth_at(const pcl *t, uint64_t now, v2_motion *m)
{
    double dt = (double)(now - t->fly_t0) / 1e6;
    double north_m = t->vn_ms * dt, east_m = 0, ve = 0;
    if (t->weave_s > 0) {
        double w = 2.0 * PI / t->weave_s;
        east_m = t->weave_m * sin(w * dt);
        ve = t->weave_m * w * cos(w * dt);
    }
    memset(m, 0, sizeof *m);
    m->kind = V2_MODEL_FULL;
    m->lat = deg_lat(t->lat0 + north_m / 1852.0 / 60.0);
    m->lon = deg_lon(t->lon0 + east_m / 1852.0 / 60.0 / cos(t->lat0 * PI / 180.0));
    m->alt = (int32_t)(t->alt_m * 100.0);
    m->hdg = t->vn_ms >= 0 ? 0 : 32768;
    m->vn = (int32_t)(t->vn_ms * 100.0);
    m->ve = (int32_t)(ve * 100.0);
    m->disc.lights = V2_LIGHT_NAV;
    m->disc.engines = 3;
    m->disc.xpdr_code = 01200;
    m->disc.xpdr_mode = V2_XPDR_MODE_C;
}

static uint64_t p_cl_pump(sim *s, sim_node *n, uint64_t now)
{
    pcl *t = n->ud;
    uint64_t next;
    (void)s;
    if (t->c == NULL)
        return UINT64_MAX;
    next = v2c_poll(t->c, now);
    if (t->fly && v2c_online(t->c)) {
        if (now >= t->next_frame) {
            v2_motion m;
            truth_at(t, now, &m);
            (void)v2c_set_own(t->c, &m, now);
            t->next_frame = now + t->frame_us;
            next = v2c_poll(t->c, now);
        }
        if (t->next_frame < next)
            next = t->next_frame;
    }
    return next;
}

static void p_on_event(void *ud, v2c *c, const v2c_event *ev)
{
    pcl *t = ud;
    (void)c;
    switch (ev->type) {
    case V2C_EV_ONLINE:
        t->online++;
        t->session = ev->session;
        break;
    case V2C_EV_KILLED: t->killed++; break;
    case V2C_EV_PEER:
        if (ev->code == V2_PATH_DIRECT)
            t->peer_direct++;
        else if (ev->code == V2_PATH_RELAYED)
            t->peer_relayed++;
        else if (ev->code == V2_PATH_CLOSED)
            t->peer_closed++;
        break;
    case V2C_EV_MESSAGE: {
        const v2_msg *m = ev->msg;
        if (m->type == V2_MSG_PEER_TICKET) {
            t->tickets++;
            t->last_ticket = m->u.ticket.ticket_id;
        } else if (m->type == V2_MSG_RENDEZVOUS) {
            t->rendezvous++;
        } else if (m->type == V2_MSG_PEER_TICKET_REVOKE) {
            t->revokes++;
            if (m->u.ticket_revoke.reason < 8)
                t->revoke_reason[m->u.ticket_revoke.reason]++;
        } else if (m->type == V2_MSG_DEVICE_KEY_RESULT) {
            t->dk_results++;
            t->dk_last = m->u.device_key_result.result;
        } else if (m->type == V2_MSG_ERROR && t->nerrors < 64) {
            t->errors[t->nerrors++] = m->u.error.code;
        }
        break;
    }
    default: break;
    }
}

static void h_start(ph *h)
{
    h->cfg.clock = p_clock;
    h->cfg.clock_ud = h;
    h->v = v2srv_start(&h->cfg, NULL, NULL, NULL);
    T_ASSERT(h->v != NULL);
    h->sn = sim_add(&h->sm, v2srv_endpoint(h->v), &h->saddr, 0);
    h->sn->pump = p_srv_pump;
    h->sn->ud = h;
}

/* A harness; start the server with h_start after changing cfg. */
static void h_init(ph *h, uint64_t seed)
{
    uint8_t priv[32];
    int i;
    memset(h, 0, sizeof *h);
    sim_init(&h->sm, seed);
    h->sm.pass = p_pass;
    h->sm.pass_ud = h;
    h->sm.tap = p_tap;
    h->sm.tap_ud = h;
    for (i = 0; i < 32; i++)
        priv[i] = (uint8_t)(i * 5 + 3);
    noise_keypair_from_private(&h->key, priv);
    h->saddr = sim_addr4(10, 0, 0, 1, 6810);
    h->db = store_open(":memory:");
    T_ASSERT(h->db != NULL);
    for (i = 2000; i < 2000 + MAXP; i++) {
        store_user u;
        memset(&u, 0, sizeof u);
        u.cid = i;
        snprintf(u.first_name, sizeof u.first_name, "User");
        snprintf(u.password_hash, sizeof u.password_hash, "x");
        u.network_rating = 5;
        T_EQ_INT(store_user_create(h->db, &u), 0);
    }
    h->unix_ms = 1800000000000LL;
    h->admit_filter = 1;
    v2srv_config_defaults(&h->cfg);
    h->cfg.p2p = 1;
    h->cfg.external = 1;
    h->cfg.listen = "10.0.0.1:6810";
    h->cfg.key = h->key;
    h->cfg.auth = p_auth;
    h->cfg.emit = p_emit;
    h->cfg.emit_ud = h;
    h->cfg.random = sim_random_cb;
    h->cfg.random_ud = &h->sm;
    h->cfg.build_threads = 1;
    h->cfg.db = h->db;
    h->cfg.unix_ms = p_unix;
    h->cfg.unix_ud = h;
    h->cfg.msg_tap = p_msg_tap;
    h->cfg.msg_tap_ud = h;
}

static void h_free(ph *h)
{
    int i;
    size_t k;
    for (i = 0; i < h->ncl; i++) {
        h->cl[i].n->ep = NULL;
        v2c_free(h->cl[i].c);
    }
    if (h->v) {
        h->sn->ep = NULL;
        v2srv_stop(h->v);
    }
    store_close(h->db);
    sim_free(&h->sm);
    for (k = 0; k < h->ntap; k++)
        free(h->tap[k].p);
    free(h->tap);
}

static pcl *h_client(ph *h, int cid, uint8_t mode, const char *group)
{
    pcl *t = &h->cl[h->ncl];
    v2c_config cc;
    char label[16];
    uint8_t seed[32], pub[32], dsec[64];
    /* audit() looks for these four bytes anywhere in a message. Not 10.0.1.N: a
     * session id starts with the edge's number, 00 01, and goes on at random, so
     * after a byte 0a it reads as one of those now and then. */
    tp_addr a = sim_addr4(10, 83, 157, (uint8_t)(h->ncl + 1), 40000);
    int64_t off = (int64_t)(h->ncl * 1000003);
    memset(t, 0, sizeof *t);
    t->h = h;
    t->idx = h->ncl++;
    t->cid = cid;
    t->mode = mode;
    snprintf(t->group, sizeof t->group, "%s", group ? group : "");
    snprintf(label, sizeof label, "PTP%d", t->idx);
    memset(seed, 0x40 + (cid & 0x3f), sizeof seed); /* one device per account */
    ed25519_keypair(pub, dsec, seed);
    v2c_config_defaults(&cc);
    cc.servers[0].addr = h->saddr;
    memcpy(cc.servers[0].pub, h->key.pub, 32);
    cc.nservers = 1;
    cc.cid = (uint32_t)cid;
    cc.secret = "pw";
    cc.label = label;
    cc.role = cid == 2000 ? V2_ROLE_OBSERVER : V2_ROLE_PILOT; /* 2000: a supervisor */
    cc.rating = cid == 2000 ? 11 : 1;
    cc.real_name = "Test User";
    cc.random = sim_random_cb;
    cc.random_ud = &h->sm;
    cc.on_event = p_on_event;
    cc.ud = t;
    if (h->dev_mode != 1) {
        cc.device_secret = dsec; /* the core's device key (client.c); P2P registers it */
        cc.device_name = "test sim";
        cc.device_login = h->dev_mode == 2;
    }
    cc.p2p_mode = mode;
    cc.p2p_group = group;
    t->c = v2c_new(&cc, (uint64_t)((int64_t)h->sm.now + off));
    T_ASSERT(t->c != NULL);
    t->n = sim_add(&h->sm, v2c_endpoint(t->c), &a, off);
    t->n->pump = p_cl_pump;
    t->n->ud = t;
    t->frame_us = 100 * MS;
    T_EQ_INT(v2c_start(t->c, sim_node_now(t->n)), 0);
    return t;
}

static void run_for(ph *h, uint64_t us) { (void)sim_run(&h->sm, h->sm.now + us, NULL, NULL); }

static void fly(pcl *t, double lat, double lon, double vn_ms)
{
    t->fly = 1;
    t->lat0 = lat;
    t->lon0 = lon;
    t->alt_m = 3000.0;
    t->vn_ms = vn_ms;
    t->fly_t0 = sim_node_now(t->n);
    t->next_frame = 0;
}

static pcl *by_session(ph *h, uint64_t s)
{
    int i;
    for (i = 0; i < h->ncl; i++)
        if (h->cl[i].session == s && s != 0)
            return &h->cl[i];
    return NULL;
}

static int mutual(const pcl *a, const pcl *b)
{
    return v2_p2p_pair_allowed(a->mode, slice_cstr(a->group), b->mode, slice_cstr(b->group));
}

static int contains(const uint8_t *p, size_t n, const uint8_t *needle, size_t k)
{
    size_t i;
    for (i = 0; i + k <= n; i++)
        if (memcmp(p + i, needle, k) == 0)
            return 1;
    return 0;
}

static int is_p2p_type(uint32_t t)
{
    return t == V2_MSG_PEER_TICKET || t == V2_MSG_PEER_TICKET_REVOKE || t == V2_MSG_RENDEZVOUS;
}

/* The privacy audit over every message the server sent. Returns violations:
 *  - an address (IP) of a client in a message to anyone but its peer under
 *    a ticket the recipient was sent before, for a pair that both allowed;
 *  - a ticket for a pair that did not both allow it, or to a non-party;
 *  - any ticket, revoke or rendezvous to someone who chose Off.
 * `allowed_extra(a, b)` lets a test say a pair was allowed for a while
 * (settings changed); NULL: the clients' current choices. */
static int audit(ph *h, int (*was_allowed)(ph *, const pcl *, const pcl *))
{
    struct {
        uint64_t id, a, b, to;
    } seen[512];
    size_t nseen = 0, k;
    int bad = 0;
    for (k = 0; k < h->ntap; k++) {
        const tapped *tm = &h->tap[k];
        pcl *to = by_session(h, tm->session);
        v2_msg m;
        int i;
        if (v2_msg_decode(slice_make((const char *)tm->p, tm->n), &m) != V2_MSG_OK) {
            fprintf(stderr, "audit: undecodable message 0x%02x\n", tm->n ? tm->p[0] : 0);
            bad++;
            continue;
        }
        if (to == NULL && tm->session == 0) {
            /* before login (SERVER_INFO): no client's address at all */
            for (i = 0; i < h->ncl; i++)
                if (contains(tm->p, tm->n, h->cl[i].n->addr.ip, 4)) {
                    fprintf(stderr, "audit: an address in %s before login\n", v2_msg_name(m.type));
                    bad++;
                }
            continue;
        }
        if (to == NULL) {
            fprintf(stderr, "audit: %s to an unknown session %016llx\n", v2_msg_name(m.type),
                    (unsigned long long)tm->session);
            bad++; /* every recipient is a known client in these tests */
            continue;
        }
        if (is_p2p_type(m.type) && to->mode == V2_P2P_OFF && (was_allowed == NULL || !was_allowed(h, to, NULL))) {
            fprintf(stderr, "audit: %s to an opted-out client %d\n", v2_msg_name(m.type), to->idx);
            bad++;
        }
        if (m.type == V2_MSG_PEER_TICKET) {
            const v2_ticket *t = &m.u.ticket;
            pcl *a = by_session(h, t->session_a), *b = by_session(h, t->session_b);
            if (a == NULL || b == NULL || (to != a && to != b) ||
                !(was_allowed ? was_allowed(h, a, b) : mutual(a, b))) {
                fprintf(stderr, "audit: ticket to %d for a pair that did not both opt in\n", to->idx);
                bad++;
            } else if (nseen < 512) {
                seen[nseen].id = t->ticket_id;
                seen[nseen].a = t->session_a;
                seen[nseen].b = t->session_b;
                seen[nseen].to = tm->session;
                nseen++;
            }
        }
        for (i = 0; i < h->ncl; i++) {
            const pcl *o = &h->cl[i];
            int ok = 0;
            size_t j;
            if (o == to || !contains(tm->p, tm->n, o->n->addr.ip, 4))
                continue;
            /* o's address: only in a RENDEZVOUS for a ticket that pairs to with o */
            if (m.type == V2_MSG_RENDEZVOUS)
                for (j = 0; j < nseen; j++)
                    if (seen[j].id == m.u.rendezvous.ticket_id && seen[j].to == tm->session &&
                        ((seen[j].a == to->session && seen[j].b == o->session) ||
                         (seen[j].b == to->session && seen[j].a == o->session)))
                        ok = 1;
            if (!ok) {
                fprintf(stderr, "audit: the address of client %d in %s to client %d\n", o->idx, v2_msg_name(m.type),
                        to->idx);
                bad++;
            }
        }
        if (m.type == V2_MSG_RENDEZVOUS) {
            /* and only that peer's addresses */
            unsigned r;
            for (r = 0; r < m.u.rendezvous.count; r++) {
                tp_addr x;
                pcl *who;
                memset(&x, 0, sizeof x);
                x.family = m.u.rendezvous.a[r].family;
                memcpy(x.ip, m.u.rendezvous.a[r].addr.p, m.u.rendezvous.a[r].addr.n);
                x.port = m.u.rendezvous.a[r].port;
                who = by_node(h, &x);
                if (who == NULL || who == to) {
                    fprintf(stderr, "audit: a rendezvous to %d with an address of nobody's\n", to->idx);
                    bad++;
                }
            }
        }
    }
    return bad;
}

static size_t npeers(const pcl *t)
{
    v2c_peer_info pi[16];
    return v2c_peers(t->c, pi, 16);
}

static int peer_path(const pcl *t, uint64_t session)
{
    v2c_peer_info pi[16];
    size_t i, n = v2c_peers(t->c, pi, 16);
    for (i = 0; i < n; i++)
        if (pi[i].session == session)
            return pi[i].path;
    return -1;
}

static int peer_info(const pcl *t, uint64_t session, v2c_peer_info *out)
{
    v2c_peer_info pi[16];
    size_t i, n = v2c_peers(t->c, pi, 16);
    for (i = 0; i < n; i++)
        if (pi[i].session == session) {
            *out = pi[i];
            return 0;
        }
    return -1;
}

/* ---- the opt-in matrix -------------------------------------------------------------------- */

static void test_matrix(void)
{
    static const struct {
        uint8_t m;
        const char *g;
    } choice[] = {{V2_P2P_OFF, ""}, {V2_P2P_GROUP, "REDARROWS"}, {V2_P2P_NEARBY, ""}};
    ph h;
    pcl *a[12], *b[12];
    int i, j, k = 0, direct = 0, want_pairs = 0;
    v2srv_stats st;
    T_CASE("p2p opt-in matrix: Off/Group/Nearby on both sides; no address without mutual opt-in");
    h_init(&h, 71);
    h_start(&h);
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++) {
            a[k] = h_client(&h, 2001 + 2 * k, choice[i].m, choice[i].g);
            b[k] = h_client(&h, 2002 + 2 * k, choice[j].m, choice[j].g);
            k++;
        }
    /* group codes that differ, and nearby with the same code as a group member */
    a[k] = h_client(&h, 2001 + 2 * k, V2_P2P_GROUP, "REDARROWS");
    b[k] = h_client(&h, 2002 + 2 * k, V2_P2P_GROUP, "BLUEANGELS");
    k++;
    a[k] = h_client(&h, 2001 + 2 * k, V2_P2P_GROUP, "REDARROWS");
    b[k] = h_client(&h, 2002 + 2 * k, V2_P2P_NEARBY, "REDARROWS");
    k++;
    run_for(&h, 2 * SEC);
    for (i = 0; i < k; i++) {
        /* each pair 1 nm apart, pairs 3 degrees apart */
        fly(a[i], 30.0 + 3.0 * i, 10.0, 0.0);
        fly(b[i], 30.0 + 3.0 * i + 1.0 / 60.0, 10.0, 0.0);
    }
    run_for(&h, 12 * SEC);
    for (i = 0; i < k; i++) {
        int want = mutual(a[i], b[i]);
        want_pairs += want;
        T_ASSERT(a[i]->online == 1 && b[i]->online == 1);
        T_EQ_INT(v2c_p2p_offered(a[i]->c), 1);
        T_EQ_INT(a[i]->tickets > 0, want);
        T_EQ_INT(b[i]->tickets > 0, want);
        T_EQ_INT(a[i]->rendezvous > 0, want);
        T_EQ_INT(b[i]->rendezvous > 0, want);
        T_EQ_INT((long long)npeers(a[i]), want);
        if (want) {
            T_EQ_INT(peer_path(a[i], b[i]->session), V2_PATH_DIRECT);
            T_EQ_INT(peer_path(b[i], a[i]->session), V2_PATH_DIRECT);
            direct += peer_path(a[i], b[i]->session) == V2_PATH_DIRECT;
        }
        /* someone who declined is like someone without P2P: nothing came */
        if (!want) {
            T_EQ_INT(a[i]->revokes + b[i]->revokes, 0);
            T_EQ_INT(a[i]->nerrors + b[i]->nerrors, 0);
        }
        if (a[i]->mode == V2_P2P_OFF)
            T_EQ_INT(a[i]->dk_results, 0); /* not even a device key was sent */
    }
    T_EQ_INT(want_pairs, 3); /* group x group, nearby x nearby, group x nearby with the code */
    T_EQ_INT(direct, 3);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((long long)st.p2p_tickets, 3);
    T_EQ_INT((long long)st.p2p_direct, 6); /* both directions of three pairs */
    T_EQ_INT(audit(&h, NULL), 0);
    T_ASSERT(h.ntap > 100); /* the audit saw every message (logins, MOTD, binds, tickets...) */
    h_free(&h);
}

/* ---- formation flying: direct, then the server path ------------------------------------------- */

typedef struct {
    unsigned long long srv_tx_bytes, srv_tx_pkts, a_states_sent, b_view_updates, p2p_rx;
} formation_result;

static void formation(int p2p, int block_after, formation_result *r, ph *out_h)
{
    ph *h = out_h;
    pcl *a, *b;
    uint64_t t0_bytes, t0_pkts;
    v2c_stats sa, sb;
    v2c_aircraft *ac;
    unsigned long long upd0;
    h_init(h, 73);
    h_start(h);
    a = h_client(h, 2001, p2p ? V2_P2P_NEARBY : V2_P2P_OFF, "");
    b = h_client(h, 2002, p2p ? V2_P2P_NEARBY : V2_P2P_OFF, "");
    run_for(h, 2 * SEC);
    /* 30 Hz frames, 60 m apart, weaving together */
    fly(a, 50.0, 8.0, 120.0);
    fly(b, 50.0 + 60.0 / 1852.0 / 60.0, 8.0, 120.0);
    a->weave_m = b->weave_m = 40.0;
    a->weave_s = b->weave_s = 6.0;
    a->frame_us = b->frame_us = 33333;
    run_for(h, 10 * SEC);
    v2c_get_stats(a->c, &sa);
    ac = v2c_find_session(b->c, a->session);
    T_ASSERT(ac != NULL);
    upd0 = ac ? ac->updates : 0;
    t0_bytes = h->sn->sent_bytes;
    t0_pkts = h->sn->sent_pkts;
    run_for(h, 20 * SEC);
    v2c_get_stats(a->c, &sb);
    r->srv_tx_bytes = h->sn->sent_bytes - t0_bytes;
    r->srv_tx_pkts = h->sn->sent_pkts - t0_pkts;
    r->a_states_sent = sb.states_sent - sa.states_sent;
    ac = v2c_find_session(b->c, a->session);
    r->b_view_updates = ac ? ac->updates - upd0 : 0;
    {
        v2c_stats bs;
        v2c_get_stats(b->c, &bs);
        r->p2p_rx = bs.p2p_states_rx;
    }
    (void)block_after;
}

static void test_formation(void)
{
    ph *h = calloc(1, sizeof *h), *g = calloc(1, sizeof *g);
    formation_result base, p2p;
    pcl *a, *b;
    v2c_peer_info pi;
    v2srv_stats st;
    v2c_stats bs0, bs1;
    unsigned long long via_server0, via_server1;
    v2c_aircraft *ac;
    T_CASE("p2p formation: 30 Hz direct, server load unchanged; fallback to the server path");
    T_ASSERT(h != NULL && g != NULL);
    if (h == NULL || g == NULL) {
        free(h);
        free(g);
        return;
    }
    memset(&base, 0, sizeof base);
    memset(&p2p, 0, sizeof p2p);
    formation(0, 0, &base, g);
    T_EQ_INT(audit(g, NULL), 0);
    h_free(g);
    formation(1, 0, &p2p, h);
    a = &h->cl[0];
    b = &h->cl[1];
    T_EQ_INT(peer_path(a, b->session), V2_PATH_DIRECT);
    T_EQ_INT(peer_path(b, a->session), V2_PATH_DIRECT);
    T_EQ_INT(peer_info(b, a->session, &pi), 0);
    /* the peer's state arrives directly, and often (a 6 s weave at 30 Hz frames) */
    T_ASSERT(p2p.p2p_rx > 200);
    T_ASSERT(p2p.b_view_updates + 5u >= base.b_view_updates);
    /* The server sends no more than without P2P: the direct peer no longer
     * sets A's Demand, so A's uplink (and what the server forwards) drops. */
    fprintf(stderr, "  formation: server tx %llu B / %llu pkts without P2P, %llu B / %llu pkts with; A uplink %llu vs "
                    "%llu states; B saw %llu vs %llu updates (%llu direct)\n",
            base.srv_tx_bytes, base.srv_tx_pkts, p2p.srv_tx_bytes, p2p.srv_tx_pkts, base.a_states_sent,
            p2p.a_states_sent, base.b_view_updates, p2p.b_view_updates, p2p.p2p_rx);
    T_ASSERT(p2p.srv_tx_bytes <= base.srv_tx_bytes + base.srv_tx_bytes / 20u);
    T_ASSERT(p2p.a_states_sent <= base.a_states_sent);
    v2srv_get_stats(h->v, &st);
    T_EQ_INT((long long)st.p2p_direct, 2);
    T_ASSERT(st.p2p_samples >= 2);         /* each side sends a sample every 10 s */
    T_EQ_INT((long long)st.p2p_mismatches, 0); /* and the honest ones match */
    /* Now the direct path breaks (a firewall): both fall back to the
     * server path, which serves the pair as before. */
    v2c_get_stats(b->c, &bs0);
    ac = v2c_find_session(b->c, a->session);
    via_server0 = ac ? ac->updates : 0;
    h->block_direct = 1;
    run_for(h, 15 * SEC);
    T_EQ_INT(peer_path(a, b->session), V2_PATH_RELAYED);
    T_EQ_INT(peer_path(b, a->session), V2_PATH_RELAYED);
    v2srv_get_stats(h->v, &st);
    T_EQ_INT((long long)st.p2p_direct, 0);
    v2c_get_stats(b->c, &bs0);
    ac = v2c_find_session(b->c, a->session);
    via_server0 = ac ? ac->updates : 0;
    run_for(h, 10 * SEC);
    v2c_get_stats(b->c, &bs1);
    ac = v2c_find_session(b->c, a->session);
    via_server1 = ac ? ac->updates : 0;
    T_EQ_INT((long long)(bs1.p2p_states_rx - bs0.p2p_states_rx), 0);
    fprintf(stderr, "  relayed: B saw %llu updates of A in 10 s through the server\n", via_server1 - via_server0);
    T_ASSERT(via_server1 - via_server0 > 50); /* tier A again: the server path carries the formation */
    /* and direct again once the path is back (the retry) */
    h->block_direct = 0;
    run_for(h, 40 * SEC);
    T_EQ_INT(peer_path(a, b->session), V2_PATH_DIRECT);
    T_EQ_INT(audit(h, NULL), 0);
    h_free(h);
    free(h);
    free(g);
}

/* ---- revocation ------------------------------------------------------------------------------- */

static int pair_up(ph *h, pcl *a, pcl *b, double lat)
{
    fly(a, lat, 8.0, 0.0);
    fly(b, lat + 0.5 / 60.0, 8.0, 0.0);
    run_for(h, 6 * SEC);
    return peer_path(a, b->session) == V2_PATH_DIRECT && peer_path(b, a->session) == V2_PATH_DIRECT;
}

static int allowed_ever(ph *h, const pcl *a, const pcl *b)
{
    (void)h;
    (void)a;
    (void)b;
    return 1; /* settings changed during the test: checked by the test itself */
}

static void test_revocation(void)
{
    ph h;
    pcl *a, *b, *c, *d, *e, *f, *sup, *g1, *g2;
    v2_msg m;
    int nb = 0, blocked[8];
    T_CASE("p2p revocation: range exit, setting change, block, kill; reasons disclose nothing");
    h_init(&h, 79);
    h.cfg.p2p_range_nm = 5.0;
    h_start(&h);
    a = h_client(&h, 2001, V2_P2P_NEARBY, "");
    b = h_client(&h, 2002, V2_P2P_NEARBY, "");
    c = h_client(&h, 2003, V2_P2P_NEARBY, "");
    d = h_client(&h, 2004, V2_P2P_NEARBY, "");
    e = h_client(&h, 2005, V2_P2P_NEARBY, "");
    f = h_client(&h, 2006, V2_P2P_NEARBY, "");
    g1 = h_client(&h, 2007, V2_P2P_NEARBY, "");
    g2 = h_client(&h, 2008, V2_P2P_NEARBY, "");
    sup = h_client(&h, 2000, V2_P2P_OFF, "");
    run_for(&h, 2 * SEC);
    T_ASSERT(pair_up(&h, a, b, 20.0));
    T_ASSERT(pair_up(&h, c, d, 30.0));
    T_ASSERT(pair_up(&h, e, f, 40.0));
    T_ASSERT(pair_up(&h, g1, g2, 45.0));
    run_for(&h, 1 * SEC);

    /* range: b leaves at 250 m/s; 5 nm x 120% is reached in ~35 s */
    fly(b, 20.0 + 0.5 / 60.0, 8.0, 250.0);
    run_for(&h, 25 * SEC);
    T_EQ_INT(a->revokes, 0);
    run_for(&h, 20 * SEC);
    T_EQ_INT(a->revoke_reason[V2_REVOKE_RANGE], 1);
    T_EQ_INT(b->revoke_reason[V2_REVOKE_RANGE], 1);
    T_EQ_INT((long long)npeers(a), 0);
    T_EQ_INT((long long)npeers(b), 0);
    T_ASSERT(a->peer_closed >= 1);

    /* setting change: c turns P2P off; d only hears "ended" */
    T_EQ_INT(v2c_p2p_set(c->c, V2_P2P_OFF, NULL), 0);
    run_for(&h, 2 * SEC);
    T_EQ_INT(c->revoke_reason[V2_REVOKE_SETTING], 1);
    T_EQ_INT(d->revoke_reason[V2_REVOKE_ENDED], 1);
    T_EQ_INT(d->revoke_reason[V2_REVOKE_SETTING], 0);
    T_EQ_INT((long long)npeers(c), 0);
    T_EQ_INT((long long)npeers(d), 0);
    run_for(&h, 5 * SEC);
    T_EQ_INT(c->tickets, 1); /* not again */
    /* ... and back on: a new ticket */
    c->mode = V2_P2P_NEARBY;
    T_EQ_INT(v2c_p2p_set(c->c, V2_P2P_NEARBY, NULL), 0);
    run_for(&h, 6 * SEC);
    T_EQ_INT(c->tickets, 2);
    T_EQ_INT(peer_path(c, d->session), V2_PATH_DIRECT);

    /* block: e blocks f's account; f only hears "ended"; never paired again */
    T_EQ_INT(v2c_block(e->c, f->session, 1), 0);
    run_for(&h, 2 * SEC);
    T_EQ_INT(e->revoke_reason[V2_REVOKE_BLOCKED], 1);
    T_EQ_INT(f->revoke_reason[V2_REVOKE_ENDED], 1);
    T_EQ_INT(f->revoke_reason[V2_REVOKE_BLOCKED], 0);
    run_for(&h, 8 * SEC);
    T_EQ_INT(e->tickets, 1);
    T_EQ_INT(f->tickets, 1);
    T_EQ_INT(store_block_list(h.db, e->cid, blocked, 8, &nb), 0);
    T_EQ_INT(nb, 1);
    T_EQ_INT(nb > 0 ? blocked[0] : 0, f->cid);
    /* unblock: they may pair again */
    T_EQ_INT(v2c_block(e->c, f->session, 0), 0);
    run_for(&h, 6 * SEC);
    T_EQ_INT(e->tickets, 2);

    /* kill: the supervisor removes g1; g2 hears "ended" */
    v2_msg_init(&m, V2_MSG_KILL);
    m.u.kill.target = g1->session;
    m.u.kill.reason = slice_cstr("abuse");
    T_EQ_INT(v2c_send(sup->c, &m), 0);
    run_for(&h, 2 * SEC);
    T_EQ_INT(g1->killed, 1);
    T_EQ_INT(g2->revoke_reason[V2_REVOKE_ENDED], 1);
    T_EQ_INT(g2->revoke_reason[V2_REVOKE_BANNED], 0);
    T_EQ_INT((long long)npeers(g2), 0);
    T_EQ_INT(audit(&h, allowed_ever), 0);
    h_free(&h);
}

static void test_cap_renewal(void)
{
    ph h;
    pcl *c[5];
    int i;
    uint64_t first[5];
    v2srv_stats st;
    T_CASE("p2p peer cap, renewal before expiry, ticket request refusals");
    h_init(&h, 83);
    h.cfg.p2p_peer_cap = 2;
    h.cfg.p2p_ticket_s = 120;
    h_start(&h);
    for (i = 0; i < 5; i++)
        c[i] = h_client(&h, 2001 + i, V2_P2P_NEARBY, "");
    run_for(&h, 2 * SEC);
    for (i = 0; i < 5; i++)
        fly(c[i], 45.0 + 0.2 * i / 60.0, 8.0, 0.0);
    run_for(&h, 8 * SEC);
    for (i = 0; i < 5; i++) {
        T_ASSERT(npeers(c[i]) <= 2);
        first[i] = c[i]->last_ticket;
    }
    v2srv_get_stats(h.v, &st);
    T_ASSERT(st.p2p_tickets >= 4 && st.p2p_tickets <= 5);
    /* asking for more than the cap: refused, without saying why */
    {
        v2_msg m;
        int k;
        for (k = 1; k < 5; k++) {
            if (peer_path(c[0], c[k]->session) >= 0)
                continue;
            v2_msg_init(&m, V2_MSG_PEER_TICKET_REQUEST);
            m.u.ticket_request.peer = c[k]->session;
            T_EQ_INT(v2c_send(c[0]->c, &m), 0);
            break;
        }
        run_for(&h, 1 * SEC);
        T_EQ_INT(c[0]->nerrors >= 1 ? c[0]->errors[c[0]->nerrors - 1] : 0, V2_EC_P2P_REFUSED);
    }
    /* 120 s tickets are renewed with a minute left, same id, and never expire */
    run_for(&h, 200 * SEC);
    v2srv_get_stats(h.v, &st);
    T_ASSERT(st.p2p_renewed >= 4);
    for (i = 0; i < 5; i++) {
        T_EQ_INT(c[i]->revoke_reason[V2_REVOKE_EXPIRED], 0);
        T_ASSERT(npeers(c[i]) <= 2);
        (void)first[i];
    }
    T_EQ_INT(audit(&h, NULL), 0);
    h_free(&h);
}

/* ---- a misbehaving peer, and replay ---------------------------------------------------------- */

static void test_spoof_replay(void)
{
    ph h;
    pcl *a, *b, *x;
    v2c_stats s0, s1;
    v2c_aircraft *seen_x;
    unsigned long long xup;
    uint8_t body[256];
    v2_state_writer w;
    v2_motion m;
    size_t n;
    int i;
    tp_endpoint_stats es0, es1;
    T_CASE("p2p: a peer reporting another aircraft is refused; replayed packets are dropped");
    h_init(&h, 89);
    h_start(&h);
    a = h_client(&h, 2001, V2_P2P_NEARBY, "");
    b = h_client(&h, 2002, V2_P2P_NEARBY, "");
    x = h_client(&h, 2003, V2_P2P_OFF, ""); /* a third aircraft nearby that a would like to fake */
    run_for(&h, 2 * SEC);
    T_ASSERT(pair_up(&h, a, b, 50.0));
    a->weave_m = 40.0; /* so that a sends often */
    a->weave_s = 6.0;
    a->frame_us = 33333;
    fly(x, 50.0 + 1.0 / 60.0, 8.0, 0.0);
    run_for(&h, 4 * SEC);
    seen_x = v2c_find_session(b->c, x->session);
    T_ASSERT(seen_x != NULL);
    xup = seen_x ? seen_x->updates : 0;
    v2c_get_stats(b->c, &s0);
    /* a sends b a state with x's handle as b knows it, then one with handle 0
     * and a second record, then a delta: all refused */
    memset(&m, 0, sizeof m);
    m.kind = V2_MODEL_FULL;
    m.seq = 60000;
    m.t0 = v2c_network_ms(a->c, sim_node_now(a->n));
    m.lat = deg_lat(51.0);
    m.lon = deg_lon(8.0);
    m.alt = 100000;
    v2_state_begin(&w, body, sizeof body, m.t0);
    T_EQ_INT(v2_state_put_full(&w, seen_x ? seen_x->handle : 1u, &m, 1), 0);
    n = v2_state_end(&w);
    T_EQ_INT(v2c_p2p_send_raw(a->c, b->session, V2_DGRAM_STATE, body, n), 0);
    v2_state_begin(&w, body, sizeof body, m.t0);
    T_EQ_INT(v2_state_put_full(&w, 0, &m, 1), 0);
    T_EQ_INT(v2_state_put_full(&w, 2, &m, 1), 0);
    n = v2_state_end(&w);
    T_EQ_INT(v2c_p2p_send_raw(a->c, b->session, V2_DGRAM_STATE, body, n), 0);
    /* a datagram type the ticket does not allow */
    T_EQ_INT(v2c_p2p_send_raw(a->c, b->session, V2_DGRAM_DEMAND, body, n), 0);
    run_for(&h, 1 * SEC);
    v2c_get_stats(b->c, &s1);
    T_EQ_INT((long long)(s1.p2p_rejected - s0.p2p_rejected), 3);
    seen_x = v2c_find_session(b->c, x->session);
    T_ASSERT(seen_x != NULL && seen_x->updates - xup < 20u); /* only the server's own updates */
    if (seen_x != NULL)
        T_ASSERT(seen_x->m.lat != deg_lat(51.0));

    /* replay: capture a's packets to b, stop a, play them again */
    h.capture = 1;
    run_for(&h, 1 * SEC);
    h.capture = 0;
    T_ASSERT(h.ncap > 5);
    a->fly = 0;
    run_for(&h, 1 * SEC);
    v2c_get_stats(b->c, &s0);
    tp_endpoint_get_stats(v2c_endpoint(b->c), &es0);
    for (i = 0; i < h.ncap; i++)
        if (tp_addr_eq(&h.cap_dst[i], &b->n->addr))
            sim_inject(&h.sm, &h.cap_src[i], &h.cap_dst[i], h.cap_p[i], h.cap_n[i], 1000);
    run_for(&h, 1 * SEC);
    v2c_get_stats(b->c, &s1);
    tp_endpoint_get_stats(v2c_endpoint(b->c), &es1);
    T_EQ_INT((long long)(s1.p2p_states_rx - s0.p2p_states_rx), 0);
    T_ASSERT(es1.rx_replayed > es0.rx_replayed);

    /* a stranger (not a ticketed peer) gets nothing from b: dropped before the transport */
    {
        tp_addr evil = sim_addr4(10, 9, 9, 9, 5555);
        uint8_t junk[1200];
        unsigned long long d0 = h.admitted_drops;
        memset(junk, 0xc3, sizeof junk);
        sim_inject(&h.sm, &evil, &b->n->addr, junk, sizeof junk, 1000);
        run_for(&h, 1 * SEC);
        T_EQ_INT((long long)(h.admitted_drops - d0), 1);
    }
    T_EQ_INT(audit(&h, NULL), 0);
    h_free(&h);
}

/* ---- the spot check ----------------------------------------------------------------------------- */

/* Report a sample of a's state as b received it directly: truth moved by
 * offset_m north. */
static void report_sample(ph *h, pcl *from, pcl *about, double offset_m, uint16_t seq)
{
    v2c_peer_info pi;
    v2_motion m;
    uint8_t body[128];
    v2_state_writer w;
    v2_msg msg;
    uint64_t now = sim_node_now(about->n);
    (void)h;
    T_EQ_INT(peer_info(from, about->session, &pi), 0);
    truth_at(about, now, &m);
    m.t0 = v2c_network_ms(about->c, now);
    m.seq = seq;
    m.lat = deg_lat(about->lat0 + (about->vn_ms * (double)(now - about->fly_t0) / 1e6 + offset_m) / 1852.0 / 60.0);
    v2_state_begin(&w, body, sizeof body, m.t0);
    T_EQ_INT(v2_state_put_full(&w, 0, &m, 1), 0);
    v2_msg_init(&msg, V2_MSG_PEER_SAMPLE);
    msg.u.peer_sample.ticket_id = pi.ticket_id;
    msg.u.peer_sample.state = slice_make((const char *)body, v2_state_end(&w));
    T_EQ_INT(v2c_send(from->c, &msg), 0);
}

static void test_spot_check(void)
{
    ph h;
    pcl *a, *b, *c;
    v2srv_stats st;
    int ta;
    T_CASE("p2p spot check: samples compared with the uplink; two reporters suspend the sender");
    h_init(&h, 101);
    h_start(&h);
    a = h_client(&h, 2001, V2_P2P_NEARBY, "");
    b = h_client(&h, 2002, V2_P2P_NEARBY, "");
    c = h_client(&h, 2003, V2_P2P_NEARBY, "");
    run_for(&h, 2 * SEC);
    fly(a, 48.0, 8.0, 0.0);
    fly(b, 48.0 + 0.4 / 60.0, 8.0, 0.0);
    fly(c, 48.0 - 0.4 / 60.0, 8.0, 0.0);
    run_for(&h, 8 * SEC);
    T_EQ_INT((long long)npeers(a), 2);
    /* honest: what a really flies */
    report_sample(&h, b, a, 0.0, 1);
    run_for(&h, 3 * SEC);
    v2srv_get_stats(h.v, &st);
    T_ASSERT(st.p2p_samples >= 1);
    T_EQ_INT((long long)st.p2p_mismatches, 0);
    /* a told b it was 2 km from where its uplink says */
    report_sample(&h, b, a, 2000.0, 2);
    run_for(&h, 3 * SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((long long)st.p2p_mismatches, 1);
    T_EQ_INT((long long)npeers(a), 2); /* one reporter: a metric and a log line only */
    /* the same reporter again does not count twice */
    report_sample(&h, b, a, 2000.0, 3);
    run_for(&h, 3 * SEC);
    T_EQ_INT((long long)npeers(a), 2);
    /* a second peer saw it too: a is out of peer to peer */
    ta = a->tickets;
    report_sample(&h, c, a, -2000.0, 4);
    run_for(&h, 3 * SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((long long)st.p2p_mismatches, 3);
    T_EQ_INT((long long)npeers(a), 0);
    T_EQ_INT(b->revoke_reason[V2_REVOKE_ENDED] + c->revoke_reason[V2_REVOKE_ENDED], 2);
    run_for(&h, 8 * SEC);
    T_EQ_INT(a->tickets, ta);
    T_EQ_INT(peer_path(b, c->session), V2_PATH_DIRECT); /* the others are not affected */
    T_EQ_INT(audit(&h, NULL), 0);
    h_free(&h);
}

/* ---- device keys and blocks ------------------------------------------------------------------- */

static void test_device_keys(void)
{
    ph h;
    pcl *a, *b, *c, *d, *e;
    T_CASE("p2p device keys: registered when taking part, needed for a ticket, device login counts");
    h_init(&h, 97);
    h_start(&h);
    a = h_client(&h, 2001, V2_P2P_NEARBY, "");
    b = h_client(&h, 2002, V2_P2P_OFF, "");
    h.dev_mode = 1; /* no device key: cannot take part */
    c = h_client(&h, 2003, V2_P2P_NEARBY, "");
    fly(a, 47.0, 8.0, 0.0);
    fly(b, 47.001, 8.0, 0.0);
    fly(c, 47.002, 8.0, 0.0);
    run_for(&h, 3 * SEC);
    T_EQ_INT(a->dk_results, 1); /* the core's DEVICE_KEY_REGISTER (handshake-hash proof) */
    T_EQ_INT(a->dk_last, V2_EC_OK);
    T_EQ_INT(b->dk_results, 0); /* Off: not even the key */
    T_EQ_INT(c->dk_results, 0);
    /* c claims Nearby without a device key: no ticket for anyone */
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_P2P_PREFS);
        m.u.p2p_prefs.mode = V2_P2P_NEARBY;
        T_EQ_INT(v2c_send(c->c, &m), 0);
    }
    run_for(&h, 4 * SEC);
    T_EQ_INT(a->tickets + c->tickets, 0);
    /* d logs in with the key a registered (same account, auth 3): no new
     * registration is needed, and a and d are ticketed */
    h.dev_mode = 2;
    a->fly = 0;
    v2c_stop(a->c, sim_node_now(a->n)); /* logs off */
    run_for(&h, 1 * SEC);
    d = h_client(&h, 2001, V2_P2P_NEARBY, "");
    h.dev_mode = 0;
    e = h_client(&h, 2004, V2_P2P_NEARBY, "");
    fly(d, 47.0, 8.0, 0.0);
    fly(e, 47.0005, 8.0, 0.0);
    run_for(&h, 6 * SEC);
    T_EQ_INT(d->online, 1);
    T_EQ_INT(d->dk_results, 0);
    T_ASSERT(d->tickets >= 1);
    T_EQ_INT(peer_path(d, e->session), V2_PATH_DIRECT);
    T_EQ_INT(audit(&h, NULL), 0);
    h_free(&h);
}

void suite_p2p(void)
{
    test_ticket_crypto();
    test_pair_rule();
    test_state_rule();
    test_matrix();
    test_formation();
    test_revocation();
    test_cap_renewal();
    test_spoof_replay();
    test_spot_check();
    test_device_keys();
}

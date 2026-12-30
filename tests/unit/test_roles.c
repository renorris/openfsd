/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Two suites, so that they can run side by side: roles, and roles_voice at the
 * end (voice between edges). ROLES_TEST=name picks a case of either. */

/* Multi-server roles (src/ctl) in one process on the simulated network
 * (sim.h): an all-in-one node (core + edge 1), more edges, a relay, and
 * v2 client cores. Positions and text between clients on different edges,
 * subscriptions that follow movement, label search, flight plans and
 * sector conflicts across edges, edge failover with session resume, edge
 * drain, a core restart (the data plane keeps flowing, soft state is
 * rebuilt from the edges), relay loss; then a seeded simulation of all
 * roles with faults and invariants (short here; `make sim-roles` runs it
 * long). ROLES_TEST=name runs one case. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "sim.h"
#include "suites.h"

#include "client/internal.h"
#include "core/log.h"
#include "crypto/aead.h"
#include "ctl/ctl.h"
#include "ctl/edge.h"
#include "ctl/vwire.h"
#include "net/loop.h"
#include "net/gate.h"
#include "store/backend.h"
#include "store/store.h"
#include "transport/driver.h"
#include "v2/filter.h"
#include "text/server.h"
#include "v2srv/internal.h"
#include "v2srv/v2srv.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */
#include "busy_gate.h"
#include "tries_left.h"

#define SEC 1000000ull
#define MS 1000ull
#define MAXN 8
#define MAXC 16

enum { NK_AIO = 1, NK_EDGE, NK_RELAY, NK_CORE };

typedef struct rn rn;

typedef struct {
    rn *r;
    int kind, up, crashes;
    uint16_t id;
    noise_keypair key;
    tp_addr addr;
    char host[32];
    char region[8];
    int64_t off;
    ctl *c;
    v2srv *v;
    tp_endpoint *ep;
    sim_node *sn;
    v2srv_config vc;
    ctl_keys keys;
    int relay_policy;
    int no_voice;                /* like a server of an older release */
    int rest;                    /* its ticks stop while nobody is there (all-in-one, as main does it) */
    int clock_s;                 /* its clock is so many seconds ahead */
} node;

#define HEARD 6

typedef struct {
    rn *r;
    int idx;
    v2c *c;
    /* voice */
    int talk;                    /* the button is held */
    uint16_t seq;
    uint32_t said;               /* frames of its own */
    uint64_t next_say;
    uint32_t on;                 /* the radios it talks on */
    struct {
        uint32_t frames, twice, wrong;
        uint64_t at, gap, first; /* the last one, the longest time between two, the first (sim) */
        uint16_t seq;
        int coupled;
    } heard[HEARD];              /* by the talker's idx */
    sim_node *n;
    int online, resumed, failed, fail_code, offline, failovers;
    uint64_t session, first_session;
    uint64_t online_at;
    int fly, wobble;
    uint8_t more_lights, config, flaps; /* of its aircraft, besides the navigation lights */
    double lat0, lon0, alt_m, vn_ms;
    uint64_t fly_t0, next_frame;
    int ntexts;
    uint64_t text_from;
    char from_cs[V2_LABEL_MAX + 1]; /* v2c_callsign of a text's sender as it arrived ("" unknown) */
    char fp_cs[V2_LABEL_MAX + 1];   /* the same of a flight plan's subject */
    char texts[512];
    int states, binds;
    int sector_res[16];
    long long sector_term[16];
    uint64_t sector_owner[16];
    char sector_name[16][16];
    int nsector;
    int label_results, label_count;
    uint64_t label_first;
    int edge_lists;
    int fp_filed;
    char error_text[256];        /* the last ERROR's */
    int devkey_rc;               /* DEVICE_KEY_RESULT (-1: none yet) */
    int nreplies;
    uint8_t reply_kind;
    char reply_arg[64];
    uint8_t dev[64];             /* device key: seed || public key */
    int fp_node[9], fp_crashes[9]; /* per plan number: the node that took it, its crash count then */
    int cid;                     /* account and label: the key of its stored plan */
    char label[16];
    int own_fps;                 /* plans delivered about itself (a relink) */
    char own_route[64];
} cl;

struct rn {
    int acked_fp[MAXC];          /* highest plan number an ATC saw relayed, per client */
    sim sm;
    store *db;
    node n[MAXN];
    int nn;
    cl c[MAXC];
    int nc;
    long long unix_ms;
    jobgate *gate;               /* the core's password-check gate (NULL: its own) */
    pwguard *guard;              /* the core's limits on password attempts, or NULL */
    int checks;                  /* password checks so far */
    int meanwhile;               /* this account is changed right after its next login was read */
    int checked[16];             /* whose the first of them were */
    const char *network;         /* its name, in the core's settings */
    int group_keys;              /* its cores have the token keys of a group: */
    uint8_t tkeys[CTL_MAX_KEYS][32];
    size_t ntkeys;               /* 0: the group has none yet */
};

static const char *test_network(void *ctx) { return ((const rn *)ctx)->network; }

static size_t test_token_keys(void *ud, uint8_t (*out)[32], size_t cap)
{
    const rn *r = ud;
    size_t n = r->ntkeys < cap ? r->ntkeys : cap;
    memcpy(out, r->tkeys, n * 32u);
    return n;
}

/* ---- nodes ------------------------------------------------------------------------------ */

/* What only controllers may do: the server refuses it with a text. */
static void amend_other(cl *t)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp.op = V2_FP_AMEND;
    m.u.fp.subject = t->session + 1u;
    T_EQ_INT(v2c_send(t->c, &m), 0);
}

static node *core_node(rn *r);

/* What the website of the core does: another password, or another rating. */
static void change_account(rn *r, int cid, int rating, int why)
{
    store_user u;
    T_EQ_INT(store_user_get(r->db, cid, &u), 0);
    u.token_epoch++;
    u.network_rating = rating;
    T_EQ_INT(store_user_update(r->db, &u), 0);
    v2srv_account_changed(core_node(r)->v, cid, (uint32_t)u.token_epoch, why);
}

static void test_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    rn *r = ctx;
    store_user u;
    /* A wrong password takes a check, and so does a right one the first time. */
    if (out->state.step++ == 0 && len == 5 && (memcmp(secret, "wrong", 5) == 0 || memcmp(secret, "first", 5) == 0)) {
        out->then = JOBGATE_CHECK;
        return;
    }
    if (out->state.step == 2) {
        if (r->checks < (int)(sizeof r->checked / sizeof r->checked[0]))
            r->checked[r->checks] = cid;
        r->checks++;
    }
    out->then = out->state.step == 2 && memcmp(secret, "first", 5) == 0 ? JOBGATE_PLAIN : 0;
    out->ok = out->state.step == 3;
    out->unavailable = len == 6 && memcmp(secret, "paused", 6) == 0;
    if (!out->ok && (len != 2 || memcmp(secret, "pw", 2) != 0))
        return;
    out->ok = 1;
    out->max_rating = 5;
    if (store_user_get(r->db, cid, &u) == 0) {
        out->max_rating = u.network_rating;
        out->epoch = (unsigned)u.token_epoch;
    }
    if (r->meanwhile == cid) {
        r->meanwhile = 0;
        change_account(r, cid, out->max_rating, V2SRV_ACCOUNT_PASSWORD);
    }
    if (cid == 1777) /* reads the last language there is: with PSEUDO=1, not English */
        snprintf(out->language, sizeof out->language, "%s", text_langs[TEXT_LANGS - 1].tag);
}

static uint64_t node_clock(void *ud)
{
    node *n = ud;
    return (uint64_t)((int64_t)n->r->sm.now + n->off);
}

static long long fake_unix(void *ud)
{
    rn *r = ud;
    return r->unix_ms + (long long)(r->sm.now / 1000u);
}

static long long node_unix(void *ud)
{
    node *n = ud;
    return fake_unix(n->r) + n->clock_s * 1000;
}

static void node_emit(void *ud, const tp_addr *to, const uint8_t *p, size_t n)
{
    node *x = ud;
    if (x->up)
        sim_transmit(&x->r->sm, x->sn, to, p, n);
}

static void relay_voice_out(void *ud, const v2srv_voice_out *o, size_t n)
{
    node *x = ud;
    size_t i;
    for (i = 0; i < n; i++) {
        uint8_t p[V2_MAX_PACKET];
        tp_addr to;
        size_t k = tp_conn_voice(o[i].conn, node_clock(x), o[i].type, o[i].body, o[i].len, p, sizeof p, &to);
        if (k > 0)
            node_emit(x, &to, p, k);
    }
}

static uint64_t node_pump(sim *s, sim_node *sn, uint64_t now)
{
    node *x = sn->ud;
    (void)s;
    if (!x->up)
        return UINT64_MAX;
    if (x->c && x->kind == NK_RELAY)
        ctl_voice_flush(x->c);
    if (x->v)
        return v2srv_poll(x->v, now);
    if (x->c)
        return ctl_poll(x->c, now);
    return UINT64_MAX;
}

static node *core_node(rn *r)
{
    int i;
    for (i = 0; i < r->nn; i++)
        if (r->n[i].kind == NK_AIO || r->n[i].kind == NK_CORE)
            return &r->n[i];
    return NULL;
}

static void node_start(node *x)
{
    rn *r = x->r;
    ctl_config cc;
    node *core = core_node(r);
    ctl_config_defaults(&cc);
    cc.id = x->id;
    cc.key = x->key;
    cc.region = x->region;
    cc.public_host = x->host;
    cc.public_port = 6810;
    cc.clock = node_clock;
    cc.clock_ud = x;
    cc.random = sim_random_cb;
    cc.random_ud = &r->sm;
    cc.unix_ms = node_unix;
    cc.unix_ud = x;
    cc.keys = &x->keys;
    cc.relay_policy = x->relay_policy;
    if (x->kind == NK_AIO || x->kind == NK_CORE) {
        cc.core = 1;
        cc.edge = x->kind == NK_AIO;
        cc.db = r->db;
        cc.auth = test_auth;
        cc.auth_ctx = r;
        cc.auth_gate = r->gate;
        cc.guard = r->guard;
        cc.allow_any_edge = 1;
        cc.network = test_network;
        cc.network_ctx = r;
        if (r->group_keys) {
            cc.token_keys = test_token_keys;
            cc.token_keys_ud = r;
        }
    } else {
        cc.edge = x->kind == NK_EDGE;
        cc.relay = x->kind == NK_RELAY;
        if (cc.relay && !x->no_voice) {
            cc.voice_out = relay_voice_out;
            cc.voice_ud = x;
        }
        cc.cores[0].addr = core->addr;
        memcpy(cc.cores[0].pub, core->key.pub, 32);
        cc.ncores = 1;
    }
    x->c = ctl_new(&cc);
    T_ASSERT(x->c != NULL);
    if (x->kind == NK_RELAY) {
        tp_config tc;
        tp_config_default(&tc);
        tc.static_key = x->key;
        tc.accept_incoming = 1;
        tc.on_event = ctl_tp_event;
        tc.on_accept = ctl_tp_accept;
        tc.on_voice = x->no_voice ? NULL : ctl_tp_voice;
        tc.ud = x->c;
        tc.random = sim_random_cb;
        tc.random_ud = &r->sm;
        x->ep = tp_endpoint_new(&tc, node_clock(x));
        T_ASSERT(x->ep != NULL);
        ctl_attach_endpoint(x->c, x->ep);
    } else {
        v2srv_config *vc = &x->vc;
        char listen[40];
        v2srv_config_defaults(vc);
        vc->p2p = 1;
        vc->voice = !x->no_voice;
        vc->rest = x->rest;
        vc->external = 1;
        snprintf(listen, sizeof listen, "%s:6810", x->host);
        vc->listen = listen;
        vc->key = x->key;
        vc->edge_id = x->id;
        vc->emit = node_emit;
        vc->emit_ud = x;
        vc->clock = node_clock;
        vc->clock_ud = x;
        vc->random = sim_random_cb;
        vc->random_ud = &r->sm;
        vc->build_threads = 0;
        vc->unix_ms = node_unix;
        vc->unix_ud = x;
        vc->login_burst = 0;
        if (x->kind == NK_CORE)
            vc->db = r->db;
        if (x->kind == NK_AIO) {
            vc->db = r->db;
            vc->auth = test_auth;
            vc->auth_ctx = r;
            vc->network = test_network;
            vc->network_ctx = r;
            vc->auth_gate = r->gate; /* as main: one gate for the node's own and forwarded logins */
            vc->guard = r->guard;
        }
        ctl_v2srv_config(x->c, vc);
        x->v = v2srv_start(vc, NULL, NULL, NULL);
        T_ASSERT(x->v != NULL);
        ctl_attach(x->c, x->v);
        x->ep = v2srv_endpoint(x->v);
    }
    if (x->sn == NULL) {
        x->sn = sim_add(&r->sm, x->ep, &x->addr, x->off);
        x->sn->pump = node_pump;
        x->sn->ud = x;
    } else {
        x->sn->ep = x->ep;
    }
    x->up = 1;
}

static int g_next_rest;
static int g_next_no_voice; /* the next nodes are like servers of an older release */

static node *add_node(rn *r, int kind, uint16_t id, const char *region)
{
    node *x = &r->n[r->nn];
    uint8_t priv[32];
    size_t i;
    memset(x, 0, sizeof *x);
    x->r = r;
    x->kind = kind;
    x->id = id;
    for (i = 0; i < sizeof priv; i++)
        priv[i] = (uint8_t)(i * 7u + 1u + (unsigned)r->nn * 31u);
    noise_keypair_from_private(&x->key, priv);
    snprintf(x->host, sizeof x->host, "10.0.0.%d", r->nn + 1);
    x->addr = sim_addr4(10, 0, 0, (uint8_t)(r->nn + 1), 6810);
    snprintf(x->region, sizeof x->region, "%s", region ? region : "");
    x->off = (int64_t)r->nn * 7000003; /* every node has its own clock */
    x->relay_policy = CTL_RELAY_AUTO;
    x->no_voice = g_next_no_voice;
    x->rest = g_next_rest;
    r->nn++;
    node_start(x);
    return x;
}

static void node_free(node *x)
{
    if (x->c == NULL)
        return;
    ctl_stop(x->c);
    if (x->v)
        v2srv_stop(x->v);
    else if (x->ep)
        tp_endpoint_free(x->ep);
    ctl_free(x->c);
    x->c = NULL;
    x->v = NULL;
    x->ep = NULL;
}

/* kill -9: nothing more in or out. */
static void node_crash(node *x)
{
    x->crashes++;
    x->up = 0;
    x->sn->ep = NULL;
    node_free(x);
}

static void node_restart(node *x) { node_start(x); }

static void rn_init(rn *r, uint64_t seed)
{
    int i;
    memset(r, 0, sizeof *r);
    sim_init(&r->sm, seed);
    r->db = store_open(":memory:");
    T_ASSERT(r->db != NULL);
    for (i = 1000; i <= 1030; i++) {
        store_user u;
        memset(&u, 0, sizeof u);
        u.cid = i;
        snprintf(u.first_name, sizeof u.first_name, "User");
        snprintf(u.password_hash, sizeof u.password_hash, "x");
        u.network_rating = 5;
        T_EQ_INT(store_user_create(r->db, &u), 0);
    }
    r->unix_ms = 1800000000000LL;
}

static void rn_free(rn *r)
{
    int i;
    for (i = 0; i < r->nc; i++) {
        r->c[i].n->ep = NULL;
        v2c_free(r->c[i].c);
    }
    for (i = 0; i < r->nn; i++) {
        if (r->n[i].sn)
            r->n[i].sn->ep = NULL;
        node_free(&r->n[i]);
    }
    store_close(r->db);
    sim_free(&r->sm);
}

static void run_for(rn *r, uint64_t us) { (void)sim_run(&r->sm, r->sm.now + us, NULL, NULL); }

static ctl_stats stats_of(node *x)
{
    ctl_stats st;
    memset(&st, 0, sizeof st);
    if (x->c)
        ctl_get_stats(x->c, &st);
    return st;
}

/* ---- clients -------------------------------------------------------------------------- */

static uint32_t deg_lat(double d) { return (uint32_t)((d + 90.0) * 4294967296.0 / 360.0); }
static uint32_t deg_lon(double d)
{
    double v = d * 4294967296.0 / 360.0;
    return v < 0 ? (uint32_t)(int64_t)(v + 4294967296.0) : (uint32_t)v;
}

static void truth_at(const cl *t, uint64_t now, v2_motion *m)
{
    double dt = (double)(now - t->fly_t0) / 1e6;
    double north_m = t->vn_ms * dt;
    memset(m, 0, sizeof *m);
    m->kind = V2_MODEL_FULL;
    m->lat = deg_lat(t->lat0 + north_m / 1852.0 / 60.0);
    m->lon = deg_lon(t->lon0);
    m->alt = (int32_t)(t->alt_m * 100.0);
    m->hdg = t->vn_ms >= 0 ? 0 : 32768;
    m->vn = (int32_t)(t->vn_ms * 100.0);
    if (t->wobble) {
        /* climbing and descending: the model changes all the time */
        m->alt = (int32_t)((t->alt_m + 60.0 * sin(dt * 0.8)) * 100.0);
        m->vu = (int32_t)(48.0 * cos(dt * 0.8) * 100.0);
    }
    m->disc.lights = (uint8_t)(V2_LIGHT_NAV | t->more_lights);
    m->disc.config = t->config;
    m->disc.flaps = t->flaps;
    m->disc.engines = 3;
    m->disc.xpdr_code = 01200;
    m->disc.xpdr_mode = V2_XPDR_MODE_C;
}

/* 60 bytes that say whose frame it is and which. */
static void say_frame(int idx, uint16_t seq, uint8_t f[60])
{
    int i;
    f[0] = 0x78; /* 20 ms, mono, one frame */
    f[1] = (uint8_t)idx;
    f[2] = (uint8_t)(seq >> 8);
    f[3] = (uint8_t)seq;
    for (i = 4; i < 60; i++)
        f[i] = (uint8_t)(f[i - 1] * 31 + idx + i);
}

static void cl_say(cl *t, uint64_t now)
{
    uint8_t f[60];
    v2_voice_audio a;
    v2c_voice_info in;
    v2c_voice_get(t->c, &in);
    memset(&a, 0, sizeof a);
    a.seq = ++t->seq;
    a.n = t->talk == 1;
    say_frame(t->idx, t->seq, f);
    a.frame[0] = slice_make((const char *)f, sizeof f);
    if (v2c_voice_send(t->c, t->on, in.gen, &a, now) && a.n)
        t->said++;
    if (t->talk > 1 && ++t->talk == 5) /* END, three times */
        t->talk = 0;
    if (t->talk > 1)
        t->seq--;
}

static void cl_heard(void *ud, v2c *c, const v2_voice_down *d, uint64_t now)
{
    cl *t = ud;
    unsigned i;
    (void)c;
    (void)now;
    for (i = 0; i < d->audio.n; i++) {
        const uint8_t *p = (const uint8_t *)d->audio.frame[i].p;
        uint16_t seq = (uint16_t)(d->audio.seq + i);
        uint8_t f[60];
        int k;
        if (d->audio.frame[i].n != 60 || p[1] >= HEARD) {
            T_EQ_INT((long long)d->audio.frame[i].n, 60); /* a frame of nobody */
            continue;
        }
        k = p[1];
        say_frame(k, seq, f);
        t->heard[k].wrong += memcmp(f, p, 60) != 0;
        if (t->heard[k].frames > 0 && (int16_t)(uint16_t)(seq - t->heard[k].seq) <= 0) {
            t->heard[k].twice += seq == t->heard[k].seq && d->audio.n == 1;
            continue;
        }
        if (t->heard[k].frames++ == 0)
            t->heard[k].first = t->r->sm.now;
        else if (t->r->sm.now - t->heard[k].at > t->heard[k].gap)
            t->heard[k].gap = t->r->sm.now - t->heard[k].at;
        t->heard[k].at = t->r->sm.now;
        t->heard[k].seq = seq;
        t->heard[k].coupled = d->coupled;
    }
}

static void cl_voice_out(void *ud, const tp_addr *to, const uint8_t *p, size_t n)
{
    cl *t = ud;
    sim_transmit(&t->r->sm, t->n, to, p, n);
}

static uint64_t cl_pump(sim *s, sim_node *n, uint64_t now)
{
    cl *t = n->ud;
    uint64_t next;
    (void)s;
    if (t->c == NULL)
        return UINT64_MAX;
    next = v2c_poll(t->c, now);
    if (t->talk) {
        if (now >= t->next_say) {
            t->next_say = (now - t->next_say > SEC ? now : t->next_say) + 20 * MS;
            if (v2c_online(t->c))
                cl_say(t, now);
        }
        if (t->talk && t->next_say < next)
            next = t->next_say;
    }
    if (t->fly && v2c_online(t->c)) {
        if (now >= t->next_frame) {
            v2_motion m;
            truth_at(t, now, &m);
            (void)v2c_set_own(t->c, &m, now);
            t->next_frame = now + 100 * MS;
            (void)v2c_poll(t->c, now);
        }
        if (t->next_frame < next)
            next = t->next_frame;
    }
    return next;
}

static void callsign_of(v2c *c, uint64_t session, char out[V2_LABEL_MAX + 1])
{
    const char *cs = v2c_callsign(c, session, NULL);
    snprintf(out, V2_LABEL_MAX + 1, "%s", cs ? cs : "");
}

static void on_cev(void *ud, v2c *c, const v2c_event *ev)
{
    cl *t = ud;
    switch (ev->type) {
    case V2C_EV_ONLINE:
        t->online++;
        t->resumed += ev->resumed;
        t->session = ev->session;
        if (t->first_session == 0)
            t->first_session = ev->session;
        t->online_at = t->r->sm.now;
        break;
    case V2C_EV_LOGIN_FAILED:
        t->failed++;
        t->fail_code = ev->code;
        break;
    case V2C_EV_OFFLINE: t->offline++; break;
    case V2C_EV_FAILOVER: t->failovers++; break;
    case V2C_EV_BIND: t->binds++; break;
    case V2C_EV_STATE: t->states++; break;
    case V2C_EV_MESSAGE: {
        const v2_msg *m = ev->msg;
        if (m->type == V2_MSG_TEXT) {
            size_t k = strlen(t->texts);
            if (k + m->u.text.text.n + 2 < sizeof t->texts) {
                memcpy(t->texts + k, m->u.text.text.p, m->u.text.text.n);
                t->texts[k + m->u.text.text.n] = '|';
                t->texts[k + m->u.text.text.n + 1] = '\0';
            }
            t->ntexts++;
            t->text_from = m->u.text.from;
            callsign_of(c, m->u.text.from, t->from_cs);
        } else if (m->type == V2_MSG_SECTOR_RESULT && t->nsector < 16) {
            size_t k = m->u.sector_result.sector.n < 15 ? m->u.sector_result.sector.n : 15;
            t->sector_res[t->nsector] = m->u.sector_result.result;
            t->sector_term[t->nsector] = (long long)m->u.sector_result.term;
            t->sector_owner[t->nsector] = m->u.sector_result.owner;
            memcpy(t->sector_name[t->nsector], m->u.sector_result.sector.p, k);
            t->sector_name[t->nsector][k] = '\0';
            t->nsector++;
        } else if (m->type == V2_MSG_ERROR) {
            snprintf(t->error_text, sizeof t->error_text, "%.*s", (int)m->u.error.message.n, m->u.error.message.p);
        } else if (m->type == V2_MSG_LABEL_RESULT) {
            t->label_results++;
            t->label_count = m->u.result.count;
            t->label_first = m->u.result.count ? m->u.result.c[0].session : 0;
        } else if (m->type == V2_MSG_EDGE_LIST) {
            t->edge_lists++;
        } else if (m->type == V2_MSG_DEVICE_KEY_RESULT) {
            t->devkey_rc = m->u.device_key_result.result;
        } else if (m->type == V2_MSG_REPLY) {
            size_t k = m->u.query.argc ? m->u.query.argv[0].n : 0;
            if (k > sizeof t->reply_arg - 1u)
                k = sizeof t->reply_arg - 1u;
            t->nreplies++;
            t->reply_kind = m->u.query.kind;
            if (k)
                memcpy(t->reply_arg, m->u.query.argv[0].p, k);
            t->reply_arg[k] = '\0';
        } else if (m->type == V2_MSG_FLIGHT_PLAN) {
            /* a plan relayed to a controller: its edge accepted it */
            const char *rp = m->u.fp.plan.route.p;
            size_t rnn = m->u.fp.plan.route.n, j;
            int k, num = 0, dot = 0;
            callsign_of(c, m->u.fp.subject, t->fp_cs);
            if (m->u.fp.subject == t->session && m->u.fp.op == V2_FP_RESULT) {
                size_t n = rnn < sizeof t->own_route - 1u ? rnn : sizeof t->own_route - 1u;
                t->own_fps++;
                memcpy(t->own_route, rp, n);
                t->own_route[n] = '\0';
            }
            for (j = 0; j < rnn; j++) {
                if (rp[j] == '.')
                    dot = 1;
                else if (dot && rp[j] >= '0' && rp[j] <= '9')
                    num = num * 10 + (rp[j] - '0');
            }
            for (k = 0; k < t->r->nc; k++)
                if (t->r->c[k].first_session == m->u.fp.subject && num > t->r->acked_fp[k])
                    t->r->acked_fp[k] = num;
        }
        break;
    }
    default: break;
    }
}

/* device: 0 a password login, 1 also register a device key, 2 log in
 * with the device key only (dev: seed || public key). */
static cl *add_client_dev(rn *r, node *at, int cid, const char *label, uint8_t role, int device, const uint8_t *dev);

static cl *add_client(rn *r, node *at, int cid, const char *label, uint8_t role)
{
    return add_client_dev(r, at, cid, label, role, 0, NULL);
}

static uint8_t g_p2p_mode; /* V2_P2P_* for the next clients */
static const v2c_resume *g_resume; /* the token the next clients come with */
static const char *g_secret = "pw"; /* and the password */

static cl *add_client_dev(rn *r, node *at, int cid, const char *label, uint8_t role, int device, const uint8_t *dev)
{
    cl *t = &r->c[r->nc];
    v2c_config cc;
    tp_addr a = sim_addr4(10, 0, 1, (uint8_t)(r->nc + 1), 40000);
    int64_t off = (int64_t)(r->nc * 1000003) + 500000;
    memset(t, 0, sizeof *t);
    t->r = r;
    t->idx = r->nc++;
    t->cid = cid;
    snprintf(t->label, sizeof t->label, "%s", label);
    v2c_config_defaults(&cc);
    cc.servers[0].addr = at->addr;
    memcpy(cc.servers[0].pub, at->key.pub, 32);
    cc.nservers = 1;
    cc.cid = (uint32_t)cid;
    cc.secret = g_secret;
    cc.label = label;
    cc.role = role;
    cc.rating = role == V2_ROLE_ATC ? 4 : 1;
    cc.real_name = "Test User";
    cc.random = sim_random_cb;
    cc.random_ud = &r->sm;
    cc.on_event = on_cev;
    cc.ud = t;
    t->devkey_rc = -1;
    cc.p2p_mode = g_p2p_mode;
    cc.on_voice = cl_heard;
    cc.voice_out = cl_voice_out;
    if (device) {
        memcpy(t->dev, dev, 64);
        cc.device_secret = t->dev;
        cc.device_name = "test rig";
        cc.device_register = device == 1;
        cc.device_login = device == 2;
        if (device == 2)
            cc.secret = NULL;
    }
    t->c = v2c_new(&cc, (uint64_t)((int64_t)r->sm.now + off));
    T_ASSERT(t->c != NULL);
    t->n = sim_add(&r->sm, v2c_endpoint(t->c), &a, off);
    t->n->pump = cl_pump;
    t->n->ud = t;
    if (g_resume != NULL)
        T_EQ_INT(v2c_resume_set(t->c, g_resume, fake_unix(r) / 1000), 0);
    T_EQ_INT(v2c_start(t->c, sim_node_now(t->n)), 0);
    return t;
}

static void fly(cl *t, double lat, double lon, double alt_m, double vn_ms)
{
    t->fly = 1;
    t->lat0 = lat;
    t->lon0 = lon;
    t->alt_m = alt_m;
    t->vn_ms = vn_ms;
    t->fly_t0 = sim_node_now(t->n);
    t->next_frame = 0;
}

static int send_text(cl *from, uint64_t to, const char *text)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_TEXT);
    m.u.text.to.kind = V2_DEST_SESSION;
    m.u.text.to.session = to;
    m.u.text.text = slice_cstr(text);
    return v2c_send(from->c, &m);
}

static void claim(cl *t, const char *sector)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_SECTOR_CLAIM);
    m.u.sector_claim.sector = slice_cstr(sector);
    m.u.sector_claim.facility = 4;
    m.u.sector_claim.freq_khz = 118505;
    T_EQ_INT(v2c_send(t->c, &m), 0);
}

static int file_plan(cl *t, const char *route)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp.op = V2_FP_FILE;
    m.u.fp.to.kind = V2_DEST_ALL_ATC;
    m.u.fp.plan.rules = slice_cstr("I");
    m.u.fp.plan.aircraft = slice_cstr("H/B744/L");
    m.u.fp.plan.tas = slice_cstr("480");
    m.u.fp.plan.dep = slice_cstr("EGLL");
    m.u.fp.plan.dep_time = slice_cstr("1200");
    m.u.fp.plan.alt = slice_cstr("FL350");
    m.u.fp.plan.dest = slice_cstr("KJFK");
    m.u.fp.plan.hrs_enroute = slice_cstr("7");
    m.u.fp.plan.hrs_fuel = slice_cstr("9");
    m.u.fp.plan.alternate = slice_cstr("KBOS");
    m.u.fp.plan.remarks = slice_cstr("/V/");
    m.u.fp.plan.route = slice_cstr(route);
    return v2c_send(t->c, &m);
}

static void search(cl *t, const char *label)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_LABEL_SEARCH);
    m.u.search.query_id = 7;
    m.u.search.label = slice_cstr(label);
    m.u.search.max = 8;
    T_EQ_INT(v2c_send(t->c, &m), 0);
}

static int sees(cl *a, cl *b) { return v2c_find_session(a->c, b->session) != NULL; }

static int verbose(void) { return getenv("ROLES_VERBOSE") != NULL && getenv("ROLES_VERBOSE")[0] != '\0'; }

/* ---- cases ------------------------------------------------------------------------------ */

static void test_two_edges(void)
{
    rn r;
    node *n1, *n2;
    cl *a, *b, *far_c, *mover;
    ctl_stats st;
    store_flightplan fp;
    T_CASE("roles: positions, text, search and plans across two edges");
    rn_init(&r, 1);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    st = stats_of(n2);
    T_EQ_INT(st.registered, 1);
    a = add_client(&r, n1, 1004, "DLH1", V2_ROLE_PILOT);
    b = add_client(&r, n2, 1005, "DLH2", V2_ROLE_PILOT);
    far_c = add_client(&r, n2, 1006, "QFA1", V2_ROLE_PILOT);
    run_for(&r, 3 * SEC);
    T_ASSERT(a->online && b->online && far_c->online);
    T_EQ_INT((int)(b->session >> 48), 2);
    fly(a, 50.00, 8.00, 3000.0, 100.0);
    fly(b, 50.10, 8.00, 3000.0, 100.0);
    fly(far_c, -33.9, 151.2, 3000.0, 100.0);
    run_for(&r, 12 * SEC);
    T_ASSERT(sees(a, b));
    T_ASSERT(sees(b, a));
    T_ASSERT(!sees(a, far_c)); /* nobody on edge 1 is near: not even published there */
    st = stats_of(n2);
    T_EQ_INT((long long)st.pubs, 1);
    T_ASSERT(st.states_out > 0);
    st = stats_of(n1);
    T_EQ_INT((long long)st.sessions, 3);
    T_EQ_INT((long long)st.edges_alive, 2);
    T_ASSERT(a->edge_lists >= 1);
    /* text by session id, both ways */
    T_EQ_INT(send_text(a, b->session, "hello edge 2"), 0);
    T_EQ_INT(send_text(b, a->session, "hello edge 1"), 0);
    run_for(&r, 1 * SEC);
    T_EQ_INT(b->ntexts, 1);
    T_EQ_INT((long long)b->text_from, (long long)a->session);
    T_EQ_INT(a->ntexts, 1);
    /* label search finds a session on the other edge */
    search(a, "DLH2");
    run_for(&r, 1 * SEC);
    T_EQ_INT(a->label_results, 1);
    T_EQ_INT(a->label_count, 1);
    T_EQ_INT((long long)a->label_first, (long long)b->session);
    /* a plan filed on edge 2 lands in the core's store */
    T_EQ_INT(file_plan(b, "CPT UL9 STU"), 0);
    run_for(&r, 1 * SEC);
    T_EQ_INT(store_fp_get(r.db, b->cid, b->label, &fp), 0);
    T_EQ_INT(strstr(fp.plan, "CPT UL9 STU") != NULL, 1);
    /* an aircraft flies into the cells edge 1 subscribes to (range plus
     * margin around its pilot): edge 2 starts publishing it there */
    mover = add_client(&r, n2, 1007, "AFR1", V2_ROLE_PILOT);
    run_for(&r, 3 * SEC);
    fly(mover, 52.2, 8.0, 3000.0, -250.0);
    run_for(&r, 30 * SEC);
    T_EQ_INT((long long)stats_of(n2).pubs, 1);
    T_EQ_INT((long long)stats_of(n1).remote, 1);
    run_for(&r, 60 * SEC);
    T_EQ_INT((long long)stats_of(n2).pubs, 2);
    T_EQ_INT((long long)stats_of(n1).remote, 2);
    T_ASSERT(!sees(a, far_c));
    /* the pilot logs off and comes back as DLH2 on the other edge: the core
     * finds the plan, that edge attaches it */
    {
        cl *b2;
        v2c_stop(b->c, sim_node_now(b->n));
        run_for(&r, 2 * SEC);
        b2 = add_client(&r, n1, 1005, "DLH2", V2_ROLE_PILOT);
        run_for(&r, 3 * SEC);
        T_ASSERT(b2->online);
        T_EQ_INT(b2->own_fps, 1);
        T_EQ_STR(b2->own_route, "CPT UL9 STU");
        v2c_stop(b2->c, sim_node_now(b2->n));
        run_for(&r, 2 * SEC);
        b2 = add_client(&r, n2, 1005, "DLH2", V2_ROLE_PILOT);
        run_for(&r, 3 * SEC);
        T_ASSERT(b2->online);
        T_EQ_INT(b2->own_fps, 1);
        T_EQ_INT(store_fp_get(r.db, b2->cid, b2->label, &fp), 0);
        T_EQ_INT(fp.session_id, (long long)b2->session); /* attached: touched through the core */
    }
    rn_free(&r);
}

/* Messages between edges bring the callsigns their receiver has no binding
 * for: the sender's, and a flight plan's aircraft's. */
static void test_names(void)
{
    rn r;
    node *n1, *n2;
    cl *p, *atc;
    v2_msg m;
    T_CASE("roles: a message from another edge brings the callsign");
    rn_init(&r, 17);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    p = add_client(&r, n1, 1004, "DLH1", V2_ROLE_PILOT);
    atc = add_client(&r, n2, 1005, "EIDW_TWR", V2_ROLE_ATC);
    run_for(&r, 3 * SEC);
    T_ASSERT(p->online && atc->online);
    fly(p, 53.42, -6.27, 1000.0, 0.0); /* the controller has no position: neither sees the other */
    run_for(&r, 5 * SEC);
    T_ASSERT(!sees(p, atc) && !sees(atc, p));
    T_EQ_INT(send_text(atc, p->session, "one"), 0);
    run_for(&r, 1 * SEC);
    T_EQ_INT(p->ntexts, 1);
    T_EQ_STR(p->from_cs, "EIDW_TWR");
    T_EQ_INT(send_text(p, atc->session, "two"), 0);
    run_for(&r, 1 * SEC);
    T_EQ_INT(atc->ntexts, 1);
    T_EQ_STR(atc->from_cs, "DLH1");
    /* the controller changes its callsign */
    v2_msg_init(&m, V2_MSG_LABEL_SET);
    m.u.label_set.label = slice_cstr("EIDW_APP");
    T_EQ_INT(v2c_send(atc->c, &m), 0);
    run_for(&r, 1 * SEC);
    T_EQ_INT(send_text(atc, p->session, "three"), 0);
    run_for(&r, 1 * SEC);
    T_EQ_STR(p->from_cs, "EIDW_APP");
    /* a plan goes to every controller of the network (a third session the
     * controller had no word from yet) */
    {
        cl *q = add_client(&r, n1, 1006, "DLH3", V2_ROLE_PILOT);
        run_for(&r, 3 * SEC);
        T_ASSERT(q->online);
        T_EQ_INT(file_plan(q, "NIMAT L15"), 0);
        run_for(&r, 1 * SEC);
        T_EQ_STR(atc->fp_cs, "DLH3");
    }
    rn_free(&r);
}

static world_ent *ent_at(node *n, uint64_t session)
{
    world *w = v2srv_world(n->v);
    uint32_t i;
    for (i = 0; i < world_cap(w); i++) {
        world_ent *e = world_get(w, i);
        if (e != NULL && e->session == session)
            return e;
    }
    return NULL;
}

static cl *scope_at(rn *r, node *at, int cid, const char *label, uint8_t facility, double lat, double lon)
{
    cl *t = add_client(r, at, cid, label, V2_ROLE_ATC);
    v2_msg m;
    run_for(r, 3 * SEC);
    T_ASSERT(t->online);
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    m.u.atc_config.facility = facility;
    m.u.atc_config.range_nm = 1500;
    T_EQ_INT(v2c_send(t->c, &m), 0);
    fly(t, lat, lon, 0.0, 0.0);
    return t;
}

static void centre_at(cl *t, unsigned index, double lat, double lon)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_VIS_CENTER);
    m.u.vis_center.index = (uint8_t)index;
    m.u.vis_center.lat_e7 = (int32_t)(lat * 1e7);
    m.u.vis_center.lon_e7 = (int32_t)(lon * 1e7);
    T_EQ_INT(v2c_send(t->c, &m), 0);
}

/* How long until the pilot of e owes another precision, in ms; 60000: not
 * in a minute. */
static unsigned until_refresh(rn *r, const world_ent *e, uint32_t refresh_ms)
{
    unsigned ms;
    for (ms = 0; ms < 60000u && e->demand.refresh_ms != refresh_ms; ms += 100)
        run_for(r, 100 * MS);
    return ms;
}

/* How long until t is shown p with these lights, in ms; 60000: not in a
 * minute. */
static unsigned until_lit(rn *r, cl *t, const cl *p, uint8_t light)
{
    unsigned ms;
    for (ms = 0; ms < 60000u; ms += 100) {
        const v2c_aircraft *ac = v2c_find_session(t->c, p->session);
        if (ac != NULL && (ac->m.disc.lights & light))
            break;
        run_for(r, 100 * MS);
    }
    return ms;
}

/* A scope's rings for aircraft of another edge: what is far from it asks
 * little of the edge that has the aircraft, and so of its pilot; what is near
 * asks what it always did, as an edge without rings does for all it sees. */
static void test_scope_rings(void)
{
    rn r;
    node *n1, *n2, *n3;
    cl *p, *twr, *ctr, *obs;
    world_ent *e, *x;
    v2_pose shown;
    v2c_aircraft *ac;
    unsigned i;
    uint32_t age, oldest = 0;
    const unsigned far_view = 1u << WORLD_TIER_FAR, near_view = 1u << V2_TIER_ATC;
    T_CASE("roles: the rings of a scope on another edge");
    rn_init(&r, 71);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 2 * SEC);
    p = add_client(&r, n1, 1004, "EIN1", V2_ROLE_PILOT);
    twr = scope_at(&r, n2, 1005, "EIDW_TWR", 4, 53.42, -6.27);
    fly(p, 58.42, -6.27, 10000.0, 0.0); /* 300 nm away */
    run_for(&r, 12 * SEC);
    e = ent_at(n1, p->session);
    T_ASSERT(e != NULL && sees(twr, p));
    if (e == NULL)
        return;
    T_EQ_INT(e->demand.refresh_ms, WORLD_FAR_SWEEP_MS);
    T_EQ_INT(e->demand.pos_cm, WORLD_FAR_RES_CM / 2u);
    T_EQ_INT(e->view_want, far_view);
    T_EQ_INT(e->ext_atc_d.refresh_ms, WORLD_FAR_SWEEP_MS);
    /* It changes level: the scope has it as exactly as it may. */
    p->wobble = 1;
    run_for(&r, 20 * SEC);
    ac = v2c_find_session(twr->c, p->session);
    T_ASSERT(ac != NULL && v2c_pose(twr->c, ac, sim_node_now(twr->n), &shown) == 0);
    T_ASSERT(shown.alt > 992000 && shown.alt < 1008000);
    p->wobble = 0;
    /* It parks up there and says nothing but that it still is: it keeps
     * arriving. And what changes comes at the tower's pace. */
    for (i = 0; i < 200; i++) {
        run_for(&r, 1 * SEC);
        ac = v2c_find_session(twr->c, p->session);
        T_ASSERT(ac != NULL);
        age = ac != NULL ? v2c_network_ms(twr->c, sim_node_now(twr->n)) - ac->m.t0 : 0;
        if (i >= 60 && age > oldest)
            oldest = age;
    }
    T_ASSERT(oldest > 30000 && oldest < WORLD_FAR_SWEEP_MS + WORLD_FAR_SCAN_MS + 5000u);
    p->more_lights = V2_LIGHT_STROBE;
    T_ASSERT(until_lit(&r, twr, p, V2_LIGHT_STROBE) <= 3000);
    /* An observer on a third edge, elsewhere, has a centre there: it owes
     * that precision, and to the tower only the ceiling. */
    obs = scope_at(&r, n3, 1007, "EI_OBS", 0, -33.9, 151.2);
    centre_at(obs, 0, 58.42, -6.27);
    run_for(&r, 12 * SEC);
    T_EQ_INT(e->demand.refresh_ms, 12000);
    T_EQ_INT(e->demand.pos_cm, 10000);
    T_EQ_INT(e->demand.ceiling_mhz, 1000);
    T_EQ_INT(e->view_want, near_view | far_view);
    v2c_stop(obs->c, sim_node_now(obs->n));
    run_for(&r, 15 * SEC);
    T_EQ_INT(e->demand.refresh_ms, WORLD_FAR_SWEEP_MS);
    /* The tower's scope is moved to it: its edge asks for that at the end of
     * its round, the other passes it on in one of its own. */
    centre_at(twr, 0, 58.42, -6.27);
    T_ASSERT(until_refresh(&r, e, 1000) <= 3000);
    centre_at(twr, 0, 53.42, -6.27);
    T_ASSERT(until_refresh(&r, e, WORLD_FAR_SWEEP_MS) <= 2u * WORLD_HOLD_MS + 3000u); /* each of the two holds it */
    /* It is put near the tower. */
    fly(p, 53.92, -6.27, 3000.0, 0.0);
    run_for(&r, 5 * SEC);
    T_EQ_INT(e->demand.refresh_ms, 1000);
    T_EQ_INT(e->demand.pos_cm, 1000);
    T_EQ_INT(e->view_want, near_view);
    x = ent_at(n2, p->session);
    T_ASSERT(x != NULL && x->view_want == near_view);
    /* And away again: 5 s later the pilot need not say so much. */
    fly(p, 58.42, -6.27, 10000.0, 0.0);
    run_for(&r, 12 * SEC);
    T_EQ_INT(e->demand.refresh_ms, WORLD_FAR_SWEEP_MS);
    /* An edge that knows no rings has it near at any distance. Its demand is
     * met, and the tower's view stays one of its own. */
    ctr = scope_at(&r, n3, 1006, "EISN_APP", 5, 68.42, -6.27);
    run_for(&r, 12 * SEC);
    T_ASSERT(sees(ctr, p));
    x = ent_at(n3, ctr->session);
    T_ASSERT(x != NULL);
    if (x == NULL)
        return;
    x->scope.near_cm = 0;
    run_for(&r, 5 * SEC);
    x = ent_at(n3, p->session);
    T_ASSERT(x != NULL && (x->view_want & near_view)); /* the other for the tower, which it knows too */
    T_EQ_INT(e->demand.refresh_ms, 5000);
    T_EQ_INT(e->demand.pos_cm, 5000);
    T_EQ_INT(e->demand.ceiling_mhz, 1000); /* the tower's: its changes come as fast */
    T_EQ_INT(e->view_want, near_view | far_view);
    /* The edges with the scopes go: nobody is owed anything after a while. */
    v2c_stop(ctr->c, sim_node_now(ctr->n));
    v2c_stop(twr->c, sim_node_now(twr->n));
    run_for(&r, 15 * SEC);
    T_EQ_INT(e->view_want, 0);
    rn_free(&r);
}

static cl *pilot(rn *r, node *at, int cid, const char *label, double lat, double lon, uint32_t khz);

/* How long until t has a state of p, in ms; 60000: not in a minute. */
static unsigned until_shown(rn *r, cl *t, cl *p)
{
    unsigned ms;
    v2_pose q;
    for (ms = 0; ms < 60000u; ms += 100) {
        const v2c_aircraft *ac = v2c_find_session(t->c, p->session);
        if (ac != NULL && v2c_pose(t->c, ac, sim_node_now(t->n), &q) == 0)
            break;
        run_for(r, 100 * MS);
    }
    return ms;
}

/* An edge asks the others for the aircraft around each centre of a scope,
 * not only around its position: a traffic map that is dragged to the other
 * side of the ocean, a controller with secondary centres. */
static void test_vis_centres(void)
{
    rn r;
    node *n1, *n2;
    cl *p, *q, *far_up, *map;
    v2_msg m;
    unsigned ms;
    T_CASE("roles: a scope's visibility centres show the aircraft of other edges");
    rn_init(&r, 72);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    p = pilot(&r, n1, 1004, "EIN1", 53.42, -6.27, 122800);
    q = pilot(&r, n1, 1006, "QFA1", -33.9, 151.2, 122800);
    map = scope_at(&r, n2, 1005, "EIDW_APP", 5, 40.0, -70.0);
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    m.u.atc_config.facility = 5;
    m.u.atc_config.range_nm = 200;
    T_EQ_INT(v2c_send(map->c, &m), 0);
    run_for(&r, 15 * SEC);
    T_ASSERT(!sees(map, p) && !sees(map, q));
    centre_at(map, 0, 53.42, -6.27);
    ms = until_shown(&r, map, p);
    T_ASSERT(ms <= 4000);
    T_ASSERT(!sees(map, q));
    centre_at(map, 1, -33.9, 151.2);
    ms = until_shown(&r, map, q);
    T_ASSERT(ms <= 4000);
    run_for(&r, 20 * SEC);
    T_ASSERT(sees(map, p) && sees(map, q));
    /* Away from the one: it goes, the other stays. */
    centre_at(map, 0, 40.0, -70.0);
    run_for(&r, 20 * SEC);
    T_ASSERT(!sees(map, p) && sees(map, q));
    /* A wide scope in the north: its circle is widest, in degrees, nearer
     * the pole than its centre. This one is 1,480 nm away. */
    far_up = pilot(&r, n1, 1007, "ICE1", 80.42, 73.9, 122800);
    centre_at(map, 1, 68.42, -6.27);
    m.u.atc_config.range_nm = 1500;
    T_EQ_INT(v2c_send(map->c, &m), 0);
    T_ASSERT(until_shown(&r, map, far_up) <= 4000);
    /* It flies out of that range. For a tenth of it more it is kept, and so
     * its edge has to go on sending it. */
    fly(far_up, 68.42 - 1490.0 / 60.0, -6.27, 10000.0, 0.0);
    run_for(&r, 5 * SEC);
    T_ASSERT(sees(map, far_up));
    fly(far_up, 68.42 - 1640.0 / 60.0, -6.27, 10000.0, 0.0);
    run_for(&r, 30 * SEC);
    T_ASSERT(sees(map, far_up));
    far_up->more_lights = V2_LIGHT_STROBE;
    T_ASSERT(until_lit(&r, map, far_up, V2_LIGHT_STROBE) <= 12000);
    rn_free(&r);
}

/* What t shows for a session: pressure altitude minus altitude, rounded;
 * -99999 if not in view. */
static int shown_pdelta(cl *t, uint64_t session)
{
    const v2c_aircraft *a = v2c_find_session(t->c, session);
    double d;
    if (a == NULL)
        return -99999;
    d = v2c_pdelta_at(&a->pdelta, v2c_network_ms(t->c, sim_node_now(t->n)));
    return (int)(d < 0 ? d - 0.5 : d + 0.5);
}

/* The terrain t shows below a session, rounded; 99999 for none. */
static int shown_ground(cl *t, uint64_t session)
{
    const v2c_aircraft *a = v2c_find_session(t->c, session);
    double ft;
    if (a == NULL)
        return -99999;
    if (!v2c_ground_at(&a->ground, v2c_network_ms(t->c, sim_node_now(t->n)), &ft))
        return 99999;
    return (int)(ft < 0 ? ft - 0.5 : ft + 0.5);
}

static void set_ground(cl *t, double ft) { v2c_set_ground(t->c, 1, ft, ft + 8, sim_node_now(t->n)); }

static void test_pressure(void)
{
    rn r;
    node *n1, *n2;
    cl *a, *b, *late;
    uint64_t bs;
    T_CASE("roles: pressure altitude and terrain across edges, for newcomers and after a move to another edge");
    rn_init(&r, 18);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    a = add_client(&r, n1, 1004, "DLH1", V2_ROLE_PILOT);
    b = add_client(&r, n2, 1005, "DLH2", V2_ROLE_PILOT);
    v2c_set_pressure_delta(b->c, 359, sim_node_now(b->n));
    set_ground(b, 0);
    run_for(&r, 3 * SEC);
    T_ASSERT(a->online && b->online);
    fly(a, 53.42, -6.27, 1000.0, 0.0);
    fly(b, 53.44, -6.27, 1000.0, 0.0);
    run_for(&r, 12 * SEC);
    T_EQ_INT(shown_pdelta(a, b->session), 359); /* with the binding */
    T_EQ_INT(shown_ground(a, b->session), 0);
    T_EQ_INT(shown_ground(b, a->session), 99999); /* never gave one */
    v2c_set_pressure_delta(b->c, -540, sim_node_now(b->n));
    run_for(&r, 12 * SEC);
    T_EQ_INT(shown_pdelta(a, b->session), -540); /* a change */
    T_EQ_INT(shown_ground(a, b->session), 0);
    set_ground(b, -11);
    run_for(&r, 5 * SEC);
    T_EQ_INT(shown_ground(a, b->session), -11);
    T_EQ_INT(shown_pdelta(a, b->session), -540);
    v2c_set_ground(b->c, 0, 0, 0, sim_node_now(b->n));
    run_for(&r, 5 * SEC);
    T_EQ_INT(shown_ground(a, b->session), 99999);
    set_ground(b, 242);
    late = add_client(&r, n1, 1006, "DLH3", V2_ROLE_PILOT);
    run_for(&r, 3 * SEC);
    fly(late, 53.40, -6.27, 1000.0, 0.0);
    run_for(&r, 5 * SEC);
    T_EQ_INT(shown_pdelta(late, b->session), -540);
    T_EQ_INT(shown_ground(late, b->session), 242);
    /* its edge drains: it resumes on the other one */
    bs = b->session;
    ctl_drain(n2->c);
    run_for(&r, 15 * SEC);
    T_EQ_INT(b->resumed, 1);
    T_EQ_INT((long long)b->session, (long long)bs);
    T_EQ_INT(shown_pdelta(a, bs), -540);
    T_EQ_INT(shown_pdelta(late, bs), -540);
    T_EQ_INT(shown_ground(a, bs), 242);
    T_EQ_INT(shown_ground(late, bs), 242);
    rn_free(&r);
}

/* What t sees of a session's lights, configuration and flaps. */
static long long shown_config(cl *t, uint64_t session)
{
    const v2c_aircraft *a = v2c_find_session(t->c, session);
    if (a == NULL || !a->have_state)
        return -1;
    return (long long)a->m.disc.lights << 16 | (long long)a->m.disc.config << 8 | (long long)a->m.disc.flaps;
}

/* The aircraft configuration is part of STATE: it crosses edges as is. */
static void test_config(void)
{
    rn r;
    node *n1, *n2;
    cl *a, *b, *late;
    uint64_t bs;
    const long long landing = (long long)(V2_LIGHT_NAV | V2_LIGHT_LANDING) << 16 | (long long)V2_CFG_GEAR_DOWN << 8 | 30;
    T_CASE("roles: lights, gear and flaps for whoever sees the aircraft, on any edge");
    rn_init(&r, 47);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    a = add_client(&r, n1, 1004, "DLH1", V2_ROLE_PILOT);
    b = add_client(&r, n2, 1005, "DLH2", V2_ROLE_PILOT);
    run_for(&r, 3 * SEC);
    fly(a, 53.42, -6.27, 1000.0, 0.0);
    fly(b, 53.44, -6.27, 1000.0, 0.0);
    run_for(&r, 5 * SEC);
    T_EQ_INT(shown_config(a, b->session), (long long)V2_LIGHT_NAV << 16);
    b->more_lights = V2_LIGHT_LANDING;
    b->config = V2_CFG_GEAR_DOWN;
    b->flaps = 30;
    run_for(&r, 1 * SEC);
    T_EQ_INT(shown_config(a, b->session), landing);
    late = add_client(&r, n1, 1006, "DLH3", V2_ROLE_PILOT);
    run_for(&r, 3 * SEC);
    fly(late, 53.40, -6.27, 1000.0, 0.0);
    run_for(&r, 5 * SEC);
    T_EQ_INT(shown_config(late, b->session), landing);
    bs = b->session;
    ctl_drain(n2->c);
    run_for(&r, 15 * SEC);
    T_EQ_INT(b->resumed, 1);
    T_EQ_INT((long long)b->session, (long long)bs);
    T_EQ_INT(shown_config(a, bs), landing);
    b->config = 0;
    run_for(&r, 1 * SEC);
    T_EQ_INT(shown_config(late, bs), (long long)(V2_LIGHT_NAV | V2_LIGHT_LANDING) << 16 | 30);
    rn_free(&r);
}

static void query_server(cl *t, uint8_t kind, uint64_t target)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_QUERY);
    m.u.query.to.kind = V2_DEST_SERVER;
    m.u.query.kind = kind;
    m.u.query.target = target;
    T_EQ_INT(v2c_send(t->c, &m), 0);
}

static void test_device_and_queries(void)
{
    rn r;
    node *n1, *n2;
    cl *a, *b, *atc;
    uint8_t seed[32], dev[64];
    T_CASE("roles: device keys and server queries for clients on an edge");
    rn_init(&r, 3);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    memset(seed, 0x5a, sizeof seed);
    ed25519_keypair(dev + 32, dev, seed); /* secret: seed || public key */
    /* register a device key on the edge: the core's store keeps it */
    a = add_client_dev(&r, n2, 1004, "DLH1", V2_ROLE_PILOT, 1, dev);
    atc = add_client(&r, n1, 1005, "EDDF_TWR", V2_ROLE_ATC);
    run_for(&r, 3 * SEC);
    T_ASSERT(a->online && atc->online);
    T_EQ_INT(a->devkey_rc, V2_EC_OK);
    /* and log in with it alone, on the edge */
    b = add_client_dev(&r, n2, 1004, "DLH2", V2_ROLE_PILOT, 2, dev);
    run_for(&r, 3 * SEC);
    T_EQ_INT(b->online, 1);
    T_EQ_INT(b->failed, 0);
    /* a key the core does not know is refused */
    {
        uint8_t other[64];
        cl *c;
        memset(seed, 0x33, sizeof seed);
        ed25519_keypair(other + 32, other, seed);
        c = add_client_dev(&r, n2, 1006, "DLH3", V2_ROLE_PILOT, 2, other);
        run_for(&r, 3 * SEC);
        T_EQ_INT(c->online, 0);
    }
    /* An edge learns the language of an account from the core, for a password
     * and for a device key. */
    {
        cl *c = add_client(&r, n2, 1777, "EIN1", V2_ROLE_PILOT), *d;
        T_EQ_INT(store_language_set(r.db, 1004, text_langs[TEXT_LANGS - 1].tag), 0);
        d = add_client_dev(&r, n2, 1004, "EIN2", V2_ROLE_PILOT, 2, dev);
        run_for(&r, 3 * SEC);
        T_ASSERT(c->online && d->online);
        amend_other(c);
        amend_other(d);
        amend_other(b); /* online since before the choice */
        run_for(&r, 1 * SEC);
        T_EQ_STR(c->error_text, TL(TEXT_LANGS - 1, server_v2_error_amend_controller));
        T_EQ_STR(d->error_text, TL(TEXT_LANGS - 1, server_v2_error_amend_controller));
        T_EQ_STR(b->error_text, TL(TEXT_ENGLISH, server_v2_error_amend_controller));
    }
    /* IP and ATC queries from a pilot on the edge, about a controller on
     * another edge it sees */
    fly(b, 50.03, 8.57, 3000.0, 0.0);
    fly(atc, 50.03, 8.57, 0.0, 0.0);
    run_for(&r, 6 * SEC);
    T_ASSERT(sees(b, atc));
    query_server(b, V2_Q_IP, 0);
    run_for(&r, 1 * SEC);
    T_EQ_INT(b->nreplies, 1);
    T_EQ_INT(b->reply_kind, V2_Q_IP);
    T_EQ_INT(strcmp(b->reply_arg, "10.0.1.3"), 0); /* the third client of the run */
    query_server(b, V2_Q_ATC, atc->session);
    run_for(&r, 1 * SEC);
    T_EQ_INT(b->nreplies, 2);
    T_EQ_INT(b->reply_kind, V2_Q_ATC);
    T_EQ_INT(strcmp(b->reply_arg, "Y"), 0);
    query_server(b, V2_Q_ATC, a->session); /* a pilot */
    run_for(&r, 1 * SEC);
    T_EQ_INT(b->nreplies, 3);
    T_EQ_INT(strcmp(b->reply_arg, "N"), 0);
    rn_free(&r);
}

/* Peer to peer between two pilots on different edges: the core issues the
 * ticket, each edge verifies it and releases its own party's addresses. */
static int peer_path(const cl *t, uint64_t session)
{
    v2c_peer_info pi[16];
    size_t i, n = v2c_peers(t->c, pi, 16);
    for (i = 0; i < n; i++)
        if (pi[i].session == session)
            return pi[i].path;
    return -1;
}

static void test_p2p(void)
{
    rn r;
    node *core, *n2, *n3;
    cl *a, *b;
    uint8_t seed[32], da[64], db[64];
    v2c_stats sa, sb0, sb1;
    v2srv_stats st2, st3;
    T_CASE("roles: peer to peer across edges (ticket from the core, rendezvous at each edge)");
    rn_init(&r, 11);
    core = add_node(&r, NK_CORE, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 2 * SEC);
    memset(seed, 0x41, sizeof seed);
    ed25519_keypair(da + 32, da, seed);
    memset(seed, 0x42, sizeof seed);
    ed25519_keypair(db + 32, db, seed);
    g_p2p_mode = V2_P2P_NEARBY;
    a = add_client_dev(&r, n2, 1010, "P2PA", V2_ROLE_PILOT, 1, da);
    b = add_client_dev(&r, n3, 1011, "P2PB", V2_ROLE_PILOT, 1, db);
    g_p2p_mode = V2_P2P_OFF;
    run_for(&r, 3 * SEC);
    T_ASSERT(a->online && b->online);
    T_EQ_INT(a->devkey_rc, V2_EC_OK);
    T_EQ_INT(b->devkey_rc, V2_EC_OK);
    fly(a, 50.0, 8.0, 3000.0, 0.0);
    fly(b, 50.0 + 0.5 / 60.0, 8.0, 3000.0, 0.0);
    a->wobble = b->wobble = 1; /* the model changes all the time: states flow */
    run_for(&r, 12 * SEC);
    T_ASSERT(sees(a, b) && sees(b, a));
    T_EQ_INT(peer_path(a, b->session), V2_PATH_DIRECT);
    T_EQ_INT(peer_path(b, a->session), V2_PATH_DIRECT);
    v2c_get_stats(a->c, &sa);
    v2c_get_stats(b->c, &sb0);
    T_ASSERT(sa.p2p_tickets >= 1 && sb0.p2p_tickets >= 1);
    v2srv_get_stats(n2->v, &st2);
    v2srv_get_stats(n3->v, &st3);
    T_ASSERT(st2.p2p_rendezvous >= 1 && st3.p2p_rendezvous >= 1); /* each edge released its own party's */
    T_EQ_INT((long long)stats_of(core).p2p_issued, 1);              /* the core issued it */
    run_for(&r, 3 * SEC);
    v2c_get_stats(b->c, &sb1);
    if (verbose())
    {
        v2c_stats sa1;
        v2c_get_stats(a->c, &sa1);
        fprintf(stderr, "  p2p: B got %llu states of A directly in 3 s; A tx %llu, B rejected %llu, A direct %llu relayed %llu, path %d\n",
                sb1.p2p_states_rx - sb0.p2p_states_rx, sa1.p2p_states_tx, sb1.p2p_rejected, sa1.p2p_direct, sa1.p2p_relayed, peer_path(a, b->session));
    }
    T_ASSERT(sb1.p2p_states_rx > sb0.p2p_states_rx + 10u); /* A's state arrives directly */
    /* C (on A's edge) pairs with B too; then B flies away: out of range,
     * both edges end their tickets and every client hears */
    {
        uint8_t dc[64];
        cl *c;
        memset(seed, 0x43, sizeof seed);
        ed25519_keypair(dc + 32, dc, seed);
        g_p2p_mode = V2_P2P_NEARBY;
        c = add_client_dev(&r, n2, 1012, "P2PC", V2_ROLE_PILOT, 1, dc);
        g_p2p_mode = V2_P2P_OFF;
        run_for(&r, 2 * SEC);
        fly(c, 50.0 + 1.0 / 60.0, 8.0, 3000.0, 0.0);
        c->wobble = 1;
        run_for(&r, 12 * SEC);
        T_EQ_INT(peer_path(c, b->session), V2_PATH_DIRECT);
        T_EQ_INT(peer_path(b, c->session), V2_PATH_DIRECT);
        /* A logs off: B's ticket with A ends, the one with C stays */
        v2c_stop(a->c, sim_node_now(a->n));
        run_for(&r, 1 * SEC);
        a->n->ep = NULL;
        v2c_free(a->c);
        a->c = NULL;
        run_for(&r, 5 * SEC);
        T_EQ_INT(peer_path(b, a->session), -1);
        T_EQ_INT(peer_path(b, c->session), V2_PATH_DIRECT);
        fly(b, 50.0 + 0.5 / 60.0, 8.0, 3000.0, -250.0);
        run_for(&r, 60 * SEC);
        T_EQ_INT(peer_path(b, c->session), -1);
        T_EQ_INT(peer_path(c, b->session), -1);
        v2srv_get_stats(n2->v, &st2);
        v2srv_get_stats(n3->v, &st3);
        T_EQ_INT((long long)st2.p2p_tickets, 0);
        T_EQ_INT((long long)st3.p2p_tickets, 0);
    }
    rn_free(&r);
}

static void test_sectors(void)
{
    rn r;
    node *n1, *n2;
    cl *x, *y;
    T_CASE("roles: one sector owner across edges");
    rn_init(&r, 2);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    x = add_client(&r, n1, 1005, "EDDF_TWR", V2_ROLE_ATC);
    y = add_client(&r, n2, 1006, "EDDF_TWR", V2_ROLE_ATC);
    run_for(&r, 3 * SEC);
    T_ASSERT(x->online && y->online);
    fly(x, 50.03, 8.57, 0.0, 0.0);
    fly(y, 50.03, 8.57, 0.0, 0.0);
    claim(x, "EDDF_TWR");
    run_for(&r, 1 * SEC);
    claim(y, "EDDF_TWR");
    run_for(&r, 2 * SEC);
    T_EQ_INT(x->nsector, 1);
    T_EQ_INT(x->sector_res[0], V2_SECTOR_GRANTED);
    T_EQ_INT(y->nsector, 1);
    T_EQ_INT(y->sector_res[0], V2_SECTOR_DENIED);
    T_EQ_INT((long long)y->sector_owner[0], (long long)x->session);
    rn_free(&r);
}

/* The all-in-one server has a core and an edge of its own, which stop with its
 * ticks. That must not end their leases, and an edge that comes keeps it awake. */
static void test_rest(void)
{
    rn r;
    node *n1, *n2;
    cl *x, *y, *z;
    uint64_t n;
    const uint64_t hour = 3600 * (uint64_t)SEC;
    T_CASE("roles: an all-in-one server sleeps with nobody there, and its own edge is as before after it");
    rn_init(&r, 12);
    g_next_rest = 1;
    n1 = add_node(&r, NK_AIO, 1, NULL);
    g_next_rest = 0;
    run_for(&r, 10 * SEC);
    T_EQ_INT(v2srv_resting(n1->v), 1);
    n = v2srv_tick_last(n1->v);
    run_for(&r, hour / 2);
    T_EQ_INT(v2srv_tick_last(n1->v), n);
    run_for(&r, 9 * hour);
    x = add_client(&r, n1, 1005, "EDDF_TWR", V2_ROLE_ATC);
    run_for(&r, 3 * SEC);
    T_EQ_INT(x->online, 1);
    fly(x, 50.03, 8.57, 0.0, 0.0);
    claim(x, "EDDF_TWR");
    run_for(&r, 2 * SEC);
    T_EQ_INT(x->nsector, 1);
    T_EQ_INT(x->sector_res[0], V2_SECTOR_GRANTED);
    run_for(&r, 60 * SEC);
    T_EQ_INT(v2srv_resting(n1->v), 0);
    x->n->ep = NULL; /* gone without a word: the sector is held for them, and runs out in the sleep */
    v2c_free(x->c);
    x->c = NULL;
    run_for(&r, 300 * SEC);
    T_EQ_INT(v2srv_resting(n1->v), 1);
    run_for(&r, hour);
    y = add_client(&r, n1, 1006, "EDDF_TWR", V2_ROLE_ATC);
    run_for(&r, 3 * SEC);
    T_EQ_INT(y->online, 1);
    fly(y, 50.03, 8.57, 0.0, 0.0);
    claim(y, "EDDF_TWR");
    run_for(&r, 2 * SEC);
    T_EQ_INT(y->nsector, 1);
    T_EQ_INT(y->sector_res[0], V2_SECTOR_GRANTED);
    y->n->ep = NULL;
    v2c_free(y->c);
    y->c = NULL;
    run_for(&r, 300 * SEC);
    T_EQ_INT(v2srv_resting(n1->v), 1);

    T_CASE("roles: an edge that comes wakes it, is served, and keeps it awake");
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 5 * SEC);
    T_EQ_INT(v2srv_resting(n1->v), 0);
    T_EQ_INT(stats_of(n1).edges_alive, 2);
    z = add_client(&r, n2, 1007, "DLH1", V2_ROLE_PILOT);
    run_for(&r, 5 * SEC);
    T_EQ_INT(z->online, 1);
    run_for(&r, 120 * SEC);
    T_EQ_INT(v2srv_resting(n1->v), 0);

    T_CASE("roles: when it is gone the server deals with what it left, and sleeps again");
    z->n->ep = NULL;
    v2c_free(z->c);
    z->c = NULL;
    node_crash(n2);
    run_for(&r, 3 * SEC);
    T_EQ_INT(v2srv_resting(n1->v), 0);
    run_for(&r, 600 * SEC);
    T_EQ_INT(v2srv_resting(n1->v), 1);
    T_EQ_INT(stats_of(n1).edges_alive, 1);
    rn_free(&r);
}

static void test_failover(void)
{
    rn r;
    node *n1, *n2, *n3;
    cl *a, *b, *t;
    uint64_t bs, crash_at;
    long long term;
    T_CASE("roles: an edge dies, its clients resume on another edge");
    rn_init(&r, 3);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 2 * SEC);
    a = add_client(&r, n1, 1004, "DLH1", V2_ROLE_PILOT);
    b = add_client(&r, n2, 1005, "DLH2", V2_ROLE_PILOT);
    t = add_client(&r, n2, 1006, "EDDF_TWR", V2_ROLE_ATC);
    run_for(&r, 3 * SEC);
    fly(a, 50.00, 8.00, 3000.0, 100.0);
    fly(b, 50.10, 8.00, 3000.0, 100.0);
    fly(t, 50.03, 8.57, 0.0, 0.0);
    claim(t, "EDDF_TWR");
    run_for(&r, 8 * SEC);
    T_ASSERT(sees(a, b));
    T_EQ_INT(t->sector_res[0], V2_SECTOR_GRANTED);
    term = t->sector_term[0];
    T_ASSERT(b->edge_lists >= 1);
    bs = b->session;
    {
        int i; /* a WAN's delay, so the failover's handshake takes time */
        for (i = 0; i < r.nn; i++)
            r.n[i].sn->out.delay_us = 20 * MS;
        for (i = 0; i < r.nc; i++)
            r.c[i].n->out.delay_us = 20 * MS;
    }
    run_for(&r, 1 * SEC);
    crash_at = r.sm.now;
    node_crash(n2);
    {
        /* Through the failover b's network time holds, and so does where it
         * shows a. Its new connection starts without a time sample, and its
         * own clock is days from network time (Unix-anchored): stamped or
         * evaluated with that, a state is minutes off (the model's 5-minute
         * horizon) or frozen. */
        uint64_t end = r.sm.now + 10 * SEC;
        int64_t worst_ms = 0;
        uint32_t worst_cm = 0;
        int shown = 0;
        while (r.sm.now < end) {
            int64_t want = ((int64_t)node_clock(n1) + v2srv_net_offset_us(n1->v)) / 1000;
            int64_t d = (int64_t)(int32_t)(v2c_network_ms(b->c, sim_node_now(b->n)) - (uint32_t)want);
            v2c_aircraft *ac = v2c_find_session(b->c, a->session);
            v2_pose p;
            if (d < 0)
                d = -d;
            if (d > worst_ms)
                worst_ms = d;
            if (ac != NULL && v2c_pose(b->c, ac, sim_node_now(b->n), &p) == 0) {
                v2_motion tm;
                v2_pose tp;
                uint32_t e;
                truth_at(a, sim_node_now(a->n), &tm);
                v2_pose_of(&tm, &tp);
                e = v2_dist_cm(&p, &tp, 1);
                if (e > worst_cm)
                    worst_cm = e;
                shown++;
            }
            run_for(&r, 5 * MS);
        }
        if (verbose())
            fprintf(stderr, "roles: failover: network time within %lld ms, a shown within %u cm (%d samples)\n",
                    (long long)worst_ms, (unsigned)worst_cm, shown);
        T_ASSERT(worst_ms < 50);
        T_ASSERT(shown > 1000);
        T_ASSERT(worst_cm < 5000); /* a straight flight: the model keeps it to metres */
    }
    T_ASSERT(v2c_online(b->c));
    T_EQ_INT((long long)b->session, (long long)bs); /* same session */
    T_EQ_INT(b->resumed, 1);
    T_ASSERT(b->online_at - crash_at < 5 * SEC);
    if (verbose())
        fprintf(stderr, "roles: resumed %.2f s after the edge died\n", (double)(b->online_at - crash_at) / 1e6);
    T_EQ_INT(t->resumed, 1);
    T_EQ_INT(t->sector_res[t->nsector - 1], V2_SECTOR_GRANTED); /* kept its sector */
    T_EQ_INT(t->sector_term[t->nsector - 1], term);
    run_for(&r, 3 * SEC);
    T_ASSERT(sees(a, b)); /* the same session, now from its new edge */
    T_EQ_INT(send_text(a, bs, "still there?"), 0);
    run_for(&r, 1 * SEC);
    T_EQ_INT(b->ntexts, 1);
    {
        ctl_stats st = stats_of(n1);
        T_EQ_INT((long long)st.edges_alive, 2);
        T_ASSERT(st.moved >= 2);
    }
    (void)n3;
    rn_free(&r);
}

/* A client that comes to an edge with a token of someone's. */
static cl *come_with(rn *r, node *at, int cid, const char *label, const v2c_resume *tok)
{
    v2c_resume x = *tok;
    cl *t;
    x.server.addr = at->addr;
    memcpy(x.server.pub, at->key.pub, 32);
    g_resume = &x;
    t = add_client(r, at, cid, label, V2_ROLE_PILOT);
    g_resume = NULL;
    run_for(r, 4 * SEC);
    return t;
}

static void test_killed(void)
{
    rn r;
    node *n1, *n2, *n3, *n4;
    cl *a, *b, *c, *x;
    v2c_resume ta, tb, tc;
    T_CASE("roles: a killed session's tokens are good for nothing on any edge");
    rn_init(&r, 6);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 2 * SEC);
    a = add_client(&r, n2, 1004, "DLH1", V2_ROLE_PILOT);
    b = add_client(&r, n2, 1005, "DLH2", V2_ROLE_PILOT);
    c = add_client(&r, n2, 1006, "DLH3", V2_ROLE_PILOT);
    run_for(&r, 3 * SEC);
    T_EQ_INT(v2c_resume_get(a->c, sim_node_now(a->n), fake_unix(&r) / 1000, &ta), 0);
    T_EQ_INT(v2c_resume_get(b->c, sim_node_now(b->n), fake_unix(&r) / 1000, &tb), 0);
    T_EQ_INT(v2c_resume_get(c->c, sim_node_now(c->n), fake_unix(&r) / 1000, &tc), 0);

    /* From the core's website, at another edge. */
    T_EQ_INT(v2srv_kick(n1->v, a->session, "Account changed"), 0);
    run_for(&r, 1 * SEC);
    T_ASSERT(!v2c_online(a->c));
    x = come_with(&r, n3, 1004, "DLH1", &ta);
    T_EQ_INT(x->resumed, 0);
    T_ASSERT(x->online && x->session != a->session); /* with the password, as a new one */
    x = come_with(&r, n1, 1004, "DLH1", &ta); /* nor at the core's own */
    T_EQ_INT(x->resumed, 0);

    /* While the core is away: known everywhere once it is back, also at an
     * edge that comes later. */
    node_crash(n1);
    run_for(&r, 1 * SEC);
    T_EQ_INT(v2srv_kick(n2->v, b->session, "Account changed"), 0);
    run_for(&r, 1 * SEC);
    node_restart(n1);
    run_for(&r, 8 * SEC);
    x = come_with(&r, n3, 1005, "DLH2", &tb);
    T_EQ_INT(x->resumed, 0);
    n4 = add_node(&r, NK_EDGE, 4, NULL);
    run_for(&r, 5 * SEC);
    x = come_with(&r, n4, 1005, "DLH2", &tb);
    T_EQ_INT(x->resumed, 0);

    /* One that was not killed goes where it likes. */
    c->n->out.down = 1;
    x = come_with(&r, n3, 1006, "DLH3", &tc);
    T_EQ_INT(x->resumed, 1);
    T_EQ_INT((long long)x->session, (long long)c->session);
    rn_free(&r);
}

static void test_drain(void)
{
    rn r;
    node *n1, *n2;
    cl *b;
    uint64_t bs, at;
    T_CASE("roles: a draining edge moves its clients without a gap");
    rn_init(&r, 4);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    b = add_client(&r, n2, 1005, "DLH2", V2_ROLE_PILOT);
    run_for(&r, 3 * SEC);
    fly(b, 50.10, 8.00, 3000.0, 100.0);
    run_for(&r, 2 * SEC);
    bs = b->session;
    at = r.sm.now;
    ctl_drain(n2->c);
    run_for(&r, 3 * SEC);
    T_EQ_INT((long long)b->session, (long long)bs);
    T_EQ_INT(b->resumed, 1);
    T_ASSERT(b->online_at - at < 1500 * MS); /* well before a silence failover (3 s) */
    {
        v2srv_stats st;
        v2srv_get_stats(n1->v, &st);
        T_EQ_INT((long long)st.sessions, 1);
    }
    rn_free(&r);
}

static void test_core_busy(void)
{
    rn r;
    node *n1, *n2;
    cl *a, *b;
    ctl_stats st;
    T_CASE("roles: the core answers forwarded logins busy while its password-check gate sheds; clients retry");
    rn_init(&r, 21);
    r.gate = jobgate_new(NULL, 8, 256);
    T_ASSERT(r.gate != NULL);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    T_EQ_INT(stats_of(n2).registered, 1);
    jobgate_set_shed(r.gate, 1);
    a = add_client(&r, n1, 1004, "BSY1", V2_ROLE_PILOT); /* on the core's own edge */
    b = add_client(&r, n2, 1005, "BSY2", V2_ROLE_PILOT); /* forwarded to the core */
    run_for(&r, 3 * SEC);
    T_EQ_INT(a->online, 0);
    T_EQ_INT(b->online, 0);
    T_EQ_INT(a->failed + b->failed, 0);
    st = stats_of(n1);
    T_ASSERT(st.auth_busy >= 1);
    jobgate_set_shed(r.gate, 0);
    run_for(&r, 20 * SEC);
    T_EQ_INT(a->online, 1);
    T_EQ_INT(b->online, 1);
    T_EQ_INT(a->failed + b->failed, 0);
    rn_free(&r);
    jobgate_free(r.gate);
}

static unsigned long long busy_retries(const cl *t)
{
    v2c_stats cs;
    v2c_get_stats(t->c, &cs);
    return cs.busy_retries;
}

static void test_stop_waiting(void)
{
    rn r;
    node *n1, *n2;
    cl *a, *b;
    int i, waited = 0;
    T_CASE("roles: an edge that stops answers the logins that still wait for the core");
    rn_init(&r, 22);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    T_EQ_INT(stats_of(n2).registered, 1);
    node_crash(n1);
    a = add_client(&r, n2, 1004, "WAIT1", V2_ROLE_PILOT);
    b = add_client(&r, n2, 1005, "WAIT2", V2_ROLE_PILOT);
    for (i = 0; i < 40 && !waited; i++) {
        run_for(&r, 50 * MS);
        waited = n2->v->auth_inflight == 2;
    }
    T_ASSERT(waited);
    T_EQ_INT(a->online + b->online, 0);
    ctl_stop(n2->c);
    T_EQ_INT((long long)n2->v->auth_inflight, 0); /* or v2srv_stop would leave them behind */
    T_EQ_INT((long long)stats_of(n2).pending, 0);
    rn_free(&r); /* its second ctl_stop does nothing */
}

/* The simulation, and the threads of its gate beside it. */
static void run_both(rn *r, busy_gate *b, uint64_t us)
{
    uint64_t end = r->sm.now + us;
    while (r->sm.now < end) {
        run_for(r, 5 * MS);
        busy_pump(b);
    }
}

#define RUN_UNTIL(r, b, cond)                                \
    do {                                                     \
        int i_;                                              \
        for (i_ = 0; i_ < 4000 && !(cond); i_++)             \
            run_both(r, b, 5 * MS);                          \
        T_ASSERT(cond);                                      \
    } while (0)

static cl *client_with(rn *r, node *n, int cid, const char *secret, const char *label)
{
    cl *c;
    g_secret = secret;
    c = add_client(r, n, cid, label, V2_ROLE_PILOT);
    g_secret = "pw";
    return c;
}

/* How many attempts at the account the core would still look at from there. */
static int account_left(rn *r, int cid, const char *ip)
{
    return tries_left(r->guard, PWG_LANE_NONE, cid, ip, (long long)(r->sm.now / 1000u));
}

static void test_core_checks(void)
{
    static const struct { const char *secret; int code, checks; } KIND[] = {
        {"wrong", V2_EC_AUTH_FAILED, 1},
        {"token", V2_EC_AUTH_FAILED, 0},
        {"first", 0, 1},
        {"pw", 0, 0},
    };
    rn r;
    node *n1, *n2;
    cl *a, *b;
    busy_gate bg;
    busy_other other[8];
    size_t i;
    int n;

    T_CASE("roles: a login that an edge forwards is checked as one at the core itself");
    rn_init(&r, 41);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    for (i = 0; i < 2u * sizeof KIND / sizeof KIND[0]; i++) {
        size_t k = i / 2u;
        n = r.checks;
        a = client_with(&r, i % 2u ? n1 : n2, 1004, KIND[k].secret, "KND1");
        run_for(&r, 1 * SEC);
        T_EQ_INT(a->fail_code, KIND[k].code);
        T_EQ_INT(a->failed, KIND[k].code != 0);
        T_EQ_INT(a->online, KIND[k].code == 0);
        T_EQ_INT(r.checks - n, KIND[k].checks);
        v2c_stop(a->c, sim_node_now(a->n));
        run_for(&r, 1 * SEC);
    }
    rn_free(&r);

    T_CASE("roles: at a core whose checks are full, an edge's client who needs none is online at once");
    busy_open(&bg, 0);
    rn_init(&r, 42);
    r.gate = bg.g;
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_both(&r, &bg, 2 * SEC);
    a = client_with(&r, n2, 1004, "wrong", "WTS1");
    b = client_with(&r, n2, 1005, "pw", "WTS2");
    RUN_UNTIL(&r, &bg, b->online && stats_of(n1).auth_busy >= 1);
    T_EQ_INT(a->failed, 0); /* it was told "busy", and tries again */
    T_EQ_INT(r.checks, 0);
    busy_end(&bg);
    RUN_UNTIL(&r, &bg, a->failed);
    T_EQ_INT(a->fail_code, V2_EC_AUTH_FAILED);
    T_EQ_INT(r.checks, 1);
    rn_free(&r);
    busy_close(&bg);

    T_CASE("roles: the edge is cut off while a check for it waits: nobody gets that answer, and the next one is right");
    busy_open(&bg, 4);
    rn_init(&r, 43);
    r.gate = bg.g;
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_both(&r, &bg, 2 * SEC);
    a = client_with(&r, n2, 1006, "wrong", "GON1");
    RUN_UNTIL(&r, &bg, busy_waiting(&bg) == 1);
    n2->sn->out.down = 1;
    run_for(&r, 12 * SEC); /* the core has given up the edge, and with it the check */
    T_EQ_INT(busy_waiting(&bg), 0);
    busy_end(&bg);
    run_both(&r, &bg, 1 * SEC);
    T_EQ_INT(r.checks, 0);
    T_EQ_INT(a->failed, 0);
    n2->sn->out.down = 0;
    RUN_UNTIL(&r, &bg, a->failed);
    T_EQ_INT(a->fail_code, V2_EC_AUTH_FAILED);
    rn_free(&r);
    busy_close(&bg);

    T_CASE("roles: an edge that starts again while a check for it waits does not get the old answer");
    busy_open(&bg, 4);
    rn_init(&r, 45);
    r.gate = bg.g;
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_both(&r, &bg, 2 * SEC);
    a = client_with(&r, n2, 1006, "wrong", "OLD1"); /* the edge's first request */
    RUN_UNTIL(&r, &bg, busy_waiting(&bg) == 1);
    a->n->out.down = a->n->in_down = 1;
    node_crash(n2);
    node_restart(n2);
    RUN_UNTIL(&r, &bg, stats_of(n2).registered);
    b = client_with(&r, n2, 1007, "first", "NEW1"); /* its first again */
    RUN_UNTIL(&r, &bg, n2->v->auth_inflight == 1);
    run_both(&r, &bg, 2 * SEC);
    T_EQ_INT(busy_waiting(&bg), 1); /* the old one has gone */
    busy_end(&bg);
    RUN_UNTIL(&r, &bg, b->online || b->failed);
    T_EQ_INT(b->online, 1);
    T_EQ_INT((int)busy_retries(b), 0);
    T_EQ_INT(r.checks, 1);
    rn_free(&r);
    busy_close(&bg);

    T_CASE("roles: a check may take 17 s to come, at an edge as at the core, and nobody is refused");
    busy_open(&bg, 4);
    rn_init(&r, 46);
    r.gate = bg.g;
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_both(&r, &bg, 2 * SEC);
    a = client_with(&r, n1, 1006, "first", "SLW1");
    b = client_with(&r, n2, 1007, "first", "SLW2");
    RUN_UNTIL(&r, &bg, busy_waiting(&bg) == 2);
    run_for(&r, 17 * SEC);
    T_EQ_INT(a->online + b->online, 0);
    busy_end(&bg);
    RUN_UNTIL(&r, &bg, a->online && b->online);
    T_EQ_INT((int)(busy_retries(a) + busy_retries(b)), 0);
    T_EQ_INT(a->failed + b->failed, 0);
    T_EQ_INT(r.checks, 2);
    rn_free(&r);
    busy_close(&bg);

    T_CASE("roles: after 20 s the edge says that the server is busy, and the core forgets the request too");
    busy_open(&bg, 4);
    rn_init(&r, 47);
    r.gate = bg.g;
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_both(&r, &bg, 2 * SEC);
    a = client_with(&r, n2, 1006, "first", "SLW3");
    RUN_UNTIL(&r, &bg, busy_waiting(&bg) == 1);
    run_for(&r, 19 * SEC);
    T_EQ_INT((int)busy_retries(a), 0);
    run_both(&r, &bg, 6 * SEC); /* it has come again, 1 to 3 s later */
    T_EQ_INT((int)busy_retries(a), 1);
    T_EQ_INT(busy_waiting(&bg), 1);
    busy_end(&bg);
    RUN_UNTIL(&r, &bg, a->online);
    T_EQ_INT(a->failed, 0);
    T_EQ_INT(r.checks, 1);
    rn_free(&r);
    busy_close(&bg);

    T_CASE("roles: at the core too whoever comes from a known place goes first");
    busy_open(&bg, 4);
    rn_init(&r, 48);
    r.gate = bg.g;
    r.guard = pwg_new_random();
    pwg_known(r.guard, 1005, "10.0.1.2", (long long)(r.sm.now / 1000u));
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_both(&r, &bg, 2 * SEC);
    a = client_with(&r, n2, 1004, "wrong", "ORD1"); /* 10.0.1.1 */
    RUN_UNTIL(&r, &bg, busy_waiting(&bg) == 1);
    b = client_with(&r, n2, 1005, "wrong", "ORD2"); /* 10.0.1.2 */
    RUN_UNTIL(&r, &bg, busy_waiting(&bg) == 2);
    busy_end(&bg);
    RUN_UNTIL(&r, &bg, a->failed && b->failed);
    T_EQ_INT(r.checks, 2);
    T_ASSERT(r.checked[0] == 1005 && r.checked[1] == 1004);
    rn_free(&r);
    pwg_free(r.guard);
    busy_close(&bg);

    T_CASE("roles: at the core too the last one of the address that has the most waiting gives way");
    busy_open(&bg, 8);
    rn_init(&r, 50);
    r.gate = bg.g;
    r.guard = pwg_new_random();
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_both(&r, &bg, 2 * SEC);
    T_EQ_INT(busy_put(&bg, &other[0], "10.0.1.1"), JOBGATE_OK);
    a = client_with(&r, n2, 1006, "wrong", "GIV1"); /* 10.0.1.1 */
    RUN_UNTIL(&r, &bg, busy_waiting(&bg) == 2);
    busy_crowd(&bg, other);
    run_for(&r, 500 * MS);
    T_EQ_INT((int)busy_retries(a), 1);
    T_EQ_INT(account_left(&r, 1006, "10.0.1.1"), PWG_FREE + PWG_BURST); /* that was no attempt */
    v2c_stop(a->c, sim_node_now(a->n));
    run_both(&r, &bg, 1 * SEC);
    rn_free(&r);
    pwg_free(r.guard);
    busy_close(&bg);

    T_CASE("roles: a login that an edge has no memory to ask about is refused at once, not forgotten");
    rn_init(&r, 49);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    {
        size_t limit = n2->c->mb.limit;
        buf_free(&n2->c->mb);
        buf_init(&n2->c->mb, 4);
        a = client_with(&r, n2, 1006, "pw", "MEM1");
        run_for(&r, 1 * SEC);
        T_EQ_INT((int)busy_retries(a), 1);
        T_EQ_INT((long long)n2->v->auth_inflight, 0);
        T_EQ_INT((long long)stats_of(n2).pending, 0);
        buf_free(&n2->c->mb);
        buf_init(&n2->c->mb, limit);
    }
    n2->c->edge->stopping = 1; /* nor does it ask any more */
    b = client_with(&r, n2, 1007, "pw", "MEM2");
    run_for(&r, 1 * SEC);
    T_EQ_INT((int)busy_retries(b), 1);
    T_EQ_INT((long long)n2->v->auth_inflight, 0);
    n2->c->edge->stopping = 0;
    run_for(&r, 10 * SEC);
    T_ASSERT(a->online && b->online);
    T_EQ_INT(a->failed + b->failed, 0);
    rn_free(&r);

    T_CASE("roles: a core that stops while checks wait");
    busy_open(&bg, 4);
    rn_init(&r, 44);
    r.gate = bg.g;
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_both(&r, &bg, 2 * SEC);
    a = client_with(&r, n2, 1007, "wrong", "GON2");
    RUN_UNTIL(&r, &bg, busy_waiting(&bg) == 1);
    node_crash(n1); /* ASan sees the rest */
    T_EQ_INT(busy_waiting(&bg), 0);
    run_both(&r, &bg, 12 * SEC);
    T_EQ_INT(a->failed, 0);
    T_EQ_INT(r.checks, 0);
    v2c_stop(a->c, sim_node_now(a->n)); /* it tries again and again */
    run_both(&r, &bg, 12 * SEC);
    rn_free(&r);
    busy_close(&bg);
}

/* Somebody guesses the password of cid from everywhere, also from ip, until
 * no attempt is left for it. */
static void guess(rn *r, int cid, const char *ip)
{
    int i, n = 0;
    for (i = 0; i < 100; i++) {
        char from[32];
        pwg_try t;
        memset(&t, 0, sizeof t);
        t.cid = cid;
        t.lane = PWG_LANE_NONE;
        t.password = 1;
        snprintf(from, sizeof from, "198.51.100.%d", i / 5);
        n = pwg_ask(r->guard, &t, i < 4 ? ip : from, (long long)(r->sm.now / 1000u));
        if (n == PWG_CHECK)
            pwg_done(r->guard, &t, PWG_WRONG, (long long)(r->sm.now / 1000u));
    }
    T_EQ_INT(n, PWG_ACCOUNT);
}

static int is_token(slice secret) { return slice_eq(secret, slice_cstr("token")); }

static void test_core_guessed(void)
{
    rn r;
    node *n1, *n2;
    cl *a, *b;
    pwg_stats st, was;
    T_CASE("roles: the core keeps the limit on password attempts at an account for its edges");
    rn_init(&r, 43);
    r.guard = pwg_new_random();
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    guess(&r, 1004, "10.0.1.1");
    pwg_get_stats(r.guard, &was);
    a = add_client(&r, n2, 1004, "GSD1", V2_ROLE_PILOT); /* 10.0.1.1: the right password, not looked at */
    run_for(&r, 2 * SEC);
    T_EQ_INT(r.checks, 0);
    T_EQ_INT(a->failed, 1);
    T_EQ_INT(a->fail_code, V2_EC_SERVER_FULL);
    pwg_get_stats(r.guard, &st);
    T_EQ_INT((long long)(st.refused_account - was.refused_account), 1);
    T_EQ_INT(stats_of(n1).auth_busy, 0);
    a = add_client(&r, n2, 1004, "GSD2", V2_ROLE_PILOT); /* 10.0.1.2: the account's owner, from somewhere new */
    b = add_client(&r, n2, 1005, "GSD3", V2_ROLE_PILOT); /* somebody else */
    run_for(&r, 2 * SEC);
    T_ASSERT(a->online && b->online);

    T_CASE("roles: a token says by itself whether it is good, however many passwords were guessed");
    pwg_set_token_form(r.guard, is_token);
    a = client_with(&r, n2, 1004, "token", "GSD4"); /* 10.0.1.4 */
    guess(&r, 1004, "10.0.1.4");
    run_for(&r, 2 * SEC);
    T_EQ_INT(a->fail_code, V2_EC_AUTH_FAILED);

    T_CASE("roles: at the core a wrong password is an attempt at the account, and one that nobody could look at is none");
    T_EQ_INT(account_left(&r, 1009, "10.0.1.5"), PWG_FREE + PWG_BURST);
    a = client_with(&r, n2, 1009, "paused", "GSD5");
    run_for(&r, 8 * SEC);
    T_EQ_INT(a->failed, 0);
    T_ASSERT(busy_retries(a) >= 1);
    T_EQ_INT(account_left(&r, 1009, "10.0.1.5"), PWG_FREE + PWG_BURST);
    v2c_stop(a->c, sim_node_now(a->n));
    T_EQ_INT(account_left(&r, 1010, "10.0.1.6"), PWG_FREE + PWG_BURST);
    a = client_with(&r, n2, 1010, "wrong", "GSD6");
    run_for(&r, 2 * SEC);
    T_EQ_INT(a->fail_code, V2_EC_AUTH_FAILED);
    T_EQ_INT(account_left(&r, 1010, "10.0.1.6"), PWG_FREE + PWG_BURST - 1);
    a = add_client(&r, n2, 1004, "GSD2", V2_ROLE_PILOT);

    T_CASE("roles: after a restart the core learns from its edges where everybody is known");
    node_crash(n1);
    pwg_free(r.guard);
    r.guard = pwg_new_random();
    node_restart(n1);
    run_for(&r, 5 * SEC);
    T_EQ_INT(stats_of(n2).registered, 1);
    pwg_get_stats(r.guard, &st);
    T_EQ_INT((long long)st.accounts, 2);
    v2c_stop(a->c, sim_node_now(a->n));
    guess(&r, 1004, "198.51.100.200");
    {
        pwg_try t;
        int i;
        for (i = 0; i < 8; i++) { /* more than a new place has */
            memset(&t, 0, sizeof t);
            t.cid = 1004;
            t.lane = PWG_LANE_NONE;
            t.password = 1;
            T_EQ_INT(pwg_ask(r.guard, &t, "10.0.1.2", (long long)(r.sm.now / 1000u)), PWG_CHECK);
            pwg_done(r.guard, &t, PWG_WRONG, (long long)(r.sm.now / 1000u));
        }
    }
    rn_free(&r);
    pwg_free(r.guard);
}

/* Every server tells its clients the name in the core's settings. */
static void test_network_name(void)
{
    static const char name[] = "Dublin \"N\xc3\xa1\xc5\xa1\"";
    char longer[80];
    rn r;
    node *n1, *n2;
    cl *a, *b, *c, *d;
    size_t i;
    T_CASE("roles: the network's name on the core and on its edges, also when it changes");
    rn_init(&r, 22);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    a = add_client(&r, n1, 1004, "NAM1", V2_ROLE_PILOT);
    b = add_client(&r, n2, 1005, "NAM2", V2_ROLE_PILOT);
    T_EQ_STR(v2c_network_name(b->c), "");
    run_for(&r, 2 * SEC);
    T_ASSERT(a->online == 1 && b->online == 1);
    T_EQ_STR(v2c_network_name(a->c), ""); /* it has none yet */
    T_EQ_STR(v2c_network_name(b->c), "");
    r.network = name;
    run_for(&r, 3 * SEC);
    c = add_client(&r, n1, 1006, "NAM3", V2_ROLE_PILOT);
    d = add_client(&r, n2, 1007, "NAM4", V2_ROLE_PILOT);
    run_for(&r, 2 * SEC);
    T_ASSERT(c->online == 1 && d->online == 1);
    T_EQ_STR(v2c_network_name(c->c), name);
    T_EQ_STR(v2c_network_name(d->c), name);
    r.network = "two\nlines"; /* the message cannot carry it: none, and the login goes on */
    run_for(&r, 3 * SEC);
    c = add_client(&r, n1, 1008, "NAM5", V2_ROLE_PILOT);
    d = add_client(&r, n2, 1009, "NAM6", V2_ROLE_PILOT);
    run_for(&r, 2 * SEC);
    T_ASSERT(c->online == 1 && d->online == 1);
    T_EQ_STR(v2c_network_name(c->c), "");
    T_EQ_STR(v2c_network_name(d->c), "");
    for (i = 0; i + 1u < sizeof longer; i++) /* cut between characters */
        longer[i] = i % 2u ? '\xa1' : '\xc3';
    memcpy(longer, "x", 1);
    memmove(longer + 1, longer + 2, sizeof longer - 2u);
    longer[sizeof longer - 1u] = longer[sizeof longer - 2u] = '\0';
    r.network = longer;
    run_for(&r, 3 * SEC);
    c = add_client(&r, n1, 1010, "NAM7", V2_ROLE_PILOT);
    d = add_client(&r, n2, 1011, "NAM8", V2_ROLE_PILOT);
    run_for(&r, 2 * SEC);
    T_ASSERT(c->online == 1 && d->online == 1);
    T_EQ_INT((long long)strlen(v2c_network_name(c->c)), 63);
    T_ASSERT(strncmp(v2c_network_name(c->c), longer, 63) == 0);
    T_EQ_STR(v2c_network_name(d->c), v2c_network_name(c->c));
    rn_free(&r);
}

/* The token keys of the network, by a letter for each; the first one signs. */
static void set_keys(rn *r, const char *k)
{
    r->ntkeys = strlen(k);
    T_ASSERT(r->ntkeys <= CTL_MAX_KEYS);
    memset(r->tkeys, 0, sizeof r->tkeys);
    for (size_t i = 0; i < r->ntkeys; i++)
        memset(r->tkeys[i], k[i], 32);
}

static int has_keys(const node *x, const char *k)
{
    size_t i, j, n = strlen(k);
    if (x->keys.n != n)
        return 0;
    for (i = 0; i < CTL_MAX_KEYS; i++)
        for (j = 0; j < 32u; j++)
            if (x->keys.k[i][j] != (i < n ? (uint8_t)k[i] : 0u))
                return 0;
    return 1;
}

/* b's edge drains: its session goes on where it lands. */
static void move_and_resume(rn *r, node *from, cl *b)
{
    uint64_t bs = b->session;
    int resumed = b->resumed;
    ctl_drain(from->c);
    run_for(r, 5 * SEC);
    T_ASSERT(v2c_online(b->c));
    T_EQ_INT(b->resumed, resumed + 1);
    T_EQ_INT((long long)b->session, (long long)bs);
}

/* The core tells its edges when the token keys change. */
static void test_token_key(void)
{
    rn r;
    node *n1, *n2, *n3, *n4;
    cl *b;
    T_CASE("roles: a new token key reaches the edges that are registered, and sessions still move");
    rn_init(&r, 23);
    r.group_keys = 1;
    set_keys(&r, "A");
    n1 = add_node(&r, NK_CORE, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    n4 = add_node(&r, NK_RELAY, 4, NULL);
    run_for(&r, 2 * SEC);
    T_ASSERT(has_keys(n2, "A") && has_keys(n3, "A"));
    set_keys(&r, "AB"); /* B is new: known everywhere before anybody signs with it */
    run_for(&r, 2 * SEC);
    T_ASSERT(has_keys(n2, "AB") && has_keys(n3, "AB"));
    b = add_client(&r, n2, 1005, "KEY1", V2_ROLE_PILOT); /* its token: signed with A */
    run_for(&r, 2 * SEC);
    T_EQ_INT(b->online, 1);
    set_keys(&r, "BA");
    run_for(&r, 2 * SEC);
    T_ASSERT(has_keys(n2, "BA") && has_keys(n3, "BA"));
    move_and_resume(&r, n2, b);
    T_EQ_INT(stats_of(n4).registered, 1); /* a relay stays, whatever it is told */

    T_CASE("roles: an edge that was away when the key changed gets it when it registers");
    node_crash(n1);
    run_for(&r, 5 * SEC);
    set_keys(&r, "CBA");
    T_ASSERT(has_keys(n3, "BA"));
    node_restart(n1);
    run_for(&r, 6 * SEC);
    T_ASSERT(has_keys(n3, "CBA"));
    set_keys(&r, "D"); /* fewer: what is gone is forgotten */
    run_for(&r, 2 * SEC);
    T_ASSERT(has_keys(n3, "D"));
    rn_free(&r);
}

/* A group founds itself: its first token key comes a moment after its first
 * leader. No edge may get another one before. */
static void test_first_key(void)
{
    rn r;
    node *n2, *n3;
    cl *b;
    T_CASE("roles: edges that come before the group's first token key wait for it");
    rn_init(&r, 24);
    r.group_keys = 1;
    (void)add_node(&r, NK_CORE, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    T_EQ_INT(stats_of(n2).registered, 0);
    set_keys(&r, "G");
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 5 * SEC);
    T_ASSERT(has_keys(n2, "G") && has_keys(n3, "G"));
    b = add_client(&r, n2, 1005, "KEY2", V2_ROLE_PILOT);
    run_for(&r, 2 * SEC);
    T_EQ_INT(b->online, 1);
    move_and_resume(&r, n2, b);
    rn_free(&r);
}

static void test_core_restart(void)
{
    rn r;
    node *n1, *n2, *n3;
    cl *c, *d, *e;
    int before;
    ctl_stats st;
    T_CASE("roles: the core restarts; flying and chat go on, logins wait, soft state is rebuilt");
    rn_init(&r, 5);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 2 * SEC);
    c = add_client(&r, n2, 1005, "DLH2", V2_ROLE_PILOT);
    d = add_client(&r, n3, 1006, "DLH3", V2_ROLE_PILOT);
    run_for(&r, 3 * SEC);
    fly(c, 50.00, 8.00, 3000.0, 150.0);
    fly(d, 50.02, 8.01, 3000.0, -150.0);
    c->wobble = 1;
    run_for(&r, 8 * SEC);
    T_ASSERT(sees(d, c));
    node_crash(n1);
    run_for(&r, 1 * SEC);
    before = d->states;
    e = add_client(&r, n2, 1007, "DLH4", V2_ROLE_PILOT);
    T_EQ_INT(send_text(c, d->session, "core is gone"), 0);
    run_for(&r, 5 * SEC);
    T_ASSERT(d->states > before); /* the data plane does not need the core */
    T_EQ_INT(d->ntexts, 1);
    T_EQ_INT(e->online, 0); /* the login waits for the core */
    T_EQ_INT(e->failed, 0);
    st = stats_of(n2);
    T_EQ_INT(st.registered, 0);
    node_restart(n1);
    run_for(&r, 5 * SEC);
    T_EQ_INT(e->online, 1);
    st = stats_of(n1);
    T_EQ_INT((long long)st.sessions, 3); /* rebuilt from the edges */
    T_EQ_INT((long long)st.edges_alive, 3);
    st = stats_of(n2);
    T_EQ_INT(st.registered, 1);
    rn_free(&r);
}

/* Edge B is cut off from the core (only from the core): the core expires
 * its lease, but edge A still reaches it, so their clients keep seeing
 * each other and talking (the data plane outlives the control plane). */
static const tp_addr *g_cut_a, *g_cut_b;
static const tp_addr *g_cut_c, *g_cut_d; /* a second pair, or NULL */

static int cut_pair(const tp_addr *src, const tp_addr *dst, const tp_addr *a, const tp_addr *b)
{
    return a != NULL && ((tp_addr_eq(src, a) && tp_addr_eq(dst, b)) || (tp_addr_eq(src, b) && tp_addr_eq(dst, a)));
}

static int cut_pass(void *ud, const sim_node *to, const tp_addr *src, const tp_addr *dst, const uint8_t *p, size_t n)
{
    (void)ud;
    (void)p;
    (void)n;
    (void)to;
    return !cut_pair(src, dst, g_cut_a, g_cut_b) && !cut_pair(src, dst, g_cut_c, g_cut_d);
}

/* A pilot loses its edge and goes on at another one. The old edge is cut off
 * from the core too, so nobody tells it, and it holds the dead connection
 * until that times out: the copy it gets from the new edge waits there, and
 * brings the newest pressure altitude when it takes over. */
static void test_pressure_move(void)
{
    rn r;
    node *n1, *n2, *n3;
    cl *b, *w;
    uint64_t bs;
    int i, waited = 0;
    T_CASE("roles: pressure altitude and terrain of an aircraft whose old edge has not noticed that it moved");
    rn_init(&r, 19);
    n1 = add_node(&r, NK_CORE, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 2 * SEC);
    b = add_client(&r, n2, 1005, "DLH2", V2_ROLE_PILOT);
    w = add_client(&r, n2, 1006, "DLH3", V2_ROLE_PILOT); /* stays */
    v2c_set_pressure_delta(b->c, 359, sim_node_now(b->n));
    set_ground(b, 0);
    run_for(&r, 3 * SEC);
    fly(b, 53.42, -6.27, 1000.0, 0.0);
    fly(w, 53.44, -6.27, 1000.0, 0.0);
    run_for(&r, 8 * SEC);
    bs = b->session;
    T_EQ_INT(shown_pdelta(w, bs), 359);
    T_EQ_INT(shown_ground(w, bs), 0);
    g_cut_a = &b->n->addr;
    g_cut_b = &n2->addr;
    g_cut_c = &n1->addr;
    g_cut_d = &n2->addr;
    r.sm.pass = cut_pass;
    for (i = 0; i < 40 && b->resumed == 0; i++)
        run_for(&r, 1 * SEC);
    T_EQ_INT(b->resumed, 1);
    T_EQ_INT((long long)b->session, (long long)bs);
    v2c_set_pressure_delta(b->c, 700, sim_node_now(b->n));
    set_ground(b, 242);
    for (i = 0; i < 60; i++) {
        v2srv_stats st;
        v2srv_get_stats(n2->v, &st);
        if (st.sessions == 1)
            break; /* only w is left */
        waited++;
        run_for(&r, 1 * SEC);
    }
    T_ASSERT(waited > 4); /* the old edge did hold it: the change came meanwhile */
    run_for(&r, 8 * SEC);
    T_EQ_INT(shown_pdelta(w, bs), 700);
    T_EQ_INT(shown_ground(w, bs), 242);
    r.sm.pass = NULL;
    g_cut_c = g_cut_d = NULL;
    (void)n3;
    rn_free(&r);
}

/* Two edges cannot reach each other for so long that what one keeps for the
 * other is more than it may keep. Once they can again, everything works. */
static void test_backlog(void)
{
    rn r;
    node *n2, *n3;
    cl *a, *b;
    ctl_peer *p = NULL;
    size_t k;
    int i, had;
    T_CASE("roles: the backlog to another edge overflows; both start over when they meet again");
    rn_init(&r, 25);
    (void)add_node(&r, NK_CORE, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 2 * SEC);
    a = add_client(&r, n2, 1005, "BIG1", V2_ROLE_PILOT);
    b = add_client(&r, n3, 1006, "BIG2", V2_ROLE_PILOT);
    run_for(&r, 3 * SEC);
    fly(a, 53.42, -6.27, 1000.0, 0.0);
    fly(b, 53.44, -6.27, 1000.0, 0.0);
    run_for(&r, 5 * SEC);
    T_ASSERT(sees(a, b) && sees(b, a));
    for (i = 0; i < 30; i++) {
        T_EQ_INT(send_text(a, b->session, "one of many"), 0);
        run_for(&r, 1 * SEC);
    }
    T_EQ_INT(b->ntexts, 30);
    for (k = 0; k < n2->c->edge->npeers; k++)
        if (n2->c->edge->peers[k]->id == 3)
            p = n2->c->edge->peers[k];
    T_ASSERT(p != NULL);
    if (p != NULL)
        p->unacked.limit = 512; /* instead of 8 MiB */
    g_cut_a = &n2->addr;
    g_cut_b = &n3->addr;
    r.sm.pass = cut_pass;
    for (i = 0; i < 12; i++) {
        (void)send_text(a, b->session, "this one goes into the backlog, which is far too small for all twelve of them");
        run_for(&r, 1 * SEC);
    }
    r.sm.pass = NULL;
    g_cut_a = g_cut_b = NULL;
    run_for(&r, 10 * SEC);
    T_ASSERT(sees(a, b) && sees(b, a));
    had = b->ntexts;
    T_EQ_INT(send_text(a, b->session, "again"), 0);
    T_EQ_INT(send_text(b, a->session, "and back"), 0);
    run_for(&r, 2 * SEC);
    T_EQ_INT(b->ntexts, had + 1);
    T_EQ_INT(a->ntexts, 1);
    rn_free(&r);
}

/* Handles and slots come and go for as long as a server runs. */
static void test_map(void)
{
    ctl_map m;
    uint32_t i, v;
    int bad = 0;
    T_CASE("roles: a hash table with few entries that change all the time stays small");
    memset(&m, 0, sizeof m);
    for (i = 0; i < 200000u; i++) {
        bad += ctl_map_put(&m, i, i * 3u) != 0;
        if (i >= 20u)
            ctl_map_del(&m, i - 20u);
    }
    T_EQ_INT(bad, 0);
    T_ASSERT(m.cap <= 256u);
    T_EQ_INT((long long)m.n, 20);
    for (i = 200000u - 40u; i < 200000u; i++) {
        T_EQ_INT(ctl_map_get(&m, i, &v), i >= 200000u - 20u);
        if (i >= 200000u - 20u)
            T_EQ_INT((long long)v, (long long)i * 3);
    }
    ctl_map_free(&m);
}

static void test_partition(void)
{
    rn r;
    node *n1, *n2, *n3;
    cl *c, *d;
    int before, texts;
    ctl_stats st;
    T_CASE("roles: an edge cut off from the core keeps its data plane to the other edges");
    rn_init(&r, 13);
    n1 = add_node(&r, NK_CORE, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 2 * SEC);
    c = add_client(&r, n2, 1005, "DLH2", V2_ROLE_PILOT);
    d = add_client(&r, n3, 1006, "DLH3", V2_ROLE_PILOT);
    run_for(&r, 3 * SEC);
    fly(c, 50.00, 8.00, 3000.0, 0.0);
    fly(d, 50.02, 8.01, 3000.0, 0.0);
    c->wobble = 1;
    run_for(&r, 8 * SEC);
    T_ASSERT(sees(d, c));
    g_cut_a = &n1->addr;
    g_cut_b = &n3->addr;
    r.sm.pass = cut_pass;
    run_for(&r, 8 * SEC); /* past the lease */
    st = stats_of(n1);
    T_EQ_INT((long long)st.edges_alive, 1);
    before = d->states;
    texts = d->ntexts;
    T_EQ_INT(send_text(c, d->session, "still here"), 0);
    run_for(&r, 10 * SEC);
    T_ASSERT(d->states > before + 20);
    T_EQ_INT(d->ntexts, texts + 1);
    T_ASSERT(sees(d, c) && sees(c, d));
    r.sm.pass = NULL;
    run_for(&r, 5 * SEC);
    st = stats_of(n1);
    T_EQ_INT((long long)st.edges_alive, 2);
    T_EQ_INT((long long)st.sessions, 2);
    rn_free(&r);
}

static int mute_ban_find(store *s, const char *kind, const char *target, long long now, store_ban *out)
{
    (void)s;
    (void)kind;
    (void)target;
    (void)now;
    (void)out;
    return -1;
}

/* A token that has to be refused there; nothing else would let them in. */
static void refused_token(rn *r, node *at, int cid, const v2c_resume *tok)
{
    cl *x;
    g_secret = "no";
    x = come_with(r, at, cid, "TKN", tok);
    g_secret = "pw";
    T_EQ_INT(x->online, 0);
    T_EQ_INT(x->fail_code, V2_EC_AUTH_FAILED);
}

static void token_of(rn *r, cl *c, v2c_resume *tok)
{
    T_EQ_INT(v2c_resume_get(c->c, sim_node_now(c->n), fake_unix(r) / 1000, tok), 0);
}

/* Like a server of an older release: it does not say that it takes CT_ACCOUNT. */
static void older_edge(node *core, const node *edge)
{
    ctl_link *l;
    int n = 0;
    for (l = core->c->links; l != NULL; l = l->next) {
        if (l->opener || l->hello.link != CTL_LINK_CORE || l->hello.id != edge->id)
            continue;
        T_ASSERT(l->hello.caps & CTL_CAP_ACCOUNT);
        l->hello.caps &= ~CTL_CAP_ACCOUNT;
        n++;
    }
    T_EQ_INT(n, 1);
}

static void account_case(int kind)
{
    rn r;
    node *n1, *n2, *n3, *n4;
    cl *a, *b, *c, *d, *x;
    v2c_resume ta, tb, tc, tx;
    T_CASE(kind == NK_AIO ? "roles: an account is changed on the core: it counts on every edge"
                          : "roles: an account is changed on a core without clients: it counts on every edge");
    rn_init(&r, 71);
    n1 = add_node(&r, kind, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    n2->clock_s = 40; /* what is before and after does not depend on clocks */
    n3->clock_s = -40;
    run_for(&r, 2 * SEC);
    a = add_client(&r, n2, 1004, "ACC1", V2_ROLE_PILOT);
    b = add_client(&r, n2, 1005, "ACC2", V2_ROLE_PILOT);
    c = add_client(&r, n3, 1006, "ACC3", V2_ROLE_PILOT);
    d = add_client(&r, n3, 1004, "ACC4", V2_ROLE_PILOT);
    run_for(&r, 3 * SEC);
    T_ASSERT(a->online && b->online && c->online && d->online);
    token_of(&r, a, &ta);
    token_of(&r, b, &tb);
    token_of(&r, c, &tc);
    v2c_stop(b->c, sim_node_now(b->n)); /* left before the change */
    run_for(&r, 1 * SEC);
    change_account(&r, 1004, 0, V2SRV_ACCOUNT_CHANGED);
    change_account(&r, 1005, 5, V2SRV_ACCOUNT_PASSWORD);
    run_for(&r, 200 * MS);
    T_ASSERT(!v2c_online(a->c) && !v2c_online(d->c)); /* wherever they are */
    T_ASSERT(v2c_online(c->c));
    x = add_client(&r, n2, 1005, "ACC2", V2_ROLE_PILOT); /* with the new password */
    run_for(&r, 1 * SEC);
    T_EQ_INT(x->online, 1);
    token_of(&r, x, &tx);
    refused_token(&r, n2, 1004, &ta);
    refused_token(&r, n3, 1004, &ta);
    refused_token(&r, n2, 1005, &tb);
    refused_token(&r, n3, 1005, &tb);
    if (kind == NK_AIO)
        refused_token(&r, n1, 1005, &tb);
    a = add_client(&r, n3, 1004, "ACC1", V2_ROLE_PILOT);
    run_for(&r, 1 * SEC);
    T_EQ_INT(a->fail_code, V2_EC_SUSPENDED);

    x->n->out.down = 1;
    d = come_with(&r, n3, 1005, "ACC2", &tx); /* the new token is good, on another server too */
    T_EQ_INT(d->resumed, 1);
    T_EQ_INT((long long)d->session, (long long)x->session);
    c->n->out.down = 1;
    d = come_with(&r, n2, 1006, "ACC3", &tc); /* and so is everybody else's */
    T_EQ_INT(d->resumed, 1);

    /* After the core's restart, on an edge that comes only then. */
    node_crash(n1);
    run_for(&r, 1 * SEC);
    node_restart(n1);
    run_for(&r, 1 * SEC);
    n4 = add_node(&r, NK_EDGE, 4, NULL);
    run_for(&r, 5 * SEC);
    T_EQ_INT(stats_of(n4).registered, 1);
    refused_token(&r, n4, 1005, &tb);
    refused_token(&r, n4, 1004, &ta);
    if (kind == NK_AIO)
        refused_token(&r, n1, 1005, &tb);
    rn_free(&r);
}

static void restored_case(void)
{
    rn r;
    node *n1, *n2;
    cl *x;
    v2c_resume old;
    store_user u;
    char key[32];
    int i;
    T_CASE("roles: the core's database is replaced by a copy from before an account was changed: it is as in the copy");
    rn_init(&r, 78);
    n1 = add_node(&r, NK_CORE, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    change_account(&r, 1005, 5, V2SRV_ACCOUNT_PASSWORD);
    x = add_client(&r, n2, 1005, "CPY1", V2_ROLE_PILOT);
    run_for(&r, 1 * SEC);
    T_EQ_INT(x->online, 1);
    token_of(&r, x, &old);
    v2c_stop(x->c, sim_node_now(x->n));
    change_account(&r, 1005, 5, V2SRV_ACCOUNT_PASSWORD);
    run_for(&r, 1 * SEC);
    refused_token(&r, n2, 1005, &old);
    node_crash(n1);
    T_EQ_INT(store_user_get(r.db, 1005, &u), 0);
    u.token_epoch -= 2;
    T_EQ_INT(store_user_update(r.db, &u), 0);
    T_EQ_INT(store_config_set(r.db, "v2.killed.1", ""), 0);
    for (i = 1; i < 32; i++) {
        snprintf(key, sizeof key, "v2.killed.1.%d", i);
        T_EQ_INT(store_config_set(r.db, key, ""), 0);
    }
    run_for(&r, 1 * SEC);
    node_restart(n1);
    run_for(&r, 6 * SEC);
    x = add_client(&r, n2, 1005, "CPY2", V2_ROLE_PILOT);
    run_for(&r, 1 * SEC);
    T_EQ_INT(x->online, 1);
    rn_free(&r);
}

static void test_account(void)
{
    rn r;
    node *n1, *n2, *n3;
    cl *a, *b, *c;
    v2c_resume ta, tb;
    const store_ops *real;
    static store_ops mute;
    store_ban ban;
    int i;

    account_case(NK_AIO);
    account_case(NK_CORE);
    restored_case();

    T_CASE("roles: an edge that is cut off from the core keeps its people, and hears of a changed account when it is back");
    rn_init(&r, 72);
    n1 = add_node(&r, NK_CORE, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 2 * SEC);
    a = add_client(&r, n3, 1004, "CUT1", V2_ROLE_PILOT);
    b = add_client(&r, n3, 1005, "CUT2", V2_ROLE_PILOT);
    run_for(&r, 3 * SEC);
    token_of(&r, b, &tb);
    g_cut_a = &n1->addr;
    g_cut_b = &n3->addr;
    r.sm.pass = cut_pass;
    run_for(&r, 8 * SEC);
    change_account(&r, 1004, 5, V2SRV_ACCOUNT_PASSWORD);
    run_for(&r, 5 * SEC);
    T_ASSERT(v2c_online(a->c) && v2c_online(b->c));
    b->n->out.down = 1;
    b = come_with(&r, n3, 1005, "CUT2", &tb); /* a resume asks nobody */
    T_EQ_INT(b->resumed, 1);
    token_of(&r, a, &ta);
    r.sm.pass = NULL;
    run_for(&r, 5 * SEC);
    T_EQ_INT(stats_of(n3).registered, 1);
    T_ASSERT(!v2c_online(a->c));
    T_ASSERT(v2c_online(b->c));
    refused_token(&r, n3, 1004, &ta);
    refused_token(&r, n2, 1004, &ta);
    rn_free(&r);

    T_CASE("roles: an account is changed while the core checks its login, for an edge of this release and of an older one");
    for (i = 0; i < 2; i++) {
        rn_init(&r, 73);
        n1 = add_node(&r, NK_AIO, 1, NULL);
        n2 = add_node(&r, NK_EDGE, 2, NULL);
        run_for(&r, 2 * SEC);
        if (i == 1)
            older_edge(n1, n2);
        r.meanwhile = 1004;
        a = add_client(&r, n2, 1004, "MWH1", V2_ROLE_PILOT);
        run_for(&r, 300 * MS);
        T_EQ_INT(r.meanwhile, 0);
        T_EQ_INT(a->online + a->failed, 0);
        run_for(&r, 10 * SEC);
        T_EQ_INT(a->online, 1); /* it asked again, and that password is right */
        rn_free(&r);
    }

    T_CASE("roles: the core has said yes to a login, and the account is changed before the edge knows");
    rn_init(&r, 74);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    n1->sn->out.delay_us = 400 * MS;
    a = add_client(&r, n2, 1004, "YES1", V2_ROLE_PILOT);
    run_for(&r, 300 * MS);
    change_account(&r, 1004, 0, V2SRV_ACCOUNT_CHANGED);
    run_for(&r, 15 * SEC);
    T_ASSERT(!v2c_online(a->c));
    rn_free(&r);

    T_CASE("roles: an edge of an older release: who is online there with a changed account goes too");
    rn_init(&r, 75);
    n1 = add_node(&r, NK_CORE, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 2 * SEC);
    older_edge(n1, n2);
    a = add_client(&r, n2, 1004, "OLD1", V2_ROLE_PILOT);
    b = add_client(&r, n2, 1005, "OLD2", V2_ROLE_PILOT);
    c = add_client(&r, n3, 1004, "OLD3", V2_ROLE_PILOT);
    run_for(&r, 3 * SEC);
    token_of(&r, a, &ta);
    change_account(&r, 1004, 5, V2SRV_ACCOUNT_PASSWORD);
    run_for(&r, 1 * SEC);
    T_ASSERT(!v2c_online(a->c) && !v2c_online(c->c));
    T_ASSERT(v2c_online(b->c));
    refused_token(&r, n3, 1004, &ta);

    rn_free(&r);

    T_CASE("roles: bans and ratings count for a login on an edge, and nobody comes in while the store does not say");
    rn_init(&r, 76);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    memset(&ban, 0, sizeof ban);
    snprintf(ban.kind, sizeof ban.kind, "cid");
    snprintf(ban.target, sizeof ban.target, "1004");
    T_EQ_INT(store_ban_add(r.db, &ban), 0);
    memset(&ban, 0, sizeof ban);
    snprintf(ban.kind, sizeof ban.kind, "ip");
    snprintf(ban.target, sizeof ban.target, "10.0.1.2");
    T_EQ_INT(store_ban_add(r.db, &ban), 0);
    change_account(&r, 1007, 3, V2SRV_ACCOUNT_CHANGED);
    a = add_client(&r, n2, 1004, "BAN1", V2_ROLE_PILOT); /* from 10.0.1.1 */
    b = add_client(&r, n2, 1005, "BAN2", V2_ROLE_PILOT); /* from 10.0.1.2 */
    c = add_client(&r, n2, 1005, "BAN3", V2_ROLE_PILOT);
    run_for(&r, 2 * SEC);
    T_EQ_INT(a->fail_code, V2_EC_SUSPENDED);
    T_EQ_INT(b->fail_code, V2_EC_SUSPENDED);
    T_EQ_INT(c->online, 1);
    a = add_client(&r, n2, 1007, "RAT_TWR", V2_ROLE_ATC); /* asks for 4, and may have 3 */
    b = add_client(&r, n2, 1007, "RAT1", V2_ROLE_PILOT);
    run_for(&r, 2 * SEC);
    T_EQ_INT(a->fail_code, V2_EC_RATING_TOO_HIGH);
    T_EQ_INT(b->online, 1);
    real = r.db->ops;
    mute = *real;
    mute.ban_find = mute_ban_find;
    r.db->ops = &mute;
    a = add_client(&r, n2, 1004, "BAN4", V2_ROLE_PILOT);
    b = add_client(&r, n2, 1006, "BAN5", V2_ROLE_PILOT);
    run_for(&r, 1 * SEC);
    T_EQ_INT(a->online + a->failed, 0);
    T_EQ_INT(b->online + b->failed, 0);
    r.db->ops = real;
    run_for(&r, 10 * SEC);
    T_EQ_INT(a->fail_code, V2_EC_SUSPENDED);
    T_EQ_INT(b->online, 1);
    rn_free(&r);
}

static void test_relay(void)
{
    rn r;
    node *n1, *n2, *n3, *rl;
    cl *c, *d;
    ctl_stats st;
    uint64_t at, worst = 0, down_since = 0;
    int i;
    T_CASE("roles: edges of different regions go through a relay, and around it when it dies");
    rn_init(&r, 6);
    n1 = add_node(&r, NK_AIO, 1, "eu");
    rl = add_node(&r, NK_RELAY, 9, "eu");
    n2 = add_node(&r, NK_EDGE, 2, "na");
    n3 = add_node(&r, NK_EDGE, 3, "eu");
    run_for(&r, 3 * SEC);
    c = add_client(&r, n2, 1005, "DLH2", V2_ROLE_PILOT);
    d = add_client(&r, n3, 1006, "DLH3", V2_ROLE_PILOT);
    run_for(&r, 3 * SEC);
    fly(c, 50.00, 8.00, 3000.0, 150.0);
    fly(d, 50.02, 8.01, 3000.0, -150.0);
    run_for(&r, 8 * SEC);
    T_ASSERT(sees(d, c));
    T_ASSERT(sees(c, d));
    st = stats_of(rl);
    T_ASSERT(st.relayed_dgrams > 0);
    T_ASSERT(st.relayed_msgs > 0);
    T_EQ_INT(send_text(c, d->session, "via relay"), 0);
    run_for(&r, 1 * SEC);
    T_EQ_INT(d->ntexts, 1);
    at = r.sm.now;
    node_crash(rl);
    for (i = 0; i < 60; i++) {
        ctl_stats s2 = stats_of(n2), s3 = stats_of(n3);
        int up = s2.peers_up >= 2 && s3.peers_up >= 2;
        if (!up && down_since == 0)
            down_since = r.sm.now;
        if (up && down_since != 0) {
            if (r.sm.now - down_since > worst)
                worst = r.sm.now - down_since;
            down_since = 0;
        }
        run_for(&r, 50 * MS);
    }
    T_EQ_INT(down_since, 0);
    T_ASSERT(worst < 1 * SEC);
    if (verbose())
        fprintf(stderr, "roles: relay lost: edges went direct after %.0f ms without a path\n", (double)worst / 1e3);
    T_EQ_INT(send_text(c, d->session, "direct"), 0);
    run_for(&r, 1 * SEC);
    T_EQ_INT(d->ntexts, 2);
    T_ASSERT(sees(d, c));
    (void)at;
    (void)n1;
    rn_free(&r);
}

/* ---- talking ------------------------------------------------------------------------------------ */

#define RXTX (V2_RADIO_RX | V2_RADIO_TX)

static void tune2(cl *t, uint32_t khz, uint32_t khz2, unsigned group)
{
    v2c_radio r[2];
    memset(r, 0, sizeof r);
    r[0].freq_khz = khz;
    r[1].index = 1;
    r[1].freq_khz = khz2;
    r[0].flags = r[1].flags = RXTX;
    r[0].group = r[1].group = (uint8_t)group;
    T_EQ_INT(v2c_voice_radios(t->c, r, khz2 ? 2 : khz ? 1 : 0, sim_node_now(t->n)), 0);
    t->on = 1;
}

static void tune(cl *t, uint32_t khz) { tune2(t, khz, 0, 0); }

static void talk(cl *t)
{
    t->talk = 1;
    t->next_say = 0;
}

static void hush(cl *t) { t->talk = t->talk ? 2 : 0; }

static void forget_all(rn *r)
{
    int i;
    for (i = 0; i < r->nc; i++) {
        memset(r->c[i].heard, 0, sizeof r->c[i].heard);
        r->c[i].said = 0;
    }
}

/* ---- the simulation -------------------------------------------------------------------------- */

typedef struct {
    char sector[16];
    long long term;
    uint64_t owner;
} grant;

static int check_grants(rn *r)
{
    grant g[256];
    int ng = 0, i, j, k;
    for (i = 0; i < r->nc; i++) {
        cl *t = &r->c[i];
        for (j = 0; j < t->nsector; j++) {
            if (t->sector_res[j] != V2_SECTOR_GRANTED)
                continue;
            for (k = 0; k < ng; k++) {
                if (strcmp(g[k].sector, t->sector_name[j]) == 0 && g[k].term == t->sector_term[j] &&
                    g[k].owner != t->sector_owner[j])
                    return 0;
            }
            if (ng < 256) {
                memcpy(g[ng].sector, t->sector_name[j], sizeof g[ng].sector);
                g[ng].term = t->sector_term[j];
                g[ng].owner = t->sector_owner[j];
                ng++;
            }
        }
    }
    return 1;
}

static void dump_sess(void *ctx, const v2srv_session_view *v)
{
    node *x = ctx;
    fprintf(stderr, "  node %u: %016llx %s pos %d %.3f %.3f\n", x->id, v->id, v->label, v->has_pos, v->lat, v->lon);
}

static int sim_voice(rn *r, node *const *nodes, cl *const *cs, unsigned long long seed)
{
    int i, k, ok = 1;
    for (i = 0; i < 8; i++)
        hush(cs[i]);
    run_for(r, 5 * SEC);
    for (i = 0; i < 5; i++) {
        v2srv_stats vs;
        ctl_stats st = stats_of(nodes[i]);
        if (nodes[i]->v == NULL)
            continue;
        v2srv_get_stats(nodes[i]->v, &vs);
        if (vs.voice_transmitting != 0 || st.voice.tx_in != 0 || st.voice.tx_out != 0) {
            ok = 0;
            if (verbose())
                fprintf(stderr, "sim %llu: node %u: a transmission is stuck\n", seed, nodes[i]->id);
        }
    }
    for (i = 0; i < 8; i++)
        for (k = 0; k < HEARD; k++)
            if (cs[i]->heard[k].wrong || cs[i]->heard[k].twice || (i == k && cs[i]->heard[k].frames)) {
                ok = 0;
                if (verbose())
                    fprintf(stderr, "sim %llu: client %d heard %d: %u, %u wrong, %u twice\n", seed, i, k,
                            cs[i]->heard[k].frames, cs[i]->heard[k].wrong, cs[i]->heard[k].twice);
            }
    for (k = 2; k < 6; k++) {
        for (i = 0; i < 8; i++)
            memset(cs[i]->heard, 0, sizeof cs[i]->heard);
        cs[k]->said = 0;
        talk(cs[k]);
        run_for(r, 1 * SEC);
        hush(cs[k]);
        run_for(r, 300 * MS);
        for (i = 2; i < 8; i++)
            if (i != k && cs[i]->heard[k].frames != cs[k]->said) {
                ok = 0;
                if (verbose())
                    fprintf(stderr, "sim %llu: client %d heard %u of %u frames of client %d\n", seed, i,
                            cs[i]->heard[k].frames, cs[k]->said, k);
            }
    }
    return ok;
}

/* One seeded run: an all-in-one core, three edges, a relay, pilots and
 * controllers; random faults for `chaos` seconds (crash and restart edges,
 * the core or the relay; partitions; loss, duplication, reordering), then
 * everything heals. Invariants: at most one owner per sector and term; every
 * client that had a session resumes it (tokens stay valid); positions flow
 * between edges while the core is down; every flight plan a client filed is
 * in the store at the end (no lost acknowledged writes); nobody ever hears
 * their own voice, or a frame twice or changed, no transmission outlives its talker,
 * and at the end everybody hears everybody. */
static int sim_roles_run(uint64_t seed, unsigned chaos_s)
{
    rn r;
    node *nodes[5];
    cl *cs[8];
    int i, ok = 1;
    unsigned s;
    char route[8][32];
    T_CASE("roles: simulation of all roles");
    rn_init(&r, seed);
    nodes[0] = add_node(&r, NK_AIO, 1, "eu");
    nodes[1] = add_node(&r, NK_RELAY, 9, "eu");
    nodes[2] = add_node(&r, NK_EDGE, 2, "eu");
    nodes[3] = add_node(&r, NK_EDGE, 3, "na");
    nodes[4] = add_node(&r, NK_EDGE, 4, "eu");
    run_for(&r, 3 * SEC);
    for (i = 0; i < 8; i++) {
        char label[16];
        node *at = nodes[2 + i % 3];
        snprintf(label, sizeof label, i < 2 ? "EDD%c_TWR" : "DLH%d", i < 2 ? 'F' + i : i);
        cs[i] = add_client(&r, at, 1004 + i, label, i < 2 ? V2_ROLE_ATC : V2_ROLE_PILOT);
    }
    run_for(&r, 4 * SEC);
    for (i = 0; i < 8; i++) {
        fly(cs[i], 50.0 + 0.02 * i, 8.0, i < 2 ? 0.0 : 3000.0, i < 2 ? 0.0 : 120.0);
        cs[i]->wobble = i >= 2;
        if (i >= 2)
            tune(cs[i], 122800);
        if (i < 2)
            claim(cs[i], i == 0 ? "EDDF_TWR" : "EDDF_APP");
    }
    run_for(&r, 4 * SEC);
    for (i = 0; i < 8; i++) {
        if (!cs[i]->online) {
            ok = 0;
            if (verbose())
                fprintf(stderr, "sim %llu: client %d never logged in\n", (unsigned long long)seed, i);
        }
    }
    /* chaos */
    for (s = 0; s < chaos_s; s++) {
        uint64_t x = sim_rand(&r.sm) % 100u;
        node *v = nodes[sim_rand(&r.sm) % 5u];
        if (verbose() && x < 24) {
            const char *what = (x < 4 && v->up && v->kind != NK_AIO) || (x < 6 && v->up && v->kind == NK_AIO) ? "crash"
                               : x < 20 && !v->up                                                           ? "restart"
                               : v->up ? (v->sn->out.down ? "heal" : "partition")
                                       : NULL;
            if (what)
                fprintf(stderr, "t=%u: %s node %u\n", s, what, v->id);
        }
        if (x < 4 && v->up && v->kind != NK_AIO) {
            node_crash(v);
        } else if (x < 6 && v->up && v->kind == NK_AIO) {
            /* the core goes away: the data plane must keep moving */
            unsigned long long in0 = 0, in1 = 0;
            int k, healthy = 1, withc = 0;
            for (k = 2; k < 5; k++) {
                v2srv_stats vs;
                ctl_stats cs0 = stats_of(nodes[k]);
                /* the invariant is about edges that are members in good
                 * standing: registered, and every peer path up (an edge the
                 * core had just written off stays off until it is back) */
                healthy &= nodes[k]->up && !nodes[k]->sn->out.down && nodes[k]->sn->out.loss < 0.001 &&
                           cs0.registered && cs0.peers_up == cs0.peers;
                if (nodes[k]->v) {
                    v2srv_get_stats(nodes[k]->v, &vs);
                    withc += vs.sessions > 0;
                }
                in0 += stats_of(nodes[k]).states_in;
            }
            node_crash(v);
            run_for(&r, 3 * SEC);
            for (k = 2; k < 5; k++)
                in1 += stats_of(nodes[k]).states_in;
            if (healthy && withc >= 2 && in1 <= in0) {
                ok = 0;
                if (verbose())
                    fprintf(stderr, "sim %llu: positions stopped while the core was down\n",
                            (unsigned long long)seed);
            }
        } else if (x < 20 && !v->up) {
            node_restart(v);
        } else if (x < 24 && v->up) {
            v->sn->out.down = !v->sn->out.down; /* partition one way, or heal */
        } else if (x < 30) {
            if (verbose())
                fprintf(stderr, "t=%u: impair node %u\n", s, v->id);
            v->sn->out.loss = (double)(sim_rand(&r.sm) % 10u) / 100.0;
            v->sn->out.dup = 0.02;
            v->sn->out.reorder = 0.05;
            v->sn->out.reorder_us = 30 * MS;
            v->sn->out.delay_us = (sim_rand(&r.sm) % 40u) * MS;
        } else if (x < 34) {
            int k = (int)(sim_rand(&r.sm) % 6u) + 2;
            if (v2c_online(cs[k]->c) && cs[k]->fp_filed < 8) {
                snprintf(route[k], sizeof route[k], "R%d.%d", k, cs[k]->fp_filed + 1);
                if (file_plan(cs[k], route[k]) == 0) {
                    /* The node the client is connected to (the server of its
                     * current token): an edge it left may still hold a copy
                     * of the session until that times out. */
                    int q, at = -1;
                    v2c_resume rs;
                    int have = v2c_resume_get(cs[k]->c, sim_node_now(cs[k]->n), fake_unix(&r) / 1000, &rs) == 0;
                    for (q = 0; q < 5; q++)
                        if (nodes[q]->v && v2srv_has_session(nodes[q]->v, cs[k]->first_session) &&
                            (!have || tp_addr_eq(&rs.server.addr, &nodes[q]->addr)))
                            at = q;
                    cs[k]->fp_filed++;
                    cs[k]->fp_node[cs[k]->fp_filed] = at;
                    cs[k]->fp_crashes[cs[k]->fp_filed] = at >= 0 ? nodes[at]->crashes : 0;
                }
                if (verbose())
                    fprintf(stderr, "t=%u: client %d (%016llx) files %s on node %d\n", s, k,
                            (unsigned long long)cs[k]->session, route[k], cs[k]->fp_node[cs[k]->fp_filed]);
            }
        } else if (x < 37) {
            int k = (int)(sim_rand(&r.sm) % 2u);
            if (v2c_online(cs[k]->c))
                claim(cs[k], sim_rand(&r.sm) % 2u ? "EDDF_TWR" : "EDDF_APP");
        } else if (x < 75) {
            cl *t = cs[2 + sim_rand(&r.sm) % 4u];
            if (t->talk == 1)
                hush(t);
            else
                talk(t);
        }
        run_for(&r, 1 * SEC);
    }
    /* heal */
    for (i = 0; i < 5; i++) {
        nodes[i]->sn->out.down = 0;
        nodes[i]->sn->out.loss = 0;
        nodes[i]->sn->out.dup = 0;
        nodes[i]->sn->out.reorder = 0;
        nodes[i]->sn->out.delay_us = 0;
        if (!nodes[i]->up)
            node_restart(nodes[i]);
    }
    run_for(&r, 30 * SEC);
    if (!check_grants(&r)) {
        ok = 0;
        if (verbose())
            fprintf(stderr, "sim %llu: two owners of a sector under one term\n", (unsigned long long)seed);
    }
    for (i = 0; i < 8; i++) {
        cl *t = cs[i];
        if (!v2c_online(t->c) || t->session != t->first_session) {
            ok = 0;
            if (verbose())
                fprintf(stderr, "sim %llu: client %d %s (session %016llx, first %016llx)\n", (unsigned long long)seed,
                        i, v2c_online(t->c) ? "has a new session" : "is offline", (unsigned long long)t->session,
                        (unsigned long long)t->first_session);
        }
        /* The newest plan an edge accepted (a controller saw it) and that
         * edge did not die before the end: it is in the store (queued
         * through core outages and partitions, retried), or a later one.
         * A plan accepted by an edge that then died while it could not
         * reach the core is lost with it, by design. */
        while (r.acked_fp[i] > 0 && t->fp_node[r.acked_fp[i]] >= 0 &&
               nodes[t->fp_node[r.acked_fp[i]]]->crashes != t->fp_crashes[r.acked_fp[i]])
            r.acked_fp[i]--;
        if (r.acked_fp[i] > 0 && t->fp_node[r.acked_fp[i]] >= 0) {
            store_flightplan fp;
            const char *dot;
            int num = -1;
            if (store_fp_get(r.db, t->cid, t->label, &fp) == 0 && (dot = strstr(fp.plan, ".")) != NULL &&
                strstr(fp.plan, "R") != NULL)
                num = atoi(dot + 1);
            if (num < r.acked_fp[i]) {
                ok = 0;
                if (verbose())
                    fprintf(stderr, "sim %llu: client %d lost plan %d (store has %d)\n", (unsigned long long)seed, i,
                            r.acked_fp[i], num);
            }
        }
    }
    ok &= sim_voice(&r, nodes, cs, (unsigned long long)seed);
    /* pilots see each other again */
    for (i = 3; i < 8; i++) {
        if (!sees(cs[2], cs[i])) {
            ok = 0;
            if (verbose())
                fprintf(stderr, "sim %llu: client 2 does not see client %d\n", (unsigned long long)seed, i);
        }
    }
    if (!ok && verbose()) {
        for (i = 0; i < 5; i++) {
            ctl_stats st = stats_of(nodes[i]);
            fprintf(stderr, "  node %u up %d reg %d peers %u/%u relays %u/%u pubs %u remote %u sessions %u edges %u\n",
                    nodes[i]->id, nodes[i]->up, st.registered, st.peers_up, st.peers, st.relays_up, st.relays, st.pubs,
                    st.remote, st.sessions, st.edges_alive);
        }
        for (i = 0; i < 5; i++)
            if (nodes[i]->v)
                v2srv_each_local(nodes[i]->v, dump_sess, nodes[i]);
        log_set_level(LOG_INFO);
        for (i = 0; i < 5; i++)
            if (nodes[i]->c)
                ctl_dump(nodes[i]->c);
        for (i = 0; i < 8; i++) {
            int j;
            fprintf(stderr, "  client %d sees:", i);
            for (j = 0; j < 8; j++)
                if (j != i)
                    fprintf(stderr, " %d", sees(cs[i], cs[j]));
            fprintf(stderr, "\n");
        }
        for (i = 0; i < 8; i++)
            fprintf(stderr, "  client %d online %d session %016llx resumed %d failovers %d sees %lu\n", i,
                    v2c_online(cs[i]->c), (unsigned long long)cs[i]->session, cs[i]->resumed, cs[i]->failovers,
                    (unsigned long)v2c_count(cs[i]->c));
    }
    T_ASSERT(ok);
    rn_free(&r);
    return ok;
}

static void test_sim(void)
{
    const char *n = getenv("ROLES_SIM_SEEDS");
    const char *len = getenv("ROLES_SIM_SECONDS");
    int seeds = 2, i, bad = 0;
    int secs = 40;
    if (n && slice_to_int(slice_cstr(n), 1, 1000000, &seeds) != 0)
        seeds = 2;
    if (len && slice_to_int(slice_cstr(len), 1, 100000, &secs) != 0)
        secs = 40;
    const char *first = getenv("ROLES_SIM_FIRST");
    int from = 1;
    if (first && slice_to_int(slice_cstr(first), 1, 1000000, &from) != 0)
        from = 1;
    for (i = from; i < from + seeds; i++) {
        bad += !sim_roles_run((uint64_t)i * 7919u, (unsigned)secs);
        if (n && ((i - from + 1) % 10 == 0 || i == from + seeds - 1))
            fprintf(stderr, "sim-roles: %d/%d seeds, %d failed\n", i - from + 1, seeds, bad);
    }
}

static void run_case(const char *name, void (*fn)(void))
{
    const char *only = getenv("ROLES_TEST");
    if (only && strcmp(only, name) != 0)
        return;
    fn();
}

void suite_roles(void)
{
    log_set_level(verbose() ? LOG_INFO : LOG_ERROR);
    run_case("two_edges", test_two_edges);
    run_case("names", test_names);
    run_case("scope_rings", test_scope_rings);
    run_case("vis_centres", test_vis_centres);
    run_case("pressure", test_pressure);
    run_case("config", test_config);
    run_case("pressure_move", test_pressure_move);
    run_case("device", test_device_and_queries);
    run_case("p2p", test_p2p);
    run_case("sectors", test_sectors);
    run_case("rest", test_rest);
    run_case("failover", test_failover);
    run_case("killed", test_killed);
    run_case("account", test_account);
    run_case("drain", test_drain);
    run_case("core_busy", test_core_busy);
    run_case("stop_waiting", test_stop_waiting);
    run_case("core_checks", test_core_checks);
    run_case("core_guessed", test_core_guessed);
    run_case("network_name", test_network_name);
    run_case("token_key", test_token_key);
    run_case("first_key", test_first_key);
    run_case("core_restart", test_core_restart);
    run_case("partition", test_partition);
    run_case("relay", test_relay);
    run_case("backlog", test_backlog);
    run_case("map", test_map);
    run_case("sim", test_sim);
    log_set_level(LOG_INFO);
}

/* ---- voice between edges ------------------------------------------------------------------ */

/* t talks for so long, and everything about it arrives. */
static void say_for(rn *r, cl *t, uint64_t us)
{
    talk(t);
    run_for(r, us);
    hush(t);
    run_for(r, 300 * MS);
}

static cl *pilot(rn *r, node *at, int cid, const char *label, double lat, double lon, uint32_t khz)
{
    cl *t = add_client(r, at, cid, label, V2_ROLE_PILOT);
    fly(t, lat, lon, 3000.0, 0.0);
    tune(t, khz);
    return t;
}

static void nobody_wrong(rn *r)
{
    int i, k;
    for (i = 0; i < r->nc; i++) {
        T_EQ_INT(r->c[i].heard[i < HEARD ? i : 0].frames * (unsigned)(i < HEARD), 0); /* nobody hears their own voice */
        for (k = 0; k < HEARD; k++) {
            T_EQ_INT(r->c[i].heard[k].wrong, 0);
            T_EQ_INT(r->c[i].heard[k].twice, 0);
        }
    }
}

static void test_voice_edges(void)
{
    rn r;
    node *n1, *n2, *n3;
    cl *a, *b, *b2, *c, *far_;
    ctl_stats st, was;
    int i;
    T_CASE("roles: one talker is heard on two other edges, and each gets every frame once");
    rn_init(&r, 41);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 2 * SEC);
    a = pilot(&r, n1, 1004, "EIN1", 53.42, -6.27, 122800);
    b = pilot(&r, n2, 1005, "EIN2", 53.60, -6.27, 122800);
    b2 = pilot(&r, n2, 1006, "EIN3", 53.70, -6.27, 122805); /* another name of the same channel */
    c = pilot(&r, n3, 1007, "EIN4", 53.30, -6.27, 122800);
    far_ = pilot(&r, n3, 1008, "QFA5", -33.9, 151.2, 122800);
    run_for(&r, 5 * SEC);
    forget_all(&r);
    say_for(&r, a, 5 * SEC);
    T_ASSERT(a->said >= 249);
    T_EQ_INT(b->heard[0].frames, a->said);
    T_EQ_INT(b2->heard[0].frames, a->said);
    T_EQ_INT(c->heard[0].frames, a->said);
    T_EQ_INT(far_->heard[0].frames, 0);
    T_ASSERT(c->heard[0].gap <= 40 * MS);
    st = stats_of(n1);
    T_EQ_INT((long long)st.voice.frames_out, 2 * ((long long)a->said + 3)); /* one copy an edge, and the ENDs */
    T_EQ_INT((long long)st.voice.frames_in, 0);
    T_EQ_INT(st.voice.tx_out, 0);
    st = stats_of(n2);
    T_EQ_INT((long long)st.voice.frames_out, 0); /* what came from an edge goes to none */
    T_EQ_INT((long long)st.voice.frames_in, a->said);
    T_EQ_INT((long long)(st.voice.dropped_unknown + st.voice.dropped_limit + st.voice.dropped_malformed), 0);
    {
        buf mt;
        char want[96];
        buf_init(&mt, 1u << 20);
        ctl_metrics(n1->c, &mt);
        buf_putc(&mt, '\0');
        snprintf(want, sizeof want, "\nopenfsd_edge_voice_frames_total{dir=\"out\"} %llu\n", stats_of(n1).voice.frames_out);
        T_ASSERT(strstr(mt.p, want) != NULL);
        T_ASSERT(strstr(mt.p, "openfsd_edge_voice_dropped_total{reason=\"malformed\"} 0\n") != NULL);
        buf_free(&mt);
    }
    /* who it is came along */
    T_EQ_INT(v2c_callsign(b->c, a->session, NULL) != NULL, 1);
    T_EQ_STR(v2c_callsign(b->c, a->session, NULL), "EIN1");
    nobody_wrong(&r);

    T_CASE("roles: everybody talks at once, and across");
    forget_all(&r);
    talk(a);
    run_for(&r, 1 * SEC);
    hush(a);
    talk(b);
    run_for(&r, 1 * SEC);
    hush(b);
    talk(c);
    run_for(&r, 1 * SEC);
    hush(c);
    run_for(&r, 300 * MS);
    /* whoever is still ending, or begins, does not hear */
    T_ASSERT(b->heard[a->idx].frames + 2 >= a->said && b->heard[a->idx].frames <= a->said);
    T_ASSERT(a->heard[b->idx].frames + 5 >= b->said && a->heard[b->idx].frames <= b->said);
    T_EQ_INT(b2->heard[b->idx].frames, b->said);
    T_EQ_INT(a->heard[c->idx].frames, c->said);
    T_ASSERT(b->heard[c->idx].frames + 5 >= c->said);
    nobody_wrong(&r);

    T_CASE("roles: an edge where nobody listens any more, or nobody can hear it, gets nothing");
    tune(c, 118600);
    run_for(&r, 25 * SEC);
    was = stats_of(n1);
    forget_all(&r);
    say_for(&r, a, 2 * SEC);
    st = stats_of(n1);
    T_EQ_INT((long long)(st.voice.frames_out - was.voice.frames_out), (long long)a->said + 3); /* edge 2 only: the
                                                             * other one listens on this channel in Sydney */
    T_EQ_INT(c->heard[0].frames, 0);

    T_CASE("roles: whoever tunes in the middle of a transmission hears the rest");
    forget_all(&r);
    talk(a);
    run_for(&r, 1 * SEC);
    tune(c, 122800);
    run_for(&r, 2 * SEC);
    hush(a);
    run_for(&r, 300 * MS);
    T_ASSERT(c->heard[0].frames > 90);
    nobody_wrong(&r);

    T_CASE("roles: HF is sent everywhere somebody listens");
    tune(a, 8891);
    tune(far_, 8891);
    run_for(&r, 1 * SEC);
    was = stats_of(n1);
    forget_all(&r);
    say_for(&r, a, 1 * SEC);
    st = stats_of(n1);
    T_EQ_INT((long long)(st.voice.frames_out - was.voice.frames_out), (long long)a->said + 3);

    T_CASE("roles: gone listeners are forgotten");
    for (i = 0; i < r.nc; i++)
        tune(&r.c[i], 0);
    run_for(&r, 40 * SEC);
    st = stats_of(n1);
    T_EQ_INT(st.voice.own_cells, 0);
    T_EQ_INT(st.voice.peer_cells, 0);
    rn_free(&r);
}

static void test_voice_loss(void)
{
    rn r;
    node *n1, *n2;
    cl *a, *b;
    ctl_stats st, was;
    uint32_t lost;
    T_CASE("roles: a link that loses packets carries every frame twice, and one that does not, once");
    rn_init(&r, 42);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    a = pilot(&r, n1, 1004, "EIN1", 53.42, -6.27, 122800);
    b = pilot(&r, n2, 1005, "EIN2", 53.60, -6.27, 122800);
    run_for(&r, 4 * SEC);
    forget_all(&r);
    say_for(&r, a, 5 * SEC);
    st = stats_of(n1);
    T_EQ_INT(st.voice.lossy, 0);
    T_EQ_INT(b->heard[0].frames, a->said);
    /* only the way from edge 1 loses: a's own way, and b's from its edge, are clean */
    n1->sn->out.loss = 0.05;
    say_for(&r, a, 6 * SEC);
    st = stats_of(n1);
    T_EQ_INT(st.voice.lossy, 1);
    forget_all(&r);
    was = stats_of(n1);
    say_for(&r, a, 20 * SEC);
    st = stats_of(n1);
    lost = a->said - b->heard[0].frames;
    if (verbose())
        fprintf(stderr, "roles: 5 %% loss: %u of %u frames missing, %llu bytes a frame\n", lost, a->said,
                (st.voice.bytes_out - was.voice.bytes_out) / a->said);
    T_ASSERT(lost * 100u < a->said); /* 5 % of 5 %, not 5 % */
    n1->sn->out.loss = 0;
    say_for(&r, a, 20 * SEC);
    st = stats_of(n1);
    T_EQ_INT(st.voice.lossy, 0);
    nobody_wrong(&r);
    rn_free(&r);
}

static void test_voice_relay(void)
{
    rn r;
    node *n2, *n3, *rl;
    cl *b, *c;
    ctl_stats st;
    uint64_t gap;
    T_CASE("roles: voice through a relay, and around it when it dies");
    rn_init(&r, 43);
    (void)add_node(&r, NK_AIO, 1, "eu");
    rl = add_node(&r, NK_RELAY, 9, "eu");
    n2 = add_node(&r, NK_EDGE, 2, "na");
    n3 = add_node(&r, NK_EDGE, 3, "eu");
    run_for(&r, 3 * SEC);
    b = pilot(&r, n2, 1005, "EIN2", 53.42, -6.27, 122800);
    c = pilot(&r, n3, 1006, "EIN3", 53.60, -6.27, 122800);
    run_for(&r, 5 * SEC);
    forget_all(&r);
    say_for(&r, b, 2 * SEC);
    T_EQ_INT(c->heard[0].frames, b->said);
    st = stats_of(rl);
    T_EQ_INT((long long)st.relayed_voice, (long long)b->said + 3);
    T_EQ_INT((long long)st.relay_voice_drops, 0);
    forget_all(&r);
    talk(b);
    run_for(&r, 1 * SEC);
    node_crash(rl);
    run_for(&r, 3 * SEC);
    gap = c->heard[0].gap;
    if (verbose())
        fprintf(stderr, "roles: relay lost: heard again after %.0f ms\n", (double)gap / 1e3);
    T_ASSERT(gap > 100 * MS && gap <= 1100 * MS);
    /* and back, without anybody noticing */
    node_restart(rl);
    c->heard[0].gap = 0;
    run_for(&r, 10 * SEC);
    hush(b);
    run_for(&r, 300 * MS);
    st = stats_of(rl);
    T_ASSERT(st.relayed_voice > 100);
    T_ASSERT(c->heard[0].gap <= 60 * MS);
    nobody_wrong(&r);
    rn_free(&r);
}

static void test_voice_old(void)
{
    rn r;
    node *n1, *n2, *n3;
    cl *a, *b, *c;
    ctl_stats st;
    int i;
    T_CASE("roles: an edge of an older release gets no voice, and does not break");
    rn_init(&r, 45);
    g_next_no_voice = 0;
    n1 = add_node(&r, NK_AIO, 1, NULL);
    g_next_no_voice = 1;
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    g_next_no_voice = 0;
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 2 * SEC);
    a = pilot(&r, n1, 1004, "EIN1", 53.42, -6.27, 122800);
    b = pilot(&r, n2, 1005, "EIN2", 53.60, -6.27, 122800);
    c = pilot(&r, n3, 1006, "EIN3", 53.50, -6.27, 122800);
    run_for(&r, 5 * SEC);
    forget_all(&r);
    say_for(&r, a, 3 * SEC);
    T_EQ_INT(c->heard[0].frames, a->said);
    T_EQ_INT(b->heard[0].frames, 0);
    st = stats_of(n1);
    T_EQ_INT((long long)st.voice.frames_out, (long long)a->said + 3);
    T_EQ_INT((long long)st.path_switches, 0);
    T_EQ_INT(st.peers_up, 2);
    st = stats_of(n2);
    T_EQ_INT(st.voice.on, 0);
    T_EQ_INT((long long)st.path_switches, 0);
    T_ASSERT(sees(a, b) && sees(b, a) && sees(b, c));
    T_CASE("roles: it is updated, and hears");
    node_crash(n2);
    n2->no_voice = 0;
    node_restart(n2);
    for (i = 0; i < 40 && !(b->resumed && b->online); i++)
        run_for(&r, 1 * SEC);
    run_for(&r, 3 * SEC);
    forget_all(&r);
    say_for(&r, a, 1 * SEC);
    T_EQ_INT(b->heard[0].frames, a->said);
    rn_free(&r);
    T_CASE("roles: a relay of an older release: voice goes around it");
    rn_init(&r, 44);
    n1 = add_node(&r, NK_AIO, 1, "eu");
    g_next_no_voice = 1;
    n2 = add_node(&r, NK_RELAY, 9, "eu");
    g_next_no_voice = 0;
    n3 = add_node(&r, NK_EDGE, 3, "na");
    run_for(&r, 3 * SEC);
    a = pilot(&r, n1, 1004, "EIN1", 53.42, -6.27, 122800);
    c = pilot(&r, n3, 1006, "EIN3", 53.50, -6.27, 122800);
    run_for(&r, 5 * SEC);
    forget_all(&r);
    say_for(&r, a, 1 * SEC);
    T_EQ_INT(c->heard[0].frames, a->said);
    st = stats_of(n2);
    T_ASSERT(st.relayed_dgrams > 0); /* everything else still takes it */
    T_EQ_INT((long long)st.relayed_voice, 0);
    rn_free(&r);
}

static void test_voice_failures(void)
{
    rn r;
    node *n1, *n2, *n3;
    cl *a, *b, *c;
    v2srv_stats vs;
    uint64_t at;
    int i;
    T_CASE("roles: the talker's edge dies in the middle of a word");
    rn_init(&r, 46);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 2 * SEC);
    a = pilot(&r, n1, 1004, "EIN1", 53.42, -6.27, 122800);
    b = pilot(&r, n2, 1005, "EIN2", 53.60, -6.27, 122800);
    c = pilot(&r, n3, 1006, "EIN3", 53.50, -6.27, 122800);
    run_for(&r, 5 * SEC);
    forget_all(&r);
    talk(b);
    run_for(&r, 1 * SEC);
    T_ASSERT(a->heard[1].frames > 40 && c->heard[1].frames > 40);
    node_crash(n2);
    run_for(&r, 700 * MS);
    v2srv_get_stats(n1->v, &vs);
    T_EQ_INT((long long)vs.voice_transmitting, 0); /* nothing is stuck */
    for (i = 0; i < 100 && b->resumed == 0; i++)
        run_for(&r, 100 * MS);
    T_EQ_INT(b->resumed, 1);
    at = b->online_at;
    a->heard[1].first = c->heard[1].first = 0;
    a->heard[1].frames = c->heard[1].frames = 0;
    run_for(&r, 2 * SEC);
    T_ASSERT(a->heard[1].frames > 40 && c->heard[1].frames > 40); /* the button is still held */
    if (verbose())
        fprintf(stderr, "roles: talker resumed: heard %.0f and %.0f ms after it was online\n",
                (double)(int64_t)(a->heard[1].first - at) / 1e3, (double)(int64_t)(c->heard[1].first - at) / 1e3);
    hush(b);
    run_for(&r, 300 * MS);

    T_CASE("roles: the listener's edge restarts while somebody talks");
    node_restart(n2);
    run_for(&r, 5 * SEC);
    forget_all(&r);
    talk(a);
    run_for(&r, 1 * SEC);
    node_crash(n3);
    run_for(&r, 200 * MS);
    node_restart(n3);
    for (i = 0; i < 200 && c->resumed == 0; i++)
        run_for(&r, 100 * MS);
    T_EQ_INT(c->resumed, 1);
    c->heard[0].first = 0;
    c->heard[0].frames = 0;
    run_for(&r, 2 * SEC);
    T_ASSERT(c->heard[0].frames > 40);
    if (verbose())
        fprintf(stderr, "roles: listener resumed: hears %.0f ms after it was online\n",
                (double)(int64_t)(c->heard[0].first - c->online_at) / 1e3);
    hush(a);
    run_for(&r, 300 * MS);

    T_CASE("roles: somebody new on the edge that has just started");
    {
        node *n4 = add_node(&r, NK_EDGE, 4, NULL);
        cl *d;
        run_for(&r, 3 * SEC);
        d = pilot(&r, n4, 1007, "EIN4", 53.45, -6.27, 122800);
        run_for(&r, 4 * SEC);
        talk(a);
        run_for(&r, 1 * SEC);
        T_ASSERT(d->heard[0].frames > 40);
        node_crash(n4);
        run_for(&r, 50 * MS);
        node_restart(n4); /* before anybody has noticed */
        at = r.sm.now;
        for (i = 0; i < 200 && d->resumed == 0; i++)
            run_for(&r, 100 * MS);
        d->heard[0].first = 0;
        d->heard[0].frames = 0;
        run_for(&r, 2 * SEC);
        T_ASSERT(d->heard[0].frames > 40);
        if (verbose())
            fprintf(stderr, "roles: edge restarted at once: online %.0f ms later, hears %.0f ms after that\n",
                    (double)(d->online_at - at) / 1e3, (double)(int64_t)(d->heard[0].first - d->online_at) / 1e3);
        hush(a);
        run_for(&r, 300 * MS);

        T_CASE("roles: an edge restarts, and somebody new is there before its old clients");
        talk(a);
        node_crash(n4);
        run_for(&r, 50 * MS);
        node_restart(n4);
        at = r.sm.now;
        run_for(&r, 100 * MS);
        d = pilot(&r, n4, 1008, "EIN5", 53.45, -6.27, 122800);
        for (i = 0; i < 100 && d->heard[0].frames == 0; i++)
            run_for(&r, 50 * MS);
        if (verbose())
            fprintf(stderr, "roles: new client online %.0f ms after the restart, hears %.0f ms after that\n",
                    (double)(d->online_at - at) / 1e3, (double)(int64_t)(d->heard[0].first - d->online_at) / 1e3);
        T_ASSERT(d->heard[0].frames > 0 && d->heard[0].first - d->online_at < 1100 * MS);
        hush(a);
        run_for(&r, 300 * MS);
    }
    nobody_wrong(&r);
    rn_free(&r);
}

static void test_voice_link(void)
{
    rn r;
    node *n1, *n2, *n3, *rl;
    cl *b, *c;
    T_CASE("roles: the way between two edges breaks while somebody talks: voice goes through the relay");
    rn_init(&r, 47);
    n1 = add_node(&r, NK_AIO, 1, "eu");
    rl = add_node(&r, NK_RELAY, 9, "eu");
    n2 = add_node(&r, NK_EDGE, 2, "eu");
    n3 = add_node(&r, NK_EDGE, 3, "eu");
    run_for(&r, 3 * SEC);
    b = pilot(&r, n2, 1005, "EIN2", 53.42, -6.27, 122800);
    c = pilot(&r, n3, 1006, "EIN3", 53.60, -6.27, 122800);
    run_for(&r, 5 * SEC);
    forget_all(&r);
    talk(b);
    run_for(&r, 1 * SEC);
    T_ASSERT(c->heard[0].gap <= 40 * MS);
    T_EQ_INT((long long)stats_of(rl).relayed_voice, 0);
    g_cut_a = &n2->addr;
    g_cut_b = &n3->addr;
    r.sm.pass = cut_pass;
    run_for(&r, 3 * SEC);
    if (verbose())
        fprintf(stderr, "roles: link lost: heard again after %.0f ms\n", (double)c->heard[0].gap / 1e3);
    T_ASSERT(c->heard[0].gap > 100 * MS && c->heard[0].gap <= 1100 * MS);
    T_ASSERT(stats_of(rl).relayed_voice > 50);
    c->heard[0].gap = 0;
    r.sm.pass = NULL;
    run_for(&r, 10 * SEC); /* and back */
    T_ASSERT(c->heard[0].gap <= 60 * MS);
    hush(b);
    run_for(&r, 300 * MS);
    nobody_wrong(&r);

    T_CASE("roles: the core is gone: voice between edges carries on");
    node_crash(n1);
    run_for(&r, 6 * SEC);
    forget_all(&r);
    say_for(&r, b, 2 * SEC);
    T_EQ_INT(c->heard[0].frames, b->said);
    rn_free(&r);
}

static void test_voice_drain(void)
{
    rn r;
    node *n1, *n2, *n3;
    cl *a, *b, *c;
    uint64_t bs;
    T_CASE("roles: an edge drains while its clients talk and listen");
    rn_init(&r, 48);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 2 * SEC);
    a = pilot(&r, n1, 1004, "EIN1", 53.42, -6.27, 122800);
    b = pilot(&r, n2, 1005, "EIN2", 53.60, -6.27, 122800);
    c = pilot(&r, n2, 1006, "EIN3", 53.50, -6.27, 122800);
    run_for(&r, 5 * SEC);
    forget_all(&r);
    bs = b->session;
    talk(b);
    run_for(&r, 1 * SEC);
    T_EQ_INT((long long)ctl_to_move(n2->c), 2);
    ctl_drain(n2->c);
    run_for(&r, 3 * SEC);
    T_EQ_INT((long long)ctl_to_move(n2->c), 0); /* it can stop: src/main.c waits for this */
    run_for(&r, 1 * SEC);
    T_EQ_INT(b->resumed, 1);
    T_EQ_INT(c->resumed, 1);
    T_EQ_INT((long long)b->session, (long long)bs);
    if (verbose())
        fprintf(stderr, "roles: drain: %.0f ms without voice at one that stayed, %.0f ms at one that moved too\n",
                (double)a->heard[1].gap / 1e3, (double)c->heard[1].gap / 1e3);
    T_ASSERT(a->heard[1].gap < 1100 * MS);
    T_ASSERT(c->heard[1].gap < 1500 * MS);
    T_ASSERT(r.sm.now - a->heard[1].at < 60 * MS && r.sm.now - c->heard[1].at < 60 * MS);
    hush(b);
    run_for(&r, 300 * MS);
    nobody_wrong(&r); /* b's own words come back from its old edge to nobody */
    (void)n3;
    rn_free(&r);
}

static void test_voice_coupling(void)
{
    rn r;
    node *n1, *n2, *n3;
    cl *a, *b, *ctr;
    v2_msg m;
    v2_site site[2];
    v2c_radio rd[2];
    ctl_stats st;
    T_CASE("roles: talker, coupling controller and listener on three edges");
    rn_init(&r, 49);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 2 * SEC);
    a = pilot(&r, n1, 1004, "EIN1", 53.4, -6.3, 124650);
    b = pilot(&r, n2, 1005, "BAW2", 57.4, -6.3, 132150);
    ctr = add_client(&r, n3, 1006, "EISN_CTR", V2_ROLE_ATC);
    run_for(&r, 2 * SEC);
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    m.u.atc_config.facility = 5;
    m.u.atc_config.range_nm = 150;
    m.u.atc_config.nfreq = 2;
    m.u.atc_config.freq_khz[0] = 124650;
    m.u.atc_config.freq_khz[1] = 132150;
    T_EQ_INT(v2c_send(ctr->c, &m), 0);
    fly(ctr, 53.4, -6.3, 0.0, 0.0);
    memset(site, 0, sizeof site);
    site[0].id = 1;
    site[0].ref = V2_SITE_AGL;
    site[0].lat_e7 = 534000000;
    site[0].lon_e7 = -63000000;
    site[0].height_ft = 100;
    site[1] = site[0];
    site[1].id = 2;
    site[1].lat_e7 = 574000000;
    T_EQ_INT(v2c_voice_sites(ctr->c, site, 2, sim_node_now(ctr->n)), 0);
    memset(rd, 0, sizeof rd);
    rd[0].freq_khz = 124650;
    rd[1].freq_khz = 132150;
    rd[1].index = 1;
    rd[0].flags = rd[1].flags = RXTX;
    rd[0].nsites = rd[1].nsites = 1;
    rd[0].site[0] = 1;
    rd[1].site[0] = 2;
    T_EQ_INT(v2c_voice_radios(ctr->c, rd, 2, sim_node_now(ctr->n)), 0);
    ctr->on = 3;
    run_for(&r, 3 * SEC);
    forget_all(&r);
    say_for(&r, a, 1 * SEC);
    T_EQ_INT(ctr->heard[0].frames, a->said);
    T_EQ_INT(b->heard[0].frames, 0); /* not coupled, and far away */
    rd[0].group = rd[1].group = 1;
    T_EQ_INT(v2c_voice_radios(ctr->c, rd, 2, sim_node_now(ctr->n)), 0);
    run_for(&r, 1 * SEC);
    st = stats_of(n1);
    T_EQ_INT(st.voice.peer_couplers, 1);
    T_EQ_INT((int)stats_of(n3).voice.own_couplers, 1);
    forget_all(&r);
    say_for(&r, a, 1 * SEC);
    T_EQ_INT(b->heard[0].frames, a->said);
    T_EQ_INT(b->heard[0].coupled, 1);
    T_EQ_INT(ctr->heard[0].frames, a->said);
    T_EQ_INT(a->heard[0].frames, 0);
    /* the other way, and while the controller talks it repeats nobody */
    say_for(&r, b, 1 * SEC);
    T_EQ_INT(a->heard[1].frames, b->said);
    forget_all(&r);
    talk(ctr);
    run_for(&r, 500 * MS);
    say_for(&r, a, 1 * SEC);
    T_EQ_INT(b->heard[0].frames, 0);
    T_ASSERT(b->heard[2].frames > 60);
    hush(ctr);
    run_for(&r, 300 * MS);
    /* it uncouples, or goes */
    rd[0].group = rd[1].group = 0;
    T_EQ_INT(v2c_voice_radios(ctr->c, rd, 2, sim_node_now(ctr->n)), 0);
    run_for(&r, 500 * MS);
    st = stats_of(n1);
    T_EQ_INT(st.voice.peer_couplers, 0);
    rd[0].group = rd[1].group = 1;
    T_EQ_INT(v2c_voice_radios(ctr->c, rd, 2, sim_node_now(ctr->n)), 0);
    run_for(&r, 500 * MS);
    T_EQ_INT((int)stats_of(n1).voice.peer_couplers, 1);
    node_crash(n3);
    run_for(&r, 6 * SEC);
    T_EQ_INT(ctr->resumed, 1); /* on edge 1 or 2: the other one knows it as a peer's */
    T_EQ_INT(v2c_send(ctr->c, &m), 0); /* its frequencies: the client core does not keep them */
    run_for(&r, 1 * SEC);
    T_EQ_INT((int)(stats_of(n1).voice.peer_couplers + stats_of(n2).voice.peer_couplers), 1);
    T_EQ_INT((int)(stats_of(n1).voice.own_couplers + stats_of(n2).voice.own_couplers), 1);
    forget_all(&r);
    say_for(&r, a, 1 * SEC);
    T_EQ_INT(b->heard[0].frames, a->said);
    nobody_wrong(&r);
    rn_free(&r);
}

/* 400 people of edge 1 talk at the same time: as its v2 server would say it. */
static void test_voice_many(void)
{
    rn r;
    node *n1, *n2;
    ctl_stats st, was;
    v2srv_config vc;
    v2srv_voice_place p;
    v2srv_voice_radio q;
    v2srv_voice_tx t;
    unsigned i, f;
    T_CASE("roles: many talkers share datagrams, and a link has room for them");
    rn_init(&r, 51);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    (void)pilot(&r, n2, 1005, "EIN2", 53.60, -6.27, 122800);
    run_for(&r, 4 * SEC);
    memset(&vc, 0, sizeof vc);
    edge_voice_hooks(&vc);
    memset(&q, 0, sizeof q);
    memset(&t, 0, sizeof t);
    p.lat = deg_lat(53.4);
    p.lon = deg_lon(-6.3);
    p.alt_cm = 300000;
    q.freq_khz = 122800;
    q.nplaces = 1;
    q.place = &p;
    t.kind = V2_ROLE_PILOT;
    t.label = "XXX1";
    t.nradios = 1;
    t.radio = &q;
    was = stats_of(n1);
    for (f = 0; f < 50; f++) {
        for (i = 0; i < 400; i++) {
            v2_voice_audio au;
            uint8_t fr[60], tail[V2_VOICE_TAIL_MAX];
            size_t n;
            memset(&au, 0, sizeof au);
            say_frame(1, (uint16_t)f, fr);
            au.seq = (uint16_t)f;
            au.n = 1;
            au.frame[0] = slice_make((const char *)fr, sizeof fr);
            n = v2_voice_put_tail(tail, sizeof tail, &au);
            t.tx = i + 1u;
            t.session = 0x0001000000100000ull + i;
            if (f == 0)
                vc.hooks.voice(n1->c, V2SRV_VOICE_BEGIN, &t, 0, NULL, 0);
            vc.hooks.voice(n1->c, V2SRV_VOICE_FRAME, &t, 1, tail, n);
        }
        vc.hooks.voice(n1->c, V2SRV_VOICE_FLUSH, NULL, 0, NULL, 0);
        run_for(&r, 20 * MS);
    }
    st = stats_of(n1);
    T_EQ_INT((long long)(st.voice.frames_out - was.voice.frames_out), 50 * 400);
    T_ASSERT((st.voice.datagrams_out - was.voice.datagrams_out) * 10u < 50u * 400u);
    T_ASSERT(st.voice.bytes_out - was.voice.bytes_out > 1300000u); /* a client's connection may send 512 KiB/s */
    T_EQ_INT((long long)stats_of(n2).voice.frames_in, 50 * 400);
    T_EQ_INT(stats_of(n2).voice.tx_in, 400);
    for (i = 0; i < 400; i++) {
        t.tx = i + 1u;
        t.session = 0x0001000000100000ull + i;
        vc.hooks.voice(n1->c, V2SRV_VOICE_END, &t, 0, NULL, 0);
    }
    vc.hooks.voice(n1->c, V2SRV_VOICE_FLUSH, NULL, 0, NULL, 0);
    run_for(&r, 4 * SEC);
    T_EQ_INT(stats_of(n1).voice.tx_out, 0);
    T_EQ_INT(stats_of(n2).voice.tx_in, 0);
    rn_free(&r);
}

/* A controller with as many radios and antennas as there can be: more than
 * one datagram has room for. */
static void test_voice_wide(void)
{
    static v2srv_voice_place at[2][V2_MAX_SITES];
    rn r;
    node *n1, *n2;
    cl *a, *b;
    v2srv_config vc;
    v2srv_voice_radio q[32];
    v2srv_voice_tx t;
    uint8_t info[VW_INFO_MAX];
    unsigned i, f;
    T_CASE("roles: 32 radios with 64 sites each arrive whole");
    rn_init(&r, 52);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    a = pilot(&r, n2, 1005, "EIN2", 53.60, -6.27, 122800); /* near the last site */
    b = pilot(&r, n2, 1006, "EIN3", 53.60, -6.27, 118100); /* a radio without that site */
    run_for(&r, 4 * SEC);
    memset(&vc, 0, sizeof vc);
    edge_voice_hooks(&vc);
    memset(q, 0, sizeof q);
    memset(&t, 0, sizeof t);
    for (i = 0; i < V2_MAX_SITES; i++) {
        at[0][i].lat = deg_lat(-34.0 + 0.1 * i); /* Australia */
        at[0][i].lon = deg_lon(148.0);
        at[0][i].alt_cm = 5000;
        at[1][i] = at[0][i];
    }
    at[0][V2_MAX_SITES - 1].lat = deg_lat(53.4);
    at[0][V2_MAX_SITES - 1].lon = deg_lon(-6.3);
    for (i = 0; i < 32; i++) {
        q[i].freq_khz = i == 31 ? 122800 : 118000 + 100 * i;
        q[i].ground = 1;
        q[i].nplaces = i == 31 ? V2_MAX_SITES : V2_MAX_SITES - 1;
        q[i].place = at[i != 31];
    }
    t.tx = 77;
    t.session = 0x0001000000100000ull;
    t.kind = V2_ROLE_ATC;
    t.label = "EIDW_W_CTR";
    t.nradios = 32;
    t.radio = q;
    T_ASSERT(vw_info_put(info, sizeof info, &t) > TP_MAX_VOICE);
    vc.hooks.voice(n1->c, V2SRV_VOICE_BEGIN, &t, 0, NULL, 0);
    for (f = 0; f < 50; f++) {
        v2_voice_audio au;
        uint8_t fr[60], tail[V2_VOICE_TAIL_MAX];
        size_t n;
        memset(&au, 0, sizeof au);
        say_frame(5, (uint16_t)f, fr);
        au.seq = (uint16_t)f;
        au.n = 1;
        au.frame[0] = slice_make((const char *)fr, sizeof fr);
        n = v2_voice_put_tail(tail, sizeof tail, &au);
        vc.hooks.voice(n1->c, V2SRV_VOICE_FRAME, &t, 1, tail, n);
        vc.hooks.voice(n1->c, V2SRV_VOICE_FLUSH, NULL, 0, NULL, 0);
        run_for(&r, 20 * MS);
    }
    T_ASSERT(a->heard[5].frames >= 48); /* it travels by itself: the first frame may overtake it */
    T_EQ_INT(b->heard[5].frames, 0);
    T_EQ_INT((long long)stats_of(n2).voice.dropped_malformed, 0);
    rn_free(&r);
}

/* ---- a hostile or broken edge --------------------------------------------------------------- */

/* A VOICE frame straight from x to edge id, as if its voice.c had made it. */
static int raw_voice(node *x, uint16_t id, uint8_t type, const uint8_t *body, size_t n)
{
    ctl_edge *e = x->c->edge;
    v2srv_voice_out o;
    size_t i;
    for (i = 0; i < e->npeers; i++)
        if (e->peers[i]->id == id && e->peers[i]->out != NULL && e->peers[i]->out->up) {
            o.conn = e->peers[i]->out->conn;
            o.type = type;
            o.body = body;
            o.len = n;
            v2srv_voice_link(x->v, &o, 1);
            return 0;
        }
    return -1;
}

static uint32_t inc_to(node *x, uint16_t id)
{
    ctl_edge *e = x->c->edge;
    size_t i;
    for (i = 0; i < e->npeers; i++)
        if (e->peers[i]->id == id)
            return plane_my_inc(e, e->peers[i]);
    return 0;
}

static size_t raw_info(uint8_t *to, size_t cap, uint64_t session)
{
    v2srv_voice_place p;
    v2srv_voice_radio q;
    v2srv_voice_tx t;
    memset(&q, 0, sizeof q);
    memset(&t, 0, sizeof t);
    p.lat = deg_lat(53.4);
    p.lon = deg_lon(-6.3);
    p.alt_cm = 100000;
    q.freq_khz = 122800;
    q.nplaces = 1;
    q.place = &p;
    t.session = session;
    t.kind = V2_ROLE_PILOT;
    t.label = "XXX1";
    t.nradios = 1;
    t.radio = &q;
    return vw_info_put(to, cap, &t);
}

static void test_voice_hostile(void)
{
    rn r;
    node *n1, *n2;
    cl *a, *b;
    ctl_stats st, was;
    v2srv_stats vs;
    uint8_t p[TP_MAX_VOICE], info[256];
    size_t ni, i, n;
    uint32_t inc;
    unsigned tx;
    T_CASE("roles: a client cannot put voice on a link's path");
    rn_init(&r, 50);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    a = pilot(&r, n1, 1004, "EIN1", 53.42, -6.27, 122800);
    b = pilot(&r, n2, 1005, "EIN2", 53.60, -6.27, 122800);
    run_for(&r, 4 * SEC);
    inc = inc_to(n2, 1);
    ni = raw_info(info, sizeof info, 0x000200000000aaaaull);
    T_ASSERT(ni > 0);
    vw_head_put(p, inc, 1);
    vw_rec_put(p + VW_HEAD, VW_INFO, 7, ni);
    memcpy(p + VW_HEAD + VW_REC, info, ni);
    n = VW_HEAD + VW_REC + ni;
    {
        uint8_t pk[V2_MAX_PACKET];
        tp_addr to;
        size_t k = tp_conn_voice(b->c->conn, sim_node_now(b->n), CTD_VOICE, p, n, pk, sizeof pk, &to);
        T_ASSERT(k > 0);
        sim_transmit(&r.sm, b->n, &to, pk, k);
    }
    run_for(&r, 100 * MS);
    st = stats_of(n2);
    T_EQ_INT((long long)st.voice.datagrams_in, 0);
    T_EQ_INT(st.voice.tx_in, 0);
    v2srv_get_stats(n2->v, &vs);
    T_EQ_INT((long long)vs.voice_dropped[V2SRV_VDROP_MALFORMED], 1);

    T_CASE("roles: broken voice from an edge");
    was = stats_of(n1);
    for (i = 0; i < n; i++) { /* cut anywhere */
        uint8_t q[TP_MAX_VOICE];
        memcpy(q, p, n);
        if (i > VW_HEAD + VW_REC) /* a record whose info is cut, not the datagram */
            vw_rec_put(q + VW_HEAD, VW_INFO, 7, i - VW_HEAD - VW_REC);
        T_EQ_INT(raw_voice(n2, 1, CTD_VOICE, q, i), 0);
        run_for(&r, 1 * MS);
    }
    st = stats_of(n1);
    T_EQ_INT(st.voice.tx_in, 0);
    T_EQ_INT((long long)(st.voice.dropped_malformed + st.voice.dropped_unknown - was.voice.dropped_malformed -
                         was.voice.dropped_unknown), (long long)n - 1); /* VW_HEAD bytes alone are an empty datagram */
    was = st;
    vw_head_put(p, inc + 8u, 1); /* of a life that never was */
    T_EQ_INT(raw_voice(n2, 1, CTD_VOICE, p, n), 0);
    vw_head_put(p, inc, 2);
    T_EQ_INT(raw_voice(n2, 1, CTD_RELAY, p, n), 0); /* only a relay relays */
    T_EQ_INT(raw_voice(n2, 1, 0x7f, p, n), 0);
    run_for(&r, 100 * MS);
    st = stats_of(n1);
    T_EQ_INT(st.voice.tx_in, 0);
    T_EQ_INT((long long)(st.voice.dropped_unknown - was.voice.dropped_unknown), 1);
    T_EQ_INT((long long)(st.voice.dropped_malformed - was.voice.dropped_malformed), 2);
    /* a frame that is none, of a transmission that is known */
    T_EQ_INT(raw_voice(n2, 1, CTD_VOICE, p, n), 0);
    vw_rec_put(p + VW_HEAD, VW_ONE, 7, 5);
    memset(p + VW_HEAD + VW_REC, 0xff, 5);
    T_EQ_INT(raw_voice(n2, 1, CTD_VOICE, p, VW_HEAD + VW_REC + 5u), 0);
    run_for(&r, 100 * MS);
    T_EQ_INT((long long)(stats_of(n1).voice.dropped_malformed - st.voice.dropped_malformed), 1);
    T_EQ_INT(a->heard[1].frames, 0);

    T_CASE("roles: an edge with too many transmissions, and one that sends too fast");
    was = stats_of(n1);
    for (i = 1; i <= 4500 + 2500; i++) {
        tx = i <= 2500 ? (unsigned)i : (unsigned)i - 2500u; /* those again, or they are forgotten */
        ni = raw_info(info, sizeof info, 0x000200000000bbbbull + tx);
        vw_rec_put(p + VW_HEAD, VW_INFO, (uint16_t)(tx + 100u), ni);
        memcpy(p + VW_HEAD + VW_REC, info, ni);
        T_EQ_INT(raw_voice(n2, 1, CTD_VOICE, p, VW_HEAD + VW_REC + ni), 0);
        if (i % 50 == 0) /* 1,024 at once, then 1,000 a second */
            run_for(&r, (i < 1000 || (i > 2500 && i <= 5000) ? 2 : 50) * MS);
    }
    run_for(&r, 100 * MS);
    st = stats_of(n1);
    T_EQ_INT(st.voice.tx_in, 4096);
    T_ASSERT(st.voice.dropped_limit - was.voice.dropped_limit >= 400);
    run_for(&r, 5 * SEC);
    T_EQ_INT(stats_of(n1).voice.tx_in, 0); /* they said nothing */
    was = stats_of(n1);
    ni = raw_info(info, sizeof info, 0x000200000000cccc);
    vw_rec_put(p + VW_HEAD, VW_INFO, 9, ni);
    memcpy(p + VW_HEAD + VW_REC, info, ni);
    T_EQ_INT(raw_voice(n2, 1, CTD_VOICE, p, VW_HEAD + VW_REC + ni), 0);
    for (tx = 0; tx < 500; tx++) { /* one transmission, 500 frames at once */
        v2_voice_audio au;
        uint8_t f[60], tail[V2_VOICE_TAIL_MAX];
        memset(&au, 0, sizeof au);
        say_frame(1, (uint16_t)tx, f);
        au.seq = (uint16_t)tx;
        au.n = 1;
        au.frame[0] = slice_make((const char *)f, sizeof f);
        n = v2_voice_put_tail(tail, sizeof tail, &au);
        vw_rec_put(p + VW_HEAD, VW_ONE, 9, n);
        memcpy(p + VW_HEAD + VW_REC, tail, n);
        T_EQ_INT(raw_voice(n2, 1, CTD_VOICE, p, VW_HEAD + VW_REC + n), 0);
    }
    run_for(&r, 100 * MS);
    st = stats_of(n1);
    T_ASSERT(st.voice.frames_in - was.voice.frames_in >= 25 && st.voice.frames_in - was.voice.frames_in < 60);
    T_ASSERT(st.voice.dropped_limit - was.voice.dropped_limit > 400);
    run_for(&r, 5 * SEC);
    /* and the links live */
    T_EQ_INT(stats_of(n1).peers_up, 1);
    forget_all(&r);
    say_for(&r, b, 1 * SEC);
    T_EQ_INT(a->heard[1].frames, b->said);
    rn_free(&r);
}

/* An observer with 32 radios of 64 antennas each, all on f; coupler: all but
 * one of them receive, and that one repeats them on g. */
static void many_radios(cl *t, double lat, uint32_t f, uint32_t g, int coupler)
{
    v2_site s[V2_MAX_SITES];
    v2c_radio rd[32];
    unsigned i, k;
    memset(s, 0, sizeof s);
    memset(rd, 0, sizeof rd);
    for (i = 0; i < V2_MAX_SITES; i++) {
        s[i].id = (uint8_t)(i + 1u);
        s[i].ref = V2_SITE_MSL;
        s[i].lat_e7 = (int32_t)((lat + 0.01 * i) * 1e7);
        s[i].lon_e7 = -62700000;
        s[i].height_ft = (int32_t)(100u + i);
    }
    T_EQ_INT(v2c_voice_sites(t->c, s, V2_MAX_SITES, sim_node_now(t->n)), 0);
    for (i = 0; i < 32u; i++) {
        rd[i].index = (uint8_t)i;
        rd[i].freq_khz = coupler && i == 31u ? g : f;
        rd[i].flags = !coupler ? V2_RADIO_TX : i == 31u ? V2_RADIO_TX : V2_RADIO_RX;
        rd[i].group = coupler ? 1 : 0;
        rd[i].nsites = V2_MAX_SITES;
        for (k = 0; k < V2_MAX_SITES; k++)
            rd[i].site[k] = (uint8_t)(k + 1u);
    }
    T_EQ_INT(v2c_voice_radios(t->c, rd, 32, sim_node_now(t->n)), 0);
    t->on = coupler ? 1u << 31 : 0xffffffffu;
}

/* Pairs of places that an edge may look at in 10 ms: two buckets of 131,072
 * and what they get in that time. At 2 ns each a millisecond at most. */
#define WORK_10MS (2u * (131072u + 80000u))

/* Runs for so long; the most work of an edge in 10 ms. */
static unsigned long long most_work(rn *r, node *x, uint64_t us)
{
    unsigned long long was = stats_of(x).voice.work, most = 0;
    uint64_t t;
    for (t = 0; t < us; t += 10 * MS) {
        unsigned long long now;
        run_for(r, 10 * MS);
        now = stats_of(x).voice.work;
        most = now - was > most ? now - was : most;
        was = now;
    }
    return most;
}

static void test_voice_work(void)
{
    rn r;
    node *n1, *n2;
    cl *a, *b, *c[5], *t[5];
    ctl_stats st;
    unsigned long long most;
    int i, with;
    for (with = 0; with < 2; with++) {
        T_CASE(with ? "roles: five couple and five talk, with 64 antennas on each of 32 radios"
                    : "roles: the same on a server without other edges");
        rn_init(&r, 60);
        n1 = add_node(&r, NK_AIO, 1, NULL);
        n2 = with ? add_node(&r, NK_EDGE, 2, NULL) : n1;
        run_for(&r, 2 * SEC);
        a = pilot(&r, n1, 1004, "EIN1", 53.42, -6.27, 124650);
        b = pilot(&r, n2, 1005, "EIN2", 53.60, -6.27, 124650);
        for (i = 0; i < 5; i++) {
            char nm[24];
            snprintf(nm, sizeof nm, "C%d_OBS", i);
            c[i] = add_client(&r, n1, 1010 + i, nm, V2_ROLE_OBSERVER);
            snprintf(nm, sizeof nm, "T%d_OBS", i);
            t[i] = add_client(&r, n1, 1020 + i, nm, V2_ROLE_OBSERVER);
        }
        run_for(&r, 3 * SEC);
        for (i = 0; i < 5; i++) { /* out of reach of each other, and of b */
            many_radios(c[i], -34.0 + i, 122800, 118100, 1);
            many_radios(t[i], 10.0 + i, 122800, 0, 0);
        }
        if (with) /* edge 2 has a receiver on it that is out of reach too */
            tune2(b, 124650, 122800, 0);
        run_for(&r, 3 * SEC);
        forget_all(&r);
        for (i = 0; i < 5; i++)
            talk(t[i]);
        talk(a);
        most = most_work(&r, n1, 3 * SEC);
        for (i = 0; i < 5; i++)
            hush(t[i]);
        hush(a);
        run_for(&r, 300 * MS);
        st = stats_of(n1);
        T_ASSERT(t[0]->said > 100);
        if (!with) {
            T_EQ_INT((long long)st.voice.work, 0); /* nobody to tell: nothing to look for */
            T_EQ_INT((long long)st.voice.datagrams_out, 0);
        } else {
            if (verbose())
                fprintf(stderr, "roles: at most %llu pairs in 10 ms, %llu answers without looking at all\n", most,
                        st.voice.unsure);
            T_EQ_INT((int)st.voice.own_couplers, 5);
            T_ASSERT(most > 0 && most <= WORK_10MS);
            T_EQ_INT(b->heard[0].frames, a->said); /* and nothing is missed */
            T_EQ_INT(b->heard[0].wrong, 0);
        }
        rn_free(&r);
    }
}

static ctl_peer *peer_of(node *x, uint16_t id)
{
    ctl_edge *e = x->c->edge;
    size_t i;
    for (i = 0; i < e->npeers; i++)
        if (e->peers[i]->id == id)
            return e->peers[i];
    return NULL;
}

/* Edge x says that it has receivers in n cells of one channel, none of them in
 * reach of Ireland. */
static void say_cells(node *x, uint16_t to, uint32_t khz, unsigned n, uint8_t height)
{
    unsigned c = 0, la, lo;
    buf b;
    for (la = 0; la < 255u && c < n; la++)
        for (lo = 0; lo < 255u && c < n; lo++) {
            uint8_t e[VW_CELL];
            vw_cell w;
            if (la >= 80u && la <= 120u && (lo >= 220u || lo <= 30u))
                continue;
            if (c % 2500u == 0) {
                buf_init(&b, CTL_MSG_MAX);
                cw_u8(&b, PB_VOICE_SUBS);
                cw_u16(&b, n - c < 2500u ? n - c : 2500u);
            }
            w.khz = khz;
            w.lat = (uint8_t)la;
            w.lon = (uint8_t)lo;
            w.height = height;
            vw_cell_put(e, &w);
            cw_fix(&b, e, sizeof e);
            if (++c % 2500u == 0 || c == n) {
                plane_send(x->c->edge, peer_of(x, to), &b);
                buf_free(&b);
            }
        }
}

static void test_voice_cells(void)
{
    rn r;
    node *n1, *n2;
    cl *a, *b;
    ctl_stats st;
    unsigned long long out, most;
    unsigned cells;
    int i;
    T_CASE("roles: an edge with too many cells of one channel gets all of it, for a while");
    rn_init(&r, 61);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    a = pilot(&r, n1, 1004, "EIN1", 53.42, -6.27, 122800);
    b = pilot(&r, n2, 1005, "EIN2", 53.60, -6.27, 124650);
    run_for(&r, 3 * SEC);
    cells = stats_of(n1).voice.peer_cells;
    say_cells(n2, 1, 122800, 1000, 20);
    run_for(&r, 500 * MS);
    T_EQ_INT((int)stats_of(n1).voice.peer_cells, (int)cells + 1000);
    out = stats_of(n1).voice.frames_out;
    say_for(&r, a, 500 * MS);
    T_EQ_INT((long long)(stats_of(n1).voice.frames_out - out), 0); /* none of them can hear it */
    talk(a);
    say_cells(n2, 1, 122800, 32000, 21);
    most = most_work(&r, n1, 1 * SEC);
    for (i = 0; i < 5; i++) {
        unsigned long long m;
        say_cells(n2, 1, 122800, 32000, (uint8_t)(22 + i));
        m = most_work(&r, n1, 200 * MS);
        most = m > most ? m : most;
    }
    hush(a);
    run_for(&r, 300 * MS);
    st = stats_of(n1);
    T_EQ_INT((int)st.voice.peer_cells, (int)cells + 1); /* the channel, anywhere */
    T_ASSERT(most <= WORK_10MS);
    T_ASSERT(st.voice.frames_out - out > 70); /* in doubt it is sent */
    out = st.voice.frames_out;
    say_for(&r, a, 500 * MS);
    T_ASSERT(stats_of(n1).voice.frames_out - out >= 24);
    /* few again: exact again, once all of them were said again */
    for (i = 0; i < 10; i++) {
        run_for(&r, 55 * SEC);
        say_cells(n2, 1, 122800, 100, 21);
    }
    run_for(&r, 1 * SEC);
    T_EQ_INT((int)stats_of(n1).voice.peer_cells, (int)cells + 100);
    out = stats_of(n1).voice.frames_out;
    say_for(&r, a, 500 * MS);
    T_EQ_INT((long long)(stats_of(n1).voice.frames_out - out), 0);
    tune(b, 122800);
    run_for(&r, 2 * SEC);
    forget_all(&r);
    say_for(&r, a, 500 * MS);
    T_EQ_INT(b->heard[0].frames, a->said);
    rn_free(&r);
}

static void say_coupler(node *x, uint16_t to, uint64_t session, uint32_t khz)
{
    v2srv_voice_place at;
    v2srv_voice_radio q[2];
    uint8_t body[VW_RADIOS_MAX];
    size_t len;
    buf b;
    memset(q, 0, sizeof q);
    at.lat = deg_lat(53.4);
    at.lon = deg_lon(-6.3);
    at.alt_cm = 3000;
    q[0].freq_khz = khz;
    q[1].freq_khz = khz + 1000u;
    q[0].flags = q[1].flags = V2SRV_VOICE_RX | V2SRV_VOICE_TX;
    q[0].group = q[1].group = q[0].ground = q[1].ground = 1;
    q[0].nplaces = q[1].nplaces = 1;
    q[0].place = q[1].place = &at;
    len = vw_radios_put(body, sizeof body, q, 2);
    buf_init(&b, CTL_MSG_MAX);
    cw_u8(&b, PB_VOICE_COUPLE);
    cw_u64(&b, session);
    cw_fix(&b, body, len);
    plane_send(x->c->edge, peer_of(x, to), &b);
    buf_free(&b);
}

/* A controller with a station for each of its two frequencies, 4 degrees apart. */
static cl *coupling(rn *r, node *at, int cid)
{
    cl *t = add_client(r, at, cid, "EISN_CTR", V2_ROLE_ATC);
    run_for(r, 2 * SEC);
    fly(t, 53.4, -6.3, 0.0, 0.0);
    return t;
}

static void couple(cl *t)
{
    v2_msg m;
    v2_site site[2];
    v2c_radio rd[2];
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    m.u.atc_config.facility = 5;
    m.u.atc_config.range_nm = 150;
    m.u.atc_config.nfreq = 2;
    m.u.atc_config.freq_khz[0] = 124650;
    m.u.atc_config.freq_khz[1] = 132150;
    T_EQ_INT(v2c_send(t->c, &m), 0);
    memset(site, 0, sizeof site);
    site[0].id = 1;
    site[0].ref = V2_SITE_AGL;
    site[0].lat_e7 = 534000000;
    site[0].lon_e7 = -63000000;
    site[0].height_ft = 100;
    site[1] = site[0];
    site[1].id = 2;
    site[1].lat_e7 = 574000000;
    T_EQ_INT(v2c_voice_sites(t->c, site, 2, sim_node_now(t->n)), 0);
    memset(rd, 0, sizeof rd);
    rd[0].freq_khz = 124650;
    rd[1].freq_khz = 132150;
    rd[1].index = 1;
    rd[0].flags = rd[1].flags = RXTX;
    rd[0].group = rd[1].group = 1;
    rd[0].nsites = rd[1].nsites = 1;
    rd[0].site[0] = 1;
    rd[1].site[0] = 2;
    T_EQ_INT(v2c_voice_radios(t->c, rd, 2, sim_node_now(t->n)), 0);
}

/* 32 radios on as many channels, each with the same 64 antennas; or, for a
 * station that couples, receivers in 31 groups and the transmitter of one. */
static void wide_radios(v2srv_voice_radio *q, v2srv_voice_place *at, double lat, int coupler)
{
    unsigned i;
    memset(q, 0, 32u * sizeof *q);
    for (i = 0; i < 64u; i++) {
        at[i].lat = deg_lat(lat + 0.01 * i);
        at[i].lon = deg_lon(-6.27);
        at[i].alt_cm = (int32_t)(3000u + 15240u * i); /* a height of its own each: distances are not in the cache */
    }
    for (i = 0; i < 32u; i++) {
        q[i].freq_khz = 118000u + 25u * i;
        q[i].ground = 1;
        q[i].flags = coupler ? V2SRV_VOICE_RX | V2SRV_VOICE_TX : 0u;
        q[i].group = coupler ? (uint8_t)(1u + i / 2u) : 0u;
        q[i].nplaces = 64;
        q[i].place = at;
    }
}

static void test_voice_worst(void)
{
    rn r;
    node *n1, *n2;
    ctl_stats st;
    v2srv_voice_radio q[32];
    v2srv_voice_place at[64];
    v2srv_voice_tx t;
    unsigned long long work;
    unsigned i, round;
    long long t0, took = 0, most_us = 0, taken_us = 0;
    T_CASE("roles: the most that users and another edge can give an edge to look at");
    rn_init(&r, 67);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 3 * SEC);
    for (i = 0; i < 32; i++) {
        say_cells(n2, 1, 118000u + 25u * i, 1000, (uint8_t)(1 + i));
        run_for(&r, 20 * MS);
    }
    wide_radios(q, at, -60.0, 1);
    for (i = 0; i < 256; i++) {
        uint8_t body[VW_RADIOS_MAX];
        size_t len = vw_radios_put(body, sizeof body, q, 32);
        buf b;
        buf_init(&b, CTL_MSG_MAX);
        cw_u8(&b, PB_VOICE_COUPLE);
        cw_u64(&b, 0x0002000000100000ull + i);
        cw_fix(&b, body, len);
        plane_send(n2->c->edge, peer_of(n2, 1), &b);
        buf_free(&b);
        if (i % 16 == 15)
            run_for(&r, 50 * MS);
        if (i % 16 == 0 && i > 0) {
            t0 = loop_now_us();
            run_for(&r, 1 * MS);
            t0 = loop_now_us() - t0;
            taken_us = t0 > taken_us ? t0 : taken_us;
        }
    }
    for (i = 0; i < 300; i++) {
        t0 = loop_now_us();
        run_for(&r, 10 * MS);
        t0 = loop_now_us() - t0;
        taken_us = t0 > taken_us ? t0 : taken_us;
    }
    st = stats_of(n1);
    T_EQ_INT((int)st.voice.peer_couplers, 256);
    T_ASSERT(st.voice.peer_cells >= 32000);
    wide_radios(q, at, 53.42, 0);
    memset(&t, 0, sizeof t);
    t.kind = V2_ROLE_ATC;
    t.label = "EIDW_CTR";
    t.nradios = 32;
    t.radio = q;
    work = st.voice.work;
    for (round = 0; round < 3; round++) { /* 300 at the same moment, and all of them again a second later */
        t0 = loop_now_us();
        for (i = 0; i < 300; i++) {
            t.tx = i + 1u;
            t.session = 0x0001000000100000ull + i;
            n1->vc.hooks.voice(n1->vc.hooks.ud, round == 0 ? V2SRV_VOICE_BEGIN : V2SRV_VOICE_PLACE, &t, 0, NULL, 0);
        }
        t0 = loop_now_us() - t0;
        took = t0 > took ? t0 : took;
        T_ASSERT(stats_of(n1).voice.work - work <= 131072u);
        T_EQ_INT(stats_of(n1).peers_up, 1);
        for (i = 0; i < 100; i++) { /* and everything changes all the time */
            unsigned long long w = stats_of(n1).voice.work;
            if (i % 10 == 0)
                say_cells(n2, 1, 118000u + 25u * (i / 10u), 1000, (uint8_t)(100u + i + round));
            t0 = loop_now_us();
            run_for(&r, 10 * MS);
            t0 = loop_now_us() - t0;
            most_us = t0 > most_us ? t0 : most_us;
            T_ASSERT(stats_of(n1).voice.work - w <= WORK_10MS);
        }
        work = stats_of(n1).voice.work;
    }
    st = stats_of(n1);
    T_ASSERT(st.voice.unsure > 500);
    T_EQ_INT((int)stats_of(n2).voice.tx_in, 300); /* 390 KB of places got there, and the link lives */
    if (verbose())
        fprintf(stderr, "roles: at most: 300 begin in %.2f ms, 10 ms take %.2f ms, with stations that couple %.2f ms\n",
                (double)took / 1e3, (double)most_us / 1e3, (double)taken_us / 1e3);
    for (i = 0; i < 300; i++) { /* in doubt all of them go there */
        t.tx = i + 1u;
        t.session = 0x0001000000100000ull + i;
        n1->vc.hooks.voice(n1->vc.hooks.ud, V2SRV_VOICE_END, &t, 0, NULL, 0);
    }
    T_EQ_INT((int)stats_of(n1).voice.tx_out, 0);
    run_for(&r, 1 * SEC);
    T_EQ_INT(stats_of(n1).peers_up, 1);
    rn_free(&r);
}

static void test_voice_couplers(void)
{
    rn r;
    node *n1, *n2, *n3;
    cl *a, *b, *ctr;
    unsigned i;
    T_CASE("roles: one edge with more coupling stations than it may have");
    rn_init(&r, 62);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 2 * SEC);
    a = pilot(&r, n1, 1004, "EIN1", 53.4, -6.3, 124650);
    b = pilot(&r, n1, 1005, "BAW2", 57.4, -6.3, 132150);
    run_for(&r, 2 * SEC);
    for (i = 0; i < 5000; i++) {
        say_coupler(n2, 1, 0x0002000000100000ull + i, 118000);
        if (i % 500 == 0)
            run_for(&r, 50 * MS);
    }
    run_for(&r, 2 * SEC);
    T_EQ_INT((int)stats_of(n1).voice.peer_couplers, 256);
    ctr = coupling(&r, n1, 1006); /* one here has its place */
    couple(ctr);
    run_for(&r, 1 * SEC);
    T_EQ_INT((int)stats_of(n1).voice.own_couplers, 1);
    forget_all(&r);
    say_for(&r, a, 1 * SEC);
    T_EQ_INT(b->heard[0].frames, a->said);
    say_coupler(n3, 1, 0x0003000000100000ull, 118000); /* and one of another edge */
    run_for(&r, 1 * SEC);
    T_EQ_INT((int)stats_of(n1).voice.peer_couplers, 257);
    T_EQ_INT(stats_of(n1).peers_up, 2);
    rn_free(&r);
}

static void test_voice_couple_move(void)
{
    rn r;
    node *n1, *n2, *n3;
    cl *a, *b, *ctr;
    int i, silent = 0;
    T_CASE("roles: a coupling controller goes on at another edge, and the old one keeps its session");
    rn_init(&r, 63);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 2 * SEC);
    a = pilot(&r, n3, 1004, "EIN1", 53.4, -6.3, 124650);
    b = pilot(&r, n2, 1005, "BAW2", 57.4, -6.3, 132150);
    ctr = coupling(&r, n2, 1006);
    couple(ctr);
    run_for(&r, 3 * SEC);
    forget_all(&r);
    say_for(&r, a, 1 * SEC);
    T_EQ_INT(b->heard[0].frames, a->said);
    g_cut_a = &ctr->n->addr; /* edge 2 loses it, and the core that would tell of its move */
    g_cut_b = &n2->addr;
    g_cut_c = &n1->addr;
    g_cut_d = &n2->addr;
    r.sm.pass = cut_pass;
    for (i = 0; i < 40 && ctr->resumed == 0; i++)
        run_for(&r, 1 * SEC);
    T_EQ_INT(ctr->resumed, 1);
    couple(ctr);
    run_for(&r, 1 * SEC);
    T_EQ_INT((int)stats_of(n2).voice.own_couplers, 1); /* two edges say it */
    T_EQ_INT((int)stats_of(n2).voice.peer_couplers, 1);
    for (i = 0; i < 20; i++) {
        forget_all(&r);
        say_for(&r, a, 700 * MS);
        silent += b->heard[0].frames < a->said;
        T_EQ_INT(b->heard[0].twice, 0);
    }
    T_ASSERT(silent <= 1); /* the change itself */
    T_EQ_INT((int)stats_of(n2).voice.own_couplers, 0);
    T_EQ_INT((int)stats_of(n2).voice.peer_couplers, 1);
    r.sm.pass = NULL;
    g_cut_a = g_cut_b = g_cut_c = g_cut_d = NULL;
    rn_free(&r);
}

static void test_voice_begins(void)
{
    rn r;
    node *n1, *n2;
    cl *a, *b;
    v2srv_stats was, vs;
    unsigned d, k, sess = 0;
    uint16_t number = 0;
    T_CASE("roles: an edge that begins without end, each time another session under the same number");
    rn_init(&r, 64);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 2 * SEC);
    a = pilot(&r, n1, 1004, "EIN1", 53.42, -6.27, 122800);
    b = pilot(&r, n2, 1005, "EIN2", 53.60, -6.27, 122800);
    run_for(&r, 4 * SEC);
    v2srv_get_stats(n1->v, &was);
    for (d = 0; d < 1000; d++) {
        uint8_t p[TP_MAX_VOICE], info[256], f[60], tail[V2_VOICE_TAIL_MAX];
        size_t len = VW_HEAD, ni, nt;
        vw_head_put(p, inc_to(n2, 1), ++number);
        for (k = 0; k < 7; k++) {
            v2_voice_audio au;
            ni = raw_info(info, sizeof info, 0x0002000000010000ull + ++sess);
            memset(&au, 0, sizeof au);
            say_frame(1, 1, f);
            au.seq = 1;
            au.n = 1;
            au.frame[0] = slice_make((const char *)f, sizeof f);
            nt = v2_voice_put_tail(tail, sizeof tail, &au);
            if (len + 2u * VW_REC + ni + nt > sizeof p - 3u)
                break;
            vw_rec_put(p + len, VW_INFO, 7, ni);
            memcpy(p + len + VW_REC, info, ni);
            len += VW_REC + ni;
            vw_rec_put(p + len, VW_ONE, 7, nt);
            memcpy(p + len + VW_REC, tail, nt);
            len += VW_REC + nt;
        }
        T_EQ_INT(raw_voice(n2, 1, CTD_VOICE, p, len), 0);
        if (d % 40 == 39)
            run_for(&r, 1 * MS);
    }
    run_for(&r, 100 * MS);
    v2srv_get_stats(n1->v, &vs);
    T_ASSERT(sess > 4000);
    T_ASSERT(vs.voice_transmissions - was.voice_transmissions > 0);
    T_ASSERT(vs.voice_transmissions - was.voice_transmissions <= 1024 + 200); /* 1,000 a second */
    T_ASSERT(stats_of(n1).voice.dropped_limit > 2500);
    run_for(&r, 5 * SEC);
    forget_all(&r); /* what is honest gets through again */
    say_for(&r, b, 1 * SEC);
    T_EQ_INT(a->heard[1].frames, b->said);
    rn_free(&r);
}

/* A supervisor at edge x decides about t, wherever t is. */
static void mute(node *x, const cl *t, uint32_t minutes)
{
    v2_msg m;
    buf b;
    v2_msg_init(&m, V2_MSG_VOICE_MUTE);
    m.u.voice_mute.session = t->session;
    m.u.voice_mute.minutes = minutes;
    buf_init(&b, V2_MSG_MAX + 64u);
    T_EQ_INT(v2_msg_encode(&b, &m), V2_MSG_OK);
    if (v2srv_has_session(x->v, t->session))
        T_EQ_INT(v2srv_route_in(x->v, t->session, 0, (const uint8_t *)b.p, b.len), 0);
    else
        T_EQ_INT(x->vc.hooks.route(x->vc.hooks.ud, t->session, (const uint8_t *)b.p, b.len), 0);
    buf_free(&b);
}

/* How many of t's words a heard, of 100. */
static unsigned hears(rn *r, const cl *a, cl *t)
{
    forget_all(r);
    say_for(r, t, 1 * SEC);
    return t->said > 0 ? a->heard[t->idx].frames * 100u / t->said : 0;
}

static void say_mute(node *x, uint16_t to, uint32_t cid, uint32_t version, uint16_t by, uint32_t left, uint32_t keep)
{
    uint8_t e[VW_MUTE];
    vw_mute w;
    buf b;
    w.cid = cid;
    w.version = version;
    w.by = by;
    w.left_s = left;
    w.keep_s = keep;
    vw_mute_put(e, &w);
    buf_init(&b, CTL_MSG_MAX);
    cw_u8(&b, PB_VOICE_MUTE);
    cw_u16(&b, 1);
    cw_fix(&b, e, sizeof e);
    plane_send(x->c->edge, peer_of(x, to), &b);
    buf_free(&b);
}

static void test_voice_mutes(void)
{
    rn r;
    node *n1, *n2, *n3;
    cl *a, *b, *b2, *b3;
    unsigned i;
    unsigned long long was;
    T_CASE("roles: a mute goes with the account, to every edge");
    rn_init(&r, 65);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    n3 = add_node(&r, NK_EDGE, 3, NULL);
    run_for(&r, 2 * SEC);
    a = pilot(&r, n1, 1004, "EIN1", 53.42, -6.27, 122800);
    b = pilot(&r, n2, 1005, "EIN2", 53.60, -6.27, 122800);
    run_for(&r, 4 * SEC);
    T_EQ_INT((int)hears(&r, a, b), 100);
    mute(n1, b, 30);
    run_for(&r, 1 * SEC);
    T_EQ_INT((int)hears(&r, a, b), 0);
    T_EQ_INT((int)stats_of(n1).voice.mutes, 1);
    T_EQ_INT((int)stats_of(n2).voice.mutes, 1);
    T_EQ_INT((int)stats_of(n3).voice.mutes, 1);
    b2 = pilot(&r, n3, 1005, "EIN22", 53.61, -6.27, 122800); /* another login, on another edge */
    run_for(&r, 3 * SEC);
    T_EQ_INT((int)hears(&r, a, b2), 0);
    node_crash(n3); /* and one that comes back knows it */
    run_for(&r, 8 * SEC);
    node_restart(n3);
    run_for(&r, 8 * SEC);
    T_EQ_INT((int)stats_of(n3).voice.mutes, 1);
    b3 = pilot(&r, n3, 1005, "EIN23", 53.62, -6.27, 122800);
    run_for(&r, 3 * SEC);
    T_EQ_INT((int)hears(&r, a, b3), 0);
    ctl_drain(n2->c); /* it moves */
    run_for(&r, 5 * SEC);
    T_EQ_INT(b->resumed, 1);
    T_EQ_INT((int)hears(&r, a, b), 0);

    T_CASE("roles: a mute is lifted everywhere, and an edge that was away does not bring it back");
    g_cut_a = &n1->addr;
    g_cut_b = &n3->addr;
    r.sm.pass = cut_pass;
    run_for(&r, 1 * SEC);
    if (!v2srv_has_session(n1->v, b->session))
        b = b2; /* the one that edge 1 has decides for all of them */
    T_ASSERT(v2srv_has_session(n1->v, b->session));
    mute(n1, b, 0);
    run_for(&r, 40 * SEC);
    g_cut_a = g_cut_b = NULL;
    r.sm.pass = NULL;
    run_for(&r, 40 * SEC);
    T_EQ_INT((int)(stats_of(n1).voice.mutes + stats_of(n2).voice.mutes + stats_of(n3).voice.mutes), 0);
    T_EQ_INT((int)hears(&r, a, b), 100);
    T_EQ_INT((int)hears(&r, a, b2), 100);
    T_EQ_INT((int)hears(&r, a, b3), 100);

    T_CASE("roles: a mute runs out on all edges at the same time");
    mute(n1, b3, 1);
    run_for(&r, 55 * SEC);
    T_EQ_INT((int)hears(&r, a, b), 0);
    T_EQ_INT((int)hears(&r, a, b3), 0);
    run_for(&r, 3500 * MS);
    T_EQ_INT((int)(stats_of(n1).voice.mutes + stats_of(n2).voice.mutes + stats_of(n3).voice.mutes), 0);
    T_EQ_INT((int)hears(&r, a, b), 100);
    T_EQ_INT((int)hears(&r, a, b3), 100);

    T_CASE("roles: the newest decision holds");
    say_mute(n3, 1, 1005, 0xfffffff0u, 3, 600, 1200); /* far from what was: still another decision */
    run_for(&r, 200 * MS);
    i = stats_of(n1).voice.mutes;
    say_mute(n3, 1, 77, 5, 3, 600, 1200);
    run_for(&r, 200 * MS);
    T_EQ_INT((int)stats_of(n1).voice.mutes, (int)i + 1);
    say_mute(n3, 1, 77, 4, 9, 0, 1200); /* older */
    say_mute(n3, 1, 77, 5, 2, 0, 1200); /* the same number, by a lower edge */
    run_for(&r, 200 * MS);
    T_EQ_INT((int)stats_of(n1).voice.mutes, (int)i + 1);
    say_mute(n3, 1, 77, 5, 4, 0, 1200);
    run_for(&r, 200 * MS);
    T_EQ_INT((int)stats_of(n1).voice.mutes, (int)i);
    say_mute(n3, 1, 77, 0x80000004u, 3, 600, 1200); /* half way round is still newer */
    run_for(&r, 200 * MS);
    T_EQ_INT((int)stats_of(n1).voice.mutes, (int)i + 1);
    say_mute(n3, 1, 77, 3, 3, 0, 1200); /* and on, across zero */
    run_for(&r, 200 * MS);
    T_EQ_INT((int)stats_of(n1).voice.mutes, (int)i);
    was = stats_of(n1).voice.dropped_malformed;
    say_mute(n3, 1, 0, 1, 3, 60, 60);
    say_mute(n3, 1, 0x80000000u, 1, 3, 60, 60);
    say_mute(n3, 1, 78, 1, 3, 61, 60);
    say_mute(n3, 1, 78, 1, 3, 1, 65535u * 60u + 1u);
    run_for(&r, 200 * MS);
    T_EQ_INT((long long)(stats_of(n1).voice.dropped_malformed - was), 4);

    T_CASE("roles: more mutes than there is room for");
    was = stats_of(n1).voice.dropped_limit;
    for (i = 0; i < 5000; i++) {
        say_mute(n3, 1, 100000u + i, 1, 3, 3000, 3000);
        if (i % 500 == 499)
            run_for(&r, 100 * MS);
    }
    run_for(&r, 3 * SEC);
    i = stats_of(n1).voice.mutes; /* with those that were lifted: 4,096 */
    T_ASSERT(i > 4090 && i <= 4096);
    T_ASSERT(stats_of(n1).voice.dropped_limit - was >= 900);
    mute(n3, a, 5); /* a decision of our own has room */
    run_for(&r, 1 * SEC);
    T_ASSERT(stats_of(n1).voice.mutes >= i && stats_of(n1).voice.mutes <= 4096);
    T_EQ_INT((int)hears(&r, b, a), 0);
    rn_free(&r);
}

static void test_voice_stop(void)
{
    rn r;
    node *n1, *n2;
    cl *a;
    T_CASE("roles: a server that stops waits only when somebody can take its clients");
    rn_init(&r, 66);
    n1 = add_node(&r, NK_AIO, 1, NULL);
    run_for(&r, 2 * SEC);
    a = pilot(&r, n1, 1004, "EIN1", 53.42, -6.27, 122800);
    (void)add_node(&r, NK_RELAY, 9, NULL);
    run_for(&r, 4 * SEC);
    T_EQ_INT(v2c_online(a->c), 1);
    T_EQ_INT(stats_of(n1).relays_up, 1);
    T_EQ_INT((int)ctl_to_move(n1->c), 0); /* a relay cannot */
    n2 = add_node(&r, NK_EDGE, 2, NULL);
    run_for(&r, 4 * SEC);
    T_EQ_INT((int)ctl_to_move(n1->c), 1);
    ctl_drain(n2->c); /* nor an edge that stops itself */
    run_for(&r, 2 * SEC);
    T_EQ_INT((int)ctl_to_move(n1->c), 0);
    rn_free(&r);
}

void suite_roles_voice(void)
{
    log_set_level(verbose() ? LOG_INFO : LOG_ERROR);
    run_case("voice_edges", test_voice_edges);
    run_case("voice_loss", test_voice_loss);
    run_case("voice_relay", test_voice_relay);
    run_case("voice_old", test_voice_old);
    run_case("voice_failures", test_voice_failures);
    run_case("voice_link", test_voice_link);
    run_case("voice_drain", test_voice_drain);
    run_case("voice_coupling", test_voice_coupling);
    run_case("voice_many", test_voice_many);
    run_case("voice_wide", test_voice_wide);
    run_case("voice_hostile", test_voice_hostile);
    run_case("voice_work", test_voice_work);
    run_case("voice_worst", test_voice_worst);
    run_case("voice_cells", test_voice_cells);
    run_case("voice_couplers", test_voice_couplers);
    run_case("voice_couple_move", test_voice_couple_move);
    run_case("voice_begins", test_voice_begins);
    run_case("voice_mutes", test_voice_mutes);
    run_case("voice_stop", test_voice_stop);
    log_set_level(LOG_INFO);
}

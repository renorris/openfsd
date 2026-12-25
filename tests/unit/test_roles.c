/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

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

#include "client/client.h"
#include "core/log.h"
#include "crypto/aead.h"
#include "ctl/ctl.h"
#include "ctl/edge.h"
#include "net/gate.h"
#include "store/store.h"
#include "transport/driver.h"
#include "v2/filter.h"
#include "v2srv/v2srv.h"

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
} node;

typedef struct {
    rn *r;
    int idx;
    v2c *c;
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

static void test_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    memset(out, 0, sizeof *out);
    if (len != 2 || memcmp(secret, "pw", 2) != 0)
        return;
    out->ok = 1;
    out->max_rating = 5;
    (void)cid;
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

static void node_emit(void *ud, const tp_addr *to, const uint8_t *p, size_t n)
{
    node *x = ud;
    if (x->up)
        sim_transmit(&x->r->sm, x->sn, to, p, n);
}

static uint64_t node_pump(sim *s, sim_node *sn, uint64_t now)
{
    node *x = sn->ud;
    (void)s;
    if (!x->up)
        return UINT64_MAX;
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
    cc.unix_ms = fake_unix;
    cc.unix_ud = r;
    cc.keys = &x->keys;
    cc.relay_policy = x->relay_policy;
    if (x->kind == NK_AIO || x->kind == NK_CORE) {
        cc.core = 1;
        cc.edge = x->kind == NK_AIO;
        cc.db = r->db;
        cc.auth = test_auth;
        cc.auth_gate = r->gate;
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
        vc->unix_ms = fake_unix;
        vc->unix_ud = r;
        vc->login_burst = 0;
        if (x->kind == NK_AIO) {
            vc->db = r->db;
            vc->auth = test_auth;
            vc->network = test_network;
            vc->network_ctx = r;
            vc->auth_gate = r->gate; /* as main: one gate for the node's own and forwarded logins */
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

static uint64_t cl_pump(sim *s, sim_node *n, uint64_t now)
{
    cl *t = n->ud;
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
    cc.secret = "pw";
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

/* One seeded run: an all-in-one core, three edges, a relay, pilots and
 * controllers; random faults for `chaos` seconds (crash and restart edges,
 * the core or the relay; partitions; loss, duplication, reordering), then
 * everything heals. Invariants: at most one owner per sector and term; every
 * client that had a session resumes it (tokens stay valid); positions flow
 * between edges while the core is down; every flight plan a client filed is
 * in the store at the end (no lost acknowledged writes). */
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
    run_case("pressure", test_pressure);
    run_case("config", test_config);
    run_case("pressure_move", test_pressure_move);
    run_case("device", test_device_and_queries);
    run_case("p2p", test_p2p);
    run_case("sectors", test_sectors);
    run_case("failover", test_failover);
    run_case("killed", test_killed);
    run_case("drain", test_drain);
    run_case("core_busy", test_core_busy);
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

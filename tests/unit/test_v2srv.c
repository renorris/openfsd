/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The v2 server (src/v2srv) with v2 client cores (src/client) on the
 * simulated network (sim.h): login, view and tiers, latest-state recovery
 * under loss, text by session id, duplicate labels, label search, flight
 * plans, sectors and fencing, kills, rate limits, resume across a restart,
 * key pinning. The plaintext FSD interop runs over real loopback sockets
 * (test_v2srv_fsd at the end). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fsd_client.h"
#include "harness.h"
#include "sim.h"
#include "suites.h"

#include "atc/kinds.h"
#include "atc/posrec.h"
#include "client/client.h"
#include "core/log.h"
#include "crypto/keytext.h"
#include "fsd/peer.h"
#include "net/gate.h"
#include "net/sock.h"
#include "store/store.h"
#include "transport/driver.h"
#include "v2/filter.h"
#include "v2srv/v2srv.h"

#define SEC 1000000ull
#define MS 1000ull
#define MAXC 28

/* ---- harness --------------------------------------------------------------------------- */

typedef struct tcl tcl;
struct tcl {
    struct h2 *h;
    int idx;
    v2c *c;
    sim_node *n;
    int online, resumed, failed, fail_code, killed, offline, failovers;
    uint64_t session;
    /* flying: position at fly_t0 and velocity north (m/s) */
    int fly;
    double lat0, lon0, alt_m, vn_ms;
    uint64_t fly_t0, next_frame;
    uint16_t xpdr;
    /* what arrived */
    char texts[2048];
    int ntexts;
    uint64_t text_from;
    int errors[64];
    int nerrors;
    int binds, unbinds, states, demands;
    int tiers[64];
    int ntiers;
    int sector_res[16];
    long long sector_term[16];
    uint64_t sector_owner[16];
    int nsector;
    int fps;
    char fp_route[256];
    uint64_t fp_subject, withdrawn_subject;
    uint8_t fp_op;
    char fp_label[16];
    int withdrawn;
    char version[64];   /* the last REPLY VERSION: "target name version" */
    uint64_t trk_beacon_by;
    int label_results, label_count;
    uint64_t label_first;
    int msgs[256];
    /* the last TRACK and CODE_RESULT */
    uint64_t trk_target, trk_owner, trk_handoff, trk_writer;
    uint32_t trk_rev;
    char trk_label[17], trk_sp[65], trk_sp2[65];
    uint16_t trk_beacon;
    int trk_npo, trk_po_status;
    uint32_t trk_temp;
    int code_results;
    uint16_t code;
    /* the last FACILITY_DATA */
    char fd_key[65], fd_val[64];
    uint8_t fd_flags;
    uint32_t fd_rev;
    uint64_t fd_writer;
};

typedef struct h2 {
    sim sm;
    sim_node *sn;
    v2srv *v;
    v2srv_config cfg;
    noise_keypair key;
    store *db;
    tp_addr saddr;
    tcl cl[MAXC];
    int ncl;
    long long unix_ms;
} h2;

static void test_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    memset(out, 0, sizeof *out);
    if (len != 2 || memcmp(secret, "pw", 2) != 0)
        return;
    out->ok = 1;
    if (cid == 1000)
        out->max_rating = 12; /* supervisor */
    else if (cid == 1002)
        out->max_rating = 0;  /* suspended */
    else if (cid == 1001)
        out->max_rating = 1;
    else
        out->max_rating = 5;
}

static uint64_t srv_clock(void *ud) { return ((h2 *)ud)->sm.now; /* the server node runs on sim time */ }

static long long fake_unix(void *ud)
{
    h2 *h = ud;
    return h->unix_ms + (long long)(h->sm.now / 1000u);
}

static void srv_emit(void *ud, const tp_addr *to, const uint8_t *p, size_t n)
{
    h2 *h = ud;
    sim_transmit(&h->sm, h->sn, to, p, n);
}

static uint64_t srv_pump(sim *s, sim_node *n, uint64_t now)
{
    h2 *h = n->ud;
    (void)s;
    if (h->v == NULL)
        return UINT64_MAX;
    return v2srv_poll(h->v, now);
}

static uint32_t deg_lat(double d) { return (uint32_t)((d + 90.0) * 4294967296.0 / 360.0); }
static uint32_t deg_lon(double d)
{
    double v = d * 4294967296.0 / 360.0;
    return v < 0 ? (uint32_t)(int64_t)(v + 4294967296.0) : (uint32_t)v;
}

static void truth_at(const tcl *t, uint64_t now, v2_motion *m)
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
    m->disc.lights = V2_LIGHT_NAV;
    m->disc.engines = 3;
    m->disc.xpdr_code = t->xpdr;
    m->disc.xpdr_mode = V2_XPDR_MODE_C;
}

static uint64_t cl_pump(sim *s, sim_node *n, uint64_t now)
{
    tcl *t = n->ud;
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

static void on_cev(void *ud, v2c *c, const v2c_event *ev)
{
    tcl *t = ud;
    (void)c;
    switch (ev->type) {
    case V2C_EV_ONLINE:
        t->online++;
        t->resumed += ev->resumed;
        t->session = ev->session;
        break;
    case V2C_EV_LOGIN_FAILED:
        t->failed++;
        t->fail_code = ev->code;
        break;
    case V2C_EV_KILLED: t->killed++; break;
    case V2C_EV_OFFLINE: t->offline++; break;
    case V2C_EV_FAILOVER: t->failovers++; break;
    case V2C_EV_BIND: t->binds++; break;
    case V2C_EV_UNBIND: t->unbinds++; break;
    case V2C_EV_STATE: t->states++; break;
    case V2C_EV_DEMAND:
        t->demands++;
        if (t->ntiers < 64)
            t->tiers[t->ntiers++] = v2c_demand(c)->tier;
        break;
    case V2C_EV_MESSAGE: {
        const v2_msg *m = ev->msg;
        if (m->type < 256)
            t->msgs[m->type]++;
        if (m->type == V2_MSG_TEXT) {
            size_t k = strlen(t->texts);
            if (k + m->u.text.text.n + 2 < sizeof t->texts) {
                memcpy(t->texts + k, m->u.text.text.p, m->u.text.text.n);
                t->texts[k + m->u.text.text.n] = '|';
                t->texts[k + m->u.text.text.n + 1] = '\0';
            }
            t->ntexts++;
            t->text_from = m->u.text.from;
        } else if (m->type == V2_MSG_ERROR) {
            if (t->nerrors < 64)
                t->errors[t->nerrors++] = m->u.error.code;
        } else if (m->type == V2_MSG_SECTOR_RESULT) {
            if (t->nsector < 16) {
                t->sector_res[t->nsector] = m->u.sector_result.result;
                t->sector_term[t->nsector] = (long long)m->u.sector_result.term;
                t->sector_owner[t->nsector] = m->u.sector_result.owner;
                t->nsector++;
            }
        } else if (m->type == V2_MSG_FLIGHT_PLAN) {
            size_t k = m->u.fp.plan.route.n < sizeof t->fp_route - 1u ? m->u.fp.plan.route.n : sizeof t->fp_route - 1u;
            if (m->u.fp.op == V2_FP_WITHDRAWN) {
                t->withdrawn++;
                t->withdrawn_subject = m->u.fp.subject;
                break;
            }
            t->fps++;
            memcpy(t->fp_route, m->u.fp.plan.route.p, k);
            t->fp_route[k] = '\0';
            t->fp_subject = m->u.fp.subject;
            t->fp_op = m->u.fp.op;
            snprintf(t->fp_label, sizeof t->fp_label, "%.*s", (int)m->u.fp.label.n, m->u.fp.label.p);
        } else if (m->type == V2_MSG_TRACK) {
            const v2_track *k = &m->u.track;
            t->trk_target = k->target;
            t->trk_owner = k->owner;
            t->trk_handoff = k->handoff_to;
            t->trk_writer = k->writer;
            t->trk_rev = k->revision;
            t->trk_beacon = k->beacon;
            t->trk_beacon_by = k->beacon_by;
            t->trk_npo = k->npo;
            t->trk_po_status = k->npo ? k->po[0].status : 0;
            t->trk_temp = k->temp_alt;
            snprintf(t->trk_label, sizeof t->trk_label, "%.*s", (int)k->owner_label.n, k->owner_label.p);
            snprintf(t->trk_sp, sizeof t->trk_sp, "%.*s", (int)k->scratchpad.n, k->scratchpad.p);
            snprintf(t->trk_sp2, sizeof t->trk_sp2, "%.*s", (int)k->scratchpad2.n, k->scratchpad2.p);
        } else if (m->type == V2_MSG_FACILITY_DATA) {
            const v2_facility_data *d = &m->u.facdata;
            snprintf(t->fd_key, sizeof t->fd_key, "%.*s", (int)d->key.n, d->key.p);
            snprintf(t->fd_val, sizeof t->fd_val, "%.*s", (int)d->value.n, d->value.p);
            t->fd_flags = d->flags;
            t->fd_rev = d->revision;
            t->fd_writer = d->writer;
        } else if (m->type == V2_MSG_REPLY && m->u.query.kind == V2_Q_VERSION && m->u.query.argc == 2) {
            snprintf(t->version, sizeof t->version, "%016llx %.*s %.*s", (unsigned long long)m->u.query.target,
                     (int)m->u.query.argv[0].n, m->u.query.argv[0].p, (int)m->u.query.argv[1].n,
                     m->u.query.argv[1].p);
        } else if (m->type == V2_MSG_CODE_RESULT) {
            t->code_results++;
            t->code = m->u.code_result.code;
        } else if (m->type == V2_MSG_LABEL_RESULT) {
            t->label_results++;
            t->label_count = m->u.result.count;
            t->label_first = m->u.result.count ? m->u.result.c[0].session : 0;
        }
        break;
    }
    default: break;
    }
}

static int count_errors(const tcl *t, int code)
{
    int i, n = 0;
    for (i = 0; i < t->nerrors; i++)
        n += t->errors[i] == code;
    return n;
}

static void h_server(h2 *h)
{
    h->cfg.clock = srv_clock;
    h->cfg.clock_ud = h;
    h->v = v2srv_start(&h->cfg, NULL, NULL, NULL);
    T_ASSERT(h->v != NULL);
    if (h->sn == NULL) {
        h->sn = sim_add(&h->sm, v2srv_endpoint(h->v), &h->saddr, 0);
        h->sn->pump = srv_pump;
        h->sn->ud = h;
    } else {
        h->sn->ep = v2srv_endpoint(h->v);
    }
}

static void h_init(h2 *h, uint64_t seed)
{
    uint8_t priv[32];
    size_t i;
    memset(h, 0, sizeof *h);
    sim_init(&h->sm, seed);
    for (i = 0; i < sizeof priv; i++)
        priv[i] = (uint8_t)(i * 7u + 1u);
    noise_keypair_from_private(&h->key, priv);
    h->saddr = sim_addr4(10, 0, 0, 1, 6810);
    h->db = store_open(":memory:");
    T_ASSERT(h->db != NULL);
    for (i = 1000; i <= 1010; i++) {
        store_user u;
        memset(&u, 0, sizeof u);
        u.cid = (int)i;
        snprintf(u.first_name, sizeof u.first_name, "User");
        snprintf(u.password_hash, sizeof u.password_hash, "x");
        u.network_rating = 5;
        T_EQ_INT(store_user_create(h->db, &u), 0);
    }
    h->unix_ms = 1800000000000LL;
    v2srv_config_defaults(&h->cfg);
    h->cfg.external = 1;
    h->cfg.listen = "10.0.0.1:6810";
    h->cfg.key = h->key;
    h->cfg.auth = test_auth;
    h->cfg.emit = srv_emit;
    h->cfg.emit_ud = h;
    h->cfg.random = sim_random_cb;
    h->cfg.random_ud = &h->sm;
    h->cfg.build_threads = 2;
    h->cfg.db = h->db;
    h->cfg.unix_ms = fake_unix;
    h->cfg.unix_ud = h;
    h_server(h);
}

static void h_free(h2 *h)
{
    int i;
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
}

static const uint8_t *second_key; /* h_client_key: a second server at the same address (failover) */
static const tp_addr *client_ip;  /* h_client_key: this address (a new port each) instead of one each */
/* h_client_key: this transport private key instead of a random one, and this
 * resume token to start with. */
static const uint8_t *client_priv;
static const v2c_resume *client_resume;
static uint64_t client_caps; /* h_client_key: CLIENT_INFO.caps */
static struct { sim *sm; const uint8_t *priv; } fixed_rng;

static void fixed_first_cb(void *ud, void *out, size_t n)
{
    (void)ud;
    if (fixed_rng.priv != NULL && n == 32) { /* the first call: the static key */
        memcpy(out, fixed_rng.priv, 32);
        fixed_rng.priv = NULL;
        return;
    }
    sim_random_cb(fixed_rng.sm, out, n);
}

static tcl *h_client_key(h2 *h, int cid, const char *pw, const char *label, uint8_t role, uint8_t rating,
                         const uint8_t *pub)
{
    tcl *t = &h->cl[h->ncl];
    v2c_config cc;
    tp_addr a = sim_addr4(10, 0, 1, (uint8_t)(h->ncl + 1), 40000);
    if (client_ip != NULL) {
        a = *client_ip;
        a.port = (uint16_t)(40000 + h->ncl);
    }
    int64_t off = (int64_t)(h->ncl * 1000003);
    memset(t, 0, sizeof *t);
    t->h = h;
    t->idx = h->ncl++;
    v2c_config_defaults(&cc);
    cc.servers[0].addr = h->saddr;
    memcpy(cc.servers[0].pub, pub, 32);
    cc.nservers = 1;
    if (second_key != NULL) {
        cc.servers[1].addr = h->saddr;
        memcpy(cc.servers[1].pub, second_key, 32);
        cc.nservers = 2;
    }
    cc.cid = (uint32_t)cid;
    cc.secret = pw;
    cc.label = label;
    cc.role = role;
    cc.rating = rating;
    cc.real_name = "Test User";
    cc.caps = client_caps;
    cc.random = sim_random_cb;
    cc.random_ud = &h->sm;
    if (client_priv != NULL) {
        fixed_rng.sm = &h->sm;
        fixed_rng.priv = client_priv;
        cc.random = fixed_first_cb;
    }
    cc.on_event = on_cev;
    cc.ud = t;
    t->c = v2c_new(&cc, (uint64_t)((int64_t)h->sm.now + off));
    T_ASSERT(t->c != NULL);
    t->n = sim_add(&h->sm, v2c_endpoint(t->c), &a, off);
    t->n->pump = cl_pump;
    t->n->ud = t;
    t->xpdr = 01200;
    if (client_resume != NULL)
        T_EQ_INT(v2c_resume_set(t->c, client_resume, fake_unix(h) / 1000), 0);
    T_EQ_INT(v2c_start(t->c, sim_node_now(t->n)), 0);
    return t;
}

static tcl *h_client(h2 *h, int cid, const char *pw, const char *label, uint8_t role, uint8_t rating)
{
    return h_client_key(h, cid, pw, label, role, rating, h->key.pub);
}

static void run_for(h2 *h, uint64_t us) { (void)sim_run(&h->sm, h->sm.now + us, NULL, NULL); }

static void fly(tcl *t, double lat, double lon, double alt_m, double vn_ms)
{
    t->fly = 1;
    t->lat0 = lat;
    t->lon0 = lon;
    t->alt_m = alt_m;
    t->vn_ms = vn_ms;
    t->fly_t0 = sim_node_now(t->n);
    t->next_frame = 0;
}

static int send_text(tcl *from, uint8_t kind, uint64_t to, const char *text)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_TEXT);
    m.u.text.to.kind = kind;
    m.u.text.to.session = to;
    m.u.text.text = slice_cstr(text);
    return v2c_send(from->c, &m);
}

/* ---- tests -------------------------------------------------------------------------------- */

typedef struct {
    int refusals;
    int secret_seen;
    char auth_failed[256];
} login_log_seen;

static void login_log_sink(void *ud, log_level lvl, const char *line)
{
    login_log_seen *ls = ud;
    (void)lvl;
    if (strstr(line, "wrong-s3cret") != NULL)
        ls->secret_seen = 1;
    if (strstr(line, "v2: login from ") == NULL)
        return;
    ls->refusals++;
    if (strstr(line, "AUTH_FAILED") != NULL)
        snprintf(ls->auth_failed, sizeof ls->auth_failed, "%s", line);
}

static void test_login(void)
{
    h2 h;
    tcl *ok, *bad, *susp, *ban, *pin, *badlabel;
    uint8_t wrong[32];
    store_ban b;
    login_log_seen ls;
    log_level was = log_get_level();
    T_CASE("v2srv login");
    memset(&ls, 0, sizeof ls);
    log_set_sink(login_log_sink, &ls);
    log_set_level(LOG_INFO);
    h_init(&h, 1);
    memset(&b, 0, sizeof b);
    snprintf(b.kind, sizeof b.kind, "cid");
    snprintf(b.target, sizeof b.target, "1003");
    snprintf(b.reason, sizeof b.reason, "test");
    T_EQ_INT(store_ban_add(h.db, &b), 0);
    memset(wrong, 0x5a, sizeof wrong);
    ok = h_client(&h, 1004, "pw", "DLH123", V2_ROLE_PILOT, 1);
    bad = h_client(&h, 1004, "wrong-s3cret", "DLH124", V2_ROLE_PILOT, 1);
    susp = h_client(&h, 1002, "pw", "DLH125", V2_ROLE_PILOT, 1);
    ban = h_client(&h, 1003, "pw", "DLH126", V2_ROLE_PILOT, 1);
    pin = h_client_key(&h, 1004, "pw", "DLH127", V2_ROLE_PILOT, 1, wrong);
    badlabel = h_client(&h, 1004, "pw", "SERVER", V2_ROLE_PILOT, 1);
    run_for(&h, 17 * SEC);
    T_EQ_INT(ok->online, 1);
    T_ASSERT(v2c_online(ok->c));
    T_EQ_INT((int)(ok->session >> 48), 1); /* edge 1 */
    T_ASSERT((ok->session & 0xffffffffffffull) != 0);
    T_ASSERT(ok->msgs[V2_MSG_SERVER_NOTICE] >= 1); /* MOTD */
    T_EQ_INT(bad->online, 0);
    T_EQ_INT(bad->failed, 1);
    T_EQ_INT(bad->fail_code, V2_EC_AUTH_FAILED);
    T_EQ_INT(susp->fail_code, V2_EC_SUSPENDED);
    T_EQ_INT(ban->fail_code, V2_EC_SUSPENDED);
    /* the core cannot even encode an invalid label: the server times the login out */
    T_EQ_INT(badlabel->online, 0);
    T_EQ_INT(count_errors(badlabel, V2_EC_AUTH_TIMEOUT), 1);
    /* A server that does not hold the pinned key never completes the handshake. */
    T_EQ_INT(pin->online, 0);
    T_EQ_INT(pin->failed, 0);
    T_ASSERT(!v2c_online(pin->c));
    {
        v2srv_stats st;
        v2srv_get_stats(h.v, &st);
        T_EQ_INT((long long)st.sessions, 1);
        T_EQ_INT((long long)st.logins, 1);
        T_ASSERT(st.login_failures >= 3);
    }
    h_free(&h);
    log_set_sink(NULL, NULL);
    log_set_level(was);

    T_CASE("v2srv refused logins are logged at info, without what was sent");
    T_ASSERT(ls.refusals >= 3);
    T_ASSERT(strstr(ls.auth_failed, "(cid 1004) refused: AUTH_FAILED") != NULL);
    T_ASSERT(strstr(ls.auth_failed, "10.0.1.") != NULL);
    T_EQ_INT(ls.secret_seen, 0);
}

static int tier_seen(const tcl *t, int tier)
{
    int i;
    for (i = 0; i < t->ntiers; i++)
        if (t->tiers[i] == tier)
            return 1;
    return 0;
}

static void test_tiers(void)
{
    h2 h;
    tcl *a, *b;
    v2c_aircraft *ac;
    int i, mono = 1;
    T_CASE("v2srv tiers and demand as an aircraft approaches and leaves");
    h_init(&h, 2);
    a = h_client(&h, 1004, "pw", "AAA1", V2_ROLE_PILOT, 1);
    b = h_client(&h, 1005, "pw", "BBB2", V2_ROLE_PILOT, 1);
    run_for(&h, 2 * SEC);
    T_ASSERT(v2c_online(a->c) && v2c_online(b->c));
    fly(a, 50.0, 8.0, 3000.0, 0.0);
    fly(b, 50.0 + 60.0 / 60.0, 8.0, 3000.0, -500.0); /* 60 nm north, 500 m/s south */
    run_for(&h, 5 * SEC);
    T_EQ_INT((long long)v2c_count(a->c), 0); /* out of range */
    /* closing: 60 nm at ~0.27 nm/s */
    run_for(&h, 60 * SEC);
    ac = v2c_find_session(a->c, b->session);
    T_ASSERT(ac != NULL);
    if (ac != NULL) {
        T_EQ_STR(ac->label, "BBB2");
        T_ASSERT(ac->have_state);
    }
    run_for(&h, 160 * SEC); /* passing overhead around t = 222 s */
    T_ASSERT(tier_seen(a, V2_TIER_A));
    T_ASSERT(tier_seen(b, V2_TIER_A));
    T_ASSERT(tier_seen(a, V2_TIER_D) || tier_seen(a, V2_TIER_E));
    /* approaching: tiers only get closer until A */
    for (i = 1; i < a->ntiers && a->tiers[i - 1] != V2_TIER_A; i++)
        if (a->tiers[i] > a->tiers[i - 1])
            mono = 0;
    T_ASSERT(mono);
    run_for(&h, 260 * SEC); /* gone 70+ nm south */
    T_EQ_INT((long long)v2c_count(a->c), 0);
    T_ASSERT(a->unbinds >= 1);
    T_ASSERT(a->ntiers > 0 && a->tiers[a->ntiers - 1] >= V2_TIER_E);
    h_free(&h);
}

static void test_loss(void)
{
    h2 h;
    tcl *a, *b;
    v2c_aircraft *ac;
    int i;
    T_CASE("v2srv latest-state recovery on a lossy link");
    h_init(&h, 3);
    a = h_client(&h, 1004, "pw", "LOS1", V2_ROLE_PILOT, 1);
    b = h_client(&h, 1005, "pw", "LOS2", V2_ROLE_PILOT, 1);
    for (i = 0; i < (int)h.sm.nnodes; i++) {
        h.sm.nodes[i].out.loss = 0.25;
        h.sm.nodes[i].out.delay_us = 30 * MS;
        h.sm.nodes[i].out.jitter_us = 10 * MS;
    }
    run_for(&h, 10 * SEC);
    T_ASSERT(v2c_online(a->c) && v2c_online(b->c));
    fly(a, 51.0, 0.0, 0.0, 0.0);
    fly(b, 51.01, 0.0, 0.0, 0.0);
    run_for(&h, 10 * SEC);
    a->xpdr = 07000; /* one discrete change, then nothing moves */
    run_for(&h, 20 * SEC);
    ac = v2c_find_session(b->c, a->session);
    T_ASSERT(ac != NULL);
    if (ac != NULL) {
        T_ASSERT(ac->have_state);
        T_EQ_INT(ac->m.disc.xpdr_code, 07000);
    }
    {
        v2c_stats st;
        v2c_get_stats(a->c, &st);
        T_ASSERT(st.states_sent >= 2);
    }
    h_free(&h);
}

static void test_text_labels(void)
{
    h2 h;
    tcl *a, *b, *c;
    v2_msg m;
    T_CASE("v2srv text by session id, duplicate labels, label search");
    h_init(&h, 4);
    a = h_client(&h, 1004, "pw", "DUP", V2_ROLE_PILOT, 1);
    b = h_client(&h, 1005, "pw", "DUP", V2_ROLE_PILOT, 1);
    c = h_client(&h, 1006, "pw", "OTHER", V2_ROLE_PILOT, 1);
    run_for(&h, 2 * SEC);
    T_ASSERT(a->online && b->online && c->online);
    T_ASSERT(a->session != b->session);
    fly(a, 40.0, -74.0, 1000.0, 0.0);
    fly(b, 40.02, -74.0, 1000.0, 0.0);
    fly(c, 40.04, -74.0, 1000.0, 0.0);
    run_for(&h, 3 * SEC);
    T_EQ_INT(send_text(c, V2_DEST_SESSION, b->session, "hello b"), 0);
    run_for(&h, 1 * SEC);
    T_EQ_STR(b->texts, "hello b|");
    T_EQ_INT(b->text_from, (long long)c->session);
    T_EQ_INT(a->ntexts, 0);
    /* nobody */
    T_EQ_INT(send_text(c, V2_DEST_SESSION, 0x1234567ull, "x"), 0);
    run_for(&h, 1 * SEC);
    T_EQ_INT(count_errors(c, V2_EC_NO_SUCH_SESSION), 1);
    /* both DUPs are in C's view under the same label */
    {
        v2c_aircraft *x = v2c_find_session(c->c, a->session), *y = v2c_find_session(c->c, b->session);
        T_ASSERT(x != NULL && y != NULL);
        if (x && y) {
            T_EQ_STR(x->label, "DUP");
            T_EQ_STR(y->label, "DUP");
            T_ASSERT(x->handle != y->handle);
        }
    }
    /* search: both, nearest first */
    v2_msg_init(&m, V2_MSG_LABEL_SEARCH);
    m.u.search.query_id = 7;
    m.u.search.label = slice_cstr("DUP");
    m.u.search.max = 8;
    T_EQ_INT(v2c_send(c->c, &m), 0);
    run_for(&h, 1 * SEC);
    T_EQ_INT(c->label_results, 1);
    T_EQ_INT(c->label_count, 2);
    T_EQ_INT(c->label_first, (long long)b->session);
    /* a source that is not the sender */
    v2_msg_init(&m, V2_MSG_TEXT);
    m.u.text.from = a->session;
    m.u.text.to.kind = V2_DEST_SESSION;
    m.u.text.to.session = b->session;
    m.u.text.text = slice_cstr("forged");
    T_EQ_INT(v2c_send(c->c, &m), 0);
    run_for(&h, 1 * SEC);
    T_EQ_INT(count_errors(c, V2_EC_SOURCE_INVALID), 1);
    T_ASSERT(strstr(b->texts, "forged") == NULL);
    /* radio: frequency text reaches the ones in view */
    v2_msg_init(&m, V2_MSG_TEXT);
    m.u.text.to.kind = V2_DEST_FREQUENCY;
    m.u.text.to.nfreq = 1;
    m.u.text.to.freq_khz[0] = 122800;
    m.u.text.text = slice_cstr("on unicom");
    T_EQ_INT(v2c_send(a->c, &m), 0);
    run_for(&h, 1 * SEC);
    T_ASSERT(strstr(b->texts, "on unicom") != NULL);
    T_ASSERT(strstr(c->texts, "on unicom") != NULL);
    h_free(&h);
}

static void file_plan(tcl *t, const char *route)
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
    T_EQ_INT(v2c_send(t->c, &m), 0);
}

static void query_plan(tcl *t, uint64_t subject)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN_QUERY);
    m.u.fp_query.subject = subject;
    T_EQ_INT(v2c_send(t->c, &m), 0);
}

static void claim(tcl *t, const char *sector)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_SECTOR_CLAIM);
    m.u.sector_claim.sector = slice_cstr(sector);
    m.u.sector_claim.facility = 4;
    m.u.sector_claim.freq_khz = 118505;
    T_EQ_INT(v2c_send(t->c, &m), 0);
}

static void test_plans_sectors(void)
{
    h2 h;
    tcl *p, *x, *y;
    v2_msg m;
    store_flightplan fp;
    T_CASE("v2srv flight plans, sector claims and fencing");
    h_init(&h, 5);
    p = h_client(&h, 1004, "pw", "BAW1", V2_ROLE_PILOT, 1);
    x = h_client(&h, 1005, "pw", "EGLL_TWR", V2_ROLE_ATC, 4);
    y = h_client(&h, 1006, "pw", "EGLL_TWR", V2_ROLE_ATC, 4);
    run_for(&h, 2 * SEC);
    T_ASSERT(p->online && x->online && y->online);
    file_plan(p, "CPT UL9 STU");
    run_for(&h, 1 * SEC);
    T_EQ_INT(x->fps, 1); /* relayed to controllers */
    T_EQ_STR(x->fp_route, "CPT UL9 STU");
    T_EQ_INT(store_fp_get(h.db, 1004, "BAW1", &fp), 0);
    T_ASSERT(strstr(fp.plan, "CPT UL9 STU") != NULL);
    T_EQ_INT(fp.cid, 1004);
    query_plan(y, p->session);
    run_for(&h, 1 * SEC);
    T_EQ_INT(y->fps, 2);
    /* a pilot cannot amend */
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp.op = V2_FP_AMEND;
    m.u.fp.subject = x->session;
    T_EQ_INT(v2c_send(p->c, &m), 0);
    run_for(&h, 1 * SEC);
    T_ASSERT(count_errors(p, V2_EC_NOT_AUTHORIZED) >= 1);

    claim(x, "EGLL_TWR");
    run_for(&h, 1 * SEC);
    T_EQ_INT(x->nsector, 1);
    T_EQ_INT(x->sector_res[0], V2_SECTOR_GRANTED);
    claim(y, "EGLL_TWR");
    run_for(&h, 1 * SEC);
    T_EQ_INT(y->nsector, 1);
    T_EQ_INT(y->sector_res[0], V2_SECTOR_DENIED);
    T_EQ_INT(y->sector_owner[0], (long long)x->session);
    /* the pilot sees X as a verified controller */
    {
        v2c_aircraft *a;
        fly(x, 51.47, -0.45, 0.0, 0.0);
        fly(y, 51.47, -0.46, 0.0, 0.0);
        fly(p, 51.48, -0.45, 0.0, 0.0);
        run_for(&h, 3 * SEC);
        a = v2c_find_session(p->c, x->session);
        T_ASSERT(a != NULL);
        if (a) {
            T_ASSERT(a->flags & V2_BIND_VERIFIED_ATC);
            T_EQ_INT(a->kind, V2_ROLE_ATC);
        }
        a = v2c_find_session(p->c, y->session);
        T_ASSERT(a != NULL && !(a->flags & V2_BIND_VERIFIED_ATC));
    }
    /* release, then Y gets it under a newer term */
    v2_msg_init(&m, V2_MSG_SECTOR_RELEASE);
    m.u.sector_release.sector = slice_cstr("EGLL_TWR");
    T_EQ_INT(v2c_send(x->c, &m), 0);
    run_for(&h, 1 * SEC);
    T_EQ_INT(x->sector_res[1], V2_SECTOR_RELEASED);
    claim(y, "EGLL_TWR");
    run_for(&h, 1 * SEC);
    T_EQ_INT(y->sector_res[1], V2_SECTOR_GRANTED);
    T_ASSERT(y->sector_term[1] > x->sector_term[0]);
    /* pilots cannot claim */
    claim(p, "EGLL_GND");
    run_for(&h, 1 * SEC);
    T_ASSERT(count_errors(p, V2_EC_NOT_AUTHORIZED) >= 2);
    h_free(&h);
}

static void amend_plan(tcl *t, uint64_t subject, const char *route)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp.op = V2_FP_AMEND;
    m.u.fp.subject = subject;
    m.u.fp.to.kind = V2_DEST_ALL_ATC;
    m.u.fp.plan.rules = slice_cstr("I");
    m.u.fp.plan.aircraft = slice_cstr("H/B744/L");
    m.u.fp.plan.dep = slice_cstr("EGLL");
    m.u.fp.plan.dest = slice_cstr("KJFK");
    m.u.fp.plan.route = slice_cstr(route);
    T_EQ_INT(v2c_send(t->c, &m), 0);
}

static void test_write_rate(void)
{
    h2 h;
    tcl *p, *x, *y;
    v2srv_stats st;
    store_flightplan fp;
    int i, fps0;
    T_CASE("v2srv store writes: a burst, then one a second, refused but not dropped");
    h_init(&h, 15);
    p = h_client(&h, 1004, "pw", "BAW1", V2_ROLE_PILOT, 1);
    x = h_client(&h, 1005, "pw", "EGLL_TWR", V2_ROLE_ATC, 4);
    y = h_client(&h, 1006, "pw", "EGLL_GND", V2_ROLE_ATC, 4);
    run_for(&h, 2 * SEC);
    T_ASSERT(p->online && x->online && y->online);
    file_plan(p, "CPT UL9 STU");
    run_for(&h, 1 * SEC);
    fps0 = y->fps;
    /* X amends 14 times at once: the burst (10) goes through */
    for (i = 0; i < 14; i++) {
        char r[32];
        snprintf(r, sizeof r, "CPT UL9 STU %d", i);
        amend_plan(x, p->session, r);
    }
    run_for(&h, 500 * MS);
    T_EQ_INT(y->fps - fps0, 10); /* V2S_WRITE_BURST */
    T_EQ_INT(count_errors(x, V2_EC_RATE_LIMITED), 4);
    T_ASSERT(v2c_online(x->c));
    T_EQ_INT(store_fp_get(h.db, 1004, "BAW1", &fp), 0);
    T_ASSERT(strstr(fp.plan, "CPT UL9 STU 9") != NULL);
    /* a claim is a write too: refused while the bucket is empty */
    claim(x, "EGLL_TWR");
    run_for(&h, 200 * MS);
    T_EQ_INT(count_errors(x, V2_EC_RATE_LIMITED), 5);
    T_EQ_INT(x->nsector, 0);
    /* one a second comes back */
    run_for(&h, 1100 * MS);
    claim(x, "EGLL_TWR");
    run_for(&h, 1 * SEC);
    T_EQ_INT(x->nsector, 1);
    T_EQ_INT(x->sector_res[0], V2_SECTOR_GRANTED);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((long long)st.writes_limited, 5);
    T_EQ_INT((long long)st.abuse_closes, 0);

    T_CASE("v2srv store writes: a sustained flood ends the session");
    for (i = 0; i < 40 && v2c_online(x->c); i++) {
        int k;
        for (k = 0; k < 15; k++)
            amend_plan(x, p->session, "FLOOD");
        run_for(&h, 1 * SEC);
    }
    T_ASSERT(!v2c_online(x->c) || x->failed);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((long long)st.abuse_closes, 1);
    T_ASSERT(v2c_online(p->c) && v2c_online(y->c));
    h_free(&h);
}

static void set_label(tcl *t, const char *label)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_LABEL_SET);
    m.u.label_set.label = slice_cstr(label);
    T_EQ_INT(v2c_send(t->c, &m), 0);
}

static void prefile(h2 *h, int cid, const char *label, const char *route, long long at_s)
{
    store_flightplan fp;
    memset(&fp, 0, sizeof fp);
    fp.cid = cid;
    snprintf(fp.callsign, sizeof fp.callsign, "%s", label);
    snprintf(fp.plan, sizeof fp.plan, "I:H/B744/L:480:EGLL:1200::FL350:KJFK:7::9::KBOS:/V/:%s", route);
    T_EQ_INT(store_fp_put(h->db, &fp, at_s), 0);
}

static void test_plan_relink(void)
{
    h2 h;
    tcl *p, *p2, *other, *old, *x;
    store_flightplan fp;
    v2srv_stats st;
    long long now_s;
    int fx;
    T_CASE("v2srv flight plans relink to the account's next session with the label");
    h_init(&h, 21);
    p = h_client(&h, 1004, "pw", "BAW1", V2_ROLE_PILOT, 1);
    x = h_client(&h, 1005, "pw", "EGLL_TWR", V2_ROLE_ATC, 4);
    run_for(&h, 2 * SEC);
    T_ASSERT(p->online && x->online);
    file_plan(p, "CPT UL9 STU");
    run_for(&h, 1 * SEC);
    T_EQ_INT(x->fps, 1);
    /* an orderly logoff keeps the plan stored; its window starts now */
    v2c_stop(p->c, sim_node_now(p->n));
    run_for(&h, 2 * SEC);
    T_EQ_INT(store_fp_get(h.db, 1004, "BAW1", &fp), 0);
    T_EQ_INT(fp.active_at, fake_unix(&h) / 1000 - 2);
    p2 = h_client(&h, 1004, "pw", "BAW1", V2_ROLE_PILOT, 1);
    run_for(&h, 2 * SEC);
    T_ASSERT(p2->online);
    T_EQ_INT(x->fps, 2); /* announced as if just filed */
    T_EQ_STR(x->fp_route, "CPT UL9 STU");
    T_EQ_INT(p2->fps, 1); /* and delivered to the pilot itself */
    T_EQ_STR(p2->fp_route, "CPT UL9 STU");
    x->fp_route[0] = '\0';
    query_plan(x, p2->session);
    run_for(&h, 1 * SEC);
    T_EQ_STR(x->fp_route, "CPT UL9 STU");
    T_EQ_INT(store_fp_get(h.db, 1004, "BAW1", &fp), 0);
    T_EQ_INT(fp.session_id, (long long)p2->session); /* attached to the new session */

    T_CASE("v2srv flight plans: another account's label is not its plan");
    other = h_client(&h, 1006, "pw", "BAW1", V2_ROLE_PILOT, 1);
    run_for(&h, 2 * SEC);
    T_ASSERT(other->online);
    T_EQ_INT(other->fps, 0);
    T_EQ_INT(x->fps, 3); /* the query answer only */

    T_CASE("v2srv flight plans: LABEL_SET takes the new label's plan, or none");
    set_label(p2, "BAW2");
    run_for(&h, 1 * SEC);
    T_EQ_STR(v2c_label(p2->c), "BAW2");
    query_plan(x, p2->session);
    run_for(&h, 1 * SEC);
    T_EQ_INT(count_errors(x, V2_EC_NO_FLIGHT_PLAN), 1);
    T_EQ_INT(store_fp_get(h.db, 1004, "BAW1", &fp), 0); /* still stored under the old label */
    /* prefiled (as the web API does) for a label: it links when the pilot takes it */
    now_s = fake_unix(&h) / 1000;
    prefile(&h, 1004, "BAW3", "DVR UL9 KONAN", now_s);
    run_for(&h, 5 * SEC);
    fx = x->fps;
    set_label(p2, "BAW3");
    run_for(&h, 1 * SEC);
    T_EQ_INT(x->fps, fx + 1);
    T_EQ_STR(x->fp_route, "DVR UL9 KONAN");
    T_EQ_STR(p2->fp_route, "DVR UL9 KONAN");
    /* back to BAW1 within the window: its plan comes back */
    run_for(&h, 5 * SEC);
    set_label(p2, "BAW1");
    run_for(&h, 1 * SEC);
    T_EQ_INT(x->fps, fx + 2);
    T_EQ_STR(x->fp_route, "CPT UL9 STU");

    T_CASE("v2srv flight plans: past the relink window, no plan; housekeeping purges it");
    prefile(&h, 1007, "OLD1", "OLD ROUTE", now_s - 86401);
    old = h_client(&h, 1007, "pw", "OLD1", V2_ROLE_PILOT, 1);
    run_for(&h, 2 * SEC);
    T_ASSERT(old->online);
    T_EQ_INT(old->fps, 0);
    T_EQ_INT(store_fp_get(h.db, 1007, "OLD1", &fp), 0);
    h.unix_ms += 3601000LL; /* the next hourly purge */
    run_for(&h, 2 * SEC);
    T_EQ_INT(store_fp_get(h.db, 1007, "OLD1", &fp), STORE_NOT_FOUND);
    T_EQ_INT(store_fp_get(h.db, 1004, "BAW3", &fp), 0); /* inside the window: kept */
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((long long)st.fp_relinked, 3);
    h_free(&h);
}

static void test_devkeys_per_account(void)
{
    h2 h;
    uint8_t pub[32];
    store_user u;
    unsigned i;
    T_CASE("v2srv device keys: at most 16 per account");
    h_init(&h, 16);
    memset(pub, 0, sizeof pub);
    for (i = 0; i < V2SRV_DEVKEYS_PER_ACCOUNT; i++) {
        pub[0] = (uint8_t)i;
        T_EQ_INT(v2srv_devkey_store(h.db, 1004, pub, "pc", 100), V2_EC_OK);
    }
    pub[0] = 0xee;
    T_EQ_INT(v2srv_devkey_store(h.db, 1004, pub, "one more", 100), V2_EC_SERVER_FULL);
    pub[0] = 3; /* a key it holds: an update */
    T_EQ_INT(v2srv_devkey_store(h.db, 1004, pub, "renamed", 101), V2_EC_OK);
    pub[0] = 0xee; /* another account is not affected */
    T_EQ_INT(v2srv_devkey_store(h.db, 1005, pub, "pc", 100), V2_EC_OK);
    /* a password change retires them all: room again */
    T_EQ_INT(store_user_get(h.db, 1004, &u), 0);
    u.token_epoch++;
    T_EQ_INT(store_user_update(h.db, &u), 0);
    T_EQ_INT(v2srv_devkey_store(h.db, 1004, pub, "new pc", 102), V2_EC_OK);
    h_free(&h);
}

static void test_kill_rate(void)
{
    h2 h;
    tcl *a, *b, *sup, *spam;
    v2_msg m;
    int i;
    T_CASE("v2srv kills and rate limits");
    h_init(&h, 6);
    a = h_client(&h, 1004, "pw", "AAA", V2_ROLE_PILOT, 1);
    b = h_client(&h, 1005, "pw", "BBB", V2_ROLE_PILOT, 1);
    sup = h_client(&h, 1000, "pw", "SUP", V2_ROLE_OBSERVER, 11);
    spam = h_client(&h, 1006, "pw", "SPAM", V2_ROLE_PILOT, 1);
    run_for(&h, 2 * SEC);
    v2_msg_init(&m, V2_MSG_KILL);
    m.u.kill.target = b->session;
    m.u.kill.reason = slice_cstr("go away");
    T_EQ_INT(v2c_send(a->c, &m), 0);
    run_for(&h, 1 * SEC);
    T_EQ_INT(count_errors(a, V2_EC_NOT_AUTHORIZED), 1);
    T_EQ_INT(b->killed, 0);
    T_EQ_INT(v2c_send(sup->c, &m), 0);
    run_for(&h, 3 * SEC);
    T_EQ_INT(b->killed, 1);
    T_ASSERT(!v2c_online(b->c));
    /* the killed session does not come back by itself */
    run_for(&h, 5 * SEC);
    T_EQ_INT(b->online, 1);

    for (i = 0; i < 150; i++)
        (void)send_text(spam, V2_DEST_SESSION, a->session, "spam");
    run_for(&h, 2 * SEC);
    T_ASSERT(count_errors(spam, V2_EC_RATE_LIMITED) >= 1);
    T_ASSERT(v2c_online(spam->c));
    for (i = 0; i < 400; i++)
        (void)send_text(spam, V2_DEST_SESSION, a->session, "spam");
    run_for(&h, 4 * SEC);
    T_ASSERT(!v2c_online(spam->c)); /* dropped for abuse */
    {
        v2srv_stats st;
        v2srv_get_stats(h.v, &st);
        T_ASSERT(st.rate_limited > 0);
        T_ASSERT(st.abuse_closes >= 1);
        T_ASSERT(st.kicks >= 1);
    }
    h_free(&h);
}

/* Stop the server and start it again with h->cfg (changed by the caller). */
static void h_restart(h2 *h)
{
    h->sn->ep = NULL;
    v2srv_stop(h->v);
    h->v = NULL;
    h_server(h);
}

/* hooks.login that holds every request until the test answers it. */
typedef struct {
    v2srv_login_done done[16];
    void *ctx[16];
    int n, total;
} held_logins;

static void hold_login(void *ud, const v2srv_login_req *req, v2srv_login_done done, void *ctx)
{
    held_logins *hl = ud;
    (void)req;
    hl->total++;
    if (hl->n < 16) {
        hl->done[hl->n] = done;
        hl->ctx[hl->n] = ctx;
        hl->n++;
    }
}

static void answer_logins(held_logins *hl, int result)
{
    int i, n = hl->n;
    v2srv_login_res r;
    memset(&r, 0, sizeof r);
    r.result = result;
    r.max_rating = 5;
    hl->n = 0;
    for (i = 0; i < n; i++)
        hl->done[i](hl->ctx[i], &r);
}

static void test_busy(void)
{
    h2 h;
    tcl *a, *b, *c;
    jobgate *g = jobgate_new(NULL, 8, 256);
    held_logins hl;
    v2srv_stats st;
    v2c_stats cs;
    int i;

    T_CASE("v2srv new logins are refused busy while the password-check gate sheds; clients back off");
    T_ASSERT(g != NULL);
    h_init(&h, 11);
    h.cfg.auth_gate = g; /* the gate FSD logins share */
    h_restart(&h);
    jobgate_set_shed(g, 1);
    a = h_client(&h, 1004, "pw", "BUSY1", V2_ROLE_PILOT, 1);
    run_for(&h, 1 * SEC);
    T_ASSERT(!v2c_online(a->c));
    T_EQ_INT(a->failed, 0); /* not a failure the user sees: retried */
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((long long)st.login_busy, 1);
    T_EQ_INT((long long)st.logins, 0);
    /* Ten seconds of refusals: the client waits 2 s, then 4, then 8 (each
     * +-50%), never retrying at once: at most four more attempts. */
    run_for(&h, 10 * SEC);
    v2srv_get_stats(h.v, &st);
    T_ASSERT(st.login_busy >= 2 && st.login_busy <= 5);
    T_EQ_INT(a->failed, 0);
    v2c_get_stats(a->c, &cs);
    T_EQ_INT((long long)cs.busy_retries, (long long)st.login_busy);
    jobgate_set_shed(g, 0);
    run_for(&h, 20 * SEC);
    T_ASSERT(v2c_online(a->c));
    T_EQ_INT(a->online, 1);
    T_EQ_INT(a->failed, 0);
    /* a resume needs no password check: it goes through while shedding */
    jobgate_set_shed(g, 1);
    a->n->out.down = a->n->in_down = 1;
    run_for(&h, 12 * SEC);
    a->n->out.down = a->n->in_down = 0;
    run_for(&h, 15 * SEC);
    T_ASSERT(v2c_online(a->c));
    T_ASSERT(a->resumed >= 1);
    jobgate_set_shed(g, 0);
    h_free(&h);

    T_CASE("v2srv logins waiting for the core are bounded (auth_concurrency + auth_queue)");
    memset(&hl, 0, sizeof hl);
    h_init(&h, 12);
    h.cfg.auth_gate = g;
    h.cfg.hooks.login = hold_login;
    h.cfg.hooks.ud = &hl;
    h.cfg.auth_concurrency = 1;
    h.cfg.auth_queue = 1;
    h_restart(&h);
    a = h_client(&h, 1004, "pw", "WAIT1", V2_ROLE_PILOT, 1);
    run_for(&h, 1 * SEC);
    b = h_client(&h, 1005, "pw", "WAIT2", V2_ROLE_PILOT, 1);
    run_for(&h, 1 * SEC);
    c = h_client(&h, 1006, "pw", "WAIT3", V2_ROLE_PILOT, 1);
    run_for(&h, 1 * SEC);
    T_EQ_INT(hl.n, 2); /* the third was refused busy, not queued */
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((long long)st.login_busy, 1);
    T_EQ_INT(c->failed, 0);
    /* the core is busy too: the answer is passed on as UNAVAILABLE, retried */
    answer_logins(&hl, V2SRV_LOGIN_BUSY);
    run_for(&h, 1 * SEC);
    T_EQ_INT(a->failed, 0);
    T_EQ_INT(b->failed, 0);
    T_ASSERT(!v2c_online(a->c));
    for (i = 0; i < 40 && !(v2c_online(a->c) && v2c_online(b->c) && v2c_online(c->c)); i++) {
        answer_logins(&hl, V2SRV_LOGIN_OK);
        run_for(&h, 1 * SEC);
    }
    T_ASSERT(v2c_online(a->c));
    T_ASSERT(v2c_online(b->c));
    T_ASSERT(v2c_online(c->c));
    T_EQ_INT(a->failed + b->failed + c->failed, 0);
    h_free(&h);
    jobgate_free(g);
}

static void test_session_limits(void)
{
    h2 h;
    tcl *a1, *a2, *a3, *b, *c;
    held_logins hl;
    v2srv_stats st;
    tp_addr nat = sim_addr4(10, 0, 9, 1, 0);
    uint64_t a1s;
    int i;

    T_CASE("v2srv sessions per address and in total");
    h_init(&h, 13);
    h.cfg.max_per_ip = 2;
    h.cfg.max_sessions = 3;
    h_restart(&h);
    client_ip = &nat; /* three users behind one NAT address */
    a1 = h_client(&h, 1004, "pw", "NAT1", V2_ROLE_PILOT, 1);
    a2 = h_client(&h, 1005, "pw", "NAT2", V2_ROLE_PILOT, 1);
    run_for(&h, 2 * SEC);
    a3 = h_client(&h, 1006, "pw", "NAT3", V2_ROLE_PILOT, 1);
    client_ip = NULL;
    run_for(&h, 2 * SEC);
    T_ASSERT(v2c_online(a1->c) && v2c_online(a2->c));
    T_ASSERT(!v2c_online(a3->c));
    T_EQ_INT(a3->failed, 1);
    T_EQ_INT(a3->fail_code, V2_EC_SERVER_FULL);
    b = h_client(&h, 1007, "pw", "OTHER1", V2_ROLE_PILOT, 1);
    run_for(&h, 2 * SEC);
    T_ASSERT(v2c_online(b->c));
    c = h_client(&h, 1008, "pw", "OTHER2", V2_ROLE_PILOT, 1);
    run_for(&h, 2 * SEC);
    T_ASSERT(!v2c_online(c->c));
    T_EQ_INT(c->fail_code, V2_EC_SERVER_FULL);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((long long)st.sessions, 3);
    T_EQ_INT((long long)st.refused_per_ip, 1);
    T_EQ_INT((long long)st.refused_full, 1);

    T_CASE("v2srv a resume of a session still online does not count twice");
    /* a1 loses its path long enough to give up on the connection (3 s) but
     * not long enough for the server to time it out (10 s): it comes back on
     * a new connection and takes its session over, though the address and
     * the server are both at their limits. */
    a1s = a1->session;
    a1->n->out.down = a1->n->in_down = 1;
    run_for(&h, 5 * SEC);
    a1->n->out.down = a1->n->in_down = 0;
    run_for(&h, 8 * SEC);
    T_ASSERT(v2c_online(a1->c));
    T_ASSERT(a1->resumed >= 1);
    T_EQ_INT((long long)a1->session, (long long)a1s);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((long long)st.sessions, 3);
    T_EQ_INT((long long)st.refused_per_ip, 1);
    T_EQ_INT((long long)st.refused_full, 1);
    /* a2 leaves: its address has room again */
    v2c_stop(a2->c, sim_node_now(a2->n));
    run_for(&h, 3 * SEC);
    client_ip = &nat;
    a3 = h_client(&h, 1006, "pw", "NAT3", V2_ROLE_PILOT, 1);
    client_ip = NULL;
    run_for(&h, 3 * SEC);
    T_ASSERT(v2c_online(a3->c));
    h_free(&h);

    T_CASE("v2srv new connections from an address with twice its limit are dropped before key work");
    memset(&hl, 0, sizeof hl);
    h_init(&h, 14);
    h.cfg.max_per_ip = 2;
    h.cfg.hooks.login = hold_login; /* logins wait: the sessions stay counted, not online */
    h.cfg.hooks.ud = &hl;
    h_restart(&h);
    client_ip = &nat;
    for (i = 0; i < 4; i++) {
        (void)h_client(&h, 1004 + i, "pw", "WAIT", V2_ROLE_PILOT, 1);
        run_for(&h, 1 * SEC);
    }
    (void)h_client(&h, 1009, "pw", "WAIT5", V2_ROLE_PILOT, 1);
    client_ip = NULL;
    run_for(&h, 2 * SEC);
    T_EQ_INT(hl.n, 4);
    v2srv_get_stats(h.v, &st);
    T_ASSERT(st.refused_per_ip_hs >= 1);
    T_EQ_INT((long long)st.connections, 4);
    {
        tp_endpoint_stats es;
        tp_endpoint_get_stats(v2srv_endpoint(h.v), &es);
        T_ASSERT(es.rx_admit_refused >= 1);
    }
    /* The held logins are answered: two get in, two are over the limit. */
    answer_logins(&hl, V2SRV_LOGIN_OK);
    run_for(&h, 2 * SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((long long)st.sessions, 2);
    h_free(&h);

    T_CASE("v2srv handshake drops per address are counted");
    h_init(&h, 17);
    h.cfg.max_per_ip = 0; /* only the transport's handshake rate (10/s, burst 20) */
    h_restart(&h);
    client_ip = &nat;
    for (i = 0; i < 26; i++)
        (void)h_client(&h, 1004 + (i % 3), "pw", "MANY", V2_ROLE_PILOT, 1);
    client_ip = NULL;
    run_for(&h, 1 * SEC);
    v2srv_get_stats(h.v, &st);
    T_ASSERT(st.hs_address_rate >= 1);
    T_EQ_INT((long long)st.max_sessions, V2SRV_MAX_SESSIONS_DEFAULT);
    h_free(&h);
}

static void test_resume_reuse(void)
{
    h2 h;
    tcl *a, *again, *thief;
    v2c_resume tok;
    uint8_t priv[32];
    uint64_t as;
    T_CASE("v2srv a token is used once, unless its own client asks again");
    h_init(&h, 18);
    memset(priv, 0x5a, sizeof priv);
    client_priv = priv;
    a = h_client(&h, 1004, "pw", "DLH1", V2_ROLE_PILOT, 1);
    client_priv = NULL;
    run_for(&h, 2 * SEC);
    T_ASSERT(v2c_online(a->c));
    as = a->session;
    T_EQ_INT(v2c_resume_get(a->c, sim_node_now(a->n), fake_unix(&h) / 1000, &tok), 0);
    /* a resumes with the token (it is used), then is cut off for good */
    a->n->out.down = a->n->in_down = 1;
    run_for(&h, 5 * SEC);
    a->n->out.down = a->n->in_down = 0;
    run_for(&h, 4 * SEC);
    T_ASSERT(v2c_online(a->c));
    T_ASSERT(a->resumed >= 1);
    a->n->out.down = a->n->in_down = 1;
    /* Someone else with the used token (another transport key): refused,
     * a new session. */
    client_resume = &tok;
    thief = h_client(&h, 1004, "pw", "DLH1", V2_ROLE_PILOT, 1);
    run_for(&h, 3 * SEC);
    T_ASSERT(v2c_online(thief->c));
    T_EQ_INT(thief->resumed, 0);
    T_ASSERT(thief->session != as);
    /* The same client (its transport key) whose answer was lost asks again
     * with it: its session. */
    client_priv = priv;
    again = h_client(&h, 1004, "pw", "DLH1", V2_ROLE_PILOT, 1);
    client_priv = NULL;
    client_resume = NULL;
    run_for(&h, 3 * SEC);
    T_ASSERT(v2c_online(again->c));
    T_EQ_INT(again->resumed, 1);
    T_EQ_INT((long long)again->session, (long long)as);
    h_free(&h);
}

static void test_restart(void)
{
    h2 h;
    tcl *p, *x;
    uint64_t ps, xs;
    long long term;
    T_CASE("v2srv resume across a server restart");
    h_init(&h, 7);
    p = h_client(&h, 1004, "pw", "AFR22", V2_ROLE_PILOT, 1);
    x = h_client(&h, 1005, "pw", "LFPG_TWR", V2_ROLE_ATC, 4);
    run_for(&h, 2 * SEC);
    fly(p, 49.0, 2.5, 1000.0, 0.0);
    fly(x, 49.01, 2.55, 0.0, 0.0);
    file_plan(p, "PG UT182 NIK");
    claim(x, "LFPG_TWR");
    run_for(&h, 3 * SEC);
    T_EQ_INT(x->sector_res[0], V2_SECTOR_GRANTED);
    term = x->sector_term[0];
    ps = p->session;
    xs = x->session;
    T_ASSERT(v2c_find_session(x->c, ps) != NULL);

    /* crash: the endpoint vanishes, a new server starts with the same key and store */
    h.sn->ep = NULL;
    v2srv_stop(h.v);
    h.v = NULL;
    run_for(&h, 1 * SEC);
    h_server(&h);
    run_for(&h, 20 * SEC);
    T_ASSERT(v2c_online(p->c));
    T_ASSERT(v2c_online(x->c));
    T_EQ_INT(p->session, (long long)ps);
    T_EQ_INT(x->session, (long long)xs);
    T_ASSERT(p->resumed >= 1 && x->resumed >= 1);
    T_EQ_STR(v2c_label(p->c), "AFR22");
    /* the sector came back under the same term, and the plan with the session */
    T_ASSERT(x->nsector >= 2);
    T_EQ_INT(x->sector_res[x->nsector - 1], V2_SECTOR_GRANTED);
    T_EQ_INT(x->sector_term[x->nsector - 1], term);
    x->fp_route[0] = '\0';
    query_plan(x, ps); /* answered from the store: this server never saw the plan filed */
    run_for(&h, 2 * SEC);
    T_EQ_STR(x->fp_route, "PG UT182 NIK");
    T_ASSERT(v2c_find_session(x->c, ps) != NULL); /* bound again */
    {
        v2srv_stats st;
        v2srv_get_stats(h.v, &st);
        T_EQ_INT((long long)st.resumes, 2);
    }
    /* a sector whose owner does not come back is free after the grace */
    {
        tcl *y = h_client(&h, 1006, "pw", "LFPG_TWR", V2_ROLE_ATC, 4);
        x->n->out.down = 1;
        x->n->in_down = 1;
        run_for(&h, 30 * SEC);
        claim(y, "LFPG_TWR");
        run_for(&h, 2 * SEC);
        T_EQ_INT(y->sector_res[0], V2_SECTOR_HELD);
        run_for(&h, 130 * SEC);
        claim(y, "LFPG_TWR");
        run_for(&h, 2 * SEC);
        T_EQ_INT(y->sector_res[1], V2_SECTOR_GRANTED);
        T_ASSERT(y->sector_term[1] > term);
    }
    h_free(&h);
}

/* A cluster's shared token keys: a session resumes on another node (a
 * server with another static key), sector and all, when the store is
 * shared; without shared keys the token is refused there. */
static size_t shared_keys(void *ud, uint8_t (*out)[32], size_t cap)
{
    (void)ud;
    if (cap < 1)
        return 0;
    memset(out[0], 0x5a, 32);
    return 1;
}

/* before/after: the servers use the group's keys; same_key: the second
 * server has the first one's static key (a single server that became node 1
 * of a seeded group, started with its old --v2-key). */
static void node_switch(int before, int after, int same_key, unsigned seed)
{
    int resumes = after && (before || same_key);
    h2 h;
    tcl *x;
    uint64_t xs;
    long long term;
    noise_keypair k2;
    uint8_t priv[32];
    v2srv_stats st;
    memset(priv, 0x33, sizeof priv);
    noise_keypair_from_private(&k2, priv);
    h_init(&h, seed);
    if (before) { /* node 1 with the group's keys */
        v2srv_stop(h.v);
        h.v = NULL;
        h.cfg.token_keys = shared_keys;
        h_server(&h);
    }
    second_key = k2.pub;
    x = h_client(&h, 1005, "pw", "LFPG_TWR", V2_ROLE_ATC, 4);
    second_key = NULL;
    run_for(&h, 2 * SEC);
    fly(x, 49.01, 2.55, 0.0, 0.0);
    claim(x, "LFPG_TWR");
    run_for(&h, 3 * SEC);
    T_EQ_INT(x->sector_res[0], V2_SECTOR_GRANTED);
    term = x->sector_term[0];
    xs = x->session;

    /* node 1 dies; node 2 (another key, edge 2, the same replicated store)
     * takes its address, or the same server comes back as a group member */
    h.sn->ep = NULL;
    v2srv_stop(h.v);
    h.v = NULL;
    if (!same_key) {
        h.cfg.key = k2;
        h.cfg.edge_id = 2;
    }
    h.cfg.token_keys = after ? shared_keys : NULL;
    run_for(&h, 1 * SEC);
    h_server(&h);
    run_for(&h, 25 * SEC);
    T_ASSERT(v2c_online(x->c));
    v2srv_get_stats(h.v, &st);
    if (resumes) {
        T_EQ_INT(x->session, (long long)xs);
        T_EQ_INT((long long)st.resumes, 1);
        T_EQ_INT(x->sector_res[x->nsector - 1], V2_SECTOR_GRANTED); /* found in the store */
        T_EQ_INT(x->sector_term[x->nsector - 1], term);
    } else {
        T_ASSERT(x->session != xs); /* a new session */
        T_EQ_INT((long long)st.resumes, 0);
        T_ASSERT(st.resume_failures >= 1);
    }
    h_free(&h);
}

static void test_node_switch(void)
{
    T_CASE("v2srv resume on another node with the group's token keys");
    node_switch(1, 1, 0, 11);
    T_CASE("v2srv resume on another node without shared keys is refused");
    node_switch(0, 0, 0, 12);
    T_CASE("v2srv a single server's token resumes on the group member that kept its key");
    node_switch(0, 1, 1, 13);
    T_CASE("v2srv a single server's token is refused by another group member (log in again)");
    node_switch(0, 1, 0, 14);
}

/* ---- plaintext FSD interop over loopback ---------------------------------------------------- */

typedef struct {
    env e;
    v2srv *v;
    v2c *c[4];
    tcl t[4];
    int nc;
} fx;

static void fx_pump(fx *f, int rounds)
{
    int i, k;
    for (i = 0; i < rounds; i++) {
        int wait = v2srv_timeout_ms(f->v, 5);
        for (k = 0; k < f->nc; k++)
            wait = v2c_timeout_ms(f->c[k], wait);
        loop_run_once(f->e.l, wait);
        fsd_server_flush(f->e.srv);
        v2srv_service(f->v);
        for (k = 0; k < f->nc; k++)
            v2c_service(f->c[k]);
        fsd_server_flush(f->e.srv);
    }
}

static v2c *fx_client(fx *f, const char *label, int cid)
{
    v2c_config cc;
    tcl *t = &f->t[f->nc];
    v2c *c;
    memset(t, 0, sizeof *t);
    v2c_config_defaults(&cc);
    T_EQ_INT(v2c_config_link(&cc, v2srv_join_link(f->v)), 0);
    cc.cid = (uint32_t)cid;
    cc.secret = "pw";
    cc.label = label;
    cc.on_event = on_cev;
    cc.ud = t;
    c = v2c_new(&cc, tp_driver_now());
    T_ASSERT(c != NULL);
    T_EQ_INT(v2c_attach(c, f->e.l), 0);
    T_EQ_INT(v2c_start(c, tp_driver_now()), 0);
    f->c[f->nc++] = c;
    return c;
}

static void fx_fly(v2c *c, double lat, double lon)
{
    v2_motion m;
    memset(&m, 0, sizeof m);
    m.kind = V2_MODEL_FULL;
    m.lat = deg_lat(lat);
    m.lon = deg_lon(lon);
    m.alt = 100000;
    m.disc.xpdr_code = 01200;
    m.disc.xpdr_mode = V2_XPDR_MODE_C;
    (void)v2c_set_own(c, &m, tp_driver_now());
}

/* Everything here runs on real sockets and threads (password checks on the
 * workers, handshakes on their own threads), so waits are for conditions,
 * never for a number of loop passes: up to FX_WAIT_MS of wall time. */
#define FX_WAIT_MS 15000

static int fx_wait_online(fx *f, int n)
{
    long long until = loop_now_ms() + FX_WAIT_MS;
    int k, ok = 0;
    while (!ok && loop_now_ms() < until) {
        fx_pump(f, 1);
        ok = 1;
        for (k = 0; k < n; k++)
            ok &= v2c_online(f->c[k]);
    }
    return ok;
}

/* A line starting with prefix already received by c: copied (without
 * CRLF) and consumed with everything before it. 0 if found. */
static int fx_take(tclient *c, const char *prefix, char *out, size_t cap)
{
    size_t start = 0, i, plen = strlen(prefix);
    tc_drain(c);
    for (i = 0; i + 1 < c->n; i++) {
        if (c->in[i] != '\r' || c->in[i + 1] != '\n')
            continue;
        if (i - start >= plen && memcmp(c->in + start, prefix, plen) == 0) {
            size_t len = i - start, k = len < cap - 1u ? len : cap - 1u;
            memcpy(out, c->in + start, k);
            out[k] = '\0';
            memmove(c->in, c->in + i + 2, c->n - (i + 2));
            c->n -= i + 2;
            return 0;
        }
        start = i + 2;
    }
    return -1;
}

/* Wait for a line on the FSD client while every side (FSD, v2 server, v2
 * clients) keeps running. */
static int fx_expect(fx *f, tclient *c, const char *prefix, char *out, size_t cap)
{
    long long until = loop_now_ms() + FX_WAIT_MS;
    while (loop_now_ms() < until) {
        if (fx_take(c, prefix, out, cap) == 0)
            return 0;
        fx_pump(f, 1);
    }
    return fx_take(c, prefix, out, cap);
}

/* Demo traffic (cfg.demo_pilots): aircraft the server flies itself are
 * bound to a pilot nearby, with demo identities, and what the pilot shows
 * of them moves around their circles. */
typedef struct {
    v2c *c;
    uint64_t now;
    int demo, with_state;
    uint32_t lat[16];
    uint64_t session[16];
} demo_seen;

static void demo_each(void *ctx, v2c_aircraft *ac)
{
    demo_seen *ds = ctx;
    v2_pose pose;
    if (ac->cid < 999000u || strcmp(ac->real_name, "Demo Pilot") != 0)
        return;
    if (ds->demo < 16) {
        ds->session[ds->demo] = ac->session;
        ds->lat[ds->demo] = v2c_pose(ds->c, ac, ds->now, &pose) == 0 ? pose.lat : 0;
    }
    ds->demo++;
    ds->with_state += ac->have_state != 0;
}

static void test_demo(void)
{
    h2 h;
    tcl *p;
    demo_seen a, b;
    v2srv_stats st;
    int i, moved = 0;
    T_CASE("v2srv demo traffic");
    h_init(&h, 7);
    T_ASSERT(h.cfg.demo_lat == 32.7336 && h.cfg.demo_lon == -117.1897); /* KSAN before an override */
    h.sn->ep = NULL;
    v2srv_stop(h.v);
    h.cfg.demo_pilots = 6;
    h.cfg.demo_lat = 51.47;
    h.cfg.demo_lon = -0.45;
    h_server(&h);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((int)st.demo_pilots, 6);
    p = h_client(&h, 1004, "pw", "OBS1", V2_ROLE_PILOT, 1);
    run_for(&h, 3 * SEC);
    fly(p, 51.47, -0.45, 300.0, 0.0);
    run_for(&h, 5 * SEC);
    memset(&a, 0, sizeof a);
    a.c = p->c;
    a.now = sim_node_now(p->n);
    v2c_each(p->c, demo_each, &a);
    T_EQ_INT(a.demo, 6);
    T_EQ_INT(a.with_state, 6);
    run_for(&h, 5 * SEC);
    memset(&b, 0, sizeof b);
    b.c = p->c;
    b.now = sim_node_now(p->n);
    v2c_each(p->c, demo_each, &b);
    T_EQ_INT(b.demo, 6);
    for (i = 0; i < 6; i++)
        moved += b.session[i] == a.session[i] && b.lat[i] != a.lat[i];
    T_ASSERT(moved >= 4); /* circling: shown somewhere else 5 s later */
    /* out of range bounds: the server refuses to start */
    h.cfg.demo_pilots = V2SRV_DEMO_MAX + 1u;
    T_ASSERT(v2srv_start(&h.cfg, NULL, NULL, NULL) == NULL);
    h_free(&h);
}

/* Demo traffic with plaintext FSD: each demo aircraft has a peer, so a
 * plaintext pilot sees it announced and its @ positions; a kick takes it
 * out of the world and FSD, and it comes back later. */
static void test_fsd_demo(void)
{
    fx f;
    fsd_config fc;
    v2srv_config vc;
    tclient fsd1;
    noise_keypair key;
    v2srv_stats st;
    fsd_online o;
    char line[512];
    uint8_t priv[32];
    T_CASE("v2srv demo traffic with plaintext FSD clients");
    memset(&f, 0, sizeof f);
    env_config(&fc);
    T_EQ_INT(env_start_cfg(&f.e, &fc), 0);
    memset(priv, 5, sizeof priv);
    noise_keypair_from_private(&key, priv);
    v2srv_config_defaults(&vc);
    vc.listen = "127.0.0.1:0";
    vc.key = key;
    vc.auth = fc.auth;
    vc.build_threads = 1;
    vc.demo_pilots = 3;
    vc.demo_lat = 51.47;
    vc.demo_lon = -0.45;
    f.v = v2srv_start(&vc, f.e.l, f.e.w, f.e.srv);
    T_ASSERT(f.v != NULL);
    if (f.v == NULL) {
        env_stop(&f.e);
        return;
    }
    /* listed for the web view before any plaintext client is online */
    T_EQ_INT(fsd_find(f.e.srv, slice_cstr("DLH100"), &o), 0);
    T_EQ_INT(o.v2, 1);
    T_EQ_INT(o.cid, 999000);
    login_pilot(&f.e, &fsd1, "FSD1", 1001, 100);
    pump(&f.e, 5);
    tc_send(&f.e, &fsd1, "@N:FSD1:1200:1:51.47000:-0.45000:1000:0:0:0");
    T_ASSERT(fx_expect(&f, &fsd1, "@N:DLH100:1000:1:", line, sizeof line) == 0);
    T_EQ_INT(fsd_find(f.e.srv, slice_cstr("BAW107"), &o), 0);
    T_ASSERT(o.lat > 51.3 && o.lat < 51.7);
    /* a kick: gone from FSD and the world, back after a while */
    T_EQ_INT(fsd_kick(f.e.srv, slice_cstr("BAW107"), "test"), 0);
    T_ASSERT(fx_expect(&f, &fsd1, "#DPBAW107", line, sizeof line) == 0);
    v2srv_get_stats(f.v, &st);
    T_EQ_INT((int)st.demo_pilots, 2);
    T_ASSERT(fsd_find(f.e.srv, slice_cstr("BAW107"), &o) != 0);
    tc_close(&fsd1);
    workers_stop(f.e.w);
    v2srv_stop(f.v); /* the remaining peers leave with it */
    T_EQ_INT((int)fsd_peer_count(f.e.srv), 0);
    fsd_server_stop(f.e.srv);
    loop_free(f.e.l);
}

static void test_fsd_interop(void)
{
    fx f;
    fsd_config fc;
    v2srv_config vc;
    tclient fsd1;
    noise_keypair key;
    v2c *a, *b, *first, *second;
    tcl *t_first, *t_second;
    fsd_online o;
    char line[512];
    uint8_t priv[32];
    long long until;
    int i;
    T_CASE("v2srv interop with plaintext FSD clients");
    memset(&f, 0, sizeof f);
    env_config(&fc);
    T_EQ_INT(env_start_cfg(&f.e, &fc), 0);
    memset(priv, 3, sizeof priv);
    noise_keypair_from_private(&key, priv);
    v2srv_config_defaults(&vc);
    vc.listen = "127.0.0.1:0";
    vc.key = key;
    vc.auth = fc.auth;
    vc.build_threads = 1;
    f.v = v2srv_start(&vc, f.e.l, f.e.w, f.e.srv);
    T_ASSERT(f.v != NULL);
    if (f.v == NULL) {
        env_stop(&f.e);
        return;
    }
    T_ASSERT(strncmp(v2srv_join_link(f.v), "openfsd://127.0.0.1:", 20) == 0);

    /* a plaintext pilot first, so peers are announced to it */
    login_pilot(&f.e, &fsd1, "FSD1", 1001, 100);
    pump(&f.e, 5);
    tc_send(&f.e, &fsd1, "@N:FSD1:1200:1:51.47000:-0.45000:1000:0:0:0");
    a = fx_client(&f, "DUP", 1000);
    b = fx_client(&f, "DUP", 1001);
    T_ASSERT(fx_wait_online(&f, 2));
    {
        /* the connection's transport statistics, for a host's status display */
        tp_conn_stats cs;
        T_EQ_INT(v2c_conn_stats(a, &cs), 0);
        T_ASSERT(cs.packets_sent > 0 && cs.packets_received > 0 && cs.srtt_us > 0);
    }
    /* two v2 sessions labelled DUP: the FSD client sees DUP and an alias */
    T_ASSERT(fx_expect(&f, &fsd1, "#APDUP:", line, sizeof line) == 0);
    T_ASSERT(fx_expect(&f, &fsd1, "#APDUP_2:", line, sizeof line) == 0);
    /* Which one got the alias depends on which login finished second (the
     * password checks run side by side on the workers), not on the order
     * the clients started. */
    T_EQ_INT(fsd_find(f.e.srv, slice_cstr("DUP_2"), &o), 0);
    T_ASSERT(o.id == v2c_session(a) || o.id == v2c_session(b));
    second = o.id == v2c_session(a) ? a : b;
    first = second == a ? b : a;
    t_first = first == a ? &f.t[0] : &f.t[1];
    t_second = second == a ? &f.t[0] : &f.t[1];
    T_EQ_INT(o.v2, 1);
    T_EQ_STR(o.callsign, "DUP");
    T_EQ_STR(o.alias, "DUP_2");
    /* v2 positions reach it as @ lines */
    until = loop_now_ms() + FX_WAIT_MS;
    line[0] = '\0';
    while (loop_now_ms() < until && fx_take(&fsd1, "@N:DUP", line, sizeof line) != 0) {
        fx_fly(a, 51.48, -0.45);
        fx_fly(b, 51.49, -0.45);
        fx_pump(&f, 2);
    }
    T_ASSERT(strncmp(line, "@N:DUP:1200:", 12) == 0 || strncmp(line, "@N:DUP_2:1200:", 14) == 0);
    /* the FSD pilot is in the v2 world: a and b get it bound */
    tc_send(&f.e, &fsd1, "@N:FSD1:1200:1:51.47000:-0.45000:1000:0:0:0");
    {
        int found = 0;
        long long resend = 0;
        until = loop_now_ms() + FX_WAIT_MS;
        while (!found && loop_now_ms() < until) {
            v2c_aircraft *x = NULL;
            fsd_online fo;
            fx_pump(&f, 1);
            if (loop_now_ms() >= resend) {
                tc_send(&f.e, &fsd1, "@N:FSD1:1200:1:51.47000:-0.45000:1000:0:0:0");
                resend = loop_now_ms() + 250;
            }
            if (fsd_find(f.e.srv, slice_cstr("FSD1"), &fo) == 0)
                x = v2c_find_session(a, fo.id);
            found = x != NULL && strcmp(x->label, "FSD1") == 0;
        }
        T_ASSERT(found);
    }
    /* text FSD -> v2 (by alias) and v2 -> FSD (by session id) */
    tc_send(&f.e, &fsd1, "#TMFSD1:DUP_2:hello two");
    until = loop_now_ms() + FX_WAIT_MS;
    while (t_second->ntexts == 0 && loop_now_ms() < until)
        fx_pump(&f, 1);
    fx_pump(&f, 5); /* anything misrouted would have arrived by now too */
    T_EQ_STR(t_second->texts, "hello two|");
    T_EQ_INT(t_first->ntexts, 0);
    T_EQ_INT(fsd_find(f.e.srv, slice_cstr("FSD1"), &o), 0);
    T_EQ_INT(v2c_text_to(first, o.id, "hi fsd"), 0);
    T_ASSERT(fx_expect(&f, &fsd1, "#TMDUP:FSD1:hi fsd", line, sizeof line) == 0);
    T_EQ_INT(v2c_text_to(second, o.id, "hi again"), 0);
    T_ASSERT(fx_expect(&f, &fsd1, "#TMDUP_2:FSD1:hi again", line, sizeof line) == 0);
    /* the web view lists v2 sessions with ids and their alias */
    T_EQ_INT(fsd_find(f.e.srv, slice_cstr("DUP_2"), &o), 0);
    T_EQ_INT((long long)o.id, (long long)v2c_session(second));
    /* a v2 session leaving is a #DP for the FSD client */
    v2c_stop(second, tp_driver_now());
    T_ASSERT(fx_expect(&f, &fsd1, "#DPDUP_2", line, sizeof line) == 0);
    tc_close(&fsd1);
    for (i = 0; i < f.nc; i++)
        v2c_free(f.c[i]);
    f.nc = 0;
    workers_stop(f.e.w);
    v2srv_stop(f.v);
    fsd_server_stop(f.e.srv);
    loop_free(f.e.l);
}

/* The accounts used by the loopback flight plan tests. */
static store *fx_store(void)
{
    store *db;
    int i;
    db = store_open(":memory:");
    T_ASSERT(db != NULL);
    if (db == NULL)
        return NULL;
    for (i = 1000; i <= 1001; i++) {
        store_user u;
        memset(&u, 0, sizeof u);
        u.cid = i;
        memcpy(u.first_name, "User", 5);
        memcpy(u.password_hash, "x", 2);
        u.network_rating = 5;
        T_EQ_INT(store_user_create(db, &u), 0);
    }
    return db;
}

/* A plaintext controller amends a v2 pilot's plan: relayed as before, and
 * the pilot's session keeps and stores the amended plan under its account
 * and label. */
static void test_fsd_amend_v2(void)
{
    fx f;
    fsd_config fc;
    v2srv_config vc;
    tclient atc;
    noise_keypair key;
    store *db;
    store_flightplan fp;
    v2c *a;
    char line[512];
    uint8_t priv[32];
    long long until;
    int i, ok;
    T_CASE("v2srv: a plaintext controller's amendment of a v2 pilot's plan is stored");
    memset(&f, 0, sizeof f);
    db = fx_store();
    if (db == NULL)
        return;
    env_config(&fc);
    T_EQ_INT(env_start_cfg(&f.e, &fc), 0);
    memset(priv, 3, sizeof priv);
    noise_keypair_from_private(&key, priv);
    v2srv_config_defaults(&vc);
    vc.listen = "127.0.0.1:0";
    vc.key = key;
    vc.auth = fc.auth;
    vc.db = db;
    vc.build_threads = 1;
    f.v = v2srv_start(&vc, f.e.l, f.e.w, f.e.srv);
    T_ASSERT(f.v != NULL);
    if (f.v == NULL) {
        env_stop(&f.e);
        store_close(db);
        return;
    }
    login_atc(&f.e, &atc, "LON_CTR", 1000, 5);
    pump(&f.e, 5);
    tc_send(&f.e, &atc, "%LON_CTR:28550:6:100:5:51.47000:-0.45000:0");
    a = fx_client(&f, "BAW9", 1001);
    f.t[0].c = a;
    T_ASSERT(fx_wait_online(&f, 1));
    T_ASSERT(fx_expect(&f, &atc, "#APBAW9:", line, sizeof line) == 0);
    file_plan(&f.t[0], "DCT");
    T_ASSERT(fx_expect(&f, &atc, "$FPBAW9:*A:I:H/B744/L:480:EGLL:1200:", line, sizeof line) == 0);
    /* The relay reaches the controller before the filing is stored (a
     * worker writes it): amend only once it is, or the amendment may be
     * stored first and the older filing refused (revision 1, not 2). */
    until = loop_now_ms() + FX_WAIT_MS;
    ok = 0;
    while (!ok && loop_now_ms() < until) {
        fx_pump(&f, 1);
        ok = store_fp_get(db, 1001, "BAW9", &fp) == 0 && fp.revision == 1;
    }
    T_ASSERT(ok);
    tc_send(&f.e, &atc, "$AMLON_CTR:SERVER:BAW9:I:H/B744/L:480:EGLL:1200:0:FL370:KJFK:7:0:9:0:KBOS:/V/:NEWROUTE");
    until = loop_now_ms() + FX_WAIT_MS;
    ok = 0;
    while (!ok && loop_now_ms() < until) {
        fx_pump(&f, 1);
        ok = store_fp_get(db, 1001, "BAW9", &fp) == 0 && strstr(fp.plan, "NEWROUTE") != NULL;
    }
    T_ASSERT(ok);
    T_ASSERT(ok && fp.revision == 2 && strstr(fp.plan, "FL370") != NULL);
    /* A v2 controller's amendment is stored once by the v2 server (FSD
     * relays it to plaintext controllers without storing it again). */
    {
        v2c_config cc;
        v2c *x;
        v2_msg m;
        tcl *t = &f.t[f.nc];
        memset(t, 0, sizeof *t);
        v2c_config_defaults(&cc);
        T_EQ_INT(v2c_config_link(&cc, v2srv_join_link(f.v)), 0);
        cc.cid = 1000;
        cc.secret = "pw";
        cc.label = "LON_S_CTR";
        cc.role = V2_ROLE_ATC;
        cc.rating = 5;
        cc.on_event = on_cev;
        cc.ud = t;
        x = v2c_new(&cc, tp_driver_now());
        T_ASSERT(x != NULL);
        if (x != NULL) {
            t->c = x;
            T_EQ_INT(v2c_attach(x, f.e.l), 0);
            T_EQ_INT(v2c_start(x, tp_driver_now()), 0);
            f.c[f.nc++] = x;
            T_ASSERT(fx_wait_online(&f, 2));
            v2_msg_init(&m, V2_MSG_ATC_CONFIG); /* a working controller to FSD */
            m.u.atc_config.facility = 6;
            m.u.atc_config.range_nm = 100;
            m.u.atc_config.nfreq = 1;
            m.u.atc_config.freq_khz[0] = 128050;
            T_EQ_INT(v2c_send(x, &m), 0);
            fx_pump(&f, 10);
            v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
            m.u.fp.op = V2_FP_AMEND;
            m.u.fp.subject = v2c_session(a);
            m.u.fp.to.kind = V2_DEST_ALL_ATC;
            m.u.fp.plan.rules = slice_cstr("I");
            m.u.fp.plan.dep = slice_cstr("EGLL");
            m.u.fp.plan.dest = slice_cstr("KJFK");
            m.u.fp.plan.route = slice_cstr("V2ROUTE");
            T_EQ_INT(v2c_send(x, &m), 0);
            T_ASSERT(fx_expect(&f, &atc, "$AMLON_S_CTR:*A:BAW9:", line, sizeof line) == 0);
            until = loop_now_ms() + FX_WAIT_MS;
            ok = 0;
            while (!ok && loop_now_ms() < until) {
                fx_pump(&f, 1);
                ok = store_fp_get(db, 1001, "BAW9", &fp) == 0 && strstr(fp.plan, "V2ROUTE") != NULL;
            }
            fx_pump(&f, 20);
            T_ASSERT(store_fp_get(db, 1001, "BAW9", &fp) == 0 && strstr(fp.plan, "V2ROUTE") != NULL);
            T_EQ_INT((int)fp.revision, 3);
        }
    }
    tc_close(&atc);
    for (i = 0; i < f.nc; i++)
        v2c_free(f.c[i]);
    f.nc = 0;
    workers_stop(f.e.w);
    v2srv_stop(f.v);
    fsd_server_stop(f.e.srv);
    loop_free(f.e.l);
    store_close(db);
}

/* ---- shared tracks over plaintext FSD and v2 ------------------------------------------------- */

static v2c *fx_atc(fx *f, const char *label, uint64_t caps, double lat, double lon)
{
    v2c_config cc;
    tcl *t = &f->t[f->nc];
    v2c *c;
    memset(t, 0, sizeof *t);
    v2c_config_defaults(&cc);
    T_EQ_INT(v2c_config_link(&cc, v2srv_join_link(f->v)), 0);
    cc.cid = 1000;
    cc.secret = "pw";
    cc.label = label;
    cc.role = V2_ROLE_ATC;
    cc.rating = 5;
    cc.caps = caps;
    cc.on_event = on_cev;
    cc.ud = t;
    c = v2c_new(&cc, tp_driver_now());
    T_ASSERT(c != NULL);
    T_EQ_INT(v2c_attach(c, f->e.l), 0);
    T_EQ_INT(v2c_start(c, tp_driver_now()), 0);
    t->c = c;
    f->c[f->nc++] = c;
    (void)lat;
    (void)lon;
    return c;
}

static void fx_atc_config(v2c *c, double lat, double lon)
{
    v2_msg m;
    v2_motion mo;
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    m.u.atc_config.facility = 5;
    m.u.atc_config.range_nm = 100;
    m.u.atc_config.nfreq = 1;
    m.u.atc_config.freq_khz[0] = 119100;
    (void)v2c_send(c, &m);
    memset(&mo, 0, sizeof mo);
    mo.kind = V2_MODEL_STATIC;
    mo.lat = deg_lat(lat);
    mo.lon = deg_lon(lon);
    (void)v2c_set_own(c, &mo, tp_driver_now());
}

static int fx_until(fx *f, const int *cond)
{
    long long until = loop_now_ms() + FX_WAIT_MS;
    while (!*cond && loop_now_ms() < until)
        fx_pump(f, 1);
    return *cond;
}

/* Wait for a TRACK on t matching a check. */
typedef int (*trk_check)(const tcl *t, const void *arg);

static int fx_until_trk(fx *f, const tcl *t, trk_check ok, const void *arg)
{
    long long until = loop_now_ms() + FX_WAIT_MS;
    while (!ok(t, arg) && loop_now_ms() < until)
        fx_pump(f, 1);
    return ok(t, arg);
}

static int trk_owner_is(const tcl *t, const void *arg) { return t->msgs[V2_MSG_TRACK] > 0 && t->trk_owner == *(const uint64_t *)arg; }
static int trk_sp_is(const tcl *t, const void *arg) { return strcmp(t->trk_sp, arg) == 0; }
static int trk_sp2_is(const tcl *t, const void *arg) { return strcmp(t->trk_sp2, arg) == 0; }
static int trk_handoff_is(const tcl *t, const void *arg) { return t->trk_handoff == *(const uint64_t *)arg; }
static int trk_npo_is(const tcl *t, const void *arg) { return t->trk_npo == *(const int *)arg; }
static int trk_beacon_is(const tcl *t, const void *arg) { return t->trk_beacon == *(const uint16_t *)arg; }

static void atc_data(v2c *c, uint8_t op, uint64_t target, uint8_t to_kind, uint64_t to, const char *arg)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_ATC_DATA);
    m.u.atc_data.to.kind = to_kind;
    m.u.atc_data.to.session = to;
    m.u.atc_data.op = op;
    m.u.atc_data.target = target;
    if (arg != NULL) {
        m.u.atc_data.argc = 1;
        m.u.atc_data.argv[0] = slice_cstr(arg);
    }
    T_EQ_INT(v2c_send(c, &m), 0);
}

static int sees_session(fx *f, v2c *c, uint64_t id)
{
    long long until = loop_now_ms() + FX_WAIT_MS;
    while (v2c_find_session(c, id) == NULL && loop_now_ms() < until) {
        fx_fly(f->c[0], 51.48, -0.45);
        fx_pump(f, 2);
    }
    return v2c_find_session(c, id) != NULL;
}

static void test_tracks(void)
{
    fx f;
    fsd_config fc;
    v2srv_config vc;
    tclient ctr;
    noise_keypair key;
    v2c *pilot, *app, *old, *late;
    tcl *t_app, *t_old, *t_late;
    fsd_online o;
    uint64_t baw, ctr_id, zero = 0;
    char line[512];
    uint8_t priv[32];
    int one = 1, nil = 0;
    uint16_t code;
    v2srv_stats st;
    T_CASE("v2srv shared tracks: v2 and plaintext controllers share one track");
    memset(&f, 0, sizeof f);
    env_config(&fc);
    T_EQ_INT(env_start_cfg(&f.e, &fc), 0);
    memset(priv, 3, sizeof priv);
    noise_keypair_from_private(&key, priv);
    v2srv_config_defaults(&vc);
    vc.listen = "127.0.0.1:0";
    vc.key = key;
    vc.auth = fc.auth;
    vc.build_threads = 1;
    f.v = v2srv_start(&vc, f.e.l, f.e.w, f.e.srv);
    T_ASSERT(f.v != NULL);
    if (f.v == NULL) {
        env_stop(&f.e);
        return;
    }
    /* a plaintext centre controller */
    login_atc(&f.e, &ctr, "LON_CTR", 1000, 5);
    pump(&f.e, 5);
    tc_send(&f.e, &ctr, "%LON_CTR:28550:6:150:5:51.47000:-0.45000:0");
    /* a pilot, a v2 controller that takes tracks and one that does not */
    pilot = fx_client(&f, "BAW1", 1001);
    f.t[0].c = pilot;
    app = fx_atc(&f, "LON_APP", V2_CAP_ATC_TRACKS, 51.47, -0.45);
    old = fx_atc(&f, "LON_TWR", 0, 51.47, -0.45);
    t_app = &f.t[1];
    t_old = &f.t[2];
    T_ASSERT(fx_wait_online(&f, 3));
    T_ASSERT(v2c_server_caps(app) & V2_CAP_ATC_TRACKS);
    fx_atc_config(app, 51.47, -0.45);
    fx_atc_config(old, 51.47, -0.45);
    baw = v2c_session(pilot);
    T_ASSERT(sees_session(&f, app, baw));
    T_ASSERT(sees_session(&f, old, baw));
    T_EQ_INT(fsd_find(f.e.srv, slice_cstr("LON_CTR"), &o), 0);
    ctr_id = o.id;
    T_ASSERT(fx_expect(&f, &ctr, "#APBAW1:", line, sizeof line) == 0);

    /* v2 tracks it: plaintext sees IT, v2 with the capability a TRACK */
    atc_data(app, V2_ATC_INIT_TRACK, baw, V2_DEST_ATC_NEARBY, 0, NULL);
    T_ASSERT(fx_expect(&f, &ctr, "$CQLON_APP:@94835:IT:BAW1", line, sizeof line) == 0);
    {
        uint64_t me = v2c_session(app);
        T_ASSERT(fx_until_trk(&f, t_app, trk_owner_is, &me));
    }
    T_EQ_STR(t_app->trk_label, "LON_APP");
    T_EQ_INT((long long)t_app->trk_target, (long long)baw);

    /* plaintext writes the scratchpad: the track learns it */
    tc_send(&f.e, &ctr, "$CQLON_CTR:@94835:SC:BAW1:RNV");
    T_ASSERT(fx_until_trk(&f, t_app, trk_sp_is, "RNV"));
    T_EQ_INT((long long)t_app->trk_writer, (long long)ctr_id);
    tc_send(&f.e, &ctr, "#PCLON_CTR:@94835:CCP:TA:BAW1:11000");
    {
        long long until = loop_now_ms() + FX_WAIT_MS;
        while (t_app->trk_temp != 11000 && loop_now_ms() < until)
            fx_pump(&f, 1);
        T_EQ_INT(t_app->trk_temp, 11000);
    }

    /* handoff v2 -> plaintext, accepted there */
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_HANDOFF);
        m.u.handoff.op = V2_HANDOFF_REQUEST;
        m.u.handoff.to = ctr_id;
        m.u.handoff.target = baw;
        T_EQ_INT(v2c_send(app, &m), 0);
    }
    T_ASSERT(fx_expect(&f, &ctr, "$HOLON_APP:LON_CTR:BAW1", line, sizeof line) == 0);
    T_ASSERT(fx_until_trk(&f, t_app, trk_handoff_is, &ctr_id));
    tc_send(&f.e, &ctr, "$HALON_CTR:LON_APP:BAW1");
    T_ASSERT(fx_until_trk(&f, t_app, trk_owner_is, &ctr_id));
    T_EQ_INT((long long)t_app->trk_handoff, 0);
    T_EQ_STR(t_app->trk_label, "LON_CTR");

    /* the second scratchpad is v2 only: refused without the capability,
     * kept with it, never rendered to plaintext */
    atc_data(old, V2_ATC_SCRATCHPAD2, baw, V2_DEST_ATC_NEARBY, 0, "NO");
    atc_data(app, V2_ATC_SCRATCHPAD2, baw, V2_DEST_ATC_NEARBY, 0, "X1");
    T_ASSERT(fx_until_trk(&f, t_app, trk_sp2_is, "X1"));
    {
        long long until = loop_now_ms() + FX_WAIT_MS;
        while (count_errors(t_old, V2_EC_UNKNOWN_MESSAGE) == 0 && loop_now_ms() < until)
            fx_pump(&f, 1);
        T_ASSERT(count_errors(t_old, V2_EC_UNKNOWN_MESSAGE) >= 1);
    }

    /* a code from the controller's bank: assigned, announced as BC */
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_CODE_REQUEST);
        m.u.code_request.req_id = 7;
        m.u.code_request.target = baw;
        m.u.code_request.nranges = 1;
        m.u.code_request.r[0].first = 04601;
        m.u.code_request.r[0].last = 04677;
        T_EQ_INT(v2c_send(app, &m), 0);
        T_ASSERT(fx_until(&f, &t_app->code_results));
        T_EQ_INT(t_app->code, 04601);
        code = 04601;
        T_ASSERT(fx_until_trk(&f, t_app, trk_beacon_is, &code));
        T_EQ_INT((long long)t_app->trk_beacon_by, (long long)v2c_session(app)); /* who assigned it */
        T_ASSERT(fx_expect(&f, &ctr, "$CQLON_APP:@94835:BC:BAW1:4601", line, sizeof line) == 0);
        /* asked again: the same code */
        T_EQ_INT(v2c_send(app, &m), 0);
        t_app->code_results = 0;
        T_ASSERT(fx_until(&f, &t_app->code_results));
        T_EQ_INT(t_app->code, 04601);
    }
    /* a plaintext controller's BC: the code, and who set it */
    tc_send(&f.e, &ctr, "$CQLON_CTR:@94835:BC:BAW1:4602");
    code = 04602;
    T_ASSERT(fx_until_trk(&f, t_app, trk_beacon_is, &code));
    T_EQ_INT((long long)t_app->trk_beacon_by, (long long)ctr_id);
    tc_send(&f.e, &ctr, "$CQLON_CTR:@94835:BC:BAW1:4601");
    code = 04601;
    T_ASSERT(fx_until_trk(&f, t_app, trk_beacon_is, &code));
    /* a plaintext controller's plan request reports the assigned code */
    {
        tcl *tp = &f.t[0];
        T_ASSERT(tp->c == pilot);
        file_plan(tp, "DVR L9 KONAN");
        T_ASSERT(fx_expect(&f, &ctr, "$FPBAW1:", line, sizeof line) == 0);
        tc_send(&f.e, &ctr, "$CQLON_CTR:SERVER:FP:BAW1");
        T_ASSERT(fx_expect(&f, &ctr, "#PCserver:LON_CTR:CCP:BC:BAW1:4601", line, sizeof line) == 0);
    }

    /* a point-out from v2 to plaintext */
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_POINTOUT);
        m.u.pointout.to = ctr_id;
        m.u.pointout.target = baw;
        T_EQ_INT(v2c_send(app, &m), 0);
    }
    T_ASSERT(fx_expect(&f, &ctr, "#PCLON_APP:LON_CTR:CCP:PT:BAW1", line, sizeof line) == 0);
    T_ASSERT(fx_until_trk(&f, t_app, trk_npo_is, &one));
    T_EQ_INT(t_app->trk_po_status, V2_PO_PENDING);

    /* a controller joining late learns everything when the aircraft binds */
    late = fx_atc(&f, "LON_DEP", V2_CAP_ATC_TRACKS, 51.47, -0.45);
    t_late = &f.t[3];
    T_ASSERT(fx_wait_online(&f, 4));
    fx_atc_config(late, 51.47, -0.45);
    T_ASSERT(fx_until_trk(&f, t_late, trk_owner_is, &ctr_id));
    T_EQ_STR(t_late->trk_sp, "RNV");
    T_EQ_STR(t_late->trk_sp2, "X1");
    T_EQ_INT(t_late->trk_beacon, 04601);
    T_EQ_INT(t_late->trk_npo, 1);
    T_EQ_INT(t_late->trk_temp, 11000);
    /* the controller without the capability never got any */
    T_EQ_INT(t_old->msgs[V2_MSG_TRACK], 0);
    T_EQ_INT(t_old->msgs[V2_MSG_CODE_RESULT], 0);

    /* the plaintext owner leaves: the track is free, its point-outs gone */
    tc_close(&ctr);
    T_ASSERT(fx_until_trk(&f, t_app, trk_owner_is, &zero));
    T_ASSERT(fx_until_trk(&f, t_app, trk_npo_is, &nil));
    T_EQ_STR(t_app->trk_sp, "RNV"); /* the data stays with the aircraft */

    /* the aircraft logs off: its track is forgotten */
    v2c_stop(pilot, tp_driver_now());
    {
        long long until = loop_now_ms() + FX_WAIT_MS;
        do {
            fx_pump(&f, 1);
            v2srv_get_stats(f.v, &st);
        } while (st.tracks != 0 && loop_now_ms() < until);
        T_EQ_INT(st.tracks, 0);
        T_ASSERT(st.track_changes >= 8);
        T_EQ_INT(st.codes_assigned, 2);
    }
    {
        int i;
        for (i = 0; i < f.nc; i++)
            v2c_free(f.c[i]);
    }
    f.nc = 0;
    workers_stop(f.e.w);
    v2srv_stop(f.v);
    fsd_server_stop(f.e.srv);
    loop_free(f.e.l);
}

/* Plans for aircraft not connected: made by a v2 controller (by callsign)
 * or a plaintext one ($AM to a callsign nobody uses), seen by everyone,
 * listed to NAS sessions, and attached when the pilot connects (v2 or
 * plaintext). Also the server's answer to QUERY VERSION. */
static int fp_route_is(fx *f, const tcl *t, const char *route)
{
    long long until = loop_now_ms() + FX_WAIT_MS;
    while (strcmp(t->fp_route, route) != 0 && loop_now_ms() < until)
        fx_pump(f, 1);
    return strcmp(t->fp_route, route) == 0;
}

static void amend_by_callsign(v2c *c, const char *label, const char *route)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp.op = V2_FP_AMEND;
    m.u.fp.subject = 0;
    m.u.fp.label = slice_cstr(label);
    m.u.fp.to.kind = V2_DEST_SERVER;
    m.u.fp.plan.rules = slice_cstr("I");
    m.u.fp.plan.aircraft = slice_cstr("B738/L");
    m.u.fp.plan.tas = slice_cstr("450");
    m.u.fp.plan.dep = slice_cstr("EIDW");
    m.u.fp.plan.alt = slice_cstr("37000");
    m.u.fp.plan.dest = slice_cstr("EGLL");
    m.u.fp.plan.route = slice_cstr(route);
    T_EQ_INT(v2c_send(c, &m), 0);
}

static void test_kept_restart(void)
{
    h2 h;
    tcl *atc, *pilot;
    uint64_t subject;
    v2srv_stats st;
    store_kept rows[2];
    int n;
    T_CASE("v2srv kept plans: a restart preserves the subject, amendment and original deadline");
    h_init(&h, 872);
    atc = h_client(&h, 1000, "pw", "SAN_APP", V2_ROLE_ATC, 5);
    run_for(&h, 2 * SEC);
    amend_by_callsign(atc->c, "SAN12", "ROUTE1");
    run_for(&h, SEC);
    subject = atc->fp_subject;
    T_ASSERT(subject != 0);
    amend_by_callsign(atc->c, "SAN12", "ROUTE2");
    amend_by_callsign(atc->c, "SAN13", "ROUTE3");
    run_for(&h, SEC);
    T_EQ_INT(store_kept_list(h.db, 0, 0, rows, 2, &n), 0);
    T_EQ_INT(n, 2);
    v2srv_stop(h.v);
    h.unix_ms += 86000000;
    h_server(&h);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((int)st.kept_plans, 2);
    atc = h_client(&h, 1004, "pw", "SAN_TWR", V2_ROLE_ATC, 5);
    run_for(&h, 2 * SEC);
    query_plan(atc, subject);
    run_for(&h, SEC);
    T_EQ_STR(atc->fp_route, "ROUTE2");
    pilot = h_client(&h, 1005, "pw", "SAN12", V2_ROLE_PILOT, 1);
    run_for(&h, 2 * SEC);
    T_EQ_STR(pilot->fp_route, "ROUTE2");
    /* A delayed core page must not reattach the just-claimed plan. */
    {
        store_kept *old = &rows[(uint64_t)rows[0].subject == subject ? 0 : 1];
        T_EQ_INT((long long)subject, old->subject);
        v2srv_kept_restore(h.v, old->changed_ms, old->data, old->len);
        run_for(&h, SEC);
        v2srv_get_stats(h.v, &st);
        T_EQ_INT((int)st.kept_plans, 1);
    }
    T_EQ_INT(store_kept_list(h.db, 0, 0, rows, 2, &n), 0);
    T_EQ_INT(n, 1);
    v2srv_stop(h.v);
    h_server(&h);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((int)st.kept_plans, 1);
    h.unix_ms += 401000;
    run_for(&h, 2 * SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((int)st.kept_plans, 0);
    h_free(&h);
}

static void test_kept_plans(void)
{
    fx f;
    fsd_config fc;
    v2srv_config vc;
    tclient ctr, pil;
    noise_keypair key;
    v2c *nas, *plain, *pilot;
    tcl *t_nas, *t_plain;
    uint64_t kept, kept2;
    char line[512];
    uint8_t priv[32];
    int fps0;
    store *db;
    T_CASE("v2srv kept plans: a plan for an aircraft not connected, everywhere, until it connects");
    memset(&f, 0, sizeof f);
    db = fx_store();
    if (db == NULL)
        return;
    env_config(&fc);
    T_EQ_INT(env_start_cfg(&f.e, &fc), 0);
    memset(priv, 3, sizeof priv);
    noise_keypair_from_private(&key, priv);
    v2srv_config_defaults(&vc);
    vc.listen = "127.0.0.1:0";
    vc.key = key;
    vc.auth = fc.auth;
    vc.db = db;
    vc.build_threads = 1;
    f.v = v2srv_start(&vc, f.e.l, f.e.w, f.e.srv);
    T_ASSERT(f.v != NULL);
    if (f.v == NULL) {
        env_stop(&f.e);
        store_close(db);
        return;
    }
    login_atc(&f.e, &ctr, "EIDW_CTR", 1000, 5);
    pump(&f.e, 5);
    tc_send(&f.e, &ctr, "%EIDW_CTR:29550:6:150:5:53.42000:-6.27000:0");
    nas = fx_atc(&f, "EIDW_APP", V2_CAP_ATC_TRACKS | V2_CAP_FACILITY_DATA | V2_CAP_NAS, 53.42, -6.27);
    plain = fx_atc(&f, "EIDW_TWR", 0, 53.42, -6.27);
    t_nas = &f.t[0];
    t_plain = &f.t[1];
    T_ASSERT(fx_wait_online(&f, 2));
    fx_atc_config(nas, 53.42, -6.27);
    fx_atc_config(plain, 53.42, -6.27);
    fx_pump(&f, 10);

    /* the NAS controller files a plan for EIN22 by callsign: everyone sees
     * it, the sender included (it learns the plan's id) */
    amend_by_callsign(nas, "EIN22", "LIFFY UL975 STU");
    T_ASSERT(fp_route_is(&f, t_nas, "LIFFY UL975 STU"));
    T_EQ_STR(t_nas->fp_label, "EIN22");
    T_EQ_INT(t_nas->fp_op, V2_FP_RESULT);
    kept = t_nas->fp_subject;
    T_ASSERT(kept != 0 && kept != v2c_session(nas));
    T_ASSERT(fp_route_is(&f, t_plain, "LIFFY UL975 STU"));
    T_EQ_STR(t_plain->fp_label, "EIN22");
    T_EQ_INT((long long)t_plain->fp_subject, (long long)kept);
    T_ASSERT(fx_expect(&f, &ctr, "$AMEIDW_APP:*A:EIN22:I:B738/L:450:EIDW:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, "LIFFY UL975 STU") != NULL);

    /* Without a facility model the server cannot reserve a code for
     * the absent pilot, even if the bank is free. */
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_CODE_REQUEST);
        m.u.code_request.req_id = 1;
        m.u.code_request.target = kept;
        m.u.code_request.nranges = 1;
        m.u.code_request.r[0].first = 04601;
        m.u.code_request.r[0].last = 04677;
        T_EQ_INT(v2c_send(nas, &m), 0);
        T_ASSERT(fx_until(&f, &t_nas->code_results));
        T_EQ_INT(t_nas->code, V2_CODE_NONE);
    }

    /* the plaintext controller amends it: the same plan, for everyone */
    tc_send(&f.e, &ctr, "$AMEIDW_CTR:SERVER:EIN22:I:B738/L:450:EIDW:1200:0:37000:EGLL:1:0:2:0::/V/:LIFFY2");
    T_ASSERT(fp_route_is(&f, t_nas, "LIFFY2"));
    T_EQ_INT((long long)t_nas->fp_subject, (long long)kept);
    T_EQ_STR(t_nas->fp_label, "EIN22");
    T_ASSERT(fp_route_is(&f, t_plain, "LIFFY2"));
    /* and makes one of its own for RYR7 */
    tc_send(&f.e, &ctr, "$AMEIDW_CTR:SERVER:RYR7:I:B738/L:440:EIDW:1300:0:35000:LEMD:2:0:3:0::/V/:SUROX");
    T_ASSERT(fp_route_is(&f, t_nas, "SUROX"));
    kept2 = t_nas->fp_subject;
    T_ASSERT(kept2 != 0 && kept2 != kept);
    T_EQ_STR(t_nas->fp_label, "RYR7");
    /* a callsign nobody uses, from a plain FSD error before: still refused
     * when the plan has too few fields */
    tc_send(&f.e, &ctr, "$AMEIDW_CTR:SERVER:XYZ1:I:B738");
    T_ASSERT(fx_expect(&f, &ctr, "$ERserver:EIDW_CTR:", line, sizeof line) == 0);

    /* the NAS controller asks for every plan: both kept plans */
    fps0 = t_nas->fps;
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_FLIGHT_PLAN_QUERY);
        m.u.fp_query.subject = 0;
        T_EQ_INT(v2c_send(nas, &m), 0);
        {
            long long until = loop_now_ms() + FX_WAIT_MS;
            while (t_nas->fps - fps0 < 2 && loop_now_ms() < until)
                fx_pump(&f, 1);
        }
        T_EQ_INT(t_nas->fps - fps0, 2);
        /* a session without the capability gets an error, not the list */
        T_EQ_INT(v2c_send(plain, &m), 0);
        {
            long long until = loop_now_ms() + FX_WAIT_MS;
            while (count_errors(t_plain, V2_EC_NO_FLIGHT_PLAN) == 0 && loop_now_ms() < until)
                fx_pump(&f, 1);
        }
        T_EQ_INT(count_errors(t_plain, V2_EC_NO_FLIGHT_PLAN), 1);
    }

    /* EIN22 connects (v2): the plan is its own, filed anew; the kept one
     * is withdrawn for the NAS controller (not for the other) */
    pilot = fx_client(&f, "EIN22", 1001);
    f.t[2].c = pilot;
    T_ASSERT(fx_wait_online(&f, 3));
    {
        long long until = loop_now_ms() + FX_WAIT_MS;
        while (t_nas->withdrawn == 0 && loop_now_ms() < until)
            fx_pump(&f, 1);
    }
    T_EQ_INT(t_nas->withdrawn, 1);
    T_EQ_INT((long long)t_nas->withdrawn_subject, (long long)kept);
    T_EQ_INT((long long)t_nas->fp_subject, (long long)v2c_session(pilot));
    T_EQ_STR(t_nas->fp_route, "LIFFY2");
    T_EQ_INT(t_nas->fp_op, V2_FP_FILE);
    T_ASSERT(fp_route_is(&f, &f.t[2], "LIFFY2")); /* the pilot learns its plan */
    T_ASSERT(fx_expect(&f, &ctr, "$FPEIN22:*A:I:B738/L:450:EIDW:", line, sizeof line) == 0);
    T_EQ_INT(t_plain->withdrawn, 0);
    {
        store_flightplan fp;
        long long until = loop_now_ms() + FX_WAIT_MS;
        while (store_fp_get(db, 1001, "EIN22", &fp) != 0 && loop_now_ms() < until)
            fx_pump(&f, 1);
        T_ASSERT(store_fp_get(db, 1001, "EIN22", &fp) == 0 && strstr(fp.plan, "LIFFY2") != NULL);
    }

    /* RYR7 connects (plaintext): the same */
    login_pilot(&f.e, &pil, "RYR7", 1000, 101);
    {
        long long until = loop_now_ms() + FX_WAIT_MS;
        while (t_nas->withdrawn < 2 && loop_now_ms() < until)
            fx_pump(&f, 1);
    }
    T_EQ_INT(t_nas->withdrawn, 2);
    T_EQ_INT((long long)t_nas->withdrawn_subject, (long long)kept2);
    T_ASSERT(fx_expect(&f, &ctr, "$FPRYR7:*A:I:B738/L:440:EIDW:", line, sizeof line) == 0);
    T_ASSERT(fp_route_is(&f, t_nas, "SUROX"));
    T_EQ_STR(t_nas->fp_label, "RYR7");

    T_CASE("v2srv kept plans: an amendment from another edge and a plaintext query");
    {
        v2_msg m;
        buf b;
        v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
        m.u.fp.op = V2_FP_RESULT;
        m.u.fp.from = 0x00020000000000a1ull;
        m.u.fp.subject = 0x00020000000000a2ull;
        m.u.fp.to.kind = V2_DEST_ALL_ATC;
        m.u.fp.revision = 1;
        m.u.fp.label = slice_cstr("SAN12");
        m.u.fp.plan.rules = slice_cstr("I");
        m.u.fp.plan.aircraft = slice_cstr("B738/L");
        m.u.fp.plan.dep = slice_cstr("KSAN");
        m.u.fp.plan.route = slice_cstr("DCT");
        buf_init(&b, V2_MSG_MAX);
        T_EQ_INT(v2_msg_encode(&b, &m), V2_MSG_OK);
        T_EQ_INT(v2srv_route_in(f.v, 0, V2SRV_TO_ATC, (const uint8_t *)b.p, b.len), 0);
        T_ASSERT(fx_expect(&f, &ctr, "$AMserver:*A:SAN12:I:B738/L::KSAN:", line, sizeof line) == 0);
        T_ASSERT(fp_route_is(&f, t_plain, "DCT"));
        tc_send(&f.e, &ctr, "$CQEIDW_CTR:SERVER:FP:SAN12");
        T_ASSERT(fx_expect(&f, &ctr, "$FPSAN12:*A:I:B738/L::KSAN:", line, sizeof line) == 0);
        T_ASSERT(fx_expect(&f, &ctr, "#PCserver:EIDW_CTR:CCP:BC:SAN12:0", line, sizeof line) == 0);
        buf_free(&b);
    }

    T_CASE("v2srv QUERY VERSION: the server answers from CLIENT_INFO and $ID");
    {
        v2_msg m;
        char want[96];
        fsd_online o;
        v2_msg_init(&m, V2_MSG_QUERY);
        m.u.query.to.kind = V2_DEST_SERVER;
        m.u.query.kind = V2_Q_VERSION;
        m.u.query.target = v2c_session(plain);
        T_EQ_INT(v2c_send(nas, &m), 0);
        snprintf(want, sizeof want, "%016llx ", (unsigned long long)v2c_session(plain));
        {
            long long until = loop_now_ms() + FX_WAIT_MS;
            while (strncmp(t_nas->version, want, strlen(want)) != 0 && loop_now_ms() < until)
                fx_pump(&f, 1);
        }
        T_ASSERT(strncmp(t_nas->version, want, strlen(want)) == 0);
        T_EQ_INT(fsd_find(f.e.srv, slice_cstr("RYR7"), &o), 0);
        m.u.query.target = o.id;
        T_EQ_INT(v2c_send(nas, &m), 0);
        snprintf(want, sizeof want, "%016llx Test 1.0", (unsigned long long)o.id);
        {
            long long until = loop_now_ms() + FX_WAIT_MS;
            while (strcmp(t_nas->version, want) != 0 && loop_now_ms() < until)
                fx_pump(&f, 1);
        }
        T_EQ_STR(t_nas->version, want);
    }
    tc_close(&ctr);
    tc_close(&pil);
    {
        int i;
        for (i = 0; i < f.nc; i++)
            v2c_free(f.c[i]);
    }
    f.nc = 0;
    workers_stop(f.e.w);
    v2srv_stop(f.v);
    fsd_server_stop(f.e.srv);
    store_close(db);
    loop_free(f.e.l);
}

/* Shared tracks between edges: every change leaves as a TRACK, a newer
 * TRACK from elsewhere wins, an older one is ignored, GONE ends a track
 * the aircraft's own edge does not hold, and a dropped aircraft's track
 * waits for its resume and then ends everywhere. */
typedef struct {
    int n, gone;
    uint32_t rev;
    uint64_t owner, target;
} edge_seen;
static edge_seen edges_seen;

static void cap_broadcast(void *ud, int who, const uint8_t *p, size_t n)
{
    v2_msg m;
    (void)ud;
    if (who != V2SRV_TO_ATC || v2_msg_decode(slice_make((const char *)p, n), &m) != V2_MSG_OK ||
        m.type != V2_MSG_TRACK)
        return;
    edges_seen.n++;
    edges_seen.rev = m.u.track.revision;
    edges_seen.owner = m.u.track.owner;
    edges_seen.target = m.u.track.target;
    edges_seen.gone += (m.u.track.flags & V2_TRACK_GONE) != 0;
}

static void inject_track(h2 *h, uint64_t target, uint32_t rev, uint64_t writer, uint64_t owner, const char *label,
                         const char *sp, uint8_t flags)
{
    v2_msg m;
    buf b;
    buf_init(&b, V2_MSG_MAX);
    v2_msg_init(&m, V2_MSG_TRACK);
    m.u.track.target = target;
    m.u.track.revision = rev;
    m.u.track.writer = writer;
    m.u.track.flags = flags;
    m.u.track.owner = owner;
    m.u.track.owner_label = slice_cstr(owner ? label : "");
    m.u.track.beacon = V2_CODE_NONE;
    m.u.track.scratchpad = slice_cstr(sp);
    T_EQ_INT(v2_msg_encode(&b, &m), 0);
    T_EQ_INT(v2srv_route_in(h->v, 0, V2SRV_TO_ATC, (const uint8_t *)b.p, b.len), 0);
    buf_free(&b);
}

static void test_tracks_edges(void)
{
    h2 h;
    tcl *p, *a;
    v2_msg m;
    v2srv_stats st;
    uint64_t far = 0x0002000000000077ull; /* a session on edge 2 */
    int before;
    T_CASE("v2srv shared tracks between edges");
    h_init(&h, 91);
    h.cfg.hooks.broadcast = cap_broadcast;
    h.cfg.resume_lifetime_s = 60;
    h_restart(&h);
    memset(&edges_seen, 0, sizeof edges_seen);
    p = h_client(&h, 1003, "pw", "BAW1", V2_ROLE_PILOT, 1);
    client_caps = V2_CAP_ATC_TRACKS;
    a = h_client(&h, 1004, "pw", "LON_APP", V2_ROLE_ATC, 5);
    client_caps = 0;
    run_for(&h, 2 * SEC);
    T_ASSERT(p->online && a->online);
    fly(p, 51.47, -0.45, 3000, 0);
    fly(a, 51.47, -0.45, 0, 0);
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    m.u.atc_config.facility = 5;
    m.u.atc_config.range_nm = 100;
    T_EQ_INT(v2c_send(a->c, &m), 0);
    run_for(&h, 3 * SEC);
    T_ASSERT(v2c_find_session(a->c, p->session) != NULL);

    /* a change here leaves for the other edges */
    v2_msg_init(&m, V2_MSG_ATC_DATA);
    m.u.atc_data.to.kind = V2_DEST_ATC_NEARBY;
    m.u.atc_data.op = V2_ATC_INIT_TRACK;
    m.u.atc_data.target = p->session;
    T_EQ_INT(v2c_send(a->c, &m), 0);
    run_for(&h, 1 * SEC);
    T_EQ_INT(edges_seen.n, 1);
    T_EQ_INT(edges_seen.rev, 1);
    T_EQ_INT((long long)edges_seen.owner, (long long)a->session);
    T_EQ_INT((long long)a->trk_owner, (long long)a->session);

    /* a newer one from elsewhere wins; an older one is ignored */
    inject_track(&h, p->session, 5, far, far, "EDGE2_CTR", "REM", 0);
    run_for(&h, 1 * SEC);
    T_EQ_INT((long long)a->trk_owner, (long long)far);
    T_EQ_STR(a->trk_label, "EDGE2_CTR");
    T_EQ_STR(a->trk_sp, "REM");
    before = a->msgs[V2_MSG_TRACK];
    inject_track(&h, p->session, 3, far, 0, "", "OLD", 0);
    inject_track(&h, p->session, 5, far - 1u, 0, "", "TIE", 0); /* same revision, lower writer */
    run_for(&h, 1 * SEC);
    T_EQ_INT(a->msgs[V2_MSG_TRACK], before);
    T_EQ_STR(a->trk_sp, "REM");
    /* the next change here builds on the newest */
    v2_msg_init(&m, V2_MSG_ATC_DATA);
    m.u.atc_data.to.kind = V2_DEST_ATC_NEARBY;
    m.u.atc_data.op = V2_ATC_SCRATCHPAD;
    m.u.atc_data.target = p->session;
    m.u.atc_data.argc = 1;
    m.u.atc_data.argv[0] = slice_cstr("LOC");
    T_EQ_INT(v2c_send(a->c, &m), 0);
    run_for(&h, 1 * SEC);
    T_EQ_INT(edges_seen.rev, 6);
    T_EQ_STR(a->trk_sp, "LOC");
    T_EQ_INT((long long)a->trk_owner, (long long)far);
    /* another edge cannot end the track of an aircraft at home here */
    inject_track(&h, p->session, 9, far, 0, "", "", V2_TRACK_GONE);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.tracks, 1);

    /* an aircraft elsewhere: kept (for when it comes into view), ended by GONE */
    inject_track(&h, far + 1u, 1, far, far, "EDGE2_CTR", "", 0);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.tracks, 2);
    inject_track(&h, far + 1u, 2, 0, 0, "", "", V2_TRACK_GONE);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.tracks, 1);

    /* the aircraft drops: its track waits for a resume, then ends everywhere */
    p->n->out.down = 1;
    p->n->in_down = 1;
    p->fly = 0;
    run_for(&h, 40 * SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.tracks, 1);
    T_EQ_INT(edges_seen.gone, 0);
    run_for(&h, 70 * SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.tracks, 0);
    T_EQ_INT(edges_seen.gone, 1);
    T_EQ_INT((long long)edges_seen.target, (long long)p->session);
    h_free(&h);
}

/* ---- shared facility records -------------------------------------------------------- */

typedef struct {
    int n, del;
    uint32_t rev;
    char key[65];
} fd_seen;
static fd_seen fds_seen;

typedef struct {
    int withdrawn, kept, texts;
    uint64_t subject;
} nas_seen_t;

static void fd_broadcast(void *ud, int who, const uint8_t *p, size_t n)
{
    v2_msg m;
    (void)ud;
    if (who != V2SRV_TO_ATC || v2_msg_decode(slice_make((const char *)p, n), &m) != V2_MSG_OK ||
        m.type != V2_MSG_FACILITY_DATA)
        return;
    fds_seen.n++;
    fds_seen.del += (m.u.facdata.flags & V2_FACDATA_DELETE) != 0;
    fds_seen.rev = m.u.facdata.revision;
    snprintf(fds_seen.key, sizeof fds_seen.key, "%.*s", (int)m.u.facdata.key.n, m.u.facdata.key.p);
}

static void fd_write(tcl *t, const char *fac, const char *key, uint64_t subject, const char *val, int del)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_FACILITY_DATA);
    m.u.facdata.facility = slice_cstr(fac);
    m.u.facdata.kind = 7;
    m.u.facdata.key = slice_cstr(key);
    m.u.facdata.subject = subject;
    m.u.facdata.flags = del ? V2_FACDATA_DELETE : 0;
    m.u.facdata.value = slice_cstr(del ? "" : val);
    T_EQ_INT(v2c_send(t->c, &m), 0);
}

static void fd_subscribe(tcl *t, const char *fac)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_FACILITY_SUBSCRIBE);
    if (fac != NULL) {
        m.u.facsub.n = 1;
        m.u.facsub.facility[0] = slice_cstr(fac);
    }
    T_EQ_INT(v2c_send(t->c, &m), 0);
}

static void inject_fd(h2 *h, const char *key, uint32_t rev, uint64_t writer, uint64_t subject, const char *val,
                      uint8_t flags)
{
    v2_msg m;
    buf b;
    buf_init(&b, V2_MSG_MAX);
    v2_msg_init(&m, V2_MSG_FACILITY_DATA);
    m.u.facdata.facility = slice_cstr("EIDW");
    m.u.facdata.kind = 7;
    m.u.facdata.key = slice_cstr(key);
    m.u.facdata.revision = rev;
    m.u.facdata.writer = writer;
    m.u.facdata.subject = subject;
    m.u.facdata.flags = flags;
    m.u.facdata.value = slice_cstr(val);
    T_EQ_INT(v2_msg_encode(&b, &m), 0);
    T_EQ_INT(v2srv_route_in(h->v, 0, V2SRV_TO_ATC, (const uint8_t *)b.p, b.len), 0);
    buf_free(&b);
}

static void share_position(tcl *t, uint64_t subject, int active, int observer, int del)
{
    v2_msg m;
    buf b;
    char key[17];
    nas_posrec r;
    memset(&r, 0, sizeof r);
    r.active = r.pos[0].active = (uint8_t)active;
    r.role = observer ? NAS_ROLE_OBSERVER : NAS_ROLE_CONTROLLER;
    memcpy(r.callsign, observer ? "SAN_OBS" : "SAN_APP", 8);
    r.npos = r.pos[0].primary = 1;
    memcpy(r.pos[0].position, "APP", 4);
    memcpy(r.pos[0].facility, "SAN", 4);
    buf_init(&b, V2_FACDATA_VALUE_MAX);
    if (!del)
        nas_put_posrec(&b, &r);
    nas_hex64(key, subject);
    v2_msg_init(&m, V2_MSG_FACILITY_DATA);
    m.u.facdata.facility = slice_cstr("ZLA");
    m.u.facdata.kind = NAS_FK_POSITION;
    m.u.facdata.key = slice_cstr(key);
    m.u.facdata.subject = subject;
    m.u.facdata.flags = del ? V2_FACDATA_DELETE : 0;
    m.u.facdata.value = slice_make(b.p, b.len);
    T_EQ_INT(v2c_send(t->c, &m), 0);
    buf_free(&b);
}

static void test_position(void)
{
    h2 h;
    tcl *atc, *obs, *plain;
    v2_msg cfg;
    uint8_t facility, nf;
    uint32_t range, freqs[V2_MAX_FREQS];
    T_CASE("v2srv: only an active position can control, observers can read");
    h_init(&h, 725);
    client_caps = V2_CAP_POSITION | V2_CAP_FACILITY_DATA | V2_CAP_ATC_TRACKS | V2_CAP_NAS;
    atc = h_client(&h, 1004, "pw", "SAN_APP", V2_ROLE_ATC, 5);
    obs = h_client(&h, 1005, "pw", "SAN_OBS", V2_ROLE_OBSERVER, 5);
    client_caps = V2_CAP_FACILITY_DATA;
    plain = h_client(&h, 1006, "pw", "SAN_TWR", V2_ROLE_ATC, 5);
    client_caps = 0;
    run_for(&h, 2 * SEC);
    T_ASSERT(atc->online && obs->online && plain->online);
    T_ASSERT(v2c_server_caps(atc->c) & V2_CAP_POSITION);
    fd_subscribe(obs, "ZLA");
    fd_subscribe(atc, "ZLA");
    share_position(obs, obs->session, 0, 1, 0);
    share_position(atc, atc->session, 0, 0, 0);
    amend_by_callsign(atc->c, "SAN11", "EARLY");
    T_EQ_INT(send_text(atc, V2_DEST_SESSION, plain->session, "Hello"), 0);
    run_for(&h, SEC);
    T_ASSERT(strstr(plain->texts, "Hello") != NULL);
    T_EQ_INT(count_errors(atc, V2_EC_NOT_AUTHORIZED), 1);
    T_EQ_INT(plain->fps, 0);
    v2_msg_init(&cfg, V2_MSG_ATC_CONFIG);
    cfg.u.atc_config.facility = 5;
    cfg.u.atc_config.range_nm = 40;
    cfg.u.atc_config.nfreq = 1;
    cfg.u.atc_config.freq_khz[0] = 121100;
    T_EQ_INT(v2c_send(atc->c, &cfg), 0);
    T_EQ_INT(v2c_send(obs->c, &cfg), 0);
    share_position(obs, obs->session, 1, 1, 0);
    share_position(atc, obs->session, 1, 0, 0);
    fd_write(atc, "ZLA", "key", atc->session, "EARLY", 0);
    fd_write(obs, "ZLA", "key", obs->session, "EARLY", 0);
    run_for(&h, SEC);
    T_EQ_INT(count_errors(obs, V2_EC_NOT_AUTHORIZED), 3);
    T_EQ_INT(count_errors(atc, V2_EC_NOT_AUTHORIZED), 3);
    T_EQ_INT(v2srv_atc_of(h.v, atc->session, &facility, &range, &nf, freqs), 1);
    T_EQ_INT(facility, 0);
    T_EQ_INT(nf, 0);
    share_position(atc, atc->session, 1, 0, 0);
    fd_write(atc, "ZLA", "key", 0, "ACTIVE", 0);
    amend_by_callsign(atc->c, "SAN11", "DCT");
    run_for(&h, SEC);
    T_EQ_INT(v2srv_atc_of(h.v, atc->session, &facility, &range, &nf, freqs), 1);
    T_EQ_INT(facility, 5);
    T_EQ_INT(nf, 1);
    T_EQ_INT(freqs[0], 121100);
    T_EQ_STR(obs->fd_val, "ACTIVE");
    T_EQ_STR(plain->fp_route, "DCT");
    share_position(atc, atc->session, 0, 0, 0);
    amend_by_callsign(atc->c, "SAN11", "INACTIVE");
    share_position(atc, atc->session, 1, 0, 0);
    share_position(atc, atc->session, 0, 0, 1);
    amend_by_callsign(atc->c, "SAN11", "DELETED");
    run_for(&h, SEC);
    T_EQ_INT(count_errors(atc, V2_EC_NOT_AUTHORIZED), 5);
    T_EQ_STR(plain->fp_route, "DCT");
    /* Legacy controllers continue to work without a position. */
    amend_by_callsign(plain->c, "SAN11", "TOWER");
    run_for(&h, SEC);
    T_EQ_STR(obs->fp_route, "TOWER");
    h_free(&h);
}

static void test_facdata(void)
{
    h2 h;
    tcl *p, *twr, *gnd, *old;
    uint64_t far = 0x0002000000000077ull; /* a session on edge 2 */
    int before;
    T_CASE("v2srv shared facility records");
    h_init(&h, 93);
    h.cfg.hooks.broadcast = fd_broadcast;
    h.cfg.resume_lifetime_s = 60;
    h_restart(&h);
    memset(&fds_seen, 0, sizeof fds_seen);
    p = h_client(&h, 1003, "pw", "EIN123", V2_ROLE_PILOT, 1);
    client_caps = V2_CAP_FACILITY_DATA;
    twr = h_client(&h, 1004, "pw", "EIDW_TWR", V2_ROLE_ATC, 5);
    gnd = h_client(&h, 1005, "pw", "EIDW_GND", V2_ROLE_ATC, 5);
    client_caps = 0;
    old = h_client(&h, 1006, "pw", "EIDW_DEL", V2_ROLE_ATC, 5);
    run_for(&h, 2 * SEC);
    T_ASSERT(p->online && twr->online && gnd->online && old->online);
    T_ASSERT(v2c_server_caps(twr->c) & V2_CAP_FACILITY_DATA);

    /* the writer and every subscriber get it, numbered by the server */
    fd_subscribe(twr, "EIDW");
    run_for(&h, 1 * SEC);
    fd_write(twr, "EIDW", "a1", p->session, "TAG1", 0);
    run_for(&h, 1 * SEC);
    T_EQ_STR(twr->fd_val, "TAG1");
    T_EQ_INT(twr->fd_rev, 1);
    T_EQ_INT((long long)twr->fd_writer, (long long)twr->session);
    T_EQ_INT(gnd->msgs[V2_MSG_FACILITY_DATA], 0);
    T_EQ_INT(fds_seen.n, 1);
    /* a late subscriber gets the state so far */
    fd_subscribe(gnd, "EIDW");
    run_for(&h, 1 * SEC);
    T_EQ_STR(gnd->fd_val, "TAG1");
    T_EQ_INT(gnd->fd_flags, V2_FACDATA_SNAPSHOT);
    fd_write(gnd, "EIDW", "a1", p->session, "TAG2", 0);
    fd_write(gnd, "LFPG", "x", 0, "OTHER", 0);
    run_for(&h, 1 * SEC);
    T_EQ_STR(twr->fd_val, "TAG2");
    T_EQ_INT(twr->fd_rev, 2);
    T_EQ_INT((long long)twr->fd_writer, (long long)gnd->session);
    T_EQ_STR(gnd->fd_val, "TAG2");
    /* a session without the capability: refused, and sent nothing */
    fd_write(old, "EIDW", "b", 0, "NO", 0);
    run_for(&h, 1 * SEC);
    T_EQ_INT(count_errors(old, V2_EC_UNKNOWN_MESSAGE), 1);
    T_EQ_INT(old->msgs[V2_MSG_FACILITY_DATA], 0);

    /* between edges: newer wins, older and ties by a lower writer are ignored */
    inject_fd(&h, "a1", 5, far, p->session, "REMOTE", 0);
    run_for(&h, 1 * SEC);
    T_EQ_STR(twr->fd_val, "REMOTE");
    before = twr->msgs[V2_MSG_FACILITY_DATA];
    inject_fd(&h, "a1", 4, far, p->session, "OLD", 0);
    inject_fd(&h, "a1", 5, far - 1u, p->session, "TIE", 0);
    run_for(&h, 1 * SEC);
    T_EQ_INT(twr->msgs[V2_MSG_FACILITY_DATA], before);
    inject_fd(&h, "r1", 1, far, 0, "R", 0);
    inject_fd(&h, "r1", 2, far, 0, "", V2_FACDATA_DELETE);
    run_for(&h, 1 * SEC);
    T_EQ_STR(twr->fd_key, "r1");
    T_EQ_INT(twr->fd_flags, V2_FACDATA_DELETE);

    /* unsubscribed: nothing more */
    fd_subscribe(gnd, NULL);
    run_for(&h, 1 * SEC);
    before = gnd->msgs[V2_MSG_FACILITY_DATA];
    fd_write(twr, "EIDW", "c", 0, "C", 0);
    run_for(&h, 1 * SEC);
    T_EQ_INT(gnd->msgs[V2_MSG_FACILITY_DATA], before);
    T_EQ_STR(twr->fd_val, "C");
    /* a delete */
    fd_write(twr, "EIDW", "c", 0, NULL, 1);
    run_for(&h, 1 * SEC);
    T_EQ_INT(twr->fd_flags, V2_FACDATA_DELETE);
    T_EQ_STR(twr->fd_key, "c");

    /* the subject leaves for good: its record ends everywhere */
    fds_seen.del = 0;
    p->n->out.down = 1;
    p->n->in_down = 1;
    p->fly = 0;
    run_for(&h, 110 * SEC);
    T_EQ_STR(twr->fd_key, "a1");
    T_EQ_INT(twr->fd_flags, V2_FACDATA_DELETE);
    T_EQ_INT(fds_seen.del, 1);
    /* many records: written, half deleted, the rest found again and
     * changed in place (the index keeps every key) */
    {
        v2srv_stats st;
        long long base;
        char key[16];
        int k;
        v2srv_get_stats(h.v, &st);
        base = (long long)st.facility_records;
        for (k = 0; k < 300; k++) {
            snprintf(key, sizeof key, "m%d", k);
            fd_write(twr, "LFPG", key, 0, "1", 0);
            if (k % 50 == 49)
                run_for(&h, 6 * SEC);
        }
        run_for(&h, 6 * SEC);
        v2srv_get_stats(h.v, &st);
        T_EQ_INT((long long)st.facility_records - base, 300);
        for (k = 0; k < 300; k += 2) {
            snprintf(key, sizeof key, "m%d", k);
            fd_write(twr, "LFPG", key, 0, NULL, 1);
            if (k % 100 == 98)
                run_for(&h, 11 * SEC);
        }
        run_for(&h, 11 * SEC);
        for (k = 1; k < 300; k += 2) {
            snprintf(key, sizeof key, "m%d", k);
            fd_write(twr, "LFPG", key, 0, "2", 0);
            if (k % 100 == 99)
                run_for(&h, 11 * SEC);
        }
        run_for(&h, 11 * SEC);
        v2srv_get_stats(h.v, &st);
        T_EQ_INT((long long)st.facility_records - base, 150);
        T_EQ_INT(count_errors(twr, V2_EC_RATE_LIMITED), 0);
    }
    h_free(&h);

    T_CASE("v2srv shared facility records: observers read, the limits are settings");
    h_init(&h, 94);
    h.cfg.facility_records_per_facility = 3;
    h_restart(&h);
    client_caps = V2_CAP_FACILITY_DATA;
    twr = h_client(&h, 1004, "pw", "EIDW_TWR", V2_ROLE_ATC, 5);
    old = h_client(&h, 1005, "pw", "EIDW_OBS", V2_ROLE_OBSERVER, 1);
    client_caps = 0;
    run_for(&h, 2 * SEC);
    T_ASSERT(twr->online && old->online);
    fd_write(twr, "EIDW", "k1", 0, "V1", 0);
    run_for(&h, 1 * SEC);
    fd_subscribe(old, "EIDW");
    run_for(&h, 1 * SEC);
    T_EQ_STR(old->fd_val, "V1"); /* an observer subscribes */
    T_EQ_INT(old->fd_flags, V2_FACDATA_SNAPSHOT);
    fd_write(old, "EIDW", "k2", 0, "NO", 0); /* but does not write */
    run_for(&h, 1 * SEC);
    T_EQ_INT(count_errors(old, V2_EC_NOT_AUTHORIZED), 1);
    /* except records about itself: not over another session's */
    fd_write(old, "EIDW", "me", old->session, "OBS", 0);
    run_for(&h, 1 * SEC);
    T_EQ_INT(count_errors(old, V2_EC_NOT_AUTHORIZED), 1);
    T_EQ_STR(old->fd_val, "OBS");
    fd_write(twr, "EIDW", "tw", twr->session, "TWR", 0);
    run_for(&h, 1 * SEC);
    fd_write(old, "EIDW", "tw", old->session, "MINE", 0);
    run_for(&h, 1 * SEC);
    T_EQ_INT(count_errors(old, V2_EC_NOT_AUTHORIZED), 2);
    T_EQ_STR(old->fd_val, "TWR");
    fd_write(old, "EIDW", "me", old->session, NULL, 1);
    fd_write(twr, "EIDW", "tw", 0, NULL, 1);
    run_for(&h, 1 * SEC);
    T_EQ_INT(count_errors(old, V2_EC_NOT_AUTHORIZED), 2);
    fd_write(twr, "EIDW", "k1", 0, "V2", 0);
    run_for(&h, 1 * SEC);
    T_EQ_STR(old->fd_val, "V2");
    /* three records of EIDW at most: the fourth is refused, another
     * facility's is not, and a delete makes room */
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_FACILITY_SUBSCRIBE);
        m.u.facsub.n = 2;
        m.u.facsub.facility[0] = slice_cstr("EIDW");
        m.u.facsub.facility[1] = slice_cstr("EGLL");
        T_EQ_INT(v2c_send(twr->c, &m), 0);
        run_for(&h, 1 * SEC);
    }
    fd_write(twr, "EIDW", "k2", 0, "A", 0);
    fd_write(twr, "EIDW", "k3", 0, "B", 0);
    fd_write(twr, "EIDW", "k4", 0, "C", 0);
    fd_write(twr, "EGLL", "k4", 0, "D", 0);
    run_for(&h, 1 * SEC);
    T_EQ_INT(count_errors(twr, V2_EC_RATE_LIMITED), 1);
    T_EQ_STR(twr->fd_val, "D");
    fd_write(twr, "EIDW", "k2", 0, NULL, 1);
    fd_write(twr, "EIDW", "k4", 0, "C", 0);
    run_for(&h, 1 * SEC);
    T_EQ_INT(count_errors(twr, V2_EC_RATE_LIMITED), 1);
    T_EQ_STR(twr->fd_val, "C");
    T_EQ_STR(old->fd_key, "k4");
    h_free(&h);
}

/* NAS-family sessions (capability NAS): the broadcast only they get, the
 * plans that end, and a larger write allowance for track-keeping clients. */
static nas_seen_t nas_seen;

static void nas_broadcast(void *ud, int who, const uint8_t *p, size_t n)
{
    v2_msg m;
    (void)ud;
    if (v2_msg_decode(slice_make((const char *)p, n), &m) != V2_MSG_OK)
        return;
    if (m.type == V2_MSG_FLIGHT_PLAN && m.u.fp.op == V2_FP_WITHDRAWN && who == V2SRV_TO_NAS) {
        nas_seen.withdrawn++;
        nas_seen.subject = m.u.fp.subject;
    } else if (m.type == V2_MSG_FLIGHT_PLAN && m.u.fp.op == V2_FP_RESULT && who == V2SRV_TO_ATC) {
        nas_seen.kept++;
        nas_seen.subject = m.u.fp.subject;
    } else if (m.type == V2_MSG_TEXT && who == V2SRV_TO_NAS) {
        nas_seen.texts++;
    }
}

static void inject_msg(h2 *h, int who, const v2_msg *m)
{
    buf b;
    buf_init(&b, V2_MSG_MAX);
    T_EQ_INT(v2_msg_encode(&b, m), 0);
    T_EQ_INT(v2srv_route_in(h->v, 0, who, (const uint8_t *)b.p, b.len), 0);
    buf_free(&b);
}

static void test_nas_sessions(void)
{
    h2 h;
    tcl *p, *sup, *nas, *plain, *nsup;
    v2_msg m;
    uint64_t far = 0x0002000000000099ull, kept;
    int i, fps0;
    T_CASE("v2srv NAS broadcast: supervisors to NAS-family clients only");
    h_init(&h, 95);
    h.cfg.hooks.broadcast = nas_broadcast;
    h.cfg.resume_lifetime_s = 30;
    h_restart(&h);
    memset(&nas_seen, 0, sizeof nas_seen);
    p = h_client(&h, 1003, "pw", "EIN123", V2_ROLE_PILOT, 1);
    client_caps = V2_CAP_NAS | V2_CAP_ATC_TRACKS;
    sup = h_client(&h, 1000, "pw", "EIDW_SUP", V2_ROLE_ATC, 11);
    nas = h_client(&h, 1004, "pw", "EIDW_APP", V2_ROLE_ATC, 5);
    nsup = h_client(&h, 1005, "pw", "EIDW_DEP", V2_ROLE_ATC, 5);
    client_caps = 0;
    plain = h_client(&h, 1006, "pw", "EIDW_TWR", V2_ROLE_ATC, 5);
    run_for(&h, 2 * SEC);
    T_ASSERT(p->online && sup->online && nas->online && nsup->online && plain->online);
    T_EQ_INT(send_text(sup, V2_DEST_NAS, 0, "Event starts at 1900Z"), 0);
    run_for(&h, 1 * SEC);
    T_ASSERT(strstr(nas->texts, "Event starts at 1900Z") != NULL);
    T_ASSERT(strstr(nsup->texts, "Event starts at 1900Z") != NULL);
    T_EQ_INT(plain->ntexts, 0);
    T_EQ_INT(p->ntexts, 0);
    T_EQ_INT(nas_seen.texts, 1); /* and to the other edges */
    T_EQ_INT(send_text(nas, V2_DEST_NAS, 0, "not a supervisor"), 0);
    run_for(&h, 1 * SEC);
    T_EQ_INT(count_errors(nas, V2_EC_NOT_AUTHORIZED), 1);
    T_ASSERT(strstr(nsup->texts, "not a supervisor") == NULL);

    T_CASE("v2srv NAS sessions: a larger write allowance with ATC_TRACKS");
    file_plan(p, "LIFFY");
    run_for(&h, 1 * SEC);
    fps0 = plain->fps;
    for (i = 0; i < 34; i++)
        amend_plan(nas, p->session, "LIFFY2");
    run_for(&h, 500 * MS);
    T_EQ_INT(plain->fps - fps0, 30); /* V2S_WRITE_TRACKS_BURST */
    T_EQ_INT(count_errors(nas, V2_EC_RATE_LIMITED), 4);
    T_EQ_STR(plain->fp_label, "EIN123"); /* every delivery names the aircraft */

    T_CASE("v2srv NAS sessions: kept plans from other edges, withdrawals");
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp.op = V2_FP_RESULT;
    m.u.fp.from = far;
    m.u.fp.to.kind = V2_DEST_ALL_ATC;
    m.u.fp.subject = 0x0002000000000500ull;
    m.u.fp.revision = 1;
    m.u.fp.label = slice_cstr("BAW77");
    m.u.fp.plan.rules = slice_cstr("I");
    m.u.fp.plan.route = slice_cstr("REMOTE1");
    inject_msg(&h, V2SRV_TO_ATC, &m);
    run_for(&h, 1 * SEC);
    T_EQ_STR(plain->fp_route, "REMOTE1");
    T_EQ_STR(plain->fp_label, "BAW77");
    /* the same revision again (the home edge's refresh): nothing new */
    fps0 = plain->fps;
    inject_msg(&h, V2SRV_TO_ATC, &m);
    run_for(&h, 1 * SEC);
    T_EQ_INT(plain->fps, fps0);
    /* amended here by callsign: the change goes to the other edges */
    nas_seen.kept = 0;
    {
        v2_msg a;
        v2_msg_init(&a, V2_MSG_FLIGHT_PLAN);
        a.u.fp.op = V2_FP_AMEND;
        a.u.fp.label = slice_cstr("BAW77");
        a.u.fp.plan.rules = slice_cstr("I");
        a.u.fp.plan.route = slice_cstr("HERE2");
        run_for(&h, 7 * SEC); /* the write allowance refills */
        T_EQ_INT(v2c_send(nas->c, &a), 0);
    }
    run_for(&h, 1 * SEC);
    T_EQ_STR(plain->fp_route, "HERE2");
    T_EQ_INT((long long)plain->fp_subject, (long long)0x0002000000000500ull);
    T_EQ_INT(nas_seen.kept, 1);
    /* withdrawn on its edge: gone here too, NAS sessions told */
    m.u.fp.op = V2_FP_WITHDRAWN;
    m.u.fp.plan.rules = slice_cstr("");
    m.u.fp.plan.route = slice_cstr("");
    inject_msg(&h, V2SRV_TO_NAS, &m);
    run_for(&h, 1 * SEC);
    T_EQ_INT(nas->withdrawn, 1);
    T_EQ_INT((long long)nas->withdrawn_subject, (long long)0x0002000000000500ull);
    T_EQ_INT(plain->withdrawn, 0);
    /* a pilot gone for good: its plan is withdrawn here and elsewhere */
    nas_seen.withdrawn = 0;
    p->n->out.down = 1;
    p->n->in_down = 1;
    run_for(&h, 70 * SEC);
    T_EQ_INT(nas->withdrawn, 2);
    T_EQ_INT((long long)nas->withdrawn_subject, (long long)p->session);
    T_ASSERT(nas_seen.withdrawn >= 1);
    kept = 0;
    (void)kept;
    h_free(&h);
}

/* V2SRV_TEST=name runs one case (debugging). */
static void run_case(const char *name, void (*fn)(void))
{
    const char *only = getenv("V2SRV_TEST");
    if (only && strcmp(only, name) != 0)
        return;
    if (only)
        fprintf(stderr, "v2srv: %s\n", name);
    fn();
}

void suite_v2srv(void)
{
    log_set_level(getenv("V2SRV_TEST") ? LOG_INFO : LOG_WARN);
    run_case("login", test_login);
    run_case("tiers", test_tiers);
    run_case("loss", test_loss);
    run_case("text", test_text_labels);
    run_case("plans", test_plans_sectors);
    run_case("kill", test_kill_rate);
    run_case("writes", test_write_rate);
    run_case("relink", test_plan_relink);
    run_case("devkeys", test_devkeys_per_account);
    run_case("busy", test_busy);
    run_case("limits", test_session_limits);
    run_case("restart", test_restart);
    run_case("resume reuse", test_resume_reuse);
    run_case("node_switch", test_node_switch);
    run_case("fsd", test_fsd_interop);
    run_case("fsd_amend", test_fsd_amend_v2);
    run_case("tracks", test_tracks);
    run_case("kept_plans", test_kept_plans);
    run_case("kept_restart", test_kept_restart);
    run_case("position", test_position);
    run_case("facdata", test_facdata);
    run_case("nas", test_nas_sessions);
    run_case("tracks_edges", test_tracks_edges);
    run_case("demo", test_demo);
    run_case("fsd_demo", test_fsd_demo);
    log_set_level(LOG_INFO);
}

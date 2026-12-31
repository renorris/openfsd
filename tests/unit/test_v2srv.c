/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The v2 server (src/v2srv) with v2 client cores (src/client) on the
 * simulated network (sim.h): login, view and tiers, latest-state recovery
 * under loss, text by session id, duplicate labels, label search, flight
 * plans, sectors and fencing, kills, rate limits, resume across a restart,
 * key pinning. The plaintext FSD interop runs over real loopback sockets
 * (test_v2srv_fsd at the end). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fsd_client.h"
#include "harness.h"
#include "sim.h"
#include "suites.h"

#include "client/client.h"
#include "client/internal.h"
#include "v2srv/internal.h"
#include "core/atomic.h"
#include "core/log.h"
#include "core/text.h"
#include "crypto/keytext.h"
#include "fsd/peer.h"
#include "net/gate.h"
#include "net/loop.h"
#include "net/sock.h"
#include "store/backend.h"
#include "store/store.h"
#include "text/server.h"
#include "transport/driver.h"
#include "v2/filter.h"
#include "v2srv/v2srv.h"
#include "log_args.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */
#include "busy_gate.h"
#include "tries_left.h"

#define SEC 1000000ull
#define MS 1000ull
#define MAXC 32

/* ---- harness --------------------------------------------------------------------------- */

typedef struct tcl tcl;
struct tcl {
    struct h2 *h;
    int idx;
    v2c *c;
    sim_node *n;
    int online, resumed, failed, fail_code, killed, offline, failovers;
    char kill_why[257];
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
    char from_cs[V2_LABEL_MAX + 1]; /* v2c_callsign of the sender as the text arrived ("" unknown) */
    uint8_t from_kind;
    char fp_cs[V2_LABEL_MAX + 1];   /* the same of a flight plan's subject */
    int pdeltas; /* V2C_EV_PRESSURE_DELTA */
    int tokens;  /* V2C_EV_TOKEN */
    char notices[256];
    int grounds; /* V2C_EV_GROUND */
    int languages; /* V2C_EV_LANGUAGE */
    int errors[64];
    int nerrors;
    char error_text[256]; /* the last one's */
    char fail_text[256];  /* of a refused login */
    int binds, unbinds, states, demands;
    int tiers[64];
    int ntiers;
    int sector_res[16];
    long long sector_term[16];
    uint64_t sector_owner[16];
    int nsector;
    int fps;
    char fp_route[256];
    int label_results, label_count;
    uint64_t label_first;
    int msgs[256];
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
    if (cid == 1777) /* reads the last language there is: with PSEUDO=1, not English */
        snprintf(out->language, sizeof out->language, "%s", text_langs[TEXT_LANGS - 1].tag);
    else if (cid == 1778)
        memcpy(out->language, "xx", 3); /* one this server does not have */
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

static void callsign_of(v2c *c, uint64_t session, char out[V2_LABEL_MAX + 1], uint8_t *kind)
{
    const char *cs;
    *kind = 0;
    cs = v2c_callsign(c, session, kind);
    snprintf(out, V2_LABEL_MAX + 1, "%s", cs ? cs : "");
}

static void on_cev(void *ud, v2c *c, const v2c_event *ev)
{
    tcl *t = ud;
    switch (ev->type) {
    case V2C_EV_ONLINE:
        t->online++;
        t->resumed += ev->resumed;
        t->session = ev->session;
        break;
    case V2C_EV_LOGIN_FAILED:
        t->failed++;
        t->fail_code = ev->code;
        snprintf(t->fail_text, sizeof t->fail_text, "%s", ev->text ? ev->text : "");
        break;
    case V2C_EV_KILLED:
        t->killed++;
        snprintf(t->kill_why, sizeof t->kill_why, "%s", ev->text ? ev->text : "");
        break;
    case V2C_EV_OFFLINE: t->offline++; break;
    case V2C_EV_FAILOVER: t->failovers++; break;
    case V2C_EV_BIND: t->binds++; break;
    case V2C_EV_UNBIND: t->unbinds++; break;
    case V2C_EV_STATE: t->states++; break;
    case V2C_EV_PRESSURE_DELTA: t->pdeltas++; break;
    case V2C_EV_TOKEN: t->tokens++; break;
    case V2C_EV_GROUND: t->grounds++; break;
    case V2C_EV_LANGUAGE: t->languages++; break;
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
            callsign_of(c, m->u.text.from, t->from_cs, &t->from_kind);
        } else if (m->type == V2_MSG_SERVER_NOTICE) {
            size_t k = strlen(t->notices);
            snprintf(t->notices + k, sizeof t->notices - k, "%.*s|", (int)m->u.notice.text.n, m->u.notice.text.p);
        } else if (m->type == V2_MSG_ERROR) {
            if (t->nerrors < 64)
                t->errors[t->nerrors++] = m->u.error.code;
            snprintf(t->error_text, sizeof t->error_text, "%.*s", (int)m->u.error.message.n, m->u.error.message.p);
        } else if (m->type == V2_MSG_SECTOR_RESULT) {
            if (t->nsector < 16) {
                t->sector_res[t->nsector] = m->u.sector_result.result;
                t->sector_term[t->nsector] = (long long)m->u.sector_result.term;
                t->sector_owner[t->nsector] = m->u.sector_result.owner;
                t->nsector++;
            }
        } else if (m->type == V2_MSG_FLIGHT_PLAN) {
            size_t k = m->u.fp.plan.route.n < sizeof t->fp_route - 1u ? m->u.fp.plan.route.n : sizeof t->fp_route - 1u;
            uint8_t kind;
            t->fps++;
            callsign_of(c, m->u.fp.subject, t->fp_cs, &kind);
            memcpy(t->fp_route, m->u.fp.plan.route.p, k);
            t->fp_route[k] = '\0';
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
    fj_fill(h->v->pool); /* as when it is busy */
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
static struct { sim *sm; const uint8_t *priv; } fixed_rng;
static uint64_t client_caps = V2C_CAPS; /* h_client_key: what the next clients announce */
static const char *client_language;     /* and say that their user reads */
static int client_chose_language;
static const char *client_home;         /* and know their server by this name */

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
    if (client_home != NULL) {
        snprintf(cc.homes[0].link.host, sizeof cc.homes[0].link.host, "%s", client_home);
        cc.homes[0].link.port = h->saddr.port;
        memcpy(cc.homes[0].link.pub, pub, 32);
        cc.homes[0].addr[0] = h->saddr;
        cc.homes[0].n = 1;
        cc.nhomes = 1;
    }
    cc.cid = (uint32_t)cid;
    cc.secret = pw;
    cc.label = label;
    cc.role = role;
    cc.rating = rating;
    cc.real_name = "Test User";
    cc.caps = client_caps;
    cc.language = client_language;
    cc.language_chosen = client_chose_language;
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
    log_args auth_failed; /* server.v2.log login_refused_cid: address, CID, code, reason */
} login_log_seen;

static void login_log_sink(void *ud, log_level lvl, const char *line)
{
    login_log_seen *ls = ud;
    log_args a;
    int cid;
    (void)lvl;
    if (strstr(line, "wrong-s3cret") != NULL)
        ls->secret_seen = 1;
    cid = log_args_get(line, TE(server_v2_log_login_refused_cid), &a);
    if (!cid && !log_line_is(line, TE(server_v2_log_login_refused)))
        return;
    ls->refusals++;
    if (cid && strcmp(a.a[2], "AUTH_FAILED") == 0)
        ls->auth_failed = a;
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
    T_EQ_INT(ls.auth_failed.n, 4);
    T_ASSERT(strncmp(ls.auth_failed.a[0], "10.0.1.", 7) == 0);
    T_EQ_STR(ls.auth_failed.a[1], "1004");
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

/* The fate of a datagram that is no STATE says nothing about the own state,
 * whatever number its cookie has. */
static void test_cookie_kinds(void)
{
    h2 h;
    tcl *a;
    uint64_t resent, state;
    int k;
    T_CASE("cookies: another kind of datagram, lost or acknowledged, is not taken for the newest state");
    h_init(&h, 24);
    a = h_client(&h, 1003, "pw", "EIN105", V2_ROLE_PILOT, 1);
    fly(a, 53.42, -6.27, 0, 0); /* parked: states only when something changes */
    a->xpdr = 0x0123;
    run_for(&h, 5 * SEC);
    T_ASSERT(v2c_online(a->c) && a->c->have_newest && !a->c->newest_lost);
    T_ASSERT(a->c->acked_disc.xpdr_code == 0x0123);

    resent = a->c->st.states_resent;
    a->n->out.down = 1;
    T_EQ_INT(tp_conn_queue_datagram(a->c->conn, 0x70, "x", 1, 0, V2C_COOKIE(V2C_COOKIE_NONE, a->c->newest.seq)), 0);
    state = a->c->st.states_sent;
    run_for(&h, 5 * MS);
    a->n->out.down = 0;
    T_EQ_INT(a->c->st.states_sent, state); /* it alone was lost */
    run_for(&h, 5 * SEC);
    T_EQ_INT(a->c->st.states_resent, resent);

    /* The state with the new code is lost, the other datagram arrives: the
     * client must not think that the server knows the code. */
    a->xpdr = 0x0456;
    a->n->out.down = 1;
    state = a->c->st.states_sent;
    for (k = 0; k < 40 && a->c->st.states_sent == state; k++)
        run_for(&h, 5 * MS);
    T_EQ_INT(a->c->st.states_sent, state + 1u);
    run_for(&h, 1 * MS);
    a->n->out.down = 0;
    T_EQ_INT(tp_conn_queue_datagram(a->c->conn, 0x70, "x", 1, 0, V2C_COOKIE(V2C_COOKIE_NONE, a->c->newest.seq)), 0);
    v2c_poll(a->c, sim_node_now(a->n));
    resent = a->c->st.states_resent;
    for (k = 0; k < 400 && a->c->st.states_resent == resent; k++) {
        T_ASSERT(a->c->acked_disc.xpdr_code == 0x0123);
        run_for(&h, 1 * MS);
    }
    T_EQ_INT(a->c->st.states_resent, resent + 1u); /* the loss of the state itself is noticed */
    run_for(&h, 1 * SEC);
    T_ASSERT(a->c->acked_disc.xpdr_code == 0x0456);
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

static int config_mute(store *s, const char *key, char *out, size_t cap)
{
    (void)s, (void)key, (void)out, (void)cap;
    return -1;
}

static int user_mute(store *s, int cid, store_user *out)
{
    (void)s, (void)cid, (void)out;
    return -1;
}

/* A store that does not answer says nothing about a key. */
static void test_devkey_answers(void)
{
    h2 h;
    uint8_t seed[32], pub[32], key[64], hash[64], sig[64];
    const store_ops *real;
    store_ops mute;
    fsd_auth_result res;
    T_CASE("v2srv device keys: right, wrong, or nobody can say now");
    h_init(&h, 16);
    memset(seed, 5, sizeof seed);
    memset(hash, 6, sizeof hash);
    ed25519_keypair(pub, key, seed);
    ed25519_sign(sig, key, hash, sizeof hash);
    T_ASSERT(v2srv_devkey_check(h.db, 1004, pub, hash, sig, &res) != 0 && !res.ok && !res.unavailable); /* unknown */
    T_EQ_INT(v2srv_devkey_store(h.db, 1004, pub, "pc", 100), V2_EC_OK);
    T_ASSERT(v2srv_devkey_check(h.db, 1004, pub, hash, sig, &res) == 0 && res.ok && !res.unavailable);
    T_ASSERT(v2srv_devkey_check(h.db, 1005, pub, hash, sig, &res) != 0 && !res.unavailable); /* another's */
    real = h.db->ops;
    mute = *real;
    mute.config_get = config_mute;
    h.db->ops = &mute;
    T_ASSERT(v2srv_devkey_check(h.db, 1004, pub, hash, sig, &res) != 0 && !res.ok && res.unavailable);
    mute.config_get = real->config_get;
    mute.user_get = user_mute;
    T_ASSERT(v2srv_devkey_check(h.db, 1004, pub, hash, sig, &res) != 0 && !res.ok && res.unavailable);
    sig[3] ^= 1;
    T_ASSERT(v2srv_devkey_check(h.db, 1004, pub, hash, sig, &res) != 0 && !res.unavailable); /* no proof: wrong for good */
    h.db->ops = real;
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

    T_CASE("v2srv logins waiting for the core are bounded: twice auth_concurrency + auth_queue");
    memset(&hl, 0, sizeof hl);
    h_init(&h, 12);
    h.cfg.auth_gate = g;
    h.cfg.hooks.login = hold_login;
    h.cfg.hooks.ud = &hl;
    h.cfg.auth_concurrency = 1;
    h.cfg.auth_queue = 0;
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

/* ---- what needs a password check and what does not (net/gate.h) ---- */

static a32 n_looks, n_checks, n_afters; /* the runs of kinds_auth */
static a32 who_checked[8];              /* whose the first checks were */
static a32 check_held;                  /* 1: a check does not end */

/* As app/auth.h: what the first look can tell it tells. A right password that
 * is not remembered ("first") and a wrong one take a check. */
static void kinds_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    slice s = slice_make(secret, len);
    int first = slice_eq(s, slice_cstr("first"));
    uint32_t at;
    (void)ctx;
    switch (out->state.step++) {
    case 0:
        (void)a32_add(&n_looks, 1);
        out->ok = slice_eq(s, slice_cstr("pw"));
        out->unavailable = slice_eq(s, slice_cstr("paused"));
        if (!out->ok && !out->unavailable && !slice_eq(s, slice_cstr("token")))
            out->then = JOBGATE_CHECK;
        break;
    case 1:
        at = a32_add(&n_checks, 1);
        if (at < 8)
            a32_store(&who_checked[at], (uint32_t)cid);
        while (a32_load(&check_held))
            thread_sleep_ms(1);
        out->then = first ? JOBGATE_PLAIN : 0;
        break;
    default:
        (void)a32_add(&n_afters, 1);
        out->then = 0;
        out->ok = 1;
        break;
    }
    out->max_rating = !out->ok || cid == 1002 ? 0 : 5;
}

static void runs_zero(void)
{
    a32_store(&n_looks, 0);
    a32_store(&n_checks, 0);
    a32_store(&n_afters, 0);
}

/* The simulation, and the threads of its gate beside it. */
static void run_both(h2 *h, busy_gate *b, uint64_t us)
{
    uint64_t end = h->sm.now + us;
    while (h->sm.now < end) {
        run_for(h, 5 * MS);
        busy_pump(b);
    }
}

#define RUN_UNTIL(h, b, cond)                                \
    do {                                                     \
        int i_;                                              \
        for (i_ = 0; i_ < 4000 && !(cond); i_++)             \
            run_both(h, b, 5 * MS);                          \
        T_ASSERT(cond);                                      \
    } while (0)

static unsigned long long busy_retries(const tcl *t)
{
    v2c_stats cs;
    v2c_get_stats(t->c, &cs);
    return cs.busy_retries;
}

static void test_checks(void)
{
    /* The answer (0: online), and the runs it took. */
    static const struct { int cid; const char *secret; int code, checks, afters; } KIND[] = {
        {1004, "wrong", V2_EC_AUTH_FAILED, 1, 0}, {1999, "nobody", V2_EC_AUTH_FAILED, 1, 0},
        {1004, "token", V2_EC_AUTH_FAILED, 0, 0}, {1002, "pw", V2_EC_SUSPENDED, 0, 0},
        {1003, "pw", V2_EC_SUSPENDED, 0, 0},      {1002, "first", V2_EC_SUSPENDED, 1, 1},
        {1003, "first", V2_EC_SUSPENDED, 1, 1},   {1004, "first", 0, 1, 1},
        {1004, "pw", 0, 0, 0},
    };
    h2 h;
    tcl *t[6];
    busy_gate b;
    store_ban ban;
    v2srv_stats st;
    size_t i;

    T_CASE("v2srv checks: a login is run as often as it asks for, and a ban counts whenever it is found right");
    h_init(&h, 31);
    h.cfg.auth = kinds_auth;
    h_restart(&h);
    memset(&ban, 0, sizeof ban);
    snprintf(ban.kind, sizeof ban.kind, "cid");
    snprintf(ban.target, sizeof ban.target, "1003");
    snprintf(ban.reason, sizeof ban.reason, "test");
    T_EQ_INT(store_ban_add(h.db, &ban), 0);
    for (i = 0; i < sizeof KIND / sizeof KIND[0]; i++) {
        runs_zero();
        t[0] = h_client(&h, KIND[i].cid, KIND[i].secret, "KND1", V2_ROLE_PILOT, 1);
        run_for(&h, 1 * SEC);
        T_EQ_INT(t[0]->failed, KIND[i].code != 0);
        T_EQ_INT(t[0]->fail_code, KIND[i].code);
        T_EQ_INT(t[0]->online, KIND[i].code == 0);
        T_EQ_INT(a32_load(&n_looks), 1);
        T_EQ_INT(a32_load(&n_checks), KIND[i].checks);
        T_EQ_INT(a32_load(&n_afters), KIND[i].afters);
        v2c_stop(t[0]->c, sim_node_now(t[0]->n));
        run_for(&h, 1 * SEC);
    }
    /* Without the store nobody knows whether it is right: the client is not
     * told that it is wrong, and tries again by itself. */
    t[0] = h_client(&h, 1004, "paused", "KND2", V2_ROLE_PILOT, 1);
    run_for(&h, 1 * SEC);
    T_ASSERT(busy_retries(t[0]) == 1 && !t[0]->failed);
    h_free(&h);

    T_CASE("v2srv checks: whoever needs none is online while others wait for theirs");
    busy_open(&b, 1);
    h_init(&h, 32);
    h.cfg.auth = kinds_auth;
    h.cfg.auth_gate = b.g;
    h_restart(&h);
    runs_zero();
    t[0] = h_client(&h, 1004, "wrong", "WTS1", V2_ROLE_PILOT, 1);
    RUN_UNTIL(&h, &b, busy_waiting(&b) == 1);
    t[1] = h_client(&h, 1005, "pw", "WTS2", V2_ROLE_PILOT, 1);
    RUN_UNTIL(&h, &b, t[1]->online);
    T_EQ_INT(t[0]->failed, 0);

    T_CASE("v2srv checks: without a place for its check a login is refused busy, and tries again later");
    t[2] = h_client(&h, 1999, "nobody", "WTS3", V2_ROLE_PILOT, 1);
    t[3] = h_client(&h, 1004, "wrong", "WTS4", V2_ROLE_PILOT, 1);
    RUN_UNTIL(&h, &b, busy_retries(t[2]) >= 1 && busy_retries(t[3]) >= 1);
    T_EQ_INT(t[2]->failed + t[3]->failed, 0);
    v2srv_get_stats(h.v, &st);
    T_ASSERT(st.login_busy >= 2);
    T_EQ_INT(a32_load(&n_checks), 0);
    busy_end(&b);
    RUN_UNTIL(&h, &b, t[0]->failed && t[2]->failed && t[3]->failed);
    T_EQ_INT(a32_load(&n_checks), 3);
    h_free(&h);
    busy_close(&b);

    T_CASE("v2srv checks: a client that leaves gives its place back");
    busy_open(&b, 1);
    h_init(&h, 33);
    h.cfg.auth = kinds_auth;
    h.cfg.auth_gate = b.g;
    h_restart(&h);
    runs_zero();
    t[0] = h_client(&h, 1004, "nobody", "GONE1", V2_ROLE_PILOT, 1);
    RUN_UNTIL(&h, &b, busy_waiting(&b) == 1);
    v2c_stop(t[0]->c, sim_node_now(t[0]->n));
    t[0]->n->out.down = t[0]->n->in_down = 1;
    run_both(&h, &b, 18 * SEC); /* the login times out */
    T_EQ_INT(busy_waiting(&b), 0);

    T_CASE("v2srv checks: draining and stopping while one waits");
    t[1] = h_client(&h, 1004, "nobody", "DRN1", V2_ROLE_PILOT, 1);
    RUN_UNTIL(&h, &b, busy_waiting(&b) == 1);
    v2srv_drain(h.v, TR(server_notice_shutting_down));
    run_both(&h, &b, 100 * MS);
    h.sn->ep = NULL;
    v2srv_stop(h.v);
    h.v = NULL;
    T_EQ_INT(busy_waiting(&b), 0);
    run_both(&h, &b, 1 * SEC);
    T_EQ_INT(t[1]->failed, 0); /* not told that its password is wrong: nobody looked */
    T_EQ_INT(a32_load(&n_checks), 0);
    h_free(&h);
    busy_close(&b);

    T_CASE("v2srv checks: waiting for one does not let an address try more than its limit");
    busy_open(&b, 8);
    h_init(&h, 34);
    h.cfg.auth = kinds_auth;
    h.cfg.auth_gate = b.g;
    h.cfg.login_burst = 3;
    h_restart(&h);
    runs_zero();
    {
        tp_addr one = sim_addr4(10, 0, 7, 7, 40000);
        client_ip = &one;
        for (i = 0; i < 6; i++) {
            char label[8];
            snprintf(label, sizeof label, "MNY%u", (unsigned)i);
            t[i] = h_client(&h, 1004, "nobody", label, V2_ROLE_PILOT, 1);
        }
        client_ip = NULL;
    }
    run_both(&h, &b, 2 * SEC);
    T_EQ_INT(busy_waiting(&b), 1 + 3); /* the account's first of the day there has a place of its own */
    T_EQ_INT(a32_load(&n_looks), 1 + 3);
    busy_end(&b);
    run_both(&h, &b, 2 * SEC);
    T_EQ_INT(a32_load(&n_checks), 1 + 3);
    h_free(&h);
    busy_close(&b);
}

/* ---- who waits, for how long, and what counts as an attempt ---- */

static int is_token(slice secret) { return slice_eq(secret, slice_cstr("token")); }

static int left_at(const h2 *h, const char *ip)
{
    return tries_left(h->cfg.guard, PWG_LANE_V2, 0, ip, v2s_wall_ms(h->v));
}

/* A wrong password, or many, from somewhere: how the last one was answered. */
static int guess(const h2 *h, int cid, const char *ip, int lane, int n)
{
    int verdict = PWG_CHECK;
    while (n-- > 0) {
        pwg_try t;
        memset(&t, 0, sizeof t);
        t.cid = cid;
        t.lane = lane;
        t.password = 1;
        verdict = pwg_ask(h->cfg.guard, &t, ip, v2s_wall_ms(h->v));
        if (verdict == PWG_CHECK)
            pwg_done(h->cfg.guard, &t, PWG_WRONG, v2s_wall_ms(h->v));
    }
    return verdict;
}

/* The first attempt of an account at an address in a day has an allowance of its own: not any more. */
static void not_the_first(const h2 *h, int cid, const char *ip)
{
    T_EQ_INT(guess(h, cid, ip, PWG_LANE_V2, 1), PWG_CHECK);
}

/* A server that shares its gate, which somebody else keeps busy, and its guard, as in main.c. */
static void held_start(h2 *h, busy_gate *b, uint64_t seed, unsigned burst)
{
    if (b != NULL)
        busy_open(b, 8);
    h_init(h, seed);
    h->cfg.auth = kinds_auth;
    h->cfg.auth_gate = b != NULL ? b->g : NULL;
    h->cfg.guard = pwg_new_random();
    T_ASSERT(h->cfg.guard != NULL);
    pwg_set_token_form(h->cfg.guard, is_token);
    h->cfg.login_burst = burst;
    h_restart(h);
    runs_zero();
}

static void held_stop(h2 *h, busy_gate *b)
{
    pwguard *guard = h->cfg.guard;
    h_free(h);
    if (b != NULL)
        busy_close(b);
    pwg_free(guard);
}

static unsigned guard_waiting(const h2 *h)
{
    pwg_stats st;
    pwg_get_stats(h->cfg.guard, &st);
    return st.waiting;
}

/* Its line is cut: the server notices after 10 s. */
static void cut(tcl *t) { t->n->out.down = t->n->in_down = 1; }

static void test_waits(void)
{
    h2 h;
    tcl *t[6];
    busy_gate b;
    busy_other other[8];
    v2srv_stats st;
    pwg_stats gs;
    tp_addr one = sim_addr4(10, 0, 7, 7, 40000);
    int i;

    T_CASE("v2srv waits: the time to log in does not run while a check has to be waited for");
    held_start(&h, &b, 61, 4);
    t[0] = h_client(&h, 1004, "first", "WTA1", V2_ROLE_PILOT, 1); /* 10.0.1.1 */
    RUN_UNTIL(&h, &b, busy_waiting(&b) == 1);
    run_for(&h, 20 * SEC);
    T_EQ_INT(busy_waiting(&b), 1);
    T_EQ_INT((int)busy_retries(t[0]), 0);

    T_CASE("v2srv waits: whoever comes from a known place goes first");
    t[1] = h_client(&h, 1006, "wrong", "WTA2", V2_ROLE_PILOT, 1); /* 10.0.1.2 */
    RUN_UNTIL(&h, &b, busy_waiting(&b) == 2);
    pwg_known(h.cfg.guard, 1005, "10.0.1.3", v2s_wall_ms(h.v));
    t[2] = h_client(&h, 1005, "wrong", "WTA3", V2_ROLE_PILOT, 1);
    RUN_UNTIL(&h, &b, busy_waiting(&b) == 3);
    busy_end(&b);
    RUN_UNTIL(&h, &b, t[0]->online && t[1]->failed && t[2]->failed);
    T_EQ_INT((int)busy_retries(t[0]), 0);
    T_ASSERT(a32_load(&who_checked[0]) == 1005 && a32_load(&who_checked[1]) == 1004 && a32_load(&who_checked[2]) == 1006);
    T_EQ_INT((long long)h.v->auth_inflight, 0);
    held_stop(&h, &b);

    T_CASE("v2srv waits: after 25 s a client hears that the server is busy, comes again by itself, and has tried nothing");
    held_start(&h, &b, 62, 4);
    not_the_first(&h, 1004, "10.0.1.1");
    t[0] = h_client(&h, 1004, "wrong", "WTB1", V2_ROLE_PILOT, 1);
    RUN_UNTIL(&h, &b, busy_waiting(&b) == 1);
    T_EQ_INT(left_at(&h, "10.0.1.1"), 3);
    run_for(&h, 24 * SEC);
    T_EQ_INT((int)busy_retries(t[0]), 0);
    for (i = 0; i < 400 && busy_retries(t[0]) == 0; i++)
        run_for(&h, 10 * MS);
    T_EQ_INT((int)busy_retries(t[0]), 1);
    T_EQ_INT(busy_waiting(&b), 0);
    T_EQ_INT(left_at(&h, "10.0.1.1"), 4);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((long long)st.login_busy, 1);
    busy_end(&b);
    RUN_UNTIL(&h, &b, t[0]->failed);
    T_EQ_INT(t[0]->fail_code, V2_EC_AUTH_FAILED);
    T_EQ_INT(left_at(&h, "10.0.1.1"), 3);
    held_stop(&h, &b);

    T_CASE("v2srv waits: when there is no place left, the last one of the address that has the most waiting gives way");
    held_start(&h, &b, 67, 4);
    T_EQ_INT(busy_put(&b, &other[0], "10.0.1.1"), JOBGATE_OK);
    t[0] = h_client(&h, 1004, "wrong", "WTG1", V2_ROLE_PILOT, 1); /* 10.0.1.1 */
    RUN_UNTIL(&h, &b, busy_waiting(&b) == 2);
    busy_crowd(&b, other);
    run_for(&h, 500 * MS);
    T_EQ_INT((int)busy_retries(t[0]), 1);
    held_stop(&h, &b);

    T_CASE("v2srv waits: what nobody could look at was no attempt, and a token is none");
    held_start(&h, NULL, 63, 2);
    not_the_first(&h, 1004, "10.0.1.1");
    t[0] = h_client(&h, 1004, "paused", "WTC1", V2_ROLE_PILOT, 1);
    run_for(&h, 20 * SEC);
    T_ASSERT(busy_retries(t[0]) >= 3 && !t[0]->failed);
    T_EQ_INT(left_at(&h, "10.0.1.1"), 2);
    client_ip = &one;
    for (i = 0; i < 5; i++) {
        t[0] = h_client(&h, 1006, "token", "WTC2", V2_ROLE_PILOT, 1);
        run_for(&h, 1 * SEC);
        T_EQ_INT(t[0]->fail_code, V2_EC_AUTH_FAILED);
    }
    client_ip = NULL;
    T_EQ_INT(left_at(&h, "10.0.7.7"), 2);
    held_stop(&h, NULL);

    T_CASE("v2srv waits: whoever waited for others of the address, and then finds the server busy, has tried nothing");
    held_start(&h, &b, 64, 1);
    not_the_first(&h, 1004, "10.0.7.7");
    client_ip = &one;
    for (i = 0; i < 3; i++) {
        t[i] = h_client(&h, 1004, "wrong", i == 0 ? "WTD1" : i == 1 ? "WTD2" : "WTD3", V2_ROLE_PILOT, 1);
        run_both(&h, &b, 200 * MS);
    }
    client_ip = NULL;
    T_EQ_INT(busy_waiting(&b), 1);
    T_EQ_INT(guard_waiting(&h), 2);
    jobgate_set_shed(b.g, 1);
    cut(t[1]); /* this one leaves, */
    run_for(&h, 2 * SEC);
    cut(t[0]); /* and then the one that all wait for */
    run_for(&h, 12 * SEC);
    T_EQ_INT(guard_waiting(&h), 0);
    T_EQ_INT(left_at(&h, "10.0.7.7"), 1);
    T_ASSERT(busy_retries(t[2]) >= 1);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((long long)st.login_busy, (long long)busy_retries(t[2])); /* nobody else was refused */
    T_EQ_INT((long long)h.v->auth_inflight, 0);
    held_stop(&h, &b);

    T_CASE("v2srv waits: a client that leaves during its check is not online after it, and its attempt counts");
    held_start(&h, NULL, 65, 4);
    h.cfg.auth_gate = NULL;
    not_the_first(&h, 1006, "10.0.1.2");
    {
        busy_gate own;
        busy_open(&own, 8);
        busy_end(&own); /* its workers are free */
        h.cfg.auth_gate = own.g;
        h_restart(&h);
        a32_store(&check_held, 1);
        t[0] = h_client(&h, 1005, "first", "WTE1", V2_ROLE_PILOT, 1);
        RUN_UNTIL(&h, &own, a32_load(&n_checks) == 1);
        cut(t[0]);
        run_for(&h, 12 * SEC);
        a32_store(&check_held, 0);
        RUN_UNTIL(&h, &own, h.v->auth_inflight == 0);
        pwg_get_stats(h.cfg.guard, &gs);
        T_EQ_INT((int)gs.accounts, 1); /* it was right */
        a32_store(&check_held, 1);
        t[1] = h_client(&h, 1006, "wrong", "WTE2", V2_ROLE_PILOT, 1);
        RUN_UNTIL(&h, &own, a32_load(&n_checks) == 2);
        cut(t[1]);
        run_for(&h, 12 * SEC);
        a32_store(&check_held, 0);
        RUN_UNTIL(&h, &own, h.v->auth_inflight == 0);
        T_EQ_INT(left_at(&h, "10.0.1.2"), 3);
        run_for(&h, 1 * SEC);
        v2srv_get_stats(h.v, &st);
        T_EQ_INT((long long)st.logins, 0);
        T_EQ_INT((long long)st.login_failures, 0);

        T_CASE("v2srv waits: a server that is about to stop lets nobody in whose check it still made");
        a32_store(&check_held, 1);
        t[2] = h_client(&h, 1004, "first", "WTE3", V2_ROLE_PILOT, 1);
        RUN_UNTIL(&h, &own, a32_load(&n_checks) == 3);
        v2srv_drain(h.v, TR(server_notice_shutting_down));
        a32_store(&check_held, 0);
        RUN_UNTIL(&h, &own, t[2]->failed || t[2]->online);
        T_EQ_INT(t[2]->fail_code, V2_EC_SERVER_FULL);
        v2srv_get_stats(h.v, &st);
        T_EQ_INT((long long)st.logins, 0);
        held_stop(&h, NULL);
        busy_close(&own);
    }

    T_CASE("v2srv waits: a server that stops takes along what waits at a gate and a guard that others use too");
    held_start(&h, &b, 66, 1);
    not_the_first(&h, 1004, "10.0.7.7");
    client_ip = &one;
    t[0] = h_client(&h, 1004, "wrong", "WTF1", V2_ROLE_PILOT, 1);
    t[1] = h_client(&h, 1004, "wrong", "WTF2", V2_ROLE_PILOT, 1);
    client_ip = NULL;
    RUN_UNTIL(&h, &b, busy_waiting(&b) == 1 && guard_waiting(&h) == 1);
    h.sn->ep = NULL;
    v2srv_stop(h.v);
    h.v = NULL;
    T_EQ_INT(busy_waiting(&b), 0);
    T_EQ_INT(guard_waiting(&h), 0);
    T_EQ_INT(tries_left(h.cfg.guard, PWG_LANE_V2, 0, "10.0.7.7", (long long)(h.sm.now / 1000u)), 1);
    held_stop(&h, &b);
}

/* An edge, whose core checks: what it says counts at the edge's guard. */
static void test_core_answers(void)
{
    static const struct { int result, code, left; } SAYS[] = {
        {V2SRV_LOGIN_BAD, V2_EC_AUTH_FAILED, 3},
        {V2SRV_LOGIN_UNAVAILABLE, 0, 4},
        {V2SRV_LOGIN_BUSY, 0, 4},
        {V2SRV_LOGIN_BANNED, V2_EC_SUSPENDED, 4 + 1}, /* it was right: and one more for whoever mistypes */
        {V2SRV_LOGIN_OK, 0, 4 + 1},
    };
    h2 h;
    tcl *t[3];
    held_logins hl;
    v2srv_stats st;
    tp_addr one = sim_addr4(10, 0, 7, 7, 40000);
    size_t i;
    int n;

    T_CASE("v2srv edge: only a password that the core found wrong counts as an attempt");
    for (i = 0; i < sizeof SAYS / sizeof SAYS[0]; i++) {
        memset(&hl, 0, sizeof hl);
        held_start(&h, NULL, 71, 4);
        h.cfg.hooks.login = hold_login;
        h.cfg.hooks.ud = &hl;
        h_restart(&h);
        not_the_first(&h, 1004, "10.0.1.1");
        t[0] = h_client(&h, 1004, "pw", "COR1", V2_ROLE_PILOT, 1);
        run_for(&h, 1 * SEC);
        T_EQ_INT(hl.n, 1);
        T_EQ_INT(left_at(&h, "10.0.1.1"), 3);
        answer_logins(&hl, SAYS[i].result);
        T_EQ_INT(left_at(&h, "10.0.1.1"), SAYS[i].left);
        run_for(&h, 500 * MS);
        T_EQ_INT(t[0]->fail_code, SAYS[i].code);
        T_EQ_INT(t[0]->online, SAYS[i].result == V2SRV_LOGIN_OK);
        T_EQ_INT((long long)h.v->auth_inflight, 0);
        held_stop(&h, NULL);
    }

    T_CASE("v2srv edge: the core keeps the limit of an account, not the edge");
    memset(&hl, 0, sizeof hl);
    held_start(&h, NULL, 72, 1);
    h.cfg.hooks.login = hold_login;
    h.cfg.hooks.ud = &hl;
    h_restart(&h);
    for (n = 0; n < 12; n++) {
        char ip[32];
        snprintf(ip, sizeof ip, "192.0.2.%d", n);
        (void)guess(&h, 1005, ip, PWG_LANE_NONE, 8);
    }
    T_EQ_INT(guess(&h, 1005, "10.0.1.1", PWG_LANE_NONE, 4), PWG_ACCOUNT);
    t[0] = h_client(&h, 1005, "pw", "COR2", V2_ROLE_PILOT, 1);
    run_for(&h, 1 * SEC);
    T_EQ_INT(hl.n, 1);
    answer_logins(&hl, V2SRV_LOGIN_OK);
    run_for(&h, 1 * SEC);
    T_EQ_INT(t[0]->online, 1);

    T_CASE("v2srv edge: the core is not asked about somebody who has left, nor while the edge has too much to do");
    not_the_first(&h, 1004, "10.0.7.7");
    client_ip = &one;
    t[0] = h_client(&h, 1004, "wrong", "COR3", V2_ROLE_PILOT, 1);
    run_for(&h, 200 * MS);
    t[1] = h_client(&h, 1004, "wrong", "COR4", V2_ROLE_PILOT, 1);
    run_for(&h, 200 * MS);
    client_ip = NULL;
    n = hl.total;
    T_EQ_INT(guard_waiting(&h), 1);
    cut(t[1]);
    run_for(&h, 12 * SEC);
    answer_logins(&hl, V2SRV_LOGIN_UNAVAILABLE); /* now it would be the turn of the other one */
    T_EQ_INT(guard_waiting(&h), 0);
    T_EQ_INT(hl.total, n);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((long long)st.login_busy, 0);
    v2c_stop(t[0]->c, sim_node_now(t[0]->n));
    jobgate_set_shed(h.v->gate, 1);
    t[2] = h_client(&h, 1006, "pw", "COR5", V2_ROLE_PILOT, 1);
    run_for(&h, 1 * SEC);
    T_EQ_INT(hl.total, n);
    T_EQ_INT((int)busy_retries(t[2]), 1);
    held_stop(&h, NULL);
}

/* ---- the lines about who came and who left ---- */

typedef struct {
    int came, left, other;
    char more[64];
} came_seen;

static void came_sink(void *ud, log_level lvl, const char *line)
{
    came_seen *c = ud;
    log_args a;
    (void)lvl;
    if (log_args_get(line, TE(server_v2_log_logged_in), &a)) {
        c->came += strcmp(a.a[2], "1004") == 0;
        c->other += strcmp(a.a[2], "1005") == 0;
    } else if (log_args_get(line, TE(server_v2_log_left), &a)) {
        c->left += strcmp(a.a[2], "1004") == 0;
    } else if (log_args_get(line, TE(server_v2_log_logged_in_more), &a)) {
        snprintf(c->more, sizeof c->more, "%.20s %.20s", a.a[0], a.a[1]);
    }
}

static void test_came_lines(void)
{
    h2 h;
    tcl *t = NULL;
    came_seen c;
    log_level was = log_get_level();
    int i;
    T_CASE("v2srv: logins of one account that never end do not fill the log, nor cost others their line");
    memset(&c, 0, sizeof c);
    h_init(&h, 73);
    log_set_sink(came_sink, &c);
    log_set_level(LOG_INFO);
    for (i = 0; i < 25; i++) {
        t = h_client(&h, 1004, "pw", "OVER", V2_ROLE_PILOT, 1);
        run_for(&h, 500 * MS);
        T_EQ_INT(t->online, 1);
        v2c_stop(t->c, sim_node_now(t->n));
        run_for(&h, 500 * MS);
    }
    T_EQ_INT(c.came, 20);
    T_EQ_INT(c.left, 20);
    t = h_client(&h, 1005, "pw", "OTHER", V2_ROLE_PILOT, 1);
    run_for(&h, 1 * SEC);
    T_EQ_INT(t->online, 1);
    T_EQ_INT(c.other, 1);
    T_EQ_STR(c.more, ""); /* the minute is not over */
    run_for(&h, 60 * SEC);
    T_EQ_STR(c.more, "1004 5");
    h_free(&h);
    log_set_sink(NULL, NULL);
    log_set_level(was);
}

static void test_session_limits(void)
{
    h2 h;
    tcl *a1, *a2, *a3, *b, *c;
    held_logins hl;
    v2srv_stats st;
    tp_addr nat = sim_addr4(10, 0, 9, 1, 0);
    uint64_t a1s;
    long long refused;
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
    T_EQ_INT(a3->failed, 0); /* its client tries again by itself, see below */
    v2srv_get_stats(h.v, &st);
    refused = (long long)st.refused_per_ip;
    T_ASSERT(refused == 1 || refused == 2); /* of 200 seeds half have it try again within the 2 s */
    v2c_stop(a3->c, sim_node_now(a3->n));
    b = h_client(&h, 1007, "pw", "OTHER1", V2_ROLE_PILOT, 1);
    run_for(&h, 2 * SEC);
    T_ASSERT(v2c_online(b->c));
    c = h_client(&h, 1008, "pw", "OTHER2", V2_ROLE_PILOT, 1);
    run_for(&h, 2 * SEC);
    T_ASSERT(!v2c_online(c->c));
    T_EQ_INT(c->fail_code, V2_EC_SERVER_FULL);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((long long)st.sessions, 3);
    T_EQ_INT((long long)st.refused_per_ip, refused);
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
    T_EQ_INT((long long)st.refused_per_ip, refused);
    T_EQ_INT((long long)st.refused_full, 1);
    /* a2 leaves: its address has room again, and the client that was refused
     * meanwhile finds it without anybody's help */
    v2c_stop(b->c, sim_node_now(b->n)); /* now only the address is full, not the server */
    run_for(&h, 2 * SEC);
    client_ip = &nat;
    a3 = h_client(&h, 1006, "pw", "NAT3", V2_ROLE_PILOT, 1);
    client_ip = NULL;
    run_for(&h, 10 * SEC);
    T_ASSERT(!v2c_online(a3->c) && a3->failed == 0);
    v2c_stop(a2->c, sim_node_now(a2->n));
    run_for(&h, 14 * SEC);
    T_ASSERT(v2c_online(a3->c));
    T_EQ_INT(a3->failed, 0);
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

    T_CASE("v2srv one account has its own number of sessions from an address, unless the operator gave one");
    for (i = 0; i < 2; i++) {
        int k, on = 0;
        h_init(&h, 19);
        h.cfg.max_per_account = i ? 0 : 3;
        h_restart(&h);
        client_ip = &nat;
        for (k = 0; k < 6; k++) {
            char label[16];
            snprintf(label, sizeof label, "ONE%d", k);
            (void)h_client(&h, 1004, "pw", label, V2_ROLE_PILOT, 1);
        }
        run_for(&h, 1 * SEC);
        b = h_client(&h, 1005, "pw", "FRIEND", V2_ROLE_PILOT, 1); /* somebody else there */
        client_ip = NULL;
        c = h_client(&h, 1004, "pw", "HOME", V2_ROLE_PILOT, 1); /* the same account from elsewhere */
        run_for(&h, 1 * SEC);
        for (k = 0; k < 6; k++)
            on += v2c_online(h.cl[k].c);
        T_EQ_INT(on, i ? 6 : 3);
        T_ASSERT(v2c_online(b->c) && v2c_online(c->c));
        v2srv_get_stats(h.v, &st);
        T_EQ_INT((long long)st.refused_per_account, i ? 0 : 3);
        for (k = 0; k < 6 && i == 0; k++)
            if (h.cl[k].failed)
                T_EQ_STR(h.cl[k].fail_text, T(server_v2_login_too_many_of_account));
        h_free(&h);
    }

    T_CASE("v2srv all /64s of one IPv6 /48 together have 16 times the sessions of an address");
    h_init(&h, 20);
    h.cfg.max_per_ip = 1;
    h_restart(&h);
    for (i = 0; i < 20; i++) {
        tp_addr six;
        char label[16];
        memset(&six, 0, sizeof six);
        six.family = 6;
        six.ip[0] = 0x20;
        six.ip[1] = 0x01;
        six.ip[5] = i == 19; /* the last one is somebody else's */
        six.ip[7] = (uint8_t)i;
        six.ip[15] = 1;
        client_ip = &six;
        snprintf(label, sizeof label, "SIX%d", (int)i);
        b = h_client(&h, 1004 + ((int)i % 3), "pw", label, V2_ROLE_PILOT, 1);
        client_ip = NULL;
        run_for(&h, 500 * MS);
        T_EQ_INT(v2c_online(b->c), i < 16 || i == 19);
        v2srv_get_stats(h.v, &st);
        T_EQ_INT((long long)st.refused_per_ip, i < 16 ? 0 : i == 19 ? 3 : i - 15);
        if (i >= 16 && i < 19)
            v2c_stop(b->c, sim_node_now(b->n)); /* it would try again */
    }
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

/* An account's rating is taken away on the website: its session is kicked.
 * The token it had says what the account might do before. */
static void test_killed_token(void)
{
    h2 h;
    tcl *a, *b, *x;
    v2c_resume old, tok, other;
    uint8_t priv[32];
    uint64_t as;
    int i;
    T_CASE("v2srv a killed session's tokens are good for nothing");
    h_init(&h, 19);
    memset(priv, 0x5b, sizeof priv);
    client_priv = priv; /* as good a thief as there is: with its transport key */
    a = h_client(&h, 1004, "pw", "DLH1", V2_ROLE_PILOT, 1);
    client_priv = NULL;
    b = h_client(&h, 1005, "pw", "DLH2", V2_ROLE_PILOT, 1);
    run_for(&h, 2 * SEC);
    T_EQ_INT(v2c_resume_get(a->c, sim_node_now(a->n), fake_unix(&h) / 1000, &old), 0);
    T_EQ_INT(v2c_resume_get(b->c, sim_node_now(b->n), fake_unix(&h) / 1000, &other), 0);
    run_for(&h, 70 * SEC); /* it has a newer one by now, and the older is still good */
    T_EQ_INT(v2c_resume_get(a->c, sim_node_now(a->n), fake_unix(&h) / 1000, &tok), 0);
    T_ASSERT(tok.len != old.len || memcmp(tok.token, old.token, tok.len) != 0);
    as = a->session;
    T_EQ_INT(v2srv_kick(h.v, as, "Account changed"), 0);
    client_priv = priv;
    for (i = 0; i < 4; i++) { /* at once, with either token, and later */
        client_resume = i % 2 ? &old : &tok;
        x = h_client(&h, 1004, "wrong", "DLH1", V2_ROLE_PILOT, 1);
        run_for(&h, i == 0 ? 100 * MS : 5 * SEC);
        T_ASSERT(!v2c_online(x->c));
        T_EQ_INT(x->resumed, 0);
        v2c_stop(x->c, sim_node_now(x->n));
    }
    T_EQ_INT(a->killed, 1);
    /* With the password it is a new session. */
    client_resume = &tok;
    x = h_client(&h, 1004, "pw", "DLH1", V2_ROLE_PILOT, 1);
    client_priv = NULL;
    run_for(&h, 5 * SEC);
    T_ASSERT(v2c_online(x->c));
    T_EQ_INT(x->resumed, 0);
    T_ASSERT(x->session != as);
    /* Everybody else's are as before. */
    b->n->out.down = b->n->in_down = 1;
    run_for(&h, 1 * SEC);
    client_resume = &other;
    x = h_client(&h, 1005, "pw", "DLH2", V2_ROLE_PILOT, 1);
    client_resume = NULL;
    run_for(&h, 3 * SEC);
    T_EQ_INT(x->resumed, 1);
    T_EQ_INT((long long)x->session, (long long)b->session);
    /* Remembered no longer than a token lasts. */
    T_ASSERT(v2srv_killed_at(h.v, 0) == as);
    run_for(&h, 300 * SEC);
    T_ASSERT(v2srv_killed_at(h.v, 0) == 0);
    h_free(&h);
}

/* ---- what a host keeps over its own restart (v2c_resume_get, v2c_resume_set) --------------- */

static void test_client_token(void)
{
    h2 h;
    tcl *a, *b;
    v2c *c;
    v2c_config cc;
    v2c_resume tok, bad;
    long long unix_now;
    T_CASE("client core: the resume token survives a restart of its host");
    h_init(&h, 41);
    a = h_client(&h, 1006, "pw", "RAW1", V2_ROLE_PILOT, 1);
    T_EQ_INT(v2c_resume_get(a->c, sim_node_now(a->n), 0, &tok), -1); /* none before the login */
    run_for(&h, 3 * SEC);
    T_EQ_INT(a->online, 1);
    T_ASSERT(a->tokens >= 1);
    unix_now = fake_unix(&h) / 1000;
    T_EQ_INT(v2c_resume_get(a->c, sim_node_now(a->n), unix_now, &tok), 0);
    T_ASSERT(tok.len >= 16 && tok.session == a->session);
    T_ASSERT(memcmp(tok.server.pub, h.key.pub, 32) == 0);
    T_ASSERT(tok.expires >= unix_now + 100 && tok.expires <= unix_now + 300);
    T_EQ_STR(tok.label, "RAW1");
    a->n->out.down = a->n->in_down = 1; /* it crashes: nothing more leaves it */
    run_for(&h, 5 * SEC);

    T_CASE("client core: refused tokens: expired, another account");
    unix_now = fake_unix(&h) / 1000;
    v2c_config_defaults(&cc);
    cc.servers[0].addr = h.saddr;
    memcpy(cc.servers[0].pub, h.key.pub, 32);
    cc.nservers = 1;
    cc.cid = 1006;
    cc.secret = "pw";
    cc.label = "RAW1";
    cc.random = sim_random_cb;
    cc.random_ud = &h.sm;
    c = v2c_new(&cc, h.sm.now);
    T_ASSERT(c != NULL);
    bad = tok;
    bad.expires = unix_now;
    T_EQ_INT(v2c_resume_set(c, &bad, unix_now), -1);
    bad = tok;
    bad.cid = 1007;
    T_EQ_INT(v2c_resume_set(c, &bad, unix_now), -1);
    v2c_free(c);

    T_CASE("client core: a new process resumes the same session");
    client_resume = &tok;
    b = h_client(&h, 1006, "pw", "RAW1", V2_ROLE_PILOT, 1);
    client_resume = NULL;
    run_for(&h, 3 * SEC);
    T_EQ_INT(b->online, 1);
    T_EQ_INT(b->resumed, 1);
    T_ASSERT(b->session == tok.session);
    T_CASE("client core: no token after a logoff");
    v2c_stop(b->c, sim_node_now(b->n));
    T_EQ_INT(v2c_resume_get(b->c, sim_node_now(b->n), unix_now, &bad), -1);
    h_free(&h);
}

/* A real server's network time is Unix time, years away from its clients' clocks. A new connection
 * has no estimate of it yet; a position stamped with the own clock then would be days old, and every
 * receiver's model would run it to its horizon, 20 nm ahead at 250 kt. */
static void test_client_time(void)
{
    h2 h;
    tcl *p;
    uint64_t t;
    uint32_t ms0;
    int i, worst = 0;
    T_CASE("client core: network time goes on over a server restart");
    h_init(&h, 43);
    h.sn->ep = NULL;
    v2srv_stop(h.v);
    h.cfg.net_epoch = 1;
    h_server(&h);
    p = h_client(&h, 1003, "pw", "EIN1", V2_ROLE_PILOT, 1);
    fly(p, 53.42, -6.27, 900.0, 128.0);
    run_for(&h, 5 * SEC);
    T_ASSERT(v2c_online(p->c) && v2c_time_valid(p->c));
    T_ASSERT(v2c_clock_of(p->c)->to_us / 1000000 > 1700000000LL);
    t = sim_node_now(p->n);
    ms0 = v2c_network_ms(p->c, t);
    for (i = 0; i < 20000; i++) { /* 20 s: down after 1 s, up again after 4 s */
        int off;
        if (i == 1000) {
            h.sn->ep = NULL;
            v2srv_stop(h.v);
            h.v = NULL;
        } else if (i == 4000) {
            h_server(&h);
        }
        run_for(&h, 1 * MS);
        off = (int32_t)(v2c_network_ms(p->c, sim_node_now(p->n)) - ms0 - (uint32_t)((sim_node_now(p->n) - t) / 1000u));
        off = off < 0 ? -off : off;
        worst = off > worst ? off : worst;
    }
    T_EQ_INT(p->online, 2);
    T_ASSERT(worst < 100);
    h_free(&h);
}

static const char *update_notice(void *ctx, text_lang lang)
{
    (void)lang;
    (void)ctx;
    return "Administrators: openfsd v9.9.9 is available";
}

static void test_admin_notice(void)
{
    h2 h;
    tcl *p, *sup;
    T_CASE("v2srv update notice: administrators only, after the MOTD");
    h_init(&h, 42);
    h.sn->ep = NULL;
    v2srv_stop(h.v);
    h.cfg.admin_notice = update_notice;
    h_server(&h);
    p = h_client(&h, 1003, "pw", "EIN1", V2_ROLE_PILOT, 1);
    sup = h_client(&h, 1000, "pw", "SUP_X", V2_ROLE_ATC, 11);
    run_for(&h, 3 * SEC);
    T_ASSERT(v2c_online(p->c) && v2c_online(sup->c));
    T_EQ_STR(p->notices, TE(server_v2_greeting) "|");
    T_EQ_STR(sup->notices, TE(server_v2_greeting) "|Administrators: openfsd v9.9.9 is available|");
    h_free(&h);
}

/* The language that the server writes to t in: that of a refusal. */
static text_lang spoken_to(h2 *h, tcl *t)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_SECTOR_RELEASE); /* a pilot has none */
    m.u.sector_release.sector = slice_cstr("EIDW_TWR");
    t->error_text[0] = '\0';
    T_EQ_INT(v2c_send(t->c, &m), 0);
    v2_msg_init(&m, V2_MSG_SECTOR_CLAIM);
    m.u.sector_claim.sector = slice_cstr("EIDW_TWR");
    T_EQ_INT(v2c_send(t->c, &m), 0);
    run_for(h, SEC);
    if (strcmp(t->error_text, TL(TEXT_ENGLISH, server_v2_error_controllers_only)) == 0)
        return TEXT_ENGLISH;
    T_EQ_STR(t->error_text, TL(TEXT_LANGS - 1, server_v2_error_controllers_only));
    return TEXT_LANGS - 1;
}

static tcl *reader(h2 *h, int cid, const char *pw, const char *label, const char *tag, int chosen)
{
    tcl *t;
    client_language = tag;
    client_chose_language = chosen;
    t = h_client(h, cid, pw, label, V2_ROLE_PILOT, 1);
    client_language = NULL;
    client_chose_language = 0;
    return t;
}

/* The last language there is stands for the one that is not English (make
 * PSEUDO=1; with English alone, these are the same). */
static void test_language_choice(void)
{
    const char *other = text_langs[TEXT_LANGS - 1].tag;
    const text_lang o = TEXT_LANGS - 1;
    h2 h;
    tcl *none, *computer, *chosen, *account, *over, *unknown, *bad, *old;
    v2c_resume tok;
    T_CASE("v2srv: the language of the program, the account, the computer");
    h_init(&h, 21);
    none = reader(&h, 1004, "pw", "EIN1", NULL, 0);
    computer = reader(&h, 1005, "pw", "EIN2", other, 0);
    chosen = reader(&h, 1006, "pw", "EIN3", other, 1);
    account = reader(&h, 1777, "pw", "EIN4", "en", 0); /* the account has the other one */
    over = reader(&h, 1777, "pw", "EIN5", "en", 1);
    unknown = reader(&h, 1777, "pw", "EIN6", "xx", 1); /* chosen, but the server has no such language */
    bad = reader(&h, 1004, "no", "EIN7", other, 0);
    client_caps = V2C_CAPS & ~(uint64_t)V2_CAP_LANGUAGE;
    old = h_client(&h, 1777, "pw", "EIN8", V2_ROLE_PILOT, 1);
    client_caps = V2C_CAPS;
    run_for(&h, 3 * SEC);
    T_EQ_INT(spoken_to(&h, none), TEXT_ENGLISH);
    T_EQ_INT(spoken_to(&h, computer), o);
    T_EQ_INT(spoken_to(&h, chosen), o);
    T_EQ_INT(spoken_to(&h, account), o);
    T_EQ_INT(spoken_to(&h, over), TEXT_ENGLISH);
    T_EQ_INT(spoken_to(&h, unknown), o);
    T_EQ_INT(spoken_to(&h, old), o);
    /* said before the login: its refusal is in it */
    T_EQ_INT(bad->fail_code, V2_EC_AUTH_FAILED);
    T_EQ_STR(bad->fail_text, TL(o, server_v2_login_bad_credentials));

    T_CASE("v2srv: a client is told the language of the account");
    T_EQ_INT(none->languages, 1);
    T_EQ_STR(v2c_account_language(none->c), "");
    T_EQ_INT(account->languages, 1);
    T_EQ_STR(v2c_account_language(account->c), other);
    T_EQ_INT(old->languages, 0);
    T_ASSERT(v2c_account_language(old->c) == NULL);
    T_ASSERT(v2c_account_language(bad->c) == NULL);

    T_CASE("v2srv: another language while online, from the website and from the program");
    v2srv_account_language(h.v, 1777, "en");
    run_for(&h, SEC);
    T_EQ_INT(account->languages, 2);
    T_EQ_STR(v2c_account_language(account->c), "en");
    T_EQ_INT(none->languages, 1); /* another account */
    T_EQ_INT(spoken_to(&h, account), TEXT_ENGLISH);
    T_EQ_INT(spoken_to(&h, over), TEXT_ENGLISH);
    v2srv_account_language(h.v, 1777, other);
    run_for(&h, SEC);
    T_EQ_INT(spoken_to(&h, account), o);
    T_EQ_INT(spoken_to(&h, over), TEXT_ENGLISH); /* the program's comes first */
    v2c_set_language(over->c, "en", 0);          /* it is Automatic again */
    T_EQ_INT(spoken_to(&h, over), o);
    v2c_set_language(none->c, other, 1);
    T_EQ_INT(spoken_to(&h, none), o);
    v2srv_account_language(h.v, 1777, "");
    run_for(&h, SEC);
    T_EQ_STR(v2c_account_language(account->c), "");
    T_EQ_INT(spoken_to(&h, account), TEXT_ENGLISH);

    T_CASE("v2srv: the language stays after a new connection, here and on a server that has not read the account");
    v2srv_account_language(h.v, 1777, other);
    run_for(&h, SEC);
    account->n->out.down = account->n->in_down = 1;
    run_for(&h, 5 * SEC);
    account->n->out.down = account->n->in_down = 0;
    run_for(&h, 4 * SEC);
    T_ASSERT(v2c_online(account->c));
    T_EQ_INT(account->resumed, 1);
    T_EQ_INT(spoken_to(&h, account), o);
    /* The session's own copy goes, so the token makes a new one, as another
     * edge would. */
    T_EQ_INT(v2c_resume_get(account->c, sim_node_now(account->n), fake_unix(&h) / 1000, &tok), 0);
    h_restart(&h);
    run_for(&h, 40 * SEC);
    T_ASSERT(v2c_online(account->c));
    T_EQ_INT(account->resumed, 2);
    T_EQ_INT(spoken_to(&h, account), o);
    T_EQ_INT(spoken_to(&h, chosen), o);
    h_free(&h);
}

static const char *motd_text(void *ctx) { return *(const char **)ctx; }

static void test_motd_blank_lines(void)
{
    static const char *const CASES[][2] = {
        {"\nWelcome\n\n \t\n  Second line\n\n\n", "Welcome|  Second line|"},
        {"Welcome\r\n\r\nSecond line\r\n", "Welcome|Second line|"},
        {"\n \r\n\n", TE(server_v2_greeting) "|"}, /* nothing but blank lines: as if none is set */
        {"", TE(server_v2_greeting) "|"},
    };
    size_t i;
    T_CASE("v2srv MOTD: blank lines are not sent");
    for (i = 0; i < sizeof CASES / sizeof CASES[0]; i++) {
        h2 h;
        tcl *p;
        const char *text = CASES[i][0];
        h_init(&h, 43);
        h.sn->ep = NULL;
        v2srv_stop(h.v);
        h.cfg.motd = motd_text;
        h.cfg.motd_ctx = &text;
        h_server(&h);
        p = h_client(&h, 1003, "pw", "EIN1", V2_ROLE_PILOT, 1);
        run_for(&h, 3 * SEC);
        T_ASSERT(v2c_online(p->c));
        T_EQ_STR(p->notices, CASES[i][1]);
        h_free(&h);
    }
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

/* The same after a restart: the list is in the store. */
/* The rows that a server keeps of killed sessions and changed accounts (killed.c): |one|other| */
static void add_row(void *ctx, const char *key, const char *value)
{
    char *all = ctx;
    size_t n = strlen(all);
    (void)key;
    if (value[0] && n + strlen(value) + 3u < 512u)
        snprintf(all + n, 512u - n, "%s%s|", n ? "" : "|", value);
}

static void clear_rows(store *db)
{
    char key[32];
    unsigned i;
    for (i = 0; i < V2S_KILLED_ROWS; i++) {
        if (i == 0)
            snprintf(key, sizeof key, "v2.killed.1");
        else
            snprintf(key, sizeof key, "v2.killed.1.%u", i);
        T_EQ_INT(store_config_set(db, key, ""), 0);
    }
}

static void test_killed_restart(void)
{
    h2 h;
    tcl *a, *b;
    v2c_resume tok, other;
    uint8_t priv[32], priv2[32];
    uint64_t as, bs;
    char row[512];
    int i;
    T_CASE("v2srv a killed session's tokens are good for nothing after a restart either");
    h_init(&h, 23);
    memset(priv, 0x5b, sizeof priv);
    memset(priv2, 0x5c, sizeof priv2);
    client_priv = priv;
    a = h_client(&h, 1004, "pw", "DLH1", V2_ROLE_PILOT, 1);
    client_priv = priv2;
    b = h_client(&h, 1005, "pw", "DLH2", V2_ROLE_PILOT, 1);
    client_priv = NULL;
    run_for(&h, 2 * SEC);
    T_EQ_INT(v2c_resume_get(a->c, sim_node_now(a->n), fake_unix(&h) / 1000, &tok), 0);
    T_EQ_INT(v2c_resume_get(b->c, sim_node_now(b->n), fake_unix(&h) / 1000, &other), 0);
    as = a->session;
    bs = b->session;
    T_EQ_INT(v2srv_kick(h.v, as, "Account changed"), 0);
    for (i = 0; i < 2; i++) {
        tcl *x;
        h.sn->ep = NULL;
        v2srv_stop(h.v);
        h_server(&h);
        T_ASSERT(v2srv_killed_at(h.v, 0) == as);
        T_ASSERT(v2srv_killed_at(h.v, 1) == 0);
        client_priv = priv;
        client_resume = &tok;
        x = h_client(&h, 1004, "wrong", "DLH1", V2_ROLE_PILOT, 1);
        client_priv = NULL;
        client_resume = NULL;
        run_for(&h, 5 * SEC);
        T_ASSERT(!v2c_online(x->c));
        T_EQ_INT(x->resumed, 0);
        v2c_stop(x->c, sim_node_now(x->n));
        T_ASSERT(v2c_online(b->c)); /* everybody else is back */
        T_EQ_INT((long long)b->session, (long long)bs);
    }
    /* Nothing that has expired comes back, and neither does what nobody can read. */
    T_EQ_INT(store_config_set(h.db, "v2.killed.7", "1f:1,,:,zz:5,2f:99999999999,3f,:7,2f:99999999999"), 0);
    h.unix_ms += 3600 * 1000;
    h.sn->ep = NULL;
    v2srv_stop(h.v);
    h_server(&h);
    T_ASSERT(v2srv_killed_at(h.v, 0) == 0x2f);
    T_ASSERT(v2srv_killed_at(h.v, 1) == 0);
    v2srv_session_killed(h.v, 0xabcdef0123456789ull); /* the next one takes the old ones' place in the store */
    row[0] = '\0';
    T_EQ_INT(store_config_prefix(h.db, "v2.killed.1", add_row, row), 0);
    T_ASSERT(strstr(row, "|2f:99999999999|") != NULL && strstr(row, "|abcdef0123456789:18000") != NULL);
    h_free(&h);
}

/* ---- an account that is changed ------------------------------------------------------------- */

/* As app/auth.h: the account in the store says what it may do, and which epoch it has. */
static struct {
    h2 *h;
    int meanwhile;               /* its password is changed right after this one's login was read */
} acct;

static void change_account(h2 *h, int cid, int rating, int why)
{
    store_user u;
    T_EQ_INT(store_user_get(h->db, cid, &u), 0);
    u.token_epoch++;
    u.network_rating = rating;
    T_EQ_INT(store_user_update(h->db, &u), 0);
    v2srv_account_changed(h->v, cid, (uint32_t)u.token_epoch, why);
}

static void store_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    store_user u;
    (void)ctx;
    memset(out, 0, sizeof *out);
    if (len != 2 || memcmp(secret, "pw", 2) != 0 || store_user_get(acct.h->db, cid, &u) != 0)
        return;
    out->ok = 1;
    out->max_rating = u.network_rating;
    out->epoch = (unsigned)u.token_epoch;
    if (acct.meanwhile == cid) {
        acct.meanwhile = 0;
        change_account(acct.h, cid, u.network_rating, V2SRV_ACCOUNT_PASSWORD);
    }
}

static void acct_init(h2 *h, uint64_t seed)
{
    h_init(h, seed);
    acct.h = h;
    acct.meanwhile = 0;
    h->cfg.auth = store_auth;
    h_restart(h);
}

/* Somebody comes with this token, and a password. */
static tcl *with_token(h2 *h, int cid, const char *pw, const char *label, const v2c_resume *tok)
{
    tcl *t;
    client_resume = tok;
    t = h_client(h, cid, pw, label, V2_ROLE_PILOT, 1);
    client_resume = NULL;
    run_for(h, 3 * SEC);
    return t;
}

static void token_of(h2 *h, tcl *t, v2c_resume *tok)
{
    T_EQ_INT(v2c_resume_get(t->c, sim_node_now(t->n), fake_unix(h) / 1000, tok), 0);
}

static void refused_token(h2 *h, int cid, const char *label, const v2c_resume *tok)
{
    tcl *x = with_token(h, cid, "no", label, tok);
    T_EQ_INT(x->online, 0);
    T_EQ_INT(x->fail_code, V2_EC_AUTH_FAILED); /* the token first, then the password */
}

static void test_account(void)
{
    static const struct { int cid, rating, why; } CHANGE[] = {
        {1004, 5, V2SRV_ACCOUNT_PASSWORD}, {1005, 0, V2SRV_ACCOUNT_CHANGED}, {1006, 5, V2SRV_ACCOUNT_DELETED}};
    h2 h;
    tcl *on[3], *left[3], *other, *gone, *x;
    v2c_resume ton[3], tleft[3], tnew, tgone;
    buf list;
    char label[16];
    int i, round;

    T_CASE("v2srv an account is changed: who is online with it goes, and learns why");
    acct_init(&h, 61);
    for (i = 0; i < 3; i++) {
        snprintf(label, sizeof label, "ON%d", i);
        on[i] = h_client(&h, CHANGE[i].cid, "pw", label, V2_ROLE_PILOT, 1);
        snprintf(label, sizeof label, "LEFT%d", i);
        left[i] = h_client(&h, CHANGE[i].cid, "pw", label, V2_ROLE_PILOT, 1);
    }
    other = h_client(&h, 1007, "pw", "OTHER", V2_ROLE_PILOT, 1);
    run_for(&h, 2 * SEC);
    for (i = 0; i < 3; i++) {
        token_of(&h, on[i], &ton[i]);
        token_of(&h, left[i], &tleft[i]);
        v2c_stop(left[i]->c, sim_node_now(left[i]->n));
    }
    run_for(&h, 1 * SEC);
    for (i = 0; i < 3; i++)
        change_account(&h, CHANGE[i].cid, CHANGE[i].rating, CHANGE[i].why);
    run_for(&h, 1 * SEC);
    for (i = 0; i < 3; i++) {
        T_EQ_INT(on[i]->killed, 1);
        T_EQ_STR(on[i]->kill_why, text_get(TEXT_ENGLISH, v2srv_account_text(CHANGE[i].why)));
        T_EQ_INT(left[i]->killed, 0);
    }
    T_ASSERT(strcmp(on[0]->kill_why, on[1]->kill_why) != 0 && strcmp(on[1]->kill_why, on[2]->kill_why) != 0);
    T_ASSERT(v2c_online(other->c));
    gone = h_client(&h, 1008, "pw", "GONE", V2_ROLE_PILOT, 1); /* nobody is online with this one */
    run_for(&h, 2 * SEC);
    token_of(&h, gone, &tgone);
    v2c_stop(gone->c, sim_node_now(gone->n));
    run_for(&h, 1 * SEC);
    change_account(&h, 1008, 5, V2SRV_ACCOUNT_PASSWORD);
    h_restart(&h);
    refused_token(&h, 1008, "GONE", &tgone);

    T_CASE("v2srv an account is changed: no token from before counts, a new one does, also after a restart and a move");
    x = h_client(&h, 1004, "pw", "NEW", V2_ROLE_PILOT, 1);
    run_for(&h, 2 * SEC);
    T_EQ_INT(x->online, 1);
    token_of(&h, x, &tnew);
    x->n->out.down = x->n->in_down = 1; /* it crashes */
    buf_init(&list, 65536);
    for (round = 0; round < 3; round++) {
        for (i = 0; i < 3; i++) {
            refused_token(&h, CHANGE[i].cid, "TKN", &ton[i]);
            refused_token(&h, CHANGE[i].cid, "TKL", &tleft[i]);
        }
        if (round == 0) { /* what is in the store */
            h_restart(&h);
        } else if (round == 1) { /* what the server before says: nothing is in the store */
            v2srv_killed_list(h.v, &list, 65536);
            clear_rows(h.db);
            h_restart(&h);
            T_EQ_INT((long long)h.v->naccounts, 0);
            v2srv_open(h.v, buf_slice(&list));
            T_EQ_INT((long long)h.v->naccounts, 4);
        }
    }
    buf_free(&list);
    run_for(&h, 1 * SEC);
    T_ASSERT(v2c_online(other->c)); /* came back by itself, each time with its token */
    T_EQ_INT(other->resumed, 3);
    x = with_token(&h, 1004, "no", "NEW", &tnew);
    T_EQ_INT(x->online, 1);
    T_EQ_INT(x->resumed, 1);
    h_free(&h);
}

static void test_account_login(void)
{
    h2 h;
    tcl *a, *b, *c;
    held_logins hl;
    v2srv_login_res r;
    v2srv_account got;
    store_user u;
    uint32_t was;
    int i;

    T_CASE("v2srv an account is changed while its login is checked: it does not count, and the client asks again");
    acct_init(&h, 62);
    acct.meanwhile = 1004;
    a = h_client(&h, 1004, "pw", "MW1", V2_ROLE_PILOT, 1);
    b = h_client(&h, 1005, "pw", "MW2", V2_ROLE_PILOT, 1);
    for (i = 0; i < 100 && acct.meanwhile != 0; i++)
        run_for(&h, 10 * MS);
    run_for(&h, 100 * MS);
    T_EQ_INT(a->online, 0);
    T_EQ_INT(a->failed, 0);
    run_for(&h, 10 * SEC);
    T_EQ_INT(a->online, 1); /* the test's password is still right */
    T_EQ_INT(b->online, 1);
    T_EQ_INT(store_user_get(h.db, 1004, &u), 0);
    T_EQ_INT((long long)v2s_find(h.v, a->session)->epoch, u.token_epoch);
    h_free(&h);

    T_CASE("v2srv the same on an edge, where the core has said yes just before");
    acct_init(&h, 63);
    memset(&hl, 0, sizeof hl);
    h.cfg.hooks.ud = &hl;
    h.cfg.hooks.login = hold_login;
    h_restart(&h);
    T_EQ_INT(store_user_get(h.db, 1004, &u), 0);
    was = (uint32_t)u.token_epoch;
    v2srv_account_changed(h.v, 1004, was + 1u, V2SRV_ACCOUNT_CHANGED); /* its own store's: not the network's */
    T_EQ_INT(v2srv_account_at(h.v, 0, &got), 0);
    a = h_client(&h, 1004, "pw", "MW1", V2_ROLE_PILOT, 1);
    b = h_client(&h, 1005, "pw", "MW2", V2_ROLE_PILOT, 1);
    c = h_client(&h, 1006, "pw", "MW3", V2_ROLE_PILOT, 1);
    run_for(&h, 1 * SEC);
    T_EQ_INT(hl.n, 3);
    memset(&got, 0, sizeof got);
    got.epoch = was + 1u;
    got.why = V2SRV_ACCOUNT_CHANGED;
    got.until = fake_unix(&h) / 1000 + 1000;
    for (got.cid = 1004; got.cid <= 1006; got.cid++)
        v2srv_account_told(h.v, &got);
    memset(&r, 0, sizeof r);
    r.result = V2SRV_LOGIN_OK;
    r.max_rating = 5;
    for (i = 0; i < 3; i++) { /* read before the change; after it; by a core that does not say */
        r.has_epoch = i < 2;
        r.epoch = i == 0 ? was : was + 1u;
        hl.done[i](hl.ctx[i], &r);
    }
    hl.n = 0;
    run_for(&h, 200 * MS);
    T_EQ_INT(a->online + a->failed, 0);
    T_EQ_INT(b->online, 1);
    T_EQ_INT(c->online, 1);
    for (i = 0; i < 100 && hl.n == 0; i++)
        run_for(&h, 100 * MS);
    T_EQ_INT(hl.n, 1); /* a's client asks again, and the core says what is the case now */
    answer_logins(&hl, V2SRV_LOGIN_BAD);
    run_for(&h, 1 * SEC);
    T_EQ_INT(a->fail_code, V2_EC_AUTH_FAILED);

    T_CASE("v2srv on an edge: what the core says of a login counts");
    {
        static const struct { int result, rating, code; } SAYS[] = {
            {V2SRV_LOGIN_BANNED, 5, V2_EC_SUSPENDED}, {V2SRV_LOGIN_OK, 0, V2_EC_SUSPENDED},
            {V2SRV_LOGIN_OK, 1, V2_EC_RATING_TOO_HIGH}, {V2SRV_LOGIN_BAD, 5, V2_EC_AUTH_FAILED}};
        for (i = 0; i < 4; i++) {
            a = h_client(&h, 1007, "pw", "SAY", V2_ROLE_ATC, 4);
            run_for(&h, 1 * SEC);
            T_EQ_INT(hl.n, 1);
            r.result = SAYS[i].result;
            r.max_rating = SAYS[i].rating;
            hl.n = 0;
            hl.done[0](hl.ctx[0], &r);
            run_for(&h, 1 * SEC);
            T_EQ_INT(a->online, 0);
            T_EQ_INT(a->fail_code, SAYS[i].code);
        }
    }
    h_free(&h);
}

/* What the rest of the network is told. */
static struct { int accounts, killed; v2srv_account last; } net_told;

static void told_account(void *ud, const v2srv_account *a)
{
    (void)ud;
    net_told.accounts++;
    net_told.last = *a;
}

static void told_killed(void *ud, uint64_t id)
{
    (void)ud;
    (void)id;
    net_told.killed++;
}

/* A store like a group's, which takes no value of 8192 bytes (cluster/rsm.c). */
static struct {
    const store_ops *real;
    store_ops mine;
    int writes, broken;
} group_like;

static int config_set_group(store *s, const char *key, const char *value)
{
    group_like.writes++;
    if (group_like.broken || strlen(value) >= 8192u)
        return -1;
    return group_like.real->config_set(s, key, value);
}

static void count_row(void *ctx, const char *key, const char *value)
{
    int *n = ctx;
    (void)key;
    *n += value[0] != '\0';
}

static void test_account_many(void)
{
    enum { FIRST = 20000, MANY = 1500 };
    h2 h;
    int i, n, old, killed;
    T_CASE("v2srv many accounts that were changed in a day: all of them are kept, also in a group's store");
    acct_init(&h, 66);
    group_like.real = h.db->ops;
    group_like.mine = *h.db->ops;
    group_like.mine.config_set = config_set_group;
    group_like.writes = group_like.broken = 0;
    h.db->ops = &group_like.mine;
    for (i = 0; i < MANY; i++) {
        h.unix_ms += 100;
        v2srv_account_changed(h.v, FIRST + i, 7, V2SRV_ACCOUNT_CHANGED);
        if (i % 3 == 0)
            v2srv_session_killed(h.v, 0x1000100000000u + (uint64_t)i * 0x9E3779B97u);
    }
    run_for(&h, 1 * SEC);
    n = 0;
    T_EQ_INT(store_config_prefix(h.db, "v2.killed.", count_row, &n), 0);
    T_EQ_INT(n, V2S_KILLED_ROWS);
    h_restart(&h);
    for (i = old = killed = 0; i < MANY; i++) {
        old += v2srv_login_old(h.v, FIRST + i, 6);
        killed += i % 3 == 0 && v2s_was_killed(h.v, 0x1000100000000u + (uint64_t)i * 0x9E3779B97u);
    }
    T_EQ_INT(old, MANY);
    T_EQ_INT(killed, MANY / 3);

    for (i = 1; i < MANY; i++)
        if (h.v->accounts[i].until < h.v->accounts[i - 1].until)
            break;
    T_EQ_INT(i, MANY); /* the oldest first, whatever row they were in */

    T_CASE("v2srv one more change is one row more to write, and nothing new is none");
    group_like.writes = 0;
    v2srv_account_changed(h.v, FIRST, 8, V2SRV_ACCOUNT_CHANGED);
    run_for(&h, 1 * SEC);
    T_EQ_INT(group_like.writes, 1);
    v2srv_account_changed(h.v, FIRST, 8, V2SRV_ACCOUNT_CHANGED);
    v2s_killed_save(h.v);
    run_for(&h, 1 * SEC);
    T_EQ_INT(group_like.writes, 1);

    T_CASE("v2srv what could not be written is tried again");
    group_like.broken = 1;
    v2srv_account_changed(h.v, FIRST, 9, V2SRV_ACCOUNT_CHANGED);
    run_for(&h, 1 * SEC);
    T_EQ_INT(group_like.writes, 2);
    group_like.broken = 0;
    run_for(&h, 7 * SEC);
    T_EQ_INT(group_like.writes, 3);
    h_restart(&h);
    T_ASSERT(v2srv_login_old(h.v, FIRST, 8));

    T_CASE("v2srv more of them in one row than it has room for: the newest are kept");
    for (i = 1; i <= 400; i++)
        v2srv_account_changed(h.v, 32 * i, 7, V2SRV_ACCOUNT_CHANGED);
    run_for(&h, 1 * SEC);
    h_restart(&h);
    T_ASSERT(!v2srv_login_old(h.v, 32, 6) && v2srv_login_old(h.v, 32 * 400, 6) && v2srv_login_old(h.v, 32 * 320, 6));

    T_CASE("v2srv and the rows are empty again when nothing of them counts any more");
    h.unix_ms += 2 * 86400 * 1000LL;
    run_for(&h, 2 * SEC);
    v2srv_account_changed(h.v, FIRST, 10, V2SRV_ACCOUNT_CHANGED);
    run_for(&h, 1 * SEC);
    n = 0;
    T_EQ_INT(store_config_prefix(h.db, "v2.killed.", count_row, &n), 0);
    T_EQ_INT(n, 1);
    h.db->ops = group_like.real;
    h_free(&h);
}

static void test_account_rows(void)
{
    h2 h;
    tcl *a, *b, *c, *x;
    v2c_resume ta;
    v2srv_account e;
    store_user u;
    uint8_t pub[32];
    uint32_t epoch, before;
    char row[256];
    int i;

    T_CASE("v2srv another member of the group ends sessions and changes accounts: that counts here too");
    acct_init(&h, 64);
    h.cfg.hooks.account = told_account;
    h.cfg.hooks.killed = told_killed;
    h_restart(&h);
    a = h_client(&h, 1004, "pw", "GRP1", V2_ROLE_PILOT, 1);
    b = h_client(&h, 1005, "pw", "GRP2", V2_ROLE_PILOT, 1);
    c = h_client(&h, 1006, "pw", "GRP3", V2_ROLE_PILOT, 1);
    run_for(&h, 2 * SEC);
    token_of(&h, a, &ta);
    T_EQ_INT(store_user_get(h.db, 1004, &u), 0);
    memset(&net_told, 0, sizeof net_told);
    snprintf(row, sizeof row, "@1004/%x/2:%lld,%llx:%lld,@,@1006,@1006/1:9,@0/1/1:99999999999,@1006/zz/1:99999999999,"
             "@1006/123456789/1:99999999999,@1006/%x/1:5", (unsigned)u.token_epoch + 1u, fake_unix(&h) / 1000 + 500,
             (unsigned long long)b->session, fake_unix(&h) / 1000 + 100, 7u);
    T_EQ_INT(store_config_set(h.db, "v2.killed.9", row), 0);
    run_for(&h, 1 * SEC);
    T_ASSERT(v2c_online(a->c)); /* nobody said that it changed */
    v2srv_config_changed(h.v, "sweatbox.x");
    run_for(&h, 1 * SEC);
    T_ASSERT(v2c_online(a->c));
    for (i = 0; i < 2; i++) { /* the second time nothing is new */
        v2srv_config_changed(h.v, i ? NULL : V2SRV_KILLED_ROWS);
        run_for(&h, 1 * SEC);
        T_EQ_INT(net_told.accounts, 1);
        T_EQ_INT(net_told.killed, 2); /* b's, and a's own */
    }
    T_EQ_INT(net_told.last.cid, 1004);
    T_EQ_INT(a->killed, 1);
    T_EQ_STR(a->kill_why, text_get(TEXT_ENGLISH, v2srv_account_text(V2SRV_ACCOUNT_PASSWORD)));
    T_ASSERT(!v2c_online(b->c));
    T_ASSERT(v2c_online(c->c));
    refused_token(&h, 1004, "GRP1", &ta);

    T_CASE("v2srv of two changes to an account the later one counts, in whatever order they are heard of");
    T_EQ_INT(store_user_get(h.db, 1007, &u), 0);
    epoch = (uint32_t)u.token_epoch;
    memset(&e, 0, sizeof e);
    e.cid = 1007;
    e.why = V2SRV_ACCOUNT_CHANGED;
    e.until = fake_unix(&h) / 1000 + 500;
    e.epoch = epoch + 2u;
    v2srv_account_told(h.v, &e);
    e.epoch = epoch + 1u;
    e.until += 100;
    v2srv_account_told(h.v, &e);
    T_ASSERT(v2srv_login_old(h.v, 1007, epoch + 1u) && !v2srv_login_old(h.v, 1007, epoch + 2u));
    e.epoch = epoch + 3u;
    e.until -= 300; /* a clock that is slow */
    v2srv_account_told(h.v, &e);
    T_ASSERT(v2srv_login_old(h.v, 1007, epoch + 2u) && !v2srv_login_old(h.v, 1007, epoch + 3u));
    T_ASSERT(!v2srv_login_old(h.v, 1007, epoch + 4u) && !v2s_account_old(h.v, 1007, epoch + 4u)); /* a change not heard of yet */
    e.epoch = epoch ^ 0x40000000u; /* deleted, and imported again under the same CID */
    v2srv_account_told(h.v, &e);
    T_ASSERT(!v2s_account_old(h.v, 1007, epoch + 3u));
    e.until += 1000;
    v2srv_account_told(h.v, &e);
    T_ASSERT(v2s_account_old(h.v, 1007, epoch + 3u) && !v2s_account_old(h.v, 1007, e.epoch));

    T_CASE("v2srv a token of a server of an older release: good until the account is changed");
    x = h_client(&h, 1008, "pw", "OLDR", V2_ROLE_PILOT, 1);
    run_for(&h, 1 * SEC);
    T_EQ_INT(x->online, 1);
    v2s_find(h.v, x->session)->epoch = 0x9e3779b9u; /* as random as that server's */
    run_for(&h, 70 * SEC); /* a new token */
    token_of(&h, x, &ta);
    x->n->out.down = x->n->in_down = 1;
    run_for(&h, 1 * SEC);
    x = with_token(&h, 1008, "no", "OLDR", &ta);
    T_EQ_INT(x->resumed, 1);
    run_for(&h, 70 * SEC);
    token_of(&h, x, &ta);
    change_account(&h, 1008, 5, V2SRV_ACCOUNT_PASSWORD);
    run_for(&h, 1 * SEC);
    T_EQ_INT(x->killed, 1);
    refused_token(&h, 1008, "OLDR", &ta);

    T_CASE("v2srv a device key that a session from before the change registers is refused");
    memset(pub, 9, sizeof pub);
    T_EQ_INT(store_user_get(h.db, 1009, &u), 0);
    before = (uint32_t)u.token_epoch;
    T_EQ_INT(v2srv_devkey_store_of(h.db, 1009, &before, pub, "pc", 100), V2_EC_OK);
    u.token_epoch++;
    T_EQ_INT(store_user_update(h.db, &u), 0);
    T_EQ_INT(v2srv_devkey_store_of(h.db, 1009, &before, pub, "pc", 100), V2_EC_AUTH_FAILED);
    epoch = before + 1u;
    T_EQ_INT(v2srv_devkey_store_of(h.db, 1009, &epoch, pub, "pc", 100), V2_EC_OK);
    T_EQ_INT(v2srv_devkey_store_of(h.db, 1009, NULL, pub, "pc", 100), V2_EC_OK); /* an edge that does not say */

    T_CASE("v2srv accounts that were changed: how many are remembered, and how long");
    for (i = 0; i < 3000; i++)
        v2srv_account_changed(h.v, 5000 + i, 7, V2SRV_ACCOUNT_CHANGED);
    T_ASSERT(v2srv_login_old(h.v, 5000, 6)); /* tokens could still be good: every one is kept */
    T_ASSERT(h.v->naccounts >= 3000);
    h.unix_ms += 3600 * 1000;
    for (i = 0; i < 2000; i++)
        v2srv_account_changed(h.v, 9000 + i, 7, V2SRV_ACCOUNT_CHANGED);
    T_ASSERT(!v2srv_login_old(h.v, 5000, 6)); /* the oldest go */
    T_ASSERT(v2srv_login_old(h.v, 9000, 6) && v2srv_login_old(h.v, 10999, 6));
    T_ASSERT(h.v->naccounts <= 2100);
    {
        buf few;
        buf_init(&few, 4096);
        v2srv_killed_list(h.v, &few, 1000); /* the newest that fit */
        T_ASSERT(few.len <= 1000 && few.len > 200);
        buf_putc(&few, '\0');
        T_ASSERT(strstr(few.p, "@10999/7/1:") != NULL && strstr(few.p, "@9000/") == NULL);
        buf_free(&few);
    }
    run_for(&h, 3 * SEC);
    h.unix_ms += 90000 * 1000ll;
    run_for(&h, 30 * SEC);
    T_EQ_INT((long long)h.v->naccounts, 0);
    h_free(&h);
}

/* The store as it is, but for who is banned: it does not say. */
static store_ops mute_ops;
static int mute_ban_find(store *s, const char *kind, const char *target, long long now, store_ban *out)
{
    (void)s;
    (void)kind;
    (void)target;
    (void)now;
    (void)out;
    return -1;
}

static void test_bans(void)
{
    h2 h;
    tcl *a, *b, *c;
    store_ban ban;
    const store_ops *real;
    T_CASE("v2srv a ban counts, of an account and of an address");
    h_init(&h, 65);
    memset(&ban, 0, sizeof ban);
    snprintf(ban.kind, sizeof ban.kind, "cid");
    snprintf(ban.target, sizeof ban.target, "1004");
    T_EQ_INT(store_ban_add(h.db, &ban), 0);
    memset(&ban, 0, sizeof ban);
    snprintf(ban.kind, sizeof ban.kind, "ip");
    snprintf(ban.target, sizeof ban.target, "10.0.1.2");
    T_EQ_INT(store_ban_add(h.db, &ban), 0);
    a = h_client(&h, 1004, "pw", "BAN1", V2_ROLE_PILOT, 1); /* from 10.0.1.1 */
    b = h_client(&h, 1005, "pw", "BAN2", V2_ROLE_PILOT, 1); /* from 10.0.1.2 */
    c = h_client(&h, 1005, "pw", "BAN3", V2_ROLE_PILOT, 1);
    run_for(&h, 2 * SEC);
    T_EQ_INT(a->fail_code, V2_EC_SUSPENDED);
    T_EQ_INT(b->fail_code, V2_EC_SUSPENDED);
    T_EQ_INT(c->online, 1);

    T_CASE("v2srv nobody comes in while the store does not say who is banned, and everybody once it does");
    real = h.db->ops;
    mute_ops = *real;
    mute_ops.ban_find = mute_ban_find;
    h.db->ops = &mute_ops;
    a = h_client(&h, 1004, "pw", "BAN4", V2_ROLE_PILOT, 1);
    b = h_client(&h, 1006, "pw", "BAN5", V2_ROLE_PILOT, 1);
    c = h_client(&h, 1006, "no", "BAN6", V2_ROLE_PILOT, 1);
    run_for(&h, 1 * SEC);
    T_EQ_INT(a->online + a->failed, 0);
    T_EQ_INT(b->online + b->failed, 0);
    T_EQ_INT(c->fail_code, V2_EC_AUTH_FAILED);
    h.db->ops = real;
    run_for(&h, 10 * SEC);
    T_EQ_INT(a->fail_code, V2_EC_SUSPENDED);
    T_EQ_INT(b->online, 1);
    h_free(&h);
}

static void test_split_listen(void)
{
    static const struct {
        const char *in, *host;
        int port;
    } good[] = {{":6810", "::", 6810}, {":0", "::", 0}, {"", "::", 6810}, {"0.0.0.0:7000", "0.0.0.0", 7000},
                {"10.0.0.1", "10.0.0.1", 6810}, {"[::]:7000", "::", 7000}, {"[2001:db8::7]:1", "2001:db8::7", 1},
                {"[2001:db8::7]", "2001:db8::7", 6810}, {"2001:db8::7", "2001:db8::7", 6810}, {"::", "::", 6810},
                {"localhost:65535", "localhost", 65535}};
    static const char *const bad[] = {"a:", ":x", ":65536", ":-1", "[::1", "[]:5", "[::1]5", "[::1]:", "a:b:5", "1:2:3"};
    size_t i;
    T_CASE("v2srv: the address to listen on");
    for (i = 0; i < sizeof good / sizeof good[0]; i++) {
        char host[64];
        uint16_t port = 9;
        T_EQ_INT(v2srv_split_listen(good[i].in, host, sizeof host, &port), 0);
        T_EQ_STR(host, good[i].host);
        T_EQ_INT(port, good[i].port);
    }
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char host[64];
        uint16_t port;
        if (v2srv_split_listen(bad[i], host, sizeof host, &port) != -1)
            t_fail(__FILE__, __LINE__, "accepted %s", bad[i]);
        t_checks++;
    }
}

/* ---- a server that moves, and its name with it ---------------------------------------------- */

static uint64_t name_wait(h2 *h, tcl *p, uint64_t max)
{
    uint64_t t0 = h->sm.now;
    while (!v2c_home_due(p->c, sim_node_now(p->n)) && h->sm.now - t0 < max)
        run_for(h, 50 * MS);
    return h->sm.now - t0;
}

/* The owner's part: what the name says now is found, or found to be the same. */
static void name_says(tcl *p, const tp_addr *a)
{
    T_ASSERT(v2c_home_due(p->c, sim_node_now(p->n)));
    v2c_home_asked(p->c, sim_node_now(p->n));
    T_ASSERT(!v2c_home_due(p->c, sim_node_now(p->n)));
    v2c_home_found(p->c, 0, a, 1, sim_node_now(p->n));
}

static void test_name_moves(void)
{
    h2 h;
    tcl *p, *q;
    uint64_t ps, w, was;
    tp_addr first, next = sim_addr4(10, 0, 0, 77, 6811);
    int i;
    T_CASE("v2 client: a server that moved is found by its name");
    h_init(&h, 21);
    first = h.saddr;
    q = h_client(&h, 1003, "pw", "DLH1", V2_ROLE_PILOT, 1); /* knows an address, no name */
    client_home = "fsd.example";
    p = h_client(&h, 1004, "pw", "AFR22", V2_ROLE_PILOT, 1);
    client_home = NULL;
    run_for(&h, 5 * SEC);
    T_ASSERT(v2c_online(p->c) && v2c_online(q->c));
    T_ASSERT(v2c_home_next(p->c) == UINT64_MAX); /* nothing to ask while a server answers */
    v2c_home_found(p->c, 0, &next, 1, sim_node_now(p->n)); /* and no reason to go */
    run_for(&h, 5 * SEC);
    T_ASSERT(v2c_online(p->c) && p->failovers + p->offline == 0);
    ps = p->session;

    for (i = 0; i < 2; i++) { /* there, and back again */
        const tp_addr *from = i == 0 ? &first : &next, *to = i == 0 ? &next : &first;
        h.sn->ep = NULL;
        v2srv_stop(h.v);
        h.v = NULL;
        w = name_wait(&h, p, 20 * SEC);
        T_ASSERT(w >= 1 * SEC && w <= 5 * SEC);
        name_says(p, from); /* it still says the old address */
        w = name_wait(&h, p, 20 * SEC);
        T_ASSERT(w >= 1900 * MS && w <= 2100 * MS); /* less and less often */
        name_says(p, from);
        w = name_wait(&h, p, 20 * SEC);
        T_ASSERT(w >= 3900 * MS && w <= 4100 * MS);
        T_ASSERT(!v2c_online(p->c));
        h.sn->addr = *to;
        h_server(&h);
        name_says(p, to);
        was = h.sm.now;
        while (!v2c_online(p->c) && h.sm.now - was < 20 * SEC)
            run_for(&h, 50 * MS);
        T_ASSERT(h.sm.now - was <= 1 * SEC);
        T_EQ_INT(p->resumed, i + 1);
        T_EQ_INT((long long)p->session, (long long)ps);
        T_ASSERT(v2c_home_next(p->c) == UINT64_MAX);
        T_ASSERT(i == 1 || !v2c_online(q->c));
    }
    run_for(&h, 20 * SEC);
    T_ASSERT(v2c_online(q->c)); /* its address counts again */
    h_free(&h);
}

static void server_gone(h2 *h)
{
    h->sn->ep = NULL;
    v2srv_stop(h->v);
    h->v = NULL;
}

static void server_at(h2 *h, const tp_addr *a)
{
    h->sn->addr = *a;
    h_server(h);
}

/* A name with several addresses. */
static void test_name_of_many(void)
{
    h2 h;
    tcl *p;
    uint64_t was;
    tp_addr a[3];
    T_CASE("v2 client: a name stands for several addresses");
    h_init(&h, 22);
    a[0] = sim_addr4(10, 0, 0, 71, 6811); /* nobody there */
    a[1] = sim_addr4(10, 0, 0, 72, 6812);
    a[2] = h.saddr;
    client_home = "fsd.example";
    p = h_client(&h, 1004, "pw", "AFR22", V2_ROLE_PILOT, 1);
    client_home = NULL;
    run_for(&h, 5 * SEC);
    T_ASSERT(v2c_online(p->c));
    server_gone(&h);
    (void)name_wait(&h, p, 20 * SEC);
    server_at(&h, &a[1]);
    v2c_home_asked(p->c, sim_node_now(p->n));
    v2c_home_found(p->c, 0, a, 0, sim_node_now(p->n)); /* no answer: nothing changes */
    v2c_home_found(p->c, 0, a, 3, sim_node_now(p->n)); /* two new ones before the old one */
    was = h.sm.now;
    while (!v2c_online(p->c) && h.sm.now - was < 20 * SEC)
        run_for(&h, 50 * MS);
    /* the first is silent, and then it is the second's turn, not the old one's */
    T_ASSERT(h.sm.now - was >= 2 * SEC && h.sm.now - was <= 4500 * MS);
    T_EQ_INT(p->resumed, 1);

    /* It is gone, and the name has fewer: what it no longer says is not tried again. */
    server_gone(&h);
    (void)name_wait(&h, p, 20 * SEC);
    name_says(p, &a[0]);
    server_at(&h, &a[1]);
    run_for(&h, 20 * SEC);
    T_ASSERT(!v2c_online(p->c));
    server_gone(&h);
    server_at(&h, &a[0]);
    run_for(&h, 20 * SEC);
    T_ASSERT(v2c_online(p->c)); /* where it did look all the time */
    h_free(&h);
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
    cc.caps = client_caps;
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
    vc.demo_lat = 53.42;
    vc.demo_lon = -6.27;
    f.v = v2srv_start(&vc, f.e.l, f.e.w, f.e.srv);
    T_ASSERT(f.v != NULL);
    if (f.v == NULL) {
        env_stop(&f.e);
        return;
    }
    /* listed for the web view before any plaintext client is online */
    T_EQ_INT(fsd_find(f.e.srv, slice_cstr("EIN100"), &o), 0);
    T_EQ_INT(o.v2, 1);
    T_EQ_INT(o.cid, 999000);
    login_pilot(&f.e, &fsd1, "FSD1", 1001, 100);
    pump(&f.e, 5);
    tc_send(&f.e, &fsd1, "@N:FSD1:1200:1:53.42140:-6.27000:1000:0:0:0");
    T_ASSERT(fx_expect(&f, &fsd1, "@N:EIN100:1000:1:", line, sizeof line) == 0);
    T_EQ_INT(fsd_find(f.e.srv, slice_cstr("RYR107"), &o), 0);
    T_ASSERT(o.lat > 53.2 && o.lat < 53.6);
    /* they have lights and engines for whoever asks */
    tc_send(&f.e, &fsd1, "$CQFSD1:EIN100:CAPS");
    T_ASSERT(fx_expect(&f, &fsd1, "$CREIN100:FSD1:CAPS:VERSION=1:", line, sizeof line) == 0);
    T_ASSERT(strstr(line, ":ACCONFIG=1") != NULL);
    tc_send(&f.e, &fsd1, "$CQFSD1:EIN100:ACC:{\"request\":\"full\"}");
    T_ASSERT(fx_expect(&f, &fsd1, "$CQEIN100:FSD1:ACC:{\"config\":{\"is_full_data\":true,\"lights\":", line, sizeof line) == 0);
    T_ASSERT(strstr(line, "\"nav_on\":true") != NULL && strstr(line, "\"gear_down\":false") != NULL);
    /* a kick: gone from FSD and the world, back after a while */
    T_EQ_INT(fsd_kick(f.e.srv, slice_cstr("RYR107"), "test"), 0);
    T_ASSERT(fx_expect(&f, &fsd1, "#DPRYR107", line, sizeof line) == 0);
    v2srv_get_stats(f.v, &st);
    T_EQ_INT((int)st.demo_pilots, 2);
    T_ASSERT(fsd_find(f.e.srv, slice_cstr("RYR107"), &o) != 0);
    tc_close(&fsd1);
    workers_stop(f.e.w);
    v2srv_stop(f.v); /* the remaining peers leave with it */
    T_EQ_INT((int)fsd_peer_count(f.e.srv), 0);
    fsd_server_stop(f.e.srv);
    loop_free(f.e.l);
}

/* Another member of the group changed an account: this one ends its plaintext
 * sessions too, those of before. */
static void test_fsd_account(void)
{
    fx f;
    fsd_config fc;
    v2srv_config vc;
    tclient gone, stays;
    v2srv_account a;
    uint8_t priv[32];
    int i;
    T_CASE("v2srv an account changed on another server: its plaintext FSD clients here go too");
    memset(&f, 0, sizeof f);
    env_config(&fc);
    T_EQ_INT(env_start_cfg(&f.e, &fc), 0);
    memset(priv, 3, sizeof priv);
    v2srv_config_defaults(&vc);
    noise_keypair_from_private(&vc.key, priv);
    vc.listen = "127.0.0.1:0";
    vc.auth = fc.auth;
    vc.build_threads = 1;
    f.v = v2srv_start(&vc, f.e.l, f.e.w, f.e.srv);
    T_ASSERT(f.v != NULL);
    if (f.v == NULL) {
        env_stop(&f.e);
        return;
    }
    login_pilot(&f.e, &gone, "GONE1", 1001, 100);
    login_pilot(&f.e, &stays, "STAYS1", 1000, 100);
    for (i = 0; i < 500 && fsd_count(f.e.srv) < 2; i++)
        fx_pump(&f, 1);
    T_EQ_INT((long long)fsd_count(f.e.srv), 2);
    memset(&a, 0, sizeof a);
    a.cid = 1001;
    a.epoch = 0; /* the one it logged in with: it did so after the change */
    a.why = V2SRV_ACCOUNT_CHANGED;
    a.until = 99999999999ll;
    v2srv_account_told(f.v, &a);
    fx_pump(&f, 5);
    T_EQ_INT((long long)fsd_count(f.e.srv), 2);
    a.epoch = 1;
    v2srv_account_told(f.v, &a);
    T_ASSERT(tc_closed(&f.e, &gone));
    T_EQ_INT((long long)fsd_count(f.e.srv), 1);
    tc_close(&gone);
    tc_close(&stays);
    workers_stop(f.e.w);
    v2srv_stop(f.v);
    fsd_server_stop(f.e.srv);
    loop_free(f.e.l);
}

static void test_fsd_interop(void)
{
    fx f;
    fsd_config fc;
    v2srv_config vc;
    tclient fsd1, fsd2;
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
    /* a plaintext client out of everyone's view writes: named all the same */
    login_pilot(&f.e, &fsd2, "FSD2", 1001, 100);
    tc_send(&f.e, &fsd2, "#TMFSD2:DUP_2:from afar");
    until = loop_now_ms() + FX_WAIT_MS;
    while (t_second->ntexts == 0 && loop_now_ms() < until)
        fx_pump(&f, 1);
    T_EQ_STR(t_second->texts, "from afar|");
    T_EQ_STR(t_second->from_cs, "FSD2");
    T_EQ_INT(t_second->from_kind, V2_ROLE_PILOT);
    tc_close(&fsd2);
    t_second->texts[0] = '\0';
    t_second->ntexts = 0;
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

/* A plaintext server and a v2 server on it. 0 if both run. */
static int fx_begin(fx *f)
{
    fsd_config fc;
    v2srv_config vc;
    noise_keypair key;
    uint8_t priv[32];
    memset(f, 0, sizeof *f);
    env_config(&fc);
    T_EQ_INT(env_start_cfg(&f->e, &fc), 0);
    memset(priv, 3, sizeof priv);
    noise_keypair_from_private(&key, priv);
    v2srv_config_defaults(&vc);
    vc.listen = "127.0.0.1:0";
    vc.key = key;
    vc.auth = fc.auth;
    vc.build_threads = 1;
    f->v = v2srv_start(&vc, f->e.l, f->e.w, f->e.srv);
    T_ASSERT(f->v != NULL);
    if (f->v == NULL)
        env_stop(&f->e);
    return f->v != NULL ? 0 : -1;
}

static void fx_end(fx *f)
{
    int i;
    for (i = 0; i < f->nc; i++)
        v2c_free(f->c[i]);
    f->nc = 0;
    workers_stop(f->e.w);
    v2srv_stop(f->v);
    fsd_server_stop(f->e.srv);
    loop_free(f->e.l);
}

/* A server that stops says goodbye: its clients know at once, and are back
 * as soon as there is one again, with their sessions. */
static void test_goodbye(void)
{
    fx f;
    char link[512];
    uint64_t was;
    long long t0;
    int port;
    T_CASE("a server that stops tells its clients, who come back to the next one");
    if (fx_begin(&f) != 0)
        return;
    (void)fx_client(&f, "EIN1", 1001);
    T_ASSERT(fx_wait_online(&f, 1));
    was = f.t[0].session;
    snprintf(link, sizeof link, "%s", v2srv_join_link(f.v));
    port = v2srv_port(f.v);
    T_EQ_INT(f.t[0].offline + f.t[0].failovers, 0);
    workers_stop(f.e.w); /* as main.c: a job may still be under way */
    v2srv_stop(f.v);
    f.v = NULL;
    f.e.w = workers_start(f.e.l, 2);
    T_ASSERT(f.e.w != NULL);
    t0 = loop_now_ms();
    while (f.t[0].offline == 0 && loop_now_ms() - t0 < 5000) {
        loop_run_once(f.e.l, v2c_timeout_ms(f.c[0], 5));
        v2c_service(f.c[0]);
    }
    T_EQ_INT(f.t[0].offline, 1); /* CLOSED, not a failover for want of an answer */
    T_ASSERT(loop_now_ms() - t0 < 1000);
    {
        fsd_config fc;
        v2srv_config vc;
        uint8_t priv[32];
        char at[32];
        env_config(&fc);
        memset(priv, 3, sizeof priv);
        v2srv_config_defaults(&vc);
        noise_keypair_from_private(&vc.key, priv);
        snprintf(at, sizeof at, "127.0.0.1:%d", port);
        vc.listen = at;
        vc.auth = fc.auth;
        vc.build_threads = 1;
        f.v = v2srv_start(&vc, f.e.l, f.e.w, f.e.srv);
    }
    T_ASSERT(f.v != NULL);
    if (f.v != NULL) {
        T_EQ_STR(v2srv_join_link(f.v), link);
        T_ASSERT(fx_wait_online(&f, 1));
        T_EQ_INT(f.t[0].resumed, 1);
        T_ASSERT(f.t[0].session == was);
    }
    fx_end(&f);
}

/* The name in the join link, looked up again on a real socket. */
static void test_name_lookup(void)
{
    fx f;
    v2c_config cc;
    char link[512];
    const char *key;
    tcl *t = &f.t[0];
    v2c *c;
    size_t i;
    T_CASE("v2 client: nobody at the address it had, so the server's name is looked up again");
    if (fx_begin(&f) != 0)
        return;
    key = strchr(v2srv_join_link(f.v), '#');
    T_ASSERT(key != NULL);
    snprintf(link, sizeof link, "openfsd://localhost:%d%s", v2srv_port(f.v), key != NULL ? key : "");
    v2c_config_defaults(&cc);
    T_EQ_INT(v2c_config_link(&cc, v2srv_join_link(f.v)), 0);
    T_EQ_INT((long long)cc.nhomes, 0); /* an address has nothing to look up */
    v2c_config_defaults(&cc);
    T_EQ_INT(v2c_config_link(&cc, link), 0);
    T_EQ_INT((long long)cc.nhomes, 1);
    T_EQ_INT((long long)cc.nservers, cc.homes[0].n);
    for (i = 0; i < cc.nservers; i++) /* as if it had been there */
        cc.servers[i].addr.port = cc.homes[0].addr[i].port = 1;
    cc.cid = 1001;
    cc.secret = "pw";
    cc.label = "EIN1";
    cc.on_event = on_cev;
    cc.ud = t;
    c = v2c_new(&cc, tp_driver_now());
    T_ASSERT(c != NULL);
    T_EQ_INT(v2c_attach(c, f.e.l), 0);
    T_EQ_INT(v2c_start(c, tp_driver_now()), 0);
    f.c[f.nc++] = c;
    T_ASSERT(fx_wait_online(&f, 1));
    fx_end(&f);
}

/* The last field of @ in both directions. */
static void test_fsd_pressure(void)
{
    static const char at[] = "@N:FSD1:1200:1:53.42000:-6.27000:3000:0:0:";
    fx f;
    tclient fsd1;
    v2c *a;
    char line[512];
    long long until, resend = 0;
    const v2c_aircraft *x = NULL;
    fsd_online o;
    size_t n;
    T_CASE("v2srv pressure altitude between plaintext FSD and v2 clients");
    if (fx_begin(&f) != 0)
        return;
    login_pilot(&f.e, &fsd1, "FSD1", 1001, 100);
    a = fx_client(&f, "DLH1", 1000);
    T_ASSERT(fx_wait_online(&f, 1));
    T_EQ_INT(fsd_find(f.e.srv, slice_cstr("FSD1"), &o), 0);
    /* v2 to FSD: never given, then given. (FSD1 has to be somewhere; its
     * line without the last field says nothing about pressure.) */
    tc_send(&f.e, &fsd1, "@N:FSD1:1200:1:53.42000:-6.27000:3000:0:0");
    until = loop_now_ms() + FX_WAIT_MS;
    line[0] = '\0';
    while (fx_take(&fsd1, "@N:DLH1:1200:", line, sizeof line) != 0 && loop_now_ms() < until) {
        fx_fly(a, 53.43, -6.27);
        fx_pump(&f, 2);
    }
    n = strlen(line);
    T_ASSERT(n > 2 && strcmp(line + n - 2, ":0") == 0);
    v2c_set_pressure_delta(a, -540, tp_driver_now());
    until = loop_now_ms() + FX_WAIT_MS;
    line[0] = '\0';
    do {
        if (loop_now_ms() >= resend) {
            char p[96];
            fx_fly(a, 53.43, -6.27);
            /* FSD to v2: a possible value, then nonsense, which changes nothing */
            snprintf(p, sizeof p, "%s%d", at, x != NULL && x->pdelta.known ? 99999 : 359);
            tc_send(&f.e, &fsd1, p);
            resend = loop_now_ms() + 250;
        }
        fx_pump(&f, 1);
        x = v2c_find_session(a, o.id);
        (void)fx_take(&fsd1, "@N:DLH1:1200:", line, sizeof line);
        n = strlen(line);
    } while (loop_now_ms() < until && !(x != NULL && x->pdelta.known && n > 5 && strcmp(line + n - 5, ":-540") == 0));
    T_ASSERT(n > 5 && strcmp(line + n - 5, ":-540") == 0);
    T_ASSERT(x != NULL);
    if (x != NULL)
        T_EQ_INT(x->pdelta.to, 359);
    until = loop_now_ms() + 4500; /* past the limit of one change in 3 s */
    while (loop_now_ms() < until) {
        fx_pump(&f, 1);
        if (loop_now_ms() >= resend) {
            tc_send(&f.e, &fsd1, "@N:FSD1:1200:1:53.42000:-6.27000:3000:0:0:99999");
            resend = loop_now_ms() + 250;
        }
    }
    x = v2c_find_session(a, o.id);
    T_ASSERT(x != NULL && x->pdelta.to == 359);
    tc_close(&fsd1);
    fx_end(&f);
}

/* What the website and the API say to a v2 session arrives as it was written,
 * and someone who is kicked is told why, whoever does it. */
static void test_server_words(void)
{
    static const char words[] = "Gr\xc3\xbc\xc3\x9f" "e, \xd0\x9c\xd0\xb8\xd1\x80";
    fx f;
    fsd_online o;
    tclient sup;
    long long until;
    T_CASE("v2srv words of the server: messages and the reason of a kick");
    if (fx_begin(&f) != 0)
        return;
    fx_client(&f, "DLH1", 1001);
    fx_client(&f, "DLH2", 1001);
    fx_client(&f, "DLH3", 1001);
    T_ASSERT(fx_wait_online(&f, 3));
    T_EQ_INT(fsd_message(f.e.srv, slice_cstr("DLH1"), words), 0);
    until = loop_now_ms() + FX_WAIT_MS;
    while (f.t[0].ntexts == 0 && loop_now_ms() < until)
        fx_pump(&f, 1);
    T_ASSERT(strncmp(f.t[0].texts, words, sizeof words - 1u) == 0);
    T_EQ_INT((long long)f.t[0].text_from, 0);
    fsd_broadcast(f.e.srv, "to all");
    until = loop_now_ms() + FX_WAIT_MS;
    while ((f.t[0].ntexts < 2 || f.t[1].ntexts == 0) && loop_now_ms() < until)
        fx_pump(&f, 1);
    T_EQ_STR(f.t[1].texts, "to all|");
    /* What v2 does not carry as it is still arrives: line breaks, tabs, and bytes that are not UTF-8. */
    fsd_broadcast(f.e.srv, "Gr\xc3\xbc\xc3\x9f" "e\nin two\tlines");
    fsd_broadcast(f.e.srv, "Gr\xfc\xdf" "e");
    until = loop_now_ms() + FX_WAIT_MS;
    while (f.t[1].ntexts < 3 && loop_now_ms() < until)
        fx_pump(&f, 1);
    T_EQ_STR(f.t[1].texts, "to all|Gr\xc3\xbc\xc3\x9f" "e in two lines|Gr\xc3\xbc\xc3\x9f" "e|");
    /* from the website */
    T_EQ_INT(fsd_find(f.e.srv, slice_cstr("DLH1"), &o), 0);
    T_EQ_INT(fsd_kick_id(f.e.srv, o.id, words), 0);
    until = loop_now_ms() + FX_WAIT_MS;
    while (f.t[0].killed == 0 && loop_now_ms() < until)
        fx_pump(&f, 1);
    T_EQ_STR(f.t[0].kill_why, words);
    T_ASSERT(fsd_find(f.e.srv, slice_cstr("DLH1"), &o) != 0);
    /* from a plaintext supervisor, in Latin-1 */
    login_atc(&f.e, &sup, "SUP1", 1000, 11);
    tc_send(&f.e, &sup, "$!!SUP1:DLH2:Gr\xfc" "nde");
    until = loop_now_ms() + FX_WAIT_MS;
    while (f.t[1].killed == 0 && loop_now_ms() < until)
        fx_pump(&f, 1);
    T_EQ_STR(f.t[1].kill_why, "Gr\xc3\xbc" "nde");
    T_EQ_INT(f.t[2].killed, 0);
    tc_close(&sup);
    fx_end(&f);
}

/* Fast lines of a v2 aircraft: they come while a plaintext pilot is close,
 * and stop when it is not. */
static void test_fsd_fast(void)
{
    fx f;
    tclient fsd1;
    v2c *a;
    char line[512];
    long long until, last;
    int n = 0;
    T_CASE("v2srv fast positions of a v2 aircraft for a plaintext FSD pilot close by");
    if (fx_begin(&f) != 0)
        return;
    login_pilot(&f.e, &fsd1, "FSD1", 1001, 101);
    a = fx_client(&f, "DLH1", 1000);
    T_ASSERT(fx_wait_online(&f, 1));
    tc_send(&f.e, &fsd1, "@N:FSD1:1200:1:53.42000:-6.27000:3000:0:0:0");
    until = loop_now_ms() + FX_WAIT_MS;
    while (n < 10 && loop_now_ms() < until) {
        fx_fly(a, 53.42, -6.26);
        fx_pump(&f, 1);
        while (fx_take(&fsd1, "^DLH1:", line, sizeof line) == 0)
            n++;
    }
    T_ASSERT(n >= 10);
    until = loop_now_ms() + FX_WAIT_MS;
    last = loop_now_ms();
    while (loop_now_ms() - last < 1500 && loop_now_ms() < until) {
        v2_motion m;
        memset(&m, 0, sizeof m); /* 8 nm away, still in range */
        m.kind = V2_MODEL_STATIC;
        m.lat = deg_lat(53.42);
        m.lon = deg_lon(-6.50);
        m.alt = 100000;
        m.flags = V2_MF_TELEPORT;
        (void)v2c_set_own(a, &m, tp_driver_now());
        fx_pump(&f, 1);
        while (fx_take(&fsd1, "^DLH1:", line, sizeof line) == 0)
            last = loop_now_ms();
    }
    T_ASSERT(loop_now_ms() - last >= 1500);
    tc_close(&fsd1);
    fx_end(&f);
}

/* A v2 aircraft at alt_cm with these flags, and the height above ground (the
 * fourth number) of the next ^ line about it that has this altitude. */
static int fx_agl(fx *f, tclient *c, v2c *a, int32_t alt_cm, uint8_t flags, const char *alt, char *out, size_t cap)
{
    char line[512], want[64];
    long long until = loop_now_ms() + FX_WAIT_MS;
    snprintf(want, sizeof want, ":%s:", alt);
    while (loop_now_ms() < until) {
        v2_motion m;
        const char *p;
        memset(&m, 0, sizeof m);
        m.kind = V2_MODEL_LINEAR;
        m.lat = deg_lat(53.42);
        m.lon = deg_lon(-6.26);
        m.alt = alt_cm;
        m.ve = 7000;
        m.flags = flags;
        (void)v2c_set_own(a, &m, tp_driver_now());
        fx_pump(f, 1);
        while (fx_take(c, "^DLH1:", line, sizeof line) == 0) {
            p = strstr(line, want);
            if (p != NULL) {
                size_t n = strcspn(p + strlen(want), ":");
                if (n >= cap)
                    return -1;
                memcpy(out, p + strlen(want), n);
                out[n] = '\0';
                return 0;
            }
        }
    }
    return -1;
}

/* The height above ground plaintext clients get for a v2 aircraft: pilot
 * clients fit an aircraft near the ground to their own terrain with it. */
static void test_fsd_agl(void)
{
    fx f;
    tclient fsd1;
    v2c *a;
    char v[32];
    T_CASE("v2srv height above ground of a v2 aircraft for plaintext FSD clients");
    if (fx_begin(&f) != 0)
        return;
    login_pilot(&f.e, &fsd1, "FSD1", 1001, 101);
    a = fx_client(&f, "DLH1", 1000);
    T_ASSERT(fx_wait_online(&f, 1));
    tc_send(&f.e, &fsd1, "@N:FSD1:1200:1:53.42000:-6.27000:3000:0:0:0");
    /* on the runway (242 ft), just off it, back on it, then below sea level */
    v[0] = '\0';
    T_EQ_INT(fx_agl(&f, &fsd1, a, 7376, V2_MF_ON_GROUND, "241.99", v, sizeof v), 0);
    T_EQ_STR(v, "0.00");
    T_EQ_INT(fx_agl(&f, &fsd1, a, 7681, 0, "252.00", v, sizeof v), 0);
    T_EQ_STR(v, "252.00");
    T_EQ_INT(fx_agl(&f, &fsd1, a, 7376, V2_MF_ON_GROUND, "241.99", v, sizeof v), 0);
    T_EQ_STR(v, "0.00");
    T_EQ_INT(fx_agl(&f, &fsd1, a, -3048, 0, "-100.00", v, sizeof v), 0);
    T_EQ_STR(v, "200.00");
    tc_close(&fsd1);
    fx_end(&f);
}

#define NO_GROUND 99999 /* shown_ground, and below: none */

/* The terrain below, from a plaintext pilot's #SL to v2, and from a v2
 * aircraft into the height above ground of its ^. */
static void test_fsd_ground(void)
{
    static const char head[] = "#SLFSD1:53.4200000:-6.2700000:", tail[] = ":12582912:0:0:0:0:0:0:0.00";
    /* altitude and height; the terrain v2 then shows (NO_GROUND: none) */
    static const struct {
        const char *alt_agl;
        int ground;
    } in[] = {{"442.00:200.00", 242}, {"1242.00:1000.00", NO_GROUND}, {"250.10:8.10", 242}, {"250.00:0.00", NO_GROUND}};
    fx f;
    tclient fsd1;
    v2c *a;
    char v[32], line[256];
    long long until;
    fsd_online o;
    size_t i;
    T_CASE("v2srv the terrain below an aircraft between plaintext FSD and v2 clients");
    if (fx_begin(&f) != 0)
        return;
    login_pilot(&f.e, &fsd1, "FSD1", 1001, 101);
    a = fx_client(&f, "DLH1", 1000);
    T_ASSERT(fx_wait_online(&f, 1));
    T_EQ_INT(fsd_find(f.e.srv, slice_cstr("FSD1"), &o), 0);
    tc_send(&f.e, &fsd1, "@N:FSD1:1200:1:53.42000:-6.27000:442:0:0:0");
    for (i = 0; i < sizeof in / sizeof in[0]; i++) {
        const v2c_aircraft *x;
        double ft = 0;
        int known = -1;
        long long resend = 0;
        until = loop_now_ms() + FX_WAIT_MS;
        while (loop_now_ms() < until) {
            if (loop_now_ms() >= resend) {
                snprintf(line, sizeof line, "%s%s%s", head, in[i].alt_agl, tail);
                tc_send(&f.e, &fsd1, line);
                fx_fly(a, 53.43, -6.27);
                resend = loop_now_ms() + 250;
            }
            fx_pump(&f, 1);
            x = v2c_find_session(a, o.id);
            if (x == NULL)
                continue;
            known = v2c_ground_at(&x->ground, v2c_network_ms(a, tp_driver_now()), &ft);
            if (in[i].ground == NO_GROUND ? !known : known && ft > in[i].ground - 0.01 && ft < in[i].ground + 0.01)
                break;
        }
        T_EQ_INT(known, in[i].ground != NO_GROUND);
        if (known == 1)
            T_EQ_INT((int)(ft + 0.5), in[i].ground);
    }
    /* v2 to FSD: until it is known the rule of fsd_agl, then the real one */
    v[0] = '\0';
    T_EQ_INT(fx_agl(&f, &fsd1, a, 7681, V2_MF_TELEPORT, "252.00", v, sizeof v), 0); /* down from where it was */
    T_EQ_STR(v, "252.00");
    v2c_set_ground(a, 1, 242, 252, tp_driver_now());
    until = loop_now_ms() + FX_WAIT_MS;
    while (strcmp(v, "10.00") != 0 && loop_now_ms() < until &&
           fx_agl(&f, &fsd1, a, 7681, 0, "252.00", v, sizeof v) == 0) {
    }
    T_EQ_STR(v, "10.00");
    T_EQ_INT(fx_agl(&f, &fsd1, a, 7620, V2_MF_ON_GROUND, "250.00", v, sizeof v), 0); /* standing on its wheels */
    T_EQ_STR(v, "8.00");
    tc_close(&fsd1);
    fx_end(&f);
}

/* ---- aircraft configuration ---- */

/* Fly a near 53.42 -6.26 with this discrete state for up to ms, until line
 * (prefix) comes to c: 0, or -1. */
static int fx_until(fx *f, v2c *a, const v2_discrete *d, tclient *c, const char *prefix, char *out, size_t cap, int ms)
{
    long long until = loop_now_ms() + ms;
    if (cap > 0)
        out[0] = '\0';
    while (loop_now_ms() < until) {
        v2_motion m;
        if (a != NULL) {
            memset(&m, 0, sizeof m);
            m.kind = V2_MODEL_FULL;
            m.lat = deg_lat(53.42);
            m.lon = deg_lon(-6.26);
            m.alt = 100000;
            m.disc = *d;
            (void)v2c_set_own(a, &m, tp_driver_now());
        }
        fx_pump(f, 1);
        if (c != NULL && fx_take(c, prefix, out, cap) == 0)
            return 0;
    }
    return -1;
}

/* The discrete state c sees of a session, all of it in one word: lights,
 * config, flaps, engines; -1 while it sees none. */
static long long fx_seen(v2c *c, uint64_t session)
{
    const v2c_aircraft *x = v2c_find_session(c, session);
    if (x == NULL || !x->have_state)
        return -1;
    return (long long)x->m.disc.lights << 24 | (long long)x->m.disc.config << 16 | (long long)x->m.disc.flaps << 8 |
           (long long)x->m.disc.engines;
}

static long long fx_see(fx *f, v2c *c, uint64_t session, long long want)
{
    static const v2_discrete none;
    long long until = loop_now_ms() + FX_WAIT_MS;
    while (fx_seen(c, session) != want && loop_now_ms() < until)
        (void)fx_until(f, c, &none, NULL, "", NULL, 0, 1);
    return fx_seen(c, session);
}

#define SEEN(lights, config, flaps, engines) \
    ((long long)(lights) << 24 | (long long)(config) << 16 | (long long)(flaps) << 8 | (long long)(engines))

/* A plaintext pilot's lights, gear... for v2 clients. */
static void test_fsd_config_in(void)
{
    static const char ask[] = "$CQSERVER:FSD1:ACC:{\"request\":\"full\"}";
    static const char at[] = "@N:FSD1:1200:1:53.42000:-6.27000:3000:120:0:0";
    fx f;
    tclient fsd1, fsd2;
    v2c *a, *late;
    v2s_fsdc *c;
    fsd_online o;
    char line[1024];
    const long long lit = SEEN(V2_LIGHT_NAV | V2_LIGHT_BEACON, V2_CFG_GEAR_DOWN, 15, 3);
    static const v2_discrete none;
    int i;
    T_CASE("v2srv aircraft configuration: a plaintext pilot's reaches v2 clients");
    if (fx_begin(&f) != 0)
        return;
    login_pilot(&f.e, &fsd1, "FSD1", 1001, 101);
    /* nobody on v2: nobody to ask for */
    tc_send(&f.e, &fsd1, at);
    T_EQ_INT(fx_until(&f, NULL, NULL, &fsd1, "$CQ", line, sizeof line, 300), -1);
    T_EQ_INT(fsd_find(f.e.srv, slice_cstr("FSD1"), &o), 0);
    c = v2s_idmap_get(&f.v->fsdc, o.id);
    T_ASSERT(c != NULL);
    if (c != NULL) {
        /* but somebody on another edge sees it: asked, and asked again */
        world_set_ext_demand(f.v->wd, c->slot, V2_TIER_C, NULL, 0);
        tc_send(&f.e, &fsd1, at);
        T_EQ_INT(fx_until(&f, NULL, NULL, &fsd1, "$CQ", line, sizeof line, FX_WAIT_MS), 0);
        T_EQ_STR(line, ask);
        tc_send(&f.e, &fsd1, at);
        T_EQ_INT(fx_until(&f, NULL, NULL, &fsd1, "$CQ", line, sizeof line, 300), -1);
        c->acc_next = f.v->now_ms;
        world_set_ext_demand(f.v->wd, c->slot, V2_TIER_NOBODY, NULL, 0);
    }
    a = fx_client(&f, "DLH1", 1000);
    T_ASSERT(fx_wait_online(&f, 1));
    tc_send(&f.e, &fsd1, at);
    T_EQ_INT(fx_until(&f, a, &none, &fsd1, "$CQSERVER:", line, sizeof line, FX_WAIT_MS), 0);
    T_EQ_STR(line, ask);
    /* a change before the whole of it says nothing, as between FSD clients */
    tc_send(&f.e, &fsd1, "$CQFSD1:@94836:ACC:{\"config\":{\"flaps_pct\":40}}");
    T_EQ_INT(fx_see(&f, a, o.id, 0), 0);
    (void)fx_until(&f, a, &none, NULL, "", NULL, 0, 700);
    T_EQ_INT(fx_seen(a, o.id), 0);
    /* The answer, and at once: no other position comes. */
    tc_send(&f.e, &fsd1,
            "$CQFSD1:SERVER:ACC:{\"config\":{\"is_full_data\":true,\"lights\":{\"beacon_on\":true,\"nav_on\":true},"
            "\"engines\":{\"1\":{\"on\":true,\"is_reversing\":false},\"2\":{\"on\":true,\"is_reversing\":false}},"
            "\"gear_down\":true,\"flaps_pct\":15,\"spoilers_out\":false,\"on_ground\":false}}");
    T_EQ_INT(fx_see(&f, a, o.id, lit), lit);
    /* changes, to whoever they are sent */
    tc_send(&f.e, &fsd1, "$CQFSD1:@94836:ACC:{\"config\":{\"flaps_pct\":30,\"gear_down\":false}}");
    T_EQ_INT(fx_see(&f, a, o.id, SEEN(lit >> 24, 0, 30, 3)), SEEN(lit >> 24, 0, 30, 3));
    tc_send(&f.e, &fsd1, "$CQFSD1:DLH1:ACC:{\"config\":{\"spoilers_out\":true}}");
    T_EQ_INT(fx_see(&f, a, o.id, SEEN(lit >> 24, V2_CFG_SPOILERS, 30, 3)), SEEN(lit >> 24, V2_CFG_SPOILERS, 30, 3));
    /* positions leave it alone, and so does nonsense */
    tc_send(&f.e, &fsd1, "$CQFSD1:@94836:ACC:{\"config\":{\"flaps_pct\":0,\"gear_down\":\"no\"}}");
    tc_send(&f.e, &fsd1, "$CQFSD1:@94836:ACC:{\"config\":{\"flaps_pct\":0}");
    tc_send(&f.e, &fsd1, "$CQFSD1:@94836:ACC");
    tc_send(&f.e, &fsd1, "$CQFSD1:@94836:ACC:");
    tc_send(&f.e, &fsd1, at);
    (void)fx_until(&f, a, &none, NULL, "", NULL, 0, 700);
    T_EQ_INT(fx_seen(a, o.id), SEEN(lit >> 24, V2_CFG_SPOILERS, 30, 3));
    T_EQ_INT(f.t[0].msgs[V2_MSG_QUERY], 0); /* the client heard none of these lines */
    T_EQ_INT(fx_take(&fsd1, "$CQSERVER:", line, sizeof line), -1); /* asked once */

    T_CASE("v2srv aircraft configuration: a v2 client that comes later sees it");
    late = fx_client(&f, "DLH2", 1000);
    T_ASSERT(fx_wait_online(&f, 2));
    T_EQ_INT(fx_see(&f, late, o.id, SEEN(lit >> 24, V2_CFG_SPOILERS, 30, 3)), SEEN(lit >> 24, V2_CFG_SPOILERS, 30, 3));

    T_CASE("v2srv aircraft configuration: a plaintext pilot that comes back is asked again");
    tc_close(&fsd1);
    for (i = 0; i < 1000 && fsd_find(f.e.srv, slice_cstr("FSD1"), &o) == 0; i++)
        fx_pump(&f, 1);
    login_pilot(&f.e, &fsd2, "FSD1", 1001, 101);
    T_EQ_INT(fsd_find(f.e.srv, slice_cstr("FSD1"), &o), 0);
    tc_send(&f.e, &fsd2, "@N:FSD1:1200:1:53.42000:-6.27000:242:0:2:0"); /* on the ground */
    T_EQ_INT(fx_until(&f, a, &none, &fsd2, "$CQSERVER:", line, sizeof line, FX_WAIT_MS), 0);
    T_EQ_STR(line, ask);
    /* until it answers: nothing of the earlier one, and the gear down */
    T_EQ_INT(fx_see(&f, a, o.id, SEEN(0, V2_CFG_GEAR_DOWN, 0, 0)), SEEN(0, V2_CFG_GEAR_DOWN, 0, 0));
    tc_close(&fsd2);
    fx_end(&f);
}

/* A v2 pilot's, for plaintext clients: the server speaks for it. */
static void test_fsd_config_out(void)
{
    static const char full[] =
        "$CQDLH1:FSD1:ACC:{\"config\":{\"is_full_data\":true,\"lights\":{\"strobe_on\":false,\"landing_on\":false,"
        "\"taxi_on\":false,\"beacon_on\":true,\"nav_on\":true,\"logo_on\":false},\"engines\":{\"1\":{\"on\":true,"
        "\"is_reversing\":false},\"2\":{\"on\":true,\"is_reversing\":false},\"3\":{\"on\":false,\"is_reversing\":"
        "false},\"4\":{\"on\":false,\"is_reversing\":false}},\"gear_down\":true,\"flaps_pct\":15,\"spoilers_out\":"
        "false,\"on_ground\":false}}";
    static const char odd[] = "$CQFSD1:FSD2:ACC:{ \"config\" : {\"flaps_pct\" : 10 , \"x\":\"a:b\" }  }";
    static const v2_discrete none;
    fx f;
    tclient fsd1, fsd2;
    v2c *a, *old;
    v2_discrete d;
    char line[1024];
    long long until;
    int i, n;
    T_CASE("v2srv aircraft configuration: plaintext pilots get a v2 pilot's");
    if (fx_begin(&f) != 0)
        return;
    memset(&d, 0, sizeof d);
    d.lights = V2_LIGHT_NAV | V2_LIGHT_BEACON;
    d.config = V2_CFG_GEAR_DOWN;
    d.flaps = 15;
    d.engines = 3;
    login_pilot(&f.e, &fsd1, "FSD1", 1001, 101);
    a = fx_client(&f, "DLH1", 1000);
    T_ASSERT(fx_wait_online(&f, 1));
    tc_send(&f.e, &fsd1, "@N:FSD1:1200:1:53.42000:-6.27000:3000:0:0:0");
    /* all of it with its first state */
    T_EQ_INT(fx_until(&f, a, &d, &fsd1, "$CQDLH1:@94836:ACC:", line, sizeof line, FX_WAIT_MS), 0);
    T_EQ_STR(line + strlen("$CQDLH1:@94836:ACC:"), full + strlen("$CQDLH1:FSD1:ACC:"));
    /* the capabilities that make clients ask, and what they ask */
    tc_send(&f.e, &fsd1, "$CQFSD1:DLH1:CAPS");
    T_EQ_INT(fx_until(&f, a, &d, &fsd1, "$CR", line, sizeof line, FX_WAIT_MS), 0);
    T_EQ_STR(line, "$CRDLH1:FSD1:CAPS:VERSION=1:ATCINFO=1:MODELDESC=1:ACCONFIG=1:VISUPDATE=1");
    tc_send(&f.e, &fsd1, "$CQFSD1:DLH1:ACC:{\"request\":\"full\"}");
    T_EQ_INT(fx_until(&f, a, &d, &fsd1, "$CQDLH1:", line, sizeof line, FX_WAIT_MS), 0);
    T_EQ_STR(line, full);
    /* between two ticks the same question counts once, and there is a limit */
    T_EQ_INT((int)f.v->nacc, 0);
    for (i = 0; i < 3; i++) {
        T_EQ_INT(v2s_acc_query(f.v, v2c_session(a), slice_cstr("$CQFSD1:DLH1:ACC:{\"request\":\"full\"}")), 1);
        T_EQ_INT(v2s_acc_query(f.v, v2c_session(a), slice_cstr("$CQFSD1:DLH1:CAPS")), 1);
    }
    T_EQ_INT((int)f.v->nacc, 2);
    for (i = 0; i < (int)V2S_ACC_JOBS + 10; i++) {
        snprintf(line, sizeof line, "$CQX%d:DLH1:CAPS", i);
        T_EQ_INT(v2s_acc_query(f.v, v2c_session(a), slice_cstr(line)), 1);
    }
    T_EQ_INT((int)f.v->nacc, (int)V2S_ACC_JOBS);
    T_EQ_INT(fx_until(&f, a, &d, &fsd1, "$CQDLH1:", line, sizeof line, FX_WAIT_MS), 0);
    T_EQ_STR(line, full);
    T_EQ_INT((int)f.v->nacc, 0);
    /* nobody can make every aircraft in range answer with one line */
    tc_send(&f.e, &fsd1, "$CQFSD1:@94836:ACC:{\"request\":\"full\"}");
    T_EQ_INT(fx_until(&f, a, &d, &fsd1, "$CQDLH1:", line, sizeof line, 300), -1);
    /* a change: what changed, lights whole */
    d.lights |= V2_LIGHT_LANDING;
    T_EQ_INT(fx_until(&f, a, &d, &fsd1, "$CQDLH1:", line, sizeof line, FX_WAIT_MS), 0);
    T_EQ_STR(line, "$CQDLH1:@94836:ACC:{\"config\":{\"lights\":{\"strobe_on\":false,\"landing_on\":true,\"taxi_on\":"
                   "false,\"beacon_on\":true,\"nav_on\":true,\"logo_on\":false}}}");
    /* switched on and off without end: a line every two seconds */
    until = loop_now_ms() + 5000;
    for (n = 0, i = 0; loop_now_ms() < until; i++) {
        d.flaps = (uint8_t)(i % 101);
        n += fx_until(&f, a, &d, &fsd1, "$CQDLH1:", line, sizeof line, 40) == 0;
    }
    T_ASSERT(n >= 1 && n <= 4);
    d.flaps = 15;
    d.lights = V2_LIGHT_NAV | V2_LIGHT_BEACON;
    (void)fx_until(&f, a, &d, NULL, "", NULL, 0, 4500);

    T_CASE("v2srv aircraft configuration: a plaintext pilot that comes later asks for it");
    login_pilot(&f.e, &fsd2, "FSD2", 1001, 101);
    tc_send(&f.e, &fsd2, "@N:FSD2:1200:1:53.42000:-6.27000:3000:0:0:0");
    tc_send(&f.e, &fsd2, "$CQFSD2:DLH1:ACC:{\"request\":\"full\"}");
    T_EQ_INT(fx_until(&f, a, &d, &fsd2, "$CQDLH1:FSD2:ACC:", line, sizeof line, FX_WAIT_MS), 0);
    T_EQ_STR(line + strlen("$CQDLH1:FSD2:ACC:"), full + strlen("$CQDLH1:FSD1:ACC:"));

    T_CASE("v2srv aircraft configuration: between plaintext pilots nothing changes");
    while (fx_take(&fsd2, "$CQ", line, sizeof line) == 0)
        ;
    tc_send(&f.e, &fsd1, odd);
    T_EQ_INT(fx_until(&f, a, &d, &fsd2, "$CQFSD1:", line, sizeof line, FX_WAIT_MS), 0);
    T_EQ_STR(line, odd);
    tc_send(&f.e, &fsd1, "$CQFSD1:FSD2:ACC:not json");
    T_EQ_INT(fx_until(&f, a, &d, &fsd2, "$CQFSD1:", line, sizeof line, FX_WAIT_MS), 0);
    T_EQ_STR(line, "$CQFSD1:FSD2:ACC:not json");
    tc_send(&f.e, &fsd2, "$CQFSD2:FSD1:ACC:{\"request\":\"full\"}");
    T_EQ_INT(fx_until(&f, a, &d, &fsd1, "$CQFSD2:", line, sizeof line, FX_WAIT_MS), 0);
    T_EQ_STR(line, "$CQFSD2:FSD1:ACC:{\"request\":\"full\"}");
    tc_close(&fsd2);
    T_EQ_INT(f.t[0].msgs[V2_MSG_QUERY], 0); /* the v2 client heard nothing of all this */

    T_CASE("v2srv aircraft configuration: a v2 pilot that comes back is told of again");
    v2c_stop(a, tp_driver_now());
    T_EQ_INT(fx_until(&f, NULL, NULL, &fsd1, "#DPDLH1", line, sizeof line, FX_WAIT_MS), 0);
    while (fx_take(&fsd1, "$CQ", line, sizeof line) == 0)
        ;
    a = fx_client(&f, "DLH1", 1000);
    until = loop_now_ms() + FX_WAIT_MS;
    while (!v2c_online(a) && loop_now_ms() < until)
        fx_pump(&f, 1);
    T_EQ_INT(fx_until(&f, a, &d, &fsd1, "$CQDLH1:", line, sizeof line, FX_WAIT_MS), 0);
    T_EQ_STR(line + strlen("$CQDLH1:@94836:ACC:"), full + strlen("$CQDLH1:FSD1:ACC:"));

    T_CASE("v2srv aircraft configuration: a v2 client of an earlier build answers for itself");
    client_caps = V2C_CAPS & ~(uint64_t)V2_CAP_AIRCRAFT_CONFIG;
    old = fx_client(&f, "OLD1", 1000);
    client_caps = V2C_CAPS;
    until = loop_now_ms() + FX_WAIT_MS;
    while (!v2c_online(old) && loop_now_ms() < until)
        fx_pump(&f, 1);
    tc_send(&f.e, &fsd1, "$CQFSD1:OLD1:CAPS");
    tc_send(&f.e, &fsd1, "$CQFSD1:OLD1:ACC:{\"request\":\"full\"}");
    until = loop_now_ms() + FX_WAIT_MS;
    while (f.t[2].msgs[V2_MSG_QUERY] < 2 && loop_now_ms() < until)
        (void)fx_until(&f, old, &none, NULL, "", NULL, 0, 1);
    T_EQ_INT(f.t[2].msgs[V2_MSG_QUERY], 2);
    T_EQ_INT(fx_until(&f, old, &d, &fsd1, "$CQOLD1:", line, sizeof line, 500), -1);
    T_EQ_INT(fx_take(&fsd1, "$CROLD1:", line, sizeof line), -1);

    T_CASE("v2srv aircraft configuration: whoever comes when nobody was there gets all of it");
    tc_close(&fsd1);
    until = loop_now_ms() + FX_WAIT_MS;
    while (fsd_real_online(f.e.srv) > 0 && loop_now_ms() < until)
        fx_pump(&f, 1);
    (void)fx_until(&f, a, &d, NULL, "", NULL, 0, 100);
    login_pilot(&f.e, &fsd1, "FSD1", 1001, 101);
    tc_send(&f.e, &fsd1, "@N:FSD1:1200:1:53.42000:-6.27000:3000:0:0:0");
    d.flaps = 0; /* and what changed since the last one went out */
    T_EQ_INT(fx_until(&f, a, &d, &fsd1, "$CQDLH1:", line, sizeof line, FX_WAIT_MS), 0);
    T_ASSERT(strstr(line, "{\"config\":{\"is_full_data\":true,\"lights\":") != NULL);
    tc_close(&fsd1);
    fx_end(&f);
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
    db = store_open(":memory:");
    T_ASSERT(db != NULL);
    if (db == NULL)
        return;
    for (i = 1000; i <= 1001; i++) {
        store_user u;
        memset(&u, 0, sizeof u);
        u.cid = i;
        memcpy(u.first_name, "User", 5);
        memcpy(u.password_hash, "x", 2);
        u.network_rating = 5;
        T_EQ_INT(store_user_create(db, &u), 0);
    }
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

/* ---- names of sessions without a binding ----------------------------------------------------- */

/* The SESSION_NAMEs one client was sent. */
typedef struct {
    uint64_t to;
    int names;
    uint64_t last;
    char label[V2_LABEL_MAX + 1];
} name_tap;

static void on_name_tap(void *ud, uint64_t session, const uint8_t *msg, size_t n)
{
    name_tap *nt = ud;
    v2_msg m;
    if (session != nt->to || v2_msg_decode(slice_make((const char *)msg, n), &m) != V2_MSG_OK ||
        m.type != V2_MSG_SESSION_NAME)
        return;
    nt->names++;
    nt->last = m.u.name.session;
    memcpy(nt->label, m.u.name.label.p, m.u.name.label.n);
    nt->label[m.u.name.label.n] = '\0';
}

static void relabel(tcl *t, const char *label)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_LABEL_SET);
    m.u.label_set.label = slice_cstr(label);
    T_EQ_INT(v2c_send(t->c, &m), 0);
}

/* ---- pressure altitude ----------------------------------------------------------------------- */

/* The difference t shows for a session now, rounded; -99999 if not in view. */
static int shown_pdelta(tcl *t, uint64_t session)
{
    const v2c_aircraft *a = v2c_find_session(t->c, session);
    double d;
    if (a == NULL)
        return -99999;
    d = v2c_pdelta_at(&a->pdelta, v2c_network_ms(t->c, sim_node_now(t->n)));
    return (int)(d < 0 ? d - 0.5 : d + 0.5);
}

static void set_pdelta(tcl *t, double ft) { v2c_set_pressure_delta(t->c, ft, sim_node_now(t->n)); }

static int send_pdelta(tcl *t, uint32_t handle, int32_t ft)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_PRESSURE_DELTA);
    m.u.pdelta.handle = handle;
    m.u.pdelta.delta_ft = ft;
    return v2c_send(t->c, &m);
}

typedef struct {
    uint64_t to;
    int n;
} pdelta_tap;

static void on_pdelta_tap(void *ud, uint64_t session, const uint8_t *msg, size_t n)
{
    pdelta_tap *pt = ud;
    v2_msg m;
    if (session == pt->to && v2_msg_decode(slice_make((const char *)msg, n), &m) == V2_MSG_OK &&
        (m.type == V2_MSG_PRESSURE_DELTA || m.type == V2_MSG_GROUND))
        pt->n++;
}

static void test_pressure(void)
{
    h2 h;
    pdelta_tap pt;
    tcl *a, *b, *old, *atc, *late;
    int i, n;
    static const uint8_t beyond[] = {0x15, 0x00, 0x00, 0x00, 0x27, 0x11}; /* 10001 ft */
    v2_msg m;
    T_CASE("v2srv pressure altitude reaches whoever sees the aircraft");
    memset(&pt, 0, sizeof pt);
    h_init(&h, 43);
    h.sn->ep = NULL;
    v2srv_stop(h.v);
    h.cfg.msg_tap = on_pdelta_tap;
    h.cfg.msg_tap_ud = &pt;
    h_server(&h);
    a = h_client(&h, 1004, "pw", "DLH1", V2_ROLE_PILOT, 1);
    b = h_client(&h, 1005, "pw", "DLH2", V2_ROLE_PILOT, 1);
    atc = h_client(&h, 1006, "pw", "EIDW_TWR", V2_ROLE_ATC, 4);
    client_caps = V2_CAP_SESSION_NAMES;
    old = h_client(&h, 1007, "pw", "OLD1", V2_ROLE_PILOT, 1); /* a client of an earlier build */
    client_caps = V2C_CAPS;
    set_pdelta(a, 359); /* before it is online: sent then */
    run_for(&h, 2 * SEC);
    T_ASSERT(a->online && b->online && atc->online && old->online);
    pt.to = old->session;
    fly(a, 53.42, -6.27, 1000.0, 0.0);
    fly(b, 53.44, -6.27, 1000.0, 0.0);
    fly(old, 53.46, -6.27, 1000.0, 0.0);
    run_for(&h, 3 * SEC);
    T_EQ_INT(shown_pdelta(b, a->session), 359); /* the first one at once */
    T_EQ_INT(shown_pdelta(a, b->session), 0);   /* never gave one */
    T_EQ_INT(b->pdeltas, 1);
    T_ASSERT(v2c_find_session(old->c, a->session) != NULL);

    T_CASE("v2srv a change of pressure altitude is eased in, a small one not sent");
    set_pdelta(a, 370);
    run_for(&h, 5 * SEC);
    T_EQ_INT(b->pdeltas, 1);
    set_pdelta(a, 559);
    for (i = 0; i < 50 && b->pdeltas == 1; i++)
        run_for(&h, 50 * MS);
    T_EQ_INT(b->pdeltas, 2);
    run_for(&h, 1 * SEC);
    n = shown_pdelta(b, a->session);
    T_ASSERT(n > 359 + 20 && n < 559 - 80);
    run_for(&h, 1 * SEC);
    T_ASSERT(shown_pdelta(b, a->session) > n);
    run_for(&h, 3 * SEC);
    T_EQ_INT(shown_pdelta(b, a->session), 559);

    T_CASE("v2srv someone who comes later sees the pressure altitude");
    late = h_client(&h, 1009, "pw", "DLH9", V2_ROLE_PILOT, 1);
    run_for(&h, 1 * SEC);
    T_ASSERT(late->online);
    fly(late, 53.40, -6.27, 1000.0, 0.0);
    run_for(&h, 3 * SEC);
    T_EQ_INT(shown_pdelta(late, a->session), 559);
    T_EQ_INT(late->pdeltas, 1);

    T_CASE("v2srv pressure altitude: a flood reaches the others at most every three seconds");
    n = b->pdeltas;
    for (i = 0; i < 300; i++) {
        T_EQ_INT(send_pdelta(a, 0, i % 2 ? 1000 : -1000), 0);
        run_for(&h, 100 * MS);
    }
    run_for(&h, 9 * SEC);
    T_ASSERT(b->pdeltas - n >= 2 && b->pdeltas - n <= 12);
    T_EQ_INT(shown_pdelta(b, a->session), 1000); /* the last word counts */
    T_EQ_INT(count_errors(a, V2_EC_RATE_LIMITED), 0);
    T_EQ_INT(send_pdelta(a, 0, 2000), 0);
    run_for(&h, 200 * MS);
    T_EQ_INT(send_pdelta(a, 0, 1000), 0); /* too early: kept, and told once it may be */
    run_for(&h, 1500 * MS);
    T_ASSERT(shown_pdelta(b, a->session) > 1000);
    run_for(&h, 9 * SEC);
    T_EQ_INT(shown_pdelta(b, a->session), 1000);

    T_CASE("v2srv pressure altitude: only the own aircraft's, only possible values");
    T_ASSERT(send_pdelta(a, 0, V2_PDELTA_MAX_FT + 1) != 0);
    T_ASSERT(v2_msg_decode(slice_make((const char *)beyond, sizeof beyond), &m) != V2_MSG_OK);
    T_EQ_INT(send_pdelta(b, v2c_find_session(b->c, a->session)->handle, 5000), 0);
    T_EQ_INT(send_pdelta(atc, 0, 5000), 0);
    run_for(&h, 5 * SEC);
    T_EQ_INT(count_errors(b, V2_EC_NOT_AUTHORIZED), 1);
    T_EQ_INT(count_errors(atc, V2_EC_NOT_AUTHORIZED), 1);
    T_EQ_INT(shown_pdelta(late, a->session), 1000);
    T_EQ_INT(shown_pdelta(a, b->session), 0);
    T_EQ_INT(pt.n, 0); /* the earlier client was never bothered */

    T_CASE("v2srv pressure altitude after a resume, on both sides");
    set_pdelta(a, 700);
    run_for(&h, 9 * SEC);
    T_EQ_INT(shown_pdelta(b, a->session), 700);
    a->n->out.down = a->n->in_down = 1;
    run_for(&h, 40 * SEC);
    a->n->out.down = a->n->in_down = 0;
    run_for(&h, 25 * SEC);
    T_EQ_INT(a->resumed, 1);
    T_EQ_INT(shown_pdelta(b, a->session), 700);
    b->n->out.down = b->n->in_down = 1;
    run_for(&h, 40 * SEC);
    b->n->out.down = b->n->in_down = 0;
    run_for(&h, 25 * SEC);
    T_EQ_INT(b->resumed, 1);
    T_EQ_INT(shown_pdelta(b, a->session), 700);
    /* withdrawn while only the client believed itself offline: the server
     * still has the old value when the new connection takes over */
    a->n->in_down = 1;
    for (i = 0; i < 100 && v2c_online(a->c); i++)
        run_for(&h, 1 * SEC);
    set_pdelta(a, 0);
    a->n->in_down = 0;
    run_for(&h, 15 * SEC);
    T_EQ_INT(a->resumed, 2);
    T_EQ_INT(shown_pdelta(b, a->session), 0);
    set_pdelta(a, 1e9); /* nonsense from the host is none */
    run_for(&h, 5 * SEC);
    T_EQ_INT(shown_pdelta(b, a->session), 0);

    T_CASE("v2srv pressure altitude is not sent to a server of an earlier build");
    n = (int)a->c->st.messages_tx;
    a->c->server_caps &= ~(uint64_t)V2_CAP_PRESSURE_DELTA;
    set_pdelta(a, 900);
    run_for(&h, 9 * SEC);
    T_EQ_INT((int)a->c->st.messages_tx, n);
    T_EQ_INT(shown_pdelta(b, a->session), 0);
    h_free(&h);
}

/* ---- ground elevation ------------------------------------------------------------------------ */

/* The terrain t shows below a session now, rounded; -99999 if not in view. */
static int shown_ground(tcl *t, uint64_t session)
{
    const v2c_aircraft *a = v2c_find_session(t->c, session);
    double ft;
    if (a == NULL)
        return -99999;
    if (!v2c_ground_at(&a->ground, v2c_network_ms(t->c, sim_node_now(t->n)), &ft))
        return NO_GROUND;
    return (int)(ft < 0 ? ft - 0.5 : ft + 0.5);
}

static void set_ground(tcl *t, double ground_ft, double height_ft)
{
    v2c_set_ground(t->c, 1, ground_ft, ground_ft + height_ft, sim_node_now(t->n));
}

static int send_ground(tcl *t, uint32_t handle, uint8_t known, int32_t ft)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_GROUND);
    m.u.ground.handle = handle;
    m.u.ground.known = known;
    m.u.ground.ground_ft = ft;
    return v2c_send(t->c, &m);
}

static void test_ground(void)
{
    h2 h;
    pdelta_tap pt;
    tcl *a, *b, *old, *atc, *late;
    int i, n;
    static const uint8_t beyond[] = {0x16, 0x00, 0x01, 0x00, 0x00, 0x75, 0x31}; /* 30001 ft */
    static const uint8_t none_ft[] = {0x16, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05}; /* none, yet 5 ft */
    v2_msg m;
    T_CASE("v2srv the terrain below a low aircraft reaches whoever sees it");
    memset(&pt, 0, sizeof pt);
    h_init(&h, 44);
    h.sn->ep = NULL;
    v2srv_stop(h.v);
    h.cfg.msg_tap = on_pdelta_tap;
    h.cfg.msg_tap_ud = &pt;
    h_server(&h);
    a = h_client(&h, 1004, "pw", "DLH1", V2_ROLE_PILOT, 1);
    b = h_client(&h, 1005, "pw", "DLH2", V2_ROLE_PILOT, 1);
    atc = h_client(&h, 1006, "pw", "EIDW_TWR", V2_ROLE_ATC, 4);
    client_caps = V2C_CAPS & ~(uint64_t)V2_CAP_GROUND;
    old = h_client(&h, 1007, "pw", "OLD1", V2_ROLE_PILOT, 1); /* a client of an earlier build */
    client_caps = V2C_CAPS;
    set_ground(a, 0, 8); /* before it is online: sent then. 0 ft is a terrain */
    run_for(&h, 2 * SEC);
    T_ASSERT(a->online && b->online && atc->online && old->online);
    pt.to = old->session;
    fly(a, 53.42, -6.27, 1000.0, 0.0);
    fly(b, 53.44, -6.27, 1000.0, 0.0);
    fly(old, 53.46, -6.27, 1000.0, 0.0);
    run_for(&h, 3 * SEC);
    T_EQ_INT(shown_ground(b, a->session), 0);
    T_EQ_INT(shown_ground(a, b->session), NO_GROUND); /* never gave one */
    T_EQ_INT(b->grounds, 1);
    T_ASSERT(v2c_find_session(old->c, a->session) != NULL);

    T_CASE("v2srv a change of the terrain is eased in, a small one not sent");
    set_ground(a, 1.4, 8);
    run_for(&h, 4 * SEC);
    T_EQ_INT(b->grounds, 1);
    set_ground(a, 200, 8);
    for (i = 0; i < 100 && b->grounds == 1; i++)
        run_for(&h, 20 * MS);
    T_EQ_INT(b->grounds, 2);
    run_for(&h, 300 * MS);
    n = shown_ground(b, a->session);
    T_ASSERT(n > 20 && n < 180);
    run_for(&h, 1 * SEC);
    T_EQ_INT(shown_ground(b, a->session), 200);

    T_CASE("v2srv someone who comes later sees the terrain");
    late = h_client(&h, 1009, "pw", "DLH9", V2_ROLE_PILOT, 1);
    run_for(&h, 1 * SEC);
    T_ASSERT(late->online);
    fly(late, 53.40, -6.27, 1000.0, 0.0);
    run_for(&h, 3 * SEC);
    T_EQ_INT(shown_ground(late, a->session), 200);
    T_EQ_INT(late->grounds, 1);

    T_CASE("v2srv the terrain only while the aircraft is low");
    set_ground(a, 200, 499);
    run_for(&h, 3 * SEC);
    T_EQ_INT(shown_ground(b, a->session), 200);
    set_ground(a, 200, 500);
    run_for(&h, 3 * SEC);
    T_EQ_INT(shown_ground(b, a->session), NO_GROUND);
    n = b->grounds;
    for (i = 0; i < 30; i++) { /* cruising over hills: nobody hears of them */
        set_ground(a, 100.0 * i, 30000);
        run_for(&h, 200 * MS);
    }
    T_EQ_INT(b->grounds, n);
    set_ground(a, -11, 300); /* down again, elsewhere: at once, not eased from the old one */
    for (i = 0; i < 150 && b->grounds == n; i++)
        run_for(&h, 20 * MS);
    T_EQ_INT(shown_ground(b, a->session), -11);
    v2c_set_ground(a->c, 0, 200, 210, sim_node_now(a->n)); /* the simulator says nothing any more */
    run_for(&h, 3 * SEC);
    T_EQ_INT(shown_ground(b, a->session), NO_GROUND);

    T_CASE("v2srv a flood of terrain is held to the limit");
    n = b->grounds;
    for (i = 0; i < 100; i++) {
        T_EQ_INT(send_ground(a, 0, i % 3 != 0, i % 3 != 0 ? i * 10 : 0), 0);
        run_for(&h, 100 * MS);
    }
    run_for(&h, 3 * SEC);
    T_ASSERT(b->grounds - n >= 4 && b->grounds - n <= 14); /* 13 s: once in a pass */
    T_EQ_INT(shown_ground(b, a->session), NO_GROUND); /* the last word counts: 99 % 3 == 0 */
    T_EQ_INT(count_errors(a, V2_EC_RATE_LIMITED), 0);

    /* a client that does not hold small changes back: the server does */
    T_EQ_INT(send_ground(a, 0, 1, 300), 0);
    run_for(&h, 3 * SEC);
    T_EQ_INT(shown_ground(b, a->session), 300);
    T_EQ_INT(send_ground(a, 0, 1, 301), 0);
    run_for(&h, 3 * SEC);
    T_EQ_INT(shown_ground(b, a->session), 300);
    T_EQ_INT(send_ground(a, 0, 0, 0), 0);
    run_for(&h, 3 * SEC);

    T_CASE("v2srv the terrain: only below the own aircraft, only possible values");
    T_ASSERT(send_ground(a, 0, 1, V2_GROUND_MAX_FT + 1) != 0);
    T_ASSERT(send_ground(a, 0, 0, 5) != 0);
    T_ASSERT(v2_msg_decode(slice_make((const char *)beyond, sizeof beyond), &m) != V2_MSG_OK);
    T_ASSERT(v2_msg_decode(slice_make((const char *)none_ft, sizeof none_ft), &m) != V2_MSG_OK);
    T_EQ_INT(send_ground(b, v2c_find_session(b->c, a->session)->handle, 1, 5000), 0);
    T_EQ_INT(send_ground(atc, 0, 1, 5000), 0);
    run_for(&h, 3 * SEC);
    T_EQ_INT(count_errors(b, V2_EC_NOT_AUTHORIZED), 1);
    T_EQ_INT(count_errors(atc, V2_EC_NOT_AUTHORIZED), 1);
    T_EQ_INT(shown_ground(late, a->session), NO_GROUND);
    T_EQ_INT(shown_ground(a, b->session), NO_GROUND);
    T_EQ_INT(pt.n, 0); /* the earlier client was never bothered */

    T_CASE("v2srv the terrain after a resume, on both sides");
    set_ground(a, 242, 8);
    run_for(&h, 3 * SEC);
    T_EQ_INT(shown_ground(b, a->session), 242);
    b->n->out.down = b->n->in_down = 1;
    run_for(&h, 40 * SEC);
    b->n->out.down = b->n->in_down = 0;
    run_for(&h, 25 * SEC);
    T_EQ_INT(b->resumed, 1);
    T_EQ_INT(shown_ground(b, a->session), 242);
    /* it climbed away while the server still had the old value */
    a->n->in_down = 1;
    for (i = 0; i < 100 && v2c_online(a->c); i++)
        run_for(&h, 1 * SEC);
    set_ground(a, 242, 3000);
    a->n->in_down = 0;
    run_for(&h, 15 * SEC);
    T_EQ_INT(a->resumed, 1);
    T_EQ_INT(shown_ground(b, a->session), NO_GROUND);

    T_CASE("v2srv nonsense from the host is no terrain, and earlier servers get none");
    set_ground(a, 1e9, 8);
    run_for(&h, 3 * SEC);
    T_EQ_INT(shown_ground(b, a->session), NO_GROUND);
    v2c_set_ground(a->c, 1, strtod("nan", NULL), 100, sim_node_now(a->n));
    run_for(&h, 3 * SEC);
    T_EQ_INT(shown_ground(b, a->session), NO_GROUND);
    set_ground(a, 5000, -5000); /* far below its terrain */
    run_for(&h, 3 * SEC);
    T_EQ_INT(shown_ground(b, a->session), NO_GROUND);
    n = (int)a->c->st.messages_tx;
    a->c->server_caps &= ~(uint64_t)V2_CAP_GROUND;
    set_ground(a, 242, 8);
    run_for(&h, 3 * SEC);
    T_EQ_INT((int)a->c->st.messages_tx, n);
    h_free(&h);
}

/* t logs off, and another run of the program logs in from its address. */
static void login_again(h2 *h, tcl *t, int cid, const char *label, uint8_t role, uint8_t rating)
{
    v2c_config cc;
    v2c_stop(t->c, sim_node_now(t->n));
    run_for(h, 300 * MS);
    t->n->ep = NULL;
    v2c_free(t->c);
    v2c_config_defaults(&cc);
    cc.servers[0].addr = h->saddr;
    memcpy(cc.servers[0].pub, h->key.pub, 32);
    cc.nservers = 1;
    cc.cid = (uint32_t)cid;
    cc.secret = "pw";
    cc.label = label;
    cc.role = role;
    cc.rating = rating;
    cc.random = sim_random_cb;
    cc.random_ud = &h->sm;
    cc.on_event = on_cev;
    cc.ud = t;
    t->c = v2c_new(&cc, sim_node_now(t->n));
    T_ASSERT(t->c != NULL);
    t->n->ep = v2c_endpoint(t->c);
    T_EQ_INT(v2c_start(t->c, sim_node_now(t->n)), 0);
}

static void test_names(void)
{
    h2 h;
    name_tap nt;
    tcl *p, *close_by, *sup, *sup2, *old;
    uint8_t kind;
    uint64_t first;
    v2_msg m;
    int i;
    T_CASE("v2srv a message from someone out of view brings the callsign");
    memset(&nt, 0, sizeof nt);
    h_init(&h, 41);
    h.sn->ep = NULL;
    v2srv_stop(h.v);
    h.cfg.msg_tap = on_name_tap;
    h.cfg.msg_tap_ud = &nt;
    h.cfg.login_burst = 0; /* one client logs in many times below */
    h_server(&h);
    p = h_client(&h, 1004, "pw", "DLH1", V2_ROLE_PILOT, 1);
    close_by = h_client(&h, 1005, "pw", "DLH2", V2_ROLE_PILOT, 1);
    sup = h_client(&h, 1000, "pw", "ABC_SUP", V2_ROLE_ATC, 11);
    sup2 = h_client(&h, 1006, "pw", "EIDW_TWR", V2_ROLE_ATC, 4);
    client_caps = 0;
    old = h_client(&h, 1007, "pw", "OLD1", V2_ROLE_PILOT, 1); /* a client of an earlier build */
    client_caps = V2C_CAPS;
    run_for(&h, 2 * SEC);
    T_ASSERT(p->online && close_by->online && sup->online && sup2->online && old->online);
    nt.to = p->session;
    fly(p, 53.42, -6.27, 1000.0, 0.0);
    fly(close_by, 53.44, -6.27, 1000.0, 0.0);
    run_for(&h, 3 * SEC);
    /* in view: the binding names it, nothing more is sent */
    T_EQ_INT(send_text(close_by, V2_DEST_SESSION, p->session, "near"), 0);
    run_for(&h, 1 * SEC);
    T_EQ_STR(p->from_cs, "DLH2");
    T_EQ_INT(nt.names, 0);
    /* out of view: named before the first message, once */
    T_ASSERT(v2c_callsign(p->c, sup->session, NULL) == NULL);
    T_EQ_INT(send_text(sup, V2_DEST_SESSION, p->session, "one"), 0);
    run_for(&h, 1 * SEC);
    T_EQ_STR(p->from_cs, "ABC_SUP");
    T_EQ_INT(p->from_kind, V2_ROLE_ATC);
    T_EQ_INT(nt.names, 1);
    T_EQ_INT((long long)nt.last, (long long)sup->session);
    T_EQ_INT(send_text(sup, V2_DEST_SESSION, p->session, "two"), 0);
    run_for(&h, 1 * SEC);
    T_EQ_STR(p->texts, "near|one|two|");
    T_EQ_INT(nt.names, 1);
    T_EQ_INT(p->msgs[V2_MSG_SESSION_NAME], 0); /* the core keeps it */
    /* itself, the server and a stranger */
    T_EQ_STR(v2c_callsign(p->c, p->session, &kind), "DLH1");
    T_EQ_INT(kind, V2_ROLE_PILOT);
    T_ASSERT(v2c_callsign(p->c, 0, NULL) == NULL);
    T_ASSERT(v2c_callsign(p->c, sup2->session, NULL) == NULL);
    /* an earlier client gets the message alone */
    nt.to = old->session;
    nt.names = 0;
    T_EQ_INT(send_text(sup, V2_DEST_SESSION, old->session, "hi"), 0);
    run_for(&h, 1 * SEC);
    T_EQ_STR(old->texts, "hi|");
    T_EQ_INT(nt.names, 0);

    T_CASE("v2srv a callsign passed on names the new session, and both keep their own");
    nt.to = p->session;
    first = sup->session;
    run_for(&h, 5 * SEC);
    relabel(sup, "XYZ_SUP");
    run_for(&h, 1 * SEC);
    relabel(sup2, "ABC_SUP");
    run_for(&h, 1 * SEC);
    T_EQ_INT(send_text(sup2, V2_DEST_SESSION, p->session, "three"), 0);
    run_for(&h, 1 * SEC);
    T_EQ_STR(p->from_cs, "ABC_SUP");
    T_EQ_INT((long long)p->text_from, (long long)sup2->session);
    T_EQ_INT(send_text(sup, V2_DEST_SESSION, p->session, "four"), 0);
    run_for(&h, 1 * SEC);
    T_EQ_STR(p->from_cs, "XYZ_SUP");
    T_EQ_INT(nt.names, 2);
    T_EQ_STR(v2c_callsign(p->c, sup2->session, NULL), "ABC_SUP");

    T_CASE("v2srv a flight plan brings its aircraft's callsign; an error names nobody");
    nt.to = sup->session;
    nt.names = 0;
    file_plan(close_by, "NIMAT L15");
    run_for(&h, 1 * SEC);
    T_EQ_INT(sup->fps, 1);
    T_EQ_STR(sup->fp_cs, "DLH2");
    T_EQ_INT(nt.names, 1);
    nt.to = p->session;
    nt.names = 0;
    v2_msg_init(&m, V2_MSG_KILL); /* refused: a pilot; the ERROR's subject is what it asked */
    m.u.kill.target = old->session;
    T_EQ_INT(v2c_send(p->c, &m), 0);
    v2_msg_init(&m, V2_MSG_QUERY); /* "is that a controller?": answered by the server */
    m.u.query.to.kind = V2_DEST_SERVER;
    m.u.query.kind = V2_Q_ATC;
    m.u.query.target = old->session;
    T_EQ_INT(v2c_send(p->c, &m), 0);
    run_for(&h, 1 * SEC);
    T_EQ_INT(count_errors(p, V2_EC_NOT_AUTHORIZED), 1);
    T_EQ_INT(p->msgs[V2_MSG_REPLY], 1);
    T_EQ_INT(nt.names, 0);

    T_CASE("v2srv names are kept within bounds and told again after they ran out");
    for (i = 0; i < (int)V2_SESSION_NAMES; i++) {
        /* a new session each time */
        login_again(&h, sup, 1000, "XYZ_SUP", V2_ROLE_ATC, 11);
        run_for(&h, 700 * MS);
        T_ASSERT(v2c_online(sup->c));
        T_EQ_INT(send_text(sup, V2_DEST_SESSION, p->session, "x"), 0);
        run_for(&h, 200 * MS);
        if (strcmp(p->from_cs, "XYZ_SUP") != 0 || p->text_from != sup->session)
            t_fail(__FILE__, __LINE__, "login %d is not named", i);
    }
    T_ASSERT(first != sup->session);
    T_EQ_INT(nt.names, (int)V2_SESSION_NAMES);
    T_EQ_INT(send_text(sup2, V2_DEST_SESSION, p->session, "five"), 0);
    run_for(&h, 1 * SEC);
    T_EQ_STR(p->from_cs, "ABC_SUP");
    T_EQ_INT(nt.names, (int)V2_SESSION_NAMES + 1); /* it had dropped out */

    T_CASE("v2srv a resumed client is told again on its new connection");
    nt.names = 0;
    p->n->out.down = p->n->in_down = 1;
    run_for(&h, 40 * SEC);
    p->n->out.down = p->n->in_down = 0;
    run_for(&h, 20 * SEC);
    T_ASSERT(v2c_online(p->c));
    T_EQ_INT(p->resumed, 1);
    T_EQ_INT((long long)p->session, (long long)nt.to);
    T_EQ_INT(send_text(sup2, V2_DEST_SESSION, p->session, "six"), 0);
    run_for(&h, 1 * SEC);
    T_EQ_STR(p->from_cs, "ABC_SUP");
    T_EQ_INT(nt.names, 1);
    /* only the client hears nothing any more: it is back before the server
     * gave the old connection up, which the new one takes over */
    p->n->in_down = 1;
    for (i = 0; i < 100 && v2c_online(p->c); i++)
        run_for(&h, 1 * SEC);
    T_ASSERT(!v2c_online(p->c));
    p->n->in_down = 0;
    run_for(&h, 5 * SEC);
    T_ASSERT(v2c_online(p->c));
    T_EQ_INT(p->resumed, 2);
    nt.names = 0;
    T_EQ_INT(send_text(sup2, V2_DEST_SESSION, p->session, "seven"), 0);
    run_for(&h, 1 * SEC);
    T_EQ_STR(p->from_cs, "ABC_SUP");
    T_EQ_INT(nt.names, 1);
    h_free(&h);
}

/* A server started again has the network time it had: Unix time when it
 * starts, and not in whole seconds (each start would be off by up to one). */
static void test_net_epoch(void)
{
    h2 h;
    int64_t first = 0, off;
    int i;
    T_CASE("v2srv: network time stays the same over server restarts");
    h_init(&h, 95);
    h.sn->ep = NULL;
    v2srv_stop(h.v);
    h.v = NULL;
    h.cfg.net_epoch = 1;
    h.cfg.unix_ms = NULL; /* the real clocks */
    h.cfg.clock = NULL;
    for (i = 0; i < 4; i++) {
        v2srv *v = v2srv_start(&h.cfg, NULL, NULL, NULL);
        T_ASSERT(v != NULL);
        off = v2srv_net_offset_us(v);
        v2srv_stop(v);
        if (i == 0)
            first = off;
        T_ASSERT(off - first < 100000 && first - off < 100000);
        off += loop_now_us();
        T_ASSERT(off / 1000000 - (int64_t)time(NULL) <= 1 && (int64_t)time(NULL) - off / 1000000 <= 1);
        thread_sleep_ms(270);
    }
    h_free(&h);
}

/* What the client core told its owner about time and states, in order. */
static char time_log[256];
static void time_event(void *ud, v2c *c, const v2c_event *ev)
{
    size_t n = strlen(time_log);
    (void)ud;
    (void)c;
    if (ev->type == V2C_EV_TIME)
        (void)snprintf(time_log + n, sizeof time_log - n, "time %+d ", ev->code);
    else if (ev->type == V2C_EV_STATE)
        (void)snprintf(time_log + n, sizeof time_log - n, "state %s ", ev->ac->label);
}

static void time_sample(v2c *c, int64_t offset, uint64_t rtt)
{
    tp_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = TP_EV_TIME_SAMPLE;
    ev.user = c;
    ev.offset_us = ev.sample_offset_us = offset;
    ev.rtt_us = ev.sample_rtt_us = rtt;
    v2c_dispatch(NULL, &ev);
}

/* A connection to a server whose time is 0.78 s ahead: the kept aircraft
 * stays where it is, one the new server sends waits for the time. */
static void test_time(void)
{
    h2 h;
    tcl *a, *b, *x;
    v2c_aircraft *kept, *sent;
    v2_motion m;
    v2_pose was, p;
    uint64_t now;
    int64_t off;
    double pd, gr;
    int i, k;
    static const int64_t jumps[] = {1, -1, 700, -40000, 50000, 51000, -300000, 2000000, -5000000};
    T_CASE("v2srv: a new connection's network time is settled before anything is timed by it");
    h_init(&h, 96);
    a = h_client(&h, 1003, "pw", "EIN1", V2_ROLE_PILOT, 1);
    b = h_client(&h, 1004, "pw", "BAW1", V2_ROLE_PILOT, 1);
    x = h_client(&h, 1005, "pw", "DLH1", V2_ROLE_PILOT, 1);
    fly(a, 53.42, -6.27, 1000.0, 0.0);
    fly(b, 53.43, -6.27, 1200.0, 120.0);
    fly(x, 53.44, -6.27, 1400.0, 120.0);
    run_for(&h, 5 * SEC);
    kept = v2c_find_session(a->c, b->session);
    sent = v2c_find_session(a->c, x->session);
    T_ASSERT(kept != NULL && kept->have_state && sent != NULL && sent->have_state && v2c_time_valid(a->c));
    a->c->cfg.on_event = time_event;
    time_log[0] = '\0';
    now = tp_endpoint_now(a->c->ep);
    off = v2c_clock_of(a->c)->to_us;
    T_EQ_INT(v2c_pose(a->c, kept, now, &was), 0);
    /* its pressure altitude and the terrain below it are changing as well */
    kept->pdelta.from = kept->ground.from = 0.0;
    kept->pdelta.to = kept->ground.to = 100.0;
    kept->pdelta.t0 = kept->ground.t0 = v2c_network_ms(a->c, now) - 400u;
    kept->pdelta.known = kept->ground.known = 1;
    pd = v2c_pdelta_at(&kept->pdelta, v2c_network_ms(a->c, now));
    T_ASSERT(v2c_ground_at(&kept->ground, v2c_network_ms(a->c, now), &gr) && fabs(gr - 40.0) < 0.2);
    a->c->time_set = 0; /* as TP_EV_ESTABLISHED does */
    a->c->time_kept = 1;
    a->c->time_samples = 0;
    m = sent->m;
    m.t0 += 780;
    m.seq++;
    sent->have_state = 0; /* the new server has bound it, and sends its state */
    T_EQ_INT(v2c_apply_state(a->c, sent, &m, v2c_network_ms(a->c, now)), 0);
    T_ASSERT(v2c_pose(a->c, sent, now, &p) != 0 && !v2c_time_valid(a->c));
    T_EQ_INT(v2c_set_own(a->c, &m, now), -1);
    time_sample(a->c, off + 1000000, 500000); /* so slow that it may be far off */
    T_ASSERT(!v2c_time_valid(a->c));
    T_EQ_STR(time_log, "");
    time_sample(a->c, off + 780000, 20000);
    T_EQ_STR(time_log, "time +780 state DLH1 ");
    T_ASSERT(v2c_time_valid(a->c));
    T_EQ_INT(v2c_pose(a->c, kept, now, &p), 0);
    T_ASSERT(v2_dist_cm(&was, &p, 0) <= 1);
    T_ASSERT(pd > 0.0 && fabs(v2c_pdelta_at(&kept->pdelta, v2c_network_ms(a->c, now)) - pd) < 0.2);
    T_ASSERT(v2c_ground_at(&kept->ground, v2c_network_ms(a->c, now), &gr) && fabs(gr - 40.0) < 0.2);
    T_EQ_INT(v2c_pose(a->c, sent, now, &p), 0);
    v2_model(&m, v2c_network_ms(a->c, now), &was);
    T_ASSERT(v2_dist_cm(&was, &p, 0) <= 1);

    /* On the connection: eased in. A worse sample of a new one with nothing
     * against the old estimate changes nothing. */
    time_log[0] = '\0';
    time_sample(a->c, off + 790000, 20000);
    T_EQ_STR(time_log, "time +0 ");
    T_EQ_INT((int)(v2c_clock_at(v2c_clock_of(a->c), now) - off), 780000);
    T_EQ_INT((int)(v2c_clock_at(v2c_clock_of(a->c), now + SEC) - off), 790000);
    a->c->time_set = 0;
    a->c->time_samples = 0;
    a->c->time_kept = 1;
    time_sample(a->c, off + 820000, 90000);
    T_EQ_STR(time_log, "time +0 ");
    T_ASSERT(v2c_time_valid(a->c));
    T_EQ_INT((int)(v2c_clock_of(a->c)->to_us - off), 790000);
    time_sample(a->c, off + 791000, 200); /* a better one does */
    T_EQ_INT((int)(v2c_clock_of(a->c)->to_us - off), 791000);
    h_free(&h);

    T_CASE("v2srv: network time is never set back and runs at most 5 % off");
    for (i = 0; i < (int)(sizeof jumps / sizeof jumps[0]); i++) {
        v2c_clock c;
        int64_t last = 0;
        c.from_us = 1000;
        c.to_us = 1000 + jumps[i];
        c.at = SEC;
        T_EQ_INT((int)v2c_clock_at(&c, 0), 1000); /* a thread whose clock was read before */
        for (k = 0; k < 7000; k++) {
            uint64_t t = SEC + (uint64_t)k * 16667u;
            int64_t n = (int64_t)t + v2c_clock_at(&c, t);
            T_ASSERT(k == 0 || (n - last >= 16667 * 95 / 100 - 1 && n - last <= 16667 * 105 / 100 + 1));
            last = n;
        }
        T_EQ_INT((int)v2c_clock_at(&c, 120 * SEC), (int)(1000 + jumps[i]));
    }
}

/* V2SRV_TEST=name runs one case (debugging). */
/* ---- threads ---- */

typedef struct {
    job base; /* must be first */
    mutex_t *mu;
    int *running, *go;
} long_job;

static void long_run(job *j)
{
    long_job *k = (long_job *)j;
    int go = 0;
    mutex_lock(k->mu);
    ++*k->running;
    mutex_unlock(k->mu);
    while (!go) {
        thread_sleep_ms(1);
        mutex_lock(k->mu);
        go = *k->go;
        mutex_unlock(k->mu);
    }
}

static void long_done(job *j) { (void)j; }

/* The server's own pools go by the rules of net/workers.h and net/fjpool.h
 * (test_threads.c): here, that they are connected to them. */
static void test_own_threads(void)
{
    v2srv_config vc;
    v2srv_stats st;
    loop *l = loop_new();
    v2srv *v;
    mutex_t mu;
    long_job k[2];
    int running = 0, go = 0, i, seen;
    long long t = loop_now_ms();
    T_CASE("v2srv starts without threads of its own; they come where the work waits");
    mutex_init(&mu);
    v2srv_config_defaults(&vc);
    vc.listen = "127.0.0.1:0";
    T_EQ_INT(noise_keypair_generate(&vc.key), 0);
    vc.auth = test_auth;
    vc.build_threads = 2;
    vc.hs_threads = 3;
    vc.tick_hz = 1; /* no other deadline soon */
    v = v2srv_start(&vc, l, NULL, NULL);
    T_ASSERT(v != NULL);
    v2srv_service(v);
    v2srv_get_stats(v, &st);
    T_EQ_INT(st.build_threads, 1);
    T_EQ_INT(st.build_threads_max, 3);
    T_EQ_INT(st.hs_threads, 0);
    T_EQ_INT(st.hs_threads_max, 3);
    for (i = 0; i < 2; i++) {
        memset(&k[i], 0, sizeof k[i]);
        k[i].base.run = long_run;
        k[i].base.done = long_done;
        k[i].mu = &mu;
        k[i].running = &running;
        k[i].go = &go;
        workers_submit(v->hsw, &k[i].base);
    }
    for (i = seen = 0; i < 5000 && !seen; i++) {
        thread_sleep_ms(1);
        mutex_lock(&mu);
        seen = running;
        mutex_unlock(&mu);
    }
    T_EQ_INT(seen, 1);
    T_ASSERT(v2srv_timeout_ms(v, 5000) <= WORKERS_GROW_MS);
    v2srv_threads_tick(v, t + 60000, 0);
    v2srv_get_stats(v, &st);
    T_EQ_INT(st.hs_threads, 2);
    fj_alone(v->pool, 1000000);
    v2srv_threads_tick(v, t + 60000 + FJ_LOOK_MS, 100);
    v2srv_get_stats(v, &st);
    T_EQ_INT(st.build_threads, 2);
    mutex_lock(&mu);
    go = 1;
    mutex_unlock(&mu);
    T_CASE("v2srv: at rest all of them leave");
    for (i = 0; i < 5000; i++) {
        v2srv_threads_rest(v);
        loop_run_once(l, 1);
        v2srv_get_stats(v, &st);
        if (st.hs_threads == 0)
            break;
    }
    T_EQ_INT(st.hs_threads, 0);
    T_EQ_INT(st.build_threads, 1);
    v2srv_threads_tick(NULL, 1, 100);
    v2srv_threads_rest(NULL);
    v2srv_stop(v);
    loop_free(l);
    mutex_destroy(&mu);
}

static void run_case(const char *name, void (*fn)(void))
{
    const char *only = getenv("V2SRV_TEST");
    if (only && strcmp(only, name) != 0)
        return;
    if (only)
        fprintf(stderr, "v2srv: %s\n", name);
    fn();
}

/* What the server says to somebody is in the language of their account; to
 * others, and where it has no such language, in English. */
static void test_language(void)
{
    static const struct {
        int cid;
        int last;
    } who[] = {{1777, 1}, {1778, 0}, {1004, 0}};
    h2 h;
    size_t i;
    T_CASE("v2srv: a person reads the language of their account");
    h_init(&h, 5);
    for (i = 0; i < sizeof who / sizeof who[0]; i++) {
        const text_lang l = who[i].last ? TEXT_LANGS - 1 : TEXT_ENGLISH;
        char label[16];
        tcl *c;
        v2_msg m;
        snprintf(label, sizeof label, "EIN%u", (unsigned)i);
        c = h_client(&h, who[i].cid, "pw", label, V2_ROLE_PILOT, 1);
        run_for(&h, 2 * SEC);
        T_ASSERT(c->online);
        v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
        m.u.fp.op = V2_FP_AMEND;
        m.u.fp.subject = c->session + 1u;
        T_EQ_INT(v2c_send(c->c, &m), 0);
        run_for(&h, 1 * SEC);
        T_EQ_INT(count_errors(c, V2_EC_NOT_AUTHORIZED), 1);
        T_EQ_STR(c->error_text, TL(l, server_v2_error_amend_controller));
    }
    /* refused after the right password: in it too */
    {
        tcl *c = h_client(&h, 1777, "pw", "EIDW_TWR", V2_ROLE_ATC, 11);
        run_for(&h, 2 * SEC);
        T_ASSERT(!c->online && c->failed);
        T_EQ_STR(c->fail_text, TL(TEXT_LANGS - 1, server_v2_login_level_too_high));
    }
    h_free(&h);
}

/* What each tick did is kept for a while (v2srv_tick_get). */
static void test_ticks(void)
{
    static h2 h;
    const v2srv_tick *t;
    v2srv_stats st;
    uint64_t last;
    T_CASE("v2srv: the last ticks are kept, by number");
    h_init(&h, 77);
    T_EQ_INT(v2srv_tick_last(h.v), 0);
    T_ASSERT(v2srv_tick_get(h.v, 0) == NULL);
    T_ASSERT(v2srv_tick_get(h.v, 1) == NULL);
    run_for(&h, 1000000);
    last = v2srv_tick_last(h.v);
    T_ASSERT(last >= 25 && last <= 31);
    T_ASSERT(v2srv_tick_get(h.v, last + 1) == NULL); /* not over yet */
    t = v2srv_tick_get(h.v, 1);
    T_ASSERT(t != NULL && t->n == 1 && t->sessions == 0 && t->voice_wait_us == 0);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.tick_time.count, last + 1);
    T_ASSERT(st.tick_period_s > 0.033 && st.tick_period_s < 0.034);
    run_for(&h, 20000000);
    last = v2srv_tick_last(h.v);
    T_ASSERT(last > V2SRV_TICKS);
    T_ASSERT(v2srv_tick_get(h.v, 1) == NULL);
    T_ASSERT(v2srv_tick_get(h.v, last - V2SRV_TICKS) == NULL);
    t = v2srv_tick_get(h.v, last - V2SRV_TICKS + 2);
    T_ASSERT(t != NULL && t->n == last - V2SRV_TICKS + 2);

    T_CASE("v2srv: a server that was held up counts the ticks it left out");
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.ticks_skipped, 0);
    h.sm.now += 500000; /* nobody called it for half a second */
    run_for(&h, 100000);
    v2srv_get_stats(h.v, &st);
    T_ASSERT(st.ticks_skipped >= 13 && st.ticks_skipped <= 16);
    h_free(&h);
}

/* ---- nobody here (cfg.rest) ---- */

#define HOUR (3600 * (uint64_t)SEC)

static void rest_server(h2 *h, uint64_t seed, unsigned demo)
{
    h_init(h, seed);
    h->sn->ep = NULL;
    v2srv_stop(h->v);
    h->cfg.rest = 1;
    h->cfg.demo_pilots = demo;
    h_server(h);
}

static void gone(tcl *t) /* and forgotten: nothing of it is polled any more */
{
    t->n->ep = NULL;
    v2c_free(t->c);
    t->c = NULL;
}

static void test_rest(void)
{
    static h2 h;
    v2srv_stats st, was;
    const v2srv_tick *t;
    uint64_t n, i;
    tcl *p;
    T_CASE("v2srv rest: by default there are always ticks");
    h_init(&h, 81);
    run_for(&h, 20 * SEC);
    T_EQ_INT(v2srv_resting(h.v), 0);
    T_ASSERT(h.v->ntick > 580);
    h_free(&h);
    T_EQ_INT(v2srv_resting(NULL), 1);

    T_CASE("v2srv rest: with nobody there the ticks stop, and the last one is over");
    rest_server(&h, 82, 0);
    run_for(&h, SEC);
    T_EQ_INT(v2srv_resting(h.v), 0); /* not at once */
    run_for(&h, 4 * SEC);
    T_EQ_INT(v2srv_resting(h.v), 1);
    n = h.v->ntick;
    T_ASSERT(n > 50 && n < 100);
    T_EQ_INT(v2srv_tick_last(h.v), n);
    t = v2srv_tick_get(h.v, n);
    T_ASSERT(t != NULL && t->n == n && t->period_us < SEC);
    T_ASSERT(v2srv_tick_get(h.v, n + 1) == NULL);
    run_for(&h, HOUR / 2);
    T_EQ_INT(h.v->ntick, n);
    /* asked again and again, by whatever wakes the loop, it says the same */
    for (i = 0; i < 100; i++)
        T_ASSERT(v2srv_poll(h.v, h.sm.now + i) > h.sm.now + HOUR / 4);
    T_EQ_INT(h.v->ntick, n);

    T_CASE("v2srv rest: the first tick after the sleep is not late, and none was left out");
    p = h_client(&h, 1004, "pw", "AFTER", V2_ROLE_PILOT, 1);
    run_for(&h, 3 * SEC);
    T_EQ_INT(p->online, 1);
    T_EQ_INT(v2srv_resting(h.v), 0);
    t = v2srv_tick_get(h.v, n + 1);
    T_ASSERT(t != NULL && t->late_us == 0);
    t = v2srv_tick_get(h.v, n); /* as it was: nothing of the sleep is in it */
    T_ASSERT(t != NULL && t->period_us < SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.ticks_skipped, 0);
    T_ASSERT(st.rx_pps > 0.0 && st.rx_pps < 1000.0);
    n = h.v->ntick;
    run_for(&h, 10 * SEC);
    T_ASSERT(h.v->ntick - n >= 298 && h.v->ntick - n <= 302); /* 30 a second, as ever */

    T_CASE("v2srv rest: not while somebody is there, and again when the last one has gone");
    run_for(&h, 60 * SEC);
    T_EQ_INT(v2srv_resting(h.v), 0);
    v2c_stop(p->c, sim_node_now(p->n));
    run_for(&h, SEC);
    T_EQ_INT(v2srv_resting(h.v), 0); /* what it left behind is told, and gone */
    run_for(&h, 9 * SEC);
    T_EQ_INT(v2srv_resting(h.v), 1);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((int)st.sessions, 0);
    T_EQ_INT((int)st.connections, 0);
    T_ASSERT(st.rx_pps == 0.0 && st.tx_pps == 0.0);
    T_ASSERT(h.v->all == NULL && h.v->closing == NULL);
    gone(p);

    T_CASE("v2srv rest: one whose client died is there until its connection is over");
    p = h_client(&h, 1005, "pw", "DIES", V2_ROLE_PILOT, 1);
    run_for(&h, 3 * SEC);
    T_EQ_INT(p->online, 1);
    gone(p);
    run_for(&h, 3 * SEC);
    T_EQ_INT(v2srv_resting(h.v), 0);
    run_for(&h, 120 * SEC);
    T_EQ_INT(v2srv_resting(h.v), 1);

    T_CASE("v2srv rest: a server that is to stop is awake");
    v2srv_get_stats(h.v, &was);
    v2srv_drain(h.v, NULL);
    T_EQ_INT(v2srv_resting(h.v), 0);
    run_for(&h, 5 * SEC);
    v2srv_get_stats(h.v, &st);
    T_ASSERT(st.tick_time.count > was.tick_time.count + 100);
    T_EQ_INT(st.ticks_skipped, 0);
    h_free(&h);
}

/* What waits in a server that sleeps, and what only runs out there. */
static void test_rest_due(void)
{
    static h2 h;
    uint64_t n;
    tcl *p, *q;
    long long purged;
    T_CASE("v2srv rest: expired flight plans go every hour, and nothing else wakes it");
    rest_server(&h, 83, 0);
    run_for(&h, 10 * SEC);
    T_EQ_INT(v2srv_resting(h.v), 1);
    purged = h.v->fp_purge_ms;
    T_ASSERT(purged != 0);
    n = h.v->ntick;
    run_for(&h, HOUR - 12 * SEC);
    T_EQ_INT(h.v->ntick, n);
    T_EQ_INT(h.v->fp_purge_ms, purged);
    run_for(&h, 10 * SEC);
    T_ASSERT(h.v->fp_purge_ms - purged >= 3600000 && h.v->fp_purge_ms - purged < 3601000);
    T_EQ_INT(v2srv_resting(h.v), 1);
    T_ASSERT(h.v->ntick > n && h.v->ntick <= n + 70); /* two seconds of ticks in the hour */

    T_CASE("v2srv rest: a sector that was held runs out in the sleep, without a wakeup");
    p = h_client(&h, 1004, "pw", "TWR_A", V2_ROLE_ATC, 5);
    run_for(&h, 3 * SEC);
    claim(p, "EGLL_TWR");
    run_for(&h, SEC);
    T_EQ_INT(p->nsector, 1);
    T_EQ_INT(p->sector_res[0], V2_SECTOR_GRANTED);
    gone(p); /* no goodbye: it is held for it */
    run_for(&h, 60 * SEC);
    T_EQ_INT(v2srv_resting(h.v), 1);
    n = h.v->ntick;
    run_for(&h, 1200 * SEC);
    T_EQ_INT(h.v->ntick, n);
    q = h_client(&h, 1005, "pw", "TWR_B", V2_ROLE_ATC, 5);
    run_for(&h, 3 * SEC);
    claim(q, "EGLL_TWR");
    run_for(&h, SEC);
    T_EQ_INT(q->nsector, 1);
    T_EQ_INT(q->sector_res[0], V2_SECTOR_GRANTED);
    gone(q);
    h_free(&h);
}

static int busy_now;
static int is_busy(void *ud)
{
    (void)ud;
    return busy_now;
}

static void test_rest_left(void)
{
    static h2 h;
    uint64_t n;
    tcl *p;
    T_CASE("v2srv rest: the control plane may need the ticks although nobody is here");
    h_init(&h, 84);
    h.sn->ep = NULL;
    v2srv_stop(h.v);
    h.cfg.rest = 1;
    h.cfg.hooks.busy = is_busy;
    busy_now = 1;
    h_server(&h);
    run_for(&h, 20 * SEC);
    T_EQ_INT(v2srv_resting(h.v), 0);
    busy_now = 0;
    run_for(&h, 5 * SEC);
    T_EQ_INT(v2srv_resting(h.v), 1);
    n = h.v->ntick;
    busy_now = 1;
    (void)v2srv_poll(h.v, h.sm.now);
    T_EQ_INT(v2srv_resting(h.v), 0);
    T_EQ_INT(h.v->ntick, n + 1);
    busy_now = 0;
    run_for(&h, 5 * SEC);

    T_CASE("v2srv rest: a worker's answer that is still to come, too");
    T_EQ_INT(v2srv_resting(h.v), 1);
    h.v->jobs++;
    run_for(&h, 5 * SEC);
    T_EQ_INT(v2srv_resting(h.v), 0);
    h.v->jobs--;
    run_for(&h, 5 * SEC);
    T_EQ_INT(v2srv_resting(h.v), 1);

    /* Longer than times of 32 bits can be compared: 24.8 days, and once round
     * in 49.7. Nothing that is kept may turn from the past into the future. */
    T_CASE("v2srv rest: two months of it");
    n = h.v->ntick;
    run_for(&h, 60 * 24 * HOUR);
    T_EQ_INT(v2srv_resting(h.v), 1);
    T_ASSERT(h.v->ntick - n < 60u * 24u * 70u);
    p = h_client(&h, 1004, "pw", "LATER", V2_ROLE_PILOT, 1);
    run_for(&h, 3 * SEC);
    T_EQ_INT(p->online, 1);
    n = h.v->ntick;
    run_for(&h, 10 * SEC);
    T_ASSERT(h.v->ntick - n >= 298);
    h_free(&h);
}

/* Demo aircraft: how far each one has flown (its angle), and that nobody sees
 * a jump. */
static double demo_flown(const v2srv *v, const double *from)
{
    double most = 0.0;
    unsigned i;
    for (i = 0; i < v->cfg.demo_pilots; i++) {
        double d = fabs(v2s_demo_angle(v, i) - from[i]);
        if (d > 180.0)
            d = 360.0 - d;
        if (d > most)
            most = d;
    }
    return most;
}

static void demo_angles(const v2srv *v, double *out)
{
    unsigned i;
    for (i = 0; i < v->cfg.demo_pilots; i++)
        out[i] = v2s_demo_angle(v, i);
}

static void test_rest_demo(void)
{
    static h2 h;
    demo_seen a, b;
    double at[6];
    tcl *p;
    int i, k, round, stood;
    uint64_t n;
    T_CASE("v2srv rest: demo traffic stands still while nobody could see it");
    rest_server(&h, 85, 6);
    run_for(&h, 10 * SEC);
    T_EQ_INT(v2srv_resting(h.v), 1);
    demo_angles(h.v, at);
    n = h.v->ntick;
    run_for(&h, 600 * SEC);
    T_EQ_INT(h.v->ntick, n);
    run_for(&h, 60 * 24 * HOUR); /* and also over the wakeups in it */
    T_ASSERT(demo_flown(h.v, at) == 0.0);
    T_EQ_INT((int)h.v->ndemo_up, 6);
    for (i = 0, stood = 0; i < (int)world_cap(h.v->wd); i++) {
        const v2_motion *m = world_get(h.v->wd, (uint32_t)i) ? world_latest(h.v->wd, (uint32_t)i) : NULL;
        if (m != NULL) {
            T_EQ_INT(m->kind, V2_MODEL_STATIC);
            T_ASSERT(v2_time_diff(h.v->now_ms, m->t0) >= 0 && v2_time_diff(h.v->now_ms, m->t0) < 3700000);
            stood++;
        }
    }
    T_EQ_INT(stood, 6);

    T_CASE("v2srv rest: somebody watches the website: they fly, and the server is awake");
    v2srv_watchers(h.v, 1);
    run_for(&h, 10 * SEC);
    T_EQ_INT(v2srv_resting(h.v), 0);
    T_ASSERT(demo_flown(h.v, at) > 1.0 && demo_flown(h.v, at) < 90.0);
    v2srv_watchers(h.v, 0);
    run_for(&h, 5 * SEC);
    T_EQ_INT(v2srv_resting(h.v), 1);

    T_CASE("v2srv rest: then they go on from where they were, for whoever comes");
    for (round = 0; round < 2; round++) {
        demo_angles(h.v, at);
        run_for(&h, 20 * 60 * SEC);
        T_ASSERT(demo_flown(h.v, at) == 0.0);
        p = h_client(&h, 1004 + round, "pw", round ? "SEES2" : "SEES1", V2_ROLE_PILOT, 1);
        fly(p, h.cfg.demo_lat, h.cfg.demo_lon, 300.0, 0.0);
        run_for(&h, 4 * SEC);
        T_EQ_INT(p->online, 1);
        /* 4 s of flight, not 20 minutes: 260 kt on a radius of 1.5 nm is 2.8 degrees in a second */
        T_ASSERT(demo_flown(h.v, at) > 0.5 && demo_flown(h.v, at) < 15.0);
        memset(&a, 0, sizeof a);
        a.c = p->c;
        a.now = sim_node_now(p->n);
        v2c_each(p->c, demo_each, &a);
        T_EQ_INT(a.demo, 6);
        T_EQ_INT(a.with_state, 6);
        for (k = 0; k < 40; k++) { /* what the pilot is shown: no jump */
            run_for(&h, SEC / 4);
            memset(&b, 0, sizeof b);
            b.c = p->c;
            b.now = sim_node_now(p->n);
            v2c_each(p->c, demo_each, &b);
            T_EQ_INT(b.demo, 6);
            for (i = 0; i < 6; i++) {
                /* 330 kt for a quarter of a second are 42 m; one of these is 0.93 cm */
                double d = fabs((double)b.lat[i] - (double)a.lat[i]) * 360.0 / 4294967296.0 * 60.0 * 1852.0;
                T_ASSERT(b.session[i] == a.session[i] && d < 60.0);
            }
            a = b;
        }
        v2c_stop(p->c, sim_node_now(p->n));
        run_for(&h, 10 * SEC);
        gone(p);
        T_EQ_INT(v2srv_resting(h.v), 1);
    }
    h_free(&h);
}

/* On real sockets: a plaintext client keeps it awake, the loop sleeps for as
 * long as the server says, and a v2 client wakes it. */
static void test_rest_real(void)
{
    fx f;
    fsd_config fc;
    v2srv_config vc;
    tclient fsd1;
    noise_keypair key;
    fsd_online o;
    uint8_t priv[32];
    uint64_t n, skipped;
    long long until, t0;
    v2srv_stats st;
    int t;
    T_CASE("v2srv rest: a plaintext client is somebody, too");
    memset(&f, 0, sizeof f);
    env_config(&fc);
    T_EQ_INT(env_start_cfg(&f.e, &fc), 0);
    memset(priv, 6, sizeof priv);
    noise_keypair_from_private(&key, priv);
    v2srv_config_defaults(&vc);
    vc.listen = "127.0.0.1:0";
    vc.key = key;
    vc.auth = fc.auth;
    vc.build_threads = 1;
    vc.rest = 1;
    vc.demo_pilots = 3;
    f.v = v2srv_start(&vc, f.e.l, f.e.w, f.e.srv);
    T_ASSERT(f.v != NULL);
    if (f.v == NULL) {
        env_stop(&f.e);
        return;
    }
    login_pilot(&f.e, &fsd1, "FSD1", 1001, 100);
    until = loop_now_ms() + 3000;
    while (loop_now_ms() < until)
        fx_pump(&f, 1);
    T_EQ_INT(v2srv_resting(f.v), 0);
    T_ASSERT(f.v->ntick > 60);
    tc_close(&fsd1);
    until = loop_now_ms() + FX_WAIT_MS;
    while (!v2srv_resting(f.v) && loop_now_ms() < until)
        fx_pump(&f, 1);
    T_EQ_INT(v2srv_resting(f.v), 1);
    v2srv_get_stats(f.v, &st);
    skipped = st.ticks_skipped; /* a slow machine left some out before */
    T_EQ_INT((int)fsd_connections(f.e.srv), 0);
    T_EQ_INT(fsd_find(f.e.srv, slice_cstr("EIN100"), &o), 0); /* the demo traffic is still listed */

    T_CASE("v2srv rest: the loop may sleep until the next purge, and does");
    t = v2srv_timeout_ms(f.v, 100000000);
    T_ASSERT(t > 3500000 && t <= 3600000);
    T_EQ_INT(v2srv_timeout_ms(f.v, 1000), 1000);
    n = f.v->ntick;
    t0 = loop_now_ms();
    while (loop_run_once(f.e.l, 300) > 0) /* what the end of the plaintext client still brings */
        v2srv_service(f.v);
    T_ASSERT(loop_now_ms() - t0 >= 290);
    v2srv_service(f.v);
    T_EQ_INT(f.v->ntick, n);

    T_CASE("v2srv rest: a packet ends it, and what it brings about has the time of now");
    v2srv_get_stats(f.v, &st);
    T_ASSERT(st.ticks_skipped == skipped);
    {
        uint64_t old = f.v->now_us;
        v2srv_woke(f.v, loop_now_us());
        T_ASSERT(f.v->now_us > old);
        old = f.v->now_us;
        v2srv_woke(f.v, (long long)old - 5);
        T_ASSERT(f.v->now_us == old);
        v2srv_woke(NULL, 0);
    }
    (void)fx_client(&f, "WAKES", 1001);
    until = loop_now_ms() + FX_WAIT_MS;
    while (!f.t[0].online && loop_now_ms() < until)
        fx_pump(&f, 1);
    T_EQ_INT(f.t[0].online, 1);
    T_EQ_INT(v2srv_resting(f.v), 0);
    T_ASSERT(f.v->ntick > n);
    {
        const v2srv_tick *k = v2srv_tick_get(f.v, n + 1);
        T_ASSERT(k == NULL || k->late_us == 0);
    }
    v2c_free(f.c[0]);
    f.nc = 0;
    workers_stop(f.e.w);
    v2srv_stop(f.v);
    fsd_server_stop(f.e.srv);
    loop_free(f.e.l);
}

void suite_v2srv(void)
{
    log_set_level(getenv("V2SRV_TEST") ? LOG_INFO : LOG_WARN);
    run_case("login", test_login);
    run_case("language", test_language);
    run_case("tiers", test_tiers);
    run_case("loss", test_loss);
    run_case("cookies", test_cookie_kinds);
    run_case("text", test_text_labels);
    run_case("names", test_names);
    run_case("pressure", test_pressure);
    run_case("ground", test_ground);
    run_case("plans", test_plans_sectors);
    run_case("kill", test_kill_rate);
    run_case("writes", test_write_rate);
    run_case("relink", test_plan_relink);
    run_case("devkey_answers", test_devkey_answers);
    run_case("devkeys", test_devkeys_per_account);
    run_case("busy", test_busy);
    run_case("checks", test_checks);
    run_case("waits", test_waits);
    run_case("core-answers", test_core_answers);
    run_case("came-lines", test_came_lines);
    run_case("limits", test_session_limits);
    run_case("restart", test_restart);
    run_case("net_epoch", test_net_epoch);
    run_case("time", test_time);
    run_case("resume reuse", test_resume_reuse);
    run_case("killed token", test_killed_token);
    run_case("killed restart", test_killed_restart);
    run_case("account", test_account);
    run_case("account login", test_account_login);
    run_case("account rows", test_account_rows);
    run_case("account many", test_account_many);
    run_case("bans", test_bans);
    run_case("client token", test_client_token);
    run_case("client time", test_client_time);
    run_case("admin notice", test_admin_notice);
    run_case("motd blank lines", test_motd_blank_lines);
    run_case("language choice", test_language_choice);
    run_case("node_switch", test_node_switch);
    run_case("split_listen", test_split_listen);
    run_case("name_moves", test_name_moves);
    run_case("name_of_many", test_name_of_many);
    run_case("rest", test_rest);
    run_case("rest due", test_rest_due);
    run_case("rest left", test_rest_left);
    run_case("rest demo", test_rest_demo);
    run_case("threads", test_own_threads);
    log_set_level(LOG_INFO);
}

/* The bridge to plaintext clients. Both wait for the clock most of their time, and can do that side by side. */
void suite_v2srv_fsd(void)
{
    log_set_level(getenv("V2SRV_TEST") ? LOG_INFO : LOG_WARN);
    run_case("fsd", test_fsd_interop);
    run_case("fsd_account", test_fsd_account);
    run_case("goodbye", test_goodbye);
    run_case("name_lookup", test_name_lookup);
    run_case("fsd_pressure", test_fsd_pressure);
    run_case("server_words", test_server_words);
    run_case("fsd_fast", test_fsd_fast);
    run_case("fsd_agl", test_fsd_agl);
    run_case("fsd_ground", test_fsd_ground);
    run_case("fsd_config_in", test_fsd_config_in);
    run_case("fsd_config_out", test_fsd_config_out);
    run_case("fsd_amend", test_fsd_amend_v2);
    run_case("ticks", test_ticks);
    run_case("demo", test_demo);
    run_case("fsd_demo", test_fsd_demo);
    run_case("rest_real", test_rest_real);
    log_set_level(LOG_INFO);
}

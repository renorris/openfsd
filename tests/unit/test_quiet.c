/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A server that is started again while people are online (v2srv/held.c,
 * client/client.c): real servers and clients on real sockets. The owner of a
 * client is told nothing: every event it gets meanwhile is counted here.
 * QUIET_TEST=name runs one case. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "client/client.h"
#include "core/log.h"
#include "harness.h"
#include "net/loop.h"
#include "net/workers.h"
#include "suites.h"
#include "text/server.h"
#include "transport/driver.h"
#include "v2srv/v2srv.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */

#define DB "build/quiet-test.db"
#define MAXCL 6

typedef struct {
    v2c *c;
    int online, resumed, quiet, offline, failovers, failed, killed, binds, unbinds, notices, states, soft;
    int texts;
    char text[8][64];
    uint64_t session;
    double lon0, speed; /* degrees, and in a second */
    long long t0;
} cl;

typedef struct {
    loop *l;
    noise_keypair key;
    store *d;
    workers *w;
    v2srv *v;
    int port;
    long long clock_ms; /* the server's clock is ahead by this */
    int name_port; /* not 0: clients know the server by a name that leads to this port */
    cl c[MAXCL];
    int nc;
} rig;

static void quick_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    memset(out, 0, sizeof *out);
    out->ok = cid > 0 && len == 2 && memcmp(secret, "pw", 2) == 0;
    out->max_rating = 5;
}

static void on_cev(void *ud, v2c *client, const v2c_event *ev)
{
    cl *c = ud;
    (void)client;
    switch (ev->type) {
    case V2C_EV_ONLINE:
        c->online++;
        c->resumed += ev->resumed != 0;
        c->quiet += ev->quiet != 0;
        c->session = ev->session;
        break;
    case V2C_EV_OFFLINE: c->offline++; break;
    case V2C_EV_FAILOVER: c->failovers++; break;
    case V2C_EV_LOGIN_FAILED: c->failed++; break;
    case V2C_EV_KILLED: c->killed++; break;
    case V2C_EV_BIND: c->binds++; break;
    case V2C_EV_UNBIND: c->unbinds++; break;
    case V2C_EV_STATE:
        c->states++;
        c->soft += ev->code == 1;
        break;
    case V2C_EV_MESSAGE:
        if (ev->msg->type == V2_MSG_SERVER_NOTICE)
            c->notices++;
        if (ev->msg->type == V2_MSG_TEXT && c->texts < 8) {
            slice t = ev->msg->u.text.text;
            size_t n = t.n < sizeof c->text[0] - 1u ? t.n : sizeof c->text[0] - 1u;
            memcpy(c->text[c->texts], t.p, n);
            c->text[c->texts++][n] = '\0';
        }
        break;
    default: break;
    }
}

static long long its_clock(void *ud) { return loop_unix_us() / 1000 + ((rig *)ud)->clock_ms; }

static void srv_start(rig *u)
{
    v2srv_config vc;
    char listen[64];
    int i;
    u->d = store_open(DB);
    u->w = workers_start(u->l, 2);
    T_ASSERT(u->d != NULL && u->w != NULL);
    v2srv_config_defaults(&vc);
    snprintf(listen, sizeof listen, "127.0.0.1:%d", u->port);
    vc.listen = listen;
    vc.key = u->key;
    vc.auth = quick_auth;
    vc.build_threads = 1;
    vc.hs_threads = 0;
    vc.db = u->d;
    vc.net_epoch = 1;
    vc.unix_ms = its_clock;
    vc.unix_ud = u;
    for (i = 0; i < 50 && u->v == NULL; i++) { /* the one before has just closed the port */
        u->v = v2srv_start(&vc, u->l, u->w, NULL);
        if (u->v == NULL)
            thread_sleep_ms(20);
    }
    T_ASSERT(u->v != NULL);
    u->port = v2srv_port(u->v);
}

static void srv_stop(rig *u)
{
    workers_stop(u->w);
    if (u->v != NULL)
        v2srv_stop(u->v);
    if (u->d != NULL)
        store_close(u->d);
    u->w = NULL;
    u->v = NULL;
    u->d = NULL;
}

static void turn(rig *u)
{
    int i, wait = 3;
    for (i = 0; i < u->nc; i++)
        wait = v2c_timeout_ms(u->c[i].c, wait);
    if (u->v != NULL)
        wait = v2srv_timeout_ms(u->v, wait);
    (void)loop_run_once(u->l, wait);
    if (u->v != NULL)
        v2srv_service(u->v);
    for (i = 0; i < u->nc; i++) {
        cl *c = &u->c[i];
        { /* a controller has a place too, which does not move */
            v2_motion m;
            double s = (double)(loop_now_ms() - c->t0) / 1000.0;
            memset(&m, 0, sizeof m);
            m.kind = c->speed > 0.0 ? V2_MODEL_FULL : V2_MODEL_STATIC;
            m.lat = (uint32_t)(int32_t)lrint((53.42 + 90.0) / 360.0 * 4294967296.0);
            m.lon = (uint32_t)(int32_t)lrint((c->lon0 + s * c->speed) / 360.0 * 4294967296.0);
            m.alt = 100000;
            (void)v2c_set_own(c->c, &m, tp_driver_now());
        }
        v2c_service(c->c);
    }
}

#define UNTIL(u, cond, ms)                                                                                             \
    do {                                                                                                               \
        long long t_ = loop_now_ms();                                                                                  \
        while (!(cond) && loop_now_ms() - t_ < (ms))                                                                   \
            turn(u);                                                                                                   \
        T_ASSERT(cond);                                                                                                \
    } while (0)

static void go_on(rig *u, long long ms)
{
    long long t = loop_now_ms();
    while (loop_now_ms() - t < ms)
        turn(u);
}

static cl *client(rig *u, const char *label, int cid, uint64_t without)
{
    cl *c = &u->c[u->nc++];
    v2c_config cc;
    int atc = strchr(label, '_') != NULL;
    memset(c, 0, sizeof *c);
    v2c_config_defaults(&cc);
    cc.servers[0].addr.family = 4;
    cc.servers[0].addr.ip[0] = 127;
    cc.servers[0].addr.ip[3] = 1;
    cc.servers[0].addr.port = (uint16_t)u->port;
    memcpy(cc.servers[0].pub, u->key.pub, 32);
    cc.nservers = 1;
    if (u->name_port != 0) { /* they have the server by a name, which leads there */
        memcpy(cc.homes[0].link.host, "127.0.0.1", 10);
        cc.homes[0].link.port = (uint16_t)u->name_port;
        memcpy(cc.homes[0].link.pub, u->key.pub, 32);
        cc.homes[0].addr[0] = cc.servers[0].addr;
        cc.homes[0].n = 1;
        cc.nhomes = 1;
    }
    cc.cid = (uint32_t)cid;
    cc.secret = "pw";
    cc.label = label;
    cc.role = atc ? V2_ROLE_ATC : V2_ROLE_PILOT;
    cc.rating = atc ? 4 : 1;
    cc.caps &= ~without;
    cc.on_event = on_cev;
    cc.ud = c;
    c->c = v2c_new(&cc, tp_driver_now());
    T_ASSERT(c->c != NULL);
    T_EQ_INT(v2c_attach(c->c, u->l), 0);
    T_EQ_INT(v2c_start(c->c, tp_driver_now()), 0);
    c->lon0 = -6.27 + 0.01 * u->nc;
    c->speed = atc ? 0.0 : 0.001;
    c->t0 = loop_now_ms();
    return c;
}

static void rig_begin(rig *u)
{
    static const char *const x[] = {DB, DB "-wal", DB "-shm"};
    uint8_t priv[32];
    size_t i;
    memset(u, 0, sizeof *u);
    u->l = loop_new();
    T_ASSERT(u->l != NULL);
    for (i = 0; i < 32; i++)
        priv[i] = (uint8_t)(i * 5 + 3);
    noise_keypair_from_private(&u->key, priv);
    for (i = 0; i < sizeof x / sizeof x[0]; i++)
        (void)remove(x[i]);
    srv_start(u);
}

static void rig_end(rig *u)
{
    int i;
    for (i = 0; i < u->nc; i++)
        v2c_free(u->c[i].c);
    srv_stop(u);
    loop_free(u->l);
}

static void tower(cl *c)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    m.u.atc_config.facility = 4;
    m.u.atc_config.range_nm = 50;
    m.u.atc_config.nfreq = 1;
    m.u.atc_config.freq_khz[0] = 118600;
    T_EQ_INT(v2c_send(c->c, &m), 0);
    v2_msg_init(&m, V2_MSG_VIS_CENTER);
    m.u.vis_center.lat_e7 = 534200000;
    m.u.vis_center.lon_e7 = -62700000;
    T_EQ_INT(v2c_send(c->c, &m), 0);
}

static int radio(cl *c, const char *text)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_TEXT);
    m.u.text.to.kind = V2_DEST_FREQUENCY;
    m.u.text.to.nfreq = 1;
    m.u.text.to.freq_khz[0] = 118600;
    m.u.text.text = slice_cstr(text);
    return v2c_send(c->c, &m);
}

static void forget(cl *c)
{
    c->online = c->resumed = c->quiet = c->offline = c->failovers = c->failed = c->binds = c->unbinds = 0;
    c->notices = c->states = c->soft = c->texts = 0;
}

/* The server ends as main.c ends it, and there is none for `gone` ms. */
static void restart(rig *u, long long gone, buf *saved)
{
    v2srv_away(u->v, V2_AWAY_RESTART, 60, 300);
    UNTIL(u, v2srv_away_done(u->v), 1000);
    v2srv_sessions_put(u->v, saved);
    T_ASSERT(!saved->err);
    srv_stop(u);
    go_on(u, gone);
}

static int heard(const cl *c, const char *text)
{
    int i, n = 0;
    for (i = 0; i < c->texts; i++)
        n += strcmp(c->text[i], text) == 0;
    return n;
}

/* ---- the cases ---- */

static void test_restart(void)
{
    rig u;
    cl *a, *b, *t;
    buf saved;
    uint64_t sa, sb, st;
    int i;
    T_CASE("quiet: a restart that no client shows");
    rig_begin(&u);
    a = client(&u, "EIN1", 1001, 0);
    b = client(&u, "EIN2", 1002, 0);
    t = client(&u, "EIDW_TWR", 1003, 0);
    UNTIL(&u, a->online && b->online && t->online, 5000);
    tower(t);
    UNTIL(&u, a->binds == 2 && b->binds == 2 && t->binds == 2 && a->states > 0 && t->states > 1, 5000);
    sa = a->session;
    sb = b->session;
    st = t->session;
    for (i = 0; i < u.nc; i++)
        forget(&u.c[i]);
    buf_init(&saved, 1u << 20);
    restart(&u, 1500, &saved);
    /* What people do meanwhile works, as far as they can tell. */
    T_ASSERT(v2c_online(a->c) && v2c_online(b->c) && v2c_online(t->c));
    T_EQ_INT(v2c_text_to(a->c, st, "to the tower"), 0);
    T_EQ_INT(radio(b, "on the radio"), 0);
    T_EQ_INT(v2c_text_to(t->c, sa, "to a pilot"), 0);
    srv_start(&u);
    T_EQ_INT((long long)v2srv_sessions_take(u.v, buf_slice(&saved), -1), 3);
    UNTIL(&u, a->online && b->online && t->online, 5000);
    UNTIL(&u, heard(t, "to the tower") && heard(t, "on the radio") && heard(a, "to a pilot"), 3000);
    UNTIL(&u, a->states > 0 && b->states > 0 && t->states > 1, 5000);
    go_on(&u, 6500); /* longer than anybody who was not seen again would stay in the view */
    for (i = 0; i < u.nc; i++) {
        cl *c = &u.c[i];
        T_ASSERT(c->online == 1 && c->resumed == 1 && c->quiet == 1);
        T_ASSERT(c->offline == 0 && c->failovers == 0 && c->failed == 0 && c->notices == 0);
        T_ASSERT(c->binds == 0 && c->unbinds == 0);
    }
    T_ASSERT(a->session == sa && b->session == sb && t->session == st);
    T_EQ_INT(heard(t, "to the tower"), 1);
    T_EQ_INT(heard(t, "on the radio"), 1);
    T_EQ_INT(heard(a, "to a pilot"), 1);
    buf_free(&saved);
    rig_end(&u);
}

/* It said that it goes, and then goes on (a move that came to nothing). */
static void test_stays(void)
{
    rig u;
    cl *a, *t;
    T_CASE("quiet: the server stays after all, and what was written meanwhile arrives");
    rig_begin(&u);
    a = client(&u, "EIN1", 1001, 0);
    t = client(&u, "EIDW_TWR", 1003, 0);
    UNTIL(&u, a->online && t->online, 5000);
    tower(t);
    UNTIL(&u, a->binds == 1 && t->binds == 1, 5000);
    forget(a);
    forget(t);
    v2srv_away(u.v, V2_AWAY_MOVE, 60, 300);
    UNTIL(&u, v2srv_away_done(u.v), 1000);
    T_EQ_INT(v2c_text_to(a->c, t->session ? t->session : v2c_session(t->c), "one"), 0);
    T_EQ_INT(v2c_text_to(t->c, v2c_session(a->c), "two"), 0);
    go_on(&u, 300);
    T_EQ_INT(a->texts + t->texts, 0);
    v2srv_away(u.v, V2_AWAY_STAYS, 0, 0);
    UNTIL(&u, heard(t, "one") == 1 && heard(a, "two") == 1, 2000);
    T_EQ_INT(v2c_text_to(a->c, v2c_session(t->c), "three"), 0);
    UNTIL(&u, heard(t, "three") == 1, 2000);
    a->states = 0;
    UNTIL(&u, t->states > 2, 5000);
    T_EQ_INT(a->online + a->offline + a->binds + a->unbinds + a->notices, 0);
    T_EQ_INT(t->online + t->offline + t->binds + t->unbinds + t->notices, 0);
    rig_end(&u);
}

/* The machine that takes over has another time of day. */
static void test_clocks(void)
{
    static const long long off[] = {-7000, 3600000};
    size_t k;
    T_CASE("quiet: the clocks of two machines differ");
    for (k = 0; k < sizeof off / sizeof off[0]; k++) {
        rig u;
        cl *a, *b;
        buf saved;
        long long t;
        rig_begin(&u);
        a = client(&u, "EIN1", 1001, 0);
        b = client(&u, "EIN2", 1002, 0);
        UNTIL(&u, a->online && b->online && a->binds == 1 && b->binds == 1, 5000);
        forget(a);
        forget(b);
        buf_init(&saved, 1u << 20);
        t = loop_now_ms();
        restart(&u, 200, &saved);
        u.clock_ms = off[k];
        srv_start(&u);
        T_EQ_INT((long long)v2srv_sessions_take(u.v, buf_slice(&saved), loop_now_ms() - t), 2);
        if (off[k] < 0) { /* ahead by an hour: their tokens are too old there, and nothing can be done */
            UNTIL(&u, a->online && b->online, 5000);
            go_on(&u, 500);
            T_ASSERT(a->quiet == 1 && b->quiet == 1 && a->binds + a->unbinds + b->binds + b->unbinds == 0);
        }
        buf_free(&saved);
        rig_end(&u);
    }
}

/* A client of an earlier build is not told, and hears of it as before; the others do not notice that it was away. */
static void test_older(void)
{
    rig u;
    cl *a, *b;
    buf saved;
    uint64_t sb;
    T_CASE("quiet: a client that does not know of it");
    rig_begin(&u);
    a = client(&u, "EIN1", 1001, 0);
    b = client(&u, "EIN2", 1002, V2_CAP_AWAY);
    UNTIL(&u, a->online && b->online && a->binds == 1 && b->binds == 1, 5000);
    sb = b->session;
    forget(a);
    forget(b);
    buf_init(&saved, 1u << 20);
    restart(&u, 300, &saved);
    srv_start(&u);
    T_EQ_INT((long long)v2srv_sessions_take(u.v, buf_slice(&saved), -1), 2);
    UNTIL(&u, a->online && b->online, 10000);
    T_ASSERT(b->offline >= 1 && b->quiet == 0 && b->resumed == 1 && b->session == sb);
    UNTIL(&u, b->binds == 1, 5000);
    go_on(&u, 1000);
    T_ASSERT(a->offline == 0 && a->quiet == 1 && a->binds == 0 && a->unbinds == 0);
    buf_free(&saved);
    rig_end(&u);
}

/* The machine got another address meanwhile, and the server's name leads there. */
static void test_address(void)
{
    rig u;
    cl *a, *b;
    buf saved;
    int i, before;
    T_CASE("quiet: back at another address, which the server's name gives");
    rig_begin(&u);
    u.name_port = u.port;
    srv_stop(&u);
    u.port = 0;
    srv_start(&u);
    before = u.port;
    T_ASSERT(before != u.name_port);
    a = client(&u, "EIN1", 1001, 0);
    b = client(&u, "EIN2", 1002, 0);
    UNTIL(&u, a->online && b->online && a->binds == 1 && b->binds == 1, 5000);
    forget(a);
    forget(b);
    buf_init(&saved, 1u << 20);
    restart(&u, 300, &saved);
    T_EQ_INT(v2c_text_to(a->c, v2c_session(b->c), "on the way"), 0);
    u.port = u.name_port;
    srv_start(&u);
    T_EQ_INT((long long)v2srv_sessions_take(u.v, buf_slice(&saved), -1), 2);
    UNTIL(&u, a->online && b->online, 10000);
    UNTIL(&u, heard(b, "on the way") == 1, 2000);
    go_on(&u, 1000);
    for (i = 0; i < u.nc; i++) {
        cl *c = &u.c[i];
        T_ASSERT(c->online == 1 && c->resumed == 1 && c->quiet == 1);
        T_ASSERT(c->offline + c->failed + c->binds + c->unbinds + c->notices + c->failovers == 0);
    }
    buf_free(&saved);
    rig_end(&u);
}

/* Someone thrown out while nobody could tell them: their client may not come back as if nothing was. */
static void test_kicked(void)
{
    rig u;
    cl *a, *b;
    buf saved;
    uint64_t sa;
    T_CASE("quiet: thrown out before the client is back");
    rig_begin(&u);
    a = client(&u, "EIN1", 1001, 0);
    b = client(&u, "EIN2", 1002, 0);
    UNTIL(&u, a->online && b->online && a->binds == 1 && b->binds == 1, 5000);
    sa = a->session;
    forget(a);
    forget(b);
    buf_init(&saved, 1u << 20);
    restart(&u, 100, &saved);
    srv_start(&u);
    T_EQ_INT((long long)v2srv_sessions_take(u.v, buf_slice(&saved), -1), 2);
    T_EQ_INT(v2srv_kick(u.v, sa, "out"), 0);
    UNTIL(&u, b->online, 5000);
    UNTIL(&u, a->killed == 1, 10000);
    UNTIL(&u, b->unbinds == 1, 10000);
    go_on(&u, 1500); /* and it does not log in again by itself */
    T_ASSERT(a->online == 0 && !v2c_online(a->c) && b->binds == 0);
    buf_free(&saved);
    rig_end(&u);
}

static void run_case(const char *name, void (*fn)(void))
{
    const char *only = getenv("QUIET_TEST");
    if (only == NULL || only[0] == '\0' || strcmp(only, name) == 0)
        fn();
}

void suite_quiet(void)
{
    log_set_level(LOG_WARN);
    run_case("restart", test_restart);
    run_case("stays", test_stays);
    run_case("clocks", test_clocks);
    run_case("older", test_older);
    run_case("kicked", test_kicked);
    run_case("address", test_address);
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the traffic map asks the server for (src/gui/scope.c), with the real
 * server and the real client core on the simulated network: 60 frames a
 * second, the wheel, dragging, a jump to an aircraft. In every frame each
 * aircraft that the server has inside the visible map is looked for in the
 * model. One that was there and is gone is lost, and none may be. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "client/client.h"
#include "gui/model.h"
#include "gui/scope.h"
#include "harness.h"
#include "sim.h"
#include "store/store.h"
#include "suites.h"
#include "v2srv/internal.h"
#include "world/world.h"

#define FRAME_US 16667u
#define DEMO 100u
#define AIR 256u
#define PILOT_ID 1001
#define MAP_LAT 53.42 /* Dublin Airport */
#define MAP_LON (-6.27)

typedef struct {
    uint64_t session, since; /* in view since */
    int in, shown;
} air;

typedef struct {
    int lost, came;       /* vanished inside the map; came into view and were there */
    double slowest;       /* s until one that came into view was there */
    int missing;          /* inside the map at the end and not there */
    unsigned messages;
} seen;

typedef struct {
    sim sm;
    v2srv *v;
    store *db;
    v2c *c, *pilot;
    sim_node *sn, *cn, *pn;
    gm_model *m;
    gm_view view;
    gscope scope;
    uint64_t next_frame, next_step, step_every;
    int steps;
    double factor; /* the wheel, about (ax, ay); 0: dragging by (dx, dy) */
    float ax, ay, dx, dy;
    double alat, alon; /* the aircraft */
    air a[AIR];
    size_t na;
    seen r;
    int errors, early; /* errors from the server; circles made smaller before the position was there */
} bench;

static void auth(void *ctx, int cid, const char *secret, size_t n, fsd_auth_result *out)
{
    (void)ctx, (void)cid, (void)secret, (void)n;
    memset(out, 0, sizeof *out);
    out->ok = 1;
    out->max_rating = 5;
}

static uint64_t srv_clock(void *ud) { return ((bench *)ud)->sm.now; }
static long long srv_unix(void *ud) { return 1800000000000LL + (long long)(((bench *)ud)->sm.now / 1000u); }

static void srv_emit(void *ud, const tp_addr *to, const uint8_t *p, size_t n)
{
    bench *b = ud;
    sim_transmit(&b->sm, b->sn, to, p, n);
}

static uint64_t srv_pump(sim *s, sim_node *n, uint64_t now)
{
    bench *b = n->ud;
    (void)s;
    return v2srv_poll(b->v, now);
}

static void on_event(void *ud, v2c *c, const v2c_event *ev)
{
    bench *b = ud;
    if (ev->type == V2C_EV_ONLINE)
        gscope_reset(&b->scope);
    if (ev->type == V2C_EV_MESSAGE && ev->msg != NULL && ev->msg->type == V2_MSG_ERROR)
        b->errors++;
    gm_on_event(b->m, ev, v2c_network_ms(c, b->sm.now));
}

static void pose_one(void *ud, v2c_aircraft *a)
{
    bench *b = ud;
    v2_pose p;
    if (v2c_pose(b->c, a, b->sm.now, &p) == 0)
        gm_set_pose(b->m, a->session, &p, a->m.flags, &a->m.disc, a->last_ms);
}

static air *air_of(bench *b, uint64_t session)
{
    size_t i;
    for (i = 0; i < b->na; i++)
        if (b->a[i].session == session)
            return &b->a[i];
    if (b->na == AIR)
        return NULL;
    memset(&b->a[b->na], 0, sizeof b->a[0]);
    b->a[b->na].session = session;
    return &b->a[b->na++];
}

/* The server's aircraft against what the map has of them. */
static void look(bench *b)
{
    uint32_t s, ms = v2s_now_ms(b->v);
    for (s = 0; s < world_cap(b->v->wd); s++) {
        const world_ent *e = world_get(b->v->wd, s);
        const v2_motion *l = e != NULL && e->info.kind == V2_ROLE_PILOT ? world_latest(b->v->wd, s) : NULL;
        const gm_view *v = &b->view;
        const gm_traffic *t;
        v2_pose p;
        float x, y;
        air *a;
        int in, have;
        if (l == NULL || (a = air_of(b, e->session)) == NULL)
            continue;
        v2_model(l, ms, &p);
        in = gm_project(v, gm_lat_deg(p.lat), gm_lon_deg(p.lon), &x, &y) == 0 && x >= v->x && y >= v->y &&
             x < v->x + v->w && y < v->y + v->h;
        t = gm_find(b->m, e->session);
        have = t != NULL && t->have_pose;
        if (in && !a->in) {
            a->since = b->sm.now;
            a->shown = 0;
        }
        a->in = in;
        if (!in)
            continue;
        if (have && !a->shown) {
            double took = (double)(b->sm.now - a->since) / 1e6;
            b->r.came++;
            if (took > b->r.slowest)
                b->r.slowest = took;
        }
        if (!have && a->shown) {
            b->r.lost++;
            a->since = b->sm.now;
        }
        a->shown = have;
    }
}

static uint64_t map_pump(sim *s, sim_node *n, uint64_t now)
{
    bench *b = n->ud;
    uint64_t next = v2c_poll(b->c, now);
    (void)s;
    if (now >= b->next_frame) {
        b->next_frame = now + FRAME_US;
        v2c_each(b->c, pose_one, b);
        if (v2c_online(b->c)) {
            uint32_t was = b->scope.nm;
            v2_motion own;
            gscope_frame(&b->scope, b->c, &b->view, now);
            if (b->scope.nm < was && v2c_own_arrived(b->c, &own) == 0 &&
                gm_dist_nm(gm_lat_deg(own.lat), gm_lon_deg(own.lon), b->view.lat0, b->view.lon0) +
                        gm_view_radius_nm(&b->view) > (double)b->scope.nm)
                b->early++;
        }
        if (b->steps > 0 && now >= b->next_step) {
            if (b->factor > 0)
                gm_view_zoom(&b->view, b->factor, b->ax, b->ay);
            else
                gm_view_pan(&b->view, b->dx, b->dy);
            b->steps--;
            b->next_step = now + b->step_every;
        }
        look(b);
        next = v2c_poll(b->c, now);
    }
    return next < b->next_frame ? next : b->next_frame;
}

static uint64_t pilot_pump(sim *s, sim_node *n, uint64_t now)
{
    bench *b = n->ud;
    v2_motion own;
    uint64_t next = v2c_poll(b->pilot, now);
    (void)s;
    memset(&own, 0, sizeof own);
    own.kind = V2_MODEL_STATIC;
    own.lat = gm_lat_bin(b->alat);
    own.lon = gm_lon_bin(b->alon);
    own.flags = V2_MF_ON_GROUND;
    (void)v2c_set_own(b->pilot, &own, now);
    return next < now + 200000u ? next : now + 200000u;
}

static void run(bench *b, double s) { (void)sim_run(&b->sm, b->sm.now + (uint64_t)(s * 1e6), NULL, NULL); }

static v2c *client(bench *b, sim_node **node, const uint8_t pub[32], const tp_addr *srv, unsigned i, uint8_t role,
                   const char *label)
{
    tp_addr addr = sim_addr4(10, 0, 1, (uint8_t)i, 40000);
    v2c_config cc;
    v2c *c;
    v2c_config_defaults(&cc);
    cc.servers[0].addr = *srv;
    memcpy(cc.servers[0].pub, pub, 32);
    cc.nservers = 1;
    cc.cid = PILOT_ID + i;
    cc.secret = "pw";
    cc.label = label;
    cc.real_name = "Test";
    cc.role = role;
    cc.rating = 1;
    cc.random = sim_random_cb;
    cc.random_ud = &b->sm;
    if (role == V2_ROLE_OBSERVER) {
        cc.on_event = on_event;
        cc.ud = b;
    }
    c = v2c_new(&cc, b->sm.now);
    if (c == NULL)
        return NULL;
    *node = sim_add(&b->sm, v2c_endpoint(c), &addr, 0);
    (*node)->ud = b;
    (*node)->out = b->sn->out;
    return c;
}

/* The map over Dublin Airport, the aircraft off_nm north-east of it. */
static bench *bench_new(double range_nm, double off_nm, unsigned delay_ms, double loss, uint64_t seed)
{
    bench *b = calloc(1, sizeof *b);
    tp_addr sa = sim_addr4(10, 0, 0, 1, 6810);
    v2srv_config cfg;
    noise_keypair key;
    uint8_t priv[32];
    size_t i;
    if (b == NULL)
        return NULL;
    for (i = 0; i < sizeof priv; i++)
        priv[i] = (uint8_t)(i * 7u + 1u);
    noise_keypair_from_private(&key, priv);
    sim_init(&b->sm, seed);
    b->sm.now = 1000000u + seed * 130000u; /* another place in the server's rounds */
    gm_destination(MAP_LAT, MAP_LON, 60.0, off_nm, &b->alat, &b->alon);
    b->db = store_open(":memory:");
    b->m = gm_new();
    v2srv_config_defaults(&cfg);
    cfg.external = 1;
    cfg.listen = "10.0.0.1:6810";
    cfg.key = key;
    cfg.auth = auth;
    cfg.emit = srv_emit;
    cfg.random = sim_random_cb;
    cfg.random_ud = &b->sm;
    cfg.build_threads = 1;
    cfg.db = b->db;
    cfg.unix_ms = srv_unix;
    cfg.clock = srv_clock;
    cfg.emit_ud = cfg.unix_ud = cfg.clock_ud = b;
    cfg.demo_pilots = DEMO;
    cfg.demo_lat = b->alat;
    cfg.demo_lon = b->alon;
    b->v = v2srv_start(&cfg, NULL, NULL, NULL);
    T_ASSERT(b->db != NULL && b->m != NULL && b->v != NULL);
    b->sn = sim_add(&b->sm, v2srv_endpoint(b->v), &sa, 0);
    b->sn->pump = srv_pump;
    b->sn->ud = b;
    b->sn->out.delay_us = delay_ms * 1000u;
    b->sn->out.loss = loss;
    gm_view_init(&b->view, MAP_LAT, MAP_LON, range_nm, 1000, 760);
    b->pilot = client(b, &b->pn, key.pub, &sa, 1, V2_ROLE_PILOT, "DLH123");
    b->c = client(b, &b->cn, key.pub, &sa, 2, V2_ROLE_OBSERVER, "MAP1");
    T_ASSERT(b->pilot != NULL && b->c != NULL);
    b->pn->pump = pilot_pump;
    b->cn->pump = map_pump;
    (void)v2c_start(b->pilot, b->sm.now);
    (void)v2c_start(b->c, b->sm.now);
    run(b, 25.0);
    T_ASSERT(v2c_online(b->c) && v2c_online(b->pilot));
    T_EQ_INT((long long)b->m->ntr, (long long)DEMO + 1);
    return b;
}

static void bench_free(bench *b)
{
    b->cn->ep = b->pn->ep = b->sn->ep = NULL;
    v2c_free(b->c);
    v2c_free(b->pilot);
    v2srv_stop(b->v);
    store_close(b->db);
    sim_free(&b->sm);
    gm_free(b->m);
    free(b);
}

/* What the map does for so long, and what became of the aircraft. */
static seen watch(bench *b, double secs)
{
    v2c_stats was, is;
    size_t i;
    v2c_get_stats(b->c, &was);
    memset(&b->r, 0, sizeof b->r);
    b->next_step = b->sm.now;
    run(b, secs);
    v2c_get_stats(b->c, &is);
    b->r.messages = (unsigned)(is.messages_tx - was.messages_tx);
    for (i = 0; i < b->na; i++)
        b->r.missing += b->a[i].in && !b->a[i].shown;
    return b->r;
}

static void wheel(bench *b, int steps, double factor, double secs)
{
    b->steps = steps;
    b->factor = factor;
    b->step_every = (uint64_t)(secs * 1e6 / steps);
    (void)gm_project(&b->view, b->alat, b->alon, &b->ax, &b->ay);
}

static void drag(bench *b, float dx, float dy)
{
    b->steps = 60;
    b->factor = 0;
    b->step_every = FRAME_US;
    b->dx = dx;
    b->dy = dy;
}

/* The map has rested: the circle is no wider than that takes. */
static void expect_close(const bench *b)
{
    double r = gm_view_radius_nm(&b->view);
    T_ASSERT((double)b->scope.nm <= fmax(r * 1.5, GSC_MIN_NM));
    T_ASSERT(gm_dist_nm(b->scope.lat, b->scope.lon, b->view.lat0, b->view.lon0) + r <= (double)b->scope.nm);
}

static void gestures(unsigned delay_ms, double loss, double slowest, uint64_t seed)
{
    bench *b = bench_new(300, 150, delay_ms, loss, seed);
    const gm_traffic *distant = NULL;
    double far_nm = -1;
    size_t i;
    seen r;
    if (b == NULL)
        return;
    T_CASE("a map at rest sends nothing");
    r = watch(b, 60.0);
    T_EQ_INT(r.lost, 0);
    T_EQ_INT(r.messages, 0);
    expect_close(b);

    T_CASE("the wheel, into the aircraft");
    wheel(b, 12, 1.25, 1.5);
    r = watch(b, 20.0);
    T_EQ_INT(r.lost, 0);
    T_EQ_INT(r.missing, 0);
    T_ASSERT(r.messages <= 4);
    expect_close(b);

    T_CASE("the wheel, out again");
    wheel(b, 12, 1 / 1.25, 1.5);
    r = watch(b, 20.0);
    T_EQ_INT(r.lost, 0);
    T_EQ_INT(r.missing, 0);
    T_ASSERT(r.came > 50 && r.slowest <= slowest);
    T_ASSERT(r.messages < 12); /* less than one for each step */
    expect_close(b);

    T_CASE("in, out and in without a rest");
    wheel(b, 12, 1.25, 1.5);
    T_EQ_INT(watch(b, 2.0).lost, 0);
    wheel(b, 12, 1 / 1.25, 1.5);
    r = watch(b, 2.0);
    T_EQ_INT(r.lost, 0);
    T_ASSERT(r.slowest < 0.1); /* they never went */
    wheel(b, 8, 1.25, 1.0);
    T_EQ_INT(watch(b, 20.0).lost, 0);

    T_CASE("dragging there and back");
    drag(b, -10, 4);
    r = watch(b, 20.0);
    T_EQ_INT(r.lost, 0);
    T_EQ_INT(r.missing, 0);
    drag(b, 10, -4);
    r = watch(b, 20.0);
    T_EQ_INT(r.lost, 0);
    T_EQ_INT(r.missing, 0);
    T_ASSERT(r.came > 0 && r.slowest <= slowest);
    T_ASSERT(r.messages <= 8);
    expect_close(b);

    T_CASE("a jump to an aircraft from the list");
    for (i = 0; i < b->m->ntr; i++) {
        const gm_traffic *t = &b->m->tr[i];
        double d = gm_dist_nm(b->view.lat0, b->view.lon0, t->lat, t->lon);
        if (t->have_pose && d > far_nm) {
            far_nm = d;
            distant = t;
        }
    }
    T_ASSERT(distant != NULL);
    if (distant != NULL) {
        b->view.lat0 = distant->lat;
        b->view.lon0 = distant->lon;
    }
    r = watch(b, 20.0);
    T_EQ_INT(r.lost, 0);
    T_EQ_INT(r.missing, 0);
    T_ASSERT(r.slowest <= slowest);
    expect_close(b);

    T_CASE("smaller only when the position is there too");
    T_EQ_INT(b->early, 0);
    T_CASE("the server had nothing against any of it");
    T_EQ_INT(b->errors, 0);
    bench_free(b);
}

static void logoff_in_a_zoom(void)
{
    bench *b = bench_new(300, 150, 5, 0, 3);
    uint64_t session;
    T_CASE("who logs off goes at once, also while the map zooms");
    if (b == NULL)
        return;
    session = v2c_session(b->pilot);
    T_ASSERT(gm_find(b->m, session) != NULL);
    wheel(b, 12, 1.25, 1.5);
    (void)watch(b, 0.5);
    v2c_stop(b->pilot, b->sm.now);
    run(b, 1.2); /* the server's next round and its way here */
    T_ASSERT(gm_find(b->m, session) == NULL);
    T_ASSERT(b->m->ntr == DEMO);
    bench_free(b);
}

static void busy_hands(void)
{
    bench *b = bench_new(60, 20, 20, 0.005, 5);
    unsigned messages = 0;
    int i, lost = 0;
    T_CASE("a minute of dragging without a pause");
    if (b == NULL)
        return;
    for (i = 0; i < 30; i++) {
        seen r;
        drag(b, i / 2 % 2 ? 12.0f : -12.0f, 3);
        b->steps = 120;
        r = watch(b, 2.0);
        messages += r.messages;
        lost += r.lost;
    }
    T_EQ_INT(lost, 0);
    T_ASSERT(messages <= 120); /* the server takes 20 a second (docs/abuse-limits.md) */
    T_EQ_INT(b->errors, 0);
    bench_free(b);
}

void suite_gui_scope(void)
{
    gestures(5, 0, 1.5, 1);
    gestures(5, 0, 1.5, 4);
    gestures(80, 0.02, 3.0, 2);
    gestures(80, 0.02, 3.0, 6);
    logoff_in_a_zoom();
    busy_hands();
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The adapter library (src/adapter/). The session core and the hub run
 * against a real v2 server on the simulated network; every event any client
 * takes goes through promises(), which checks what adapter.h says about the
 * order of events, whatever the test is about. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "sim.h"
#include "suites.h"

#include "adapter/adapter.h"
#include "adapter/convert.h"
#include "adapter/core.h"
#include "adapter/hub.h"
#include "adapter/state.h"
#include "adapter/track.h"
#include "crypto/aead.h"
#include "crypto/noise.h"
#include "store/store.h"
#include "v2srv/v2srv.h"

#define SEC 1000000u
#define MS 1000u
#define MAXA 6
#define LAT0 53.42
#define LON0 (-6.27)
#define PI 3.14159265358979323846
#define DEG (PI / 180.0)
#define M_DEG 111194.92664455873

/* ---- what adapter.h promises ------------------------------------------------------------ */

typedef struct {
    int type, code, error, flags;
    uint64_t session, t;
    oa_peer peer;
    oa_pose pose;
    char text[160];
    int mtype, op, dest, mcode, facility, range, freq, argc;
    uint64_t from_id;
    char from[16], to[16], target[16], name[32], mtext[160], route[64], arg0[32];
} rec;

typedef struct {
    int state;                 /* of the client: 0 offline 1 connecting 2 online 3 reconnecting */
    int connects, offlines;
    oa_peer *there;
    size_t nthere, capthere;
    char own[16];
} promised;

static oa_peer *there(promised *p, uint64_t id)
{
    size_t i;
    for (i = 0; i < p->nthere; i++)
        if (p->there[i].session == id)
            return &p->there[i];
    return NULL;
}

static int pose_sane(const oa_pose *p)
{
    const double *v = &p->lat;
    size_t i;
    for (i = 0; i < 14; i++) /* lat .. track */
        if (!isfinite(v[i]))
            return 0;
    return fabs(p->lat) <= 90.0 && fabs(p->lon) <= 180.0;
}

/* Is ev allowed now? */
static void promises(promised *p, const oa_event *ev)
{
    oa_peer *q = there(p, ev->session);
    size_t i;
    T_ASSERT(ev->text != NULL && ev->size == sizeof *ev);
    switch (ev->type) {
    case OA_EV_CONNECTING:
        T_EQ_INT(p->state, 0);
        T_EQ_INT((int)p->nthere, 0);
        p->state = 1;
        p->connects++;
        return;
    case OA_EV_ONLINE:
        T_EQ_INT(p->state, ev->flags & OA_ONLINE_AGAIN ? 3 : 1);
        T_ASSERT(ev->session != 0);
        p->state = 2;
        return;
    case OA_EV_RECONNECTING:
        T_EQ_INT(p->state, 2);
        p->state = 3;
        return;
    case OA_EV_OFFLINE:
        T_ASSERT(p->state != 0);
        T_EQ_INT((int)p->nthere, 0); /* everyone left before */
        p->state = 0;
        p->offlines++;
        return;
    default: break;
    }
    T_ASSERT(p->state >= 2); /* everything else belongs to a session that was online */
    if (ev->type == OA_EV_MESSAGE) {
        const oa_msg *m = &ev->msg;
        T_ASSERT(m->from_name && m->to_name && m->target_name && m->name && m->text);
        for (i = 0; i < m->argc; i++)
            T_ASSERT(m->argv[i] != NULL);
        return;
    }
    T_ASSERT(ev->peer.session == ev->session);
    if (ev->type == OA_EV_PEER_APPEAR) {
        T_ASSERT(q == NULL);
        T_ASSERT(strcmp(ev->peer.callsign, p->own) != 0);
        for (i = 0; i < p->nthere; i++)
            T_ASSERT(strcmp(p->there[i].callsign, ev->peer.callsign) != 0);
        if (ev->peer.kind == OA_PILOT)
            T_ASSERT(pose_sane(&ev->pose) && ev->pose.lat != 0.0);
        if (p->nthere == p->capthere) {
            p->capthere = p->capthere ? 2u * p->capthere : 16u;
            p->there = realloc(p->there, p->capthere * sizeof *p->there);
            T_ASSERT(p->there != NULL);
        }
        p->there[p->nthere++] = ev->peer;
        return;
    }
    T_ASSERT(q != NULL); /* nothing about a peer before it appeared or after it left */
    if (q == NULL)
        return;
    if (ev->type == OA_EV_PEER_RENAMED) {
        T_EQ_STR(ev->text, q->callsign);
        T_ASSERT(strcmp(ev->peer.callsign, q->callsign) != 0);
        for (i = 0; i < p->nthere; i++)
            T_ASSERT(strcmp(p->there[i].callsign, ev->peer.callsign) != 0);
        *q = ev->peer;
        return;
    }
    T_EQ_STR(ev->peer.callsign, q->callsign);
    if (ev->type == OA_EV_POSITION)
        T_ASSERT(pose_sane(&ev->pose));
    else if (ev->type == OA_EV_PEER_CHANGED)
        *q = ev->peer;
    else if (ev->type == OA_EV_PEER_LEAVE)
        *q = p->there[--p->nthere];
    else
        t_fail(__FILE__, __LINE__, "event type %d", ev->type);
}

static void cut(char *dst, size_t cap, const char *src)
{
    size_t n = src ? strlen(src) : 0u;
    if (n >= cap)
        n = cap - 1u;
    if (n)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

/* ---- clients on a simulated network ------------------------------------------------------- */

typedef struct ah ah;
typedef void (*path_fn)(double t, oa_own *o);

typedef struct {
    ah *h;
    int idx;
    hub *hb;
    acore *a;
    int64_t off;
    uint16_t port;
    acore_config cfg;
    uint8_t dev[64];
    int dev_reg;
    astate_resume saved;
    int have_saved, clears;
    /* the client: takes its events unless lazy */
    int lazy;
    promised pr;
    rec *ev;
    size_t nev, capev;
    /* its simulator */
    path_fn fly;
    uint64_t every, next_frame;
    int frames, measured;
} at;

struct ah {
    sim sm;
    sim_node *sn;
    v2srv *v;
    v2srv_config cfg;
    noise_keypair key;
    store *db;
    tp_addr saddr;
    at t[MAXA];
    int nt;
    long long unix_ms;
    uint64_t began;
};

static void h_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    memset(out, 0, sizeof *out);
    if (len != 2 || memcmp(secret, "pw", 2) != 0 || cid < 1000 || cid > 1010)
        return;
    out->ok = 1;
    out->max_rating = cid == 1000 ? 12 : 5;
}

static const char *h_motd(void *ctx)
{
    (void)ctx;
    return "Welcome";
}

static uint64_t h_clock(void *ud) { return ((ah *)ud)->sm.now; }
static long long h_unix(void *ud) { return ((ah *)ud)->unix_ms + (long long)(((ah *)ud)->sm.now / 1000u); }
static void h_emit(void *ud, const tp_addr *to, const uint8_t *p, size_t n)
{
    ah *h = ud;
    sim_transmit(&h->sm, h->sn, to, p, n);
}
static uint64_t h_pump(sim *s, sim_node *n, uint64_t now)
{
    ah *h = n->ud;
    (void)s;
    return h->v ? v2srv_poll(h->v, now) : UINT64_MAX;
}

static void server_up(ah *h)
{
    h->v = v2srv_start(&h->cfg, NULL, NULL, NULL);
    T_ASSERT(h->v != NULL);
    if (h->sn == NULL) {
        h->sn = sim_add(&h->sm, v2srv_endpoint(h->v), &h->saddr, 0);
        h->sn->pump = h_pump;
        h->sn->ud = h;
    } else {
        h->sn->ep = v2srv_endpoint(h->v);
    }
}

static void server_down(ah *h)
{
    h->sn->ep = NULL;
    v2srv_stop(h->v);
    h->v = NULL;
}

static store *new_store(void)
{
    store *db = store_open(":memory:");
    int i;
    T_ASSERT(db != NULL);
    for (i = 1000; i <= 1010; i++) {
        store_user u;
        memset(&u, 0, sizeof u);
        u.cid = i;
        cut(u.first_name, sizeof u.first_name, "User");
        cut(u.password_hash, sizeof u.password_hash, "x");
        u.network_rating = 5;
        T_EQ_INT(store_user_create(db, &u), 0);
    }
    return db;
}

/* The server forgets everyone: a new database, and the tokens have expired. */
static void server_forgets(ah *h)
{
    store_close(h->db);
    h->db = new_store();
    h->cfg.db = h->db;
    h->unix_ms += 86400000LL;
}

static void h_init(ah *h, uint64_t seed)
{
    uint8_t priv[32];
    memset(h, 0, sizeof *h);
    sim_init(&h->sm, seed);
    h->began = h->sm.now;
    memset(priv, 0x21, sizeof priv);
    noise_keypair_from_private(&h->key, priv);
    h->saddr = sim_addr4(10, 0, 0, 1, 6810);
    h->db = new_store();
    h->unix_ms = 1800000000000LL;
    v2srv_config_defaults(&h->cfg);
    h->cfg.external = 1;
    h->cfg.listen = "10.0.0.1:6810";
    h->cfg.key = h->key;
    h->cfg.auth = h_auth;
    h->cfg.motd = h_motd;
    h->cfg.emit = h_emit;
    h->cfg.emit_ud = h;
    h->cfg.random = sim_random_cb;
    h->cfg.random_ud = &h->sm;
    h->cfg.build_threads = 1;
    h->cfg.db = h->db;
    h->cfg.unix_ms = h_unix;
    h->cfg.unix_ud = h;
    h->cfg.clock = h_clock;
    h->cfg.clock_ud = h;
    server_up(h);
}

/* Seconds since the test began: the clock of the flights. */
static double secs(const ah *h, uint64_t t) { return (double)(t - h->began) / 1e6; }

static uint64_t a_now(const at *t) { return (uint64_t)((int64_t)t->h->sm.now + t->off); }

static void a_drain(at *t)
{
    oa_event ev;
    memset(&ev, 0, sizeof ev);
    ev.size = sizeof ev;
    while (hub_next(t->hb, a_now(t), &ev)) {
        rec *r;
        promises(&t->pr, &ev);
        if (t->nev == t->capev) {
            t->capev = t->capev ? 2u * t->capev : 64u;
            t->ev = realloc(t->ev, t->capev * sizeof *t->ev);
            T_ASSERT(t->ev != NULL);
        }
        r = &t->ev[t->nev++];
        memset(r, 0, sizeof *r);
        r->type = ev.type;
        r->code = ev.code;
        r->error = ev.error;
        r->flags = ev.flags;
        r->session = ev.session;
        r->t = t->h->sm.now;
        r->peer = ev.peer;
        r->pose = ev.pose;
        cut(r->text, sizeof r->text, ev.text);
        if (ev.type == OA_EV_MESSAGE) {
            r->mtype = ev.msg.type;
            r->op = ev.msg.op;
            r->dest = ev.msg.dest;
            r->mcode = ev.msg.code;
            r->facility = ev.msg.facility;
            r->range = (int)ev.msg.range_nm;
            r->freq = ev.msg.nfreq ? (int)ev.msg.freq_khz[0] : 0;
            r->argc = (int)ev.msg.argc;
            r->from_id = ev.msg.from;
            cut(r->from, sizeof r->from, ev.msg.from_name);
            cut(r->to, sizeof r->to, ev.msg.to_name);
            cut(r->target, sizeof r->target, ev.msg.target_name);
            cut(r->name, sizeof r->name, ev.msg.name);
            cut(r->mtext, sizeof r->mtext, ev.msg.text);
            cut(r->route, sizeof r->route, ev.msg.plan ? ev.msg.plan->route : "");
            cut(r->arg0, sizeof r->arg0, ev.msg.argc ? ev.msg.argv[0] : "");
        }
        ev.size = sizeof ev;
    }
}

/* One pass of the library's thread and one of the client's. */
static uint64_t a_step(at *t)
{
    uint64_t now = a_now(t), next;
    if (t->fly != NULL && t->h->sm.now >= t->next_frame) {
        oa_own o;
        memset(&o, 0, sizeof o);
        o.size = sizeof o;
        o.have_velocity = t->measured;
        o.squawk = 1200;
        o.xpdr = OA_XPDR_MODE_C;
        t->fly(secs(t->h, t->h->sm.now), &o);
        T_EQ_INT(hub_set_own(t->hb, &o, now), 0);
        t->frames++;
        t->next_frame = t->h->sm.now + t->every;
    }
    next = acore_poll(t->a, now);
    if (!t->lazy)
        a_drain(t);
    next = (uint64_t)((int64_t)next - t->off);
    return t->fly != NULL && t->next_frame < next ? t->next_frame : next;
}

static uint64_t a_pump(sim *s, sim_node *n, uint64_t now)
{
    at *t = n->ud;
    uint64_t next;
    (void)s;
    (void)now;
    if (t->a == NULL)
        return UINT64_MAX;
    next = a_step(t);
    return (uint64_t)((int64_t)next + t->off);
}

static int a_created(void *ud, v2c *c)
{
    at *t = ud;
    tp_addr a = sim_addr4(10, 0, 2, (uint8_t)(t->idx + 1), t->port++);
    sim_node *n = sim_add(&t->h->sm, v2c_endpoint(c), &a, t->off);
    n->pump = a_pump;
    n->ud = t;
    return 0;
}

static void a_freeing(void *ud, v2c *c)
{
    at *t = ud;
    size_t i;
    for (i = 0; i < t->h->sm.nnodes; i++)
        if (t->h->sm.nodes[i].ep == v2c_endpoint(c))
            t->h->sm.nodes[i].ep = NULL;
}

static int a_dev_registered(void *ud, const char *network, uint32_t cid)
{
    (void)network;
    (void)cid;
    return ((at *)ud)->dev_reg;
}
static void a_dev_remember(void *ud, const char *network, uint32_t cid, int registered)
{
    (void)network;
    (void)cid;
    ((at *)ud)->dev_reg = registered;
}

static void a_resume_save(void *ud, int role, const char *callsign, const astate_resume *r)
{
    at *t = ud;
    T_ASSERT(role >= OA_PILOT && callsign[0] != '\0');
    t->have_saved = r != NULL;
    if (r != NULL)
        t->saved = *r;
    else
        t->clears++;
}
static int a_resume_load(void *ud, int role, const char *callsign, astate_resume *out)
{
    at *t = ud;
    (void)role;
    (void)callsign;
    if (t->have_saved)
        *out = t->saved;
    return t->have_saved;
}
static long long a_unix(void *ud) { return h_unix(((at *)ud)->h) / 1000; }

/* A client. tune (may be NULL) changes its configuration before it starts. */
static at *a_new(ah *h, void (*tune)(at *t))
{
    at *t = &h->t[h->nt];
    memset(t, 0, sizeof *t);
    t->h = h;
    t->idx = h->nt++;
    t->off = (int64_t)(t->idx + 1) * 700001;
    t->port = 40000;
    t->hb = hub_new(NULL, NULL);
    t->cfg.servers[0].addr = h->saddr;
    memcpy(t->cfg.servers[0].pub, h->key.pub, 32);
    t->cfg.nservers = 1;
    t->cfg.network = "testnet";
    t->cfg.client_name = "unit test";
    t->cfg.hold_ms = 60000;
    t->cfg.v2c_created = a_created;
    t->cfg.v2c_freeing = a_freeing;
    t->cfg.ud = t;
    t->cfg.random = sim_random_cb;
    t->cfg.random_ud = &h->sm;
    t->cfg.unix_s = a_unix;
    if (tune)
        tune(t);
    t->a = acore_new(&t->cfg, t->hb, a_now(t));
    T_ASSERT(t->hb != NULL && t->a != NULL);
    return t;
}

static void with_device(at *t)
{
    uint8_t seed[32], pub[32];
    memset(seed, 0x40 + t->idx, sizeof seed);
    ed25519_keypair(pub, t->dev, seed);
    t->cfg.device_secret = t->dev;
    t->cfg.dev_registered = a_dev_registered;
    t->cfg.dev_remember = a_dev_remember;
}

static void with_resume(at *t)
{
    t->cfg.resume_save = a_resume_save;
    t->cfg.resume_load = a_resume_load;
}

static void with_positions(at *t) { t->cfg.position_ms = 1000; }

static void h_run(ah *h, uint64_t us)
{
    uint64_t end = h->sm.now + us;
    while (h->sm.now < end) {
        int i;
        for (i = 0; i < h->nt; i++) /* also those without a connection */
            if (h->t[i].a != NULL)
                (void)a_step(&h->t[i]);
        (void)sim_run(&h->sm, h->sm.now + 20u * MS < end ? h->sm.now + 20u * MS : end, NULL, NULL);
    }
}

static void a_kill(at *t) /* the process dies: no logoff */
{
    acore_free(t->a);
    t->a = NULL;
    hub_free(t->hb);
    t->hb = NULL;
}

static void h_free(ah *h)
{
    int i;
    size_t k;
    for (i = 0; i < h->nt; i++) {
        if (h->t[i].a != NULL)
            a_kill(&h->t[i]);
        free(h->t[i].ev);
        free(h->t[i].pr.there);
    }
    for (k = 0; k < h->sm.nnodes; k++)
        if (&h->sm.nodes[k] != h->sn)
            h->sm.nodes[k].ep = NULL;
    if (h->v)
        server_down(h);
    store_close(h->db);
    sim_free(&h->sm);
}

static int a_login_pw(at *t, int role, const char *cs, uint32_t cid, int rating, const char *pw)
{
    oa_login l;
    memset(&l, 0, sizeof l);
    l.size = sizeof l;
    l.role = role;
    l.callsign = cs;
    l.password = pw;
    l.real_name = "Test User";
    l.cid = cid;
    l.rating = rating;
    if (hub_connect(t->hb, &l) != 0)
        return -1;
    cut(t->pr.own, sizeof t->pr.own, cs);
    return 0;
}

static void a_pilot(at *t, const char *cs, uint32_t cid) { T_EQ_INT(a_login_pw(t, OA_PILOT, cs, cid, 1, "pw"), 0); }
static void a_atc(at *t, const char *cs, uint32_t cid) { T_EQ_INT(a_login_pw(t, OA_ATC, cs, cid, 5, "pw"), 0); }

static void a_fly(at *t, path_fn fly, uint32_t hz)
{
    t->fly = fly;
    t->every = SEC / hz;
    t->next_frame = 0;
}

static void a_place(at *t, int facility, uint32_t freq, double lat, double lon)
{
    oa_controller c;
    memset(&c, 0, sizeof c);
    c.size = sizeof c;
    c.facility = facility;
    c.range_nm = 100;
    c.nfreq = freq ? 1u : 0u;
    c.freq_khz[0] = freq;
    c.ncentres = 1;
    c.lat[0] = lat;
    c.lon[0] = lon;
    T_EQ_INT(hub_set_controller(t->hb, &c), 0);
}

static oa_msg msg(int type, int dest, const char *to, const char *text)
{
    oa_msg m;
    memset(&m, 0, sizeof m);
    m.size = sizeof m;
    m.type = type;
    m.dest = dest;
    m.to_name = to;
    m.text = text;
    return m;
}

static int a_text(at *t, const char *to, const char *text)
{
    oa_msg m = msg(OA_MSG_TEXT, OA_TO_PEER, to, text);
    return hub_send(t->hb, &m);
}

/* ---- what a client was told ------------------------------------------------------------------ */

/* The k-th event of this type (cs: of this peer, or NULL) since mark. */
static const rec *find(const at *t, size_t mark, int type, const char *cs, int k)
{
    size_t i;
    for (i = mark; i < t->nev; i++)
        if (t->ev[i].type == type && (cs == NULL || strcmp(t->ev[i].peer.callsign, cs) == 0) && k-- == 0)
            return &t->ev[i];
    return NULL;
}

static int count(const at *t, size_t mark, int type, const char *cs)
{
    int n = 0;
    while (find(t, mark, type, cs, n) != NULL)
        n++;
    return n;
}

static const rec *find_msg(const at *t, size_t mark, int mtype, const char *from)
{
    size_t i;
    for (i = mark; i < t->nev; i++)
        if (t->ev[i].type == OA_EV_MESSAGE && t->ev[i].mtype == mtype &&
            (from == NULL || strcmp(t->ev[i].from, from) == 0))
            return &t->ev[i];
    return NULL;
}

static int count_msg(const at *t, size_t mark, int mtype, const char *text)
{
    size_t i;
    int n = 0;
    for (i = mark; i < t->nev; i++)
        n += t->ev[i].type == OA_EV_MESSAGE && t->ev[i].mtype == mtype &&
             (text == NULL || strcmp(t->ev[i].mtext, text) == 0);
    return n;
}

static int state_of(at *t)
{
    oa_status st;
    memset(&st, 0, sizeof st);
    st.size = sizeof st;
    hub_get_status(t->hb, &st);
    return st.state;
}

static int pose_of(at *t, const char *cs, oa_pose *out)
{
    oa_peer p;
    return hub_find(t->hb, cs, &p) == 0 ? hub_pose(t->hb, p.session, a_now(t), out) : -1;
}

static int sessions(ah *h)
{
    v2srv_stats st;
    v2srv_get_stats(h->v, &st);
    return (int)st.sessions;
}

static int rejected(ah *h)
{
    v2srv_stats st;
    v2srv_get_stats(h->v, &st);
    return (int)st.states_rejected;
}

/* ---- flights ----------------------------------------------------------------------------------- */

static void at_enu(double n, double e, double alt_m, oa_own *o)
{
    o->lat = LAT0 + n / M_DEG;
    o->lon = LON0 + e / (M_DEG * cos(LAT0 * DEG));
    o->alt_ft = alt_m / 0.3048;
}

/* East at 120 m/s, 1 km up. */
static void straight(double t, oa_own *o)
{
    at_enu(0.0, 120.0 * t, 1000.0, o);
    o->heading = 90.0;
    o->ve = 120.0;
}

/* A level 3 degrees/s turn at 25 degrees of bank, 85 m/s. */
static void turning(double t, oa_own *o)
{
    double w = 3.0 * DEG, r = 85.0 / w, h = w * t;
    at_enu(r * sin(h), r * (1.0 - cos(h)), 1000.0, o);
    o->heading = fmod(h / DEG, 360.0);
    o->bank = 25.0;
    o->pitch = 3.0;
    o->vn = 85.0 * cos(h);
    o->ve = 85.0 * sin(h);
    /* what gyros measure in it */
    o->pitch_rate = 3.0 * sin(25.0 * DEG) * cos(3.0 * DEG);
    o->bank_rate = -3.0 * sin(3.0 * DEG);
    o->yaw_rate = 3.0 * cos(25.0 * DEG) * cos(3.0 * DEG);
}

static void parked(double t, oa_own *o)
{
    (void)t;
    at_enu(300.0, 0.0, 70.0, o);
    o->heading = 280.0;
    o->on_ground = 1;
}

static void parked2(double t, oa_own *o)
{
    (void)t;
    at_enu(300.0, 100.0, 70.0, o);
    o->heading = 100.0;
    o->on_ground = 1;
}

/* Metres north and east of a from b. */
static void offset_m(double lat, double lon, double lat2, double lon2, double *n, double *e)
{
    *n = (lat - lat2) * M_DEG;
    *e = (lon - lon2) * M_DEG * cos(lat2 * DEG);
}

static double apart_m(const oa_pose *p, path_fn fly, double t)
{
    oa_own o;
    double n, e;
    memset(&o, 0, sizeof o);
    fly(t, &o);
    offset_m(p->lat, p->lon, o.lat, o.lon, &n, &e);
    return hypot(n, e);
}

/* ---- the session's life -------------------------------------------------------------------------- */

static void test_login(void)
{
    ah h;
    at *a, *b;
    const rec *r;
    oa_pose p;
    oa_msg m;
    size_t mark;
    T_CASE("adapter: log in, see and be seen, log off");
    h_init(&h, 1);
    a = a_new(&h, with_positions);
    b = a_new(&h, NULL);
    T_EQ_INT(state_of(a), 0);
    T_EQ_INT(a_text(a, "BAW1", "too early"), -1);
    a_pilot(a, "EIN1", 1003);
    T_EQ_INT(state_of(a), 1); /* at once, not when the library's thread gets to it */
    T_EQ_INT(a_login_pw(a, OA_PILOT, "EIN1", 1003, 1, "pw"), -1); /* a session is up */
    a_pilot(b, "BAW1", 1004);
    a_fly(a, parked, 30);
    a_fly(b, turning, 30);
    h_run(&h, 5 * SEC);
    T_EQ_INT(state_of(a), 2);
    T_EQ_INT(a->ev[0].type, OA_EV_CONNECTING);
    T_EQ_INT(a->ev[1].type, OA_EV_ONLINE);
    T_EQ_INT(a->ev[1].flags, 0);
    r = find_msg(a, 0, OA_MSG_NOTICE, "SERVER");
    T_ASSERT(r != NULL && strcmp(r->mtext, "Welcome") == 0 && r->op == 1);
    T_EQ_INT(count(a, 0, OA_EV_PEER_APPEAR, NULL), 1);
    r = find(a, 0, OA_EV_PEER_APPEAR, "BAW1", 0);
    T_ASSERT(r != NULL);
    if (r != NULL) {
        T_EQ_INT(r->peer.kind, OA_PILOT);
        T_EQ_INT((int)r->peer.cid, 1004);
        T_EQ_STR(r->peer.label, "BAW1");
        T_EQ_STR(r->peer.real_name, "Test User");
        T_EQ_INT(r->pose.squawk, 1200);
        T_EQ_INT(r->pose.xpdr, OA_XPDR_MODE_C);
        T_ASSERT(apart_m(&r->pose, turning, secs(&h, r->t)) < 20.0);
    }
    T_ASSERT(count(a, 0, OA_EV_POSITION, "BAW1") >= 2);
    T_EQ_INT(count(b, 0, OA_EV_POSITION, NULL), 0); /* position_ms 0 */
    T_EQ_INT(pose_of(b, "EIN1", &p), 0);
    T_ASSERT(p.on_ground && p.gs_kt == 0.0 && fabs(p.heading - 280.0) < 0.01);
    T_EQ_INT(a_text(a, "BAW1", "hello"), 0);
    m = msg(OA_MSG_KILL, OA_TO_PEER, NULL, "");
    T_EQ_INT(hub_send(a->hb, &m), -1); /* whom? */
    m = msg(99, OA_TO_PEER, "BAW1", "");
    T_EQ_INT(hub_send(a->hb, &m), -1);
    h_run(&h, 1 * SEC);
    r = find_msg(b, 0, OA_MSG_TEXT, "EIN1");
    T_ASSERT(r != NULL && strcmp(r->mtext, "hello") == 0 && strcmp(r->to, "BAW1") == 0);
    mark = b->nev;
    hub_disconnect(a->hb);
    T_EQ_INT(state_of(a), 0);
    T_EQ_INT(a_text(a, "BAW1", "too late"), -1);
    h_run(&h, 1 * SEC);
    r = &a->ev[a->nev - 1u];
    T_EQ_INT(r->type, OA_EV_OFFLINE);
    T_EQ_INT(r->code, OA_OFF_REQUESTED);
    T_EQ_INT(a->pr.offlines, 1);
    T_EQ_INT(count(a, 0, OA_EV_PEER_LEAVE, "BAW1"), 1);
    r = find(b, mark, OA_EV_PEER_LEAVE, "EIN1", 0);
    T_ASSERT(r != NULL && r->code == 2);
    T_EQ_INT(sessions(&h), 1);
    hub_disconnect(a->hb); /* nothing is up: no event */
    h_run(&h, 1 * SEC);
    T_EQ_INT(a->pr.offlines, 1);

    T_CASE("adapter: the same client logs in again, as someone else");
    a_atc(a, "EIDW_TWR", 1005);
    a_place(a, 4, 118600, LAT0, LON0);
    h_run(&h, 4 * SEC);
    T_EQ_INT(state_of(a), 2);
    r = find(b, mark, OA_EV_PEER_APPEAR, "EIDW_TWR", 0);
    T_ASSERT(r != NULL && r->peer.kind == OA_ATC && r->peer.rating == 5);
    r = find_msg(b, mark, OA_MSG_ATC_CONFIG, "EIDW_TWR");
    T_ASSERT(r != NULL && r->freq == 118600 && r->facility == 4 && r->range == 100);
    T_EQ_INT(pose_of(b, "EIDW_TWR", &p), 0);
    T_ASSERT(fabs(p.lat - LAT0) < 1e-6 && fabs(p.lon - LON0) < 1e-6 && p.alt_ft == 0.0);
    T_EQ_INT(count(b, mark, OA_EV_POSITION, "EIDW_TWR"), 1);
    a_place(a, 4, 121900, LAT0 + 0.01, LON0);
    h_run(&h, 4 * SEC);
    T_EQ_INT(count(b, mark, OA_EV_POSITION, "EIDW_TWR"), 2);
    T_EQ_INT(count_msg(b, mark, OA_MSG_ATC_CONFIG, NULL), 2);
    T_EQ_INT(rejected(&h), 0);
    h_free(&h);
}

static void test_refused(void)
{
    ah h;
    at *a, *b;
    const rec *r;
    oa_login l;
    T_CASE("adapter: a refused login is one OFFLINE that says why");
    h_init(&h, 2);
    a = a_new(&h, NULL);
    b = a_new(&h, NULL);
    T_EQ_INT(a_login_pw(a, OA_PILOT, "EIN1", 1003, 1, "wrong"), 0);
    h_run(&h, 3 * SEC);
    r = &a->ev[a->nev - 1u];
    T_EQ_INT((int)a->nev, 2);
    T_EQ_INT(r->type, OA_EV_OFFLINE);
    T_EQ_INT(r->code, OA_OFF_REFUSED);
    T_EQ_INT(r->error, V2_EC_AUTH_FAILED);
    T_ASSERT(r->text[0] != '\0');
    T_EQ_INT(a_login_pw(a, OA_PILOT, "EIN1", 1003, 1, ""), 0); /* no device key either */
    h_run(&h, 1 * SEC);
    T_EQ_INT(a->pr.offlines, 2);
    T_EQ_INT(a->ev[a->nev - 1u].error, V2_EC_AUTH_FAILED);
    a_pilot(a, "EIN1", 1003); /* and then the right one */
    h_run(&h, 3 * SEC);
    T_EQ_INT(state_of(a), 2);

    T_CASE("adapter: oa_connect refuses fields that cannot be right");
    memset(&l, 0, sizeof l);
    l.size = sizeof l;
    l.role = OA_PILOT;
    l.callsign = "ei-1!";
    l.password = "pw";
    l.cid = 1004;
    T_EQ_INT(hub_connect(b->hb, &l), -1);
    l.callsign = NULL;
    T_EQ_INT(hub_connect(b->hb, &l), -1);
    l.callsign = "BAW1";
    l.cid = 0;
    T_EQ_INT(hub_connect(b->hb, &l), -1);
    l.cid = 1004;
    l.role = 9;
    T_EQ_INT(hub_connect(b->hb, &l), -1);
    h_run(&h, 1 * SEC);
    T_EQ_INT((int)b->nev, 0);

    T_CASE("adapter: the user gives up while connecting; a server that never answers");
    server_down(&h);
    a_pilot(b, "BAW1", 1004);
    h_run(&h, 2 * SEC);
    T_EQ_INT(state_of(b), 1);
    hub_disconnect(b->hb);
    h_run(&h, 1 * SEC);
    T_EQ_INT(b->pr.offlines, 1);
    T_EQ_INT(b->ev[b->nev - 1u].code, OA_OFF_REQUESTED);
    a_pilot(b, "BAW1", 1004);
    h_run(&h, 29 * SEC);
    T_EQ_INT(b->pr.offlines, 1);
    h_run(&h, 2 * SEC);
    T_EQ_INT(b->pr.offlines, 2);
    T_EQ_INT(b->ev[b->nev - 1u].code, OA_OFF_UNREACHABLE);
    h_free(&h);
}

/* Three clients and a server restart; forgets: it no longer knows them. */
static void restart(int forgets)
{
    ah h;
    at *a, *b, *c;
    size_t ma, mc;
    uint64_t id, cid;
    oa_peer p;
    oa_status st;
    T_CASE(forgets ? "adapter: a restarted server that forgot everyone: nobody leaves or appears"
                   : "adapter: a server restart (resume): nobody leaves or appears");
    h_init(&h, 30u + (unsigned)forgets);
    a = a_new(&h, with_positions);
    b = a_new(&h, NULL);
    c = a_new(&h, NULL);
    a_pilot(a, "EIN1", 1003);
    a_pilot(b, "BAW1", 1004);
    a_atc(c, "EIDW_TWR", 1005);
    a_place(c, 4, 118600, LAT0, LON0);
    a_fly(a, parked, 10);
    a_fly(b, parked2, 10);
    h_run(&h, 5 * SEC);
    T_EQ_INT((int)a->pr.nthere, 2);
    T_EQ_INT((int)c->pr.nthere, 2);
    T_EQ_INT(hub_find(a->hb, "BAW1", &p), 0);
    id = p.session;
    T_EQ_INT(hub_find(a->hb, "EIDW_TWR", &p), 0);
    cid = p.session;
    ma = a->nev;
    mc = c->nev;
    server_down(&h);
    h_run(&h, 5 * SEC);
    T_EQ_INT(state_of(a), 3);
    T_EQ_INT(a_text(a, "BAW1", "sent while away"), 0);
    if (forgets)
        server_forgets(&h);
    server_up(&h);
    h_run(&h, 15 * SEC);
    T_EQ_INT(state_of(a), 2);
    T_EQ_INT(a->pr.offlines + b->pr.offlines + c->pr.offlines, 0);
    T_EQ_INT(count(a, ma, OA_EV_RECONNECTING, NULL), 1);
    T_EQ_INT(count(a, ma, OA_EV_ONLINE, NULL), 1);
    T_EQ_INT(find(a, ma, OA_EV_ONLINE, NULL, 0)->flags, OA_ONLINE_AGAIN);
    T_EQ_INT(count(a, ma, OA_EV_PEER_APPEAR, NULL) + count(a, ma, OA_EV_PEER_LEAVE, NULL), 0);
    T_EQ_INT(count(c, mc, OA_EV_PEER_APPEAR, NULL) + count(c, mc, OA_EV_PEER_LEAVE, NULL), 0);
    T_EQ_INT(hub_find(a->hb, "BAW1", &p), 0);
    T_ASSERT(p.session == id); /* the same person to the client, whatever the server calls them */
    T_ASSERT(count(a, ma, OA_EV_POSITION, "BAW1") >= 15); /* also while away */
    T_EQ_INT(count_msg(b, 0, OA_MSG_TEXT, "sent while away"), 1);
    T_EQ_INT(count_msg(a, ma, OA_MSG_NOTICE, "Welcome"), 0); /* once is enough */
    T_EQ_INT(count_msg(a, ma, OA_MSG_ATC_CONFIG, NULL), 0);  /* nothing changed */
    memset(&st, 0, sizeof st);
    st.size = sizeof st;
    hub_get_status(a->hb, &st);
    T_EQ_INT((int)st.resumes, forgets ? 0 : 1);
    T_EQ_INT((int)st.reconnects, 1);
    {   /* by the id it had before, too */
        oa_msg m = msg(OA_MSG_TEXT, OA_TO_PEER, NULL, "by id");
        m.to = cid;
        T_EQ_INT(hub_send(a->hb, &m), 0);
        h_run(&h, 1 * SEC);
        T_EQ_INT(count_msg(c, mc, OA_MSG_TEXT, "by id"), 1);
    }
    /* The restarted server was told the controller's frequency again. */
    b = a_new(&h, NULL);
    a_pilot(b, "AFR1", 1006);
    a_fly(b, parked, 10);
    h_run(&h, 4 * SEC);
    T_ASSERT(find_msg(b, 0, OA_MSG_ATC_CONFIG, "EIDW_TWR") != NULL);
    T_ASSERT(find(b, 0, OA_EV_PEER_APPEAR, "BAW1", 0) != NULL);
    h_free(&h);
}

static void test_restart(void)
{
    ah h;
    at *a, *b, *c;
    size_t mark;
    const rec *r;
    uint64_t back;
    restart(0);
    restart(1);

    T_CASE("adapter: someone who is gone after a restart leaves, a few seconds later");
    h_init(&h, 33);
    a = a_new(&h, NULL);
    b = a_new(&h, NULL);
    c = a_new(&h, NULL);
    a_pilot(a, "EIN1", 1003);
    a_pilot(b, "BAW1", 1004);
    a_pilot(c, "AFR1", 1005);
    a_fly(a, parked, 10);
    a_fly(b, parked2, 10);
    a_fly(c, parked2, 10);
    h_run(&h, 5 * SEC);
    mark = a->nev;
    server_down(&h);
    a_kill(b);
    h_run(&h, 5 * SEC);
    server_forgets(&h);
    server_up(&h);
    h_run(&h, 15 * SEC);
    back = find(a, mark, OA_EV_ONLINE, NULL, 0)->t;
    r = find(a, mark, OA_EV_PEER_LEAVE, "BAW1", 0);
    T_ASSERT(r != NULL && r->t >= back + 4u * SEC && r->t <= back + 6u * SEC);
    T_EQ_INT(count(a, mark, OA_EV_PEER_LEAVE, NULL), 1);
    T_EQ_INT(count(a, mark, OA_EV_PEER_APPEAR, NULL), 0);

    T_CASE("adapter: a disconnect while reconnecting");
    server_down(&h);
    h_run(&h, 5 * SEC);
    T_EQ_INT(state_of(a), 3);
    hub_disconnect(a->hb);
    h_run(&h, 1 * SEC);
    T_EQ_INT(a->pr.offlines, 1);
    T_EQ_INT(a->ev[a->nev - 1u].type, OA_EV_OFFLINE);
    h_free(&h);
}

static const uint8_t *second_key;
static void with_two_servers(at *t)
{
    t->cfg.servers[1] = t->cfg.servers[0];
    memcpy(t->cfg.servers[1].pub, second_key, 32);
    t->cfg.nservers = 2;
}

static void test_failover(void)
{
    ah h;
    at *a, *b;
    noise_keypair k2;
    uint8_t priv[32];
    size_t mark;
    T_CASE("adapter: failover to another server");
    memset(priv, 0x33, sizeof priv);
    noise_keypair_from_private(&k2, priv);
    second_key = k2.pub;
    h_init(&h, 4);
    a = a_new(&h, with_two_servers);
    b = a_new(&h, with_two_servers);
    a_pilot(a, "EIN1", 1003);
    a_pilot(b, "BAW1", 1004);
    a_fly(a, parked, 10);
    a_fly(b, parked2, 10);
    h_run(&h, 5 * SEC);
    T_EQ_INT((int)a->pr.nthere, 1);
    mark = a->nev;
    server_down(&h);
    h.cfg.key = k2;
    h.cfg.edge_id = 2;
    h_run(&h, 1 * SEC);
    server_up(&h);
    h_run(&h, 25 * SEC);
    T_EQ_INT(state_of(a), 2);
    T_EQ_INT(state_of(b), 2);
    T_EQ_INT(a->pr.offlines, 0);
    T_EQ_INT(count(a, mark, OA_EV_RECONNECTING, NULL), 1);
    T_EQ_INT(count(a, mark, OA_EV_PEER_APPEAR, NULL) + count(a, mark, OA_EV_PEER_LEAVE, NULL), 0);
    h_free(&h);
}

static void test_resume(void)
{
    ah h;
    at *a, *b, *a2;
    size_t mark;
    uint64_t own;
    T_CASE("adapter: a client that crashed resumes its session with the same login");
    h_init(&h, 5);
    a = a_new(&h, with_resume);
    b = a_new(&h, NULL);
    a_pilot(a, "EIN1", 1003);
    a_pilot(b, "BAW1", 1004);
    a_fly(a, parked, 10);
    a_fly(b, parked2, 10);
    h_run(&h, 5 * SEC);
    T_ASSERT(a->have_saved);
    own = find(a, 0, OA_EV_ONLINE, NULL, 0)->session;
    mark = b->nev;
    a_kill(a);
    h_run(&h, 2 * SEC);
    a2 = a_new(&h, with_resume);
    a2->saved = a->saved;
    a2->have_saved = 1;
    a_pilot(a2, "EIN1", 1003);
    a_fly(a2, parked, 10);
    h_run(&h, 5 * SEC);
    T_EQ_INT(state_of(a2), 2);
    T_ASSERT(find(a2, 0, OA_EV_ONLINE, NULL, 0)->session == own);
    T_EQ_INT(find(a2, 0, OA_EV_ONLINE, NULL, 0)->flags, 0); /* new to this client */
    T_EQ_INT(count(a2, 0, OA_EV_PEER_APPEAR, "BAW1"), 1);
    T_EQ_INT(count(b, mark, OA_EV_PEER_LEAVE, NULL) + count(b, mark, OA_EV_PEER_APPEAR, NULL), 0);

    T_CASE("adapter: a logoff forgets the resume token; another password does not use it");
    a->saved = a2->saved;
    hub_disconnect(a2->hb);
    h_run(&h, 1 * SEC);
    T_ASSERT(!a2->have_saved && a2->clears >= 1);
    a2->saved = a->saved;
    a2->have_saved = 1;
    T_EQ_INT(a_login_pw(a2, OA_PILOT, "EIN1", 1003, 1, "no"), 0);
    h_run(&h, 3 * SEC);
    T_EQ_INT(a2->ev[a2->nev - 1u].code, OA_OFF_REFUSED);
    h_free(&h);
}

static void test_hold(void)
{
    ah h;
    at *a, *b;
    size_t ma, mb;
    uint64_t own;
    oa_pose p, q;
    T_CASE("adapter: the client goes away: the aircraft stands, the session stays");
    h_init(&h, 6);
    a = a_new(&h, NULL);
    b = a_new(&h, NULL);
    a_pilot(a, "EIN1", 1003);
    a_pilot(b, "BAW1", 1004);
    a_fly(a, straight, 20);
    a_fly(b, parked2, 10);
    h_run(&h, 5 * SEC);
    own = find(a, 0, OA_EV_ONLINE, NULL, 0)->session;
    ma = a->nev;
    mb = b->nev;
    a->fly = NULL;
    hub_abandon(a->hb);
    h_run(&h, 5 * SEC);
    T_EQ_INT(a->pr.offlines, 1);
    T_EQ_INT(state_of(a), 0);
    T_EQ_INT(sessions(&h), 2);
    T_EQ_INT(pose_of(b, "EIN1", &p), 0);
    h_run(&h, 20 * SEC);
    T_EQ_INT(pose_of(b, "EIN1", &q), 0);
    T_ASSERT(p.lat == q.lat && p.lon == q.lon && q.gs_kt == 0.0 && q.paused);
    T_EQ_INT((int)a->nev - (int)ma, 2); /* BAW1's LEAVE and OFFLINE, then silence */

    T_CASE("adapter: back within the hold: the same session, seen as a fresh login");
    ma = a->nev;
    a_pilot(a, "EIN1", 1003);
    a_fly(a, straight, 20);
    h_run(&h, 5 * SEC);
    T_EQ_INT(state_of(a), 2);
    T_ASSERT(find(a, ma, OA_EV_ONLINE, NULL, 0)->session == own);
    T_EQ_INT(find(a, ma, OA_EV_ONLINE, NULL, 0)->flags, 0);
    T_EQ_INT(count(a, ma, OA_EV_PEER_APPEAR, "BAW1"), 1);
    T_EQ_INT(count(b, mb, OA_EV_PEER_LEAVE, NULL) + count(b, mb, OA_EV_PEER_APPEAR, NULL), 0);
    T_EQ_INT(pose_of(b, "EIN1", &q), 0);
    T_ASSERT(apart_m(&q, straight, secs(&h, h.sm.now)) < 30.0 && !q.paused);

    T_CASE("adapter: a server restart during a hold");
    a->fly = NULL;
    hub_abandon(a->hb);
    h_run(&h, 2 * SEC);
    ma = a->nev;
    server_down(&h);
    h_run(&h, 5 * SEC);
    T_EQ_INT((int)(a->nev - ma), 0);
    a_pilot(a, "EIN1", 1003); /* back while the connection is not */
    h_run(&h, 1 * SEC);
    T_EQ_INT(state_of(a), 1);
    server_up(&h);
    h_run(&h, 15 * SEC);
    T_EQ_INT(state_of(a), 2);
    T_EQ_INT(count(a, ma, OA_EV_RECONNECTING, NULL), 0);
    T_EQ_INT(count(a, ma, OA_EV_ONLINE, NULL), 1);
    T_EQ_INT(count(a, ma, OA_EV_PEER_APPEAR, "BAW1"), 1);

    T_CASE("adapter: another login, a logoff and the end of the time end a hold");
    hub_abandon(a->hb);
    h_run(&h, 1 * SEC);
    a_pilot(a, "EIN2", 1003);
    h_run(&h, 4 * SEC);
    T_EQ_INT(state_of(a), 2);
    T_ASSERT(find(a, ma, OA_EV_ONLINE, NULL, 1)->session != own);
    T_EQ_INT(sessions(&h), 2);
    hub_abandon(a->hb);
    h_run(&h, 1 * SEC);
    hub_disconnect(a->hb); /* the user logs off what is held */
    h_run(&h, 1 * SEC);
    T_EQ_INT(sessions(&h), 1);
    a_pilot(a, "EIN1", 1003);
    h_run(&h, 4 * SEC);
    hub_abandon(a->hb);
    h_run(&h, 59 * SEC);
    T_EQ_INT(sessions(&h), 2);
    h_run(&h, 2 * SEC);
    T_EQ_INT(sessions(&h), 1);
    T_EQ_INT(a->pr.connects, a->pr.offlines);
    h_free(&h);
}

static void test_kill(void)
{
    ah h;
    at *a, *b, *s;
    const rec *r;
    oa_msg m;
    T_CASE("adapter: a supervisor removes a pilot");
    h_init(&h, 7);
    a = a_new(&h, NULL);
    b = a_new(&h, NULL);
    s = a_new(&h, NULL);
    a_pilot(a, "EIN1", 1003);
    a_pilot(b, "BAW1", 1004);
    T_EQ_INT(a_login_pw(s, OA_ATC, "EIDW_SUP", 1000, 11, "pw"), 0);
    a_place(s, 0, 0, LAT0, LON0);
    a_fly(a, parked, 10);
    a_fly(b, parked2, 10);
    h_run(&h, 5 * SEC);
    m = msg(OA_MSG_KILL, OA_TO_PEER, NULL, "Blocking the runway");
    m.target_name = "EIN1";
    T_EQ_INT(hub_send(s->hb, &m), 0);
    h_run(&h, 3 * SEC);
    r = &a->ev[a->nev - 1u];
    T_EQ_INT(r->type, OA_EV_OFFLINE);
    T_EQ_INT(r->code, OA_OFF_KILLED);
    T_EQ_STR(r->text, "Blocking the runway");
    T_EQ_INT(a->pr.offlines, 1);
    T_EQ_INT(count(a, 0, OA_EV_RECONNECTING, NULL), 0);
    r = find(b, 0, OA_EV_PEER_LEAVE, "EIN1", 0);
    T_ASSERT(r != NULL && r->code == 3);
    T_EQ_INT(hub_send(b->hb, &m), 0); /* a pilot may not */
    h_run(&h, 1 * SEC);
    T_ASSERT(find_msg(b, 0, OA_MSG_ERROR, "SERVER") != NULL);
    h_free(&h);
}

static void test_names(void)
{
    ah h;
    at *a, *b, *c, *d;
    const rec *r;
    oa_peer p;
    int i;
    size_t mark;
    T_CASE("adapter: two of the same callsign, and one with the own callsign");
    h_init(&h, 8);
    a = a_new(&h, NULL);
    b = a_new(&h, NULL);
    c = a_new(&h, NULL);
    d = a_new(&h, NULL);
    a_pilot(a, "EIN1", 1003);
    a_pilot(b, "BAW123", 1004);
    a_pilot(c, "BAW123", 1005);
    a_pilot(d, "EIN1", 1006);
    a_fly(a, parked, 10);
    a_fly(b, parked2, 10);
    a_fly(c, parked2, 10);
    a_fly(d, parked2, 10);
    h_run(&h, 5 * SEC);
    T_EQ_INT((int)a->pr.nthere, 3); /* the checker compares the names */
    T_EQ_INT(hub_find(a->hb, "BAW123", &p), 0);
    T_EQ_INT(hub_find(a->hb, "EIN1", &p), -1); /* the own callsign is no peer's */
    T_EQ_INT(hub_find(a->hb, "EIN1_2", &p), 0);
    T_EQ_INT((int)p.cid, 1006);
    T_EQ_STR(p.label, "EIN1");
    T_EQ_INT(hub_find(a->hb, "BAW123_2", &p), 0);
    T_EQ_STR(p.label, "BAW123");
    T_EQ_INT(a_text(a, "BAW123_2", "only you"), 0);
    h_run(&h, 1 * SEC);
    T_EQ_INT(count_msg(p.cid == 1005 ? c : b, 0, OA_MSG_TEXT, "only you"), 1);
    T_EQ_INT(count_msg(p.cid == 1005 ? b : c, 0, OA_MSG_TEXT, "only you"), 0);
    /* names stay with their sessions when the other one goes */
    mark = a->nev;
    hub_disconnect(p.cid == 1005 ? b->hb : c->hb);
    h_run(&h, 2 * SEC);
    T_EQ_INT(count(a, mark, OA_EV_PEER_LEAVE, "BAW123"), 1);
    T_EQ_INT(hub_find(a->hb, "BAW123_2", &p), 0);
    T_EQ_INT(count(a, mark, OA_EV_PEER_RENAMED, NULL), 0);
    h_free(&h);

    T_CASE("adapter: the first messages of someone who is just coming into view carry the callsign");
    for (i = 0; i < 12; i++) {
        int k;
        h_init(&h, 80u + (unsigned)i);
        a = a_new(&h, NULL);
        b = a_new(&h, NULL);
        a_atc(a, "EIDW_TWR", 1005);
        a_place(a, 4, 118600, LAT0, LON0);
        h_run(&h, 3 * SEC + (uint64_t)i * 80u * MS); /* anywhere in the server's round */
        a_pilot(b, "EIN123", 1003);
        a_fly(b, parked, 10);
        while (state_of(b) != 2)
            h_run(&h, 5 * MS);
        h_run(&h, (uint64_t)(i % 4) * 150u * MS);
        T_EQ_INT(a_text(b, "EIDW_TWR", "one"), 0);
        T_EQ_INT(a_text(b, "EIDW_TWR", "two"), 0);
        h_run(&h, 100 * MS);
        T_EQ_INT(a_text(b, "EIDW_TWR", "three"), 0);
        h_run(&h, 4 * SEC);
        T_EQ_INT(count_msg(a, 0, OA_MSG_TEXT, NULL), 3);
        for (k = 0, mark = 0; k < 3; k++) {
            static const char *const say[] = {"one", "two", "three"};
            r = find_msg(a, mark, OA_MSG_TEXT, NULL);
            T_ASSERT(r != NULL);
            if (r == NULL)
                break;
            T_EQ_STR(r->from, "EIN123");
            T_EQ_STR(r->mtext, say[k]);
            T_ASSERT(find(a, 0, OA_EV_PEER_APPEAR, "EIN123", 0) < r);
            mark = (size_t)(r - a->ev) + 1u;
        }
        h_free(&h);
    }
}

static void far_away(double t, oa_own *o)
{
    (void)t;
    memset(o, 0, sizeof *o);
    o->size = sizeof *o;
    o->lat = -33.9;
    o->lon = 151.2;
    o->on_ground = 1;
}

static void test_messages(void)
{
    ah h;
    at *a, *b, *c;
    const rec *r;
    oa_msg m;
    oa_plan pl;
    size_t mark;
    T_CASE("adapter: to someone out of view, by callsign, and the answer");
    h_init(&h, 9);
    a = a_new(&h, NULL);
    b = a_new(&h, NULL);
    c = a_new(&h, NULL);
    a_pilot(a, "EIN1", 1003);
    a_pilot(b, "QFA1", 1004);
    a_atc(c, "EIDW_TWR", 1005);
    a_place(c, 4, 118600, LAT0, LON0);
    a_fly(a, parked, 10);
    a_fly(b, far_away, 10);
    h_run(&h, 5 * SEC);
    T_EQ_INT(count(a, 0, OA_EV_PEER_APPEAR, "QFA1"), 0);
    T_EQ_INT(a_text(a, "QFA1", "hello down under"), 0);
    h_run(&h, 3 * SEC);
    r = find_msg(b, 0, OA_MSG_TEXT, NULL);
    T_ASSERT(r != NULL && strcmp(r->mtext, "hello down under") == 0);
    if (r != NULL)
        T_EQ_INT(a_text(b, r->from, "g'day"), 0); /* whatever name it came under */
    h_run(&h, 3 * SEC);
    r = find_msg(a, 0, OA_MSG_TEXT, "QFA1");
    T_ASSERT(r != NULL && strcmp(r->mtext, "g'day") == 0);

    T_CASE("adapter: nobody has that callsign");
    T_EQ_INT(a_text(a, "NOBODY", "hello?"), 0);
    T_EQ_INT(a_text(a, "EIDW_TWR", "does not wait for the search"), 0);
    h_run(&h, 100 * MS);
    T_EQ_INT(count_msg(c, 0, OA_MSG_TEXT, "does not wait for the search"), 1);
    h_run(&h, 6 * SEC);
    r = find_msg(a, 0, OA_MSG_ERROR, "SERVER");
    T_ASSERT(r != NULL);
    if (r != NULL) {
        T_EQ_INT(r->mcode, V2_EC_NO_SUCH_SESSION);
        T_EQ_INT(r->op, OA_MSG_TEXT);
        T_EQ_STR(r->name, "NOBODY");
    }

    T_CASE("adapter: flight plan, frequency, squawk, handoff, query");
    memset(&pl, 0, sizeof pl);
    pl.rules = "I";
    pl.aircraft = "B738";
    pl.dep = "EIDW";
    pl.dest = "EGLL";
    pl.route = "NEVRI DCT";
    m = msg(OA_MSG_FLIGHT_PLAN, OA_TO_SERVER, NULL, "");
    m.op = 1;
    m.plan = &pl;
    mark = c->nev;
    T_EQ_INT(hub_send(a->hb, &m), 0);
    m = msg(OA_MSG_TEXT, OA_TO_FREQUENCY, NULL, "ready for departure");
    m.nfreq = 1;
    m.freq_khz[0] = 118600;
    T_EQ_INT(hub_send(a->hb, &m), 0);
    h_run(&h, 2 * SEC);
    m = msg(OA_MSG_PLAN_REQUEST, OA_TO_SERVER, NULL, "");
    m.target_name = "EIN1";
    T_EQ_INT(hub_send(c->hb, &m), 0);
    m = msg(OA_MSG_SQUAWK, OA_TO_PEER, "EIN1", "");
    m.code = 4321;
    m.flags = 1;
    T_EQ_INT(hub_send(c->hb, &m), 0);
    m = msg(OA_MSG_QUERY, OA_TO_PEER, "EIN1", "");
    m.op = OA_Q_REALNAME;
    T_EQ_INT(hub_send(c->hb, &m), 0);
    h_run(&h, 2 * SEC);
    r = find_msg(c, mark, OA_MSG_FLIGHT_PLAN, NULL);
    T_ASSERT(r != NULL && strcmp(r->route, "NEVRI DCT") == 0 && strcmp(r->target, "EIN1") == 0);
    T_EQ_INT(count_msg(c, mark, OA_MSG_TEXT, "ready for departure"), 1);
    T_ASSERT(find(c, mark, OA_EV_PEER_CHANGED, "EIN1", 0) != NULL); /* the type of its plan */
    r = find_msg(a, 0, OA_MSG_SQUAWK, "EIDW_TWR");
    T_ASSERT(r != NULL && r->mcode == 4321);
    r = find_msg(a, 0, OA_MSG_QUERY, "EIDW_TWR");
    T_ASSERT(r != NULL && r->op == OA_Q_REALNAME);

    T_CASE("adapter: a client that sends faster than the server allows loses nothing");
    {
        int i;
        mark = c->nev;
        for (i = 0; i < 300; i++)
            T_EQ_INT(a_text(a, "EIDW_TWR", "burst"), 0);
        h_run(&h, 20 * SEC);
        T_EQ_INT(count_msg(c, mark, OA_MSG_TEXT, "burst"), 300);
    }
    h_free(&h);
}

static void test_device(void)
{
    ah h;
    at *a;
    oa_status st;
    T_CASE("adapter: the password once, then the device key");
    h_init(&h, 10);
    a = a_new(&h, with_device);
    a_pilot(a, "EIN1", 1003);
    h_run(&h, 4 * SEC);
    T_EQ_INT(a->dev_reg, 1);
    hub_disconnect(a->hb);
    h_run(&h, 1 * SEC);
    T_EQ_INT(a_login_pw(a, OA_PILOT, "EIN1", 1003, 1, ""), 0);
    h_run(&h, 4 * SEC);
    memset(&st, 0, sizeof st);
    st.size = sizeof st;
    hub_get_status(a->hb, &st);
    T_EQ_INT(st.state, 2);
    T_EQ_INT(st.device_login, 1);
    hub_disconnect(a->hb);
    h_run(&h, 1 * SEC);

    T_CASE("adapter: a key the server no longer knows: the password, and it is registered again");
    server_down(&h);
    server_forgets(&h);
    server_up(&h);
    a_pilot(a, "EIN1", 1003);
    h_run(&h, 6 * SEC);
    hub_get_status(a->hb, &st);
    T_EQ_INT(st.state, 2);
    T_EQ_INT(st.device_login, 0);
    T_EQ_INT(a->dev_reg, 1);
    T_EQ_INT(count(a, 0, OA_EV_OFFLINE, NULL), 2);
    h_free(&h);
}

void suite_adapter(void)
{
    test_login();
    test_refused();
    test_restart();
    test_failover();
    test_resume();
    test_hold();
    test_kill();
    test_names();
    test_messages();
    test_device();
}

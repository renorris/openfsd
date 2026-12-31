/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The adapter library (src/adapter/). The session core and the hub run
 * against a real v2 server on the simulated network; every event any client
 * takes goes through promises(), which checks what adapter.h says about the
 * order of events, whatever the test is about. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#endif

#include "crypto_util.h"
#include "gui_world.h"
#include "harness.h"
#include "sim.h"
#include "suites.h"

#include "adapter/adapter.h"
#include "adapter/alias.h"
#include "adapter/convert.h"
#include "adapter/core.h"
#include "adapter/files.h"
#include "adapter/hub.h"
#include "adapter/state.h"
#include "adapter/track.h"
#include "app/keys.h"
#include "core/log.h"
#include "core/thread.h"
#include "crypto/aead.h"
#include "crypto/noise.h"
#include "net/loop.h"
#include "store/store.h"
#include "text/adapter.h"
#include "v2srv/internal.h"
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
    struct {
        uint64_t id;
        char name[16];
    } early[64];               /* who sent something without being there, and under which name */
    unsigned nearly;
    uint64_t gone[64];         /* whose session has ended */
    unsigned ngone;
    int renames;               /* the test changes callsigns out of view */
    int sweatbox, sbx_state, sbx_flags; /* asked for; what the newest event said */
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
        if (!track_finite(v[i]))
            return 0;
    return fabs(p->lat) <= 90.0 && fabs(p->lon) <= 180.0;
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
        p->sbx_state = 0;
        p->offlines++;
        p->nearly = p->ngone = 0;
        return;
    /* Voice has a life of its own: how it stands, keys and sound devices at
     * any time; who begins to talk only in a session. */
    case OA_EV_VOICE:
        T_ASSERT(ev->code >= OA_VOICE_STOPPED && ev->code <= OA_VOICE_CUT);
        return;
    case OA_EV_VOICE_KEY:
    case OA_EV_VOICE_DEVICES:
        return;
    case OA_EV_TALK:
        T_ASSERT(ev->flags >= 0 && ev->flags < OA_RADIOS && ev->code >= 0 && ev->code <= 2);
        T_ASSERT(ev->code == 0 || p->state >= 2);
        T_EQ_INT(ev->session != 0, ev->peer.callsign[0] != '\0'); /* the name comes with who it is */
        return;
    case OA_EV_TRANSMIT:
        T_ASSERT(ev->code == 0 || p->state >= 2);
        return;
    case OA_EV_LANGUAGE:
        T_ASSERT(text_lang_find(ev->text) >= 0);
        return;
    default: break;
    }
    T_ASSERT(p->state >= 2); /* everything else belongs to a session that was online */
    if (ev->type == OA_EV_SWEATBOX) {
        T_ASSERT(p->sweatbox && ev->code > OA_SBX_UNKNOWN && ev->code <= OA_SBX_READY);
        T_ASSERT(ev->code != p->sbx_state || ev->flags != p->sbx_flags); /* something is new */
        p->sbx_state = ev->code;
        p->sbx_flags = ev->flags;
        return;
    }
    if (ev->type == OA_EV_MESSAGE) {
        const oa_msg *m = &ev->msg;
        T_ASSERT(m->from_name && m->to_name && m->target_name && m->name && m->text);
        for (i = 0; i < m->argc; i++)
            T_ASSERT(m->argv[i] != NULL);
        if (m->from == 0)
            return;
        if (q != NULL || (q = there(p, m->from)) != NULL) {
            T_EQ_STR(m->from_name, q->callsign);
            return;
        }
        for (i = 0; i < p->ngone && i < 64u; i++)
            T_ASSERT(p->gone[i] != m->from); /* nothing after the last PEER_LEAVE */
        for (i = 0; i < p->nearly && i < 64u && p->early[i].id != m->from; i++) {
        }
        if (i == p->nearly || i == 64u)
            i = p->nearly++ % 64u;
        else if (!p->renames && strncmp(p->early[i].name, "UNKNOWN", 7) != 0)
            T_EQ_STR(m->from_name, p->early[i].name);
        p->early[i].id = m->from;
        cut(p->early[i].name, sizeof p->early[i].name, m->from_name);
        return;
    }
    T_ASSERT(ev->peer.session == ev->session);
    if (ev->type == OA_EV_PEER_APPEAR) {
        T_ASSERT(q == NULL);
        T_ASSERT(strcmp(ev->peer.callsign, p->own) != 0);
        for (i = 0; i < p->nthere; i++)
            T_ASSERT(strcmp(p->there[i].callsign, ev->peer.callsign) != 0);
        for (i = 0; i < p->nearly && i < 64u; i++)
            if (p->early[i].id == ev->session && !p->renames && strncmp(p->early[i].name, "UNKNOWN", 7) != 0)
                T_EQ_STR(ev->peer.callsign, p->early[i].name); /* the name its messages had */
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
    else if (ev->type == OA_EV_PEER_LEAVE) {
        if (ev->code != V2_UNBIND_OUT_OF_VIEW)
            p->gone[p->ngone++ % 64u] = ev->session;
        *q = p->there[--p->nthere];
    } else
        t_fail(__FILE__, __LINE__, "event type %d", ev->type);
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
    if (cid == 1009) /* has chosen a language on the website */
        (void)snprintf(out->language, sizeof out->language, "%s", text_langs[TEXT_LANGS - 1].tag);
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
    h->cfg.net_epoch = 1; /* like every real server: network time is years away from anyone's clock */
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

static void reads_english(at *t) { t->cfg.language = "en"; }
static void chose_english(at *t)
{
    t->cfg.language = "en";
    t->cfg.language_chosen = 1;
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
    const rec *r;
    int i;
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
    for (i = 0; i < 1000 && (state_of(a) != 2 || state_of(c) != 2); i++)
        h_run(&h, 10 * MS);
    T_EQ_INT(a_text(c, "EIN1", "back again"), 0); /* perhaps before a has c in view again */
    h_run(&h, 15 * SEC);
    r = find_msg(a, ma, OA_MSG_TEXT, NULL);
    T_ASSERT(r != NULL && strcmp(r->mtext, "back again") == 0 && strcmp(r->from, "EIDW_TWR") == 0);
    r = find_msg(b, 0, OA_MSG_TEXT, NULL);
    T_ASSERT(r != NULL && strcmp(r->from, "EIN1") == 0);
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
    T_ASSERT(r != NULL && r->t >= back + 7u * SEC && r->t <= back + 9u * SEC);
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

/* ---- the next login ----------------------------------------------------------------------- */

/* What t was told of the frequencies and facility of `from`: how often it was another facility than want. */
static int other_facility(const at *t, size_t mark, const char *from, int want)
{
    int n = 0;
    size_t i;
    for (i = mark; i < t->nev; i++)
        n += t->ev[i].type == OA_EV_MESSAGE && t->ev[i].mtype == OA_MSG_ATC_CONFIG && strcmp(t->ev[i].from, from) == 0 &&
             t->ev[i].facility != want;
    return n;
}

/* 20 nm north of parked: another airport, in the same view. */
#define THERE_M 37000.0
static void elsewhere(double t, oa_own *o)
{
    (void)t;
    at_enu(THERE_M, 0.0, 70.0, o);
    o->on_ground = 1;
    o->squawk = 4321;
}

static void elsewhere_flying(double t, oa_own *o)
{
    straight(t, o);
    o->lat += THERE_M / M_DEG;
    o->squawk = 4321;
}

static double north_m(double lat) { return (lat - LAT0) * M_DEG; }

/* Runs for us; b is asked every 20 ms where cs is. Returns how often it was seen near the place it left, or -1
 * if it was never seen. *first: when it was first seen at the new one, after the start (us). */
static int seen_at_old(ah *h, at *b, const char *cs, uint64_t us, uint64_t *first)
{
    uint64_t t0 = h->sm.now;
    int old = 0, seen = 0;
    oa_pose p;
    *first = 0;
    while (h->sm.now < t0 + us) {
        h_run(h, 20 * MS);
        if (pose_of(b, cs, &p) != 0)
            continue;
        seen = 1;
        if (north_m(p.lat) < THERE_M / 2)
            old++;
        else if (*first == 0)
            *first = h->sm.now - t0;
    }
    return seen ? old : -1;
}

static void test_next_login(void)
{
    ah h;
    at *a, *b, *c, *d, *s;
    const rec *r;
    oa_msg m;
    oa_pose p;
    size_t ma, mb;
    uint64_t first, was;
    const char *gnd = "";
    int k;

    T_CASE("adapter: a controller logs off and in again as an observer: nothing of the position is left");
    h_init(&h, 31);
    a = a_new(&h, NULL);
    b = a_new(&h, NULL);
    s = a_new(&h, NULL);
    c = a_new(&h, NULL);
    d = a_new(&h, NULL);
    a_pilot(b, "BAW1", 1004);
    a_fly(b, parked2, 10);
    T_EQ_INT(a_login_pw(s, OA_ATC, "EIDW_SUP", 1000, 11, "pw"), 0);
    a_place(s, 0, 0, LAT0, LON0);
    a_atc(a, "EIDW_APP", 1005);
    a_place(a, 5, 119550, LAT0, LON0);
    h_run(&h, 5 * SEC);
    r = find_msg(b, 0, OA_MSG_ATC_CONFIG, "EIDW_APP");
    T_ASSERT(r != NULL && r->facility == 5);
    hub_disconnect(a->hb);
    h_run(&h, 2 * SEC);
    ma = a->nev;
    mb = b->nev;
    T_EQ_INT(a_login_pw(a, OA_OBSERVER, "EIDW_OBS", 1005, 1, "pw"), 0);
    h_run(&h, 4 * SEC);
    T_EQ_INT(state_of(a), 2); /* not "Invalid position for rating" */
    T_EQ_INT(count(a, ma, OA_EV_OFFLINE, NULL), 0);
    T_ASSERT(find_msg(b, mb, OA_MSG_ATC_CONFIG, "EIDW_OBS") == NULL);
    a_place(a, 0, 0, LAT0, LON0); /* what the client says once it is online */
    h_run(&h, 3 * SEC);
    T_EQ_INT(state_of(a), 2);
    T_EQ_INT(other_facility(b, mb, "EIDW_OBS", 0), 0);
    T_ASSERT(find_msg(b, mb, OA_MSG_ATC_CONFIG, "EIDW_OBS") != NULL);

    T_CASE("adapter: another position: nobody sees the last one's facility, frequency or place under the new callsign");
    hub_disconnect(a->hb);
    h_run(&h, 2 * SEC);
    a_atc(a, "EIDW_APP", 1005);
    a_place(a, 5, 119550, LAT0, LON0);
    h_run(&h, 4 * SEC);
    hub_disconnect(a->hb);
    mb = b->nev;
    a_atc(a, "EINN_TWR", 1005); /* at once */
    h_run(&h, 3 * SEC);
    T_EQ_INT(state_of(a), 2);
    T_ASSERT(find_msg(b, mb, OA_MSG_ATC_CONFIG, "EINN_TWR") == NULL);
    T_EQ_INT(count(b, mb, OA_EV_POSITION, "EINN_TWR"), 0);
    T_ASSERT(pose_of(b, "EINN_TWR", &p) != 0);
    a_place(a, 4, 118700, LAT0 + 0.2, LON0);
    h_run(&h, 3 * SEC);
    T_EQ_INT(other_facility(b, mb, "EINN_TWR", 4), 0);
    T_EQ_INT(pose_of(b, "EINN_TWR", &p), 0);
    T_ASSERT(fabs(p.lat - LAT0 - 0.2) < 1e-6);

    T_CASE("adapter: a position given before oa_connect is the new login's");
    a_place(d, 2, 121650, LAT0, LON0); /* the first login ever, too */
    h_run(&h, 1 * SEC);
    mb = b->nev;
    a_atc(d, "EIDW_RMP", 1007);
    h_run(&h, 3 * SEC);
    r = find_msg(b, mb, OA_MSG_ATC_CONFIG, "EIDW_RMP");
    T_ASSERT(r != NULL && r->facility == 2 && r->freq == 121650);
    for (k = 0; k < 2; k++) {
        gnd = k == 0 ? "EIDW_GND" : "EIDW_DEL";
        hub_disconnect(a->hb);
        if (k == 0)
            h_run(&h, 2 * SEC); /* and once without giving the library time to notice the end */
        mb = b->nev;
        a_place(a, 3, 121800, LAT0 + 0.1, LON0);
        if (k == 0)
            h_run(&h, 3 * SEC);
        a_atc(a, gnd, 1005);
        h_run(&h, 3 * SEC);
        T_EQ_INT(state_of(a), 2);
        r = find_msg(b, mb, OA_MSG_ATC_CONFIG, gnd);
        T_ASSERT(r != NULL && r->facility == 3 && r->freq == 121800);
        T_EQ_INT(other_facility(b, mb, gnd, 3), 0);
        T_EQ_INT(pose_of(b, gnd, &p), 0);
        T_ASSERT(fabs(p.lat - LAT0 - 0.1) < 1e-6);
    }

    T_CASE("adapter: a restarted server and a hold do not lose the position");
    server_down(&h); /* a new server only has what this one says */
    server_forgets(&h);
    server_up(&h);
    h_run(&h, 12 * SEC);
    T_EQ_INT(state_of(a), 2);
    a_fly(c, parked2, 10);
    a_pilot(c, "KLM1", 1006); /* the others have it already */
    h_run(&h, 3 * SEC);
    r = find_msg(c, 0, OA_MSG_ATC_CONFIG, gnd);
    T_ASSERT(r != NULL && r->facility == 3 && r->freq == 121800);
    hub_abandon(a->hb);
    h_run(&h, 2 * SEC);
    a_atc(a, gnd, 1005);
    h_run(&h, 2 * SEC);
    T_EQ_INT(state_of(a), 2);
    hub_disconnect(c->hb);
    server_down(&h);
    server_forgets(&h);
    server_up(&h);
    h_run(&h, 12 * SEC);
    mb = c->nev;
    a_pilot(c, "KLM1", 1006);
    h_run(&h, 3 * SEC);
    r = find_msg(c, mb, OA_MSG_ATC_CONFIG, gnd);
    T_ASSERT(r != NULL && r->facility == 3 && r->freq == 121800);
    T_EQ_INT(pose_of(b, gnd, &p), 0);
    T_ASSERT(fabs(p.lat - LAT0 - 0.1) < 1e-6);

    T_CASE("adapter: what a client says before it knows that its session was ended is not for the next login");
    a->lazy = 1;
    m = msg(OA_MSG_KILL, OA_TO_PEER, NULL, "Bye");
    m.target_name = gnd;
    T_EQ_INT(hub_send(s->hb, &m), 0);
    h_run(&h, 2 * SEC);
    a_place(a, 5, 119550, LAT0, LON0); /* it has not taken the OFFLINE yet */
    a->lazy = 0;
    h_run(&h, 1 * SEC);
    T_EQ_INT(a->ev[a->nev - 1u].type, OA_EV_OFFLINE);
    T_EQ_INT(a->ev[a->nev - 1u].code, OA_OFF_KILLED);
    ma = a->nev;
    mb = b->nev;
    T_EQ_INT(a_login_pw(a, OA_OBSERVER, "EIDW_OBS", 1005, 1, "pw"), 0);
    h_run(&h, 4 * SEC);
    T_EQ_INT(state_of(a), 2);
    T_EQ_INT(count(a, ma, OA_EV_OFFLINE, NULL), 0);
    T_ASSERT(find_msg(b, mb, OA_MSG_ATC_CONFIG, "EIDW_OBS") == NULL);
    m.target_name = "EIDW_OBS";
    T_EQ_INT(hub_send(s->hb, &m), 0);
    h_run(&h, 2 * SEC);
    T_EQ_INT(state_of(a), 0);
    a_place(a, 4, 118600, LAT0, LON0); /* now it knows: this is for the next one */
    h_run(&h, 1 * SEC);
    a_atc(a, "EIDW_TWR", 1005);
    h_run(&h, 3 * SEC);
    r = find_msg(b, mb, OA_MSG_ATC_CONFIG, "EIDW_TWR");
    T_ASSERT(r != NULL && r->facility == 4 && r->freq == 118600);
    h_free(&h);

    T_CASE("adapter: two logins in a row, before the library has seen the first: each gets what was said about it");
    {
        hub *hb = hub_new(NULL, NULL);
        oa_login l;
        oa_controller pos, got;
        oa_own o, f;
        uint64_t t = 0;
        memset(&l, 0, sizeof l);
        l.size = sizeof l;
        l.role = OA_ATC;
        l.callsign = "EIDW_APP";
        l.password = "pw";
        l.cid = 1005;
        memset(&pos, 0, sizeof pos);
        pos.size = sizeof pos;
        pos.ncentres = 1;
        memset(&o, 0, sizeof o);
        o.size = sizeof o;
        T_EQ_INT(hub_connect(hb, &l), 0); /* 1 */
        pos.facility = 5;
        o.squawk = 1000;
        o.teleported = 1;
        T_EQ_INT(hub_set_controller(hb, &pos) + hub_set_own(hb, &o, 10), 0);
        hub_disconnect(hb);
        T_EQ_INT(hub_connect(hb, &l), 0); /* 2 */
        T_ASSERT(!hub_take_controller(hb, 1, &got) && !hub_take_controller(hb, 2, &got));
        T_ASSERT(!hub_take_own(hb, 1, &f, &t) && !hub_take_own(hb, 2, &f, &t));
        pos.facility = 0;
        o.squawk = 2000;
        o.teleported = 0;
        T_EQ_INT(hub_set_controller(hb, &pos) + hub_set_own(hb, &o, 20), 0);
        T_ASSERT(!hub_take_controller(hb, 1, &got) && !hub_take_own(hb, 1, &f, &t)); /* the library is still at 1 */
        T_ASSERT(hub_take_controller(hb, 2, &got) && got.facility == 0);
        T_ASSERT(hub_take_own(hb, 2, &f, &t) && f.squawk == 2000 && f.teleported == 0 && t == 20);
        hub_free(hb);
    }

    T_CASE("adapter: a pilot logs off at one airport and on at another: nobody sees the old place");
    /* 0: the simulator is loading; 1: it still gave frames for a while after the logoff; 2: it is there before
     * the login; 3: the last session's frame says teleported, and nothing more comes; 4: on again at once;
     * 5: there is one frame before the login, and no other */
    for (k = 0; k < 6; k++) {
        h_init(&h, 32u + (unsigned)k);
        a = a_new(&h, NULL);
        b = a_new(&h, with_positions);
        a_pilot(a, "EIN1", 1003);
        a_pilot(b, "BAW1", 1004);
        a->measured = 1;
        a_fly(a, parked, 30);
        a_fly(b, parked2, 10);
        h_run(&h, 5 * SEC);
        T_EQ_INT(pose_of(b, "EIN1", &p), 0);
        was = find(a, 0, OA_EV_ONLINE, NULL, 0)->session;
        if (k != 1)
            a->fly = NULL;
        if (k == 3) {
            oa_own o;
            memset(&o, 0, sizeof o);
            o.size = sizeof o;
            o.teleported = o.have_velocity = 1;
            o.squawk = 1200;
            parked(0.0, &o);
            T_EQ_INT(hub_set_own(a->hb, &o, a_now(a)), 0);
        }
        hub_disconnect(a->hb);
        h_run(&h, k == 4 ? 1 * SEC : 2 * SEC);
        a->fly = NULL;
        if (k != 4)
            h_run(&h, 5 * SEC);
        if (k == 2 || k == 5)
            a_fly(a, elsewhere, 30);
        h_run(&h, 20 * MS);
        if (k == 5)
            a->fly = NULL;
        h_run(&h, 200 * MS);
        ma = a->nev;
        mb = b->nev;
        a_pilot(a, "EIN1", 1003);
        if (k != 2 && k != 5) {
            T_EQ_INT(seen_at_old(&h, b, "EIN1", 5 * SEC, &first), -1); /* not there: nobody knows where it is */
            T_EQ_INT(state_of(a), 2);
            a_fly(a, elsewhere, 30);
        }
        T_EQ_INT(seen_at_old(&h, b, "EIN1", 5 * SEC, &first), 0);
        if (getenv("ADAPTER_VERBOSE"))
            fprintf(stderr, "next login %d: seen at the new airport after %d ms\n", k, (int)(first / 1000u));
        T_ASSERT(first != 0 && first < 2 * SEC);
        T_ASSERT(find(a, ma, OA_EV_ONLINE, NULL, 0)->session != was);
        T_EQ_INT(count(b, mb, OA_EV_PEER_APPEAR, "EIN1"), 1);
        r = find(b, mb, OA_EV_PEER_APPEAR, "EIN1", 0);
        T_ASSERT(r != NULL && fabs(north_m(r->pose.lat) - THERE_M) < 1.0 && r->pose.squawk == 4321);
        T_EQ_INT(pose_of(b, "EIN1", &p), 0);
        T_ASSERT(fabs(north_m(p.lat) - THERE_M) < 1.0 && !p.paused && p.gs_kt == 0.0);
        h_free(&h);
    }

    T_CASE("adapter: back within the hold at another airport: it stands at the old one, then it is at the new one");
    /* The first frame comes 0: before oa_connect; 1: 5 s after; 2: while there is no server; 3: in flight, and
     * the simulator does not say how fast */
    for (k = 0; k < 4; k++) {
        int jumps = 0, back = 0, there_ = 0;
        uint64_t t0, at_new = 0;
        double kt = 0.0;
        h_init(&h, 36u + (unsigned)k);
        a = a_new(&h, NULL);
        b = a_new(&h, NULL);
        a_pilot(a, "EIN1", 1003);
        a_pilot(b, "BAW1", 1004);
        a->measured = 1;
        a_fly(a, straight, 30);
        a_fly(b, parked2, 10);
        h_run(&h, 5 * SEC);
        a->fly = NULL;
        hub_abandon(a->hb);
        h_run(&h, 8 * SEC);
        mb = b->nev;
        if (k == 0)
            a_fly(a, elsewhere, 30);
        h_run(&h, 100 * MS);
        a_pilot(a, "EIN1", 1003);
        if (k > 0) {
            T_EQ_INT(seen_at_old(&h, b, "EIN1", 5 * SEC, &first), 250);
            T_EQ_INT(pose_of(b, "EIN1", &p), 0);
            T_ASSERT(p.paused && p.gs_kt == 0.0); /* it did not come alive there again */
            if (k == 2) {
                server_down(&h);
                h_run(&h, 1 * SEC);
            }
            a->measured = k != 3;
            a_fly(a, k == 3 ? elsewhere_flying : elsewhere, 30);
            if (k == 2)
                server_up(&h);
        }
        t0 = h.sm.now;
        while (h.sm.now < t0 + 12 * SEC) {
            h_run(&h, 20 * MS);
            if (pose_of(b, "EIN1", &p) != 0)
                continue;
            jumps += p.teleported;
            if (north_m(p.lat) > THERE_M / 2) {
                there_ = 1;
                if (at_new == 0) {
                    at_new = h.sm.now - t0;
                    kt = p.gs_kt;
                }
            } else
                back += there_;
        }
        if (getenv("ADAPTER_VERBOSE"))
            fprintf(stderr, "held %d: seen at the new airport after %d ms, %d times teleported, %d times back\n", k,
                    (int)(at_new / 1000u), jumps, back);
        T_ASSERT(at_new != 0 && at_new < (k == 2 ? 10 * SEC : 1500 * MS));
        T_EQ_INT(jumps, 1);
        T_EQ_INT(back, 0);
        T_EQ_INT(count(b, mb, OA_EV_PEER_LEAVE, NULL) + count(b, mb, OA_EV_PEER_APPEAR, NULL), 0);
        T_ASSERT(fabs(north_m(p.lat) - THERE_M) < 1.0 && !p.paused && p.squawk == 4321);
        T_ASSERT(k != 3 || kt > 200.0); /* not first standing, then flying */
        h_free(&h);
    }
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

    /* Under the address sanitizer: the end of the connection must not be
     * reported to a session that is being freed. */
    T_CASE("adapter: the server ends the session, and the program ends before the connection does");
    {
        unsigned k;
        for (k = 0; k < 40; k++) {
            v2_msg again;
            h_init(&h, 700u + k);
            a = a_new(&h, NULL);
            a_pilot(a, "EIN1", 1003);
            a_fly(a, parked, 10);
            h_run(&h, 3 * SEC);
            T_EQ_INT(state_of(a), 2);
            v2_msg_init(&again, V2_MSG_LOGIN);
            again.u.login.auth = V2_AUTH_PASSWORD;
            again.u.login.cid = 1003;
            again.u.login.role = V2_ROLE_PILOT;
            again.u.login.label = slice_cstr("EIN1");
            T_EQ_INT(v2c_send(acore_v2c(a->a), &again), 0);
            h.sn->out.loss = 0.5;
            h_run(&h, 100 * MS + k * 10u * MS);
            h_free(&h); /* a second login is refused, and that is fatal */
        }
    }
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

    T_CASE("adapter: a pilot who writes right after login: at once, under the name PEER_APPEAR has");
    for (i = 0; i < 24; i++) {
        uint64_t t0;
        int k;
        h_init(&h, 80u + (unsigned)i);
        a = a_new(&h, NULL);
        b = a_new(&h, NULL);
        c = a_new(&h, NULL);
        a_atc(a, "EIDW_TWR", 1005);
        a_place(a, 4, 118600, LAT0, LON0);
        a_pilot(c, i & 2 ? "EIN123" : "BAW1", 1004); /* perhaps of the same callsign */
        a_fly(c, parked2, 10);
        h.sn->out.delay_us = 30000;
        h.sn->out.jitter_us = 20000;
        h_run(&h, 3 * SEC + (uint64_t)i * 40u * MS); /* anywhere in the server's round */
        a_pilot(b, "EIN123", 1003);
        while (state_of(b) != 2)
            h_run(&h, 5 * MS);
        a_fly(b, turning, i & 1 ? 30 : 10);
        h_run(&h, (uint64_t)(i % 4) * 150u * MS);
        t0 = h.sm.now;
        T_EQ_INT(a_text(b, "EIDW_TWR", "one"), 0);
        T_EQ_INT(a_text(b, "EIDW_TWR", "two"), 0);
        h_run(&h, 100 * MS);
        T_EQ_INT(a_text(b, "EIDW_TWR", "three"), 0);
        h_run(&h, 5 * SEC);
        T_EQ_INT(count_msg(a, 0, OA_MSG_TEXT, NULL), 3);
        for (k = 0, mark = 0; k < 3; k++) {
            static const char *const say[] = {"one", "two", "three"};
            r = find_msg(a, mark, OA_MSG_TEXT, NULL);
            T_ASSERT(r != NULL);
            if (r == NULL)
                break;
            T_EQ_STR(r->from, i & 2 ? "EIN123_2" : "EIN123");
            T_EQ_STR(r->mtext, say[k]);
            T_ASSERT(r->t < t0 + 600u * MS); /* with the search for EIDW_TWR */
            T_EQ_INT(count(a, 0, OA_EV_PEER_APPEAR, r->from), 1);
            T_ASSERT(find(a, 0, OA_EV_PEER_APPEAR, r->from, 0)->session == r->from_id);
            mark = (size_t)(r - a->ev) + 1u;
        }
        T_EQ_INT(count(a, 0, OA_EV_PEER_RENAMED, NULL) + count(a, 0, OA_EV_PEER_LEAVE, NULL), 0);
        h_free(&h);
    }

    T_CASE("adapter: a pilot writes, and starts to fly later");
    h_init(&h, 110);
    a = a_new(&h, NULL);
    b = a_new(&h, NULL);
    a_atc(a, "EIDW_TWR", 1005);
    a_place(a, 4, 118600, LAT0, LON0);
    h_run(&h, 3 * SEC);
    a_pilot(b, "EIN123", 1003);
    h_run(&h, 1 * SEC);
    T_EQ_INT(a_text(b, "EIDW_TWR", "loading"), 0);
    h_run(&h, 300 * MS);
    T_EQ_INT(count_msg(a, 0, OA_MSG_TEXT, "loading"), 1);
    h_run(&h, 5 * SEC);
    T_EQ_INT(count(a, 0, OA_EV_PEER_APPEAR, NULL), 0);
    a_fly(b, parked, 10);
    h_run(&h, 3 * SEC);
    T_EQ_INT(count(a, 0, OA_EV_PEER_APPEAR, "EIN123"), 1);

    T_CASE("adapter: who logs off and on again has the same callsign");
    mark = a->nev;
    hub_disconnect(b->hb);
    h_run(&h, 2 * SEC);
    T_EQ_INT(count(a, mark, OA_EV_PEER_LEAVE, "EIN123"), 1);
    a_pilot(b, "EIN123", 1003);
    h_run(&h, 3 * SEC);
    T_EQ_INT(count(a, mark, OA_EV_PEER_APPEAR, "EIN123"), 1);
    h_free(&h);
}

/* How long after login traffic that was there already shows up. */
static void test_first_traffic(void)
{
    ah h;
    at *a, *b, *c;
    int i;
    T_CASE("adapter: a newcomer sees the traffic at once, and is seen within two seconds");
    for (i = 0; i < 8; i++) {
        const rec *on, *app;
        h_init(&h, 60u + (unsigned)i);
        a = a_new(&h, NULL);
        b = a_new(&h, NULL);
        c = a_new(&h, NULL);
        a_pilot(a, "EIN1", 1003);
        a_atc(c, "EIDW_TWR", 1005);
        a_place(c, 4, 118600, LAT0, LON0);
        a_fly(a, straight, 30);
        h_run(&h, 5 * SEC + (uint64_t)i * 130u * MS);
        a_pilot(b, "BAW1", 1004);
        a_fly(b, parked, 30);
        h_run(&h, 4 * SEC);
        on = find(b, 0, OA_EV_ONLINE, NULL, 0);
        app = find(b, 0, OA_EV_PEER_APPEAR, "EIN1", 0);
        T_ASSERT(on != NULL && app != NULL && app->t - on->t < 400u * MS);
        app = find(a, 0, OA_EV_PEER_APPEAR, "BAW1", 0);
        T_ASSERT(app != NULL && app->t - on->t < 1700u * MS);
        app = find(c, 0, OA_EV_PEER_APPEAR, "BAW1", 0);
        T_ASSERT(app != NULL && app->t - on->t < 1700u * MS);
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

/* The callsign is changed on the server's side of the client. */
static void relabel(at *t, const char *label)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_LABEL_SET);
    m.u.label_set.label = slice_cstr(label);
    T_EQ_INT(v2c_send(acore_v2c(t->a), &m), 0);
}

static void test_strangers(void)
{
    ah h;
    at *a, *s, *q, *u;
    const rec *r;
    size_t mark, i;
    T_CASE("adapter: a controller out of view writes: at once, under the callsign");
    h_init(&h, 120);
    a = a_new(&h, NULL);
    s = a_new(&h, NULL);
    q = a_new(&h, NULL);
    u = a_new(&h, NULL);
    a_pilot(a, "EIN1", 1003);
    a_atc(s, "YSSY_TWR", 1005);
    a_place(s, 4, 120500, -33.9, 151.2);
    a_pilot(q, "QFA1", 1004);
    a_atc(u, "YMML_TWR", 1002);
    a_place(u, 4, 120500, -37.7, 144.8);
    a_fly(a, parked, 10);
    a_fly(q, far_away, 10);
    h_run(&h, 5 * SEC);
    T_EQ_INT(count(a, 0, OA_EV_PEER_APPEAR, NULL), 0);
    T_EQ_INT(a_text(s, "EIN1", "hello from Sydney"), 0);
    h_run(&h, 600 * MS); /* with the search for EIN1 */
    r = find_msg(a, 0, OA_MSG_TEXT, "YSSY_TWR");
    T_ASSERT(r != NULL && strcmp(r->mtext, "hello from Sydney") == 0);

    T_EQ_INT(a_text(q, "EIN1", "and from the air"), 0); /* a pilot, too */
    h_run(&h, 600 * MS);
    r = find_msg(a, 0, OA_MSG_TEXT, "QFA1");
    T_ASSERT(r != NULL && strcmp(r->mtext, "and from the air") == 0);

    T_CASE("adapter: someone out of view changes the callsign");
    mark = a->nev;
    a->pr.renames = 1;
    relabel(s, "YSSY_APP");
    h_run(&h, 1 * SEC);
    T_EQ_INT(a_text(s, "EIN1", "new name"), 0);
    h_run(&h, 200 * MS);
    r = find_msg(a, mark, OA_MSG_TEXT, NULL);
    T_ASSERT(r != NULL && strcmp(r->from, "YSSY_APP") == 0);
    T_EQ_INT(count(a, mark, OA_EV_PEER_RENAMED, NULL), 0); /* it is no peer */

    T_CASE("adapter: an older server does not say who it is: UNKNOWN, and the answer arrives");
    {
        v2s_sess *x;
        for (x = h.v->all; x != NULL; x = x->all_next)
            x->client_caps = 0;
    }
    mark = a->nev;
    T_EQ_INT(a_text(u, "EIN1", "who am I"), 0);
    h_run(&h, 2 * SEC);
    T_EQ_INT(count_msg(a, mark, OA_MSG_TEXT, NULL), 0);
    h_run(&h, 1 * SEC);
    r = find_msg(a, mark, OA_MSG_TEXT, "UNKNOWN");
    T_ASSERT(r != NULL && strcmp(r->mtext, "who am I") == 0);
    T_EQ_INT(a_text(a, "UNKNOWN", "no idea"), 0);
    h_run(&h, 1 * SEC);
    T_EQ_INT(count_msg(u, 0, OA_MSG_TEXT, "no idea"), 1);
    h_free(&h);

    T_CASE("adapter: a peer changes the callsign: one PEER_RENAMED, before the next message");
    for (i = 0; i < 12; i++) {
        h_init(&h, 130u + i);
        a = a_new(&h, NULL);
        q = a_new(&h, NULL);
        a_pilot(a, "EIN1", 1003);
        a_pilot(q, "BAW1", 1004);
        a_fly(a, parked, 10);
        a_fly(q, parked2, 10);
        h.sn->out.delay_us = 30000;
        h.sn->out.jitter_us = 20000;
        h_run(&h, 5 * SEC + i * 90u * MS);
        mark = a->nev;
        relabel(q, "BAW9");
        T_EQ_INT(a_text(q, "EIN1", "it is me"), 0);
        h_run(&h, 6 * SEC);
        T_EQ_INT(count(a, mark, OA_EV_PEER_RENAMED, NULL), 1);
        r = find_msg(a, mark, OA_MSG_TEXT, "BAW9");
        T_ASSERT(r != NULL && find(a, mark, OA_EV_PEER_RENAMED, "BAW9", 0) < r);
        relabel(q, "EIN1"); /* the callsign of the one who looks */
        h_run(&h, 3 * SEC);
        T_EQ_INT(count(a, mark, OA_EV_PEER_RENAMED, NULL), 2);
        T_EQ_INT(count(a, mark, OA_EV_PEER_RENAMED, "EIN1_2"), 1);
        T_EQ_INT(count(a, mark, OA_EV_PEER_APPEAR, NULL) + count(a, mark, OA_EV_PEER_LEAVE, NULL), 0);
        h_free(&h);
    }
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
        T_EQ_INT(a_text(b, r->from, "g'day"), 0);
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

    T_CASE("adapter: flight plan, frequency, squawk, query");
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
    m = msg(OA_MSG_QUERY, OA_TO_SERVER, NULL, "");
    m.op = OA_Q_CAPS;
    T_EQ_INT(hub_send(c->hb, &m), 0);
    h_run(&h, 1 * SEC);
    r = find_msg(c, mark, OA_MSG_REPLY, NULL);
    T_ASSERT(r != NULL && r->op == OA_Q_CAPS && r->argc == 4 && strcmp(r->arg0, "ATCINFO=1") == 0);

    T_CASE("adapter: controllers hand an aircraft over and coordinate; a pilot cannot");
    {
        static const char *const beacon[] = {"4321"};
        at *d = a_new(&h, NULL);
        a_atc(d, "EIDW_APP", 1006);
        a_place(d, 5, 121100, LAT0, LON0);
        h_run(&h, 4 * SEC);
        mark = c->nev;
        m = msg(OA_MSG_HANDOFF, OA_TO_PEER, "EIDW_APP", "");
        m.op = V2_HANDOFF_REQUEST;
        m.target_name = "EIN1";
        T_EQ_INT(hub_send(c->hb, &m), 0);
        m = msg(OA_MSG_ATC_DATA, OA_TO_PEER, "EIDW_APP", "");
        m.op = OA_ATC_BEACON;
        m.target_name = "EIN1";
        m.argc = 1;
        m.argv[0] = beacon[0];
        T_EQ_INT(hub_send(c->hb, &m), 0);
        h_run(&h, 1 * SEC);
        r = find_msg(d, 0, OA_MSG_HANDOFF, "EIDW_TWR");
        T_ASSERT(r != NULL && r->op == V2_HANDOFF_REQUEST && strcmp(r->target, "EIN1") == 0);
        r = find_msg(d, 0, OA_MSG_ATC_DATA, "EIDW_TWR");
        T_ASSERT(r != NULL && r->op == OA_ATC_BEACON && strcmp(r->target, "EIN1") == 0 && strcmp(r->arg0, "4321") == 0);
        m = msg(OA_MSG_HANDOFF, OA_TO_PEER, "EIDW_TWR", "");
        m.op = V2_HANDOFF_ACCEPT;
        m.target_name = "EIN1";
        T_EQ_INT(hub_send(d->hb, &m), 0);
        h_run(&h, 1 * SEC);
        r = find_msg(c, mark, OA_MSG_HANDOFF, "EIDW_APP");
        T_ASSERT(r != NULL && r->op == V2_HANDOFF_ACCEPT && strcmp(r->target, "EIN1") == 0);
        mark = d->nev;
        m = msg(OA_MSG_HANDOFF, OA_TO_PEER, "EIDW_APP", "");
        m.op = V2_HANDOFF_REQUEST;
        m.target_name = "QFA1";
        T_EQ_INT(hub_send(a->hb, &m), 0);
        h_run(&h, 1 * SEC);
        T_EQ_INT(count_msg(d, mark, OA_MSG_HANDOFF, NULL), 0);
        T_EQ_INT(count_msg(a, 0, OA_MSG_ERROR, NULL), 2); /* the first: nobody has that callsign */
    }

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

    T_CASE("adapter: a key from before the account's password changed: the same");
    {
        store_user u;
        hub_disconnect(a->hb);
        h_run(&h, 1 * SEC);
        T_EQ_INT(store_user_get(h.db, 1003, &u), 0);
        u.token_epoch++;
        T_EQ_INT(store_user_update(h.db, &u), 0);
        T_EQ_INT(a_login_pw(a, OA_PILOT, "EIN1", 1003, 1, ""), 0);
        h_run(&h, 6 * SEC);
        hub_get_status(a->hb, &st);
        T_EQ_INT(st.state, 0); /* the key alone does not do any more */
        a_pilot(a, "EIN1", 1003);
        h_run(&h, 6 * SEC);
        hub_get_status(a->hb, &st);
        T_ASSERT(st.state == 2 && st.device_login == 0 && a->dev_reg == 1);
        hub_disconnect(a->hb);
        h_run(&h, 1 * SEC);
        T_EQ_INT(a_login_pw(a, OA_PILOT, "EIN1", 1003, 1, ""), 0);
        h_run(&h, 4 * SEC);
        hub_get_status(a->hb, &st);
        T_ASSERT(st.state == 2 && st.device_login == 1);
    }
    h_free(&h);
}

/* ---- motion --------------------------------------------------------------------------------------- */

/* 120 m/s eastwards, climbing, speeding up and slowing down, wings rocking. */
static void lively(double t, oa_own *o)
{
    double v = 120.0 + 30.0 * sin(t / 4.0);
    at_enu(0.0, 120.0 * t - 120.0 * (cos(t / 4.0) - 1.0), 1000.0 + 5.0 * t, o);
    o->heading = 90.0;
    o->bank = 10.0 * sin(t);
    o->pitch = 4.0;
    o->ve = v;
    o->vu = 5.0;
    o->bank_rate = 10.0 * cos(t);
}

typedef struct {
    double worst_err, slowest, fastest; /* metres; step length over the true one */
    double step_err;                    /* metres: a step against the true one */
    double yaw_err, bank_err, rate_err; /* degrees, degrees/s */
    int back, jumps, n;
} ride;

/* a draws the peer `cs`, which flies fly, hz times a second for secs. */
static ride watch(ah *h, at *a, const char *cs, path_fn fly, unsigned hz, double seconds)
{
    ride r;
    oa_pose p, was;
    oa_own o, ow;
    int have = 0;
    unsigned i;
    memset(&r, 0, sizeof r);
    r.slowest = 1e9;
    for (i = 0; i < (unsigned)(seconds * hz); i++) {
        double t, sn, se, tn, te, len, along, d;
        (void)h_run(h, SEC / hz);
        t = secs(h, h->sm.now);
        if (pose_of(a, cs, &p) != 0) {
            t_fail(__FILE__, __LINE__, "%s is not there", cs);
            return r;
        }
        memset(&o, 0, sizeof o);
        fly(t, &o);
        r.jumps += p.teleported;
        d = apart_m(&p, fly, t);
        r.worst_err = d > r.worst_err ? d : r.worst_err;
        d = fabs(remainder(p.heading - o.heading, 360.0));
        r.yaw_err = d > r.yaw_err ? d : r.yaw_err;
        d = fabs(remainder(p.bank - o.bank, 360.0));
        r.bank_err = d > r.bank_err ? d : r.bank_err;
        d = fabs(p.pitch_rate - o.pitch_rate) + fabs(p.bank_rate - o.bank_rate) + fabs(p.yaw_rate - o.yaw_rate);
        r.rate_err = d > r.rate_err ? d : r.rate_err;
        if (have) {
            offset_m(p.lat, p.lon, was.lat, was.lon, &sn, &se);
            offset_m(o.lat, o.lon, ow.lat, ow.lon, &tn, &te);
            len = hypot(tn, te);
            d = hypot(sn - tn, se - te);
            r.step_err = d > r.step_err ? d : r.step_err;
            along = (sn * tn + se * te) / len / len;
            r.back += along <= 0.0;
            r.slowest = along < r.slowest ? along : r.slowest;
            r.fastest = along > r.fastest ? along : r.fastest;
        }
        was = p;
        ow = o;
        have = 1;
        r.n++;
    }
    return r;
}

static void test_smooth(void)
{
    static const unsigned rates[] = {30, 60, 144};
    static const path_fn paths[] = {straight, turning, lively};
    size_t i, k;
    int measured;
    T_CASE("adapter: poses at 30, 60 and 144 Hz: smooth, never backwards, no jumps");
    for (i = 0; i < 3; i++)
        for (k = 0; k < 3; k++)
            for (measured = 0; measured < 2; measured++) {
                ah h;
                at *a, *b;
                ride r;
                oa_status st;
                h_init(&h, 100u + (unsigned)(i * 6 + k * 2) + (unsigned)measured);
                a = a_new(&h, NULL);
                b = a_new(&h, NULL);
                b->measured = measured;
                a_pilot(a, "EIN1", 1003);
                a_pilot(b, "BAW1", 1004);
                a_fly(a, parked, 30);
                a_fly(b, paths[k], measured ? 60 : 30); /* 60 Hz own frames, too */
                h.sn->out.delay_us = 25000;             /* an ordinary connection */
                h.sn->out.jitter_us = 8000;
                h.sn->out.loss = 0.01;
                h_run(&h, 8 * SEC);
                r = watch(&h, a, "BAW1", paths[k], rates[i], 20.0);
                if (getenv("ADAPTER_VERBOSE"))
                    fprintf(stderr, "%u Hz, path %u, measured %d: off %.1f m, step %.2f..%.2f, back %d, heading %.2f, "
                                    "bank %.2f, rates %.2f\n",
                            rates[i], (unsigned)k, measured, r.worst_err, r.slowest, r.fastest, r.back, r.yaw_err,
                            r.bank_err, r.rate_err);
                T_EQ_INT(r.back, 0);
                T_EQ_INT(r.jumps, 0);
                T_ASSERT(r.worst_err < 12.0);
                T_ASSERT(r.slowest > 0.5 && r.fastest < 1.5);
                T_ASSERT(r.yaw_err < 1.0 && r.bank_err < 6.5); /* the filter lets 5 degrees pass, and a lost one comes later */
                if (k == 1) /* the gyros' rates arrive, not those of the angles */
                    T_ASSERT(r.rate_err < 0.3);
                T_EQ_INT(rejected(&h), 0);
                memset(&st, 0, sizeof st);
                st.size = sizeof st;
                hub_get_status(b->hb, &st);
                T_ASSERT((int)st.states_out < b->frames / 3); /* a high rate costs nothing */
                h_free(&h);
            }
}

/* ---- network time ------------------------------------------------------------------------- */

typedef struct {
    const char *what;
    int first;                 /* the trouble is at the first connect, not after a restart */
    int other;                 /* another server takes over */
    int clock_ms;              /* its clock is this much ahead of the old one's */
    unsigned stall_ms;         /* the server stops reading its socket right after a handshake */
    unsigned up_ms, down_ms;   /* one-way delays */
    unsigned slow_a, slow_b;   /* the way up of the one who watches, or of the pilot, is this slow for a while */
    int late;                  /* 1: the one who watches comes back a little later, 2: the pilot */
    double step_m;             /* a step may be off by this */
} clock_case;

static unsigned g_stall_ms;    /* clock_tap: at the server's next handshake packet */

static void clock_tap(void *ud, const sim_node *from, const tp_addr *src, const tp_addr *dst, const uint8_t *p, size_t n,
                      int delivered)
{
    ah *h = ud;
    v2_header hd;
    (void)src;
    (void)dst;
    if (delivered || from != h->sn || g_stall_ms == 0 || v2_parse_header(p, n, &hd) != 0 || hd.type != V2_PKT_HANDSHAKE)
        return;
    h->sn->stall_until = h->sm.now + g_stall_ms * MS;
    g_stall_ms = 0;
}

static void clock_links(ah *h, const clock_case *c, int slow)
{
    size_t i;
    for (i = 0; i < h->sm.nnodes; i++) {
        sim_node *n = &h->sm.nodes[i];
        unsigned ms = n->ud == &h->t[0] ? c->slow_a : c->slow_b;
        n->out.delay_us = (n == h->sn ? c->down_ms : slow && ms != 0 ? ms : c->up_ms) * MS;
    }
}

/* No packets to or from client number who (1, 2; 0: nobody). */
static void clock_cut(ah *h, int who, int cut_it)
{
    size_t i;
    for (i = 0; i < h->sm.nnodes; i++)
        if (who != 0 && h->sm.nodes[i].ud == &h->t[who - 1])
            h->sm.nodes[i].out.down = h->sm.nodes[i].in_down = cut_it;
}

/* a watches b, who flies straight, 30 times a second through the trouble. */
static ride clock_ride(const clock_case *c, uint64_t seed, double *off)
{
    ah h;
    at *a, *b;
    ride r, end;
    noise_keypair k2;
    uint8_t priv[32];
    int i;
    memset(priv, 0x33, sizeof priv);
    noise_keypair_from_private(&k2, priv);
    second_key = k2.pub;
    h_init(&h, seed);
    server_down(&h);
    h.cfg.net_epoch = 1;
    server_up(&h);
    h.sm.tap = clock_tap;
    h.sm.tap_ud = &h;
    a = a_new(&h, with_two_servers);
    b = a_new(&h, with_two_servers);
    b->measured = 1;
    g_stall_ms = c->first ? c->stall_ms : 0u;
    a_pilot(a, "EIN1", 1003);
    a_pilot(b, "BAW1", 1004);
    a_fly(a, parked, 30);
    a_fly(b, straight, 30);
    (void)a_step(a); /* the connections are made, and nothing sent yet */
    (void)a_step(b);
    clock_links(&h, c, c->first);
    if (c->first) {
        oa_pose p;
        for (i = 0; i < 2000 && pose_of(a, "BAW1", &p) != 0; i++)
            h_run(&h, 5 * MS);
        r = watch(&h, a, "BAW1", straight, 30, 2.0);
        clock_links(&h, c, 0);
        end = watch(&h, a, "BAW1", straight, 30, 28.0);
    } else {
        h_run(&h, 8 * SEC);
        server_down(&h);
        h.unix_ms += c->clock_ms;
        if (c->other) {
            h.cfg.key = k2;
            h.cfg.edge_id = 2;
        }
        g_stall_ms = c->stall_ms;
        r = watch(&h, a, "BAW1", straight, 30, 2.0);
        server_up(&h);
        clock_links(&h, c, 1);
        clock_cut(&h, c->late, 1);
        end = watch(&h, a, "BAW1", straight, 30, 2.0);
        r.step_err = end.step_err > r.step_err ? end.step_err : r.step_err;
        r.jumps += end.jumps;
        r.back += end.back;
        clock_cut(&h, c->late, 0);
        end = watch(&h, a, "BAW1", straight, 30, 6.0);
        r.step_err = end.step_err > r.step_err ? end.step_err : r.step_err;
        r.worst_err = end.worst_err > r.worst_err ? end.worst_err : r.worst_err;
        r.jumps += end.jumps;
        r.back += end.back;
        clock_links(&h, c, 0);
        end = watch(&h, a, "BAW1", straight, 30, 20.0);
        T_EQ_INT(state_of(a), 2);
        T_EQ_INT(count(a, 0, OA_EV_RECONNECTING, NULL), 1);
        T_EQ_INT(count(b, 0, OA_EV_RECONNECTING, NULL), 1);
    }
    r.step_err = end.step_err > r.step_err ? end.step_err : r.step_err;
    r.worst_err = end.worst_err > r.worst_err ? end.worst_err : r.worst_err;
    r.jumps += end.jumps;
    r.back += end.back;
    *off = watch(&h, a, "BAW1", straight, 30, 3.0).worst_err;
    T_EQ_INT(rejected(&h), 0);
    h_free(&h);
    return r;
}

static void test_clock(void)
{
    static const clock_case cases[] = {
        {"a restarted server whose time is 0.78 s ahead", 0, 0, 780, 0, 10, 10, 0, 0, 0, 0.5},
        {"a restarted server whose time is 0.61 s behind", 0, 0, -610, 0, 10, 10, 0, 0, 0, 0.5},
        {"a restarted server that reads its socket 1.6 s late", 0, 0, 0, 1640, 10, 10, 0, 0, 0, 0.5},
        {"that, and its time is 0.78 s ahead", 0, 0, 780, 1640, 10, 10, 0, 0, 0, 0.5},
        {"a restart, and our way up takes 0.6 s for a while", 0, 0, 0, 0, 10, 10, 600, 0, 0, 0.5},
        {"a restart, and the pilot's way up takes 0.6 s for a while", 0, 0, 0, 0, 10, 10, 0, 600, 0, 0.5},
        {"a restart on a path of 100 ms up and 10 ms down", 0, 0, 0, 0, 100, 10, 0, 0, 0, 0.5},
        /* So long a round trip that it takes two samples; the one who comes
         * back first is flying again by then. */
        {"a restart, 80 ms each way, 0.78 s ahead, we come back later", 0, 0, 780, 0, 80, 80, 0, 0, 1, 0.5},
        {"a restart, 80 ms each way, 0.61 s behind, we come back later", 0, 0, -610, 0, 80, 80, 0, 0, 1, 0.5},
        {"a restart, 80 ms each way, 0.78 s ahead, the pilot later", 0, 0, 780, 0, 80, 80, 0, 0, 2, 0.5},
        {"a restart, 80 ms each way, 0.61 s behind, the pilot later", 0, 0, -610, 0, 80, 80, 0, 0, 2, 0.5},
        {"a failover to a server 5 ms ahead", 0, 1, 5, 0, 10, 10, 0, 0, 0, 0.5},
        {"a failover to a server 2 s ahead", 0, 1, 2000, 0, 10, 10, 0, 0, 0, 0.5},
        {"the first connect: the server reads its socket 1.6 s late", 1, 0, 0, 1640, 10, 10, 0, 0, 0, 0.5},
        {"the first connect: our way up takes 0.6 s for a while", 1, 0, 0, 0, 10, 10, 600, 0, 0, 0.5},
        /* No sample tells that it is 0.3 s off, and stamps so far ahead
         * the server refuses: once it is known, this cannot be eased. The
         * others blend it in. */
        {"the first connect: the pilot's way up takes 0.6 s for a while", 1, 0, 0, 0, 10, 10, 0, 600, 0, 6.0},
    };
    size_t i;
    uint64_t seed;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        static char name[120];
        (void)snprintf(name, sizeof name, "adapter: network time: %s", cases[i].what);
        T_CASE(name);
        for (seed = 1; seed <= 2; seed++) {
            double off = 0;
            ride r = clock_ride(&cases[i], 300u + seed, &off);
            if (getenv("ADAPTER_VERBOSE"))
                fprintf(stderr, "%-64s seed %d: a step off by at most %6.2f m, the place by %6.2f m, %d back, %d teleported, "
                                "in the end %.2f m off\n",
                        cases[i].what, (int)seed, r.step_err, r.worst_err, r.back, r.jumps, off);
            T_ASSERT(r.step_err < cases[i].step_m);
            T_ASSERT(off < 1.0);
            T_EQ_INT(r.back, 0);
            T_EQ_INT(r.jumps, 0); /* no aircraft moved: only the clock did */
        }
    }
}

/* 250 kt, from the first frame on. */
static void fast(double t, oa_own *o)
{
    at_enu(0.0, 128.6 * t, 1000.0, o);
    o->heading = 90.0;
    o->ve = 128.6;
}

/* Its network time minus the server's, ms. */
static double clock_err(const at *t)
{
    int64_t mine = (int64_t)a_now(t) + v2c_clock_at(v2c_clock_of(acore_v2c(t->a)), a_now(t));
    return (double)(mine - (int64_t)t->h->sm.now - v2srv_net_offset_us(t->h->v)) / 1000.0;
}

/* Whoever is there first sees a pilot log in who is flying already: from the
 * first pose on where the pilot is, with nothing left to settle. */
static void test_first_seconds(void)
{
    static const unsigned ways[] = {0, 20, 80};
    size_t i;
    int measured, both;
    T_CASE("adapter: the first seconds after a login in flight: the place is right from the first pose on");
    for (i = 0; i < sizeof ways / sizeof ways[0]; i++)
        for (measured = 0; measured < 2; measured++)
            for (both = 0; both < 2; both++) {
                ah h;
                at *a, *b;
                oa_pose p;
                double worst = 0, clock_a = 0, clock_b = 0, first = 0;
                uint64_t t0, seen = 0;
                size_t k;
                h_init(&h, 500u + (unsigned)i);
                server_down(&h);
                h.cfg.net_epoch = 1;
                server_up(&h);
                a = a_new(&h, NULL);
                b = a_new(&h, NULL);
                b->measured = measured;
                a_fly(a, parked, 30);
                a_fly(b, fast, 30);
                a_pilot(a, "EIN1", 1003);
                (void)a_step(a);
                for (k = 0; k < h.sm.nnodes; k++)
                    h.sm.nodes[k].out.delay_us = ways[i] * MS;
                if (!both)
                    h_run(&h, 5 * SEC);
                a_pilot(b, "BAW1", 1004);
                (void)a_step(b);
                for (k = 0; k < h.sm.nnodes; k++)
                    h.sm.nodes[k].out.delay_us = ways[i] * MS;
                t0 = h.sm.now;
                while (h.sm.now < t0 + 10 * SEC) {
                    double e, n;
                    oa_own o;
                    h_run(&h, 5 * MS);
                    if (pose_of(a, "BAW1", &p) != 0)
                        continue;
                    memset(&o, 0, sizeof o);
                    fast(secs(&h, h.sm.now), &o);
                    offset_m(p.lat, p.lon, o.lat, o.lon, &n, &e);
                    if (seen == 0) {
                        seen = h.sm.now;
                        first = e;
                    }
                    worst = fabs(e) > worst ? fabs(e) : worst;
                    clock_a = fabs(clock_err(a)) > clock_a ? fabs(clock_err(a)) : clock_a;
                    clock_b = fabs(clock_err(b)) > clock_b ? fabs(clock_err(b)) : clock_b;
                    if (getenv("ADAPTER_VERBOSE") && (h.sm.now - seen) % (250 * MS) == 0 && h.sm.now - seen <= 2 * SEC)
                        fprintf(stderr, "    %2u ms, velocity %d, together %d: %4d ms after the first pose: clocks %+.3f and %+.3f ms, "
                                        "along %+.2f m, across %+.2f m\n",
                                ways[i], measured, both, (int)((h.sm.now - seen) / 1000u), clock_err(a), clock_err(b), e, n);
                }
                T_ASSERT(seen != 0);
                if (getenv("ADAPTER_VERBOSE"))
                    fprintf(stderr, "first seconds: %2u ms each way, velocity %d, together %d: seen after %4d ms, first %+.2f m, worst %.2f m, "
                                    "clocks off by at most %.3f (who watches) and %.3f ms\n",
                            ways[i], measured, both, (int)((seen - t0) / 1000u), first, worst, clock_a, clock_b);
                T_ASSERT(worst < 1.0);
                T_ASSERT(clock_a < 2.0 && clock_b < 2.0);
                h_free(&h);
            }
}

/* ---- whatever the simulator does, the server refuses nothing ---- */

typedef struct {
    const char *name;
    int ground;       /* parked, else 120 m/s east at 4 km */
    double up_ft, up2_ft, east_m; /* at once, 3 s later, at once */
    double slew_n, slew_u;        /* m/s that the speeds do not say */
    double rate;                  /* of the simulator's clock; 0: 1 */
    int flag;                     /* the simulator says teleported; 2: says paused */
    int gone;                     /* no frames for this many s */
    int off;                      /* the server cannot be reached meanwhile, s */
    int crash;                    /* the program starts anew and resumes */
    int turns;                    /* banks to and fro from then on, so fast: updates as often as it may */
    int lossy;                    /* a tenth of all packets is lost: one may be refused, never a series */
    int marks;                    /* most jumps others may see; -1: any, and the place may be off (the speeds were) */
    int loose;                    /* the place may be off, though */
} stunt;

static const stunt *act;
static double act_at; /* s; 0: not yet */

static void stunts(double t, oa_own *o)
{
    double el = act_at > 0 && t > act_at ? t - act_at : 0.0, r = act->rate > 0 ? act->rate : 1.0, v, up = 0.0;
    int on = el > 0.0;
    if (act->ground)
        parked(t, o);
    else
        straight(act_at > 0 ? act_at + el * r : t, o);
    v = act->ground ? 0.0 : 3000.0;
    if (on)
        up = act->up_ft * 0.3048 + (el > 3.0 ? act->up2_ft * 0.3048 : 0.0) + act->slew_u * el;
    o->alt_ft += (v + up) / 0.3048;
    if (on) {
        o->lat += act->slew_n * el / M_DEG;
        o->lon += act->east_m / (M_DEG * cos(LAT0 * DEG));
        o->teleported = act->flag == 1 && el < 0.05;
        o->paused = act->flag == 2;
        if (act->turns) {
            o->bank = 40.0 * sin(act->turns * el);
            o->bank_rate = 40.0 * act->turns * cos(act->turns * el);
        }
    }
}

/* Beside the pilot's old course, 100 m away, and stays on it. */
static void beside(double t, oa_own *o)
{
    if (act->ground) {
        parked2(t, o);
        return;
    }
    straight(t, o);
    o->lat += 100.0 / M_DEG;
    o->alt_ft += 3000.0 / 0.3048;
}

/* 300 m/s down in truth and speeds, then out of it with 8 g. */
static void diving(double t, oa_own *o)
{
    double el = act_at > 0 && t > act_at ? t - act_at : 0.0, w = 80.0 / 300.0, a, down, along;
    if (el < 20.0) {
        a = 0.0;
        down = 300.0 * el;
        along = 0.0;
    } else {
        a = (el - 20.0) * w > 90.0 * DEG ? 90.0 * DEG : (el - 20.0) * w;
        down = 6000.0 + 300.0 / w * sin(a);
        along = 300.0 / w * (1.0 - cos(a)) + (a >= 90.0 * DEG ? 300.0 * (el - 20.0 - a / w) : 0.0);
    }
    at_enu(0.0, along, 12000.0 - down, o);
    o->heading = 90.0;
    o->pitch = a / DEG - 90.0;
    if (act_at > 0) {
        o->ve = 300.0 * sin(a);
        o->vu = -300.0 * cos(a);
    }
}

static int marks_seen(const at *t, size_t mark, const char *cs)
{
    int n = 0;
    size_t i;
    for (i = mark; i < t->nev; i++)
        n += t->ev[i].type == OA_EV_POSITION && strcmp(t->ev[i].peer.callsign, cs) == 0 && t->ev[i].pose.teleported;
    return n;
}

/* The list of a network of 16 servers: with it the answer to a login no longer
 * fits into one packet. */
static void many_edges(v2srv *v)
{
    static const char key[32] = {1};
    char host[V2_MAX_EDGES][40];
    v2_msg m;
    buf b;
    unsigned i;
    v2_msg_init(&m, V2_MSG_EDGE_LIST);
    m.u.edge_list.serial = 1;
    m.u.edge_list.count = V2_MAX_EDGES;
    for (i = 0; i < V2_MAX_EDGES; i++) {
        (void)snprintf(host[i], sizeof host[i], "edge-%02u.a-large-network.example.net", i);
        m.u.edge_list.e[i].edge = (uint16_t)(i + 1u);
        m.u.edge_list.e[i].flags = V2_EDGE_RELAY; /* none to change to */
        m.u.edge_list.e[i].host = slice_cstr(host[i]);
        m.u.edge_list.e[i].port = 6810;
        m.u.edge_list.e[i].key = slice_make(key, 32);
    }
    m.u.edge_list.sig = slice_make("", 0);
    buf_init(&b, V2_MSG_MAX);
    T_EQ_INT(v2_msg_encode(&b, &m), V2_MSG_OK);
    T_ASSERT(b.len > 1000u);
    v2srv_set_edge_list(v, (const uint8_t *)b.p, b.len);
    buf_free(&b);
}

static void test_jumps(void)
{
    static const stunt ACTS[] = {
        {.name = "10,000 ft up in flight", .up_ft = 10000, .marks = 1},
        {.name = "10,000 ft down in flight", .up_ft = -10000, .marks = 1},
        {.name = "10,000 ft up on the ground", .ground = 1, .up_ft = 10000, .marks = 1},
        {.name = "10,000 ft down on the ground", .ground = 1, .up_ft = -10000, .marks = 1},
        {.name = "up, and down again after 3 s", .up_ft = 10000, .up2_ft = -10000, .marks = 2},
        {.name = "up twice", .up_ft = 7750, .up2_ft = 7750, .marks = 2},
        {.name = "20 km away", .east_m = 20000, .marks = 1},
        {.name = "20 km away, and it says so", .east_m = 20000, .flag = 1, .marks = 1},
        {.name = "20 km away on the ground", .ground = 1, .east_m = 20000, .marks = 1},
        {.name = "up while the server cannot be reached", .up_ft = 10000, .off = 14, .marks = 1},
        {.name = "20 km away while the server cannot be reached", .east_m = 20000, .off = 14, .marks = 1},
        {.name = "slewed sideways at 500 m/s", .slew_n = 500, .marks = 1, .loose = 1},
        {.name = "slewed up at 200 m/s", .slew_u = 200, .marks = 1},
        {.name = "falls through the ground at 250 m/s", .ground = 1, .slew_u = -250, .loose = 1},
        {.name = "falls from 4 km and through the ground", .slew_u = -250, .loose = 1},
        {.name = "4 times the rate", .rate = 4, .marks = 1},
        {.name = "16 times the rate", .rate = 16, .marks = -1},
        {.name = "16 times the rate, and packets are lost", .rate = 16, .lossy = 1, .marks = -1},
        {.name = "half the rate", .rate = 0.5},
        {.name = "paused, and it says so", .rate = 0.0001, .flag = 2, .marks = 0},
        {.name = "paused, and it does not", .rate = 0.0001},
        {.name = "no frames for 20 s, then as if nothing were", .gone = 20, .marks = 1},
        {.name = "a new flight: 20 s nothing, then on the ground elsewhere", .gone = 20, .east_m = -30000,
         .up_ft = -12900, .marks = 1},
        {.name = "crashed, and back at another place", .crash = 1, .east_m = 20000, .marks = 2},
        {.name = "crashed, and back in a turn", .crash = 1, .east_m = 20000, .turns = 1, .marks = 2},
    };
    size_t i;
    int series = 0;
    unsigned watched, measured;
    for (i = 0; i < sizeof ACTS / sizeof ACTS[0] + 1u; i++)
        for (watched = 0; watched < 2; watched++)
            for (measured = 0; measured < 2; measured++) {
                static const stunt DIVE = {.name = "a dive at 300 m/s, and out of it with 8 g", .marks = 0};
                int dive = i == sizeof ACTS / sizeof ACTS[0], n, bad;
                path_fn fly = dive ? diving : stunts;
                size_t mark;
                char what[128];
                oa_pose p;
                oa_own o;
                ah h;
                at *a, *b;
                act = dive ? &DIVE : &ACTS[i];
                act_at = 0;
                (void)snprintf(what, sizeof what, "adapter: %s, %s, %s", act->name,
                               watched ? "someone near" : "nobody near", measured ? "speeds given" : "no speeds");
                T_CASE(what);
                h_init(&h, 300u + (unsigned)i);
                a = a_new(&h, with_resume);
                b = a_new(&h, with_positions);
                a->measured = (int)measured;
                a_pilot(a, "EIN1", 1003);
                a_fly(a, fly, 30);
                if (watched) {
                    a_pilot(b, "BAW1", 1004);
                    a_fly(b, beside, 10);
                }
                h_run(&h, 12 * SEC);
                h.sn->out.loss = act->lossy ? 0.1 : 0.0;
                T_EQ_INT(state_of(a), 2);
                mark = b->nev;
                act_at = secs(&h, h.sm.now);
                if (act->off) {
                    h.sn->ep = NULL;
                    h_run(&h, (uint64_t)act->off * SEC);
                    h.sn->ep = v2srv_endpoint(h.v);
                }
                if (act->gone) {
                    a->fly = NULL;
                    h_run(&h, (uint64_t)act->gone * SEC);
                    a->fly = fly;
                }
                if (act->crash) {
                    astate_resume keep = a->saved;
                    T_ASSERT(a->have_saved);
                    a_kill(a);
                    h_run(&h, 2 * SEC);
                    a = a_new(&h, with_resume);
                    a->saved = keep;
                    a->have_saved = 1;
                    a->measured = (int)measured;
                    a_pilot(a, "EIN1", 1003);
                    a_fly(a, fly, 30);
                }
                h_run(&h, 45 * SEC);
                bad = rejected(&h);
                n = marks_seen(b, mark, "EIN1");
                T_ASSERT(bad <= (act->lossy ? 5 : 0));
                T_EQ_INT(state_of(a), 2);
                T_EQ_INT(count(a, 0, OA_EV_OFFLINE, NULL), 0);
                if (!watched) { /* who comes now sees where it is */
                    a_pilot(b, "BAW1", 1004);
                    if (act->crash) /* the new run was told how often it may send */
                        T_EQ_INT(acore_v2c(a->a) ? (int)v2c_demand(acore_v2c(a->a))->tier : -1, V2_TIER_NOBODY);
                    a_fly(b, beside, 10);
                    h_run(&h, 5 * SEC);
                    T_ASSERT(rejected(&h) == 0 || act->lossy);
                }
                memset(&o, 0, sizeof o);
                fly(secs(&h, h.sm.now), &o);
                if (o.alt_ft < V2_ALT_MIN / 30.48)
                    o.alt_ft = V2_ALT_MIN / 30.48; /* no one is told of deeper ones */
                if (fabs(o.lon - LON0) < 0.6) {
                    T_EQ_INT(pose_of(b, "EIN1", &p), 0);
                    if (getenv("ADAPTER_VERBOSE") || bad)
                        fprintf(stderr, "%-90s refused %d, seen jumping %d, off by %.1f m, %.0f ft\n", what, bad, n,
                                apart_m(&p, fly, secs(&h, h.sm.now)), p.alt_ft - o.alt_ft);
                    if (act->marks >= 0)
                        T_ASSERT(n <= act->marks + (measured || act->loose ? 0 : 1));
                    if (act->marks >= 0 && !act->loose)
                        T_ASSERT(fabs(p.alt_ft - o.alt_ft) < 100.0 && apart_m(&p, fly, secs(&h, h.sm.now)) < 60.0);
                }
                h_free(&h);
            }

    /* Without the server's DEMAND the new run would send as often as after a
     * login. It comes with the answer to the login, in the same packet, and if
     * that is lost, both go again together. */
    T_CASE("adapter: crashed, and back in a turn, on a slow path or with losses: nothing is refused");
    for (i = 0; i < 80; i++) {
        static const stunt TURN = {.turns = 8};
        astate_resume keep;
        size_t k;
        ah h;
        at *a;
        act = &TURN;
        act_at = 0;
        h_init(&h, 1100u + (unsigned)i);
        if (i >= 40)
            many_edges(h.v);
        a = a_new(&h, with_resume);
        a->measured = 1;
        a_pilot(a, "EIN1", 1003);
        a_fly(a, stunts, 30);
        h_run(&h, 12 * SEC);
        keep = a->saved;
        a_kill(a);
        act_at = secs(&h, h.sm.now);
        h_run(&h, 2 * SEC);
        a = a_new(&h, with_resume);
        a->saved = keep;
        a->have_saved = 1;
        a->measured = 1;
        a_pilot(a, "EIN1", 1003);
        a_fly(a, stunts, 30);
        h_run(&h, 1);
        for (k = 0; k < h.sm.nnodes; k++)
            h.sm.nodes[k].out.delay_us = (i % 2u ? 150u : 25u) * MS;
        h.sn->out.loss = i % 40u >= 2 ? 0.4 : 0.0; /* of what the server sends */
        h_run(&h, 6 * SEC);
        T_ASSERT(state_of(a) == 2 || i % 40u >= 2);
        T_EQ_INT(count(a, 0, OA_EV_OFFLINE, NULL), 0);
        T_EQ_INT(rejected(&h), 0);
        h_free(&h);
    }

    /* Which packets are lost is chance: a few in a row at the wrong moment, and
     * some 20 are refused before the client hears of it, in about 1 of 40. */
    T_CASE("adapter: 16 times the rate, and a third of all packets is lost: never a series of refusals");
    for (i = 0; i < 40; i++) {
        static const stunt FAST = {.rate = 16};
        ah h;
        at *a, *b;
        act = &FAST;
        act_at = 0;
        h_init(&h, 900u + (unsigned)i);
        a = a_new(&h, NULL);
        b = a_new(&h, NULL);
        a->measured = 1;
        a_pilot(a, "EIN1", 1003);
        a_pilot(b, "BAW1", 1004);
        a_fly(a, stunts, 30);
        a_fly(b, beside, 10);
        h_run(&h, 12 * SEC);
        act_at = secs(&h, h.sm.now);
        h.sn->out.loss = 0.3;
        h_run(&h, 20 * SEC);
        T_ASSERT(rejected(&h) <= 30);
        series += rejected(&h) > 10;
        h_free(&h);
    }
    T_ASSERT(series <= 4);
}

/* The server says that it is started again (v2srv/held.c). away_s: how long there is none; written: it has written down
 * who was there. The client is not told of any of it. */
static void quiet_restart(unsigned away_s, int written)
{
    ah h;
    at *a, *b, *c;
    ride r;
    buf saved;
    size_t ma, mc, i;
    int other = 0;
    T_CASE(!written ? "adapter: a quiet restart of a server that did not write down who was there"
           : away_s > 15 ? "adapter: a quiet restart that takes longer than somebody stands still for"
                         : "adapter: a quiet restart: nothing is told, and everybody flies on");
    h_init(&h, 60u + away_s + (unsigned)written);
    a = a_new(&h, with_positions);
    b = a_new(&h, NULL);
    c = a_new(&h, NULL);
    a_pilot(a, "EIN1", 1003);
    a_pilot(b, "BAW1", 1004);
    a_atc(c, "EIDW_TWR", 1005);
    a_place(c, 4, 118600, LAT0, LON0);
    a_fly(a, parked, 30);
    a_fly(b, straight, 30);
    h_run(&h, 8 * SEC);
    T_ASSERT(a->pr.nthere == 2 && c->pr.nthere == 2);
    ma = a->nev;
    mc = c->nev;
    v2srv_away(h.v, V2_AWAY_RESTART, 60, 240);
    h_run(&h, 200 * MS);
    T_ASSERT(v2srv_away_done(h.v));
    buf_init(&saved, 1u << 20);
    v2srv_sessions_put(h.v, &saved);
    server_down(&h);
    r = watch(&h, a, "BAW1", straight, 60, (double)away_s);
    T_ASSERT(r.back == 0 && r.jumps == 0 && r.worst_err < 20.0 && r.slowest > 0.5 && r.fastest < 1.5);
    T_EQ_INT(state_of(a), 2);
    T_EQ_INT(a_text(a, "BAW1", "sent while away"), 0);
    server_up(&h);
    if (written)
        T_EQ_INT((int)v2srv_sessions_take(h.v, buf_slice(&saved), -1), 3);
    buf_free(&saved);
    r = watch(&h, a, "BAW1", straight, 60, 12.0);
    T_ASSERT(r.back == 0 && r.jumps == 0 && r.worst_err < 20.0 && r.slowest > 0.5 && r.fastest < 1.5);
    T_EQ_INT(a_text(c, "EIN1", "back again"), 0);
    h_run(&h, 2 * SEC);
    T_EQ_INT(count_msg(b, 0, OA_MSG_TEXT, "sent while away"), 1);
    T_EQ_INT(count_msg(a, ma, OA_MSG_TEXT, "back again"), 1);
    for (i = ma; i < a->nev; i++)
        other += a->ev[i].type != OA_EV_POSITION && !(a->ev[i].type == OA_EV_MESSAGE && a->ev[i].mtype == OA_MSG_TEXT);
    for (i = mc; i < c->nev; i++)
        other += c->ev[i].type != OA_EV_POSITION && !(c->ev[i].type == OA_EV_MESSAGE && c->ev[i].mtype == OA_MSG_TEXT);
    T_EQ_INT(other, 0);
    h_free(&h);
}

/* It does not come back, or somebody does not. */
static void quiet_ends(void)
{
    ah h;
    at *a, *b, *c;
    buf saved;
    size_t ma, mc;
    T_CASE("adapter: a quiet restart: somebody who does not come back leaves after a while");
    h_init(&h, 90);
    a = a_new(&h, NULL);
    b = a_new(&h, NULL);
    c = a_new(&h, NULL);
    a_pilot(a, "EIN1", 1003);
    a_pilot(b, "BAW1", 1004);
    a_pilot(c, "AFR1", 1005);
    a_fly(a, parked, 10);
    a_fly(b, parked2, 10);
    a_fly(c, parked2, 10);
    h_run(&h, 8 * SEC);
    T_ASSERT(a->pr.nthere == 2 && c->pr.nthere == 2);
    ma = a->nev;
    v2srv_away(h.v, V2_AWAY_RESTART, 60, 240);
    h_run(&h, 200 * MS);
    buf_init(&saved, 1u << 20);
    v2srv_sessions_put(h.v, &saved);
    server_down(&h);
    a_kill(b);
    h_run(&h, 1 * SEC);
    server_up(&h);
    T_EQ_INT((int)v2srv_sessions_take(h.v, buf_slice(&saved), -1), 3);
    buf_free(&saved);
    h_run(&h, 15 * SEC);
    T_EQ_INT(count(a, ma, OA_EV_PEER_LEAVE, NULL), 0);
    h_run(&h, 10 * SEC);
    T_EQ_INT(count(a, ma, OA_EV_PEER_LEAVE, "BAW1"), 1);
    T_EQ_INT(count(a, ma, OA_EV_PEER_LEAVE, NULL), 1);
    T_EQ_INT(count(a, ma, OA_EV_RECONNECTING, NULL), 0);

    T_CASE("adapter: the server stays after all, and somebody's connection ended meanwhile");
    {
        v2srv_stats st;
        at *d = a_new(&h, NULL);
        a_pilot(d, "KLM1", 1006);
        a_fly(d, parked2, 10);
        h_run(&h, 8 * SEC);
        v2srv_get_stats(h.v, &st);
        T_EQ_INT((long long)st.sessions, 3);
        ma = a->nev;
        v2srv_away(h.v, V2_AWAY_MOVE, 120, 240);
        a_kill(d);
        /* the server gives its connection up, and waits for it as for a client that is on its way */
        for (mc = 0; mc < 60 && h.v->nheld == 0; mc++)
            h_run(&h, 1 * SEC);
        T_ASSERT(mc < 60);
        v2srv_away(h.v, V2_AWAY_STAYS, 0, 0);
        h_run(&h, 5 * SEC);
        T_EQ_INT(count(a, ma, OA_EV_PEER_LEAVE, NULL), 0);
        h_run(&h, 25 * SEC);
        v2srv_get_stats(h.v, &st);
        T_EQ_INT((long long)st.sessions, 2); /* not for ever */
        T_EQ_INT(count(a, ma, OA_EV_PEER_LEAVE, "KLM1"), 1);
        T_EQ_INT(count(a, ma, OA_EV_PEER_LEAVE, NULL), 1);
        T_EQ_INT(count(a, ma, OA_EV_RECONNECTING, NULL), 0);
    }

    T_CASE("adapter: a quiet restart that takes longer than it said: then they are told");
    ma = a->nev;
    mc = c->nev;
    v2srv_away(h.v, V2_AWAY_RESTART, 30, 240);
    h_run(&h, 200 * MS);
    server_down(&h);
    h_run(&h, 28 * SEC);
    T_EQ_INT(state_of(a), 2);
    T_EQ_INT(count(a, ma, OA_EV_RECONNECTING, NULL), 0);
    h_run(&h, 3 * SEC);
    T_EQ_INT(state_of(a), 3);
    T_EQ_INT(count(a, ma, OA_EV_RECONNECTING, NULL), 1);
    T_EQ_INT(count(c, mc, OA_EV_RECONNECTING, NULL), 1);
    server_up(&h);
    h_run(&h, 40 * SEC);
    T_EQ_INT(state_of(a), 2);
    T_EQ_INT(count(a, ma, OA_EV_ONLINE, NULL), 1);
    T_EQ_INT(count(a, ma, OA_EV_PEER_LEAVE, NULL) + count(a, ma, OA_EV_PEER_APPEAR, NULL), 0);
    h_free(&h);
}

static void test_stand(void)
{
    ah h;
    at *a, *b;
    oa_pose p, q;
    size_t mark, i;
    double t0;
    int jumps = 0;
    T_CASE("adapter: no news for 15 s: traffic flies on, then stands still");
    h_init(&h, 12);
    a = a_new(&h, with_positions);
    b = a_new(&h, NULL);
    b->measured = 1;
    a_pilot(a, "EIN1", 1003);
    a_pilot(b, "BAW1", 1004);
    a_fly(a, parked, 30);
    a_fly(b, straight, 30);
    h_run(&h, 6 * SEC);
    server_down(&h);
    t0 = secs(&h, h.sm.now); /* the last datagram came up to a keepalive before */
    h_run(&h, 13500 * MS);
    T_EQ_INT(state_of(a), 3);
    T_EQ_INT(pose_of(a, "BAW1", &p), 0);
    T_ASSERT(apart_m(&p, straight, secs(&h, h.sm.now)) < 15.0 && fabs(p.gs_kt - 120.0 * 1.94384) < 2.0);
    h_run(&h, 2 * SEC);
    T_EQ_INT(pose_of(a, "BAW1", &p), 0);
    T_ASSERT(p.gs_kt == 0.0 && p.vn == 0.0 && p.ve == 0.0 && p.vu == 0.0 && p.yaw_rate == 0.0);
    T_ASSERT(p.lon > LON0 && apart_m(&p, straight, t0 + 15.0) < 150.0);
    T_ASSERT(p.heading > 89.0 && p.heading < 91.0);
    mark = a->nev;
    h_run(&h, 5 * SEC);
    T_EQ_INT(pose_of(a, "BAW1", &q), 0);
    T_ASSERT(p.lat == q.lat && p.lon == q.lon && p.alt_ft == q.alt_ft);
    T_ASSERT(q.age_ms >= p.age_ms + 4900 && q.age_ms <= p.age_ms + 5100);
    T_ASSERT(count(a, mark, OA_EV_POSITION, "BAW1") >= 4); /* they go on */
    T_EQ_INT((int)a->pr.nthere, 1);

    T_CASE("adapter: back online: a large difference is one jump");
    server_up(&h);
    h_run(&h, 15 * SEC);
    T_EQ_INT(state_of(a), 2);
    for (i = mark; i < a->nev; i++)
        jumps += a->ev[i].type == OA_EV_POSITION && a->ev[i].pose.teleported;
    T_EQ_INT(jumps, 1);
    T_EQ_INT(pose_of(a, "BAW1", &p), 0);
    T_ASSERT(apart_m(&p, straight, secs(&h, h.sm.now)) < 15.0 && !p.teleported);

    T_CASE("adapter: a short outage does not show");
    {
        ride r;
        server_down(&h);
        r = watch(&h, a, "BAW1", straight, 60, 6.0);
        T_ASSERT(r.back == 0 && r.jumps == 0 && r.worst_err < 15.0);
        server_up(&h);
        r = watch(&h, a, "BAW1", straight, 60, 12.0);
        T_EQ_INT(state_of(a), 2);
        T_ASSERT(r.back == 0 && r.jumps == 0 && r.worst_err < 15.0 && r.slowest > 0.5 && r.fastest < 1.5);
    }
    h_free(&h);

    T_CASE("adapter: a small difference after the pause is blended, not a jump");
    {
        hub *hb = hub_new(NULL, NULL);
        oa_login l;
        oa_peer pi;
        hub_peer *pp;
        v2_motion m;
        oa_own o;
        track tr;
        double lon, last;
        uint64_t t;
        const uint64_t base = 50 * SEC, back = base + HUB_STAND_US + 200 * MS;
        memset(&l, 0, sizeof l);
        l.size = sizeof l;
        l.role = OA_PILOT;
        l.callsign = "EIN1";
        l.password = "pw";
        l.cid = 1;
        T_EQ_INT(hub_connect(hb, &l), 0);
        hub_session(hb, OA_EV_CONNECTING, 0, 0, "");
        hub_session(hb, OA_EV_ONLINE, 0, 7, "");
        memset(&pi, 0, sizeof pi);
        pi.session = 9;
        pi.kind = OA_PILOT;
        cut(pi.callsign, sizeof pi.callsign, "BAW1");
        pp = hub_peer_add(hb, &pi, 9);
        memset(&o, 0, sizeof o);
        o.size = sizeof o;
        o.have_velocity = 1;
        straight(0.0, &o);
        track_init(&tr);
        T_EQ_INT(track_feed(&tr, &o, base, (uint32_t)(base / 1000u), &m), 0);
        hub_heard(hb, base);
        (void)hub_peer_state(hb, pp, &m, (uint32_t)(base / 1000u), 0);
        hub_peer_show(hb, pp);
        hub_lost(hb);
        T_EQ_INT(hub_pose(hb, 9, base + HUB_STAND_US + 1000, &p), 0);
        T_EQ_INT(hub_pose(hb, 9, back, &q), 0);
        T_ASSERT(p.lon == q.lon && q.gs_kt == 0.0);
        last = q.lon;
        straight(15.2, &o); /* 24 m further on */
        T_EQ_INT(track_feed(&tr, &o, back, (uint32_t)(back / 1000u), &m), 0);
        hub_heard(hb, back);
        (void)hub_peer_state(hb, pp, &m, (uint32_t)(back / 1000u), 0);
        for (t = back; t < back + SEC; t += 7 * MS) {
            T_EQ_INT(hub_pose(hb, 9, t, &p), 0);
            lon = p.lon;
            T_ASSERT(!p.teleported && lon >= last && (lon - last) * M_DEG * cos(LAT0 * DEG) < 5.0);
            last = lon;
        }
        T_ASSERT(apart_m(&p, straight, 15.0 + (double)(t - 7 * MS - base - HUB_STAND_US) / 1e6) < 1.0);
        hub_free(hb);
    }
}

static void test_track(void)
{
    track t;
    v2_motion m;
    v2_blend none;
    oa_own o;
    oa_pose p;
    unsigned i;
    sim rng;
    T_CASE("adapter: a frame becomes a model and a pose again, whatever the attitude");
    sim_init(&rng, 77);
    memset(&none, 0, sizeof none);
    for (i = 0; i < 20000; i++) {
        memset(&o, 0, sizeof o);
        o.size = sizeof o;
        o.have_velocity = 1;
        o.lat = sim_uniform(&rng) * 170.0 - 85.0;
        o.lon = sim_uniform(&rng) * 360.0 - 180.0;
        o.alt_ft = sim_uniform(&rng) * 60000.0 - 1000.0;
        o.pitch = sim_uniform(&rng) * 180.0 - 90.0;
        o.bank = sim_uniform(&rng) * 360.0 - 180.0;
        o.heading = sim_uniform(&rng) * 360.0;
        o.vn = sim_uniform(&rng) * 400.0 - 200.0;
        o.ve = sim_uniform(&rng) * 400.0 - 200.0;
        o.vu = sim_uniform(&rng) * 40.0 - 20.0;
        o.pitch_rate = sim_uniform(&rng) * 20.0 - 10.0;
        o.bank_rate = sim_uniform(&rng) * 40.0 - 20.0;
        o.yaw_rate = sim_uniform(&rng) * 10.0 - 5.0;
        o.squawk = 7000;
        o.lights = OA_LIGHT_NAV | OA_LIGHT_STROBE;
        o.config = OA_CFG_GEAR_DOWN;
        o.flaps = 40;
        o.engines = 3;
        track_init(&t);
        T_EQ_INT(track_feed(&t, &o, SEC, 5000, &m), 0);
        track_pose(&m, &none, 5000u * 1000u, &p);
        T_ASSERT(pose_sane(&p));
        T_ASSERT(fabs(p.lat - o.lat) < 1e-6 && fabs(remainder(p.lon - o.lon, 360.0)) < 1e-6);
        T_ASSERT(fabs(p.alt_ft - o.alt_ft) < 0.1 && fabs(remainder(p.heading - o.heading, 360.0)) < 0.01);
        T_ASSERT(fabs(p.vn - o.vn) < 0.02 && fabs(p.ve - o.ve) < 0.02 && fabs(p.vu - o.vu) < 0.02);
        if (fabs(o.pitch) < 75.0)
            T_ASSERT(fabs(p.pitch_rate - o.pitch_rate) < 0.05 && fabs(p.bank_rate - o.bank_rate) < 0.05 &&
                     fabs(p.yaw_rate - o.yaw_rate) < 0.05);
        T_ASSERT(p.squawk == 7000 && p.lights == o.lights && p.config == o.config && p.flaps == 40 && p.engines == 3);
    }
    sim_free(&rng);
    T_CASE("adapter: a jump in height, and a fall below the deepest height there is");
    for (i = 0; i < 2; i++) {
        unsigned k;
        track_init(&t);
        memset(&o, 0, sizeof o);
        o.size = sizeof o;
        o.lat = LAT0;
        o.lon = LON0;
        o.on_ground = (int32_t)i;
        o.have_velocity = 1;
        o.vu = -26.0 * 0.3048 * 30.0;
        for (k = 0; k < 1000; k++) {
            o.alt_ft = 3000.0 - k * 26.0 + (k >= 60 ? 10000.0 : 0.0); /* at -4,900 ft after 23 s */
            T_EQ_INT(track_feed(&t, &o, SEC + k * 33333u, 5000u + k * 33u, &m), 0);
            T_EQ_INT((m.flags & V2_MF_TELEPORT) != 0, k == 60);
        }
        T_EQ_INT(m.alt, V2_ALT_MIN);
    }
    T_CASE("adapter: frames that are no position are refused");
    o.lat = nan("");
    T_EQ_INT(track_feed(&t, &o, 2 * SEC, 6000, &m), -1);
    o.lat = 91.0;
    T_EQ_INT(track_feed(&t, &o, 2 * SEC, 6000, &m), -1);
    o.lat = 10.0;
    o.yaw_rate = HUGE_VAL;
    T_EQ_INT(track_feed(&t, &o, 2 * SEC, 6000, &m), -1);
    {
        uint16_t c;
        T_EQ_INT(track_squawk_in(7777, &c), 0);
        T_EQ_INT(track_squawk_out(c), 7777);
        T_EQ_INT(track_squawk_in(1280, &c), -1);
        T_EQ_INT(track_squawk_in(-1, &c), -1);
    }
}

/* ---- the simulator's speeds and its positions ---------------------------------------------------- */

/* An aircraft in a simulator with an earth of its own. */
typedef struct {
    double a, b;               /* the earth's radii, m; a == b: a sphere */
    double lat, lon, alt;      /* degrees, m */
    double course, v, vu;      /* degrees, m/s */
    double turn;               /* degrees/s */
    int axes;                  /* the speeds are along the axes of a point on a sphere: */
    double axes_lat, axes_lon;
} craft;

static void craft_fly(craft *w, double dt)
{
    double left = dt, h, s, r, n, e, lat;
    while (left > 1e-9) {
        h = left > 0.05 ? 0.05 : left;
        left -= h;
        w->course += w->turn * h / 2.0;
        s = 1.0 - (1.0 - w->b * w->b / (w->a * w->a)) * sin(w->lat * DEG) * sin(w->lat * DEG);
        r = w->a / sqrt(s);
        n = w->v * cos(w->course * DEG) * h / (r * w->b * w->b / (w->a * w->a) / s + w->alt);
        e = w->v * sin(w->course * DEG) * h / (r + w->alt);
        lat = w->lat;
        w->lat += n / DEG;
        w->lon += e / cos((lat + w->lat) / 2.0 * DEG) / DEG;
        w->alt += w->vu * h;
        w->course += w->turn * h / 2.0;
    }
}

/* What it hands over. */
static void craft_frame(const craft *w, oa_own *o)
{
    double n = w->v * cos(w->course * DEG), e = w->v * sin(w->course * DEG), u = w->vu;
    memset(o, 0, sizeof *o);
    o->size = sizeof *o;
    o->have_velocity = 1;
    o->lat = w->lat;
    o->lon = remainder(w->lon, 360.0);
    o->alt_ft = w->alt / 0.3048;
    o->heading = fmod(w->course + 360.0, 360.0);
    if (w->axes) {
        double la = w->lat * DEG, l0 = w->axes_lat * DEG, d = (w->lon - w->axes_lon) * DEG;
        double out = u * cos(la) - n * sin(la); /* from the earth's axis, at the aircraft */
        double x = out * cos(d) - e * sin(d), z = n * cos(la) + u * sin(la);
        e = out * sin(d) + e * cos(d);
        n = z * cos(l0) - x * sin(l0);
        u = z * sin(l0) + x * cos(l0);
    }
    o->vn = n;
    o->ve = e;
    o->vu = u;
}

typedef struct {
    craft w;
    track t;
    v2_motion m, raw;          /* raw: with the speeds as they were given */
    v2_filter f, fraw;
    unsigned sent, sentraw;    /* corrections: not counting refreshes */
    sim rng;
    double clock, late, rate;  /* s; how late frames arrive at most, s; of the simulator */
    double accel;              /* the largest between two frames, m/s^2 */
} flight;

static void flight_start(flight *f, double a, double b, double lat, double alt, double course, double v, uint64_t seed)
{
    v2_demand d;
    memset(f, 0, sizeof *f);
    f->w.a = a;
    f->w.b = b;
    f->w.lat = lat;
    f->w.lon = 179.9; /* across the date line, some of them */
    f->w.alt = alt;
    f->w.course = course;
    f->w.v = v;
    f->clock = 100.0;
    f->late = 0.010;
    f->rate = 1.0;
    track_init(&f->t);
    sim_init(&f->rng, seed);
    v2_demand_default(V2_TIER_C, 0, &d);
    v2_filter_init(&f->f, NULL);
    v2_filter_init(&f->fraw, NULL);
    v2_filter_set_demand(&f->f, &d);
    v2_filter_set_demand(&f->fraw, &d);
}

static unsigned corrected(v2_filter *f, const v2_motion *m)
{
    v2_motion out;
    unsigned why = v2_filter_step(f, m, &out);
    if (why)
        v2_filter_commit(f, &out);
    return (why & (V2_TRIG_DIVERGE | V2_TRIG_LOOKAHEAD)) != 0;
}

static void flight_hand(flight *f, const oa_own *o, double late)
{
    uint64_t us = (uint64_t)((f->clock + late) * 1e6);
    v2_motion was = f->m;
    T_EQ_INT(track_feed(&f->t, o, us, (uint32_t)(us / 1000u), &f->m), 0);
    f->raw = f->m;
    f->raw.vn = (int32_t)lround(o->vn * 100.0);
    f->raw.ve = (int32_t)lround(o->ve * 100.0);
    f->raw.vu = (int32_t)lround(o->vu * 100.0);
    if (was.t0 != 0 && f->w.turn == 0.0) {
        double a = hypot(hypot(f->m.vn - was.vn, f->m.ve - was.ve), f->m.vu - was.vu) / 100.0 * 30.0;
        f->accel = a > f->accel ? a : f->accel;
    }
    f->sent += corrected(&f->f, &f->m);
    f->sentraw += corrected(&f->fraw, &f->raw);
}

/* How far the place m says for 9 s from now is off the one the aircraft then
 * has, by the clock: along its way there and across, on the map and in height. */
static double ahead(const flight *f, const v2_motion *m)
{
    craft w = f->w;
    v2_pose p;
    double n, e, u;
    craft_fly(&w, 9.0 * f->rate);
    v2_model(m, m->t0 + 9000u, &p);
    offset_m(p.lat * (360.0 / 4294967296.0) - 90.0, 0.0, w.lat, 0.0, &n, &e);
    e = remainder(p.lon * (360.0 / 4294967296.0) - w.lon, 360.0) * M_DEG * cos(w.lat * DEG);
    u = p.alt / 100.0 - w.alt;
    return hypot(hypot(n, e), u);
}

/* Flies on for secs; the worst forecast of its frames, one each second. */
static double flight_go(flight *f, double secs, double *raw)
{
    double worst = 0.0, x;
    unsigned i, n = (unsigned)(secs * 30.0 + 0.5);
    oa_own o;
    if (raw != NULL)
        *raw = 0.0;
    for (i = 0; i < n; i++) {
        craft_fly(&f->w, f->rate / 30.0);
        f->clock += 1.0 / 30.0;
        craft_frame(&f->w, &o);
        if (f->w.turn != 0.0)
            o.yaw_rate = f->w.turn;
        flight_hand(f, &o, sim_uniform(&f->rng) * f->late);
        if (i % 30u != 29u)
            continue;
        x = ahead(f, &f->m);
        worst = x > worst ? x : worst;
        x = ahead(f, &f->raw);
        if (raw != NULL && x > *raw)
            *raw = x;
    }
    return worst;
}

#define WGS84 6378137.0, 6356752.314
#define SPHERE(r) (r), (r)

static void test_speeds(void)
{
    static const struct {
        double a, b, off; /* what the speeds as given are off by at least, in 9 s at 250 kt */
    } EARTHS[] = {{WGS84, 0.8}, {SPHERE(6378145.0), 1.2}, {SPHERE(6371000.0), 0.0}};
    static const double LATS[] = {0.0, 53.42, 70.0}, ALTS[] = {100.0, 10668.0};
    flight f;
    double raw, d, start;
    unsigned e, la, al, c, i;

    T_CASE("adapter: others see an aircraft go where its simulator takes it, whatever earth that has");
    for (e = 0; e < 3; e++)
        for (la = 0; la < 3; la++)
            for (al = 0; al < 2; al++)
                for (c = 0; c < 4; c++) {
                    flight_start(&f, EARTHS[e].a, EARTHS[e].b, LATS[la], ALTS[al], c * 90.0, 128.6, 100u * e + 10u * la + c);
                    d = flight_go(&f, 20.0, &raw);
                    T_ASSERT(d <= raw + 0.3); /* never worse than with the speeds as given */
                    T_ASSERT(f.accel < 0.65); /* and no step in them: 2 cm/s from frame to frame */
                    d = flight_go(&f, 40.0, &raw);
                    T_ASSERT(d < 0.3);
                    T_ASSERT(raw >= EARTHS[e].off);
                    sim_free(&f.rng);
                }

    T_CASE("adapter: an even flight needs no corrections");
    flight_start(&f, WGS84, 53.42, 10668.0, 90.0, 247.0, 7);
    f.late = 0.004; /* the filter itself looks ahead by one frame's error, and so takes more for a drift */
    (void)flight_go(&f, 20.0, NULL);
    f.sent = f.sentraw = 0;
    (void)flight_go(&f, 120.0, NULL);
    T_EQ_INT((int)f.sent, 0);
    T_ASSERT(f.sentraw >= 10u);
    sim_free(&f.rng);

    T_CASE("adapter: a simulator whose axes are turned and tilted, and move");
    for (c = 0; c < 8; c++) {
        flight_start(&f, SPHERE(6378145.0), 53.42, 1000.0, c * 45.0, 128.6, c);
        f.w.axes = 1; /* turned by 1 degree, tilted by 0.7 to the east and 0.7 to the north */
        f.w.axes_lat = 52.72;
        f.w.axes_lon = 178.65;
        (void)flight_go(&f, 20.0, NULL);
        d = flight_go(&f, 40.0, &raw);
        T_ASSERT(d < 0.8 && raw > 15.0);
        f.w.axes_lon = 180.15;
        (void)flight_go(&f, 16.0, NULL);
        d = flight_go(&f, 40.0, &raw);
        T_ASSERT(d < 0.8 && raw > 2.0);
        sim_free(&f.rng);
    }

    T_CASE("adapter: a turn takes the correction along");
    for (e = 0; e < 2; e++) {
        flight_start(&f, EARTHS[e].a, EARTHS[e].b, 53.42, 1000.0, 90.0, 128.6, 3);
        f.w.axes = e == 1;
        f.w.axes_lat = 53.12;
        f.w.axes_lon = 178.9;
        (void)flight_go(&f, 40.0, NULL);
        f.w.turn = -3.0;
        (void)flight_go(&f, 30.0, NULL);
        f.w.turn = 0.0;
        d = flight_go(&f, 15.0, &raw);
        T_ASSERT(d < (e == 0 ? 2.0 : 6.0));
        d = flight_go(&f, 20.0, &raw);
        T_ASSERT(d < 0.5);
        sim_free(&f.rng);
    }

    T_CASE("adapter: a simulator that is too slow, or runs at twice the rate, is shown by the clock");
    for (i = 0; i < 2; i++) {
        flight_start(&f, WGS84, 53.42, 1000.0, 90.0, 128.6, 11 + i);
        (void)flight_go(&f, 30.0, NULL);
        f.rate = i ? 2.0 : 0.9;
        (void)flight_go(&f, 3.0, NULL);
        d = flight_go(&f, 27.0, &raw);
        T_ASSERT(d < 5.0 && raw > 100.0);
        f.rate = 1.0;
        (void)flight_go(&f, 3.0, NULL);
        T_ASSERT(flight_go(&f, 10.0, NULL) < 5.0);
        T_ASSERT(flight_go(&f, 20.0, NULL) < 0.3);
        f.rate = i ? 2.0 : 0.9; /* and lands so: the next flight does not begin with that */
        (void)flight_go(&f, 10.0, NULL);
        {
            oa_own o;
            craft_frame(&f.w, &o);
            o.on_ground = 1;
            o.vu = 0.0;
            f.clock += 1.0 / 30.0;
            flight_hand(&f, &o, 0.010);
            T_ASSERT(f.m.vn == f.raw.vn && f.m.ve == f.raw.ve);
        }
        sim_free(&f.rng);
    }

    T_CASE("adapter: a stutter, a late frame and a pause do not make it swing");
    for (e = 0; e < 3; e += 2)
        for (i = 0; i < 4; i++) {
            oa_own o;
            unsigned k, j;
            flight_start(&f, EARTHS[e].a, EARTHS[e].b, 53.42, 1000.0, 90.0, 128.6, 20 + i);
            (void)flight_go(&f, 30.0, NULL);
            for (k = 0; k < 5; k++) {
                if (i == 0) { /* the simulator stops for 0.3 s */
                    f.clock += 0.3;
                } else if (i == 1) { /* one frame takes 0.28 s to get here, the others behind it are lost */
                    f.clock += 1.0 / 30.0;
                    craft_fly(&f.w, 1.0 / 30.0);
                    craft_frame(&f.w, &o);
                    flight_hand(&f, &o, 0.277);
                    craft_fly(&f.w, 9.0 / 30.0);
                    f.clock += 9.0 / 30.0;
                } else { /* paused for 5 s; one of them says so, the other gives its speeds on */
                    for (j = 0; j < 150; j++) {
                        craft_frame(&f.w, &o);
                        o.paused = i == 2;
                        f.clock += 1.0 / 30.0;
                        flight_hand(&f, &o, sim_uniform(&f.rng) * f.late);
                    }
                    T_ASSERT(abs(f.m.vn) < 100 && abs(f.m.ve) < 100); /* others see it stand */
                }
                f.accel = 0.0;
                start = i == 3 ? 3.0 : 0.0;
                (void)flight_go(&f, start, NULL);
                d = flight_go(&f, 9.0 - start, &raw);
                T_ASSERT(d < (i == 3 ? 2.5 : 0.5));
                if (i < 2)
                    T_ASSERT(f.accel < 0.65);
            }
            sim_free(&f.rng);
        }

    for (i = 0; i < 20; i++) { /* it sticks again and again, not evenly: no speed is right, so none is made up */
        unsigned k;
        if (i == 0) {
            flight_start(&f, WGS84, 53.42, 1000.0, 90.0, 128.6, 30);
            (void)flight_go(&f, 30.0, NULL);
            f.accel = 0.0;
        }
        for (k = 0; k < 3; k++) {
            (void)flight_go(&f, 0.4 + 0.4 * sim_uniform(&f.rng), NULL);
            f.clock += 0.1;
        }
    }
    T_ASSERT(f.accel < 0.65);
    (void)flight_go(&f, 7.0, NULL);
    T_ASSERT(flight_go(&f, 10.0, NULL) < 0.5);
    sim_free(&f.rng);

    T_CASE("adapter: the date line is no jump");
    flight_start(&f, WGS84, 53.42, 1000.0, 90.0, 128.6, 41);
    f.w.lon = 180.0 - 128.6 * 3.0 / (M_DEG * cos(53.42 * DEG)); /* there in 3 s */
    (void)flight_go(&f, 7.0, NULL);
    T_ASSERT(f.m.ve != f.raw.ve); /* 5 s are enough, also with it in between */
    T_ASSERT(flight_go(&f, 10.0, NULL) < 1.5);
    T_ASSERT(flight_go(&f, 10.0, NULL) < 0.3);
    sim_free(&f.rng);

    T_CASE("adapter: moved elsewhere, it begins with the speeds as they are given");
    flight_start(&f, WGS84, 53.42, 1000.0, 90.0, 128.6, 40);
    (void)flight_go(&f, 30.0, NULL);
    T_ASSERT(f.m.ve != f.raw.ve);
    f.w.lat = 1.0;
    (void)flight_go(&f, 0.1, NULL);
    T_EQ_INT(f.m.ve, f.raw.ve);
    sim_free(&f.rng);
}

/* ---- a client that does not take its events ----------------------------------------------------- */

static void take_some(hub *h, promised *pr, unsigned n)
{
    oa_event ev;
    memset(&ev, 0, sizeof ev);
    ev.size = sizeof ev;
    while (n-- > 0 && hub_next(h, SEC, &ev)) {
        promises(pr, &ev);
        ev.size = sizeof ev;
    }
}

static int hub_login_ok(hub *h)
{
    oa_login l;
    int r;
    hub_cmd *c, *next;
    memset(&l, 0, sizeof l);
    l.size = sizeof l;
    l.role = OA_ATC;
    l.callsign = "EIDW_TWR";
    l.password = "pw";
    l.cid = 1;
    r = hub_connect(h, &l);
    for (c = hub_take(h); c != NULL; c = next) {
        next = c->next;
        hub_cmd_free(h, c);
    }
    return r;
}

#define FP 120u

static void test_queue(void)
{
    hub *h = hub_new(NULL, NULL);
    promised pr;
    hub_peer *p[FP];
    uint64_t id[FP];
    sim rng;
    unsigned step, i, gen = 0, serial = 0;
    int up = 0;
    size_t bytes, most = 0;
    char big[400];
    T_CASE("adapter: whenever the client takes events, what it is told is in order and complete");
    memset(&pr, 0, sizeof pr);
    memset(p, 0, sizeof p);
    memset(big, 'x', sizeof big - 1u);
    big[sizeof big - 1u] = '\0';
    cut(pr.own, sizeof pr.own, "EIDW_TWR");
    pr.renames = 1;
    for (i = 0; i < FP; i++)
        id[i] = 1000u + i;
    sim_init(&rng, 5);
    for (step = 0; step < 200000; step++) {
        unsigned what = (unsigned)(sim_rand(&rng) % 1000u), k = (unsigned)(sim_rand(&rng) % FP);
        if (!up) {
            T_EQ_INT(hub_login_ok(h), 0);
            gen++;
            hub_session(h, OA_EV_CONNECTING, 0, 0, "");
            hub_session(h, OA_EV_ONLINE, 0, 1, "");
            up = 1;
        }
        if (what < 2) { /* the session ends */
            hub_end(h, gen, OA_OFF_ERROR, 0, "over");
            memset(p, 0, sizeof p);
            up = 0;
            if (pr.connects - pr.offlines > 40)
                take_some(h, &pr, 1000000);
        } else if (what < 12) { /* the connection comes and goes */
            hub_session(h, OA_EV_RECONNECTING, 0, 1, "lost");
            hub_session(h, OA_EV_ONLINE, OA_ONLINE_AGAIN, 1, "");
        } else if (p[k] == NULL) {
            oa_peer pi;
            memset(&pi, 0, sizeof pi);
            pi.session = id[k]; /* the same person comes back */
            pi.kind = k % 3u ? OA_PILOT : OA_ATC;
            cut(pi.callsign, sizeof pi.callsign, "A");
            pi.callsign[1] = (char)('A' + k / 26u);
            pi.callsign[2] = (char)('A' + k % 26u);
            p[k] = hub_peer_add(h, &pi, pi.session);
        } else if (!p[k]->shown) {
            v2_motion m;
            track_still(LAT0, LON0, &m);
            (void)hub_peer_state(h, p[k], &m, 0, 0);
            hub_peer_show(h, p[k]);
        } else if (what < 300) {
            hub_peer_drop(h, p[k], 1 + (int)(what % 4u));
            p[k] = NULL;
            if (what % 4u != 0)
                id[k] += FP; /* logged off: another session the next time */
        } else if (what < 400) {
            oa_peer pi = p[k]->info;
            pi.callsign[0] = pi.callsign[0] == 'A' ? 'B' : 'A';
            if (what < 350)
                cut(pi.aircraft, sizeof pi.aircraft, what & 1u ? "B738" : "A320");
            hub_peer_update(h, p[k], &pi);
        } else if (what < 700) {
            hub_peer_position(h, p[k]);
        } else {
            oa_msg m = msg(what < 750 ? OA_MSG_ATC_CONFIG : OA_MSG_TEXT, OA_TO_PEER, "", big);
            m.from = p[k]->info.session;
            m.from_name = p[k]->info.callsign;
            hub_message(h, &m, what < 750 ? p[k] : NULL);
        }
        if (what % 100u == 0) /* a client that takes a few, or falls behind for long */
            take_some(h, &pr, step / 20000u % 2u ? 1u : (unsigned)(sim_rand(&rng) % 200u));
        if (step % 64u == 0) {
            size_t n = hub_queued(h, &bytes);
            most = n > most ? n : most;
            T_ASSERT(bytes <= HUB_MSG_BYTES_MAX);
        }
    }
    T_ASSERT(most <= HUB_MSGS_MAX + 64u * (3u * FP + 8u));
    take_some(h, &pr, 1000000);
    T_EQ_INT((int)hub_queued(h, NULL), 0);
    for (i = 0; i < FP; i++) {
        const oa_peer *q = there(&pr, id[i]);
        T_ASSERT((q != NULL) == (p[i] != NULL && p[i]->shown));
        if (q != NULL && p[i] != NULL)
            T_ASSERT(strcmp(q->callsign, p[i]->info.callsign) == 0 && strcmp(q->aircraft, p[i]->info.aircraft) == 0);
    }

    T_CASE("adapter: a client that is behind: messages have the name of the PEER_APPEAR to come");
    if (up)
        hub_end(h, gen, OA_OFF_ERROR, 0, "over");
    take_some(h, &pr, 1000000);
    pr.renames = 0;
    T_EQ_INT(hub_login_ok(h), 0);
    gen++;
    hub_session(h, OA_EV_CONNECTING, 0, 0, "");
    hub_session(h, OA_EV_ONLINE, 0, 1, "");
    up = 1;
    {
        oa_peer pi;
        hub_peer *q;
        oa_msg m = msg(OA_MSG_TEXT, OA_TO_PEER, "", "x");
        memset(&pi, 0, sizeof pi);
        pi.session = 5;
        pi.kind = OA_ATC;
        cut(pi.callsign, sizeof pi.callsign, "OLD");
        m.from = 5;
        m.from_name = "OLD";
        hub_message(h, &m, NULL);
        q = hub_peer_add(h, &pi, 5);
        cut(pi.callsign, sizeof pi.callsign, "NEW");
        hub_peer_update(h, q, &pi);
        hub_peer_show(h, q);
        take_some(h, &pr, 1000000); /* the checker compares */
        T_ASSERT(there(&pr, 5) != NULL);
    }

    T_CASE("adapter: too many messages: the oldest go");
    if (!up) {
        T_EQ_INT(hub_login_ok(h), 0);
        gen++;
        hub_session(h, OA_EV_CONNECTING, 0, 0, "");
        hub_session(h, OA_EV_ONLINE, 0, 1, "");
        take_some(h, &pr, 10);
    }
    for (serial = 1; serial <= HUB_MSGS_MAX + 500u; serial++) {
        oa_msg m = msg(OA_MSG_TEXT, OA_TO_PEER, "", "x");
        m.code = (int32_t)serial;
        hub_message(h, &m, NULL);
    }
    {
        oa_event ev;
        memset(&ev, 0, sizeof ev);
        ev.size = sizeof ev;
        T_EQ_INT(hub_next(h, SEC, &ev), 1);
        T_EQ_INT(ev.msg.code, (int)(HUB_MSGS_MAX + 500u - hub_queued(h, NULL)));
        T_ASSERT(hub_queued(h, NULL) > HUB_MSGS_MAX / 2u);
        take_some(h, &pr, HUB_MSGS_MAX);
    }

    T_CASE("adapter: a client that never takes events cannot log in forever");
    hub_end(h, gen, OA_OFF_ERROR, 0, "over");
    for (i = 0; hub_login_ok(h) == 0 && i < 1000u; i++) {
        gen++;
        hub_session(h, OA_EV_CONNECTING, 0, 0, "");
        hub_end(h, gen, OA_OFF_REFUSED, 0, "no");
    }
    T_ASSERT(i >= 60u && i <= HUB_ENDS_MAX);
    take_some(h, &pr, 1000000);
    T_EQ_INT(pr.connects, pr.offlines);
    T_EQ_INT(hub_login_ok(h), 0);
    sim_free(&rng);
    free(pr.there);
    hub_free(h);
}

/* A flight at a level: the pressure altitude its simulator shows is qnh_ft
 * above the true one, or none if qnh_have is 0. */
static double qnh_ft;
static int qnh_have;

static void level(double t, oa_own *o)
{
    straight(t, o);
    o->have_pressure_alt = qnh_have;
    o->pressure_alt_ft = qnh_have ? o->alt_ft + qnh_ft : 12345.0; /* not to be looked at */
}

/* What t shows of cs above its altitude; 1e9: not there. */
static double shown_pd(const at *t, const char *cs)
{
    oa_peer p;
    oa_pose o;
    if (hub_find(t->hb, cs, &p) != 0 || hub_pose(t->hb, p.session, a_now(t), &o) != 0)
        return 1e9;
    return o.pressure_alt_ft - o.alt_ft;
}

static void test_pressure(void)
{
    ah h;
    at *a, *b, *c;
    const rec *r;
    double last;
    int i;
    T_CASE("adapter: pressure altitude, from the simulator to the others");
    h_init(&h, 150);
    a = a_new(&h, NULL);
    b = a_new(&h, NULL);
    c = a_new(&h, NULL);
    a_pilot(a, "EIN1", 1003);
    a_atc(c, "EIDW_TWR", 1005);
    a_place(c, 4, 118600, LAT0, LON0);
    qnh_have = 0;
    a_fly(a, level, 20);
    h_run(&h, 5 * SEC);
    T_EQ_INT(count(c, 0, OA_EV_PEER_APPEAR, "EIN1"), 1);
    T_ASSERT(shown_pd(c, "EIN1") == 0.0); /* none known: the altitude */
    qnh_have = 1;
    qnh_ft = 359.0;
    h_run(&h, 8 * SEC);
    T_ASSERT(fabs(shown_pd(c, "EIN1") - 359.0) < 0.6);
    a_pilot(b, "BAW1", 1004); /* a newcomer gets it with the aircraft */
    a_fly(b, parked, 20);
    h_run(&h, 3 * SEC);
    r = find(b, 0, OA_EV_PEER_APPEAR, "EIN1", 0);
    T_ASSERT(r != NULL && fabs(r->pose.pressure_alt_ft - r->pose.alt_ft - 359.0) < 0.6);

    T_CASE("adapter: a change of the pressure altitude is eased in");
    qnh_ft = -240.0;
    last = shown_pd(c, "EIN1");
    for (i = 0; i < 100; i++) {
        double d;
        h_run(&h, 100 * MS);
        d = shown_pd(c, "EIN1");
        T_ASSERT(d <= last + 1e-6 && last - d < 599.0 * 0.1 / 4.0 + 1.0);
        last = d;
    }
    T_ASSERT(fabs(last + 240.0) < 0.6);

    T_CASE("adapter: a reconnect does not show the altitude instead");
    for (i = 0; i < 2; i++) {
        int k;
        server_down(&h);
        h_run(&h, 5 * SEC);
        if (i)
            server_forgets(&h);
        server_up(&h);
        for (k = 0; k < 300; k++) {
            h_run(&h, 50 * MS);
            T_ASSERT(fabs(shown_pd(c, "EIN1") + 240.0) < 0.6);
        }
        T_EQ_INT(state_of(a), 2);
        T_EQ_INT(state_of(c), 2);
        T_EQ_INT(count(c, 0, OA_EV_PEER_LEAVE, "EIN1"), 0);
    }

    T_CASE("adapter: nor does it when the server learns the pressure after the position");
    server_down(&h);
    h_run(&h, 5 * SEC);
    server_forgets(&h);
    server_up(&h);
    for (i = 0; i < 300; i++) {
        v2s_sess *x;
        h_run(&h, 50 * MS);
        for (x = h.v->all; x != NULL && i <= 60; x = x->all_next)
            if (x->role == V2_ROLE_PILOT && x->slot != WORLD_NONE)
                world_set_pdelta(h.v->wd, x->slot, i < 60 ? 0 : -240);
        T_ASSERT(fabs(shown_pd(c, "EIN1") + 240.0) < 0.6);
    }

    T_CASE("adapter: the simulator gives none any more, or one that cannot be");
    qnh_have = 0;
    h_run(&h, 9 * SEC);
    T_ASSERT(shown_pd(c, "EIN1") == 0.0);
    qnh_have = 1;
    qnh_ft = 100.0;
    h_run(&h, 9 * SEC);
    T_ASSERT(fabs(shown_pd(c, "EIN1") - 100.0) < 0.6);
    qnh_ft = NAN;
    h_run(&h, 9 * SEC);
    T_ASSERT(shown_pd(c, "EIN1") == 0.0);

    T_CASE("adapter: another login starts without the old one");
    qnh_ft = 500.0;
    h_run(&h, 9 * SEC);
    T_ASSERT(fabs(shown_pd(c, "EIN1") - 500.0) < 0.6);
    hub_disconnect(a->hb);
    qnh_have = 0;
    h_run(&h, 2 * SEC);
    a_pilot(a, "EIN1", 1003);
    h_run(&h, 4 * SEC);
    T_ASSERT(shown_pd(c, "EIN1") == 0.0);
    h_free(&h);
}

/* A low pass over terrain of gr_ft, gr_up feet above it; gr_have 0: the
 * simulator does not say. */
static double gr_ft, gr_up;
static int gr_have;

static void low(double t, oa_own *o)
{
    straight(t, o);
    o->alt_ft = gr_ft + gr_up;
    o->have_ground = gr_have;
    o->ground_alt_ft = gr_have ? gr_ft : 4321.0; /* not to be looked at */
}

/* The terrain t shows below cs; -1e9: none, 1e9: cs is not there. */
static double shown_gr(const at *t, const char *cs)
{
    oa_peer p;
    oa_pose o;
    if (hub_find(t->hb, cs, &p) != 0 || hub_pose(t->hb, p.session, a_now(t), &o) != 0)
        return 1e9;
    T_ASSERT(o.have_ground == 1 || (o.have_ground == 0 && o.ground_alt_ft == 0.0));
    return o.have_ground ? o.ground_alt_ft : -1e9;
}

static void no_ground(double t, oa_own *o)
{
    low(t, o);
    o->ground_alt_ft = NAN;
}

static void test_ground(void)
{
    ah h;
    at *a, *b, *c;
    const rec *r;
    double last;
    int i, k;
    T_CASE("adapter: the terrain below, from the simulator to the others");
    h_init(&h, 151);
    a = a_new(&h, NULL);
    b = a_new(&h, NULL);
    c = a_new(&h, NULL);
    a_pilot(a, "EIN1", 1003);
    a_pilot(b, "BAW1", 1004);
    a_fly(b, parked, 20);
    gr_have = 0;
    gr_ft = 242.0;
    gr_up = 60.0;
    a_fly(a, low, 20);
    h_run(&h, 5 * SEC);
    T_EQ_INT(count(b, 0, OA_EV_PEER_APPEAR, "EIN1"), 1);
    T_ASSERT(shown_gr(b, "EIN1") == -1e9);
    gr_have = 1;
    h_run(&h, 5 * SEC);
    T_ASSERT(fabs(shown_gr(b, "EIN1") - 242.0) < 0.6);
    a_pilot(c, "DLH1", 1005); /* a newcomer gets it with the aircraft */
    a_fly(c, parked, 20);
    h_run(&h, 3 * SEC);
    r = find(c, 0, OA_EV_PEER_APPEAR, "EIN1", 0);
    T_ASSERT(r != NULL && r->pose.have_ground == 1 && fabs(r->pose.ground_alt_ft - 242.0) < 0.6);

    T_CASE("adapter: a change of the terrain is eased in");
    gr_ft = 202.0;
    last = shown_gr(b, "EIN1");
    for (i = 0; i < 150; i++) {
        double d;
        h_run(&h, 33 * MS);
        d = shown_gr(b, "EIN1");
        T_ASSERT(d <= last + 1e-6 && last - d < 40.0 * 0.033 * 1.06 + 0.1);
        last = d;
    }
    T_ASSERT(fabs(last - 202.0) < 0.6);

    T_CASE("adapter: the terrain stays over a reconnect, also to a server of another time");
    h.cfg.net_epoch = 1;
    for (k = 0; k < 3; k++) {
        server_down(&h);
        h_run(&h, 5 * SEC);
        if (k == 1)
            server_forgets(&h);
        h.unix_ms += k == 2 ? 3000 : 0;
        server_up(&h);
        for (i = 0; i < 300; i++) {
            h_run(&h, 50 * MS);
            T_ASSERT(fabs(shown_gr(b, "EIN1") - 202.0) < 0.6);
        }
        T_EQ_INT(state_of(a), 2);
        T_EQ_INT(state_of(b), 2);
    }

    T_CASE("adapter: other terrain after a reconnect is eased in too");
    server_down(&h);
    h_run(&h, 3 * SEC);
    gr_ft = 242.0;
    server_forgets(&h);
    server_up(&h);
    {
        /* One of them hears the old terrain again first, the other does not. */
        const at *who[2];
        double was[2] = {202.0, 202.0};
        who[0] = b;
        who[1] = c;
        for (i = 0; i < 600; i++) {
            h_run(&h, 33 * MS);
            for (k = 0; k < 2; k++) {
                double d = shown_gr(who[k], "EIN1");
                T_ASSERT(d >= was[k] - 1e-6 && d - was[k] < 40.0 * 0.033 * 1.06 + 0.1);
                was[k] = d;
            }
        }
        T_ASSERT(fabs(was[0] - 242.0) < 0.6 && fabs(was[1] - 242.0) < 0.6);
    }

    T_CASE("adapter: it stays when the server learns it after the position");
    server_down(&h);
    h_run(&h, 5 * SEC);
    server_forgets(&h);
    server_up(&h);
    for (i = 0; i < 3000; i++) {
        v2s_sess *x;
        h_run(&h, 5 * MS);
        for (x = h.v->all; x != NULL && i <= 600; x = x->all_next)
            if (x->role == V2_ROLE_PILOT && x->slot != WORLD_NONE) {
                world_slow sl;
                memset(&sl, 0, sizeof sl);
                sl.ground_known = i == 600;
                sl.ground_ft = i == 600 ? 242 : 0;
                world_set_slow(h.v->wd, x->slot, &sl);
            }
        T_ASSERT(fabs(shown_gr(b, "EIN1") - 242.0) < 0.6);
    }

    T_CASE("adapter: a change of the terrain under way when the time of the server differs");
    {
        /* As when an edge hands its clients to the next one: no outage. */
        static const int by[] = {3000, -3000, -610, 610};
        hub_peer *p = hub_first(b->hb);
        const v2c_clock ck = *v2c_clock_of(acore_v2c(b->a));
        v2c_ground g;
        while (p != NULL && strcmp(p->info.callsign, "EIN1") != 0)
            p = p->next;
        T_ASSERT(p != NULL);
        for (i = 0; i < 4 && p != NULL; i++) {
            v2c_clock n = ck;
            n.from_us += by[i] * 1000;
            n.to_us += by[i] * 1000;
            g.from = 200.0 + i;
            g.to = 300.0;
            g.t0 = (uint32_t)((uint64_t)((int64_t)a_now(b) + v2c_clock_at(&ck, a_now(b))) / 1000u) - 400u;
            g.known = 1;
            hub_peer_ground(b->hb, p, &g);
            last = shown_gr(b, "EIN1");
            T_ASSERT(last > 230.0 && last < 250.0);
            hub_clock(b->hb, &n, by[i]);
            T_ASSERT(fabs(shown_gr(b, "EIN1") - last) < 0.2);
            hub_clock(b->hb, &ck, -by[i]);
        }
    }
    h_run(&h, 4 * SEC);

    T_CASE("adapter: no terrain high up, when the simulator gives none, or one that cannot be");
    gr_up = 900.0;
    h_run(&h, 4 * SEC);
    T_ASSERT(shown_gr(b, "EIN1") == -1e9);
    gr_up = 100.0;
    h_run(&h, 4 * SEC);
    T_ASSERT(fabs(shown_gr(b, "EIN1") - 242.0) < 0.6);
    gr_have = 0;
    h_run(&h, 4 * SEC);
    T_ASSERT(shown_gr(b, "EIN1") == -1e9);
    gr_have = 1;
    h_run(&h, 4 * SEC);
    T_ASSERT(fabs(shown_gr(b, "EIN1") - 242.0) < 0.6);
    a_fly(a, no_ground, 20);
    h_run(&h, 4 * SEC);
    T_ASSERT(shown_gr(b, "EIN1") == -1e9);
    h_free(&h);
}

/* ---- the library itself: its thread, real sockets, several callers --------------------------------- */

/* The harness counts its checks without a lock: one thread checks at a time. */
static mutex_t checks;

typedef struct {
    oa *k;
    promised pr;
    mutex_t mu;
    int stop, wakes, state, seen, offlines, texts, lines;
} lib;

static void lib_wake(void *ud)
{
    lib *l = ud;
    mutex_lock(&l->mu);
    l->wakes++;
    mutex_unlock(&l->mu);
}

/* As a client's window would: under a lock its other threads take, too. */
static void lib_log(void *ud, int32_t level, const char *line)
{
    lib *l = ud;
    (void)level;
    mutex_lock(&l->mu);
    l->lines += line[0] != '\0';
    mutex_unlock(&l->mu);
}

static int lib_get(lib *l, const int *v)
{
    int r;
    mutex_lock(&l->mu);
    r = *v;
    mutex_unlock(&l->mu);
    return r;
}

/* The client's own thread: takes the events. */
static void lib_take(void *arg)
{
    lib *l = arg;
    oa_event ev;
    memset(&ev, 0, sizeof ev);
    while (!lib_get(l, &l->stop)) {
        ev.size = sizeof ev;
        while (oa_next(l->k, &ev)) {
            mutex_lock(&checks);
            promises(&l->pr, &ev);
            mutex_unlock(&checks);
            mutex_lock(&l->mu);
            l->state = l->pr.state;
            l->seen += ev.type == OA_EV_PEER_APPEAR;
            l->offlines += ev.type == OA_EV_OFFLINE;
            l->texts += ev.type == OA_EV_MESSAGE && ev.msg.type == OA_MSG_TEXT;
            mutex_unlock(&l->mu);
            ev.size = sizeof ev;
        }
        thread_sleep_ms(5);
    }
}

/* Its simulator's: frames in, poses out, and everything else at once. */
static void lib_draw(void *arg)
{
    lib *l = arg;
    oa_peer p[16];
    oa_pose pose;
    oa_status st;
    oa_own o;
    unsigned i = 0;
    memset(&st, 0, sizeof st);
    while (!lib_get(l, &l->stop)) {
        size_t n = oa_peers(l->k, p, 16), j;
        for (j = 0; j < n && j < 16u; j++) {
            (void)oa_pose_now(l->k, p[j].session, &pose);
            (void)oa_find(l->k, p[j].callsign, &p[j]);
        }
        memset(&o, 0, sizeof o);
        o.size = sizeof o;
        straight(i * 0.002, &o);
        (void)oa_set_own(l->k, &o);
        st.size = sizeof st;
        oa_get_status(l->k, &st);
        if (i++ % 100u == 0) {
            oa_msg m = msg(OA_MSG_TEXT, OA_TO_FREQUENCY, NULL, "on 122.8");
            m.nfreq = 1;
            m.freq_khz[0] = 122800;
            (void)oa_send(l->k, &m);
        }
        thread_sleep_ms(2);
    }
}

static int exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f)
        fclose(f);
    return f != NULL;
}

static void serve(loop *lp, gw *w, long long ms, lib *l, const int *v, int want, int n)
{
    long long until = loop_now_ms() + ms;
    int i, ok = 0;
    while (!ok && loop_now_ms() < until) {
        loop_run_once(lp, gw_timeout_ms(w, 5));
        gw_service(w);
        for (i = 0, ok = v != NULL; ok && i < n; i++)
            ok = lib_get(&l[i], (const int *)((const char *)v + ((const char *)&l[i] - (const char *)&l[0]))) >= want;
    }
    mutex_lock(&checks);
    T_ASSERT(v == NULL || ok);
    mutex_unlock(&checks);
}

/* The library writes and deletes its files on a thread of its own, and a disk
 * that has other work can take its time. */
static void serve_until(loop *lp, gw *w, lib *l, const char *path, int there)
{
    long long until = loop_now_ms() + 20000;
    while (exists(path) != there && loop_now_ms() < until)
        serve(lp, w, 20, l, NULL, 0, 0);
}

static void test_library(void)
{
    static const char dir[] = "build/test-adapter-state";
    static const char res1[] = "build/test-adapter-state/resume-pilot-EIN9.state";
    static const char res2[] = "build/test-adapter-state/resume-atc-EIDW_ATIS.state";
    lib l[2];
    thread_t th[4];
    gw_config wc;
    loop *lp = loop_new();
    gw *w;
    oa_config cfg;
    oa_login lg;
    char err[160];
    int i;
    T_CASE("adapter library: configuration errors have reasons");
    oa_config_init(&cfg);
    cfg.join_link = "openfsd://nonsense";
    T_ASSERT(oa_new(&cfg, err, sizeof err) == NULL && err[0] != '\0');
    T_ASSERT(oa_new(NULL, err, sizeof err) == NULL && err[0] != '\0');
    oa_free(NULL);

    T_CASE("adapter library: the choice of peer to peer is kept in the state directory");
    memset(&wc, 0, sizeof wc);
    wc.listen = "127.0.0.1:0";
    wc.pilots = 3;
    wc.lat = LAT0;
    wc.lon = LON0;
    wc.l = lp;
    w = gw_start(&wc);
    T_ASSERT(w != NULL);
    if (w == NULL)
        return;
    {
        static const char pdir[] = "build/test-adapter-choice";
        char long_code[80];
        astate st;
        oa *k;
        cfg.join_link = gw_link(w);
        cfg.state_dir = pdir;
        cfg.p2p = OA_P2P_GROUP;
        cfg.p2p_group = "wing1";
        k = oa_new(&cfg, err, sizeof err);
        T_ASSERT(k != NULL);
        oa_free(k);
        cfg.p2p = OA_P2P_UNSET; /* what the directory says */
        cfg.p2p_group = NULL;
        k = oa_new(&cfg, err, sizeof err);
        T_ASSERT(k != NULL);
        oa_free(k);
        T_EQ_INT(astate_load(&st, pdir), 0);
        T_EQ_INT(st.p2p, V2_P2P_GROUP);
        T_EQ_STR(st.p2p_group, "wing1");
        memset(long_code, 'x', sizeof long_code - 1u);
        long_code[sizeof long_code - 1u] = '\0';
        cfg.p2p_group = long_code;
        T_ASSERT(oa_new(&cfg, err, sizeof err) == NULL && strcmp(err, T(adapter_setup_peer_to_peer)) == 0);
        cfg.p2p_group = NULL;
        cfg.p2p = 3;
        T_ASSERT(oa_new(&cfg, err, sizeof err) == NULL && strcmp(err, T(adapter_setup_peer_to_peer)) == 0);
        cfg.p2p = OA_P2P_UNSET;
        (void)remove("build/test-adapter-choice/device.key");
        (void)remove("build/test-adapter-choice/link.conf");
        (void)remove(pdir);
    }

    T_CASE("adapter library: two sessions that share a state directory, called from several threads");
    memset(l, 0, sizeof l);
    memset(&lg, 0, sizeof lg);
    lg.size = sizeof lg;
    lg.password = GW_PASSWORD;
    lg.real_name = "Test";
    mutex_init(&checks);
    for (i = 0; i < 2; i++) {
        mutex_init(&l[i].mu);
        mutex_lock(&checks);
        cfg.join_link = gw_link(w);
        cfg.state_dir = dir;
        cfg.client_name = "unit test";
        cfg.position_ms = 100;
        cfg.log = lib_log;
        cfg.log_level = OA_LOG_DEBUG;
        cfg.wake = lib_wake;
        cfg.ud = &l[i];
        l[i].k = oa_new(&cfg, err, sizeof err);
        T_ASSERT(l[i].k != NULL);
        lg.role = i ? OA_ATC : OA_PILOT;
        lg.rating = i ? 5 : 1;
        lg.callsign = i ? "EIDW_ATIS" : "EIN9";
        lg.cid = 2001;
        cut(l[i].pr.own, sizeof l[i].pr.own, lg.callsign);
        if (i) {
            oa_controller c;
            memset(&c, 0, sizeof c);
            c.size = sizeof c;
            c.range_nm = 50;
            c.ncentres = 1;
            c.lat[0] = LAT0;
            c.lon[0] = LON0;
            T_EQ_INT(oa_set_controller(l[i].k, &c), 0);
        }
        T_EQ_INT(oa_connect(l[i].k, &lg), 0);
        T_EQ_INT(thread_start(&th[2 * i], lib_take, &l[i]), 0);
        T_EQ_INT(thread_start(&th[2 * i + 1], lib_draw, &l[i]), 0);
        mutex_unlock(&checks);
    }
    serve(lp, w, 20000, l, &l[0].seen, 3, 2); /* both see all the traffic */
    serve(lp, w, 700, l, NULL, 0, 0);
    serve_until(lp, w, l, res1, 1);
    serve_until(lp, w, l, res2, 1);
    serve_until(lp, w, l, "build/test-adapter-state/device.key", 1);
    mutex_lock(&checks);
    T_ASSERT(exists(res1) && exists(res2) && exists("build/test-adapter-state/device.key"));
    T_ASSERT(lib_get(&l[0], &l[0].wakes) > 0 && lib_get(&l[0], &l[0].lines) > 0);
    mutex_unlock(&checks);
    oa_disconnect(l[0].k);
    serve(lp, w, 20000, l, &l[0].offlines, 1, 1);
    serve(lp, w, 100, l, NULL, 0, 0);
    serve_until(lp, w, l, res1, 0);
    mutex_lock(&checks);
    T_ASSERT(!exists(res1) && exists(res2)); /* each its own */
    T_EQ_INT(lib_get(&l[1], &l[1].offlines), 0);
    mutex_unlock(&checks);
    for (i = 0; i < 2; i++) {
        mutex_lock(&l[i].mu);
        l[i].stop = 1;
        mutex_unlock(&l[i].mu);
    }
    for (i = 0; i < 4; i++)
        thread_join(th[i]);
    for (i = 0; i < 2; i++) {
        oa_free(l[i].k); /* logs off by itself */
        free(l[i].pr.there);
        mutex_destroy(&l[i].mu);
    }
    mutex_destroy(&checks);
    T_ASSERT(!exists(res2));
    log_set_level(LOG_INFO);
    gw_stop(w);
    loop_free(lp);
    (void)remove("build/test-adapter-state/device.key");
    (void)remove("build/test-adapter-state/link.conf");
    (void)remove(dir);
}

static void with_group(at *t)
{
    with_device(t);
    t->cfg.p2p = OA_P2P_GROUP;
    t->cfg.p2p_group = "wing1";
}

static void test_p2p(void)
{
    ah h;
    at *a, *b;
    oa_status st;
    ride r;
    T_CASE("adapter: peer to peer in a group");
    h_init(&h, 13);
    server_down(&h);
    h.cfg.p2p = 1; /* the operator's choice */
    server_up(&h);
    a = a_new(&h, with_group);
    b = a_new(&h, with_group);
    b->measured = 1;
    a_pilot(a, "EIN1", 1003);
    a_pilot(b, "BAW1", 1004);
    a_fly(a, parked, 30);
    a_fly(b, turning, 30);
    h_run(&h, 15 * SEC);
    memset(&st, 0, sizeof st);
    st.size = sizeof st;
    hub_get_status(a->hb, &st);
    T_EQ_INT((int)st.peers_direct, 1);
    r = watch(&h, a, "BAW1", turning, 60, 10.0);
    T_ASSERT(r.back == 0 && r.jumps == 0 && r.worst_err < 12.0);
    h_free(&h);
}

/* ---- callsigns: the table alone -------------------------------------------------------------- */

static void test_alias(void)
{
    aliases t;
    const char *n = NULL;
    char old[ALIAS_NAME_MAX + 1], f[ALIAS_NAME_MAX + 1];
    uint64_t s = 0;
    T_CASE("adapter callsigns: form");
    T_EQ_INT((int)alias_form("BAW123", 2, f), 8);
    T_EQ_STR(f, "BAW123_2");
    T_EQ_INT((int)alias_form("ABCDEFGHIJ", 2, f), 10);
    T_EQ_STR(f, "ABCDEFGH_2");
    T_EQ_INT((int)alias_form("ABCDEFGHIJ", 12, f), 10);
    T_EQ_STR(f, "ABCDEFG_12");
    T_EQ_INT((int)alias_form("BAW123", 1, f), 0);

    T_CASE("adapter callsigns: bind and duplicates");
    alias_init(&t, 60000u, 600000u);
    alias_set_own(&t, "DLH1", 0x100);
    T_EQ_INT(alias_bind(&t, 0x200, slice_cstr("BAW123"), 1, 1000, &n, old), LA_NEW);
    T_EQ_STR(n, "BAW123");
    T_EQ_INT(alias_bind(&t, 0x300, slice_cstr("BAW123"), 1, 1000, &n, old), LA_NEW);
    T_EQ_STR(n, "BAW123_2");
    /* the own callsign is never given to someone else */
    T_EQ_INT(alias_bind(&t, 0x400, slice_cstr("DLH1"), 1, 1000, &n, old), LA_NEW);
    T_EQ_STR(n, "DLH1_2");
    T_EQ_INT(alias_bind(&t, 0x200, slice_cstr("BAW123"), 1, 2000, &n, old), LA_SAME);
    T_EQ_INT(alias_session(&t, slice_cstr("BAW123_2"), &s), 0);
    T_EQ_INT((int)s, 0x300);
    T_EQ_INT(alias_session(&t, slice_cstr("DLH1"), &s), 0);
    T_EQ_INT((int)s, 0x100);
    T_EQ_INT(alias_session(&t, slice_cstr("NOPE"), &s), -1);

    T_CASE("adapter callsigns: stable while away, held before reuse");
    alias_unbind(&t, 0x200, 3000);
    /* a newcomer with the label cannot take BAW123 within the hold time */
    T_EQ_INT(alias_bind(&t, 0x500, slice_cstr("BAW123"), 1, 4000, &n, old), LA_NEW);
    T_EQ_STR(n, "BAW123_3");
    /* the one who left comes back: same name */
    T_EQ_INT(alias_bind(&t, 0x200, slice_cstr("BAW123"), 1, 5000, &n, old), LA_NEW);
    T_EQ_STR(n, "BAW123");
    alias_unbind(&t, 0x200, 6000);
    /* after the hold time a newcomer may take it; the old one gets another */
    T_EQ_INT(alias_bind(&t, 0x600, slice_cstr("BAW123"), 1, 6000 + 60000, &n, old), LA_NEW);
    T_EQ_STR(n, "BAW123");
    T_EQ_INT(alias_bind(&t, 0x200, slice_cstr("BAW123"), 1, 6000 + 61000, &n, old), LA_NEW);
    T_EQ_STR(n, "BAW123_4");

    T_CASE("adapter callsigns: rename");
    T_EQ_INT(alias_bind(&t, 0x300, slice_cstr("EZY9"), 1, 70000, &n, old), LA_RENAMED);
    T_EQ_STR(n, "EZY9");
    T_EQ_STR(old, "BAW123_2");
    /* the old name is held for a while: not given to someone else at once */
    T_EQ_INT(alias_bind(&t, 0x700, slice_cstr("BAW123"), 1, 70001, &n, old), LA_NEW);
    T_ASSERT(strcmp(n, "BAW123_2") != 0);

    T_CASE("adapter callsigns: strangers and expiry");
    n = alias_stranger(&t, 0xABCDEF1234ull, 80000);
    T_ASSERT(n != NULL);
    T_EQ_STR(n, "UNKNOWN");
    T_EQ_STR(alias_stranger(&t, 0xABCDEF1235ull, 80000), "UNKNOWN_2");
    T_ASSERT(v2_label_valid(slice_cstr(n)));
    T_EQ_STR(alias_learn(&t, 0xABCDEF1234ull, slice_cstr("OTHER"), 1, 80000), "OTHER");
    alias_expire(&t, 80000 + 600000);
    T_ASSERT(alias_name(&t, 0xABCDEF1234ull) == NULL);
    T_ASSERT(alias_name(&t, 0x300) != NULL); /* in view: never expires */
    alias_free(&t);
}

/* ---- the state directory -------------------------------------------------------------------- */

static void test_state(void)
{
    astate s, r;
    uint8_t k1[64], k2[64];
    char dir[128];
    T_CASE("adapter state: the choice, the keys that are registered, the device key");
    snprintf(dir, sizeof dir, "build/test-adapter-astate");
    (void)remove("build/test-adapter-astate/link.conf");
    (void)remove("build/test-adapter-astate/device.key");
    T_EQ_INT(astate_load(&s, dir), 0);
    T_EQ_INT(s.p2p, ASTATE_P2P_UNSET);
    T_EQ_INT(astate_device_registered(&s, "net", 1000), 0);
    s.p2p = V2_P2P_GROUP;
    T_EQ_INT(astate_set_device(&s, "net", 1000, 1), 0);
    T_EQ_INT(astate_set_device(&s, "net", 1001, 1), 0);
    T_EQ_INT(astate_set_device(&s, "net", 1001, 0), 0);
    T_EQ_INT(astate_save(&s), 0);
    T_EQ_INT(astate_load(&r, dir), 0);
    T_EQ_INT(r.p2p, V2_P2P_GROUP);
    T_EQ_INT(astate_device_registered(&r, "net", 1000), 1);
    T_EQ_INT(astate_device_registered(&r, "net", 1001), 0);
    T_EQ_INT(astate_device_registered(&r, "other", 1000), 0);
    T_EQ_INT(astate_device_key(&r, k1), 0);
    T_EQ_INT(astate_device_key(&r, k2), 0);
    T_ASSERT(memcmp(k1, k2, 64) == 0);
    T_EQ_INT(astate_p2p_parse("nearby"), V2_P2P_NEARBY);
    T_EQ_INT(astate_p2p_parse("on"), -1);
    (void)remove("build/test-adapter-astate/link.conf");
    (void)remove("build/test-adapter-astate/device.key");
    (void)remove(dir);
}

static void test_resume_file(void)
{
    astate_resume x, y;
    char text[ASTATE_RESUME_MAX], back[ASTATE_RESUME_MAX];
    const char *path = "build/test-adapter-resume.state";
    size_t i, n = 0;
    int len;
    T_CASE("adapter state: the saved session, written and read");
    memset(&x, 0, sizeof x);
    for (i = 0; i < 40; i++)
        x.r.token[i] = (uint8_t)(i * 7u + 1u);
    x.r.len = 40;
    x.r.server.addr = sim_addr4(10, 0, 0, 1, 6810);
    for (i = 0; i < 32; i++)
        x.r.server.pub[i] = (uint8_t)(255u - i);
    x.r.session = 0x0001abcdef123456ull;
    x.r.cid = 1003;
    x.r.role = V2_ROLE_PILOT;
    memcpy(x.r.label, "DLH1", 5);
    x.r.expires = 1800000120;
    x.r.seq = 65535;
    for (i = 0; i < 16; i++)
        x.salt[i] = (uint8_t)i;
    astate_resume_check(x.salt, "pw", 2, x.check);
    len = astate_resume_format(&x, text, sizeof text);
    T_ASSERT(len > 0);
    T_ASSERT(strstr(text, "openfsd-resume-v1\n") != NULL);
    T_ASSERT(strstr(text, "\nsession 0001abcdef123456\n") != NULL);
    T_ASSERT(strstr(text, "pw") == NULL);
    T_EQ_INT(astate_resume_parse(text, (size_t)len, &y), 0);
    T_ASSERT(memcmp(&x, &y, sizeof x) == 0);
    T_CASE("adapter state: a saved session with something missing is refused");
    T_EQ_INT(astate_resume_parse("openfsd-resume-v2\n", 18, &y), -1);
    {
        /* each field missing in turn */
        static const char *const keys[] = {"server ", "session ", "cid ", "role ", "label ", "expires ", "seq ",
                                           "check ", "token "};
        for (i = 0; i < sizeof keys / sizeof keys[0]; i++) {
            char cut[ASTATE_RESUME_MAX];
            const char *key = strstr(text, keys[i]), *nl = strchr(key, '\n');
            size_t a = (size_t)(key - text);
            memcpy(cut, text, a);
            memcpy(cut + a, nl + 1, strlen(nl + 1) + 1u);
            T_EQ_INT(astate_resume_parse(cut, strlen(cut), &y), -1);
        }
    }
    T_CASE("adapter state: the file is the user's alone, replaced, wiped and deleted");
    (void)keys_private_remove(path);
    T_EQ_INT(keys_private_read(path, back, sizeof back, &n), 1);
    T_EQ_INT(keys_private_write(path, text, (size_t)len), 0);
    T_EQ_INT(keys_private_write(path, text, (size_t)len), 0); /* replaces */
    T_EQ_INT(keys_private_read(path, back, sizeof back, &n), 0);
    T_EQ_INT((int)n, len);
    T_ASSERT(memcmp(back, text, n) == 0);
#ifndef _WIN32
    {
        struct stat st;
        T_EQ_INT(stat(path, &st), 0);
        T_EQ_INT((int)(st.st_mode & 0777), 0600);
        /* group or others able to read it: refused */
        T_EQ_INT(chmod(path, 0644), 0);
        T_EQ_INT(keys_private_read(path, back, sizeof back, &n), -1);
        T_EQ_INT(chmod(path, 0600), 0);
    }
#endif
    T_EQ_INT(keys_private_remove(path), 0);
    T_EQ_INT(keys_private_read(path, back, sizeof back, &n), 1);
    T_EQ_INT(keys_private_remove(path), 0); /* none: not an error */

    T_CASE("adapter state: a saved session that has expired or cannot be read is none");
    T_EQ_INT(astate_resume_read(path, 0, &y), 0); /* none */
    astate_resume_put(path, text, (size_t)len);
    T_EQ_INT(astate_resume_read(path, x.r.expires - 1, &y), 1);
    T_ASSERT(memcmp(&x, &y, sizeof x) == 0);
#ifndef _WIN32
    {
        struct stat st;
        T_EQ_INT(stat(path, &st), 0);
        T_EQ_INT((int)(st.st_mode & 0777), 0600);
    }
#endif
    T_EQ_INT(astate_resume_read(path, x.r.expires, &y), -1);
    T_EQ_INT(astate_resume_valid(text, (size_t)len, x.r.expires - 1, &y), 1);
    T_EQ_INT(astate_resume_valid(text, (size_t)len, x.r.expires, &y), -1);
    T_EQ_INT(keys_private_write(path, "openfsd-resume-v1\ngarbage\n", 26), 0);
    T_EQ_INT(astate_resume_read(path, 0, &y), -1);
    T_EQ_INT(keys_private_write_cached(path, "", 0), 0); /* what a power cut may leave */
    T_EQ_INT(astate_resume_read(path, 0, &y), -1);
    astate_resume_put(path, "", 0); /* a logoff */
    T_EQ_INT(keys_private_read(path, back, sizeof back, &n), 1);
}

/* ---- file work on its own threads ----------------------------------------------------------- */

typedef struct {
    mutex_t mu;
    int hold, begun, ran, dropped, told;
    char done[64];               /* what was saved, in order */
} filed;
static filed fw;

static int fw_get(const int *v)
{
    int r;
    mutex_lock(&fw.mu);
    r = *v;
    mutex_unlock(&fw.mu);
    return r;
}

static void fw_hold(int on)
{
    mutex_lock(&fw.mu);
    fw.hold = on;
    mutex_unlock(&fw.mu);
}

static void fw_wait(void)
{
    while (fw_get(&fw.hold))
        thread_sleep_ms(1);
}

static void fw_at(void *ud, const char *key)
{
    (void)ud;
    if (key == NULL)
        return;
    mutex_lock(&fw.mu);
    fw.begun++;
    mutex_unlock(&fw.mu);
    fw_wait();
}

/* The save number n is being made: a later one no longer replaces it. */
static int fw_begun(int n)
{
    int i;
    for (i = 0; i < 5000 && fw_get(&fw.begun) < n; i++)
        thread_sleep_ms(1);
    return fw_get(&fw.begun) == n;
}

static void fw_save(const char *key, const void *data, size_t n)
{
    size_t pos;
    mutex_lock(&fw.mu);
    pos = strlen(fw.done);
    (void)snprintf(fw.done + pos, sizeof fw.done - pos, "%s=%.*s ", key, (int)n, (const char *)data);
    mutex_unlock(&fw.mu);
}

typedef struct { int in, out, wait; } fw_job;
static void fw_run(void *what)
{
    fw_job *j = what;
    if (j->wait)
        fw_wait();
    j->out = j->in * 2;
    mutex_lock(&fw.mu);
    fw.ran++;
    mutex_unlock(&fw.mu);
}
static void fw_drop(void *what)
{
    (void)what;
    mutex_lock(&fw.mu);
    fw.dropped++;
    mutex_unlock(&fw.mu);
}
static void fw_told(void *ud)
{
    (void)ud;
    mutex_lock(&fw.mu);
    fw.told++;
    mutex_unlock(&fw.mu);
}

static void test_files(void)
{
    static const files_kind kind = {sizeof(fw_job), fw_run, fw_drop};
    fw_job j = {21, 0, 0}, *back = NULL;
    files_ask *q, *q2;
    char got[8];
    size_t n = 0;
    long long t;
    int i;
    memset(&fw, 0, sizeof fw);
    mutex_init(&fw.mu);
    files_set_test(fw_at, NULL);
    files_use();
    T_CASE("adapter files: only the newest of each is saved");
    fw.hold = 1;
    files_put("a", fw_save, "1", 1);
    T_ASSERT(fw_begun(1));
    files_put("a", fw_save, "2", 1);
    files_put("b", fw_save, "x", 1);
    files_put("a", fw_save, "3", 1);
    T_ASSERT(files_waiting("a", got, sizeof got, &n) && n == 1 && got[0] == '3');
    T_ASSERT(files_waiting("b", got, sizeof got, &n) && n == 1 && got[0] == 'x');
    T_ASSERT(!files_waiting("c", got, sizeof got, &n));
    T_CASE("adapter files: a question does not wait for a save");
    q = files_ask_new(&kind, &j, fw_told, NULL);
    T_ASSERT(q != NULL);
    for (i = 0; i < 2000 && (back = files_ask_done(q)) == NULL; i++)
        thread_sleep_ms(1);
    T_ASSERT(back != NULL && back->out == 42);
    T_EQ_INT(fw_get(&fw.told), 1);
    files_ask_free(q);
    T_EQ_INT(fw_get(&fw.dropped), 1);
    T_CASE("adapter files: questions that nobody waits for any more");
    j.wait = 1;
    q = files_ask_new(&kind, &j, fw_told, NULL);
    q2 = files_ask_new(&kind, &j, fw_told, NULL);
    T_ASSERT(q != NULL && q2 != NULL && files_ask_done(q) == NULL);
    thread_sleep_ms(20);
    files_ask_free(q2); /* not begun */
    files_ask_free(q);  /* in the middle of it */
    files_ask_free(NULL);
    fw_hold(0);
    T_ASSERT(files_settle(5000));
    T_EQ_STR(fw.done, "a=1 b=x a=3 ");
    T_ASSERT(!files_waiting("a", got, sizeof got, &n));
    T_EQ_INT(fw.ran, 2);
    T_EQ_INT(fw.dropped, 3);
    T_EQ_INT(fw.told, 1);

    T_CASE("adapter files: the end writes what is left");
    files_put("a", fw_save, "4", 1);
    files_release();
    T_EQ_STR(fw.done, "a=1 b=x a=3 a=4 ");
    T_CASE("adapter files: the end does not wait for ever, and what is late is still done, in order");
    files_use();
    fw_hold(1);
    files_put("a", fw_save, "5", 1);
    T_ASSERT(fw_begun(5));
    files_put("b", fw_save, "y", 1);
    t = loop_now_us();
    files_release();
    t = loop_now_us() - t;
    T_ASSERT(t > 900 * 1000 && t < 2000 * 1000);
    files_use(); /* a new adapter: its save comes after the late ones */
    files_put("a", fw_save, "6", 1);
    fw_hold(0);
    files_release();
    T_EQ_STR(fw.done + 16, "a=5 b=y a=6 ");
    files_set_test(NULL, NULL);
    mutex_destroy(&fw.mu);
}

/* ---- adapters of other builds ("ABI" in adapter.h) ------------------------------------------- */

static int all_zero(const void *p, size_t n)
{
    const unsigned char *c = p;
    while (n > 0 && c[n - 1u] == 0)
        n--;
    return n == 0;
}

/* A caller's struct of n bytes, all of them set: the address sanitizer sees any other byte that is
 * read or written. */
static void *theirs_of(size_t n)
{
    void *p = malloc(n);
    if (p == NULL)
        exit(1);
    memset(p, 0xa5, n);
    return p;
}

/* ---- the sweatbox ------------------------------------------------------------------------- */

/* What a window for it sees of a server that has none. test_adapter_sweatbox.c has the rest. */
static void test_no_sweatbox(void)
{
    ah h;
    at *a, *b;
    oa_sbx_status st;
    const rec *r;
    size_t mark;
    T_CASE("adapter sweatbox: a server without one");
    h_init(&h, 31);
    a = a_new(&h, NULL);
    b = a_new(&h, NULL);
    hub_sbx_enable(a->hb, 1);
    a->pr.sweatbox = 1;
    a_atc(a, "EIDW_I", 1000);
    a_atc(b, "EIDW_TWR", 1005);
    a_place(a, 4, 136975, LAT0, LON0);
    a_place(b, 4, 136975, LAT0, LON0);
    h_run(&h, 5 * SEC);
    memset(&st, 0, sizeof st);
    st.size = sizeof st;
    hub_sbx_status(a->hb, &st);
    T_EQ_INT(st.state, OA_SBX_UNSUPPORTED);
    T_EQ_INT(count(a, 0, OA_EV_SWEATBOX, NULL), 1);
    T_EQ_INT(count(b, 0, OA_EV_SWEATBOX, NULL), 0); /* did not ask */
    hub_sbx_status(b->hb, &st);
    T_EQ_INT(st.state, OA_SBX_UNKNOWN);
    T_EQ_INT(hub_sbx_command(a->hb, 0, "who"), 0);

    T_CASE("adapter: a command typed as text arrives as it is");
    mark = b->nev;
    {
        oa_msg m = msg(OA_MSG_TEXT, OA_TO_FREQUENCY, NULL, "EIN123, taxi b h; hs 28L");
        m.nfreq = 1;
        m.freq_khz[0] = 136975;
        T_EQ_INT(hub_send(a->hb, &m), 0);
        T_EQ_INT(a_text(a, "EIDW_TWR", "taxi  b h"), 0);
    }
    h_run(&h, 1 * SEC);
    r = find_msg(b, mark, OA_MSG_TEXT, "EIDW_I");
    T_ASSERT(r != NULL && strcmp(r->mtext, "EIN123, taxi b h; hs 28L") == 0 && r->freq == 136975);
    T_EQ_INT(count_msg(b, mark, OA_MSG_TEXT, "taxi  b h"), 1);
    T_EQ_INT(rejected(&h), 0);
    h_free(&h);
}

/* What a window does to a command: it waits for its end, as the library tells it. */
static int sbx_end(at *t, uint32_t cmd, unsigned s)
{
    oa_sbx_progress p;
    unsigned i;
    memset(&p, 0, sizeof p);
    p.size = sizeof p;
    for (i = 0; i <= 10u * s; i++) {
        hub_sbx_progress(t->hb, cmd, &p);
        if (p.state != OA_SBX_P_RUNNING)
            break;
        h_run(t->h, 100 * MS);
    }
    return p.state;
}

static int sbx_do(at *t, uint64_t aircraft, const char *cmd)
{
    uint32_t n = hub_sbx_command(t->hb, aircraft, cmd);
    T_ASSERT(n != 0);
    return sbx_end(t, n, 10);
}

/* Is there a line with this text, of this kind (-1: any)? */
static int sbx_said(at *t, int kind, const char *text)
{
    oa_sbx_line l[8];
    uint64_t after = 0;
    size_t n, i;
    while ((n = hub_sbx_lines(t->hb, after, l, sizeof l[0], 8)) > 0)
        for (i = 0; i < n; after = l[i++].seq)
            if ((kind < 0 || l[i].kind == kind) && strstr(l[i].text, text) != NULL)
                return 1;
    return 0;
}

static oa_sbx_aircraft *sbx_find(at *t, oa_sbx_aircraft *ac, size_t cap, size_t *n, const char *cs)
{
    size_t i;
    *n = hub_sbx_aircraft(t->hb, ac, sizeof *ac, cap);
    for (i = 0; i < *n; i++)
        if (strcmp(ac[i].callsign, cs) == 0)
            return &ac[i];
    return NULL;
}

/* An instructor in a controller client, with the window and with text, and a student in another one: against
 * the server's sweatbox as it is. */
static void test_sweatbox(void)
{
    static oa_sbx_aircraft ac[32];
    static char got[OA_SBX_FILE_MAX];
    ah h;
    at *a, *b;
    oa_sbx_status st;
    oa_sbx_session se[4];
    oa_sbx_file f[8];
    oa_sbx_aircraft *one;
    oa_peer peer;
    oa_msg m;
    uint32_t cmd;
    uint64_t id = 0;
    size_t n = 0, nac = 0, mark, len = 0, got_len = 0;
    int pressed = 0;
    char *file;
    T_CASE("adapter sweatbox: a server's own, switched on by an administrator");
    h_init(&h, 32);
    server_down(&h);
    h.cfg.sweatbox = V2SRV_SBX_AUTO;
    server_up(&h);
    a = a_new(&h, NULL);
    b = a_new(&h, NULL);
    hub_sbx_enable(a->hb, 1);
    hub_sbx_enable(b->hb, 1);
    a->pr.sweatbox = b->pr.sweatbox = 1;
    a_atc(a, "EIDW_I", 1000);
    a_atc(b, "EIDW_TWR", 1005);
    a_place(a, 4, 136975, LAT0, LON0);
    a_place(b, 4, 118600, LAT0, LON0);
    h_run(&h, 5 * SEC);
    memset(&st, 0, sizeof st);
    st.size = sizeof st;
    hub_sbx_status(a->hb, &st);
    T_EQ_INT(st.state, OA_SBX_OFF);
    T_EQ_INT(st.may_admin, 1);
    T_EQ_INT(sbx_do(a, 0, "sweatbox on"), OA_SBX_P_DONE);
    h_run(&h, 1 * SEC);
    hub_sbx_status(a->hb, &st);
    T_ASSERT(st.state == OA_SBX_READY && st.may_operate);
    hub_sbx_status(b->hb, &st);
    T_EQ_INT(st.state, OA_SBX_FORBIDDEN); /* rated 5 */

    T_CASE("adapter sweatbox: files go there, and come back in the server's format");
    file = t_read_file("tests/fixtures/sweatbox/EIDW.apt", &len);
    T_ASSERT(file != NULL && len > 0);
    cmd = hub_sbx_upload(a->hb, OA_SBX_AIRPORT, "EIDW", file, len);
    free(file);
    T_EQ_INT(sbx_end(a, cmd, 30), OA_SBX_P_DONE);
    file = t_read_file("tests/fixtures/sweatbox/EIDW.air", &len);
    T_ASSERT(file != NULL && len > 0);
    cmd = hub_sbx_upload(a->hb, OA_SBX_SCENARIO, "EIDW morning", file, len);
    free(file);
    T_EQ_INT(sbx_end(a, cmd, 30), OA_SBX_P_DONE);
    cmd = hub_sbx_upload(a->hb, OA_SBX_AIRPORT, "Nonsense", "no airport\n", 11);
    T_EQ_INT(sbx_end(a, cmd, 30), OA_SBX_P_REFUSED);
    h_run(&h, 1 * SEC);
    T_EQ_INT((int)hub_sbx_files(a->hb, f, sizeof f[0], 8), 2);
    cmd = hub_sbx_download(a->hb, OA_SBX_AIRPORT, "EIDW");
    T_EQ_INT(sbx_end(a, cmd, 30), OA_SBX_P_DONE);
    T_EQ_INT(hub_sbx_take(a->hb, cmd, got, sizeof got, &got_len), 1);
    T_ASSERT(got_len > 0 && got[0] == '{');

    T_CASE("adapter sweatbox: a scenario brings its aircraft, the same ones as the traffic");
    T_EQ_INT(sbx_do(a, 0, "airport EIDW"), OA_SBX_P_DONE);
    T_EQ_INT(sbx_do(a, 0, "scenario EIDW morning"), OA_SBX_P_DONE);
    h_run(&h, 3 * SEC);
    T_EQ_INT((int)hub_sbx_sessions(a->hb, se, sizeof se[0], 4), 1);
    T_ASSERT(se[0].paused && se[0].mine && se[0].freq_khz == 136975);
    T_EQ_STR(se[0].icao, "EIDW");
    one = sbx_find(a, ac, 32, &nac, "EIN123");
    T_ASSERT(one != NULL && nac >= 2);
    if (one == NULL)
        goto done;
    id = one->session;
    T_EQ_INT(one->st, OA_SBX_ST_PARKED);
    T_ASSERT(hub_find(a->hb, "EIN123", &peer) == 0 && peer.session == id);
    T_ASSERT(hub_find(b->hb, "EIN123", &peer) == 0 && peer.session == id); /* the student has them, too */
    T_EQ_INT((int)hub_sbx_aircraft(b->hb, ac, sizeof ac[0], 32), 0);        /* but no list of them */

    T_EQ_INT(sbx_do(a, 0, "un"), OA_SBX_P_DONE);

    T_CASE("adapter sweatbox: a command from the client's own chat, on the frequency");
    mark = a->nev;
    m = msg(OA_MSG_TEXT, OA_TO_FREQUENCY, NULL, "EIN123, sq 3401");
    m.nfreq = 1;
    m.freq_khz[0] = 136975;
    T_EQ_INT(hub_send(a->hb, &m), 0);
    h_run(&h, 3 * SEC);
    one = sbx_find(a, ac, 32, &nac, "EIN123");
    T_ASSERT(one != NULL && one->squawk == 3401);
    T_ASSERT(find_msg(a, mark, OA_MSG_TEXT, "EIN123") != NULL); /* and it answers there */

    T_CASE("adapter sweatbox: in a private message to an aircraft, and to the desk");
    mark = a->nev;
    T_EQ_INT(a_text(a, "EIN123", "sq 3402"), 0);
    h_run(&h, 3 * SEC);
    one = sbx_find(a, ac, 32, &nac, "EIN123");
    T_ASSERT(one != NULL && one->squawk == 3402);
    T_ASSERT(find_msg(a, mark, OA_MSG_TEXT, "EIN123") != NULL);
    mark = a->nev;
    T_EQ_INT(a_text(a, "SWEATBOX", "EIN123, sq 3403"), 0);
    T_EQ_INT(a_text(a, "SWEATBOX", "help taxi"), 0);
    h_run(&h, 3 * SEC);
    one = sbx_find(a, ac, 32, &nac, "EIN123");
    T_ASSERT(one != NULL && one->squawk == 3403);
    T_ASSERT(find_msg(a, mark, OA_MSG_TEXT, "SWEATBOX") != NULL);
    T_EQ_INT(a_text(b, "EIN123", "sq 7000"), 0); /* a student's is only read */
    h_run(&h, 3 * SEC);
    one = sbx_find(a, ac, 32, &nac, "EIN123");
    T_ASSERT(one != NULL && one->squawk == 3403);
    T_ASSERT(sbx_said(a, OA_SBX_L_NOTICE, "sq 7000"));

    T_CASE("adapter sweatbox: the window's line, its answers and a refusal");
    T_EQ_INT(sbx_do(a, id, "sq 3404"), OA_SBX_P_DONE);
    h_run(&h, 1 * SEC);
    one = sbx_find(a, ac, 32, &nac, "EIN123");
    T_ASSERT(one != NULL && one->squawk == 3404);
    T_EQ_INT(sbx_do(a, id, "qwertz"), OA_SBX_P_REFUSED);
    T_ASSERT(sbx_said(a, OA_SBX_L_ERROR, "qwertz"));

    T_CASE("adapter sweatbox: saved, an aircraft goes, and it is all there again");
    T_EQ_INT(sbx_do(a, 0, "save Runner"), OA_SBX_P_DONE);
    T_EQ_INT(sbx_do(a, id, "del"), OA_SBX_P_DONE);
    h_run(&h, 1 * SEC);
    T_ASSERT(sbx_find(a, ac, 32, &n, "EIN123") == NULL);
    T_ASSERT(hub_find(b->hb, "EIN123", &peer) != 0);
    T_EQ_INT(sbx_do(a, 0, "resume Runner"), OA_SBX_P_DONE);
    h_run(&h, 3 * SEC);
    one = sbx_find(a, ac, 32, &n, "EIN123");
    T_ASSERT(one != NULL && one->squawk == 3404);
    T_ASSERT(hub_find(b->hb, "EIN123", &peer) == 0);

    T_CASE("adapter sweatbox: the server takes every button that is offered");
    T_EQ_INT(sbx_do(a, 0, "un"), OA_SBX_P_DONE);
    T_EQ_INT(sbx_do(a, 0, "skip 200"), OA_SBX_P_DONE); /* the arrivals are in the air */
    for (n = 0; n < hub_sbx_aircraft(a->hb, ac, sizeof ac[0], 32); n++) {
        size_t k, nbtn;
        for (k = 0; k < 12; k++) { /* each may change what is offered next */
            oa_sbx_action btn[12];
            uint64_t who;
            h_run(&h, 1 * SEC);
            if (n >= hub_sbx_aircraft(a->hb, ac, sizeof ac[0], 32))
                break;
            nbtn = oa_sweatbox_actions(&ac[n], sizeof ac[n], btn, sizeof btn[0], 12);
            who = ac[n].session;
            T_ASSERT(nbtn > 0);
            if (k >= nbtn)
                break;
            if (btn[k].more || btn[k].danger)
                continue;
            pressed++;
            if (sbx_do(a, who, btn[k].line) != OA_SBX_P_DONE)
                t_fail(__FILE__, __LINE__, "%s, %s: \"%s\" (%s) was refused", ac[n].callsign, ac[n].status, btn[k].label, btn[k].line);
        }
    }
    T_ASSERT(pressed >= 6); /* on the ground and in the air */

    T_CASE("adapter sweatbox: closed, and switched off");
    T_EQ_INT(sbx_do(a, 0, "close"), OA_SBX_P_DONE);
    h_run(&h, 1 * SEC);
    T_EQ_INT((int)hub_sbx_aircraft(a->hb, ac, sizeof ac[0], 32), 0);
    T_EQ_INT((int)hub_sbx_sessions(a->hb, se, sizeof se[0], 4), 1); /* the one from before the resume */
    T_EQ_INT(sbx_do(a, 0, "join 1"), OA_SBX_P_DONE);
    T_EQ_INT(sbx_do(a, 0, "close"), OA_SBX_P_DONE);
    h_run(&h, 1 * SEC);
    T_EQ_INT((int)hub_sbx_sessions(a->hb, se, sizeof se[0], 4), 0);
    T_ASSERT(hub_find(b->hb, "EIN123", &peer) != 0);
    T_EQ_INT(sbx_do(a, 0, "sweatbox off"), OA_SBX_P_DONE);
    h_run(&h, 1 * SEC);
    hub_sbx_status(a->hb, &st);
    T_EQ_INT(st.state, OA_SBX_OFF);
    hub_sbx_status(b->hb, &st);
    T_ASSERT(st.state == OA_SBX_OFF && !st.may_admin);
done:
    T_EQ_INT(rejected(&h), 0);
    h_free(&h);
}

/* The words of the adapter library and of what the server writes: the language
 * chosen in openfsd's client, then the account's, then the computer's. */
static void test_language(void)
{
    const text_lang was = text_lang_now, other = TEXT_LANGS - 1;
    const char *tag = text_langs[other].tag;
    static ah h;
    at *a, *chosen, *silent;
    const rec *e;
    T_CASE("adapter: the language of the account, unless the user chose another");
    h_init(&h, 5);
    text_lang_set(TEXT_ENGLISH);
    chosen = a_new(&h, chose_english);
    a_pilot(chosen, "EIN2", 1009);
    silent = a_new(&h, NULL); /* an adapter that says none keeps what it has */
    a_pilot(silent, "EIN3", 1009);
    h_run(&h, 3 * SEC);
    T_EQ_INT(state_of(chosen), 2);
    T_EQ_INT(state_of(silent), 2);
    T_EQ_INT(text_lang_now, TEXT_ENGLISH);
    T_EQ_INT(count(chosen, 0, OA_EV_LANGUAGE, NULL) + count(silent, 0, OA_EV_LANGUAGE, NULL), 0);
    a = a_new(&h, reads_english);
    a_pilot(a, "EIN1", 1009);
    h_run(&h, 3 * SEC);
    T_EQ_INT(state_of(a), 2);
    T_EQ_INT(text_lang_now, other);
    T_EQ_INT(count(a, 0, OA_EV_LANGUAGE, NULL), other != TEXT_ENGLISH); /* only when it changes something */
    e = find(a, 0, OA_EV_LANGUAGE, NULL, 0);
    if (e != NULL)
        T_EQ_STR(e->text, tag);
    v2srv_account_language(h.v, 1009, ""); /* on the website, meanwhile: none any more */
    h_run(&h, SEC);
    T_EQ_INT(text_lang_now, TEXT_ENGLISH); /* the computer's */
    T_EQ_INT(count(a, 0, OA_EV_LANGUAGE, NULL), other != TEXT_ENGLISH ? 2 : 0);
    h_free(&h);
    text_lang_set(was);
}

static void test_abi(void)
{
    static const uint32_t others[] = {0, 1, OA_ABI + 1, 0xffffffffu};
    oa_config cfg;
    char err[200], tiny[8], why[200];
    size_t i;
    T_CASE("adapter ABI: the size and the ABI in the configuration are the adapter's own");
    memset(&cfg, 0xa5, sizeof cfg);
    oa_config_init(&cfg);
    T_ASSERT(cfg.size == sizeof cfg && cfg.abi == OA_ABI);
    T_ASSERT(cfg.p2p == OA_P2P_UNSET && cfg.hold_s == 60 && cfg.log_level == OA_LOG_INFO && cfg.position_ms == 0);
    T_ASSERT(cfg.join_link == NULL && cfg.state_dir == NULL && cfg.wake == NULL && cfg.log == NULL && cfg.ud == NULL);

    T_CASE("adapter ABI: the library refuses an adapter that was built with another one");
    cfg.join_link = "openfsd://nonsense";
    for (i = 0; i < sizeof others / sizeof others[0]; i++) {
        cfg.abi = others[i];
        T_ASSERT(oa_new(&cfg, err, sizeof err) == NULL);
        (void)text_snprintf(why, sizeof why, T(adapter_setup_versions), (unsigned)OA_ABI, (unsigned)others[i]);
        T_EQ_STR(err, why);
        T_ASSERT(strlen(err) < 128u || text_lang_now != TEXT_ENGLISH); /* it fits in a buffer like the one in docs/adapters.md */
        T_ASSERT(oa_new(&cfg, tiny, sizeof tiny) == NULL && strncmp(tiny, why, strlen(tiny)) == 0);
        T_ASSERT(strlen(tiny) == sizeof tiny - 1u || text_lang_now != TEXT_ENGLISH); /* else cut where a character ends */
        T_ASSERT(v2_text_valid(slice_cstr(tiny)));
        T_ASSERT(oa_new(&cfg, NULL, 0) == NULL);
    }
    (oa_config_init)(&cfg); /* the exported function alone does not say who calls */
    (void)text_snprintf(why, sizeof why, T(adapter_setup_versions), (unsigned)OA_ABI, 0u);
    T_ASSERT(oa_new(&cfg, err, sizeof err) == NULL);
    T_EQ_STR(err, why);
    oa_config_init(&cfg);
    cfg.size = (uint32_t)offsetof(oa_config, ud);
    T_ASSERT(oa_new(&cfg, err, sizeof err) == NULL && strcmp(err, T(adapter_setup_configuration)) == 0);

    T_CASE("adapter ABI: structs with a size may be shorter or longer than the library's");
    {
        const size_t old_own = offsetof(oa_own, ground_alt_ft), old_ev = offsetof(oa_event, text);
        hub *hb = hub_new(NULL, NULL);
        const size_t old_st = offsetof(oa_status, callsign);
        oa_own *own, got;
        oa_event *ev, sev;
        oa_status st;
        void *old; /* only as long as an older adapter's struct */
        oa_login l;
        oa_peer pi, *found;
        oa_pose *pose;
        hub_peer *pp;
        v2_motion m;
        track tr;
        uint64_t t;
        const uint64_t base = 50 * SEC;
        memset(&got, 0, sizeof got);
        got.size = (uint32_t)old_own;
        got.lat = LAT0;
        got.have_pressure_alt = 1;
        got.pressure_alt_ft = 1234.0;
        got.have_ground = 1; /* beyond its size: not the library's business */
        old = theirs_of(old_own);
        memcpy(old, &got, old_own);
        T_EQ_INT(hub_set_own(hb, old, 1), 0);
        T_ASSERT(hub_take_own(hb, 0, &got, &t) && got.pressure_alt_ft == 1234.0 && got.have_pressure_alt == 1);
        T_ASSERT(got.have_ground == 0 && got.ground_alt_ft == 0.0 && got.reserved == 0);
        free(old);
        own = theirs_of(sizeof *own + 64u);
        memset(own, 0, sizeof *own);
        own->size = (uint32_t)sizeof *own + 64u;
        own->have_ground = 1;
        own->ground_alt_ft = 242.0;
        T_EQ_INT(hub_set_own(hb, own, 1), 0);
        T_ASSERT(hub_take_own(hb, 0, &got, &t) && got.have_ground == 1 && got.ground_alt_ft == 242.0);
        own->size = 0;
        T_EQ_INT(hub_set_own(hb, own, 1), 0);
        T_ASSERT(hub_take_own(hb, 0, &got, &t) && got.ground_alt_ft == 242.0);
        free(own);

        memset(&l, 0, sizeof l);
        l.size = sizeof l;
        l.role = OA_PILOT;
        l.callsign = "EIN1";
        l.password = "pw";
        l.cid = 1;
        T_EQ_INT(hub_connect(hb, &l), 0);
        hub_session(hb, OA_EV_CONNECTING, 0, 0, "");
        hub_session(hb, OA_EV_ONLINE, 0, 7, "");
        memset(&pi, 0, sizeof pi);
        pi.session = 9;
        pi.kind = OA_PILOT;
        cut(pi.callsign, sizeof pi.callsign, "BAW1");
        pp = hub_peer_add(hb, &pi, 9);
        memset(&got, 0, sizeof got);
        got.size = sizeof got;
        straight(0.0, &got);
        track_init(&tr);
        T_EQ_INT(track_feed(&tr, &got, base, (uint32_t)(base / 1000u), &m), 0);
        hub_heard(hb, base);
        (void)hub_peer_state(hb, pp, &m, (uint32_t)(base / 1000u), 0);
        hub_peer_show(hb, pp);

        memset(&sev, 0, sizeof sev);
        sev.size = (uint32_t)old_ev;
        old = theirs_of(old_ev);
        memcpy(old, &sev, old_ev);
        T_EQ_INT(hub_next(hb, base, old), 1);
        memcpy(&sev, old, old_ev);
        T_ASSERT(sev.type == OA_EV_CONNECTING && sev.size == old_ev);
        free(old);
        ev = theirs_of(sizeof *ev);
        ev->size = 0;
        T_ASSERT(hub_next(hb, base, ev) == 1 && ev->type == OA_EV_ONLINE && ev->size == sizeof *ev);
        free(ev);
        ev = theirs_of(sizeof *ev + 64u);
        ev->size = (uint32_t)sizeof *ev + 64u;
        T_ASSERT(hub_next(hb, base, ev) == 1 && ev->type == OA_EV_PEER_APPEAR && ev->size == sizeof *ev);
        T_ASSERT(((unsigned char *)ev)[sizeof *ev] == 0xa5);
        memset(&st, 0, sizeof st);
        st.size = (uint32_t)old_st;
        old = theirs_of(old_st);
        memcpy(old, &st, old_st);
        hub_get_status(hb, old);
        memcpy(&st, old, old_st);
        T_ASSERT(st.state == 2 && st.size == old_st);
        free(old);

        T_CASE("adapter ABI: reserved fields and the ground are 0 until there is something in them");
        T_ASSERT(all_zero(ev->pose.reserved, sizeof ev->pose.reserved) && ev->pose.have_ground == 0 &&
                 ev->pose.ground_alt_ft == 0.0);
        T_ASSERT(all_zero(ev->peer.reserved2, sizeof ev->peer.reserved2) && ev->peer.reserved == 0);
        T_ASSERT(ev->reserved == 0);
        free(ev);
        pose = theirs_of(sizeof *pose);
        T_EQ_INT(hub_pose(hb, 9, base, pose), 0);
        T_ASSERT(pose->alt_ft != 0.0 && pose->have_ground == 0 && pose->ground_alt_ft == 0.0);
        T_ASSERT(all_zero(pose->reserved, sizeof pose->reserved));
        free(pose);
        found = theirs_of(sizeof *found);
        T_EQ_INT(hub_find(hb, "BAW1", found), 0);
        T_ASSERT(found->session == 9 && found->reserved == 0 && all_zero(found->reserved2, sizeof found->reserved2));
        memset(found, 0xa5, sizeof *found);
        T_EQ_INT((int)hub_peers(hb, found, 1), 1);
        T_ASSERT(found->session == 9 && found->reserved == 0 && all_zero(found->reserved2, sizeof found->reserved2));
        free(found);
        hub_free(hb);
    }
}

void suite_adapter(void)
{
    test_login();
    test_refused();
    test_restart();
    test_failover();
    test_resume();
    test_hold();
    test_next_login();
    test_kill();
    test_names();
    test_first_traffic();
    test_strangers();
    test_messages();
    test_device();
    test_p2p();
    test_track();
    test_speeds();
    test_jumps();
    test_smooth();
    test_clock();
    test_first_seconds();
    quiet_restart(2, 1);
    quiet_restart(25, 1);
    quiet_restart(2, 0);
    quiet_ends();
    test_stand();
    test_queue();
    test_pressure();
    test_alias();
    test_state();
    test_resume_file();
    test_files();
    test_ground();
    test_no_sweatbox();
    test_sweatbox();
    test_language();
    test_abi();
    test_library();
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox in the server (src/v2srv/sweatbox.c) and what carries it,
 * virtual sessions: a whole v2 server on the simulated network, the plaintext
 * FSD server beside it on loopback sockets, operators and students on both.
 * Time is the simulation's, so minutes pass in milliseconds; the FSD server and
 * the worker threads get their turns in between. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fsd_client.h"
#include "harness.h"
#include "sim.h"
#include "suites.h"

#include "client/client.h"
#include "client/sweatbox.h"
#include "store/store.h"
#include "v2srv/internal.h"

#define SEC 1000000u
#define MAXCL 8

/* CIDs and what their accounts may do: 1000 administrator, 1011 supervisor,
 * 1008 and 1009 instructors, the rest students. */
#define CID_ADMIN 1000
#define CID_SUP 1011
#define CID_INS 1008
#define CID_INS2 1009
#define CID_STU 1005
#define CID_STU2 1006

typedef struct {
    struct sw *w;
    v2c *c;
    sbxc *s;            /* an operator's client, else NULL */
    sim_node *n;
    int online, failed, killed;
    uint64_t session;
    char texts[16384];  /* "FROM>text|" */
    char notices[1024];
    int msgs[256];
    int errors, last_error;
    uint64_t unbound;   /* the newest HANDLE_UNBIND */
    uint8_t unbind_reason;
    char fp_cs[16], fp_type[24], fp_route[256];
    uint8_t fp_op;
    int label_count;
    uint64_t label_first;
} ucl;

typedef struct sw {
    sim sm;
    sim_node *sn;
    env e;              /* loop, workers, FSD server */
    v2srv *v;
    v2srv_config cfg;
    fsd_config fc;
    noise_keypair key;
    tp_addr saddr;
    store *db;
    ucl cl[MAXCL];
    int ncl;
    long long unix_ms;
} sw;

static void auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    memset(out, 0, sizeof *out);
    if (len != 2 || memcmp(secret, "pw", 2) != 0)
        return;
    out->ok = 1;
    out->max_rating = cid == CID_ADMIN ? 12 : cid == CID_SUP ? 11 : cid == CID_INS || cid == CID_INS2 ? 8 : 5;
}

static uint64_t w_clock(void *ud) { return ((sw *)ud)->sm.now; }
static long long w_unix(void *ud) { return ((sw *)ud)->unix_ms + (long long)(((sw *)ud)->sm.now / 1000u); }
static long long w_ms(const sw *w) { return (long long)(w->sm.now / 1000u); }

static void w_emit(void *ud, const tp_addr *to, const uint8_t *p, size_t n)
{
    sw *w = ud;
    sim_transmit(&w->sm, w->sn, to, p, n);
}

static uint64_t w_pump(sim *s, sim_node *n, uint64_t now)
{
    sw *w = n->ud;
    (void)s;
    return w->v ? v2srv_poll(w->v, now) : UINT64_MAX;
}

static uint64_t c_pump(sim *s, sim_node *n, uint64_t now)
{
    ucl *t = n->ud;
    uint64_t next;
    (void)s;
    if (t->c == NULL)
        return UINT64_MAX;
    next = v2c_poll(t->c, now);
    if (t->s != NULL) {
        sbxc_poll(t->s, t->c, w_ms(t->w));
        if (next > now + 20000u)
            next = now + 20000u;
    }
    return next;
}

static void copy(char *dst, size_t cap, slice s)
{
    size_t n = s.n < cap - 1u ? s.n : cap - 1u;
    memcpy(dst, s.p, n);
    dst[n] = '\0';
}

static void c_message(ucl *t, v2c *c, const v2_msg *m)
{
    size_t k;
    if (m->type < 256)
        t->msgs[m->type]++;
    switch (m->type) {
    case V2_MSG_TEXT: {
        const char *cs = m->u.text.from ? v2c_callsign(c, m->u.text.from, NULL) : "SERVER";
        k = strlen(t->texts);
        if (k + m->u.text.text.n + 24u > sizeof t->texts) /* the newest count */
            t->texts[k = 0] = '\0';
        snprintf(t->texts + k, sizeof t->texts - k, "%s>%.*s|", cs ? cs : "?", (int)m->u.text.text.n, m->u.text.text.p);
        break;
    }
    case V2_MSG_SERVER_NOTICE:
        k = strlen(t->notices);
        snprintf(t->notices + k, sizeof t->notices - k, "%.*s|", (int)m->u.notice.text.n, m->u.notice.text.p);
        break;
    case V2_MSG_ERROR:
        t->errors++;
        t->last_error = m->u.error.code;
        break;
    case V2_MSG_FLIGHT_PLAN: {
        const char *cs = v2c_callsign(c, m->u.fp.subject, NULL);
        copy(t->fp_cs, sizeof t->fp_cs, slice_cstr(cs ? cs : "?"));
        copy(t->fp_type, sizeof t->fp_type, m->u.fp.plan.aircraft);
        copy(t->fp_route, sizeof t->fp_route, m->u.fp.plan.route);
        t->fp_op = m->u.fp.op;
        break;
    }
    case V2_MSG_LABEL_RESULT:
        t->label_count = m->u.result.count;
        t->label_first = m->u.result.count ? m->u.result.c[0].session : 0;
        break;
    default: break;
    }
}

static void on_ev(void *ud, v2c *c, const v2c_event *ev)
{
    ucl *t = ud;
    switch (ev->type) {
    case V2C_EV_ONLINE:
        t->online = 1;
        t->session = ev->session;
        if (t->s != NULL)
            sbxc_online(t->s, c, v2c_server_caps(c), w_ms(t->w));
        break;
    case V2C_EV_LOGIN_FAILED: t->failed = 1; break;
    case V2C_EV_KILLED: t->killed = 1; break;
    case V2C_EV_OFFLINE:
    case V2C_EV_FAILOVER:
        t->online = 0;
        if (t->s != NULL)
            sbxc_offline(t->s);
        break;
    case V2C_EV_UNBIND:
        t->unbound = ev->ac ? ev->ac->session : 0;
        t->unbind_reason = (uint8_t)ev->code;
        break;
    case V2C_EV_MESSAGE:
        if (t->s != NULL && sbxc_message(t->s, ev->msg, w_ms(t->w)))
            break;
        c_message(t, c, ev->msg);
        break;
    default: break;
    }
}

/* One turn of the FSD server and the workers' answers. */
static void turn(sw *w)
{
    loop_run_once(w->e.l, 0);
    fsd_server_flush(w->e.srv);
}

static void run(sw *w, unsigned ms)
{
    uint64_t end = w->sm.now + (uint64_t)ms * 1000u;
    while (w->sm.now < end) {
        uint64_t step = end - w->sm.now < 50000u ? end - w->sm.now : 50000u;
        turn(w);
        (void)sim_run(&w->sm, w->sm.now + step, NULL, NULL);
    }
    turn(w);
}

static void w_server(sw *w)
{
    w->v = v2srv_start(&w->cfg, w->e.l, w->e.w, w->e.srv);
    T_ASSERT(w->v != NULL);
    if (w->sn == NULL) {
        w->sn = sim_add(&w->sm, v2srv_endpoint(w->v), &w->saddr, 0);
        w->sn->pump = w_pump;
        w->sn->ud = w;
    } else {
        w->sn->ep = v2srv_endpoint(w->v);
    }
}

static sw *w_new(uint64_t seed)
{
    sw *w = calloc(1, sizeof *w);
    uint8_t priv[32];
    int i;
    if (w == NULL)
        return NULL;
    sim_init(&w->sm, seed);
    memset(priv, 7, sizeof priv);
    noise_keypair_from_private(&w->key, priv);
    w->saddr = sim_addr4(10, 0, 0, 1, 6810);
    env_config(&w->fc);
    w->fc.auth = auth;
    T_EQ_INT(env_start_cfg(&w->e, &w->fc), 0);
    w->db = store_open(":memory:");
    T_ASSERT(w->db != NULL);
    for (i = 1000; i < 1012; i++) {
        store_user u;
        memset(&u, 0, sizeof u);
        u.cid = i;
        snprintf(u.first_name, sizeof u.first_name, "User");
        snprintf(u.last_name, sizeof u.last_name, "%d", i);
        snprintf(u.password_hash, sizeof u.password_hash, "x");
        u.network_rating = 5;
        T_EQ_INT(store_user_create(w->db, &u), 0);
    }
    w->unix_ms = 1800000000000LL;
    v2srv_config_defaults(&w->cfg);
    w->cfg.external = 1;
    w->cfg.listen = "10.0.0.1:6810";
    w->cfg.key = w->key;
    w->cfg.auth = auth;
    w->cfg.clock = w_clock;
    w->cfg.clock_ud = w;
    w->cfg.emit = w_emit;
    w->cfg.emit_ud = w;
    w->cfg.random = sim_random_cb;
    w->cfg.random_ud = &w->sm;
    w->cfg.build_threads = 1;
    w->cfg.db = w->db;
    w->cfg.unix_ms = w_unix;
    w->cfg.unix_ud = w;
    return w;
}

static void w_stop(sw *w)
{
    if (w->v == NULL)
        return;
    w->sn->ep = NULL;
    v2srv_stop(w->v);
    w->v = NULL;
}

static void w_free(sw *w)
{
    int i;
    for (i = 0; i < w->ncl; i++) {
        w->cl[i].n->ep = NULL;
        v2c_free(w->cl[i].c);
        sbxc_free(w->cl[i].s);
    }
    w_stop(w);
    env_stop(&w->e);
    store_close(w->db);
    sim_free(&w->sm);
    free(w);
}

/* A v2 client; op: an operator's (with a sbxc). It is online when this returns. */
static ucl *w_client(sw *w, int cid, const char *label, uint8_t role, int rating, int op)
{
    ucl *t = &w->cl[w->ncl];
    tp_addr a = sim_addr4(10, 0, 1, (uint8_t)(w->ncl + 1), 5000);
    v2c_config cc;
    long long until = loop_now_ms() + 10000;
    memset(t, 0, sizeof *t);
    t->w = w;
    t->s = op ? sbxc_new() : NULL;
    v2c_config_defaults(&cc);
    cc.servers[0].addr = w->saddr;
    memcpy(cc.servers[0].pub, w->key.pub, 32);
    cc.nservers = 1;
    cc.cid = (uint32_t)cid;
    cc.secret = "pw";
    cc.label = label;
    cc.role = role;
    cc.rating = (uint8_t)rating;
    cc.real_name = "Test User";
    cc.caps = V2C_CAPS | (op ? V2_CAP_SWEATBOX : 0u);
    cc.random = sim_random_cb;
    cc.random_ud = &w->sm;
    cc.on_event = on_ev;
    cc.ud = t;
    t->c = v2c_new(&cc, w->sm.now);
    T_ASSERT(t->c != NULL);
    t->n = sim_add(&w->sm, v2c_endpoint(t->c), &a, 0);
    t->n->out.delay_us = 5000;
    t->n->pump = c_pump;
    t->n->ud = t;
    w->ncl++;
    T_EQ_INT(v2c_start(t->c, w->sm.now), 0);
    while (!t->online && !t->failed && loop_now_ms() < until)
        run(w, 100);
    return t;
}

/* A controller's position and range, as adapters report them. */
static void c_atc(ucl *t, double lat, double lon, uint8_t facility, uint32_t khz)
{
    v2_msg m;
    v2_motion p;
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    m.u.atc_config.facility = facility;
    m.u.atc_config.range_nm = 100;
    m.u.atc_config.nfreq = 1;
    m.u.atc_config.freq_khz[0] = khz;
    T_EQ_INT(v2c_send(t->c, &m), 0);
    memset(&p, 0, sizeof p);
    p.lat = (uint32_t)((lat + 90.0) * 4294967296.0 / 360.0);
    p.lon = (uint32_t)(int32_t)(lon * 4294967296.0 / 360.0);
    (void)v2c_set_own(t->c, &p, t->w->sm.now);
}

static void c_say(ucl *t, uint64_t to, uint32_t khz, const char *text)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_TEXT);
    m.u.text.to.kind = khz ? V2_DEST_FREQUENCY : V2_DEST_SESSION;
    m.u.text.to.session = to;
    m.u.text.to.nfreq = khz ? 1 : 0;
    m.u.text.to.freq_khz[0] = khz;
    m.u.text.text = slice_cstr(text);
    T_EQ_INT(v2c_send(t->c, &m), 0);
}

/* A line that begins with prefix has come to a plaintext client: 1, copied. */
static int f_take(tclient *c, const char *prefix, char *out, size_t cap)
{
    size_t start = 0, i, plen = strlen(prefix);
    tc_drain(c);
    for (i = 0; i + 1 < c->n; i++) {
        if (c->in[i] != '\r' || c->in[i + 1] != '\n')
            continue;
        if (i - start >= plen && memcmp(c->in + start, prefix, plen) == 0) {
            copy(out, cap, slice_make(c->in + start, i - start));
            memmove(c->in, c->in + i + 2, c->n - (i + 2));
            c->n -= i + 2;
            return 1;
        }
        start = i + 2;
    }
    return 0;
}

/* The same, given up to two seconds of simulated time. */
static int f_expect(sw *w, tclient *c, const char *prefix, char *out, size_t cap)
{
    int i;
    for (i = 0; i < 40; i++) {
        if (f_take(c, prefix, out, cap))
            return 1;
        run(w, 50);
    }
    return 0;
}

/* ---- virtual sessions ------------------------------------------------------------- */

typedef struct {
    int messages, closed;
    uint32_t type;
    uint64_t from;
    char text[256];
    char why[64];
} vown;

static void v_message(v2s_sess *s, const v2_msg *m)
{
    vown *o = s->owner;
    o->messages++;
    o->type = m->type;
    o->text[0] = '\0';
    if (m->type == V2_MSG_TEXT) {
        o->from = m->u.text.from;
        copy(o->text, sizeof o->text, m->u.text.text);
        if (slice_eq_cstr(m->u.text.text, "echo")) {
            v2_msg r = *m;
            r.u.text.from = s->id;
            r.u.text.to.session = m->u.text.from;
            (void)v2s_deliver(s->srv, m->u.text.from, &r);
        }
    } else if (m->type == V2_MSG_FLIGHT_PLAN) {
        o->from = m->u.fp.from;
        copy(o->text, sizeof o->text, m->u.fp.plan.route);
    } else if (m->type == V2_MSG_QUERY) {
        o->from = m->u.query.from;
    }
}

static void v_closed(v2s_sess *s, const char *why)
{
    vown *o = s->owner;
    o->closed++;
    snprintf(o->why, sizeof o->why, "%s", why);
}

static const v2s_virtual v_ops = {v_message, v_closed};

static v2s_sess *v_open(sw *w, vown *o, const char *label, double lat, double lon)
{
    world_info in;
    v2_motion m;
    v2s_sess *s;
    memset(o, 0, sizeof *o);
    memset(&in, 0, sizeof in);
    in.kind = V2_ROLE_PILOT;
    in.rating = 1;
    snprintf(in.label, sizeof in.label, "%s", label);
    snprintf(in.aircraft, sizeof in.aircraft, "B738");
    snprintf(in.real_name, sizeof in.real_name, "Sweatbox");
    s = v2s_virtual_open(w->v, &v_ops, o, &in);
    T_ASSERT(s != NULL);
    if (s == NULL)
        return NULL;
    memset(&m, 0, sizeof m);
    m.t0 = w->v->now_ms;
    m.lat = (uint32_t)((lat + 90.0) * 4294967296.0 / 360.0);
    m.lon = (uint32_t)(int32_t)(lon * 4294967296.0 / 360.0);
    m.alt = 7400;
    m.flags = V2_MF_ON_GROUND;
    m.disc.config = V2_CFG_GEAR_DOWN;
    m.disc.lights = V2_LIGHT_NAV;
    m.disc.xpdr_code = 02137;
    m.disc.xpdr_mode = V2_XPDR_MODE_C;
    m.seq = 1;
    v2_motion_canon(&m);
    world_update(w->v->wd, s->slot, &m);
    return s;
}

static void test_virtual(void)
{
    sw *w = w_new(11);
    ucl *twr, *pil, *sup;
    tclient fa;
    vown o1, o2, o3;
    v2s_sess *s1, *s2, *s3;
    v2srv_stats st;
    fsd_online on;
    store_flightplan fp;
    char line[512];
    uint64_t id1, id2;
    uint32_t slot;
    v2_msg m;
    int i;
    T_CASE("virtual sessions: they are online like anyone");
    w->cfg.max_sessions = 3;
    w_server(w);
    s1 = v_open(w, &o1, "SIM101", 53.4275, -6.2441);
    s2 = v_open(w, &o2, "SIM102", 53.4280, -6.2450);
    s3 = v_open(w, &o3, "SIM103", 53.4285, -6.2460);
    if (s1 == NULL || s2 == NULL || s3 == NULL) {
        w_free(w);
        return;
    }
    id1 = s1->id;
    id2 = s2->id;
    T_EQ_INT(w->v->nvirtual, 3);
    /* they take nobody's place: three real ones still fit */
    twr = w_client(w, CID_STU, "EIDW_TWR", V2_ROLE_ATC, 5, 0);
    pil = w_client(w, CID_STU2, "EIN1", V2_ROLE_PILOT, 1, 0);
    sup = w_client(w, CID_SUP, "ABC_SUP", V2_ROLE_ATC, 11, 0);
    T_ASSERT(twr->online && pil->online && sup->online);
    c_atc(twr, 53.4264, -6.2499, 4, 118600);
    login_atc(&w->e, &fa, "EIDW_GND", 1001, 5);
    run(w, 200);
    tc_send(&w->e, &fa, "%EIDW_GND:21800:3:100:5:53.42640:-6.24990:0");
    run(w, 3000);
    v2srv_get_stats(w->v, &st);
    T_EQ_INT(st.sessions, 3);
    T_EQ_INT(st.pilots, 1);
    T_EQ_INT(st.virtual_sessions, 3);
    T_ASSERT(v2c_find_session(twr->c, id1) != NULL && v2c_find_session(twr->c, id1)->have_state);
    T_EQ_STR(v2c_callsign(twr->c, id1, NULL), "SIM101");
    T_EQ_INT(fsd_find(w->e.srv, slice_cstr("SIM101"), &on), 0);
    T_ASSERT(on.v2 && on.cid == 0 && !on.is_atc);
    T_ASSERT(f_expect(w, &fa, "@N:SIM101:2137:1:53.4275", line, sizeof line));
    v2_msg_init(&m, V2_MSG_LABEL_SEARCH);
    m.u.search.query_id = 5;
    m.u.search.label = slice_cstr("SIM102");
    m.u.search.max = 5;
    T_EQ_INT(v2c_send(pil->c, &m), 0);
    run(w, 200);
    T_ASSERT(pil->label_count == 1 && pil->label_first == id2);

    T_CASE("virtual sessions: messages reach the owner, and answers come back");
    c_say(twr, id1, 0, "echo");
    run(w, 200);
    T_ASSERT(o1.messages == 1 && o1.type == V2_MSG_TEXT && o1.from == twr->session);
    T_ASSERT(strstr(twr->texts, "SIM101>echo|") != NULL);
    T_EQ_INT(o2.messages, 0);
    tc_send(&w->e, &fa, "#TMEIDW_GND:SIM102:hello there");
    run(w, 200);
    T_ASSERT(o2.messages == 1);
    T_EQ_STR(o2.text, "hello there");
    /* what a radio hears, broadcasts and weather are not for them */
    c_say(twr, 0, 118600, "anyone there");
    tc_send(&w->e, &fa, "#TMEIDW_GND:@21800:hello all");
    run(w, 500);
    T_ASSERT(o1.messages == 1 && o2.messages == 1 && o3.messages == 0);
    /* queries of plaintext clients */
    tc_send(&w->e, &fa, "$CQEIDW_GND:SIM101:RN");
    run(w, 200);
    T_ASSERT(o1.messages == 2 && o1.type == V2_MSG_QUERY);
    tc_send(&w->e, &fa, "$CQEIDW_GND:SIM101:CAPS");
    T_ASSERT(f_expect(w, &fa, "$CRSIM101:EIDW_GND:CAPS:", line, sizeof line));
    T_ASSERT(strstr(line, "ACCONFIG=1") != NULL);

    T_CASE("virtual sessions: flight plans");
    T_EQ_INT(v2s_fp_set_fields(s1, slice_cstr("I:B738/L:420:EIDW:0:0:35000:EGLL:1:0:2:0:EGKK:/V/:DCT LIFFY"), 1), 0);
    v2s_fp_announce(s1);
    run(w, 200);
    T_EQ_STR(twr->fp_cs, "SIM101");
    T_EQ_STR(twr->fp_route, "DCT LIFFY");
    T_ASSERT(f_expect(w, &fa, "$FPSIM101:*A:I:B738/L:", line, sizeof line));
    tc_send(&w->e, &fa, "$AMEIDW_GND:SERVER:SIM101:I:B738/L:420:EIDW:0:0:24000:EGCC:1:0:2:0:EGKK:/V/:DCT NEVRI");
    run(w, 300);
    T_ASSERT(o1.type == V2_MSG_FLIGHT_PLAN);
    T_EQ_STR(o1.text, "DCT NEVRI");
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN_QUERY);
    m.u.fp_query.subject = id1;
    T_EQ_INT(v2c_send(twr->c, &m), 0);
    run(w, 200);
    T_ASSERT(twr->fp_op == V2_FP_RESULT && strcmp(twr->fp_route, "DCT NEVRI") == 0);
    /* a v2 controller's amendment */
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp.op = V2_FP_AMEND;
    m.u.fp.subject = id1;
    m.u.fp.plan.rules = slice_cstr("I");
    m.u.fp.plan.aircraft = slice_cstr("A320/L");
    m.u.fp.plan.dep = slice_cstr("EIDW");
    m.u.fp.plan.dest = slice_cstr("EGLL");
    m.u.fp.plan.route = slice_cstr("DCT ABLIN");
    T_EQ_INT(v2c_send(twr->c, &m), 0);
    run(w, 200);
    T_EQ_STR(o1.text, "DCT ABLIN");
    T_ASSERT(o1.from == twr->session);
    T_EQ_STR(s1->aircraft, "A320");
    /* nothing of it is stored, now or when it is refreshed or ends */
    run(w, 5000);
    T_ASSERT(store_fp_find(w->db, 0, "SIM101", 0, &fp) != 0);

    T_CASE("virtual sessions: another callsign");
    v2s_virtual_relabel(s2, "SIM202");
    run(w, 2500);
    T_EQ_STR(v2c_callsign(twr->c, id2, NULL), "SIM202");
    T_ASSERT(fsd_find(w->e.srv, slice_cstr("SIM202"), &on) == 0 && fsd_find(w->e.srv, slice_cstr("SIM102"), &on) != 0);

    T_CASE("virtual sessions: a flood waits its turn, and what is too much is dropped");
    v2_msg_init(&m, V2_MSG_TEXT);
    m.u.text.from = twr->session;
    m.u.text.to.kind = V2_DEST_SESSION;
    m.u.text.to.session = s3->id;
    m.u.text.text = slice_cstr("0123456789012345678901234567890123456789012345678901234567890123456789");
    for (i = 0; i < 10000; i++)
        (void)v2s_send(s3, &m);
    T_ASSERT(w->v->vq.len <= V2S_VIRTUAL_QUEUE);
    v2srv_get_stats(w->v, &st);
    T_ASSERT(st.virtual_dropped > 1000);
    v2s_virtual_run(w->v);
    T_EQ_INT(o3.messages, V2S_VIRTUAL_PER_TICK);
    run(w, 10000);
    T_EQ_INT(o3.messages, 10000 - (int)st.virtual_dropped);
    T_EQ_INT(w->v->vq.len, 0);

    T_CASE("virtual sessions: kills, kicks and the owner's own end");
    v2_msg_init(&m, V2_MSG_KILL);
    m.u.kill.target = id1;
    m.u.kill.reason = slice_cstr("enough");
    T_EQ_INT(v2c_send(sup->c, &m), 0);
    run(w, 2500);
    T_ASSERT(o1.closed == 1 && v2s_find(w->v, id1) == NULL && fsd_find(w->e.srv, slice_cstr("SIM101"), &on) != 0);
    T_ASSERT(twr->unbound == id1 && twr->unbind_reason == V2_UNBIND_KILLED);
    T_EQ_INT(fsd_kick(w->e.srv, slice_cstr("SIM202"), "out"), 0);
    run(w, 1000);
    T_ASSERT(o2.closed == 1 && v2s_find(w->v, id2) == NULL);
    s1 = v_open(w, &o1, "SIM104", 53.4275, -6.2441); /* the web page's kick */
    T_EQ_INT(v2srv_kick(w->v, s1->id, "out"), 0);
    run(w, 1000);
    T_ASSERT(o1.closed == 1 && fsd_find(w->e.srv, slice_cstr("SIM104"), &on) != 0);
    v2s_virtual_close(s3, V2_UNBIND_LOGOFF, "done");
    run(w, 1000);
    T_EQ_INT(o3.closed, 0);
    T_EQ_INT(w->v->nvirtual, 0);
    v2srv_get_stats(w->v, &st);
    T_EQ_INT(st.sessions, 3);
    T_EQ_INT(fsd_peer_count(w->e.srv), 3);

    T_CASE("virtual sessions: one that cannot be freed yet is taken out once");
    s1 = v_open(w, &o1, "SIM105", 53.4275, -6.2441);
    s1->pending_jobs = 1;
    slot = s1->slot;
    v2s_virtual_close(s1, V2_UNBIND_LOGOFF, "done");
    run(w, 1000);
    T_ASSERT(world_get(w->v->wd, slot) == NULL && fsd_find(w->e.srv, slice_cstr("SIM105"), &on) != 0);
    run(w, 10000);
    s2 = v_open(w, &o2, "SIM105", 53.4275, -6.2441); /* the same name, and the place in the world that is free now */
    T_EQ_INT(s2->slot, slot);
    run(w, 1000);
    s1->pending_jobs = 0;
    run(w, 1000);
    T_EQ_INT(w->v->nvirtual, 1);
    T_ASSERT(world_get(w->v->wd, slot) != NULL && v2s_find(w->v, s2->id) == s2);
    T_EQ_INT(fsd_find(w->e.srv, slice_cstr("SIM105"), &on), 0);
    v2s_virtual_close(s2, V2_UNBIND_LOGOFF, "done");
    run(w, 1000);
    T_EQ_INT(w->v->nvirtual, 0);

    T_CASE("virtual sessions: the server stops");
    s1 = v_open(w, &o1, "SIM101", 53.4275, -6.2441);
    v2srv_drain(w->v, "bye");
    {
        world_info in;
        memset(&in, 0, sizeof in);
        in.kind = V2_ROLE_PILOT;
        snprintf(in.label, sizeof in.label, "SIM109");
        T_ASSERT(v2s_virtual_open(w->v, &v_ops, &o2, &in) == NULL);
    }
    w_stop(w);
    T_EQ_INT(o1.closed, 1);
    tc_close(&fa);
    w_free(w);
}

void suite_sbx_server(void) { test_virtual(); }

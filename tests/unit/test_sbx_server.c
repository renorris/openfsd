/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox in the server (src/v2srv/sweatbox.c) and what carries it,
 * virtual sessions: a whole v2 server on the simulated network, the plaintext
 * FSD server beside it on loopback sockets, operators and students on both.
 * Time is the simulation's, so minutes pass in milliseconds; the FSD server and
 * the worker threads get their turns in between. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fsd_client.h"
#include "harness.h"
#include "nav_world.h"
#include "sbx_text.h"
#include "sim.h"
#include "suites.h"
#include "text/server.h"

#include "client/client.h"
#include "client/sweatbox.h"
#include "app/migrate.h"
#include "core/text.h"
#include "fsd/internal.h"
#include "gui/sbxpose.h"
#include "core/thread.h"
#include "store/backend.h"
#include "sweatbox/aptdat.h"
#include "text/sweatbox.h"
#include "v2srv/internal.h"
#include "v2srv/sweatbox.h"

#define SEC 1000000u
#define MAXCL 32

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
    uint32_t reply_id;  /* the last SWEATBOX_REPLY, for a client without a sbxc */
    int reply_kind, reply_bytes;
    char reply[256];
    int leaks;          /* messages with anything of g_secret in them */
    int navpieces;      /* SWEATBOX_FILE of navigation data */
} ucl;

/* A file that an account keeps to itself: every message to a client is searched for any 16 bytes of it that are not in
 * another file too, which they may have. */
static struct {
    const char *p, *open;
    size_t n, nopen;
    uint8_t *at;        /* one bit for the hash of each four bytes in it */
} g_secret;

static uint32_t four(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return (v * 2654435761u) >> 12;
}

/* Bytes that say something: not zeros, or a few that repeat. */
static int telling(const uint8_t *p)
{
    int i, k, n = 0;
    for (i = 0; i < 16; i++) {
        for (k = 0; k < i && p[k] != p[i]; k++) {
        }
        n += k == i;
    }
    return n >= 8;
}

static int in_file(const char *p, size_t n, const uint8_t *q)
{
    size_t k;
    for (k = 0; k + 16 <= n; k++)
        if (memcmp(p + k, q, 16) == 0)
            return 1;
    return 0;
}

static void secret(const char *p, size_t n, const char *open, size_t nopen)
{
    size_t i;
    free(g_secret.at);
    memset(&g_secret, 0, sizeof g_secret);
    if (p == NULL)
        return;
    g_secret.p = p;
    g_secret.n = n;
    g_secret.open = open;
    g_secret.nopen = nopen;
    g_secret.at = calloc(1u << 17, 1);
    T_ASSERT(g_secret.at != NULL);
    for (i = 0; g_secret.at != NULL && i + 4 <= n; i++) {
        uint32_t h = four((const uint8_t *)p + i);
        g_secret.at[h >> 3] |= (uint8_t)(1u << (h & 7u));
    }
}

static int leaks(const v2_msg *m)
{
    buf b;
    size_t i;
    int hit = 0;
    if (g_secret.at == NULL)
        return 0;
    buf_init(&b, 1u << 20);
    (void)v2_msg_encode(&b, m);
    for (i = 0; !hit && i + 16 <= b.len; i++) {
        const uint8_t *q = (const uint8_t *)b.p + i;
        uint32_t h = four(q);
        hit = (g_secret.at[h >> 3] & (1u << (h & 7u))) && telling(q) && in_file(g_secret.p, g_secret.n, q) &&
              !in_file(g_secret.open, g_secret.nopen, q);
    }
    buf_free(&b);
    return hit;
}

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
    double worst_ms;    /* the longest the loop worked at one time */
} sw;

/* So long on the clock a step may take, on a machine that is busy with other things: only a test that hangs takes longer. */
#define PATIENCE_MS 120000

/* A gate in front of a test's store: the worker that has written a certain row waits behind it until the test lets it go on.
 * So what a server does in the middle of a write is tested in the middle, however fast or slow the threads are. */
static struct {
    const store_ops *real;
    store_ops ops;      /* the same, but for config_set */
    mutex_t mu;
    cond_t cv;
    const char *prefix;
    int at, rows, held; /* behind so many rows of that prefix; how many there were; a worker waits */
} g_gate;

static int gate_config_set(store *s, const char *key, const char *value)
{
    int rc = g_gate.real->config_set(s, key, value);
    mutex_lock(&g_gate.mu);
    if (value[0] != '\0' && strncmp(key, g_gate.prefix, strlen(g_gate.prefix)) == 0 && ++g_gate.rows == g_gate.at) {
        g_gate.held = 1;
        while (g_gate.held)
            cond_wait(&g_gate.cv, &g_gate.mu);
    }
    mutex_unlock(&g_gate.mu);
    return rc;
}

/* While no worker is at the store. */
static void gate_on(store *s, const char *prefix, int at)
{
    mutex_init(&g_gate.mu);
    cond_init(&g_gate.cv);
    g_gate.prefix = prefix;
    g_gate.at = at;
    g_gate.rows = g_gate.held = 0;
    g_gate.real = s->ops;
    g_gate.ops = *s->ops;
    g_gate.ops.config_set = gate_config_set;
    s->ops = &g_gate.ops;
}

static int gate_held(void)
{
    int held;
    if (g_gate.real == NULL)
        return 0;
    mutex_lock(&g_gate.mu);
    held = g_gate.held;
    mutex_unlock(&g_gate.mu);
    return held;
}

static void gate_open(void)
{
    mutex_lock(&g_gate.mu);
    g_gate.held = 0;
    cond_broadcast(&g_gate.cv);
    mutex_unlock(&g_gate.mu);
}

/* While no worker is at the store. Returns how many of the rows were written. */
static int gate_off(store *s)
{
    s->ops = g_gate.real;
    g_gate.real = NULL;
    cond_destroy(&g_gate.cv);
    mutex_destroy(&g_gate.mu);
    return g_gate.rows;
}

#if defined(__SANITIZE_ADDRESS__)
#define SLOW 10.0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define SLOW 10.0
#endif
#endif
#ifndef SLOW
#define SLOW 1.0
#endif

/* What this thread, the loop's, has worked so far. Not the time on the clock:
 * that would count what else the machine does. */
static double w_cpu(void)
{
#ifdef _WIN32
    FILETIME began, ended, kernel, user; /* in steps of 16 ms */
    if (GetThreadTimes(GetCurrentThread(), &began, &ended, &kernel, &user))
        return (((double)kernel.dwHighDateTime + (double)user.dwHighDateTime) * 4294967296.0 + (double)kernel.dwLowDateTime +
                (double)user.dwLowDateTime) / 1e4;
#elif defined(CLOCK_THREAD_CPUTIME_ID)
    struct timespec t;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) == 0)
        return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
#endif
    return (double)clock() * 1e3 / (double)CLOCKS_PER_SEC;
}

static double w_aside; /* what stand-ins did on this thread, and a real server's workers do */
static double w_worked(void) { return w_cpu() - w_aside; }

static void w_busy(sw *w, double since)
{
    double ms = w_worked() - since;
    if (ms > w->worst_ms)
        w->worst_ms = ms;
}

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
    uint64_t next;
    double t = w_worked();
    (void)s;
    next = w->v ? v2srv_poll(w->v, now) : UINT64_MAX;
    w_busy(w, t);
    return next;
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
    case V2_MSG_SWEATBOX_REPLY:
        t->reply_id = m->u.sbx_reply.id;
        t->reply_kind = m->u.sbx_reply.kind;
        copy(t->reply, sizeof t->reply, m->u.sbx_reply.text);
        break;
    case V2_MSG_SWEATBOX_FILE: t->reply_bytes += (int)m->u.sbx_file.data.n; break;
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
        t->leaks += leaks(ev->msg);
        t->navpieces += ev->msg->type == V2_MSG_SWEATBOX_FILE && ev->msg->u.sbx_file.kind == V2_SBX_F_NAVDATA &&
                        ev->msg->u.sbx_file.data.n != 0;
        if (t->s != NULL && sbxc_message(t->s, ev->msg, w_ms(t->w)))
            break;
        c_message(t, c, ev->msg);
        break;
    default: break;
    }
}

/* One turn of the FSD server and the workers' answers. The store's work takes
 * no simulated time, however long it really is, but for a worker that is held (g_gate). */
/* Is a login with a worker, or on its way there? The simulated clock does not wait for the threads: meanwhile it would
 * go on for seconds, and by more the busier the machine is. */
static int checking(const sw *w) { return w->v->auth_inflight > 0; }

static void turn(sw *w)
{
    long long until = loop_now_ms() + PATIENCE_MS;
    double t = w_worked();
    loop_run_once(w->e.l, 0);
    w_busy(w, t);
    while (w->v != NULL && (w->v->jobs > 0 || checking(w)) && !gate_held() && loop_now_ms() < until) {
        t = w_worked();
        loop_run_once(w->e.l, 1);
        w_busy(w, t);
    }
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
    long long until = loop_now_ms() + PATIENCE_MS;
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

/* Plaintext clients are on real sockets, and a busy machine takes its time
 * with those, while the time of these tests goes on at once. So their lines
 * are sent with a ping behind them: when it is answered the server has read
 * the lines, and what it wrote until then has come. */
static struct {
    const tclient *c;
    char cs[16];
} f_name[8]; /* the callsign, from the lines sent */

/* Take out this line alone: what came before it stays. */
static int f_cut(tclient *c, const char *text)
{
    size_t start = 0, i, n = strlen(text);
    tc_drain(c);
    for (i = 0; i + 1 < c->n; i++) {
        if (c->in[i] != '\r' || c->in[i + 1] != '\n')
            continue;
        if (i - start == n && memcmp(c->in + start, text, n) == 0) {
            memmove(c->in + start, c->in + i + 2, c->n - (i + 2));
            c->n -= i + 2 - start;
            return 1;
        }
        start = i + 2;
    }
    return 0;
}

static void f_sync(sw *w, tclient *c)
{
    static unsigned count;
    long long until = loop_now_ms() + PATIENCE_MS;
    char b[64];
    size_t i;
    int got = 0;
    for (i = 0; i < 8 && f_name[i].c != c; i++) {
    }
    if (i == 8)
        return;
    snprintf(b, sizeof b, "$PI%s:SERVER:%u", f_name[i].cs, ++count);
    tc_send(&w->e, c, b);
    snprintf(b, sizeof b, "$POSERVER:%s:%u", f_name[i].cs, count);
    while (!(got = f_cut(c, b)) && loop_now_ms() < until) {
        loop_run_once(w->e.l, 1);
        fsd_server_flush(w->e.srv);
    }
    T_ASSERT(got);
}

static void f_send(sw *w, tclient *c, const char *line)
{
    const char *cs = line + (line[0] == '%' ? 1 : 3);
    size_t i;
    for (i = 0; i < 7 && f_name[i].c != c && f_name[i].c != NULL; i++) {
    }
    f_name[i].c = c;
    copy(f_name[i].cs, sizeof f_name[i].cs, slice_make(cs, strcspn(cs, ":")));
    tc_send(&w->e, c, line);
    f_sync(w, c);
}

static void f_close(tclient *c)
{
    size_t i;
    for (i = 0; i < 8; i++)
        if (f_name[i].c == c)
            f_name[i].c = NULL;
    tc_close(c);
}

/* The same, given up to two seconds of simulated time. */
static int f_expect(sw *w, tclient *c, const char *prefix, char *out, size_t cap)
{
    int i;
    for (i = 0; i < 40; i++) {
        f_sync(w, c);
        if (f_take(c, prefix, out, cap))
            return 1;
        run(w, 50);
    }
    return 0;
}

/* A text of locale/ with its values. The last eight are kept. */
static const char *txt(const char *fmt, ...) TEXT_PRINTF(1, 2);
static const char *txt(const char *fmt, ...)
{
    static char kept[8][1200];
    static unsigned next;
    char *s = kept[next++ % 8u];
    va_list ap;
    va_start(ap, fmt);
    (void)text_vsnprintf(s, sizeof kept[0], fmt, ap);
    va_end(ap);
    return s;
}

/* A private message to `to` that begins with text. */
static int f_told(sw *w, tclient *c, const char *from, const char *to, const char *text)
{
    char line[1200];
    return f_expect(w, c, txt("#TM%s:%s:%s", from, to, text), line, sizeof line);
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
    f_send(w, &fa, "%EIDW_GND:21800:3:100:5:53.42640:-6.24990:0");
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
    f_send(w, &fa, "#TMEIDW_GND:SIM102:hello there");
    run(w, 200);
    T_ASSERT(o2.messages == 1);
    T_EQ_STR(o2.text, "hello there");
    /* what a radio hears, broadcasts and weather are not for them */
    c_say(twr, 0, 118600, "anyone there");
    f_send(w, &fa, "#TMEIDW_GND:@21800:hello all");
    run(w, 500);
    T_ASSERT(o1.messages == 1 && o2.messages == 1 && o3.messages == 0);
    /* queries of plaintext clients */
    f_send(w, &fa, "$CQEIDW_GND:SIM101:RN");
    run(w, 200);
    T_ASSERT(o1.messages == 2 && o1.type == V2_MSG_QUERY);
    f_send(w, &fa, "$CQEIDW_GND:SIM101:CAPS");
    T_ASSERT(f_expect(w, &fa, "$CRSIM101:EIDW_GND:CAPS:", line, sizeof line));
    T_ASSERT(strstr(line, "ACCONFIG=1") != NULL);

    T_CASE("virtual sessions: flight plans");
    T_EQ_INT(v2s_fp_set_fields(s1, slice_cstr("I:B738/L:420:EIDW:0:0:35000:EGLL:1:0:2:0:EGKK:/V/:DCT LIFFY"), 1), 0);
    v2s_fp_announce(s1);
    run(w, 200);
    T_EQ_STR(twr->fp_cs, "SIM101");
    T_EQ_STR(twr->fp_route, "DCT LIFFY");
    T_ASSERT(f_expect(w, &fa, "$FPSIM101:*A:I:B738/L:", line, sizeof line));
    f_send(w, &fa, "$AMEIDW_GND:SERVER:SIM101:I:B738/L:420:EIDW:0:0:24000:EGCC:1:0:2:0:EGKK:/V/:DCT NEVRI");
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
    v2srv_drain(w->v, TR(server_notice_shutting_down));
    {
        world_info in;
        memset(&in, 0, sizeof in);
        in.kind = V2_ROLE_PILOT;
        snprintf(in.label, sizeof in.label, "SIM109");
        T_ASSERT(v2s_virtual_open(w->v, &v_ops, &o2, &in) == NULL);
    }
    w_stop(w);
    T_EQ_INT(o1.closed, 1);
    f_close(&fa);
    w_free(w);
}

/* ---- the sweatbox --------------------------------------------------------------------- */

#define DIR_FIX "tests/fixtures/sweatbox/"

static char *fixture(const char *name, size_t *n)
{
    char path[128];
    FILE *f;
    char *p = NULL;
    snprintf(path, sizeof path, DIR_FIX "%s", name);
    *n = 0;
    f = fopen(path, "rb");
    T_ASSERT(f != NULL);
    if (f == NULL)
        return NULL;
    if ((p = malloc(65536)) != NULL)
        *n = fread(p, 1, 65535, f);
    fclose(f);
    if (p != NULL)
        p[*n] = '\0';
    return p;
}

/* What the server answered: its lines, "|" after each. Returns the kind of
 * the last one. */
static char ans[65536];

static int answer(sw *w, ucl *t, uint32_t id, unsigned ms)
{
    const sbxc_line *l[SBXC_LINES];
    size_t n, i, k = 0;
    int kind = -1;
    unsigned step;
    ans[0] = '\0';
    if (id == 0)
        return -1;
    for (step = 0; step < ms && sbxc_pending(t->s, id); step += 50)
        run(w, 50);
    n = sbxc_lines(t->s, 0, l, SBXC_LINES);
    for (i = 0; i < n; i++)
        if (l[i]->cmd == id && l[i]->kind != 0) {
            k += (size_t)snprintf(ans + k, sizeof ans - k, "%s|", l[i]->text);
            if (k >= sizeof ans)
                k = sizeof ans - 1u;
            kind = l[i]->kind;
        }
    return kind;
}

static int cmd_ac(sw *w, ucl *t, uint64_t ac, const char *line)
{
    return answer(w, t, sbxc_command(t->s, t->c, ac, line, w_ms(w)), 14000);
}

static int cmd(sw *w, ucl *t, const char *line) { return cmd_ac(w, t, 0, line); }

static int put_file(sw *w, ucl *t, int kind, const char *name, const char *p, size_t n)
{
    return answer(w, t, sbxc_upload(t->s, t->c, kind, name, p, n, w_ms(w)), 60000);
}

static int put_fixture(sw *w, ucl *t, int kind, const char *file, const char *name)
{
    size_t n;
    char *p = fixture(file, &n);
    int r = put_file(w, t, kind, name, p, n);
    free(p);
    return r;
}

static uint64_t desk_of(sw *w)
{
    uint64_t id = 0;
    return fsd_id_of(w->e.srv, slice_cstr("SWEATBOX"), &id) == 0 ? id : 0;
}

/* A line that came without being asked for (report, notice, another's command). */
static int heard(ucl *t, int kind, const char *text)
{
    const sbxc_line *l[SBXC_LINES];
    size_t n = sbxc_lines(t->s, 0, l, SBXC_LINES), i;
    for (i = 0; i < n; i++)
        if (l[i]->cmd == 0 && l[i]->kind == kind && strstr(l[i]->text, text) != NULL)
            return 1;
    return 0;
}

static int count_notices(ucl *t, const char *text)
{
    const sbxc_line *l[SBXC_LINES];
    size_t n = sbxc_lines(t->s, 0, l, SBXC_LINES), i;
    int k = 0;
    for (i = 0; i < n; i++)
        k += l[i]->kind == V2_SBX_R_NOTICE && strstr(l[i]->text, text) != NULL;
    return k;
}

/* Until so many sessions run: files come from the store on a worker's time. */
static int sessions(sw *w, size_t n)
{
    long long until = loop_now_ms() + PATIENCE_MS;
    while (w->v->sbx->nss != n && loop_now_ms() < until)
        run(w, 50);
    return w->v->sbx->nss == n;
}

static const v2_sbx_aircraft *ac_at(ucl *t, size_t i)
{
    const sbxc_view *v = sbxc_get(t->s);
    return i < v->nac ? &v->ac[i] : NULL;
}

/* An airport and a scenario on the server, and the client in a session with them. */
static void morning(sw *w, ucl *t)
{
    T_EQ_INT(put_fixture(w, t, V2_SBX_F_AIRPORT, "EIDW.apt", "EIDW Dublin.apt"), V2_SBX_R_OK);
    T_EQ_INT(put_fixture(w, t, V2_SBX_F_SCENARIO, "EIDW.air", "EIDW morning.air"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, t, "scenario eidw morning"), V2_SBX_R_OK);
}

/* The simulated aircraft with that session id, as the server has it. */
static const sb_plane *plane_of(const sw *w, uint64_t id)
{
    const sbox *b = w->v->sbx;
    size_t i, k;
    for (i = 0; i < b->nss; i++)
        for (k = 0; k < b->ss[i].npl; k++)
            if (b->ss[i].pl[k]->s != NULL && b->ss[i].pl[k]->s->id == id)
                return b->ss[i].pl[k];
    return NULL;
}

/* Its operator's record has the motion of one of its last steps, the same as the network got; and a map that draws by it
 * (gui/sbxpose.h) has it where it is. at: that map's last frame. */
static void record_moves(sw *w, ucl *t, uint64_t id, sbp_pose *at, uint32_t *t0, int *records)
{
    const sb_plane *p = plane_of(w, id);
    const v2_sbx_aircraft *a = sbxc_aircraft(t->s, id);
    v2_motion m;
    v2_pose now;
    sbp_pose was = *at;
    sbp_frame f;
    int32_t old;
    T_ASSERT(p != NULL && a != NULL && v2_sbx_motion(a, &m));
    if (p == NULL || a == NULL)
        return;
    f.dt = 0.1;
    f.net_ms = v2c_network_ms(t->c, w->sm.now);
    f.magvar = 0.0;
    f.paused = 0;
    old = v2_time_diff(f.net_ms, m.t0);
    T_ASSERT(old >= -50 && old < 1500);
    if (m.t0 == p->m.t0) {
        T_ASSERT(m.hdg == p->m.hdg && m.vn == p->m.vn && m.ve == p->m.ve && m.yaw_rate == p->m.yaw_rate &&
                 m.acc_along == p->m.acc_along && m.flags == p->m.flags && m.alt == p->m.alt);
    }
    *records += m.t0 != *t0;
    *t0 = m.t0;
    (void)sbp_step(at, was.id == id ? &was : NULL, a, &f);
    v2_model(&p->m, f.net_ms, &now);
    T_ASSERT(sbx_dist_ft(at->at, (sbx_pt){now.lat * 360.0 / 4294967296.0 - 90.0, (int32_t)now.lon * 360.0 / 4294967296.0}) < 8.0);
}

/* A controller enters something about it, for the controllers around. */
static void enter(sw *w, ucl *t, uint64_t ac, int op, const char *value)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_ATC_DATA);
    m.u.atc_data.to.kind = V2_DEST_ATC_NEARBY;
    m.u.atc_data.op = (uint8_t)op;
    m.u.atc_data.target = ac;
    m.u.atc_data.argc = 1;
    m.u.atc_data.argv[0] = slice_cstr(value);
    T_EQ_INT(v2c_send(t->c, &m), 0);
    run(w, 1200);
}

static void clearance_told(sw *w, ucl *ins, ucl *stu, tclient *fs, uint64_t id)
{
    const v2_sbx_aircraft *a = sbxc_aircraft(ins->s, id);
    T_ASSERT(a != NULL);
    if (a == NULL)
        return;
    T_EQ_INT(a->clearance, V2_SBX_CLR_WAITS);
    T_EQ_STR(a->clr, "");
    T_ASSERT(a->atc_squawk == 0 && a->atc_temp_ft == 0 && a->atc_cruise_ft == 0);
    enter(w, stu, id, V2_ATC_BEACON, "4321");
    enter(w, stu, id, V2_ATC_TEMP_ALT, "050"); /* hundreds of feet from one client, feet from another */
    enter(w, stu, id, V2_ATC_FINAL_ALT, "35000");
    a = sbxc_aircraft(ins->s, id);
    T_EQ_INT(a->atc_squawk, 4321);
    T_EQ_INT(a->atc_temp_ft, 5000);
    T_EQ_INT(a->atc_cruise_ft, 35000);
    T_EQ_INT(a->clearance, V2_SBX_CLR_WAITS); /* they are for the others to see: nothing was done */
    T_ASSERT(a->squawk != 4321 && a->cruise_ft == 28000);
    f_send(w, fs, "$CQEIDW_TWR:@94835:TA:EIN123:FL60");
    f_send(w, fs, "#PCEIDW_TWR:@94835:CCP:BC:EIN123:4322");
    run(w, 1200);
    a = sbxc_aircraft(ins->s, id);
    T_EQ_INT(a->atc_squawk, 4322);
    T_EQ_INT(a->atc_temp_ft, 6000);
    enter(w, stu, id, V2_ATC_BEACON, "4398"); /* no code */
    enter(w, stu, id, V2_ATC_TEMP_ALT, "0");
    enter(w, stu, stu->c != NULL ? id + 1u : 0, V2_ATC_FINAL_ALT, "100"); /* about nobody */
    a = sbxc_aircraft(ins->s, id);
    T_ASSERT(a->atc_squawk == 0 && a->atc_temp_ft == 0 && a->atc_cruise_ft == 35000);

    T_EQ_INT(cmd_ac(w, ins, id, "clr cm 5000 expect fl350 10 sq 4321"), V2_SBX_R_OK);
    run(w, 1200);
    a = sbxc_aircraft(ins->s, id);
    T_EQ_INT(a->clearance, V2_SBX_CLR_GIVEN);
    T_EQ_STR(a->clr, "cm 5000 expect FL350 10 sq 4321");
    T_EQ_INT(a->squawk, 4321);
    T_EQ_INT(cmd_ac(w, ins, id, "clr cm 6000 sq 7700"), V2_SBX_R_ERROR);
    run(w, 1200);
    T_EQ_STR(sbxc_aircraft(ins->s, id)->clr, "cm 5000 expect FL350 10 sq 4321");
    T_EQ_INT(cmd_ac(w, ins, id, "clr off"), V2_SBX_R_OK);
    run(w, 1200);
    T_EQ_INT(sbxc_aircraft(ins->s, id)->clearance, V2_SBX_CLR_WAITS);
}

static void test_session(void)
{
    sw *w = w_new(21);
    ucl *ins, *stu;
    tclient fs;
    const sbxc_view *v;
    const v2_sbx_aircraft *ac;
    const v2c_aircraft *seen;
    char line[512], cs[16];
    uint64_t id;
    sbx_apt apt;
    double d0, d1, la0 = 0.0, lo0 = 0.0;
    size_t i;
    int moving = 0, records = 0;
    uint32_t t0 = 0;
    sbp_pose at;
    memset(&at, 0, sizeof at);
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w_server(w);
    ins = w_client(w, CID_INS, "EIDW_I_TWR", V2_ROLE_ATC, 8, 1);
    stu = w_client(w, CID_STU, "EIDW_GND", V2_ROLE_ATC, 5, 0);
    c_atc(ins, 53.4264, -6.2499, 4, 118700);
    c_atc(stu, 53.4264, -6.2499, 3, 121800);
    login_atc(&w->e, &fs, "EIDW_TWR", CID_STU2, 5);
    run(w, 200);
    f_send(w, &fs, "%EIDW_TWR:18600:4:100:5:53.42640:-6.24990:0");
    run(w, 1000);

    T_CASE("sweatbox: files, and a session from them");
    v = sbxc_get(ins->s);
    T_EQ_INT(v->state, SBXC_READY);
    T_ASSERT(v->server.may_operate && !v->server.may_admin && v->server.forced && v->server.min_rating == 8);
    T_EQ_INT(cmd(w, ins, "add i l j 28l 8"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, T(server_sweatbox_session_in_none_open)) != NULL);
    T_EQ_INT(put_fixture(w, ins, V2_SBX_F_AIRPORT, "EIDW.apt", "EIDW Dublin.apt"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, T(server_sweatbox_upload_read_apt)) != NULL);
    T_EQ_INT(put_fixture(w, ins, V2_SBX_F_SCENARIO, "EIDW.air", "EIDW morning.air"), V2_SBX_R_OK);
    v = sbxc_get(ins->s);
    T_EQ_INT((long long)v->nfiles, 2);
    T_ASSERT(strcmp(v->files[0].name, "EIDW Dublin") == 0 && strcmp(v->files[0].icao, "EIDW") == 0);
    T_ASSERT(v->files[0].mine && v->files[0].owner_cid == CID_INS);
    T_ASSERT(strcmp(v->files[1].name, "EIDW morning") == 0 && v->files[1].aircraft == 6 &&
             strcmp(v->files[1].icao, "EIDW") == 0);
    T_EQ_INT(cmd(w, ins, "scenario eidw morning"), V2_SBX_R_OK); /* with the airport it is for */
    run(w, 500);
    v = sbxc_get(ins->s);
    T_ASSERT(v->nsessions == 1 && v->current == v->sessions[0].id && v->sessions[0].mine && v->sessions[0].paused);
    T_ASSERT(strcmp(v->sessions[0].icao, "EIDW") == 0 && v->sessions[0].freq_khz == 136975);
    T_EQ_STR(v->sessions[0].operators, "EIDW_I_TWR");
    T_ASSERT(v->airport != NULL && sbx_airport_read(slice_make(v->airport, v->airport_len), &apt, NULL, NULL) == 0);
    T_ASSERT(sbx_apt_find(&apt, SBX_RUNWAY, "28L", NULL) >= 0);
    sbx_apt_free(&apt);
    T_ASSERT(v->nac >= 3); /* the others come later */
    T_EQ_INT((long long)(v->nac + v->sessions[0].waiting), 6);

    T_CASE("sweatbox: the aircraft are on the network like anyone");
    ac = sbxc_by_callsign(ins->s, "EIN123");
    T_ASSERT(ac != NULL);
    if (ac == NULL)
        goto out;
    id = ac->session;
    run(w, 3000);
    seen = v2c_find_session(stu->c, id);
    T_ASSERT(seen != NULL && seen->have_state);
    T_EQ_STR(v2c_callsign(stu->c, id, NULL), "EIN123");
    T_ASSERT(strcmp(stu->fp_type, "") != 0);
    T_ASSERT(f_expect(w, &fs, "$FPEIN123:*A:I:A320:", line, sizeof line));
    T_ASSERT(strstr(line, ":EIDW:") != NULL && strstr(line, ":EGLL:") != NULL);
    T_ASSERT(strstr(line, "NUGRA1A NUGRA L10 HON") != NULL);
    T_ASSERT(f_expect(w, &fs, "@S:EIN123:2000:1:53.4255", line, sizeof line));

    T_CASE("sweatbox: commands, their answers, and what moves");
    T_EQ_INT(cmd(w, ins, "un; EIN123, taxi f b4 28l; info"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, "EIN123 A320") != NULL &&
             strstr(ans, txt(T(server_sweatbox_aircraft_plan), "IFR", "EIDW", "EGLL", 24000)) != NULL);
    d0 = sbxc_by_callsign(ins->s, "EIN123")->lat_e7 / 1e7;
    for (i = 0; i < 300; i++) {
        const v2c_aircraft *a;
        v2_pose q;
        double la, lo;
        run(w, 100);
        record_moves(w, ins, id, &at, &t0, &records);
        a = v2c_find_session(stu->c, id);
        T_ASSERT(a != NULL);
        if (a == NULL || v2c_pose(stu->c, a, w->sm.now, &q) != 0)
            continue;
        la = q.lat * 360.0 / 4294967296.0 - 90.0;
        lo = (int32_t)q.lon * 360.0 / 4294967296.0;
        if (la0 != 0.0) { /* no further in a tenth of a second than at 40 knots, and it is on its way */
            double ft = sbx_dist_ft((sbx_pt){la0, lo0}, (sbx_pt){la, lo});
            T_ASSERT(ft < 7.0);
            moving += ft > 0.5;
        }
        la0 = la;
        lo0 = lo;
    }
    T_ASSERT(moving > 50);
    T_ASSERT(records >= 25 && records <= 40); /* one each second, and when what it does changes */
    d1 = sbxc_by_callsign(ins->s, "EIN123")->lat_e7 / 1e7;
    T_ASSERT(d0 != d1);
    ac = sbxc_by_callsign(ins->s, "EIN123");
    T_ASSERT(ac->todo[0] != '\0' && ac->on_ground);
    { /* and the way it taxies, for the operator's map */
        const v2_sbx_route *way = sbxc_route(ins->s, id);
        double end = 1e9;
        T_ASSERT(way != NULL && ac->way != 0 && ac->way_ft > 100);
        if (way != NULL) {
            const v2_sbx_point *p = &way->point[way->npoint - 1u];
            unsigned was = way->way;
            T_ASSERT(way->npoint > 3 && way->nhold == 1 && way->length_ft > ac->way_ft);
            T_EQ_STR(way->hold[0].name, "28L");
            T_EQ_INT(ac->way_held, 1);
            end = sbx_dist_ft((sbx_pt){p->lat_e7 / 1e7, p->lon_e7 / 1e7}, (sbx_pt){53.42147, -6.27251});
            T_ASSERT(end < 500.0); /* onto the runway from B4 */
            T_EQ_INT(cmd_ac(w, ins, id, "taxi f b b7 28l hs b"), V2_SBX_R_OK);
            way = sbxc_route(ins->s, id);
            T_ASSERT(way != NULL && way->way != was && way->nhold == 2);
        }
    }
    T_EQ_INT(cmd_ac(w, ins, id, "sq 3401"), V2_SBX_R_OK);
    T_EQ_INT((long long)sbxc_by_callsign(ins->s, "EIN123")->squawk, 3401);
    T_EQ_INT(cmd(w, ins, "RYR45P, sq 2001; nonsense; EIN123, hold; p"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(TN(server_sweatbox_answer_not_done, 2),
                             txt("%s %s", txt(T(server_sweatbox_answer_unknown_command), "nonsense"),
                                 T(server_sweatbox_hint_see_help)), 2)) != NULL);
    T_EQ_INT(cmd(w, ins, "BAW1, hold"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_aircraft_unknown), "BAW1")) != NULL);
    T_EQ_INT(cmd(w, ins, "taxi f"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_aircraft_which), "taxi f")) != NULL);

    T_CASE("sweatbox: what controllers do to an aircraft");
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_QUERY);
        m.u.query.to.kind = V2_DEST_SESSION;
        m.u.query.to.session = id;
        m.u.query.kind = V2_Q_COM1;
        i = (size_t)stu->msgs[V2_MSG_REPLY];
        T_EQ_INT(v2c_send(stu->c, &m), 0);
        run(w, 500);
        T_EQ_INT(stu->msgs[V2_MSG_REPLY], (int)i + 1);
        v2_msg_init(&m, V2_MSG_PLANE_INFO_REQUEST);
        m.u.pir.to = id;
        i = (size_t)stu->msgs[V2_MSG_PLANE_INFO];
        T_EQ_INT(v2c_send(stu->c, &m), 0);
        run(w, 500);
        T_EQ_INT(stu->msgs[V2_MSG_PLANE_INFO], (int)i + 1);
    }
    f_send(w, &fs, "$CQEIDW_TWR:EIN123:RN");
    T_ASSERT(f_expect(w, &fs, "$CREIN123:EIDW_TWR:RN:Sweatbox", line, sizeof line));
    f_send(w, &fs, "$AMEIDW_TWR:SERVER:EIN123:I:A21N:420:EIDW:0:0:28000:LFPG:1:0:2:0::/V/ CHANGED:DCT DVL");
    run(w, 1500);
    ac = sbxc_by_callsign(ins->s, "EIN123");
    T_ASSERT(strcmp(ac->type, "A21N") == 0 && strcmp(ac->arr, "LFPG") == 0 && strcmp(ac->route, "DCT DVL") == 0 &&
             ac->cruise_ft == 28000);
    T_ASSERT(heard(ins, V2_SBX_R_NOTICE, txt(T(server_sweatbox_notice_amended), "EIDW_TWR", "EIN123")));
    c_say(stu, id, 0, "request pushback time");
    run(w, 1000);
    T_ASSERT(heard(ins, V2_SBX_R_NOTICE,
                   txt(T(server_sweatbox_notice_message), "EIDW_GND", "EIN123", "request pushback time")));
    T_ASSERT(strstr(stu->texts, "EIN123>") == NULL);

    T_CASE("sweatbox: an IFR clearance, and what the student entered for it in their own client");
    clearance_told(w, ins, stu, &fs, id);

    T_CASE("sweatbox: what it says when it goes and comes");
    T_EQ_INT(cmd(w, ins, "EIN123, del"), V2_SBX_R_OK);
    run(w, 1000);
    T_ASSERT(sbxc_by_callsign(ins->s, "EIN123") == NULL);
    T_ASSERT(stu->unbound == id && stu->unbind_reason == V2_UNBIND_LOGOFF);
    T_ASSERT(f_expect(w, &fs, "#DPEIN123", line, sizeof line));
    i = sbxc_get(ins->s)->nac;
    T_EQ_INT(cmd(w, ins, "add i l j 28l 8"), V2_SBX_R_OK);
    run(w, 300);
    T_EQ_INT((long long)sbxc_get(ins->s)->nac, (int)i + 1);
    for (i = 0, ac = NULL; i < sbxc_get(ins->s)->nac; i++)
        ac = strcmp(ac_at(ins, i)->runway, "28L") == 0 && !ac_at(ins, i)->on_ground ? ac_at(ins, i) : ac;
    T_ASSERT(ac != NULL);
    T_ASSERT(ac->exit[0] == '\0' && ac->exit_side == 0); /* where it was told to leave the runway */
    T_ASSERT(ac->cleared_land == 0 && ac->contact[0] == '\0'); /* and what is only noted */
    snprintf(cs, sizeof cs, "%s", ac->callsign);
    snprintf(line, sizeof line, "%s, er", cs);
    T_EQ_INT(cmd(w, ins, line), V2_SBX_R_OK);
    run(w, 1000);
    ac = sbxc_by_callsign(ins->s, cs);
    T_ASSERT(ac != NULL && ac->exit[0] == '\0' && ac->exit_side == 1);
    snprintf(line, sizeof line, "%s, contact tower 118.6; cl 28l", cs);
    T_EQ_INT(cmd(w, ins, line), V2_SBX_R_OK);
    run(w, 1000);
    ac = sbxc_by_callsign(ins->s, cs);
    T_ASSERT(ac != NULL && ac->cleared_land == 1);
    T_EQ_STR(ac->contact, "TOWER 118.6");
    snprintf(line, sizeof line, "%s, exit %s", cs, "b2");
    T_EQ_INT(cmd(w, ins, line), V2_SBX_R_OK);
    run(w, 1000);
    ac = sbxc_by_callsign(ins->s, cs);
    T_ASSERT(ac != NULL);
    T_EQ_STR(ac->exit, "B2");
    T_ASSERT(ac->waits == V2_SBX_WAITS_NO && ac->waits_s == -1); /* a server that does not say has 0 there */

    T_CASE("sweatbox: who waits for an instruction, and since when");
    T_EQ_INT(cmd(w, ins, "add i s p @GA1 C172"), V2_SBX_R_OK);
    run(w, 300);
    for (i = 0, ac = NULL; i < sbxc_get(ins->s)->nac; i++) /* they are in the order of their callsigns */
        ac = strcmp(ac_at(ins, i)->type, "C172") == 0 && ac_at(ins, i)->st == SBX_ST_PARKED ? ac_at(ins, i) : ac;
    T_ASSERT(ac != NULL);
    if (ac == NULL)
        return;
    snprintf(cs, sizeof cs, "%s", ac->callsign);
    T_ASSERT(ac->waits == V2_SBX_WAITS_NO && ac->waits_s == -1);
    snprintf(line, sizeof line, "%s, push", cs);
    T_EQ_INT(cmd(w, ins, line), V2_SBX_R_OK);
    for (i = 0; i < 240; i++) {
        run(w, 1000);
        ac = sbxc_by_callsign(ins->s, cs);
        T_ASSERT(ac != NULL);
        if (ac == NULL || ac->waits != V2_SBX_WAITS_NO)
            break;
    }
    T_ASSERT(ac != NULL && ac->waits == V2_SBX_WAITS_YOU && ac->st == SBX_ST_HOLD);
    if (ac != NULL && ac->waits == V2_SBX_WAITS_YOU) {
        const v2_sbx_session *ses = sbxc_current(ins->s);
        T_ASSERT(ses != NULL && ac->waits_s > 0 && (uint32_t)ac->waits_s + 3u >= ses->elapsed_s && (uint32_t)ac->waits_s <= ses->elapsed_s + 1u);
    }
    T_EQ_INT(cmd(w, ins, "delall"), V2_SBX_R_OK);
    run(w, 1000);
    T_EQ_INT((long long)sbxc_get(ins->s)->nac, 0);
    T_EQ_INT(w->v->nvirtual, 1); /* the desk */

    T_CASE("sweatbox: save, close, resume");
    T_EQ_INT(cmd(w, ins, "add i l j @101; add i l j 28r 10; un"), V2_SBX_R_OK);
    run(w, 500);
    snprintf(cs, sizeof cs, "%s", ac_at(ins, 0)->callsign);
    T_EQ_INT(cmd(w, ins, "save exam 3"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "close"), V2_SBX_R_OK);
    run(w, 1000);
    v = sbxc_get(ins->s);
    T_ASSERT(v->current == 0 && v->nsessions == 0 && v->nac == 0 && v->airport == NULL && v->nfiles == 3);
    T_EQ_INT(w->v->nvirtual, 1);
    T_EQ_INT(cmd(w, ins, "resume Exam 3"), V2_SBX_R_OK);
    run(w, 1000);
    v = sbxc_get(ins->s);
    T_ASSERT(v->nsessions == 1 && v->nac == 2 && v->sessions[0].paused && v->airport != NULL);
    T_ASSERT(sbxc_by_callsign(ins->s, cs) != NULL);
    T_CASE("sweatbox: resume, the word for saved sessions, and what is said to a pilot");
    T_EQ_INT(cmd(w, ins, "resume own navigation"), V2_SBX_R_ERROR); /* no aircraft is meant, and no session has that name */
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_file_resume_pilot), "own navigation")) != NULL);
    T_EQ_INT(cmd_ac(w, ins, ac_at(ins, 1)->session, "resume own navigation"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, T(sweatbox_fms_no_data)) != NULL || strstr(ans, T(sweatbox_refused_not_airborne)) != NULL);
    T_EQ_INT(cmd_ac(w, ins, ac_at(ins, 1)->session, "resume exam 3"), V2_SBX_R_OK);
    run(w, 500);
    T_EQ_INT(cmd(w, ins, "rm saved exam 3"), V2_SBX_R_OK);
    run(w, 500);
    T_EQ_INT((long long)sbxc_get(ins->s)->nfiles, 2);
out:
    f_close(&fs);
    w_free(w);
}

/* The fixtures in the library, as if they had always been there. */
static void sw_file_seed(sw *w)
{
    ucl *t;
    int mode = w->v->cfg.sweatbox;
    w->v->cfg.sweatbox = V2SRV_SBX_ON;
    (void)sb_switch(w->v->sbx, 1);
    t = w_client(w, CID_INS2, "SEED", V2_ROLE_ATC, 8, 1);
    T_EQ_INT(put_fixture(w, t, V2_SBX_F_AIRPORT, "EIDW.apt", "EIDW Dublin.apt"), V2_SBX_R_OK);
    T_EQ_INT(put_fixture(w, t, V2_SBX_F_SCENARIO, "EIDW.air", "EIDW morning.air"), V2_SBX_R_OK);
    v2c_stop(t->c, w->sm.now);
    run(w, 1000);
    w->v->cfg.sweatbox = mode;
    (void)sb_switch(w->v->sbx, 0);
    w->v->sbx->desk_until = w->v->now_ms;
    run(w, 1500);
}

/* Everything by text from a controller client on plaintext FSD, from the switch on. */
static void f_text(sw *w, tclient *c, const char *from, const char *to, const char *text)
{
    char b[1200];
    snprintf(b, sizeof b, "#TM%s:%s:%s", from, to, text);
    f_send(w, c, b);
}

static void test_text(void)
{
    sw *w = w_new(22);
    ucl *adm, *stu;
    tclient fi, fs;
    char line[1024], cs[16], b[128];
    uint64_t id;
    int i, n;
    w->cfg.sweatbox = V2SRV_SBX_AUTO;
    w_server(w);
    sw_file_seed(w);
    adm = w_client(w, CID_ADMIN, "EIDW_ADM", V2_ROLE_ATC, 12, 0);
    stu = w_client(w, CID_STU, "EIDW_GND", V2_ROLE_ATC, 5, 0);
    c_atc(stu, 53.4264, -6.2499, 3, 121800);
    login_atc(&w->e, &fi, "EIDW_I", CID_INS, 8);
    login_atc(&w->e, &fs, "EIDW_TWR", CID_STU2, 5);
    run(w, 200);
    f_send(w, &fi, "%EIDW_I:99998:0:100:8:53.42640:-6.24990:0");
    f_send(w, &fs, "%EIDW_TWR:18600:4:100:5:53.42640:-6.24990:0");
    run(w, 1000);

    T_CASE("sweatbox by text: off, an administrator calls the desk and switches it on");
    T_ASSERT(desk_of(w) == 0);
    f_text(w, &fi, "EIDW_I", "SWEATBOX", "sweatbox on"); /* not an administrator: nobody there */
    run(w, 500);
    T_ASSERT(desk_of(w) == 0);
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_LABEL_SEARCH);
        m.u.search.query_id = 1;
        m.u.search.label = slice_cstr("SWEATBOX");
        m.u.search.max = 1;
        T_EQ_INT(v2c_send(stu->c, &m), 0);
        run(w, 500);
        T_EQ_INT(stu->label_count, 0);
        T_EQ_INT(v2c_send(adm->c, &m), 0);
        run(w, 500);
        T_EQ_INT(adm->label_count, 1);
    }
    id = adm->label_first;
    c_say(adm, id, 0, "sweatbox");
    run(w, 500);
    T_ASSERT(strstr(adm->texts, txt("SWEATBOX>%s %s %s|", T(server_sweatbox_off),
                                    txt(T(server_sweatbox_power_rating), "8 (I1)"),
                                    T(server_sweatbox_power_switch_on))) != NULL);
    c_say(adm, id, 0, "sweatbox on");
    run(w, 500);
    T_ASSERT(strstr(adm->texts, txt("SWEATBOX>%s|", T(server_sweatbox_power_is_on))) != NULL);
    T_ASSERT(store_config_get(w->db, "sweatbox.enabled", b, sizeof b) == 0 && strcmp(b, "1") == 0);

    T_CASE("sweatbox by text: a whole session of an instructor on plaintext FSD");
    f_text(w, &fi, "EIDW_I", "SWEATBOX", "help");
    T_ASSERT(f_told(w, &fi, "SWEATBOX", "EIDW_I", T(server_sweatbox_help_how)));
    for (n = 1; f_take(&fi, "#TMSWEATBOX:EIDW_I:", line, sizeof line) && n < 100; n++)
        T_ASSERT(strlen(line) < 220);
    T_ASSERT(n >= 3 && n <= 6);
    f_text(w, &fi, "EIDW_I", "SWEATBOX", "files");
    T_ASSERT(f_told(w, &fi, "SWEATBOX", "EIDW_I", txt("%s EIDW Dublin", T(server_sweatbox_file_airports))));
    f_text(w, &fi, "EIDW_I", "SWEATBOX", "airport EIDW");
    T_ASSERT(f_told(w, &fi, "SWEATBOX", "EIDW_I",
                    txt("%s 10L/28R", txt(T(server_sweatbox_airport_runways), "EIDW Dublin"))));
    f_text(w, &fi, "EIDW_I", "SWEATBOX", "add i l j @101; un");
    run(w, 1000);
    T_ASSERT(w->v->sbx->ss != NULL && w->v->sbx->ss->npl == 1 && w->v->sbx->ss->pl[0]->s != NULL);
    if (w->v->sbx->ss == NULL || w->v->sbx->ss->npl != 1)
        goto out;
    snprintf(cs, sizeof cs, "%s", w->v->sbx->ss->pl[0]->s->label);
    snprintf(b, sizeof b, "@N:%s:", cs);
    T_ASSERT(f_expect(w, &fs, b, line, sizeof line) || f_expect(w, &fs, "@S:", line, sizeof line));
    snprintf(b, sizeof b, "%s, taxi f b4 28l", cs);
    f_text(w, &fi, "EIDW_I", "@36975", b); /* on its frequency, though it has not tuned it in */
    snprintf(b, sizeof b, "#TM%s:@36975:", cs);
    T_ASSERT(f_expect(w, &fi, b, line, sizeof line)); /* the aircraft says what it does now */
    for (i = 0; line[i]; i++)
        line[i] = (char)(line[i] >= 'A' && line[i] <= 'Z' ? line[i] + 32 : line[i]);
    T_ASSERT(strstr(line, "taxi") != NULL && strstr(line, "28l") != NULL);
    f_text(w, &fi, "EIDW_I", cs, "sq 3401; nonsense"); /* in private to it */
    T_ASSERT(f_told(w, &fi, cs, "EIDW_I", txt(T(server_sweatbox_answer_unknown_command), "nonsense")));
    T_EQ_INT(sbx_sim_find(w->v->sbx->ss->sim, cs)->squawk, 3401);
    f_text(w, &fi, "EIDW_I", "SWEATBOX", "list");
    snprintf(b, sizeof b, "#TMSWEATBOX:EIDW_I:%s ", cs);
    T_ASSERT(f_expect(w, &fi, b, line, sizeof line));

    T_CASE("sweatbox by text: what is not a command goes where it always went, and students hear none of it");
    f_send(w, &fs, "%EIDW_TWR:18600:4:100:5:53.42640:-6.24990:0");
    f_text(w, &fi, "EIDW_I", "@36975", "good morning everybody");
    run(w, 500);
    f_text(w, &fi, "EIDW_I", "@18600", "EIDW_TWR, are you ready");
    T_ASSERT(f_expect(w, &fs, "#TMEIDW_I:@18600:EIDW_TWR, are you ready", line, sizeof line));
    f_sync(w, &fs);
    T_ASSERT(strstr(fs.in, "taxi f b4") == NULL && strstr(fs.in, "nonsense") == NULL);
    T_ASSERT(strstr(stu->texts, "taxi") == NULL && strstr(stu->texts, "3401") == NULL);
    T_ASSERT(strstr(stu->texts, "good morning everybody") != NULL); /* FSD sends text on a frequency to all in range */
    f_text(w, &fs, "EIDW_TWR", "@36975", "EIN1, hold"); /* a student's is no command */
    T_ASSERT(f_expect(w, &fi, "#TMEIDW_TWR:@36975:EIN1, hold", line, sizeof line));
    f_text(w, &fs, "EIDW_TWR", "SWEATBOX", "delall");
    T_ASSERT(f_told(w, &fs, "SWEATBOX", "EIDW_TWR", txt(T(server_sweatbox_power_rating_low), "8 (I1)")));
    T_EQ_INT((long long)w->v->sbx->ss->npl, 1);

    T_CASE("sweatbox by text: another instructor with the frequency hears it all");
    {
        ucl *in2 = w_client(w, CID_INS2, "EIDW_I2", V2_ROLE_ATC, 8, 0);
        c_atc(in2, 53.4264, -6.2499, 0, 136975);
        run(w, 500);
        snprintf(b, sizeof b, "%s, hold", cs);
        f_text(w, &fi, "EIDW_I", "@36975", b);
        run(w, 1000);
        T_ASSERT(strstr(in2->texts, b) != NULL);
        c_say(in2, 0, 136975, b); /* not let in: nothing but text */
        T_ASSERT(f_expect(w, &fi, "#TMEIDW_I2:@36975:", line, sizeof line));
        f_text(w, &fi, "EIDW_I", "SWEATBOX", "allow EIDW_I2");
        T_ASSERT(f_told(w, &fi, "SWEATBOX", "EIDW_I", txt(T(server_sweatbox_session_allowed), "EIDW_I2")));
        run(w, 300);
        T_ASSERT(strstr(in2->texts, txt("SWEATBOX>%s|", txt(T(server_sweatbox_session_invited), "EIDW_I",
                                                             w->v->sbx->ss->name, (unsigned)w->v->sbx->ss->id))) != NULL);
        snprintf(b, sizeof b, "%s, res", cs);
        c_say(in2, 0, 136975, b);
        /* the sender of the last one listens here */
        T_ASSERT(f_expect(w, &fi, "#TMEIDW_I2:@36975:", line, sizeof line));
        T_ASSERT(strstr(line, ", res") != NULL);
    }
    T_CASE("sweatbox by text: save, close, resume, off");
    f_text(w, &fi, "EIDW_I", "SWEATBOX", "save day one");
    T_ASSERT(f_told(w, &fi, "SWEATBOX", "EIDW_I", txt(T(server_sweatbox_file_saved_as), "day one", "day one")));
    f_text(w, &fi, "EIDW_I", "SWEATBOX", "close");
    T_ASSERT(f_told(w, &fi, "SWEATBOX", "EIDW_I", T(server_sweatbox_session_closed)));
    f_text(w, &fi, "EIDW_I", "SWEATBOX", "resume day one");
    T_ASSERT(f_expect(w, &fi, "#TMSWEATBOX:EIDW_I:2: day one, EIDW", line, sizeof line));
    snprintf(b, sizeof b, "%s, info", cs);
    f_text(w, &fi, "EIDW_I", "SWEATBOX", b);
    snprintf(b, sizeof b, "#TM%s:EIDW_I:%s ", cs, cs);
    T_ASSERT(f_expect(w, &fi, "#TM", line, sizeof line));
    c_say(adm, id, 0, "sweatbox rating 11");
    run(w, 500);
    T_ASSERT(strstr(adm->texts, txt(T(server_sweatbox_power_rating_set), "11 (SUP)")) != NULL);
    f_text(w, &fi, "EIDW_I", "SWEATBOX", "delall");
    T_ASSERT(f_told(w, &fi, "SWEATBOX", "EIDW_I", txt(T(server_sweatbox_power_rating_low), "11 (SUP)")));
    c_say(adm, id, 0, "sweatbox off");
    run(w, 1000);
    T_ASSERT(strstr(adm->texts, txt("SWEATBOX>%s|", T(server_sweatbox_off))) != NULL);
    T_ASSERT(w->v->sbx->ss == NULL && w->v->nvirtual == 1);
    for (i = 0; i < 13; i++)
        run(w, 50000);
    T_EQ_INT(w->v->nvirtual, 0); /* and the desk goes too */
out:
    f_close(&fi);
    f_close(&fs);
    w_free(w);
}

/* What comes back to a line of a chat, one line after another, in ans; how many. */
static int chat(sw *w, tclient *c, const char *to, const char *text)
{
    char line[1024], pre[2][32];
    session *s = registry_find(w->e.srv->reg, slice_cstr("EIDW_I"));
    uint64_t id = 0;
    int n = 0, i, k;
    if (s != NULL)
        fan_init(s->fan, loop_now_ms()); /* a test may type faster than a person can */
    f_sync(w, c);
    c->n = 0;
    ans[0] = '\0';
    f_text(w, c, "EIDW_I", to, text);
    f_sync(w, c); /* the server has read it */
    T_EQ_INT(fsd_id_of(w->e.srv, slice_cstr("EIDW_I"), &id), 0);
    for (i = 0; i < 280; i++) { /* until it is obeyed */
        const sb_client *b;
        run(w, 50);
        b = sb_client_find(w->v->sbx, id);
        if (i > 3 && (b == NULL || b->q == NULL))
            break;
    }
    f_sync(w, c);
    snprintf(pre[0], sizeof pre[0], ":%s:", to[0] == '@' ? to : "EIDW_I");
    for (k = 0; k < 100 && f_take(c, "#TM", line, sizeof line); k++) {
        const char *p = strstr(line, pre[0]);
        if (p == NULL)
            continue;
        n++;
        if (strlen(ans) + strlen(line) + 2u < sizeof ans) {
            snprintf(pre[1], sizeof pre[1], "%.*s", (int)(p - line - 3), line + 3);
            strcat(ans, pre[1]);
            strcat(ans, ">");
            strcat(ans, p + strlen(pre[0]));
            strcat(ans, "|");
        }
    }
    return n;
}

/* No session but a new one, with the scenario in it. */
static void chat_afresh(sw *w, tclient *c)
{
    char b[48];
    int i;
    for (i = 0; w->v->sbx->ss != NULL && i < 20; i++) {
        snprintf(b, sizeof b, "join %u; close", (unsigned)w->v->sbx->ss->id);
        T_ASSERT(chat(w, c, "SWEATBOX", b) >= 1);
    }
    T_ASSERT(chat(w, c, "SWEATBOX", "scenario eidw morning; un") > 1);
    T_ASSERT(w->v->sbx->ss != NULL && sbx_sim_find(w->v->sbx->ss->sim, "EIN123") != NULL);
}

/* What the only session's aircraft does, as the simulation says it. */
static const char *doing(sw *w, const char *callsign)
{
    const sbx_ac *ac = w->v->sbx->ss != NULL ? sbx_sim_find(w->v->sbx->ss->sim, callsign) : NULL;
    if (ac == NULL)
        return "(it is not there)";
    return ac->todo[0] ? txt(T(server_sweatbox_answer_sentences), ac->status, ac->todo) : txt("%s", ac->status);
}

/* What comes back to a word that is no command. */
static const char *unknown_word(const char *word, const char *hint)
{
    return txt("%s %s|", txt(T(server_sweatbox_answer_unknown_command), word), hint);
}

static void test_chat(void)
{
    sw *w = w_new(28);
    ucl *ins;
    tclient fi, ft, fg, fp;
    const sbx_ac *ac;
    char line[1024], text[SBX_HELP_MAX + 64];
    size_t i, k;
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w_server(w);
    ins = w_client(w, CID_ADMIN, "UP", V2_ROLE_ATC, 12, 1);
    login_atc(&w->e, &fi, "EIDW_I", CID_INS, 8);
    run(w, 200);
    f_send(w, &fi, "%EIDW_I:36975:0:100:8:53.42640:-6.24990:0");
    run(w, 500);
    morning(w, ins);
    T_EQ_INT(cmd(w, ins, "close"), V2_SBX_R_OK);
    T_ASSERT(chat(w, &fi, "SWEATBOX", "scenario eidw morning; un") > 1);

    T_CASE("sweatbox by text: each line is answered, once, with what the aircraft does or how the session is");
    T_EQ_INT(chat(w, &fi, "EIN123", "taxi f b4 28l"), 1);
    ac = sbx_sim_find(w->v->sbx->ss->sim, "EIN123");
    T_EQ_INT(ac->st, SBX_ST_TAXI);
    T_ASSERT(strstr(ac->todo, "28L") != NULL && strstr(ac->todo, "F B4") != NULL);
    T_EQ_STR(ans, txt("EIN123>%s|", doing(w, "EIN123")));
    T_EQ_INT(chat(w, &fi, "EIN123", "sq 4321; id"), 1);
    T_EQ_STR(ans, txt("EIN123>%s|", txt(T(server_sweatbox_answer_sentences), doing(w, "EIN123"),
                                        txt(T(server_sweatbox_aircraft_ident), 4321))));
    T_EQ_INT(chat(w, &fi, "@36975", "EIN123, cto"), 1);
    ac = sbx_sim_find(w->v->sbx->ss->sim, "EIN123");
    T_ASSERT(ac->st == SBX_ST_TAXI && ac->cleared_takeoff);
    T_ASSERT(strstr(ans, txt("EIN123>%s", doing(w, "EIN123"))) == ans);
    T_EQ_INT(chat(w, &fi, "EIN123", "remarks hello"), 1);
    T_ASSERT(strstr(ans, txt("%s|", txt(T(server_sweatbox_aircraft_remarks), "hello"))) != NULL);
    T_EQ_INT(chat(w, &fi, "SWEATBOX", "EIN123, hold; RYR45P, sq 1111"), 2); /* each for itself */
    T_EQ_INT(sbx_sim_find(w->v->sbx->ss->sim, "RYR45P")->st, SBX_ST_PARKED);
    T_ASSERT(strstr(ans, "EIN123>") == ans && strstr(ans, txt("|RYR45P>%s", doing(w, "RYR45P"))) != NULL);
    T_EQ_INT(chat(w, &fi, "EIN123", "in 30 res"), 1);
    T_EQ_STR(ans, txt("EIN123>%s|", txt(T(server_sweatbox_aircraft_later), "30", "res")));
    T_EQ_INT(chat(w, &fi, "SWEATBOX", "seed 7"), 1);
    T_ASSERT(text_like(ans, T(server_sweatbox_answer_clock_running)) != NULL && strstr(ans, "0:00:") != NULL);
    f_text(w, &fi, "EIDW_I", "SWEATBOX", "skip 60");
    T_ASSERT(f_expect(w, &fi, "#TMSWEATBOX:EIDW_I:", line, sizeof line));
    T_ASSERT(text_like(line, T(server_sweatbox_answer_clock_running)) != NULL && strstr(line, "0:01:") != NULL);
    T_EQ_INT(chat(w, &fi, "EIN123", ";"), 1);
    T_EQ_INT(chat(w, &fi, "EIN123", "EIN123,"), 1);
    T_ASSERT(strstr(ans, "EIN123>") == ans);
    T_EQ_INT(chat(w, &fi, "SWEATBOX", "add i l j 28l 15"), 1);
    {
        char cs[16];
        T_ASSERT(sscanf(ans, "%15[A-Z0-9]>", cs) == 1);
        T_EQ_INT(chat(w, &fi, cs, "tg; mlt"), 1);
        ac = sbx_sim_find(w->v->sbx->ss->sim, cs);
        T_EQ_INT(ac->landing, SBX_LAND_TOUCH_GO);
        T_ASSERT(ac->todo[0] != '\0' && strstr(ans, ac->todo) != NULL && strstr(ans, T(server_sweatbox_answer_done)) == NULL);
        T_EQ_INT(chat(w, &fi, cs, "ga"), 1);
        T_EQ_INT(chat(w, &fi, cs, "fh 180; cm 6000; spd 210"), 1);
        T_ASSERT(strstr(ans, "180") != NULL && strstr(ans, "6000") != NULL && strstr(ans, "210") != NULL);
        T_EQ_INT(chat(w, &fi, cs, "land"), 1);
        T_ASSERT(strstr(ans, T(server_sweatbox_aircraft_no_helo)) != NULL);
        T_EQ_INT(chat(w, &fi, cs, "rename EIABC"), 1);
        T_ASSERT(strstr(ans, txt(T(server_sweatbox_aircraft_renamed), "EIABC")) != NULL);
        T_EQ_INT(chat(w, &fi, "EIABC", "del"), 1);
        T_ASSERT(strstr(ans, T(server_sweatbox_aircraft_deleted)) != NULL);
    }
    for (i = 0; i < sbx_cmd_count(); i++) { /* all there are */
        const sbx_cmd *c = sbx_cmd_at(i);
        int n;
        chat_afresh(w, &fi);
        snprintf(text, sizeof text, "%s%s", c->flags & SBX_C_AIRCRAFT ? "EIN123, " : "", c->example);
        n = chat(w, &fi, "SWEATBOX", text);
        T_ASSERT(n >= 1);
        if (n < 1)
            printf("  no answer to \"%s\"\n", text);
    }

    T_CASE("sweatbox by text: say, without a frequency");
    chat_afresh(w, &fi);
    T_EQ_INT(chat(w, &fi, "EIN123", "say hello"), 1); /* no controller at all */
    T_EQ_STR(ans, txt("EIN123>%s|", T(server_sweatbox_notice_which_frequency)));
    T_EQ_INT(chat(w, &fi, "EIN123", "say"), 1);
    login_atc(&w->e, &ft, "EIDW_TWR", CID_STU2, 5);
    run(w, 200);
    f_send(w, &ft, "%EIDW_TWR:18600:4:100:5:53.42640:-6.24990:0");
    run(w, 500);
    T_EQ_INT(chat(w, &fi, "EIN123", "say hello"), 1); /* the only one */
    T_EQ_STR(ans, txt("EIN123>%s|", txt(T(server_sweatbox_aircraft_said), "118.600")));
    T_ASSERT(f_expect(w, &ft, "#TMEIN123:@18600:hello", line, sizeof line));
    login_atc(&w->e, &fg, "EIDW_GND", CID_STU, 5);
    run(w, 200);
    f_send(w, &fg, "%EIDW_GND:21800:3:100:5:53.42640:-6.24990:0");
    run(w, 500);
    T_EQ_INT(chat(w, &fi, "EIN123", "say hello"), 1); /* two: which? */
    T_ASSERT(strstr(ans, T(server_sweatbox_notice_which_frequency)) != NULL);
    f_text(w, &fg, "EIDW_GND", "@21800", "good morning EIN123, go ahead");
    run(w, 200);
    T_EQ_INT(chat(w, &fi, "EIN123", "say ready to taxi"), 1);
    T_EQ_STR(ans, txt("EIN123>%s|", txt(T(server_sweatbox_aircraft_said), "121.800")));
    T_ASSERT(f_expect(w, &fg, "#TMEIN123:@21800:ready to taxi", line, sizeof line));
    T_EQ_INT(chat(w, &fi, "RYR45P", "say hello"), 1); /* spoken to nobody yet */
    T_ASSERT(strstr(ans, T(server_sweatbox_notice_which_frequency)) != NULL);
    T_EQ_INT(chat(w, &fi, "EIN123", "say 118.6 hello tower"), 1);
    T_EQ_STR(ans, txt("EIN123>%s|", txt(T(server_sweatbox_aircraft_said), "118.600")));
    T_ASSERT(f_expect(w, &ft, "#TMEIN123:@18600:hello tower", line, sizeof line));
    T_EQ_INT(chat(w, &fi, "RYR45P", "in 1 say later"), 1);
    run(w, 2000);
    T_ASSERT(f_told(w, &fi, "RYR45P", "@36975", T(server_sweatbox_notice_which_frequency)));

    T_CASE("sweatbox by text: what is said to somebody else, or to nobody, reaches no aircraft");
    {
        static const char *const v[] = {"BAW77, turn left heading 250, climb and maintain 4000", "turn left heading 250, climb and maintain 4000",
                                        "squawk 4321", "EIN999, squawk 4321", "EIDW_TWR, squawk 4321", "radar contact, squawk 4321"};
        const sbx_sim *box = w->v->sbx->ss->sim;
        size_t n = sbx_sim_count(box);
        login_pilot(&w->e, &fp, "BAW77", CID_STU, 101);
        run(w, 200);
        f_send(w, &fp, "@N:BAW77:1200:1:53.42640:-6.24990:3000:200:4290769188:0");
        run(w, 500);
        T_EQ_INT(chat(w, &fi, "EIN123", "sq 1000"), 1);
        T_EQ_INT(chat(w, &fi, "RYR45P", "sq 1000"), 1);
        for (i = 0; i < sizeof v / sizeof v[0]; i++) {
            (void)chat(w, &fi, "@36975", v[i]);
            T_EQ_INT((int)sbx_sim_count(box), (int)n);
            for (k = 0; k < n; k++) {
                const sbx_ac *x = sbx_sim_at(box, k);
                t_checks++;
                if (x->squawk == 4321 || x->want_alt == 4000.0 || !x->on_ground)
                    t_fail(__FILE__, __LINE__, "\"%s\" reached %s", v[i], x->callsign);
            }
            if (i == 0) { /* it goes where it always went, and nobody says that there is no such aircraft */
                T_EQ_STR(ans, "");
                T_ASSERT(f_expect(w, &fp, "#TMEIDW_I:@36975:BAW77, turn left heading 250, climb and maintain 4000", line, sizeof line));
            }
        }
        T_EQ_INT(chat(w, &fi, "@36975", "EIN123, squawk 4321"), 1);
        T_EQ_INT(sbx_sim_find(box, "EIN123")->squawk, 4321);
        T_EQ_INT(sbx_sim_find(box, "RYR45P")->squawk, 1000);
        f_close(&fp);
        run(w, 200);
    }
    T_CASE("sweatbox by text: a word that is no command leads to the right one");
    (void)chat(w, &fi, "EIN123", "status");
    T_EQ_STR(ans, txt("EIN123>%s", unknown_word("status", T(server_sweatbox_hint_info))));
    (void)chat(w, &fi, "EIN123", "climb now");
    T_EQ_STR(ans, txt("EIN123>%s", unknown_word("climb", T(server_sweatbox_hint_altitude))));
    (void)chat(w, &fi, "EIN123", "abort");
    T_EQ_STR(ans, txt("EIN123>%s", unknown_word("abort", T(server_sweatbox_hint_go_around))));
    (void)chat(w, &fi, "EIN123", "taix f 28l");
    T_EQ_STR(ans, txt("EIN123>%s", unknown_word("taix", txt(T(server_sweatbox_hint_nearest), "taxi"))));
    (void)chat(w, &fi, "SWEATBOX", "EIN123");
    T_EQ_STR(ans, txt("SWEATBOX>%s", unknown_word("EIN123", txt(T(server_sweatbox_hint_callsign), "EIN123"))));
    (void)chat(w, &fi, "SWEATBOX", "xyzzy");
    T_EQ_STR(ans, txt("SWEATBOX>%s", unknown_word("xyzzy", T(server_sweatbox_hint_see_help))));
    (void)chat(w, &fi, "SWEATBOX", "wat"); /* watch is not for people */
    T_ASSERT(strstr(ans, "watch") == NULL);
    for (i = 0; sb_hint_at(i) != NULL; i++) {
        const sb_hint_row *h = sb_hint_at(i);
        const char *p = h->words;
        T_ASSERT(sbx_cmd_find(h->cmd, strlen(h->cmd)) != NULL);
        while (*p) {
            k = strcspn(p, " ");
            T_ASSERT(sbx_cmd_find(p, k) == NULL);
            if (sbx_cmd_find(p, k) != NULL)
                printf("  \"%.*s\" is a command\n", (int)k, p);
            p += k + (p[k] == ' ');
        }
    }
    f_close(&fi);
    f_close(&ft);
    f_close(&fg);
    w_free(w);
}

static void reads(sw *w, const ucl *t, text_lang lang)
{
    v2s_sess *s = v2s_find(w->v, t->session);
    sb_client *c = sb_client_find(w->v->sbx, t->session);
    T_ASSERT(s != NULL);
    if (s != NULL)
        s->lang = lang;
    if (c != NULL)
        c->lang = lang;
}

/* The last language there is: English, unless this is a build with more (make PSEUDO=1). */
static void test_languages(void)
{
    const text_lang other = TEXT_LANGS - 1;
    sw *w = w_new(40);
    ucl *ins, *in2, *ear, *stu;
    const char *cs;
    uint64_t id;
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w_server(w);
    ins = w_client(w, CID_INS, "EIDW_I1", V2_ROLE_ATC, 8, 1);
    in2 = w_client(w, CID_INS2, "EIDW_I2", V2_ROLE_ATC, 8, 1);
    ear = w_client(w, CID_STU, "EIDW_OBS", V2_ROLE_ATC, 5, 0);
    stu = w_client(w, CID_STU2, "EIDW_GND", V2_ROLE_ATC, 5, 0);
    run(w, 500);
    reads(w, in2, other);
    reads(w, ear, other);

    T_CASE("sweatbox: an answer is in the language of whoever asked");
    morning(w, ins);
    T_EQ_INT(cmd(w, ins, "allow EIDW_I2"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, txt(TL(TEXT_ENGLISH, server_sweatbox_session_allowed), "EIDW_I2")) != NULL);
    run(w, 300);
    T_ASSERT(heard(in2, V2_SBX_R_NOTICE, txt(TL(other, server_sweatbox_session_invited), "EIDW_I1",
                                             w->v->sbx->ss->name, (unsigned)w->v->sbx->ss->id)));
    T_EQ_INT(cmd(w, in2, "join 1"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, in2, "taxi f"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(TL(other, server_sweatbox_aircraft_which), "taxi f")) != NULL);
    T_EQ_INT(put_file(w, in2, V2_SBX_F_AIRPORT, "x", "hello\n", 6), V2_SBX_R_ERROR); /* a worker wrote it */
    T_ASSERT(strstr(ans, TL(other, server_sweatbox_upload_no_airport)) != NULL);
    T_EQ_INT(cmd(w, ins, "taxi f"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(TL(TEXT_ENGLISH, server_sweatbox_aircraft_which), "taxi f")) != NULL);

    cs = w->v->sbx->ss->pl[0]->s->label;
    id = w->v->sbx->ss->pl[0]->s->id;
    T_CASE("sweatbox: info says what waits for an aircraft");
    T_EQ_INT(cmd(w, ins, txt("%s, at 5000 sq 4321", cs)), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, txt("%s, info", cs)), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, "sq 4321") != NULL);
    T_EQ_INT(cmd(w, ins, txt("%s, atx", cs)), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, txt("%s, info", cs)), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, "sq 4321") == NULL);

    T_CASE("sweatbox: what everybody in a session is told each reads in their own");
    c_atc(ear, 53.4264, -6.2499, 0, w->v->sbx->ss->khz); /* it listens to the session's frequency */
    run(w, 500);
    ear->texts[0] = '\0';
    c_say(stu, id, 0, "good morning");
    run(w, 1000);
    T_ASSERT(heard(ins, V2_SBX_R_NOTICE,
                   txt(TL(TEXT_ENGLISH, server_sweatbox_notice_message), "EIDW_GND", cs, "good morning")));
    T_ASSERT(heard(in2, V2_SBX_R_NOTICE, txt(TL(other, server_sweatbox_notice_message), "EIDW_GND", cs, "good morning")));
    T_ASSERT(strstr(ear->texts, txt(TL(other, server_sweatbox_notice_message), "EIDW_GND", cs, "good morning")) != NULL);
    T_EQ_INT(cmd(w, ins, "close"), V2_SBX_R_OK);
    run(w, 500);
    T_ASSERT(heard(in2, V2_SBX_R_NOTICE, txt(TL(other, server_sweatbox_notice_closed_by), "EIDW_I1")));
    T_ASSERT(strstr(ear->texts, txt(TL(other, server_sweatbox_notice_closed_by), "EIDW_I1")) != NULL);
    if (strcmp(TL(TEXT_ENGLISH, server_sweatbox_notice_closed_by), TL(other, server_sweatbox_notice_closed_by)) != 0) {
        T_ASSERT(!heard(in2, V2_SBX_R_NOTICE, txt(TL(TEXT_ENGLISH, server_sweatbox_notice_closed_by), "EIDW_I1")));
        T_ASSERT(strstr(ear->texts, txt(TL(TEXT_ENGLISH, server_sweatbox_notice_closed_by), "EIDW_I1")) == NULL);
    }

    T_CASE("sweatbox: a session without a name gets one in its owner's");
    T_EQ_INT(cmd(w, in2, "open"), V2_SBX_R_OK);
    T_EQ_STR(w->v->sbx->ss->name, txt(TL(other, server_sweatbox_session_name), (unsigned)w->v->sbx->ss->id));
    w_free(w);
}

/* ---- the way that an aircraft was told ------------------------------------------------- */

static sbx_pt last_of(const v2_sbx_point *p, uint32_t n)
{
    sbx_pt q;
    q.lat = p[n - 1u].lat_e7 / 1e7;
    q.lon = p[n - 1u].lon_e7 / 1e7;
    return q;
}

/* Does this operator's map have the way that leads there, as the one it is on or the one for later? */
static int shown_to(ucl *t, uint64_t id, sbx_pt to)
{
    const v2_sbx_route *now = sbxc_route(t->s, id), *then = sbxc_route_then(t->s, id);
    return (now != NULL && sbx_dist_ft(last_of(now->point, now->npoint), to) < 600.0) ||
           (then != NULL && sbx_dist_ft(last_of(then->then, then->nthen), to) < 600.0);
}

/* In every 50 ms of so many seconds. Returns in how many it was missing. */
static int missing(sw *w, ucl *t, uint64_t id, sbx_pt to, double secs)
{
    int n = 0, i;
    for (i = 0; i < (int)(secs * 20.0); i++) {
        run(w, 50);
        n += !shown_to(t, id, to);
    }
    return n;
}

static void test_told_way(void)
{
    static const sbx_pt ON28L = {53.42050, -6.25467}; /* where it lines up on 28L */
    sw *w = w_new(231);
    ucl *ins, *two;
    const v2_sbx_route *r;
    uint64_t id = 0;
    uint32_t way;
    size_t i;
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w_server(w);
    ins = w_client(w, CID_INS, "EIDW_I_CTR", V2_ROLE_ATC, 8, 1);
    run(w, 500);
    morning(w, ins);
    T_EQ_INT(cmd(w, ins, "add i l j @104 a320"), V2_SBX_R_OK);
    run(w, 1000);
    for (i = 0; ac_at(ins, i) != NULL; i++)
        if (strcmp(ac_at(ins, i)->on, "104") == 0)
            id = ac_at(ins, i)->session;
    T_ASSERT(id != 0);
    T_EQ_INT(cmd(w, ins, "un"), V2_SBX_R_OK);

    T_CASE("sweatbox: the way it was told for after the pushback is there with the answer");
    T_EQ_INT(cmd_ac(w, ins, id, "push"), V2_SBX_R_OK);
    run(w, 5000);
    r = sbxc_route(ins->s, id);
    T_ASSERT(r != NULL && r->push == 1 && r->back > 0 && r->nthen == 0 && sbxc_route_then(ins->s, id) == NULL);
    way = r != NULL ? r->way : 0;
    T_EQ_INT(cmd_ac(w, ins, id, "taxi 28l"), V2_SBX_R_OK);
    T_ASSERT(shown_to(ins, id, ON28L));
    r = sbxc_route_then(ins->s, id);
    T_ASSERT(r != NULL && r->way == way && r == sbxc_route(ins->s, id) && r->nthen_hold > 0);
    if (r != NULL && r->nthen_hold > 0) { /* the one begins where the other ends */
        T_ASSERT(sbx_dist_ft(last_of(r->point, r->npoint), last_of(r->then, 1)) < 3.0);
        T_EQ_STR(r->then_hold[r->nthen_hold - 1u].name, "28L");
    }
    T_EQ_INT(missing(w, ins, id, ON28L, 5.0), 0);

    T_CASE("sweatbox: and stays: told again, paused, stopped, for who comes later, and back in time");
    T_EQ_INT(cmd_ac(w, ins, id, "taxi 28l"), V2_SBX_R_OK);
    T_EQ_INT(missing(w, ins, id, ON28L, 1.0), 0);
    T_EQ_INT(cmd(w, ins, "p"), V2_SBX_R_OK);
    T_EQ_INT(missing(w, ins, id, ON28L, 2.0), 0);
    T_EQ_INT(cmd(w, ins, "un"), V2_SBX_R_OK);
    T_EQ_INT(cmd_ac(w, ins, id, "hold"), V2_SBX_R_OK);
    T_EQ_INT(missing(w, ins, id, ON28L, 3.0), 0);
    T_EQ_INT(cmd_ac(w, ins, id, "res"), V2_SBX_R_OK);
    T_EQ_INT(missing(w, ins, id, ON28L, 3.0), 0);
    two = w_client(w, CID_INS2, "EIDW_I6", V2_ROLE_ATC, 8, 1);
    run(w, 1500);
    T_EQ_INT(cmd(w, ins, "allow EIDW_I6"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, two, "join eidw morning"), V2_SBX_R_OK);
    run(w, 500);
    T_ASSERT(shown_to(two, id, ON28L));
    { /* the push ends, and off it goes */
        int none = 0, k;
        for (k = 0; k < 20 * 180 && (sbxc_route(ins->s, id) == NULL || sbxc_route(ins->s, id)->way == way); k++) {
            run(w, 50);
            none += !shown_to(ins, id, ON28L) + !shown_to(two, id, ON28L);
        }
        T_EQ_INT(none, 0);
        r = sbxc_route(ins->s, id);
        T_ASSERT(r != NULL && r->way != way && r->push == 0 && r->nthen == 0);
    }
    T_EQ_INT(missing(w, ins, id, ON28L, 10.0), 0);
    for (i = 0; i < 2; i++) { /* onto the push again; and paused */
        T_EQ_INT(cmd(w, ins, "back 20"), V2_SBX_R_OK);
        T_ASSERT(shown_to(ins, id, ON28L));
        T_EQ_INT(missing(w, ins, id, ON28L, 3.0) + missing(w, two, id, ON28L, 3.0), 0);
        if (i == 0) {
            run(w, 25000);
            T_EQ_INT(cmd(w, ins, "p"), V2_SBX_R_OK);
        }
    }
    w_free(w);
}

/* A push back over two taxiways with a pull forward at its end, and the route behind that: both are there at once. */
static void test_planned_push(void)
{
    static const sbx_pt ON28L = {53.42050, -6.25467}, END = {53.42500, -6.26884};
    sw *w = w_new(232);
    ucl *ins;
    const v2_sbx_route *r;
    uint64_t id = 0;
    uint32_t way;
    size_t i;
    int none = 0;
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w_server(w);
    ins = w_client(w, CID_INS, "EIDW_I_CTR", V2_ROLE_ATC, 8, 1);
    run(w, 500);
    morning(w, ins);
    T_EQ_INT(cmd(w, ins, "delall"), V2_SBX_R_OK); /* one that taxies there could meet it nose to nose, and both would stay */
    T_EQ_INT(cmd(w, ins, "add i l j @104 a320"), V2_SBX_R_OK);
    run(w, 1000);
    for (i = 0; ac_at(ins, i) != NULL; i++)
        if (strcmp(ac_at(ins, i)->on, "104") == 0)
            id = ac_at(ins, i)->session;
    T_ASSERT(id != 0);
    T_CASE("sweatbox: a push back over several taxiways, pulled forward at its end, and the route from there");
    T_EQ_INT(cmd_ac(w, ins, id, "push m f 53.42500/-6.26884 facing south"), V2_SBX_R_OK);
    r = sbxc_route(ins->s, id);
    T_ASSERT(r != NULL && r->push == 1 && r->back > 0 && r->back + 1u < r->npoint);
    if (r != NULL) {
        T_ASSERT(sbx_dist_ft(last_of(r->point, r->npoint), END) < 45.0);
        T_ASSERT(sbx_dist_ft(last_of(r->point, r->back + 1u), END) > 50.0); /* past it, and forward to it */
    }
    way = r != NULL ? r->way : 0;
    T_EQ_INT(cmd_ac(w, ins, id, "taxi 28l"), V2_SBX_R_OK);
    r = sbxc_route_then(ins->s, id);
    T_ASSERT(r != NULL && r->way == way && r->nthen > 1 && shown_to(ins, id, ON28L));
    if (r != NULL)
        T_ASSERT(sbx_dist_ft(last_of(r->point, r->npoint), last_of(r->then, 1)) < 3.0 && r->then_back == 0);
    T_EQ_INT(cmd(w, ins, "un"), V2_SBX_R_OK);
    for (i = 0; i < 20 * 600 && (sbxc_route(ins->s, id) == NULL || sbxc_route(ins->s, id)->way == way); i++) {
        run(w, 50);
        none += !shown_to(ins, id, ON28L);
    }
    T_EQ_INT(none, 0);
    T_ASSERT(i < 20 * 600);
    T_EQ_INT(missing(w, ins, id, ON28L, 5.0), 0);
    w_free(w);
}

static void test_operators(void)
{
    sw *w = w_new(23);
    ucl *ins, *in2, *stu, *sup, *more;
    const sbxc_view *v;
    uint32_t id;
    size_t n;
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w_server(w);
    ins = w_client(w, CID_INS, "EIDW_I1", V2_ROLE_ATC, 8, 1);
    in2 = w_client(w, CID_INS2, "EIDW_I2", V2_ROLE_ATC, 8, 1);
    stu = w_client(w, CID_STU, "EIDW_GND", V2_ROLE_ATC, 5, 1);
    sup = w_client(w, CID_SUP, "ABC_SUP", V2_ROLE_ATC, 11, 1);
    run(w, 500);
    morning(w, ins);
    run(w, 500);
    id = sbxc_get(ins->s)->current;
    T_ASSERT(id != 0);

    T_CASE("sweatbox: a student is no operator, on any way in");
    v = sbxc_get(stu->s);
    T_EQ_INT(v->state, SBXC_FORBIDDEN);
    T_ASSERT(v->nsessions == 0 && v->nfiles == 0 && v->nac == 0 && v->airport == NULL);
    {
        static const char *const line[] = {
            "list", "sessions", "files", "join 1", "open", "airport EIDW", "delall", "un", "EIN123, del", "save x",
            "rm airport EIDW Dublin", "freq 199.900", "who", "nonsense", "scenario eidw morning", "resume x",
            "allow EIDW_GND", "close", "leave"
        };
        for (n = 0; n < sizeof line / sizeof line[0]; n++) {
            T_EQ_INT(cmd(w, stu, line[n]), V2_SBX_R_ERROR);
            T_ASSERT(strstr(ans, txt(T(server_sweatbox_power_rating_low), "8 (I1)")) == ans);
        }
        T_EQ_INT(cmd(w, stu, "sweatbox off"), V2_SBX_R_ERROR);
        T_EQ_INT(cmd(w, stu, "sweatbox rating 1"), V2_SBX_R_ERROR);
        T_EQ_INT(cmd(w, stu, "sweatbox"), V2_SBX_R_OK);
        T_EQ_INT(cmd(w, stu, "help taxi"), V2_SBX_R_OK);
    }
    T_EQ_INT(put_fixture(w, stu, V2_SBX_F_AIRPORT, "EIDW.apt", "Mine"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, T(server_sweatbox_upload_account)) != NULL);
    T_EQ_INT(answer(w, stu, sbxc_download(stu->s, stu->c, V2_SBX_F_AIRPORT, "EIDW Dublin", w_ms(w)), 5000),
             V2_SBX_R_ERROR);
    T_EQ_INT((long long)w->v->sbx->ss->npl, (long long)sbx_sim_count(w->v->sbx->ss->sim));

    T_CASE("sweatbox: another instructor steers only what they are let into");
    v = sbxc_get(in2->s);
    T_ASSERT(v->state == SBXC_READY && v->nsessions == 1 && !v->sessions[0].mine && v->current == 0 && v->nac == 0);
    T_EQ_INT(cmd(w, in2, "join 1"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_session_join_not), "EIDW_I1", "EIDW_I2")) != NULL);
    T_EQ_INT(cmd(w, in2, "EIN123, del"), V2_SBX_R_ERROR);
    T_EQ_INT(cmd_ac(w, in2, w->v->sbx->ss->pl[0]->s->id, "del"), V2_SBX_R_ERROR); /* by its number on the network */
    T_ASSERT(strstr(ans, T(server_sweatbox_aircraft_not_yours)) != NULL);
    c_say(in2, w->v->sbx->ss->pl[0]->s->id, 0, "del"); /* and in private: a notice, no more */
    run(w, 500);
    T_ASSERT(heard(ins, V2_SBX_R_NOTICE,
                   txt(T(server_sweatbox_notice_message), "EIDW_I2", w->v->sbx->ss->pl[0]->s->label, "del")));
    T_ASSERT(w->v->sbx->ss->npl == sbx_sim_count(w->v->sbx->ss->sim));
    T_EQ_INT(cmd(w, in2, "rm airport EIDW Dublin"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_file_delete_not), "EIDW_I1")) != NULL);
    T_EQ_INT(put_fixture(w, in2, V2_SBX_F_AIRPORT, "EIDW.apt", "eidw dublin"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_upload_name_taken), "EIDW_I1")) != NULL);
    T_EQ_INT(cmd(w, ins, "allow EIDW_GND"), V2_SBX_R_ERROR);
    T_EQ_INT(cmd(w, ins, "allow NOBODY"), V2_SBX_R_ERROR);
    T_EQ_INT(cmd(w, ins, "allow eidw_i2"), V2_SBX_R_OK);
    run(w, 500);
    T_ASSERT(sbxc_get(in2->s)->sessions[0].mine);
    T_ASSERT(heard(in2, V2_SBX_R_NOTICE,
                   txt(T(server_sweatbox_session_invited), "EIDW_I1", w->v->sbx->ss->name, (unsigned)w->v->sbx->ss->id)));
    T_EQ_INT(cmd(w, in2, "join 1"), V2_SBX_R_OK);
    run(w, 500);
    v = sbxc_get(in2->s);
    T_ASSERT(v->current == id && v->nac == sbxc_get(ins->s)->nac && v->nac > 0 && v->airport != NULL);
    T_EQ_STR(v->sessions[0].operators, "EIDW_I1 EIDW_I2");
    T_EQ_INT(cmd(w, in2, "close"), V2_SBX_R_ERROR);
    T_EQ_INT(cmd(w, in2, "allow ABC_SUP"), V2_SBX_R_ERROR);

    T_CASE("sweatbox: what one does the other sees");
    T_EQ_INT(cmd(w, in2, "EIN123, sq 4321"), V2_SBX_R_OK);
    run(w, 300);
    T_ASSERT(heard(ins, V2_SBX_R_COMMAND, "EIDW_I2: EIN123, sq 4321"));
    T_ASSERT(!heard(in2, V2_SBX_R_COMMAND, "sq 4321"));
    T_EQ_INT((long long)sbxc_by_callsign(ins->s, "EIN123")->squawk, 4321);
    T_EQ_INT(cmd(w, in2, "EIN123, info"), V2_SBX_R_OK);
    run(w, 300);
    T_ASSERT(!heard(ins, V2_SBX_R_COMMAND, "info"));

    T_CASE("sweatbox: supervisors steer any session; another client of the same person is in it at once");
    T_EQ_INT(cmd(w, sup, "join eidw morning"), V2_SBX_R_OK);
    more = w_client(w, CID_INS, "EIDW_X", V2_ROLE_ATC, 8, 1);
    run(w, 1000);
    T_ASSERT(sbxc_get(more->s)->current == id && sbxc_get(more->s)->nac > 0);
    v2c_stop(more->c, w->sm.now);

    T_CASE("sweatbox: sessions of one's own, four at most");
    for (n = 0; n < 4; n++)
        T_EQ_INT(cmd(w, in2, "open"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, in2, "open"), V2_SBX_R_ERROR);
    T_EQ_INT((long long)w->v->sbx->nss, 5);
    {   /* each with a frequency of its own */
        const sb_sess *a, *b;
        for (a = w->v->sbx->ss; a; a = a->next)
            for (b = a->next; b; b = b->next)
                T_ASSERT(a->khz != b->khz);
    }
    T_EQ_INT(cmd(w, in2, "freq 136.975"), V2_SBX_R_ERROR);
    T_EQ_INT(cmd(w, in2, "freq 199.9"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, "199.900") != NULL);
    for (n = 0; n < 4; n++) {
        T_EQ_INT(cmd(w, in2, "close"), V2_SBX_R_OK);
        (void)snprintf(ans, sizeof ans, "join %u", (unsigned)(5 - n - 1));
        if (n < 3) {
            char l[32];
            snprintf(l, sizeof l, "%.20s", ans);
            T_EQ_INT(cmd(w, in2, l), V2_SBX_R_OK);
        }
    }
    T_EQ_INT((long long)w->v->sbx->nss, 1);

    T_CASE("sweatbox: nobody there: paused after two minutes, closed after an hour, and kept");
    T_EQ_INT(cmd(w, ins, "un"), V2_SBX_R_OK);
    v2c_stop(ins->c, w->sm.now);
    v2c_stop(sup->c, w->sm.now);
    v2c_stop(in2->c, w->sm.now);
    run(w, 100000);
    {
        sbx_sim_state st;
        sbx_sim_get_state(w->v->sbx->ss->sim, &st);
        T_ASSERT(!st.paused);
        run(w, 40000);
        sbx_sim_get_state(w->v->sbx->ss->sim, &st);
        T_ASSERT(st.paused);
    }
    ins = w_client(w, CID_INS, "EIDW_I1", V2_ROLE_ATC, 8, 1);
    run(w, 2000);
    T_ASSERT(sbxc_get(ins->s)->current == id); /* back where they were */
    T_ASSERT(heard(ins, V2_SBX_R_NOTICE, T(server_sweatbox_notice_paused_alone)));
    v2c_stop(ins->c, w->sm.now);
    run(w, 3590000);
    T_EQ_INT((long long)w->v->sbx->nss, 1);
    run(w, 20000);
    T_EQ_INT((long long)w->v->sbx->nss, 0);
    T_EQ_INT(w->v->nvirtual, 1);
    T_ASSERT(sb_lib_find(w->v->sbx, V2_SBX_F_SAVED, "EIDW morning autosave", 0) != NULL);
    w_free(w);
}

static void test_desk(void)
{
    sw *w = w_new(31);
    ucl *adm, *imp;
    tclient fs, f;
    v2s_sess *s;
    char line[1024];
    w->cfg.sweatbox = V2SRV_SBX_AUTO;
    w_server(w);
    adm = w_client(w, CID_ADMIN, "ADM", V2_ROLE_ATC, 12, 1);
    T_CASE("sweatbox desk: nobody logs in with its name, also while it is off");
    tc_connect(&w->e, &f);
    tc_send(&w->e, &f, "$IDSWEATBOX:SERVER:88e4:vatSys:3:2:1005:123");
    tc_send(&w->e, &f, "#AASWEATBOX:SERVER:Mallory:1005:pw:5:100");
    T_ASSERT(f_expect(w, &f, "$ERserver:", line, sizeof line) && strstr(line, TE(server_fsd_login_callsign_invalid)) != NULL);
    tc_close(&f);
    imp = w_client(w, CID_STU, "SWEATBOX", V2_ROLE_ATC, 5, 0);
    T_ASSERT(imp->failed && !imp->online);
    T_ASSERT(desk_of(w) == 0);
    imp = w_client(w, CID_STU, "SWEATBOX_2", V2_ROLE_ATC, 5, 0);
    T_ASSERT(imp->online);
    {   /* nor later */
        v2_msg m;
        v2_msg_init(&m, V2_MSG_LABEL_SET);
        m.u.label_set.label = slice_cstr("SWEATBOX");
        T_EQ_INT(v2c_send(imp->c, &m), 0);
        run(w, 500);
        T_ASSERT(imp->online && imp->last_error == V2_EC_LABEL_INVALID);
        T_EQ_INT(strcmp(v2s_find(w->v, imp->session)->label, "SWEATBOX_2"), 0);
    }
    T_EQ_INT(cmd(w, adm, "sweatbox on"), V2_SBX_R_OK);
    run(w, 500);
    s = v2s_find(w->v, desk_of(w));
    T_ASSERT(s != NULL && s->virt != NULL && strcmp(s->label, "SWEATBOX") == 0);

    T_CASE("sweatbox desk: kicked, it is away for a minute, whoever writes to it");
    login_atc(&w->e, &fs, "EIDW_TWR", CID_STU2, 5);
    run(w, 500);
    if (s != NULL)
        v2s_close(s, V2_UNBIND_LOGOFF, "kicked");
    run(w, 200);
    T_ASSERT(desk_of(w) == 0);
    f_text(w, &fs, "EIDW_TWR", "SWEATBOX", "hello");
    run(w, 1000);
    T_ASSERT(desk_of(w) == 0);
    run(w, 57000);
    f_text(w, &fs, "EIDW_TWR", "SWEATBOX", "");
    run(w, 200);
    T_ASSERT(desk_of(w) == 0);
    run(w, 5000);
    T_ASSERT(desk_of(w) != 0);
    f_close(&fs);
    w_free(w);
}

static void test_autosave(void)
{
    sw *w = w_new(30);
    ucl *ins, *in2, *sup;
    const sb_file *f;
    sb_sess *ss;
    sbx_sim_state st;
    char line[64];
    int i;
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w_server(w);
    ins = w_client(w, CID_INS, "EIDW_I1", V2_ROLE_ATC, 8, 1);
    in2 = w_client(w, CID_INS2, "EIDW_I2", V2_ROLE_ATC, 8, 1);
    run(w, 500);
    morning(w, ins);
    T_CASE("sweatbox autosave: the name is somebody else's already, or another session's");
    T_EQ_INT(cmd(w, in2, "scenario eidw morning; save EIDW morning autosave; close"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "open EIDW morning; airport EIDW Dublin; add i l j 28l 8"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "open \xc3\x9c" "bung 1/2; airport EIDW Dublin; add i l j 28l 8"), V2_SBX_R_OK);
    v2c_stop(ins->c, w->sm.now);
    run(w, 3590000);
    T_EQ_INT((long long)w->v->sbx->nss, 3);
    run(w, 20000);
    T_EQ_INT((long long)w->v->sbx->nss, 0);
    f = sb_lib_find(w->v->sbx, V2_SBX_F_SAVED, "EIDW morning autosave", 0);
    T_ASSERT(f != NULL && f->cid == CID_INS2);
    f = sb_lib_find(w->v->sbx, V2_SBX_F_SAVED, "EIDW morning autosave 2", 0);
    T_ASSERT(f != NULL && f->cid == CID_INS);
    f = sb_lib_find(w->v->sbx, V2_SBX_F_SAVED, "EIDW morning autosave 3", 0);
    T_ASSERT(f != NULL && f->cid == CID_INS && f->aircraft == 1);
    f = sb_lib_find(w->v->sbx, V2_SBX_F_SAVED, "bung 1_2 autosave", 0);
    T_ASSERT(f != NULL && f->cid == CID_INS);
    T_EQ_INT(cmd(w, in2, "resume bung 1_2 autosave; close"), V2_SBX_R_OK);

    T_CASE("sweatbox autosave: with no name left the session stays, paused, until there is one");
    T_EQ_INT(cmd(w, in2, "scenario eidw morning"), V2_SBX_R_OK);
    for (i = 4; i <= 9; i++) {
        snprintf(line, sizeof line, "save EIDW morning autosave %d", i);
        T_EQ_INT(cmd(w, in2, line), V2_SBX_R_OK);
    }
    sup = w_client(w, CID_ADMIN, "ADM", V2_ROLE_ATC, 12, 1);
    run(w, 500);
    T_EQ_INT(cmd(w, sup, "rm saved EIDW morning autosave 2; rm saved EIDW morning autosave 3"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, in2, "save EIDW morning autosave 2; save EIDW morning autosave 3; close"), V2_SBX_R_OK);
    ins = w_client(w, CID_INS, "EIDW_I3", V2_ROLE_ATC, 8, 1);
    run(w, 500);
    T_EQ_INT(cmd(w, ins, "scenario EIDW morning; un"), V2_SBX_R_OK);
    v2c_stop(ins->c, w->sm.now);
    run(w, 3700000);
    T_EQ_INT((long long)w->v->sbx->nss, 1);
    if (w->v->sbx->ss != NULL) {
        sbx_sim_get_state(w->v->sbx->ss->sim, &st);
        T_ASSERT(st.paused && sbx_sim_find(w->v->sbx->ss->sim, "EIN123") != NULL);
    }
    T_EQ_INT(cmd(w, sup, "rm saved EIDW morning autosave 7"), V2_SBX_R_OK);
    run(w, 700000);
    T_EQ_INT((long long)w->v->sbx->nss, 0);
    f = sb_lib_find(w->v->sbx, V2_SBX_F_SAVED, "EIDW morning autosave 7", 0);
    T_ASSERT(f != NULL && f->cid == CID_INS);

    T_CASE("sweatbox autosave: the library is full; and one's own oldest gives way");
    ins = w_client(w, CID_INS, "EIDW_I4", V2_ROLE_ATC, 8, 1);
    run(w, 500);
    T_EQ_INT(cmd(w, ins, "scenario EIDW morning"), V2_SBX_R_OK);
    v2c_stop(ins->c, w->sm.now);
    i = (int)w->v->cfg.sweatbox_lib_mb;
    w->v->cfg.sweatbox_lib_mb = 0;
    run(w, 3700000);
    T_EQ_INT((long long)w->v->sbx->nss, 1);
    w->v->cfg.sweatbox_lib_mb = (unsigned)i;
    run(w, 700000);
    T_EQ_INT((long long)w->v->sbx->nss, 0);
    f = sb_lib_find(w->v->sbx, V2_SBX_F_SAVED, "EIDW morning autosave 7", 0);
    T_ASSERT(f != NULL && f->cid == CID_INS);

    T_CASE("sweatbox autosave: it is tried again after longer and longer, and the first who is back hears of it, once");
    ins = w_client(w, CID_INS, "EIDW_I5", V2_ROLE_ATC, 8, 1);
    run(w, 500);
    T_EQ_INT(cmd(w, ins, "open late; airport EIDW Dublin; add i l j 28l 8"), V2_SBX_R_OK);
    v2c_stop(ins->c, w->sm.now);
    w->v->cfg.sweatbox_lib_mb = 0;
    run(w, 3603000);
    ss = w->v->sbx->ss;
    T_ASSERT(ss != NULL && ss->save_tries == 1);
    for (i = 0; ss != NULL && i < 8; i++) {
        static const uint32_t mins[] = {10, 20, 40, 80, 160, 320, 320, 320};
        int32_t left = v2_time_diff(ss->save_at, w->v->now_ms);
        T_ASSERT(left <= (int32_t)(mins[i] * 60000u) && left > (int32_t)(mins[i] * 60000u) - 5000);
        run(w, 5000);
        T_EQ_INT(v2_time_diff(ss->save_at, w->v->now_ms), left - 5000); /* nothing before that */
        ss->save_at = w->v->now_ms;
        run(w, 2000);
        T_EQ_INT((long long)w->v->sbx->nss, 1);
    }
    ins = w_client(w, CID_INS, "EIDW_I6", V2_ROLE_ATC, 8, 1);
    run(w, 500);
    T_EQ_INT(cmd(w, ins, "join late"), V2_SBX_R_OK);
    run(w, 3000);
    T_ASSERT(heard(ins, V2_SBX_R_NOTICE, T(server_sweatbox_notice_unsaved_alone)));
    T_ASSERT(ss != NULL && ss->save_tries == 0);
    in2 = w_client(w, CID_INS, "EIDW_I7", V2_ROLE_ATC, 8, 1);
    run(w, 500);
    T_EQ_INT(cmd(w, in2, "join late"), V2_SBX_R_OK);
    run(w, 3000);
    T_ASSERT(!heard(in2, V2_SBX_R_NOTICE, T(server_sweatbox_notice_unsaved_alone)));
    w_free(w);
}

/* One SWEATBOX_FILE as a program of someone else's might send it. */
static void piece(ucl *t, int op, int kind, uint32_t id, const char *name, uint32_t total, uint32_t off, const char *p,
                  size_t n)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_SWEATBOX_FILE);
    m.u.sbx_file.id = id;
    m.u.sbx_file.op = (uint8_t)op;
    m.u.sbx_file.kind = (uint8_t)kind;
    m.u.sbx_file.name = slice_cstr(name);
    m.u.sbx_file.total = total;
    m.u.sbx_file.offset = off;
    m.u.sbx_file.data = slice_make(p, n);
    (void)v2c_send(t->c, &m);
}

#define PUT(t, id, name, total, off, p, n) \
    piece(t, V2_SBX_OP_PUT, V2_SBX_F_AIRPORT, id, name, (uint32_t)(total), off, p, n)

/* The digest of what is stored, "" nothing. */
static const char *stored(sw *w, int kind, const char *name)
{
    const sb_file *f = sb_lib_find(w->v->sbx, kind, name, 0);
    return f != NULL ? f->digest : "";
}

/* The fixture with so many notes that the file is just under the limit. */
static char *big_airport(size_t *n)
{
    static const char line[] = "Note 6789 123456789 123456789 123456789 123456789 123456789 123456789 12345678\n";
    size_t na, i, k = 12100;
    char *apt = fixture("EIDW.apt", &na);
    sbx_apt a;
    buf b;
    T_EQ_INT(sbx_airport_read(slice_make(apt, na), &a, NULL, NULL), 0);
    free(apt);
    free(a.lead);
    a.lead = malloc(k * (sizeof line - 1u) + 1u);
    for (i = 0; i < k; i++)
        memcpy(a.lead + i * (sizeof line - 1u), line, sizeof line);
    a.lead[k * (sizeof line - 1u) - 1u] = '\0';
    buf_init(&b, V2_SBX_FILE_MAX);
    T_EQ_INT(sbx_airport_write(&a, &b), 0);
    sbx_apt_free(&a);
    *n = b.len;
    return b.p;
}

static void test_files(void)
{
    sw *w = w_new(24);
    ucl *raw, *ins, *in2;
    size_t na, ns, n, i;
    char *apt = fixture("EIDW.apt", &na), *air = fixture("EIDW.air", &ns), *q, *big, was[17];
    char *data = NULL;
    uint32_t id;
    sbx_apt a;
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w_server(w);
    ins = w_client(w, CID_INS, "EIDW_I1", V2_ROLE_ATC, 8, 1);
    in2 = w_client(w, CID_INS2, "EIDW_I2", V2_ROLE_ATC, 8, 1);
    raw = w_client(w, CID_INS2, "RAW", V2_ROLE_ATC, 8, 0);
    run(w, 500);

    T_CASE("sweatbox files: read whatever it is, kept in openfsd's format, names without an extension");
    T_EQ_INT(put_file(w, ins, V2_SBX_F_AIRPORT, "EIDW.apt", apt, na), V2_SBX_R_OK);
    T_ASSERT(strcmp(stored(w, V2_SBX_F_AIRPORT, "eidw"), "") != 0);
    T_EQ_INT(put_file(w, ins, V2_SBX_F_SCENARIO, "EIDW x.air", air, ns), V2_SBX_R_OK);
    id = sbxc_download(ins->s, ins->c, V2_SBX_F_AIRPORT, "EIDW", w_ms(w));
    T_EQ_INT(answer(w, ins, id, 10000), V2_SBX_R_OK);
    T_ASSERT(sbxc_take(ins->s, id, &data, &n) == 1 && sbx_format_of(slice_make(data, n)) == SBX_FMT_AIRPORT);
    T_ASSERT(sbx_airport_read(slice_make(data, n), &a, NULL, NULL) == 0 && a.ns > 40);
    sbx_apt_free(&a);
    snprintf(was, sizeof was, "%s", stored(w, V2_SBX_F_AIRPORT, "EIDW"));
    T_EQ_INT(put_file(w, ins, V2_SBX_F_AIRPORT, "EIDW.airport.json", data, n), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, T(server_sweatbox_upload_read_airport)) != NULL);
    T_EQ_STR(stored(w, V2_SBX_F_AIRPORT, "EIDW"), was); /* the same bytes */
    free(data);
    T_EQ_INT((long long)sbxc_get(ins->s)->nfiles, 2);
    /* nothing in the name says where: most flights go from or to Dublin */
    T_EQ_INT(put_file(w, ins, V2_SBX_F_SCENARIO, "first wave.air", air, ns), V2_SBX_R_OK);
    T_EQ_STR(sb_lib_find(w->v->sbx, V2_SBX_F_SCENARIO, "first wave", 0)->icao, "EIDW");
    T_EQ_INT(cmd(w, ins, "scenario first wave; close; rm scenario first wave"), V2_SBX_R_OK);
    T_EQ_INT(answer(w, ins, sbxc_download(ins->s, ins->c, V2_SBX_F_AIRPORT, "LEMD", w_ms(w)), 10000), V2_SBX_R_ERROR);

    T_CASE("sweatbox files: what is something else is not stored");
    T_EQ_INT(put_file(w, ins, V2_SBX_F_SCENARIO, "x", apt, na), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, T(server_sweatbox_upload_is_airport)) != NULL);
    T_EQ_INT(put_file(w, ins, V2_SBX_F_AIRPORT, "x", air, ns), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, T(server_sweatbox_upload_is_scenario)) != NULL);
    T_EQ_INT(put_file(w, ins, V2_SBX_F_AIRPORT, "x", "hello\n", 6), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, T(server_sweatbox_upload_no_airport)) != NULL);
    T_EQ_INT((long long)sbxc_get(ins->s)->nfiles, 2);

    T_CASE("sweatbox files: pieces that are late, doubled, out of order or of another upload do no harm");
    q = malloc(na);
    for (i = 0; i < na; i++)
        q[i] = apt[i] >= '0' && apt[i] <= '9' ? '1' : 'x'; /* what a mixed file would have in it */
    PUT(raw, 7, "P1", na, 0, apt, 500);
    PUT(raw, 7, "P1", na, 0, q, 500);         /* its beginning again */
    PUT(raw, 7, "P1", na, 1000, q, 500);      /* one too far */
    PUT(raw, 7, "P1", na, 400, q, 500);       /* one behind */
    PUT(raw, 7, "P1", na + 1, 500, q, 500);   /* another length */
    PUT(raw, 8, "P2", na, 0, apt, 300);       /* a new one takes its place at once */
    PUT(raw, 7, "P1", na, 500, q, 500);       /* the rest of the one before */
    PUT(raw, 7, "P1", na, 0, q, 500);
    run(w, 500);
    T_ASSERT(w->v->sbx->up_bytes == na || w->v->sbx->up_bytes == 0);
    PUT(raw, 9, "P3", na, 0, apt, 300);
    PUT(raw, 9, "P3", na, 300, apt + 300, na - 300);
    PUT(raw, 9, "P3", na, 300, q + 300, na - 300);
    PUT(raw, 9, "P3", na, 0, q, na);
    PUT(raw, 8, "P2", na, 300, q + 300, na - 300);
    run(w, 1500);
    T_ASSERT(raw->reply_id == 9 && raw->reply_kind == V2_SBX_R_OK);
    T_EQ_STR(stored(w, V2_SBX_F_AIRPORT, "P3"), was);
    T_EQ_STR(stored(w, V2_SBX_F_AIRPORT, "P1"), "");
    T_EQ_STR(stored(w, V2_SBX_F_AIRPORT, "P2"), "");
    T_EQ_INT((long long)w->v->sbx->up_bytes, 0);

    T_CASE("sweatbox files: one that never ends is forgotten, and so is one of a client that left");
    PUT(raw, 10, "P4", 1000000, 0, apt, 300);
    run(w, 1000);
    T_EQ_INT((long long)w->v->sbx->up_bytes, 1000000);
    run(w, 33000);
    T_EQ_INT((long long)w->v->sbx->up_bytes, 0);
    T_ASSERT(raw->reply_id == 10 && raw->reply_kind == V2_SBX_R_ERROR);
    PUT(raw, 10, "P4", 1000000, 300, apt, 300); /* its next piece, too late */
    PUT(raw, 11, "P5", 1000000, 0, apt, 300);
    run(w, 1000);
    T_EQ_INT((long long)w->v->sbx->up_bytes, 1000000);
    v2c_stop(raw->c, w->sm.now);
    run(w, 3000);
    T_EQ_INT((long long)w->v->sbx->up_bytes, 0);

    T_CASE("sweatbox files: names, kinds and lengths of any sort");
    raw = w_client(w, CID_INS2, "RAW2", V2_ROLE_ATC, 8, 0);
    T_EQ_INT(store_config_set(w->db, "jwt_secret", "topsecretvalue"), 0);
    id = 100;
    {
        static const char *const bad[] = {"", " ", "../../etc", "a/b", "sweatbox.enabled\t", "a:b", ".", "x.", ".apt",
                                          "0123456789012345678901234567890123456789012345678"};
        for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            raw->reply_id = 0;
            PUT(raw, ++id, bad[i], na, 0, apt, na);
            run(w, 300);
            T_ASSERT(raw->reply_id != id || raw->reply_kind == V2_SBX_R_ERROR);
            piece(raw, V2_SBX_OP_GET, V2_SBX_F_AIRPORT, ++id, bad[i], 0, 0, "", 0);
            run(w, 300);
            T_ASSERT(raw->reply_id != id || raw->reply_kind == V2_SBX_R_ERROR);
        }
    }
    for (i = 0; i < 6; i++) { /* kinds there are not, and lengths that cannot be */
        static const struct {
            int kind;
            uint32_t total;
        } x[] = {{0, 100}, {3, 100}, {9, 100}, {1, 0}, {1, 1048577}, {2, 0xffffffffu}};
        raw->reply_id = 0;
        piece(raw, V2_SBX_OP_PUT, x[i].kind, ++id, "ok", x[i].total, 0, apt, 50);
        run(w, 300);
        T_ASSERT(raw->reply_id != id || raw->reply_kind == V2_SBX_R_ERROR);
        T_EQ_INT((long long)w->v->sbx->up_bytes, 0);
    }
    piece(raw, V2_SBX_OP_GET, V2_SBX_F_AIRPORT, ++id, "jwt_secret", 0, 0, "", 0);
    piece(raw, V2_SBX_OP_DATA, V2_SBX_F_AIRPORT, ++id, "EIDW", 10, 0, "xxxxxxxxxx", 10);
    piece(raw, V2_SBX_OP_LIVE, V2_SBX_F_AIRPORT, ++id, "EIDW", 10, 0, "xxxxxxxxxx", 10);
    run(w, 500);
    T_EQ_INT(raw->reply_bytes, 0);
    T_ASSERT(strstr(raw->reply, "topsecret") == NULL);

    T_CASE("sweatbox files: downloads are few at a time, and nothing else waits for them");
    for (i = 0; i < 40; i++)
        piece(raw, V2_SBX_OP_GET, V2_SBX_F_AIRPORT, ++id, "EIDW", 0, 0, "", 0);
    run(w, 50);
    {
        const sb_client *c = sb_client_find(w->v->sbx, raw->session);
        T_ASSERT(c == NULL || c->nout + c->gets <= SB_MAX_OUT);
    }
    run(w, 3000);
    T_ASSERT(raw->online && raw->reply_bytes > 0);

    T_CASE("sweatbox files: 1 MB of notes, sent while commands go on");
    big = big_airport(&n);
    T_ASSERT(n > 1000000 && n <= V2_SBX_FILE_MAX);
    {
        uint32_t up = sbxc_upload(ins->s, ins->c, V2_SBX_F_AIRPORT, "Big", big, n, w_ms(w)), k;
        uint64_t t0 = w->sm.now, worst = 0;
        while (sbxc_pending(ins->s, up) && w->sm.now - t0 < 30 * (uint64_t)SEC) {
            uint64_t t1 = w->sm.now;
            k = sbxc_command(ins->s, ins->c, 0, "sweatbox", w_ms(w));
            T_EQ_INT(answer(w, ins, k, 5000), V2_SBX_R_OK);
            if (w->sm.now - t1 > worst)
                worst = w->sm.now - t1;
        }
        T_ASSERT(worst < SEC / 2);
        T_EQ_INT(answer(w, ins, up, 1000), V2_SBX_R_OK);
        T_ASSERT(w->sm.now - t0 < 10 * (uint64_t)SEC);
        if (getenv("OPENFSD_SBX_TIMES"))
            printf("1 MB upload: %.1f s, a command meanwhile at most %.0f ms\n", (double)(w->sm.now - t0) / 1e6,
                   (double)worst / 1e3);
    }
    T_EQ_INT((long long)sb_lib_find(w->v->sbx, V2_SBX_F_AIRPORT, "Big", 0)->used, 1);

    T_CASE("sweatbox files: a client that only downloads gets the whole file");
    raw->reply_bytes = 0;
    piece(raw, V2_SBX_OP_GET, V2_SBX_F_AIRPORT, ++id, "Big", 0, 0, "", 0);
    run(w, 20000);
    T_EQ_INT(raw->reply_bytes, (long long)sb_lib_find(w->v->sbx, V2_SBX_F_AIRPORT, "Big", 0)->size);
    T_ASSERT(raw->reply_id == id && raw->reply_kind == V2_SBX_R_OK);

    T_CASE("sweatbox files: two at the same time");
    {
        uint32_t a1 = sbxc_upload(ins->s, ins->c, V2_SBX_F_AIRPORT, "One", big, n, w_ms(w)), a2;
        a2 = sbxc_upload(in2->s, in2->c, V2_SBX_F_AIRPORT, "Two", apt, na, w_ms(w));
        T_EQ_INT(answer(w, in2, a2, 20000), V2_SBX_R_OK);
        T_EQ_INT(answer(w, ins, a1, 20000), V2_SBX_R_OK);
        T_ASSERT(w->v->sbx->reads.first == NULL && !w->v->sbx->reads.busy && !w->v->sbx->writes.busy);
        T_EQ_INT(cmd(w, ins, "rm airport one"), V2_SBX_R_OK);
        T_EQ_INT(cmd(w, in2, "rm airport two"), V2_SBX_R_OK);
    }

    T_CASE("sweatbox files: the share of an account, and of everyone");
    w->v->cfg.sweatbox_lib_mb = 1;
    T_EQ_INT(put_file(w, in2, V2_SBX_F_AIRPORT, "Q1", apt, na), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, T(server_sweatbox_upload_server_full)) != NULL);
    T_EQ_INT(cmd(w, ins, "rm airport big"), V2_SBX_R_OK);
    for (i = 0; i < 60; i++) {
        char nm[16];
        snprintf(nm, sizeof nm, "Q%u", (unsigned)i);
        if (put_file(w, in2, V2_SBX_F_AIRPORT, nm, apt, na) != V2_SBX_R_OK)
            break;
    }
    T_ASSERT(i > 10 && i < 60 && strstr(ans, T(server_sweatbox_upload_share_full)) != NULL);
    {
        size_t bytes;
        (void)sb_lib_count(w->v->sbx, &bytes);
        T_ASSERT(bytes <= 1024 * 1024);
    }
    T_EQ_INT(put_file(w, ins, V2_SBX_F_AIRPORT, "Mine", apt, na), V2_SBX_R_OK); /* others still can */
    w->v->cfg.sweatbox_lib_mb = 64;

    T_CASE("sweatbox files: what is written in a short time is limited too");
    for (i = 0; i < 20; i++)
        if (put_file(w, ins, V2_SBX_F_AIRPORT, "Big", big, n) != V2_SBX_R_OK)
            break;
    T_ASSERT(i >= 4 && i < 20 && strstr(ans, T(server_sweatbox_upload_too_fast)) != NULL);
    {
        sb_client *c = sb_client_find(w->v->sbx, ins->session);
        T_ASSERT(c != NULL && !c->storing);
        if (c != NULL)
            c->acct->store_bytes = 0.0; /* how much of a file was left depends on how long it all took here */
    }
    ins = w_client(w, CID_INS, "EIDW_I3", V2_ROLE_ATC, 8, 1); /* the same person's next client */
    run(w, 500);
    T_EQ_INT(put_file(w, ins, V2_SBX_F_AIRPORT, "Big", big, n), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, T(server_sweatbox_upload_too_fast)) != NULL);
    T_EQ_INT(put_file(w, in2, V2_SBX_F_AIRPORT, "In time", apt, na), V2_SBX_R_OK); /* another's */
    run(w, 60000);
    T_EQ_INT(put_file(w, ins, V2_SBX_F_AIRPORT, "Big", big, n), V2_SBX_R_OK);
    free(big);
    free(q);
    free(apt);
    free(air);
    w_free(w);
}

static void test_restart(void)
{
    sw *w = w_new(25);
    ucl *ins, *adm;
    const sbxc_view *v;
    char cs[2][16];
    int32_t lat;
    int i;
    w->cfg.sweatbox = V2SRV_SBX_AUTO;
    w_server(w);
    adm = w_client(w, CID_ADMIN, "ADM", V2_ROLE_ATC, 12, 1);
    ins = w_client(w, CID_INS, "EIDW_I1", V2_ROLE_ATC, 8, 1);
    T_CASE("sweatbox: off until an administrator switches it on; kept");
    T_EQ_INT(sbxc_get(ins->s)->state, SBXC_OFF);
    T_EQ_INT(sbxc_get(adm->s)->state, SBXC_OFF);
    T_ASSERT(sbxc_get(adm->s)->server.may_admin && !sbxc_get(ins->s)->server.may_admin);
    T_EQ_INT(cmd(w, ins, "sweatbox on"), V2_SBX_R_ERROR);
    T_EQ_INT(cmd(w, ins, "open"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt("%s %s", T(server_sweatbox_off), T(server_sweatbox_power_ask_admin))) != NULL);
    T_EQ_INT(put_fixture(w, ins, V2_SBX_F_AIRPORT, "EIDW.apt", "x"), V2_SBX_R_ERROR);
    T_EQ_INT(cmd(w, adm, "sweatbox on"), V2_SBX_R_OK);
    run(w, 500);
    T_EQ_INT(sbxc_get(ins->s)->state, SBXC_READY);
    T_ASSERT(!sbxc_get(ins->s)->server.forced && desk_of(w) != 0);

    T_CASE("sweatbox: sessions are there again after a restart, paused");
    morning(w, ins);
    T_EQ_INT(cmd(w, ins, "allow ADM; freq 199.950; add i l j 28l 8; un"), V2_SBX_R_OK);
    run(w, 5000);
    snprintf(cs[0], sizeof cs[0], "EIN123");
    lat = sbxc_by_callsign(ins->s, "EIN123")->lat_e7;
    i = (int)sbxc_get(ins->s)->nac;
    v2srv_drain(w->v, TR(server_notice_shutting_down));
    run(w, 1500);
    T_EQ_INT(cmd(w, ins, "delall"), -1); /* nothing is obeyed any more */
    w_stop(w);
    w_server(w);
    T_ASSERT(sessions(w, 1) && w->v->sbx->on);
    ins = w_client(w, CID_INS, "EIDW_I9", V2_ROLE_ATC, 8, 1);
    run(w, 1500);
    v = sbxc_get(ins->s);
    T_ASSERT(v->state == SBXC_READY && v->nsessions == 1 && v->current == v->sessions[0].id);
    T_ASSERT(v->sessions[0].paused && v->sessions[0].freq_khz == 199950 && v->sessions[0].owner_cid == CID_INS &&
             strcmp(v->sessions[0].name, "EIDW morning") == 0 && strcmp(v->sessions[0].airport, "EIDW Dublin") == 0);
    T_EQ_INT((long long)v->nac, i);
    T_ASSERT(v->airport != NULL && v->nfiles == 2);
    T_ASSERT(sbxc_by_callsign(ins->s, cs[0]) != NULL && abs(sbxc_by_callsign(ins->s, cs[0])->lat_e7 - lat) < 3000);
    T_EQ_INT((long long)w->v->sbx->ss->nallowed, 1);
    T_EQ_INT(cmd(w, ins, "un; EIN123, sq 1111"), V2_SBX_R_OK);

    T_CASE("sweatbox: a stop without a drain keeps them too, as they are then");
    T_EQ_INT(cmd(w, ins, "open another; airport EIDW"), V2_SBX_R_OK);
    w_stop(w);
    w_server(w);
    T_ASSERT(sessions(w, 2));
    T_EQ_INT(w->v->sbx->ss != NULL && sbx_sim_find(w->v->sbx->ss->sim, "EIN123") != NULL
                 ? sbx_sim_find(w->v->sbx->ss->sim, "EIN123")->squawk : 0, 1111);

    T_CASE("sweatbox: off and on by an administrator: the sessions come back too");
    adm = w_client(w, CID_ADMIN, "ADM2", V2_ROLE_ATC, 12, 1);
    run(w, 500);
    T_EQ_INT(cmd(w, adm, "sweatbox off"), V2_SBX_R_OK);
    run(w, 1000);
    T_ASSERT(sbxc_get(adm->s)->state == SBXC_OFF && sbxc_get(adm->s)->nsessions == 0 && w->v->sbx->nss == 0);
    T_EQ_INT(cmd(w, adm, "sweatbox on"), V2_SBX_R_OK);
    T_ASSERT(sessions(w, 2));
    run(w, 1000);
    T_ASSERT(sbxc_get(adm->s)->state == SBXC_READY && sbxc_get(adm->s)->nsessions == 2);

    T_CASE("sweatbox: the options win over what is stored");
    w_stop(w);
    w->cfg.sweatbox = V2SRV_SBX_OFF;
    w->cfg.sweatbox_min_rating = 5;
    w_server(w);
    T_ASSERT(!w->v->sbx->on && w->v->sbx->min_rating == 5);
    adm = w_client(w, CID_ADMIN, "ADM3", V2_ROLE_ATC, 12, 1);
    run(w, 500);
    T_ASSERT(sbxc_get(adm->s)->state == SBXC_OFF && sbxc_get(adm->s)->server.forced);
    T_EQ_INT(cmd(w, adm, "sweatbox on"), V2_SBX_R_ERROR);
    T_EQ_INT(cmd(w, adm, "sweatbox rating 1"), V2_SBX_R_ERROR);
    w_stop(w);
    w->cfg.sweatbox = V2SRV_SBX_NONE;
    w_server(w);
    T_ASSERT(w->v->sbx == NULL);
    adm = w_client(w, CID_ADMIN, "ADM4", V2_ROLE_ATC, 12, 1);
    run(w, 500);
    T_EQ_INT(sbxc_get(adm->s)->state, SBXC_UNSUPPORTED);
    w_free(w);
}

/* Is there a session in this row of the database? */
static int kept_row(sw *w, int n)
{
    char key[64], b[1024];
    snprintf(key, sizeof key, "sweatbox.run.00001.%02d", n);
    return store_config_get(w->db, key, b, sizeof b) == 0 && b[0] != '\0';
}

static void restart(sw *w)
{
    v2srv_drain(w->v, TR(server_notice_shutting_down));
    run(w, 200);
    w_stop(w);
    w_server(w);
}

static void count_rows(void *ctx, const char *key, const char *value)
{
    (void)key;
    *(int *)ctx += *value != '\0';
}

static void test_kept(void)
{
    sw *w = w_new(26);
    ucl *ins, *adm;
    store *copy, *db;
    buf rep;
    char was[1024], now[1024];
    int i, n;
    w->cfg.sweatbox = V2SRV_SBX_AUTO;
    T_EQ_INT(store_config_set(w->db, "sweatbox.enabled", "1"), 0);
    w_server(w);
    ins = w_client(w, CID_INS, "EIDW_I1", V2_ROLE_ATC, 8, 1);
    run(w, 500);
    morning(w, ins);
    run(w, 1000);

    T_CASE("sweatbox kept: a server that stops while it brings them back loses none");
    v2srv_drain(w->v, TR(server_notice_shutting_down));
    run(w, 200);
    w_stop(w);
    T_ASSERT(kept_row(w, 0));
    w_server(w);
    for (i = 0; i < 20000 && !w->v->sbx->on; i++) { /* without waiting for the workers */
        loop_run_once(w->e.l, 0);
        (void)sim_run(&w->sm, w->sm.now + 1000u, NULL, NULL);
    }
    T_ASSERT(w->v->sbx->on && w->v->sbx->nss == 0);
    v2srv_drain(w->v, TR(server_notice_shutting_down));
    run(w, 200);
    w_stop(w);
    T_ASSERT(kept_row(w, 0));
    w_server(w);
    T_ASSERT(sessions(w, 1));

    T_CASE("sweatbox kept: on and off in one breath, and on, off, on");
    adm = w_client(w, CID_ADMIN, "ADM", V2_ROLE_ATC, 12, 1);
    run(w, 500);
    T_EQ_INT(cmd(w, adm, "sweatbox off"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, adm, "sweatbox on; sweatbox off"), V2_SBX_R_OK);
    run(w, 1000);
    T_ASSERT(kept_row(w, 0) && w->v->sbx->nss == 0);
    T_EQ_INT(store_config_set(w->db, "sweatbox.enabled", "1"), 0); /* and at once, as the switch itself does it */
    T_EQ_INT(sb_switch(w->v->sbx, 1), 1);
    T_EQ_INT(sb_switch(w->v->sbx, 0), 1);
    T_EQ_INT(sb_switch(w->v->sbx, 1), 1);
    run(w, 1000); /* once, not twice */
    T_EQ_INT((long long)w->v->sbx->nss, 1);

    T_CASE("sweatbox kept: a crash after they are back finds them again");
    T_ASSERT(kept_row(w, 0));
    copy = store_open(":memory:"); /* the database as it is now */
    buf_init(&rep, 65536);
    T_EQ_INT(migrate_copy(w->db, copy, TEXT_ENGLISH, &rep), 0);
    buf_free(&rep);
    restart(w);
    T_ASSERT(sessions(w, 1));
    w_stop(w);
    db = w->db;
    w->db = w->cfg.db = copy;
    w_server(w);
    T_ASSERT(sessions(w, 1));
    T_ASSERT(w->v->sbx->ss != NULL && sbx_sim_find(w->v->sbx->ss->sim, "EIN123") != NULL);
    w_stop(w);
    w->db = w->cfg.db = db;
    store_close(copy);

    T_CASE("sweatbox kept: one that cannot be read, or has no room, stays; the others are back");
    w_server(w);
    T_ASSERT(sessions(w, 1));
    ins = w_client(w, CID_INS, "EIDW_I2", V2_ROLE_ATC, 8, 1);
    run(w, 1000);
    T_EQ_INT(cmd(w, ins, "open second; airport EIDW Dublin; add i l j 28l 8"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "open third; airport EIDW Dublin"), V2_SBX_R_OK);
    v2srv_drain(w->v, TR(server_notice_shutting_down));
    run(w, 200);
    w_stop(w);
    T_ASSERT(kept_row(w, 0) && kept_row(w, 1) && kept_row(w, 2) && !kept_row(w, 3));
    T_EQ_INT(store_config_get(w->db, "sweatbox.run.00001.00", was, sizeof was), 0);
    snprintf(now, sizeof now, "sweatbox.run%c.00001.00.0000", was[0] == '2' ? 'e' : 'd');
    T_EQ_INT(store_config_set(w->db, now, "{\"format\": 1}"), 0); /* the first is damaged */
    w->cfg.sweatbox_sessions = 1;
    w_server(w);
    T_ASSERT(sessions(w, 1));
    T_ASSERT(w->v->sbx->ss != NULL && strcmp(w->v->sbx->ss->name, "second") == 0);
    restart(w);
    T_ASSERT(sessions(w, 1) && kept_row(w, 0) && kept_row(w, 1) && kept_row(w, 2));
    w->cfg.sweatbox_sessions = 16;
    restart(w);
    T_ASSERT(sessions(w, 2) && kept_row(w, 0));
    T_EQ_INT(store_config_get(w->db, "sweatbox.run.00001.00", now, sizeof now), 0);
    T_ASSERT(strcmp(was, now) == 0);

    T_CASE("sweatbox kept: closed by somebody, it is gone for good; a new one takes a free row");
    ins = w_client(w, CID_INS, "EIDW_I3", V2_ROLE_ATC, 8, 1);
    run(w, 1000);
    T_EQ_INT(cmd(w, ins, "join second; close"), V2_SBX_R_OK);
    run(w, 200);
    T_ASSERT(!kept_row(w, 1) && kept_row(w, 0) && kept_row(w, 2));
    n = 0;
    T_EQ_INT(store_config_prefix(w->db, "sweatbox.rund.00001.01.", count_rows, &n), 0);
    T_EQ_INT(store_config_prefix(w->db, "sweatbox.rune.00001.01.", count_rows, &n), 0);
    T_EQ_INT(n, 0);
    T_EQ_INT(cmd(w, ins, "open fourth; airport EIDW Dublin"), V2_SBX_R_OK);
    restart(w);
    T_ASSERT(sessions(w, 2) && kept_row(w, 1) && !kept_row(w, 3));

    T_CASE("sweatbox kept: as many as may run, and a damaged one besides");
    w->cfg.sweatbox_sessions = V2SRV_SBX_MAX_SESSIONS;
    restart(w);
    adm = w_client(w, CID_ADMIN, "ADM3", V2_ROLE_ATC, 12, 1);
    run(w, 1000);
    for (i = 2; i < (int)V2SRV_SBX_MAX_SESSIONS; i++) {
        T_EQ_INT(cmd(w, adm, "open; airport EIDW Dublin"), V2_SBX_R_OK);
        run(w, 100);
    }
    T_EQ_INT((long long)w->v->sbx->nss, V2SRV_SBX_MAX_SESSIONS);
    restart(w);
    T_ASSERT(sessions(w, V2SRV_SBX_MAX_SESSIONS) && kept_row(w, 0) && kept_row(w, (int)V2SRV_SBX_MAX_SESSIONS));
    w_free(w);
}

/* The scenario of the fixtures with its airport in the same file. */
static char *own_airport(size_t *n)
{
    size_t na, ns;
    char *apt = fixture("EIDW.airport.json", &na), *air = fixture("EIDW.scenario.json", &ns);
    sbx_air s;
    buf b;
    T_EQ_INT(sbx_scenario_read(slice_make(air, ns), &s, NULL, NULL), 0);
    s.own_airport = malloc(sizeof *s.own_airport);
    T_ASSERT(s.own_airport != NULL);
    if (s.own_airport != NULL)
        T_EQ_INT(sbx_airport_read(slice_make(apt, na), s.own_airport, NULL, NULL), 0);
    buf_init(&b, V2_SBX_FILE_MAX);
    T_EQ_INT(sbx_scenario_write(&s, &b), 0);
    sbx_air_free(&s);
    free(apt);
    free(air);
    *n = b.len;
    return b.p;
}

static void test_library(void)
{
    sw *w = w_new(29);
    ucl *ins;
    store *copy_db, *old;
    char *p, key[64], b[256];
    static char part[16384];
    size_t n;
    buf rep;
    w->cfg.sweatbox = V2SRV_SBX_AUTO;
    T_EQ_INT(store_config_set(w->db, "sweatbox.enabled", "1"), 0);
    w_server(w);
    ins = w_client(w, CID_INS, "EIDW_I1", V2_ROLE_ATC, 8, 1);
    run(w, 500);

    T_CASE("sweatbox files: a scenario with its own airport needs none on the server");
    p = own_airport(&n);
    T_EQ_INT(put_file(w, ins, V2_SBX_F_SCENARIO, "Own.scenario.json", p, n), V2_SBX_R_OK);
    free(p);
    T_EQ_INT(cmd(w, ins, "scenario own"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, T(server_sweatbox_scenario_own_airport)) != NULL &&
             strstr(ans, txt("%s 10L/28R", txt(T(server_sweatbox_airport_runways), "EIDW"))) != NULL);
    T_ASSERT(sbxc_get(ins->s)->nac > 0 && sbxc_get(ins->s)->airport != NULL);
    T_EQ_INT(cmd(w, ins, "EIN123, taxi f b4 28l; save on its way; close"), V2_SBX_R_OK);

    T_CASE("sweatbox files: copied to another database with everything else, and all of it there");
    p = big_airport(&n);
    T_EQ_INT(put_file(w, ins, V2_SBX_F_AIRPORT, "Big", p, n), V2_SBX_R_OK);
    free(p);
    copy_db = store_open(":memory:");
    buf_init(&rep, 65536);
    T_ASSERT(copy_db != NULL);
    T_EQ_INT(migrate_copy(w->db, copy_db, TEXT_ENGLISH, &rep), 0);
    T_EQ_INT(store_compare(w->db, copy_db, NULL), 0);
    buf_free(&rep);
    w_stop(w);
    old = w->db;
    w->db = w->cfg.db = copy_db;
    w_server(w);
    store_close(old);
    ins = w_client(w, CID_INS, "EIDW_I2", V2_ROLE_ATC, 8, 1);
    run(w, 1000);
    T_EQ_INT((long long)sbxc_get(ins->s)->nfiles, 3);
    T_EQ_INT(cmd(w, ins, "resume on its way"), V2_SBX_R_OK);
    T_ASSERT(sbxc_by_callsign(ins->s, "EIN123") != NULL);
    T_EQ_INT(cmd(w, ins, "open; airport big"), V2_SBX_R_OK);

    T_CASE("sweatbox files: what another server of the group changed shows here");
    snprintf(key, sizeof key, "sweatbox.file.%04u", (unsigned)sb_lib_find(w->v->sbx, V2_SBX_F_SCENARIO, "Own", 0)->slot);
    T_ASSERT(store_config_get(w->db, key, b, sizeof b) == 0 && strstr(b, "Own") != NULL);
    T_EQ_INT(store_config_set(w->db, key, ""), 0); /* it was deleted there */
    v2srv_config_changed(w->v, key);
    run(w, 5000);
    T_ASSERT(sb_lib_find(w->v->sbx, V2_SBX_F_SCENARIO, "Own", 0) == NULL && sbxc_get(ins->s)->nfiles == 2);
    T_EQ_INT(store_config_set(w->db, key, b), 0); /* and is there again */
    v2srv_config_changed(w->v, NULL);
    run(w, 5000);
    T_EQ_INT((long long)sbxc_get(ins->s)->nfiles, 3);
    T_EQ_INT(store_config_set(w->db, "sweatbox.min_rating", "9"), 0);
    v2srv_config_changed(w->v, "sweatbox.min_rating");
    run(w, 5000);
    T_EQ_INT(sbxc_get(ins->s)->state, SBXC_FORBIDDEN);
    T_EQ_INT(store_config_set(w->db, "sweatbox.min_rating", "8"), 0);
    v2srv_config_changed(w->v, "sweatbox.min_rating");
    run(w, 5000);
    T_EQ_INT(sbxc_get(ins->s)->state, SBXC_READY);

    T_CASE("sweatbox files: one that was damaged in the store is refused, and nothing else suffers");
    snprintf(key, sizeof key, "sweatbox.data.%04u.%04u",
             (unsigned)sb_lib_find(w->v->sbx, V2_SBX_F_AIRPORT, "Big", 0)->slot, 3u);
    T_ASSERT(store_config_get(w->db, key, part, sizeof part) == 0 && part[0] != 0);
    T_EQ_INT(store_config_set(w->db, key, "{\"x\":"), 0);
    T_EQ_INT(cmd(w, ins, "open; airport big"), V2_SBX_R_OK); /* another session has it, read when it was whole */
    while (w->v->sbx->ss != NULL)
        T_EQ_INT(cmd(w, ins, txt("join %u; close", (unsigned)w->v->sbx->ss->id)), V2_SBX_R_OK);
    run(w, 20000);
    T_EQ_INT(cmd(w, ins, "open; airport big"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, T(server_sweatbox_file_damaged)) != NULL);
    T_EQ_INT(answer(w, ins, sbxc_download(ins->s, ins->c, V2_SBX_F_AIRPORT, "Big", w_ms(w)), 5000), V2_SBX_R_ERROR);
    T_EQ_INT(cmd(w, ins, "scenario own; un"), V2_SBX_R_OK);
    w_free(w);
}

/* An airport to be slow with: taxiways A and B in so many parts, all over a
 * square of `wide` 1/100000 degrees, so that a route has very many ways to go. */
static char *dense_airport(int parts, int points, unsigned wide, size_t *n)
{
    buf b;
    char line[40];
    unsigned x = 7;
    int i, k;
    buf_init(&b, V2_SBX_FILE_MAX);
    buf_puts(&b, "icao=ZZZZ\nfield elevation=0\n[RUNWAY 09/27]\n1 1.1\n1 1.13\n[PARKING P]\n1.001 1.001\n");
    for (i = 0; i < parts; i++) {
        buf_puts(&b, i % 2 ? "[TAXIWAY B]\n" : "[TAXIWAY A]\n");
        for (k = 0; k < points; k++) {
            x = x * 1103515245u + 12345u;
            snprintf(line, sizeof line, "1.%05u 1.%05u\n", (x >> 8) % wide, (x >> 18) % wide);
            buf_puts(&b, line);
        }
    }
    T_ASSERT(!b.err);
    *n = b.len;
    return b.p;
}

#define DENSE_AC (SLOW > 1.0 ? 40 : 200)

/* Aircraft on stand P, each with 16 long routes to begin with. */
static char *dense_scenario(size_t *n)
{
    buf b;
    int i, k;
    buf_init(&b, V2_SBX_FILE_MAX);
    buf_puts(&b, "{\"format\": \"openfsd scenario\", \"version\": 1, \"airport\": \"ZZZZ\", \"aircraft\": [");
    for (i = 0; i < DENSE_AC; i++) {
        buf_puts(&b, i > 0 ? ",\n{\"callsign\": \"XX" : "\n{\"callsign\": \"XX");
        buf_put_i64(&b, i);
        buf_puts(&b, "\", \"type\": \"A320\", \"rules\": \"IFR\", \"at\": {\"stand\": \"P\"}, \"do\": [");
        for (k = 0; k < 16; k++)
            buf_puts(&b, k > 0 ? ", \"taxi A B A B A\"" : "\"taxi A B A B A\"");
        buf_puts(&b, "]}");
    }
    buf_puts(&b, "]}\n");
    T_ASSERT(!b.err);
    *n = b.len;
    return b.p;
}

/* Notices to an operator with these words in them; *more: what they add to
 * "N more like it". */
/* "9 more like it (EIN1, EIN2): ..." */
static int alike_named(const char *said)
{
    return text_like(said, TN(server_sweatbox_notice_alike_all, 2)) != NULL ||
           text_like(said, TN(server_sweatbox_notice_alike_some, 2)) != NULL;
}

static long number_in(const char *said)
{
    said += strcspn(said, "0123456789");
    return strtol(said, NULL, 10);
}

/* How many are messages that were left out. */
static int left_out(const ucl *t)
{
    const sbxc_line *l[SBXC_LINES];
    size_t n = sbxc_lines(t->s, 0, l, SBXC_LINES), i;
    int k = 0;
    for (i = 0; i < n; i++)
        k += text_like(l[i]->text, TN(server_sweatbox_notice_left_out, 2)) != NULL;
    return k;
}

static int notices(const ucl *t, const char *what, long *more)
{
    const sbxc_line *l[SBXC_LINES];
    size_t n = sbxc_lines(t->s, 0, l, SBXC_LINES), i;
    int k = 0;
    *more = 0;
    for (i = 0; i < n; i++)
        if (l[i]->kind == V2_SBX_R_NOTICE && strstr(l[i]->text, what) != NULL) {
            k++;
            if (text_like(l[i]->text, TN(server_sweatbox_notice_alike, 2)) != NULL || alike_named(l[i]->text))
                *more += number_in(l[i]->text);
        }
    return k;
}

/* How many lines the conversation had so far, its own commands included. */
static int said(const ucl *t)
{
    const sbxc_line *l[SBXC_LINES];
    size_t n = sbxc_lines(t->s, 0, l, SBXC_LINES);
    return n > 0 ? (int)l[n - 1u]->seq : 0;
}

/* 500 aircraft with 16 commands each that nobody can obey; all the same, or
 * each another. */
/* The end of a scenario's answer. */
static const char *commands_follow(void)
{
    return txt(T(server_sweatbox_answer_sentences), T(server_sweatbox_scenario_commands_follow),
               T(server_sweatbox_answer_go_on));
}

static void refused_scenario(sw *w, ucl *ins, int same)
{
    buf b;
    int i, k;
    buf_init(&b, V2_SBX_FILE_MAX);
    buf_puts(&b, "{\"format\": \"openfsd scenario\", \"version\": 1, \"airport\": \"EIDW\", \"aircraft\": [");
    for (i = 0; i < 500; i++) {
        buf_puts(&b, i > 0 ? ",\n{\"callsign\": \"BAD" : "\n{\"callsign\": \"BAD");
        buf_put_i64(&b, i);
        buf_puts(&b, "\", \"type\": \"A320\", \"at\": {\"position\": [53.4229, -6.");
        buf_put_i64(&b, 2300 + i);
        buf_puts(&b, "], \"altitude\": 242, \"heading\": 90, \"speed\": 0}, \"do\": [");
        for (k = 0; k < 16; k++) {
            buf_puts(&b, k > 0 ? ", \"taxi QQ" : "\"taxi QQ");
            if (!same) {
                buf_put_i64(&b, i);
                buf_puts(&b, "X");
                buf_put_i64(&b, k);
            } else if (k % 2)
                buf_puts(&b, " 28L");
            buf_puts(&b, "\"");
        }
        buf_puts(&b, "]}");
    }
    buf_puts(&b, "]}\n");
    T_ASSERT(!b.err);
    T_EQ_INT(put_file(w, ins, V2_SBX_F_SCENARIO, "bad.scenario.json", b.p, b.len), V2_SBX_R_OK);
    buf_free(&b);
    T_EQ_INT(cmd(w, ins, "delall; scenario bad"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_answer_sentences), txt(TN(server_sweatbox_aircraft_count, 500), 500u), "")) != NULL);
    T_ASSERT(strstr(ans, commands_follow()) != NULL);
}

static void test_refused(void)
{
    sw *w = w_new(34);
    ucl *ins;
    int i, k, before, most;
    long more;
    T_CASE("sweatbox: what goes wrong with a scenario's first commands is a few lines");
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w->cfg.sweatbox_aircraft = 500;
    w_server(w);
    ins = w_client(w, CID_INS, "EIDW_I1", V2_ROLE_ATC, 8, 1);
    run(w, 500);
    morning(w, ins);
    T_ASSERT(strstr(ans, T(server_sweatbox_scenario_commands_follow)) != NULL);

    before = said(ins);
    refused_scenario(w, ins, 1);
    for (i = 0; i < 60 && sbx_sim_due(w->v->sbx->ss->sim) > 0; i++)
        run(w, 1000);
    run(w, 7000);
    k = notices(ins, "QQ", &more);
    most = 1 + i / 5; /* what is alike is told together for 5 s at the most: a slow machine needs that more than once */
    T_ASSERT(k >= 2 && k <= 2 * most);
    {   /* the first of each time is told as it is, and the line for the others names some of them */
        const sbxc_line *l[SBXC_LINES];
        size_t n = sbxc_lines(ins->s, 0, l, SBXC_LINES), at;
        int named = 0;
        for (at = 0; at < n; at++)
            named += l[at]->kind == V2_SBX_R_NOTICE && alike_named(l[at]->text) && strstr(l[at]->text, "BAD") != NULL;
        T_ASSERT(k - named >= 1 && k - named <= most);
        T_EQ_INT(more + (k - named), 500 * 16); /* none is lost */
    }
    T_EQ_INT(left_out(ins), 0);
    T_ASSERT(said(ins) - before < 18 + 2 * most);

    before = said(ins);
    refused_scenario(w, ins, 0);
    for (i = 0; i < 60 && sbx_sim_due(w->v->sbx->ss->sim) > 0; i++)
        run(w, 1000);
    run(w, 7000);
    T_ASSERT(notices(ins, "QQ0X0", &more) > 0);
    T_ASSERT(left_out(ins) > 0);
    T_ASSERT(said(ins) - before < 60 + 10 * i); /* ten lines a second, and some at once */
    if (getenv("OPENFSD_SBX_TIMES"))
        printf("8000 refusals, each another: %d lines\n", said(ins) - before);
    w_free(w);
}

static sb_sess *owned(sw *w, int cid)
{
    sb_sess *ss;
    for (ss = w->v->sbx->ss; ss && ss->owner_cid != cid; ss = ss->next) {
    }
    return ss;
}

/* Command frequencies: such as every controller client can tune, and free. */
/* The answer to `open NAME`. */
static const char *opened(sw *w, const char *name, const char *khz)
{
    const sb_sess *s;
    for (s = w->v->sbx->ss; s != NULL && strcmp(s->name, name) != 0; s = s->next) {
    }
    return s == NULL ? "(it is not open)" : txt(T(server_sweatbox_session_opened), (unsigned)s->id, name, khz);
}

static void test_freqs(void)
{
    sw *w = w_new(35);
    ucl *ins, *two, *twr, *adm, *sup;
    sb_sess *ss;
    tclient fi;
    char line[1024];
    int i;
    w->cfg.sweatbox = V2SRV_SBX_AUTO;
    w->cfg.sweatbox_sessions = 64;
    w_server(w);
    adm = w_client(w, CID_ADMIN, "ADM", V2_ROLE_ATC, 12, 1);
    ins = w_client(w, CID_INS, "EIDW_I1", V2_ROLE_ATC, 8, 1);
    two = w_client(w, CID_INS2, "EIDW_I2", V2_ROLE_ATC, 8, 1);
    twr = w_client(w, CID_STU, "EIDW_TWR", V2_ROLE_ATC, 5, 0);
    login_atc(&w->e, &fi, "EIDW_GND", CID_STU2, 5);
    run(w, 200);
    c_atc(ins, 53.4264, -6.2499, 0, 136975);  /* its operator has it from the last time */
    c_atc(twr, 53.4264, -6.2499, 4, 136950);
    f_send(w, &fi, "%EIDW_GND:36920:3:100:5:53.42640:-6.24990:0"); /* the last digit cut off */
    run(w, 500);
    T_EQ_INT(cmd(w, adm, "sweatbox on"), V2_SBX_R_OK);
    run(w, 200);

    T_CASE("sweatbox: a session has a frequency that nobody else works on");
    T_EQ_INT(cmd(w, ins, "open one"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, opened(w, "one", "136.975")) != NULL);
    T_EQ_INT(cmd(w, two, "open two"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, opened(w, "two", "136.900")) != NULL);
    c_atc(twr, 53.4264, -6.2499, 4, 118600);
    run(w, 200);
    T_EQ_INT(cmd(w, two, "open three"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, opened(w, "three", "136.950")) != NULL);

    T_CASE("sweatbox: the frequency of a session can be another");
    T_EQ_INT(cmd(w, two, "freq 136.975"), V2_SBX_R_ERROR);
    T_EQ_INT(cmd(w, two, "freq 136.970"), V2_SBX_R_ERROR); /* the same one */
    T_EQ_INT(cmd(w, two, "freq 130.120"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_session_frequency), "130.125")) != NULL &&
             strstr(ans, T(server_sweatbox_session_frequency_odd)) == NULL);
    T_EQ_INT(cmd(w, two, "freq 199.997"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, T(server_sweatbox_session_frequency_odd)) != NULL);
    T_EQ_INT(cmd(w, two, "freq"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, "199.997") != NULL && strstr(ans, T(server_sweatbox_session_frequency_odd)) == NULL);

    T_CASE("sweatbox: a client that cuts the last digit off gives and hears commands there");
    f_close(&fi);
    login_atc(&w->e, &fi, "EIDW_I", CID_INS, 8);
    run(w, 200);
    f_send(w, &fi, "%EIDW_I:36970:0:100:8:53.42640:-6.24990:0");
    run(w, 500);
    morning(w, ins);
    f_text(w, &fi, "EIDW_I", "@36970", "EIN123, sq 1234");
    T_ASSERT(f_expect(w, &fi, "#TMEIN123:@36975:", line, sizeof line));
    T_EQ_INT(sbx_sim_find(owned(w, CID_INS)->sim, "EIN123")->squawk, 1234);
    c_say(ins, 0, 136975, "RYR45P, sq 2222");
    T_ASSERT(f_expect(w, &fi, "#TMEIDW_I1:@36975:RYR45P, sq 2222", line, sizeof line));

    T_CASE("sweatbox: kept sessions keep theirs, unless it is taken by now");
    T_EQ_INT(cmd(w, two, "join three; airport EIDW; freq 136.925; join two; airport EIDW; freq 136.900"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, adm, "sweatbox off"), V2_SBX_R_OK);
    run(w, 500);
    c_atc(twr, 53.4264, -6.2499, 4, 136900);
    run(w, 500);
    T_EQ_INT(cmd(w, adm, "sweatbox on"), V2_SBX_R_OK);
    T_ASSERT(sessions(w, 3));
    for (ss = w->v->sbx->ss; ss; ss = ss->next)
        T_EQ_INT(ss->khz, strcmp(ss->name, "two") == 0 ? 136950 : strcmp(ss->name, "three") == 0 ? 136925 : 136975);

    T_CASE("sweatbox: as many frequencies as there can be sessions");
    sup = w_client(w, CID_SUP, "EIDW_S", V2_ROLE_ATC, 11, 1);
    run(w, 500);
    for (i = 3; i < 64; i++)
        T_EQ_INT(cmd(w, sup, "open"), V2_SBX_R_OK);
    for (ss = w->v->sbx->ss; ss; ss = ss->next) {
        const sb_sess *x;
        T_ASSERT(ss->khz >= 135000 && ss->khz <= 136975 && ss->khz % 25u == 0 && ss->khz != 136900);
        for (x = ss->next; x; x = x->next)
            T_ASSERT(x->khz != ss->khz);
    }
    f_close(&fi);
    w_free(w);
}

#ifdef _WIN32 /* counted in steps of 16 ms */
#define TURN_MS (100.0 * SLOW)
#else
#define TURN_MS (20.0 * SLOW)
#endif

/* 300 commands that will be due at the same time, for the one aircraft there. */
static void dense_wait(sw *w, ucl *ins)
{
    char line[160];
    const sb_sess *z = owned(w, CID_INS);
    int i;
    T_EQ_INT(cmd(w, ins, "delall; add i s j @P; p"), V2_SBX_R_OK);
    if (z == NULL || sbx_sim_count(z->sim) != 1) {
        T_EQ_INT(0, 1);
        return;
    }
    for (i = 0; i < 300; i += 3) {
        snprintf(line, sizeof line, "%s, in 5 taxi A B A B A; in 5 taxi A B A B A; in 5 taxi A B A B A",
                 sbx_sim_at(z->sim, 0)->callsign);
        if (cmd(w, ins, line) != V2_SBX_R_OK)
            break;
    }
    T_EQ_INT(i, 300);
}

static void test_dense(void)
{
    sw *w = w_new(33);
    ucl *ins, *two, *sup;
    size_t na, ns;
    char *apt = dense_airport(1000, 28, 60000, &na), *sc = dense_scenario(&ns), line[80];
    int times = getenv("OPENFSD_SBX_TIMES") != NULL, i, k, n = 0;
    double one = 0.0;
    uint32_t id, waits;
    uint64_t t0, worst = 0;
    sb_sess *ss, *z;
    T_CASE("sweatbox: no command holds up the loop, whatever the airport");
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w_server(w);
    ins = w_client(w, CID_INS, "EIDW_I1", V2_ROLE_ATC, 8, 1);
    two = w_client(w, CID_INS2, "EIDW_I2", V2_ROLE_ATC, 8, 1);
    sup = w_client(w, CID_SUP, "EIDW_S", V2_ROLE_ATC, 11, 1);
    run(w, 500);
    /* As large as a file may be: refused, by a worker. */
    T_EQ_INT(put_file(w, ins, V2_SBX_F_AIRPORT, "Z", apt, na), V2_SBX_R_ERROR);
    T_ASSERT(w->worst_ms < TURN_MS);
    free(apt);
    /* About the slowest for routes that is taken. */
    apt = dense_airport(4, 27, 2500, &na);
    T_EQ_INT(put_file(w, ins, V2_SBX_F_AIRPORT, "Z", apt, na), V2_SBX_R_OK);
    T_EQ_INT(put_file(w, ins, V2_SBX_F_SCENARIO, "S", sc, ns), V2_SBX_R_OK);
    free(apt);
    free(sc);
    T_EQ_INT(cmd(w, two, "open y; airport Z; add i s j @P; allow EIDW_I1"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "open z; airport Z; allow EIDW_I2"), V2_SBX_R_OK);
    if ((z = owned(w, CID_INS)) == NULL) {
        T_EQ_INT(0, 1);
        return;
    }

    w->worst_ms = 0.0;
    T_EQ_INT(cmd(w, ins, "scenario S"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_answer_sentences),
                             txt(TN(server_sweatbox_aircraft_count, SLOW > 1.0 ? 40 : 200), SLOW > 1.0 ? 40u : 200u), "")) != NULL);
    T_ASSERT(strstr(ans, commands_follow()) != NULL);
    T_ASSERT(sbx_sim_due(z->sim) > 0);
    /* Meanwhile everybody goes on: another session with commands as slow, one
     * after another, and those for this session. */
    for (i = 0; i < 3000 && sbx_sim_due(z->sim) > 0; i++) {
        for (k = 0; k < 8; k++)
            (void)sbxc_command(two->s, two->c, 0, "in 2 info", w_ms(w));
        t0 = w->sm.now;
        T_EQ_INT(cmd(w, ins, i % 3 == 0 ? "list" : i % 3 == 1 ? "XX39, info" : "autodel off"), V2_SBX_R_OK);
        if (w->sm.now - t0 > worst)
            worst = w->sm.now - t0;
        run(w, 200);
        n++;
    }
    T_EQ_INT((long long)sbx_sim_due(z->sim), 0);
    T_ASSERT(n > 5 || SLOW > 1.0);
    T_ASSERT(worst <= 500 * 1000u);
    if (times)
        printf("%d aircraft with 16 first commands: a turn of the loop at most %.1f ms, a command answered in %.0f ms "
               "at most\n", (int)DENSE_AC, w->worst_ms, (double)worst / 1e3);
    T_ASSERT(w->worst_ms < TURN_MS);

    dense_wait(w, ins);
    w->worst_ms = 0.0;
    T_EQ_INT(cmd(w, ins, "un"), V2_SBX_R_OK);
    run(w, 8000);
    if (times)
        printf("300 commands due: a turn of the loop at most %.1f ms\n", w->worst_ms);
    T_ASSERT(w->worst_ms < TURN_MS);

    dense_wait(w, ins);
    w->worst_ms = 0.0;
    id = sbxc_command(ins->s, ins->c, 0, "skip 60", w_ms(w));
    for (i = 0; i < 100 && sbxc_pending(ins->s, id); i++)
        run(w, 1000);
    T_EQ_INT(answer(w, ins, id, 1000), V2_SBX_R_OK);
    if (times)
        printf("skip over 300 commands: a turn of the loop at most %.1f ms\n", w->worst_ms);
    T_ASSERT(w->worst_ms < TURN_MS);

    T_CASE("sweatbox: many sessions with a queue have their turns, and hold up nobody");
    T_EQ_INT(cmd(w, ins, "delall; close"), V2_SBX_R_OK);
    for (i = 0; i < 14; i++) {
        snprintf(line, sizeof line, "open s%d; airport Z; add i s j @P", i);
        T_EQ_INT(cmd(w, sup, line), V2_SBX_R_OK);
    }
    run(w, 5000);
    /* Each session has its command in a turn, however long that takes on this machine. */
    for (ss = w->v->sbx->ss, i = 0; ss != NULL && sbx_sim_count(ss->sim) == 1 && i < 5; i++) {
        const long long since = loop_now_us(); /* finer than w_worked(); the least of five is this thread's own */
        double ms;
        T_EQ_INT(sbx_sim_command(ss->sim, sbx_sim_at(ss->sim, 0)->id, "taxi A B A B A", NULL, NULL), 0);
        ms = (double)(loop_now_us() - since) / 1e3;
        if (i == 0 || ms < one)
            one = ms;
    }
    w->worst_ms = 0.0;
    for (ss = w->v->sbx->ss, waits = 0; ss; ss = ss->next)
        if (sbx_sim_count(ss->sim) == 1)
            for (k = 0, id = sbx_sim_at(ss->sim, 0)->id; k < 100; k++)
                waits += sbx_sim_command(ss->sim, id, "in 1 taxi A B A B A", NULL, NULL) == 0;
    T_ASSERT(waits >= 1400);
    for (ss = w->v->sbx->ss; ss; ss = ss->next)
        sbx_sim_set_paused(ss->sim, 0);
    for (i = 0; i < 60 && waits > 0; i++) {
        run(w, 1000);
        for (ss = w->v->sbx->ss, waits = 0; ss; ss = ss->next)
            waits += (uint32_t)sbx_sim_due(ss->sim);
    }
    T_EQ_INT(waits, 0);
    if (times)
        printf("15 sessions with 100 commands due: a turn of the loop at most %.1f ms, a command %.2f ms\n", w->worst_ms, one);
    T_ASSERT(w->worst_ms < TURN_MS + 14.0 * one);
    w_free(w);
}

static void test_table(void)
{
    sw *w = w_new(26);
    ucl *adm;
    size_t i;
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w_server(w);
    adm = w_client(w, CID_ADMIN, "ADM", V2_ROLE_ATC, 12, 1);
    run(w, 500);
    T_CASE("sweatbox: every command of the table is one the server knows");
    morning(w, adm);
    for (i = 0; i < sbx_cmd_count(); i++) {
        const sbx_cmd *c = sbx_cmd_at(i);
        char line[SBX_HELP_MAX + 32];
        int r;
        if (sbxc_get(adm->s)->current == 0)
            T_EQ_INT(cmd(w, adm, "scenario eidw morning"), V2_SBX_R_OK);
        snprintf(line, sizeof line, "EIN123, %s", c->example);
        r = cmd(w, adm, line);
        T_ASSERT(r == V2_SBX_R_OK || r == V2_SBX_R_ERROR);
        T_ASSERT(text_like(ans, T(server_sweatbox_answer_unknown_command)) == NULL &&
                 text_like(ans, T(server_sweatbox_answer_not_yet)) == NULL);
        snprintf(line, sizeof line, "help %s", c->name);
        T_EQ_INT(cmd(w, adm, line), V2_SBX_R_OK);
    }
    T_EQ_INT(cmd(w, adm, "help hidden"), V2_SBX_R_ERROR);
    T_EQ_INT(cmd(w, adm, "help session"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, "watch") == NULL && strstr(ans, "sessions") != NULL);
    w_free(w);
}

/* A scenario whose aircraft all begin with 15 taxi routes. */
static char *busy(size_t *n)
{
    buf b;
    int i, k;
    buf_init(&b, V2_SBX_FILE_MAX);
    buf_puts(&b, "{\"format\": \"openfsd scenario\", \"version\": 1, \"airport\": \"EIDW\", \"aircraft\": [");
    for (i = 0; i < 100; i++) {
        buf_puts(&b, i > 0 ? ",\n{\"callsign\": \"BSY" : "\n{\"callsign\": \"BSY");
        buf_put_i64(&b, i);
        buf_puts(&b, "\", \"type\": \"A320\", \"at\": {\"position\": [53.4229, -6.");
        buf_put_i64(&b, 2650 + i * 2);
        buf_puts(&b, "], \"altitude\": 242, \"heading\": 90, \"speed\": 0}, \"do\": [");
        for (k = 0; k < 15; k++)
            buf_puts(&b, "\"taxi b a 10r\", ");
        buf_puts(&b, "\"remarks done\"]}");
    }
    buf_puts(&b, "]}\n");
    T_ASSERT(!b.err);
    *n = b.len;
    return b.p;
}

static void test_busy(void)
{
    sw *w = w_new(31);
    ucl *ins, *two;
    sb_sess *a, *b;
    sbx_sim_state st;
    size_t n, i, left;
    uint32_t before, stood;
    char *p = busy(&n);
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w_server(w);
    ins = w_client(w, CID_INS, "EIDW_I1", V2_ROLE_ATC, 8, 1);
    two = w_client(w, CID_INS2, "EIDW_I2", V2_ROLE_ATC, 8, 1);
    run(w, 500);
    morning(w, two);
    T_EQ_INT(cmd(w, two, "un"), V2_SBX_R_OK);
    T_EQ_INT(put_file(w, ins, V2_SBX_F_SCENARIO, "busy.scenario.json", p, n), V2_SBX_R_OK);
    free(p);
    T_CASE("sweatbox: the first commands of a large scenario hold up no other session");
    T_EQ_INT(cmd(w, ins, "open busy; airport eidw; scenario busy"), V2_SBX_R_OK);
    b = w->v->sbx->ss;
    a = b->next;
    T_ASSERT(a != NULL && a->next == NULL);
    if (sbx_sim_count(a->sim) == 100) {
        sb_sess *x = a;
        a = b;
        b = x;
    }
    T_EQ_INT(sbx_sim_count(b->sim), 100);
    sbx_sim_get_state(a->sim, &st);
    before = st.elapsed_ms;
    sbx_sim_get_state(b->sim, &st);
    stood = st.elapsed_ms; /* its time went by until the scenario was there */
    left = sbx_sim_due(b->sim);
    for (i = 0; i < 600 && sbx_sim_due(b->sim) > 0; i++) {
        run(w, 50);
        T_ASSERT(sbx_sim_due(b->sim) < left || left == 0 || i < 4); /* the next step may be 200 ms away */
        left = sbx_sim_due(b->sim);
    }
    T_EQ_INT(left, 0);
    run(w, 1000);
    sbx_sim_get_state(a->sim, &st);
    T_ASSERT(st.elapsed_ms - before >= (uint32_t)i * 50u); /* it never stood still */
    sbx_sim_get_state(b->sim, &st);
    T_ASSERT(st.paused && st.elapsed_ms == stood);
    for (i = 0; i < sbx_sim_count(b->sim); i++)
        T_EQ_STR(sbx_sim_at(b->sim, i)->remarks, "done");
    T_EQ_INT(cmd(w, ins, "un"), V2_SBX_R_OK);
    run(w, 2000);
    sbx_sim_get_state(b->sim, &st);
    T_ASSERT(st.elapsed_ms - stood >= 1500);
    w_free(w);
}

static void test_hostile(void)
{
    sw *w = w_new(27);
    ucl *bad, *ins;
    char line[V2_SBX_LINE_MAX + 1];
    size_t i, n;
    v2_msg m;
    uint64_t t0;
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w_server(w);
    ins = w_client(w, CID_INS, "EIDW_I1", V2_ROLE_ATC, 8, 1);
    bad = w_client(w, CID_INS2, "BAD", V2_ROLE_ATC, 8, 0);
    run(w, 500);
    morning(w, ins);
    T_CASE("sweatbox: one that floods it holds up nobody else");
    for (n = 0; n + 6 < sizeof line; n += 5)
        memcpy(line + n, "open;", 5);
    line[n] = '\0';
    for (i = 0; i < 100; i++) {
        v2_msg_init(&m, V2_MSG_SWEATBOX_COMMAND);
        m.u.sbx_command.id = (uint32_t)i + 1u;
        m.u.sbx_command.line = slice_cstr(line);
        (void)v2c_send(bad->c, &m);
    }
    run(w, 50);
    t0 = w->sm.now;
    T_EQ_INT(cmd(w, ins, "EIN123, sq 1234; info; list"), V2_SBX_R_OK);
    T_ASSERT(w->sm.now - t0 < SEC / 2);
    run(w, 3000);
    T_ASSERT(w->v->sbx->nss <= 5 && bad->online);
    {
        const sb_client *c = sb_client_find(w->v->sbx, bad->session);
        T_ASSERT(c == NULL || c->nq <= SB_MAX_QUEUED);
    }

    T_CASE("sweatbox: lines of any sort");
    {
        static const char *const x[] = {
            ";", ";;;;", ",", ", ,", "EIN123,", "EIN123,;EIN123,", "\xc3\xa9\xc3\xa9", "a,b,c", "EIN123, say",
            "EIN123, in 1 in 1 in 1 sq 1", "in 5 save x", "in 1 close", "join -1", "join 99999999999999999999",
            "freq 0", "freq 1e9", "freq 999.999", "open \xc3\xa9", "skip 0", "skip 99999999", "back -5",
            "arrivals 28l 100000 0.0001", "departures -4", "EIN123, moveto nan nan", "EIN123, moveto 1e308 1e308",
            "EIN123, dct 91 181", "EIN123, spd 1e9", "EIN123, cm 99999999", "EIN123, fh 100000",
            "EIN123, rename SWEATBOX", "EIN123, rename EIDW_I1", "EIN123, rename BAD", "EIN123, rename RYR45P",
            "add i l j 28l 999999", "add x y z q", "ps 1e9", "seed 99999999999999999999", "setairline ::::",
            "EIN123, remarks a:b:c", "EIN123, fp a:b 100 a:b c d", "sweatbox on on on", "help help", "files files",
            "stands stands", "list %s%s%n"
        };
        for (i = 0; i < sizeof x / sizeof x[0]; i++) {
            int r = cmd(w, ins, x[i]);
            T_ASSERT(r == V2_SBX_R_OK || r == V2_SBX_R_ERROR);
            if (r != V2_SBX_R_OK && r != V2_SBX_R_ERROR)
                printf("  after \"%s\"\n", x[i]);
            run(w, 200);
        }
    }
    T_ASSERT(ins->online && sbxc_get(ins->s)->nac <= 200 && w->v->sbx->planes <= 500);
    {   /* nobody else's callsign was taken */
        const v2s_sess *s;
        for (s = w->v->all; s; s = s->all_next)
            if (s->virt != NULL)
                T_ASSERT(strcmp(s->label, "EIDW_I1") != 0 && strcmp(s->label, "BAD") != 0);
    }
    T_EQ_INT(cmd(w, ins, "join 1; un"), V2_SBX_R_OK);
    run(w, 10000);

    T_CASE("sweatbox: no more aircraft than there is room for");
    T_EQ_INT(cmd(w, ins, "delall"), V2_SBX_R_OK);
    for (i = 0; i < 40; i++)
        (void)cmd(w, ins, "departures 20; arrivals 28l 20 3");
    run(w, 2000);
    T_ASSERT(sbxc_get(ins->s)->nac <= 200 && w->v->sbx->planes == sbxc_get(ins->s)->nac);
    T_ASSERT(sbxc_get(ins->s)->nac > 10);

    T_CASE("sweatbox: pieces of files without end count as messages, whoever sends them");
    {
        ucl *stu = w_client(w, CID_STU, "FLOOD", V2_ROLE_ATC, 2, 0);
        unsigned long long lim = w->v->st.rate_limited, ref = w->v->sbx->st.uploads_refused;
        run(w, 500);
        for (i = 0; i < 300; i++)
            piece(stu, V2_SBX_OP_PUT, V2_SBX_F_AIRPORT, (uint32_t)i + 1u, "x", 1000, 0, line, 100);
        run(w, 1000);
        T_ASSERT(w->v->st.rate_limited - lim > 40);
        T_ASSERT(w->v->sbx->st.uploads_refused - ref <= 130);
        run(w, 2000);
        T_ASSERT(!stu->online);
        /* An operator has the pieces of an upload besides, but no more. */
        run(w, 5000);
        T_ASSERT(bad->online);
        lim = w->v->st.rate_limited;
        for (i = 0; i < 300; i++)
            piece(bad, V2_SBX_OP_PUT, V2_SBX_F_AIRPORT, (uint32_t)i + 1u, "x", 1000, 0, line, 100);
        run(w, 1000);
        T_ASSERT(w->v->st.rate_limited - lim > 40);
        run(w, 32000); /* what was begun is forgotten */
        T_EQ_INT((long long)w->v->sbx->up_bytes, 0);
        T_ASSERT(ins->online);
    }

    T_CASE("sweatbox: what an account may do is not more with several clients, or after a new login");
    {
        ucl *x[3];
        unsigned long long was = w->v->sbx->st.commands;
        const uint64_t began = w->sm.now; /* a login takes as long as this machine needs for it */
        unsigned k, round;
        for (round = 0; round < 3; round++) {
            for (k = 0; k < 3; k++)
                x[k] = w_client(w, CID_SUP, "MANY", V2_ROLE_ATC, 11, 0);
            for (i = 0; i < 60; i++)
                for (k = 0; k < 3; k++) {
                    v2_msg_init(&m, V2_MSG_SWEATBOX_COMMAND);
                    m.u.sbx_command.id = (uint32_t)i + 1u;
                    m.u.sbx_command.line = slice_cstr("sweatbox");
                    (void)v2c_send(x[k]->c, &m);
                }
            run(w, 300);
            for (k = 0; k < 3; k++)
                v2c_stop(x[k]->c, w->sm.now);
        }
        run(w, 100);
        T_ASSERT(w->v->sbx->st.commands - was >= 120);
        /* 120 at once, 30 a second */
        T_ASSERT((double)(w->v->sbx->st.commands - was) <= 121.0 + 30.0 * (double)(w->sm.now - began) / 1e6);
        run(w, 10000);
        T_ASSERT(w->v->sbx->nacc <= w->v->sbx->ncl); /* and it is not remembered for ever */
        /* The time they take, too: one client's commands used it up. */
        x[0] = w_client(w, CID_SUP, "SUP_A", V2_ROLE_ATC, 11, 1);
        x[1] = w_client(w, CID_SUP, "SUP_B", V2_ROLE_ATC, 11, 1);
        run(w, 500);
        T_EQ_INT(cmd(w, x[0], "sweatbox"), V2_SBX_R_OK);
        T_EQ_INT(cmd(w, x[1], "sweatbox"), V2_SBX_R_OK);
        T_ASSERT(sb_client_find(w->v->sbx, x[0]->session)->acct == sb_client_find(w->v->sbx, x[1]->session)->acct);
        sb_client_find(w->v->sbx, x[0]->session)->acct->cmd_us = -SB_CMD_US_BURST;
        {
            const uint64_t t = w->sm.now;
            sb_account *a;
            v2c_stop(x[0]->c, w->sm.now);
            run(w, 100);
            x[0] = w_client(w, CID_SUP, "SUP_C", V2_ROLE_ATC, 11, 1);
            a = sb_client_find(w->v->sbx, x[0]->session)->acct;
            T_ASSERT(a->cmd_us <= -SB_CMD_US_BURST + SB_CMD_US_PER_S * (double)(w->sm.now - t) / 1e6 + 10000.0);
            a->cmd_us = -SB_CMD_US_BURST; /* a login takes as long as this machine needs for it */
        }
        k = sbxc_command(x[0]->s, x[0]->c, 0, "sweatbox", w_ms(w));
        T_EQ_INT(answer(w, x[0], k, 3000), -1);
        T_EQ_INT(cmd(w, ins, "sweatbox"), V2_SBX_R_OK);
        T_EQ_INT(answer(w, x[0], k, 3000), V2_SBX_R_OK);
    }

    T_CASE("sweatbox: an upload without a number is refused and holds nothing");
    {
        size_t na;
        char *apt = fixture("EIDW.airport.json", &na);
        ucl *raw = w_client(w, CID_SUP, "RAW", V2_ROLE_ATC, 11, 0);
        unsigned long long ref = w->v->sbx->st.uploads_refused;
        run(w, 500);
        for (i = 0; i < 40; i++) {
            if (i % 5 == 0) /* another number is over: 0 is not the last one that was */
                PUT(raw, (uint32_t)i + 7u, "bad/name", 100, 0, line, 100);
            PUT(raw, 0, "x", V2_SBX_FILE_MAX, 0, "", 0);
            PUT(raw, 0, "x", 200, 0, line, 200);
            run(w, 100);
        }
        T_EQ_INT((long long)w->v->sbx->up_bytes, 0);
        T_ASSERT(w->v->sbx->st.uploads_refused - ref >= 16 && raw->online);
        PUT(raw, 99, "x", 1000, 0, line, 100); /* and one that is left in the middle */
        run(w, 100);
        T_EQ_INT((long long)w->v->sbx->up_bytes, 1000);
        v2c_stop(raw->c, w->sm.now);
        run(w, 1000);
        T_EQ_INT((long long)w->v->sbx->up_bytes, 0);
        T_EQ_INT(put_file(w, ins, V2_SBX_F_AIRPORT, "EIDW", apt, na), V2_SBX_R_OK);
        free(apt);
    }
    w_free(w);
}

/* ---- navigation data ------------------------------------------------------------------ */

/* The invented world (nav_world.h) as a file, with n more points around it: the builder leaves out what is too far when
 * that is too much. */
static char *nav_file(const char *cycle, const char *from, const char *to, const char *source, unsigned more, size_t *n)
{
    sbx_navb *b = sbx_navb_new();
    const sbx_nav *set = NULL;
    sbx_navb_cut cut;
    char err[300] = "";
    unsigned i;
    buf out;
    memset(&cut, 0, sizeof cut);
    cut.icao = "XXDB";
    T_ASSERT(b != NULL && nav_world_fill(b) == 0);
    sbx_navb_cycle(b, cycle, from, to, source);
    for (i = 0; i < more; i++) {
        static const char az[] = "ABCDEFGHJKLMNPQRSTUVWXYZ0123456789";
        sbx_nav_pt p;
        uint32_t r = (i + 1u) * 2654435761u, q = r ^ (r >> 15);
        unsigned k = i, c;
        memset(&p, 0, sizeof p);
        for (c = 5; c > 1; c--, k /= 34u)
            p.id[c - 1u] = az[k % 34u];
        p.id[0] = 'Z';
        snprintf(p.region, sizeof p.region, "XX");
        snprintf(p.name, sizeof p.name, "INVENTED %u", i);
        p.kind = SBX_NV_FIX;
        p.var = -3.0f;
        p.pos.lat = NAV_WORLD_LAT + ((double)(r >> 12) / 1048576.0 - 0.5) * 18.0;
        p.pos.lon = NAV_WORLD_LON + ((double)((q * 40503u) >> 12) / 1048576.0 - 0.5) * 30.0;
        T_EQ_INT(sbx_navb_point(b, &p), 0);
    }
    if (sbx_navb_make(b, &cut, &set, NULL, TEXT_ENGLISH, err, sizeof err) != 0)
        t_fail(__FILE__, __LINE__, "%s", err);
    buf_init(&out, SBX_NAV_FILE_MAX);
    T_EQ_INT(set != NULL ? sbx_nav_write(set, &out) : -1, 0);
    sbx_nav_drop(set);
    sbx_navb_free(b);
    *n = out.len;
    return out.p;
}

/* XXDB on the ground, for everybody. */
static void nav_airport(sw *w, ucl *t, const char *name)
{
    sbx_apt a;
    buf b;
    memset(&a, 0, sizeof a);
    T_EQ_INT(nav_world_apt(&a), 0);
    buf_init(&b, V2_SBX_FILE_MAX);
    T_EQ_INT(sbx_airport_write(&a, &b), 0);
    T_EQ_INT(put_file(w, t, V2_SBX_F_AIRPORT, name, b.p, b.len), V2_SBX_R_OK);
    buf_free(&b);
    sbx_apt_free(&a);
}

static const v2_sbx_file *listed(ucl *t, const char *name, int cid)
{
    const sbxc_view *v = sbxc_get(t->s);
    size_t i;
    for (i = 0; i < v->nfiles; i++)
        if (v->files[i].kind == V2_SBX_F_NAVDATA && strcmp(v->files[i].name, name) == 0 && v->files[i].owner_cid == (uint32_t)cid)
            return &v->files[i];
    return NULL;
}

static size_t navfiles(ucl *t)
{
    const sbxc_view *v = sbxc_get(t->s);
    size_t i, n = 0;
    for (i = 0; i < v->nfiles; i++)
        n += v->files[i].kind == V2_SBX_F_NAVDATA;
    return n;
}

/* A window that wants all there is of navigation data. */
static ucl *nav_client(sw *w, int cid, const char *label, int rating)
{
    ucl *t = w_client(w, cid, label, V2_ROLE_ATC, rating, 1);
    sbxc_want(t->s, t->c, SBXC_NAV_ALL, w_ms(w));
    run(w, 500);
    return t;
}

/* 1: it has this file for the session it is in. */
static int has_nav(ucl *t, const char *p, size_t n)
{
    const sbxc_view *v = sbxc_get(t->s);
    return sbxc_nav(t->s) == SBXC_NAVDATA_HERE && v->navdata_len == n && memcmp(v->navdata, p, n) == 0;
}

static int nav_is(const ucl *t, int state, const char *name, const char *cycle)
{
    const v2_sbx_session *s = sbxc_current(t->s);
    return s != NULL && sbxc_nav(t->s) == state && strcmp(s->navdata, name) == 0 && strcmp(s->nav_cycle, cycle) == 0;
}

static const v2_sbx_session *session_named(ucl *t, const char *name)
{
    const sbxc_view *v = sbxc_get(t->s);
    size_t i;
    for (i = 0; i < v->nsessions; i++)
        if (strcmp(v->sessions[i].name, name) == 0)
            return &v->sessions[i];
    return NULL;
}

static int fetch(sw *w, ucl *t, const char *name, char **p, size_t *n)
{
    uint32_t id = sbxc_download(t->s, t->c, V2_SBX_F_NAVDATA, name, w_ms(w));
    int rc = answer(w, t, id, 60000);
    *p = NULL;
    *n = 0;
    (void)sbxc_take(t->s, id, p, n);
    return rc;
}

static void test_navdata(void)
{
    sw *w = w_new(41);
    ucl *own, *two;
    char *a, *b, *old, *got, *bad;
    size_t na, nb, nold, n, i;
    const v2_sbx_file *f;
    uint32_t gen;
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w_server(w);
    own = nav_client(w, CID_INS, "XXDB_I1", 8);
    two = nav_client(w, CID_INS, "XXDB_I2", 8); /* the same account in another window */
    a = nav_file("2613", "2026-12-24", "2027-01-20", "made up", 0, &na);
    old = nav_file("2612", "2026-11-26", "2026-12-23", "made up", 0, &nold);
    b = nav_file("2701", "2027-01-21", "2027-02-17", "made up", 3000, &nb);

    T_CASE("sweatbox navdata: stored, listed and fetched as it was");
    T_EQ_INT(sbxc_get(own->s)->server.max_navdata, SBX_NAV_FILE_MAX);
    nav_airport(w, own, "XXDB");
    T_EQ_INT(cmd(w, own, "airport XXDB"), V2_SBX_R_OK); /* before there is any */
    T_ASSERT(strstr(ans, T(server_sweatbox_nav_none)) == NULL);
    T_EQ_INT(sbxc_nav(own->s), SBXC_NAVDATA_NONE);
    T_EQ_INT(cmd(w, own, "navdata"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, T(server_sweatbox_nav_none)) != NULL && strstr(ans, txt(T(server_sweatbox_nav_there_is_none), "XXDB")) != NULL);
    T_EQ_INT(put_file(w, own, V2_SBX_F_NAVDATA, "XXDB 2612.navdata", old, nold), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_upload_stored_navdata), "XXDB 2612", "XXDB 2612")) != NULL);
    T_EQ_INT(put_file(w, own, V2_SBX_F_NAVDATA, "XXDB 2613", a, na), V2_SBX_R_OK);
    run(w, 500);
    f = listed(two, "XXDB 2613", CID_INS);
    T_ASSERT(f != NULL && f->mine && !f->shared && !f->closed && f->size == na);
    if (f != NULL) {
        T_EQ_STR(f->icao, "XXDB");
        T_EQ_STR(f->cycle, "2613");
        T_EQ_STR(f->from, "2026-12-24");
        T_EQ_STR(f->to, "2027-01-20");
        T_EQ_STR(f->source, "made up");
    }
    T_EQ_INT(fetch(w, two, "xxdb 2613", &got, &n), V2_SBX_R_OK);
    T_ASSERT(got != NULL && n == na && memcmp(got, a, na) == 0);
    free(got);
    T_EQ_INT(cmd(w, own, "files navdata"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_nav_item_until), "XXDB 2613", "2613", "2027-01-20")) != NULL);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_nav_item_over), "XXDB 2612", "2612", "2026-12-23")) != NULL);

    T_CASE("sweatbox navdata: an airport takes the newest, and says so; the window gets it once");
    T_EQ_INT(cmd(w, own, "airport XXDB"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_nav_used_until), "XXDB 2613", "2613", "2027-01-20")) != NULL);
    run(w, 5000);
    T_ASSERT(has_nav(own, a, na) && nav_is(own, SBXC_NAVDATA_HERE, "XXDB 2613", "2613"));
    gen = sbxc_get(own->s)->navdata_gen;
    n = (size_t)own->navpieces;
    T_EQ_INT(cmd(w, own, "un; navdata; pause"), V2_SBX_R_OK);
    run(w, 5000);
    T_ASSERT(sbxc_get(own->s)->navdata_gen == gen && (size_t)own->navpieces == n && two->navpieces > 0);
    T_EQ_INT(cmd(w, two, "join XXDB"), V2_SBX_R_OK);
    run(w, 5000);
    T_ASSERT(has_nav(two, a, na));
    T_ASSERT(w->v->sbx->ss != NULL && sbx_sim_nav(w->v->sbx->ss->sim) != NULL);

    T_CASE("sweatbox navdata: another one, by name; one that is over is used all the same; off");
    T_EQ_INT(cmd(w, own, "navdata XXDB 2612"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_nav_used_over), "XXDB 2612", "2612", "2026-12-23")) != NULL);
    run(w, 5000);
    T_ASSERT(has_nav(own, old, nold) && has_nav(two, old, nold));
    T_EQ_INT(cmd(w, own, "navdata none of this name"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_file_no_navdata), "none of this name")) != NULL && has_nav(own, old, nold));
    T_EQ_INT(cmd(w, own, "navdata xxdb"), V2_SBX_R_OK); /* the airport: its newest */
    T_ASSERT(nav_is(own, sbxc_nav(own->s), "XXDB 2613", "2613"));
    T_EQ_INT(cmd(w, own, "navdata off"), V2_SBX_R_OK);
    run(w, 1000);
    T_ASSERT(nav_is(own, SBXC_NAVDATA_NONE, "", "") && nav_is(two, SBXC_NAVDATA_NONE, "", ""));
    T_ASSERT(sbx_sim_nav(w->v->sbx->ss->sim) == NULL && heard(two, V2_SBX_R_COMMAND, "navdata off"));

    T_CASE("sweatbox navdata: two sessions share one, and it goes with the last");
    T_EQ_INT(cmd(w, own, "navdata XXDB 2613"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, two, "open other; airport XXDB"), V2_SBX_R_OK);
    T_EQ_INT((long long)w->v->sbx->nss, 2);
    if (w->v->sbx->ss != NULL && w->v->sbx->ss->next != NULL) {
        T_ASSERT(w->v->sbx->ss->nav != NULL && w->v->sbx->ss->nav == w->v->sbx->ss->next->nav);
        T_EQ_INT(w->v->sbx->ss->nav != NULL ? (long long)w->v->sbx->ss->nav->refs : 0, 2);
    }
    T_EQ_INT(cmd(w, two, "close"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, own, "rm navdata XXDB 2613"), V2_SBX_R_OK); /* who has it goes on with it */
    T_ASSERT(nav_is(own, SBXC_NAVDATA_HERE, "XXDB 2613", "2613") && listed(own, "XXDB 2613", CID_INS) == NULL);

    T_CASE("sweatbox navdata: a newer file with the name of the old one; the session keeps what it has until told");
    T_EQ_INT(put_file(w, own, V2_SBX_F_NAVDATA, "XXDB 2612", b, nb), V2_SBX_R_OK);
    run(w, 1000);
    T_ASSERT(navfiles(own) == 1 && listed(own, "XXDB 2612", CID_INS) != NULL &&
             strcmp(listed(own, "XXDB 2612", CID_INS)->cycle, "2701") == 0 && has_nav(own, a, na));
    T_EQ_INT(cmd(w, own, "navdata XXDB 2612"), V2_SBX_R_OK);
    run(w, 10000);
    T_ASSERT(has_nav(own, b, nb));

    T_CASE("sweatbox navdata: what is none of it, or damaged");
    T_EQ_INT(put_fixture(w, own, V2_SBX_F_NAVDATA, "EIDW.apt", "XXDB x"), V2_SBX_R_ERROR);
    T_EQ_INT(put_file(w, own, V2_SBX_F_AIRPORT, "XXDB x", a, na), V2_SBX_R_ERROR);
    bad = malloc(na);
    T_ASSERT(bad != NULL);
    for (i = 0; bad != NULL && i < 60; i++) {
        size_t cut = i % 3u == 0 ? 1u + (na * i) / 60u : na;
        memcpy(bad, a, na);
        bad[(i * 7919u) % na] = (char)(bad[(i * 7919u) % na] ^ (char)(1u << (i % 8u)));
        (void)put_file(w, own, V2_SBX_F_NAVDATA, "XXDB x", bad, cut);
        T_ASSERT(own->online);
        if (cut < na)
            T_ASSERT(listed(own, "XXDB x", CID_INS) == NULL || i > 0);
    }
    free(bad);
    T_EQ_INT((long long)w->v->sbx->up_bytes, 0);
    T_ASSERT(has_nav(own, b, nb));
    free(a);
    free(b);
    free(old);
    w_free(w);
}

/* One as large as may be: there and back, in a session, and what an account may have of them. */
static void test_navdata_large(void)
{
    sw *w = w_new(42);
    ucl *own;
    char *p, *got, name[32];
    size_t n = 0, m;
    const sb_file *f;
    int i;
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w_server(w);
    own = nav_client(w, CID_INS, "XXDB_I1", 8);
    p = nav_file("2613", "2026-12-24", "2027-01-20", "made up", 190000, &n);
    T_CASE("sweatbox navdata: a file of almost 4 MB, there and back");
    T_ASSERT(n > 3u * 1024u * 1024u && n <= SBX_NAV_FILE_MAX);
    nav_airport(w, own, "XXDB");
    T_EQ_INT(answer(w, own, sbxc_upload(own->s, own->c, V2_SBX_F_NAVDATA, "large", p, n, w_ms(w)), 600000), V2_SBX_R_OK);
    f = sb_lib_find_of(w->v->sbx, "large", CID_INS);
    T_ASSERT(f != NULL && f->size == n && f->slot >= SB_SLOTS);
    T_EQ_INT((long long)w->v->sbx->up_bytes, 0);
    {
        uint32_t id = sbxc_download(own->s, own->c, V2_SBX_F_NAVDATA, "large", w_ms(w));
        T_EQ_INT(answer(w, own, id, 600000), V2_SBX_R_OK);
        T_ASSERT(sbxc_take(own->s, id, &got, &m) == 1 && m == n && memcmp(got, p, n) == 0);
        free(got);
    }
    T_EQ_INT(cmd(w, own, "airport XXDB"), V2_SBX_R_OK);
    for (i = 0; i < 600 && sbxc_nav(own->s) != SBXC_NAVDATA_HERE; i++)
        run(w, 1000);
    T_ASSERT(has_nav(own, p, n));
    T_ASSERT(w->worst_ms < 100.0 * SLOW);

    T_CASE("sweatbox navdata: an account has its share of the library, in bytes");
    for (i = 0; i < 4; i++) { /* it takes 5.4 MB in the store, and an eighth of 64 MB has room for one, of 100 for two */
        snprintf(name, sizeof name, "large %d", i);
        run(w, 200000);
        w->v->cfg.sweatbox_lib_mb = i == 0 ? 64 : 100;
        T_EQ_INT(answer(w, own, sbxc_upload(own->s, own->c, V2_SBX_F_NAVDATA, name, p, n, w_ms(w)), 600000),
                 i == 1 || i == 3 ? V2_SBX_R_OK : V2_SBX_R_ERROR);
        T_ASSERT(i == 1 || i == 3 || strstr(ans, T(server_sweatbox_upload_share_full)) != NULL);
        T_EQ_INT((long long)w->v->sbx->up_bytes, 0);
        if (i == 2)
            T_EQ_INT(cmd(w, own, "rm navdata large"), V2_SBX_R_OK);
    }
    T_EQ_INT((long long)navfiles(own), 2);

    T_CASE("sweatbox navdata: a larger one is refused before it is sent, and by the server");
    T_EQ_INT((long long)sbxc_upload(own->s, own->c, V2_SBX_F_NAVDATA, "x", p, SBX_NAV_FILE_MAX + 1u, w_ms(w)), 0);
    T_EQ_INT((long long)sbxc_upload(own->s, own->c, V2_SBX_F_AIRPORT, "x", p, V2_SBX_FILE_MAX + 1u, w_ms(w)), 0);
    T_EQ_INT((long long)w->v->sbx->up_bytes, 0);
    free(p);
    w_free(w);
}

/* Navigation data belongs to who uploaded it: what the others get of it, by any message. */
static void test_navdata_private(void)
{
    sw *w = w_new(43);
    ucl *own, *ins, *adm, *old, *stu, *raw;
    char *p, *q, *got, line[128];
    size_t n, nq, m;
    const v2_sbx_file *f;
    const v2_sbx_session *f1;
    tclient fs;
    int k;
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w_server(w);
    p = nav_file("2613", "2026-12-24", "2027-01-20", "Navigraph (X-Plane 12)", 500, &n);
    q = nav_file("2701", "2027-01-21", "2027-02-17", "ARINC 424", 300, &nq);
    secret(p, n, q, nq);
    own = nav_client(w, CID_INS, "XXDB_I1", 8);
    ins = nav_client(w, CID_INS2, "XXDB_I2", 8);
    adm = nav_client(w, CID_ADMIN, "ADM", 12);
    old = w_client(w, CID_SUP, "SUP", V2_ROLE_ATC, 11, 1);  /* a program that does not know navigation data, or the adapters */
    raw = w_client(w, CID_STU, "XXDB_GND", V2_ROLE_ATC, 5, 1); /* may not operate the sweatbox, but asks */
    stu = w_client(w, CID_STU2, "XXDB_OBS", V2_ROLE_OBSERVER, 1, 0);
    login_atc(&w->e, &fs, "XXDB_DEL", 1007, 5);

    T_CASE("sweatbox navdata: a private one is there for its owner only");
    nav_airport(w, own, "XXDB");
    T_EQ_INT(put_file(w, own, V2_SBX_F_NAVDATA, "XXDB", p, n), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_upload_stored_navdata), "XXDB", "XXDB")) != NULL);
    run(w, 1000);
    T_ASSERT(navfiles(own) == 1 && navfiles(ins) == 0 && navfiles(old) == 0 && navfiles(raw) == 0);
    T_EQ_INT(cmd(w, ins, "files navdata"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, "XXDB") == NULL);
    T_EQ_INT(fetch(w, ins, "XXDB", &got, &m), V2_SBX_R_ERROR);
    T_ASSERT(got == NULL && strstr(ans, txt(T(server_sweatbox_file_no_navdata), "XXDB")) != NULL);
    T_EQ_INT(cmd(w, ins, "rm navdata XXDB"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, T(server_sweatbox_file_unknown)) != NULL);
    snprintf(line, sizeof line, "rm navdata XXDB @%d", CID_INS);
    T_EQ_INT(cmd(w, ins, line), V2_SBX_R_ERROR);
    T_EQ_INT(cmd(w, ins, "share navdata XXDB"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_file_no_navdata), "XXDB")) != NULL);
    T_EQ_INT(cmd(w, ins, "open theirs; airport XXDB; navdata"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_nav_there_is_none), "XXDB")) != NULL && strstr(ans, "2613") == NULL);
    T_EQ_INT(cmd(w, ins, "navdata XXDB"), V2_SBX_R_ERROR);
    T_EQ_INT(sbxc_nav(ins->s), SBXC_NAVDATA_NONE);

    T_CASE("sweatbox navdata: an administrator sees that it is there, and cannot have it");
    f = listed(adm, "XXDB", CID_INS);
    T_ASSERT(f != NULL && f->closed && !f->shared && f->mine && f->size == n);
    if (f != NULL)
        T_ASSERT(f->icao[0] == '\0' && f->cycle[0] == '\0' && f->to[0] == '\0' && f->source[0] == '\0');
    T_EQ_INT(cmd(w, adm, "files navdata"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, "XXDB @1008") != NULL && strstr(ans, "2613") == NULL && strstr(ans, "Navigraph") == NULL);
    T_EQ_INT(fetch(w, adm, "XXDB", &got, &m), V2_SBX_R_ERROR);
    T_ASSERT(got == NULL);
    T_EQ_INT(cmd(w, adm, "open; airport XXDB"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, adm, "navdata XXDB"), V2_SBX_R_ERROR);
    T_EQ_INT(cmd(w, adm, "share navdata XXDB"), V2_SBX_R_ERROR);

    T_CASE("sweatbox navdata: a session with it: the others in it hear its cycle, and nobody its name");
    T_EQ_INT(cmd(w, own, "airport XXDB; allow XXDB_I2 ADM SUP"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "join XXDB"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, "2612") == NULL);
    run(w, 1000);
    f1 = session_named(adm, "XXDB"); /* it watches, and is in another one */
    T_ASSERT(f1 != NULL && f1->navdata[0] == '\0' && f1->nav_cycle[0] == '\0' && f1->nav_to[0] == '\0' && !f1->nav_private);
    f1 = session_named(ins, "XXDB");
    T_ASSERT(f1 != NULL && f1->navdata[0] == '\0' && strcmp(f1->nav_cycle, "2613") == 0 && strcmp(f1->nav_to, "2027-01-20") == 0 &&
             f1->nav_private && sbxc_has_nav(f1));
    f1 = session_named(own, "XXDB");
    T_ASSERT(f1 != NULL && strcmp(f1->navdata, "XXDB") == 0 && !f1->nav_private);
    T_EQ_INT(cmd(w, ins, "leave"), V2_SBX_R_OK);
    run(w, 1000);
    f1 = session_named(ins, "XXDB");
    T_ASSERT(f1 != NULL && !sbxc_has_nav(f1) && f1->nav_cycle[0] == '\0' && f1->nav_to[0] == '\0');
    T_EQ_INT(cmd(w, ins, "join XXDB"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, adm, "join XXDB"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, old, "join XXDB; navdata"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, T(server_sweatbox_nav_private)) != NULL);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_nav_private_until), "2613", "2027-01-20")) != NULL);
    T_EQ_INT(cmd(w, own, "navdata XXDB"), V2_SBX_R_OK);
    T_ASSERT(heard(ins, V2_SBX_R_COMMAND, "navdata ...") && !heard(ins, V2_SBX_R_COMMAND, "navdata XXDB"));
    T_EQ_INT(cmd(w, own, "navdata"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, T(server_sweatbox_nav_private)) == NULL);
    run(w, 10000);
    T_ASSERT(has_nav(own, p, n));
    T_ASSERT(nav_is(ins, SBXC_NAVDATA_PRIVATE, "", "2613") && sbxc_get(ins->s)->navdata == NULL);
    T_ASSERT(nav_is(adm, SBXC_NAVDATA_PRIVATE, "", "2613") && nav_is(old, SBXC_NAVDATA_PRIVATE, "", "2613"));
    T_EQ_INT(cmd(w, ins, "list; who; files; add i l j 28l 8; un"), V2_SBX_R_OK); /* it is flown with */
    run(w, 5000);

    T_CASE("sweatbox navdata: what the licence forbids is not shared; other data may be");
    T_EQ_INT(cmd(w, own, "share navdata XXDB"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_file_share_licensed), "XXDB", "Navigraph (X-Plane 12)")) != NULL);
    for (k = 0; k < 6; k++) { /* X-Plane's, whatever it says; a provider's; one that nobody knows; none */
        static const char *const from[] = {"X-Plane 12", "X-Plane 11", "Jeppesen (ARINC 424)", "arinc 424 of somebody", "made up", ""};
        size_t nx;
        char *x = nav_file("2613", "2026-12-24", "2027-01-20", from[k], 0, &nx);
        T_EQ_INT(put_file(w, own, V2_SBX_F_NAVDATA, "XXDB x", x, nx), V2_SBX_R_OK);
        T_EQ_INT(cmd(w, own, "share navdata XXDB x"), V2_SBX_R_ERROR);
        T_ASSERT(strstr(ans, from[k][0] != '\0' ? txt(T(server_sweatbox_file_share_licensed), "XXDB x", from[k])
                                               : txt(T(server_sweatbox_file_share_unknown), "XXDB x")) != NULL);
        free(x);
    }
    T_EQ_INT(cmd(w, own, "rm navdata XXDB x"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, own, "share airport XXDB"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, T(server_sweatbox_file_share_how)) != NULL);
    T_EQ_INT(put_file(w, ins, V2_SBX_F_NAVDATA, "XXDB", q, nq), V2_SBX_R_OK); /* the same name: a file of its own */
    T_ASSERT(sb_lib_find_of(w->v->sbx, "XXDB", CID_INS) != NULL && sb_lib_find_of(w->v->sbx, "XXDB", CID_INS2) != NULL);
    run(w, 1000);
    T_ASSERT(navfiles(own) == 1 && navfiles(ins) == 1 && navfiles(adm) == 2);
    T_EQ_INT(cmd(w, ins, "share navdata XXDB"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_file_shared), "XXDB", "XXDB")) != NULL);
    run(w, 1000);
    T_ASSERT(navfiles(own) == 2 && navfiles(old) == 0);
    f = listed(own, "XXDB", CID_INS2);
    T_ASSERT(f != NULL && f->shared && !f->mine && strcmp(f->source, "ARINC 424") == 0);
    f = listed(adm, "XXDB", CID_INS2);
    T_ASSERT(f != NULL && f->shared && !f->closed);
    T_EQ_INT(fetch(w, adm, "XXDB", &got, &m), V2_SBX_R_OK); /* the one it may have */
    T_ASSERT(got != NULL && m == nq && memcmp(got, q, nq) == 0);
    free(got);
    T_EQ_INT(fetch(w, own, "XXDB", &got, &m), V2_SBX_R_OK); /* one's own comes first */
    T_ASSERT(got != NULL && m == n && memcmp(got, p, n) == 0);
    free(got);
    T_EQ_INT(cmd(w, own, "unshare navdata XXDB"), V2_SBX_R_OK); /* one's own: nothing to do */
    T_ASSERT(sb_lib_find_of(w->v->sbx, "XXDB", CID_INS2)->shared);

    T_CASE("sweatbox navdata: shared, it goes to everybody in the session; not any more, and it stays in use");
    T_EQ_INT(cmd(w, adm, "open shared; airport XXDB; allow XXDB_I1 SUP"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, "2701") != NULL);
    T_EQ_INT(cmd(w, old, "leave"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, own, "join shared"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, old, "join shared"), V2_SBX_R_OK);
    run(w, 10000);
    T_ASSERT(has_nav(adm, q, nq) && has_nav(own, q, nq));
    T_ASSERT(nav_is(old, SBXC_NAVDATA_COMING, "XXDB", "2701") && old->navpieces == 0); /* it did not ask */
    T_EQ_INT(cmd(w, own, "unshare navdata XXDB"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, adm, "unshare navdata XXDB"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_file_share_not), "XXDB_I2")) != NULL);
    k = ins->navpieces;
    T_EQ_INT(cmd(w, ins, "unshare navdata XXDB"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_file_unshared), "XXDB")) != NULL);
    run(w, 5000);
    T_ASSERT(nav_is(adm, SBXC_NAVDATA_PRIVATE, "", "2701") && nav_is(own, SBXC_NAVDATA_PRIVATE, "", "2701"));
    T_ASSERT(sbxc_get(adm->s)->navdata == NULL && sbxc_get(own->s)->navdata == NULL);
    T_ASSERT(navfiles(own) == 1 && listed(own, "XXDB", CID_INS) != NULL && navfiles(adm) == 2 && navfiles(ins) == 1);
    T_ASSERT(listed(adm, "XXDB", CID_INS2) != NULL && listed(adm, "XXDB", CID_INS2)->closed);
    T_ASSERT(w->v->sbx->ss != NULL && ins->navpieces == k);
    T_EQ_INT(cmd(w, adm, "add i l j 28l 8; un"), V2_SBX_R_OK); /* and it is flown with */
    T_EQ_INT(cmd(w, adm, "navdata"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, T(server_sweatbox_nav_private)) != NULL);

    T_CASE("sweatbox navdata: its owner deletes it, an administrator only by the owner's number");
    T_EQ_INT(cmd(w, adm, "rm navdata XXDB"), V2_SBX_R_ERROR);
    T_ASSERT(sb_lib_find_of(w->v->sbx, "XXDB", CID_INS) != NULL && sb_lib_find_of(w->v->sbx, "XXDB", CID_INS2) != NULL);
    T_EQ_INT(cmd(w, adm, line), V2_SBX_R_OK);
    run(w, 1000);
    T_ASSERT(sb_lib_find_of(w->v->sbx, "XXDB", CID_INS) == NULL && navfiles(own) == 0 && navfiles(adm) == 1 && navfiles(ins) == 1);

    T_CASE("sweatbox navdata: no byte of it came to anybody else");
    T_ASSERT(own->leaks > 0); /* the search finds it */
    T_ASSERT(ins->leaks == 0 && adm->leaks == 0 && old->leaks == 0 && raw->leaks == 0 && stu->leaks == 0);
    T_ASSERT(raw->navpieces == 0 && stu->navpieces == 0);
    {
        size_t i;
        int found = 0;
        tc_drain(&fs);
        for (i = 0; !found && i + 16 <= fs.n; i++)
            found = telling((const uint8_t *)fs.in + i) && in_file(p, n, (const uint8_t *)fs.in + i);
        T_ASSERT(!found);
    }
    f_close(&fs);
    secret(NULL, 0, NULL, 0);
    free(p);
    free(q);
    w_free(w);
}

/* The navigation data of a session over its life: put away and back, saved and resumed, by its owner and by others. */
static void test_navdata_life(void)
{
    sw *w = w_new(44);
    ucl *own, *ins, *adm;
    char *p, *q;
    size_t n, nq;
    w->cfg.sweatbox = V2SRV_SBX_AUTO;
    T_EQ_INT(store_config_set(w->db, "sweatbox.enabled", "1"), 0);
    w_server(w);
    p = nav_file("2613", "2026-12-24", "2027-01-20", "ARINC 424", 100, &n);
    q = nav_file("2612", "2026-11-26", "2026-12-23", "ARINC 424", 100, &nq);
    secret(p, n, q, nq);
    own = nav_client(w, CID_INS, "XXDB_I1", 8);
    ins = nav_client(w, CID_INS2, "XXDB_I2", 8);
    nav_airport(w, own, "XXDB");
    T_EQ_INT(put_file(w, own, V2_SBX_F_NAVDATA, "XXDB 2613", p, n), V2_SBX_R_OK);

    T_CASE("sweatbox navdata: there again after a restart, also for the others in the session");
    T_EQ_INT(cmd(w, own, "airport XXDB; allow XXDB_I2; add i l j 28l 8"), V2_SBX_R_OK);
    restart(w);
    T_ASSERT(sessions(w, 1));
    own = nav_client(w, CID_INS, "XXDB_I3", 8);
    ins = nav_client(w, CID_INS2, "XXDB_I4", 8);
    run(w, 5000);
    T_EQ_INT(cmd(w, own, "join XXDB"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_nav_gone), "XXDB 2613")) == NULL);
    run(w, 5000);
    T_ASSERT(has_nav(own, p, n) && sbx_sim_nav(w->v->sbx->ss->sim) != NULL);
    T_EQ_INT(cmd(w, own, "allow XXDB_I4; save exam"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "join XXDB"), V2_SBX_R_OK);
    run(w, 1000);
    T_ASSERT(nav_is(ins, SBXC_NAVDATA_PRIVATE, "", "2613"));

    T_CASE("sweatbox navdata: a saved session of somebody else goes on without theirs, and says so");
    T_EQ_INT(cmd(w, ins, "leave; resume exam"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, T(server_sweatbox_nav_private_gone)) != NULL && strstr(ans, "2613") == NULL);
    T_EQ_INT(sbxc_nav(ins->s), SBXC_NAVDATA_NONE);
    T_EQ_INT((long long)sbxc_get(ins->s)->nac, 1);
    T_EQ_INT(cmd(w, ins, "navdata"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, T(server_sweatbox_nav_private_gone)) != NULL && strstr(ans, "2027-01-20") == NULL);
    restart(w); /* and does not get it then */
    T_ASSERT(sessions(w, 2));
    ins = nav_client(w, CID_INS2, "XXDB_I5", 8);
    own = nav_client(w, CID_INS, "XXDB_I6", 8);
    run(w, 5000);
    {
        sb_sess *s;
        int with = 0, without = 0;
        for (s = w->v->sbx->ss; s != NULL; s = s->next) {
            with += s->nav != NULL && s->owner_cid == CID_INS;
            without += s->nav == NULL && s->nav_gone && s->owner_cid == CID_INS2;
        }
        T_ASSERT(with == 1 && without == 1);
    }

    T_CASE("sweatbox navdata: its owner resumes it with it; when it is shared, everybody");
    T_EQ_INT(cmd(w, own, "resume exam"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_nav_used_until), "XXDB 2613", "2613", "2027-01-20")) != NULL);
    run(w, 5000);
    T_ASSERT(has_nav(own, p, n) && ins->leaks == 0);
    T_EQ_INT(cmd(w, own, "share navdata XXDB 2613"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "resume exam"), V2_SBX_R_OK);
    run(w, 5000);
    T_ASSERT(has_nav(ins, p, n) && ins->leaks > 0);

    T_CASE("sweatbox navdata: who may have more than one of a name; a scenario takes the newest too");
    T_EQ_INT(put_file(w, ins, V2_SBX_F_NAVDATA, "XXDB 2613", q, nq), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "share navdata XXDB 2613"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_file_share_name), "XXDB_I1")) != NULL);
    T_EQ_INT(cmd(w, ins, "navdata XXDB 2613"), V2_SBX_R_OK);
    run(w, 5000);
    T_ASSERT(has_nav(ins, q, nq));
    T_EQ_INT(cmd(w, ins, "navdata XXDB"), V2_SBX_R_OK); /* by the airport: the newest of all it may have */
    run(w, 5000);
    T_ASSERT(has_nav(ins, p, n));

    T_CASE("sweatbox navdata: another server of the group shares it, and does not any more");
    T_EQ_INT(cmd(w, own, "unshare navdata XXDB 2613"), V2_SBX_R_OK);
    run(w, 5000);
    T_ASSERT(nav_is(ins, SBXC_NAVDATA_PRIVATE, "", "2613") && listed(ins, "XXDB 2613", CID_INS) == NULL);
    {
        char key[64], row[400], *at;
        const sb_file *f = sb_lib_find_of(w->v->sbx, "XXDB 2613", CID_INS);
        T_ASSERT(f != NULL);
        snprintf(key, sizeof key, "sweatbox.file.%04u", f != NULL ? (unsigned)f->slot : 0u);
        T_EQ_INT(store_config_get(w->db, key, row, sizeof row), 0);
        at = strstr(row, "\t0\tARINC 424");
        T_ASSERT(at != NULL);
        if (at != NULL) {
            at[1] = '1';
            T_EQ_INT(store_config_set(w->db, key, row), 0);
            v2srv_config_changed(w->v, key);
            run(w, 10000);
            T_ASSERT(has_nav(ins, p, n) && listed(ins, "XXDB 2613", CID_INS) != NULL && listed(ins, "XXDB 2613", CID_INS2) != NULL);
            at[1] = '0';
            T_EQ_INT(store_config_set(w->db, key, row), 0);
            v2srv_config_changed(w->v, key);
            run(w, 10000);
            T_ASSERT(nav_is(ins, SBXC_NAVDATA_PRIVATE, "", "2613") && sbxc_get(ins->s)->navdata == NULL);
            T_ASSERT(listed(ins, "XXDB 2613", CID_INS) == NULL && listed(ins, "XXDB 2613", CID_INS2) != NULL && navfiles(own) == 1);
        }
    }

    T_CASE("sweatbox navdata: shared, it is shared after a restart");
    T_EQ_INT(cmd(w, own, "share navdata XXDB 2613"), V2_SBX_R_OK);
    restart(w);
    run(w, 5000);
    T_ASSERT(sb_lib_find_of(w->v->sbx, "XXDB 2613", CID_INS) != NULL && sb_lib_find_of(w->v->sbx, "XXDB 2613", CID_INS)->shared);
    T_ASSERT(sb_lib_find_of(w->v->sbx, "XXDB 2613", CID_INS2) != NULL && !sb_lib_find_of(w->v->sbx, "XXDB 2613", CID_INS2)->shared);
    run(w, 5000);
    T_ASSERT(own->online && listed(ins, "XXDB 2613", CID_INS) != NULL);

    T_CASE("sweatbox navdata: gone while the server was away");
    T_EQ_INT(cmd(w, own, "rm navdata XXDB 2613"), V2_SBX_R_OK);
    restart(w);
    T_ASSERT(w->v->sbx != NULL);
    run(w, 5000);
    adm = nav_client(w, CID_ADMIN, "ADM", 12);
    {
        sb_sess *s;
        for (s = w->v->sbx->ss; s != NULL; s = s->next)
            T_ASSERT(s->nav == NULL && s->nav_gone);
    }
    T_ASSERT(navfiles(adm) == 1);
    secret(NULL, 0, NULL, 0);
    free(p);
    free(q);
    w_free(w);
}

/* The flight plans of aircraft in the windows of all who are in the session. Only with the commands that give plans: a tree
 * without them has nothing to test here. */
static void test_navdata_plans(void)
{
    sw *w;
    ucl *own, *ins;
    char *p, line[64], cs[16];
    size_t n, k, sent;
    uint64_t id;
    uint32_t no;
    const v2_sbx_fms *f, *g;
    const v2_sbx_fms_line *l;
    const v2_sbx_aircraft *a;
    if (sbx_cmd_find("rte", 3) == NULL || sbx_cmd_find("procs", 5) == NULL)
        return;
    w = w_new(45);
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w_server(w);
    p = nav_file("2613", "2026-12-24", "2027-01-20", "ARINC 424", 100, &n);
    secret(p, n, NULL, 0);
    own = nav_client(w, CID_INS, "XXDB_I1", 8);
    ins = nav_client(w, CID_INS2, "XXDB_I2", 8);
    nav_airport(w, own, "XXDB");
    T_EQ_INT(put_file(w, own, V2_SBX_F_NAVDATA, "XXDB 2613", p, n), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, own, "airport XXDB; allow XXDB_I2; add i l j -90 60 11000"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "join XXDB"), V2_SBX_R_OK);
    a = ac_at(own, 0);
    T_ASSERT(a != NULL);
    if (a == NULL) {
        w_free(w);
        return;
    }
    id = a->session;
    snprintf(cs, sizeof cs, "%s", a->callsign);
    T_CASE("sweatbox navdata: an aircraft's flight plan and its line, for everybody in the session");
    T_ASSERT(a->fms == 0 && sbxc_fms(own->s, id) == NULL);
    snprintf(line, sizeof line, "%s, star lumi2r.lumix 28l; un", cs);
    T_EQ_INT(cmd(w, own, line), V2_SBX_R_OK);
    run(w, 3000);
    a = sbxc_aircraft(own->s, id);
    f = sbxc_fms(own->s, id);
    g = sbxc_fms(ins->s, id);
    l = sbxc_fms_line(ins->s, id);
    T_ASSERT(a != NULL && a->fms != 0 && a->fms_leg >= 0 && a->next[0] != '\0' && a->next_nm10 > 0);
    T_ASSERT(f != NULL && g != NULL && f->nleg > 1 && memcmp(f, g, sizeof *f) == 0);
    T_ASSERT(l != NULL && l->npoint >= 2 && l->fms == a->fms);
    if (f != NULL) {
        T_EQ_STR(f->star, "LUMI2R");
        T_EQ_STR(f->arr, "XXDB");
        for (k = 0; k < f->nleg && strcmp(f->leg[k].name, "DB502") != 0; k++) {
        }
        T_ASSERT(k < f->nleg && f->leg[k].alt == SBX_ALT_ABOVE && f->leg[k].alt1 == 7000);
    }
    T_EQ_INT(sbxc_nav(ins->s), SBXC_NAVDATA_PRIVATE);

    T_CASE("sweatbox navdata: a plan comes once, and again when it is another one");
    no = a != NULL ? a->fms : 0;
    sent = w->v->sbx->ss != NULL ? w->v->sbx->ss->pl[0]->fms_ms : 0;
    run(w, 20000);
    T_ASSERT(sbxc_aircraft(own->s, id) != NULL && sbxc_aircraft(own->s, id)->fms == no && w->v->sbx->ss->pl[0]->fms_ms >= sent);
    snprintf(line, sizeof line, "%s, dct tevka", cs);
    T_EQ_INT(cmd(w, ins, line), V2_SBX_R_OK);
    run(w, 3000);
    a = sbxc_aircraft(own->s, id);
    T_ASSERT(a != NULL && a->fms != 0 && a->fms != no && strcmp(a->next, "TEVKA") == 0 && sbxc_fms(own->s, id) != NULL);
    snprintf(line, sizeof line, "%s, fh 090", cs); /* off its plan, which it keeps */
    T_EQ_INT(cmd(w, ins, line), V2_SBX_R_OK);
    run(w, 3000);
    a = sbxc_aircraft(own->s, id);
    T_ASSERT(a != NULL && a->fms_leg == -1);

    T_CASE("sweatbox navdata: lists of what is in private data are for its owner");
    T_EQ_INT(cmd(w, own, "procs star"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, "BANO2K") != NULL);
    T_EQ_INT(cmd(w, own, "chart lumi2r"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "procs star"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, T(sweatbox_navcmd_private)) != NULL && strstr(ans, "BANO2K") == NULL);
    T_EQ_INT(cmd(w, ins, "procedures"), V2_SBX_R_ERROR);
    T_EQ_INT(cmd(w, ins, "chart lumi2r"), V2_SBX_R_ERROR);
    T_EQ_INT(cmd(w, own, "in 5 procs star"), V2_SBX_R_ERROR);
    T_EQ_INT(cmd(w, own, "at 5000 in 5 procs star"), V2_SBX_R_ERROR);
    run(w, 6000);
    T_ASSERT(!heard(ins, V2_SBX_R_NOTICE, "BANO2K") && !heard(ins, V2_SBX_R_REPORT, "BANO2K"));
    T_ASSERT(ins->leaks == 0 && ins->navpieces == 0); /* the plan of one aircraft is not the file */

    T_CASE("sweatbox navdata: so are single points, but for those in the plan of an aircraft");
    T_EQ_INT(cmd(w, ins, "fix brv"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, T(sweatbox_navcmd_private)) != NULL);
    T_EQ_INT(cmd(w, ins, "fix nowhere"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, T(sweatbox_navcmd_private)) != NULL);
    T_EQ_INT(cmd(w, ins, "fix tevka; fix xxdb"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, own, "fix brv"), V2_SBX_R_OK);

    T_CASE("sweatbox navdata: what the owner asks for on the frequency is answered to them alone");
    c_atc(own, NAV_WORLD_LAT, NAV_WORLD_LON, 0, 136975);
    c_atc(ins, NAV_WORLD_LAT, NAV_WORLD_LON, 0, 136975);
    run(w, 500);
    own->texts[0] = ins->texts[0] = '\0';
    snprintf(line, sizeof line, "%s, procs star", cs);
    c_say(own, 0, 136975, line);
    run(w, 2000);
    snprintf(line, sizeof line, "%s, fix brv", cs);
    c_say(own, 0, 136975, line);
    run(w, 2000);
    T_ASSERT(strstr(own->texts, "SWEATBOX>") != NULL && strstr(own->texts, "BANO2K") != NULL && strstr(own->texts, "BRAVEN") != NULL);
    T_ASSERT(strstr(ins->texts, "fix brv") != NULL && strstr(ins->texts, "BANO2K") == NULL && strstr(ins->texts, "BRAVEN") == NULL);
    snprintf(line, sizeof line, "%s, fix brv", cs);
    c_say(ins, 0, 136975, line);
    run(w, 2000);
    T_ASSERT(strstr(ins->texts, "BRAVEN") == NULL);
    T_EQ_INT(cmd(w, own, "share navdata XXDB 2613"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "procs star"), V2_SBX_R_OK);

    T_CASE("sweatbox navdata: plans go on when the session has other data, and after a restart");
    snprintf(line, sizeof line, "%s, rejoin; navdata off", cs);
    T_EQ_INT(cmd(w, own, line), V2_SBX_R_OK);
    run(w, 2000);
    T_ASSERT(sbxc_nav(own->s) == SBXC_NAVDATA_NONE && sbxc_fms(own->s, id) != NULL);
    restart(w);
    T_ASSERT(sessions(w, 1));
    own = nav_client(w, CID_INS, "XXDB_I3", 8);
    run(w, 3000);
    a = ac_at(own, 0);
    T_ASSERT(a != NULL && a->fms != 0 && sbxc_fms(own->s, a->session) != NULL && sbxc_fms_line(own->s, a->session) != NULL);
    secret(NULL, 0, NULL, 0);
    free(p);
    w_free(w);
}

static int fetch_saved(sw *w, ucl *t, const char *name, char **p, size_t *n)
{
    uint32_t id = sbxc_download(t->s, t->c, V2_SBX_F_SAVED, name, w_ms(w));
    int rc = answer(w, t, id, 60000);
    *p = NULL;
    *n = 0;
    (void)sbxc_take(t->s, id, p, n);
    return rc;
}

/* 1: this client gets the saved session; 0: it is refused, and why is said. */
static int may_fetch(sw *w, ucl *t, const char *name)
{
    char *p;
    size_t n;
    int rc = fetch_saved(w, t, name, &p, &n), got = p != NULL && n > 0;
    free(p);
    T_ASSERT(got == (rc == V2_SBX_R_OK));
    T_ASSERT(got || strstr(ans, txt(T(server_sweatbox_file_saved_private), name)) != NULL);
    return got;
}

static int plans_of(sw *w, const char *name)
{
    const sb_file *f = sb_lib_find(w->v->sbx, V2_SBX_F_SAVED, name, 0);
    T_ASSERT(f != NULL);
    return f != NULL ? f->plans_cid : 0;
}

/* The row about the first file of navigation data that is there or being written; "" when there is none. */
static void nav_row(sw *w, char *row, size_t cap)
{
    unsigned i;
    row[0] = '\0';
    for (i = SB_SLOTS; i < SB_SLOTS + SB_NAV_SLOTS && row[0] == '\0'; i++) {
        char key[64];
        snprintf(key, sizeof key, "sweatbox.file.%04u", i);
        if (store_config_get(w->db, key, row, cap) != 0)
            row[0] = '\0';
    }
}

static int rows_of(sw *w, const char *prefix)
{
    int n = 0;
    T_EQ_INT(store_config_prefix(w->db, prefix, count_rows, &n), 0);
    return n;
}

/* A server of the last release looks at 1000 places of the library, takes a row that it cannot read for an empty place, and does
 * not know the mark of a saved session with private data in it. */
static void test_navdata_older(void)
{
    sw *w = w_new(47);
    ucl *own, *ins, *adm;
    char *p, key[64], row[400], *at;
    size_t n, i;
    const sb_file *f;
    int k, twins = 0;
    w->cfg.sweatbox = V2SRV_SBX_AUTO;
    T_EQ_INT(store_config_set(w->db, "sweatbox.enabled", "1"), 0);
    w_server(w);
    p = nav_file("2613", "2026-12-24", "2027-01-20", "ARINC 424", 0, &n);
    own = nav_client(w, CID_INS, "XXDB_I1", 8);
    ins = nav_client(w, CID_INS2, "XXDB_I2", 8);
    adm = nav_client(w, CID_ADMIN, "ADM", 12);
    nav_airport(w, own, "XXDB");
    T_EQ_INT(put_file(w, own, V2_SBX_F_NAVDATA, "XXDB 2613", p, n), V2_SBX_R_OK);
    T_CASE("sweatbox navdata: a saved session with private data in it is where a server of the last release does not look");
    T_EQ_INT(cmd(w, own, "airport XXDB; add i l j -90 60 11000; save exam"), V2_SBX_R_OK);
    f = sb_lib_find(w->v->sbx, V2_SBX_F_SAVED, "exam", 0);
    T_ASSERT(f != NULL && f->plans_cid == CID_INS && f->slot >= SB_SLOTS + SB_NAV_SLOTS && f->slot < SB_ALL_SLOTS);
    for (i = 0, k = 0; i < SB_SLOTS; i++) {
        snprintf(key, sizeof key, "sweatbox.file.%04u", (unsigned)i);
        if (store_config_get(w->db, key, row, sizeof row) == 0 && row[0] != '\0')
            k += strncmp(row, "1\t3\t", 4) == 0;
    }
    T_EQ_INT(k, 0);
    T_EQ_INT(cmd(w, own, "share navdata xxdb 2613; save exam"), V2_SBX_R_OK); /* now it has nothing private: it moves */
    f = sb_lib_find(w->v->sbx, V2_SBX_F_SAVED, "exam", 0);
    T_ASSERT(f != NULL && f->plans_cid == 0 && f->slot < SB_SLOTS);
    T_EQ_INT(rows_of(w, "sweatbox.data.12") + rows_of(w, "sweatbox.data.13"), 0);
    T_EQ_INT(cmd(w, own, "unshare navdata xxdb 2613; save exam"), V2_SBX_R_OK); /* and back */
    f = sb_lib_find(w->v->sbx, V2_SBX_F_SAVED, "exam", 0);
    T_ASSERT(f != NULL && f->plans_cid == CID_INS && f->slot >= SB_SLOTS + SB_NAV_SLOTS);

    T_CASE("sweatbox navdata: another account saves by that name on such a server: neither file is lost");
    T_EQ_INT(cmd(w, ins, "open own; airport XXDB; navdata off; save mine"), V2_SBX_R_OK);
    f = sb_lib_find(w->v->sbx, V2_SBX_F_SAVED, "mine", 0);
    T_ASSERT(f != NULL && f->plans_cid == 0 && f->slot < SB_SLOTS);
    snprintf(key, sizeof key, "sweatbox.file.%04u", f != NULL ? (unsigned)f->slot : 0u);
    T_EQ_INT(store_config_get(w->db, key, row, sizeof row), 0);
    at = strstr(row, "\tmine\t");
    T_ASSERT(at != NULL);
    if (at != NULL)
        memcpy(at, "\texam\t", 6);
    T_EQ_INT(store_config_set(w->db, key, row), 0);
    v2srv_config_changed(w->v, key);
    run(w, 5000);
    for (i = 0; i < SB_ALL_SLOTS; i++)
        twins += w->v->sbx->files[i].used == 1 && w->v->sbx->files[i].kind == V2_SBX_F_SAVED && strcmp(w->v->sbx->files[i].name, "exam") == 0;
    T_EQ_INT(twins, 2);
    f = sb_lib_find(w->v->sbx, V2_SBX_F_SAVED, "exam", CID_INS); /* each has their own */
    T_ASSERT(f != NULL && f->cid == CID_INS && f->plans_cid == CID_INS);
    f = sb_lib_find(w->v->sbx, V2_SBX_F_SAVED, "exam", CID_INS2);
    T_ASSERT(f != NULL && f->cid == CID_INS2 && f->plans_cid == 0);
    T_ASSERT(may_fetch(w, own, "exam") && may_fetch(w, ins, "exam"));
    T_EQ_INT(cmd(w, own, "save exam"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_upload_name_taken), "XXDB_I2")) != NULL);
    T_EQ_INT(cmd(w, ins, "rm saved exam"), V2_SBX_R_OK);
    T_ASSERT(plans_of(w, "exam") == CID_INS && may_fetch(w, own, "exam") && !may_fetch(w, ins, "exam") && !may_fetch(w, adm, "exam"));
    run(w, 1000);
    for (i = 0, k = 0; i < sbxc_get(ins->s)->nfiles; i++)
        k += sbxc_get(ins->s)->files[i].kind == V2_SBX_F_SAVED && strcmp(sbxc_get(ins->s)->files[i].name, "exam") == 0;
    T_EQ_INT(k, 1); /* and its window shows the other one now */
    free(p);
    w_free(w);
}

/* A stop, or worse, while a large file is on its way into the store. */
static void test_navdata_stop(void)
{
    sw *w = w_new(48);
    ucl *own;
    char *p, row[400], key[64];
    unsigned slot[2];
    size_t n;
    uint32_t id;
    int i, k;
    w->cfg.sweatbox = V2SRV_SBX_AUTO;
    T_EQ_INT(store_config_set(w->db, "sweatbox.enabled", "1"), 0);
    w_server(w);
    p = nav_file("2613", "2026-12-24", "2027-01-20", "made up", 190000, &n);
    own = nav_client(w, CID_INS, "XXDB_I1", 8);
    nav_airport(w, own, "XXDB");
    T_EQ_INT(cmd(w, own, "airport XXDB; add i l j -90 60 11000; add i l j -90 50 9000"), V2_SBX_R_OK);
    T_CASE("sweatbox navdata: a stop during an upload: the sessions are safe, and no half file stays");
    T_ASSERT(w->v->jobs == 0);
    gate_on(w->db, "sweatbox.data.1", 100);
    id = sbxc_upload(own->s, own->c, V2_SBX_F_NAVDATA, "large", p, n, w_ms(w));
    T_ASSERT(id != 0);
    for (k = 0; k < 600000 && !gate_held(); k += 50)
        run(w, 50);
    T_ASSERT(gate_held()); /* a hundred rows of it are there, and the worker is at it */
    nav_row(w, row, sizeof row);
    T_EQ_STR(row, "0\t00001");
    T_EQ_INT(rows_of(w, "sweatbox.data.1"), 100);
    T_EQ_INT(rows_of(w, "sweatbox.run."), 0);
    v2srv_drain(w->v, TR(server_notice_shutting_down));
    gate_open();
    run(w, 200);
    T_ASSERT(rows_of(w, "sweatbox.run.") > 0); /* the session is safe */
    w_stop(w);
    T_EQ_INT(gate_off(w->db), 100); /* and not one row more was written of the file */
    nav_row(w, row, sizeof row);
    T_EQ_STR(row, "0\t00001");
    w_server(w);
    T_ASSERT(sessions(w, 1) && w->v->sbx->ss != NULL && sbx_sim_count(w->v->sbx->ss->sim) == 2);
    own = nav_client(w, CID_INS, "XXDB_I2", 8);
    run(w, 3000);
    nav_row(w, row, sizeof row);
    T_ASSERT(row[0] == '\0' && sb_lib_find_of(w->v->sbx, "large", CID_INS) == NULL);
    T_EQ_INT(rows_of(w, "sweatbox.data.1"), 0);
    run(w, 200000);
    T_EQ_INT(answer(w, own, sbxc_upload(own->s, own->c, V2_SBX_F_NAVDATA, "large", p, n, w_ms(w)), 600000), V2_SBX_R_OK);
    T_ASSERT(rows_of(w, "sweatbox.data.1") > 400);
    T_EQ_INT(cmd(w, own, "rm navdata large"), V2_SBX_R_OK);

    T_CASE("sweatbox: what a breakdown left of a file is cleaned up by the server that wrote it");
    for (i = 0, k = 0; k < 2; i++) /* the airport has one of them */
        if (w->v->sbx->files[i].used == 0)
            slot[k++] = (unsigned)i;
    w_stop(w);
    for (k = 0; k < 2; k++) {
        for (i = 0; i < 40; i++) {
            snprintf(key, sizeof key, "sweatbox.data.%04u.%04d", slot[k], i);
            T_EQ_INT(store_config_set(w->db, key, "half a file"), 0);
        }
        snprintf(key, sizeof key, "sweatbox.file.%04u", slot[k]);
        T_EQ_INT(store_config_set(w->db, key, k == 0 ? "0\t00001" : "0\t00002"), 0); /* another server's: it may be at it */
    }
    w_server(w);
    run(w, 3000);
    for (k = 0; k < 2; k++) {
        snprintf(key, sizeof key, "sweatbox.file.%04u", slot[k]);
        T_EQ_INT(store_config_get(w->db, key, row, sizeof row), 0);
        T_EQ_STR(row, k == 0 ? "" : "0\t00002");
        snprintf(key, sizeof key, "sweatbox.data.%04u.", slot[k]);
        T_EQ_INT(rows_of(w, key), k == 0 ? 0 : 40);
        T_ASSERT(w->v->sbx->files[slot[k]].used == 0);
    }
    free(p);
    w_free(w);
}

/* Saved sessions with the points of private navigation data in their aircraft's plans: who may have the bytes. */
static void test_navdata_saved(void)
{
    sw *w = w_new(46);
    ucl *own, *ins, *adm;
    char *p, *q, *saved, *live, key[64], row[400], line[96];
    size_t n, nq, ns, nl;
    int leaks_ins, leaks_adm, plans = sbx_cmd_find("star", 4) != NULL;
    const v2_sbx_aircraft *a;
    const sb_file *f;
    w->cfg.sweatbox = V2SRV_SBX_AUTO;
    T_EQ_INT(store_config_set(w->db, "sweatbox.enabled", "1"), 0);
    w_server(w);
    p = nav_file("2613", "2026-12-24", "2027-01-20", "ARINC 424", 100, &n);
    q = nav_file("2612", "2026-11-26", "2026-12-23", "ARINC 424", 0, &nq);
    secret(p, n, q, nq);
    own = nav_client(w, CID_INS, "XXDB_I1", 8);
    ins = nav_client(w, CID_INS2, "XXDB_I2", 8);
    adm = nav_client(w, CID_ADMIN, "ADM", 12);
    nav_airport(w, own, "XXDB");
    T_EQ_INT(put_file(w, own, V2_SBX_F_NAVDATA, "XXDB 2613", p, n), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, own, "airport XXDB; add i l j -90 60 11000"), V2_SBX_R_OK);
    if (plans && (a = ac_at(own, 0)) != NULL) {
        snprintf(line, sizeof line, "%s, star lumi2r.lumix 28l", a->callsign);
        T_EQ_INT(cmd(w, own, line), V2_SBX_R_OK);
    }
    T_EQ_INT(cmd(w, own, "save exam"), V2_SBX_R_OK);

    T_CASE("sweatbox navdata: a saved session with private data: its bytes are for the data's owner");
    T_EQ_INT(plans_of(w, "exam"), CID_INS);
    T_EQ_INT(fetch_saved(w, own, "exam", &saved, &ns), V2_SBX_R_OK);
    T_ASSERT(saved != NULL && ns > 0 && (!plans || strstr(saved, "DB502") != NULL));
    live = NULL;
    nl = sbxc_get(own->s)->airport_len;
    if (sbxc_get(own->s)->airport != NULL && (live = malloc(nl)) != NULL)
        memcpy(live, sbxc_get(own->s)->airport, nl);
    T_ASSERT(live != NULL && saved != NULL && ins->leaks == 0 && adm->leaks == 0);
    if (saved != NULL)
        secret(saved, ns, live != NULL ? live : "", live != NULL ? nl : 0); /* now its bytes, but for the airport's */
    leaks_ins = ins->leaks;
    leaks_adm = adm->leaks;
    own->leaks = 0;
    T_ASSERT(!may_fetch(w, ins, "exam") && !may_fetch(w, adm, "exam") && may_fetch(w, own, "exam"));
    T_EQ_INT(cmd(w, ins, "files saved"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, "exam") != NULL); /* it is there for everybody */
    T_ASSERT(own->leaks > 0 && ins->leaks == leaks_ins && adm->leaks == leaks_adm);

    T_CASE("sweatbox navdata: somebody else goes on with it; what they save of it is not for them either");
    T_EQ_INT(cmd(w, ins, "resume exam"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, T(server_sweatbox_nav_private_gone)) != NULL);
    run(w, 3000);
    a = ac_at(ins, 0);
    T_ASSERT(sbxc_nav(ins->s) == SBXC_NAVDATA_NONE && a != NULL && (!plans || (a->fms != 0 && sbxc_fms(ins->s, a->session) != NULL)));
    T_EQ_INT(cmd(w, ins, "save copy"), V2_SBX_R_OK);
    T_EQ_INT(plans_of(w, "copy"), CID_INS);
    T_ASSERT(!may_fetch(w, ins, "copy") && !may_fetch(w, adm, "copy") && may_fetch(w, own, "copy"));
    T_EQ_INT(cmd(w, ins, "navdata off; save copy"), V2_SBX_R_OK);
    T_EQ_INT(plans_of(w, "copy"), CID_INS);
    T_ASSERT(ins->leaks == leaks_ins && adm->leaks == leaks_adm);
    secret(NULL, 0, NULL, 0);

    T_CASE("sweatbox navdata: data of two accounts: nobody gets the bytes, and who saved it or an administrator deletes it");
    T_EQ_INT(put_file(w, ins, V2_SBX_F_NAVDATA, "XXDB 2612", q, nq), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "navdata XXDB 2612; save both"), V2_SBX_R_OK);
    T_EQ_INT(plans_of(w, "both"), SB_SEVERAL);
    T_ASSERT(!may_fetch(w, ins, "both") && !may_fetch(w, own, "both") && !may_fetch(w, adm, "both"));
    T_EQ_INT(cmd(w, own, "rm saved both"), V2_SBX_R_ERROR);
    T_EQ_INT(cmd(w, adm, "rm saved both; rm saved copy"), V2_SBX_R_OK);
    T_ASSERT(sb_lib_find(w->v->sbx, V2_SBX_F_SAVED, "both", 0) == NULL);
    T_EQ_INT(cmd(w, ins, "close"), V2_SBX_R_OK);

    T_CASE("sweatbox navdata: shared when it is saved, everybody gets it, also when it is not shared any more");
    T_EQ_INT(cmd(w, own, "share navdata XXDB 2613; save open; unshare navdata XXDB 2613; save shut"), V2_SBX_R_OK);
    T_ASSERT(plans_of(w, "open") == 0 && plans_of(w, "shut") == CID_INS && plans_of(w, "exam") == CID_INS);
    T_ASSERT(may_fetch(w, ins, "open") && may_fetch(w, adm, "open") && !may_fetch(w, ins, "shut"));

    T_CASE("sweatbox navdata: a session that did fly by it, also over a restart");
    T_EQ_INT(cmd(w, own, "navdata off; save after"), V2_SBX_R_OK);
    T_EQ_INT(plans_of(w, "after"), CID_INS);
    T_EQ_INT(cmd(w, own, "allow XXDB_I2; open second; airport XXDB; add i l j 28l 8"), V2_SBX_R_OK);
    restart(w);
    T_ASSERT(sessions(w, 2));
    own = nav_client(w, CID_INS, "XXDB_I3", 8);
    ins = nav_client(w, CID_INS2, "XXDB_I4", 8);
    adm = nav_client(w, CID_ADMIN, "ADM2", 12);
    run(w, 5000);
    T_ASSERT(plans_of(w, "exam") == CID_INS && plans_of(w, "open") == 0);
    T_EQ_INT((long long)w->v->sbx->ss->nallowed, 1);
    T_EQ_INT(cmd(w, own, "join XXDB; save later"), V2_SBX_R_OK);
    T_EQ_INT(plans_of(w, "later"), CID_INS); /* it had none any more */
    T_EQ_INT(cmd(w, own, "join second; save with; share navdata XXDB 2613; save with it"), V2_SBX_R_OK);
    T_ASSERT(plans_of(w, "with") == CID_INS && plans_of(w, "with it") == 0); /* it is as before the restart */
    T_EQ_INT(cmd(w, own, "join XXDB; delall; airport XXDB; save new"), V2_SBX_R_OK);
    T_EQ_INT(plans_of(w, "new"), 0); /* nothing is left of before */

    T_CASE("sweatbox navdata: the data was deleted while the server was away");
    T_EQ_INT(cmd(w, own, "unshare navdata XXDB 2613; rm navdata XXDB 2613"), V2_SBX_R_OK);
    restart(w);
    T_ASSERT(sessions(w, 2));
    own = nav_client(w, CID_INS, "XXDB_I5", 8);
    run(w, 3000);
    T_EQ_INT(cmd(w, own, "join second; save without"), V2_SBX_R_OK);
    T_EQ_INT(plans_of(w, "without"), CID_INS);

    T_CASE("sweatbox navdata: a saved session from before there was a mark is for everybody, as it was");
    f = sb_lib_find(w->v->sbx, V2_SBX_F_SAVED, "exam", 0);
    snprintf(key, sizeof key, "sweatbox.file.%04u", f != NULL ? (unsigned)f->slot : 0u);
    T_EQ_INT(store_config_get(w->db, key, row, sizeof row), 0);
    snprintf(line, sizeof line, "\t%d", CID_INS);
    T_ASSERT(strlen(row) > strlen(line) && strcmp(row + strlen(row) - strlen(line), line) == 0);
    row[strlen(row) - strlen(line)] = '\0';
    T_EQ_INT(store_config_set(w->db, key, row), 0);
    v2srv_config_changed(w->v, key);
    run(w, 5000);
    ins = nav_client(w, CID_INS2, "XXDB_I6", 8);
    T_EQ_INT(plans_of(w, "exam"), 0);
    T_ASSERT(may_fetch(w, ins, "exam") && !may_fetch(w, ins, "shut"));
    free(saved);
    free(live);
    free(p);
    free(q);
    w_free(w);
}

void suite_sbx_navserver(void)
{
    test_navdata_saved();
    test_navdata_older();
    test_navdata_stop();
    test_navdata_plans();
    test_navdata();
    test_navdata_large();
    test_navdata_private();
    test_navdata_life();
}

/* ---- the wind --------------------------------------------------------------------------------- */

static struct {
    int rc;                  /* what the source of forecasts says */
    int asked, reports;
    int64_t first, last;     /* of these times */
    const char *report;
    fsd_metar_done done;  /* the answer to a request for a report is given later */
    void *ud;
    int later;
} wx;

static int wx_winds(void *ctx, int64_t valid, const sbx_windgrid **out)
{
    const unsigned have[SBX_WG_WHAT] = {(1u << SBX_WG_LEVELS) - 1u, (1u << SBX_WG_LEVELS) - 1u, 0};
    sbx_windgrid *g;
    unsigned l, i, j;
    (void)ctx;
    *out = NULL;
    wx.asked++;
    wx.first = wx.asked == 1 ? valid : wx.first;
    wx.last = valid;
    if (wx.rc <= 0 || (g = sbx_windgrid_new(valid)) == NULL)
        return wx.rc;
    for (l = 0; l < SBX_WG_LEVELS; l++)
        for (i = 0; i < SBX_WG_LATS; i++)
            for (j = 0; j < SBX_WG_LONS; j++)
                sbx_windgrid_set(g, l, SBX_WG_U, i, j, 25.0); /* m/s, from the west: 48.6 kt */
    T_EQ_INT(sbx_windgrid_finish(g, have), 0);
    sbx_windgrid_set_made(g, 1799992800 - 2 * SBX_WIND_STEP_S);
    *out = g;
    return 1;
}

static void wx_metar(void *ctx, const char *station, fsd_metar_done done, void *ud)
{
    (void)ctx;
    T_EQ_STR(station, "EIDW");
    wx.reports++;
    if (!wx.later) {
        done(ud, wx.report);
        return;
    }
    wx.done = done;
    wx.ud = ud;
}

static int air_at(const sw *w, double alt, sbx_air_now *a)
{
    sbx_pt p;
    p.lat = 53.42;
    p.lon = -6.27;
    return sbx_sim_wind_at(w->v->sbx->ss->sim, p, alt, a);
}

static void test_weather(void)
{
    sw *w = w_new(47);
    ucl *ins;
    const v2_sbx_session *s;
    sbx_air_now a;
    int k;
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w->cfg.winds = wx_winds;
    w->cfg.metar = wx_metar;
    memset(&wx, 0, sizeof wx);
    wx.report = "EIDW 150800Z 28015G27KT 9999 FEW025 08/04 Q1011";
    w_server(w);
    ins = w_client(w, CID_INS, "EIDW_I_TWR", V2_ROLE_ATC, 8, 1);
    run(w, 3000);

    T_CASE("sweatbox wind: nobody asks while there is no session");
    T_EQ_INT(wx.asked + wx.reports, 0);

    T_CASE("sweatbox wind: a new session has the real one, once it is there");
    morning(w, ins);
    run(w, 2500);
    T_ASSERT(wx.asked >= 2 && wx.first == 1799992800 && wx.last == 1799992800 + SBX_WIND_STEP_S);
    T_EQ_INT(wx.reports, 1);
    T_ASSERT(air_at(w, 242.0, &a) && a.gust > 0.0);
    wx.rc = 1;
    run(w, 2500);
    k = wx.asked;
    T_ASSERT(air_at(w, 30000.0, &a) && fabs(a.w.u - 48.6) < 0.1 && fabs(a.w.v) < 0.1);
    run(w, 5000);
    T_EQ_INT(wx.asked, k); /* it has all it needs */
    T_EQ_INT(cmd(w, ins, "wind"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "wind eidw"), V2_SBX_R_OK);

    T_CASE("sweatbox wind: every window hears all of it");
    T_EQ_INT(cmd(w, ins, "wind fl300 280/90"), V2_SBX_R_OK);
    run(w, 1500);
    s = sbxc_current(ins->s);
    T_ASSERT(s != NULL && s->wind_base == V2_SBX_WIND_REAL && s->wind_from == V2_SBX_WIND_REPORT && s->wind_lack == 0);
    T_ASSERT(s != NULL && s->nwind == SBX_WIND_SHOWN && s->aloft[6].ft == 30000 && s->aloft[6].hand && s->aloft[6].kt == 90);
    T_ASSERT(s != NULL && !s->aloft[5].hand && s->aloft[5].kt == 49);
    T_ASSERT(s != NULL && s->report_min > 10 && s->report_min < 20 && s->forecast_min == 14 * 60 + s->report_min); /* of 18:00 and 08:00 */
    T_EQ_INT(cmd(w, ins, "wind fl300 real"), V2_SBX_R_OK);

    T_CASE("sweatbox wind: reports again after ten minutes");
    run(w, 9 * 60 * 1000);
    T_EQ_INT(wx.reports, 1);
    wx.later = 1;
    run(w, 70 * 1000);
    T_EQ_INT(wx.reports, 2);

    T_CASE("sweatbox wind: a command that names nobody is not the last aircraft's");
    T_EQ_INT(cmd(w, ins, "EIN123, info"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "wind 100/20"), V2_SBX_R_OK);
    T_ASSERT(air_at(w, 242.0, &a) && fabs(hypot(a.w.u, a.w.v) - 20.0) < 0.1);
    T_EQ_INT(cmd(w, ins, "EIN123, wind 100/30"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, T(sweatbox_refused_wind_callsign)) != NULL);
    T_EQ_INT(cmd(w, ins, "EIN123, wind"), V2_SBX_R_OK);

    T_CASE("sweatbox wind: an answer for a session that is not there any more");
    T_EQ_INT(cmd(w, ins, "close"), V2_SBX_R_OK);
    run(w, 1000);
    T_ASSERT(w->v->sbx->nss == 0 && wx.done != NULL);
    if (wx.done != NULL)
        wx.done(wx.ud, wx.report);
    w_free(w);

    T_CASE("sweatbox wind: none can be had, said once");
    w = w_new(48);
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w->cfg.winds = wx_winds;
    memset(&wx, 0, sizeof wx);
    wx.rc = -1;
    w_server(w);
    ins = w_client(w, CID_INS, "EIDW_I_TWR", V2_ROLE_ATC, 8, 1);
    run(w, 1000);
    morning(w, ins);
    run(w, 5000);
    T_ASSERT(heard(ins, V2_SBX_R_NOTICE, T(sweatbox_notice_no_forecast)));
    T_EQ_INT(count_notices(ins, T(sweatbox_notice_no_forecast)), 1);
    T_ASSERT(!air_at(w, 30000.0, &a));
    w_free(w);

    T_CASE("sweatbox wind: a server without a source is calm, and says why when it is asked");
    w = w_new(49);
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w->cfg.metar = wx_metar;
    memset(&wx, 0, sizeof wx);
    w_server(w);
    ins = w_client(w, CID_INS, "EIDW_I_TWR", V2_ROLE_ATC, 8, 1);
    run(w, 1000);
    morning(w, ins);
    run(w, 3000);
    T_EQ_INT(wx.reports, 0);
    T_EQ_INT(count_notices(ins, T(sweatbox_notice_no_forecast)), 0);
    T_EQ_INT(cmd(w, ins, "wind"), V2_SBX_R_OK);
    T_ASSERT(text_like(ans, T(sweatbox_answer_wind_no_weather)) != NULL);
    T_EQ_INT(cmd(w, ins, "wind real"), V2_SBX_R_OK);
    run(w, 1500);
    s = sbxc_current(ins->s);
    T_ASSERT(s != NULL && s->wind_base == V2_SBX_WIND_REAL && s->wind_lack == V2_SBX_WIND_NO_SOURCE && s->forecast_min == -1 && s->wind[0] == '\0');
    T_EQ_INT(cmd(w, ins, "wind 270/15"), V2_SBX_R_OK);
    w_free(w);
}

/* ---- several airports ------------------------------------------------------------------------- */

/* Airports of a made-up world: the one in the fixture by other names and at other places, as rows of an apt.dat. */
typedef struct {
    const char *code, *name;
    double dlat, dlon;       /* so far from Merrow Field (ZZMA) */
} there;

static const there lands[] = {
    {"ZZMA", "Merrow Field", 0.0, 0.0},         {"ZZWB", "Withy Bank", 0.0, 1.0},     /* 60 miles to the east */
    {"ZZWC", "Withy Cross", 0.0, 2.0},          {"ZZWD", "Withy Down", 0.0, -1.5},    {"ZZWE", "Ember's End", 3.0, 0.0},
    {"ZZWF", "Ferry Lane", 4.0, 1.0},           {"ZZWG", "Garth", 4.0, 2.0},          {"ZZWH", "Hollin Moor", 4.0, 3.0},
    {"ZZWI", "Ivy Wold", 4.0, 4.0},             {"ZZWJ", "Jarrow Fen", 4.0, 5.0},     {"ZZWK", "Kell", 4.0, 6.0},
    {"ZZWL", "Lorne Park", 4.0, 7.0},           {"ZZWM", "Marl", 5.0, 1.0},           {"ZZWN", "Nab", 5.0, 2.0},
    {"ZZWO", "Orle", 5.0, 3.0},                 {"ZZWP", "Pell", 5.0, 4.0},           {"ZZWQ", "Quarry Hill", 5.0, 5.0},
    {"ZZWR", "Rill", 5.0, 6.0},                 {"ZZWS", "Sedge", 5.0, 7.0},
};
#define LANDS (sizeof lands / sizeof lands[0])

/* A heliport beside Merrow Field: it has no runway, so nobody finds it or gets it. */
#define HOSPITAL "17 90 0 0 ZZHP [H] Withy Hospital\n102 H1 5.05000000 87.95000000 0.00 20.00 20.00 1 0 0 0.25 0\n\n"

static unsigned heavy;       /* so many aprons of 200 points at each of them */

static void aprons(buf *out, const there *a)
{
    char line[80];
    unsigned i, k, x = 7;
    for (i = 0; i < heavy; i++) {
        buf_puts(out, "110 1 0.25 90.0 Apron\n");
        for (k = 0; k < 200u; k++) {
            double turn = 2.0 * 3.14159265 * k / 200.0, off;
            x = x * 1103515245u + 12345u;
            off = 0.004 + 0.002 * ((x >> 16) % 1000u) / 1000.0;
            buf_put(out, line, (size_t)snprintf(line, sizeof line, "%d %.7f %.7f\n", k == 199u ? 113 : 111, 5.0 + a->dlat + off * sin(turn), 88.01 + a->dlon + off * cos(turn)));
        }
    }
}

/* The rows of one of them. */
static char *rows_at(const there *a, size_t *n)
{
    size_t len, k;
    char *text = fixture("made-up.apt.dat", &len), *p, *end, at[24];
    buf out;
    buf_init(&out, 8u << 20);
    T_ASSERT(text != NULL);
    p = text != NULL ? strstr(text, "1 312 1 0 ZZMA") : NULL;
    end = p != NULL ? strstr(p, "\n1 45 ") : NULL;
    T_ASSERT(end != NULL);
    while (end != NULL && p < end) {
        k = strcspn(p, " \n");
        if ((k == 8u || k == 9u) && (p[0] == '4' || p[0] == '5') && p[1] == '.')
            buf_put(&out, at, (size_t)snprintf(at, sizeof at, "%.7f", strtod(p, NULL) + a->dlat));
        else if ((k == 9u || k == 10u) && p[0] == '8' && p[2] == '.')
            buf_put(&out, at, (size_t)snprintf(at, sizeof at, "%.7f", strtod(p, NULL) + a->dlon));
        else if (k == 4u && memcmp(p, "ZZMA", 4) == 0)
            buf_puts(&out, a->code);
        else if (k == 6u && memcmp(p, "Merrow Field", 12) == 0) {
            buf_puts(&out, a->name);
            k = 12;
        } else if (k == 3u && memcmp(p, "MRW", 3) == 0)
            buf_puts(&out, a->code + 1);
        else
            buf_put(&out, p, k);
        p += k;
        if (*p != '\0')
            buf_put(&out, p++, 1);
    }
    free(text);
    buf_puts(&out, "\n");
    aprons(&out, a);
    T_ASSERT(!out.err);
    *n = out.len;
    return out.p;
}

/* The same as a file of the library. */
static char *file_at(const there *a, size_t *n)
{
    size_t len;
    char *rows = rows_at(a, &len);
    aptdat_airport in;
    aptdat_options o;
    sbx_issues notes;
    sbx_apt apt;
    buf out;
    buf_init(&out, V2_SBX_FILE_MAX);
    aptdat_options_init(&o);
    sbx_issues_init(&notes);
    T_EQ_INT(aptdat_parse(slice_make(rows, len), &in), 0);
    T_EQ_INT(aptdat_convert(&in, &o, &apt, &notes), 0);
    T_EQ_INT(sbx_airport_write(&apt, &out), 0);
    aptdat_free(&in);
    sbx_issues_free(&notes);
    sbx_apt_free(&apt);
    free(rows);
    *n = out.len;
    return out.p;
}

/* The server's airport data: what the four functions of v2srv_config say. */
static struct {
    int state, percent;
    int index_rc;            /* 1: it is there; 0: on its way; -1 */
    int rc;                  /* 1: rows are there; 0: on their way; -1, -2 */
    const char *bad;         /* what comes instead of the rows of the airport `only` (""): of every one */
    size_t nbad;
    const char *only;
    aptdat_index *x, *old;   /* old: the one before, which may still be out */
    int out, asked;          /* the list is out so many times; it was asked for so often */
    int texts;               /* rows that were given */
    char last[8];
} src;

static int src_state(void *ctx, int *percent)
{
    (void)ctx;
    *percent = src.percent;
    return src.state;
}

static int src_index(void *ctx, const aptdat_index **out)
{
    (void)ctx;
    src.asked++;
    if (src.index_rc <= 0)
        return src.index_rc;
    src.out++;
    *out = src.x;
    return 1;
}

static void src_done(void *ctx, const aptdat_index *x)
{
    (void)ctx;
    T_ASSERT(x != NULL && (x == src.x || x == src.old) && src.out > 0);
    src.out--;
}

static int src_text(void *ctx, const char *id, char **text, size_t *n)
{
    size_t i;
    (void)ctx;
    for (i = 0; i < LANDS && strcmp(lands[i].code, id) != 0; i++) {
    }
    if (i == LANDS)
        return -1;
    if (src.rc <= 0)
        return src.rc;
    snprintf(src.last, sizeof src.last, "%s", id);
    src.texts++;
    if (src.bad != NULL && (src.only == NULL || strcmp(src.only, id) == 0)) {
        *text = malloc(src.nbad + 1u);
        memcpy(*text, src.bad, src.nbad);
        *n = src.nbad;
        return 1;
    }
    {
        const double since = w_worked();
        *text = rows_at(&lands[i], n);
        w_aside += w_worked() - since;
    }
    return 1;
}

/* The list of the first n of them, and the heliport. */
static aptdat_index *list_of(size_t many)
{
    aptdat_index *x = aptdat_index_new();
    size_t i, n;
    T_EQ_INT(aptdat_index_feed(x, "I\n1200 made up\n\n", 15), 0);
    for (i = 0; i < many; i++) {
        char *rows = rows_at(&lands[i], &n);
        T_EQ_INT(aptdat_index_feed(x, rows, n), 0);
        T_EQ_INT(aptdat_index_feed(x, "\n\n", 2), 0);
        free(rows);
    }
    T_EQ_INT(aptdat_index_feed(x, HOSPITAL "99\n", sizeof HOSPITAL + 2u), 0);
    T_EQ_INT(aptdat_index_done(x), 0);
    T_EQ_INT((long long)aptdat_index_count(x), (long long)many + 1);
    return x;
}

static void src_new(void)
{
    aptdat_index_free(src.x);
    memset(&src, 0, sizeof src);
    src.state = V2SRV_APTS_READY;
    src.index_rc = src.rc = 1;
    src.x = list_of(LANDS);
}

static void src_over(void)
{
    T_EQ_INT(src.out, 0);
    aptdat_index_free(src.x);
    aptdat_index_free(src.old);
    memset(&src, 0, sizeof src);
}

/* A server with that data, or without (0), or with it and at rest while nobody is there (2); its library is empty. */
static sw *a_server(uint64_t seed, int source)
{
    sw *w = w_new(seed);
    w->sm.now = 4294960000000ull; /* the server's milliseconds have 32 bits, and are as large as they like: seven seconds, and they begin again */
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w->cfg.rest = source == 2;
    if (source) {
        w->cfg.apts_state = src_state;
        w->cfg.apts_index = src_index;
        w->cfg.apts_index_done = src_done;
        w->cfg.apts_text = src_text;
    }
    w_server(w);
    return w;
}

/* An operator whose program knows several airports. */
static ucl *a_client(sw *w, int cid, const char *label)
{
    ucl *t = w_client(w, cid, label, V2_ROLE_ATC, 8, 1);
    sbxc_say_airports(t->s, t->c, w_ms(w));
    run(w, 1500);
    T_ASSERT(sbxc_get(t->s)->server.max_airports == SBX_SIM_FIELDS);
    return t;
}

static void put_world(sw *w, ucl *t, const there *a, const char *name)
{
    size_t n;
    char *p = file_at(a, &n);
    T_EQ_INT(put_file(w, t, V2_SBX_F_AIRPORT, name, p, n), V2_SBX_R_OK);
    free(p);
}

static const v2_sbx_airport *apt_rec(ucl *t, const char *icao)
{
    const sbxc_airport *a = sbxc_airport_of(t->s, icao);
    return a != NULL ? &a->r : NULL;
}

/* It has this airport and its layout. */
static int has_layout(ucl *t, const char *icao)
{
    const sbxc_airport *a = sbxc_airport_of(t->s, icao);
    sbx_apt apt;
    int ok;
    if (a == NULL || a->r.state != V2_SBX_APT_HERE || a->file == NULL)
        return 0;
    if (sbx_airport_read(slice_make(a->file, a->len), &apt, NULL, NULL) != 0)
        return 0;
    ok = strcmp(apt.icao, icao) == 0;
    sbx_apt_free(&apt);
    return ok;
}

static int until_layout(sw *w, ucl *t, const char *icao, unsigned ms)
{
    unsigned k;
    for (k = 0; k < ms && !has_layout(t, icao); k += 100)
        run(w, 100);
    return has_layout(t, icao);
}

static void test_airports_come(void)
{
    sw *w;
    ucl *ins;
    const v2_sbx_airport *r;
    const v2_sbx_aircraft *ac;
    unsigned k;
    src_new();
    w = a_server(61, 1);
    ins = a_client(w, CID_INS, "ZZMA_I_TWR");

    T_CASE("sweatbox airports: no session, and nobody has the list of them");
    run(w, 3000);
    T_EQ_INT(src.asked + src.out, 0);
    T_EQ_INT(sbxc_get(ins->s)->source.state, V2_SBX_SOURCE_READY);

    T_CASE("sweatbox airports: one of the server's data by its code");
    T_EQ_INT(cmd(w, ins, "airport zzma"), V2_SBX_R_OK);
    run(w, 1500);
    T_ASSERT(has_layout(ins, "ZZMA"));
    T_ASSERT(src.texts == 1 && src.out == 1);
    r = apt_rec(ins, "ZZMA");
    T_ASSERT(r != NULL && r->primary && r->worked && r->source == V2_SBX_FROM_SERVER && r->file[0] == '\0' && r->gen != 0);
    T_ASSERT(r != NULL && strcmp(r->name, "Merrow Field") == 0 && r->field_ft == 312 && abs(r->lat_e7 - 50000000) < 100000);
    T_EQ_STR(sbxc_current(ins->s)->icao, "ZZMA");
    T_EQ_STR(sbxc_current(ins->s)->airports, "");

    T_CASE("sweatbox airports: another one comes by itself when an aircraft gets near it");
    T_EQ_INT(cmd(w, ins, "un; add i l j -090 8 6000 a320"), V2_SBX_R_OK);
    run(w, 2000);
    T_ASSERT(sbxc_get(ins->s)->nac == 1);
    ac = &sbxc_get(ins->s)->ac[0];
    T_EQ_STR(ac->at, "");
    T_EQ_INT(cmd_ac(w, ins, ac->session, "fp a320 60 zzma dct zzwb"), V2_SBX_R_OK);
    T_EQ_INT(cmd_ac(w, ins, ac->session, "fh 090"), V2_SBX_R_OK);
    run(w, 6000);
    T_ASSERT(sbxc_airport_of(ins->s, "ZZWB") == NULL && src.texts == 1); /* 52 miles */
    T_ASSERT(until_layout(w, ins, "ZZWB", 400000));
    r = apt_rec(ins, "ZZWB");
    T_ASSERT(r != NULL && !r->primary && !r->worked && r->inbound == 1 && r->source == V2_SBX_FROM_SERVER);
    T_EQ_INT(src.texts, 2);
    T_EQ_STR(sbxc_current(ins->s)->airports, "");

    T_CASE("sweatbox airports: the instructor works there, and it is that one's wind and runways");
    T_EQ_INT(cmd(w, ins, "airport zzwb"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, "Withy Bank") != NULL || strstr(ans, "ZZWB") != NULL);
    T_EQ_INT(cmd(w, ins, "wind 270/15"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "wind zzma 100/5"), V2_SBX_R_OK);
    run(w, 2500);
    r = apt_rec(ins, "ZZWB");
    T_ASSERT(r != NULL && r->worked && strstr(r->wind, "270") != NULL && r->wind_from == V2_SBX_WIND_BY_HAND);
    r = apt_rec(ins, "ZZMA");
    T_ASSERT(r != NULL && r->worked && strstr(r->wind, "100") != NULL);
    T_EQ_STR(sbxc_current(ins->s)->airports, "ZZMA ZZWB");
    T_ASSERT(strstr(sbxc_current(ins->s)->wind, "100") != NULL); /* the first one's, as before */
    T_EQ_INT(cmd(w, ins, "add i l j 27 6 b738"), V2_SBX_R_OK);
    run(w, 1500);
    T_ASSERT(sbxc_get(ins->s)->nac == 2);
    for (k = 0; k < sbxc_get(ins->s)->nac; k++)
        if (strcmp(sbxc_get(ins->s)->ac[k].type, "B738") == 0)
            T_EQ_STR(sbxc_get(ins->s)->ac[k].at, "ZZWB");

    T_CASE("sweatbox airports: one that nobody works at runs by itself");
    T_EQ_INT(cmd(w, ins, "airport zzwb off"), V2_SBX_R_OK);
    run(w, 1500);
    T_ASSERT(!apt_rec(ins, "ZZWB")->worked);
    T_EQ_INT(cmd(w, ins, "airport zzma off"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_off_not), "ZZMA")) != NULL);
    T_EQ_INT(cmd(w, ins, "airports"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, "ZZMA, Merrow Field: ") != NULL && strstr(ans, T(server_sweatbox_airport_by_itself)) != NULL);
    T_EQ_INT(cmd(w, ins, "airport zzwc off"), V2_SBX_R_ERROR);

    T_CASE("sweatbox airports: they go when nothing has to do with them, and the list goes back with the last session");
    T_EQ_INT(cmd(w, ins, "center zzma; delall"), V2_SBX_R_OK);
    run(w, 14 * 60 * 1000); /* `back` goes to when they were in use */
    T_ASSERT(has_layout(ins, "ZZWB"));
    run(w, 2 * 60 * 1000);
    T_ASSERT(sbxc_airport_of(ins->s, "ZZWB") == NULL && has_layout(ins, "ZZMA"));
    T_EQ_INT(cmd(w, ins, "close"), V2_SBX_R_OK);
    run(w, 1000);
    T_EQ_INT(src.out, 0);
    run(w, 20000);
    T_ASSERT(w->v->sbx->fields == NULL && w->v->sbx->field_bytes == 0);
    k = (unsigned)src.asked;
    run(w, 60000);
    T_EQ_INT(src.asked, (int)k);
    T_ASSERT(w->worst_ms < 1000.0);
    w_free(w);
    src_over();
}

static int src_state_of(ucl *t) { return sbxc_get(t->s)->source.state; }

static void test_airports_from(void)
{
    sw *w;
    ucl *ins, *two;
    const v2_sbx_airport *r;
    char *big;
    unsigned k;
    static const there other = {"ZZWB", "Elsewhere", 3.0, 3.0}, foreign = {"ZZXY", "Foreign", 0.0, 1.0};
    char *p;
    size_t n;
    src_new();
    w = a_server(62, 1);
    ins = a_client(w, CID_INS, "ZZMA_I_TWR");
    two = a_client(w, CID_INS2, "ZZWB_I_TWR");

    T_CASE("sweatbox airports: the library comes first, and there one's own file");
    put_world(w, ins, &lands[0], "Merrow");
    put_world(w, two, &lands[1], "ZZWB");
    put_world(w, ins, &lands[1], "My Withy");
    T_EQ_INT(cmd(w, ins, "airport zzma; center zzwb"), V2_SBX_R_OK);
    T_ASSERT(until_layout(w, ins, "ZZWB", 5000));
    r = apt_rec(ins, "ZZMA");
    T_ASSERT(r != NULL && r->source == V2_SBX_FROM_LIBRARY && strcmp(r->file, "Merrow") == 0);
    r = apt_rec(ins, "ZZWB");
    T_ASSERT(r != NULL && r->source == V2_SBX_FROM_LIBRARY && strcmp(r->file, "My Withy") == 0 && !r->worked);
    T_EQ_STR(sbxc_get(ins->s)->at, "ZZWB"); /* they know where their commands go */
    T_EQ_INT(cmd(w, ins, "airport merrow"), V2_SBX_R_OK);
    run(w, 1500);
    T_EQ_STR(sbxc_get(ins->s)->at, "");
    T_EQ_INT(cmd(w, ins, "center zzwb"), V2_SBX_R_OK);
    run(w, 1500);
    T_EQ_STR(sbxc_get(ins->s)->at, "ZZWB");
    v2c_stop(ins->c, w->sm.now); /* and go on there when they come back */
    run(w, 100);
    ins = a_client(w, CID_INS, "ZZMA_I_TWR");
    run(w, 1500);
    T_EQ_STR(sbxc_get(ins->s)->at, "ZZWB");
    T_ASSERT(until_layout(w, ins, "ZZWB", 5000));
    T_EQ_INT(cmd(w, two, "airport zzma; center zzwb"), V2_SBX_R_OK);
    T_ASSERT(until_layout(w, two, "ZZWB", 5000));
    r = apt_rec(two, "ZZWB");
    T_ASSERT(r != NULL && strcmp(r->file, "ZZWB") == 0);
    T_EQ_INT(src.texts, 0);

    T_CASE("sweatbox airports: one layout in memory, however many sessions have it");
    {
        const sb_field *f;
        size_t bytes = 0;
        for (k = 0, f = w->v->sbx->fields; f != NULL; f = f->next, k++)
            bytes += f->bytes;
        T_EQ_INT(k, 2); /* My Withy and ZZWB are the same bytes */
        T_ASSERT(bytes == w->v->sbx->field_bytes && bytes > 1000);
    }

    T_CASE("sweatbox airports: by the airport's name");
    T_EQ_INT(cmd(w, two, "open; airport withy cross"), V2_SBX_R_OK);
    T_ASSERT(until_layout(w, two, "ZZWC", 3000));
    T_EQ_INT(cmd(w, two, "airport my withy"), V2_SBX_R_OK); /* a file's */
    T_EQ_INT(cmd(w, two, "airport withy"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, "ZZWD Withy Down") != NULL && strstr(ans, T(server_sweatbox_airport_which)) != NULL);
    T_EQ_INT(cmd(w, two, "airport ember's end"), V2_SBX_R_OK);
    T_ASSERT(until_layout(w, two, "ZZWE", 3000));
    T_EQ_INT(cmd(w, two, "airport nowhere at all"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_known), "nowhere at all")) != NULL);
    T_EQ_INT(cmd(w, two, "airport zzqq"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_known), "zzqq")) != NULL);
    T_EQ_INT(cmd(w, two, "center zzqq"), V2_SBX_R_ERROR);

    T_CASE("sweatbox airports: what is on its way is waited for, and a command runs once");
    src.rc = 0;
    k = sbxc_command(two->s, two->c, 0, "add i l j zzwf/09 6 a320; add i l j zzwf/09 12 b738; list", w_ms(w));
    run(w, 20000);
    T_ASSERT(sbxc_pending(two->s, k));
    T_ASSERT(sbxc_get(two->s)->nac == 0 && apt_rec(two, "ZZWF") != NULL && apt_rec(two, "ZZWF")->state == V2_SBX_APT_COMING);
    src.rc = 1;
    T_EQ_INT(answer(w, two, k, 14000), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_on_its_way), "ZZWF")) != NULL);
    run(w, 1500);
    T_EQ_INT((long long)sbxc_get(two->s)->nac, 2);
    T_ASSERT(sbxc_get(two->s)->nac == 2 && strcmp(sbxc_get(two->s)->ac[0].at, "ZZWF") == 0 && apt_rec(two, "ZZWF")->aircraft == 2);
    T_ASSERT(strstr(ans, "A320") != NULL && strstr(ans, "B738") != NULL && strstr(ans, "A320") < strstr(ans, "B738"));

    T_CASE("sweatbox airports: one that never comes is given up");
    src.rc = 0;
    k = sbxc_command(two->s, two->c, 0, "add i l j zzwg/09 6 a320; add i l j zzwf/27 6 a319", w_ms(w));
    T_EQ_INT(answer(w, two, k, 50000), -1 + V2_SBX_R_LINE + 1);
    T_EQ_INT(answer(w, two, k, 20000), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_now), "ZZWG")) != NULL);
    run(w, 1500);
    T_EQ_INT((long long)sbxc_get(two->s)->nac, 2); /* what stood behind it is not done either */
    src.rc = -2;
    T_EQ_INT(cmd(w, two, "airport zzwh"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_now), "ZZWH")) != NULL);
    src.rc = 1;
    run(w, 6000);
    T_EQ_INT(cmd(w, two, "airport zzwh"), V2_SBX_R_OK); /* asked again, because somebody does */
    T_ASSERT(until_layout(w, two, "ZZWH", 3000));

    T_CASE("sweatbox airports: rows that are damaged, of another airport, of one elsewhere, too many");
    src.bad = "I\n1200 x\n\n1 this is no airport\n100 100 100\n";
    src.nbad = strlen(src.bad);
    T_EQ_INT(cmd(w, two, "airport zzwi"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_damaged), "ZZWI")) != NULL);
    p = rows_at(&foreign, &n);
    src.bad = p;
    src.nbad = n;
    T_EQ_INT(cmd(w, two, "airport zzwj"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_damaged), "ZZWJ")) != NULL);
    free(p);
    p = rows_at(&other, &n);
    memcpy(strstr(p, "ZZWB"), "ZZWK", 4);
    memcpy(strstr(p, "icao_code ZZWB"), "icao_code ZZWK", 14);
    src.bad = p;
    src.nbad = n;
    T_EQ_INT(cmd(w, two, "airport zzwk"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_damaged), "ZZWK")) != NULL);
    free(p);
    n = 33u * 1024u * 1024u;
    big = malloc(n);
    memset(big, 'x', n);
    src.bad = big;
    src.nbad = n;
    T_EQ_INT(cmd(w, two, "airport zzwl"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_damaged), "ZZWL")) != NULL);
    free(big);
    src.bad = NULL;
    k = (unsigned)src.texts;
    T_EQ_INT(cmd(w, two, "center zzwm"), V2_SBX_R_OK); /* and the others are as before */
    T_ASSERT(until_layout(w, two, "ZZWM", 3000));
    T_EQ_INT(src.texts, (int)k + 1);
    w_free(w);
    src_over();
}

static void test_airports_state(void)
{
    sw *w;
    ucl *ins, *old;
    const v2_sbx_airport *r;
    src_new();
    src.state = V2SRV_APTS_OFF;
    w = a_server(63, 1);
    ins = a_client(w, CID_INS, "ZZMA_I_TWR");

    T_CASE("sweatbox airports: the data was never added, comes, and is there, and a session of the library does without it");
    T_EQ_INT(src_state_of(ins), V2_SBX_SOURCE_OFF);
    T_EQ_INT(cmd(w, ins, "airport zzma"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_off), "ZZMA")) != NULL);
    put_world(w, ins, &lands[0], "Merrow");
    T_EQ_INT(cmd(w, ins, "airport zzma"), V2_SBX_R_OK);
    T_ASSERT(until_layout(w, ins, "ZZMA", 3000));
    T_EQ_INT(cmd(w, ins, "add i l j zzwb/09 8 a320"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_off), "ZZWB")) != NULL);
    src.state = V2SRV_APTS_COMING;
    src.percent = 40;
    run(w, 2500);
    T_ASSERT(src_state_of(ins) == V2_SBX_SOURCE_COMING && sbxc_get(ins->s)->source.percent == 40);
    T_EQ_INT(cmd(w, ins, "center zzwb"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_coming), "ZZWB", 40)) != NULL);
    src.state = V2SRV_APTS_FAILED;
    run(w, 2500);
    T_EQ_INT(cmd(w, ins, "airport zzwb"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_failed), "ZZWB")) != NULL);
    T_EQ_INT(src.asked + src.texts, 0);

    T_CASE("sweatbox airports: aircraft that wait for it get it as soon as the data is there");
    T_EQ_INT(cmd(w, ins, "un; add i l j -090 20 6000 a320"), V2_SBX_R_OK);
    run(w, 1500);
    T_EQ_INT(cmd_ac(w, ins, sbxc_get(ins->s)->ac[0].session, "fp a320 60 zzma dct zzwb"), V2_SBX_R_OK);
    T_EQ_INT(cmd_ac(w, ins, sbxc_get(ins->s)->ac[0].session, "fh 090"), V2_SBX_R_OK);
    run(w, 60000);
    T_ASSERT(!has_layout(ins, "ZZWB"));
    src.state = V2SRV_APTS_READY;
    T_ASSERT(until_layout(w, ins, "ZZWB", 60000));
    T_EQ_INT(count_notices(ins, txt(T(server_sweatbox_notice_no_layout), "ZZWB")), 0); /* it was only not there yet */

    T_CASE("sweatbox airports: a program that knows one airport gets the first, and all aircraft");
    old = w_client(w, CID_INS2, "ZZMA_I_GND", V2_ROLE_ATC, 8, 1);
    T_EQ_INT(cmd(w, ins, "allow zzma_i_gnd; airport zzwb; add i l j 27 6 b738"), V2_SBX_R_OK);
    run(w, 1500);
    T_EQ_INT(cmd(w, old, txt("join %u", (unsigned)w->v->sbx->ss->id)), V2_SBX_R_OK);
    run(w, 2500);
    {
        const sbxc_view *v = sbxc_get(old->s);
        sbx_apt apt;
        T_ASSERT(v->server.max_airports == 0 && v->source.state == V2_SBX_SOURCE_NONE && v->nairports <= 1);
        T_ASSERT(v->airport != NULL && sbx_airport_read(slice_make(v->airport, v->airport_len), &apt, NULL, NULL) == 0);
        if (v->airport != NULL) {
            T_EQ_STR(apt.icao, "ZZMA");
            sbx_apt_free(&apt);
        }
        T_ASSERT(v->nac == 2 && v->ac[0].at[0] == '\0' && v->ac[1].at[0] == '\0');
        T_ASSERT(sbxc_current(old->s) != NULL && sbxc_current(old->s)->airports[0] == '\0');
    }
    T_EQ_INT(cmd(w, old, "airport zzwb"), V2_SBX_R_OK); /* it can work there all the same, and is told what it does not see */
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_map_stays), "ZZMA")) != NULL);
    r = apt_rec(ins, "ZZWB");
    T_ASSERT(r != NULL && r->aircraft >= 1);

    T_CASE("sweatbox airports: two instructors at two airports");
    T_EQ_INT(cmd(w, ins, "airport zzma"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, old, "add i l t 27 9 dh8d"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "add i h j 27 9 b744"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, old, "add i l t 27 14 at76"), V2_SBX_R_OK);
    run(w, 2000);
    {
        const sbxc_view *v = sbxc_get(ins->s);
        size_t i;
        int seen = 0;
        for (i = 0; i < v->nac; i++) {
            if (strcmp(v->ac[i].type, "B744") == 0)
                seen += strcmp(v->ac[i].at, "ZZMA") == 0 ? 1 : 100;
            if (strcmp(v->ac[i].type, "DH8D") == 0 || strcmp(v->ac[i].type, "AT76") == 0)
                seen += strcmp(v->ac[i].at, "ZZWB") == 0 ? 10 : 100;
        }
        T_EQ_INT(seen, 21);
    }
    w_free(w);
    src_over();
}

/* How many aircraft belong to that airport. */
static size_t ours(ucl *t, const char *at)
{
    const sbxc_view *v = sbxc_get(t->s);
    size_t i, n = 0;
    for (i = 0; i < v->nac; i++)
        n += strcmp(v->ac[i].at, at) == 0;
    return n;
}

static void test_airports_kept(void)
{
    sw *w;
    ucl *ins;
    const v2_sbx_airport *r;
    char icaos[2][V2_SBX_AIRPORTS_MAX];
    size_t n;
    char *saved = NULL;
    uint32_t got;
    src_new();
    w = a_server(64, 1);
    ins = a_client(w, CID_INS, "ZZMA_I_TWR");
    heavy = 100;
    put_world(w, ins, &lands[1], "Withy");

    T_CASE("sweatbox airports: a session with several is saved, and what it has comes from where it was");
    T_EQ_INT(cmd(w, ins, "airport zzma; add i l j 27 9 a320; airport zzwb; add i l j 27 9 b738; wind 200/9; airport zzwc; add i l j 27 9 a319"), V2_SBX_R_OK);
    run(w, 2500);
    T_EQ_INT((long long)(ours(ins, "ZZMA") + 10u * ours(ins, "ZZWB") + 100u * ours(ins, "ZZWC")), 111);
    memcpy(icaos[0], sbxc_current(ins->s)->airports, sizeof icaos[0]);
    T_EQ_INT(cmd(w, ins, "save three of them"), V2_SBX_R_OK);
    got = sbxc_download(ins->s, ins->c, V2_SBX_F_SAVED, "three of them", w_ms(w));
    T_EQ_INT(answer(w, ins, got, 20000), V2_SBX_R_OK);
    T_EQ_INT(sbxc_take(ins->s, got, &saved, &n), 1);
    T_ASSERT(saved != NULL && n < V2_SBX_FILE_MAX); /* the first layout and the names of the others: all of them are too much */
    free(saved);
    T_EQ_INT(cmd(w, ins, "close"), V2_SBX_R_OK);
    run(w, 25000);
    T_ASSERT(w->v->sbx->fields == NULL);
    src.texts = 0;
    T_EQ_INT(cmd(w, ins, "resume three of them"), V2_SBX_R_OK);
    run(w, 2500);
    T_ASSERT(has_layout(ins, "ZZMA") && has_layout(ins, "ZZWB") && has_layout(ins, "ZZWC"));
    T_EQ_INT((long long)(ours(ins, "ZZMA") + 10u * ours(ins, "ZZWB") + 100u * ours(ins, "ZZWC")), 111);
    T_EQ_INT(src.texts, 1);
    memcpy(icaos[1], sbxc_current(ins->s)->airports, sizeof icaos[1]);
    T_EQ_STR(icaos[1], icaos[0]);
    T_EQ_STR(icaos[1], "ZZMA ZZWB ZZWC");
    r = apt_rec(ins, "ZZWB");
    T_ASSERT(r != NULL && r->source == V2_SBX_FROM_LIBRARY && strcmp(r->file, "Withy") == 0 && strstr(r->wind, "200") != NULL);
    r = apt_rec(ins, "ZZWC");
    T_ASSERT(r != NULL && r->source == V2_SBX_FROM_SERVER);

    T_CASE("sweatbox airports: one that cannot be read just now: the saved session waits for it, and loses no aircraft");
    T_EQ_INT(cmd(w, ins, "close"), V2_SBX_R_OK);
    run(w, 100000); /* its layouts are out of memory */
    src.rc = -2;
    T_EQ_INT(cmd(w, ins, "resume three of them"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_now), "ZZWC")) != NULL);
    T_EQ_INT((long long)w->v->sbx->nss, 0);
    src.rc = 1;
    run(w, 6000);
    T_EQ_INT(cmd(w, ins, "resume three of them"), V2_SBX_R_OK);
    run(w, 2500);
    T_EQ_INT((long long)(ours(ins, "ZZMA") + 10u * ours(ins, "ZZWB") + 100u * ours(ins, "ZZWC")), 111);

    T_CASE("sweatbox airports: put away with the server and back, also while the data is not to be had");
    T_EQ_INT(cmd(w, ins, "un; center zzwb"), V2_SBX_R_OK);
    src.state = V2SRV_APTS_FAILED;
    restart(w);
    run(w, 8000);
    T_ASSERT(ins->online && sbxc_get(ins->s)->nsessions == 1);
    T_EQ_INT(cmd(w, ins, txt("join %u", (unsigned)w->v->sbx->ss->id)), V2_SBX_R_OK);
    run(w, 2500);
    T_ASSERT(has_layout(ins, "ZZMA") && has_layout(ins, "ZZWB") && has_layout(ins, "ZZWC"));
    T_EQ_INT((long long)(ours(ins, "ZZMA") + 10u * ours(ins, "ZZWB") + 100u * ours(ins, "ZZWC")), 111);
    r = apt_rec(ins, "ZZWC");
    T_ASSERT(r != NULL && r->source == V2_SBX_FROM_FILE); /* the session kept it whole */
    r = apt_rec(ins, "ZZWB");
    T_ASSERT(r != NULL && r->source == V2_SBX_FROM_LIBRARY);

    T_CASE("sweatbox airports: a saved session whose airports are gone or other ones by now");
    T_EQ_INT(cmd(w, ins, "close; rm airport withy"), V2_SBX_R_OK);
    run(w, 25000);
    T_EQ_INT(cmd(w, ins, "resume three of them"), V2_SBX_R_OK); /* the first airport is in it, and the session goes on without the others */
    run(w, 2500);
    T_ASSERT(has_layout(ins, "ZZMA") && !has_layout(ins, "ZZWB") && !has_layout(ins, "ZZWC"));
    T_EQ_INT((long long)sbxc_get(ins->s)->nac, 3);
    src.state = V2SRV_APTS_READY;
    T_ASSERT(until_layout(w, ins, "ZZWB", 20000)); /* aircraft are near it, and the data has it */
    r = apt_rec(ins, "ZZWB");
    T_ASSERT(r != NULL && r->source == V2_SBX_FROM_SERVER);
    T_ASSERT(w->worst_ms < TURN_MS); /* layouts of half a megabyte */
    heavy = 0;
    w_free(w);
    src_over();
}

/* So many airports, and so much memory. */
static void test_airports_limits(void)
{
    sw *w;
    ucl *ins;
    unsigned i;
    size_t one;
    src_new();
    w = a_server(65, 1);
    ins = a_client(w, CID_INS, "ZZMA_I_TWR");

    T_CASE("sweatbox airports: sixteen at the same time");
    for (i = 0; i < 16u; i++)
        T_EQ_INT(cmd(w, ins, txt("airport %s; add i l j 27 9 a320", lands[i].code)), V2_SBX_R_OK);
    run(w, 2500);
    T_EQ_INT((long long)sbxc_get(ins->s)->nairports, 16);
    for (i = 0; i < 16u; i++)
        T_ASSERT(until_layout(w, ins, lands[i].code, 5000));
    T_EQ_INT(cmd(w, ins, txt("airport %s", lands[16].code)), V2_SBX_R_ERROR);
    T_EQ_INT(cmd(w, ins, txt("add i l j %s/27 9 a320", lands[17].code)), V2_SBX_R_ERROR);
    T_EQ_INT((long long)sbxc_get(ins->s)->nac, 16);
    T_ASSERT(w->worst_ms < TURN_MS);
    T_EQ_INT(cmd(w, ins, "save sixteen"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "close; resume sixteen"), V2_SBX_R_OK);
    run(w, 5000);
    T_EQ_INT((long long)sbxc_get(ins->s)->nairports, 16);
    T_EQ_INT((long long)sbxc_get(ins->s)->nac, 16);
    T_ASSERT(w->worst_ms < TURN_MS);

    T_CASE("sweatbox airports: no memory for more: said in words, and there is when a session ends");
    T_EQ_INT(cmd(w, ins, "close"), V2_SBX_R_OK);
    run(w, 25000);
    T_ASSERT(w->v->sbx->fields == NULL);
    T_EQ_INT(cmd(w, ins, "airport zzma"), V2_SBX_R_OK);
    one = w->v->sbx->field_bytes;
    T_ASSERT(one > 10000u);
    w->v->sbx->field_max = 2u * one + one / 2u;
    T_EQ_INT(cmd(w, ins, "airport zzwb; add i l j 27 9 a320"), V2_SBX_R_OK);
    T_EQ_INT(cmd(w, ins, "airport zzwc"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, T(server_sweatbox_airport_not_full)) != NULL);
    T_EQ_INT(cmd(w, ins, "close"), V2_SBX_R_OK);
    run(w, 1500);
    T_EQ_INT(cmd(w, ins, "airport zzwd"), V2_SBX_R_OK);
    T_ASSERT(w->v->sbx->field_bytes <= w->v->sbx->field_max);
    w_free(w);
    src_over();
}

static const char spans[] =
    "{\"format\":\"openfsd scenario\",\"version\":2,\"airport\":\"ZZMA\",\"airports\":[{\"icao\":\"ZZWC\",\"run\":\"by itself\"}],\"aircraft\":["
    "{\"callsign\":\"HOME1\",\"type\":\"A320\",\"at\":{\"final\":\"27\",\"distance\":8}},"
    "{\"callsign\":\"WITH1\",\"type\":\"A320\",\"at\":{\"airport\":\"ZZWB\",\"final\":\"27\",\"distance\":8}},"
    "{\"callsign\":\"CROSS1\",\"type\":\"B738\",\"at\":{\"airport\":\"ZZWC\",\"final\":\"27\",\"distance\":9}},"
    "{\"callsign\":\"LATE1\",\"type\":\"A320\",\"after\":30,\"at\":{\"airport\":\"ZZWB\",\"final\":\"27\",\"distance\":14}}]}";

static void test_airports_scenario(void)
{
    sw *w;
    ucl *ins;
    src_new();
    w = a_server(66, 1);
    ins = a_client(w, CID_INS, "ZZMA_I_TWR");
    T_EQ_INT(put_file(w, ins, V2_SBX_F_SCENARIO, "spans", spans, sizeof spans - 1u), V2_SBX_R_OK);

    T_CASE("sweatbox airports: a scenario brings its airports");
    T_EQ_INT(cmd(w, ins, "scenario spans; un"), V2_SBX_R_OK);
    run(w, 2500);
    T_ASSERT(has_layout(ins, "ZZMA") && has_layout(ins, "ZZWB") && has_layout(ins, "ZZWC"));
    T_EQ_STR(sbxc_current(ins->s)->icao, "ZZMA");
    T_EQ_STR(sbxc_current(ins->s)->airports, "ZZMA ZZWB");
    T_EQ_INT((long long)(ours(ins, "ZZMA") + 10u * ours(ins, "ZZWB") + 100u * ours(ins, "ZZWC")), 111);
    run(w, 40000);
    T_EQ_INT((long long)ours(ins, "ZZWB"), 2);

    T_CASE("sweatbox airports: the same into a session that has some of them");
    T_EQ_INT(cmd(w, ins, "open; airport zzwb; scenario spans"), V2_SBX_R_OK);
    run(w, 2500);
    T_ASSERT(has_layout(ins, "ZZMA") && has_layout(ins, "ZZWB") && has_layout(ins, "ZZWC"));
    T_EQ_STR(sbxc_current(ins->s)->icao, "ZZWB"); /* the first one stays that */

    T_CASE("sweatbox airports: a scenario whose airports cannot be had");
    while (w->v->sbx->ss != NULL)
        T_EQ_INT(cmd(w, ins, txt("join %u; close", (unsigned)w->v->sbx->ss->id)), V2_SBX_R_OK);
    run(w, 20000);
    src.state = V2SRV_APTS_OFF;
    run(w, 2500);
    T_EQ_INT(cmd(w, ins, "scenario spans"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_off), "ZZMA")) != NULL);
    T_EQ_INT((long long)w->v->sbx->nss, 0);
    put_world(w, ins, &lands[0], "Merrow");
    T_EQ_INT(cmd(w, ins, "scenario spans"), V2_SBX_R_OK);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_off), "ZZWB")) != NULL);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_off), "ZZWC")) != NULL);
    run(w, 2500);
    T_EQ_INT((long long)sbxc_get(ins->s)->nac, 1);
    w_free(w);
    src_over();
}

static int metars(const char *station, int add)
{
    static char asked[64][5];
    static int n;
    int i, k = 0;
    if (station == NULL)
        n = 0;
    else if (add && n < 64)
        snprintf(asked[n++], sizeof asked[0], "%s", station);
    for (i = 0; station != NULL && i < n; i++)
        k += strcmp(asked[i], station) == 0;
    return k;
}

static void apt_metar(void *ctx, const char *station, fsd_metar_done done, void *ud)
{
    (void)ctx;
    (void)metars(station, 1);
    done(ud, strcmp(station, "ZZMA") == 0 ? "ZZMA 150800Z 28015KT 9999 FEW025 08/04 Q1011" : "ZZWB 150800Z 06007KT 9999 FEW025 08/04 Q1011");
}

static void test_airports_time(void)
{
    sw *w = w_new(67);
    ucl *ins, *two;
    const v2_sbx_airport *r;
    uint64_t id;
    int k, a;
    src_new();
    memset(&wx, 0, sizeof wx);
    wx.rc = 1;
    (void)metars(NULL, 0);
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w->cfg.winds = wx_winds;
    w->cfg.metar = apt_metar;
    w->cfg.apts_state = src_state;
    w->cfg.apts_index = src_index;
    w->cfg.apts_index_done = src_done;
    w->cfg.apts_text = src_text;
    w_server(w);
    ins = a_client(w, CID_INS, "ZZMA_I_TWR");
    two = a_client(w, CID_INS2, "ZZWB_I_TWR");

    T_CASE("sweatbox airports: the weather report of each one that is loaded, and no other");
    T_EQ_INT(cmd(w, ins, "airport zzma; center zzwb"), V2_SBX_R_OK);
    T_ASSERT(until_layout(w, ins, "ZZWB", 5000));
    run(w, 6000);
    T_ASSERT(metars("ZZMA", 0) == 1 && metars("ZZWB", 0) == 1 && wx.reports == 0);
    r = apt_rec(ins, "ZZMA");
    T_ASSERT(r != NULL && r->wind_from == V2_SBX_WIND_REPORT && strstr(r->wind, "280") != NULL && r->report_min >= 0);
    r = apt_rec(ins, "ZZWB");
    T_ASSERT(r != NULL && r->wind_from == V2_SBX_WIND_REPORT && strstr(r->wind, "060") != NULL && r->nwind > 0);

    T_CASE("sweatbox airports: back to before one was loaded, and on");
    T_EQ_INT(cmd(w, ins, "un"), V2_SBX_R_OK);
    run(w, 60000);
    T_EQ_INT(cmd(w, ins, "add i l j zzwc/27 9 a320"), V2_SBX_R_OK);
    run(w, 20000);
    T_ASSERT(has_layout(ins, "ZZWC") && ours(ins, "ZZWC") == 1);
    T_EQ_INT(cmd(w, ins, "back 60"), V2_SBX_R_OK);
    run(w, 3000);
    T_ASSERT(sbxc_get(ins->s)->nac == 0 && has_layout(ins, "ZZMA") && has_layout(ins, "ZZWB"));
    T_EQ_INT(cmd(w, ins, "un; add i l j zzwc/27 9 a320; add i l j zzwb/27 9 a320"), V2_SBX_R_OK);
    run(w, 3000);
    T_ASSERT(has_layout(ins, "ZZWC") && ours(ins, "ZZWC") == 1 && ours(ins, "ZZWB") == 1);

    T_CASE("sweatbox airports: who waits for one goes, and so does the session it was for");
    src.rc = 0;
    id = two->session;
    (void)sbxc_command(two->s, two->c, 0, "airport zzwh", w_ms(w));
    run(w, 2000);
    T_ASSERT(sb_client_find(w->v->sbx, id) != NULL && sb_client_find(w->v->sbx, id)->held != NULL);
    v2c_stop(two->c, w->sm.now);
    run(w, 3000);
    T_ASSERT(sb_client_find(w->v->sbx, id) == NULL);
    src.rc = 1;
    run(w, 5000);
    T_EQ_INT((long long)w->v->sbx->nss, 1);
    src.rc = 0;
    (void)sbxc_command(ins->s, ins->c, 0, "add i l j zzwi/27 9 a320", w_ms(w));
    run(w, 2000);
    T_ASSERT(sb_client_find(w->v->sbx, ins->session)->wait_apt[0] != '\0');
    sb_sess_close(w->v->sbx, w->v->sbx->ss, NULL);
    run(w, 3000);
    T_ASSERT(sb_client_find(w->v->sbx, ins->session)->wait_apt[0] == '\0' && !sb_client_find(w->v->sbx, ins->session)->job);
    src.rc = 1;

    T_CASE("sweatbox airports: with nobody there, nobody asks for anything, and it goes on when somebody is back");
    T_EQ_INT(cmd(w, ins, "airport zzma; un; add i l j -090 20 6000 a320"), V2_SBX_R_OK);
    run(w, 1500);
    T_EQ_INT(cmd_ac(w, ins, sbxc_get(ins->s)->ac[0].session, "fp a320 60 zzma dct zzwb"), V2_SBX_R_OK);
    T_ASSERT(sb_apt_due_in(w->v->sbx, w->v->now_ms) >= 0 && sb_apt_due_in(w->v->sbx, w->v->now_ms) <= 5000);
    k = src.texts;
    v2c_stop(ins->c, w->sm.now);
    run(w, SB_IDLE_PAUSE_MS + 20000);
    T_EQ_INT(sb_apt_due_in(w->v->sbx, w->v->now_ms), -1);
    a = src.asked;
    run(w, 60000);
    T_ASSERT(src.asked == a && src.texts <= k + 1);
    T_EQ_INT((long long)w->v->sbx->nss, 1);
    w_free(w);
    src_over();
}

static void test_airports_search(void)
{
    sw *w;
    ucl *ins;
    const v2_sbx_found *f;
    const char *text = NULL;
    unsigned k;
    src_new();
    w = a_server(68, 1);
    ins = a_client(w, CID_INS, "ZZMA_I_TWR");
    put_world(w, ins, &lands[1], "Withy Bank");

    T_CASE("sweatbox airports: a search by code or name, the library's first");
    sbxc_find(ins->s, 0, "withy");
    run(w, 1500);
    f = sbxc_found(ins->s, 0, &text);
    T_ASSERT(f != NULL && f->nhit == 3 && !f->coming && strcmp(text, "withy") == 0);
    if (f != NULL && f->nhit == 3) {
        T_ASSERT(f->hit[0].library && strcmp(f->hit[0].icao, "ZZWB") == 0 && f->hit[0].lon_e7 / 10000000 == 89);
        T_ASSERT(!f->hit[1].library && !f->hit[2].library);
    }
    sbxc_find(ins->s, 1, "@5.05,87.95");
    sbxc_find(ins->s, 0, "zz");
    run(w, 1500);
    f = sbxc_found(ins->s, 1, &text);
    T_ASSERT(f != NULL && f->nhit == 1 && strcmp(f->hit[0].icao, "ZZMA") == 0); /* the others are 60 miles away */
    f = sbxc_found(ins->s, 0, &text);
    T_ASSERT(f != NULL && f->nhit == LANDS && f->nhit <= V2_SBX_FOUND_MAX);
    sbxc_find(ins->s, 1, "@nonsense");
    run(w, 1500);
    f = sbxc_found(ins->s, 1, &text);
    T_ASSERT(f != NULL && f->nhit == 0);

    T_CASE("sweatbox airports: a heliport has no layout, and that is said in words");
    k = (unsigned)src.texts;
    T_EQ_INT(cmd(w, ins, "airport zzhp"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_runway), "ZZHP")) != NULL);
    T_EQ_INT((long long)src.texts, k);

    T_CASE("sweatbox airports: the list is not out for longer than somebody searches, while there is no session");
    T_EQ_INT(src.out, 1);
    run(w, 70000);
    T_EQ_INT(src.out, 0);

    T_CASE("sweatbox airports: while it is on its way, the library's, and the rest later");
    src.index_rc = 0;
    sbxc_find(ins->s, 0, "withy b");
    run(w, 800);
    f = sbxc_found(ins->s, 0, &text);
    T_ASSERT(f != NULL && f->nhit == 1 && f->coming && f->hit[0].library);
    sbxc_find(ins->s, 0, "withy c");
    run(w, 800);
    f = sbxc_found(ins->s, 0, &text);
    T_ASSERT(f != NULL && f->nhit == 0 && f->coming);
    src.index_rc = 1;
    run(w, 5000);
    f = sbxc_found(ins->s, 0, &text);
    T_ASSERT(f != NULL && f->nhit == 1 && !f->coming);

    T_CASE("sweatbox airports: a program that asks too often is refused, and the server goes on");
    for (k = 0; k < 60; k++)
        (void)sbxc_command(ins->s, ins->c, 0, "find zz", w_ms(w));
    run(w, 3000);
    T_ASSERT(heard(ins, V2_SBX_R_ERROR, "") == 0);
    {
        const sbxc_line *l[SBXC_LINES];
        size_t n = sbxc_lines(ins->s, 0, l, SBXC_LINES), i;
        int no = 0;
        for (i = 0; i < n; i++)
            no += l[i]->kind == V2_SBX_R_ERROR && strcmp(l[i]->text, T(server_sweatbox_queue_full)) == 0;
        T_ASSERT(no > 20);
    }
    run(w, 5000);
    T_EQ_INT(cmd(w, ins, "airport zzma; airports"), V2_SBX_R_OK);
    w_free(w);
    src_over();
}

/* Files of TWRTrainer do not have to say which airport they are. */
/* A saved session names a layout of the source by the digest of the file made of it: the same rows make the same bytes, each time. */
static void test_airports_same_bytes(void)
{
    buf made[2];
    int i;
    T_CASE("sweatbox airports: the same rows make the same file");
    for (i = 0; i < 2; i++) {
        size_t n;
        char *rows = rows_at(&lands[0], &n);
        aptdat_airport in;
        aptdat_options o;
        sbx_apt a;
        aptdat_options_init(&o);
        o.source = "X-Plane Scenery Gateway";
        o.license = "GPL 2.0";
        T_EQ_INT(aptdat_parse(slice_make(rows, n), &in), 0);
        T_EQ_INT(aptdat_convert(&in, &o, &a, NULL), 0);
        buf_init(&made[i], V2_SBX_FILE_MAX);
        T_EQ_INT(sbx_airport_write(&a, &made[i]), 0);
        sbx_apt_free(&a);
        aptdat_free(&in);
        free(rows);
    }
    T_ASSERT(made[0].len > 1000 && made[0].len == made[1].len && memcmp(made[0].p, made[1].p, made[0].len) == 0);
    buf_free(&made[0]);
    buf_free(&made[1]);
}

/* What the server knows of the data is not from a while ago. */
static void test_airports_fresh(void)
{
    sw *w;
    ucl *ins;
    src_new();
    aptdat_index_free(src.x);
    src.x = list_of(2);
    src.state = V2SRV_APTS_OFF;
    w = a_server(70, 1);
    ins = w_client(w, CID_INS, "ZZMA_I_TWR", V2_ROLE_ATC, 8, 1); /* a program of before airports were many */

    T_CASE("sweatbox airports: the data came while nobody looked, and the first who asks gets one by its name");
    run(w, 3000);
    T_EQ_INT(cmd(w, ins, "airport Merrow Field"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_off), "Merrow Field")) != NULL);
    src.state = V2SRV_APTS_READY;
    run(w, 3000);
    T_EQ_INT(cmd(w, ins, "airport Merrow Field"), V2_SBX_R_OK);
    run(w, 1500);
    T_ASSERT(sbxc_current(ins->s) != NULL && strcmp(sbxc_current(ins->s)->icao, "ZZMA") == 0);

    T_CASE("sweatbox airports: newer data while a session goes on: its airports are known at once");
    T_EQ_INT(cmd(w, ins, "airport zzwc"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_known), "zzwc")) != NULL);
    src.old = src.x;
    src.x = list_of(LANDS);
    run(w, 6000);
    T_EQ_INT(cmd(w, ins, "airport zzwc"), V2_SBX_R_OK);
    T_EQ_INT(src.out, 1);
    w_free(w);
    src_over();
}

static void test_airports_nameless(void)
{
    static const char bare[] = "field elevation=10\n[RUNWAY 09/27]\n5 88\n5 88.03\n[PARKING P]\n5.001 88.001\n";
    sw *w = a_server(69, 0);
    ucl *ins = a_client(w, CID_INS, "ZZMA_I_TWR");
    const sbxc_view *v = sbxc_get(ins->s);
    T_CASE("sweatbox airports: a session at an airport without a code");
    T_EQ_INT(put_file(w, ins, V2_SBX_F_AIRPORT, "bare", bare, sizeof bare - 1u), V2_SBX_R_OK);
    put_world(w, ins, &lands[1], "Withy");
    T_EQ_INT(cmd(w, ins, "airport bare; add i l j 27 9 a320"), V2_SBX_R_OK);
    run(w, 2500);
    T_ASSERT(v->nairports == 1 && v->airports[0].r.primary && v->airports[0].file != NULL && v->airport != NULL);
    T_ASSERT(v->nac == 1 && v->source.state == V2_SBX_SOURCE_NONE);
    T_EQ_INT(cmd(w, ins, "airport zzwb; add i l j 27 9 a320; center zzwb; stands; airports"), V2_SBX_R_OK); /* and another one beside it */
    run(w, 2500);
    T_ASSERT(v->nairports == 2 && has_layout(ins, "ZZWB") && ours(ins, "ZZWB") == 1);
    T_EQ_INT(cmd(w, ins, "airport withy; airport bare; stands"), V2_SBX_R_OK); /* back to the first one: it has not changed */
    T_ASSERT(strstr(ans, "Free: P") != NULL);
    T_EQ_INT(cmd(w, ins, "delall; close; airport withy; add i l j 27 9 a320; airport bare"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, T(sweatbox_load_no_code)) != NULL); /* only the first one may have none */
    w_free(w);

    T_CASE("sweatbox airports: a server without airport data has what is in its library");
    w = a_server(70, 0);
    ins = a_client(w, CID_INS, "ZZMA_I_TWR");
    T_EQ_INT(cmd(w, ins, "airport zzma"), V2_SBX_R_ERROR);
    T_ASSERT(strstr(ans, txt(T(server_sweatbox_airport_not_here), "ZZMA")) != NULL);
    put_world(w, ins, &lands[0], "Merrow");
    put_world(w, ins, &lands[1], "Withy");
    T_EQ_INT(cmd(w, ins, "airport merrow; un; add i l j -090 8 6000 a320"), V2_SBX_R_OK);
    run(w, 1500);
    T_EQ_INT(cmd_ac(w, ins, sbxc_get(ins->s)->ac[0].session, "fp a320 60 zzma dct zzwb"), V2_SBX_R_OK);
    T_EQ_INT(cmd_ac(w, ins, sbxc_get(ins->s)->ac[0].session, "fh 090"), V2_SBX_R_OK);
    run(w, 20000);
    T_ASSERT(sbxc_airport_of(ins->s, "ZZWB") == NULL); /* 50 miles: a worker has looked where it is, and that is all */
    T_ASSERT(until_layout(w, ins, "ZZWB", 400000));
    T_EQ_STR(apt_rec(ins, "ZZWB")->file, "Withy");
    T_EQ_INT(cmd(w, ins, "add i l j zzwc/27 9 a320"), V2_SBX_R_ERROR);
    w_free(w);
}

void suite_sbx_server(void)
{
    test_virtual();
    test_session();
    test_told_way();
    test_planned_push();
    test_text();
    test_operators();
    test_languages();
    test_files();
    test_restart();
    test_desk();
    test_kept();
    test_refused();
    test_freqs();
    test_table();
    test_busy();
    test_hostile();
    test_library();
    test_weather();
}

/* ---- nobody on the server (cfg.rest) ---- */

/* Hours of a server that sleeps, in no time: from one of its wakeups to the
 * next, and while it is awake in steps, for the workers' answers. */
static void doze(sw *w, uint64_t ms)
{
    uint64_t end = w->sm.now + ms * 1000u;
    while (w->sm.now < end) {
        uint64_t next = w->sm.now + 50000u;
        turn(w);
        if (v2srv_resting(w->v) && w->v->rest_until_us > w->sm.now)
            next = w->v->rest_until_us + 1u;
        (void)sim_run(&w->sm, next < end ? next : end, NULL, NULL);
    }
    turn(w);
}

/* The client logs off, and nothing of it is left to be polled. */
static void leaves(sw *w, ucl *t)
{
    v2c_stop(t->c, w->sm.now);
    run(w, 500);
    t->n->ep = NULL;
    v2c_free(t->c);
    sbxc_free(t->s);
    t->c = NULL;
    t->s = NULL;
}

static uint32_t elapsed(const sb_sess *ss)
{
    sbx_sim_state st;
    sbx_sim_get_state(ss->sim, &st);
    return st.elapsed_ms;
}

static int paused(const sb_sess *ss)
{
    sbx_sim_state st;
    sbx_sim_get_state(ss->sim, &st);
    return st.paused != 0;
}

static size_t running(sw *w)
{
    v2srv_sweatbox_stats st;
    v2srv_get_sweatbox(w->v, 0, &st);
    return st.running;
}

static void test_rest_stands(void)
{
    sw *w = w_new(31);
    ucl *ins, *obs;
    const sbx_ac *ac;
    const v2_motion *m;
    sb_sess *ss;
    sbx_pt at;
    uint32_t was, away;
    uint64_t n;
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w->cfg.rest = 1;
    w_server(w);
    ins = w_client(w, CID_INS, "EIDW_I1", V2_ROLE_ATC, 8, 1);
    run(w, 500);
    morning(w, ins);
    T_EQ_INT(cmd(w, ins, "open flies; airport EIDW Dublin; add i l j 28l 8"), V2_SBX_R_OK);
    run(w, 5000);
    ss = w->v->sbx->ss != NULL ? w->v->sbx->ss->next : NULL;
    T_ASSERT(ss != NULL && !paused(ss) && elapsed(ss) >= 4000);
    if (ss == NULL) {
        w_free(w);
        return;
    }
    T_EQ_INT((long long)running(w), 1); /* the other one is a scenario that nobody let go on */

    T_CASE("sweatbox rest: with nobody on the server the time of a session stands still, and it is not paused");
    leaves(w, ins);
    was = elapsed(ss);
    ac = sbx_sim_at(ss->sim, 0);
    T_ASSERT(ac != NULL && ss->npl == 1);
    at = ac->pos;
    doze(w, 10000);
    T_EQ_INT(v2srv_resting(w->v), 1);
    n = w->v->ntick;
    m = world_latest(w->v->wd, ss->pl[0]->s->slot);
    T_ASSERT(m != NULL && m->kind == V2_MODEL_STATIC && (m->flags & V2_MF_PAUSED) != 0); /* told as standing still */
    doze(w, 1800000);
    T_EQ_INT(w->v->ntick, n);
    T_EQ_INT(elapsed(ss), was);
    T_EQ_INT(paused(ss), 0);
    T_EQ_INT(ss->idle_paused, 0);
    T_EQ_INT((long long)running(w), 0);

    T_CASE("sweatbox rest: it goes on by itself when somebody comes, from where it was");
    obs = w_client(w, CID_STU, "EIDW_S1", V2_ROLE_ATC, 5, 0); /* no operator: somebody is enough */
    T_EQ_INT(obs->online, 1);
    away = elapsed(ss);
    T_ASSERT(away >= was && away - was < 3000);
    ac = sbx_sim_at(ss->sim, 0);
    T_ASSERT(ac != NULL && sbx_dist_nm(ac->pos, at) < 0.3); /* not half an hour further */
    run(w, 10000);
    T_ASSERT(elapsed(ss) - away >= 9000 && elapsed(ss) - away <= 11000);
    T_EQ_INT((long long)running(w), 1);
    T_EQ_INT(w->v->sbx->st.late_ms, 0);
    T_EQ_INT(w->v->st.ticks_skipped, 0);
    m = world_latest(w->v->wd, ss->pl[0]->s->slot);
    T_ASSERT(m != NULL && m->kind != V2_MODEL_STATIC);

    T_CASE("sweatbox rest: two minutes without an operator are those with others on the server");
    leaves(w, obs); /* was there for some 12 s */
    doze(w, 600000);
    T_EQ_INT(paused(ss), 0);
    obs = w_client(w, CID_STU, "EIDW_S1", V2_ROLE_ATC, 5, 0);
    run(w, 90000);
    T_EQ_INT(paused(ss), 0);
    run(w, 25000);
    T_EQ_INT(paused(ss), 1);
    T_EQ_INT(ss->idle_paused, 1);

    T_CASE("sweatbox rest: its operator is told so then, and only then");
    ins = w_client(w, CID_INS, "EIDW_I2", V2_ROLE_ATC, 8, 1);
    run(w, 500);
    T_EQ_INT(cmd(w, ins, "join flies"), V2_SBX_R_OK);
    run(w, 3000);
    T_ASSERT(heard(ins, V2_SBX_R_NOTICE, T(server_sweatbox_notice_paused_alone)));
    T_EQ_INT(cmd(w, ins, "un"), V2_SBX_R_OK);
    leaves(w, obs);
    leaves(w, ins);
    doze(w, 1200000);
    ins = w_client(w, CID_INS, "EIDW_I3", V2_ROLE_ATC, 8, 1);
    run(w, 500);
    was = elapsed(ss);
    T_EQ_INT(cmd(w, ins, "join flies"), V2_SBX_R_OK);
    run(w, 5000);
    T_ASSERT(!heard(ins, V2_SBX_R_NOTICE, T(server_sweatbox_notice_paused_alone)));
    T_ASSERT(!paused(ss) && elapsed(ss) - was >= 4000);

    T_CASE("sweatbox rest: one that its operator paused stays so");
    T_EQ_INT(cmd(w, ins, "p"), V2_SBX_R_OK);
    leaves(w, ins);
    doze(w, 600000);
    ins = w_client(w, CID_INS, "EIDW_I4", V2_ROLE_ATC, 8, 1);
    run(w, 5000);
    T_EQ_INT(paused(ss), 1);
    T_EQ_INT(ss->idle_paused, 0);
    w_free(w);
}

static void test_rest_saves(void)
{
    sw *w = w_new(32);
    ucl *ins;
    const sb_file *f;
    sb_sess *ss;
    uint32_t used, was;
    uint64_t n;
    int i;
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w->cfg.rest = 1;
    w_server(w);
    ins = w_client(w, CID_INS, "EIDW_I1", V2_ROLE_ATC, 8, 1);
    run(w, 500);
    morning(w, ins);
    T_EQ_INT(cmd(w, ins, "close; open early; airport EIDW Dublin; add i l j 28l 8"), V2_SBX_R_OK);

    T_CASE("sweatbox rest: a session that nobody comes back to is saved and closed after an hour, in the sleep");
    leaves(w, ins);
    used = w->v->sbx->ss->used_ms;
    doze(w, 3590000);
    T_EQ_INT((long long)w->v->sbx->nss, 1);
    n = w->v->ntick;
    doze(w, 15000);
    T_EQ_INT((long long)w->v->sbx->nss, 0);
    T_ASSERT(v2_time_diff(w->v->now_ms, used) >= 3600000);
    f = sb_lib_find(w->v->sbx, V2_SBX_F_SAVED, "early autosave", 0);
    T_ASSERT(f != NULL && f->cid == CID_INS && f->aircraft == 1);
    T_ASSERT(w->v->ntick - n < 200);
    T_EQ_INT(v2srv_resting(w->v), 1);

    T_CASE("sweatbox rest: a save that fails is tried again, asleep between the tries");
    ins = w_client(w, CID_INS, "EIDW_I2", V2_ROLE_ATC, 8, 1);
    run(w, 500);
    T_EQ_INT(cmd(w, ins, "open late; airport EIDW Dublin; add i l j 28l 8"), V2_SBX_R_OK);
    leaves(w, ins);
    i = (int)w->v->cfg.sweatbox_lib_mb;
    w->v->cfg.sweatbox_lib_mb = 0;
    doze(w, 3610000);
    ss = w->v->sbx->ss;
    T_ASSERT(ss != NULL && ss->save_tries == 1);
    n = w->v->ntick;
    doze(w, 580000);
    T_ASSERT(ss != NULL && ss->save_tries == 1);
    T_EQ_INT(w->v->ntick, n);
    doze(w, 30000);
    T_ASSERT(ss != NULL && ss->save_tries == 2);
    doze(w, 1100000);
    T_ASSERT(ss != NULL && ss->save_tries == 2);
    w->v->cfg.sweatbox_lib_mb = (unsigned)i;
    doze(w, 120000);
    T_EQ_INT((long long)w->v->sbx->nss, 0);
    T_ASSERT(sb_lib_find(w->v->sbx, V2_SBX_F_SAVED, "late autosave", 0) != NULL);

    T_CASE("sweatbox rest: one that cannot be saved in two months is there as it was");
    ins = w_client(w, CID_INS, "EIDW_I3", V2_ROLE_ATC, 8, 1);
    run(w, 500);
    T_EQ_INT(cmd(w, ins, "open always; airport EIDW Dublin; add i l j 28l 8"), V2_SBX_R_OK);
    run(w, 3000);
    leaves(w, ins);
    w->v->cfg.sweatbox_lib_mb = 0;
    ss = w->v->sbx->ss;
    T_ASSERT(ss != NULL);
    was = elapsed(ss);
    n = w->v->ntick;
    doze(w, 60ull * 24u * 3600000u);
    T_ASSERT(w->v->sbx->ss == ss && w->v->sbx->nss == 1);
    T_EQ_INT(elapsed(ss), was);
    T_EQ_INT(paused(ss), 0);
    T_ASSERT(w->v->ntick - n < 60u * 24u * 200u);
    ins = w_client(w, CID_INS, "EIDW_I4", V2_ROLE_ATC, 8, 1);
    run(w, 500);
    T_EQ_INT(cmd(w, ins, "join always"), V2_SBX_R_OK);
    run(w, 5000);
    T_ASSERT(heard(ins, V2_SBX_R_NOTICE, T(server_sweatbox_notice_unsaved_alone)));
    T_ASSERT(!heard(ins, V2_SBX_R_NOTICE, T(server_sweatbox_notice_paused_alone)));
    T_ASSERT(!paused(ss) && elapsed(ss) - was >= 4000);
    T_EQ_INT(w->v->sbx->st.late_ms, 0);
    run(w, 200000); /* its operator is here: nothing of that time counts any more */
    T_EQ_INT(paused(ss), 0);
    w_free(w);
}

static void test_rest_busy(void)
{
    sw *w = w_new(33);
    tclient c;
    uint64_t n;
    T_CASE("sweatbox rest: a plaintext client is somebody");
    w->cfg.sweatbox = V2SRV_SBX_ON;
    w->cfg.rest = 1;
    w_server(w);
    run(w, 10000);
    T_EQ_INT(v2srv_resting(w->v), 1);
    login_pilot(&w->e, &c, "EIN1", CID_STU, 101);
    run(w, 1000);
    T_EQ_INT(v2srv_resting(w->v), 0);
    n = w->v->ntick;
    run(w, 10000);
    T_ASSERT(w->v->ntick - n >= 298);
    tc_close(&c);
    {
        long long until = loop_now_ms() + PATIENCE_MS;
        while (fsd_connections(w->e.srv) > 0 && loop_now_ms() < until)
            run(w, 50);
    }
    run(w, 5000);
    T_EQ_INT(v2srv_resting(w->v), 1);
    w_free(w);
}

/* With several airports, from the server's data: nothing of it wakes a server with nobody on it, and nothing is kept for nobody. */
static void test_rest_airports(void)
{
    sw *w;
    ucl *ins;
    sb_sess *ss;
    uint64_t n;
    int asked, texts;
    src_new();
    w = a_server(68, 2);
    run(w, 5000);
    T_CASE("sweatbox rest: a server with airports to give, and nobody there");
    T_EQ_INT(v2srv_resting(w->v), 1);
    asked = src.asked;
    n = w->v->ntick;
    doze(w, 1200000); /* and half an hour below: within the hour after which old flight plans go */
    T_ASSERT(src.asked == asked && w->v->ntick == n && src.out == 0);

    T_CASE("sweatbox rest: a session at two airports, with an aircraft on its way to a third");
    ins = a_client(w, CID_INS, "ZZMA_I_TWR");
    T_EQ_INT(cmd(w, ins, "airport zzma; add i l j 27 9 a320; airport zzwb; add i l j 27 9 b738"), V2_SBX_R_OK);
    run(w, 3000);
    ss = w->v->sbx->ss;
    T_ASSERT(ss != NULL && src.out == 1);
    leaves(w, ins);
    run(w, 1000); /* the server has noticed */
    T_EQ_INT(src.out, 0);
    T_ASSERT(w->v->sbx->fetches == NULL);
    doze(w, 9000);
    T_EQ_INT(v2srv_resting(w->v), 1);
    asked = src.asked;
    texts = src.texts;
    n = w->v->ntick;
    doze(w, 1800000);
    T_EQ_INT((long long)(w->v->ntick - n), 0);
    T_ASSERT(src.asked == asked && src.texts == texts && src.out == 0);

    T_CASE("sweatbox rest: and it all goes on when somebody comes");
    ins = a_client(w, CID_INS, "ZZMA_I_GND");
    T_EQ_INT(cmd(w, ins, "join 1; airport zzwc; add i l j 27 9 a319"), V2_SBX_R_OK);
    run(w, 3000);
    T_ASSERT(has_layout(ins, "ZZMA") && has_layout(ins, "ZZWB") && has_layout(ins, "ZZWC"));
    T_EQ_INT((long long)(ours(ins, "ZZMA") + 10u * ours(ins, "ZZWB") + 100u * ours(ins, "ZZWC")), 111);
    w_free(w);
    src_over();
}

void suite_sbx_rest(void)
{
    test_rest_stands();
    test_rest_saves();
    test_rest_busy();
    test_rest_airports();
}

void suite_sbx_airports(void)
{
    test_airports_come();
    test_airports_from();
    test_airports_state();
    test_airports_kept();
    test_airports_limits();
    test_airports_scenario();
    test_airports_time();
    test_airports_search();
    test_airports_same_bytes();
    test_airports_fresh();
    test_airports_nameless();
}

/* These wait for the clock most of their time: beside the others they cost none (Makefile, SUITES_SLOW). */
void suite_sbx_chat(void) { test_chat(); }

void suite_sbx_crowd(void)
{
    test_autosave();
    test_dense();
}

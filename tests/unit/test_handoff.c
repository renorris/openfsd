/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A handoff (src/handoff): what the two servers say, their files, and two
 * real servers in one process with clients on real sockets, which should not
 * notice much. Crashes of real processes: tests/handoff/drill.py.
 * HANDOFF_TEST=name runs one case. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "client/client.h"
#include "core/atomic.h"
#include "core/log.h"
#include "crypto/crypto.h"
#include "db/db.h"
#include "handoff/handoff.h"
#include "handoff/wire.h"
#include "harness.h"
#include "net/fs.h"
#include "net/loop.h"
#include "net/workers.h"
#include "suites.h"
#include "text/server.h"
#include "transport/driver.h"
#include "v2srv/v2srv.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */

#ifdef _WIN32
#include <direct.h>
#define rmdir _rmdir
#else
#include <unistd.h>
#endif

#define DIR "build/handoff-test"

/* ---- what they say ---- */

static void test_wire(void)
{
    uint8_t hello[HO_HELLO_LEN], raw[200];
    ho_msg m, r;
    buf b;
    size_t i, k;
    T_CASE("handoff: messages");
    ho_hello(hello);
    T_EQ_INT(ho_is_hello(hello, sizeof hello), HO_VERSION);
    T_EQ_INT(ho_is_hello(hello, sizeof hello - 1u), 0);
    hello[3] ^= 1u;
    T_EQ_INT(ho_is_hello(hello, sizeof hello), 0);

    memset(&m, 0, sizeof m);
    m.type = HO_ASK;
    m.want = HO_RESUME;
    memset(m.id, 0xa5, sizeof m.id);
    m.schema = 8;
    m.serial = 0xfedcba98u;
    m.as = slice_cstr("203.0.113.7:6810");
    m.at = slice_cstr("[2001:db8::1]:6811");
    buf_init(&b, TP_MAX_MESSAGE);
    T_EQ_INT(ho_encode(&b, &m), 0);
    T_EQ_INT(ho_decode((const uint8_t *)b.p, b.len, &r), 0);
    T_ASSERT(r.type == HO_ASK && r.want == HO_RESUME && memcmp(r.id, m.id, sizeof r.id) == 0);
    T_ASSERT(r.schema == 8 && r.serial == m.serial && slice_eq(r.as, m.as) && slice_eq(r.at, m.at));
    for (i = 0; i < b.len; i++) /* cut short anywhere */
        T_EQ_INT(ho_decode((const uint8_t *)b.p, i, &r), -1);
    buf_putc(&b, 'x'); /* a later version says more */
    T_EQ_INT(ho_decode((const uint8_t *)b.p, b.len, &r), 0);
    T_ASSERT(slice_eq(r.at, m.at));

    memset(&m, 0, sizeof m);
    m.type = HO_PAGES;
    m.block = 70000;
    m.data = slice_cstr("abc");
    buf_reset(&b);
    T_EQ_INT(ho_encode(&b, &m), 0);
    T_EQ_INT(ho_decode((const uint8_t *)b.p, b.len, &r), 0);
    T_ASSERT(r.block == 70000 && slice_eq_cstr(r.data, "abc"));
    m.type = HO_LAST;
    m.size = 0x123456789abcull;
    buf_reset(&b);
    T_EQ_INT(ho_encode(&b, &m), 0);
    T_EQ_INT(ho_decode((const uint8_t *)b.p, b.len, &r), 0);
    T_ASSERT(r.size == m.size);
    buf_free(&b);

    for (i = 0; i < 20000; i++) { /* whatever comes: no more than an error */
        (void)crypto_random(raw, sizeof raw);
        raw[0] = (uint8_t)(raw[0] % 28u);
        k = raw[1] % sizeof raw;
        if (ho_decode(raw, k, &r) == 0)
            T_ASSERT(r.data.n <= k && r.as.n <= k && r.at.n <= k);
    }
}

static void test_addr(void)
{
    static const char *const good[] = {"203.0.113.7:6810", "[2001:db8::1]:6811", "127.0.0.1:1"};
    static const char *const bad[] = {"", ":", "203.0.113.7", "203.0.113.7:", "203.0.113.7:0", "203.0.113.7:65536",
                                      "fsd.example.org:6810", "2001:db8::1:6810", "[2001:db8::1]", "[]:6810",
                                      "203.0.113.7:68x"};
    static const char *const nowhere[] = {"0.0.0.0:6810", "[::]:6810", "127.0.0.1:1,0.0.0.0:1", "127.0.0.1:1,",
                                          ",127.0.0.1:1", "127.0.0.1:1,127.0.0.2:1", "[::1]:1,[::2]:1",
                                          "127.0.0.1:1,[::1]:1,[::2]:1", ""};
    char t[HO_ADDR_MAX];
    uint8_t pub[32];
    char all[HO_PLACES_MAX];
    ho_places two;
    tp_addr a, here;
    v2_msg m;
    buf b;
    size_t i;
    T_CASE("handoff: addresses, and the list for clients");
    for (i = 0; i < sizeof good / sizeof good[0]; i++) {
        T_EQ_INT(ho_addr_parse(slice_cstr(good[i]), &a), 0);
        ho_addr_text(&a, t);
        T_EQ_STR(t, good[i]);
        T_ASSERT(handoff_address_ok(good[i]));
    }
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++)
        T_EQ_INT(ho_addr_parse(slice_cstr(bad[i]), &a), -1);
    for (i = 0; i < sizeof nowhere / sizeof nowhere[0]; i++)
        T_ASSERT(!handoff_address_ok(nowhere[i]));
    T_EQ_INT(ho_places_parse(slice_cstr("[2001:db8::1]:6811,127.0.0.1:1"), &two), 0);
    ho_places_text(&two, all);
    T_EQ_STR(all, "[2001:db8::1]:6811,127.0.0.1:1");
    memset(pub, 7, sizeof pub);
    T_EQ_INT(ho_addr_parse(slice_cstr(good[0]), &here), 0);
    buf_init(&b, V2_MSG_MAX);
    T_EQ_INT(ho_edge_list(&b, 77, 3, pub, &here, &two), 0);
    T_EQ_INT(v2_msg_decode(buf_slice(&b), &m), V2_MSG_OK);
    T_EQ_INT(m.type, V2_MSG_EDGE_LIST);
    T_ASSERT(m.u.edge_list.serial == 77 && m.u.edge_list.count == 3);
    T_ASSERT(slice_eq_cstr(m.u.edge_list.e[0].host, "[2001-db8--1]") && m.u.edge_list.e[0].port == 6811);
    T_ASSERT(slice_eq_cstr(m.u.edge_list.e[1].host, "127.0.0.1") && m.u.edge_list.e[1].port == 1);
    T_ASSERT(((m.u.edge_list.e[0].flags | m.u.edge_list.e[1].flags) & V2_EDGE_DRAINING) == 0);
    T_ASSERT(slice_eq_cstr(m.u.edge_list.e[2].host, "203.0.113.7") && m.u.edge_list.e[2].port == 6810);
    T_ASSERT((m.u.edge_list.e[2].flags & V2_EDGE_DRAINING) != 0);
    T_ASSERT(m.u.edge_list.e[0].key.n == 32 && memcmp(m.u.edge_list.e[2].key.p, pub, 32) == 0);
    buf_free(&b);
}

/* ---- their files ---- */

static void put_file(const char *path, const char *text, size_t n)
{
    FILE *f = fopen(path, "wb");
    T_ASSERT(f != NULL);
    if (f != NULL) {
        T_EQ_INT((long long)fwrite(text, 1, n, f), (long long)n);
        T_EQ_INT(fclose(f), 0);
    }
}

static void test_state(void)
{
    static ho_state st, r;
    static const char db[] = DIR "/state.db";
    buf b;
    size_t i;
    T_CASE("handoff: the file that says whose the database is");
    ho_state_remove(db);
    T_EQ_INT(ho_state_read(db, &r), 0);
    T_EQ_INT(r.state, HO_ST_NONE);
    memset(&st, 0, sizeof st);
    T_EQ_INT(ho_state_write(db, &st), -1); /* NONE is no file */
    st.state = HO_ST_MOVED;
    for (i = 0; i < sizeof st.id; i++)
        st.id[i] = (uint8_t)(i * 17u);
    snprintf(st.peer, sizeof st.peer, "203.0.113.7:6810");
    snprintf(st.killed, sizeof st.killed, "1000000000001:1800000000,2:3");
    snprintf(st.before, sizeof st.before, "old.example.org:6810");
    st.serial = 4000000000u;
    T_EQ_INT(ho_state_write(db, &st), 0);
    T_EQ_INT(ho_state_read(db, &r), 0);
    T_ASSERT(memcmp(&st, &r, sizeof st) == 0);
    T_EQ_INT(handoff_check(db), 1);
    st.state = HO_ST_TAKEN;
    memset(st.killed, 0, sizeof st.killed);
    memset(st.before, 0, sizeof st.before);
    T_EQ_INT(ho_state_write(db, &st), 0);
    T_EQ_INT(ho_state_read(db, &r), 0);
    T_ASSERT(memcmp(&st, &r, sizeof st) == 0);
    T_EQ_INT(handoff_check(db), 0);
    /* Half a file, or another one, says nothing: nobody serves from that. */
    buf_init(&b, 4096);
    T_EQ_INT(ho_state_format(&b, &st), 0);
    for (i = 0; i < b.len - 1u; i++)
        T_EQ_INT(ho_state_parse(slice_make(b.p, i), &r), -1);
    log_set_level(LOG_ERROR + 1);
    put_file(DIR "/state.db.handoff", b.p, b.len / 2u);
    T_EQ_INT(ho_state_read(db, &r), -1);
    T_EQ_INT(handoff_check(db), -1);
    put_file(DIR "/state.db.handoff", "", 0);
    T_EQ_INT(handoff_check(db), -1);
    /* A copy that may never count is not to be served from either. */
    st.state = HO_ST_PENDING;
    T_EQ_INT(ho_state_write(db, &st), 0);
    T_EQ_INT(handoff_check(db), -1);
    log_set_level(LOG_WARN);
    T_EQ_INT(ho_state_remove(db), 0);
    T_EQ_INT(ho_state_remove(db), 0);
    T_EQ_INT(handoff_check(db), 0);
    buf_free(&b);
}

typedef struct {
    char *p;
    size_t cap, sent;
    int calls;
} patch;

static int on_pages(void *ctx, uint32_t block, const uint8_t *p, size_t n)
{
    patch *x = ctx;
    size_t at = (size_t)block * HO_BLOCK;
    T_ASSERT(n > 0 && n <= HO_RUN * HO_BLOCK && at + n <= x->cap);
    if (at + n > x->cap)
        return -1;
    memcpy(x->p + at, p, n);
    x->sent += n;
    x->calls++;
    return 0;
}

/* before + the pages that differ = now. */
static void check_diff(const char *a, size_t na, const char *b, size_t nb, size_t at_most)
{
    FILE *fa, *fb;
    patch x;
    uint8_t h[32], h2[32];
    uint64_t n = 0;
    put_file(DIR "/before", a, na);
    put_file(DIR "/now", b, nb);
    memset(&x, 0, sizeof x);
    x.cap = nb;
    x.p = calloc(1, nb + 1u);
    memcpy(x.p, a, na < nb ? na : nb);
    fa = fopen(DIR "/before", "rb");
    fb = fopen(DIR "/now", "rb");
    T_ASSERT(fa != NULL && fb != NULL);
    T_EQ_INT(ho_pages_diff(fa, fb, on_pages, &x, &n, h), 0);
    T_EQ_INT((long long)n, (long long)nb);
    T_ASSERT(memcmp(x.p, b, nb) == 0);
    T_ASSERT(x.sent <= at_most);
    rewind(fb);
    T_EQ_INT(ho_file_hash(fb, &n, h2), 0);
    T_ASSERT(n == nb && memcmp(h, h2, 32) == 0);
    fclose(fa);
    fclose(fb);
    free(x.p);
}

static void test_pages(void)
{
    size_t n = 200u * HO_BLOCK, i;
    char *a = malloc(n + 2u * HO_BLOCK), *b = malloc(n + 2u * HO_BLOCK);
    T_CASE("handoff: only the pages that changed");
    for (i = 0; i < n + 2u * HO_BLOCK; i++)
        a[i] = b[i] = (char)(i * 2654435761u >> 13);
    check_diff(a, n, b, n, 0);
    b[0] ^= 1;
    b[64u * HO_BLOCK] ^= 1; /* the first of the next step of the comparison */
    b[n - 1u] ^= 1;
    check_diff(a, n, b, n, 3u * HO_BLOCK);
    check_diff(a, n, b, n + 5000u, 5u * HO_BLOCK);
    for (i = 10u * HO_BLOCK; i < 20u * HO_BLOCK; i++)
        b[i] ^= 1;
    check_diff(a, n, b, n, 13u * HO_BLOCK);
    check_diff(a, 0, b, n, n);
    check_diff(a, 100, b, 50, 50);
    check_diff(a, 0, b, 0, 0);
    free(a);
    free(b);
}

/* ---- two servers --------------------------------------------------------------------- */

#define MAXCL 6

typedef struct {
    v2c *c;
    int online, resumed, offline, failovers, killed, failed, atc;
    uint64_t session;
    long long lost_at, gap_max; /* ms without a server */
    double lon0;
    long long t0;
} cl;

typedef struct {
    char db[128];
    const char *host;  /* where it listens, NULL: 127.0.0.1 */
    const char *place; /* --take-over-as, % is the port; NULL: 127.0.0.1:% */
    store *d;
    workers *w;
    v2srv *v;
    handoff_giver *g;
    handoff_taker *t;
    int port, opened, back, held;
} srv;

typedef struct {
    loop *l;
    noise_keypair key;
    srv a, b;
    cl c[MAXCL];
    int nc;
} duo;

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
    long long now = loop_now_ms();
    switch (ev->type) {
    case V2C_EV_ONLINE:
        c->online++;
        c->resumed += ev->resumed != 0;
        c->session = ev->session;
        if (c->lost_at != 0 && now - c->lost_at > c->gap_max)
            c->gap_max = now - c->lost_at;
        c->lost_at = 0;
        break;
    case V2C_EV_OFFLINE:
    case V2C_EV_FAILOVER:
        if (ev->type == V2C_EV_OFFLINE)
            c->offline++;
        else
            c->failovers++;
        if (c->lost_at == 0)
            c->lost_at = now;
        break;
    case V2C_EV_KILLED: c->killed++; break;
    case V2C_EV_LOGIN_FAILED: c->failed++; break;
    default: break;
    }
}

static void remove_all(const char *db)
{
    static const char *const x[] = {"", "-wal", "-shm", "-journal", ".handoff", ".handoff.tmp", ".incoming", ".moved",
                                    ".moved-wal", ".handoff-1", ".handoff-2"};
    char p[256];
    size_t i;
    for (i = 0; i < sizeof x / sizeof x[0]; i++) {
        snprintf(p, sizeof p, "%s%s", db, x[i]);
        (void)remove(p);
        (void)rmdir(p); /* test_undo makes one a folder */
    }
}

/* How long the old server waits for the new one. A machine with much to do can
 * need seconds for the copy, so only the cases that are about it wait less. */
#define READY_LONG 8000u
#define READY_SHORT 2500u
static unsigned ready_ms = READY_LONG;

/* The server on its database, as main.c starts one. */
static void srv_start(duo *u, srv *s, int on)
{
    v2srv_config vc;
    handoff_giver_config gc;
    char listen[64];
    int i;
    s->d = store_open(s->db);
    s->w = workers_start(u->l, 2);
    T_ASSERT(s->d != NULL && s->w != NULL);
    memset(&gc, 0, sizeof gc);
    gc.on = on;
    gc.can = 1;
    gc.db = s->d;
    gc.db_path = s->db;
    memcpy(gc.pub, u->key.pub, 32);
    gc.edge_id = 1;
    gc.ready_ms = ready_ms;
    gc.quiet_s = 60;
    s->g = handoff_giver_new(&gc);
    T_ASSERT(s->g != NULL);
    v2srv_config_defaults(&vc);
    snprintf(listen, sizeof listen, "%s:%d", s->host != NULL ? s->host : "127.0.0.1", s->port);
    vc.listen = listen;
    vc.key = u->key;
    vc.auth = quick_auth;
    vc.build_threads = 1;
    vc.hs_threads = 0;
    vc.db = s->d;
    vc.hold = s->t != NULL;
    handoff_giver_hooks(s->g, &vc.handoff);
    for (i = 0; i < 50 && s->v == NULL; i++) { /* the one before has just closed the port */
        s->v = v2srv_start(&vc, u->l, s->w, NULL);
        if (s->v == NULL)
            thread_sleep_ms(20);
    }
    T_ASSERT(s->v != NULL);
    s->port = v2srv_port(s->v);
    handoff_giver_attach(s->g, s->v);
}

static void srv_stop(srv *s)
{
    if (s->g != NULL)
        handoff_giver_stop(s->g); /* in the order of main.c */
    workers_stop(s->w);
    handoff_giver_close(s->g);
    if (s->v != NULL)
        v2srv_stop(s->v);
    handoff_giver_free(s->g);
    if (s->d != NULL)
        store_close(s->d);
    s->w = NULL;
    s->g = NULL;
    s->v = NULL;
    s->d = NULL;
}

static void srv_turn(srv *s)
{
    slice killed, online;
    long long ago;
    int r;
    if (s->v == NULL)
        return;
    v2srv_service(s->v);
    handoff_giver_step(s->g, loop_now_ms());
    r = handoff_taker_poll(s->t, &killed);
    if (r > 0)
        v2srv_open(s->v, killed);
    if (r == 1) {
        online = handoff_taker_online(s->t, &ago);
        s->held = (int)v2srv_sessions_take(s->v, online, ago);
        handoff_taker_opened(s->t);
        s->opened++;
    }
    s->back = s->back || r < 0;
}

static void turn(duo *u)
{
    int i, wait = 3;
    for (i = 0; i < u->nc; i++)
        wait = v2c_timeout_ms(u->c[i].c, wait);
    if (u->a.v != NULL)
        wait = v2srv_timeout_ms(u->a.v, wait);
    if (u->b.v != NULL)
        wait = v2srv_timeout_ms(u->b.v, wait);
    (void)loop_run_once(u->l, wait);
    srv_turn(&u->a);
    srv_turn(&u->b);
    for (i = 0; i < u->nc; i++) {
        cl *c = &u->c[i];
        if (c->t0 != 0) {
            v2_motion m;
            double s = (double)(loop_now_ms() - c->t0) / 1000.0;
            memset(&m, 0, sizeof m);
            m.kind = V2_MODEL_FULL;
            m.lat = (uint32_t)(int32_t)lrint(53.42 / 360.0 * 4294967296.0);
            m.lon = (uint32_t)(int32_t)lrint((c->lon0 + s * 0.001) / 360.0 * 4294967296.0);
            m.alt = 100000;
            (void)v2c_set_own(c->c, &m, tp_driver_now());
        }
        v2c_service(c->c);
    }
}

/* Goes on until *flag is at least n. */
#define UNTIL(u, cond, ms)                                                                                             \
    do {                                                                                                               \
        long long t_ = loop_now_ms();                                                                                  \
        while (!(cond) && loop_now_ms() - t_ < (ms))                                                                   \
            turn(u);                                                                                                   \
        T_ASSERT(cond);                                                                                                \
    } while (0)

static void go_on(duo *u, long long ms)
{
    long long t = loop_now_ms();
    while (loop_now_ms() - t < ms)
        turn(u);
}

static cl *client_on(duo *u, srv *s, const char *label, int cid, const v2c_resume *r, const char *pw, int six)
{
    cl *c = &u->c[u->nc++];
    v2c_config cc;
    memset(c, 0, sizeof *c);
    v2c_config_defaults(&cc);
    cc.servers[0].addr.family = six ? 6 : 4;
    cc.servers[0].addr.ip[0] = six ? 0 : 127;
    cc.servers[0].addr.ip[six ? 15 : 3] = 1;
    cc.servers[0].addr.port = (uint16_t)s->port;
    memcpy(cc.servers[0].pub, u->key.pub, 32);
    cc.nservers = 1;
    cc.cid = (uint32_t)cid;
    cc.secret = pw;
    cc.label = label;
    c->atc = strchr(label, '_') != NULL;
    cc.role = c->atc ? V2_ROLE_ATC : V2_ROLE_PILOT;
    cc.rating = c->atc ? 4 : 1;
    cc.on_event = on_cev;
    cc.ud = c;
    c->c = v2c_new(&cc, tp_driver_now());
    T_ASSERT(c->c != NULL);
    T_EQ_INT(v2c_attach(c->c, u->l), 0);
    if (r != NULL)
        T_EQ_INT(v2c_resume_set(c->c, r, loop_unix_us() / 1000000), 0);
    T_EQ_INT(v2c_start(c->c, tp_driver_now()), 0);
    c->lon0 = -6.27 + 0.01 * u->nc;
    c->t0 = loop_now_ms();
    return c;
}

static cl *client(duo *u, srv *s, const char *label, int cid, const v2c_resume *r, const char *pw)
{
    return client_on(u, s, label, cid, r, pw, 0);
}

static void duo_begin_on(duo *u, const char *name, int on, const char *host)
{
    uint8_t priv[32];
    int i;
    memset(u, 0, sizeof *u);
    u->l = loop_new();
    T_ASSERT(u->l != NULL);
    for (i = 0; i < 32; i++)
        priv[i] = (uint8_t)(i * 5 + 3);
    noise_keypair_from_private(&u->key, priv);
    snprintf(u->a.db, sizeof u->a.db, DIR "/%s-a.db", name);
    snprintf(u->b.db, sizeof u->b.db, DIR "/%s-b.db", name);
    remove_all(u->a.db);
    remove_all(u->b.db);
    u->a.host = host;
    srv_start(u, &u->a, on);
}

static void duo_begin(duo *u, const char *name, int on) { duo_begin_on(u, name, on, NULL); }

static void duo_end(duo *u)
{
    int i;
    for (i = 0; i < u->nc; i++)
        v2c_free(u->c[i].c);
    srv_stop(&u->a);
    srv_stop(&u->b);
    handoff_taker_free(u->a.t);
    handoff_taker_free(u->b.t);
    loop_free(u->l);
}

/* handoff_taker_fetch waits, and the other server is on this thread. */
typedef struct {
    handoff_taker *t;
    volatile sig_atomic_t stop;
    int rc;
    a32 done;
    thread_t th;
} fetch;

static void fetch_run(void *arg)
{
    fetch *f = arg;
    f->rc = handoff_taker_fetch(f->t, &f->stop);
    a32_store(&f->done, 1);
}

static int taker_begin(duo *u, srv *to, int from_port, const noise_keypair *key)
{
    handoff_taker_config tc;
    char from[64], as[128], *at;
    const char *p = to->place != NULL ? to->place : "127.0.0.1:%";
    size_t n = 0;
    int done = 0;
    udp_sock probe;
    /* A port of its own, known before the server has it. */
    if (to->port == 0) {
        T_EQ_INT(udp_open(&probe, "127.0.0.1", 0, 0), 0);
        to->port = udp_local_port(&probe);
        udp_close(&probe);
    }
    memset(&tc, 0, sizeof tc);
    snprintf(from, sizeof from, "127.0.0.1:%d", from_port);
    for (at = as; *p != '\0' && n < sizeof as - 8u; p++, n = (size_t)(at - as)) { /* % is the port */
        if (*p == '%')
            at += snprintf(at, sizeof as - n, "%d", to->port);
        else
            *at++ = *p;
    }
    *at = '\0';
    tc.db_path = to->db;
    tc.from = from;
    tc.as = as;
    tc.key = key != NULL ? *key : u->key;
    to->t = handoff_taker_new(&tc, &done);
    return done;
}

/* Waits for the copy while the other one goes on: handoff_taker_fetch's answer, or -2: nothing in that time. */
static int fetch_it(duo *u, srv *to, long long ms)
{
    fetch f;
    long long t0 = loop_now_ms();
    memset(&f, 0, sizeof f);
    f.t = to->t;
    f.rc = -2;
    T_EQ_INT(thread_start(&f.th, fetch_run, &f), 0);
    while (!a32_load(&f.done) && loop_now_ms() - t0 < ms)
        turn(u);
    if (!a32_load(&f.done)) {
        f.stop = 1;
        thread_join(f.th);
        return -2;
    }
    thread_join(f.th);
    return f.rc;
}

static long long now_s(void) { return loop_unix_us() / 1000000; }

static int account(store *d, int cid)
{
    store_user u;
    memset(&u, 0, sizeof u);
    u.cid = cid;
    u.network_rating = 4;
    memcpy(u.password_hash, "x", 2);
    return store_user_create(d, &u);
}

typedef struct {
    char db[128], listen[64];
    noise_keypair key;
    volatile sig_atomic_t stop;
    int rc;
    thread_t th;
} left_over;

static void left_run(void *arg)
{
    left_over *x = arg;
    x->rc = handoff_redirect_main(x->db, x->listen, &x->key, 1, 1, &x->stop);
}

static void test_moves(void)
{
    static duo u;
    left_over left;
    cl *pilot, *atc, *late, *thief;
    v2c_resume tok;
    uint64_t was_p, was_a, was_k;
    store_user su;
    char v[64];
    long long t0;
    T_CASE("handoff: the clients go to the other server, with their sessions");
    duo_begin(&u, "moves", 1);
    T_EQ_INT(account(u.a.d, 1001), 0);
    T_EQ_INT(account(u.a.d, 1002), 0);
    pilot = client(&u, &u.a, "EIN1", 1001, NULL, "pw");
    atc = client(&u, &u.a, "EIDW_TWR", 1002, NULL, "pw");
    thief = client(&u, &u.a, "EIN9", 1003, NULL, "pw");
    UNTIL(&u, pilot->online && atc->online && thief->online, 5000);
    UNTIL(&u, v2c_find_session(atc->c, pilot->session) != NULL, 5000);
    UNTIL(&u, v2c_resume_get(thief->c, tp_driver_now(), now_s(), &tok) == 0, 5000);
    was_p = pilot->session;
    was_a = atc->session;
    was_k = thief->session;

    T_EQ_INT(taker_begin(&u, &u.b, u.a.port, NULL), 0);
    T_ASSERT(u.b.t != NULL);
    T_EQ_INT(store_config_set(u.a.d, "test.row", "the last"), 0);
    T_EQ_INT(fetch_it(&u, &u.b, 5000), 0);
    srv_start(&u, &u.b, 1);
    /* Nobody serves here yet, and the other one does; its store stands still. */
    go_on(&u, 100);
    T_EQ_INT(u.b.opened, 0);
    T_ASSERT(pilot->offline + pilot->failovers + atc->offline + atc->failovers == 0);
    T_EQ_INT(v2srv_kick(u.a.v, was_k, "Out"), 0); /* the store will not have this any more */
    handoff_taker_ready(u.b.t);
    t0 = loop_now_ms();
    UNTIL(&u, u.b.opened, 3000);
    UNTIL(&u, pilot->online == 2 && atc->online == 2, 3000);
    T_ASSERT(loop_now_ms() - t0 < 2500); /* a server that only went silent takes 3 s */
    T_ASSERT(handoff_giver_moved(u.a.g));
    T_ASSERT(pilot->resumed == 1 && atc->resumed == 1);
    T_ASSERT(pilot->session == was_p && atc->session == was_a);
    T_ASSERT(pilot->gap_max < 500 && atc->gap_max < 500);
    T_EQ_INT((long long)v2srv_clients(u.b.v), 2);
    UNTIL(&u, v2c_find_session(atc->c, was_p) != NULL, 3000);
    if (getenv("HANDOFF_TEST"))
        fprintf(stderr, "without a server: pilot %lld ms, controller %lld ms\n", pilot->gap_max, atc->gap_max);

    /* Everything is there, and nothing goes to the old one any more. */
    T_EQ_INT(store_config_get(u.b.d, "test.row", v, sizeof v), 0);
    T_EQ_STR(v, "the last");
    T_EQ_INT(store_user_get(u.b.d, 1002, &su), 0);
    T_EQ_INT(account(u.b.d, 1010), 0);
    T_EQ_INT(account(u.a.d, 1011), -1);
    T_ASSERT(store_unavailable(u.a.d) != NULL);

    /* What is left of the old one: whoever comes late is sent on. */
    memset(&left, 0, sizeof left);
    memcpy(left.db, u.a.db, sizeof left.db);
    snprintf(left.listen, sizeof left.listen, "127.0.0.1:%d", u.a.port);
    left.key = u.key;
    srv_stop(&u.a);
    T_EQ_INT(handoff_check(u.a.db), 1);
    T_EQ_INT(handoff_check(u.b.db), 0);
    T_EQ_INT(thread_start(&left.th, left_run, &left), 0);
    late = client(&u, &u.a, "EIN2", 1004, NULL, "pw");
    UNTIL(&u, late->online == 1, 5000);
    T_ASSERT(v2srv_has_session(u.b.v, late->session));
    /* Whoever was thrown out is, here too: the token is good for nothing. */
    T_EQ_INT(thief->killed, 1);
    thief = client(&u, &u.a, "EIN9", 1003, &tok, "no");
    go_on(&u, 1500);
    T_EQ_INT(thief->online, 0);
    T_ASSERT(!v2srv_has_session(u.b.v, was_k));
    T_ASSERT(pilot->online == 2 && atc->online == 2); /* and nobody else was disturbed */

    /* Started again, the new one knows that it is the server. */
    handoff_taker_free(u.b.t);
    u.b.t = NULL;
    srv_stop(&u.b);
    T_EQ_INT(taker_begin(&u, &u.b, u.a.port, NULL), 1);
    T_ASSERT(u.b.t == NULL);
    srv_start(&u, &u.b, 0);
    UNTIL(&u, pilot->online == 3 && atc->online == 3, 10000);
    T_ASSERT(pilot->session == was_p);
    left.stop = 1;
    thread_join(left.th);
    T_EQ_INT(left.rc, 0);
    duo_end(&u);
}

/* The new server dies at some moment: the old one goes on as if nothing had been. */
static void test_dies(void)
{
    static duo u;
    int i;
    T_CASE("handoff: the new server dies before it is its turn");
    for (i = 0; i < 3; i++) {
        cl *p;
        long long t0;
        ready_ms = i == 2 ? READY_SHORT : READY_LONG;
        duo_begin(&u, "dies", 1);
        p = client(&u, &u.a, "EIN1", 1001, NULL, "pw");
        UNTIL(&u, p->online, 5000);
        T_EQ_INT(taker_begin(&u, &u.b, u.a.port, NULL), 0);
        if (i == 0) {
            go_on(&u, 5); /* somewhere in the copy */
        } else {
            T_EQ_INT(fetch_it(&u, &u.b, 5000), 0);
            if (i == 2) { /* it only takes too long */
                srv_start(&u, &u.b, 0);
                UNTIL(&u, u.b.back, 8000);
                srv_stop(&u.b);
            }
        }
        handoff_taker_free(u.b.t);
        u.b.t = NULL;
        t0 = loop_now_ms();
        go_on(&u, 300);
        T_EQ_INT(account(u.a.d, 1020), 0); /* writes go on */
        T_ASSERT(loop_now_ms() - t0 < 2500);
        T_ASSERT(store_unavailable(u.a.d) == NULL);
        T_EQ_INT(handoff_check(u.a.db), 0);
        T_ASSERT(p->online == 1 && p->offline + p->failovers == 0);
        /* The next attempt works, on whatever the first one left. */
        T_EQ_INT(taker_begin(&u, &u.b, u.a.port, NULL), 0);
        T_ASSERT(u.b.t != NULL);
        T_EQ_INT(fetch_it(&u, &u.b, 8000), 0);
        u.b.back = 0;
        srv_start(&u, &u.b, 0);
        handoff_taker_ready(u.b.t);
        UNTIL(&u, p->online == 2, 5000);
        T_ASSERT(p->resumed == 1);
        {
            store_user su;
            T_EQ_INT(store_user_get(u.b.d, 1020, &su), 0);
        }
        duo_end(&u);
    }
    ready_ms = READY_LONG;
}

/* It dies when it has said that it is ready, or did not hear the answer. */
static void test_unsure(void)
{
    static duo u;
    static ho_state st;
    left_over left;
    slice killed;
    int i;
    T_CASE("handoff: a new server that does not know what became of its copy asks");
    duo_begin(&u, "unsure", 1);
    T_EQ_INT(account(u.a.d, 1030), 0);
    T_EQ_INT(taker_begin(&u, &u.b, u.a.port, NULL), 0);
    T_EQ_INT(fetch_it(&u, &u.b, 5000), 0);
    handoff_taker_free(u.b.t);
    T_EQ_INT(ho_state_read(u.b.db, &st), 0);
    T_EQ_INT(st.state, HO_ST_PENDING);
    /* The old one went on: the copy is thrown away, and there is a new one. */
    go_on(&u, 100);
    T_EQ_INT(account(u.a.d, 1031), 0);
    T_EQ_INT(taker_begin(&u, &u.b, u.a.port, NULL), 0);
    T_EQ_INT(fetch_it(&u, &u.b, 8000), 0);
    {
        store *d = store_open(u.b.db);
        store_user su;
        T_ASSERT(d != NULL);
        T_EQ_INT(store_user_get(d, 1031, &su), 0);
        store_close(d);
    }
    handoff_taker_free(u.b.t);
    /* The old one had decided: then this is the server, also when it hears so only now. */
    srv_stop(&u.a);
    T_EQ_INT(ho_state_read(u.b.db, &st), 0);
    st.state = HO_ST_MOVED;
    snprintf(st.peer, sizeof st.peer, "127.0.0.1:%d", u.b.port);
    snprintf(st.killed, sizeof st.killed, "1f:99999999999");
    T_EQ_INT(ho_state_write(u.a.db, &st), 0);
    memset(&left, 0, sizeof left);
    memcpy(left.db, u.a.db, sizeof left.db);
    snprintf(left.listen, sizeof left.listen, "127.0.0.1:%d", u.a.port);
    left.key = u.key;
    T_EQ_INT(thread_start(&left.th, left_run, &left), 0);
    T_EQ_INT(taker_begin(&u, &u.b, u.a.port, NULL), 0);
    T_EQ_INT(fetch_it(&u, &u.b, 5000), 0);
    T_EQ_INT(handoff_taker_poll(u.b.t, &killed), 1);
    T_ASSERT(slice_eq_cstr(killed, "1f:99999999999"));
    {
        /* If it ends now, it finds them at its next start. */
        buf b;
        buf_init(&b, HO_KILLED_MAX);
        handoff_killed(u.b.db, &b);
        T_ASSERT(slice_eq_cstr(buf_slice(&b), "1f:99999999999"));
        buf_free(&b);
    }
    handoff_taker_opened(u.b.t);
    handoff_taker_free(u.b.t);
    T_EQ_INT(ho_state_read(u.b.db, &st), 0);
    T_EQ_INT(st.state, HO_ST_TAKEN);
    /* Another one comes too late, with a copy of its own or without. */
    log_set_level(LOG_ERROR + 1);
    for (i = 0; i < 2; i++) {
        srv c;
        memset(&c, 0, sizeof c);
        snprintf(c.db, sizeof c.db, DIR "/unsure-c.db");
        remove_all(c.db);
        if (i == 1) {
            store *d = store_open(c.db);
            store_close(d);
            st.state = HO_ST_PENDING;
            st.id[0] ^= 1u;
            snprintf(st.peer, sizeof st.peer, "127.0.0.1:%d", u.a.port);
            T_EQ_INT(ho_state_write(c.db, &st), 0);
        }
        T_EQ_INT(taker_begin(&u, &c, u.a.port, NULL), 0);
        T_EQ_INT(fetch_it(&u, &c, 5000), -1);
        handoff_taker_free(c.t);
        remove_all(c.db);
    }
    log_set_level(LOG_WARN);
    left.stop = 1;
    thread_join(left.th);
    u.b.t = NULL;
    srv_start(&u, &u.b, 0);
    duo_end(&u);
}

static void test_refused(void)
{
    static duo u;
    noise_keypair other;
    uint8_t priv[32];
    cl *p;
    T_CASE("handoff: only for who has the key, and only if it is switched on");
    log_set_level(LOG_ERROR + 1);
    duo_begin(&u, "refused", 0);
    p = client(&u, &u.a, "EIN1", 1001, NULL, "pw");
    UNTIL(&u, p->online, 5000);
    T_EQ_INT(taker_begin(&u, &u.b, u.a.port, NULL), 0);
    T_EQ_INT(fetch_it(&u, &u.b, 5000), -1); /* it is off */
    handoff_taker_free(u.b.t);
    u.b.t = NULL;
    T_EQ_INT(handoff_check(u.b.db), 0);
    duo_end(&u);

    duo_begin(&u, "refused", 1);
    p = client(&u, &u.a, "EIN1", 1001, NULL, "pw");
    UNTIL(&u, p->online, 5000);
    memset(priv, 9, sizeof priv);
    noise_keypair_from_private(&other, priv);
    memcpy(other.pub, u.key.pub, 32); /* it knows whom to ask, not the secret */
    T_EQ_INT(taker_begin(&u, &u.b, u.a.port, &other), 0);
    T_EQ_INT(fetch_it(&u, &u.b, 1500), -2);
    handoff_taker_free(u.b.t);
    u.b.t = NULL;
    /* A database that is there already is not overwritten. */
    put_file(u.b.db, "mine", 4);
    T_EQ_INT(taker_begin(&u, &u.b, u.a.port, NULL), 0);
    T_ASSERT(u.b.t == NULL);
    T_EQ_INT(account(u.a.d, 1040), 0);
    T_ASSERT(p->online == 1 && p->offline + p->failovers == 0);
    log_set_level(LOG_WARN);
    duo_end(&u);
}

/* There and back: the first machine is the server again in the end. */
static void test_back(void)
{
    static duo u;
    cl *p;
    int port;
    T_CASE("handoff: to another machine and back");
    duo_begin(&u, "back", 1);
    port = u.a.port;
    p = client(&u, &u.a, "EIN1", 1001, NULL, "pw");
    UNTIL(&u, p->online, 5000);
    T_EQ_INT(taker_begin(&u, &u.b, u.a.port, NULL), 0);
    T_EQ_INT(fetch_it(&u, &u.b, 5000), 0);
    srv_start(&u, &u.b, 1);
    handoff_taker_ready(u.b.t);
    UNTIL(&u, p->online == 2, 5000);
    T_EQ_INT(account(u.b.d, 1050), 0);
    srv_stop(&u.a);
    go_on(&u, 1100); /* the number of the list for clients is in seconds */
    u.a.port = port;
    T_EQ_INT(taker_begin(&u, &u.a, u.b.port, NULL), 0);
    T_ASSERT(u.a.t != NULL);
    T_EQ_INT(fetch_it(&u, &u.a, 5000), 0);
    srv_start(&u, &u.a, 1);
    handoff_taker_ready(u.a.t);
    UNTIL(&u, p->online == 3, 5000);
    T_ASSERT(p->resumed == 2);
    T_ASSERT(v2srv_has_session(u.a.v, p->session));
    {
        store_user su;
        FILE *f = fopen(DIR "/back-a.db.moved", "rb");
        T_EQ_INT(store_user_get(u.a.d, 1050, &su), 0);
        T_ASSERT(f != NULL); /* the old copy was only put aside */
        if (f != NULL)
            fclose(f);
    }
    handoff_giver_stop(u.b.g);
    duo_end(&u);
}

/* ---- what may go wrong before and after -------------------------------------------------- */

static int there(const char *db, const char *part)
{
    char path[256];
    FILE *f;
    snprintf(path, sizeof path, "%s%s", db, part);
    f = fopen(path, "rb");
    if (f != NULL)
        fclose(f);
    return f != NULL;
}

/* What a server does that is started with --take-over, by the files it finds. */
static void test_starts(void)
{
    static duo u;
    static ho_state st;
    static const char *const left[] = {"-wal", "-journal"};
    char path[256];
    size_t i;
    T_CASE("handoff: a server that starts looks at what is there");
    log_set_level(LOG_ERROR + 1);
    duo_begin(&u, "starts", 1);
    /* Files of a database that somebody moved away without them. SQLite would
     * put what is in them into the copy. */
    for (i = 0; i < 2; i++) {
        snprintf(path, sizeof path, "%s%s", u.b.db, left[i]);
        put_file(path, "changes", 7);
        T_EQ_INT(taker_begin(&u, &u.b, u.a.port, NULL), 0);
        T_ASSERT(u.b.t == NULL);
        T_ASSERT(there(u.b.db, left[i])); /* not ours to remove */
        (void)remove(path);
    }
    /* It took over earlier with the same option, and handed over since. */
    memset(&st, 0, sizeof st);
    st.state = HO_ST_MOVED;
    snprintf(st.peer, sizeof st.peer, "203.0.113.9:6810");
    snprintf(st.before, sizeof st.before, "127.0.0.1:%d", u.a.port);
    T_EQ_INT(ho_state_write(u.b.db, &st), 0);
    T_EQ_INT(taker_begin(&u, &u.b, u.a.port, NULL), HANDOFF_MOVED);
    T_ASSERT(u.b.t == NULL);
    /* A copy from one server, and the option names another. */
    st.state = HO_ST_PENDING;
    snprintf(st.peer, sizeof st.peer, "203.0.113.9:6810");
    st.before[0] = '\0';
    T_EQ_INT(ho_state_write(u.b.db, &st), 0);
    put_file(u.b.db, "a copy", 6);
    T_EQ_INT(taker_begin(&u, &u.b, u.a.port, NULL), 0);
    T_ASSERT(u.b.t == NULL);
    T_ASSERT(there(u.b.db, "") && there(u.b.db, ".handoff"));
    /* It is the server since it took over, and the option says something else now. */
    st.state = HO_ST_TAKEN;
    T_EQ_INT(ho_state_write(u.b.db, &st), 0);
    T_EQ_INT(taker_begin(&u, &u.b, u.a.port, NULL), 0);
    T_ASSERT(u.b.t == NULL);
    T_ASSERT(there(u.b.db, "") && handoff_check(u.b.db) == 0);
    /* It handed over once, and the copy that was to bring the server back came
     * to nothing: it sends clients on, as before. (The other one says so, and
     * then that it hands over no more.) */
    srv_stop(&u.a);
    srv_start(&u, &u.a, 0);
    st.state = HO_ST_PENDING;
    snprintf(st.peer, sizeof st.peer, "127.0.0.1:%d", u.a.port);
    snprintf(st.before, sizeof st.before, "203.0.113.9:6810");
    T_EQ_INT(ho_state_write(u.b.db, &st), 0);
    snprintf(path, sizeof path, "%s-wal", u.b.db);
    put_file(path, "of the copy", 11);
    T_EQ_INT(taker_begin(&u, &u.b, u.a.port, NULL), 0);
    T_EQ_INT(fetch_it(&u, &u.b, 5000), -1);
    handoff_taker_free(u.b.t);
    u.b.t = NULL;
    T_ASSERT(!there(u.b.db, "") && !there(u.b.db, "-wal"));
    T_EQ_INT(ho_state_read(u.b.db, &st), 0);
    T_EQ_INT(st.state, HO_ST_MOVED);
    T_EQ_STR(st.peer, "203.0.113.9:6810");
    log_set_level(LOG_WARN);
    duo_end(&u);
}

/* A server that is not the one yet confirms nothing. */
static void test_held(void)
{
    static const char db[] = DIR "/held.db";
    store *d;
    T_CASE("handoff: nothing is written before it is this server's turn");
    remove_all(db);
    d = store_open(db);
    T_ASSERT(d != NULL);
    T_EQ_INT(store_hold(d), -1); /* not prepared */
    T_EQ_INT(store_freeze_prepare(d), 0);
    T_EQ_INT(store_hold(d), 0);
    T_EQ_INT(account(d, 1100), -1);
    T_EQ_STR(store_unavailable(d), TE(server_store_held));
    T_EQ_INT(store_ping(d), 0);
    T_EQ_INT(store_freeze(d), -1); /* and it hands nothing on */
    T_EQ_INT(store_hold(d), -1);
    store_unhold(d);
    T_ASSERT(store_unavailable(d) == NULL);
    T_EQ_INT(account(d, 1100), 0);
    T_EQ_INT(store_freeze(d), 0);
    store_unhold(d); /* that is something else */
    T_EQ_INT(store_hold(d), -1);
    store_thaw(d);
    T_EQ_INT(account(d, 1101), 0);
    store_close(d);
    remove_all(db);
}

/* A server that took over is to hand over, and its state file cannot be
 * written: it stays the server, also when it is started again. */
static void test_undo(void)
{
    static duo u;
    static ho_state st;
    char tmp[256], from[64];
    srv c;
    int port;
    T_CASE("handoff: a decision that cannot be written down is none");
    duo_begin(&u, "undo", 1);
    port = u.a.port;
    T_EQ_INT(taker_begin(&u, &u.b, port, NULL), 0);
    T_EQ_INT(fetch_it(&u, &u.b, 5000), 0);
    srv_start(&u, &u.b, 1);
    /* The new one cannot write down at first that it is the server. It is, and
     * tries again until it can. */
    log_set_level(LOG_ERROR + 1);
    snprintf(tmp, sizeof tmp, "%s.handoff.tmp", u.b.db);
    T_EQ_INT(fs_mkdir(tmp), 0); /* as good as a full disk */
    handoff_taker_ready(u.b.t);
    UNTIL(&u, u.b.opened && handoff_giver_moved(u.a.g), 5000);
    T_EQ_INT(ho_state_read(u.b.db, &st), 0);
    T_EQ_INT(st.state, HO_ST_PENDING);
    T_EQ_INT(rmdir(tmp), 0);
    UNTIL(&u, ho_state_read(u.b.db, &st) == 0 && st.state == HO_ST_TAKEN, 5000);
    log_set_level(LOG_WARN);
    srv_stop(&u.a);
    handoff_taker_free(u.b.t);
    u.b.t = NULL;
    T_EQ_INT(ho_state_read(u.b.db, &st), 0);
    T_EQ_INT(st.state, HO_ST_TAKEN);

    log_set_level(LOG_ERROR + 1);
    T_EQ_INT(fs_mkdir(tmp), 0);
    memset(&c, 0, sizeof c);
    snprintf(c.db, sizeof c.db, DIR "/undo-c.db");
    remove_all(c.db);
    T_EQ_INT(taker_begin(&u, &c, u.b.port, NULL), 0);
    T_EQ_INT(fetch_it(&u, &c, 5000), 0);
    handoff_taker_ready(c.t);
    {
        slice killed;
        long long t0 = loop_now_ms();
        int r = 0;
        while (r == 0 && loop_now_ms() - t0 < 5000) {
            turn(&u);
            r = handoff_taker_poll(c.t, &killed);
        }
        T_EQ_INT(r, -1); /* the other one goes on */
    }
    handoff_taker_free(c.t);
    remove_all(c.db);
    log_set_level(LOG_WARN);
    T_EQ_INT(account(u.b.d, 1110), 0);
    T_EQ_INT(ho_state_read(u.b.db, &st), 0);
    T_EQ_INT(st.state, HO_ST_TAKEN);
    snprintf(from, sizeof from, "127.0.0.1:%d", port);
    T_EQ_STR(st.peer, from);
    T_EQ_INT(rmdir(tmp), 0);
    srv_stop(&u.b);
    T_EQ_INT(taker_begin(&u, &u.b, port, NULL), HANDOFF_TAKEN);
    /* Now it hands over, and remembers whose place it once took. */
    srv_start(&u, &u.b, 1);
    T_EQ_INT(taker_begin(&u, &c, u.b.port, NULL), 0);
    T_EQ_INT(fetch_it(&u, &c, 5000), 0);
    handoff_taker_ready(c.t);
    UNTIL(&u, handoff_giver_moved(u.b.g), 8000);
    T_EQ_INT(ho_state_read(u.b.db, &st), 0);
    T_EQ_INT(st.state, HO_ST_MOVED);
    T_EQ_STR(st.before, from);
    srv_stop(&u.b);
    T_EQ_INT(taker_begin(&u, &u.b, port, NULL), HANDOFF_MOVED);
    handoff_taker_free(c.t);
    remove_all(c.db);
    srv_start(&u, &u.a, 0);
    duo_end(&u);
}

/* Somebody is thrown out while the clients leave. */
static void test_late_kill(void)
{
    static duo u;
    cl *here, *gone;
    v2c_resume tok;
    uint64_t was;
    v2srv_handoff hooks;
    tp_accept_info info;
    uint8_t hello[HO_HELLO_LEN], reply[8];
    size_t n = 0;
    void *user = NULL;
    T_CASE("handoff: thrown out by the old server at the last moment");
    duo_begin(&u, "late", 1);
    here = client(&u, &u.a, "EIN1", 1001, NULL, "pw");
    gone = client(&u, &u.a, "EIN2", 1002, NULL, "pw");
    UNTIL(&u, here->online && gone->online, 5000);
    UNTIL(&u, v2c_resume_get(gone->c, tp_driver_now(), now_s(), &tok) == 0, 5000);
    was = gone->session;
    T_EQ_INT(taker_begin(&u, &u.b, u.a.port, NULL), 0);
    T_EQ_INT(fetch_it(&u, &u.b, 5000), 0);
    srv_start(&u, &u.b, 1);
    handoff_taker_ready(u.b.t);
    UNTIL(&u, u.b.opened, 5000);
    /* The other server has had the list. */
    T_EQ_INT(v2srv_kick(u.a.v, was, "Out"), 0);
    T_ASSERT(!handoff_giver_settled(u.a.g)); /* so the old one does not end yet */
    UNTIL(&u, v2srv_killed_at(u.b.v, 0) == was, 3000);
    UNTIL(&u, handoff_giver_settled(u.a.g), 3000);
    gone = client(&u, &u.b, "EIN2", 1002, &tok, "no");
    UNTIL(&u, here->online == 2, 5000);
    go_on(&u, 500);
    T_EQ_INT(gone->online, 0);
    T_ASSERT(here->online == 2 && here->resumed == 1);
    /* And one that came with its token before that was known. */
    {
        char list[64];
        snprintf(list, sizeof list, "%llx:99999999999", (unsigned long long)here->session);
        v2srv_open(u.b.v, slice_cstr(list));
        UNTIL(&u, here->killed == 1, 3000);
    }
    /* A server that stops takes nobody in any more, whatever still comes. */
    memset(&hooks, 0, sizeof hooks);
    memset(&info, 0, sizeof info);
    ho_hello(hello);
    info.payload = hello;
    info.len = sizeof hello;
    info.remote_static = u.key.pub;
    handoff_giver_hooks(u.b.g, &hooks);
    handoff_giver_close(u.b.g);
    T_EQ_INT(hooks.accept(hooks.ud, &info, reply, sizeof reply, &n, &user), -1);
    T_ASSERT(user == NULL);
    duo_end(&u);
}

/* The family of the address a client has its server at, 0: it has none. */
static int family_of(const cl *c)
{
    tp_conn_stats st;
    return v2c_conn_stats(c->c, &st) == 0 ? st.addr.family : 0;
}

static int have_six(void)
{
    udp_sock s;
    int ok;
    log_set_level(LOG_ERROR + 1);
    ok = udp_open(&s, "::1", 0, 0) == 0;
    log_set_level(LOG_WARN);
    if (ok)
        udp_close(&s);
    return ok;
}

/* A server with an address of each kind: everybody stays with the kind they
 * have. Then to one that has only IPv6: whoever came with IPv4 finds it too. */
static void test_six(void)
{
    static duo u;
    cl *four, *six;
    int port;
    T_CASE("handoff: IPv4 and IPv6");
    if (!have_six()) {
        fprintf(stderr, "handoff: this computer has no IPv6, a test is left out\n");
        return;
    }
    duo_begin_on(&u, "six", 1, "[::]");
    port = u.a.port;
    four = client_on(&u, &u.a, "EIN4", 1001, NULL, "pw", 0);
    six = client_on(&u, &u.a, "EIN6", 1002, NULL, "pw", 1);
    UNTIL(&u, four->online && six->online, 5000);
    u.b.host = "[::]";
    u.b.place = "127.0.0.1:%,[::1]:%";
    T_EQ_INT(taker_begin(&u, &u.b, u.a.port, NULL), 0);
    T_EQ_INT(fetch_it(&u, &u.b, 5000), 0);
    srv_start(&u, &u.b, 1);
    handoff_taker_ready(u.b.t);
    UNTIL(&u, four->online == 2 && six->online == 2, 5000);
    T_ASSERT(four->resumed == 1 && six->resumed == 1);
    T_ASSERT(four->failovers == 0 && six->failovers == 0); /* a planned move is none */
    T_EQ_INT(family_of(four), 4);
    T_EQ_INT(family_of(six), 6);
    srv_stop(&u.a);
    go_on(&u, 1100);
    u.a.port = port;
    u.a.host = "[::1]";
    u.a.place = "[::1]:%";
    T_EQ_INT(taker_begin(&u, &u.a, u.b.port, NULL), 0);
    T_EQ_INT(fetch_it(&u, &u.a, 5000), 0);
    srv_start(&u, &u.a, 1);
    handoff_taker_ready(u.a.t);
    UNTIL(&u, four->online == 3 && six->online == 3, 5000);
    T_ASSERT(four->resumed == 2 && six->resumed == 2);
    T_ASSERT(four->failovers == 0 && six->failovers == 0);
    T_EQ_INT(family_of(four), 6);
    T_EQ_INT(family_of(six), 6);
    handoff_giver_stop(u.b.g);
    duo_end(&u);
}

/* The old server is stopped while the new one is still at it: its clients hear that it restarts, and nothing else. */
static void test_stopped(void)
{
    static duo u;
    cl *p;
    int port, i;
    T_CASE("handoff: the old server is stopped while the database goes over");
    duo_begin(&u, "stopped", 1);
    port = u.a.port;
    p = client(&u, &u.a, "EIN1", 1001, NULL, "pw");
    UNTIL(&u, p->online, 5000);
    T_EQ_INT(taker_begin(&u, &u.b, port, NULL), 0);
    for (i = 0; i < 3; i++)
        turn(&u);
    v2srv_away(u.a.v, V2_AWAY_RESTART, 60, 240);
    handoff_giver_stop(u.a.g);
    go_on(&u, 300);
    T_EQ_INT(v2srv_away_kind(u.a.v), V2_AWAY_RESTART);
    T_ASSERT(v2srv_away_done(u.a.v) && p->online == 1 && v2c_online(p->c));
    duo_end(&u);
}

static void run_case(const char *name, void (*fn)(void))
{
    const char *only = getenv("HANDOFF_TEST");
    if (only == NULL || strcmp(only, name) == 0)
        fn();
}

void suite_handoff(void)
{
    T_EQ_INT(fs_mkdir("build"), 0);
    T_EQ_INT(fs_mkdir(DIR), 0);
    log_set_level(getenv("HANDOFF_TEST") ? LOG_INFO : LOG_WARN);
    run_case("wire", test_wire);
    run_case("addr", test_addr);
    run_case("state", test_state);
    run_case("pages", test_pages);
    run_case("moves", test_moves);
    run_case("dies", test_dies);
    run_case("unsure", test_unsure);
    run_case("refused", test_refused);
    run_case("back", test_back);
    run_case("stopped", test_stopped);
    run_case("six", test_six);
    run_case("starts", test_starts);
    run_case("held", test_held);
    run_case("undo", test_undo);
    run_case("late", test_late_kill);
    log_set_level(LOG_INFO);
}

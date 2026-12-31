/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The v2 server when everybody comes at once, and when somebody wants to keep
 * them out (docs/abuse-limits.md). Real clients (src/client) by the thousand,
 * each with an address of its own or many behind one, over a network with a
 * fixed delay; the server without sockets. sim.c has no room for so many. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "client/client.h"
#include "core/log.h"
#include "crypto/crypto.h"
#include "harness.h"
#include "suites.h"
#include "text/server.h"
#include "transport/internal.h"
#include "transport/transport.h"
#include "v2/packet.h"
#include "v2srv/internal.h"
#include "v2srv/v2srv.h"

#define MS 1000u
#define SEC 1000000u
#define DELAY (25u * MS) /* one way */
#define STEP (5u * MS)
#define START (1000u * SEC)

typedef struct {
    uint64_t at;
    tp_addr from, to;
    size_t n;
    uint8_t *p;
} pkt;

typedef struct {
    struct net *w;
    v2c *c;
    tp_addr a;
    uint64_t next;
    int online, resumed, failed, code, offline;
    uint64_t online_at;
} person;

/* An address from which somebody floods. */
typedef struct {
    tp_addr a;
    uint8_t token[V2_MAX_TOKEN];
    size_t token_len;
} bad_addr;

/* A connection that never logs in. */
typedef struct {
    tp_endpoint *ep;
    tp_addr a;
    tp_conn *c;
    int up, closed;
} silent;

typedef struct net {
    uint64_t now, rnd;
    v2srv *v;
    v2srv_config cfg;
    tp_addr saddr;
    pkt *q;
    size_t qcap, qhead, qn;
    person *who;
    size_t n;
    bad_addr *bad;
    size_t nbad, bad_next;
    double flood_per_s, flood_due;
    silent *mute;
    size_t nmute;
    uint64_t lost_until; /* what clients send before is lost */
} net;

static uint64_t rnd(net *w)
{
    uint64_t z = (w->rnd += 0x9e3779b97f4a7c15u);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9u;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebu;
    return z ^ (z >> 31);
}

static void rnd_cb(void *ud, void *out, size_t n)
{
    uint8_t *p = out;
    size_t i;
    for (i = 0; i < n; i++)
        p[i] = (uint8_t)rnd(ud);
}

static uint64_t net_clock(void *ud) { return ((net *)ud)->now; }
static long long net_unix(void *ud) { return 1800000000000LL + (long long)(((net *)ud)->now / 1000u); }

static void post(net *w, const tp_addr *from, const tp_addr *to, const uint8_t *p, size_t n)
{
    pkt *k;
    if (w->qn == w->qcap) {
        size_t i, cap = w->qcap ? w->qcap * 2u : 4096u;
        pkt *q = malloc(cap * sizeof *q);
        if (q == NULL)
            abort();
        for (i = 0; i < w->qn; i++)
            q[i] = w->q[(w->qhead + i) % w->qcap];
        free(w->q);
        w->q = q;
        w->qcap = cap;
        w->qhead = 0;
    }
    k = &w->q[(w->qhead + w->qn++) % w->qcap];
    k->at = w->now + DELAY;
    k->from = *from;
    k->to = *to;
    k->n = n;
    k->p = malloc(n);
    if (k->p == NULL)
        abort();
    memcpy(k->p, p, n);
}

static void from_server(void *ud, const tp_addr *to, const uint8_t *p, size_t n)
{
    net *w = ud;
    post(w, &w->saddr, to, p, n);
}

/* A person's number is in their address: 10.x.y.z from START_IP, or, behind
 * the one shared address, their port. */
static tp_addr own_address(size_t i)
{
    return (tp_addr){.family = 4, .ip = {10, (uint8_t)(1u + (i >> 16)), (uint8_t)(i >> 8), (uint8_t)i}, .port = 40000};
}
static tp_addr shared_address(size_t i)
{
    return (tp_addr){.family = 4, .ip = {192, 0, 2, 7}, .port = (uint16_t)(20000u + i)};
}
static tp_addr bad_address(size_t i)
{
    return (tp_addr){.family = 4, .ip = {203, (uint8_t)(i >> 16), (uint8_t)(i >> 8), (uint8_t)i}, .port = 50000};
}

/* Which address of the flood it is; nbad: none. */
static size_t bad_at(const net *w, const tp_addr *a)
{
    size_t i = 0;
    if (a->ip[0] == 203)
        i = (size_t)a->ip[1] << 16 | (size_t)a->ip[2] << 8 | a->ip[3];
    return i < w->nbad && tp_addr_eq(&w->bad[i].a, a) ? i : w->nbad;
}

static person *person_at(net *w, const tp_addr *a)
{
    size_t i;
    if (a->ip[0] == 192)
        i = (size_t)a->port - 20000u;
    else
        i = (size_t)(a->ip[1] - 1u) << 16 | (size_t)a->ip[2] << 8 | a->ip[3];
    return i < w->n && tp_addr_eq(&w->who[i].a, a) ? &w->who[i] : NULL;
}

static void on_client(void *ud, v2c *c, const v2c_event *ev)
{
    person *p = ud;
    (void)c;
    if (ev->type == V2C_EV_ONLINE) {
        p->online++;
        p->resumed += ev->resumed;
        p->online_at = p->w->now;
    } else if (ev->type == V2C_EV_LOGIN_FAILED) {
        p->failed++;
        p->code = ev->code;
    } else if (ev->type == V2C_EV_OFFLINE) {
        p->offline++;
    }
}

static void right_pw(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    (void)cid;
    memset(out, 0, sizeof *out);
    out->ok = len == 2 && memcmp(secret, "pw", 2) == 0;
    out->max_rating = 5;
}

static void serve(net *w)
{
    w->v = v2srv_start(&w->cfg, NULL, NULL, NULL);
    T_ASSERT(w->v != NULL);
}

static void net_init(net *w, size_t people, uint64_t seed)
{
    uint8_t priv[32];
    memset(w, 0, sizeof *w);
    w->now = START;
    w->rnd = seed;
    w->who = calloc(people ? people : 1u, sizeof *w->who);
    if (w->who == NULL)
        abort();
    memset(priv, 0x31, sizeof priv);
    v2srv_config_defaults(&w->cfg);
    noise_keypair_from_private(&w->cfg.key, priv);
    w->saddr = (tp_addr){.family = 4, .ip = {10, 0, 0, 1}, .port = 6810};
    w->cfg.external = 1;
    w->cfg.listen = "10.0.0.1:6810";
    w->cfg.auth = right_pw;
    w->cfg.emit = from_server;
    w->cfg.emit_ud = w;
    w->cfg.clock = net_clock;
    w->cfg.clock_ud = w;
    w->cfg.random = rnd_cb;
    w->cfg.random_ud = w;
    w->cfg.unix_ms = net_unix;
    w->cfg.unix_ud = w;
    w->cfg.build_threads = 0;
    w->cfg.auth_concurrency = 0; /* checked at once: the gate has tests of its own */
}

static void net_free(net *w)
{
    size_t i;
    for (i = 0; i < w->n; i++)
        v2c_free(w->who[i].c);
    v2srv_stop(w->v);
    for (i = 0; i < w->qn; i++)
        free(w->q[(w->qhead + i) % w->qcap].p);
    free(w->q);
    free(w->who);
    free(w->bad);
}

static person *arrive(net *w, tp_addr a, int cid, const char *pw)
{
    person *p = &w->who[w->n];
    v2c_config cc;
    char label[16];
    snprintf(label, sizeof label, "P%u", (unsigned)w->n);
    p->w = w;
    p->a = a;
    v2c_config_defaults(&cc);
    cc.servers[0].addr = w->saddr;
    memcpy(cc.servers[0].pub, w->cfg.key.pub, 32);
    cc.nservers = 1;
    cc.cid = (uint32_t)cid;
    cc.secret = pw;
    cc.label = label;
    cc.role = V2_ROLE_PILOT;
    cc.rating = 1;
    cc.real_name = "Somebody";
    cc.random = rnd_cb;
    cc.random_ud = w;
    cc.on_event = on_client;
    cc.ud = p;
    p->c = v2c_new(&cc, w->now);
    if (p->c == NULL)
        abort();
    w->n++;
    T_EQ_INT(v2c_start(p->c, w->now), 0);
    return p;
}

/* Everything an address of the flood does: ask for a cookie, and then one
 * handshake after the other that costs the server its key work. */
static void flood(net *w)
{
    uint8_t out[V2_MAX_PACKET], msg[256];
    w->flood_due += w->flood_per_s * (double)STEP / 1e6;
    for (; w->flood_due >= 1.0; w->flood_due -= 1.0) {
        bad_addr *b = &w->bad[w->bad_next++ % w->nbad];
        size_t n;
        rnd_cb(w, msg, sizeof msg);
        if (b->token_len) {
            n = v2_write_initial(out, sizeof out, V2_VERSION, rnd(w), rnd(w) | 1u, b->token, b->token_len, msg, sizeof msg);
        } else { /* it has the join link */
            uint8_t knock[TP_KNOCK_LEN];
            uint64_t scid = rnd(w) | 1u;
            T_EQ_INT(knock_make(knock, w->cfg.key.pub, V2_VERSION, scid), 0);
            n = v2_write_initial(out, sizeof out, V2_VERSION, 0, scid, knock, sizeof knock, NULL, 0);
        }
        post(w, &b->a, &w->saddr, out, n);
    }
}

static void step(net *w)
{
    size_t i, turn = (size_t)(rnd(w) % (w->n + 1u)); /* of the flood, among the people */
    w->now += STEP;
    while (w->qn > 0 && w->q[w->qhead].at <= w->now) {
        pkt k = w->q[w->qhead];
        w->qhead = (w->qhead + 1u) % w->qcap;
        w->qn--;
        for (i = 0; i < w->nmute && !tp_addr_eq(&w->mute[i].a, &k.to); i++)
            ;
        if (i < w->nmute) {
            tp_endpoint_receive(w->mute[i].ep, w->now, &k.from, k.p, k.n);
        } else if (k.to.port == w->saddr.port && k.to.ip[0] == 10 && k.to.ip[1] == 0) {
            if (w->v != NULL && (k.from.ip[0] == 203 || w->now >= w->lost_until))
                tp_endpoint_receive(v2srv_endpoint(w->v), w->now, &k.from, k.p, k.n);
        } else if (k.to.ip[0] == 203 || bad_at(w, &k.to) < w->nbad) {
            size_t b = bad_at(w, &k.to);
            v2_header h;
            if (b < w->nbad && v2_parse_header(k.p, k.n, &h) == 0 && h.type == V2_PKT_RETRY) {
                memcpy(w->bad[b].token, h.token, h.token_len);
                w->bad[b].token_len = h.token_len;
            }
        } else {
            person *p = person_at(w, &k.to);
            if (p != NULL && p->c != NULL) {
                tp_endpoint_receive(v2c_endpoint(p->c), w->now, &k.from, k.p, k.n);
                p->next = 0;
            }
        }
        free(k.p);
    }
    if (w->v != NULL) {
        uint8_t out[V2_MAX_PACKET];
        tp_addr to;
        size_t n;
        tp_endpoint *ep = v2srv_endpoint(w->v);
        (void)v2srv_poll(w->v, w->now);
        if (tp_endpoint_next_timeout(ep) <= w->now)
            tp_endpoint_on_timeout(ep, w->now);
        while ((n = tp_endpoint_send(ep, w->now, out, sizeof out, &to)) > 0)
            from_server(w, &to, out, n);
    }
    for (i = 0; i < w->n; i++) {
        person *p = &w->who[i];
        uint8_t out[V2_MAX_PACKET];
        tp_addr to;
        size_t n;
        tp_endpoint *ep;
        uint64_t t;
        if (i == turn && w->nbad)
            flood(w);
        if (p->c == NULL || p->next > w->now)
            continue;
        ep = v2c_endpoint(p->c);
        if (tp_endpoint_next_timeout(ep) <= w->now)
            tp_endpoint_on_timeout(ep, w->now);
        p->next = v2c_poll(p->c, w->now);
        while ((n = tp_endpoint_send(ep, w->now, out, sizeof out, &to)) > 0)
            post(w, &p->a, &to, out, n);
        t = tp_endpoint_next_timeout(ep);
        if (t < p->next)
            p->next = t;
    }
    if (turn == w->n && w->nbad) /* after the last one, or there is nobody */
        flood(w);
}

static void run(net *w, uint64_t us)
{
    uint64_t end = w->now + us;
    while (w->now < end)
        step(w);
}

static size_t online(const net *w)
{
    size_t i, n = 0;
    for (i = 0; i < w->n; i++)
        n += v2c_online(w->who[i].c) != 0;
    return n;
}

/* Until everybody is online with this server, at most us. How long it took, in ms. */
static long long until_all(net *w, uint64_t us)
{
    uint64_t from = w->now;
    size_t i = 0;
    while (w->now - from < us && i < w->n) {
        step(w);
        while (i < w->n && w->who[i].online && v2c_online(w->who[i].c))
            i++;
    }
    return (long long)((w->now - from) / 1000u);
}

/* The process goes and another takes its place: nothing is left but the key,
 * and nobody's address is known. */
static void restart(net *w)
{
    size_t i;
    v2srv_stop(w->v);
    serve(w);
    for (i = 0; i < w->n; i++)
        w->who[i].online = w->who[i].resumed = 0;
}

static void attack(net *w, size_t addresses, double per_s)
{
    size_t i;
    w->bad = calloc(addresses, sizeof *w->bad);
    if (w->bad == NULL)
        abort();
    for (i = 0; i < addresses; i++)
        w->bad[i].a = bad_address(i);
    w->nbad = addresses;
    w->flood_per_s = per_s;
}

static size_t all_resumed(const net *w)
{
    size_t i, n = 0;
    for (i = 0; i < w->n; i++)
        n += w->who[i].resumed == 1 && w->who[i].failed == 0;
    return n;
}

/* ---- people behind one address ---------------------------------------------- */

static void test_one_address(void)
{
    net w;
    size_t i, n, wrong = 0;
    long long ms;
    v2srv_stats st;
    pwg_stats g;

    T_CASE("rush: 300 people behind one address log in within the first second after a restart");
    net_init(&w, 430, 1);
    serve(&w);
    for (i = 0; i < 300; i++) {
        (void)arrive(&w, shared_address(i), 2000 + (int)i, "pw");
        if (i % 15 == 14)
            run(&w, 50 * MS);
    }
    ms = until_all(&w, 30 * SEC);
    T_EQ_INT((long long)online(&w), 300);
    for (i = 0; i < 300; i++)
        T_EQ_INT(w.who[i].failed + w.who[i].offline, 0); /* nor refused for a while */
    T_ASSERT(ms <= 5000);
    printf("  300 people behind one address: all online %lld ms after the last one came\n", ms);

    T_CASE("rush: and they come back in the same second after another one");
    restart(&w);
    ms = until_all(&w, 60 * SEC);
    T_EQ_INT((long long)online(&w), 300);
    T_EQ_INT((long long)all_resumed(&w), 300);
    printf("  they resume: all back %lld ms after the restart\n", ms);

    T_CASE("rush: wrong passwords from there stay limited, right ones go on");
    n = w.n;
    for (i = 0; i < 130; i++)
        (void)arrive(&w, shared_address(n + i), 5000 + (int)i, "no");
    run(&w, 5 * SEC);
    for (i = n; i < w.n; i++) {
        T_EQ_INT(w.who[i].failed, 1);
        wrong += w.who[i].code == V2_EC_AUTH_FAILED;
    }
    T_ASSERT(wrong >= 110 && wrong <= 114); /* a hundred first ones and ten, and what came back meanwhile */
    v2srv_get_stats(w.v, &st);
    pwg_get_stats(w.v->guard, &g);
    T_EQ_INT((long long)g.refused_address, (long long)(130u - wrong));
    T_EQ_INT((long long)st.sessions, 300);
    net_free(&w);
}

/* The next to arrive from 192.0.3.n (like shared_address, their number is the port). */
static person *arrive_from(net *w, unsigned n, int cid, const char *pw)
{
    tp_addr a = shared_address(w->n);
    a.ip[2] = 3;
    a.ip[3] = (uint8_t)n;
    return arrive(w, a, cid, pw);
}

/* One account, guessed at from many addresses. */
static void test_account(void)
{
    net w;
    size_t i, refused = 0, checked = 0;
    person *p;
    pwg_stats st;
    T_CASE("rush: a password guessed at from many addresses, while its owner logs in");
    net_init(&w, 200, 8);
    serve(&w);
    p = arrive(&w, shared_address(w.n), 1000, "pw");
    run(&w, 1 * SEC);
    T_EQ_INT(p->online, 1);
    for (i = 0; i < 80; i++) { /* eight from each of ten addresses */
        (void)arrive_from(&w, (unsigned)(i / 8), 1000, "no");
        run(&w, 50 * MS);
    }
    run(&w, 4 * SEC);
    for (i = 1; i <= 80; i++) {
        T_EQ_INT(w.who[i].failed, 1);
        checked += w.who[i].code == V2_EC_AUTH_FAILED;
        refused += w.who[i].code == V2_EC_SERVER_FULL;
    }
    pwg_get_stats(w.v->guard, &st);
    T_EQ_INT((long long)(checked + refused), 80);
    T_EQ_INT((long long)st.refused_account, (long long)refused);
    T_ASSERT(checked >= 50 && checked <= 51); /* three of each address, 20 more, and one every 20 s */
    p = arrive_from(&w, 9, 1000, "pw"); /* the right one from there: not looked at, the same answer */
    run(&w, 1 * SEC);
    T_EQ_INT(p->failed, 1);
    T_EQ_INT(p->code, V2_EC_SERVER_FULL);
    for (i = 0; i < 4; i++) { /* its owner at home, mistyping, and then not */
        p = arrive(&w, shared_address(w.n), 1000, i < 3 ? "no" : "pw");
        run(&w, 1 * SEC);
        T_EQ_INT(p->code, i < 3 ? V2_EC_AUTH_FAILED : 0);
        T_EQ_INT(p->online, i == 3);
    }
    p = arrive(&w, own_address(w.n), 1000, "pw"); /* in a hotel */
    run(&w, 1 * SEC);
    T_EQ_INT(p->online, 1);
    p = arrive_from(&w, 9, 1001, "pw"); /* somebody else, where the attacker is */
    run(&w, 1 * SEC);
    T_EQ_INT(p->online, 1);
    net_free(&w);
}

/* One address that connects 200 times a second, to a server that has 100 a
 * second for everybody: so many got as far as a handshake. */
static unsigned long long handshakes_of_one(size_t max_per_ip, unsigned login_burst, v2srv_stats *st)
{
    net w;
    tp_endpoint_stats es;
    size_t i;
    net_init(&w, 200, 7);
    w.cfg.max_per_ip = max_per_ip;
    w.cfg.login_burst = login_burst;
    w.cfg.handshakes_per_s = 100.0;
    serve(&w);
    for (i = 0; i < 200; i++) { /* refused at once, and gone a few round trips later */
        (void)arrive(&w, shared_address(i), 2000 + (int)i, "no");
        step(&w);
    }
    run(&w, 150 * MS);
    v2srv_get_stats(w.v, st);
    tp_endpoint_get_stats(v2srv_endpoint(w.v), &es);
    T_EQ_INT((long long)st->max_sessions, V2SRV_MAX_SESSIONS_DEFAULT);
    net_free(&w);
    return es.handshakes_started;
}

static void test_options(void)
{
    v2srv_stats st;
    unsigned long long n;
    T_CASE("rush: the handshakes of one address follow --v2-max-per-ip, and both options switch the limit off");
    n = handshakes_of_one(40, 10, &st);
    T_ASSERT(n >= 80 && n < 200); /* twice as many at once, and 10 a second; then it comes last */
    T_ASSERT(st.hs_address_rate >= 1);
    n = handshakes_of_one(100, 10, &st);
    T_ASSERT(n >= 130);
    T_EQ_INT((long long)(st.hs_address_rate + st.refused_per_ip_hs + st.refused_per_ip), 0);
    n = handshakes_of_one(0, 10, &st);
    T_ASSERT(n >= 130);
    T_EQ_INT((long long)(st.hs_address_rate + st.refused_per_ip_hs + st.refused_per_ip), 0);
    n = handshakes_of_one(40, 0, &st);
    T_ASSERT(n >= 130);
    T_EQ_INT((long long)(st.hs_address_rate + st.refused_per_ip_hs + st.refused_per_ip), 0);
}

/* ---- everybody ---------------------------------------------------------------- */

#define ALONE 2000u
#define TOGETHER ((size_t)300)

static void everybody(net *w, size_t alone, size_t together)
{
    size_t i;
    for (i = 0; i < alone; i++)
        (void)arrive(w, own_address(i), 10000 + (int)i, "pw");
    for (i = 0; i < together; i++)
        (void)arrive(w, shared_address(alone + i), 20000 + (int)i, "pw");
}

static void test_everybody(void)
{
    net w;
    long long ms;
    size_t i;

    T_CASE("rush: 2,000 addresses and one that is full come back in one second");
    net_init(&w, ALONE + TOGETHER, 2);
    serve(&w);
    everybody(&w, ALONE, TOGETHER);
    ms = until_all(&w, 60 * SEC);
    T_EQ_INT((long long)online(&w), (long long)w.n);
    printf("  %u new sessions at once: all online after %lld ms\n", (unsigned)w.n, ms);
    run(&w, 2 * SEC); /* everybody has a token */
    restart(&w);
    ms = until_all(&w, 60 * SEC);
    T_EQ_INT((long long)all_resumed(&w), (long long)w.n);
    T_ASSERT(ms <= 20000); /* a token lives for 120 s */
    printf("  after a restart: all back after %lld ms (3,000 of them until a client notices)\n", ms);

    T_CASE("rush: the same when what they send first is lost");
    restart(&w);
    w.lost_until = w.now + 5 * SEC;
    ms = until_all(&w, 60 * SEC);
    T_EQ_INT((long long)all_resumed(&w), (long long)w.n);
    T_ASSERT(ms <= 25000);
    printf("  with everything lost for 5 s: all back after %lld ms\n", ms);
    for (i = 0; i < w.n; i++)
        T_EQ_INT(w.who[i].failed, 0);
    net_free(&w);
}

static void test_everybody_attacked(void)
{
    net w;
    long long ms;
    size_t i;

    T_CASE("rush: and the same while others flood the server with handshakes");
    net_init(&w, ALONE + TOGETHER, 3);
    serve(&w);
    everybody(&w, ALONE, TOGETHER);
    (void)until_all(&w, 60 * SEC);
    T_EQ_INT((long long)online(&w), (long long)w.n);
    run(&w, 2 * SEC);
    attack(&w, 2000, 5000.0);
    run(&w, 2 * SEC); /* they all have cookies; whoever is online stays so */
    T_EQ_INT((long long)online(&w), (long long)w.n);
    for (i = 0; i < w.n; i++)
        T_EQ_INT(w.who[i].offline, 0);
    restart(&w);
    for (i = 0; i < w.nbad; i++)
        w.bad[i].token_len = 0; /* cookies of the old server */
    ms = until_all(&w, 100 * SEC);
    T_EQ_INT((long long)all_resumed(&w), (long long)w.n);
    T_ASSERT(ms <= 30000); /* 48 s without an order (tp_config.known) */
    printf("  under a flood of 5,000 handshakes/s from 2,000 addresses: all back after %lld ms\n", ms);
    net_free(&w);
}

/* The flood goes on for a while, and then n come, one every 200 ms. */
static void come_in(net *w, size_t n, tp_addr (*address)(size_t))
{
    size_t i;
    run(w, 8 * SEC);
    for (i = 0; i < n; i++) {
        (void)arrive(w, address(i), 3000 + (int)i, "pw");
        run(w, 200 * MS);
    }
    run(w, SEC);
    for (i = 0; i < n; i++) {
        T_EQ_INT(w->who[i].online, 1);
        T_EQ_INT(w->who[i].failed + w->who[i].offline, 0);
    }
}

static void test_known_flood(void)
{
    net w;
    size_t i;
    T_CASE("rush: addresses that somebody made known first keep nobody out who is new");
    net_init(&w, 10, 61);
    serve(&w);
    attack(&w, 60, 2000.0);
    for (i = 0; i < 60; i++) {
        char ip[32];
        const uint8_t *a = w.bad[i].a.ip;
        snprintf(ip, sizeof ip, "%u.%u.%u.%u", a[0], a[1], a[2], a[3]);
        pwg_known(w.v->guard, 100 + (int)i / 10, ip, (long long)(w.now / 1000u));
        T_EQ_INT(pwg_seen(w.v->guard, a, 4, (long long)(w.now / 1000u)), 1);
    }
    come_in(&w, 10, own_address);
    net_free(&w);

    T_CASE("rush: somebody at a shared address who connects without end keeps the others there out of nothing");
    net_init(&w, 10, 62);
    serve(&w);
    attack(&w, 1, 1000.0);
    w.bad[0].a = shared_address(30000);
    come_in(&w, 10, shared_address);
    net_free(&w);
}

/* ---- connections that do not log in ------------------------------------------- */

static void on_silent(void *ud, const tp_event *ev)
{
    silent *s = ud;
    s->up |= ev->type == TP_EV_ESTABLISHED;
    if (ev->type == TP_EV_CLOSED) {
        s->closed = 1;
        s->c = NULL;
    }
}

static void silent_open(net *w, silent *s, tp_addr a)
{
    tp_config tc;
    tp_peer peer;
    memset(s, 0, sizeof *s);
    s->a = a;
    tp_config_default(&tc);
    tc.max_conns = 1;
    noise_keypair_generate(&tc.static_key);
    tc.on_event = on_silent;
    tc.ud = s;
    s->ep = tp_endpoint_new(&tc, w->now);
    memset(&peer, 0, sizeof peer);
    peer.addr = w->saddr;
    memcpy(peer.pub, w->cfg.key.pub, 32);
    s->c = tp_endpoint_connect(s->ep, w->now, &peer, 1, "", 0, NULL, 0, NULL);
    T_ASSERT(s->c != NULL);
    if (w->nmute == 0)
        w->mute = s;
    w->nmute++;
}

/* Without the network's delay: what the server has for one of them now. */
static void silent_run(net *w, silent *s, size_t n)
{
    uint8_t out[V2_MAX_PACKET];
    tp_addr to;
    size_t len, i;
    tp_endpoint *ep = v2srv_endpoint(w->v);
    int more = 1;
    while (more) {
        more = 0;
        for (i = 0; i < n; i++) {
            if (tp_endpoint_next_timeout(s[i].ep) <= w->now)
                tp_endpoint_on_timeout(s[i].ep, w->now);
            while ((len = tp_endpoint_send(s[i].ep, w->now, out, sizeof out, &to)) > 0) {
                tp_endpoint_receive(ep, w->now, &s[i].a, out, len);
                more = 1;
            }
        }
        while ((len = tp_endpoint_send(ep, w->now, out, sizeof out, &to)) > 0) {
            for (i = 0; i < n; i++)
                if (tp_addr_eq(&s[i].a, &to))
                    break;
            if (i < n)
                tp_endpoint_receive(s[i].ep, w->now, &w->saddr, out, len);
            else
                from_server(w, &to, out, len);
            more = 1;
        }
    }
}

static void test_silent(void)
{
    enum { N = 1100 };
    net w;
    silent *s = calloc(N, sizeof *s);
    size_t i, up = 0, first_gone = 0, last_gone = 0;
    v2srv_stats st;
    if (s == NULL)
        abort();

    T_CASE("rush: of the connections that say nothing the oldest go, and nobody else");
    net_init(&w, 8, 4);
    serve(&w);
    (void)arrive(&w, own_address(0), 3000, "pw");
    T_ASSERT(until_all(&w, 5 * SEC) < 1000);
    T_EQ_INT((long long)w.v->quiet_max, 1024);
    for (i = 0; i < N; i++) {
        silent_open(&w, &s[i], bad_address(i));
        silent_run(&w, s + i, 1);
        up += s[i].up != 0;
        if (i % 3 == 2) {
            step(&w); /* 600 a second: no more than the server takes from new addresses */
            silent_run(&w, s, i + 1);
        }
    }
    v2srv_get_stats(w.v, &st);
    T_ASSERT(up > 1024);
    T_ASSERT(w.v->nquiet <= 1024);
    T_EQ_INT((long long)st.quiet_ended, (long long)(up - w.v->nquiet));
    (void)arrive(&w, own_address(1), 3001, "pw");
    T_ASSERT(until_all(&w, 5 * SEC) < 1000);
    for (i = 0; i < 10; i++) {
        step(&w);
        silent_run(&w, s, N);
    }
    for (i = 0; i < 20; i++)
        first_gone += s[i].closed != 0;
    for (i = N - 20; i < N; i++)
        last_gone += s[i].closed != 0;
    T_EQ_INT((long long)first_gone, 20);
    T_EQ_INT((long long)last_gone, 0);
    T_EQ_INT(w.who[0].offline, 0);
    for (i = 0; i < N; i++)
        tp_endpoint_free(s[i].ep);
    w.nmute = 0;
    net_free(&w);

    T_CASE("rush: from one address only as many as may be online there, and its people still get in");
    net_init(&w, 20, 5);
    w.cfg.max_per_ip = 16;
    serve(&w);
    for (i = 0; i < 30; i++) {
        silent_open(&w, &s[i], shared_address(100 + i));
        silent_run(&w, s, i + 1);
        run(&w, 100 * MS);
        silent_run(&w, s, i + 1);
    }
    T_EQ_INT((long long)w.v->nquiet, 16);
    (void)arrive(&w, shared_address(0), 3000, "pw");
    T_ASSERT(until_all(&w, 5 * SEC) < 1000);
    /* Nor do they count towards the 32 from which on nobody there is answered:
     * one too many hears why, and comes in when somebody leaves. */
    for (i = 1; i < 16; i++)
        (void)arrive(&w, shared_address(i), 3000 + (int)i, "pw");
    T_ASSERT(until_all(&w, 5 * SEC) < 1000);
    T_EQ_INT((long long)w.v->nquiet, 15); /* the oldest made room for those 15 */
    (void)arrive(&w, shared_address(16), 3016, "pw");
    run(&w, SEC);
    v2srv_get_stats(w.v, &st);
    T_EQ_INT((long long)st.refused_per_ip_hs, 0);
    T_EQ_INT((long long)st.refused_per_ip, 1);
    v2c_stop(w.who[3].c, w.now);
    w.who[3].next = 0;
    run(&w, 8 * SEC);
    T_ASSERT(v2c_online(w.who[16].c));
    T_EQ_INT(w.who[16].failed, 0);
    for (i = 0; i < 30; i++)
        tp_endpoint_free(s[i].ep);
    net_free(&w);

    T_CASE("rush: a client that is sent elsewhere and leaves without a login has done nothing wrong");
    net_init(&w, 256, 6);
    serve(&w);
    for (i = 0; i < 200; i++) {
        silent_open(&w, &s[i], shared_address(500 + i));
        silent_run(&w, s + i, 1);
        if (s[i].c != NULL)
            tp_conn_close(s[i].c, TP_CLOSE_NORMAL, "");
        silent_run(&w, s + i, 1);
        if (i % 4 == 3)
            run(&w, 20 * MS);
    }
    T_EQ_INT((long long)w.v->nquiet, 0);
    for (i = 0; i < 200; i++) {
        T_EQ_INT(s[i].up, 1);
        tp_endpoint_free(s[i].ep);
    }
    w.nmute = 0;
    for (i = 0; i < 200; i++)
        (void)arrive(&w, shared_address(i), 4000 + (int)i, "pw");
    T_ASSERT(until_all(&w, 30 * SEC) < 10000);
    T_EQ_INT((long long)online(&w), 200);
    net_free(&w);
    free(s);
}

/* Before its LOGIN a connection may send 8 KiB, all together: what is beyond
 * that is not read. Here it tells its name again and again. */
static void test_silent_much(void)
{
    net w;
    silent s;
    v2_msg m;
    buf b;
    int i;
    size_t read = 0;
    T_CASE("rush: of whoever does not log in, no more than 8 KiB is read");
    net_init(&w, 1, 7);
    serve(&w);
    silent_open(&w, &s, bad_address(0));
    silent_run(&w, &s, 1);
    T_EQ_INT(s.up, 1);
    buf_init(&b, V2_MSG_MAX);
    for (i = 1; i <= 400; i++) {
        char name[32];
        snprintf(name, sizeof name, "%030d", i);
        v2_msg_init(&m, V2_MSG_CLIENT_INFO);
        m.u.client_info.name = slice_cstr(name);
        m.u.client_info.cid = 3000;
        m.u.client_info.version = 1;
        buf_reset(&b);
        T_EQ_INT(v2_msg_encode(&b, &m), V2_MSG_OK);
        T_EQ_INT(tp_conn_send_message(s.c, b.p, b.len), 0);
        w.now += 5 * MS;
        silent_run(&w, &s, 1);
        T_ASSERT(w.v->quiet_head != NULL);
        read += w.v->quiet_head != NULL && strcmp(w.v->quiet_head->client_name, name) == 0;
    }
    T_EQ_INT((long long)read, (long long)(8192u / (b.len + 1u))); /* one byte says how long it is */
    buf_free(&b);
    tp_endpoint_free(s.ep);
    w.nmute = 0;
    net_free(&w);
}

/* Time goes by, for the first n of them too. */
static void run_silent(net *w, silent *s, size_t n, uint64_t us)
{
    uint64_t end = w->now + us;
    while (w->now < end) {
        step(w);
        silent_run(w, s, n);
    }
}

/* Whoever connects and says nothing does not keep a server awake that has
 * nobody on it, and does not find it half asleep when they do log in. */
static void test_silent_rest(void)
{
    enum { N = 40 };
    net w;
    silent s[N];
    size_t i, closed = 0;
    uint64_t n, next;
    long long most;

    T_CASE("rush: strangers who say nothing do not wake a server that nobody is on");
    net_init(&w, 4, 41);
    w.cfg.rest = 1;
    serve(&w);
    run(&w, 10 * SEC);
    T_EQ_INT(v2srv_resting(w.v), 1);
    n = v2srv_tick_last(w.v);
    most = (long long)w.cfg.login_timeout_ms;
    for (i = 0; i < 20; i++) {
        silent_open(&w, &s[i], bad_address(i));
        run_silent(&w, s, i + 1, 100 * MS);
        T_EQ_INT(s[i].up, 1);
        T_EQ_INT(v2srv_resting(w.v), 1);
        next = v2srv_poll(w.v, w.now) - w.now;
        T_ASSERT(next >= 500 * MS && next <= (uint64_t)most * MS + SEC); /* one wakeup for it, not one a tick */
        run_silent(&w, s, i + 1, 2900 * MS);
    }
    T_EQ_INT((long long)v2srv_tick_last(w.v), (long long)n);
    T_ASSERT(w.v->nquiet > 0 && w.v->nquiet <= (size_t)most / 3000u + 2u); /* each one's time is over as ever */
    run_silent(&w, s, 20, (uint64_t)most * MS + 3 * SEC);
    for (i = 0; i < 20; i++)
        closed += s[i].closed != 0;
    T_EQ_INT((long long)closed, 20);
    T_ASSERT(w.v->all == NULL && w.v->closing == NULL && w.v->nquiet == 0 && w.v->nhello == 0);
    T_EQ_INT(v2srv_resting(w.v), 1);
    T_EQ_INT((long long)v2srv_tick_last(w.v), (long long)n);

    T_CASE("rush: somebody who logs in among them is served as ever, and it sleeps again after them");
    for (; i < 25; i++)
        silent_open(&w, &s[i], bad_address(i));
    run_silent(&w, s, i, SEC);
    (void)arrive(&w, own_address(0), 3000, "pw");
    run_silent(&w, s, i, SEC);
    T_ASSERT(v2c_online(w.who[0].c));
    T_EQ_INT(v2srv_resting(w.v), 0);
    n = v2srv_tick_last(w.v);
    run_silent(&w, s, i, 10 * SEC);
    n = v2srv_tick_last(w.v) - n;
    T_ASSERT(n >= 295 && n <= 305);
    v2c_stop(w.who[0].c, w.now);
    w.who[0].next = 0;
    for (; i < 30; i++) {
        silent_open(&w, &s[i], bad_address(i));
        run_silent(&w, s, i + 1, 2 * SEC);
    }
    T_EQ_INT(v2srv_resting(w.v), 1);
    T_ASSERT(w.v->nquiet > 0);
    for (; i-- > 0;)
        tp_endpoint_free(s[i].ep);
    w.nmute = 0;
    net_free(&w);
}

void suite_v2srv_rush(void)
{
    log_level was = log_get_level();
    log_set_level(LOG_ERROR); /* a line for each of thousands of logins */
    test_one_address();
    test_account();
    test_options();
    test_silent();
    test_silent_much();
    test_silent_rest();
    test_everybody();
    test_everybody_attacked();
    test_known_flood();
    log_set_level(was);
}

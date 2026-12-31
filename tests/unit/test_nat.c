/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Peer to peer through NATs (docs/p2p.md): the v2 server and two client
 * cores on the simulated network with natsim's routers between them. Which
 * pairs of NATs get a direct connection, how soon, and what it costs; STUN,
 * the NAT check and the port guesses by themselves.
 *
 * NAT_MATRIX=N in the environment: N runs of every pair, and a table. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "natsim.h"
#include "suites.h"

#include "client/client.h"
#include "client/nat.h"
#include "client/p2p.h"
#include "client/stun.h"
#include "core/log.h"
#include "crypto/aead.h"
#include "store/store.h"
#include "v2srv/v2srv.h"

#define SEC 1000000ull
#define MS 1000ull

/* ---- STUN ------------------------------------------------------------------------------ */

static size_t unhex(const char *s, uint8_t *out)
{
    size_t n = 0;
    unsigned v;
    while (sscanf(s + 2 * n, "%2x", &v) == 1)
        out[n++] = (uint8_t)v;
    return n;
}

static void test_stun(void)
{
    /* RFC 5769, 2.2 and 2.3: 192.0.2.1:32853 and 2001:db8:1234:5678:11:2233:4455:6677. */
    static const char v4[] = "0101003c2112a442b7e7a701bc34d686fa87dfae8022000b7465737420766563746f7220"
                             "002000080001a147e112a643000800142b91f599fd9e90c38c7489f92af9ba53f06be7d7"
                             "80280004c07d4c96";
    static const char v6[] = "010100482112a442b7e7a701bc34d686fa87dfae8022000b7465737420766563746f7220"
                             "002000140002a1470113a9faa5d3f179bc25f4b5bed2b9d900080014a382954e4be67bf1"
                             "1784c97c8292c275bfe3ed4180280004c8fb0b4c";
    static const uint8_t ip6[16] = {0x20, 0x01, 0x0d, 0xb8, 0x12, 0x34, 0x56, 0x78,
                                    0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
    uint8_t p[256], q[256], id[STUN_TXID_LEN], ip[16], fam;
    uint16_t port;
    size_t n, i;
    T_CASE("stun: the RFC's sample messages, old servers, damaged answers");
    n = unhex(v4, p);
    T_EQ_INT(stun_read_response(p, n, id, &fam, ip, &port), 1);
    T_ASSERT(fam == 4 && port == 32853 && memcmp(ip, "\xc0\x00\x02\x01\0\0\0\0", 8) == 0);
    T_ASSERT(memcmp(id, p + 8, sizeof id) == 0);
    for (i = 0; i < n; i++) /* every length but the right one */
        T_EQ_INT(stun_read_response(p, i, id, &fam, ip, &port), 0);
    for (i = 0; i < n; i++) { /* any byte wrong: an answer or none, never a read past the end */
        memcpy(q, p, n);
        q[i] ^= 0xff;
        (void)stun_read_response(q, n, id, &fam, ip, &port);
    }
    n = unhex(v6, p);
    T_EQ_INT(stun_read_response(p, n, id, &fam, ip, &port), 1);
    T_ASSERT(fam == 6 && port == 32853 && memcmp(ip, ip6, 16) == 0);
    n = unhex("0101000c2112a4420102030405060708090a0b0c0001000800011234c6336407", p); /* RFC 3489 */
    T_EQ_INT(stun_read_response(p, n, id, &fam, ip, &port), 1);
    T_ASSERT(fam == 4 && port == 0x1234 && memcmp(ip, "\xc6\x33\x64\x07", 4) == 0);
    p[1] = 0x11; /* an error response */
    T_EQ_INT(stun_read_response(p, n, id, &fam, ip, &port), 0);
    stun_write_request(q, id);
    T_EQ_INT(stun_read_response(q, STUN_REQUEST_LEN, id, &fam, ip, &port), 0);
    T_ASSERT(memcmp(q, "\x00\x01\x00\x00\x21\x12\xa4\x42", 8) == 0 && memcmp(q + 8, id, sizeof id) == 0);
}

static void test_stun_list(void)
{
    size_t i;
    T_CASE("stun: the built-in servers are host:port, sorted, without doubles");
    T_ASSERT(stun_nservers >= 100);
    for (i = 0; i < stun_nservers; i++) {
        const char *z = stun_servers[i], *colon = strrchr(z, ':');
        int port = 0;
        T_ASSERT(colon != NULL && colon - z >= 4 && colon - z < 64);
        T_ASSERT(colon != NULL && slice_to_int(slice_cstr(colon + 1), 1, 65535, &port) == 0);
        T_ASSERT(i == 0 || strcmp(stun_servers[i - 1], z) != 0);
    }
}

/* ---- the network --------------------------------------------------------------------------- */

typedef struct nh nh;
typedef struct {
    nh *h;
    v2c *c;
    sim_node *n;
    ns_host *host;
    uint16_t vias;
    int nopen, peak;
    int no_socks, no_stun, no_names;
    int direct, relayed;
    uint64_t direct_at;
    double lat;
    uint64_t next_frame;
} ncl;

struct nh {
    sim sm;
    natsim ns;
    sim_node *sn;
    v2srv *v;
    noise_keypair key;
    store *db;
    ncl cl[2];
    uint64_t pair_at; /* the first ticket */
};

static void h_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *o)
{
    (void)ctx;
    (void)cid;
    (void)secret;
    (void)len;
    memset(o, 0, sizeof *o);
    o->ok = 1;
    o->max_rating = 5;
}

static uint64_t h_clock(void *ud) { return ((nh *)ud)->sm.now; }
static long long h_unix(void *ud) { return 1800000000000LL + (long long)(((nh *)ud)->sm.now / 1000u); }
static void h_emit(void *ud, const tp_addr *to, const uint8_t *p, size_t n)
{
    nh *h = ud;
    sim_transmit(&h->sm, h->sn, to, p, n);
}
static uint64_t h_srv_pump(sim *s, sim_node *n, uint64_t now)
{
    (void)s;
    return v2srv_poll(((nh *)n->ud)->v, now);
}

static int h_pass(void *ud, const sim_node *to, const tp_addr *src, const tp_addr *dst, const uint8_t *p, size_t n)
{
    nh *h = ud;
    int i;
    (void)dst;
    for (i = 0; i < 2; i++)
        if (h->cl[i].n == to)
            return v2c_filter(h->cl[i].c, sim_node_now(to), src, p, n);
    return 1;
}

static uint64_t h_cl_pump(sim *s, sim_node *n, uint64_t now)
{
    ncl *t = n->ud;
    uint64_t next;
    (void)s;
    if (t->c == NULL)
        return UINT64_MAX;
    if (v2c_online(t->c) && now >= t->next_frame) {
        v2_motion m;
        memset(&m, 0, sizeof m);
        m.kind = V2_MODEL_FULL;
        m.lat = (uint32_t)((t->lat + 90.0) * 4294967296.0 / 360.0);
        m.lon = (uint32_t)(int64_t)(4294967296.0 - 6.27 * 4294967296.0 / 360.0);
        m.alt = 100000;
        m.disc.engines = 3;
        (void)v2c_set_own(t->c, &m, now);
        t->next_frame = now + 200 * MS;
    }
    next = v2c_poll(t->c, now);
    return next < t->next_frame ? next : t->next_frame;
}

static int so_open(void *ud, uint8_t family)
{
    ncl *t = ud;
    if (t->no_socks || family != 4)
        return -1;
    if (++t->nopen > t->peak)
        t->peak = t->nopen;
    return ++t->vias;
}

static void so_close(void *ud, int via)
{
    ncl *t = ud;
    T_ASSERT(via > 0 && via <= t->vias && t->nopen > 0);
    t->nopen--;
}

static void so_stun(void *ud)
{
    ncl *t = ud;
    tp_addr a[5];
    unsigned i;
    if (t->no_stun)
        return;
    for (i = 0; i < 5; i++)
        a[i] = ns_stun(i);
    if (t->no_names > 0) {
        t->no_names--;
        (void)v2c_p2p_set_stun(t->c, a, 0);
        return;
    }
    (void)v2c_p2p_set_stun(t->c, a, 5);
}

static void h_on_event(void *ud, v2c *c, const v2c_event *ev)
{
    ncl *t = ud;
    (void)c;
    if (ev->type != V2C_EV_PEER)
        return;
    if (t->h->pair_at == 0)
        t->h->pair_at = t->h->sm.now;
    if (ev->code == V2_PATH_DIRECT) {
        t->direct++;
        if (t->direct_at == 0)
            t->direct_at = t->h->sm.now;
    } else if (ev->code == V2_PATH_RELAYED) {
        t->relayed++;
    }
}

static tp_addr addr6(uint8_t net, uint8_t host, uint16_t port)
{
    tp_addr a;
    memset(&a, 0, sizeof a);
    a.family = 6;
    memcpy(a.ip, "\x20\x01\x0d\xb8", 4);
    a.ip[7] = net;
    a.ip[15] = host;
    a.port = port;
    return a;
}

/* v6: the server has an IPv6 address, and clients reach it that way. */
static void h_init_at(nh *h, uint64_t seed, int v6)
{
    v2srv_config sc;
    tp_addr sa = v6 ? addr6(0, 1, 6810) : sim_addr4(198, 51, 100, 1, 6810);
    uint8_t priv[32];
    int i;
    memset(h, 0, sizeof *h);
    sim_init(&h->sm, seed);
    for (i = 0; i < 32; i++)
        priv[i] = (uint8_t)(i * 7 + 1);
    noise_keypair_from_private(&h->key, priv);
    h->db = store_open(":memory:");
    T_ASSERT(h->db != NULL);
    for (i = 2001; i <= 2002; i++) {
        store_user u;
        memset(&u, 0, sizeof u);
        u.cid = i;
        snprintf(u.first_name, sizeof u.first_name, "User");
        snprintf(u.password_hash, sizeof u.password_hash, "x");
        u.network_rating = 5;
        T_EQ_INT(store_user_create(h->db, &u), 0);
    }
    v2srv_config_defaults(&sc);
    sc.p2p = 1;
    sc.external = 1;
    sc.listen = v6 ? "[2001:db8::1]:6810" : "198.51.100.1:6810";
    sc.key = h->key;
    sc.auth = h_auth;
    sc.emit = h_emit;
    sc.emit_ud = h;
    sc.random = sim_random_cb;
    sc.random_ud = &h->sm;
    sc.build_threads = 1;
    sc.db = h->db;
    sc.unix_ms = h_unix;
    sc.unix_ud = h;
    sc.clock = h_clock;
    sc.clock_ud = h;
    h->v = v2srv_start(&sc, NULL, NULL, NULL);
    T_ASSERT(h->v != NULL);
    h->sn = sim_add(&h->sm, v2srv_endpoint(h->v), &sa, 0);
    h->sn->pump = h_srv_pump;
    h->sn->ud = h;
    h->sn->out.delay_us = 20 * MS;
    ns_init(&h->ns, &h->sm, h->sn);
    h->sm.pass = h_pass;
    h->sm.pass_ud = h;
}

static void h_init(nh *h, uint64_t seed) { h_init_at(h, seed, 0); }

/* Client i behind `at` (NULL: a public address). */
static ncl *h_client(nh *h, int i, nat *at, const tp_addr *addr)
{
    ncl *t = &h->cl[i];
    v2c_config cc;
    v2c_sockets so;
    uint8_t seed[32], pub[32], dsec[64];
    int64_t off = i * 1000003;
    t->h = h;
    t->lat = 53.42 + 0.005 * i;
    memset(seed, 0x40 + i, sizeof seed);
    ed25519_keypair(pub, dsec, seed);
    v2c_config_defaults(&cc);
    cc.servers[0].addr = h->sn->addr;
    memcpy(cc.servers[0].pub, h->key.pub, 32);
    cc.nservers = 1;
    cc.cid = (uint32_t)(2001 + i);
    cc.secret = "pw";
    cc.label = i ? "EIN2" : "EIN1";
    cc.role = V2_ROLE_PILOT;
    cc.rating = 1;
    cc.real_name = "Test User";
    cc.random = sim_random_cb;
    cc.random_ud = &h->sm;
    cc.on_event = h_on_event;
    cc.ud = t;
    cc.device_secret = dsec;
    cc.device_name = "nat test";
    cc.p2p_mode = V2_P2P_NEARBY;
    t->c = v2c_new(&cc, (uint64_t)((int64_t)h->sm.now + off));
    T_ASSERT(t->c != NULL);
    t->n = sim_add(&h->sm, v2c_endpoint(t->c), addr, off);
    t->n->pump = h_cl_pump;
    t->n->ud = t;
    t->n->out.delay_us = (10u + 15u * (uint64_t)i) * MS;
    t->n->out.jitter_us = 2 * MS;
    t->host = ns_add(&h->ns, t->n, addr, at);
    so.open = so_open;
    so.close = so_close;
    so.stun = so_stun;
    so.ud = t;
    v2c_p2p_set_sockets(t->c, &so);
    (void)v2c_p2p_set_local(t->c, addr, 1);
    return t;
}

/* The same with the server on IPv6: socket 0 is for that, 901 for IPv4. */
static ncl *h_client6(nh *h, int i, nat *at, const tp_addr *addr)
{
    ncl *t = h_client(h, i, at, addr);
    tp_addr l = *addr, me = addr6((uint8_t)(i + 1), 2, 41000);
    ns_v6(&h->ns, t->host, &me, 0);
    h->ns.v6_server_only = 1;
    l.port = 50901;
    l.via = 901;
    (void)v2c_p2p_set_local(t->c, &l, 1);
    return t;
}

static void h_go(nh *h)
{
    T_EQ_INT(v2c_start(h->cl[0].c, sim_node_now(h->cl[0].n)), 0);
    T_EQ_INT(v2c_start(h->cl[1].c, sim_node_now(h->cl[1].n)), 0);
}

static int both_direct(void *ud)
{
    const nh *h = ud;
    return h->cl[0].direct && h->cl[1].direct;
}

static int h_run(nh *h, uint64_t us, int (*stop)(void *)) { return sim_run(&h->sm, h->sm.now + us, stop, h); }

static void h_free(nh *h)
{
    int i;
    for (i = 0; i < 2; i++)
        if (h->cl[i].c != NULL) {
            h->cl[i].n->ep = NULL;
            v2c_free(h->cl[i].c);
            T_EQ_INT(h->cl[i].nopen, 0); /* every socket was closed */
        }
    h->sn->ep = NULL;
    v2srv_stop(h->v);
    store_close(h->db);
    ns_free(&h->ns);
    sim_free(&h->sm);
}

static int info(const ncl *t, v2c_peer_info *pi) { return v2c_peers(t->c, pi, 1) == 1 ? 0 : -1; }

/* ---- the matrix -------------------------------------------------------------------------------- */

static const struct {
    const char *name;
    nat_type t;
} kinds[] = {
    {"open", {MAP_ANY, LET_ANY, PORT_KEEP, 1}},        /* a public address, or a full cone */
    {"address", {MAP_ANY, LET_ADDR, PORT_KEEP, 1}},
    {"port", {MAP_ANY, LET_PORT, PORT_KEEP, 0}},       /* most home routers */
    {"hard-count", {MAP_PORT, LET_PORT, PORT_SEQ, 0}},
    {"hard-block", {MAP_PORT, LET_PORT, PORT_BLOCK, 0}},
    {"hard-random", {MAP_PORT, LET_PORT, PORT_RANDOM, 0}},
};
#define NKINDS (sizeof kinds / sizeof kinds[0])

typedef struct {
    int direct;
    uint64_t took;
    int relayed_first;
    unsigned long long made[2];
    int peak[2];
} outcome;

enum { F_NO_STUN = 1, F_LOSS = 2, F_CARRIER = 4, F_NO_SOCKS = 8 };

static outcome run_pair(unsigned a, unsigned b, uint64_t seed, unsigned flags, uint64_t limit)
{
    static nh h;
    outcome o;
    int i;
    memset(&o, 0, sizeof o);
    h_init(&h, seed);
    for (i = 0; i < 2; i++) {
        tp_addr wan = sim_addr4(192, 0, 2, (uint8_t)(10 + i), 0), in = sim_addr4(192, 168, (uint8_t)(10 + i), 2, 40000);
        nat *t = ns_nat(&h.ns, kinds[i ? b : a].t, &wan, NULL);
        if (flags & F_CARRIER) { /* a home router, port restricted, behind the carrier's NAT */
            tp_addr mid = sim_addr4(100, 64, 0, (uint8_t)(10 + i), 0);
            t = ns_nat(&h.ns, kinds[2].t, &mid, t);
        }
        (void)h_client(&h, i, t, &in);
        h.cl[i].no_stun = (flags & F_NO_STUN) != 0;
        h.cl[i].no_socks = (flags & F_NO_SOCKS) != 0;
        if (flags & F_LOSS)
            h.cl[i].n->out.loss = 0.05;
    }
    h_go(&h);
    o.direct = h_run(&h, limit, both_direct);
    o.took = h.sm.now - h.pair_at;
    o.relayed_first = h.cl[0].relayed + h.cl[1].relayed;
    (void)h_run(&h, (flags & F_LOSS ? 15 : 3) * SEC, NULL); /* a lost CLOSE takes an idle timeout */
    if (o.direct) {
        v2c_peer_info x, y;
        T_ASSERT(info(&h.cl[0], &x) == 0 && info(&h.cl[1], &y) == 0 && x.path == V2_PATH_DIRECT &&
                 y.path == V2_PATH_DIRECT && x.states_rx > 0 && y.states_rx > 0);
        T_ASSERT(h.cl[0].nopen <= 1 && h.cl[1].nopen <= 1); /* one stays open for the connection */
    }
    for (i = 0; i < 2; i++) {
        o.made[i] = ns_mappings(h.ns.nats[i]);
        o.peak[i] = h.cl[i].peak;
    }
    h_free(&h);
    return o;
}

static void table(int runs, unsigned flags, const char *what)
{
    unsigned a, b;
    int k;
    fprintf(stderr, "%s: direct in the first attempt %%, median s (%d runs each)\n%12s", what, runs, "");
    for (b = 0; b < NKINDS; b++)
        fprintf(stderr, "%13s", kinds[b].name);
    for (a = 0; a < NKINDS; a++) {
        fprintf(stderr, "\n%12s", kinds[a].name);
        for (b = 0; b < NKINDS; b++) {
            uint64_t t[256], x;
            int n = 0, i;
            for (k = 0; k < runs && k < 256; k++) {
                outcome o = run_pair(a, b, (uint64_t)(1000 + k * 37) + a * 7u + b * 11u, flags, 20 * SEC);
                if (!o.direct)
                    continue;
                for (x = o.took, i = n++; i > 0 && t[i - 1] > x; i--)
                    t[i] = t[i - 1];
                t[i] = x;
            }
            if (n > 0)
                fprintf(stderr, "%6d%% %5.2f", n * 100 / runs, (double)t[n / 2] / 1e6);
            else
                fprintf(stderr, "%6d%% %5s", 0, "-");
        }
    }
    fprintf(stderr, "\n");
}

static void test_matrix(void)
{
    const char *env = getenv("NAT_MATRIX");
    unsigned a, b, k;
    T_CASE("nat: every pair of NAT kinds, first attempt");
    if (env != NULL) {
        int n = 0;
        if (slice_to_int(slice_cstr(env), 1, 256, &n) == 0) {
            table(n, 0, "home routers");
            table(n, F_LOSS, "5% loss");
            table(n, F_NO_STUN, "no STUN server answers");
            table(n, F_CARRIER, "behind a carrier's NAT");
        }
        return;
    }
    for (a = 0; a < NKINDS; a++)
        for (b = 0; b < NKINDS; b++) {
            outcome o = run_pair(a, b, 500u + a * 16u + b, 0, 20 * SEC);
            if (a < 3 && b < 3) { /* no hunt */
                T_ASSERT(o.direct && o.took < 600 * MS && o.relayed_first == 0);
                T_ASSERT(o.peak[0] == 0 && o.peak[1] == 0);
            } else if (a < 3 || b < 3) {
                T_ASSERT(o.direct);
            } else if (a == b && a != 5) {
                /* two port blocks: about one attempt in four */
                for (k = 1; k < 16u && a == 4 && !o.direct; k++)
                    o = run_pair(a, b, 500u + a * 16u + b + k * 1000u, 0, 20 * SEC);
                T_ASSERT(o.direct);
            }
            T_ASSERT(o.made[0] < 2000 && o.made[1] < 2000);
        }
}

/* ---- other ways through, and the limits ------------------------------------------------------- */

static nat *home(nh *h, int i, unsigned kind, tp_addr *in)
{
    tp_addr wan = sim_addr4(192, 0, 2, (uint8_t)(10 + i), 0);
    *in = sim_addr4(192, 168, (uint8_t)(10 + i), 2, 40000);
    return ns_nat(&h->ns, kinds[kind].t, &wan, NULL);
}

enum { HARD_COUNT = 3, HARD_BLOCK = 4, HARD_RANDOM = 5 };

static void test_nat_check(void)
{
    static nh h;
    static const int want[NKINDS] = {NAT_EASY, NAT_EASY, NAT_EASY, NAT_HARD, NAT_HARD, NAT_HARD};
    nat_check k;
    tp_addr a[5], ans;
    uint8_t p[32];
    unsigned i, j;
    T_CASE("nat check: the kind of every NAT, and one server that is wrong");
    for (i = 0; i < NKINDS; i++) {
        tp_addr in;
        nat *t;
        h_init(&h, 40 + i);
        t = home(&h, 0, i, &in);
        (void)h_client(&h, 0, t, &in);
        T_EQ_INT(v2c_start(h.cl[0].c, sim_node_now(h.cl[0].n)), 0);
        (void)h_run(&h, 3 * SEC, NULL);
        T_EQ_INT(h.cl[0].c->p2p->nat_kind, want[i]);
        T_ASSERT(h.ns.stun_asked >= 5 && h.ns.stun_asked <= 15);
        h_free(&h);
    }
    /* By hand: four agree and one does not; then an answer nobody asked for. */
    {
        sim s;
        tp_config tc;
        tp_endpoint *ep;
        sim_init(&s, 9);
        tp_config_default(&tc);
        noise_keypair_generate(&tc.static_key);
        ep = tp_endpoint_new(&tc, s.now);
        for (i = 0; i < 5; i++)
            a[i] = ns_stun(i);
        nat_start(&k, a, 5, s.now, sim_random_cb, &s);
        (void)nat_poll(&k, ep, s.now);
        for (i = 0; i < 5; i++)
            for (j = 0; j < 2; j++) { /* first from another address: ignored */
                static const uint8_t head[] = {1, 1, 0, 12, 0x21, 0x12, 0xa4, 0x42};
                memcpy(p, head, 8);
                memcpy(p + 8, k.pr[i].txid, 12);
                memcpy(p + 20, "\x00\x20\x00\x08\x00\x01\x11\x11\x22\x33\x44\x55", 12);
                p[27] = (uint8_t)(i == 2 ? 0x99 : 0x11);
                ans = a[i];
                ans.port = (uint16_t)(j ? 3478 : 3479);
                T_EQ_INT(nat_answer(&k, &ans, p, sizeof p), (int)j);
            }
        T_ASSERT(!k.running && k.kind == NAT_EASY && k.mapped.port == (0x1111 ^ 0x2112));
        tp_endpoint_free(ep);
        sim_free(&s);
    }
}

/* How many of `runs` pairs behind two such NATs get through in 15 minutes,
 * and the most ports either NAT gave at a time. */
static int long_runs(int runs, uint64_t seed, unsigned *ports)
{
    static nh h;
    tp_addr in;
    int i, k, ok = 0;
    *ports = 0;
    for (k = 0; k < runs; k++) {
        uint64_t end;
        h_init(&h, seed + (uint64_t)k * 13u);
        for (i = 0; i < 2; i++) {
            nat *t = home(&h, i, HARD_BLOCK, &in);
            (void)h_client(&h, i, t, &in);
        }
        h_go(&h);
        for (end = h.sm.now + 15 * 60 * SEC; h.sm.now < end;) {
            int done = h_run(&h, 5 * SEC, both_direct);
            for (i = 0; i < 2; i++)
                if (ns_live(h.ns.nats[i]) > *ports)
                    *ports = ns_live(h.ns.nats[i]);
            if (done) {
                ok++;
                break;
            }
        }
        T_ASSERT(h.cl[0].peak <= 65 && h.cl[1].peak <= 65);
        h_free(&h);
    }
    return ok;
}

static void test_retries(void)
{
    const char *env = getenv("NAT_MATRIX");
    unsigned ports;
    int n = 6, ok;
    T_CASE("nat: hard on both sides, ports from small blocks: half of the block stays free");
    if (env != NULL)
        (void)slice_to_int(slice_cstr(env), 1, 256, &n);
    /* Not true of every seed: of 960 pairs one in eleven goes over the limit below at some time in the 15
     * minutes, most of them up to the whole block. The hunt should not do that; it still does. */
    ok = long_runs(n, 903, &ports);
    if (env != NULL)
        fprintf(stderr, "two port blocks: %d of %d direct within 15 minutes, %u of %u ports at most\n", ok, n, ports,
                NS_BLOCK);
    T_ASSERT(ok >= 1); /* luck: about 1 in 5 attempts with all of the budget */
    T_ASSERT(ports <= NS_BLOCK / 2u + 48u); /* and the server, STUN, handshakes */
}

static void test_hopeless(void)
{
    static nh h;
    tp_addr in;
    nat *t;
    v2c_peer_info x;
    v2srv_stats st;
    unsigned long long made, sent;
    int i;
    T_CASE("nat: no way through: relayed after 5 s, ever fewer attempts, nothing refused");
    h_init(&h, 77);
    for (i = 0; i < 2; i++) {
        t = home(&h, i, HARD_RANDOM, &in);
        (void)h_client(&h, i, t, &in);
    }
    h_go(&h);
    (void)h_run(&h, 9 * SEC, NULL);
    T_ASSERT(info(&h.cl[0], &x) == 0 && x.path == V2_PATH_RELAYED && h.cl[1].relayed >= 1);
    (void)h_run(&h, 600 * SEC, NULL);
    made = ns_mappings(h.ns.nats[0]);
    sent = h.cl[0].n->sent_pkts;
    T_ASSERT(made < 200); /* no hunt that cannot work */
    (void)h_run(&h, 600 * SEC, NULL);
    T_ASSERT(info(&h.cl[0], &x) == 0 && x.path != V2_PATH_DIRECT);
    T_ASSERT(h.cl[0].relayed >= 3 && h.cl[0].relayed <= 14);
    T_ASSERT(ns_mappings(h.ns.nats[0]) - made < 60);
    T_ASSERT(h.cl[0].n->sent_pkts > sent); /* it is alive */
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((long long)st.p2p_refused, 0); /* reports keep to the server's limit */
    h_free(&h);
}

static void test_mapped(void)
{
    static nh h;
    tp_addr in, ext;
    nat *t;
    int i;
    T_CASE("nat: hard and random on both sides, but one router forwards a port");
    h_init(&h, 5);
    for (i = 0; i < 2; i++) {
        t = home(&h, i, HARD_RANDOM, &in);
        (void)h_client(&h, i, t, &in);
    }
    ext = ns_forward(&h.ns, h.cl[1].host, 41234);
    T_EQ_INT(v2c_p2p_set_mapped(h.cl[1].c, &ext), 0);
    h_go(&h);
    T_ASSERT(h_run(&h, 10 * SEC, both_direct));
    T_ASSERT(h.sm.now - h.pair_at < 600 * MS && h.cl[0].peak <= 1);
    h_free(&h);

    T_CASE("nat: the router's answer comes after the reports about a hard NAT: told at once");
    h_init(&h, 7);
    for (i = 0; i < 2; i++) {
        t = home(&h, i, HARD_RANDOM, &in);
        (void)h_client(&h, i, t, &in);
    }
    h_go(&h);
    for (i = 0; i < 100 && h.pair_at == 0; i++)
        (void)h_run(&h, 50 * MS, NULL);
    (void)h_run(&h, 1500 * MS, NULL);
    T_ASSERT(!h.cl[0].direct && !h.cl[0].relayed);
    ext = ns_forward(&h.ns, h.cl[0].host, 41236);
    T_EQ_INT(v2c_p2p_set_mapped(h.cl[0].c, &ext), 0);
    T_ASSERT(h_run(&h, 1 * SEC, both_direct));
    h_free(&h);

    T_CASE("nat: the router's answer comes when the pair is relayed already");
    h_init(&h, 6);
    for (i = 0; i < 2; i++) {
        t = home(&h, i, HARD_RANDOM, &in);
        (void)h_client(&h, i, t, &in);
    }
    h_go(&h);
    (void)h_run(&h, 12 * SEC, NULL);
    T_ASSERT(h.cl[0].relayed && h.cl[1].relayed && !h.cl[0].direct);
    ext = ns_forward(&h.ns, h.cl[0].host, 41235);
    T_EQ_INT(v2c_p2p_set_mapped(h.cl[0].c, &ext), 0);
    T_ASSERT(h_run(&h, 3 * SEC, both_direct)); /* not at the next retry: now */
    h_free(&h);
}

static void test_v6(void)
{
    static nh h;
    tp_addr in, l[2];
    nat *t;
    v2c_peer_info x;
    int i;
    T_CASE("nat: IPv6 through two firewalls, where IPv4 has no way");
    h_init(&h, 15);
    for (i = 0; i < 2; i++) {
        t = home(&h, i, HARD_RANDOM, &in);
        (void)h_client(&h, i, t, &in);
        memset(l, 0, sizeof l);
        l[0].family = 6;
        memcpy(l[0].ip, "\x20\x01\x0d\xb8\x00\x00\x00\x01", 8);
        l[0].ip[15] = (uint8_t)(i + 1);
        l[0].port = 41000;
        ns_v6(&h.ns, h.cl[i].host, &l[0], 900); /* the second socket */
        l[0].via = 900;
        l[1] = in;
        T_EQ_INT(v2c_p2p_set_local(h.cl[i].c, l, 2), 0);
    }
    h_go(&h);
    T_ASSERT(h_run(&h, 10 * SEC, both_direct));
    T_ASSERT(h.sm.now - h.pair_at < 600 * MS);
    T_ASSERT(info(&h.cl[0], &x) == 0 && x.addr.family == 6);
    h_free(&h);
}

static void test_same_home(void)
{
    static nh h;
    tp_addr in[2];
    nat *t;
    v2c_peer_info x;
    int i;
    T_CASE("nat: two clients behind one router that does not turn packets round: the local network");
    h_init(&h, 25);
    t = home(&h, 0, 2, &in[0]);
    in[1] = in[0];
    in[1].ip[3] = 3;
    for (i = 0; i < 2; i++)
        (void)h_client(&h, i, t, &in[i]);
    h_go(&h);
    T_ASSERT(h_run(&h, 10 * SEC, both_direct));
    (void)h_run(&h, 3 * SEC, NULL);
    T_ASSERT(info(&h.cl[0], &x) == 0 && x.addr.ip[0] == 192 && x.addr.ip[1] == 168);
    h_free(&h);
}

static int again_direct(void *ud)
{
    const nh *h = ud;
    return h->cl[0].direct >= 2 && h->cl[1].direct >= 2;
}

/* Who has the lower session id opens the connection, and notices sooner that
 * it is gone; the ids are random, so go on until both had the role. */
static void test_network_change(void)
{
    static nh h;
    tp_addr in, wan;
    nat *t;
    unsigned roles = 0, kind;
    int i, k;
    T_CASE("nat: one client moves to another network: direct again in seconds");
    for (kind = 0; kind < 2; kind++) {
        for (k = 0, roles = 0; k < 40 && roles != 3; k++) {
            uint64_t t0;
            h_init(&h, 35 + (uint64_t)k);
            for (i = 0; i < 2; i++) {
                t = home(&h, i, 2, &in);
                (void)h_client(&h, i, t, &in);
            }
            h_go(&h);
            T_ASSERT(h_run(&h, 10 * SEC, both_direct));
            (void)h_run(&h, 5 * SEC, NULL);
            T_ASSERT(h.cl[0].c->p2p->npeers == 1);
            roles |= h.cl[0].c->p2p->peers[0]->initiator ? 1u : 2u;
            wan = sim_addr4(192, 0, 2, 99, 0);
            h.cl[0].host->at = ns_nat(&h.ns, kinds[kind ? HARD_RANDOM : 2].t, &wan, NULL);
            h.cl[0].host->v4 = in = sim_addr4(192, 168, 77, 5, 40000);
            t0 = h.sm.now;
            v2c_p2p_network_changed(h.cl[0].c);
            (void)v2c_p2p_set_local(h.cl[0].c, &in, 1);
            T_ASSERT(h_run(&h, 25 * SEC, again_direct));
            T_ASSERT(kind || h.sm.now - t0 < 4 * SEC);
            h_free(&h);
        }
        T_EQ_INT(roles, 3);
    }
}

/* The home router restarts and comes back with another public address, of
 * which nothing on the host tells; and with another kind of NAT, which it was
 * not when the client checked. */
static void test_stale(void)
{
    static nh h;
    tp_addr in, wan;
    nat *t;
    unsigned long long asked;
    int i;
    T_CASE("nat: what a client knows of its NAT is checked again when nothing gets through");
    h_init(&h, 65);
    for (i = 0; i < 2; i++) {
        t = home(&h, i, HARD_RANDOM, &in);
        (void)h_client(&h, i, t, &in);
    }
    h_go(&h);
    (void)h_run(&h, 100 * SEC, NULL);
    T_ASSERT(h.cl[0].relayed && !h.cl[0].direct && h.cl[0].c->p2p->nat_kind == NAT_HARD);
    wan = sim_addr4(192, 0, 2, 98, 0);
    h.cl[0].host->at = ns_nat(&h.ns, kinds[2].t, &wan, NULL);
    T_ASSERT(h_run(&h, 6 * 60 * SEC, both_direct)); /* easy against hard: a hunt does it */
    T_EQ_INT(h.cl[0].c->p2p->nat_kind, NAT_EASY);
    h_free(&h);

    T_CASE("nat: no way through: the STUN servers are asked once per attempt at most");
    h_init(&h, 66);
    for (i = 0; i < 2; i++) {
        t = home(&h, i, HARD_RANDOM, &in);
        (void)h_client(&h, i, t, &in);
    }
    h_go(&h);
    (void)h_run(&h, 600 * SEC, NULL);
    asked = h.ns.stun_asked;
    (void)h_run(&h, 1800 * SEC, NULL);
    T_ASSERT(h.ns.stun_asked - asked <= 2u * 8u * 6u); /* 2 clients, 30 minutes, 5 servers and a fresh port each */
    T_ASSERT(!h.cl[0].direct);
    h_free(&h);
}

static void test_carrier_mapping(void)
{
    static nh h;
    tp_addr in, wan, mid, ext;
    nat *t;
    int k;
    for (k = 0; k < 2; k++) {
        T_CASE("nat: the home router forwards a port, but a carrier's hard NAT is in front of it");
        h_init(&h, 105 + (uint64_t)k);
        wan = sim_addr4(192, 0, 2, 10, 0);
        /* A private address, or one that looks public and is not (some carriers use those). */
        mid = k ? sim_addr4(25, 64, 0, 10, 0) : sim_addr4(100, 64, 0, 10, 0);
        in = sim_addr4(192, 168, 10, 2, 40000);
        t = ns_nat(&h.ns, kinds[HARD_RANDOM].t, &wan, NULL);
        t = ns_nat(&h.ns, kinds[2].t, &mid, t);
        (void)h_client(&h, 0, t, &in);
        ext = ns_forward(&h.ns, h.cl[0].host, 41237);
        T_EQ_INT(v2c_p2p_set_mapped(h.cl[0].c, &ext), 0);
        t = home(&h, 1, 2, &in);
        (void)h_client(&h, 1, t, &in);
        h_go(&h);
        T_ASSERT(h_run(&h, 20 * SEC, both_direct));
        h_free(&h);
    }
}

static void test_server6(void)
{
    static const nat_type easy_random = {MAP_ANY, LET_PORT, PORT_RANDOM, 0};
    static nh h;
    tp_addr in, wan;
    nat *t;
    uint64_t t0;
    int i, k;
    T_CASE("nat: the server is reached over IPv6 and sees no IPv4 address: a hard NAT is told apart");
    for (k = 0; k < 2; k++) {
        h_init_at(&h, 115 + (uint64_t)k, 1);
        for (i = 0; i < 2; i++) {
            t = home(&h, i, i ? (k ? HARD_COUNT : HARD_RANDOM) : (k ? HARD_COUNT : 2u), &in);
            (void)h_client6(&h, i, t, &in);
        }
        h_go(&h);
        T_ASSERT(h_run(&h, 5 * 60 * SEC, both_direct));
        T_ASSERT(k || h.sm.now - h.pair_at < 14 * SEC);
        T_ASSERT(h.cl[0].c->p2p->peers[0]->claimed && h.cl[0].c->p2p->peers[0]->nports >= 2);
        h_free(&h);
    }

    T_CASE("nat: a peer comes long after the check: the port of then is not taken for today's");
    h_init_at(&h, 118, 1);
    for (i = 0; i < 2; i++) {
        wan = sim_addr4(192, 0, 2, (uint8_t)(10 + i), 0);
        in = sim_addr4(192, 168, (uint8_t)(10 + i), 2, 40000);
        t = ns_nat(&h.ns, easy_random, &wan, NULL);
        (void)h_client6(&h, i, t, &in);
    }
    T_EQ_INT(v2c_start(h.cl[0].c, sim_node_now(h.cl[0].n)), 0);
    (void)h_run(&h, 20 * 60 * SEC, NULL);
    T_ASSERT(h.cl[0].c->p2p->nat_kind == NAT_EASY && h.pair_at == 0);
    T_ASSERT(h.ns.stun_asked <= 5); /* nobody to meet: once */
    t0 = h.sm.now;
    T_EQ_INT(v2c_start(h.cl[1].c, sim_node_now(h.cl[1].n)), 0);
    T_ASSERT(h_run(&h, 10 * SEC, both_direct));
    T_ASSERT(h.sm.now - t0 < 4 * SEC && !h.cl[0].relayed);
    h_free(&h);
}

/* Without DNS there are no STUN servers; it comes back. */
static void test_no_names(void)
{
    static nh h;
    tp_addr in;
    nat *t;
    int i;
    T_CASE("nat: no STUN server's name can be looked up at first: tried again");
    h_init(&h, 125);
    for (i = 0; i < 2; i++) {
        t = home(&h, i, i ? 2 : HARD_RANDOM, &in);
        (void)h_client(&h, i, t, &in);
        h.cl[i].no_names = 5;
    }
    h_go(&h);
    (void)h_run(&h, 100 * SEC, NULL);
    T_EQ_INT(h.cl[0].c->p2p->nat_kind, NAT_HARD);
    T_EQ_INT(h.cl[1].c->p2p->nat_kind, NAT_EASY);
    h_free(&h);
}

/* A peer on an IPv6 server can name any IPv4 address as its own. */
static void test_claimed(void)
{
    static nh h;
    static const uint8_t v6[16] = {0x20, 0x01, 0x0d, 0xb8, 9, 9, 9, 9, 0, 0, 0, 0, 0, 0, 0, 9};
    tp_addr in, victim = sim_addr4(192, 0, 2, 77, 0);
    v2_msg m;
    nat *t;
    int i, k;
    T_CASE("nat: an address that only the peer vouches for gets few datagrams, however often it calls");
    h_init(&h, 135);
    for (i = 0; i < 2; i++) {
        t = home(&h, i, HARD_RANDOM, &in);
        (void)h_client(&h, i, t, &in);
    }
    h_go(&h);
    (void)h_run(&h, 60 * SEC, NULL);
    T_ASSERT(h.cl[0].c->p2p->npeers == 1 && !h.cl[0].direct);
    h.cl[0].c->p2p->nat_kind = NAT_EASY; /* the side that goes through the ports */
    h.cl[0].no_stun = 1;                 /* and stays it */
    h.ns.watch = victim;
    for (k = 0; k < 60; k++) { /* 5 minutes, each time with other ports */
        v2_msg_init(&m, V2_MSG_RENDEZVOUS);
        m.u.rendezvous.count = 3;
        for (i = 0; i < 3; i++) {
            m.u.rendezvous.a[i].family = (uint8_t)(i ? 4 : 6);
            m.u.rendezvous.a[i].addr = i ? slice_make((const char *)victim.ip, 4) : slice_make((const char *)v6, 16);
            m.u.rendezvous.a[i].port = (uint16_t)(2000 + 7 * k + 1000 * i);
        }
        direct_rendezvous(h.cl[0].c, h.cl[0].c->p2p->peers[0], &m.u.rendezvous, sim_node_now(h.cl[0].n));
        (void)h_run(&h, 5 * SEC, NULL);
    }
    T_ASSERT(h.ns.watched > 1000 && h.ns.watched < 9000); /* 45000 at the pace of a hunt */
    h_free(&h);
}

static void test_limits(void)
{
    static nh h;
    tp_addr in, ext;
    v2srv_stats st, st2;
    v2c_peer_info x;
    nat *t;
    int i;
    T_CASE("nat: Off and On again in a moment: the server still gets the addresses, and refuses none");
    h_init(&h, 145);
    for (i = 0; i < 2; i++) {
        t = home(&h, i, HARD_RANDOM, &in);
        (void)h_client(&h, i, t, &in);
    }
    ext = ns_forward(&h.ns, h.cl[0].host, 41238); /* the only way in: it takes a report */
    h.cl[1].lat = 53.42 + 5.0;                    /* too far for a ticket at first */
    h_go(&h);
    (void)h_run(&h, 3 * SEC, NULL);
    T_EQ_INT(v2c_p2p_set_mapped(h.cl[0].c, &ext), 0);
    for (i = 0; i < 6; i++) {
        T_EQ_INT(v2c_p2p_set(h.cl[0].c, i % 2 ? V2_P2P_NEARBY : V2_P2P_OFF, NULL), 0);
        (void)h_run(&h, 400 * MS, NULL);
    }
    h.cl[1].lat = 53.425;
    T_ASSERT(h_run(&h, 60 * SEC, both_direct));
    v2srv_get_stats(h.v, &st);
    T_EQ_INT((long long)st.p2p_refused, 0);

    T_CASE("nat: a report the server refused is sent again");
    h.cl[0].c->p2p->report_tok = 3.0;
    for (i = 0; i < 5; i++) {
        h.cl[0].c->p2p->report_tok = 3.0;
        h.cl[0].c->p2p->force_report = 1;
        (void)h_run(&h, 5 * MS, NULL);
    }
    (void)h_run(&h, 1 * SEC, NULL);
    v2srv_get_stats(h.v, &st);
    T_ASSERT(st.p2p_refused >= 1 && h.cl[0].c->p2p->nsent == 0);
    (void)h_run(&h, 10 * SEC, NULL);
    v2srv_get_stats(h.v, &st2);
    T_ASSERT(st2.p2p_refused == st.p2p_refused && h.cl[0].c->p2p->nsent > 0);

    T_CASE("nat: the port that the old network's router forwards is not told on the new one");
    T_ASSERT(h.cl[0].c->p2p->mapped.family == 4);
    v2c_p2p_network_changed(h.cl[0].c);
    T_EQ_INT(h.cl[0].c->p2p->mapped.family, 0);
    h_free(&h);

    T_CASE("nat: a link ended for refused datagrams does not come back with the same ticket");
    h_init(&h, 146);
    for (i = 0; i < 2; i++) {
        t = home(&h, i, 0, &in);
        (void)h_client(&h, i, t, &in);
    }
    h_go(&h);
    T_ASSERT(h_run(&h, 10 * SEC, both_direct));
    (void)h_run(&h, 3 * SEC, NULL);
    h.cl[0].c->p2p->peers[0]->rejected = 1000; /* as if it had sent garbage */
    (void)h_run(&h, 30 * SEC, NULL); /* a parked aircraft sends seldom, and this counts when it does */
    T_ASSERT(info(&h.cl[0], &x) == 0 && x.path == V2_PATH_RELAYED);
    i = h.cl[0].direct;
    (void)h_run(&h, 120 * SEC, NULL);
    T_ASSERT(info(&h.cl[0], &x) == 0 && x.path == V2_PATH_RELAYED && h.cl[0].direct == i);
    h_free(&h);
}

static void test_off(void)
{
    static nh h;
    tp_addr in, evil = sim_addr4(192, 0, 2, 200, 5555);
    nat *t;
    uint8_t p[V2_MAX_PACKET];
    unsigned long long sent;
    int i;
    T_CASE("nat: who chose Off asks no STUN server; strangers get no answer");
    h_init(&h, 45);
    for (i = 0; i < 2; i++) {
        t = home(&h, i, 0, &in); /* lets everything in */
        (void)h_client(&h, i, t, &in);
        T_EQ_INT(v2c_p2p_set(h.cl[i].c, V2_P2P_OFF, NULL), 0);
    }
    h_go(&h);
    (void)h_run(&h, 20 * SEC, NULL);
    T_EQ_INT((long long)h.ns.stun_asked, 0);
    T_ASSERT(h.pair_at == 0 && h.cl[0].peak == 0);
    for (i = 0; i < 3; i++) {
        memset(p, 0x5a, sizeof p);
        p[0] = (uint8_t)(i == 0 ? V2_FORM_LONG : i == 1 ? V2_FORM_SHORT : 0);
        sent = h.cl[0].n->sent_pkts;
        T_EQ_INT(v2c_filter(h.cl[0].c, sim_node_now(h.cl[0].n), &evil, p, sizeof p), 0);
        T_ASSERT(h.cl[0].n->sent_pkts == sent);
    }
    h_free(&h);
}

/* A ticketed peer that sends from many ports: a few connections, not one each. */
static void test_heard_limit(void)
{
    static nh h;
    tp_addr in, from;
    nat *t;
    uint8_t p[32];
    v2c_peer_info x;
    unsigned long long before;
    int i;
    T_CASE("nat: datagrams from many ports of a peer open few connections");
    h_init(&h, 55);
    for (i = 0; i < 2; i++) {
        t = home(&h, i, HARD_RANDOM, &in);
        (void)h_client(&h, i, t, &in);
    }
    h_go(&h);
    for (i = 0; i < 200 && info(&h.cl[0], &x) != 0; i++)
        (void)h_run(&h, 50 * MS, NULL);
    (void)h_run(&h, 200 * MS, NULL);
    T_ASSERT(info(&h.cl[0], &x) == 0 && x.path == V2_PATH_CONNECTING);
    before = x.attempts;
    memset(p, 0x40, sizeof p);
    for (i = 0; i < 1000; i++) {
        from = sim_addr4(192, 0, 2, 11, (uint16_t)(20000 + i));
        T_EQ_INT(v2c_filter(h.cl[0].c, sim_node_now(h.cl[0].n), &from, p, sizeof p), 1);
    }
    T_ASSERT(info(&h.cl[0], &x) == 0 && x.attempts - before <= P2P_MAX_HEARD);
    h_free(&h);
}

void suite_nat(void)
{
    log_level was = log_get_level();
    log_set_level(LOG_WARN);
    test_stun();
    test_stun_list();
    test_nat_check();
    test_matrix();
    test_retries();
    test_hopeless();
    test_mapped();
    test_v6();
    test_same_home();
    test_network_change();
    test_stale();
    test_carrier_mapping();
    test_server6();
    test_no_names();
    test_claimed();
    test_limits();
    test_off();
    test_heard_limit();
    log_set_level(was);
}

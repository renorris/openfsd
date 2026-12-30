/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Peer-to-peer NAT traversal drill (docs/p2p.md): a v2 server and single
 * clients on real sockets, for running the clients behind emulated NATs
 * (network namespaces and nftables: tests/bench/p2p_nat.sh).
 *
 *   p2p_nat serve [--listen ADDR] [--verbose]
 *       The v2 server with peer to peer on, an in-memory store with
 *       accounts 1..1000, any of them with the secret "bench". Prints the
 *       join link.
 *
 *   p2p_nat stun IP...
 *       Stands in for the public STUN servers, on all their ports.
 *
 *   p2p_nat peer LINK --cid N [--lat D --lon D] [--wait S] [--hold S] [--verbose]
 *       One pilot with P2P "nearby", parked at lat/lon and weaving at 30 Hz
 *       frames, until its first peer link is direct and then --hold seconds
 *       more (default 5), or relayed for 12 s, or --wait seconds in all
 *       (default 30). Prints one line:
 *         result cid=N path=direct|relayed|none ticket_ms=T path_ms=P addr=A rx=R tx=X rejected=J
 *       path_ms is the time from the ticket to the settled path.
 *
 * Not part of the test suite.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "client/client.h"
#include "client/stun.h"
#include "core/log.h"
#include "core/slice.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "net/loop.h"
#include "net/udp.h"
#include "net/workers.h"
#include "store/store.h"
#include "transport/driver.h"
#include "v2srv/v2srv.h"

#define PI 3.14159265358979323846
#define SEC 1000000ull

static int arg_num(int argc, char **argv, int *i, double *out)
{
    if (*i + 1 >= argc || slice_to_double(slice_cstr(argv[*i + 1]), out) != 0)
        return -1;
    (*i)++;
    return 0;
}

static void nat_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    memset(out, 0, sizeof *out);
    if (cid > 0 && cid <= 1000 && len == 5 && memcmp(secret, "bench", 5) == 0) {
        out->ok = 1;
        out->max_rating = 5;
        memcpy(out->first_name, "Drill", 6);
    }
}

static int serve(int argc, char **argv)
{
    const char *listen = "0.0.0.0:6810";
    v2srv_config c;
    loop *l;
    workers *w;
    v2srv *v;
    store *db;
    int i;
    long long next;
    for (i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--listen") == 0 && i + 1 < argc)
            listen = argv[++i];
        else if (strcmp(argv[i], "--verbose") == 0)
            log_set_level(LOG_DEBUG);
        else {
            fprintf(stderr, "p2p_nat serve: bad argument %s\n", argv[i]);
            return 2;
        }
    }
    db = store_open(":memory:");
    if (db == NULL)
        return 1;
    for (i = 1; i <= 1000; i++) {
        store_user u;
        memset(&u, 0, sizeof u);
        u.cid = i;
        memcpy(u.first_name, "Drill", 6);
        memcpy(u.password_hash, "x", 2);
        u.network_rating = 5;
        if (store_user_create(db, &u) != 0)
            return 1;
    }
    v2srv_config_defaults(&c);
    if (noise_keypair_generate(&c.key) != 0)
        return 1;
    c.listen = listen;
    c.auth = nat_auth;
    c.db = db;
    c.login_burst = 0;
    c.max_sessions = 0; /* load tests: no session cap (login_burst 0 lifts the per-address one) */
    c.server_version = "p2p_nat";
    c.p2p = 1;
    l = loop_new();
    w = workers_start(l, 2);
    if (l == NULL || w == NULL)
        return 1;
    v = v2srv_start(&c, l, w, NULL);
    if (v == NULL)
        return 1;
    printf("join link: %s\n", v2srv_join_link(v));
    fflush(stdout);
    next = loop_now_us() + 10 * (long long)SEC;
    for (;;) {
        loop_run_once(l, v2srv_timeout_ms(v, 100));
        v2srv_service(v);
        workers_tick(w, loop_time_ms(l));
        v2srv_threads_tick(v, loop_time_ms(l), loop_busy_pct(l));
        if (loop_now_us() >= next) {
            v2srv_stats s;
            v2srv_get_stats(v, &s);
            printf("sessions=%lu tickets=%lu direct=%lu issued=%llu revoked=%llu rendezvous=%llu samples=%llu "
                   "mismatches=%llu states_in=%llu tx_bytes=%llu\n",
                   (unsigned long)s.sessions, (unsigned long)s.p2p_tickets, (unsigned long)s.p2p_direct,
                   s.p2p_issued, s.p2p_revoked, s.p2p_rendezvous, s.p2p_samples, s.p2p_mismatches, s.states_in,
                   s.tx_bytes);
            fflush(stdout);
            next += 10 * (long long)SEC;
        }
    }
}

/* ---- STUN ------------------------------------------------------------------------------------- */

static void stun_ready(loop *l, sock_t fd, unsigned events, void *ud)
{
    static uint8_t dg[UDP_BATCH][64];
    udp_sock *u = ud;
    udp_msg m[UDP_BATCH];
    int i, k, n;
    (void)l;
    (void)fd;
    (void)events;
    memset(m, 0, sizeof m);
    for (i = 0; i < UDP_BATCH; i++) {
        m[i].buf = dg[i];
        m[i].cap = sizeof dg[i];
    }
    n = udp_recv_batch(u, m, UDP_BATCH);
    for (i = 0; i < n; i++) {
        uint8_t *p = dg[i];
        const udp_addr *a = &m[i].addr;
        if (m[i].len < 20 || p[0] != 0 || p[1] != 1 || a->family != 4)
            continue;
        p[0] = 1;
        p[2] = 0;
        p[3] = 12;
        memcpy(p + 20, "\x00\x20\x00\x08\x00\x01", 6);
        p[26] = (uint8_t)(a->port >> 8 ^ 0x21);
        p[27] = (uint8_t)((a->port & 0xffu) ^ 0x12u);
        for (k = 0; k < 4; k++)
            p[28 + k] = (uint8_t)(a->ip[k] ^ p[4 + k]);
        m[i].len = 32;
        (void)udp_send_batch(u, &m[i], 1);
    }
}

/* Every port of the list on every address, each with a socket of its own: a
 * redirection would make the kernel change the source ports we report. */
static int stun(int argc, char **argv)
{
    static udp_sock u[1024];
    loop *l = loop_new();
    size_t i, k, n = 0;
    int a;
    if (l == NULL)
        return 1;
    for (a = 2; a < argc; a++) {
        size_t first = n;
        for (i = 0; i < stun_nservers; i++) {
            int port = 0;
            if (slice_to_int(slice_cstr(strrchr(stun_servers[i], ':') + 1), 1, 65535, &port) != 0)
                return 1;
            for (k = first; k < n && udp_local_port(&u[k]) != port; k++)
                ;
            if (k < n)
                continue;
            if (n == sizeof u / sizeof u[0] || udp_open(&u[n], argv[a], (uint16_t)port, 0) != 0 ||
                loop_add(l, u[n].fd, LOOP_READ, stun_ready, &u[n]) != 0)
                return 1;
            n++;
        }
    }
    printf("%lu sockets\n", (unsigned long)n);
    fflush(stdout);
    for (;;)
        loop_run_once(l, 1000);
}

/* ---- peer ------------------------------------------------------------------------------------- */

static struct {
    uint64_t t0, t_ticket, t_path;
    int path;
    uint64_t peer;
} P;

static void on_event(void *ud, v2c *c, const v2c_event *ev)
{
    uint64_t now = tp_driver_now();
    (void)ud;
    (void)c;
    if (ev->type == V2C_EV_PEER) {
        if (ev->text != NULL && strcmp(ev->text, "ticket") == 0 && P.t_ticket == 0) {
            P.t_ticket = now;
            P.peer = ev->session;
        }
        /* relayed after 5 s, and the attempt may still find a way */
        if ((ev->code == V2_PATH_DIRECT || ev->code == V2_PATH_RELAYED) && ev->session == P.peer &&
            (P.t_path == 0 || (P.path == V2_PATH_RELAYED && ev->code == V2_PATH_DIRECT))) {
            P.t_path = now;
            P.path = ev->code;
        }
        log_info("peer %016llx: %s", (unsigned long long)ev->session, ev->text ? ev->text : "");
    } else if (ev->type == V2C_EV_LOGIN_FAILED) {
        log_error("login failed: %d", ev->code);
    } else if (ev->type == V2C_EV_ONLINE) {
        log_info("online as %016llx", (unsigned long long)ev->session);
    }
}

static void truth_at(double lat, double lon, uint64_t t, v2_motion *m)
{
    double dt = (double)t / 1e6, w = 2.0 * PI / 6.0;
    double east = 20.0 * sin(w * dt), ve = 20.0 * w * cos(w * dt);
    memset(m, 0, sizeof *m);
    m->kind = V2_MODEL_FULL;
    m->lat = (uint32_t)((lat + 90.0) / 360.0 * 4294967296.0);
    lon += east / 1852.0 / 60.0 / cos(lat * PI / 180.0);
    m->lon = (uint32_t)(int64_t)((lon < 0 ? lon + 360.0 : lon) / 360.0 * 4294967296.0);
    m->alt = 300000;
    m->ve = (int32_t)(ve * 100.0);
    m->disc.engines = 3;
    m->disc.lights = V2_LIGHT_NAV;
    m->disc.xpdr_code = 01200;
    m->disc.xpdr_mode = V2_XPDR_MODE_C;
}

static int peer(int argc, char **argv)
{
    v2c_config cfg;
    v2c *c;
    loop *l;
    double cid = 0, lat = 53.42, lon = -6.27, wait_s = 30, hold_s = 5;
    uint8_t seed[32], dpub[32], dsec[64];
    char label[16];
    uint64_t next_frame = 0, end;
    int i;
    if (argc < 3)
        return 2;
    for (i = 3; i < argc; i++) {
        if (strcmp(argv[i], "--cid") == 0 && arg_num(argc, argv, &i, &cid) == 0)
            ;
        else if (strcmp(argv[i], "--lat") == 0 && arg_num(argc, argv, &i, &lat) == 0)
            ;
        else if (strcmp(argv[i], "--lon") == 0 && arg_num(argc, argv, &i, &lon) == 0)
            ;
        else if (strcmp(argv[i], "--wait") == 0 && arg_num(argc, argv, &i, &wait_s) == 0)
            ;
        else if (strcmp(argv[i], "--hold") == 0 && arg_num(argc, argv, &i, &hold_s) == 0)
            ;
        else if (strcmp(argv[i], "--verbose") == 0)
            log_set_level(LOG_DEBUG);
        else {
            fprintf(stderr, "p2p_nat peer: bad argument %s\n", argv[i]);
            return 2;
        }
    }
    v2c_config_defaults(&cfg);
    if (v2c_config_link(&cfg, argv[2]) != 0) {
        fprintf(stderr, "p2p_nat peer: bad link\n");
        return 2;
    }
    if (crypto_random(seed, sizeof seed) != 0)
        return 1;
    snprintf(label, sizeof label, "NAT%d", (int)cid);
    cfg.cid = (uint32_t)cid;
    cfg.secret = "bench";
    cfg.label = label;
    cfg.role = V2_ROLE_PILOT;
    cfg.rating = 1;
    cfg.real_name = "NAT Drill";
    cfg.on_event = on_event;
    ed25519_keypair(dpub, dsec, seed); /* a fresh device each run */
    cfg.device_secret = dsec;
    cfg.device_name = "nat drill";
    cfg.p2p_mode = V2_P2P_NEARBY;
    l = loop_new();
    c = v2c_new(&cfg, tp_driver_now());
    if (l == NULL || c == NULL || v2c_attach(c, l) != 0)
        return 1;
    P.t0 = tp_driver_now();
    if (v2c_start(c, P.t0) != 0)
        return 1;
    end = P.t0 + (uint64_t)(wait_s * 1e6);
    for (;;) {
        uint64_t now = tp_driver_now();
        if (now >= end || (P.t_path != 0 &&
                           now >= P.t_path + (P.path == V2_PATH_DIRECT ? (uint64_t)(hold_s * 1e6) : 12u * SEC)))
            break;
        if (v2c_online(c) && now >= next_frame) {
            v2_motion m;
            truth_at(lat, lon, now - P.t0, &m);
            (void)v2c_set_own(c, &m, now);
            next_frame = now + 33333u;
        }
        loop_run_once(l, v2c_timeout_ms(c, 5));
        v2c_service(c);
    }
    {
        v2c_peer_info pi[16];
        size_t n = v2c_peers(c, pi, 16), k;
        char addr[64] = "-";
        unsigned long long rx = 0, tx = 0, rej = 0, att = 0;
        int path = P.path;
        for (k = 0; k < n; k++)
            if (pi[k].session == P.peer) {
                udp_addr ua;
                if (pi[k].path == V2_PATH_DIRECT) {
                    tp_addr_to_udp(&ua, &pi[k].addr);
                    udp_addr_format(&ua, addr, sizeof addr);
                }
                rx = pi[k].states_rx;
                tx = pi[k].states_tx;
                rej = pi[k].rejected;
                att = pi[k].attempts;
                path = pi[k].path;
            }
        printf("result cid=%d path=%s ticket_ms=%.0f path_ms=%.0f addr=%s rx=%llu tx=%llu rejected=%llu "
               "attempts=%llu\n",
               (int)cid, path == V2_PATH_DIRECT ? "direct" : path == V2_PATH_RELAYED ? "relayed" : "none",
               P.t_ticket ? (double)(P.t_ticket - P.t0) / 1000.0 : -1.0,
               P.t_path && P.t_ticket ? (double)(P.t_path - P.t_ticket) / 1000.0 : -1.0, addr, rx, tx, rej, att);
        fflush(stdout);
    }
    v2c_stop(c, tp_driver_now());
    v2c_service(c);
    while (v2c_finishing(c)) {
        loop_run_once(l, v2c_timeout_ms(c, 5));
        v2c_service(c);
    }
    v2c_free(c);
    loop_free(l);
    return 0;
}

int main(int argc, char **argv)
{
    log_set_level(LOG_WARN);
    if (argc >= 2 && strcmp(argv[1], "serve") == 0)
        return serve(argc, argv);
    if (argc >= 3 && strcmp(argv[1], "stun") == 0)
        return stun(argc, argv);
    if (argc >= 3 && strcmp(argv[1], "peer") == 0)
        return peer(argc, argv);
    fprintf(stderr, "usage: p2p_nat serve [--listen ADDR] | p2p_nat stun IP... | p2p_nat peer LINK --cid N [--lat D --lon D] [--wait S] "
                    "[--hold S]\n");
    return 2;
}

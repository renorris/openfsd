/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Packets per second through the v2 transport.
 *
 *   bench_udp mem [conns] [seconds]   two endpoints in memory: no sockets,
 *                                     measures the transport itself (AEAD,
 *                                     framing, acks, congestion control)
 *   bench_udp udp [conns] [seconds]   the same over 127.0.0.1 through the
 *                                     event loop and the UDP driver, one thread
 *   bench_udp voice [listeners] [seconds]   a server passes a talker's voice on
 *                                     to that many listeners, a frame of
 *                                     VOICE_BYTES every 20 ms of simulated
 *                                     time, in memory: what one listener costs
 *                                     (build and encrypt, no system calls)
 *
 * Two machines (or two shells), the server first:
 *
 *   bench_udp server BIND PORT THREADS SECONDS
 *       THREADS loop threads, each with its own SO_REUSEPORT socket on PORT
 *       and its own endpoint (the kernel spreads clients over the sockets by
 *       address hash). The static key is fixed, so clients need no key file.
 *   bench_udp client HOST PORT THREADS CONNS RATE SECONDS [SOCKETS]
 *       THREADS loop threads with CONNS connections each; every connection
 *       queues RATE 100-byte datagrams per second. Each thread spreads its
 *       connections over SOCKETS UDP sockets (default 1), each with its own
 *       endpoint: real clients each have their own address and port, which
 *       matters for receive-side hashing (RSS, SO_REUSEPORT) and for GRO,
 *       which only merges datagrams of one flow.
 *
 * The server prints what each loop thread received and the thread's CPU
 * time (user + system: recvmmsg, decrypt, frames, acks, sendmmsg), so
 * datagrams per CPU-second is the per-core rate; on Linux it also prints
 * the machine's CPU use (softirq included), since the kernel's receive
 * path partly runs outside the loop threads.
 *
 * Socket options for server and client, from the environment:
 *   BENCH_GRO=1          ask for UDP GRO (Linux)
 *   BENCH_NO_GSO=1       never use UDP GSO
 *   BENCH_BUSY_POLL=us   SO_BUSY_POLL on each socket (usually needs CAP_NET_ADMIN)
 *   BENCH_RCVBUF=bytes   receive buffer per socket (SO_RCVBUFFORCE if allowed)
 *   BENCH_ACK_THRESHOLD=n  max_ack_threshold (2: never send ACK_FREQUENCY)
 *   BENCH_VERBOSE=1      log at info level
 *   BENCH_XDP=ifname     server: AF_XDP on that interface, thread i on queue i
 *                        (a `make XDP=1` build, root); BENCH_XDP_GENERIC=1
 *                        forces generic mode
 *
 * In mem mode every client connection queues one 100-byte datagram per
 * millisecond of simulated time and the server acknowledges; each side's
 * work is timed separately. Keep runs short on a workstation.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/log.h"
#include "core/slice.h"
#include "core/thread.h"
#include "net/loop.h"
#include "net/udp.h"
#include "transport/driver.h"
#include "transport/transport.h"
#include "v2/msg.h"

#define DGRAM_BYTES 100
#define CHUNK 256 /* mem mode: packets moved per send/receive phase */

typedef struct {
    tp_conn **conns;
    size_t n, cap;
    uint64_t dgrams_rx, acked, lost;
} side;

static uint64_t voice_rx;
static void on_voice(void *ud, const tp_voice_rx *v)
{
    (void)ud;
    voice_rx += v->len > 0;
}

static void on_event(void *ud, const tp_event *ev)
{
    side *s = ud;
    switch (ev->type) {
    case TP_EV_ESTABLISHED:
        if (s->n < s->cap)
            s->conns[s->n++] = ev->conn;
        break;
    case TP_EV_DATAGRAM: s->dgrams_rx++; break;
    case TP_EV_DGRAM_ACKED: s->acked++; break;
    case TP_EV_DGRAM_LOST: s->lost++; break;
    case TP_EV_CLOSED: {
        size_t i;
        for (i = 0; i < s->n; i++)
            if (s->conns[i] == ev->conn) {
                s->conns[i] = s->conns[--s->n];
                break;
            }
        break;
    }
    default: break;
    }
}

static unsigned env_flags;
static int64_t env_busy_poll, env_rcvbuf, env_ack_threshold;

static tp_endpoint *make(side *s, const noise_keypair *kp, int server, uint64_t now)
{
    tp_config c;
    tp_config_default(&c);
    c.static_key = *kp;
    c.accept_incoming = server;
    c.handshake_rate = 1e9;
    c.handshake_burst = 1e9;
    c.max_conns = 200000;
    c.max_half_open = 200000;
    c.budget_bytes_per_s = 64u * 1024u * 1024u;
    if (env_ack_threshold > 0 && env_ack_threshold <= 64)
        c.max_ack_threshold = (unsigned)env_ack_threshold;
    c.on_event = on_event;
    c.on_voice = on_voice;
    c.ud = s;
    return tp_endpoint_new(&c, now);
}


static int64_t env_num(const char *name)
{
    const char *v = getenv(name);
    int64_t x = 0;
    if (v == NULL || slice_to_i64(slice_cstr(v), &x) != 0)
        return 0;
    return x;
}

static void env_setup(void)
{
    env_flags = (env_num("BENCH_GRO") ? UDP_RECV_GRO : 0u) | (env_num("BENCH_NO_GSO") ? UDP_NO_GSO : 0u);
    env_busy_poll = env_num("BENCH_BUSY_POLL");
    env_rcvbuf = env_num("BENCH_RCVBUF");
    env_ack_threshold = env_num("BENCH_ACK_THRESHOLD");
}

/* Options from the environment on a fresh socket; the first one reports. */
static void sock_setup(udp_sock *u, int report)
{
    int rcv = 0, snd = 0, bp = -2;
    if (env_rcvbuf > 0)
        (void)udp_set_buffers(u, (int)env_rcvbuf, 0, NULL, NULL);
    if (env_busy_poll > 0)
        bp = udp_set_busy_poll(u, (unsigned)env_busy_poll);
    if (report) {
        (void)udp_set_buffers(u, 0, 0, &rcv, &snd);
        printf("socket: gso %s, gro %s, busy poll %s, rcvbuf %d, sndbuf %d, xdp %s\n",
               (u->feat & UDP_FEAT_GSO) ? "on" : "off", (u->feat & UDP_FEAT_GRO) ? "on" : "off",
               bp == 0 ? "on" : bp == -1 ? "refused" : "off", rcv, snd,
               !(u->feat & UDP_FEAT_XDP)          ? "off"
               : (u->feat & UDP_FEAT_XDP_NATIVE) ? ((u->feat & UDP_FEAT_XDP_ZEROCOPY) ? "native zero-copy" : "native copy")
                                                  : "generic");
    }
}

static double thread_cpu_s(void)
{
#ifdef CLOCK_THREAD_CPUTIME_ID
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0)
        return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
#endif
    return 0.0;
}

/* ---- in memory ------------------------------------------------------------ */

static const tp_addr SRV = {4, {127, 0, 0, 1}, 1, 0}, CLI = {4, {127, 0, 0, 2}, 2, 0};

static uint8_t chunk_pkt[CHUNK][V2_MAX_PACKET];
static size_t chunk_len[CHUNK];

/* Move everything `from` has to `to`, CHUNK packets at a time, timing the
 * sender's and the receiver's work separately. */
static uint64_t move(tp_endpoint *from, tp_endpoint *to, const tp_addr *src, uint64_t now, uint64_t *ns_send,
                     uint64_t *ns_recv)
{
    uint64_t n = 0;
    for (;;) {
        size_t k = 0, i;
        uint64_t t0 = (uint64_t)loop_now_us(), t1, t2;
        while (k < CHUNK) {
            tp_addr dst;
            chunk_len[k] = tp_endpoint_send(from, now, chunk_pkt[k], V2_MAX_PACKET, &dst);
            if (chunk_len[k] == 0)
                break;
            k++;
        }
        t1 = (uint64_t)loop_now_us();
        for (i = 0; i < k; i++)
            tp_endpoint_receive(to, now, src, chunk_pkt[i], chunk_len[i]);
        t2 = (uint64_t)loop_now_us();
        *ns_send += (t1 - t0) * 1000u;
        *ns_recv += (t2 - t1) * 1000u;
        n += k;
        if (k < CHUNK)
            return n;
    }
}

/* Two endpoints in memory and conns connections between them. */
typedef struct {
    side ss, cs;
    tp_endpoint *srv, *cli;
    uint64_t now;
} mem_net;

static int mem_open(mem_net *m, size_t conns)
{
    noise_keypair sk, ck;
    tp_peer peer;
    uint64_t q0;
    size_t i;
    memset(m, 0, sizeof *m);
    m->now = 1000000000ull;
    m->ss.cap = m->cs.cap = conns;
    m->ss.conns = calloc(conns, sizeof *m->ss.conns);
    m->cs.conns = calloc(conns, sizeof *m->cs.conns);
    if (m->ss.conns == NULL || m->cs.conns == NULL || noise_keypair_generate(&sk) || noise_keypair_generate(&ck))
        return -1;
    m->srv = make(&m->ss, &sk, 1, m->now);
    m->cli = make(&m->cs, &ck, 0, m->now);
    if (m->srv == NULL || m->cli == NULL)
        return -1;
    peer.addr = SRV;
    memcpy(peer.pub, sk.pub, 32);
    q0 = (uint64_t)loop_now_us();
    for (i = 0; i < conns; i++)
        if (tp_endpoint_connect(m->cli, m->now, &peer, 1, "bench", 5, NULL, 0, NULL) == NULL)
            return -1;
    while (m->cs.n < conns || m->ss.n < conns) {
        uint64_t d1 = 0, d2 = 0;
        move(m->cli, m->srv, &CLI, m->now, &d1, &d2);
        move(m->srv, m->cli, &SRV, m->now, &d1, &d2);
        m->now += 1000;
        tp_endpoint_on_timeout(m->srv, m->now);
        tp_endpoint_on_timeout(m->cli, m->now);
    }
    printf("mem: %lu connections established in %.1f ms (both sides' handshake CPU)\n", (unsigned long)conns,
           (double)((uint64_t)loop_now_us() - q0) / 1000.0);
    return 0;
}

static void mem_close(mem_net *m)
{
    tp_endpoint_free(m->cli);
    tp_endpoint_free(m->srv);
    free(m->ss.conns);
    free(m->cs.conns);
}

#define VOICE_HEAD 5   /* flags, radio, quality, transmission */
#define VOICE_BYTES 80 /* the shared rest: seq and a 20 ms Opus frame at about 30 kbit/s */

/* One frame to every listener, as tp_driver_voice_fan does it but with the
 * clients' endpoint (not timed) in the place of the socket. */
static uint64_t voice_fan(mem_net *m, tp_voice_batch *b, tp_voice_to *to, uint64_t us[2])
{
    static const uint8_t tail[VOICE_BYTES];
    size_t i = 0, k, j;
    uint64_t n = 0, t0, t1;
    while (i < m->ss.n) {
        const tp_voice_packet *p;
        t0 = (uint64_t)loop_now_us();
        i += tp_voice_add(b, m->now, V2_DGRAM_VOICE, to + i, m->ss.n - i, tail, sizeof tail);
        t1 = (uint64_t)loop_now_us();
        tp_voice_seal(b);
        us[0] += t1 - t0;
        us[1] += (uint64_t)loop_now_us() - t1;
        k = tp_voice_packets(b, &p);
        for (j = 0; j < k; j++)
            tp_endpoint_receive(m->cli, m->now, &SRV, p[j].data, p[j].len);
        tp_voice_clear(b);
        n += k;
    }
    tp_voice_settle(m->srv, b);
    return n;
}

static int by_value(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static double median(uint64_t *v, size_t n)
{
    qsort(v, n, sizeof *v, by_value);
    return n ? (double)v[n / 2] : 0.0;
}

#define VOICE_FANS 8192 /* frames whose time is kept, for the median */

static int bench_voice(size_t conns, double seconds)
{
    mem_net m;
    uint64_t start, elapsed, sent = 0, acks = 0, other = 0, d1 = 0, d2 = 0;
    static uint64_t build[VOICE_FANS], crypt[VOICE_FANS], whole[VOICE_FANS];
    size_t fans = 0;
    tp_conn_stats cst;
    tp_voice_batch *b;
    tp_voice_to *to = calloc(conns, sizeof *to);
    size_t i;
    if (mem_open(&m, conns) != 0 || to == NULL || (b = tp_voice_batch_new(m.srv)) == NULL)
        return 1;
    for (i = 0; i < m.ss.n; i++) {
        to[i].conn = m.ss.conns[i];
        to[i].head_len = VOICE_HEAD;
        if (!tp_conn_set_caps(m.ss.conns[i], V2_CAP_VOICE, V2_CAP_VOICE))
            return 1;
    }
    start = (uint64_t)loop_now_us();
    do {
        unsigned ms;
        uint64_t us[2] = {0, 0};
        sent += voice_fan(&m, b, to, us);
        if (fans < VOICE_FANS) {
            build[fans] = us[0];
            crypt[fans] = us[1];
            whole[fans++] = us[0] + us[1];
        }
        for (ms = 0; ms < 20; ms += 5) {
            acks += move(m.cli, m.srv, &CLI, m.now, &d1, &d2);
            other += move(m.srv, m.cli, &SRV, m.now, &d1, &d2);
            m.now += 5000;
            tp_endpoint_on_timeout(m.srv, m.now);
            tp_endpoint_on_timeout(m.cli, m.now);
        }
        elapsed = (uint64_t)loop_now_us() - start;
    } while ((double)elapsed < seconds * 1e6);
    tp_conn_get_stats(m.ss.conns[0], &cst);
    printf("voice: %lu listeners, %llu frames sent, %llu heard; the first listener: %llu acked, %llu lost\n",
           (unsigned long)conns, (unsigned long long)sent, (unsigned long long)voice_rx,
           (unsigned long long)cst.voice_acked, (unsigned long long)cst.voice_lost);
    if (sent == 0)
        return 1;
    printf("voice: per frame and listener, median of %lu frames: %.0f ns (build %.0f, encrypt %.0f); from the "
           "clients %.3f packets, to them besides voice %.3f\n",
           (unsigned long)fans, median(whole, fans) * 1e3 / (double)conns, median(build, fans) * 1e3 / (double)conns,
           median(crypt, fans) * 1e3 / (double)conns, (double)acks / (double)sent, (double)other / (double)sent);
    tp_voice_batch_free(b);
    free(to);
    mem_close(&m);
    return 0;
}

static int bench_mem(size_t conns, double seconds)
{
    mem_net m;
    uint64_t start, c2s = 0, s2c = 0, elapsed;
    uint64_t cli_tx = 0, srv_rx = 0, srv_tx = 0, cli_rx = 0, srv_timer = 0, t;
    size_t i;
    static const uint8_t body[DGRAM_BYTES];
    if (mem_open(&m, conns) != 0)
        return 1;
    start = (uint64_t)loop_now_us();
    do {
        for (i = 0; i < m.cs.n; i++)
            tp_conn_queue_datagram(m.cs.conns[i], 1, body, sizeof body, 0, i);
        c2s += move(m.cli, m.srv, &CLI, m.now, &cli_tx, &srv_rx);
        s2c += move(m.srv, m.cli, &SRV, m.now, &srv_tx, &cli_rx);
        m.now += 1000;
        t = (uint64_t)loop_now_us();
        tp_endpoint_on_timeout(m.srv, m.now);
        srv_timer += ((uint64_t)loop_now_us() - t) * 1000u;
        tp_endpoint_on_timeout(m.cli, m.now);
        elapsed = (uint64_t)loop_now_us() - start;
    } while ((double)elapsed < seconds * 1e6);
    printf("mem: %llu packets client->server, %llu server->client (acks) in %.2f s wall\n",
           (unsigned long long)c2s, (unsigned long long)s2c, (double)elapsed / 1e6);
    printf("mem: server received %llu datagrams; client saw %llu acked, %llu lost\n",
           (unsigned long long)m.ss.dgrams_rx, (unsigned long long)m.cs.acked, (unsigned long long)m.cs.lost);
    printf("mem: ns per packet: client send %.0f, server receive %.0f, server send (ack) %.0f, client receive %.0f\n",
           c2s ? (double)cli_tx / (double)c2s : 0.0, c2s ? (double)srv_rx / (double)c2s : 0.0,
           s2c ? (double)srv_tx / (double)s2c : 0.0, s2c ? (double)cli_rx / (double)s2c : 0.0);
    {
        double srv_ns = (double)(srv_rx + srv_tx + srv_timer);
        printf("mem: server endpoint (receive + acks + timers): %.0f ns per client packet = %.0f packets/s per core\n",
               c2s ? srv_ns / (double)c2s : 0.0, srv_ns > 0 ? (double)c2s / (srv_ns / 1e9) : 0.0);
    }
    mem_close(&m);
    return 0;
}

/* ---- one thread over loopback ------------------------------------------------ */

static int bench_loopback(size_t conns, double seconds)
{
    noise_keypair sk, ck;
    side ss, cs;
    tp_endpoint *srv, *cli;
    tp_driver *ds, *dc;
    udp_sock su, cu;
    tp_peer peer;
    loop *l = loop_new();
    uint64_t start, next_tick, elapsed;
    size_t i;
    static const uint8_t body[DGRAM_BYTES];
    tp_driver_stats st;
    memset(&ss, 0, sizeof ss);
    memset(&cs, 0, sizeof cs);
    ss.cap = cs.cap = conns;
    ss.conns = calloc(conns, sizeof *ss.conns);
    cs.conns = calloc(conns, sizeof *cs.conns);
    if (l == NULL || ss.conns == NULL || cs.conns == NULL || sock_global_init() != 0)
        return 1;
    if (noise_keypair_generate(&sk) || noise_keypair_generate(&ck))
        return 1;
    if (udp_open(&su, "127.0.0.1", 0, 0) != 0 || udp_open(&cu, "127.0.0.1", 0, 0) != 0)
        return 1;
    srv = make(&ss, &sk, 1, tp_driver_now());
    cli = make(&cs, &ck, 0, tp_driver_now());
    peer.addr = SRV;
    peer.addr.port = udp_local_port(&su);
    memcpy(peer.pub, sk.pub, 32);
    ds = tp_driver_new(l, su, srv);
    dc = tp_driver_new(l, cu, cli);
    if (srv == NULL || cli == NULL || ds == NULL || dc == NULL)
        return 1;
    for (i = 0; i < conns; i++)
        tp_endpoint_connect(cli, tp_driver_now(), &peer, 1, "bench", 5, NULL, 0, NULL);
    start = tp_driver_now();
    while ((cs.n < conns || ss.n < conns) && tp_driver_now() - start < 5000000u) {
        loop_run_once(l, 1);
        tp_driver_service(ds);
        tp_driver_service(dc);
    }
    printf("udp: %lu/%lu connections established in %.1f ms (%s loop)\n", (unsigned long)cs.n, (unsigned long)conns,
           (double)(tp_driver_now() - start) / 1000.0, loop_backend());
    start = next_tick = tp_driver_now();
    do {
        uint64_t now = tp_driver_now();
        if (now >= next_tick) {
            for (i = 0; i < cs.n; i++)
                tp_conn_queue_datagram(cs.conns[i], 1, body, sizeof body, 0, i);
            next_tick += 1000;
            if (next_tick < now)
                next_tick = now + 1000;
            tp_driver_flush(dc);
        }
        loop_run_once(l, 0);
        tp_driver_service(ds);
        tp_driver_service(dc);
        elapsed = tp_driver_now() - start;
    } while ((double)elapsed < seconds * 1e6);
    tp_driver_get_stats(ds, &st);
    printf("udp: server received %llu datagram frames, %llu UDP datagrams in %.2f s: %.0f datagrams/s in, "
           "%.0f out\n",
           (unsigned long long)ss.dgrams_rx, (unsigned long long)st.rx_datagrams, (double)elapsed / 1e6,
           (double)st.rx_datagrams / ((double)elapsed / 1e6), (double)st.tx_datagrams / ((double)elapsed / 1e6));
    printf("udp: client saw %llu acked, %llu lost\n", (unsigned long long)cs.acked, (unsigned long long)cs.lost);
    tp_driver_free(dc);
    tp_driver_free(ds);
    tp_endpoint_free(cli);
    tp_endpoint_free(srv);
    loop_free(l);
    free(ss.conns);
    free(cs.conns);
    return 0;
}

/* ---- two machines -------------------------------------------------------------- */

/* Fixed server identity for benchmarks only. */
static void bench_server_key(noise_keypair *kp)
{
    uint8_t priv[32];
    memset(priv, 0x5a, sizeof priv);
    noise_keypair_from_private(kp, priv);
}

typedef struct {
    /* in */
    int id, server;
    const char *host;
    uint16_t port;
    size_t conns, socks;
    double rate, seconds;
    /* out */
    int err;
    side s;
    double cpu_s, active_s;
    tp_driver_stats ds;
    tp_endpoint_stats es;
    uint64_t queued, xdp_rx, xdp_tx;
} worker;

static void server_thread(void *arg)
{
    worker *w = arg;
    noise_keypair kp;
    udp_sock u;
    loop *l = loop_new();
    tp_endpoint *ep;
    tp_driver *d;
    uint64_t start, end, first = 0, last = 0, prev_rx = 0;
    double cpu0;
    bench_server_key(&kp);
    w->s.cap = w->conns;
    w->s.conns = calloc(w->conns, sizeof *w->s.conns);
    if (l == NULL || w->s.conns == NULL || udp_open(&u, w->host, w->port, UDP_REUSEPORT | env_flags) != 0) {
        w->err = 1;
        return;
    }
    if (getenv("BENCH_XDP") != NULL &&
        udp_xdp_attach(&u, getenv("BENCH_XDP"), (unsigned)w->id, env_num("BENCH_XDP_GENERIC") ? UDP_XDP_GENERIC : 0u) != 0)
        fprintf(stderr, "server[%d]: AF_XDP unavailable, kernel UDP only\n", w->id);
    sock_setup(&u, w->id == 0);
    ep = make(&w->s, &kp, 1, tp_driver_now());
    d = ep ? tp_driver_new(l, u, ep) : NULL;
    if (d == NULL) {
        w->err = 1;
        return;
    }
    cpu0 = thread_cpu_s();
    start = tp_driver_now();
    end = start + (uint64_t)(w->seconds * 1e6);
    while (tp_driver_now() < end) {
        tp_driver_stats st;
        loop_run_once(l, tp_driver_timeout_ms(d) < 100 ? tp_driver_timeout_ms(d) : 100);
        tp_driver_service(d);
        tp_driver_get_stats(d, &st);
        if (st.rx_datagrams != prev_rx) {
            if (first == 0)
                first = tp_driver_now();
            last = tp_driver_now();
            prev_rx = st.rx_datagrams;
        }
    }
    w->cpu_s = thread_cpu_s() - cpu0;
    w->active_s = first ? (double)(last - first) / 1e6 : 0.0;
    udp_xdp_counts(tp_driver_socket(d), &w->xdp_rx, &w->xdp_tx);
    tp_driver_get_stats(d, &w->ds);
    tp_endpoint_get_stats(ep, &w->es);
    tp_driver_free(d);
    tp_endpoint_free(ep);
    loop_free(l);
}

#define MAX_CLIENT_SOCKS 1024

static void client_thread(void *arg)
{
    worker *w = arg;
    noise_keypair sk, ck;
    tp_peer peer;
    udp_addr ua;
    loop *l = loop_new();
    tp_endpoint **ep;
    tp_driver **d;
    size_t ns = w->socks, k;
    uint64_t start, end, t0;
    size_t i, next = 0;
    double owed = 0.0;
    static const uint8_t body[DGRAM_BYTES];
    bench_server_key(&sk);
    w->s.cap = w->conns;
    w->s.conns = calloc(w->conns, sizeof *w->s.conns);
    ep = calloc(ns, sizeof *ep);
    d = calloc(ns, sizeof *d);
    if (l == NULL || w->s.conns == NULL || ep == NULL || d == NULL || noise_keypair_generate(&ck) != 0 ||
        udp_addr_parse(&ua, w->host, w->port) != 0) {
        w->err = 1;
        return;
    }
    for (k = 0; k < ns; k++) {
        udp_sock u;
        if (udp_open(&u, ua.family == 6 ? "::" : "0.0.0.0", 0, env_flags) != 0) {
            w->err = 1;
            return;
        }
        sock_setup(&u, w->id == 0 && k == 0);
        ep[k] = make(&w->s, &ck, 0, tp_driver_now());
        d[k] = ep[k] ? tp_driver_new(l, u, ep[k]) : NULL;
        if (d[k] == NULL) {
            w->err = 1;
            return;
        }
    }
    memset(&peer, 0, sizeof peer);
    tp_addr_from_udp(&peer.addr, &ua);
    memcpy(peer.pub, sk.pub, 32);
    start = tp_driver_now();
    for (i = 0; i < w->conns; i++) {
        tp_endpoint_connect(ep[i % ns], tp_driver_now(), &peer, 1, "bench", 5, NULL, 0, NULL);
        if (i % 64 == 63) {
            loop_run_once(l, 0);
            for (k = 0; k < ns; k++)
                tp_driver_service(d[k]);
        }
    }
    while (w->s.n < w->conns && tp_driver_now() - start < 10000000u) {
        loop_run_once(l, 1);
        for (k = 0; k < ns; k++)
            tp_driver_service(d[k]);
    }
    if (w->id == 0)
        printf("client: thread 0 has %lu/%lu connections on %lu sockets after %.1f ms\n", (unsigned long)w->s.n,
               (unsigned long)w->conns, (unsigned long)ns, (double)(tp_driver_now() - start) / 1000.0);
    t0 = tp_driver_now();
    end = t0 + (uint64_t)(w->seconds * 1e6);
    for (;;) {
        uint64_t now = tp_driver_now();
        size_t due;
        if (now >= end)
            break;
        owed += (double)w->s.n * w->rate * (double)(now - t0) / 1e6;
        t0 = now;
        due = (size_t)owed;
        owed -= (double)due;
        for (i = 0; i < due && w->s.n > 0; i++) {
            if (next >= w->s.n)
                next = 0;
            if (tp_conn_queue_datagram(w->s.conns[next], 1, body, sizeof body, 0, w->queued) == 0)
                w->queued++;
            next++;
        }
        for (k = 0; k < ns; k++)
            tp_driver_flush(d[k]);
        loop_run_once(l, 0);
        for (k = 0; k < ns; k++)
            tp_driver_service(d[k]);
    }
    for (k = 0; k < ns; k++) {
        tp_driver_stats ds;
        tp_endpoint_stats es;
        tp_driver_get_stats(d[k], &ds);
        tp_endpoint_get_stats(ep[k], &es);
        w->ds.rx_datagrams += ds.rx_datagrams;
        w->ds.rx_batches += ds.rx_batches;
        w->ds.tx_datagrams += ds.tx_datagrams;
        w->ds.tx_batches += ds.tx_batches;
        w->ds.tx_blocked += ds.tx_blocked;
        w->es.conns += es.conns;
        tp_driver_free(d[k]);
        tp_endpoint_free(ep[k]);
    }
    free(d);
    free(ep);
    loop_free(l);
}

#ifdef __linux__
/* Busy and total jiffies over all CPUs (busy includes irq and softirq). */
static int proc_stat(unsigned long long *busy, unsigned long long *total, unsigned long long *soft)
{
    unsigned long long v[8] = {0};
    FILE *f = fopen("/proc/stat", "r");
    int n;
    if (f == NULL)
        return -1;
    n = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6],
               &v[7]);
    fclose(f);
    if (n != 8)
        return -1;
    *busy = v[0] + v[1] + v[2] + v[5] + v[6] + v[7];
    *total = *busy + v[3] + v[4];
    *soft = v[5] + v[6];
    return 0;
}
#endif

static int run_workers(int server, const char *host, uint16_t port, int threads, size_t conns, double rate,
                       double seconds, size_t socks)
{
    worker *w = calloc((size_t)threads, sizeof *w);
    thread_t *th = calloc((size_t)threads, sizeof *th);
    int i, err = 0;
    uint64_t rx = 0, tx = 0, frames = 0, txb = 0, blocked = 0, queued = 0, acked = 0, lost = 0, t0;
    double cpu = 0.0, wall;
#ifdef __linux__
    unsigned long long b0 = 0, tot0 = 0, b1 = 0, tot1 = 0, s0 = 0, s1 = 0;
    (void)proc_stat(&b0, &tot0, &s0);
#endif
    if (w == NULL || th == NULL || sock_global_init() != 0)
        return 1;
    t0 = tp_driver_now();
    for (i = 0; i < threads; i++) {
        w[i].id = i;
        w[i].server = server;
        w[i].host = host;
        w[i].port = port;
        w[i].conns = conns;
        w[i].socks = socks;
        w[i].rate = rate;
        w[i].seconds = seconds;
        if (thread_start(&th[i], server ? server_thread : client_thread, &w[i]) != 0)
            return 1;
    }
    for (i = 0; i < threads; i++)
        thread_join(th[i]);
    wall = (double)(tp_driver_now() - t0) / 1e6;
    printf("%s: %.2f s wall\n", server ? "server" : "client", wall);
#ifdef __linux__
    (void)proc_stat(&b1, &tot1, &s1);
#endif
    for (i = 0; i < threads; i++) {
        worker *x = &w[i];
        err |= x->err;
        rx += x->ds.rx_datagrams;
        txb += x->ds.tx_batches;
        blocked += x->ds.tx_blocked;
        tx += x->ds.tx_datagrams;
        frames += x->s.dgrams_rx;
        queued += x->queued;
        acked += x->s.acked;
        lost += x->s.lost;
        cpu += x->cpu_s;
        if (server)
            printf("server[%d]: %llu datagrams in (%.1f per recvmmsg), %llu out, %llu frames, %lu conns; "
                   "cpu %.2f s over %.2f s active: %.0f datagrams per cpu-second\n",
                   i, (unsigned long long)x->ds.rx_datagrams,
                   x->ds.rx_batches ? (double)x->ds.rx_datagrams / (double)x->ds.rx_batches : 0.0,
                   (unsigned long long)x->ds.tx_datagrams, (unsigned long long)x->s.dgrams_rx,
                   (unsigned long)x->es.conns, x->cpu_s, x->active_s,
                   x->cpu_s > 0 ? (double)x->ds.rx_datagrams / x->cpu_s : 0.0);
        if (server && (x->xdp_rx || x->xdp_tx))
            printf("server[%d]: AF_XDP path: %llu datagrams in, %llu out\n", i, (unsigned long long)x->xdp_rx,
                   (unsigned long long)x->xdp_tx);
    }
    if (server) {
        printf("server: %d threads, %llu datagrams in, %llu out, %llu datagram frames; loop threads used %.2f "
               "cpu-s: %.0f datagrams in per loop-thread cpu-second\n",
               threads, (unsigned long long)rx, (unsigned long long)tx, (unsigned long long)frames, cpu,
               cpu > 0 ? (double)rx / cpu : 0.0);
#ifdef __linux__
        if (tot1 > tot0) {
            double ncpu = (double)thread_cpu_count();
            double busy_cpu_s = (double)(b1 - b0) / (double)(tot1 - tot0) * ncpu * wall;
            printf("server: whole machine busy %.2f cpu-s of %.0f (softirq included): %.0f datagrams in per "
                   "machine cpu-second\n",
                   busy_cpu_s, ncpu * wall, busy_cpu_s > 0 ? (double)rx / busy_cpu_s : 0.0);
            {
                /* irq + softirq on every CPU (the receive path that ran
                 * outside the loop threads, plus some that interrupted
                 * them and is already in their time: a lower bound). */
                double soft_cpu_s = (double)(s1 - s0) / (double)(tot1 - tot0) * ncpu * wall;
                printf("server: irq+softirq on all CPUs %.2f cpu-s; loop threads + that: %.0f datagrams in per "
                       "cpu-second\n",
                       soft_cpu_s, cpu + soft_cpu_s > 0 ? (double)rx / (cpu + soft_cpu_s) : 0.0);
            }
        }
#endif
    } else {
        printf("client: %d threads x %lu conns, queued %llu datagrams (%.0f/s), sent %llu packets in %llu "
               "sendmmsg (%llu blocked), %llu acked, %llu lost\n",
               threads, (unsigned long)conns, (unsigned long long)queued, (double)queued / seconds,
               (unsigned long long)tx, (unsigned long long)txb, (unsigned long long)blocked, (unsigned long long)acked,
               (unsigned long long)lost);
    }
    for (i = 0; i < threads; i++)
        free(w[i].s.conns);
    free(w);
    free(th);
    return err;
}

static int arg_num(const char *s, int64_t lo, int64_t hi, int64_t *out)
{
    return slice_to_i64(slice_cstr(s), out) == 0 && *out >= lo && *out <= hi ? 0 : -1;
}

int main(int argc, char **argv)
{
    int64_t conns = 100, secs = 2, port, threads, rate;
    const char *mode = argc > 1 ? argv[1] : "mem";
    env_setup();
    log_set_level(env_num("BENCH_VERBOSE") ? LOG_INFO : LOG_WARN);
    if (strcmp(mode, "server") == 0) {
        if (argc != 6 || arg_num(argv[3], 1, 65535, &port) || arg_num(argv[4], 1, 256, &threads) ||
            arg_num(argv[5], 1, 3600, &secs)) {
            fprintf(stderr, "usage: bench_udp server BIND PORT THREADS SECONDS\n");
            return 2;
        }
        return run_workers(1, argv[2], (uint16_t)port, (int)threads, 200000, 0, (double)secs, 1);
    }
    if (strcmp(mode, "client") == 0) {
        int64_t socks = 1;
        if ((argc != 8 && argc != 9) || arg_num(argv[3], 1, 65535, &port) || arg_num(argv[4], 1, 256, &threads) ||
            arg_num(argv[5], 1, 100000, &conns) || arg_num(argv[6], 1, 1000000, &rate) ||
            arg_num(argv[7], 1, 3600, &secs) || (argc == 9 && arg_num(argv[8], 1, MAX_CLIENT_SOCKS, &socks))) {
            fprintf(stderr, "usage: bench_udp client HOST PORT THREADS CONNS RATE SECONDS [SOCKETS]\n");
            return 2;
        }
        if (socks > conns)
            socks = conns;
        return run_workers(0, argv[2], (uint16_t)port, (int)threads, (size_t)conns, (double)rate, (double)secs,
                           (size_t)socks);
    }
    if (argc > 2 && arg_num(argv[2], 1, 10000, &conns)) {
        fprintf(stderr, "bench_udp: conns 1..10000\n");
        return 2;
    }
    if (argc > 3 && arg_num(argv[3], 1, 60, &secs)) {
        fprintf(stderr, "bench_udp: seconds 1..60\n");
        return 2;
    }
    if (strcmp(mode, "mem") == 0)
        return bench_mem((size_t)conns, (double)secs);
    if (strcmp(mode, "voice") == 0)
        return bench_voice((size_t)conns, (double)secs);
    if (strcmp(mode, "udp") == 0)
        return bench_loopback((size_t)conns, (double)secs);
    fprintf(stderr, "usage: bench_udp mem|voice|udp [conns] [seconds] | server ... | client ...\n");
    return 2;
}

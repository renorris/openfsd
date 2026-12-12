/* Packets per second through the v2 transport.
 *
 *   bench_udp mem [conns] [seconds]   two endpoints in memory: no sockets,
 *                                     measures the transport itself (AEAD,
 *                                     framing, acks, congestion control)
 *   bench_udp udp [conns] [seconds]   the same over 127.0.0.1 through the
 *                                     event loop and the UDP driver, one thread
 *
 * Every client connection queues one 100-byte datagram per millisecond; the
 * server acknowledges. Reported: datagram packets the server received per
 * second of wall time and the CPU cost per packet on each side (mem mode).
 * Single-threaded; keep runs short on a workstation.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/slice.h"
#include "net/loop.h"
#include "net/udp.h"
#include "transport/driver.h"
#include "transport/transport.h"

#define DGRAM_BYTES 100

typedef struct {
    tp_conn **conns;
    size_t n, cap;
    uint64_t dgrams_rx, acked, lost;
} side;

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
    default: break;
    }
}

static tp_endpoint *make(side *s, const noise_keypair *kp, int server, uint64_t now)
{
    tp_config c;
    tp_config_default(&c);
    c.static_key = *kp;
    c.accept_incoming = server;
    c.handshake_rate = 1e9;
    c.handshake_burst = 1e9;
    c.max_conns = 100000;
    c.max_half_open = 100000;
    c.budget_bytes_per_s = 64u * 1024u * 1024u;
    c.on_event = on_event;
    c.ud = s;
    return tp_endpoint_new(&c, now);
}

static const tp_addr SRV = {4, {127, 0, 0, 1}, 1}, CLI = {4, {127, 0, 0, 2}, 2};

static uint64_t move(tp_endpoint *from, tp_endpoint *to, const tp_addr *src, uint64_t now, uint64_t *ns)
{
    static uint8_t pkt[V2_MAX_PACKET];
    uint64_t n = 0, t0 = (uint64_t)loop_now_us(), t1;
    for (;;) {
        tp_addr dst;
        size_t len = tp_endpoint_send(from, now, pkt, sizeof pkt, &dst);
        if (len == 0)
            break;
        tp_endpoint_receive(to, now, src, pkt, len);
        n++;
    }
    t1 = (uint64_t)loop_now_us();
    *ns += (t1 - t0) * 1000u;
    return n;
}

static int bench_mem(size_t conns, double seconds)
{
    noise_keypair sk, ck;
    side ss, cs;
    tp_endpoint *srv, *cli;
    tp_peer peer;
    uint64_t now = 1000000000ull, start, c2s = 0, s2c = 0, ns_c = 0, ns_s = 0, q0, elapsed;
    size_t i;
    static const uint8_t body[DGRAM_BYTES];
    memset(&ss, 0, sizeof ss);
    memset(&cs, 0, sizeof cs);
    ss.cap = cs.cap = conns;
    ss.conns = calloc(conns, sizeof *ss.conns);
    cs.conns = calloc(conns, sizeof *cs.conns);
    if (ss.conns == NULL || cs.conns == NULL || noise_keypair_generate(&sk) || noise_keypair_generate(&ck))
        return 1;
    srv = make(&ss, &sk, 1, now);
    cli = make(&cs, &ck, 0, now);
    if (srv == NULL || cli == NULL)
        return 1;
    peer.addr = SRV;
    memcpy(peer.pub, sk.pub, 32);
    q0 = (uint64_t)loop_now_us();
    for (i = 0; i < conns; i++)
        if (tp_endpoint_connect(cli, now, &peer, 1, "bench", 5, NULL, 0, NULL) == NULL)
            return 1;
    while (cs.n < conns || ss.n < conns) {
        uint64_t dummy = 0;
        move(cli, srv, &CLI, now, &dummy);
        move(srv, cli, &SRV, now, &dummy);
        now += 1000;
        tp_endpoint_on_timeout(srv, now);
        tp_endpoint_on_timeout(cli, now);
    }
    printf("mem: %lu connections established in %.1f ms (both sides' handshake CPU)\n", (unsigned long)conns,
           (double)((uint64_t)loop_now_us() - q0) / 1000.0);
    start = (uint64_t)loop_now_us();
    do {
        for (i = 0; i < cs.n; i++)
            tp_conn_queue_datagram(cs.conns[i], 1, body, sizeof body, 0, i);
        c2s += move(cli, srv, &CLI, now, &ns_c);
        s2c += move(srv, cli, &SRV, now, &ns_s);
        now += 1000;
        tp_endpoint_on_timeout(srv, now);
        tp_endpoint_on_timeout(cli, now);
        elapsed = (uint64_t)loop_now_us() - start;
    } while ((double)elapsed < seconds * 1e6);
    printf("mem: %llu packets client->server, %llu server->client in %.2f s wall\n", (unsigned long long)c2s,
           (unsigned long long)s2c, (double)elapsed / 1e6);
    printf("mem: %.0f packets/s through the pair (one thread doing both sides)\n",
           (double)(c2s + s2c) / ((double)elapsed / 1e6));
    printf("mem: server received %llu datagrams; client saw %llu acked, %llu lost\n",
           (unsigned long long)ss.dgrams_rx, (unsigned long long)cs.acked, (unsigned long long)cs.lost);
    printf("mem: cost per client packet (client send + server receive) %.0f ns; per server packet %.0f ns\n",
           c2s ? (double)ns_c / (double)c2s : 0.0, s2c ? (double)ns_s / (double)s2c : 0.0);
    tp_endpoint_free(cli);
    tp_endpoint_free(srv);
    free(ss.conns);
    free(cs.conns);
    return 0;
}

static int bench_udp(size_t conns, double seconds)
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

int main(int argc, char **argv)
{
    int64_t conns = 100, secs = 2;
    const char *mode = argc > 1 ? argv[1] : "mem";
    log_set_level(LOG_WARN);
    if (argc > 2 && (slice_to_i64(slice_cstr(argv[2]), &conns) != 0 || conns < 1 || conns > 10000)) {
        fprintf(stderr, "bench_udp: conns 1..10000\n");
        return 2;
    }
    if (argc > 3 && (slice_to_i64(slice_cstr(argv[3]), &secs) != 0 || secs < 1 || secs > 60)) {
        fprintf(stderr, "bench_udp: seconds 1..60\n");
        return 2;
    }
    if (strcmp(mode, "mem") == 0)
        return bench_mem((size_t)conns, (double)secs);
    if (strcmp(mode, "udp") == 0)
        return bench_udp((size_t)conns, (double)secs);
    fprintf(stderr, "usage: bench_udp mem|udp [conns] [seconds]\n");
    return 2;
}

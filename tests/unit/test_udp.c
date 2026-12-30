/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* UDP sockets and the v2 transport over real sockets on 127.0.0.1, driven
 * by the event loop (whichever backend this build uses). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "net/fjpool.h"
#include "core/log.h"
#include "net/loop.h"
#include "net/netif.h"
#include "net/udp.h"
#include "transport/driver.h"
#include "transport/transport.h"
#include "v2/msg.h"

static void test_addr(void)
{
    udp_addr a;
    char s[64];
    T_CASE("udp addresses parse and format");
    T_EQ_INT(udp_addr_parse(&a, "127.0.0.1", 6809), 0);
    T_EQ_INT(a.family, 4);
    T_EQ_INT(a.ip[0], 127);
    T_EQ_INT(a.ip[3], 1);
    udp_addr_format(&a, s, sizeof s);
    T_EQ_STR(s, "127.0.0.1:6809");
    T_EQ_INT(udp_addr_parse(&a, "::1", 5), 0);
    T_EQ_INT(a.family, 6);
    udp_addr_format(&a, s, sizeof s);
    T_EQ_STR(s, "[::1]:5");
    T_EQ_INT(udp_addr_parse(&a, "::ffff:10.1.2.3", 7), 0);
    T_EQ_INT(a.family, 4);
    T_EQ_INT(a.ip[0], 10);
    T_EQ_INT(a.ip[3], 3);
    T_EQ_INT(a.ip[4], 0);
    T_EQ_INT(udp_addr_parse(&a, "300.1.1.1", 1), -1);
    T_EQ_INT(udp_addr_parse(&a, "nonsense", 1), -1);
    T_EQ_INT(udp_addr_parse(&a, NULL, 1), -1);
}

/* How long a test waits for something that has to come. It goes on as soon as
 * it is there: this is for machines that stand still meanwhile. macOS has
 * been seen to keep a non-blocking send on loopback for half a minute. */
#define PATIENCE_MS 120000
#define NEVER_US 3600000000u /* for time limits that are not what a test is about */

/* Receive until n datagrams arrived. */
static int recv_some(udp_sock *u, udp_msg *m, int n)
{
    long long until = loop_now_ms() + PATIENCE_MS;
    int got = 0;
    while (got < n && loop_now_ms() < until) {
        int r = udp_recv_batch(u, m + got, n - got);
        if (r < 0)
            return -1;
        got += r;
    }
    return got;
}

/* A dual-stack socket on a port of its own; -1 if there is no IPv6. macOS
 * also hands out a port that someone else has on 127.0.0.1, who then gets
 * what is sent there over IPv4: so one datagram from v4 has to arrive. */
static int open_dual(udp_sock *d6, udp_sock *v4)
{
    int i, got = 0;
    for (i = 0; i < 20; i++) {
        uint8_t b[4] = {1, 2, 3, 4};
        udp_msg m;
        long long until;
        if (udp_open(d6, "::", 0, 0) != 0)
            return -1;
        memset(&m, 0, sizeof m);
        m.buf = b;
        m.len = m.cap = sizeof b;
        udp_addr_parse(&m.addr, "127.0.0.1", udp_local_port(d6));
        T_EQ_INT(udp_send_batch(v4, &m, 1), 1);
        until = loop_now_ms() + 1000;
        do
            got = udp_recv_batch(d6, &m, 1);
        while (got == 0 && loop_now_ms() < until);
        if (got == 1)
            return 0;
        udp_close(d6);
    }
    T_EQ_INT(got, 1); /* 20 ports, and nothing came over IPv4 */
    return -1;
}

static void test_sockets(void)
{
    udp_sock a, b, d6;
    udp_msg m[UDP_BATCH], r[UDP_BATCH];
    uint8_t out[UDP_BATCH][64], in[UDP_BATCH][2000];
    udp_addr to;
    int i, got;
    T_CASE("udp batch send and receive on 127.0.0.1");
    T_EQ_INT(udp_open(&a, "127.0.0.1", 0, 0), 0);
    T_EQ_INT(udp_open(&b, "127.0.0.1", 0, 0), 0);
    T_ASSERT(udp_local_port(&b) != 0);
    udp_addr_parse(&to, "127.0.0.1", udp_local_port(&b));
    for (i = 0; i < UDP_BATCH; i++) {
        memset(out[i], i, sizeof out[i]);
        m[i].buf = out[i];
        m[i].len = (size_t)(i + 1);
        m[i].addr = to;
        r[i].buf = in[i];
        r[i].cap = sizeof in[i];
    }
    T_EQ_INT(udp_recv_batch(&b, r, UDP_BATCH), 0); /* nothing yet: no block */
    T_EQ_INT(udp_send_batch(&a, m, UDP_BATCH), UDP_BATCH);
    got = recv_some(&b, r, UDP_BATCH);
    T_EQ_INT(got, UDP_BATCH);
    for (i = 0; i < got; i++) {
        T_EQ_INT(r[i].len, i + 1); /* loopback keeps order */
        T_EQ_INT(r[i].buf[0], i);
        T_EQ_INT(r[i].addr.family, 4);
        T_EQ_INT(r[i].addr.port, udp_local_port(&a));
    }
    /* an IPv6 destination from an IPv4 socket is dropped, not an error */
    udp_addr_parse(&m[0].addr, "::1", 9);
    m[1].addr = to;
    T_EQ_INT(udp_send_batch(&a, m, 2), 2);
    got = recv_some(&b, r, 1);
    T_EQ_INT(got, 1);
    T_EQ_INT(r[0].len, 2);

    T_CASE("udp dual-stack socket reports IPv4 peers as IPv4");
    if (open_dual(&d6, &a) == 0) {
        udp_addr_parse(&to, "127.0.0.1", udp_local_port(&d6));
        m[0].addr = to;
        m[0].len = 5;
        T_EQ_INT(udp_send_batch(&a, m, 1), 1);
        got = recv_some(&d6, r, 1);
        T_EQ_INT(got, 1);
        if (got == 1) {
            T_EQ_INT(r[0].addr.family, 4);
            T_EQ_INT(r[0].addr.ip[0], 127);
            /* and the reply to that IPv4 address goes out through the v6 socket */
            m[0].addr = r[0].addr;
            T_EQ_INT(udp_send_batch(&d6, m, 1), 1);
            T_EQ_INT(recv_some(&a, r, 1), 1);
        }
        udp_close(&d6);
    }
    T_CASE("udp over ::1");
    if (udp_open(&d6, "::1", 0, UDP_V6ONLY) == 0) {
        udp_sock e6;
        if (udp_open(&e6, "::1", 0, UDP_V6ONLY) == 0) {
            udp_addr_parse(&to, "::1", udp_local_port(&d6));
            m[0].addr = to;
            m[0].len = 7;
            T_EQ_INT(udp_send_batch(&e6, m, 1), 1);
            got = recv_some(&d6, r, 1);
            T_EQ_INT(got, 1);
            if (got == 1) {
                T_EQ_INT(r[0].addr.family, 6);
                T_EQ_INT(r[0].len, 7);
            }
            udp_close(&e6);
        }
        udp_close(&d6);
    }
#ifndef _WIN32
    T_CASE("udp SO_REUSEPORT lets two sockets share a port");
    {
        udp_sock x, y;
        T_EQ_INT(udp_open(&x, "127.0.0.1", 0, UDP_REUSEPORT), 0);
        T_EQ_INT(udp_open(&y, "127.0.0.1", udp_local_port(&x), UDP_REUSEPORT), 0);
        udp_close(&x);
        udp_close(&y);
    }
#endif
    udp_close(&a);
    udp_close(&b);
}

/* Receive until n datagrams arrived, asking for at most `per` per call (so a
 * batch can be smaller than what is waiting). */
static int recv_n(udp_sock *u, udp_msg *m, int n, int per)
{
    long long until = loop_now_ms() + PATIENCE_MS;
    int got = 0;
    while (got < n && loop_now_ms() < until) {
        int want = n - got < per ? n - got : per;
        int r = udp_recv_batch(u, m + got, want);
        if (r < 0)
            return -1;
        if (r > want)
            return -2;
        got += r;
    }
    return got;
}

#define MANY (3 * UDP_BATCH + 5)

static void test_batches(void)
{
    static uint8_t out[MANY][32], in[MANY][64], big[2000];
    static udp_msg m[MANY], r[MANY];
    udp_sock a, b, d6, e6;
    udp_addr to;
    long long until;
    int i, got, ok;

    T_CASE("udp: more datagrams than one batch, received in order across calls");
    T_EQ_INT(udp_open(&a, "127.0.0.1", 0, 0), 0);
    T_EQ_INT(udp_open(&b, "127.0.0.1", 0, 0), 0);
    udp_addr_parse(&to, "127.0.0.1", udp_local_port(&b));
    for (i = 0; i < MANY; i++) {
        memset(out[i], 0, sizeof out[i]);
        out[i][0] = (uint8_t)i;
        m[i].buf = out[i];
        m[i].len = 1 + (size_t)(i % 31);
        m[i].addr = to;
        r[i].buf = in[i];
        r[i].cap = sizeof in[i];
    }
    /* more than UDP_BATCH in one call: the call moves at most UDP_BATCH */
    got = 0;
    while (got < MANY) {
        int s = udp_send_batch(&a, m + got, MANY - got);
        if (s <= 0)
            break;
        T_ASSERT(s <= MANY - got);
        got += s;
    }
    T_EQ_INT(got, MANY);
    until = loop_now_ms() + PATIENCE_MS;
    do
        got = udp_recv_batch(&b, r, MANY);
    while (got == 0 && loop_now_ms() < until);
    T_ASSERT(got >= 1 && got <= UDP_BATCH); /* n is capped; not all may be there yet */
    if (got < 1)
        got = 0;
    got += recv_n(&b, r + got, MANY - got, 7);
    T_EQ_INT(got, MANY);
    ok = 1;
    for (i = 0; i < got; i++)
        if (r[i].len != 1 + (size_t)(i % 31) || r[i].buf[0] != (uint8_t)i || r[i].addr.port != udp_local_port(&a))
            ok = 0;
    T_ASSERT(ok);
    T_EQ_INT(udp_recv_batch(&b, r, UDP_BATCH), 0); /* drained: no block */
    T_EQ_INT(udp_recv_batch(&b, r, 0), 0);

    T_CASE("udp: udp_send_many: more than one call's worth, one address that cannot be reached");
    {
        enum { N = UDP_SEND_MANY + 10 }; /* a multiple of 3 */
        static udp_msg q[N];
        static uint8_t word[N][32];
        udp_msg one;
        udp_sock ears[3];
        for (i = 0; i < 3; i++)
            T_EQ_INT(udp_open(&ears[i], "127.0.0.1", 0, 0), 0);
        for (i = 0; i < N; i++) {
            memset(word[i], i, sizeof word[i]);
            q[i].buf = word[i];
            q[i].len = 1 + (size_t)(i % 31);
            udp_addr_parse(&q[i].addr, i == 20 ? "2001:db8::1" : "127.0.0.1", udp_local_port(&ears[i % 3]));
        }
        T_EQ_INT(udp_send_many(&a, q, N), N);
        T_EQ_INT(udp_send_many(&a, q, 0), 0);
        for (i = 0; i < N; i++) {
            if (i == 20)
                continue;
            one.buf = in[0];
            one.cap = sizeof in[0];
            T_EQ_INT(recv_n(&ears[i % 3], &one, 1, 1), 1);
            T_ASSERT(one.len == 1 + (size_t)(i % 31) && one.buf[0] == i && one.buf[one.len - 1] == i);
        }
        for (i = 0; i < 3; i++)
            udp_close(&ears[i]);
    }

    T_CASE("udp: a datagram longer than the buffer is dropped, its neighbours kept");
    memset(big, 0xab, sizeof big);
    for (i = 0; i < 6; i++) {
        m[i].buf = i == 1 || i == 4 ? big : out[i];
        m[i].len = i == 1 || i == 4 ? sizeof big : 3;
        out[i][0] = (uint8_t)(100 + i);
        r[i].cap = sizeof in[i];
    }
    T_EQ_INT(udp_send_batch(&a, m, 6), 6);
    got = recv_n(&b, r, 4, UDP_BATCH);
    T_EQ_INT(got, 4);
    if (got == 4) {
        T_EQ_INT(r[0].buf[0], 100);
        T_EQ_INT(r[1].buf[0], 102);
        T_EQ_INT(r[2].buf[0], 103);
        T_EQ_INT(r[3].buf[0], 105);
        T_EQ_INT(r[3].len, 3);
        T_ASSERT(r[1].buf == in[1]); /* the bytes moved into the caller's slots */
    }
    /* a datagram exactly the buffer size is kept */
    m[0].buf = big;
    m[0].len = sizeof in[0];
    T_EQ_INT(udp_send_batch(&a, m, 1), 1);
    T_EQ_INT(recv_n(&b, r, 1, 1), 1);
    T_EQ_INT(r[0].len, sizeof in[0]);
    T_EQ_INT(udp_recv_batch(&b, r, UDP_BATCH), 0);

    T_CASE("udp: a send that fails mid-batch drops that datagram and sends the rest");
    {
        static uint8_t huge[70000]; /* over the IPv4 UDP maximum: EMSGSIZE */
        for (i = 0; i < 6; i++) {
            m[i].buf = out[i];
            m[i].len = 2;
            m[i].addr = to;
            out[i][0] = (uint8_t)(50 + i);
        }
        m[2].buf = huge;
        m[2].len = sizeof huge;
        udp_addr_parse(&m[4].addr, "::1", 9); /* unreachable from an IPv4 socket */
        T_EQ_INT(udp_send_batch(&a, m, 6), 6);
        got = recv_n(&b, r, 4, UDP_BATCH);
        T_EQ_INT(got, 4);
        if (got == 4) {
            T_EQ_INT(r[0].buf[0], 50);
            T_EQ_INT(r[1].buf[0], 51);
            T_EQ_INT(r[2].buf[0], 53);
            T_EQ_INT(r[3].buf[0], 55);
        }
        T_EQ_INT(udp_send_batch(&a, m, 0), 0);
    }

    T_CASE("udp: one dual-stack batch mixes IPv4 and IPv6 sources");
    if (open_dual(&d6, &a) == 0) {
        if (udp_open(&e6, "::1", 0, UDP_V6ONLY) == 0) {
            int v4 = 0, v6 = 0;
            for (i = 0; i < 2 * UDP_BATCH; i++) {
                udp_sock *from = i % 2 ? &e6 : &a;
                m[0].buf = out[0];
                m[0].len = 1;
                udp_addr_parse(&m[0].addr, i % 2 ? "::1" : "127.0.0.1", udp_local_port(&d6));
                T_EQ_INT(udp_send_batch(from, m, 1), 1);
            }
            got = recv_n(&d6, r, 2 * UDP_BATCH, UDP_BATCH);
            T_EQ_INT(got, 2 * UDP_BATCH);
            for (i = 0; i < got; i++) {
                if (r[i].addr.family == 4 && r[i].addr.port == udp_local_port(&a) && r[i].addr.ip[0] == 127)
                    v4++;
                else if (r[i].addr.family == 6 && r[i].addr.port == udp_local_port(&e6) && r[i].addr.ip[15] == 1)
                    v6++;
            }
            T_EQ_INT(v4, UDP_BATCH);
            T_EQ_INT(v6, UDP_BATCH);
            /* replies to both families leave through the dual-stack socket */
            for (i = 0; i < 2; i++) {
                m[i].buf = out[i];
                m[i].len = 1;
            }
            udp_addr_parse(&m[0].addr, "127.0.0.1", udp_local_port(&a));
            udp_addr_parse(&m[1].addr, "::1", udp_local_port(&e6));
            T_EQ_INT(udp_send_batch(&d6, m, 2), 2);
            T_EQ_INT(recv_n(&a, r, 1, 1), 1);
            T_EQ_INT(recv_n(&e6, r, 1, 1), 1);
            udp_close(&e6);
        }
        udp_close(&d6);
    }

#ifndef _WIN32
    T_CASE("udp: SO_REUSEPORT sockets together receive everything sent to the port");
    {
        udp_sock rs[4], src[16];
        int per[4], total = 0, spread = 0, j;
        T_EQ_INT(udp_open(&rs[0], "127.0.0.1", 0, UDP_REUSEPORT), 0);
        for (j = 1; j < 4; j++)
            T_EQ_INT(udp_open(&rs[j], "127.0.0.1", udp_local_port(&rs[0]), UDP_REUSEPORT), 0);
        udp_addr_parse(&to, "127.0.0.1", udp_local_port(&rs[0]));
        for (j = 0; j < 16; j++) {
            T_EQ_INT(udp_open(&src[j], "127.0.0.1", 0, 0), 0);
            for (i = 0; i < 4; i++) {
                m[i].buf = out[i];
                m[i].len = 4;
                m[i].addr = to;
            }
            T_EQ_INT(udp_send_batch(&src[j], m, 4), 4);
        }
        {
            until = loop_now_ms() + PATIENCE_MS;
            memset(per, 0, sizeof per);
            while (total < 64 && loop_now_ms() < until)
                for (j = 0; j < 4; j++) {
                    int k = udp_recv_batch(&rs[j], r, UDP_BATCH);
                    if (k > 0) {
                        per[j] += k;
                        total += k;
                    }
                }
        }
        T_EQ_INT(total, 64);
        for (j = 0; j < 4; j++)
            if (per[j] > 0)
                spread++;
#ifdef __linux__
        /* Linux hashes each source to one socket: 16 sources over 4 sockets */
        T_ASSERT(spread >= 2);
#else
        T_ASSERT(spread >= 1);
#endif
        for (j = 0; j < 16; j++)
            udp_close(&src[j]);
        for (j = 0; j < 4; j++)
            udp_close(&rs[j]);
    }
    T_CASE("udp: without SO_REUSEPORT a second bind to the port fails");
    {
        udp_sock x, y;
        T_EQ_INT(udp_open(&x, "127.0.0.1", 0, 0), 0);
        T_EQ_INT(udp_open(&y, "127.0.0.1", udp_local_port(&x), 0), -1);
        T_ASSERT(y.fd == SOCK_INVALID);
        udp_close(&x);
    }
#endif
    udp_close(&a);
    udp_close(&b);
}

/* ---- transport over the loop ---------------------------------------------- */

#define NCLI_EP 4
#define CONNS_PER_EP 50
#define MSGS_PER_CONN 5
#define DGRAMS_PER_CONN 5

typedef struct {
    int established, closed, msgs, dgrams, acked, lost, time_samples, failovers;
    size_t server_index;
} cli_stats;

typedef struct {
    int accepts, established, closed, msgs, dgrams;
} srv_stats;

static void srv_event(void *ud, const tp_event *ev)
{
    srv_stats *s = ud;
    switch (ev->type) {
    case TP_EV_ESTABLISHED: s->established++; break;
    case TP_EV_MESSAGE:
        s->msgs++;
        tp_conn_send_message(ev->conn, ev->data, ev->len); /* echo */
        break;
    case TP_EV_DATAGRAM:
        s->dgrams++;
        tp_conn_queue_datagram(ev->conn, ev->dgram_type, ev->data, ev->len, 1, 0);
        break;
    case TP_EV_CLOSED: s->closed++; break;
    default: break;
    }
}

static int srv_accept(void *ud, const tp_accept_info *info, uint8_t *reply, size_t cap, size_t *reply_len,
                      void **user)
{
    srv_stats *s = ud;
    (void)info;
    (void)user;
    s->accepts++;
    if (cap >= 7) {
        memcpy(reply, "welcome", 7);
        *reply_len = 7;
    }
    return 0;
}

static void cli_event(void *ud, const tp_event *ev)
{
    cli_stats *s = ud;
    switch (ev->type) {
    case TP_EV_ESTABLISHED:
        s->established++;
        s->server_index = ev->server_index;
        if (ev->len == 7 && memcmp(ev->data, "welcome", 7) == 0) {
            int i;
            char msg[64];
            for (i = 0; i < MSGS_PER_CONN; i++) {
                memset(msg, 'a' + i, sizeof msg);
                tp_conn_send_message(ev->conn, msg, (size_t)(10 + i));
            }
            for (i = 0; i < DGRAMS_PER_CONN; i++)
                tp_conn_queue_datagram(ev->conn, 3, "dgram", 5, 0, (uint64_t)i);
        }
        break;
    case TP_EV_MESSAGE: s->msgs++; break;
    case TP_EV_DATAGRAM: s->dgrams++; break;
    case TP_EV_DGRAM_ACKED: s->acked++; break;
    case TP_EV_DGRAM_LOST: s->lost++; break;
    case TP_EV_TIME_SAMPLE: s->time_samples++; break;
    case TP_EV_FAILOVER: s->failovers++; break;
    case TP_EV_CLOSED: s->closed++; break;
    default: break;
    }
}

typedef struct {
    loop *l;
    tp_driver *drv[2 + NCLI_EP];
    int ndrv;
} rig;

static void rig_spin(rig *r, int (*done)(void *), void *ud, long long ms)
{
    long long until = loop_now_ms() + ms;
    while (loop_now_ms() < until && !(done && done(ud))) {
        int i, t = 50;
        for (i = 0; i < r->ndrv; i++) {
            int ti = tp_driver_timeout_ms(r->drv[i]);
            if (ti < t)
                t = ti;
        }
        loop_run_once(r->l, t);
        for (i = 0; i < r->ndrv; i++)
            tp_driver_service(r->drv[i]);
    }
}

typedef struct {
    cli_stats *cs;
    srv_stats *ss;
} done_ctx;

static int all_echoed(void *ud)
{
    done_ctx *d = ud;
    int i;
    for (i = 0; i < NCLI_EP; i++)
        if (d->cs[i].msgs < CONNS_PER_EP * MSGS_PER_CONN || d->cs[i].acked + d->cs[i].lost < CONNS_PER_EP * DGRAMS_PER_CONN)
            return 0;
    return 1;
}

/* No connection ends, fails over or drops a datagram because this program
 * stood still: that is test_transport.c's subject, in simulated time. */
static void patient(tp_config *cfg)
{
    cfg->idle_timeout_us = cfg->handshake_timeout_us = cfg->failover_us = NEVER_US;
    cfg->dgram_max_age_us = NEVER_US;
}

static int all_sampled(void *ud)
{
    done_ctx *d = ud;
    int i;
    for (i = 0; i < NCLI_EP; i++)
        if (d->cs[i].time_samples < CONNS_PER_EP)
            return 0;
    return 1;
}

static tp_endpoint *make_ep(tp_config *cfg, const noise_keypair *kp, int server, void *ud)
{
    tp_config_default(cfg);
    patient(cfg);
    cfg->static_key = *kp;
    cfg->accept_incoming = server;
    cfg->handshake_rate = 1e6; /* every client shares 127.0.0.1 */
    cfg->handshake_burst = 1e6;
    cfg->ud = ud;
    if (server) {
        cfg->on_event = srv_event;
        cfg->on_accept = srv_accept;
    } else {
        cfg->on_event = cli_event;
    }
    return tp_endpoint_new(cfg, tp_driver_now());
}

/* ---- Linux offloads (GSO on send, GRO on receive) ------------------------- */

static void fill_dgram(uint8_t *p, size_t n, unsigned id)
{
    size_t i;
    for (i = 0; i < n; i++)
        p[i] = (uint8_t)(id * 7u + i);
}

static int check_dgram(const uint8_t *p, size_t n, unsigned id)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i] != (uint8_t)(id * 7u + i))
            return 0;
    return 1;
}

/* Receive `want` datagrams from u, splitting coalesced buffers; checks
 * sizes and bytes in send order. Returns how many matched. */
static int recv_split(udp_sock *u, uint8_t *bufs, size_t cap, int nbufs, const size_t *sizes, const unsigned *ids,
                      int want, int *coalesced)
{
    udp_msg m[UDP_BATCH];
    long long until = loop_now_ms() + PATIENCE_MS;
    int got = 0, ok = 0, i;
    while (got < want && loop_now_ms() < until) {
        int r;
        for (i = 0; i < nbufs; i++) {
            m[i].buf = bufs + (size_t)i * cap;
            m[i].cap = cap;
        }
        r = udp_recv_batch(u, m, nbufs);
        if (r < 0)
            return -1;
        for (i = 0; i < r; i++) {
            size_t off = 0, seg = m[i].seg ? m[i].seg : m[i].len;
            if (m[i].seg)
                (*coalesced)++;
            while (off < m[i].len && got < want) {
                size_t n = m[i].len - off < seg ? m[i].len - off : seg;
                ok += n == sizes[got] && check_dgram(m[i].buf + off, n, ids[got]);
                got++;
                off += n;
            }
        }
    }
    return ok;
}

static void test_offload(void)
{
    enum { N = 60 };
    static uint8_t out[N][1200], big[4][UDP_GRO_BUF];
    static udp_msg m[N];
    size_t sizes_b[N], sizes_c[N];
    unsigned ids_b[N], ids_c[N];
    int nb = 0, nc = 0, i, sent = 0, coalesced = 0;
    udp_sock a, b, c;
    T_CASE("udp segmentation offload: runs to one address arrive as separate datagrams, in order");
    T_EQ_INT(udp_open(&a, "127.0.0.1", 0, 0), 0);
    T_EQ_INT(udp_open(&b, "127.0.0.1", 0, 0), 0);
    T_EQ_INT(udp_open(&c, "127.0.0.1", 0, UDP_RECV_GRO), 0);
#ifdef __linux__
    T_ASSERT(a.feat & UDP_FEAT_GSO);
    T_ASSERT(c.feat & UDP_FEAT_GRO);
    T_ASSERT(!(b.feat & UDP_FEAT_GRO));
#else
    T_EQ_INT(a.feat, 0);
    T_EQ_INT(c.feat, 0);
#endif
    /* Runs of equal sizes with a shorter last one, a size change, two
     * destinations interleaved, and singles. */
    for (i = 0; i < N; i++) {
        size_t len = i < 20 ? 300 : i == 20 ? 120 : i < 35 ? 1200 : i < 50 ? (size_t)(i % 2 ? 200 : 64) : 500;
        int to_c = i >= 35 && i < 50 && (i % 2) == 0;
        fill_dgram(out[i], len, (unsigned)i);
        m[i].buf = out[i];
        m[i].len = len;
        T_EQ_INT(udp_addr_parse(&m[i].addr, "127.0.0.1", udp_local_port(to_c ? &c : &b)), 0);
        if (to_c) {
            sizes_c[nc] = len;
            ids_c[nc++] = (unsigned)i;
        } else {
            sizes_b[nb] = len;
            ids_b[nb++] = (unsigned)i;
        }
    }
    {
        long long until = loop_now_ms() + PATIENCE_MS;
        while (sent < N && loop_now_ms() < until) {
            int r = udp_send_batch(&a, m + sent, N - sent > UDP_BATCH ? UDP_BATCH : N - sent);
            T_ASSERT(r >= 0);
            sent += r;
        }
    }
    T_EQ_INT(sent, N);
    T_EQ_INT(recv_split(&b, big[0], UDP_GRO_BUF, 4, sizes_b, ids_b, nb, &coalesced), nb);
    T_EQ_INT(coalesced, 0); /* b did not ask for GRO: the kernel splits for it */
    T_EQ_INT(recv_split(&c, big[0], UDP_GRO_BUF, 4, sizes_c, ids_c, nc, &coalesced), nc);

    T_CASE("udp receive coalescing: one flow's run arrives whole and splits back exactly");
    {
        enum { RUN = 30 };
        size_t sz[RUN];
        unsigned id[RUN];
        for (i = 0; i < RUN; i++) {
            sz[i] = i == RUN - 1 ? 77 : 400;
            id[i] = 100u + (unsigned)i;
            fill_dgram(out[i], sz[i], id[i]);
            m[i].buf = out[i];
            m[i].len = sz[i];
            T_EQ_INT(udp_addr_parse(&m[i].addr, "127.0.0.1", udp_local_port(&c)), 0);
        }
        T_EQ_INT(udp_send_batch(&a, m, RUN), RUN);
        coalesced = 0;
        T_EQ_INT(recv_split(&c, big[0], UDP_GRO_BUF, 4, sz, id, RUN, &coalesced), RUN);
#ifdef __linux__
        T_ASSERT(coalesced >= 1);
#endif
    }
    {
        int rcv = 0, snd = 0;
        T_CASE("udp socket buffers can be set and read back");
        (void)udp_set_buffers(&b, 1 << 20, 1 << 20, &rcv, &snd);
        T_ASSERT(rcv > 0 && snd > 0);
        T_ASSERT(udp_send_buffer(&b) > 0 && udp_send_buffer(&b) <= snd);
    }
    udp_close(&a);
    udp_close(&b);
    udp_close(&c);
}

static void test_transport_loopback(unsigned flags, unsigned shards)
{
    fjpool *pool = NULL;
    rig r;
    noise_keypair skey, ckey;
    tp_config scfg, ccfg[NCLI_EP];
    tp_endpoint *srv, *cli[NCLI_EP];
    srv_stats ss;
    cli_stats cs[NCLI_EP];
    udp_sock su;
    tp_peer peer;
    done_ctx dc;
    int i, j, ok = 1;
    char what[192];

    snprintf(what, sizeof what, "transport over 127.0.0.1 through the %s loop: %d connections%s%s", loop_backend(),
             NCLI_EP * CONNS_PER_EP, flags & UDP_RECV_GRO ? " (GRO sockets)" : "",
             shards > 1 ? " (server reads a group of sockets in parallel)" : "");
    T_CASE(what);
    memset(&r, 0, sizeof r);
    memset(&ss, 0, sizeof ss);
    memset(cs, 0, sizeof cs);
    T_EQ_INT(noise_keypair_generate(&skey), 0);
    T_EQ_INT(noise_keypair_generate(&ckey), 0);
    r.l = loop_new();
    T_ASSERT(r.l != NULL);
    srv = make_ep(&scfg, &skey, 1, &ss);
    T_ASSERT(srv != NULL);
    T_EQ_INT(udp_open(&su, "127.0.0.1", 0, flags | (shards > 1 ? UDP_REUSEPORT : 0u)), 0);
    if (r.l == NULL || srv == NULL)
        return;
    memset(&peer, 0, sizeof peer);
    peer.addr.family = 4;
    peer.addr.ip[0] = 127;
    peer.addr.ip[3] = 1;
    peer.addr.port = udp_local_port(&su);
    memcpy(peer.pub, skey.pub, 32);
    r.drv[r.ndrv++] = tp_driver_new(r.l, su, srv);
    if (shards > 1) {
        udp_sock more[8];
        for (i = 0; i < (int)shards - 1; i++)
            T_EQ_INT(udp_open(&more[i], "127.0.0.1", peer.addr.port, UDP_REUSEPORT), 0);
        pool = fj_start(2);
        T_ASSERT(pool != NULL);
        fj_fill(pool);
        T_EQ_INT(tp_driver_shard_rx(r.drv[0], pool, more, shards - 1u), 0);
    }
    for (i = 0; i < NCLI_EP; i++) {
        udp_sock cu;
        cli[i] = make_ep(&ccfg[i], &ckey, 0, &cs[i]);
        T_EQ_INT(udp_open(&cu, "127.0.0.1", 0, flags), 0);
        r.drv[r.ndrv++] = tp_driver_new(r.l, cu, cli[i]);
        for (j = 0; j < CONNS_PER_EP; j++)
            if (tp_endpoint_connect(cli[i], tp_driver_now(), &peer, 1, "hello", 5, NULL, 0, NULL) == NULL)
                ok = 0;
        tp_driver_flush(r.drv[r.ndrv - 1]);
    }
    T_ASSERT(ok);
    for (i = 0; i < r.ndrv; i++)
        T_ASSERT(r.drv[i] != NULL);
    dc.cs = cs;
    dc.ss = &ss;
    rig_spin(&r, all_echoed, &dc, PATIENCE_MS);
    T_ASSERT(all_echoed(&dc));
    T_ASSERT(ss.accepts >= NCLI_EP * CONNS_PER_EP); /* on a busy machine a client asks again and is let in twice */
    T_EQ_INT(ss.established, NCLI_EP * CONNS_PER_EP);
    T_EQ_INT(ss.msgs, NCLI_EP * CONNS_PER_EP * MSGS_PER_CONN);
    for (i = 0; i < NCLI_EP; i++) {
        T_EQ_INT(cs[i].established, CONNS_PER_EP);
        T_EQ_INT(cs[i].msgs, CONNS_PER_EP * MSGS_PER_CONN);
        T_EQ_INT(cs[i].acked + cs[i].lost, CONNS_PER_EP * DGRAMS_PER_CONN);
        T_ASSERT(cs[i].acked > 0); /* how many the kernel loses depends on what else runs */
        T_EQ_INT(cs[i].closed, 0);
    }
    /* a moment of idling: time samples flow, nothing closes */
    rig_spin(&r, NULL, NULL, 600);
    rig_spin(&r, all_sampled, &dc, PATIENCE_MS);
    for (i = 0; i < NCLI_EP; i++) {
        T_ASSERT(cs[i].time_samples >= CONNS_PER_EP);
        T_EQ_INT(cs[i].closed, 0);
    }
    {
        tp_driver_stats ds;
        tp_driver_get_stats(r.drv[0], &ds);
        T_ASSERT(ds.rx_datagrams > 0 && ds.tx_datagrams > 0);
        T_EQ_INT(ds.rx_sockets, shards > 1 ? shards : 1u);
    }
    for (i = r.ndrv - 1; i >= 0; i--)
        tp_driver_free(r.drv[i]);
    fj_stop(pool);
    for (i = 0; i < NCLI_EP; i++)
        tp_endpoint_free(cli[i]);
    tp_endpoint_free(srv);
    loop_free(r.l);
}

/* ---- voice through the driver --------------------------------------------- */

#define TALK_FRAMES 25
#define TALK_ENOUGH (TALK_FRAMES * NCLI_EP * CONNS_PER_EP * 9 / 10)
#define TALK_ROOM 4 /* frames of one receive round */
#define TALK_TASKS 3

typedef struct {
    tp_driver *drv;
    fjpool *pool;                    /* NULL: tp_driver_voice_fan */
    tp_voice_tx *tx[TALK_TASKS];     /* with a pool, one per task */
    tp_voice_to to[NCLI_EP * CONNS_PER_EP];
    size_t n;
    int closed, rounds, passed; /* passed on, in frames */
    /* taken in by on_voice, passed on by the hook */
    uint8_t body[TALK_ROOM][64];
    size_t len[TALK_ROOM];
    tp_conn *from[TALK_ROOM];
    int nframes, heard, missed; /* missed: no room, a round brought too many */
    /* of the round the tasks work on */
    uint64_t now;
} talk_srv;

typedef struct {
    int established, closed, failovers, voices, bad;
    tp_conn *first;
} talk_cli;

static void talk_srv_event(void *ud, const tp_event *ev)
{
    talk_srv *t = ud;
    if (ev->type == TP_EV_ESTABLISHED) {
        T_EQ_INT(tp_conn_set_caps(ev->conn, V2_CAP_VOICE, V2_CAP_VOICE), 1);
        if (t->n == NCLI_EP * CONNS_PER_EP)
            return; /* the one through another socket only talks */
        t->to[t->n].conn = ev->conn;
        t->to[t->n].head_len = 2;
        t->to[t->n].head[0] = 0xee;
        t->to[t->n].head[1] = 0x01;
        t->n++;
    } else if (ev->type == TP_EV_CLOSED) {
        t->closed++;
    }
}

static void talk_srv_voice(void *ud, const tp_voice_rx *v)
{
    talk_srv *t = ud;
    t->heard++;
    if (t->nframes < TALK_ROOM && v->len <= sizeof t->body[0]) {
        memcpy(t->body[t->nframes], v->data, v->len);
        t->len[t->nframes] = v->len;
        t->from[t->nframes] = v->conn;
        t->nframes++;
    } else {
        t->missed++;
    }
}

static void talk_task(void *ctx, size_t a, size_t b, unsigned worker)
{
    talk_srv *t = ctx;
    size_t k;
    int i;
    (void)worker;
    for (k = a; k < b; k++) {
        size_t lo = t->n * k / TALK_TASKS, hi = t->n * (k + 1) / TALK_TASKS;
        for (i = 0; i < t->nframes; i++)
            tp_voice_tx_fan(t->tx[k], t->now, 5, t->to + lo, hi - lo, t->body[i], t->len[i]);
        tp_voice_tx_flush(t->tx[k]);
    }
}

static void talk_round(void *ud, tp_driver *d, uint64_t now)
{
    talk_srv *t = ud;
    int i;
    T_ASSERT(d == t->drv);
    t->rounds++;
    t->now = now;
    if (t->nframes && t->pool != NULL) {
        fj_run(t->pool, talk_task, t, TALK_TASKS, 1);
        for (i = 0; i < TALK_TASKS; i++)
            tp_voice_tx_done(t->tx[i]);
    } else {
        for (i = 0; i < t->nframes; i++)
            tp_driver_voice_fan(d, now, 5, t->to, t->n, t->body[i], t->len[i]);
    }
    t->passed += t->nframes;
    t->nframes = 0;
}

static void talk_cli_event(void *ud, const tp_event *ev)
{
    talk_cli *c = ud;
    if (ev->type == TP_EV_ESTABLISHED) {
        c->established++;
        if (c->first == NULL)
            c->first = ev->conn;
        T_EQ_INT(tp_conn_set_caps(ev->conn, V2_CAP_VOICE, V2_CAP_VOICE), 1);
    } else if (ev->type == TP_EV_CLOSED) {
        c->closed++;
    } else if (ev->type == TP_EV_FAILOVER) {
        c->failovers++;
    }
}

static void talk_cli_voice(void *ud, const tp_voice_rx *v)
{
    talk_cli *c = ud;
    size_t i;
    c->voices++;
    if (v->type != 5 || v->len != 2 + 40 || v->data[0] != 0xee || v->data[1] != 0x01)
        c->bad++;
    else
        for (i = 3; i < v->len; i++)
            c->bad += v->data[i] != v->data[2];
}

typedef struct {
    const talk_srv *srv;
    const talk_cli *cli;
} talk_ctx;

static int talk_up(void *ud)
{
    const talk_ctx *t = ud;
    int i;
    for (i = 0; i < NCLI_EP; i++)
        if (t->cli[i].established < CONNS_PER_EP)
            return 0;
    return t->srv->n == NCLI_EP * CONNS_PER_EP; /* the last answers reached the server */
}

static int talk_heard(const talk_cli *c)
{
    int i, n = 0;
    for (i = 0; i < NCLI_EP; i++)
        n += c[i].voices;
    return n;
}

/* Which of a client's two sockets its datagrams come from. */
typedef struct {
    uint16_t own, more;
    int from_own, from_more;
} port_count;

static int count_port(void *ud, uint64_t now, const tp_addr *from, const uint8_t *data, size_t len)
{
    port_count *p = ud;
    (void)now;
    (void)data;
    (void)len;
    p->from_own += from->port == p->own;
    p->from_more += from->port == p->more;
    return 1;
}

static void test_voice_loopback(unsigned shards, int tasks)
{
    fjpool *pool = NULL;
    rig r;
    noise_keypair skey, ckey;
    tp_config scfg, ccfg[NCLI_EP];
    tp_endpoint *srv, *cli[NCLI_EP];
    static talk_srv ts;
    talk_cli tc[NCLI_EP];
    talk_ctx tx;
    udp_sock su;
    tp_peer peer;
    tp_driver_stats ds;
    tp_conn_stats cs;
    int i, j, said = 0;
    char what[160];

    snprintf(what, sizeof what, "voice over 127.0.0.1: one talks, the hook passes it on to %d%s%s",
             NCLI_EP * CONNS_PER_EP, shards > 1 ? " (a group of sockets)" : "", tasks ? " (several tasks)" : "");
    T_CASE(what);
    memset(&r, 0, sizeof r);
    memset(&ts, 0, sizeof ts);
    memset(tc, 0, sizeof tc);
    T_EQ_INT(noise_keypair_generate(&skey), 0);
    T_EQ_INT(noise_keypair_generate(&ckey), 0);
    r.l = loop_new();
    T_ASSERT(r.l != NULL);
    if (r.l == NULL)
        return;
    tp_config_default(&scfg);
    patient(&scfg);
    scfg.static_key = skey;
    scfg.accept_incoming = 1;
    scfg.handshake_rate = scfg.handshake_burst = 1e6; /* every client shares 127.0.0.1 */
    scfg.ud = &ts;
    scfg.on_event = talk_srv_event;
    scfg.on_voice = talk_srv_voice;
    srv = tp_endpoint_new(&scfg, tp_driver_now());
    T_ASSERT(srv != NULL);
    T_EQ_INT(udp_open(&su, "127.0.0.1", 0, shards > 1 ? UDP_REUSEPORT : 0u), 0);
    memset(&peer, 0, sizeof peer);
    peer.addr.family = 4;
    peer.addr.ip[0] = 127;
    peer.addr.ip[3] = 1;
    peer.addr.port = udp_local_port(&su);
    memcpy(peer.pub, skey.pub, 32);
    ts.drv = r.drv[r.ndrv++] = tp_driver_new(r.l, su, srv);
    if (shards > 1 || tasks) {
        pool = fj_start(2);
        fj_fill(pool);
    }
    if (shards > 1) {
        udp_sock more[8];
        for (i = 0; i < (int)shards - 1; i++)
            T_EQ_INT(udp_open(&more[i], "127.0.0.1", peer.addr.port, UDP_REUSEPORT), 0);
        T_EQ_INT(tp_driver_shard_rx(ts.drv, pool, more, shards - 1u), 0);
    }
    T_EQ_INT(tp_driver_on_round(ts.drv, talk_round, &ts), 0);
    if (tasks) {
        ts.pool = pool;
        for (i = 0; i < TALK_TASKS; i++)
            T_ASSERT((ts.tx[i] = tp_voice_tx_new(ts.drv, (unsigned)i)) != NULL);
    }
    for (i = 0; i < NCLI_EP; i++) {
        udp_sock cu;
        tp_config_default(&ccfg[i]);
        patient(&ccfg[i]);
        ccfg[i].static_key = ckey;
        ccfg[i].ud = &tc[i];
        ccfg[i].on_event = talk_cli_event;
        ccfg[i].on_voice = talk_cli_voice;
        cli[i] = tp_endpoint_new(&ccfg[i], tp_driver_now());
        T_EQ_INT(udp_open(&cu, "127.0.0.1", 0, 0), 0);
        (void)udp_set_buffers(&cu, 1 << 20, 1 << 20, NULL, NULL);
        r.drv[r.ndrv++] = tp_driver_new(r.l, cu, cli[i]);
        for (j = 0; j < CONNS_PER_EP; j++)
            T_ASSERT(tp_endpoint_connect(cli[i], tp_driver_now(), &peer, 1, "", 0, NULL, 0, NULL) != NULL);
        tp_driver_flush(r.drv[r.ndrv - 1]);
    }
    tx.srv = &ts;
    tx.cli = tc;
    rig_spin(&r, talk_up, &tx, PATIENCE_MS);
    T_EQ_INT(ts.n, NCLI_EP * CONNS_PER_EP);
    T_ASSERT(ts.rounds > 0);
    T_EQ_INT(ts.heard, 0);
    /* The kernel may lose datagrams while other programs keep loopback busy:
     * then it talks on, until enough was heard. */
    for (i = 0; i < 40 * TALK_FRAMES && (ts.heard < TALK_FRAMES || talk_heard(tc) < TALK_ENOUGH); i++) {
        uint8_t body[40];
        memset(body, i, sizeof body);
        T_EQ_INT(tp_driver_voice(r.drv[1], tc[0].first, 5, body, sizeof body), 1);
        said++;
        rig_spin(&r, NULL, NULL, 20);
    }
    rig_spin(&r, NULL, NULL, 50);
    T_ASSERT(ts.heard >= TALK_FRAMES && ts.heard <= said);
    T_EQ_INT(ts.passed + ts.missed, ts.heard);
    T_EQ_INT(ts.closed, 0);
    for (i = 0; i < NCLI_EP; i++) {
        T_EQ_INT(tc[i].bad, 0);
        T_EQ_INT(tc[i].closed, 0);
        T_EQ_INT(tc[i].failovers, 0);
    }
    tp_driver_get_stats(ts.drv, &ds);
    T_EQ_INT(ds.voice_datagrams + ds.voice_refused, ts.passed * NCLI_EP * CONNS_PER_EP);
    T_ASSERT(talk_heard(tc) >= TALK_ENOUGH && (uint64_t)talk_heard(tc) <= ds.voice_datagrams);
    /* 200 listeners are two batches, or one for each task */
    T_ASSERT(ds.voice_batches <= (uint64_t)ts.passed * (tasks ? TALK_TASKS : 2));
    tp_conn_get_stats(tc[0].first, &cs);
    T_EQ_INT(cs.voice_sent, said);
    T_EQ_INT(cs.voice_refused, 0);
    T_EQ_INT(cs.voice_dropped_budget + cs.voice_dropped_path, 0);
    tp_driver_get_stats(r.drv[1], &ds);
    T_EQ_INT(ds.voice_datagrams + ds.voice_refused, said);

    T_CASE("voice: fan-out outside of the hook leaves at once; without a hook nothing is called");
    T_EQ_INT(tp_driver_on_round(ts.drv, NULL, NULL), 0);
    i = ts.rounds;
    tp_driver_get_stats(ts.drv, &ds);
    {
        uint64_t before = ds.voice_datagrams + ds.voice_refused;
        uint8_t body[40];
        memset(body, 9, sizeof body);
        tp_driver_voice_fan(ts.drv, tp_driver_now(), 5, ts.to, 3, body, sizeof body);
        tp_driver_get_stats(ts.drv, &ds);
        T_EQ_INT(ds.voice_datagrams + ds.voice_refused - before, 3);
    }
    rig_spin(&r, NULL, NULL, 50);
    T_EQ_INT(ts.rounds, i);

    if (shards == 1) { /* the filter that counts is for one socket */
        udp_sock own, more;
        tp_endpoint *ep;
        tp_driver *d;
        tp_conn *c;
        talk_cli t;
        port_count pc;
        tp_peer over = peer;
        uint8_t body[40];
        int via, heard = ts.heard;
        T_CASE("voice leaves through the socket its connection is on");
        memset(body, 7, sizeof body);
        memset(&t, 0, sizeof t);
        memset(&pc, 0, sizeof pc);
        ccfg[0].ud = &t;
        ep = tp_endpoint_new(&ccfg[0], tp_driver_now());
        T_EQ_INT(udp_open(&own, "127.0.0.1", 0, 0), 0);
        T_EQ_INT(udp_open(&more, "127.0.0.1", 0, 0), 0);
        pc.own = udp_local_port(&own);
        pc.more = udp_local_port(&more);
        d = r.drv[r.ndrv++] = tp_driver_new(r.l, own, ep);
        via = tp_driver_sock_add(d, more);
        T_ASSERT(via > 0);
        tp_driver_set_filter(ts.drv, count_port, &pc);
        over.addr.via = (uint16_t)via;
        c = tp_endpoint_connect(ep, tp_driver_now(), &over, 1, "", 0, NULL, 0, NULL);
        T_ASSERT(c != NULL);
        tp_driver_flush(d);
        for (i = 0; i < 500 && t.established == 0; i++)
            rig_spin(&r, NULL, NULL, 20);
        rig_spin(&r, NULL, NULL, 50);
        T_EQ_INT(t.established, 1);
        for (i = 0; i < 100 && ts.heard == heard; i++) {
            T_EQ_INT(tp_driver_voice(d, c, 5, body, sizeof body), 1);
            rig_spin(&r, NULL, NULL, 20);
        }
        T_ASSERT(ts.heard > heard && pc.from_more > 0);
        tp_driver_sock_drop(d, via);
        heard = ts.heard;
        T_EQ_INT(tp_driver_voice(d, c, 5, body, sizeof body), 1); /* lost, not sent from elsewhere */
        rig_spin(&r, NULL, NULL, 50);
        T_EQ_INT(ts.heard, heard);
        T_EQ_INT(pc.from_own, 0);
        tp_driver_set_filter(ts.drv, NULL, NULL);
        tp_driver_free(r.drv[--r.ndrv]);
        tp_endpoint_free(ep);
    }

    for (i = 0; i < TALK_TASKS; i++)
        tp_voice_tx_free(ts.tx[i]);
    for (i = r.ndrv - 1; i >= 0; i--)
        tp_driver_free(r.drv[i]);
    fj_stop(pool);
    for (i = 0; i < NCLI_EP; i++)
        tp_endpoint_free(cli[i]);
    tp_endpoint_free(srv);
    loop_free(r.l);
}

static int both_established(void *ud)
{
    done_ctx *d = ud;
    return d->cs->established > 0 && d->ss->established > 0;
}

static void test_failover_loopback(void)
{
    rig r;
    noise_keypair skey, ckey;
    tp_config scfg, ccfg;
    tp_endpoint *srv, *cli;
    srv_stats ss;
    cli_stats cs;
    udp_sock su, dead, cu;
    tp_peer peers[2];
    T_CASE("transport client fails over from a silent address to a live one");
    memset(&r, 0, sizeof r);
    memset(&ss, 0, sizeof ss);
    memset(&cs, 0, sizeof cs);
    noise_keypair_generate(&skey);
    noise_keypair_generate(&ckey);
    r.l = loop_new();
    srv = make_ep(&scfg, &skey, 1, &ss);
    cli = make_ep(&ccfg, &ckey, 0, &cs);
    /* make the test quick: 300 ms of silence moves on */
    tp_endpoint_free(cli);
    ccfg.failover_us = 300000;
    cli = tp_endpoint_new(&ccfg, tp_driver_now());
    T_ASSERT(r.l != NULL && srv != NULL && cli != NULL);
    T_EQ_INT(udp_open(&su, "127.0.0.1", 0, 0), 0);
    T_EQ_INT(udp_open(&dead, "127.0.0.1", 0, 0), 0); /* bound, never read */
    T_EQ_INT(udp_open(&cu, "127.0.0.1", 0, 0), 0);
    memset(peers, 0, sizeof peers);
    {
        udp_addr ua;
        udp_addr_parse(&ua, "127.0.0.1", udp_local_port(&dead));
        tp_addr_from_udp(&peers[0].addr, &ua);
        udp_addr_parse(&ua, "127.0.0.1", udp_local_port(&su));
        tp_addr_from_udp(&peers[1].addr, &ua);
    }
    memcpy(peers[0].pub, skey.pub, 32);
    memcpy(peers[1].pub, skey.pub, 32);
    r.drv[r.ndrv++] = tp_driver_new(r.l, su, srv);
    r.drv[r.ndrv++] = tp_driver_new(r.l, cu, cli);
    T_ASSERT(tp_endpoint_connect(cli, tp_driver_now(), peers, 2, "hi", 2, NULL, 0, NULL) != NULL);
    {
        done_ctx dc;
        dc.cs = &cs;
        dc.ss = &ss;
        rig_spin(&r, both_established, &dc, PATIENCE_MS);
    }
    /* once, or there and back again on a machine that stood still for 300 ms */
    T_ASSERT(cs.established >= 1);
    T_ASSERT(cs.failovers % 2 == 1);
    T_EQ_INT(cs.server_index, 1);
    T_ASSERT(ss.established >= 1);
    tp_driver_free(r.drv[1]);
    tp_driver_free(r.drv[0]);
    udp_close(&dead);
    tp_endpoint_free(cli);
    tp_endpoint_free(srv);
    loop_free(r.l);
}

/* How long the loop may sleep for a driver: for ever as long as there are no
 * connections, else until its next timer. */
static void test_wait(void)
{
    const int hour = 3600000;
    rig r;
    noise_keypair skey, ckey;
    tp_config scfg, ccfg;
    tp_endpoint *srv, *cli;
    srv_stats ss;
    cli_stats cs;
    udp_sock su, cu;
    tp_peer peer;
    udp_addr ua;
    uint64_t now;
    int left;
    T_CASE("transport driver: how long it can wait");
    memset(&r, 0, sizeof r);
    memset(&ss, 0, sizeof ss);
    memset(&cs, 0, sizeof cs);
    memset(&peer, 0, sizeof peer);
    noise_keypair_generate(&skey);
    noise_keypair_generate(&ckey);
    r.l = loop_new();
    srv = make_ep(&scfg, &skey, 1, &ss);
    cli = make_ep(&ccfg, &ckey, 0, &cs);
    T_ASSERT(r.l != NULL && srv != NULL && cli != NULL);
    T_EQ_INT(udp_open(&su, "127.0.0.1", 0, 0), 0);
    T_EQ_INT(udp_open(&cu, "127.0.0.1", 0, 0), 0);
    udp_addr_parse(&ua, "127.0.0.1", udp_local_port(&su));
    tp_addr_from_udp(&peer.addr, &ua);
    memcpy(peer.pub, skey.pub, 32);
    r.drv[r.ndrv++] = tp_driver_new(r.l, su, srv);
    r.drv[r.ndrv++] = tp_driver_new(r.l, cu, cli);
    now = tp_driver_now();
    T_EQ_INT(tp_driver_wait_ms(r.drv[0], now, hour), hour);
    T_EQ_INT(tp_driver_wait_ms(r.drv[0], now + (uint64_t)100 * 24 * 3600 * 1000000u, hour), hour);
    T_EQ_INT(tp_driver_timeout_ms(r.drv[0]), 1000);
    T_ASSERT(tp_endpoint_connect(cli, now, &peer, 1, "hi", 2, NULL, 0, NULL) != NULL);
    left = tp_driver_wait_ms(r.drv[1], now, hour); /* it says hello again when nobody answers */
    T_ASSERT(left >= 0 && left < 5000);
    {
        done_ctx dc;
        dc.cs = &cs;
        dc.ss = &ss;
        rig_spin(&r, both_established, &dc, PATIENCE_MS);
    }
    T_ASSERT(ss.established == 1);
    now = tp_driver_now();
    left = tp_driver_wait_ms(r.drv[0], now, hour); /* this endpoint gives nobody up, but tells the time */
    T_ASSERT(left < hour);
    T_ASSERT(tp_driver_wait_ms(r.drv[0], now, 1) <= 1);
    T_EQ_INT(tp_driver_wait_ms(r.drv[0], tp_endpoint_next_timeout(srv), hour), 0);
    if (tp_endpoint_next_timeout(srv) > 1500)
        T_EQ_INT(tp_driver_wait_ms(r.drv[0], tp_endpoint_next_timeout(srv) - 1500, hour), 2); /* never early */
    tp_driver_free(r.drv[1]);
    tp_driver_free(r.drv[0]);
    tp_endpoint_free(cli);
    tp_endpoint_free(srv);
    loop_free(r.l);
}

/* Without the build flag, permission or a willing driver, udp_xdp_attach
 * fails and leaves the socket on the kernel path, working. (The XDP path
 * itself needs root and a spare interface: see docs/operations.md.) */
static void test_xdp_fallback(void)
{
    udp_sock a, b;
    udp_msg m;
    uint8_t out[32], in[64];
    long long until;
    int got = 0;
    T_CASE("udp_xdp_attach: unavailable leaves the kernel path");
    T_EQ_INT(udp_open(&a, "127.0.0.1", 0, 0), 0);
    T_EQ_INT(udp_open(&b, "127.0.0.1", 0, 0), 0);
    T_ASSERT(udp_xdp_fd(&a) == SOCK_INVALID);
    T_ASSERT(udp_xdp_attach(&a, "openfsd-no-such-if", 0, 0) != 0);
    T_ASSERT(udp_xdp_fd(&a) == SOCK_INVALID);
    T_ASSERT(!(a.feat & UDP_FEAT_XDP));
    fill_dgram(out, sizeof out, 7);
    m.buf = out;
    m.len = sizeof out;
    T_EQ_INT(udp_addr_parse(&m.addr, "127.0.0.1", udp_local_port(&b)), 0);
    T_EQ_INT(udp_send_batch(&a, &m, 1), 1);
    m.buf = in;
    m.cap = sizeof in;
    for (until = loop_now_ms() + PATIENCE_MS; got == 0 && loop_now_ms() < until;)
        got = udp_recv_batch(&b, &m, 1);
    T_EQ_INT(got, 1);
    T_EQ_INT((long long)m.len, (long long)sizeof out);
    T_ASSERT(memcmp(in, out, sizeof out) == 0);
    udp_close(&a);
    udp_close(&b);
}

/* A computer has several IPv6 addresses: whoever writes to one of them gets
 * the answer from that one. The same through another socket on the port, and
 * through each of the ways to send. */
static void test_answer_from(void)
{
    netif_addr ifs[32];
    udp_addr at[33];
    udp_sock srv, cl;
    int n = 1, k = netif_addrs(ifs, 32), i, j, way;
    T_CASE("udp: answers come from the address that was written to");
    log_set_level(LOG_ERROR + 1);
    i = udp_open(&cl, "::1", 0, 0);
    log_set_level(LOG_INFO);
    if (i != 0) {
        fprintf(stderr, "udp: this computer has no IPv6, a test is left out\n");
        return;
    }
    T_EQ_INT(udp_open(&srv, "::", 0, UDP_ANSWER_FROM), 0);
    T_ASSERT((srv.feat & UDP_FEAT_LOCAL) != 0);
    udp_addr_parse(&at[0], "::1", 0);
    for (i = 0; i < k; i++)
        if (ifs[i].addr.family == 6 && !(ifs[i].addr.ip[0] == 0xfe && (ifs[i].addr.ip[1] & 0xc0) == 0x80))
            at[n++] = ifs[i].addr;
    for (i = 0; i < n; i++) {
        uint8_t b[3][8];
        udp_msg m[3];
        at[i].port = udp_local_port(&srv);
        for (way = 0; way < 2; way++) {
            long long until = loop_now_ms() + 1000;
            int got = 0;
            memset(m, 0, sizeof m);
            for (j = 0; j < 3; j++) {
                m[j].buf = b[j];
                m[j].cap = sizeof b[j];
                m[j].len = 8;
                m[j].addr = at[i];
                memset(b[j], j, 8);
            }
            T_EQ_INT(udp_send_batch(&cl, m, 3), 3);
            while (got < 3 && loop_now_ms() < until)
                got += udp_recv_batch(&srv, m + got, 3 - got);
            if (got == 0) /* the way from ::1 to a real address of ours is not open on every system */
                continue;
            T_EQ_INT(got, 3);
            T_ASSERT(m[0].addr.local != 0 && m[0].addr.local == m[2].addr.local);
            T_EQ_INT(way == 0 ? udp_send_batch(&srv, m, 3) : udp_send_many(&srv, m, 3), 3);
            for (got = 0, until = loop_now_ms() + 1000; got < 3 && loop_now_ms() < until;)
                got += udp_recv_batch(&cl, m + got, 3 - got);
            T_EQ_INT(got, 3);
            for (j = 0; j < got; j++)
                T_ASSERT(memcmp(m[j].addr.ip, at[i].ip, 16) == 0 && m[j].addr.port == at[i].port);
        }
    }
    udp_close(&cl);
    udp_close(&srv);
    T_CASE("udp: a port that another program has for IPv4 is taken");
    T_EQ_INT(udp_open(&cl, "0.0.0.0", 0, 0), 0);
    log_set_level(LOG_ERROR + 1);
    T_EQ_INT(udp_open(&srv, "::", udp_local_port(&cl), 0), -1);
    log_set_level(LOG_INFO);
    udp_close(&cl);
}

static void test_names(void)
{
    udp_addr a[UDP_RESOLVE_MAX];
    char s[80];
    int n;
    T_CASE("udp: addresses of a name");
    T_EQ_INT(udp_resolve_all(a, 2, "203.0.113.7", 6810), 1);
    udp_addr_format(&a[0], s, sizeof s);
    T_EQ_STR(s, "203.0.113.7:6810");
    T_EQ_INT(udp_resolve_all(a, 2, "2001:db8::7", 6810), 1);
    udp_addr_format(&a[0], s, sizeof s);
    T_EQ_STR(s, "[2001:db8::7]:6810");
    n = udp_resolve_all(a, 2, "localhost", 5);
    T_ASSERT(n >= 1 && a[0].port == 5 && a[n - 1].port == 5 && (n == 1 || a[0].family != a[1].family));
    T_EQ_INT(udp_resolve_all(a, 2, "", 5), 0);
    T_EQ_INT(udp_resolve_all(a, 0, "::1", 5), 0);
    if (udp_guess_local_ip(s, sizeof s) == 0)
        T_ASSERT(udp_addr_parse(&a[0], s, 0) == 0 && (udp_has_route(a[0].family)));
}

#ifndef _WIN32
/* A group of four sockets reads those that the loop found ready, and none a
 * second time only to hear that it is empty. */
static void test_ready_sockets(void)
{
    enum { SHARDS = 4, FROM = 12, BACKLOG = 400 };
    rig r;
    noise_keypair key;
    tp_config cfg;
    tp_endpoint *ep;
    srv_stats ss;
    udp_sock su, more[SHARDS - 1], from[FROM];
    fjpool *pool = fj_start(2);
    tp_driver_stats a, b;
    udp_addr to;
    uint8_t junk[40];
    udp_msg m[3];
    int i, k, passes;

    T_CASE("driver: of a group of sockets only those are read that have something");
    memset(&r, 0, sizeof r);
    memset(&ss, 0, sizeof ss);
    memset(junk, 0xAA, sizeof junk); /* no packet: the endpoint drops it */
    memset(m, 0, sizeof m);
    T_EQ_INT(noise_keypair_generate(&key), 0);
    r.l = loop_new();
    ep = make_ep(&cfg, &key, 1, &ss);
    T_EQ_INT(udp_open(&su, "127.0.0.1", 0, UDP_REUSEPORT), 0);
    T_EQ_INT(udp_addr_parse(&to, "127.0.0.1", udp_local_port(&su)), 0);
    r.drv[r.ndrv++] = tp_driver_new(r.l, su, ep);
    for (i = 0; i < SHARDS - 1; i++)
        T_EQ_INT(udp_open(&more[i], "127.0.0.1", udp_local_port(&su), UDP_REUSEPORT), 0);
    T_EQ_INT(tp_driver_shard_rx(r.drv[0], pool, more, SHARDS - 1), 0);
    for (i = 0; i < FROM; i++)
        T_EQ_INT(udp_open(&from[i], "127.0.0.1", 0, 0), 0);
    for (k = 0; k < 3; k++) {
        m[k].buf = junk;
        m[k].len = sizeof junk;
        m[k].addr = to;
    }
    tp_driver_get_stats(r.drv[0], &a);
    for (i = 0; i < 60; i++) { /* three datagrams of one client, that is, at one socket */
        T_EQ_INT(udp_send_many(&from[i % FROM], m, 3), 3);
        for (passes = 0; passes < 200; passes++) {
            loop_run_once(r.l, 50);
            tp_driver_service(r.drv[0]);
            tp_driver_get_stats(r.drv[0], &b);
            if (b.rx_datagrams - a.rx_datagrams >= (uint64_t)(3 * (i + 1)))
                break;
        }
    }
    T_EQ_INT(b.rx_datagrams - a.rx_datagrams, 180);
    T_EQ_INT(b.rx_reads - a.rx_reads, b.rx_batches - a.rx_batches);

    T_CASE("driver: nothing is read before the service, which is due at once then");
    a = b;
    T_EQ_INT(udp_send_many(&from[0], m, 3), 3);
    for (passes = 0; passes < 200 && tp_driver_timeout_ms(r.drv[0]) != 0; passes++)
        loop_run_once(r.l, 50);
    tp_driver_get_stats(r.drv[0], &b);
    T_EQ_INT(b.rx_reads, a.rx_reads);
    T_EQ_INT(tp_driver_timeout_ms(r.drv[0]), 0);
    tp_driver_receive(r.drv[0]);
    tp_driver_get_stats(r.drv[0], &b);
    T_ASSERT(b.rx_datagrams > a.rx_datagrams);
    tp_driver_receive(r.drv[0]); /* the loop said nothing since */
    a = b;
    tp_driver_get_stats(r.drv[0], &b);
    T_EQ_INT(b.rx_reads, a.rx_reads);

    T_CASE("driver: a socket with more than one service may read goes on in the next passes");
    rig_spin(&r, NULL, NULL, 20);
    tp_driver_get_stats(r.drv[0], &a);
    for (i = 0; i < BACKLOG; i++)
        T_EQ_INT(udp_send_many(&from[i % 2], m, 1), 1);
    for (passes = 0; passes < 400; passes++) {
        uint64_t had = b.rx_datagrams;
        loop_run_once(r.l, 50);
        tp_driver_service(r.drv[0]);
        tp_driver_get_stats(r.drv[0], &b);
        T_ASSERT(passes == 0 || b.rx_datagrams - had <= 256 + SHARDS * 128);
        if (b.rx_datagrams - a.rx_datagrams == BACKLOG)
            break;
    }
    T_EQ_INT(b.rx_datagrams - a.rx_datagrams, BACKLOG);
    for (i = 0; i < FROM; i++)
        udp_close(&from[i]);
    tp_driver_free(r.drv[0]);
    tp_endpoint_free(ep);
    fj_stop(pool);
    loop_free(r.l);
}
#endif

void suite_udp(void)
{
    test_answer_from();
    test_names();
    T_CASE("sock_global_init");
    T_EQ_INT(sock_global_init(), 0);
    test_addr();
    test_sockets();
    test_batches();
    test_offload();
    test_transport_loopback(0, 1);
    test_transport_loopback(UDP_RECV_GRO, 1);
#ifndef _WIN32
    /* Windows has no SO_REUSEPORT: its server reads one socket (udp_reuseport_balances). */
    test_transport_loopback(0, 4);
#endif
    test_voice_loopback(1, 0);
#ifndef _WIN32
    test_voice_loopback(4, 0);
    test_voice_loopback(4, 1);
    test_ready_sockets();
#endif
    test_failover_loopback();
    test_wait();
    test_xdp_fallback();
}

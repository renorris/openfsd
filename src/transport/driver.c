/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "transport/driver.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/thread.h"
#include "net/workers.h"
#include "text/common.h"

/* Receive at most this many datagrams per readiness callback, so one busy
 * socket cannot starve the rest of the loop (level-triggered: the loop
 * comes back). */
#define RX_PER_CALLBACK (8 * UDP_BATCH)
/* With GRO each receive buffer may hold up to 64 datagrams of one flow. */
#define GRO_MSGS 8
/* Overload: a receive pass that ends on its budget leaves datagrams
 * queued. A backlog after a long tick drains in a few passes; a queue that
 * keeps filling means the loop cannot keep up, and the kernel will soon
 * drop datagrams of every kind. Then new handshakes are shed for BUSY_US
 * (tp_endpoint_set_busy), so the loop's time goes to the connections already
 * up. Where the queue can be measured (Linux), "keeps filling" is more than
 * BUSY_QUEUE_PCT of the buffer; elsewhere, BUSY_PASSES passes in a row that
 * end on the budget. */
#define BUSY_US 200000u
#define BUSY_QUEUE_PCT 25u
#define BUSY_PASSES 4
/* While a receive pass leaves datagrams queued, timers wait (up to this
 * long past due) for the rest to be read: what is queued is mostly ACKs,
 * and a loss-probe timer that fires before its ACK is read sends a probe
 * (and gets an ACK of that) for nothing. */
#define RX_FIRST_US 20000u

/* Sharded receive (tp_driver_shard_rx): each round, every socket of the
 * group that has something is read by one fork-join task into its own slab of
 * SHARD_BATCHES receive batches. */
#define SHARD_BATCHES 4
#define SHARD_MSGS (SHARD_BATCHES * UDP_BATCH)

/* Sends go out the same way once a flush has more than one batch: up to
 * TX_BIG datagrams, each socket of the group sending those for the
 * addresses that hash to it (so one address keeps its order). */
#define TX_BIG 256
#define TX_INLINE 8 /* this many or fewer go out on the loop thread's socket */

typedef struct {
    udp_sock sock;
    int got;   /* datagrams in the slab after a round */
    int full;  /* the slab filled: more may be waiting */
    int reads; /* system calls of the round */
    udp_msg m[SHARD_MSGS];
    uint8_t buf[SHARD_MSGS][V2_MAX_PACKET + 1];
    /* this socket's share of a send round, and what became of it */
    udp_msg tx[TX_BIG];
    int tx_n, tx_sent, tx_batches, tx_blocked;
} rx_shard;

/* A handshake's key work on the pool (tp_driver_offload). */
typedef struct hs_wrap hs_wrap;
struct hs_wrap {
    job base;
    tp_hs_job *hj;
    tp_driver *d; /* NULL once the driver is gone (loop thread only) */
    hs_wrap *prev, *next;
};

/* One of the endpoint's more sockets (tp_driver_sock_add). */
typedef struct {
    tp_driver *d;
    udp_sock sock;
    uint16_t via;
} more_sock;

struct tp_driver {
    loop *l;
    udp_sock sock;
    tp_endpoint *ep;
    int want_write;
    /* datagrams pulled from the endpoint and not yet accepted by the kernel */
    udp_msg out[TX_BIG];
    int out_head, out_n;
    uint8_t txbuf[UDP_BATCH][V2_MAX_PACKET];
    uint8_t (*bigbuf)[V2_MAX_PACKET]; /* TX_BIG, with shards */
    udp_msg *bigmsg;                  /* TX_BIG */
    uint8_t rxbuf[UDP_BATCH][V2_MAX_PACKET + 1]; /* +1: anything longer is not ours */
    uint8_t *grobuf; /* GRO_MSGS x UDP_GRO_BUF when the socket coalesces (UDP_FEAT_GRO) */
    int full_passes;  /* receive passes in a row that ended on the budget */
    int rx_backlog;   /* the last receive pass ended on the budget */
    workers *hs_pool; /* handshake key work (NULL: inline) */
    hs_wrap *hs_out;  /* jobs out on it */
    /* Sharded receive: shard 0 reads d->sock, the others their own sockets. */
    rx_shard **shards;
    unsigned nshards;
    /* Those to read, first come first: the loop said that they have something
     * (level-triggered: it says so again while they have). */
    rx_shard **ready;
    unsigned nready;
    int rx_last; /* datagrams the last receive pass found: few, and the loop reads alone */
    fjpool *rxpool;
    tp_driver_stats st;
    tp_filter_fn admit;
    void *admit_ud;
    /* voice (tp_driver_on_round, tp_driver_voice) */
    tp_round_fn on_round;
    void *on_round_ud;
    int in_round;
    int rx_more; /* the last read filled what it had: there may be more */
    tp_voice_tx *voice; /* the loop thread's, made with the first use */
    more_sock **more; /* TP_DRIVER_SOCKS slots, a socket at its id modulo that; NULL until one is added */
    unsigned nmore;
    uint16_t next_via;
};

uint64_t tp_driver_now(void) { return (uint64_t)loop_now_us(); }

void tp_addr_from_udp(tp_addr *t, const udp_addr *u)
{
    memset(t, 0, sizeof *t);
    t->family = u->family;
    memcpy(t->ip, u->ip, sizeof t->ip);
    t->port = u->port;
    t->local = u->local;
}

static more_sock *find_more(const tp_driver *d, uint16_t via)
{
    more_sock *m = d->more != NULL && via != 0 ? d->more[via % TP_DRIVER_SOCKS] : NULL;
    return m != NULL && m->via == via ? m : NULL;
}

/* Send one datagram through the socket its address names. */
static void send_more(tp_driver *d, const tp_addr *to, uint8_t *p, size_t n)
{
    more_sock *ms = find_more(d, to->via);
    udp_msg m;
    if (ms == NULL)
        return; /* the socket is gone, and the path with it */
    memset(&m, 0, sizeof m);
    m.buf = p;
    m.cap = m.len = n;
    tp_addr_to_udp(&m.addr, to);
    d->st.tx_batches++;
    if (udp_send_batch(&ms->sock, &m, 1) == 1)
        d->st.tx_datagrams++;
    else
        d->st.tx_blocked++;
}

void tp_addr_to_udp(udp_addr *u, const tp_addr *t)
{
    memset(u, 0, sizeof *u);
    u->family = t->family;
    memcpy(u->ip, t->ip, sizeof u->ip);
    u->port = t->port;
    u->local = t->local;
}

static void set_write_interest(tp_driver *d, int on)
{
    if (d->want_write == on)
        return;
    d->want_write = on;
    loop_set_events(d->l, d->sock.fd, LOOP_READ | (on ? LOOP_WRITE : 0u));
}

/* Hand the pending batch to the kernel. 1 if it all went, 0 if the socket is full. */
static int push_pending(tp_driver *d)
{
    while (d->out_n > 0) {
        int sent = udp_send_batch(&d->sock, d->out + d->out_head, d->out_n < UDP_BATCH ? d->out_n : UDP_BATCH);
        d->st.tx_batches++;
        if (sent <= 0) {
            d->st.tx_blocked++;
            return 0;
        }
        d->st.tx_datagrams += (uint64_t)sent;
        d->out_head += sent;
        d->out_n -= sent;
    }
    d->out_head = 0;
    return 1;
}

static int addr_cmp(const udp_addr *a, const udp_addr *b)
{
    if (a->family != b->family)
        return a->family < b->family ? -1 : 1;
    if (a->port != b->port)
        return a->port < b->port ? -1 : 1;
    return memcmp(a->ip, b->ip, sizeof a->ip);
}

/* Put datagrams for the same address next to each other, keeping their
 * order (a stable insertion sort of at most UDP_BATCH), so the socket can
 * send each run with one segmentation-offload call. Order between
 * different addresses does not matter. */
static void group_by_addr(udp_msg *m, int n)
{
    int i, j;
    for (i = 1; i < n; i++) {
        udp_msg x = m[i];
        for (j = i; j > 0 && addr_cmp(&m[j - 1].addr, &x.addr) > 0; j--)
            m[j] = m[j - 1];
        m[j] = x;
    }
}

static int flush_sharded(tp_driver *d, uint64_t now);

/* now: just read, or 0. Returns 0 if there was nothing to send. */
static int flush_now(tp_driver *d, uint64_t now)
{
    int sent = d->out_n > 0;
    if (d->nshards > 1 && d->bigbuf != NULL)
        return flush_sharded(d, sent ? 0 : now);
    if (sent)
        now = 0;
    for (;;) {
        if (!push_pending(d)) {
            set_write_interest(d, 1);
            return 1;
        }
        if (now == 0)
            now = tp_driver_now();
        while (d->out_n < UDP_BATCH) {
            tp_addr to;
            udp_msg *m = &d->out[d->out_n];
            size_t n = tp_endpoint_send(d->ep, now, d->txbuf[d->out_n], V2_MAX_PACKET, &to);
            if (n == 0)
                break;
            if (to.via != 0) {
                send_more(d, &to, d->txbuf[d->out_n], n);
                sent = 1;
                continue;
            }
            m->buf = d->txbuf[d->out_n];
            m->cap = V2_MAX_PACKET;
            m->len = n;
            tp_addr_to_udp(&m->addr, &to);
            d->out_n++;
        }
        if (d->out_n == 0) {
            set_write_interest(d, 0);
            return sent;
        }
        if (d->sock.feat & UDP_FEAT_GSO)
            group_by_addr(d->out, d->out_n);
        sent = 1;
        now = 0;
    }
}

/* The time now, straight after the change to LOOP_T_SEND from was. */
static uint64_t part_now(const tp_driver *d, unsigned was)
{
    return was == LOOP_T_SEND ? tp_driver_now() : (uint64_t)loop_last_us(d->l);
}

static void part_done(tp_driver *d, unsigned was, int worked)
{
    if (worked)
        (void)loop_part(d->l, was);
    else
        loop_part_none(d->l, was);
}

void tp_driver_flush(tp_driver *d)
{
    unsigned was = loop_part(d->l, LOOP_T_SEND);
    part_done(d, was, flush_now(d, part_now(d, was)));
}

int tp_driver_goodbye(tp_driver *d, unsigned max_ms)
{
    uint64_t end = tp_driver_now() + (uint64_t)max_ms * 1000u;
    for (;;) {
        tp_driver_flush(d);
        if (!d->want_write)
            return 0; /* nothing was left in our hands */
        if (tp_driver_now() >= end)
            return -1;
        thread_sleep_ms(1);
    }
}

/* ---- voice ------------------------------------------------------------------------------ */

struct tp_voice_tx {
    tp_driver *d;
    udp_sock *sock; /* one of the driver's */
    tp_voice_batch *b;
    uint64_t sent, refused, batches; /* since tp_voice_tx_done */
    udp_msg m[TP_VOICE_BATCH];
};

tp_voice_tx *tp_voice_tx_new(tp_driver *d, unsigned i)
{
    tp_voice_tx *x = calloc(1, sizeof *x);
    if (x == NULL)
        return NULL;
    x->d = d;
    x->sock = d->nshards > 1 ? &d->shards[i % d->nshards]->sock : &d->sock;
    x->b = tp_voice_batch_new(d->ep);
    if (x->b == NULL) {
        free(x);
        return NULL;
    }
    return x;
}

void tp_voice_tx_free(tp_voice_tx *x)
{
    if (x == NULL)
        return;
    tp_voice_batch_free(x->b);
    free(x);
}

static void voice_kernel(tp_voice_tx *x, int n)
{
    int sent = udp_send_many(x->sock, x->m, n);
    if (sent < 0)
        sent = 0;
    x->batches++;
    x->sent += (uint64_t)sent;
    /* The socket is full. The rest would be late: to the listeners it is
     * packet loss like any other. */
    x->refused += (uint64_t)(n - sent);
}

/* udp_msg.buf is not const because receiving writes there; sending reads. */
static void voice_msg(udp_msg *m, const uint8_t *data, size_t len, const tp_addr *to)
{
    memcpy(&m->buf, &data, sizeof m->buf);
    m->cap = m->len = len;
    tp_addr_to_udp(&m->addr, to);
}

void tp_voice_tx_flush(tp_voice_tx *x)
{
    const tp_voice_packet *p;
    size_t i, n;
    tp_voice_seal(x->b);
    n = tp_voice_packets(x->b, &p);
    if (n == 0)
        return;
    for (i = 0; i < n; i++)
        voice_msg(&x->m[i], p[i].data, p[i].len, &p[i].to);
    voice_kernel(x, (int)n);
    tp_voice_clear(x->b);
}

void tp_voice_tx_fan(tp_voice_tx *x, uint64_t now, uint8_t type, const tp_voice_to *to, size_t n,
                     const void *tail, size_t tail_len)
{
    for (;;) {
        size_t k = tp_voice_add(x->b, now, type, to, n, tail, tail_len);
        to += k;
        n -= k;
        if (n == 0)
            return;
        tp_voice_tx_flush(x);
    }
}

void tp_voice_tx_done(tp_voice_tx *x)
{
    tp_driver *d = x->d;
    d->st.voice_datagrams += x->sent;
    d->st.voice_refused += x->refused;
    d->st.voice_batches += x->batches;
    x->sent = x->refused = x->batches = 0;
    tp_voice_settle(d->ep, x->b);
}

static int voice_ready(tp_driver *d)
{
    if (d->voice == NULL)
        d->voice = tp_voice_tx_new(d, 0);
    return d->voice != NULL ? 0 : -1;
}

void tp_driver_voice_fan(tp_driver *d, uint64_t now, uint8_t type, const tp_voice_to *to, size_t n,
                         const void *tail, size_t tail_len)
{
    if (voice_ready(d) != 0)
        return;
    tp_voice_tx_fan(d->voice, now, type, to, n, tail, tail_len);
    if (!d->in_round) {
        tp_voice_tx_flush(d->voice);
        tp_voice_tx_done(d->voice);
    }
}

int tp_driver_voice(tp_driver *d, tp_conn *c, uint8_t type, const void *body, size_t len)
{
    uint8_t out[V2_MAX_PACKET];
    tp_addr to;
    udp_msg m;
    size_t n = tp_conn_voice(c, tp_driver_now(), type, body, len, out, sizeof out, &to);
    more_sock *ms;
    if (n == 0)
        return 0;
    ms = find_more(d, to.via);
    if (to.via != 0 && ms == NULL)
        return 1; /* the socket is gone, and the path with it: lost */
    voice_msg(&m, out, n, &to);
    d->st.voice_batches++;
    if (udp_send_many(ms != NULL ? &ms->sock : &d->sock, &m, 1) == 1)
        d->st.voice_datagrams++;
    else
        d->st.voice_refused++;
    return 1;
}

int tp_driver_on_round(tp_driver *d, tp_round_fn fn, void *ud)
{
    if (fn != NULL && voice_ready(d) != 0)
        return -1;
    d->on_round = fn;
    d->on_round_ud = ud;
    return 0;
}

int tp_driver_rx_more(const tp_driver *d) { return d->rx_more; }

/* A receive round is through: the owner's turn if it brought anything, then
 * everything else. more: the read may have left something. */
static void round_done(tp_driver *d, uint64_t now, int got, int more)
{
    d->rx_more = more;
    if (d->on_round != NULL && got > 0) {
        d->in_round = 1;
        d->on_round(d->on_round_ud, d, now);
        d->in_round = 0;
        tp_voice_tx_flush(d->voice);
        tp_voice_tx_done(d->voice);
    }
    tp_driver_flush(d);
}

static void receive_sharded(tp_driver *d);

void tp_driver_service(tp_driver *d)
{
    unsigned was = loop_part(d->l, d->nready > 0 ? LOOP_T_RECEIVE : LOOP_T_SEND);
    uint64_t now, due;
    int worked = d->nready > 0;
    if (worked) {
        receive_sharded(d);
        (void)loop_part(d->l, LOOP_T_SEND);
        now = tp_driver_now();
    } else {
        now = part_now(d, was);
    }
    due = tp_endpoint_next_timeout(d->ep);
    if (due <= now && !(d->rx_backlog && now - due < RX_FIRST_US)) {
        tp_endpoint_on_timeout(d->ep, now);
        worked = 1;
        now = 0; /* that took some time */
    }
    worked |= flush_now(d, now);
    part_done(d, was, worked);
}

/* The receive queue of the fullest socket, as a share of its buffer (in
 * percent); -1 where it cannot be measured. */
static int rx_queue_pct(const tp_driver *d)
{
    size_t queued, cap;
    uint64_t drops;
    unsigned i;
    int worst = -1;
    for (i = 0; i < (d->nshards ? d->nshards : 1u); i++) {
        const udp_sock *u = i == 0 ? &d->sock : &d->shards[i]->sock;
        if (udp_rx_queue(u, &queued, &cap, &drops) != 0 || cap == 0)
            return -1;
        if ((int)(queued * 100u / cap) > worst)
            worst = (int)(queued * 100u / cap);
    }
    return worst;
}

/* End of a receive callback: was it cut off by the budget with the queue
 * still filling? Then shed new handshakes for a while. */
static void rx_pressure(tp_driver *d, int hit_budget)
{
    int pct, busy;
    d->rx_backlog = hit_budget;
    if (!hit_budget) {
        d->full_passes = 0;
        return;
    }
    d->full_passes++;
    pct = rx_queue_pct(d);
    busy = pct >= 0 ? pct > (int)BUSY_QUEUE_PCT : d->full_passes >= BUSY_PASSES;
    if (busy) {
        d->st.rx_busy++;
        tp_endpoint_set_busy(d->ep, tp_driver_now() + BUSY_US);
    }
}

/* A fork-join task: read one socket of the group into its slab. Touches
 * only that shard (its socket, buffers and counts). */
static void shard_task(void *ctx, size_t begin, size_t end, unsigned worker)
{
    tp_driver *d = ctx;
    size_t i;
    (void)worker;
    for (i = begin; i < end; i++) {
        rx_shard *sh = d->ready[i];
        int k, total = 0;
        sh->full = 0;
        sh->reads = 0;
        for (k = 0; k < SHARD_BATCHES; k++) {
            int j, got;
            for (j = 0; j < UDP_BATCH; j++) {
                sh->m[total + j].buf = sh->buf[total + j];
                sh->m[total + j].cap = sizeof sh->buf[0];
            }
            got = udp_recv_batch(&sh->sock, sh->m + total, UDP_BATCH);
            sh->reads++;
            if (got <= 0)
                break;
            total += got;
            if (got < UDP_BATCH)
                break;
        }
        sh->got = total;
        sh->full = k == SHARD_BATCHES;
    }
}

static unsigned addr_hash(const udp_addr *a)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < sizeof a->ip; i++)
        h = (h ^ a->ip[i]) * 16777619u;
    h = (h ^ (a->port & 0xFFu)) * 16777619u;
    h = (h ^ (unsigned)(a->port >> 8)) * 16777619u;
    return (unsigned)(h ^ (h >> 16));
}

/* A fork-join task: send one socket's share. Reads only the datagrams the
 * loop thread built and writes only that shard's counts. */
static void send_task(void *ctx, size_t begin, size_t end, unsigned worker)
{
    tp_driver *d = ctx;
    size_t i;
    (void)worker;
    for (i = begin; i < end; i++) {
        rx_shard *sh = d->shards[i];
        sh->tx_sent = sh->tx_batches = sh->tx_blocked = 0;
        if (sh->tx_n > 1 && (sh->sock.feat & UDP_FEAT_GSO))
            group_by_addr(sh->tx, sh->tx_n);
        while (sh->tx_sent < sh->tx_n) {
            int left = sh->tx_n - sh->tx_sent;
            int r = udp_send_batch(&sh->sock, sh->tx + sh->tx_sent, left < UDP_BATCH ? left : UDP_BATCH);
            sh->tx_batches++;
            if (r <= 0) {
                sh->tx_blocked = 1;
                break;
            }
            sh->tx_sent += r;
        }
    }
}

/* tp_driver_flush with the group: build up to TX_BIG datagrams here (the
 * endpoint is loop-thread state), send them from every socket in parallel.
 * What a full socket did not take waits in the pending batch, in order, for
 * the driver's own socket to become writable. */
static int flush_sharded(tp_driver *d, uint64_t now)
{
    int sent = d->out_n > 0;
    for (;; now = 0, sent = 1) {
        int n = 0, k;
        unsigned i;
        if (!push_pending(d)) {
            set_write_interest(d, 1);
            return 1;
        }
        if (now == 0)
            now = tp_driver_now();
        while (n < TX_BIG) {
            tp_addr to;
            size_t len = tp_endpoint_send(d->ep, now, d->bigbuf[n], V2_MAX_PACKET, &to);
            if (len == 0)
                break;
            d->bigmsg[n].buf = d->bigbuf[n];
            d->bigmsg[n].cap = V2_MAX_PACKET;
            d->bigmsg[n].len = len;
            tp_addr_to_udp(&d->bigmsg[n].addr, &to);
            n++;
        }
        if (n == 0) {
            set_write_interest(d, 0);
            return sent;
        }
        if (n <= TX_INLINE) {
            /* A few: not worth waking anyone. */
            memcpy(d->out, d->bigmsg, (size_t)n * sizeof *d->out);
            d->out_head = 0;
            d->out_n = n;
            if (d->sock.feat & UDP_FEAT_GSO)
                group_by_addr(d->out, d->out_n);
            continue;
        }
        for (i = 0; i < d->nshards; i++)
            d->shards[i]->tx_n = 0;
        for (k = 0; k < n; k++) {
            rx_shard *sh = d->shards[addr_hash(&d->bigmsg[k].addr) % d->nshards];
            sh->tx[sh->tx_n++] = d->bigmsg[k];
        }
        fj_run(d->rxpool, send_task, d, d->nshards, 1);
        d->out_head = 0;
        d->out_n = 0;
        for (i = 0; i < d->nshards; i++) {
            rx_shard *sh = d->shards[i];
            d->st.tx_datagrams += (uint64_t)sh->tx_sent;
            d->st.tx_batches += (uint64_t)sh->tx_batches;
            d->st.tx_blocked += (uint64_t)sh->tx_blocked;
            for (k = sh->tx_sent; k < sh->tx_n; k++)
                d->out[d->out_n++] = sh->tx[k];
        }
        /* Leftovers (bigbuf stays theirs): retried at the top, then by
         * write readiness. */
    }
}

/* Receive with the group: the sockets that are ready are read in parallel,
 * then every datagram goes through the endpoint here, shard by shard (one
 * client's datagrams arrive on one socket, so they keep their order). A
 * socket that gave less than it was asked for is empty; the others are read
 * again, in turns, until the budget is used up. What is left then the loop
 * reports in its next pass. */
#define RX_LIGHT 32

static void receive_sharded(tp_driver *d)
{
    int total = 0;
    while (d->nready > 0 && total < RX_PER_CALLBACK) {
        uint64_t now;
        int got = 0;
        unsigned i, n = d->nready, more = 0;
        /* Light load (a few datagrams last time): waking the helpers costs
         * more than the reads. */
        if (d->rx_last < RX_LIGHT)
            shard_task(d, 0, n, 0);
        else
            fj_run(d->rxpool, shard_task, d, n, 1);
        now = tp_driver_now();
        for (i = 0; i < n; i++) {
            rx_shard *sh = d->ready[i];
            int j;
            d->st.rx_reads += (uint64_t)sh->reads;
            if (sh->got > 0)
                d->st.rx_batches++;
            for (j = 0; j < sh->got; j++) {
                tp_addr from;
                tp_addr_from_udp(&from, &sh->m[j].addr);
                d->st.rx_datagrams++;
                if (sh->m[j].len <= V2_MAX_PACKET)
                    tp_endpoint_receive(d->ep, now, &from, sh->m[j].buf, sh->m[j].len);
            }
            got += sh->got;
            if (sh->full)
                d->ready[more++] = sh;
        }
        d->nready = more;
        total += got;
        round_done(d, now, got, more > 0);
    }
    d->rx_last = total;
    rx_pressure(d, d->nready > 0);
    d->nready = 0;
}

void tp_driver_receive(tp_driver *d)
{
    if (d->nready > 0)
        tp_driver_service(d);
}

/* Which sockets of the group have something is known when the loop has told of
 * every one: they are read together after the pass (tp_driver_receive). */
static void shard_ready(tp_driver *d, sock_t s)
{
    unsigned i, k;
    for (i = 0; i < d->nshards && d->shards[i]->sock.fd != s; i++)
        ;
    for (k = 0; k < d->nready && d->ready[k]->sock.fd != s; k++)
        ;
    if (i < d->nshards && k == d->nready)
        d->ready[d->nready++] = d->shards[i];
}

static void on_socket(loop *l, sock_t s, unsigned events, void *ud)
{
    tp_driver *d = ud;
    unsigned was;
    if (d->nshards > 1) { /* written to by the owner's tp_driver_service too */
        if (events & (LOOP_READ | LOOP_ERROR))
            shard_ready(d, s);
        return;
    }
    was = loop_part(l, LOOP_T_RECEIVE);
    if (events & (LOOP_READ | LOOP_ERROR)) {
        int total = 0;
        while (total < RX_PER_CALLBACK) {
            udp_msg m[UDP_BATCH];
            int i, got, want = UDP_BATCH;
            uint64_t now;
            if (d->grobuf != NULL && (d->sock.feat & UDP_FEAT_GRO)) {
                want = GRO_MSGS;
                for (i = 0; i < want; i++) {
                    m[i].buf = d->grobuf + (size_t)i * UDP_GRO_BUF;
                    m[i].cap = UDP_GRO_BUF;
                }
            } else {
                for (i = 0; i < want; i++) {
                    m[i].buf = d->rxbuf[i];
                    m[i].cap = sizeof d->rxbuf[i];
                }
            }
            got = udp_recv_batch(&d->sock, m, want);
            d->st.rx_reads++;
            if (got <= 0)
                break;
            d->st.rx_batches++;
            now = tp_driver_now();
            for (i = 0; i < got; i++) {
                tp_addr from;
                size_t off = 0, seg = m[i].seg ? m[i].seg : m[i].len;
                tp_addr_from_udp(&from, &m[i].addr);
                /* A coalesced buffer is several datagrams of seg bytes
                 * (the last may be shorter). */
                while (off < m[i].len) {
                    size_t n = m[i].len - off < seg ? m[i].len - off : seg;
                    d->st.rx_datagrams++;
                    total++;
                    if (n <= V2_MAX_PACKET &&
                        (d->admit == NULL || d->admit(d->admit_ud, now, &from, m[i].buf + off, n)))
                        tp_endpoint_receive(d->ep, now, &from, m[i].buf + off, n);
                    off += n;
                }
            }
            /* Answer each batch before reading the next: stateless replies
             * (retries) wait in a small fixed queue in the endpoint. */
            round_done(d, now, got, got >= want);
            if (got < want)
                break;
        }
        rx_pressure(d, total >= RX_PER_CALLBACK);
    }
    /* Replies (acks, handshakes) and anything the events queued; also
     * drains the pending batch when this was a writable callback. */
    tp_driver_service(d);
    (void)loop_part(l, was);
}

/* ---- more sockets --------------------------------------------------------------------------- */

static void on_more(loop *l, sock_t s, unsigned events, void *ud)
{
    more_sock *ms = ud;
    tp_driver *d = ms->d;
    uint16_t via = ms->via;
    int total = 0;
    unsigned was = loop_part(l, LOOP_T_RECEIVE);
    (void)s;
    (void)events;
    /* A datagram may make the owner drop this socket: look it up again. */
    while (total < RX_PER_CALLBACK && (ms = find_more(d, via)) != NULL) {
        udp_msg m[UDP_BATCH];
        uint64_t now;
        int i, got;
        for (i = 0; i < UDP_BATCH; i++) {
            m[i].buf = d->rxbuf[i];
            m[i].cap = sizeof d->rxbuf[i];
        }
        got = udp_recv_batch(&ms->sock, m, UDP_BATCH);
        d->st.rx_reads++;
        if (got <= 0)
            break;
        d->st.rx_batches++;
        now = tp_driver_now();
        for (i = 0; i < got; i++) {
            tp_addr from;
            tp_addr_from_udp(&from, &m[i].addr);
            from.via = via;
            d->st.rx_datagrams++;
            if (m[i].len <= V2_MAX_PACKET &&
                (d->admit == NULL || d->admit(d->admit_ud, now, &from, m[i].buf, m[i].len)))
                tp_endpoint_receive(d->ep, now, &from, m[i].buf, m[i].len);
        }
        total += got;
        tp_driver_flush(d);
        if (got < UDP_BATCH)
            break;
    }
    tp_driver_service(d);
    (void)loop_part(l, was);
}

int tp_driver_sock_add(tp_driver *d, udp_sock s)
{
    more_sock *ms;
    if (d->more == NULL)
        d->more = calloc(TP_DRIVER_SOCKS, sizeof *d->more);
    if (d->more == NULL || d->nmore >= TP_DRIVER_SOCKS || (ms = malloc(sizeof *ms)) == NULL) {
        udp_close(&s);
        return -1;
    }
    /* Ids go up, so one is not used again soon after its socket closed. */
    do
        d->next_via++;
    while (d->next_via == 0 || d->more[d->next_via % TP_DRIVER_SOCKS] != NULL);
    ms->d = d;
    ms->sock = s;
    ms->via = d->next_via;
    if (loop_add(d->l, s.fd, LOOP_READ, on_more, ms) != 0) {
        udp_close(&s);
        free(ms);
        return -1;
    }
    d->more[ms->via % TP_DRIVER_SOCKS] = ms;
    d->nmore++;
    return ms->via;
}

void tp_driver_sock_drop(tp_driver *d, int via)
{
    more_sock *ms = via > 0 && via <= 0xFFFF ? find_more(d, (uint16_t)via) : NULL;
    if (ms == NULL)
        return;
    d->more[ms->via % TP_DRIVER_SOCKS] = NULL;
    d->nmore--;
    loop_remove(d->l, ms->sock.fd);
    udp_close(&ms->sock);
    free(ms);
}

tp_driver *tp_driver_new(loop *l, udp_sock sock, tp_endpoint *ep)
{
    tp_driver *d = calloc(1, sizeof *d);
    if (d == NULL)
        return NULL;
    d->l = l;
    d->sock = sock;
    d->ep = ep;
    if (sock.feat & UDP_FEAT_GRO) {
        d->grobuf = malloc((size_t)GRO_MSGS * UDP_GRO_BUF);
        if (d->grobuf == NULL) {
            free(d);
            return NULL;
        }
    }
    if (loop_add(l, sock.fd, LOOP_READ, on_socket, d) != 0) {
        log_error(TE(common_transport_log_cannot_watch_udp));
        free(d->grobuf);
        free(d);
        return NULL;
    }
    /* An AF_XDP path is a second descriptor; either being readable means
     * udp_recv_batch has something. */
    if (udp_xdp_fd(&sock) != SOCK_INVALID && loop_add(l, udp_xdp_fd(&sock), LOOP_READ, on_socket, d) != 0) {
        log_error(TE(common_transport_log_cannot_watch_xdp));
        loop_remove(l, sock.fd);
        free(d->grobuf);
        free(d);
        return NULL;
    }
    return d;
}

/* ---- handshakes on the pool ------------------------------------------------------------- */

static void hs_run(job *j) { tp_hs_job_run(((hs_wrap *)j)->hj); }

static void hs_done(job *j)
{
    hs_wrap *w = (hs_wrap *)j;
    tp_driver *d = w->d;
    if (d == NULL) {
        tp_hs_job_discard(w->hj);
    } else {
        if (w->prev != NULL)
            w->prev->next = w->next;
        else
            d->hs_out = w->next;
        if (w->next != NULL)
            w->next->prev = w->prev;
        /* The HANDSHAKE goes out with the owner's next tp_driver_service
         * (or flush), once per wakeup rather than once per job. */
        tp_endpoint_handshake_done(d->ep, tp_driver_now(), w->hj);
    }
    free(w);
}

static int hs_offload(void *ud, tp_hs_job *hj)
{
    tp_driver *d = ud;
    hs_wrap *w = malloc(sizeof *w);
    if (w == NULL)
        return -1;
    w->base.run = hs_run;
    w->base.done = hs_done;
    w->base.no_grow = 0;
    w->hj = hj;
    w->d = d;
    w->prev = NULL;
    w->next = d->hs_out;
    if (d->hs_out != NULL)
        d->hs_out->prev = w;
    d->hs_out = w;
    workers_submit(d->hs_pool, &w->base);
    return 0;
}

void tp_driver_offload(tp_driver *d, workers *pool, size_t max_pending)
{
    d->hs_pool = pool;
    if (pool != NULL)
        tp_endpoint_set_offload(d->ep, hs_offload, d, max_pending);
    else
        tp_endpoint_set_offload(d->ep, NULL, NULL, 0);
}

/* ---- sharded receive ---------------------------------------------------------------------- */

static void shards_free(tp_driver *d)
{
    unsigned i;
    for (i = 1; i < d->nshards; i++) {
        loop_remove(d->l, d->shards[i]->sock.fd);
        udp_close(&d->shards[i]->sock);
    }
    for (i = 0; i < d->nshards; i++)
        free(d->shards[i]);
    free(d->shards);
    d->shards = NULL;
    d->nshards = 0;
    d->ready = NULL;
    d->nready = 0;
    d->rxpool = NULL;
    free(d->bigbuf);
    free(d->bigmsg);
    d->bigbuf = NULL;
    d->bigmsg = NULL;
}

int tp_driver_shard_rx(tp_driver *d, fjpool *pool, udp_sock *socks, unsigned n)
{
    unsigned i;
    if (d->nshards > 0 || n == 0 || pool == NULL || d->out_n > 0 || udp_xdp_fd(&d->sock) != SOCK_INVALID) {
        for (i = 0; i < n; i++)
            udp_close(&socks[i]);
        return n == 0 ? 0 : -1;
    }
    d->shards = calloc((size_t)(n + 1u) * 2u, sizeof *d->shards); /* and ready */
    if (d->shards == NULL) {
        for (i = 0; i < n; i++)
            udp_close(&socks[i]);
        return -1;
    }
    d->bigbuf = malloc((size_t)TX_BIG * sizeof *d->bigbuf);
    d->bigmsg = malloc((size_t)TX_BIG * sizeof *d->bigmsg);
    if (d->bigbuf == NULL || d->bigmsg == NULL) {
        free(d->bigbuf);
        free(d->bigmsg);
        free(d->shards);
        d->bigbuf = NULL;
        d->bigmsg = NULL;
        d->shards = NULL;
        for (i = 0; i < n; i++)
            udp_close(&socks[i]);
        return -1;
    }
    d->rxpool = pool;
    d->ready = d->shards + n + 1u;
    d->nshards = 1;
    d->shards[0] = malloc(sizeof *d->shards[0]);
    if (d->shards[0] == NULL)
        goto fail;
    d->shards[0]->sock = d->sock;
    for (i = 0; i < n; i++) {
        rx_shard *sh = malloc(sizeof *sh);
        if (sh == NULL || loop_add(d->l, socks[i].fd, LOOP_READ, on_socket, d) != 0) {
            free(sh);
            for (; i < n; i++)
                udp_close(&socks[i]);
            goto fail;
        }
        sh->sock = socks[i];
        d->shards[d->nshards++] = sh;
    }
    return 0;
fail:
    log_error(TE(common_transport_log_cannot_receive));
    shards_free(d);
    return -1;
}

void tp_driver_free(tp_driver *d)
{
    hs_wrap *w;
    if (d == NULL)
        return;
    shards_free(d);
    if (d->more != NULL) {
        unsigned i;
        for (i = 0; i < TP_DRIVER_SOCKS; i++)
            if (d->more[i] != NULL)
                tp_driver_sock_drop(d, d->more[i]->via);
        free(d->more);
    }
    /* Jobs still out finish without us: they free themselves. */
    for (w = d->hs_out; w != NULL; w = w->next)
        w->d = NULL;
    if (d->hs_pool != NULL)
        tp_endpoint_set_offload(d->ep, NULL, NULL, 0);
    if (udp_xdp_fd(&d->sock) != SOCK_INVALID)
        loop_remove(d->l, udp_xdp_fd(&d->sock));
    loop_remove(d->l, d->sock.fd);
    udp_close(&d->sock);
    free(d->grobuf);
    tp_voice_tx_free(d->voice);
    free(d);
}

int tp_driver_wait_ms(const tp_driver *d, uint64_t now, int max_ms)
{
    uint64_t next = tp_endpoint_next_timeout(d->ep), ms;
    if (next <= now || d->nready > 0)
        return 0;
    if (next == UINT64_MAX)
        return max_ms;
    ms = (next - now + 999u) / 1000u;
    return ms > (uint64_t)max_ms ? max_ms : (int)ms;
}

int tp_driver_timeout_ms(const tp_driver *d) { return tp_driver_wait_ms(d, tp_driver_now(), 1000); }

void tp_driver_set_filter(tp_driver *d, tp_filter_fn admit, void *ud)
{
    d->admit = admit;
    d->admit_ud = ud;
}

const udp_sock *tp_driver_socket(const tp_driver *d) { return &d->sock; }

void tp_driver_get_stats(const tp_driver *d, tp_driver_stats *st)
{
    size_t queued, cap;
    uint64_t drops;
    unsigned i;
    *st = d->st;
    for (i = 0; i < (d->nshards ? d->nshards : 1u); i++) {
        const udp_sock *u = i == 0 ? &d->sock : &d->shards[i]->sock;
        if (udp_rx_queue(u, &queued, &cap, &drops) == 0) {
            st->rx_queued += queued;
            st->rx_queue_cap += cap;
            st->rx_kernel_drops += drops;
        }
    }
    st->rx_sockets = d->nshards ? d->nshards : 1u;
}

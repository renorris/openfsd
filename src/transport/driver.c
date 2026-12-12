#include "transport/driver.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "net/workers.h"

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

/* A handshake's key work on the pool (tp_driver_offload). */
typedef struct hs_wrap hs_wrap;
struct hs_wrap {
    job base;
    tp_hs_job *hj;
    tp_driver *d; /* NULL once the driver is gone (loop thread only) */
    hs_wrap *prev, *next;
};

struct tp_driver {
    loop *l;
    udp_sock sock;
    tp_endpoint *ep;
    int want_write;
    /* datagrams pulled from the endpoint and not yet accepted by the kernel */
    udp_msg out[UDP_BATCH];
    int out_head, out_n;
    uint8_t txbuf[UDP_BATCH][V2_MAX_PACKET];
    uint8_t rxbuf[UDP_BATCH][V2_MAX_PACKET + 1]; /* +1: anything longer is not ours */
    uint8_t *grobuf; /* GRO_MSGS x UDP_GRO_BUF when the socket coalesces (UDP_FEAT_GRO) */
    int full_passes;  /* receive passes in a row that ended on the budget */
    workers *hs_pool; /* handshake key work (NULL: inline) */
    hs_wrap *hs_out;  /* jobs out on it */
    tp_driver_stats st;
};

uint64_t tp_driver_now(void) { return (uint64_t)loop_now_us(); }

void tp_addr_from_udp(tp_addr *t, const udp_addr *u)
{
    memset(t, 0, sizeof *t);
    t->family = u->family;
    memcpy(t->ip, u->ip, sizeof t->ip);
    t->port = u->port;
}

void tp_addr_to_udp(udp_addr *u, const tp_addr *t)
{
    memset(u, 0, sizeof *u);
    u->family = t->family;
    memcpy(u->ip, t->ip, sizeof u->ip);
    u->port = t->port;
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
        int sent = udp_send_batch(&d->sock, d->out + d->out_head, d->out_n);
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

void tp_driver_flush(tp_driver *d)
{
    for (;;) {
        uint64_t now;
        if (!push_pending(d)) {
            set_write_interest(d, 1);
            return;
        }
        now = tp_driver_now();
        while (d->out_n < UDP_BATCH) {
            tp_addr to;
            udp_msg *m = &d->out[d->out_n];
            size_t n = tp_endpoint_send(d->ep, now, d->txbuf[d->out_n], V2_MAX_PACKET, &to);
            if (n == 0)
                break;
            m->buf = d->txbuf[d->out_n];
            m->cap = V2_MAX_PACKET;
            m->len = n;
            tp_addr_to_udp(&m->addr, &to);
            d->out_n++;
        }
        if (d->out_n == 0) {
            set_write_interest(d, 0);
            return;
        }
        if (d->sock.feat & UDP_FEAT_GSO)
            group_by_addr(d->out, d->out_n);
    }
}

void tp_driver_service(tp_driver *d)
{
    uint64_t now = tp_driver_now();
    if (tp_endpoint_next_timeout(d->ep) <= now)
        tp_endpoint_on_timeout(d->ep, now);
    tp_driver_flush(d);
}

static void on_socket(loop *l, sock_t s, unsigned events, void *ud)
{
    tp_driver *d = ud;
    (void)l;
    (void)s;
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
                    if (n <= V2_MAX_PACKET)
                        tp_endpoint_receive(d->ep, now, &from, m[i].buf + off, n);
                    off += n;
                }
            }
            /* Answer each batch before reading the next: stateless replies
             * (retries) wait in a small fixed queue in the endpoint. */
            tp_driver_flush(d);
            if (got < want)
                break;
        }
        if (total >= RX_PER_CALLBACK) {
            size_t queued, cap;
            uint64_t drops;
            int busy;
            d->full_passes++;
            if (udp_rx_queue(&d->sock, &queued, &cap, &drops) == 0)
                busy = cap > 0 && queued > cap / 100u * BUSY_QUEUE_PCT;
            else
                busy = d->full_passes >= BUSY_PASSES;
            if (busy) {
                d->st.rx_busy++;
                tp_endpoint_set_busy(d->ep, tp_driver_now() + BUSY_US);
            }
        } else {
            d->full_passes = 0;
        }
    }
    /* Replies (acks, handshakes) and anything the events queued; also
     * drains the pending batch when this was a writable callback. */
    tp_driver_service(d);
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
        log_error("transport: cannot watch the UDP socket");
        free(d->grobuf);
        free(d);
        return NULL;
    }
    /* An AF_XDP path is a second descriptor; either being readable means
     * udp_recv_batch has something. */
    if (udp_xdp_fd(&sock) != SOCK_INVALID && loop_add(l, udp_xdp_fd(&sock), LOOP_READ, on_socket, d) != 0) {
        log_error("transport: cannot watch the AF_XDP socket");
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

void tp_driver_free(tp_driver *d)
{
    hs_wrap *w;
    if (d == NULL)
        return;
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
    free(d);
}

int tp_driver_timeout_ms(const tp_driver *d)
{
    uint64_t next = tp_endpoint_next_timeout(d->ep), now = tp_driver_now(), ms;
    if (next <= now)
        return 0;
    ms = (next - now + 999u) / 1000u;
    return ms > 1000u ? 1000 : (int)ms;
}

const udp_sock *tp_driver_socket(const tp_driver *d) { return &d->sock; }

void tp_driver_get_stats(const tp_driver *d, tp_driver_stats *st)
{
    size_t queued, cap;
    uint64_t drops;
    *st = d->st;
    if (udp_rx_queue(&d->sock, &queued, &cap, &drops) == 0) {
        st->rx_queued = queued;
        st->rx_queue_cap = cap;
        st->rx_kernel_drops = drops;
    }
}

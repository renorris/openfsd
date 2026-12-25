/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Simulated network: see sim.h. */
#include "sim.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    uint64_t at, seq;
    tp_addr src, dst;
    size_t len;
    uint8_t *p;
} sim_pkt;

#define BASE_TIME 1000000000ull /* virtual clocks start at 1000 s, so offsets can be negative */

void sim_init(sim *s, uint64_t seed)
{
    memset(s, 0, sizeof *s);
    s->now = BASE_TIME;
    s->rng = seed * 0x9E3779B97F4A7C15ull + 0x2545F4914F6CDD1Dull;
    if (s->rng == 0)
        s->rng = 1;
}

void sim_free(sim *s)
{
    sim_pkt *h = s->inflight;
    size_t i;
    for (i = 0; i < s->ninflight; i++)
        free(h[i].p);
    free(h);
    s->inflight = NULL;
    s->ninflight = s->capinflight = 0;
}

uint64_t sim_rand(sim *s)
{
    s->rng ^= s->rng >> 12;
    s->rng ^= s->rng << 25;
    s->rng ^= s->rng >> 27;
    return s->rng * 2685821657736338717ull;
}

double sim_uniform(sim *s) { return (double)(sim_rand(s) >> 11) / 9007199254740992.0; }

void sim_random_cb(void *ud, void *out, size_t n)
{
    sim *s = ud;
    uint8_t *o = out;
    while (n--)
        *o++ = (uint8_t)(sim_rand(s) >> 56);
}

tp_addr sim_addr4(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port)
{
    tp_addr r;
    memset(&r, 0, sizeof r);
    r.family = 4;
    r.ip[0] = a;
    r.ip[1] = b;
    r.ip[2] = c;
    r.ip[3] = d;
    r.port = port;
    return r;
}

sim_node *sim_add(sim *s, tp_endpoint *ep, const tp_addr *addr, int64_t clock_offset)
{
    sim_node *n;
    if (s->nnodes >= SIM_MAX_NODES)
        return NULL;
    n = &s->nodes[s->nnodes++];
    memset(n, 0, sizeof *n);
    n->s = s;
    n->ep = ep;
    n->addr = *addr;
    n->clock_offset = clock_offset;
    return n;
}

uint64_t sim_node_now(const sim_node *n)
{
    return n->clock_offset >= 0 ? n->s->now + (uint64_t)n->clock_offset : n->s->now - (uint64_t)(-n->clock_offset);
}

static uint64_t to_sim_time(const sim_node *n, uint64_t t)
{
    if (t == UINT64_MAX)
        return t;
    return n->clock_offset >= 0 ? t - (uint64_t)n->clock_offset : t + (uint64_t)(-n->clock_offset);
}

/* ---- in-flight heap ---------------------------------------------------------- */

static int pkt_less(const sim_pkt *a, const sim_pkt *b) { return a->at < b->at || (a->at == b->at && a->seq < b->seq); }

static void heap_push(sim *s, sim_pkt pk)
{
    sim_pkt *h;
    size_t i;
    if (s->ninflight == s->capinflight) {
        size_t ncap = s->capinflight ? s->capinflight * 2u : 256u;
        void *nh = realloc(s->inflight, ncap * sizeof(sim_pkt));
        if (nh == NULL) {
            free(pk.p);
            return;
        }
        s->inflight = nh;
        s->capinflight = ncap;
    }
    h = s->inflight;
    i = s->ninflight++;
    while (i > 0 && pkt_less(&pk, &h[(i - 1) / 2])) {
        h[i] = h[(i - 1) / 2];
        i = (i - 1) / 2;
    }
    h[i] = pk;
}

static sim_pkt heap_pop(sim *s)
{
    sim_pkt *h = s->inflight, top = h[0], last = h[--s->ninflight];
    size_t i = 0;
    for (;;) {
        size_t l = 2 * i + 1, r = l + 1, m = i;
        const sim_pkt *mv = &last;
        if (l < s->ninflight && pkt_less(&h[l], mv)) {
            m = l;
            mv = &h[l];
        }
        if (r < s->ninflight && pkt_less(&h[r], mv))
            m = r;
        if (m == i)
            break;
        h[i] = h[m];
        i = m;
    }
    if (s->ninflight)
        h[i] = last;
    return top;
}

static void schedule(sim *s, const tp_addr *src, const tp_addr *dst, const uint8_t *p, size_t n, uint64_t at)
{
    sim_pkt pk;
    pk.at = at;
    pk.seq = s->seq++;
    pk.src = *src;
    pk.dst = *dst;
    pk.len = n;
    pk.p = malloc(n ? n : 1);
    if (pk.p == NULL)
        return;
    memcpy(pk.p, p, n);
    heap_push(s, pk);
}

void sim_inject(sim *s, const tp_addr *src, const tp_addr *dst, const uint8_t *p, size_t n, uint64_t delay)
{
    schedule(s, src, dst, p, n, s->now + delay);
}

static uint64_t jitter(sim *s, const sim_link *l)
{
    uint64_t d = l->delay_us;
    if (l->jitter_us)
        d += sim_rand(s) % (l->jitter_us + 1u);
    if (l->reorder > 0 && sim_uniform(s) < l->reorder)
        d += l->reorder_us;
    return d;
}

void sim_transmit(sim *s, sim_node *from, const tp_addr *dst, const uint8_t *p, size_t n)
{
    const sim_link *l = &from->out;
    uint64_t depart = s->now;
    tp_addr src = from->addr, to = *dst;
    from->sent_pkts++;
    from->sent_bytes += n;
    if (s->nat_out != NULL && !s->nat_out(s->nat_ud, from, dst, &src)) {
        s->dropped++;
        return;
    }
    src.via = to.via = 0;
    if (s->tap)
        s->tap(s->tap_ud, from, &src, &to, p, n, 0);
    if (l->down || (l->loss > 0 && sim_uniform(s) < l->loss)) {
        s->dropped++;
        return;
    }
    if (l->bw) {
        uint64_t backlog_us = from->link_free_at > s->now ? from->link_free_at - s->now : 0;
        uint64_t backlog = backlog_us * l->bw / 1000000u;
        if (l->queue_bytes && backlog + n > l->queue_bytes) {
            s->dropped++;
            return;
        }
        if (from->link_free_at < s->now)
            from->link_free_at = s->now;
        from->link_free_at += (uint64_t)n * 1000000u / l->bw;
        depart = from->link_free_at;
    }
    schedule(s, &src, &to, p, n, depart + jitter(s, l));
    if (l->dup > 0 && sim_uniform(s) < l->dup)
        schedule(s, &src, &to, p, n, depart + jitter(s, l));
}

static sim_node *node_at(sim *s, const tp_addr *a)
{
    size_t i;
    for (i = 0; i < s->nnodes; i++)
        if (tp_addr_eq(&s->nodes[i].addr, a))
            return &s->nodes[i];
    return NULL;
}

static void drain_sends(sim *s)
{
    size_t i;
    uint8_t buf[V2_MAX_PACKET];
    for (i = 0; i < s->nnodes; i++) {
        sim_node *n = &s->nodes[i];
        tp_addr to;
        size_t len;
        int guard = 0;
        if (n->ep == NULL)
            continue;
        while (n->stall_until <= s->now &&
               (len = tp_endpoint_send(n->ep, sim_node_now(n), buf, sizeof buf, &to)) > 0 && guard++ < 100000)
            sim_transmit(s, n, &to, buf, len);
    }
}

int sim_run(sim *s, uint64_t t_end, int (*stop)(void *), void *ud)
{
    for (;;) {
        uint64_t next = UINT64_MAX;
        size_t i;
        /* pumps, then whatever is due */
        for (i = 0; i < s->nnodes; i++) {
            sim_node *n = &s->nodes[i];
            if (n->stall_until > s->now) {
                next = n->stall_until < next ? n->stall_until : next;
                continue;
            }
            if (n->pump != NULL) {
                uint64_t w = n->pump(s, n, sim_node_now(n));
                w = to_sim_time(n, w);
                if (w < next)
                    next = w;
            }
        }
        drain_sends(s);
        if (stop != NULL && stop(ud))
            return 1;
        if (s->ninflight) {
            uint64_t a = ((sim_pkt *)s->inflight)[0].at;
            if (a < next)
                next = a;
        }
        for (i = 0; i < s->nnodes; i++) {
            sim_node *n = &s->nodes[i];
            uint64_t t;
            if (n->ep == NULL || n->stall_until > s->now)
                continue;
            t = to_sim_time(n, tp_endpoint_next_timeout(n->ep));
            if (t < next)
                next = t;
        }
        if (next <= s->now)
            next = s->now + 1u; /* always make progress */
        if (next > t_end) {
            s->now = t_end;
            return 0;
        }
        s->now = next;
        while (s->ninflight && ((sim_pkt *)s->inflight)[0].at <= s->now) {
            sim_pkt pk = heap_pop(s);
            uint16_t via = 0;
            sim_node *dst = s->nat_in != NULL ? s->nat_in(s->nat_ud, &pk.src, &pk.dst, pk.p, pk.len, &via)
                                              : node_at(s, &pk.dst);
            if (dst != NULL && dst->stall_until > s->now) {
                pk.at = dst->stall_until;
                heap_push(s, pk);
                continue;
            }
            pk.src.via = via;
            if (dst != NULL && !dst->in_down && dst->ep != NULL &&
                (s->pass == NULL || s->pass(s->pass_ud, dst, &pk.src, &pk.dst, pk.p, pk.len))) {
                if (s->tap)
                    s->tap(s->tap_ud, dst, &pk.src, &pk.dst, pk.p, pk.len, 1);
                dst->recv_pkts++;
                dst->recv_bytes += pk.len;
                s->delivered++;
                tp_endpoint_receive(dst->ep, sim_node_now(dst), &pk.src, pk.p, pk.len);
            } else {
                s->dropped++;
            }
            free(pk.p);
        }
        for (i = 0; i < s->nnodes; i++) {
            sim_node *n = &s->nodes[i];
            if (n->ep != NULL && n->stall_until <= s->now && to_sim_time(n, tp_endpoint_next_timeout(n->ep)) <= s->now)
                tp_endpoint_on_timeout(n->ep, sim_node_now(n));
        }
    }
}

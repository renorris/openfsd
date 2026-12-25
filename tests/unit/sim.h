/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Deterministic simulated network for transport tests.
 *
 * Nodes are tp_endpoints with an address and their own clock offset. Each
 * node's egress link can drop, delay, jitter, duplicate and reorder packets
 * and has an optional bandwidth cap with a tail-drop queue; a node can be
 * partitioned, and its public address can change (NAT rebinding). Time is
 * virtual and jumps from event to event, so minutes of traffic take
 * milliseconds. Everything is driven by one seeded PRNG: a seed replays
 * exactly.
 */
#ifndef OPENFSD_TEST_SIM_H
#define OPENFSD_TEST_SIM_H

#include <stddef.h>
#include <stdint.h>

#include "transport/transport.h"

#define SIM_MAX_NODES 64

typedef struct {
    double loss, dup, reorder; /* probabilities per packet */
    uint64_t delay_us, jitter_us, reorder_us; /* reorder: extra delay for the reordered ones */
    uint64_t bw; /* bytes per second, 0 = unlimited */
    size_t queue_bytes; /* bottleneck buffer when bw is set */
    int down; /* drop everything (partition) */
} sim_link;

typedef struct sim sim;
typedef struct sim_node sim_node;

/* Called once per loop at the current time; return the next time it wants
 * to run (UINT64_MAX: only on events). */
typedef uint64_t (*sim_pump_fn)(sim *s, sim_node *n, uint64_t now);
/* Every packet handed to the network (before loss), and every delivery. */
typedef void (*sim_tap_fn)(void *ud, const sim_node *from, const tp_addr *src, const tp_addr *dst,
                           const uint8_t *p, size_t n, int delivered);

struct sim_node {
    sim *s;
    tp_endpoint *ep;
    tp_addr addr;     /* what this node sends from and receives on */
    int64_t clock_offset; /* node clock = sim time + offset */
    sim_link out;
    int in_down;      /* drop everything arriving */
    uint64_t stall_until; /* sim time: the process does nothing before; packets wait in its socket */
    uint64_t link_free_at;
    sim_pump_fn pump;
    void *ud;
    uint64_t sent_pkts, sent_bytes, recv_pkts, recv_bytes;
};

struct sim {
    uint64_t now;
    uint64_t rng;
    sim_node nodes[SIM_MAX_NODES];
    size_t nnodes;
    void *inflight; /* heap of packets */
    size_t ninflight, capinflight;
    uint64_t seq;
    sim_tap_fn tap;
    void *tap_ud;
    /* Optional: 0 drops a packet at delivery (firewalls, a client's address
     * filter). */
    int (*pass)(void *ud, const sim_node *to, const tp_addr *src, const tp_addr *dst, const uint8_t *p, size_t n);
    void *pass_ud;
    /* Optional: NATs, and nodes with several sockets (tp_addr.via).
     * nat_out: the address a packet of n's to dst comes from outside
     * (dst->via: n's socket). 0 drops it.
     * nat_in: who gets a packet for dst, and on which socket. NULL: nobody. */
    int (*nat_out)(void *ud, sim_node *n, const tp_addr *dst, tp_addr *src);
    sim_node *(*nat_in)(void *ud, const tp_addr *src, const tp_addr *dst, const uint8_t *p, size_t n, uint16_t *via);
    void *nat_ud;
    uint64_t delivered, dropped;
};

void sim_init(sim *s, uint64_t seed);
void sim_free(sim *s); /* frees in-flight packets, not endpoints */
uint64_t sim_rand(sim *s);
double sim_uniform(sim *s); /* [0, 1) */
/* Deterministic randomness for endpoint configs (ud = sim). */
void sim_random_cb(void *ud, void *out, size_t n);

sim_node *sim_add(sim *s, tp_endpoint *ep, const tp_addr *addr, int64_t clock_offset);
uint64_t sim_node_now(const sim_node *n);
/* Inject raw bytes from `src` to the node at dst (as if sent by an attacker). */
void sim_inject(sim *s, const tp_addr *src, const tp_addr *dst, const uint8_t *p, size_t n, uint64_t delay);
/* Hand a packet a node built itself (pull API) to the network. */
void sim_transmit(sim *s, sim_node *from, const tp_addr *dst, const uint8_t *p, size_t n);
/* Run until sim time t_end or until stop(ud) returns nonzero (checked after
 * each step). Returns 1 if stopped by the predicate. */
int sim_run(sim *s, uint64_t t_end, int (*stop)(void *), void *ud);

tp_addr sim_addr4(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port);

#endif

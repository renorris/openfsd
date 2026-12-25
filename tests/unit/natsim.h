/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* NATs, home networks and STUN servers for the simulated network (sim.h), in
 * the terms of RFC 4787: how a NAT maps, whom it lets in, which ports it
 * gives out. Hosts have an IPv4 address in a home network, sockets
 * (tp_addr.via) with ports of their own, and optionally an IPv6 address behind
 * a stateful firewall. */
#ifndef OPENFSD_TEST_NATSIM_H
#define OPENFSD_TEST_NATSIM_H

#include "sim.h"

enum { MAP_ANY, MAP_ADDR, MAP_PORT };   /* one public port per socket / per remote address / per remote port */
enum { LET_ANY, LET_ADDR, LET_PORT };   /* in comes: anything / from addresses / from ports sent to before */
enum { PORT_KEEP, PORT_SEQ, PORT_RANDOM, PORT_BLOCK }; /* the host's own if free / counting / any / any of a block */

#define NS_BLOCK 512u
#define NS_IDLE_US 120000000ull /* the least that RFC 4787 allows */
#define NS_MAX_NATS 8
#define NS_MAX_HOSTS 8

typedef struct nat nat;
typedef struct {
    int map, let, port;
    int hairpin; /* its hosts reach each other through its public address */
} nat_type;

typedef struct {
    sim_node *n;
    tp_addr v4;     /* home address; port: of socket 0, the others have 50000 + via */
    tp_addr v6;     /* family 0: none; socket v6_via */
    uint16_t v6_via;
    nat *at;        /* its router, NULL: v4 is public */
    nat *fw;        /* the IPv6 firewall's memory */
} ns_host;

typedef struct {
    sim *s;
    nat *nats[NS_MAX_NATS];
    unsigned nnats;
    ns_host hosts[NS_MAX_HOSTS];
    unsigned nhosts;
    tp_addr server;
    sim_node *srv;
    int stun_off;   /* STUN servers do not answer */
    int v6_server_only; /* IPv6 gets to the server, and not between hosts */
    tp_addr watch;  /* small datagrams sent to this address, any port, */
    unsigned long long watched; /* so many */
    unsigned long long stun_asked;
} natsim;

void ns_init(natsim *ns, sim *s, sim_node *server);
void ns_free(natsim *ns);
/* A NAT with a public address (up: NULL), or one behind another (its WAN
 * side is an address of that one's network). */
nat *ns_nat(natsim *ns, nat_type t, const tp_addr *wan, nat *up);
ns_host *ns_add(natsim *ns, sim_node *n, const tp_addr *v4, nat *at);
void ns_v6(natsim *ns, ns_host *h, const tp_addr *v6, uint16_t via);
/* Forward a port as a router asked to (PCP, UPnP) would: the public address. */
tp_addr ns_forward(natsim *ns, ns_host *h, uint16_t port);
/* The i-th STUN server. */
tp_addr ns_stun(unsigned i);
unsigned long long ns_mappings(const nat *t); /* it has made so far */
unsigned ns_live(const nat *t);               /* it has now: a mapping ends NS_IDLE_US after its last packet out */

#endif

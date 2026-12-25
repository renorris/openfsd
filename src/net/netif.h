/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* This host's network addresses and its way to the internet, for
 * peer-to-peer connections: which addresses a partner may try, and which
 * router to ask for a port (net/portmap.h).
 *
 * Everything here asks the operating system and sends nothing. The calls take
 * well under a millisecond, but they are system calls and may allocate: make
 * them when a connection starts or the network changes, not per packet.
 */
#ifndef OPENFSD_NET_NETIF_H
#define OPENFSD_NET_NETIF_H

#include "net/udp.h"

/* What kind of address it is: exactly one of these. */
#define NETIF_GLOBAL 1u  /* reachable from the internet, but for firewalls */
#define NETIF_PRIVATE 2u /* 10/8, 172.16/12, 192.168/16, 192.0.0/24, fc00::/7 (ULA) */
#define NETIF_CGNAT 4u   /* 100.64/10: between a carrier's NAT and its customers */
/* IPv6, where the platform tells: */
#define NETIF_TEMPORARY 8u   /* a privacy address, replaced within about a day */
#define NETIF_DEPRECATED 16u /* still works, not for new connections */

typedef struct {
    udp_addr addr;  /* port 0 */
    unsigned flags; /* NETIF_* */
} netif_addr;

/* NETIF_GLOBAL, NETIF_PRIVATE or NETIF_CGNAT, or 0 for an address that no
 * other host can use: unspecified, loopback, link-local, multicast, reserved. */
unsigned netif_kind(const udp_addr *a);

/* The usable unicast addresses of this host's interfaces that are up, IPv4
 * and IPv6. Those of the default routes come first (one per family, IPv4
 * first), then the others in the system's order. Returns how many, at most
 * cap; 0 when there are none or the system does not say. */
int netif_addrs(netif_addr *out, int cap);

/* The router of the default IPv4 route, and our address on the way to it
 * (ports 0). 0 ok, -1 unknown: no default route, or one without a router
 * (most VPNs). */
int netif_gateway4(udp_addr *gw, udp_addr *self);

/* The address this host would use towards the internet for that family (4 or
 * 6), port 0. 0 ok, -1 none: no route, or only an address of no use. */
int netif_source(int family, udp_addr *out);

#endif

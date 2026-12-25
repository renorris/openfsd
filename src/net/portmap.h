/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Asks the home router to forward a public UDP port to a socket of ours, so
 * that peer-to-peer partners can reach it even behind a NAT that hole
 * punching does not get through. Three protocols, tried at once: PCP (RFC
 * 6887), NAT-PMP (RFC 6886) and UPnP (Internet Gateway Device 1 and 2).
 * The first that works is used, UPnP only when the other two have not
 * answered within half a second; the mapping is then renewed for as long as
 * the portmap lives. IPv4 only.
 *
 * Runs on the loop thread, without threads or blocking calls. The loop has no
 * timers, so its owner runs
 *
 *     loop_run_once(l, until the time portmap_poll last returned);
 *     portmap_poll(pm, now);
 *
 * (as with transport/driver.h). Poll after every pass, not only when the time
 * has come: what arrived in the pass may have moved it. Time is whatever the
 * caller says it is, in microseconds, and never goes back.
 *
 * Only the router is believed and only the router is talked to: replies count
 * from its address alone, and no URL it sends leads anywhere else.
 */
#ifndef OPENFSD_NET_PORTMAP_H
#define OPENFSD_NET_PORTMAP_H

#include <stddef.h>
#include <stdint.h>

#include "net/loop.h"
#include "net/udp.h"

typedef struct portmap portmap;

/* `ext` is the public address now forwarded to us, or NULL: there is none (the
 * search found nothing), or none any more. `how` is "pcp", "nat-pmp" or
 * "upnp", with NULL "none". Called when that changes, and once for every
 * portmap_new and portmap_renew when their search is over, even if nothing
 * changed.
 *
 * The address can be a private one or in 100.64/10 (netif_kind says): the
 * router is itself behind a NAT. Partners behind that same NAT can use it.
 *
 * Called from portmap_poll and from the loop, never from another portmap_*
 * call. It must not call any of them. */
typedef void (*portmap_fn)(void *ud, const udp_addr *ext, const char *how);

typedef struct {
    uint16_t local_port; /* of the UDP socket to forward to */
    portmap_fn fn;
    void (*random)(void *ud, void *out, size_t n); /* unpredictable bytes (crypto_random) */
    void *ud;                                      /* for both */
    const char *description; /* shown in the router's list; NULL: "openfsd". Copied. */

    /* For tests; zero: ask the system (netif_gateway4), and the real ports.
     * Set gateway and self both or neither. Nothing is multicast when self is
     * a loopback address. */
    udp_addr gateway, self;
    uint16_t pxp_port, ssdp_port;
} portmap_config;

/* Starts the search. NULL: out of memory, or local_port, fn or random missing.
 * Without a router (netif_gateway4) it still returns one, whose first
 * portmap_poll reports that there is no mapping. */
portmap *portmap_new(loop *l, const portmap_config *cfg, uint64_t now_us);

/* Run what is due. Returns when to call again, UINT64_MAX: nothing to wait
 * for but the loop and portmap_renew. */
uint64_t portmap_poll(portmap *pm, uint64_t now_us);

/* The network changed: look for the router and a mapping anew. What was
 * reported before no longer counts; fn says what the search comes to. */
void portmap_renew(portmap *pm, uint64_t now_us);

/* Delete the mapping, then do nothing more: fn is not called again. Poll on
 * until portmap_poll returns UINT64_MAX (2 s at the most), then free. Only a
 * UPnP mapping needs this: deleting it takes a TCP connection, which
 * portmap_free cannot wait for. */
void portmap_stop(portmap *pm, uint64_t now_us);

/* Best effort, never blocks: a PCP or NAT-PMP mapping is deleted with one
 * datagram, a UPnP mapping is left to run out (portmap_stop deletes it), or,
 * on routers that only take permanent ones, for good. */
void portmap_free(portmap *pm);

#endif

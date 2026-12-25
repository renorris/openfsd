/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Event-loop glue for a v2 transport endpoint: one UDP socket, the
 * endpoint's clock (loop_now_us), receive and send batching, and timers.
 *
 * The loop has no timers of its own, so the owner of the loop runs
 *
 *     loop_run_once(l, tp_driver_timeout_ms(d));
 *     tp_driver_service(d);
 *
 * (with several drivers or other deadlines, wait for the smallest). The
 * driver reads datagrams when the socket is readable, runs due timers, and
 * sends whatever the endpoint has ready, keeping a small batch for when the
 * socket buffer is full (the socket is then watched for writing and the
 * endpoint is not asked for more until it drains: congestion control sees
 * the delay, nothing is dropped by the driver).
 *
 * Call tp_driver_service (or tp_driver_flush) after queueing messages or
 * datagrams from outside an event callback, so they go out without waiting
 * for the next timer. Loop thread only.
 */
#ifndef OPENFSD_TRANSPORT_DRIVER_H
#define OPENFSD_TRANSPORT_DRIVER_H

#include "net/fjpool.h"
#include "net/loop.h"
#include "net/udp.h"
#include "net/workers.h"
#include "transport/transport.h"

typedef struct tp_driver tp_driver;

typedef struct {
    uint64_t rx_datagrams, rx_batches, tx_datagrams, tx_batches, tx_blocked;
    uint64_t rx_busy;         /* receive passes that found the loop overloaded (handshakes shed) */
    uint64_t rx_kernel_drops; /* datagrams the kernel dropped, its queue full (Linux; else 0) */
    size_t rx_queued, rx_queue_cap; /* the sockets' receive queues now, in kernel bytes (Linux) */
    unsigned rx_sockets;            /* sockets read (tp_driver_shard_rx) */
} tp_driver_stats;

/* The endpoint's clock: pass this as `now` to tp_endpoint_new and to any
 * tp_* call made outside the driver. */
uint64_t tp_driver_now(void);

/* Takes ownership of the socket (closed by tp_driver_free), not of the
 * endpoint. NULL if the socket cannot be added to the loop. */
tp_driver *tp_driver_new(loop *l, udp_sock sock, tp_endpoint *ep);
/* Free the driver before its endpoint. Handshake jobs still out on the pool
 * are then discarded when they come back. */
void tp_driver_free(tp_driver *d);
/* Server: run the key work of new connections (tp_hs_job) on `pool`, a
 * worker pool on the same loop, at most max_pending at a time; NULL: inline
 * again. Completions are committed on the loop thread as they arrive and
 * the HANDSHAKE replies go out with the next tp_driver_service. Better a
 * pool of its own than the one for slow jobs (bcrypt), so handshakes never
 * queue behind those. */
void tp_driver_offload(tp_driver *d, workers *pool, size_t max_pending);

/* Use a group of sockets in parallel: `socks` are n more sockets bound to
 * the driver's own address with UDP_REUSEPORT (the driver's socket opened
 * with it too), so the kernel spreads clients over the group by address.
 * The system calls are most of what a datagram costs, so they run as
 * fork-join tasks on `pool`, one per socket: each receive round reads every
 * socket into its own buffers, and the calling loop thread then hands every
 * datagram to the endpoint itself (the endpoint stays loop-thread state); a
 * flush with more than one batch builds the datagrams here and sends each
 * address's share from one socket (so its order holds). Takes ownership of
 * the sockets (also on failure, -1). Once, before traffic; not with AF_XDP.
 * The pool must not be running anything else when the loop dispatches
 * socket events or flushes. */
int tp_driver_shard_rx(tp_driver *d, fjpool *pool, udp_sock *socks, unsigned n);

/* Milliseconds until the driver needs tp_driver_service: 0..1000 (it wakes
 * at least once a second), rounded up so the loop never wakes early. */
int tp_driver_timeout_ms(const tp_driver *d);
/* Run due timers and send what is ready. */
void tp_driver_service(tp_driver *d);
/* Send what is ready (no timers). */
void tp_driver_flush(tp_driver *d);

const udp_sock *tp_driver_socket(const tp_driver *d);
/* Drop received datagrams before the endpoint sees them unless admit
 * returns nonzero (a client that accepts only its servers and peers, and
 * reads what is not for the transport itself). NULL: all. */
typedef int (*tp_filter_fn)(void *ud, uint64_t now, const tp_addr *from, const uint8_t *data, size_t len);
void tp_driver_set_filter(tp_driver *d, tp_filter_fn admit, void *ud);

/* More sockets for the same endpoint, each with ports of its own (a client's,
 * for peer to peer: the other address family, and one per NAT mapping it
 * needs). What arrives on one has tp_addr.via set to the socket's id, and
 * what is sent to an address with that via goes out through it, at once and
 * alone: a full socket buffer drops it. Takes ownership of the socket, also
 * on failure. The id (1..65535), or -1. */
#define TP_DRIVER_SOCKS 512u /* at most this many at a time */
int tp_driver_sock_add(tp_driver *d, udp_sock s);
/* Close one. Connections that still use it lose their path. */
void tp_driver_sock_drop(tp_driver *d, int via);
void tp_driver_get_stats(const tp_driver *d, tp_driver_stats *st);

/* Address conversions (the two structs have the same fields). */
void tp_addr_from_udp(tp_addr *t, const udp_addr *u);
void tp_addr_to_udp(udp_addr *u, const tp_addr *t);

#endif

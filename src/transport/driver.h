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
 * driver reads datagrams when the socket is readable (a group of sockets:
 * those that are, together, in tp_driver_service), runs due timers, and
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
    uint64_t rx_reads;        /* system calls that read, those that found nothing too */
    uint64_t rx_busy;         /* receive passes that found the loop overloaded (handshakes shed) */
    uint64_t rx_kernel_drops; /* datagrams the kernel dropped, its queue full (Linux; else 0) */
    size_t rx_queued, rx_queue_cap; /* the sockets' receive queues now, in kernel bytes (Linux) */
    unsigned rx_sockets;            /* sockets read (tp_driver_shard_rx) */
    /* Voice packets are in none of the tx_ numbers above. */
    uint64_t voice_datagrams, voice_batches;
    uint64_t voice_refused;   /* dropped: the kernel had no room for them */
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
 * socket that is ready into its own buffers, and the loop thread then hands
 * every datagram to the endpoint itself (the endpoint stays loop-thread
 * state); the pool may have no helpers for a time, then it does all alone. A
 * flush with more than one batch builds the datagrams here and sends each
 * address's share from one socket (so its order holds). Takes ownership of
 * the sockets (also on failure, -1). Once, before traffic; not with AF_XDP.
 * The pool must not be running anything else when the driver receives or
 * flushes. */
int tp_driver_shard_rx(tp_driver *d, fjpool *pool, udp_sock *socks, unsigned n);

/* Milliseconds until the driver needs tp_driver_service: 0..1000 (it wakes
 * at least once a second), rounded up so the loop never wakes early. */
int tp_driver_timeout_ms(const tp_driver *d);
/* The same for a loop that may sleep for long, and that knows the time
 * (tp_driver_now): as long as nothing is due, at most max_ms. */
int tp_driver_wait_ms(const tp_driver *d, uint64_t now, int max_ms);
/* Read the sockets of a group that the loop reported, run due timers and send
 * what is ready. */
void tp_driver_service(tp_driver *d);
/* The same if the loop reported any, else nothing: for an owner that runs the
 * loop in the middle of its work. */
void tp_driver_receive(tp_driver *d);
/* Send what is ready (no timers). */
void tp_driver_flush(tp_driver *d);
/* The last thing before tp_driver_free: sends what is ready, the CLOSE of
 * connections that were just closed above all, and waits while a socket is
 * full, max_ms at most (blocking). A peer that gets no CLOSE only notices by
 * the silence. 0: all of it went. */
int tp_driver_goodbye(tp_driver *d, unsigned max_ms);

/* ---- voice -------------------------------------------------------------------
 *
 * Voice frames arrive through tp_config.on_voice in the middle of a receive
 * round, where the owner only takes them in. After the round the driver
 * calls the hook: there the owner passes them on, one packet for each
 * listener and frame, and they go to the kernel at once, before the driver
 * flushes everything else. Nothing of a voice frame is ever kept: what the
 * kernel does not take is dropped and counted.
 *
 * On the loop thread an owner needs only the hook and tp_driver_voice_fan. */

/* Call fn after every receive round that brought datagrams, when they have
 * all been processed and before anything is sent. now is the round's time,
 * for tp_driver_voice_fan. NULL: none. 0, or -1 (no memory). */
typedef void (*tp_round_fn)(void *ud, tp_driver *d, uint64_t now);
int tp_driver_on_round(tp_driver *d, tp_round_fn fn, void *ud);
/* In the hook: 0 if the read before it emptied the sockets, 1 if there may be
 * more in them. */
int tp_driver_rx_more(const tp_driver *d);
/* Loop thread: one frame to the listeners to[0..n), connections of this
 * driver's endpoint; body = the listener's head, then the shared tail
 * (tp_voice_add). In the hook packets leave in full batches, the rest when it
 * returns, so several frames share batches; elsewhere all leave before this
 * returns. */
void tp_driver_voice_fan(tp_driver *d, uint64_t now, uint8_t type, const tp_voice_to *to, size_t n,
                         const void *tail, size_t tail_len);
/* Loop thread: one frame on one connection, at once (a client whose
 * microphone has given it). 1: built, 0: dropped by the connection (counted
 * there). */
int tp_driver_voice(tp_driver *d, tp_conn *c, uint8_t type, const void *body, size_t len);

/* What tp_driver_voice_fan runs on, for splitting a large fan-out over
 * fork-join tasks (AGENTS.md has the rules for those). What a task may
 * touch:
 *
 *  - Every connection is in exactly one task: split by listener, not by
 *    frame. A listener who hears three talkers is in one task that builds
 *    all three packets.
 *  - A task touches its own connections, only through tp_voice_tx_fan. That
 *    reads the connection's keys, addresses and received ranges and writes
 *    its next packet number, budget, owed ACK, path allowance, notes on
 *    voice packets under way and counters. It does not touch the endpoint
 *    (clock, statistics, timers, ready list, tables), raises no event and
 *    allocates nothing.
 *  - A task touches its own tp_voice_tx: packets, jobs and counters. The
 *    socket is only read (udp_send_many), and sending on one from several
 *    threads is safe. Not with an AF_XDP path, whose rings have one user:
 *    such a driver fans out on the loop thread.
 *  - The frames and the lists of who hears what are the owner's, and nobody
 *    changes them meanwhile. The loop thread does its own share, waits, and
 *    runs no other transport code.
 *  - After the join, on the loop thread: tp_voice_tx_done for every
 *    tp_voice_tx.
 *
 * New/free on the loop thread, once per task and not per round. i chooses
 * among the driver's sockets (tp_driver_shard_rx), so that tasks do not
 * queue for one socket's lock. */
typedef struct tp_voice_tx tp_voice_tx;
tp_voice_tx *tp_voice_tx_new(tp_driver *d, unsigned i);
void tp_voice_tx_free(tp_voice_tx *x);
void tp_voice_tx_fan(tp_voice_tx *x, uint64_t now, uint8_t type, const tp_voice_to *to, size_t n,
                     const void *tail, size_t tail_len);
void tp_voice_tx_flush(tp_voice_tx *x); /* the task's last act */
void tp_voice_tx_done(tp_voice_tx *x);  /* counters, after the join */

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

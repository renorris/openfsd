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

#include "net/loop.h"
#include "net/udp.h"
#include "net/workers.h"
#include "transport/transport.h"

typedef struct tp_driver tp_driver;

typedef struct {
    uint64_t rx_datagrams, rx_batches, tx_datagrams, tx_batches, tx_blocked;
    uint64_t rx_busy;         /* receive passes that found the loop overloaded (handshakes shed) */
    uint64_t rx_kernel_drops; /* datagrams the kernel dropped, its queue full (Linux; else 0) */
    size_t rx_queued, rx_queue_cap; /* the socket's receive queue now, in kernel bytes (Linux) */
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

/* Milliseconds until the driver needs tp_driver_service: 0..1000 (it wakes
 * at least once a second), rounded up so the loop never wakes early. */
int tp_driver_timeout_ms(const tp_driver *d);
/* Run due timers and send what is ready. */
void tp_driver_service(tp_driver *d);
/* Send what is ready (no timers). */
void tp_driver_flush(tp_driver *d);

const udp_sock *tp_driver_socket(const tp_driver *d);
void tp_driver_get_stats(const tp_driver *d, tp_driver_stats *st);

/* Address conversions (the two structs have the same fields). */
void tp_addr_from_udp(tp_addr *t, const udp_addr *u);
void tp_addr_to_udp(udp_addr *u, const tp_addr *t);

#endif

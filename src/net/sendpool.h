/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Fork-join socket writes: the calling thread hands a batch of sends to
 * helper threads, sends its share itself, and returns once every send in
 * the batch has finished. Nothing else runs on the helpers, and they touch
 * only the batch: each item's socket, the bytes it points at, and its
 * result fields.
 *
 * The caller owns everything else. While sendpool_run is in progress it must
 * not change the sockets or the memory the items point at; since it is the
 * caller's own thread that runs sendpool_run, that holds by construction.
 *
 * Each socket must appear at most once per batch, so per-socket byte order is
 * the order of the caller's batches. Sockets must be non-blocking: a full
 * socket is reported, never waited on.
 */
#ifndef OPENFSD_NET_SENDPOOL_H
#define OPENFSD_NET_SENDPOOL_H

#include <stddef.h>

#include "net/sock.h"

#define SEND_DONE 0     /* every byte was taken */
#define SEND_FULL 1     /* the socket took `sent` bytes (maybe 0) and no more */
#define SEND_ERROR (-1) /* the connection failed; `sent` bytes went before it */

typedef struct {
    sock_t sock;
    const char *p;
    size_t len;
    void *ud;    /* the caller's; not touched */
    size_t sent; /* out */
    int status;  /* out: SEND_DONE, SEND_FULL or SEND_ERROR */
} send_item;

typedef struct sendpool sendpool;

/* A pool of at most max helpers. Starts none: they come and go with the load
 * (net/fjpool.h). 0 is valid: every batch is then sent on the calling thread.
 * NULL: out of memory. */
sendpool *sendpool_start(unsigned max);
/* As fj_tick, fj_rest and fj_fill. p may be NULL. */
void sendpool_tick(sendpool *p, long long now_ms, unsigned busy_pct);
void sendpool_rest(sendpool *p);
void sendpool_fill(sendpool *p);
/* Batches with fewer items than this are sent on the calling thread alone
 * (waking helpers costs more than a few sends). Default 64. */
void sendpool_set_min_batch(sendpool *p, size_t min_items);
/* Helper threads now, and at most. */
unsigned sendpool_helpers(const sendpool *p);
unsigned sendpool_max(const sendpool *p);
/* Send every item and fill in its result. p may be NULL (no helpers). */
void sendpool_run(sendpool *p, send_item *items, size_t n);
/* Join the helpers and free. Not while sendpool_run is in progress. */
void sendpool_stop(sendpool *p);

/* Totals since start, for benchmarks: batches shared with helpers and items
 * the helpers sent. */
void sendpool_stats(sendpool *p, unsigned long long *shared_batches, unsigned long long *helper_items);

#endif

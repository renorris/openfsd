/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "net/sendpool.h"

#include <stdlib.h>

#include "net/fjpool.h"

#define DEFAULT_MIN_BATCH 64u

/* Socket writes on the generic fork-join pool (net/fjpool.h): the batch is
 * the task range, each task one item. */
struct sendpool {
    fjpool *fj;
    size_t min_batch;
};

static void send_one(send_item *it)
{
    it->sent = 0;
    it->status = SEND_DONE;
    while (it->sent < it->len) {
        size_t left = it->len - it->sent;
        long w = sock_send(it->sock, it->p + it->sent, left);
        if (w == -1) {
            it->status = SEND_FULL;
            return;
        }
        if (w < 0) {
            it->status = SEND_ERROR;
            return;
        }
        it->sent += (size_t)w;
        if ((size_t)w < left) {
            /* A partial write: the socket buffer is full. Asking again
             * would only cost a system call to hear "would block". */
            it->status = SEND_FULL;
            return;
        }
    }
}

static void send_range(void *ctx, size_t a, size_t b, unsigned worker)
{
    send_item *items = ctx;
    size_t i;
    (void)worker;
    for (i = a; i < b; i++)
        send_one(&items[i]);
}

sendpool *sendpool_start(unsigned max)
{
    sendpool *p = calloc(1, sizeof *p);
    if (p == NULL)
        return NULL;
    p->fj = fj_start(max);
    if (p->fj == NULL) {
        free(p);
        return NULL;
    }
    p->min_batch = DEFAULT_MIN_BATCH;
    return p;
}

void sendpool_set_min_batch(sendpool *p, size_t min_items)
{
    if (p)
        p->min_batch = min_items ? min_items : 1u;
}

unsigned sendpool_helpers(const sendpool *p) { return p ? fj_helpers(p->fj) : 0u; }
unsigned sendpool_max(const sendpool *p) { return p ? fj_max(p->fj) : 0u; }

void sendpool_tick(sendpool *p, long long now_ms, unsigned busy_pct)
{
    if (p)
        fj_tick(p->fj, now_ms, busy_pct);
}

void sendpool_rest(sendpool *p)
{
    if (p)
        fj_rest(p->fj);
}

void sendpool_fill(sendpool *p)
{
    if (p)
        fj_fill(p->fj);
}

void sendpool_run(sendpool *p, send_item *items, size_t n)
{
    if (p == NULL || n < p->min_batch || n < 2) {
        send_range(items, 0, n, 0);
        return;
    }
    /* At least 4 sockets per chunk, else about four chunks per thread. */
    fj_run(p->fj, send_range, items, n, 4);
}

void sendpool_stats(sendpool *p, unsigned long long *shared_batches, unsigned long long *helper_items)
{
    if (p == NULL) {
        *shared_batches = *helper_items = 0;
        return;
    }
    fj_stats(p->fj, shared_batches, helper_items);
}

void sendpool_stop(sendpool *p)
{
    if (p == NULL)
        return;
    fj_stop(p->fj);
    free(p);
}

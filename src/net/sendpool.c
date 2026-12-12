#include "net/sendpool.h"

#include <stdlib.h>

#include "core/log.h"
#include "core/thread.h"

#define MAX_HELPERS 63u
#define DEFAULT_MIN_BATCH 64u

/* Helpers sleep on `go` between batches. sendpool_run publishes a batch
 * under the mutex, wakes as many helpers as there are chunks to share, and
 * hands out chunks (contiguous runs of items) to whoever asks, itself
 * included. A helper that wakes after the last chunk is gone takes nothing
 * and goes back to sleep, so the caller waits only for helpers that are
 * actually sending (`busy`), never for one that is slow to wake. */
struct sendpool {
    mutex_t mu;
    cond_t go;   /* a batch was published, or stop */
    cond_t idle; /* busy reached 0 */
    send_item *items;
    size_t n, next, chunk;
    unsigned long gen; /* batches published */
    unsigned busy;     /* helpers holding a chunk */
    int stop;
    size_t min_batch;
    unsigned long long shared, helper_items;
    unsigned nthreads;
    thread_t threads[MAX_HELPERS];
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

/* Claim the next chunk; called with the mutex held. 0 when none is left. */
static int claim(sendpool *p, size_t *a, size_t *b)
{
    if (p->next >= p->n)
        return 0;
    *a = p->next;
    *b = p->n - p->next < p->chunk ? p->n : p->next + p->chunk;
    p->next = *b;
    return 1;
}

static void helper_main(void *arg)
{
    sendpool *p = arg;
    unsigned long seen = 0;
    mutex_lock(&p->mu);
    for (;;) {
        size_t a, b, i, done = 0;
        while (p->gen == seen && !p->stop)
            cond_wait(&p->go, &p->mu);
        if (p->stop)
            break;
        seen = p->gen;
        if (!claim(p, &a, &b))
            continue; /* woke too late: the batch is already handed out */
        p->busy++;
        do {
            send_item *items = p->items;
            mutex_unlock(&p->mu);
            for (i = a; i < b; i++)
                send_one(&items[i]);
            done += b - a;
            mutex_lock(&p->mu);
        } while (claim(p, &a, &b));
        p->helper_items += done;
        if (--p->busy == 0)
            cond_signal(&p->idle);
    }
    mutex_unlock(&p->mu);
}

sendpool *sendpool_start(unsigned helpers)
{
    sendpool *p = calloc(1, sizeof *p);
    unsigned i;
    if (p == NULL)
        return NULL;
    if (helpers > MAX_HELPERS)
        helpers = MAX_HELPERS;
    mutex_init(&p->mu);
    cond_init(&p->go);
    cond_init(&p->idle);
    p->min_batch = DEFAULT_MIN_BATCH;
    for (i = 0; i < helpers; i++) {
        if (thread_start(&p->threads[i], helper_main, p) != 0) {
            log_warn("sendpool: started %u of %u write threads", i, helpers);
            break;
        }
        p->nthreads++;
    }
    return p;
}

void sendpool_set_min_batch(sendpool *p, size_t min_items)
{
    if (p)
        p->min_batch = min_items ? min_items : 1u;
}

unsigned sendpool_helpers(const sendpool *p) { return p ? p->nthreads : 0u; }

void sendpool_run(sendpool *p, send_item *items, size_t n)
{
    size_t a, b, i, chunks, wake;
    if (p == NULL || p->nthreads == 0 || n < p->min_batch || n < 2) {
        for (i = 0; i < n; i++)
            send_one(&items[i]);
        return;
    }
    mutex_lock(&p->mu);
    p->items = items;
    p->n = n;
    p->next = 0;
    /* About four chunks per thread: small enough to even out sockets that
     * cost more than others, large enough that claiming is rare. */
    p->chunk = n / ((size_t)(p->nthreads + 1u) * 4u);
    if (p->chunk < 4)
        p->chunk = 4;
    p->gen++;
    p->shared++;
    chunks = (n + p->chunk - 1) / p->chunk;
    wake = chunks - 1 < p->nthreads ? chunks - 1 : p->nthreads;
    if (wake == p->nthreads) {
        cond_broadcast(&p->go);
    } else {
        for (i = 0; i < wake; i++)
            cond_signal(&p->go);
    }
    while (claim(p, &a, &b)) {
        mutex_unlock(&p->mu);
        for (i = a; i < b; i++)
            send_one(&items[i]);
        mutex_lock(&p->mu);
    }
    while (p->busy > 0)
        cond_wait(&p->idle, &p->mu);
    /* Nothing is left to claim and no helper holds a chunk: the batch is
     * the caller's again. */
    p->items = NULL;
    p->n = p->next = 0;
    mutex_unlock(&p->mu);
}

void sendpool_stats(sendpool *p, unsigned long long *shared_batches, unsigned long long *helper_items)
{
    if (p == NULL) {
        *shared_batches = *helper_items = 0;
        return;
    }
    mutex_lock(&p->mu);
    *shared_batches = p->shared;
    *helper_items = p->helper_items;
    mutex_unlock(&p->mu);
}

void sendpool_stop(sendpool *p)
{
    unsigned i;
    if (p == NULL)
        return;
    mutex_lock(&p->mu);
    p->stop = 1;
    cond_broadcast(&p->go);
    mutex_unlock(&p->mu);
    for (i = 0; i < p->nthreads; i++)
        thread_join(p->threads[i]);
    cond_destroy(&p->idle);
    cond_destroy(&p->go);
    mutex_destroy(&p->mu);
    free(p);
}

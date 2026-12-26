/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "net/fjpool.h"

#include <stdlib.h>

#include "core/log.h"
#include "core/thread.h"
#include "text/common.h"

/* Helpers sleep on `go` between runs. fj_run publishes a run under the
 * mutex, wakes as many helpers as there are chunks to share, and hands out
 * chunks (contiguous task ranges) to whoever asks, itself included. A helper
 * that wakes after the last chunk is gone takes nothing and goes back to
 * sleep, so the caller waits only for helpers that hold a chunk (`busy`),
 * never for one that is slow to wake. */
typedef struct {
    struct fjpool *p;
    unsigned index; /* worker index, 1.. */
} helper_arg;

struct fjpool {
    mutex_t mu;
    cond_t go;   /* a run was published, or stop */
    cond_t idle; /* busy reached 0 */
    fj_fn fn;
    void *ctx;
    size_t n, next, chunk;
    unsigned long gen; /* runs published */
    unsigned busy;     /* helpers holding a chunk */
    int stop;
    unsigned long long shared, helper_tasks;
    unsigned nthreads;
    thread_t threads[FJ_MAX_HELPERS];
    helper_arg args[FJ_MAX_HELPERS];
};

/* Claim the next chunk; called with the mutex held. 0 when none is left. */
static int claim(fjpool *p, size_t *a, size_t *b)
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
    helper_arg *h = arg;
    fjpool *p = h->p;
    unsigned long seen = 0;
    mutex_lock(&p->mu);
    for (;;) {
        size_t a, b, done = 0;
        while (p->gen == seen && !p->stop)
            cond_wait(&p->go, &p->mu);
        if (p->stop)
            break;
        seen = p->gen;
        if (!claim(p, &a, &b))
            continue; /* woke too late: the run is already handed out */
        p->busy++;
        do {
            fj_fn fn = p->fn;
            void *ctx = p->ctx;
            mutex_unlock(&p->mu);
            fn(ctx, a, b, h->index);
            done += b - a;
            mutex_lock(&p->mu);
        } while (claim(p, &a, &b));
        p->helper_tasks += done;
        if (--p->busy == 0)
            cond_signal(&p->idle);
    }
    mutex_unlock(&p->mu);
}

fjpool *fj_start(unsigned helpers)
{
    fjpool *p = calloc(1, sizeof *p);
    unsigned i;
    if (p == NULL)
        return NULL;
    if (helpers > FJ_MAX_HELPERS)
        helpers = FJ_MAX_HELPERS;
    mutex_init(&p->mu);
    cond_init(&p->go);
    cond_init(&p->idle);
    for (i = 0; i < helpers; i++) {
        p->args[i].p = p;
        p->args[i].index = i + 1u;
        if (thread_start(&p->threads[i], helper_main, &p->args[i]) != 0) {
            log_warn(TE(common_threads_log_fjpool_fewer), i, helpers);
            break;
        }
        p->nthreads++;
    }
    return p;
}

unsigned fj_helpers(const fjpool *p) { return p ? p->nthreads : 0u; }

unsigned fj_auto_helpers(unsigned cap)
{
    unsigned cpus = thread_cpu_count();
    unsigned n = cpus > 1u ? cpus - 1u : 0u;
    return n > cap ? cap : n;
}

void fj_run(fjpool *p, fj_fn fn, void *ctx, size_t n, size_t min_chunk)
{
    size_t a, b, i, chunks, wake;
    if (n == 0)
        return;
    if (min_chunk == 0)
        min_chunk = 1;
    if (p == NULL || p->nthreads == 0 || n <= min_chunk) {
        fn(ctx, 0, n, 0);
        return;
    }
    mutex_lock(&p->mu);
    p->fn = fn;
    p->ctx = ctx;
    p->n = n;
    p->next = 0;
    /* About four chunks per thread: small enough to even out tasks that
     * cost more than others, large enough that claiming is rare. */
    p->chunk = n / ((size_t)(p->nthreads + 1u) * 4u);
    if (p->chunk < min_chunk)
        p->chunk = min_chunk;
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
        fn(ctx, a, b, 0);
        mutex_lock(&p->mu);
    }
    while (p->busy > 0)
        cond_wait(&p->idle, &p->mu);
    /* Nothing is left to claim and no helper holds a chunk: everything the
     * tasks touched is the caller's again. */
    p->fn = NULL;
    p->ctx = NULL;
    p->n = p->next = 0;
    mutex_unlock(&p->mu);
}

void fj_stats(fjpool *p, unsigned long long *shared_runs, unsigned long long *helper_tasks)
{
    if (p == NULL) {
        *shared_runs = *helper_tasks = 0;
        return;
    }
    mutex_lock(&p->mu);
    *shared_runs = p->shared;
    *helper_tasks = p->helper_tasks;
    mutex_unlock(&p->mu);
}

void fj_stop(fjpool *p)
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

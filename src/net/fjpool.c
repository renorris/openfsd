/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "net/fjpool.h"

#include <stdlib.h>

#include "net/loop.h" /* before core/thread.h: winsock2.h wants to come before windows.h */

#include "core/log.h"
#include "core/thread.h"
#include "text/common.h"

/* Helpers sleep on `go` between runs. fj_run publishes a run under the
 * mutex, wakes as many helpers as there are chunks to share, and hands out
 * chunks (contiguous task ranges) to whoever asks, itself included. A helper
 * that wakes after the last chunk is gone takes nothing and goes back to
 * sleep, so the caller waits only for helpers that hold a chunk (`busy`),
 * never for one that is slow to wake.
 *
 * The caller's thread alone adds and ends helpers, between runs, so nthreads
 * is the same all through a run. The last one goes first: the indices stay
 * without a gap. */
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
    unsigned long long shared, helper_tasks;
    unsigned nthreads; /* helpers with a higher index leave (under mu) */
    /* the caller's thread only: */
    unsigned max;
    int began;                    /* the times below are set */
    long long look_ms, calm_ms;   /* the last look; when it was not calm last */
    long long retry_ms;
    unsigned long long alone_us;  /* since that look: work that one more helper could have shared */
    unsigned long long look_shared;
    int told_more, told_failed;   /* logged */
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
    unsigned long seen;
    mutex_lock(&p->mu);
    seen = p->gen;
    for (;;) {
        size_t a, b, done = 0;
        while (p->gen == seen && h->index <= p->nthreads)
            cond_wait(&p->go, &p->mu);
        if (h->index > p->nthreads)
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

fjpool *fj_start(unsigned max)
{
    fjpool *p = calloc(1, sizeof *p);
    if (p == NULL)
        return NULL;
    p->max = max > FJ_MAX_HELPERS ? FJ_MAX_HELPERS : max;
    mutex_init(&p->mu);
    cond_init(&p->go);
    cond_init(&p->idle);
    return p;
}

static int add_helper(fjpool *p)
{
    unsigned i = p->nthreads;
    p->args[i].p = p;
    p->args[i].index = i + 1u;
    mutex_lock(&p->mu); /* it looks at nthreads first */
    if (thread_start(&p->threads[i], helper_main, &p->args[i]) != 0) {
        mutex_unlock(&p->mu);
        return -1;
    }
    p->nthreads++;
    mutex_unlock(&p->mu);
    return 0;
}

/* Those beyond `keep` leave. Waits no longer than they need to wake up. */
static void end_helpers(fjpool *p, unsigned keep)
{
    unsigned i, had = p->nthreads;
    if (had <= keep)
        return;
    mutex_lock(&p->mu);
    p->nthreads = keep;
    cond_broadcast(&p->go);
    mutex_unlock(&p->mu);
    for (i = keep; i < had; i++)
        thread_join(p->threads[i]);
}

void fj_tick(fjpool *p, long long now_ms, unsigned busy_pct)
{
    unsigned long long alone;
    long long dt;
    if (p == NULL || p->max == 0)
        return;
    if (!p->began) {
        p->began = 1;
        p->look_ms = p->calm_ms = p->retry_ms = now_ms;
        p->alone_us = 0;
    }
    dt = now_ms - p->look_ms;
    if (dt < FJ_LOOK_MS)
        return;
    alone = p->alone_us;
    p->alone_us = 0;
    p->look_ms = now_ms;
    if (busy_pct >= FJ_CALM_PCT && p->shared != p->look_shared)
        p->calm_ms = now_ms;
    p->look_shared = p->shared;
    if (busy_pct >= FJ_BUSY_PCT && alone * 100u >= (unsigned long long)dt * 1000u * FJ_SHARE_PCT &&
        p->nthreads < p->max && now_ms >= p->retry_ms) {
        p->calm_ms = now_ms;
        if (add_helper(p) != 0) {
            p->retry_ms = now_ms + FJ_RETRY_MS;
            if (!p->told_failed)
                log_warn(TE(common_threads_log_fjpool_fewer), p->nthreads, p->nthreads + 1u);
            p->told_failed = 1;
        } else {
            p->told_failed = 0;
            if (!p->told_more)
                log_info(TE(common_threads_log_more_helpers), p->max);
            p->told_more = 1;
        }
    } else if (p->nthreads > 0 && now_ms - p->calm_ms >= FJ_QUIET_MS) {
        end_helpers(p, p->nthreads - 1u);
        p->calm_ms = now_ms - FJ_QUIET_MS + FJ_NEXT_MS;
    }
}

void fj_rest(fjpool *p)
{
    if (p != NULL)
        end_helpers(p, 0);
}

void fj_fill(fjpool *p)
{
    while (p != NULL && p->nthreads < p->max && add_helper(p) == 0)
        ;
}

void fj_alone(fjpool *p, unsigned long long us)
{
    if (p != NULL)
        p->alone_us += us;
}

unsigned fj_helpers(const fjpool *p) { return p ? p->nthreads : 0u; }
unsigned fj_max(const fjpool *p) { return p ? p->max : 0u; }

unsigned fj_auto_helpers(unsigned cap)
{
    unsigned cpus = thread_cpu_count();
    unsigned n = cpus > 1u ? cpus - 1u : 0u;
    return n > cap ? cap : n;
}

void fj_run(fjpool *p, fj_fn fn, void *ctx, size_t n, size_t min_chunk)
{
    size_t a, b, i, chunks, wake;
    long long t0 = 0;
    int more; /* one more helper would have had something to do */
    if (n == 0)
        return;
    if (min_chunk == 0)
        min_chunk = 1;
    if (p == NULL || p->max == 0 || n <= min_chunk) {
        fn(ctx, 0, n, 0);
        return;
    }
    more = p->nthreads < p->max && (n - 1u) / min_chunk > p->nthreads;
    if (more)
        t0 = loop_now_us();
    if (p->nthreads == 0) {
        fn(ctx, 0, n, 0);
        if (more)
            p->alone_us += (unsigned long long)(loop_now_us() - t0);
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
    if (more)
        p->alone_us += (unsigned long long)(loop_now_us() - t0);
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
    if (p == NULL)
        return;
    end_helpers(p, 0);
    cond_destroy(&p->idle);
    cond_destroy(&p->go);
    mutex_destroy(&p->mu);
    free(p);
}

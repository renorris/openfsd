/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "net/workers.h"

#include <stdlib.h>

#include "core/log.h"
#include "core/thread.h"
#include "text/common.h"

#define MAX_WORKERS 64u

struct workers {
    loop *l;
    sock_t wake[2]; /* [0] read end (loop), [1] write end (workers) */
    mutex_t mu;
    cond_t cv;
    job *todo_head, *todo_tail;
    job *done_head, *done_tail;
    int stopping;
    unsigned queued, running;
    unsigned long long submitted, completed;
    unsigned nthreads;
    thread_t threads[MAX_WORKERS];
};

static void push(job **head, job **tail, job *j)
{
    j->next = NULL;
    if (*tail)
        (*tail)->next = j;
    else
        *head = j;
    *tail = j;
}

static void worker_main(void *arg)
{
    workers *w = arg;
    for (;;) {
        job *j;
        int was_empty;
        mutex_lock(&w->mu);
        while (w->todo_head == NULL && !w->stopping)
            cond_wait(&w->cv, &w->mu);
        j = w->todo_head;
        if (j == NULL) { /* stopping and drained */
            mutex_unlock(&w->mu);
            return;
        }
        w->todo_head = j->next;
        if (w->todo_head == NULL)
            w->todo_tail = NULL;
        w->queued--;
        w->running++;
        mutex_unlock(&w->mu);

        j->run(j);

        mutex_lock(&w->mu);
        w->running--;
        w->completed++;
        was_empty = w->done_head == NULL;
        push(&w->done_head, &w->done_tail, j);
        mutex_unlock(&w->mu);
        if (was_empty) {
            char b = 1;
            (void)sock_send(w->wake[1], &b, 1); /* full pipe is fine: a wake is pending */
        }
    }
}

static void deliver(workers *w)
{
    job *j;
    mutex_lock(&w->mu);
    j = w->done_head;
    w->done_head = w->done_tail = NULL;
    mutex_unlock(&w->mu);
    while (j) {
        job *next = j->next;
        j->done(j);
        j = next;
    }
}

static void on_wake(loop *l, sock_t s, unsigned events, void *ud)
{
    char drain[64];
    (void)l;
    (void)events;
    while (sock_recv(s, drain, sizeof drain) > 0)
        ;
    deliver(ud);
}

workers *workers_start(loop *l, unsigned n)
{
    workers *w = calloc(1, sizeof *w);
    unsigned i;
    if (w == NULL)
        return NULL;
    if (n == 0)
        n = 1;
    if (n > MAX_WORKERS)
        n = MAX_WORKERS;
    w->l = l;
    if (sock_pair(w->wake) != 0) {
        free(w);
        return NULL;
    }
    mutex_init(&w->mu);
    cond_init(&w->cv);
    for (i = 0; i < n; i++) {
        if (thread_start(&w->threads[i], worker_main, w) != 0) {
            log_error(TE(common_threads_log_worker_not_started), i);
            break;
        }
        w->nthreads++;
    }
    if (w->nthreads == 0 || loop_add(l, w->wake[0], LOOP_READ, on_wake, w) != 0) {
        workers_stop(w);
        return NULL;
    }
    return w;
}

void workers_submit(workers *w, job *j)
{
    mutex_lock(&w->mu);
    if (w->stopping) {
        /* The threads are leaving (or gone): a queued job would never run
         * and its owner would wait forever. Run it here instead. */
        mutex_unlock(&w->mu);
        j->run(j);
        j->done(j);
        return;
    }
    push(&w->todo_head, &w->todo_tail, j);
    w->queued++;
    w->submitted++;
    cond_signal(&w->cv); /* one job, one thread (stop still broadcasts) */
    mutex_unlock(&w->mu);
}

void workers_get_stats(workers *w, workers_stats *out)
{
    mutex_lock(&w->mu);
    out->threads = w->nthreads;
    out->queued = w->queued;
    out->running = w->running;
    out->submitted = w->submitted;
    out->completed = w->completed;
    mutex_unlock(&w->mu);
}

void workers_stop(workers *w)
{
    unsigned i;
    if (w == NULL)
        return;
    mutex_lock(&w->mu);
    w->stopping = 1;
    cond_broadcast(&w->cv);
    mutex_unlock(&w->mu);
    for (i = 0; i < w->nthreads; i++)
        thread_join(w->threads[i]);
    deliver(w);
    loop_remove(w->l, w->wake[0]);
    sock_close(w->wake[0]);
    sock_close(w->wake[1]);
    cond_destroy(&w->cv);
    mutex_destroy(&w->mu);
    free(w);
}

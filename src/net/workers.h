/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Worker pool for blocking jobs (bcrypt, slow DB writes; app/metar.c has one
 * of its own for curl).
 *
 * job->run executes on a worker thread and must touch only the job's own
 * memory. job->done then runs on the loop thread, from the loop callback the
 * pool registers, where it may touch server state and free the job.
 */
#ifndef OPENFSD_NET_WORKERS_H
#define OPENFSD_NET_WORKERS_H

#include "net/loop.h"

typedef struct job job;
struct job {
    void (*run)(job *j);   /* worker thread */
    void (*done)(job *j);  /* loop thread */
    job *next;             /* internal */
};

typedef struct workers workers;

/* Start n threads and register the completion socket with the loop. */
workers *workers_start(loop *l, unsigned n);
/* Queue a job. Thread-safe, but normally called from the loop thread. Once
 * workers_stop has begun (e.g. from a done() it delivers), the job runs
 * synchronously in the caller instead. */
void workers_submit(workers *w, job *j);
typedef struct {
    unsigned threads;
    unsigned queued;               /* submitted, not yet started */
    unsigned running;              /* on a thread now */
    unsigned long long submitted;  /* since start */
    unsigned long long completed;  /* run() finished */
} workers_stats;

/* A consistent snapshot of the counters (takes the pool's lock briefly). */
void workers_get_stats(workers *w, workers_stats *out);
/* Stop threads after the queue drains; completed-but-undelivered jobs get
 * their done() run here. Unregisters from the loop. */
void workers_stop(workers *w);

#endif

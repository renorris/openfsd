/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Worker pool for blocking jobs (bcrypt, slow DB writes; app/metar.c has one
 * of its own for curl, and v2srv one for handshakes).
 *
 * job->run executes on a worker thread and must touch only the job's own
 * memory. job->done then runs on the loop thread, from the loop callback the
 * pool registers, where it may touch server state and free the job.
 *
 * Threads come and go with the work, at most `max` of them. The first job
 * starts the first. Another one starts when all are busy and a job has waited
 * for WORKERS_GROW_MS, so one slow fsync holds nothing up for longer; then
 * the next only after as much time again. A thread leaves when for
 * WORKERS_QUIET_MS the work could have done without it. A thread without work
 * sleeps until it is called: the loop says when one starts or goes, by
 * workers_wait_ms and workers_tick, and tells the time.
 */
#ifndef OPENFSD_NET_WORKERS_H
#define OPENFSD_NET_WORKERS_H

#include "net/loop.h"

typedef struct job job;
struct job {
    void (*run)(job *j);   /* worker thread */
    void (*done)(job *j);  /* loop thread */
    /* Work for the CPU and not a wait (password checks): more threads would
     * take the CPU from others. All such jobs together have one thread, and
     * one more for each WORKERS_CHECKS_MS in which some waited without a
     * break, up to the CPUs there are, always less than max; one less again for
     * each WORKERS_CALM_MS in which none waited. They start after all other
     * jobs that wait, but when none of them runs, the oldest waits no longer
     * than WORKERS_DUE_MS for that. Set before workers_submit; 0 otherwise. */
    int no_grow;
    job *next;             /* internal */
    long long seen_ms;     /* internal */
};

#define WORKERS_MAX 64u
#define WORKERS_GROW_MS 20
#define WORKERS_QUIET_MS 60000
#define WORKERS_CHECKS_MS 500
#define WORKERS_CALM_MS 2000
#define WORKERS_DUE_MS 100
#define WORKERS_RETRY_MS 1000 /* the system gave no thread: ask again after this */

typedef struct workers workers;

/* A pool of at most max threads (1..WORKERS_MAX). Starts none, and registers
 * the completion socket with the loop. */
workers *workers_start(loop *l, unsigned max);
/* As on a machine with so many CPUs (for tests). */
workers *workers_start_on(loop *l, unsigned max, unsigned cpus);
/* Queue a job. Thread-safe, but normally called from the loop thread. Once
 * workers_stop has begun (e.g. from a done() it delivers), the job runs
 * synchronously in the caller instead. If the system gives no thread at all,
 * run() is in the caller too, and done() comes from the loop as always. */
void workers_submit(workers *w, job *j);
/* The same for a job that may take seconds, as a download does: it never runs
 * in the caller. -1, and the job is still the caller's, when there is no
 * thread for it or the pool is stopping. */
int workers_try_submit(workers *w, job *j);
/* Loop thread. How long the loop may wait before workers_tick has something
 * to do: at most max_ms (< 0: no limit). Ask right before waiting, after the
 * last job was submitted. A pool without jobs and threads needs nothing. */
int workers_wait_ms(workers *w, long long now_ms, int max_ms);
/* Loop thread, every pass: starts a thread if one is missing, tells one to go
 * that is not needed. Never waits for a thread. */
void workers_tick(workers *w, long long now_ms);
/* Loop thread: all threads without work leave now (the server is empty). One
 * that works goes with the next call after its job. */
void workers_rest(workers *w);
typedef struct {
    unsigned threads;              /* now */
    unsigned max;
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

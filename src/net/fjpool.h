/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Fork-join pool: the calling thread splits a range of tasks into chunks,
 * shares them with helper threads, runs chunks itself, and returns only once
 * every task has finished. Nothing else ever runs on the helpers.
 *
 * This is the one sanctioned way to use more than the loop thread for loop
 * work (see AGENTS.md): the caller hands out disjoint work, the helpers
 * touch only what the task function gives them, and the caller does not
 * touch that state again until fj_run returns. The pool knows nothing about
 * what the tasks do; the rules about what they may touch belong to each
 * caller (net/sendpool.c: socket writes; v2srv: snapshot build and send;
 * transport/driver.c: reads from a group of sockets).
 *
 * Each running thread has a worker index: 0 for the caller, 1..helpers for
 * the helpers, so a task function can use per-worker scratch memory without
 * locks.
 *
 * Helpers come and go with the load, one at a time and never during a run: a
 * pool starts with none, and the caller does all of it. fj_tick adds one when
 * the loop's thread is busy for FJ_BUSY_PCT of its time and a good part of
 * that is work which one more could take from it; what that changed is
 * measured before the next. After FJ_QUIET_MS in which they were not needed
 * the last one goes, and then, while it stays quiet, one every FJ_NEXT_MS.
 * What a run gives does not depend on how many there are.
 */
#ifndef OPENFSD_NET_FJPOOL_H
#define OPENFSD_NET_FJPOOL_H

#include <stddef.h>

#define FJ_MAX_HELPERS 63u

typedef struct fjpool fjpool;

/* Run tasks [begin, end) on worker `worker` (0 = the calling thread). */
typedef void (*fj_fn)(void *ctx, size_t begin, size_t end, unsigned worker);

#define FJ_LOOK_MS 300      /* longer than what loop_busy_pct is about */
#define FJ_BUSY_PCT 60u
#define FJ_SHARE_PCT 10u    /* of the time in runs that one more helper could share */
#define FJ_CALM_PCT 25u     /* below it: calm. One helper less makes at most twice of it: far from FJ_BUSY_PCT */
#define FJ_QUIET_MS 60000
#define FJ_NEXT_MS 5000
#define FJ_RETRY_MS 10000   /* the system gave no thread: ask again after this */

/* A pool of at most max helpers (up to FJ_MAX_HELPERS). Starts none. 0 is
 * valid: every run is then done by the caller alone. NULL: out of memory. */
fjpool *fj_start(unsigned max);
/* Every pass of the loop, between runs: adds or ends a helper if it is time.
 * busy_pct: loop_busy_pct. p may be NULL, here and below. */
void fj_tick(fjpool *p, long long now_ms, unsigned busy_pct);
/* Between runs: all helpers leave now (the server is empty). */
void fj_rest(fjpool *p);
/* All helpers there may be, at once: for tests and benchmarks. */
void fj_fill(fjpool *p);
/* Between runs: the caller has worked for so long at what it would have
 * shared, had there been more helpers. fj_run counts its own runs. */
void fj_alone(fjpool *p, unsigned long long us);
/* Helper threads now (workers are helpers + 1), and at most. */
unsigned fj_helpers(const fjpool *p);
unsigned fj_max(const fjpool *p);
/* The most helpers for "one per processor beyond the first, at most cap". */
unsigned fj_auto_helpers(unsigned cap);
/* Run fn over [0, n) in chunks of at least min_chunk tasks (about four
 * chunks per thread otherwise) and wait for all of them. With p NULL, no
 * helpers, or n <= min_chunk, the caller runs everything as worker 0. Not
 * reentrant: fn must not call fj_run on the same pool. */
void fj_run(fjpool *p, fj_fn fn, void *ctx, size_t n, size_t min_chunk);
/* Join the helpers and free. Not while fj_run is in progress. */
void fj_stop(fjpool *p);
/* Runs shared with helpers, and tasks the helpers ran, since start. */
void fj_stats(fjpool *p, unsigned long long *shared_runs, unsigned long long *helper_tasks);

#endif

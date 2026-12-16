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
 */
#ifndef OPENFSD_NET_FJPOOL_H
#define OPENFSD_NET_FJPOOL_H

#include <stddef.h>

#define FJ_MAX_HELPERS 63u

typedef struct fjpool fjpool;

/* Run tasks [begin, end) on worker `worker` (0 = the calling thread). */
typedef void (*fj_fn)(void *ctx, size_t begin, size_t end, unsigned worker);

/* Start `helpers` threads (at most FJ_MAX_HELPERS). 0 is valid: every run is
 * then done by the caller alone. NULL only if memory or threads ran out. */
fjpool *fj_start(unsigned helpers);
/* Helper threads running (workers are helpers + 1). p may be NULL (0). */
unsigned fj_helpers(const fjpool *p);
/* Helpers to start for "one per processor beyond the first, at most cap". */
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

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A bounded front door to the worker pool for one kind of costly job: the
 * password checks of every login, FSD and v2 alike (docs/abuse-limits.md).
 *
 * At most `limit` jobs of the gate are on the workers at once, at most
 * `queue` more wait their turn (oldest first), and the rest are refused
 * at once: a login burst cannot queue more work than the workers finish
 * within a login timeout, and it cannot crowd out the database jobs that
 * share the pool. A shed switch, flipped by the health monitor under
 * overload, refuses every new job while it is on.
 *
 * Loop thread only, like the workers' completions:
 *
 *     a->g.base.run = check_run;       // worker thread, as for workers_submit
 *     a->g.base.done = check_done;     // loop thread; a->g.ran says whether run ran
 *     a->g.owner = srv;                // for jobgate_cancel
 *     if (jobgate_submit(gate, &a->g) != 0)
 *         ... refuse the login (busy), keep a ...
 *
 * done() runs exactly once for every job the gate took: after run(), or
 * without it (ran == 0) when the job was cancelled or found stale. With
 * no workers (tests) jobs run inline in jobgate_submit.
 */
#ifndef OPENFSD_NET_GATE_H
#define OPENFSD_NET_GATE_H

#include "net/workers.h"

typedef struct jobgate jobgate;
typedef struct gate_job gate_job;

struct gate_job {
    job base;                  /* run/done as for workers_submit: the first member */
    void *owner;               /* whose job (jobgate_cancel) */
    /* Optional, loop thread: asked when the job would start; 1 = not worth
     * running any more (its session left): done() runs with ran == 0. */
    int (*stale)(gate_job *j);
    int ran;                   /* set before done(): 1 if run() ran */
    /* internal */
    jobgate *gate;
    void (*user_done)(job *j);
    gate_job *wait_next;
};

enum { JOBGATE_OK = 0, JOBGATE_FULL = -1, JOBGATE_SHED = -2, JOBGATE_STOPPED = -3 };

/* limit: jobs on the workers at once (0 = no limit); queue: jobs waiting
 * beyond them (0 = none wait: refused when all slots are taken). w may be
 * NULL (jobs run inline). NULL on allocation failure. */
jobgate *jobgate_new(workers *w, unsigned limit, unsigned queue);
/* Cancels whatever still waits (done() with ran == 0). Jobs on the
 * workers must have finished (stop the workers first). */
void jobgate_free(jobgate *g);
/* JOBGATE_OK (taken: done() will run), or why not (the caller keeps j). */
int jobgate_submit(jobgate *g, gate_job *j);
/* JOBGATE_OK if a submit now would be taken, else why not. */
int jobgate_check(const jobgate *g);
/* Cancel waiting jobs of owner: all of them, or only the stale ones. Their
 * done() runs here with ran == 0. */
void jobgate_cancel(jobgate *g, void *owner, int all);
/* Overload: refuse new jobs (JOBGATE_SHED) while on. */
void jobgate_set_shed(jobgate *g, int on);
int jobgate_shedding(const jobgate *g);
/* Shutting down: cancel the waiting jobs and refuse new ones. */
void jobgate_stop(jobgate *g);

typedef struct {
    unsigned limit, queue;       /* the configuration */
    unsigned running, waiting;   /* now */
    int shed;
    unsigned long long taken, refused_full, refused_shed, cancelled;
} jobgate_stats;
void jobgate_get_stats(const jobgate *g, jobgate_stats *out);

#endif

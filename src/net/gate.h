/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A bounded front door to the worker pool for one kind of costly job: the
 * password checks of every login, FSD and v2 alike (docs/abuse-limits.md); the
 * website has a second one for its own.
 *
 * At most `limit` checks of the gate are on the workers at once, at most
 * `queue` more wait their turn, and the rest are refused at once: a login burst
 * cannot queue more work than the workers finish within a login timeout, and it
 * cannot crowd out the database jobs that share the pool. A shed switch, flipped
 * by the health monitor under overload, refuses every new job while it is on.
 *
 * Whoever comes from a place that is known (`first`, net/pwguard.h) goes before
 * the others, but does not keep them out, because somebody who attacks may have
 * such places too:
 *   - every JOBGATE_TURNth check goes to the oldest of the others;
 *   - 1 in JOBGATE_SHARE of the places is theirs. Whoever goes first has it only
 *     until one of them wants it; the others may have more than that while
 *     nobody who goes first wants it.
 * In a full queue somebody gives way: one of those who go first, or one of the
 * others if they have more than their share. It is the newest of the address
 * that has the most waiting there, so whoever fills the queue from a few
 * addresses keeps out nobody else. Among equals it is the newest of all.
 *
 * Loop thread only, like the workers' completions:
 *
 *     a->g.base.run = login_run;       // worker thread, as for workers_submit
 *     a->g.base.done = login_done;     // loop thread; a->g.ran says whether it was run to its end
 *     a->g.owner = srv;                // for jobgate_cancel
 *     a->g.then = JOBGATE_PLAIN;       // or nothing: a check, and no more
 *     if (jobgate_submit(gate, &a->g) != 0)
 *         ... refuse the login (busy), keep a ...
 *
 * A job is run as often as it asks for. A login first looks at its account, as a
 * job like any other (JOBGATE_PLAIN, at most JOBGATE_PLAIN_MAX at once). What
 * needs no check is decided there, and does not wait for other people's checks,
 * nor for a place among them. If it needs one, run() sets `then` to
 * JOBGATE_CHECK, and is called again when it is its turn. A check uses the CPU
 * and waits for nothing: whatever takes the database goes before it, or after it
 * in one more run (JOBGATE_PLAIN again). There may be no place for the check:
 * then done() is called with ran == 0 and busy == 1.
 *
 * Whether there is a place, and how long the others wait, must not tell anything
 * about an account. So a check takes as long for one that does not exist
 * (app/pwpace.h), and nothing here may depend on what a check finds. Who goes
 * first (`first`) is known before anybody has looked.
 *
 * done() runs exactly once for every job the gate took: after the last run(), or
 * with ran == 0 when there was no place, or the job was cancelled or found stale.
 * With no workers (tests) jobs run inline in jobgate_submit.
 */
#ifndef OPENFSD_NET_GATE_H
#define OPENFSD_NET_GATE_H

#include "net/ipcount.h"
#include "net/workers.h"

typedef struct jobgate jobgate;
typedef struct gate_job gate_job;

/* A few: a slow database must not get all the workers. */
#define JOBGATE_PLAIN_MAX 4u
#define JOBGATE_TURN 4u
#define JOBGATE_SHARE 4u

enum { JOBGATE_END = 0, JOBGATE_CHECK, JOBGATE_PLAIN };

struct gate_job {
    job base;                  /* run/done as for workers_submit: the first member */
    void *owner;               /* whose job (jobgate_cancel) */
    /* Optional, loop thread: asked when the job would start; 1 = not worth
     * running any more (its session left): done() runs with ran == 0. */
    int (*stale)(gate_job *j);
    int first;                 /* set by the caller: it comes from a place that is known, and goes before
                                * the others (above) */
    uint64_t net;              /* where it comes from: jobgate_from. All that do not say count as one */
    int v6;
    int then;                  /* what the next run() is; set by run(). Before jobgate_submit: what the
                                * first is, JOBGATE_PLAIN or a check */
    int ran;                   /* set before done(): 1 if the last run() ran and its result counts */
    int busy;                  /* with ran == 0: there was no place for its check */
    /* internal */
    jobgate *gate;
    void (*user_done)(job *j);
    gate_job *next;            /* in the list it waits in */
    ipcount_who *who;          /* its address there */
    int now;                   /* what this run() is */
};

enum { JOBGATE_OK = 0, JOBGATE_FULL = -1, JOBGATE_SHED = -2, JOBGATE_STOPPED = -3 };

/* limit: checks on the workers at once (0 = no limit); queue: checks waiting
 * beyond them (0 = none wait: refused when all slots are taken). w may be
 * NULL (jobs run inline). NULL on allocation failure. */
jobgate *jobgate_new(workers *w, unsigned limit, unsigned queue);
/* Cancels whatever still waits (done() with ran == 0). Jobs on the
 * workers must have finished (stop the workers first). */
void jobgate_free(jobgate *g);
/* Before jobgate_submit: j comes from the address ip (text). */
void jobgate_from(gate_job *j, const char *ip);
/* JOBGATE_OK (taken: done() will run), or why not (the caller keeps j). */
int jobgate_submit(jobgate *g, gate_job *j);
/* JOBGATE_OK if a submit with then == JOBGATE_PLAIN would be taken now, else
 * why not. Full is as many of those waiting as there may be checks. */
int jobgate_check(const jobgate *g);
/* Cancel waiting jobs of owner: all of them, or only the stale ones. Their
 * done() runs here with ran == 0. */
void jobgate_cancel(jobgate *g, void *owner, int all);
/* Overload: refuse new jobs (JOBGATE_SHED) while on. */
void jobgate_set_shed(jobgate *g, int on);
int jobgate_shedding(const jobgate *g);
/* Shutting down: cancel the waiting jobs and refuse new ones. What is on the
 * workers is finished, but not run again. */
void jobgate_stop(jobgate *g);

typedef struct {
    unsigned limit, queue;       /* the configuration */
    unsigned running, waiting;   /* checks, now */
    int shed;
    unsigned long long taken, refused_full, refused_shed, cancelled;
} jobgate_stats;
void jobgate_get_stats(const jobgate *g, jobgate_stats *out);

#endif

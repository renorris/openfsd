/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A gate for password checks (net/gate.h) on real threads, whose first place
 * somebody else has for as long as a test wants. For tests in simulated time:
 * whatever goes on at the gate meanwhile does not depend on how fast the machine
 * is. Include it last: core/thread.h comes after the socket headers. */
#ifndef OPENFSD_TESTS_BUSY_GATE_H
#define OPENFSD_TESTS_BUSY_GATE_H

#include <stdio.h>
#include <string.h>

#include "harness.h"
#include "net/gate.h"
#include "net/loop.h"
#include "net/workers.h"
#include "core/thread.h"

typedef struct {
    gate_job first; /* must be first */
    mutex_t mu;
    cond_t cv;
    int may_end, ended;
    loop *l;
    workers *w;
    jobgate *g;
} busy_gate;

static void busy_run(job *j)
{
    busy_gate *b = (busy_gate *)j;
    mutex_lock(&b->mu);
    while (!b->may_end)
        cond_wait(&b->cv, &b->mu);
    mutex_unlock(&b->mu);
}

static void busy_done(job *j) { ((busy_gate *)j)->ended = 1; }

/* What the workers have finished, and threads for what waits. */
static void busy_pump(busy_gate *b)
{
    loop_run_once(b->l, 1);
    workers_tick(b->w, loop_now_ms());
}

/* One check at once, and `queue` that wait. The place is taken. */
static void busy_open(busy_gate *b, unsigned queue)
{
    memset(b, 0, sizeof *b);
    mutex_init(&b->mu);
    cond_init(&b->cv);
    b->l = loop_new();
    b->w = workers_start(b->l, 3);
    b->g = jobgate_new(b->w, 1, queue);
    b->first.base.run = busy_run;
    b->first.base.done = busy_done;
    T_EQ_INT(jobgate_submit(b->g, &b->first), JOBGATE_OK);
}

static void busy_end(busy_gate *b)
{
    int i;
    mutex_lock(&b->mu);
    b->may_end = 1;
    cond_broadcast(&b->cv);
    mutex_unlock(&b->mu);
    for (i = 0; i < 5000 && !b->ended; i++)
        busy_pump(b);
    T_EQ_INT(b->ended, 1);
}

/* After whoever uses the gate has stopped. */
static void busy_close(busy_gate *b)
{
    if (!b->ended)
        busy_end(b);
    jobgate_stop(b->g);
    workers_stop(b->w);
    jobgate_free(b->g);
    loop_free(b->l);
    cond_destroy(&b->cv);
    mutex_destroy(&b->mu);
}

static unsigned busy_waiting(const busy_gate *b);

/* Somebody else's check, from another address. It waits, or ends when the gate
 * is closed: it has to live until then. */
typedef struct {
    gate_job g; /* must be first */
    int ended;
} busy_other;

static inline void busy_other_run(job *j) { (void)j; }
static inline void busy_other_done(job *j) { ((busy_other *)j)->ended = 1; }

static inline int busy_put(busy_gate *b, busy_other *o, const char *ip)
{
    memset(o, 0, sizeof *o);
    o->g.base.run = busy_other_run;
    o->g.base.done = busy_other_done;
    jobgate_from(&o->g, ip);
    return jobgate_submit(b->g, &o->g);
}

/* At the gate of busy_open(b, 8) two checks wait: o[0], and after it one that a
 * test is about, both from one address. Six more from as many others, and one
 * too many: the address with the most has two, so the test's gives way. */
static inline void busy_crowd(busy_gate *b, busy_other o[8])
{
    int i;
    for (i = 1; i < 8; i++) {
        char ip[32];
        T_EQ_INT((int)busy_waiting(b), i + 1);
        snprintf(ip, sizeof ip, "198.51.100.%d", i);
        T_EQ_INT(busy_put(b, &o[i], ip), JOBGATE_OK);
    }
    T_EQ_INT(o[0].ended, 0);
    T_EQ_INT(o[7].ended, 0);
}

static unsigned busy_waiting(const busy_gate *b)
{
    jobgate_stats st;
    jobgate_get_stats(b->g, &st);
    return st.waiting;
}

#endif

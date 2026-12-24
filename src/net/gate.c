/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A bounded front door to the worker pool. See gate.h. */
#include "net/gate.h"

#include <stdlib.h>

struct jobgate {
    workers *w;
    unsigned limit, queue;
    unsigned running, waiting;
    int shed, stopped;
    gate_job *head, *tail;
    unsigned long long taken, refused_full, refused_shed, cancelled;
};

jobgate *jobgate_new(workers *w, unsigned limit, unsigned queue)
{
    jobgate *g = calloc(1, sizeof *g);
    if (g == NULL)
        return NULL;
    g->w = w;
    g->limit = limit;
    g->queue = queue;
    return g;
}

/* done() without run(). */
static void finish_unrun(jobgate *g, gate_job *j)
{
    g->cancelled++;
    j->ran = 0;
    j->user_done(&j->base); /* may free j */
}

static void start(jobgate *g, gate_job *j);

static void pump(jobgate *g)
{
    while (!g->stopped && g->head != NULL && (g->limit == 0 || g->running < g->limit)) {
        gate_job *j = g->head;
        g->head = j->wait_next;
        if (g->head == NULL)
            g->tail = NULL;
        g->waiting--;
        j->wait_next = NULL;
        if (j->stale != NULL && j->stale(j))
            finish_unrun(g, j);
        else
            start(g, j);
    }
}

static void gate_done(job *base)
{
    gate_job *j = (gate_job *)base;
    jobgate *g = j->gate;
    g->running--;
    j->ran = 1;
    j->user_done(base); /* may free j */
    pump(g);
}

static void start(jobgate *g, gate_job *j)
{
    g->running++;
    j->base.done = gate_done;
    if (g->w != NULL) {
        workers_submit(g->w, &j->base);
    } else {
        j->base.run(&j->base);
        gate_done(&j->base);
    }
}

int jobgate_check(const jobgate *g)
{
    if (g->stopped)
        return JOBGATE_STOPPED;
    if (g->shed)
        return JOBGATE_SHED;
    if (g->limit != 0 && g->running >= g->limit && g->waiting >= g->queue)
        return JOBGATE_FULL;
    return JOBGATE_OK;
}

int jobgate_submit(jobgate *g, gate_job *j)
{
    int rc = jobgate_check(g);
    if (rc == JOBGATE_SHED)
        g->refused_shed++;
    else if (rc == JOBGATE_FULL)
        g->refused_full++;
    if (rc != JOBGATE_OK)
        return rc;
    g->taken++;
    j->gate = g;
    j->user_done = j->base.done;
    j->ran = 0;
    j->wait_next = NULL;
    if ((g->limit == 0 || g->running < g->limit) && g->head == NULL) {
        start(g, j);
        return JOBGATE_OK;
    }
    if (g->tail)
        g->tail->wait_next = j;
    else
        g->head = j;
    g->tail = j;
    g->waiting++;
    return JOBGATE_OK;
}

void jobgate_cancel(jobgate *g, void *owner, int all)
{
    gate_job **pp, *done = NULL, *last = NULL;
    if (g == NULL)
        return;
    /* Unlink first, then run the done()s: they may submit again. */
    pp = &g->head;
    while (*pp) {
        gate_job *j = *pp;
        if (j->owner == owner && (all || (j->stale != NULL && j->stale(j)))) {
            *pp = j->wait_next;
            g->waiting--;
            j->wait_next = done;
            done = j;
        } else {
            last = j;
            pp = &j->wait_next;
        }
    }
    g->tail = last;
    while (done) {
        gate_job *j = done;
        done = j->wait_next;
        j->wait_next = NULL;
        finish_unrun(g, j);
    }
}

void jobgate_set_shed(jobgate *g, int on)
{
    if (g)
        g->shed = on != 0;
}

int jobgate_shedding(const jobgate *g) { return g != NULL && g->shed; }

void jobgate_stop(jobgate *g)
{
    if (g == NULL)
        return;
    g->stopped = 1;
    while (g->head) {
        gate_job *j = g->head;
        g->head = j->wait_next;
        if (g->head == NULL)
            g->tail = NULL;
        g->waiting--;
        j->wait_next = NULL;
        finish_unrun(g, j);
    }
}

void jobgate_free(jobgate *g)
{
    if (g == NULL)
        return;
    jobgate_stop(g);
    free(g);
}

void jobgate_get_stats(const jobgate *g, jobgate_stats *out)
{
    out->limit = g->limit;
    out->queue = g->queue;
    out->running = g->running;
    out->waiting = g->waiting;
    out->shed = g->shed;
    out->taken = g->taken;
    out->refused_full = g->refused_full;
    out->refused_shed = g->refused_shed;
    out->cancelled = g->cancelled;
}

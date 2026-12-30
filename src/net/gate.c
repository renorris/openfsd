/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A bounded front door to the worker pool. See gate.h. */
#include "net/gate.h"

#include <stdlib.h>

typedef struct {
    gate_job *head, *tail;
    unsigned n;
} gate_list;

struct jobgate {
    workers *w;
    unsigned limit, queue;
    unsigned running, plain;  /* checks on the workers, and other runs */
    int shed, stopped;
    gate_list waiting;        /* checks, for their turn, the oldest first */
    gate_list new_ones;       /* for their first run, where that is no check */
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

static void append(gate_list *l, gate_job *j)
{
    j->next = NULL;
    if (l->tail)
        l->tail->next = j;
    else
        l->head = j;
    l->tail = j;
    l->n++;
}

static gate_job *take_first(gate_list *l)
{
    gate_job *j = l->head;
    if (j == NULL)
        return NULL;
    l->head = j->next;
    if (l->head == NULL)
        l->tail = NULL;
    l->n--;
    j->next = NULL;
    return j;
}

/* A check that waits for its turn: behind those that go first, and if it is not
 * one of them behind everybody. */
static void append_check(gate_list *l, gate_job *j)
{
    gate_job *before = NULL, *o;
    if (!j->first) {
        append(l, j);
        return;
    }
    for (o = l->head; o != NULL && o->first; o = o->next)
        before = o;
    j->next = o;
    if (before != NULL)
        before->next = j;
    else
        l->head = j;
    if (o == NULL)
        l->tail = j;
    l->n++;
}

/* The last of those that wait, unless it is one that goes first: then NULL. */
static gate_job *take_last(gate_list *l)
{
    gate_job *before = NULL, *j = l->tail;
    if (j == NULL || j->first)
        return NULL;
    if (l->head != j)
        for (before = l->head; before->next != j;)
            before = before->next;
    l->tail = before;
    if (before != NULL)
        before->next = NULL;
    else
        l->head = NULL;
    l->n--;
    return j;
}

/* done() of a job that was cancelled. */
static void finish_unrun(jobgate *g, gate_job *j)
{
    g->cancelled++;
    j->ran = 0;
    j->user_done(&j->base); /* may free j */
}

static void start(jobgate *g, gate_job *j, int kind);

static int check_free(const jobgate *g) { return g->limit == 0 || g->running < g->limit; }
static int check_full(const jobgate *g) { return !check_free(g) && g->waiting.n >= g->queue; }

static void start_first(jobgate *g, gate_list *l, int kind)
{
    gate_job *j = take_first(l);
    if (j->stale != NULL && j->stale(j))
        finish_unrun(g, j);
    else
        start(g, j, kind);
}

static void pump(jobgate *g)
{
    while (!g->stopped && g->new_ones.head != NULL && g->plain < JOBGATE_PLAIN_MAX)
        start_first(g, &g->new_ones, JOBGATE_PLAIN);
    while (!g->stopped && g->waiting.head != NULL && check_free(g))
        start_first(g, &g->waiting, JOBGATE_CHECK);
}

static void no_place(jobgate *g, gate_job *j)
{
    g->refused_full++;
    j->busy = 1;
    j->user_done(&j->base); /* may free j */
}

/* It has looked, and needs a check. */
static void want_check(jobgate *g, gate_job *j)
{
    if (j->stale != NULL && j->stale(j)) {
        finish_unrun(g, j);
    } else {
        gate_job *out = j->first && check_full(g) ? take_last(&g->waiting) : NULL;
        if (check_full(g))
            no_place(g, j);
        else
            append_check(&g->waiting, j); /* the caller pumps */
        if (out != NULL)
            no_place(g, out);
    }
}

static void gate_done(job *base)
{
    gate_job *j = (gate_job *)base;
    jobgate *g = j->gate;
    if (j->now == JOBGATE_CHECK)
        g->running--;
    else
        g->plain--;
    if (j->then == JOBGATE_END) {
        j->ran = 1;
        j->user_done(base); /* may free j */
    } else if (g->stopped) {
        finish_unrun(g, j);
    } else if (j->then == JOBGATE_CHECK) {
        want_check(g, j);
    } else {
        start(g, j, JOBGATE_PLAIN); /* at once: there are no more of these than checks end */
    }
    pump(g);
}

static void start(jobgate *g, gate_job *j, int kind)
{
    if (kind == JOBGATE_CHECK)
        g->running++;
    else
        g->plain++;
    j->now = kind;
    j->then = JOBGATE_END;
    j->base.no_grow = kind == JOBGATE_CHECK; /* the CPU is what there is too little of, not threads */
    if (g->w != NULL) {
        workers_submit(g->w, &j->base);
    } else {
        j->base.run(&j->base);
        gate_done(&j->base);
    }
}

static int refuse(const jobgate *g, int full)
{
    return g->stopped ? JOBGATE_STOPPED : g->shed ? JOBGATE_SHED : full ? JOBGATE_FULL : JOBGATE_OK;
}

int jobgate_check(const jobgate *g) { return refuse(g, g->limit != 0 && g->new_ones.n >= g->limit + g->queue); }

int jobgate_submit(jobgate *g, gate_job *j)
{
    int plain = j->then == JOBGATE_PLAIN;
    int rc = plain ? jobgate_check(g) : refuse(g, check_full(g));
    if (rc == JOBGATE_SHED)
        g->refused_shed++;
    else if (rc == JOBGATE_FULL)
        g->refused_full++;
    if (rc != JOBGATE_OK)
        return rc;
    g->taken++;
    j->gate = g;
    j->user_done = j->base.done;
    j->base.done = gate_done;
    j->ran = j->busy = 0;
    j->next = NULL;
    if (plain)
        append(&g->new_ones, j);
    else
        append_check(&g->waiting, j);
    pump(g);
    return JOBGATE_OK;
}

/* ---- */

static void cancel_in(gate_list *l, void *owner, int all, gate_list *out)
{
    gate_list keep = {NULL, NULL, 0};
    gate_job *j;
    while ((j = take_first(l)) != NULL)
        append(j->owner == owner && (all || (j->stale != NULL && j->stale(j))) ? out : &keep, j);
    *l = keep;
}

void jobgate_cancel(jobgate *g, void *owner, int all)
{
    gate_list out = {NULL, NULL, 0};
    gate_job *j;
    if (g == NULL)
        return;
    /* Unlink first, then run the done()s: they may submit again. */
    cancel_in(&g->new_ones, owner, all, &out);
    cancel_in(&g->waiting, owner, all, &out);
    while ((j = take_first(&out)) != NULL)
        finish_unrun(g, j);
}

void jobgate_set_shed(jobgate *g, int on)
{
    if (g)
        g->shed = on != 0;
}

int jobgate_shedding(const jobgate *g) { return g != NULL && g->shed; }

void jobgate_stop(jobgate *g)
{
    gate_job *j;
    if (g == NULL)
        return;
    g->stopped = 1;
    while ((j = take_first(&g->new_ones)) != NULL || (j = take_first(&g->waiting)) != NULL)
        finish_unrun(g, j);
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
    out->waiting = g->waiting.n;
    out->shed = g->shed;
    out->taken = g->taken;
    out->refused_full = g->refused_full;
    out->refused_shed = g->refused_shed;
    out->cancelled = g->cancelled;
}

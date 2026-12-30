/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A bounded front door to the worker pool. See gate.h. */
#include "net/gate.h"

#include <stdlib.h>

#include "net/sock.h"

typedef struct {
    gate_job *head, *tail; /* the oldest first */
    unsigned n;
    ipcount *from;         /* how many of them each address has; NULL: not counted */
} gate_list;

enum { OTHERS, FIRST, KINDS };

struct jobgate {
    workers *w;
    unsigned limit, queue;
    unsigned running, plain;  /* checks on the workers, and other runs */
    int shed, stopped;
    gate_list waiting[KINDS]; /* checks, for their turn: by gate_job.first */
    ipcount from[KINDS];
    unsigned in_row;          /* checks begun of those who go first, since the last of another */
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
    g->waiting[OTHERS].from = &g->from[OTHERS];
    g->waiting[FIRST].from = &g->from[FIRST];
    return g;
}

void jobgate_from(gate_job *j, const char *ip) { j->v6 = sock_ip_net(ip, &j->net) == 1; }

static void append(gate_list *l, gate_job *j)
{
    j->next = NULL;
    if (l->tail)
        l->tail->next = j;
    else
        l->head = j;
    l->tail = j;
    l->n++;
    if (l->from != NULL)
        j->who = ipcount_join(l->from, j->net, j->v6); /* NULL: no memory, it is not counted */
}

/* j, which comes after before (NULL: it is the first). */
static void cut(gate_list *l, gate_job *before, gate_job *j)
{
    if (before != NULL)
        before->next = j->next;
    else
        l->head = j->next;
    if (l->tail == j)
        l->tail = before;
    l->n--;
    j->next = NULL;
    if (l->from != NULL)
        ipcount_leave(l->from, j->who);
    j->who = NULL;
}

static gate_job *take_first(gate_list *l)
{
    gate_job *j = l->head;
    if (j != NULL)
        cut(l, NULL, j);
    return j;
}

static int is_stale(gate_job *j) { return j->stale != NULL && j->stale(j); }

static gate_job *take_stale(gate_list *l)
{
    gate_job *before = NULL, *j;
    for (j = l->head; j != NULL && !is_stale(j); j = j->next)
        before = j;
    if (j != NULL)
        cut(l, before, j);
    return j;
}

/* The newest of the address that has the most in l, which is not empty; of
 * equals the newest of all. */
static gate_job *take_most(gate_list *l)
{
    const ipcount_who *most = l->tail->who;
    gate_job *before = NULL, *out = l->tail, *out_before = NULL, *j;
    for (j = l->head; most != NULL && j != NULL; j = j->next)
        if (j->who != NULL && ipcount_cmp(j->who, most, 0) > 0)
            most = j->who;
    for (j = l->head; j != NULL; j = j->next) {
        if (j->who == most) {
            out = j;
            out_before = before;
        }
        before = j;
    }
    cut(l, out_before, out);
    return out;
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
static unsigned waiting(const jobgate *g) { return g->waiting[OTHERS].n + g->waiting[FIRST].n; }

/* A check that waits for its turn. Now there may be one too many: whoever gives
 * way, which can be j. It has left (is_stale), or there is no place for it. */
static gate_job *add_check(jobgate *g, gate_job *j)
{
    gate_job *out;
    append(&g->waiting[j->first ? FIRST : OTHERS], j);
    if (check_free(g) || waiting(g) <= g->queue)
        return NULL;
    if ((out = take_stale(&g->waiting[OTHERS])) != NULL || (out = take_stale(&g->waiting[FIRST])) != NULL)
        return out;
    return take_most(&g->waiting[g->waiting[OTHERS].n > g->queue / JOBGATE_SHARE ? OTHERS : FIRST]);
}

static void start_first(jobgate *g, gate_list *l, int kind)
{
    gate_job *j = take_first(l);
    if (is_stale(j)) {
        finish_unrun(g, j);
        return;
    }
    if (kind == JOBGATE_CHECK)
        g->in_row = j->first ? g->in_row + 1u : 0;
    start(g, j, kind);
}

/* Whose turn it is; NULL: nobody waits. */
static gate_list *next_check(jobgate *g)
{
    gate_list *others = &g->waiting[OTHERS], *first = &g->waiting[FIRST];
    if (others->head != NULL && (first->head == NULL || g->in_row >= JOBGATE_TURN - 1u))
        return others;
    return first->head != NULL ? first : NULL;
}

static void pump(jobgate *g)
{
    gate_list *l;
    while (!g->stopped && g->new_ones.head != NULL && g->plain < JOBGATE_PLAIN_MAX)
        start_first(g, &g->new_ones, JOBGATE_PLAIN);
    while (!g->stopped && check_free(g) && (l = next_check(g)) != NULL)
        start_first(g, l, JOBGATE_CHECK);
}

/* Whoever gave way (add_check). */
static void gave_way(jobgate *g, gate_job *j)
{
    if (is_stale(j)) {
        finish_unrun(g, j);
        return;
    }
    g->refused_full++;
    j->busy = 1;
    j->user_done(&j->base); /* may free j */
}

/* It has looked, and needs a check. */
static void want_check(jobgate *g, gate_job *j)
{
    if (is_stale(j)) {
        finish_unrun(g, j);
    } else if ((j = add_check(g, j)) != NULL) { /* the caller pumps */
        gave_way(g, j);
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
    int rc = plain ? jobgate_check(g) : refuse(g, 0);
    gate_job *out = NULL;
    j->next = NULL;
    j->who = NULL;
    if (rc == JOBGATE_OK && !plain && (out = add_check(g, j)) == j)
        rc = JOBGATE_FULL;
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
    if (plain)
        append(&g->new_ones, j);
    if (out != NULL)
        gave_way(g, out);
    pump(g);
    return JOBGATE_OK;
}

/* ---- */

static void cancel_in(gate_list *l, void *owner, int all, gate_list *out)
{
    gate_job *before = NULL, *j, *next;
    for (j = l->head; j != NULL; j = next) {
        next = j->next;
        if (j->owner == owner && (all || is_stale(j))) {
            cut(l, before, j);
            append(out, j);
        } else {
            before = j;
        }
    }
}

void jobgate_cancel(jobgate *g, void *owner, int all)
{
    gate_list out = {NULL, NULL, 0, NULL};
    gate_job *j;
    if (g == NULL)
        return;
    /* Unlink first, then run the done()s: they may submit again. */
    cancel_in(&g->new_ones, owner, all, &out);
    cancel_in(&g->waiting[FIRST], owner, all, &out);
    cancel_in(&g->waiting[OTHERS], owner, all, &out);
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
    while ((j = take_first(&g->new_ones)) != NULL || (j = take_first(&g->waiting[FIRST])) != NULL ||
           (j = take_first(&g->waiting[OTHERS])) != NULL)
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
    out->waiting = waiting(g);
    out->shed = g->shed;
    out->taken = g->taken;
    out->refused_full = g->refused_full;
    out->refused_shed = g->refused_shed;
    out->cancelled = g->cancelled;
}

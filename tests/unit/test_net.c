/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netinet/in.h>
#include <sys/socket.h>
#endif
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#include "harness.h"
#include "suites.h"

#include "net/loop.h"
#include "core/thread.h"
#include "net/fjpool.h"
#include "net/gate.h"
#include "net/sendpool.h"
#include "net/sock.h"
#include "net/workers.h"

typedef struct {
    sock_t listener, server_side;
    char got[64];
    size_t got_len;
    int accepted;
} echo_state;

static void on_client_readable(loop *l, sock_t s, unsigned ev, void *ud)
{
    echo_state *st = ud;
    long r;
    (void)ev;
    r = sock_recv(s, st->got + st->got_len, sizeof st->got - st->got_len);
    if (r > 0) {
        st->got_len += (size_t)r;
        (void)sock_send(s, st->got, st->got_len); /* echo back */
    } else if (r == 0 || r == -2) {
        loop_remove(l, s);
    }
}

static void on_accept(loop *l, sock_t s, unsigned ev, void *ud)
{
    echo_state *st = ud;
    sock_t c;
    char ip[64];
    (void)ev;
    c = sock_accept(s, ip, sizeof ip);
    if (c == SOCK_INVALID)
        return;
    T_EQ_STR(ip, "127.0.0.1");
    st->server_side = c;
    st->accepted = 1;
    loop_add(l, c, LOOP_READ, on_client_readable, st);
}

static void test_loop_echo(void)
{
    loop *l = loop_new();
    echo_state st;
    int port = 0, i;
    sock_t cli;
    char back[64];
    long r = -1;

    T_CASE("loop accept + echo over loopback");
    memset(&st, 0, sizeof st);
    st.listener = sock_listen("127.0.0.1:0", 16, &port);
    T_ASSERT(st.listener != SOCK_INVALID);
    T_ASSERT(port > 0);
    T_EQ_INT(loop_add(l, st.listener, LOOP_READ, on_accept, &st), 0);
    cli = sock_connect_loopback(port);
    T_ASSERT(cli != SOCK_INVALID);
    for (i = 0; i < 50 && !st.accepted; i++)
        loop_run_once(l, 100);
    T_EQ_INT(st.accepted, 1);
    T_EQ_INT(sock_send(cli, "$PIA:B:1\r\n", 10), 10);
    for (i = 0; i < 50 && st.got_len < 10; i++)
        loop_run_once(l, 100);
    T_EQ_MEM(st.got, st.got_len, "$PIA:B:1\r\n");
    sock_set_nonblocking(cli);
    for (i = 0; i < 50 && r <= 0; i++) {
        r = sock_recv(cli, back, sizeof back);
        if (r <= 0)
            loop_run_once(l, 20);
    }
    T_EQ_MEM(back, r > 0 ? (size_t)r : 0, "$PIA:B:1\r\n");

    T_CASE("loop remove during dispatch");
    loop_remove(l, st.server_side);
    loop_remove(l, st.listener);
    T_EQ_INT(loop_run_once(l, 0), 0);

    sock_close(cli);
    sock_close(st.server_side);
    sock_close(st.listener);
    loop_free(l);
}

typedef struct {
    job base; /* must be first */
    int input, output;
    int *delivered;
} square_job;

static void square_run(job *j)
{
    square_job *s = (square_job *)j;
    s->output = s->input * s->input;
}

static void square_done(job *j)
{
    square_job *s = (square_job *)j;
    *s->delivered += s->output;
    free(s);
}

static void test_workers(void)
{
    loop *l = loop_new();
    workers *w;
    int delivered = 0, i, want = 0;

    T_CASE("workers run jobs and deliver on the loop");
    w = workers_start(l, 4);
    T_ASSERT(w != NULL);
    if (w == NULL) {
        loop_free(l);
        return;
    }
    for (i = 1; i <= 100; i++) {
        square_job *s = calloc(1, sizeof *s);
        s->base.run = square_run;
        s->base.done = square_done;
        s->input = i;
        s->delivered = &delivered;
        want += i * i;
        workers_submit(w, &s->base);
    }
    for (i = 0; i < 200 && delivered != want; i++)
        loop_run_once(l, 50);
    T_EQ_INT(delivered, want);
    workers_stop(w);
    loop_free(l);
}

/* ---- the job gate (password checks) ---- */

typedef struct {
    mutex_t mu;
    cond_t cv;
    int open;
} gate_latch;

typedef struct {
    gate_job g; /* must be first */
    gate_latch *latch;
    int id, stale, *log, *nlog;
} held_job;

static void held_run(job *j)
{
    held_job *h = (held_job *)j;
    if (h->latch == NULL)
        return;
    mutex_lock(&h->latch->mu);
    while (!h->latch->open)
        cond_wait(&h->latch->cv, &h->latch->mu);
    mutex_unlock(&h->latch->mu);
}

/* log: id if it ran, -id if not */
static void held_done(job *j)
{
    held_job *h = (held_job *)j;
    h->log[(*h->nlog)++] = h->g.ran ? h->id : -h->id;
    free(h);
}

static int held_stale(gate_job *g) { return ((held_job *)g)->stale; }

static held_job *held_new(int id, gate_latch *latch, void *owner, int *log, int *nlog)
{
    held_job *h = calloc(1, sizeof *h);
    T_ASSERT(h != NULL);
    h->g.base.run = held_run;
    h->g.base.done = held_done;
    h->g.owner = owner;
    h->g.stale = held_stale;
    h->latch = latch;
    h->id = id;
    h->log = log;
    h->nlog = nlog;
    return h;
}

static void test_gate(void)
{
    loop *l = loop_new();
    workers *w = workers_start(l, 4);
    jobgate *g;
    jobgate_stats st;
    gate_latch latch;
    held_job *h[6];
    int log[16], nlog = 0, i, o1, o2;
    T_CASE("job gate: a limit at once, a bounded queue, the rest refused");
    T_ASSERT(w != NULL);
    mutex_init(&latch.mu);
    cond_init(&latch.cv);
    latch.open = 0;
    g = jobgate_new(w, 2, 2);
    T_ASSERT(g != NULL);
    for (i = 0; i < 5; i++)
        h[i] = held_new(i + 1, &latch, i == 3 ? (void *)&o2 : (void *)&o1, log, &nlog);
    T_EQ_INT(jobgate_submit(g, &h[0]->g), JOBGATE_OK);
    T_EQ_INT(jobgate_submit(g, &h[1]->g), JOBGATE_OK);
    T_EQ_INT(jobgate_submit(g, &h[2]->g), JOBGATE_OK);
    T_EQ_INT(jobgate_submit(g, &h[3]->g), JOBGATE_OK);
    T_EQ_INT(jobgate_submit(g, &h[4]->g), JOBGATE_FULL); /* the caller keeps it */
    jobgate_get_stats(g, &st);
    T_EQ_INT(st.running, 2);
    T_EQ_INT(st.waiting, 2);
    T_EQ_INT((long long)st.refused_full, 1);

    T_CASE("job gate: cancel by owner (stale only, or all); done() runs unrun");
    h[2]->stale = 1;
    jobgate_cancel(g, &o2, 0); /* o2's job is not stale: stays */
    T_EQ_INT(nlog, 0);
    jobgate_cancel(g, &o1, 0); /* job 3 is o1's and stale */
    T_EQ_INT(nlog, 1);
    T_EQ_INT(log[0], -3);
    T_EQ_INT(jobgate_check(g), JOBGATE_OK);

    T_CASE("job gate: shedding refuses everything new");
    jobgate_set_shed(g, 1);
    T_EQ_INT(jobgate_shedding(g), 1);
    T_EQ_INT(jobgate_submit(g, &h[4]->g), JOBGATE_SHED);
    jobgate_set_shed(g, 0);
    T_EQ_INT(jobgate_submit(g, &h[4]->g), JOBGATE_OK);
    jobgate_get_stats(g, &st);
    T_EQ_INT((long long)st.refused_shed, 1);
    T_EQ_INT(st.waiting, 2);

    T_CASE("job gate: waiting jobs start in order as slots free up; a stale one is skipped");
    h[4]->stale = 1; /* gone before its turn */
    mutex_lock(&latch.mu);
    latch.open = 1;
    cond_broadcast(&latch.cv);
    mutex_unlock(&latch.mu);
    for (i = 0; i < 400 && nlog < 5; i++)
        loop_run_once(l, 10);
    T_EQ_INT(nlog, 5);
    /* 4 starts as soon as one of 1 and 2 is done, and then may be done before
     * the other one: a pool has no order at the end. The next slot is for 5,
     * which is skipped at once. */
    T_ASSERT(log[1] == 1 || log[1] == 2);
    T_EQ_INT(log[3], -5);
    T_ASSERT((log[2] == 4 && log[4] == 3 - log[1]) || (log[2] == 3 - log[1] && log[4] == 4));
    jobgate_get_stats(g, &st);
    T_EQ_INT(st.running, 0);
    T_EQ_INT(st.waiting, 0);
    T_EQ_INT((long long)st.taken, 5);
    T_EQ_INT((long long)st.cancelled, 2);

    T_CASE("job gate: stop drops the waiting and refuses the new");
    latch.open = 0;
    nlog = 0;
    for (i = 0; i < 4; i++)
        h[i] = held_new(10 + i, &latch, &o1, log, &nlog);
    for (i = 0; i < 4; i++)
        T_EQ_INT(jobgate_submit(g, &h[i]->g), JOBGATE_OK);
    jobgate_stop(g);
    T_EQ_INT(nlog, 2);
    T_EQ_INT(log[0], -12);
    T_EQ_INT(log[1], -13);
    h[4] = held_new(20, NULL, &o1, log, &nlog);
    T_EQ_INT(jobgate_submit(g, &h[4]->g), JOBGATE_STOPPED);
    free(h[4]);
    mutex_lock(&latch.mu);
    latch.open = 1;
    cond_broadcast(&latch.cv);
    mutex_unlock(&latch.mu);
    for (i = 0; i < 400 && nlog < 4; i++)
        loop_run_once(l, 10);
    T_EQ_INT(nlog, 4); /* the two running finished */
    jobgate_free(g);
    workers_stop(w);
    loop_free(l);

    T_CASE("job gate: without workers jobs run inline");
    g = jobgate_new(NULL, 1, 0);
    nlog = 0;
    h[0] = held_new(1, NULL, &o1, log, &nlog);
    T_EQ_INT(jobgate_submit(g, &h[0]->g), JOBGATE_OK);
    T_EQ_INT(nlog, 1);
    T_EQ_INT(log[0], 1);
    T_EQ_INT(jobgate_check(g), JOBGATE_OK);
    jobgate_free(g);
    mutex_destroy(&latch.mu);
    cond_destroy(&latch.cv);
}

/* ---- a job in several runs ---- */

typedef struct {
    gate_job g; /* must be first */
    int id, stale;
    int asks[3];       /* what each run asks for; 0: nothing more */
    int kinds[4], n;   /* what the runs were (1: a check), and how many */
    gate_latch *holds; /* a check waits for it */
    gate_latch *looks; /* the first run does, unless it is a check */
    int *log, *nlog;
    int *busy;
} steps_job;

static void latch_wait(gate_latch *t)
{
    if (t == NULL)
        return;
    mutex_lock(&t->mu);
    while (!t->open)
        cond_wait(&t->cv, &t->mu);
    mutex_unlock(&t->mu);
}

static void latch_set(gate_latch *t, int open)
{
    mutex_lock(&t->mu);
    t->open = open;
    cond_broadcast(&t->cv);
    mutex_unlock(&t->mu);
}

static void steps_run(job *j)
{
    steps_job *s = (steps_job *)j;
    int n = s->n;
    latch_wait(j->no_grow ? s->holds : n == 0 ? s->looks : NULL);
    s->kinds[n] = j->no_grow;
    s->g.then = n < 3 ? s->asks[n] : JOBGATE_END;
    s->n = n + 1;
}

/* log: id * 10 and how many runs there were, or that less than 0 if it was not finished */
static void steps_done(job *j)
{
    steps_job *s = (steps_job *)j;
    s->log[(*s->nlog)++] = s->g.ran ? s->id * 10 + s->n : -(s->id * 10 + s->n);
    *s->busy += s->g.busy;
    if (s->n > 0)
        T_EQ_INT(s->kinds[0], 0);
    if (s->n > 1)
        T_EQ_INT(s->kinds[1], 1);
    if (s->n > 2)
        T_EQ_INT(s->kinds[2], 0);
    free(s);
}

static int steps_stale(gate_job *g) { return ((steps_job *)g)->stale; }

/* runs: 1 looks and knows, 2 needs a check, 3 and the database again */
static steps_job *steps_new(int id, int runs, void *owner, int *log, int *nlog, int *busy)
{
    steps_job *s = calloc(1, sizeof *s);
    T_ASSERT(s != NULL);
    s->g.base.run = steps_run;
    s->g.base.done = steps_done;
    s->g.owner = owner;
    s->g.stale = steps_stale;
    s->g.then = JOBGATE_PLAIN;
    s->id = id;
    s->asks[0] = runs > 1 ? JOBGATE_CHECK : JOBGATE_END;
    s->asks[1] = runs > 2 ? JOBGATE_PLAIN : JOBGATE_END;
    s->log = log;
    s->nlog = nlog;
    s->busy = busy;
    return s;
}

static void turn(loop *l, workers *w, long long *t)
{
    loop_run_once(l, 1);
    workers_tick(w, *t += 5);
}

static void test_gate_runs(void)
{
    loop *l;
    workers *w;
    jobgate *g;
    jobgate_stats st;
    gate_latch hold, look;
    int o, log[32], nlog = 0, busy = 0, i, n;
    long long t = 1000;
    steps_job *s;

    mutex_init(&hold.mu);
    cond_init(&hold.cv);
    mutex_init(&look.mu);
    cond_init(&look.cv);
    hold.open = look.open = 0;

    T_CASE("job gate, runs: a job is run again as it asks, and its check is a check");
    g = jobgate_new(NULL, 1, 0);
    for (i = 1; i <= 3; i++)
        T_EQ_INT(jobgate_submit(g, &steps_new(i, i, &o, log, &nlog, &busy)->g), JOBGATE_OK);
    T_EQ_INT(nlog, 3);
    T_ASSERT(log[0] == 11 && log[1] == 22 && log[2] == 33);
    jobgate_free(g);

    T_CASE("job gate, runs: whoever needs no check does not wait for those of others, nor for a place");
    l = loop_new();
    w = workers_start(l, 4);
    g = jobgate_new(w, 1, 1);
    nlog = 0;
    for (i = 1; i <= 3; i++) { /* one checks, one waits, and the third finds no place */
        s = steps_new(i, 3, &o, log, &nlog, &busy);
        s->holds = &hold;
        T_EQ_INT(jobgate_submit(g, &s->g), JOBGATE_OK);
        for (n = 0; n < 2000; n++) {
            turn(l, w, &t);
            jobgate_get_stats(g, &st);
            if (st.running == 1 && (int)st.waiting + nlog == i - 1)
                break;
        }
        T_ASSERT(n < 2000);
    }
    T_EQ_INT(nlog, 1);
    T_EQ_INT(log[0], -31);
    T_EQ_INT(busy, 1);
    jobgate_get_stats(g, &st);
    T_EQ_INT(st.running, 1);
    T_EQ_INT(st.waiting, 1);
    T_EQ_INT((int)st.refused_full, 1);
    T_EQ_INT((int)st.cancelled, 0);
    T_EQ_INT(jobgate_check(g), JOBGATE_OK);
    T_EQ_INT(jobgate_submit(g, &steps_new(4, 1, &o, log, &nlog, &busy)->g), JOBGATE_OK);
    for (i = 0; i < 2000 && nlog < 2; i++)
        turn(l, w, &t);
    T_EQ_INT(nlog, 2);
    T_EQ_INT(log[1], 41);
    T_CASE("job gate, runs: what a check found is dealt with, however full it is");
    latch_set(&hold, 1);
    for (i = 0; i < 2000 && nlog < 4; i++)
        turn(l, w, &t);
    T_EQ_INT(nlog, 4);
    T_ASSERT(log[2] == 13 && log[3] == 23);
    T_EQ_INT(busy, 1);

    T_CASE("job gate, runs: only a few look at once, as many wait as there may be checks, and the rest is refused");
    nlog = 0;
    n = 0;
    for (i = 0; i < 8; i++) {
        s = steps_new(i, 1, &o, log, &nlog, &busy);
        s->looks = &look;
        if (jobgate_submit(g, &s->g) == JOBGATE_OK)
            n++;
        else
            free(s);
    }
    T_EQ_INT(n, (int)JOBGATE_PLAIN_MAX + 2);
    T_EQ_INT(jobgate_check(g), JOBGATE_FULL);
    latch_set(&look, 1);
    for (i = 0; i < 2000 && nlog < n; i++)
        turn(l, w, &t);
    T_EQ_INT(nlog, n);
    T_EQ_INT(jobgate_check(g), JOBGATE_OK);

    T_CASE("job gate, runs: the checks of those who go first come first, and take the last places of others");
    latch_set(&hold, 0);
    jobgate_free(g);
    g = jobgate_new(w, 1, 3);
    nlog = busy = 0;
    for (i = 1; i <= 8; i++) { /* 1 checks, 2 to 4 wait; 5 to 7 go first, and for the 8th no other is left */
        s = steps_new(i, 2, &o, log, &nlog, &busy);
        s->holds = &hold;
        s->g.first = i >= 5;
        T_EQ_INT(jobgate_submit(g, &s->g), JOBGATE_OK);
        for (n = 0; n < 2000; n++) {
            turn(l, w, &t);
            jobgate_get_stats(g, &st);
            if (st.running == 1 && (int)st.waiting + nlog == i - 1)
                break;
        }
        T_ASSERT(n < 2000);
    }
    T_ASSERT(nlog == 4 && log[0] == -41 && log[1] == -31 && log[2] == -21 && log[3] == -81);
    T_EQ_INT(busy, 4);
    latch_set(&hold, 1);
    for (i = 0; i < 2000 && nlog < 8; i++)
        turn(l, w, &t);
    T_ASSERT(nlog == 8 && log[4] == 12 && log[5] == 52 && log[6] == 62 && log[7] == 72);
    latch_set(&hold, 0);
    nlog = busy = 0;
    for (i = 1; i <= 4; i++) { /* with places for all: 3 and 4 go first, among themselves in their order */
        s = steps_new(i, 2, &o, log, &nlog, &busy);
        s->holds = &hold;
        s->g.first = i >= 3;
        T_EQ_INT(jobgate_submit(g, &s->g), JOBGATE_OK);
        for (n = 0; n < 2000; n++) {
            turn(l, w, &t);
            jobgate_get_stats(g, &st);
            if (st.running == 1 && (int)st.waiting == i - 1)
                break;
        }
        T_ASSERT(n < 2000);
    }
    latch_set(&hold, 1);
    for (i = 0; i < 2000 && nlog < 4; i++)
        turn(l, w, &t);
    T_ASSERT(nlog == 4 && log[0] == 12 && log[1] == 32 && log[2] == 42 && log[3] == 22);
    T_EQ_INT(busy, 0);

    T_CASE("job gate, runs: whoever left after the look takes no place");
    nlog = 0;
    s = steps_new(1, 2, &o, log, &nlog, &busy);
    s->stale = 1; /* seen when the look is over: before, it was not asked, having had no wait */
    s->g.stale = NULL;
    latch_set(&look, 0);
    s->looks = &look;
    T_EQ_INT(jobgate_submit(g, &s->g), JOBGATE_OK);
    s->g.stale = steps_stale;
    latch_set(&look, 1);
    for (i = 0; i < 2000 && nlog < 1; i++)
        turn(l, w, &t);
    T_EQ_INT(log[0], -11);
    T_EQ_INT(busy, 0);

    T_CASE("job gate, runs: a gate that stops lets nothing begin that is under way");
    nlog = 0;
    latch_set(&hold, 0);
    latch_set(&look, 0);
    for (i = 1; i <= 2; i++) { /* one in its check, one that waits */
        s = steps_new(i, 3, &o, log, &nlog, &busy);
        s->holds = &hold;
        T_EQ_INT(jobgate_submit(g, &s->g), JOBGATE_OK);
        for (n = 0; n < 2000; n++) {
            turn(l, w, &t);
            jobgate_get_stats(g, &st);
            if (st.running == 1 && (int)st.waiting == i - 1)
                break;
        }
        T_ASSERT(n < 2000);
    }
    s = steps_new(3, 2, &o, log, &nlog, &busy);
    s->looks = &look;
    T_EQ_INT(jobgate_submit(g, &s->g), JOBGATE_OK);
    jobgate_stop(g);
    T_EQ_INT(nlog, 1);
    T_EQ_INT(log[0], -21);
    latch_set(&hold, 1);
    latch_set(&look, 1);
    workers_stop(w);
    T_EQ_INT(nlog, 3);
    T_ASSERT((log[1] == -12 && log[2] == -31) || (log[1] == -31 && log[2] == -12));
    T_EQ_INT(busy, 0);
    jobgate_free(g);
    loop_free(l);
    mutex_destroy(&hold.mu);
    cond_destroy(&hold.cv);
    mutex_destroy(&look.mu);
    cond_destroy(&look.cv);
}

/* ---- whose turn it is, and who gives way ---- */

typedef struct {
    loop *l;
    workers *w;
    jobgate *g;
    gate_latch hold;
    int owner, log[64], nlog;
    held_job *of[64]; /* by id, while they wait */
} fair;

/* One check runs, and it is held: whatever comes now waits. */
static void fair_open(fair *f, unsigned queue)
{
    memset(f, 0, sizeof *f);
    mutex_init(&f->hold.mu);
    cond_init(&f->hold.cv);
    f->l = loop_new();
    f->w = workers_start(f->l, 2);
    f->g = jobgate_new(f->w, 1, queue);
    T_ASSERT(f->l != NULL && f->w != NULL && f->g != NULL);
    f->of[0] = held_new(0, &f->hold, &f->owner, f->log, &f->nlog);
    T_EQ_INT(jobgate_submit(f->g, &f->of[0]->g), JOBGATE_OK);
}

/* What the gate said. It frees the job that it did not take. */
static int fair_add(fair *f, int id, int first, const char *ip)
{
    int rc;
    held_job *h = held_new(id, &f->hold, &f->owner, f->log, &f->nlog);
    h->g.first = first;
    jobgate_from(&h->g, ip);
    f->of[id] = h;
    rc = jobgate_submit(f->g, &h->g);
    if (rc != JOBGATE_OK)
        free(h);
    return rc;
}

static unsigned fair_waiting(const fair *f)
{
    jobgate_stats st;
    jobgate_get_stats(f->g, &st);
    return st.waiting;
}

/* Everybody has their turn. The log then says who was refused (less than 0), and who ran, in their order. */
static void fair_close(fair *f, const int *want, int n)
{
    int i;
    latch_set(&f->hold, 1);
    for (i = 0; i < 4000 && f->nlog < n; i++)
        loop_run_once(f->l, 5);
    T_EQ_INT(f->nlog, n);
    for (i = 0; i < n && i < f->nlog; i++)
        T_EQ_INT(f->log[i], want[i]);
    T_EQ_INT((int)fair_waiting(f), 0);
    jobgate_free(f->g);
    workers_stop(f->w);
    loop_free(f->l);
    mutex_destroy(&f->hold.mu);
    cond_destroy(&f->hold.cv);
}

/* What waits for its look, and what comes of a look. */
static void test_gate_looks(void)
{
    loop *l = loop_new();
    workers *w = workers_start(l, 8);
    jobgate *g = jobgate_new(w, 1, 2);
    jobgate_stats st;
    gate_latch hold, look;
    int o, other, log[32], nlog = 0, busy = 0, i;
    long long t = 1000;
    steps_job *s;
    mutex_init(&hold.mu);
    cond_init(&hold.cv);
    mutex_init(&look.mu);
    cond_init(&look.cv);
    hold.open = look.open = 0;

    T_CASE("job gate, looks: whoever left during theirs does not wait for a check");
    s = steps_new(1, 3, &o, log, &nlog, &busy);
    s->holds = &hold;
    T_EQ_INT(jobgate_submit(g, &s->g), JOBGATE_OK);
    for (i = 0; i < 2000 && (jobgate_get_stats(g, &st), st.running == 0); i++)
        turn(l, w, &t);
    s = steps_new(2, 2, &o, log, &nlog, &busy);
    s->looks = &look;
    T_EQ_INT(jobgate_submit(g, &s->g), JOBGATE_OK);
    s->stale = 1;
    latch_set(&look, 1);
    for (i = 0; i < 2000 && nlog < 1; i++)
        turn(l, w, &t);
    T_ASSERT(nlog == 1 && log[0] == -21);
    jobgate_get_stats(g, &st);
    T_EQ_INT(st.waiting, 0);
    T_EQ_INT((int)st.cancelled, 1);

    T_CASE("job gate, looks: what waits for one goes with its owner");
    latch_set(&look, 0);
    for (i = 11; i <= 16; i++) { /* as many as may look at once, and two more */
        s = steps_new(i, 1, i == 15 ? &other : &o, log, &nlog, &busy);
        s->looks = &look;
        s->g.busy = 1; /* of an earlier try: it does not stay */
        T_EQ_INT(jobgate_submit(g, &s->g), JOBGATE_OK);
    }
    jobgate_cancel(g, &other, 1);
    T_ASSERT(nlog == 2 && log[1] == -150);

    T_CASE("job gate, looks: what a check found is dealt with, however many wait for a look");
    latch_set(&hold, 1);
    for (i = 0; i < 2000 && nlog < 3; i++)
        turn(l, w, &t);
    T_ASSERT(nlog == 3 && log[2] == 13);

    T_CASE("job gate, looks: a gate that stops drops what waits for one");
    jobgate_stop(g);
    T_ASSERT(nlog == 4 && log[3] == -160);
    latch_set(&look, 1);
    for (i = 0; i < 2000 && nlog < 8; i++)
        turn(l, w, &t);
    T_EQ_INT(nlog, 8);
    T_EQ_INT(busy, 0);

    jobgate_free(g);
    workers_stop(w);
    loop_free(l);
    cond_destroy(&look.cv);
    mutex_destroy(&look.mu);
    cond_destroy(&hold.cv);
    mutex_destroy(&hold.mu);
}

static void test_gate_fair(void)
{
    static const int TURNS[] = {0, 5, 6, 7, 2, 8, 9, 10, 3, 11, 4};
    static const int QUARTER[] = {-8, -7, -11, -12, 0, 1, 2, 3, 9, 4, 5, 6, 10};
    static const int BORROWED[] = {-9, 0, 1, 2, 3, 4, 5, 6, 7, 8};
    static const int CROWD[] = {-4, -3, -7, 0, 1, 2, 5, 6};
    static const int SITE[] = {-5, 0, 1, 2, 3, 4, 6};
    static const int PLACES[] = {-4, 0, 1, 2, 5, 3};
    static const int GONE[] = {-2, 0, 5, 1, 3, 4};
    fair f;
    char ip[64];
    int i;

    T_CASE("job gate, turns: every fourth check goes to the oldest of those who do not go first");
    fair_open(&f, 16);
    for (i = 2; i <= 4; i++)
        T_EQ_INT(fair_add(&f, i, 0, "192.0.2.1"), JOBGATE_OK);
    for (i = 5; i <= 11; i++)
        T_EQ_INT(fair_add(&f, i, 1, "192.0.2.2"), JOBGATE_OK);
    fair_close(&f, TURNS, 11);

    T_CASE("job gate, places: a quarter of them is there for those who do not go first, however many others wait");
    fair_open(&f, 8);
    for (i = 1; i <= 8; i++) { /* all from other addresses */
        (void)snprintf(ip, sizeof ip, "192.0.2.%d", i);
        T_EQ_INT(fair_add(&f, i, 1, ip), JOBGATE_OK);
    }
    T_EQ_INT((int)fair_waiting(&f), 8); /* nobody else is there: they have the quarter too */
    T_EQ_INT(fair_add(&f, 9, 0, "198.51.100.1"), JOBGATE_OK);
    T_EQ_INT(fair_add(&f, 10, 0, "198.51.100.2"), JOBGATE_OK);
    T_EQ_INT(fair_add(&f, 11, 0, "198.51.100.3"), JOBGATE_FULL); /* the quarter is full */
    f.log[f.nlog++] = -11;
    T_EQ_INT(fair_add(&f, 12, 1, "192.0.2.12"), JOBGATE_FULL);
    f.log[f.nlog++] = -12;
    T_EQ_INT((int)fair_waiting(&f), 8);
    fair_close(&f, QUARTER, 13);

    T_CASE("job gate, places: those who do not go first have all of them while nobody else wants one");
    fair_open(&f, 8);
    for (i = 1; i <= 8; i++) {
        (void)snprintf(ip, sizeof ip, "192.0.2.%d", i);
        T_EQ_INT(fair_add(&f, i, 0, ip), JOBGATE_OK);
    }
    T_EQ_INT(fair_add(&f, 9, 0, "198.51.100.1"), JOBGATE_FULL);
    f.log[f.nlog++] = -9;
    fair_close(&f, BORROWED, 10);

    T_CASE("job gate, places: in a full one the newest of the address that has the most waiting gives way");
    fair_open(&f, 4);
    for (i = 1; i <= 4; i++)
        T_EQ_INT(fair_add(&f, i, 0, "192.0.2.1"), JOBGATE_OK);
    T_EQ_INT(fair_add(&f, 5, 0, "198.51.100.1"), JOBGATE_OK);
    T_EQ_INT(fair_add(&f, 6, 0, "198.51.100.2"), JOBGATE_OK);
    T_EQ_INT(fair_add(&f, 7, 0, "192.0.2.1"), JOBGATE_FULL); /* it would have the most itself */
    f.log[f.nlog++] = -7;
    fair_close(&f, CROWD, 8);

    T_CASE("job gate, places: one with a whole IPv6 /48 is one, whichever addresses it takes");
    fair_open(&f, 5);
    T_EQ_INT(fair_add(&f, 1, 0, "2001:db8:1:1::1"), JOBGATE_OK);
    T_EQ_INT(fair_add(&f, 2, 0, "192.0.2.1"), JOBGATE_OK);
    T_EQ_INT(fair_add(&f, 3, 0, "192.0.2.1"), JOBGATE_OK);
    T_EQ_INT(fair_add(&f, 4, 0, "2001:db8:1:2::1"), JOBGATE_OK);
    T_EQ_INT(fair_add(&f, 5, 0, "2001:db8:1:2::2"), JOBGATE_OK); /* the same /64 as 4 */
    T_EQ_INT(fair_add(&f, 6, 0, "198.51.100.1"), JOBGATE_OK);
    fair_close(&f, SITE, 7);

    T_CASE("job gate, places: those who go first and the others are counted by themselves");
    fair_open(&f, 4);
    for (i = 1; i <= 2; i++)
        T_EQ_INT(fair_add(&f, i, 1, "192.0.2.1"), JOBGATE_OK);
    for (i = 3; i <= 4; i++)
        T_EQ_INT(fair_add(&f, i, 0, i == 3 ? "192.0.2.1" : "198.51.100.2"), JOBGATE_OK);
    T_EQ_INT(fair_add(&f, 5, 1, "198.51.100.1"), JOBGATE_OK); /* 4 goes: among equals the newest */
    fair_close(&f, PLACES, 6);

    T_CASE("job gate, places: before anybody gives way, somebody who has left does");
    fair_open(&f, 4);
    for (i = 1; i <= 4; i++)
        T_EQ_INT(fair_add(&f, i, 0, "192.0.2.1"), JOBGATE_OK);
    f.of[2]->stale = 1;
    T_EQ_INT(fair_add(&f, 5, 1, "192.0.2.1"), JOBGATE_OK);
    {
        jobgate_stats st;
        jobgate_get_stats(f.g, &st);
        T_EQ_INT((int)st.refused_full, 0);
        T_EQ_INT((int)st.cancelled, 1);
    }
    fair_close(&f, GONE, 6);
}

typedef struct {
    int a_calls, b_calls, c_calls;
    sock_t b, b_peer, c, c_peer;
    unsigned last_ev;
} reuse_state;

static void on_count_b(loop *l, sock_t s, unsigned ev, void *ud)
{
    (void)l;
    (void)s;
    (void)ev;
    ((reuse_state *)ud)->b_calls++;
}

static void on_count_c(loop *l, sock_t s, unsigned ev, void *ud)
{
    (void)l;
    (void)s;
    (void)ev;
    ((reuse_state *)ud)->c_calls++;
}

/* A closes B and opens a new socket, which the OS gives B's old number. */
static void on_a_reuses_b(loop *l, sock_t s, unsigned ev, void *ud)
{
    reuse_state *st = ud;
    sock_t p[2];
    (void)s;
    (void)ev;
    st->a_calls++;
    if (st->a_calls > 1)
        return;
    loop_remove(l, st->b);
    sock_close(st->b);
    if (sock_pair(p) != 0)
        return;
    st->c = p[0];
    st->c_peer = p[1];
    sock_send(st->c_peer, "x", 1);
    loop_add(l, st->c, LOOP_READ, on_count_c, st);
}

static void on_record(loop *l, sock_t s, unsigned ev, void *ud)
{
    (void)l;
    (void)s;
    ((reuse_state *)ud)->a_calls++;
    ((reuse_state *)ud)->last_ev = ev;
}

static void test_loop_lifetimes(void)
{
    loop *l = loop_new();
    reuse_state st;
    sock_t pa[2], pb[2];

    T_CASE("a socket closed and reused mid-dispatch gets no stale callback");
    memset(&st, 0, sizeof st);
    T_EQ_INT(sock_pair(pa), 0);
    T_EQ_INT(sock_pair(pb), 0);
    st.b = pb[0];
    st.b_peer = pb[1];
    sock_send(pa[1], "x", 1);
    sock_send(pb[1], "x", 1);
    loop_add(l, pa[0], LOOP_READ, on_a_reuses_b, &st);
    loop_add(l, st.b, LOOP_READ, on_count_b, &st);
    T_EQ_INT(loop_run_once(l, 1000), 1);
    T_EQ_INT(st.a_calls, 1);
    T_EQ_INT(st.b_calls, 0); /* B was ready but removed */
    T_EQ_INT(st.c_calls, 0); /* C (maybe B's number) waits for the next pass */
    loop_remove(l, pa[0]);
    T_EQ_INT(loop_run_once(l, 1000), 1);
    T_EQ_INT(st.b_calls, 0);
    T_EQ_INT(st.c_calls, 1);
    loop_remove(l, st.c);
    sock_close(st.c);
    sock_close(st.c_peer);
    sock_close(st.b_peer);
    sock_close(pa[0]);
    sock_close(pa[1]);

    T_CASE("a socket closed without loop_remove is dropped, not polled forever");
    memset(&st, 0, sizeof st);
    T_EQ_INT(sock_pair(pa), 0);
    loop_add(l, pa[0], LOOP_READ, on_record, &st);
    sock_close(pa[0]); /* the caller's bug: no loop_remove */
    if (strcmp(loop_backend(), "poll") == 0) {
        /* poll is told the descriptor is invalid: one error, then gone. */
        T_EQ_INT(loop_run_once(l, 100), 1);
        T_ASSERT(st.last_ev & LOOP_ERROR);
        T_EQ_INT(st.a_calls, 1);
    } else {
        /* epoll and kqueue forgot it when it was closed. */
        T_EQ_INT(loop_run_once(l, 50), 0);
        T_EQ_INT(st.a_calls, 0);
    }
    T_EQ_INT(loop_run_once(l, 0), 0);
    sock_close(pa[1]);

    T_CASE("a new socket with a stale entry's number works");
    memset(&st, 0, sizeof st);
    T_EQ_INT(sock_pair(pb), 0); /* usually reuses the numbers just closed */
    T_EQ_INT(loop_add(l, pb[0], LOOP_READ, on_record, &st), 0);
    T_EQ_INT(loop_run_once(l, 20), 0);
    sock_send(pb[1], "x", 1);
    T_EQ_INT(loop_run_once(l, 1000), 1);
    T_EQ_INT(st.a_calls, 1);
    T_ASSERT(st.last_ev & LOOP_READ);
    loop_remove(l, pb[0]);
    sock_close(pb[0]);
    sock_close(pb[1]);
    loop_free(l);
}

typedef struct {
    int calls;
    unsigned ev;
} ev_state;

static void on_ev(loop *l, sock_t s, unsigned ev, void *ud)
{
    ev_state *st = ud;
    (void)l;
    (void)s;
    st->calls++;
    st->ev |= ev;
}

/* Works for 4 ms on a part of its own, and looks where the loop thinks it is. */
typedef struct {
    unsigned part, was, back;
} part_state;

static void busy_us(long long us)
{
    long long t = loop_now_us();
    while (loop_now_us() - t < us)
        ;
}

static void on_part(loop *l, sock_t s, unsigned ev, void *ud)
{
    part_state *st = ud;
    char b[8];
    (void)ev;
    (void)sock_recv(s, b, sizeof b);
    st->was = loop_part(l, st->part);
    busy_us(4000);
    st->back = loop_part(l, st->was);
}

static void test_loop_times(void)
{
    loop *l = loop_new();
    loop_times a, b;
    part_state st;
    sock_t p[2];
    long long t0, t1;
    unsigned long long sum = 0;
    unsigned i;

    T_CASE("loop times: every moment belongs to one part");
    loop_get_times(NULL, &a);
    for (i = 0; i < LOOP_T_N; i++)
        T_ASSERT(a.us[i] == 0);
    T_EQ_INT(loop_part(NULL, LOOP_T_WEB), LOOP_T_OTHER);
    T_EQ_INT(sock_pair(p), 0);
    memset(&st, 0, sizeof st);
    st.part = LOOP_T_VOICE;
    loop_add(l, p[0], LOOP_READ, on_part, &st);
    loop_get_times(l, &a); /* counts from here */
    t0 = loop_now_us();
    T_EQ_INT(loop_run_once(l, 20), 0); /* nothing comes: it waits */
    sock_send(p[1], "x", 1);
    T_EQ_INT(loop_run_once(l, 1000), 1);
    T_EQ_INT(st.was, LOOP_T_OTHER);
    T_EQ_INT(st.back, LOOP_T_VOICE);
    T_EQ_INT(loop_part(l, LOOP_T_SNAPSHOT), LOOP_T_OTHER);
    busy_us(3000);
    T_EQ_INT(loop_run_once(l, 0), 0); /* only looks: that is part of the work */
    T_EQ_INT(loop_part(l, LOOP_T_OTHER), LOOP_T_SNAPSHOT);
    loop_get_times(l, &b);
    t1 = loop_now_us();
    T_EQ_INT(b.passes - a.passes, 3);
    T_ASSERT(b.us[LOOP_T_WAIT] - a.us[LOOP_T_WAIT] >= 15000);
    T_ASSERT(b.us[LOOP_T_VOICE] - a.us[LOOP_T_VOICE] >= 4000);
    T_ASSERT(b.us[LOOP_T_SNAPSHOT] - a.us[LOOP_T_SNAPSHOT] >= 3000);
    T_ASSERT(b.us[LOOP_T_RECEIVE] == 0);
    for (i = 0; i < LOOP_T_N; i++)
        sum += b.us[i] - a.us[i];
    T_ASSERT((long long)sum <= t1 - t0 + 1000 && (long long)sum >= 22000);

    T_CASE("loop times: each part has a name of its own");
    for (i = 0; i < LOOP_T_N; i++) {
        unsigned k;
        T_ASSERT(loop_part_name(i)[0] != '\0');
        for (k = 0; k < i; k++)
            T_ASSERT(strcmp(loop_part_name(i), loop_part_name(k)) != 0);
    }
    T_EQ_STR(loop_part_name(LOOP_T_N), "");
    loop_remove(l, p[0]);
    sock_close(p[0]);
    sock_close(p[1]);
    loop_free(l);
}

/* ---- a loop that sleeps for a long time ---- */

typedef struct {
    loop *l;
    int n;
    long long at_us, before;
} woke_state;

static void on_woke(void *ud, long long now_us)
{
    woke_state *w = ud;
    w->n++;
    w->at_us = now_us;
}

static void woke_first(loop *l, sock_t s, unsigned ev, void *ud)
{
    woke_state *w = ud;
    char b[8];
    (void)l;
    (void)ev;
    (void)sock_recv(s, b, sizeof b);
    w->before = w->n;
}

static void waker_thread(void *ud)
{
    thread_sleep_ms(50);
    loop_wake(ud);
}

#ifndef _WIN32
static loop *volatile signalled;
static volatile sig_atomic_t signals;
static void on_alarm(int sig)
{
    (void)sig;
    signals++;
    loop_wake(signalled);
}
#endif

static void test_loop_wake(void)
{
    loop *l = loop_new();
    thread_t t;
    long long t0;
    int i;

    T_CASE("loop wake: without loop_wakeable, and without a loop, nothing happens");
    loop_wake(NULL);
    loop_wake(l);
    T_EQ_INT(loop_wakeable(l), 0);
    T_EQ_INT(loop_wakeable(l), 0); /* once is enough */
    T_EQ_INT(loop_run_once(l, 0), 0);

    T_CASE("loop wake: another thread ends a long wait");
    T_EQ_INT(thread_start(&t, waker_thread, l), 0);
    t0 = loop_now_ms();
    (void)loop_run_once(l, 20000);
    T_ASSERT(loop_now_ms() - t0 < 10000);
    thread_join(t);

    T_CASE("loop wake: before the wait, it does not begin; many wakes are one, and errno stays");
#ifndef _WIN32
    errno = EDOM;
#endif
    for (i = 0; i < 100000; i++)
        loop_wake(l); /* more than any socket holds */
#ifndef _WIN32
    T_EQ_INT(errno, EDOM);
#endif
    t0 = loop_now_ms();
    (void)loop_run_once(l, 20000);
    T_ASSERT(loop_now_ms() - t0 < 10000);
    for (i = 0; i < 100 && loop_run_once(l, 0) > 0; i++) {
    }
    T_ASSERT(i < 100);
    t0 = loop_now_ms();
    T_EQ_INT(loop_run_once(l, 60), 0); /* asleep again */
    T_ASSERT(loop_now_ms() - t0 >= 40); /* Windows ends a wait up to a tick of 16 ms early */

#ifndef _WIN32
    T_CASE("loop wake: a signal, whether it comes in the wait or just before it");
    {
        struct sigaction sa, was;
        struct itimerval it, none;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = on_alarm;
        sa.sa_flags = SA_RESTART;
        sigaction(SIGALRM, &sa, &was);
        signalled = l;
        memset(&none, 0, sizeof none);
        for (i = 0; i < 40; i++) { /* the signal comes anywhere around the beginning of the wait */
            int had = signals;
            long long from = loop_now_us();
            it = none;
            it.it_value.tv_usec = 400;
            setitimer(ITIMER_REAL, &it, NULL);
            while (loop_now_us() - from < 380 + i)
                ;
            t0 = loop_now_ms();
            while (signals == had && loop_now_ms() - t0 < 10000)
                (void)loop_run_once(l, 20000);
            T_ASSERT(loop_now_ms() - t0 < 10000);
        }
        raise(SIGALRM);
        t0 = loop_now_ms();
        (void)loop_run_once(l, 20000);
        T_ASSERT(loop_now_ms() - t0 < 10000);
        setitimer(ITIMER_REAL, &none, NULL);
        signalled = NULL;
        sigaction(SIGALRM, &was, NULL);
    }
#endif
    loop_free(l);

    T_CASE("loop wake: what is to be done after a sleep comes before the first callback");
    {
        woke_state w;
        sock_t p[2];
        l = loop_new();
        memset(&w, 0, sizeof w);
        w.before = -1;
        T_EQ_INT(sock_pair(p), 0);
        loop_add(l, p[0], LOOP_READ, woke_first, &w);
        loop_on_woke(l, on_woke, &w);
        T_EQ_INT(loop_run_once(l, 5), 0); /* nothing came: all the same */
        T_EQ_INT(w.n, 1);
        sock_send(p[1], "x", 1);
        t0 = loop_now_us();
        T_EQ_INT(loop_run_once(l, 1000), 1);
        T_EQ_INT(w.n, 2);
        T_EQ_INT(w.before, 2);
        T_ASSERT(w.at_us >= t0 && w.at_us <= loop_now_us());
        loop_on_woke(l, NULL, NULL);
        T_EQ_INT(loop_run_once(l, 1), 0);
        T_EQ_INT(w.n, 2);
        loop_remove(l, p[0]);
        sock_close(p[0]);
        sock_close(p[1]);
        loop_free(l);
    }
}

static void test_loop_look(void)
{
    loop *l = loop_new();
    loop_times a, b;
    long long t, was;
    unsigned long long sum = 0;
    unsigned i;
    sock_t p[2];
    part_state st;

    T_CASE("loop time: one look serves until something is done");
    t = loop_look(l);
    busy_us(300);
    T_ASSERT(loop_time_us(l) == t); /* nobody told of any work */
    T_ASSERT(loop_last_us(l) == t);
    (void)loop_part(l, LOOP_T_WEB); /* begins with that look */
    T_ASSERT(loop_last_us(l) == t);
    busy_us(300);
    T_ASSERT(loop_last_us(l) == t);
    was = loop_time_us(l); /* work was done: looks again */
    T_ASSERT(was >= t + 300);
    (void)loop_part(l, LOOP_T_OTHER);
    T_ASSERT(loop_last_us(l) == was);
    T_ASSERT(loop_look(l) >= was);
    T_ASSERT(loop_time_us(NULL) >= was && loop_last_us(NULL) >= was && loop_look(NULL) >= was);

    T_CASE("loop time: a part that found nothing to do gives its look back");
    was = loop_look(l);
    T_EQ_INT(loop_part(l, LOOP_T_SEND), LOOP_T_OTHER);
    loop_part_none(l, LOOP_T_OTHER);
    T_ASSERT(loop_time_us(l) == was);
    T_EQ_INT(loop_part(l, LOOP_T_OTHER), LOOP_T_OTHER);
    loop_part_none(NULL, LOOP_T_OTHER);

    T_CASE("loop time: a part that asks for the time and works on has to look before the next one, or that gets its work");
    {
        loop_times from, z;
        (void)loop_look(l);
        (void)loop_part(l, LOOP_T_OTHER);
        loop_get_times(l, &from);
        (void)loop_time_us(l);
        busy_us(3000);
        (void)loop_look(l);
        (void)loop_part(l, LOOP_T_SWEATBOX);
        busy_us(2000);
        (void)loop_part(l, LOOP_T_INTEREST);
        (void)loop_part(l, LOOP_T_OTHER);
        loop_get_times(l, &z);
        T_ASSERT(z.us[LOOP_T_OTHER] - from.us[LOOP_T_OTHER] >= 3000);
        T_ASSERT(z.us[LOOP_T_SWEATBOX] - from.us[LOOP_T_SWEATBOX] >= 2000);
        T_ASSERT(z.us[LOOP_T_INTEREST] - from.us[LOOP_T_INTEREST] < 2000);
    }

    T_CASE("loop time: a wait ends with a look, which holds if nothing came");
    T_EQ_INT(sock_pair(p), 0);
    memset(&st, 0, sizeof st);
    st.part = LOOP_T_OTHER; /* works 4 ms without a word */
    loop_add(l, p[0], LOOP_READ, on_part, &st);
    t = loop_now_us();
    T_EQ_INT(loop_run_once(l, 5), 0);
    was = loop_time_us(l);
    T_ASSERT(was >= t + 4000 && was <= loop_now_us());
    busy_us(300);
    T_ASSERT(loop_time_us(l) == was);
    sock_send(p[1], "x", 1);
    t = loop_now_us();
    T_EQ_INT(loop_run_once(l, 1000), 1);
    T_ASSERT(loop_time_us(l) >= t + 4000);
    sock_send(p[1], "x", 1);
    (void)loop_look(l); /* in front of a wait that does not wait */
    t = loop_now_us();
    T_EQ_INT(loop_run_once(l, 0), 1);
    T_ASSERT(loop_time_us(l) >= t + 4000);

    T_CASE("loop time: all of it is still counted, once");
    was = loop_now_us(); /* a little more than what is counted, and t a little less, however busy the machine is */
    (void)loop_look(l);
    loop_get_times(l, &a);
    t = loop_now_us();
    for (i = 0; i < 20; i++) {
        (void)loop_look(l);
        (void)loop_part(l, LOOP_T_FSD);
        busy_us(200);
        (void)loop_part(l, LOOP_T_OTHER);
        (void)loop_time_us(l);
        (void)loop_run_once(l, 1);
        (void)loop_part(l, LOOP_T_WEB);
        loop_part_none(l, LOOP_T_OTHER);
        busy_us(100);
    }
    t = loop_now_us() - t;
    (void)loop_look(l);
    loop_get_times(l, &b);
    was = loop_now_us() - was;
    for (i = 0; i < LOOP_T_N; i++)
        sum += b.us[i] - a.us[i];
    T_ASSERT((long long)sum <= was && (long long)sum >= t);
    T_ASSERT(b.us[LOOP_T_FSD] - a.us[LOOP_T_FSD] >= 4000);
    loop_remove(l, p[0]);
    sock_close(p[0]);
    sock_close(p[1]);
    loop_free(l);
}

#define MANY 200

static void test_loop_events(void)
{
    loop *l = loop_new();
    ev_state st, many[MANY];
    sock_t p[2], pairs[MANY][2];
    char b;
    int i, n, want = 0, got = 0;

    T_CASE("read and write readiness arrive in one callback per pass");
    memset(&st, 0, sizeof st);
    T_EQ_INT(sock_pair(p), 0);
    sock_send(p[1], "x", 1);
    T_EQ_INT(loop_add(l, p[0], LOOP_READ | LOOP_WRITE, on_ev, &st), 0);
    T_EQ_INT(loop_run_once(l, 1000), 1);
    T_EQ_INT(st.calls, 1);
    T_EQ_INT(st.ev, LOOP_READ | LOOP_WRITE);
    /* Level-triggered: still ready, reported again. */
    T_EQ_INT(loop_run_once(l, 1000), 1);
    T_EQ_INT(st.calls, 2);

    T_CASE("loop_set_events narrows, stops and resumes callbacks");
    memset(&st, 0, sizeof st);
    T_EQ_INT(loop_set_events(l, p[0], LOOP_READ), 0);
    T_EQ_INT(loop_run_once(l, 1000), 1);
    T_EQ_INT(st.ev, LOOP_READ);
    T_EQ_INT(loop_set_events(l, p[0], 0), 0);
    T_EQ_INT(loop_run_once(l, 20), 0);
    memset(&st, 0, sizeof st);
    T_EQ_INT(loop_set_events(l, p[0], LOOP_WRITE), 0);
    T_EQ_INT(loop_run_once(l, 1000), 1);
    T_EQ_INT(st.ev, LOOP_WRITE);
    T_ASSERT(loop_set_events(l, p[1], LOOP_READ) != 0); /* not registered */

    T_CASE("a hang-up is reported as readable");
    T_EQ_INT(sock_recv(p[0], &b, 1), 1);
    T_EQ_INT(loop_set_events(l, p[0], LOOP_READ), 0);
    T_EQ_INT(loop_run_once(l, 20), 0);
    sock_close(p[1]);
    memset(&st, 0, sizeof st);
    T_EQ_INT(loop_run_once(l, 1000), 1);
    T_ASSERT(st.ev & LOOP_READ);
    T_EQ_INT(sock_recv(p[0], &b, 1), 0);
    loop_remove(l, p[0]);
    sock_close(p[0]);
    T_EQ_INT(loop_run_once(l, 0), 0);

    T_CASE("only the ready sockets among many get callbacks");
    memset(many, 0, sizeof many);
    for (i = 0; i < MANY; i++) {
        T_EQ_INT(sock_pair(pairs[i]), 0);
        T_EQ_INT(loop_add(l, pairs[i][0], LOOP_READ, on_ev, &many[i]), 0);
    }
    T_EQ_INT(loop_run_once(l, 20), 0);
    for (i = 0; i < MANY; i += 7) {
        sock_send(pairs[i][1], "x", 1);
        want++;
    }
    for (n = 0; n < 50 && got < want; n++)
        got += loop_run_once(l, 100);
    T_EQ_INT(got, want);
    for (i = 0; i < MANY; i++)
        T_EQ_INT(many[i].calls, i % 7 == 0 ? 1 : 0);
    /* Remove every other one; the rest still work. */
    for (i = 0; i < MANY; i += 2) {
        loop_remove(l, pairs[i][0]);
        sock_recv(pairs[i][0], &b, 1);
    }
    memset(many, 0, sizeof many);
    for (i = 0; i < MANY; i++)
        sock_send(pairs[i][1], "y", 1);
    for (n = 0, got = 0; n < 50 && got < MANY / 2 + (MANY / 2 + 6) / 7; n++) {
        int r = loop_run_once(l, 100);
        /* Drain what was reported so it is not reported again. */
        for (i = 1; i < MANY; i += 2)
            while (many[i].calls > 0 && sock_recv(pairs[i][0], &b, 1) > 0)
                ;
        if (r == 0)
            break;
        got += r;
    }
    for (i = 0; i < MANY; i++)
        T_ASSERT(i % 2 == 0 ? many[i].calls == 0 : many[i].calls >= 1);
    for (i = 0; i < MANY; i++) {
        loop_remove(l, pairs[i][0]);
        sock_close(pairs[i][0]);
        sock_close(pairs[i][1]);
    }
    T_EQ_INT(loop_run_once(l, 0), 0);
    loop_free(l);
}

typedef struct {
    job base; /* must be first */
    workers *w;
    int *delivered, *chained;
} chain_job;

static void chain_run(job *j) { (void)j; }

static void chain_done2(job *j)
{
    chain_job *c = (chain_job *)j;
    (*c->chained)++;
    free(c);
}

/* A completion that queues follow-up work, as a handler might. */
static void chain_done(job *j)
{
    chain_job *c = (chain_job *)j;
    chain_job *next = calloc(1, sizeof *next);
    (*c->delivered)++;
    if (next != NULL) {
        next->base.run = chain_run;
        next->base.done = chain_done2;
        next->chained = c->chained;
        workers_submit(c->w, &next->base);
    }
    free(c);
}

static void test_workers_stop_in_flight(void)
{
    loop *l = loop_new();
    workers *w = workers_start(l, 8);
    int delivered = 0, chained = 0, i, n = 2000;
    T_CASE("workers_stop with jobs in flight delivers each exactly once");
    T_ASSERT(w != NULL);
    if (w == NULL) {
        loop_free(l);
        return;
    }
    for (i = 0; i < n; i++) {
        chain_job *c = calloc(1, sizeof *c);
        c->base.run = chain_run;
        c->base.done = chain_done;
        c->w = w;
        c->delivered = &delivered;
        c->chained = &chained;
        workers_submit(w, &c->base);
        if (i % 500 == 0)
            loop_run_once(l, 0); /* deliver some while others still run */
    }
    workers_stop(w); /* the rest, plus their follow-ups, complete here */
    T_EQ_INT(delivered, n);
    T_EQ_INT(chained, n);
    loop_free(l);
}

static void test_listen_addr(void)
{
    static const char *bad[] = {"8000", ":", "127.0.0.1:", ":http", ":99999", ":65536", ":-1", ":+80",
                                ": 80", ":80 ", ":0x10", "[]:0", "[::1]0", "[::1", "::1:0", "fe80::1:80",
                                "127.0.0.1:0:0"};
    size_t i;
    sock_t s;
    int port = 0;
    T_CASE("sock_listen refuses malformed addresses");
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        s = sock_listen(bad[i], 4, NULL);
        if (s != SOCK_INVALID) {
            t_fail(__FILE__, __LINE__, "sock_listen(\"%s\") succeeded", bad[i]);
            sock_close(s);
        }
        t_checks++;
    }
    T_CASE("sock_listen accepts host:port and :port");
    s = sock_listen("127.0.0.1:0", 4, &port);
    T_ASSERT(s != SOCK_INVALID && port > 0);
    sock_close(s);
    s = sock_listen(":0", 4, &port);
    T_ASSERT(s != SOCK_INVALID && port > 0);
    sock_close(s);
}

static void on_flag(loop *l, sock_t s, unsigned ev, void *ud)
{
    (void)l;
    (void)s;
    *(unsigned *)ud |= ev;
}

/* Wait up to ms for s to become readable (portable: uses the loop). */
static int wait_readable(sock_t s, int ms)
{
    loop *l = loop_new();
    unsigned ev = 0;
    loop_add(l, s, LOOP_READ, on_flag, &ev);
    loop_run_once(l, ms);
    loop_free(l);
    return (ev & LOOP_READ) != 0;
}

static sock_t connect6(int port)
{
    struct sockaddr_in6 sa;
    sock_t s = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
    memset(&sa, 0, sizeof sa);
    sa.sin6_family = AF_INET6;
    sa.sin6_port = htons((unsigned short)port);
    ((uint8_t *)&sa.sin6_addr)[15] = 1; /* ::1 */
    if (s != SOCK_INVALID && connect(s, (struct sockaddr *)&sa, (int)sizeof sa) != 0) {
        sock_close(s);
        s = SOCK_INVALID;
    }
    return s;
}

static void test_ip_same(void)
{
    T_CASE("one address in several spellings");
    T_ASSERT(sock_ip_same("10.0.0.1", "10.0.0.1") && !sock_ip_same("10.0.0.1", "10.0.0.2"));
    T_ASSERT(sock_ip_same("2001:db8::a", "2001:0DB8:0::000A") && !sock_ip_same("2001:db8::a", "2001:db8::b"));
    T_ASSERT(sock_ip_same("127.0.0.1", "::1") && sock_ip_same("::1", "127.0.0.2"));
    T_ASSERT(!sock_ip_same("127.0.0.1", "10.0.0.1") && !sock_ip_same("::1", "::2") && !sock_ip_same("", "::1"));
}

static void test_dual_stack(void)
{
    static const char *const any[] = {"[::]:0", ":0"};
    char addr[32];
    int i, k, port = 0;
    sock_t l = sock_listen(any[0], 4, &port);
    if (l == SOCK_INVALID) {
        fprintf(stderr, "net: this computer has no IPv6, a test is left out\n");
        return;
    }
    sock_close(l);
    for (i = 0; i < 2; i++) {
        T_CASE(i == 0 ? "[::] listens on both families and reports IPv4 peers as IPv4" : "so does a port alone");
        l = sock_listen(any[i], 4, &port);
        T_ASSERT(l != SOCK_INVALID);
        for (k = 0; k < 2; k++) {
            sock_t c = k == 0 ? sock_connect_loopback(port) : connect6(port), a = SOCK_INVALID;
            char ip[64] = "";
            T_ASSERT(c != SOCK_INVALID);
            if (wait_readable(l, 2000))
                a = sock_accept(l, ip, sizeof ip);
            T_ASSERT(a != SOCK_INVALID);
            T_EQ_STR(ip, k == 0 ? "127.0.0.1" : "::1");
            sock_close(a);
            sock_close(c);
        }
        sock_close(l);
    }
    T_CASE("a port that another program has for IPv4 is taken");
    l = sock_listen("0.0.0.0:0", 4, &port);
    T_ASSERT(l != SOCK_INVALID);
    snprintf(addr, sizeof addr, ":%d", port);
    T_ASSERT(sock_listen(addr, 4, NULL) == SOCK_INVALID);
    snprintf(addr, sizeof addr, "[::]:%d", port);
    T_ASSERT(sock_listen(addr, 4, NULL) == SOCK_INVALID);
    sock_close(l);
}

static void test_ip_group(void)
{
    char out[64];
    T_CASE("sock_ip_group: IPv4 as is, IPv6 by /64");
    sock_ip_group("192.0.2.7", out, sizeof out);
    T_EQ_STR(out, "192.0.2.7");
    sock_ip_group("2001:db8:1:2:3:4:5:6", out, sizeof out);
    T_EQ_STR(out, "2001:db8:1:2::/64");
    sock_ip_group("2001:db8:1:2:ffff:ffff:ffff:ffff", out, sizeof out);
    T_EQ_STR(out, "2001:db8:1:2::/64");
    sock_ip_group("::ffff:192.0.2.9", out, sizeof out);
    T_EQ_STR(out, "192.0.2.9"); /* mapped IPv4 keeps its own key */
    sock_ip_group("::ffff:198.51.100.1", out, sizeof out);
    T_EQ_STR(out, "198.51.100.1");
    sock_ip_group("not-an-ip", out, sizeof out);
    T_EQ_STR(out, "not-an-ip");
    sock_ip_group("192.0.2.7", out, 4);
    T_EQ_STR(out, "192");
}

#ifndef _WIN32
static int readable_now(sock_t s)
{
    struct pollfd p;
    p.fd = s;
    p.events = POLLIN;
    p.revents = 0;
    return poll(&p, 1, 0) > 0 && (p.revents & POLLIN);
}

/* Linux keeps a connection queued when accept() fails with EMFILE, so the
 * listener stays readable and a poll loop spins at 100% CPU, starving the
 * other listener. sock_accept must drop that connection instead. */
static void test_accept_emfile(void)
{
    struct rlimit old, low;
    int port = 0, i, n = 0, fds[256], got_eof = 0;
    sock_t l = sock_listen("127.0.0.1:0", 8, &port), c, a;
    char ip[64], b;
    T_CASE("accept out of descriptors drops the connection (no spin)");
    T_ASSERT(l != SOCK_INVALID);
    c = sock_connect_loopback(port);
    T_ASSERT(c != SOCK_INVALID);
    for (i = 0; i < 100 && !readable_now(l); i++)
        poll(NULL, 0, 10);
    T_ASSERT(readable_now(l));
    if (getrlimit(RLIMIT_NOFILE, &old) != 0)
        return;
    /* Lower the soft limit just above what is open, then use up the rest. */
    low = old;
    low.rlim_cur = (rlim_t)(dup(0) + 4);
    close((int)low.rlim_cur - 4);
    T_EQ_INT(setrlimit(RLIMIT_NOFILE, &low), 0);
    while (n < 256) {
        int fd = dup(0);
        if (fd < 0)
            break;
        fds[n++] = fd;
    }
    T_ASSERT(n < 256);
    a = sock_accept(l, ip, sizeof ip);
    T_ASSERT(a == SOCK_INVALID);
    T_ASSERT(!readable_now(l)); /* the queued connection was consumed */
    while (n > 0)
        close(fds[--n]);
    T_EQ_INT(setrlimit(RLIMIT_NOFILE, &old), 0);
    sock_set_nonblocking(c);
    for (i = 0; i < 100; i++) {
        long r = sock_recv(c, &b, 1);
        if (r == 0 || r == -2) {
            got_eof = 1;
            break;
        }
        poll(NULL, 0, 10);
    }
    T_ASSERT(got_eof); /* the client was told, not left hanging */
    T_CASE("accept works again once descriptors are free");
    sock_close(c);
    c = sock_connect_loopback(port);
    for (i = 0, a = SOCK_INVALID; i < 100 && a == SOCK_INVALID; i++) {
        a = sock_accept(l, ip, sizeof ip);
        if (a == SOCK_INVALID)
            poll(NULL, 0, 10);
    }
    T_ASSERT(a != SOCK_INVALID);
    sock_close(a);
    sock_close(c);
    sock_close(l);
}

/* Even with SIGPIPE back at its default, a send to a closed peer must fail
 * with an error, not kill the process. */
static void test_no_sigpipe(void)
{
    sock_t p[2];
    long r = 0;
    int i;
    char big[4096];
    T_CASE("send to a closed peer does not raise SIGPIPE");
    T_EQ_INT(sock_pair(p), 0);
    sock_close(p[0]);
    signal(SIGPIPE, SIG_DFL);
    memset(big, 'x', sizeof big);
    for (i = 0; i < 64 && r >= 0; i++)
        r = sock_send(p[1], big, sizeof big);
    signal(SIGPIPE, SIG_IGN);
    T_EQ_INT(r, -2);
    sock_close(p[1]);
}
#endif

/* Read everything waiting on s into dst (up to cap); returns the bytes read. */
static size_t drain_into(sock_t s, char *dst, size_t cap)
{
    size_t got = 0;
    for (;;) {
        long r = sock_recv(s, dst + got, cap - got);
        if (r <= 0 || got + (size_t)r >= cap)
            return got + (r > 0 ? (size_t)r : 0u);
        got += (size_t)r;
    }
}

/* Fork-join writes: every item gets a result, a full socket reports how
 * much it took and returns at once, a dead peer reports an error, and the
 * rest arrive whole. Run with helpers and with none, and repeatedly, so the
 * helpers see many batches (and TSan sees the hand-offs). */
static void test_sendpool(void)
{
    enum { N = 24, BIG = 4 * 1024 * 1024 };
    sock_t pairs[N][2];
    send_item items[N];
    char *big = malloc(BIG), *rx = malloc(BIG);
    unsigned helpers;
    int i, round, ok, full;

    T_CASE("sendpool: batches with and without helpers, a full socket and a dead peer");
    if (big == NULL || rx == NULL) {
        T_ASSERT(0);
        free(big);
        free(rx);
        return;
    }
    for (i = 0; i < BIG; i++)
        big[i] = (char)('a' + i % 26);
    for (helpers = 0; helpers <= 3; helpers += 3) {
        sendpool *p = sendpool_start(helpers);
        T_ASSERT(p != NULL);
        if (p == NULL)
            break;
        T_EQ_INT((int)sendpool_helpers(p), 0);
        sendpool_fill(p);
        T_EQ_INT((int)sendpool_helpers(p), (int)helpers);
        T_EQ_INT((int)sendpool_max(p), (int)helpers);
        sendpool_set_min_batch(p, 1);
        for (i = 0; i < N; i++)
            T_EQ_INT(sock_pair(pairs[i]), 0);
        /* pairs[0]: nobody reads; pairs[1]: the peer is gone. */
        sock_abort(pairs[1][1]);
        ok = 1;
        full = 0;
        for (round = 0; round < 50; round++) {
            char line[64];
            int n = snprintf(line, sizeof line, "round %02d\r\n", round);
            for (i = 0; i < N; i++) {
                items[i].sock = pairs[i][0];
                items[i].p = i == 0 ? big : line;
                items[i].len = i == 0 ? (size_t)BIG : (size_t)n;
                items[i].ud = &pairs[i];
                items[i].sent = 12345;
                items[i].status = 99;
            }
            sendpool_run(p, items, N);
            /* 4 MB a round into a socket nobody reads: it fills. Winsock
             * may take one whole send into its buffer first; POSIX stops
             * inside the first. */
#ifndef _WIN32
            if (round == 0)
                T_EQ_INT(items[0].status, SEND_FULL);
#endif
            if (items[0].status == SEND_FULL) {
                full++;
                T_ASSERT(items[0].sent < (size_t)BIG);
            } else if (items[0].status != SEND_DONE || items[0].sent != (size_t)BIG) {
                ok = 0;
            }
            T_ASSERT(items[0].ud == &pairs[0]);
            T_EQ_INT(items[1].status, SEND_ERROR);
            for (i = 2; i < N; i++) {
                char got[64];
                size_t k = drain_into(pairs[i][1], got, sizeof got);
                if (items[i].status != SEND_DONE || items[i].sent != (size_t)n || k != (size_t)n ||
                    memcmp(got, line, (size_t)n) != 0)
                    ok = 0;
            }
        }
        T_ASSERT(ok);
        T_ASSERT(full > 0);
        /* The reader that was stalled sees an intact prefix. */
        {
            size_t k = drain_into(pairs[0][1], rx, BIG);
            T_ASSERT(k > 0 && memcmp(rx, big, k < 4096 ? k : 4096) == 0);
        }
        /* NULL pool and empty batches are fine. */
        sendpool_run(p, items, 0);
        sendpool_run(NULL, items, 0);
        for (i = 0; i < N; i++) {
            sock_close(pairs[i][0]);
            if (i != 1)
                sock_close(pairs[i][1]);
        }
        sendpool_stop(p);
    }
    free(big);
    free(rx);
}

/* Generic fork-join: every task runs exactly once, each worker index is used
 * by one thread at a time, and the caller sees every result after fj_run. */
typedef struct {
    int *hits;
    unsigned *owner; /* worker that ran each task */
    int busy[FJ_MAX_HELPERS + 1];
    int overlap;
} fj_ctx;

static void fj_task(void *vctx, size_t a, size_t b, unsigned worker)
{
    fj_ctx *c = vctx;
    size_t i;
    if (worker > FJ_MAX_HELPERS) {
        c->overlap = 1;
        return;
    }
    if (c->busy[worker]++ != 0)
        c->overlap = 1; /* two threads with one index */
    for (i = a; i < b; i++) {
        c->hits[i]++;
        c->owner[i] = worker;
    }
    c->busy[worker]--;
}

static void test_fjpool(void)
{
    enum { N = 5000 };
    static int hits[N];
    static unsigned owner[N];
    unsigned helpers;
    T_CASE("fjpool: every task once, distinct worker indices, NULL pool inline");
    for (helpers = 0; helpers <= 4; helpers += 2) {
        fjpool *p = fj_start(helpers);
        fj_ctx c;
        int round, ok = 1;
        size_t i;
        T_ASSERT(p != NULL);
        T_EQ_INT((int)fj_helpers(p), 0);
        fj_fill(p);
        T_EQ_INT((int)fj_helpers(p), (int)helpers);
        T_EQ_INT((int)fj_max(p), (int)helpers);
        for (round = 0; round < 40; round++) {
            memset(&c, 0, sizeof c);
            memset(hits, 0, sizeof hits);
            c.hits = hits;
            c.owner = owner;
            fj_run(p, fj_task, &c, N, round % 2 ? 1u : 16u);
            for (i = 0; i < N; i++)
                if (hits[i] != 1 || owner[i] > helpers)
                    ok = 0;
            if (c.overlap)
                ok = 0;
        }
        T_ASSERT(ok);
        fj_run(p, fj_task, &c, 0, 1); /* empty: nothing runs */
        fj_stop(p);
    }
    {
        fj_ctx c;
        memset(&c, 0, sizeof c);
        memset(hits, 0, sizeof hits);
        c.hits = hits;
        c.owner = owner;
        fj_run(NULL, fj_task, &c, 10, 1);
        T_EQ_INT(hits[9], 1);
        T_EQ_INT(owner[0], 0);
    }
    T_ASSERT(fj_auto_helpers(7) <= 7);
    T_EQ_INT(fj_auto_helpers(0), 0);
}

void suite_net(void)
{
    T_CASE("sock_global_init");
    T_EQ_INT(sock_global_init(), 0);
    test_loop_echo();
    test_workers();
    test_workers_stop_in_flight();
    test_gate();
    test_gate_runs();
    test_gate_looks();
    test_gate_fair();
    test_fjpool();
    test_sendpool();
    test_loop_lifetimes();
    test_loop_events();
    test_loop_times();
    test_loop_wake();
    test_loop_look();
    test_listen_addr();
    test_dual_stack();
    test_ip_same();
    test_ip_group();
#ifndef _WIN32
    test_accept_emfile();
    test_no_sigpipe();
#endif
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* When threads start and leave (net/workers.h, net/fjpool.h), with the time
 * told by the tests; how busy the loop is; the quota for the CPU. */

#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "harness.h"
#include "suites.h"

#include "net/loop.h"
#include "net/loop_time.h"
#include "core/thread.h"
#include "net/fjpool.h"
#include "net/sendpool.h"
#include "net/workers.h"

/* ---- jobs that last until they are told to end ------------------------------- */

#define NACT 16

typedef struct stage stage;
typedef struct {
    job base; /* must be first */
    stage *s;
    int id;
} act;

struct stage {
    loop *l;
    workers *w;
    mutex_t mu;
    cond_t cv;
    int began[2 * NACT], nbegan; /* the ids of the first, in the order they began; how many began */
    int may_end[NACT];
    int done;                    /* loop thread */
    act a[NACT];
};

static void act_run(job *j)
{
    act *a = (act *)j;
    stage *s = a->s;
    mutex_lock(&s->mu);
    if (s->nbegan < 2 * NACT)
        s->began[s->nbegan] = a->id;
    s->nbegan++;
    while (!s->may_end[a->id])
        cond_wait(&s->cv, &s->mu);
    mutex_unlock(&s->mu);
}

static void act_done(job *j) { ((act *)j)->s->done++; }

static void stage_open_on(stage *s, unsigned max, unsigned cpus)
{
    int i;
    memset(s, 0, sizeof *s);
    mutex_init(&s->mu);
    cond_init(&s->cv);
    s->l = loop_new();
    s->w = workers_start_on(s->l, max, cpus);
    T_ASSERT(s->w != NULL);
    for (i = 0; i < NACT; i++) {
        s->a[i].base.run = act_run;
        s->a[i].base.done = act_done;
        s->a[i].s = s;
        s->a[i].id = i;
    }
}

static void stage_open(stage *s, unsigned max) { stage_open_on(s, max, thread_cpu_count()); }

static void submit(stage *s, int id)
{
    s->may_end[id] = 0;
    workers_submit(s->w, &s->a[id].base);
}

/* A password check. */
static void submit_check(stage *s, int id)
{
    s->a[id].base.no_grow = 1;
    submit(s, id);
}

static void let_end(stage *s, int id)
{
    mutex_lock(&s->mu);
    s->may_end[id] = 1;
    cond_broadcast(&s->cv);
    mutex_unlock(&s->mu);
}

static void stage_close(stage *s)
{
    int i;
    for (i = 0; i < NACT; i++)
        let_end(s, i);
    workers_stop(s->w);
    loop_free(s->l);
    cond_destroy(&s->cv);
    mutex_destroy(&s->mu);
}

static int began(stage *s)
{
    int n;
    mutex_lock(&s->mu);
    n = s->nbegan;
    mutex_unlock(&s->mu);
    return n;
}

static workers_stats stats(stage *s)
{
    workers_stats st;
    workers_get_stats(s->w, &st);
    return st;
}

/* Real time, for what threads do by themselves: until it is so, or 10 s. */
#define UNTIL(s, cond)                              \
    do {                                            \
        int i_;                                     \
        for (i_ = 0; i_ < 10000 && !(cond); i_++)   \
            loop_run_once((s)->l, 1);               \
        T_ASSERT(cond);                             \
    } while (0)

/* Nothing comes of it, however long one waits (a few ms are enough to catch a
 * pool that does it at once). */
#define STAYS(s, cond)                              \
    do {                                            \
        int i_;                                     \
        for (i_ = 0; i_ < 5; i_++)                  \
            loop_run_once((s)->l, 1);               \
        T_ASSERT(cond);                             \
    } while (0)

static void test_grow(void)
{
    static stage s;
    long long t = 1000;
    stage_open(&s, 3);
    T_CASE("workers: no thread before the first job, and no deadline");
    T_EQ_INT(stats(&s).threads, 0);
    T_EQ_INT(stats(&s).max, 3);
    workers_tick(s.w, t);
    T_EQ_INT(workers_wait_ms(s.w, t, -1), -1);
    T_EQ_INT(workers_wait_ms(s.w, t, 250), 250);

    T_CASE("workers: the first job starts the first thread");
    submit(&s, 0);
    T_EQ_INT(stats(&s).threads, 1);
    UNTIL(&s, began(&s) == 1);
    T_EQ_INT(workers_wait_ms(s.w, t, 250), 250);

    T_CASE("workers: another one when all are busy and a job has waited 20 ms, without a new job");
    submit(&s, 1);
    T_EQ_INT(stats(&s).threads, 1);
    T_EQ_INT(workers_wait_ms(s.w, t, 250), 20);
    T_EQ_INT(workers_wait_ms(s.w, t, 5), 5);
    workers_tick(s.w, t + 19);
    T_EQ_INT(stats(&s).threads, 1);
    T_EQ_INT(workers_wait_ms(s.w, t + 19, 250), 1);
    workers_tick(s.w, t + 20);
    T_EQ_INT(stats(&s).threads, 2);
    UNTIL(&s, began(&s) == 2);
    T_EQ_INT(s.began[1], 1);

    T_CASE("workers: one at a time, and at most as many as allowed");
    submit(&s, 2);
    submit(&s, 3);
    submit(&s, 4);
    t += 21;
    workers_tick(s.w, t);
    workers_tick(s.w, t + 20);
    T_EQ_INT(stats(&s).threads, 3);
    UNTIL(&s, began(&s) == 3);
    for (t += 21; t < 3000; t += 10)
        workers_tick(s.w, t);
    T_EQ_INT(stats(&s).threads, 3);
    T_EQ_INT(stats(&s).queued, 2);
    T_ASSERT(workers_wait_ms(s.w, t, 250) == 250); /* nothing to be done about it */

    T_CASE("workers: the next one only as much later, however long the jobs have waited");
    stage_close(&s);
    T_EQ_INT(s.done, 5);
    stage_open(&s, 4);
    submit(&s, 0);
    UNTIL(&s, began(&s) == 1);
    submit(&s, 1);
    submit(&s, 2);
    workers_tick(s.w, 1000);
    workers_tick(s.w, 5000);
    T_EQ_INT(stats(&s).threads, 2);
    UNTIL(&s, began(&s) == 2);
    workers_tick(s.w, 5001);
    T_EQ_INT(stats(&s).threads, 2);
    T_EQ_INT(workers_wait_ms(s.w, 5001, 250), 19);
    workers_tick(s.w, 5020);
    T_EQ_INT(stats(&s).threads, 3);
    stage_close(&s);
    T_EQ_INT(s.done, 3);
}

static void test_leave(void)
{
    static stage s;
    long long t = 1000, end;
    int i;
    T_CASE("workers: threads leave after a quiet minute, one after the other");
    stage_open(&s, 4);
    for (i = 0; i < 4; i++) {
        submit(&s, i);
        workers_tick(s.w, t);
        workers_tick(s.w, t += 20);
        UNTIL(&s, began(&s) == i + 1);
    }
    T_EQ_INT(stats(&s).threads, 4);
    workers_tick(s.w, t += 100);
    end = t;
    workers_tick(s.w, t += 100); /* all were busy until now */
    end = t;
    for (i = 0; i < 4; i++)
        let_end(&s, i);
    UNTIL(&s, s.done == 4);
    workers_tick(s.w, end + 100);
    T_EQ_INT(workers_wait_ms(s.w, end + 100, 250), 250);
    T_EQ_INT(workers_wait_ms(s.w, end + 100, -1), 59900);
    workers_tick(s.w, end + 59999);
    STAYS(&s, stats(&s).threads == 4);
    for (i = 3; i >= 0; i--) {
        T_EQ_INT(workers_wait_ms(s.w, end + 60000, -1), 0);
        workers_tick(s.w, end + 60000);
        UNTIL(&s, stats(&s).threads == (unsigned)i);
    }

    T_CASE("workers: a pool without threads needs nothing, and its slots are used again");
    T_EQ_INT(workers_wait_ms(s.w, end + 60001, -1), -1);
    STAYS(&s, loop_run_once(s.l, 0) == 0);
    t = end + 100000;
    for (i = 5; i < 9; i++) {
        submit(&s, i);
        workers_tick(s.w, t);
        workers_tick(s.w, t += 20);
        UNTIL(&s, began(&s) == i);
    }
    T_EQ_INT(stats(&s).threads, 4);
    for (i = 5; i < 9; i++)
        let_end(&s, i);
    UNTIL(&s, s.done == 8);

    T_CASE("workers: those that the work does not need leave, the first stays while there is any");
    for (i = 0; i < 90; i++) { /* a job every second */
        submit(&s, 0);
        let_end(&s, 0);
        UNTIL(&s, s.done == 9 + i);
        workers_tick(s.w, t += 1000);
        loop_run_once(s.l, 1);
    }
    UNTIL(&s, stats(&s).threads == 1);
    workers_tick(s.w, t + 30000);
    STAYS(&s, stats(&s).threads == 1);
    stage_close(&s);
}

static void test_rest(void)
{
    static stage s;
    int i;
    T_CASE("workers: at rest, all without work leave at once");
    stage_open(&s, 3);
    for (i = 0; i < 3; i++) {
        submit(&s, i);
        workers_tick(s.w, 1000 + 40 * i);
        workers_tick(s.w, 1020 + 40 * i);
        UNTIL(&s, began(&s) == i + 1);
    }
    let_end(&s, 1);
    let_end(&s, 2);
    UNTIL(&s, s.done == 2 && stats(&s).running == 1);
    workers_rest(s.w);
    workers_rest(s.w); /* the same ones, not more */
    UNTIL(&s, stats(&s).threads == 1);
    STAYS(&s, stats(&s).running == 1);
    T_CASE("workers: the one that worked leaves when it is asked again");
    let_end(&s, 0);
    UNTIL(&s, s.done == 3 && stats(&s).running == 0);
    STAYS(&s, stats(&s).threads == 1);
    workers_rest(s.w);
    UNTIL(&s, stats(&s).threads == 0);
    T_EQ_INT(workers_wait_ms(s.w, 2000, -1), -1);
    T_CASE("workers: a job that comes while they leave is done");
    for (i = 0; i < 200; i++) {
        submit(&s, 0);
        let_end(&s, 0);
        if (i % 2)
            loop_run_once(s.l, 0);
        workers_rest(s.w);
        UNTIL(&s, s.done == 4 + i);
        workers_rest(s.w);
    }
    workers_rest(NULL);
    workers_tick(NULL, 1);
    T_EQ_INT(workers_wait_ms(NULL, 1, 77), 77);
    stage_close(&s);
}

static void test_no_thread(void)
{
    static stage s;
    T_CASE("workers: if the system gives no thread at all, the caller does the job");
    stage_open(&s, 4);
    thread_start_allow(0);
    s.may_end[0] = 1;
    workers_submit(s.w, &s.a[0].base);
    T_EQ_INT(began(&s), 1);
    T_EQ_INT(s.done, 0); /* done() comes from the loop, as always */
    UNTIL(&s, s.done == 1);
    T_EQ_INT(stats(&s).threads, 0);

    T_CASE("workers: but not one that may take long: that one is left out");
    T_EQ_INT(workers_try_submit(s.w, &s.a[1].base), -1);
    T_EQ_INT(began(&s), 1);
    T_EQ_INT((long long)stats(&s).submitted, 1);
    T_EQ_INT(stats(&s).queued, 0);

    T_CASE("workers: if it gives no other, those there are do the jobs, and it is asked again a second later");
    thread_start_allow(1);
    submit(&s, 1);
    UNTIL(&s, began(&s) == 2);
    submit(&s, 2);
    workers_tick(s.w, 1000);
    workers_tick(s.w, 1020);
    T_EQ_INT(stats(&s).threads, 1);
    T_EQ_INT(workers_wait_ms(s.w, 1020, 5000), 1000);
    thread_start_allow(-1);
    workers_tick(s.w, 2019);
    T_EQ_INT(stats(&s).threads, 1);
    workers_tick(s.w, 2020);
    T_EQ_INT(stats(&s).threads, 2);
    UNTIL(&s, began(&s) == 3);
    submit(&s, 3);
    thread_start_allow(0);
    workers_tick(s.w, 3000);
    workers_tick(s.w, 3020);
    let_end(&s, 1);
    UNTIL(&s, began(&s) == 4);
    thread_start_allow(-1);
    stage_close(&s);
    T_EQ_INT(s.done, 4);
}

static void test_stop(void)
{
    static stage s;
    int i, round;
    T_CASE("workers: stopped while threads start and leave, every job is done once");
    for (round = 0; round < 40; round++) {
        stage_open(&s, 4);
        for (i = 0; i < 8; i++) {
            s.may_end[i] = 1;
            s.a[i].base.no_grow = i % 3 == 0;
            workers_submit(s.w, &s.a[i].base);
            workers_tick(s.w, 1000 + 25 * i);
        }
        if (round % 4 == 1)
            workers_rest(s.w);
        if (round % 4 == 2) {
            UNTIL(&s, s.done == 8);
            workers_rest(s.w);
        }
        stage_close(&s);
        T_EQ_INT(s.done, 8);
        T_EQ_INT(s.nbegan, 8);
    }
}

/* Password checks (no_grow). */
/* Of six checks that come at once at that time, n begin; then all end. */
static void checks_at_once(stage *s, long long now, int n)
{
    int i, had;
    workers_tick(s->w, now);
    mutex_lock(&s->mu);
    s->nbegan = 0;
    mutex_unlock(&s->mu);
    had = s->done;
    for (i = 0; i < 6; i++)
        submit_check(s, i);
    UNTIL(s, began(s) == n);
    STAYS(s, stats(s).running == (unsigned)n);
    for (i = 0; i < 6; i++)
        let_end(s, i);
    UNTIL(s, s->done == had + 6);
}

static void test_checks(void)
{
    static stage s;
    unsigned cpus = thread_cpu_count(), cap = cpus < 3 ? cpus : 3;
    const long long more = WORKERS_CHECKS_MS; /* until they get another thread */
    long long t;
    int i;
    T_CASE("workers: checks get one thread between them, however many wait");
    stage_open(&s, 4);
    for (i = 0; i < 6; i++)
        submit_check(&s, i);
    UNTIL(&s, began(&s) == 1);
    for (t = 1000; t < 1000 + more - 10; t += 10)
        workers_tick(s.w, t);
    T_EQ_INT(stats(&s).threads, 1);
    T_EQ_INT(stats(&s).queued, 5);

    T_CASE("workers: another job gets a thread behind them after 20 ms, and it is not for checks");
    submit(&s, 6);
    T_EQ_INT(workers_wait_ms(s.w, 1000 + more - 30, 250), 20);
    workers_tick(s.w, 1000 + more - 10);
    T_EQ_INT(stats(&s).threads, 2);
    UNTIL(&s, began(&s) == 2);
    T_EQ_INT(s.began[1], 6);
    let_end(&s, 6);
    UNTIL(&s, s.done == 1);
    STAYS(&s, began(&s) == 2);
    stage_close(&s);

    T_CASE("workers: checks that wait without a break get a thread more every half second, up to the CPUs, less than all");
    stage_open(&s, 4);
    for (i = 0; i < 8; i++)
        submit_check(&s, i);
    UNTIL(&s, began(&s) == 1);
    for (t = 1000; t < 1000 + more; t += 10)
        workers_tick(s.w, t);
    T_EQ_INT(stats(&s).threads, 1);
    T_EQ_INT(workers_wait_ms(s.w, t - 10, 250), cap > 1 ? 10 : 250);
    for (; t < 1000 + 2 * more - 10; t += 10)
        workers_tick(s.w, t);
    T_EQ_INT(stats(&s).threads, cap > 1 ? 2 : 1);
    UNTIL(&s, stats(&s).running == stats(&s).threads);
    for (t += 10; t < 1000 + 10 * more; t += 10) {
        unsigned n = stats(&s).threads;
        workers_tick(s.w, t);
        if (stats(&s).threads != n)
            UNTIL(&s, stats(&s).running == stats(&s).threads);
    }
    T_EQ_INT(stats(&s).threads, cap);
    T_EQ_INT(stats(&s).running, cap);
    T_CASE("workers: the thread that checks never get is there for other jobs");
    submit(&s, 8);
    workers_tick(s.w, t);
    workers_tick(s.w, t + 20);
    UNTIL(&s, began(&s) == (int)cap + 1);
    T_EQ_INT(s.began[cap], 8);
    T_CASE("workers: when none waits any more, they have a thread less every 2 s, however seldom the loop looks");
    for (i = 0; i < 9; i++)
        let_end(&s, i);
    UNTIL(&s, s.done == 9);
    workers_tick(s.w, t += 100); /* none waits from here on */
    checks_at_once(&s, t += WORKERS_CALM_MS - 1, (int)cap);
    /* Waiting for a thread to wake is no waiting. */
    checks_at_once(&s, t += 1, cap > 1 ? (int)cap - 1 : 1);
    T_CASE("workers: after that they start with one again");
    workers_tick(s.w, t += 100);
    checks_at_once(&s, t += 10 * WORKERS_CALM_MS, 1);
    stage_close(&s);

    T_CASE("workers: checks that wait now and then keep the thread they got");
    if (cap > 1) {
        int n;
        stage_open(&s, 4);
        for (i = 0; i < 4; i++)
            submit_check(&s, i);
        UNTIL(&s, began(&s) == 1);
        for (t = 1000; t <= 1000 + more + 20; t += 10)
            workers_tick(s.w, t);
        UNTIL(&s, stats(&s).running == 2);
        for (n = 0; n < 10; n++) { /* for nearly 2 s none waits, then one does for a moment */
            for (i = 0; i < 4; i++)
                let_end(&s, i);
            UNTIL(&s, s.done == 4 * (n + 1));
            workers_tick(s.w, t);
            workers_tick(s.w, t += WORKERS_CALM_MS - 10);
            for (i = 0; i < 4; i++)
                submit_check(&s, i);
            UNTIL(&s, stats(&s).running == 2);
            workers_tick(s.w, t);
            T_EQ_INT(stats(&s).queued, 2);
        }
        stage_close(&s);
    }

    T_CASE("workers: other jobs go before checks that wait longer");
    stage_open(&s, 1);
    for (i = 0; i < 3; i++)
        submit_check(&s, i);
    UNTIL(&s, began(&s) == 1);
    submit(&s, 3);
    let_end(&s, 0);
    UNTIL(&s, began(&s) == 2);
    T_EQ_INT(s.began[1], 3);
    let_end(&s, 3);
    UNTIL(&s, began(&s) == 3);
    T_EQ_INT(s.began[2], 1);
    stage_close(&s);
    T_EQ_INT(s.done, 4);

    T_CASE("workers: however many other jobs wait, a check is next after 100 ms if none runs");
    stage_open(&s, 1);
    submit(&s, 0);
    UNTIL(&s, began(&s) == 1);
    for (i = 1; i < 5; i++)
        submit(&s, i);
    submit_check(&s, 5);
    submit_check(&s, 6);
    workers_tick(s.w, 1000);
    T_EQ_INT(workers_wait_ms(s.w, 1000, 250), WORKERS_DUE_MS);
    let_end(&s, 0);
    UNTIL(&s, began(&s) == 2);
    T_EQ_INT(s.began[1], 1);
    workers_tick(s.w, 1000 + WORKERS_DUE_MS);
    T_EQ_INT(workers_wait_ms(s.w, 1000 + WORKERS_DUE_MS, 250), 250); /* the thread knows: nothing to wake for */
    let_end(&s, 1);
    UNTIL(&s, began(&s) == 3);
    T_EQ_INT(s.began[2], 5);
    T_CASE("workers: a single thread does other jobs for as long again after it");
    let_end(&s, 5);
    UNTIL(&s, began(&s) == 4);
    T_EQ_INT(s.began[3], 2);
    workers_tick(s.w, 1200);
    T_EQ_INT(workers_wait_ms(s.w, 1200, 250), WORKERS_DUE_MS);
    let_end(&s, 2);
    UNTIL(&s, began(&s) == 5);
    T_EQ_INT(s.began[4], 3);
    workers_tick(s.w, 1200 + WORKERS_DUE_MS);
    let_end(&s, 3);
    UNTIL(&s, began(&s) == 6);
    T_EQ_INT(s.began[5], 6);
    stage_close(&s);
    T_EQ_INT(s.done, 7);

    T_CASE("workers: a check does not wait for a long job that is none");
    stage_open(&s, 2);
    submit(&s, 0);
    UNTIL(&s, began(&s) == 1);
    submit_check(&s, 1);
    workers_tick(s.w, 1000);
    T_EQ_INT(stats(&s).threads, 1);
    workers_tick(s.w, 1020);
    T_EQ_INT(stats(&s).threads, 2);
    UNTIL(&s, began(&s) == 2);
    stage_close(&s);
}

/* A stage where two checks may run at once, and none waits from *t on. */
static void two_checks(stage *s, unsigned max, unsigned cpus, long long *t)
{
    int i;
    stage_open_on(s, max, cpus);
    for (i = 0; i < 3; i++)
        submit_check(s, i);
    UNTIL(s, began(s) == 1);
    for (*t = 1000; *t <= 1000 + WORKERS_CHECKS_MS + 20; *t += 10)
        workers_tick(s->w, *t);
    UNTIL(s, stats(s).running == 2);
    for (i = 0; i < 3; i++)
        let_end(s, i);
    UNTIL(s, s->done == 3);
    workers_tick(s->w, *t);
}

/* Ends the first check when the second has begun, too. */
typedef struct {
    stage *s;
    int both;
} ender;

static void end_when_both(void *ud)
{
    ender *e = ud;
    int i;
    for (i = 0; i < 3000 && began(e->s) < 2; i++)
        thread_sleep_ms(1);
    e->both = began(e->s) == 2;
    let_end(e->s, 0);
    let_end(e->s, 1);
}

static void test_checks_more(void)
{
    static stage s;
    long long t;
    int i, late;

    T_CASE("workers: checks get no more threads than there are CPUs");
    stage_open_on(&s, 4, 2);
    for (i = 0; i < 6; i++)
        submit_check(&s, i);
    UNTIL(&s, began(&s) == 1);
    for (t = 1000; t < 1000 + 6 * WORKERS_CHECKS_MS; t += 10) {
        workers_tick(s.w, t);
        if (t % 100 == 0)
            UNTIL(&s, stats(&s).running == stats(&s).threads);
    }
    T_EQ_INT(stats(&s).running, 2);
    T_EQ_INT(workers_wait_ms(s.w, t, 250), 250); /* nor is there anything to wake for */
    stage_close(&s);

    T_CASE("workers: when checks may have another thread, one that has nothing to do takes the next");
    stage_open_on(&s, 3, 4);
    submit_check(&s, 0);
    UNTIL(&s, began(&s) == 1);
    submit(&s, 5);
    workers_tick(s.w, 1000);
    workers_tick(s.w, 1020);
    UNTIL(&s, began(&s) == 2);
    let_end(&s, 5);
    UNTIL(&s, s.done == 1);
    submit_check(&s, 1);
    workers_tick(s.w, 1100);
    STAYS(&s, stats(&s).running == 1);
    T_CASE("workers: at rest nobody leaves while a check waits");
    workers_rest(s.w);
    STAYS(&s, stats(&s).threads == 2);
    workers_tick(s.w, 1100 + WORKERS_CHECKS_MS);
    UNTIL(&s, stats(&s).running == 2);
    T_EQ_INT(stats(&s).threads, 2);
    stage_close(&s);

    for (late = 0; late < 2; late++) {
        T_CASE("workers: that a thread has to end something first is no waiting, unless it takes 20 ms");
        two_checks(&s, 3, 4, &t);
        for (i = 3; i < 6; i++) { /* now every thread does something else */
            submit(&s, i);
            workers_tick(s.w, t);
            workers_tick(s.w, t + 20);
            UNTIL(&s, stats(&s).running == (unsigned)i - 2u);
            t += 40;
        }
        t += 840; /* 960 ms since the last check waited */
        submit_check(&s, 6);
        workers_tick(s.w, t);
        if (late)
            workers_tick(s.w, t + 20);
        let_end(&s, 3);
        UNTIL(&s, s.done == 4 && stats(&s).running == 3);
        for (i = 4; i < 7; i++)
            let_end(&s, i);
        UNTIL(&s, s.done == 7);
        workers_tick(s.w, t + 30);
        workers_tick(s.w, t - 960 + WORKERS_CALM_MS);
        for (i = 0; i < 3; i++)
            submit_check(&s, i);
        UNTIL(&s, stats(&s).running == (late ? 2u : 1u));
        STAYS(&s, stats(&s).running == (late ? 2u : 1u));
        stage_close(&s);
    }

    T_CASE("workers: where there are more threads than one, a check is due 100 ms after it came");
    stage_open_on(&s, 2, 4);
    submit(&s, 0);
    UNTIL(&s, began(&s) == 1);
    submit_check(&s, 1);
    workers_tick(s.w, 900);
    workers_tick(s.w, 920);
    UNTIL(&s, began(&s) == 2);
    submit_check(&s, 2);
    submit(&s, 3);
    submit(&s, 4);
    workers_tick(s.w, 1000);
    T_EQ_INT(workers_wait_ms(s.w, 1000, 250), 250); /* one is running: it is not */
    let_end(&s, 1);
    UNTIL(&s, began(&s) == 3);
    T_EQ_INT(s.began[2], 3);
    T_EQ_INT(workers_wait_ms(s.w, 1095, 250), 5);
    workers_tick(s.w, 1100);
    let_end(&s, 3);
    UNTIL(&s, began(&s) == 4);
    T_EQ_INT(s.began[3], 2);
    stage_close(&s);

    T_CASE("workers: a thread that is about to take a job is enough for it");
    stage_open(&s, 3);
    for (i = 0; i < 100; i++) {
        t = 1000 + 100 * i;
        submit(&s, 0);
        workers_tick(s.w, t);
        workers_tick(s.w, t + 20);
        T_EQ_INT(stats(&s).threads, 1);
        let_end(&s, 0);
        UNTIL(&s, s.done == i + 1);
    }
    T_CASE("workers: one that was to leave, and has not, stays for the job that comes");
    for (i = 0; i < 100; i++) {
        workers_rest(s.w);
        submit(&s, 0);
        let_end(&s, 0);
        UNTIL(&s, s.done == 101 + i);
        if (i % 10 == 0)
            STAYS(&s, stats(&s).threads == 1);
        T_EQ_INT(stats(&s).threads, 1);
    }
    stage_close(&s);

    T_CASE("workers: a pool that stops does its checks on all its threads");
    {
        thread_t th;
        ender e;
        stage_open_on(&s, 3, 4);
        submit_check(&s, 0);
        UNTIL(&s, began(&s) == 1);
        submit(&s, 5);
        workers_tick(s.w, 1000);
        workers_tick(s.w, 1020);
        UNTIL(&s, began(&s) == 2);
        let_end(&s, 5);
        UNTIL(&s, s.done == 1);
        s.nbegan = 1; /* the check that runs */
        submit_check(&s, 1);
        e.s = &s;
        e.both = 0;
        T_EQ_INT(thread_start(&th, end_when_both, &e), 0);
        workers_stop(s.w);
        thread_join(th);
        T_EQ_INT(e.both, 1);
        T_EQ_INT(s.done, 3);
        loop_free(s.l);
        cond_destroy(&s.cv);
        mutex_destroy(&s.mu);
    }
}

/* ---- helpers of a fork-join pool ---------------------------------------------- */

#define LOOK FJ_LOOK_MS
#define MUCH (LOOK * 1000 * 3 / 10) /* us that one more could have shared between two looks */

/* One look, after `alone` us that another helper could have shared. */
static unsigned look(fjpool *p, long long *t, unsigned busy, unsigned long long alone)
{
    fj_alone(p, alone);
    fj_tick(p, *t += LOOK, busy);
    return fj_helpers(p);
}

typedef struct {
    int hits[500];
    unsigned high; /* the caller reads it after the run */
    mutex_t mu;
    long long spin_us;
} count_ctx;

static void count_task(void *vctx, size_t a, size_t b, unsigned worker)
{
    count_ctx *c = vctx;
    long long until = loop_now_us() + c->spin_us;
    for (; a < b; a++)
        c->hits[a]++;
    mutex_lock(&c->mu);
    if (worker > c->high)
        c->high = worker;
    mutex_unlock(&c->mu);
    while (c->spin_us && loop_now_us() < until)
        ;
}

/* 1 if every task ran once, by a worker there is. */
static int run_ok(fjpool *p, count_ctx *c)
{
    size_t i;
    memset(c->hits, 0, sizeof c->hits);
    c->high = 0;
    fj_run(p, count_task, c, 500, 1);
    for (i = 0; i < 500; i++)
        if (c->hits[i] != 1)
            return 0;
    return c->high <= fj_helpers(p);
}

static void test_helpers(void)
{
    fjpool *p = fj_start(3);
    long long t = 5000, t0;
    count_ctx c;
    unsigned i, was;
    int ok = 1;
    memset(&c, 0, sizeof c);
    mutex_init(&c.mu);
    T_CASE("fjpool: starts none; the caller does it all");
    T_EQ_INT(fj_helpers(p), 0);
    T_EQ_INT(fj_max(p), 3);
    T_ASSERT(run_ok(p, &c));

    T_CASE("fjpool: no helper unless the loop is busy, and busy with what a helper could share");
    fj_tick(p, t, 100);
    for (i = 0; i < 50; i++) {
        T_EQ_INT(look(p, &t, FJ_BUSY_PCT - 1, MUCH), 0);
        T_EQ_INT(look(p, &t, 100, LOOK * 1000 / 11), 0);
    }

    T_CASE("fjpool: one at a time, each after a look at what the last one changed");
    fj_alone(p, MUCH);
    for (i = 0; i < 5; i++)
        fj_tick(p, t += LOOK / 5, 100);
    T_EQ_INT(fj_helpers(p), 1);
    fj_alone(p, 10 * MUCH);
    fj_tick(p, t + LOOK - 1, 100);
    T_EQ_INT(fj_helpers(p), 1);
    T_EQ_INT(look(p, &t, 100, 0), 2);
    T_EQ_INT(look(p, &t, 50, MUCH), 2); /* enough */
    T_EQ_INT(look(p, &t, 100, MUCH), 3);
    T_EQ_INT(look(p, &t, 100, MUCH), 3); /* that is all */
    T_ASSERT(run_ok(p, &c));

    T_CASE("fjpool: they stay while the loop is not calm");
    for (i = 0; i < 10 * 60000 / LOOK; i++) {
        ok &= run_ok(p, &c);
        if (look(p, &t, i % 100 == 0 ? FJ_CALM_PCT : 0, 0) != 3)
            ok = 0;
    }
    T_ASSERT(ok);

    T_CASE("fjpool: after a quiet minute one leaves, then one every 5 s");
    (void)run_ok(p, &c);
    (void)look(p, &t, FJ_CALM_PCT, 0);
    t0 = t;
    was = 3;
    while (fj_helpers(p) > 0 && t < t0 + 200000) {
        ok &= run_ok(p, &c);
        if (look(p, &t, FJ_CALM_PCT - 1, 0) != was) {
            T_EQ_INT(fj_helpers(p), was - 1);
            T_ASSERT(t - t0 >= FJ_QUIET_MS + (3 - (long long)was) * FJ_NEXT_MS);
            T_ASSERT(t - t0 <= FJ_QUIET_MS + (3 - (long long)was) * FJ_NEXT_MS + 4 * LOOK);
            was--;
        }
    }
    T_ASSERT(ok);
    T_EQ_INT(fj_helpers(p), 0);

    T_CASE("fjpool: at the load between the two limits nothing changes, with any number of them");
    for (i = 0; i < 2 * 60000 / LOOK; i++)
        ok &= look(p, &t, 40, MUCH) == 0;
    (void)look(p, &t, 90, MUCH);
    for (i = 0; i < 5 * 60000 / LOOK; i++) {
        ok &= run_ok(p, &c);
        ok &= look(p, &t, 40, MUCH) == 1;
    }
    T_ASSERT(ok);

    T_CASE("fjpool: a loop that is busy with other things does not keep them");
    for (i = 0; i < 60000 / LOOK + 2; i++)
        (void)look(p, &t, 100, 0);
    T_EQ_INT(fj_helpers(p), 0);

    T_CASE("fjpool: at rest all leave at once, and come again by the same rule");
    (void)look(p, &t, 100, MUCH);
    T_EQ_INT(look(p, &t, 100, MUCH), 2);
    fj_rest(p);
    T_EQ_INT(fj_helpers(p), 0);
    T_ASSERT(run_ok(p, &c));
    T_EQ_INT(look(p, &t, 10, MUCH), 0);
    T_EQ_INT(look(p, &t, 100, MUCH), 1);

    T_CASE("fjpool: if the system gives no thread, it is asked again after 10 s");
    thread_start_allow(0);
    T_EQ_INT(look(p, &t, 100, MUCH), 1);
    thread_start_allow(-1);
    t0 = t;
    while (t < t0 + FJ_RETRY_MS - LOOK)
        T_EQ_INT(look(p, &t, 100, MUCH), 1);
    T_ASSERT(run_ok(p, &c));
    T_EQ_INT(look(p, &t, 100, MUCH), 2);

    T_CASE("fjpool: every task runs once, whoever comes and goes between runs");
    for (i = 0; i < 600; i++) {
        ok &= run_ok(p, &c);
        if (i % 7 == 6)
            fj_rest(p);
        else
            (void)look(p, &t, 100, MUCH);
    }
    T_ASSERT(ok);

    T_CASE("fjpool: a run tells by itself how long it was alone with work for more");
    fj_rest(p);
    (void)look(p, &t, 0, 0);
    c.spin_us = LOOK * 1000 * (long long)FJ_SHARE_PCT / 100;
    T_ASSERT(run_ok(p, &c));
    T_EQ_INT(look(p, &t, 100, 0), 1);
    fj_rest(p);
    fj_run(p, count_task, &c, 1, 1); /* one task: nobody could help */
    T_EQ_INT(look(p, &t, 100, 0), 0);
    fj_stop(p);

    T_CASE("fjpool: a limit of 0, or no pool");
    p = fj_start(0);
    T_EQ_INT(look(p, &t, 100, MUCH), 0);
    fj_stop(p);
    fj_tick(NULL, 1, 100);
    fj_rest(NULL);
    fj_alone(NULL, 1);
    T_EQ_INT(fj_max(NULL), 0);
    mutex_destroy(&c.mu);
}

static void test_sendpool_threads(void)
{
    enum { N = 70 };
    static send_item it[N];
    sock_t pair[2];
    sendpool *p = sendpool_start(2);
    long long t = 1000;
    int i, k, round;
    T_CASE("sendpool: write threads come and go by the same rule");
    T_EQ_INT(sendpool_helpers(p), 0);
    T_EQ_INT(sendpool_max(p), 2);
    sendpool_tick(p, t, 100);
    for (i = 0; i < 20; i++)
        sendpool_tick(p, t += LOOK, 100);
    T_EQ_INT(sendpool_helpers(p), 0); /* nothing was sent: it is not this that keeps the loop busy */
    T_EQ_INT(sock_pair(pair), 0);
    sendpool_set_min_batch(p, 2);
    for (round = 0; round < 10 && sendpool_helpers(p) < 2; round++) {
        long long sent_us = 0;
        while (sent_us < 2 * LOOK * 1000 * (long long)FJ_SHARE_PCT / 100) {
            char sink[4096];
            long long t0;
            for (k = 0; k < N; k++) {
                memset(&it[k], 0, sizeof it[k]);
                it[k].sock = pair[0]; /* the order does not matter here */
                it[k].p = "x";
                it[k].len = 1;
            }
            t0 = loop_now_us();
            sendpool_run(p, it, N);
            sent_us += loop_now_us() - t0;
            while (sock_recv(pair[1], sink, sizeof sink) > 0)
                ;
        }
        sendpool_tick(p, t += LOOK, 100);
    }
    T_EQ_INT(sendpool_helpers(p), 2);
    sendpool_rest(p);
    T_EQ_INT(sendpool_helpers(p), 0);
    sendpool_stop(p);
    sock_close(pair[0]);
    sock_close(pair[1]);
}

/* ---- how busy the loop is ------------------------------------------------------ */

static void sleep_task(loop *l, sock_t s, unsigned ev, void *ud)
{
    char b[8];
    (void)l;
    (void)ev;
    (void)ud;
    (void)sock_recv(s, b, 1);
    thread_sleep_ms(30);
}

static void test_busy(void)
{
    loop_load ld;
    long long t = 1000000, idle = 0, cpu = 0;
    unsigned i, pct = 0;
    T_CASE("loop: busy is the share of the last 250 ms in which it worked");
    memset(&ld, 0, sizeof ld);
    T_ASSERT(loop_load_due(&ld, t));
    for (i = 0; i < 6; i++) {
        T_EQ_INT(pct, 0); /* too short to say */
        pct = loop_load_look(&ld, t, idle, cpu);
        T_ASSERT(!loop_load_due(&ld, t + LOAD_STEP_US - 1));
        T_ASSERT(loop_load_due(&ld, t + LOAD_STEP_US));
        t += 50000;
        idle += 20000;
        cpu += 30000;
    }
    T_EQ_INT(pct, 60);
    for (i = 0; i < 5; i++) { /* a burst is seen within five looks */
        pct = loop_load_look(&ld, t, idle, cpu);
        t += 50000;
        cpu += 50000;
    }
    T_ASSERT(pct >= 90);
    (void)loop_load_look(&ld, t, idle, cpu);
    T_EQ_INT(ld.pct, 100);
    for (i = 0; i < 5; i++) {
        t += 50000;
        idle += 50000;
        pct = loop_load_look(&ld, t, idle, cpu);
    }
    T_EQ_INT(pct, 0);
    T_CASE("loop: time in which its thread was blocked is not load");
    for (i = 0; i < 5; i++) {
        t += 50000;
        cpu += 5000;
        pct = loop_load_look(&ld, t, idle, cpu);
    }
    T_EQ_INT(pct, 10);
    T_CASE("loop: where the system does not tell the thread's time, all that is not waiting counts");
    for (i = 0; i < 6; i++) {
        t += 50000;
        idle += 25000;
        pct = loop_load_look(&ld, t, idle, -1);
    }
    T_EQ_INT(pct, 50);
    {
        loop *l = loop_new();
        sock_t p[2];
        T_CASE("loop: a callback that sleeps does not make it busy");
        T_EQ_INT(sock_pair(p), 0);
        loop_add(l, p[0], LOOP_READ, sleep_task, NULL);
        for (i = 0; i < 20; i++) {
            (void)sock_send(p[1], "x", 1);
            loop_run_once(l, 100);
            pct = loop_busy_pct(l);
        }
        T_ASSERT(pct < FJ_CALM_PCT);
        loop_remove(l, p[0]);
        sock_close(p[0]);
        sock_close(p[1]);
        loop_free(l);
    }
}

/* ---- the quota for the CPU -------------------------------------------------------- */

#ifndef _WIN32
static char root[256];

/* A file under root; makes its folders. */
static void put(const char *path, const char *text)
{
    char full[600];
    size_t i, n = strlen(root);
    FILE *f;
    snprintf(full, sizeof full, "%s/%s", root, path);
    for (i = n + 1; full[i] != '\0'; i++)
        if (full[i] == '/') {
            full[i] = '\0';
            (void)mkdir(full, 0700);
            full[i] = '/';
        }
    f = fopen(full, "w");
    T_ASSERT(f != NULL);
    if (f == NULL)
        return;
    fputs(text, f);
    fclose(f);
}

static unsigned quota(const char *groups)
{
    char proc[300], mount[300];
    put("proc", groups);
    snprintf(proc, sizeof proc, "%s/proc", root);
    snprintf(mount, sizeof mount, "%s/fs", root);
    return thread_cpu_quota(proc, mount);
}

static void test_quota(void)
{
    char cmd[300];
    const char *tmp = getenv("TMPDIR");
    T_CASE("cpu quota: cgroup v2, the group's own, rounded up");
    snprintf(root, sizeof root, "%s/openfsd-quota-%ld", tmp && *tmp ? tmp : "/tmp", (long)getpid());
    T_EQ_INT(mkdir(root, 0700), 0);
    put("fs/x", "");
    T_EQ_INT(quota("0::/\n"), 0); /* no file: the root group has none */
    put("fs/a.slice/b.service/cpu.max", "50000 100000\n");
    T_EQ_INT(quota("0::/a.slice/b.service\n"), 1);
    put("fs/a.slice/b.service/cpu.max", "200000 100000\n");
    T_EQ_INT(quota("0::/a.slice/b.service\n"), 2);
    put("fs/a.slice/b.service/cpu.max", "200001 100000\n");
    T_EQ_INT(quota("0::/a.slice/b.service\n"), 3);
    put("fs/a.slice/b.service/cpu.max", "max 100000\n");
    T_EQ_INT(quota("0::/a.slice/b.service\n"), 0);
    T_CASE("cpu quota: the least of the group's and those above it");
    put("fs/a.slice/cpu.max", "150000 50000\n");
    T_EQ_INT(quota("0::/a.slice/b.service\n"), 3);
    put("fs/a.slice/b.service/cpu.max", "800000 100000\n");
    T_EQ_INT(quota("0::/a.slice/b.service\n"), 3);
    put("fs/cpu.max", "10000 100000\n"); /* a container sees its own group as the root */
    T_EQ_INT(quota("0::/a.slice/b.service\n"), 1);
    T_EQ_INT(quota("0::/\n"), 1);
    T_EQ_INT(quota("0::/../../other\n"), 1);
    T_CASE("cpu quota: files that say something else are no quota");
    put("fs/cpu.max", "");
    T_EQ_INT(quota("0::/\n"), 0);
    put("fs/cpu.max", "-5 100000\n");
    T_EQ_INT(quota("0::/\n"), 0);
    put("fs/cpu.max", "50000 0\n");
    T_EQ_INT(quota("0::/\n"), 0);
    put("fs/cpu.max", "50000\n");
    T_EQ_INT(quota("0::/\n"), 0);
    put("fs/cpu.max", "9223372036854775807 1\n");
    T_ASSERT(quota("0::/\n") > 1000);
    T_EQ_INT(quota(""), 0);
    T_CASE("cpu quota: cgroup v1");
    put("fs/cpu.max", "max 100000\n");
    put("fs/cpu,cpuacct/docker/abc/cpu.cfs_quota_us", "250000\n");
    put("fs/cpu,cpuacct/docker/abc/cpu.cfs_period_us", "100000\n");
    put("fs/cpu,cpuacct/docker/cpu.cfs_quota_us", "-1\n");
    put("fs/cpu,cpuacct/docker/cpu.cfs_period_us", "100000\n");
    T_EQ_INT(quota("12:memory:/docker/abc\n4:cpu,cpuacct:/docker/abc\n1:name=systemd:/docker/abc\n0::/\n"), 3);
    T_EQ_INT(quota("4:cpu,cpuacct:/docker\n"), 0);
    T_EQ_INT(quota("4:cpuset:/docker/abc\n"), 0);
    T_ASSERT(thread_cpu_quota("/nonexistent/openfsd", "/nonexistent") == 0);
    T_ASSERT(thread_cpu_count() >= 1);
    snprintf(cmd, sizeof cmd, "rm -r '%s'", root);
    T_EQ_INT(system(cmd), 0);
}
#endif

void suite_threads(void)
{
    T_EQ_INT(sock_global_init(), 0);
    test_grow();
    test_leave();
    test_rest();
    test_no_thread();
    test_stop();
    test_checks();
    test_checks_more();
    test_helpers();
    test_sendpool_threads();
    test_busy();
#ifndef _WIN32
    test_quota();
#endif
}

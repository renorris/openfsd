/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "net/workers.h"

#include <limits.h>
#include <stdlib.h>

#include "core/log.h"
#include "core/thread.h"
#include "text/common.h"

#define NEVER LLONG_MAX
#define NOT_YET (-1) /* a time that the loop has not told yet */

typedef struct {
    job *head, *tail;
    job *unseen; /* the first whose seen_ms is still to be set, and all behind it */
} queue;

enum { SLOT_FREE, SLOT_LIVE, SLOT_GONE }; /* gone: it returns, and is to be joined */

typedef struct {
    struct workers *w;
    thread_t t;
    int state;
} slot;

/* Everything but l, wake and max is under mu. */
struct workers {
    loop *l;
    sock_t wake[2]; /* [0] read end (loop), [1] write end (workers) */
    unsigned max;
    mutex_t mu;
    cond_t cv;
    queue todo, checks; /* checks: the jobs with no_grow */
    job *done_head, *done_tail;
    int stopping;
    unsigned queued, running;
    unsigned long long submitted, completed;
    unsigned alive;          /* threads that take jobs */
    unsigned leave;          /* so many are to go: whoever finds no job takes one of these */
    unsigned checking;       /* threads with a job of checks, and how many there may be */
    unsigned checking_max, checking_cap;
    long long checks_ms;     /* some of checks have waited since then, or since checking_max grew; NOT_YET: none */
    long long calm_ms;       /* none has waited since then, or since checking_max went down; NOT_YET: some do */
    int check_due;           /* the oldest of checks goes before todo */
    long long checked_ms;    /* when the last of them ended */
    long long grow_ms;       /* no other thread before this */
    /* The least that ran at any moment since look_ms while nothing waited. So
     * many threads had work all that time: one more job would have waited. */
    unsigned low;
    long long look_ms;
    unsigned long long look_submitted;
    long long needed_ms[WORKERS_MAX]; /* [i]: when i + 1 threads were needed last */
    int told_more, told_failed;       /* logged */
    slot slots[WORKERS_MAX];
};

static void push(job **head, job **tail, job *j)
{
    j->next = NULL;
    if (*tail)
        (*tail)->next = j;
    else
        *head = j;
    *tail = j;
}

static job *pop(queue *q)
{
    job *j = q->head;
    q->head = j->next;
    if (q->head == NULL)
        q->tail = NULL;
    if (q->unseen == j)
        q->unseen = j->next;
    return j;
}

/* The next job for a thread, or NULL. */
static job *take(workers *w)
{
    if (w->check_due) {
        w->check_due = 0;
        if (w->checks.head != NULL && w->checking == 0)
            return pop(&w->checks);
    }
    if (w->todo.head != NULL)
        return pop(&w->todo);
    if (w->checks.head != NULL && (w->checking < w->checking_max || w->stopping))
        return pop(&w->checks);
    return NULL;
}

/* 1 if the loop has to be woken for it (wake_loop, without the lock). */
static int finished(workers *w, job *j)
{
    int was_empty = w->done_head == NULL;
    w->completed++;
    push(&w->done_head, &w->done_tail, j);
    return was_empty;
}

static void wake_loop(workers *w)
{
    char b = 1;
    (void)sock_send(w->wake[1], &b, 1); /* full pipe is fine: a wake is pending */
}

static void worker_main(void *arg)
{
    slot *s = arg;
    workers *w = s->w;
    int stopping;
    mutex_lock(&w->mu);
    for (;;) {
        job *j = take(w);
        unsigned check;
        if (j == NULL) {
            if (w->stopping || w->leave > 0)
                break;
            cond_wait(&w->cv, &w->mu);
            continue;
        }
        check = j->no_grow != 0;
        w->queued--;
        w->running++;
        w->checking += check;
        mutex_unlock(&w->mu);

        j->run(j);

        mutex_lock(&w->mu);
        w->running--;
        w->checking -= check;
        if (check)
            w->checked_ms = NOT_YET;
        if (w->queued == 0 && w->running < w->low)
            w->low = w->running;
        if (finished(w, j)) {
            mutex_unlock(&w->mu);
            wake_loop(w);
            mutex_lock(&w->mu);
        }
    }
    if (w->leave > 0)
        w->leave--;
    w->alive--;
    s->state = SLOT_GONE;
    stopping = w->stopping;
    mutex_unlock(&w->mu);
    if (!stopping)
        wake_loop(w); /* to be joined */
}

/* Waits only for what the thread does after its last unlock: it returns. */
static void join_gone(slot *s)
{
    if (s->state == SLOT_GONE) {
        thread_join(s->t);
        s->state = SLOT_FREE;
    }
}

/* With the lock. 0, or -1 if the system gives no thread. */
static int add_thread(workers *w)
{
    slot *s = w->slots;
    while (s->state == SLOT_LIVE) /* one of max is not: alive < max */
        s++;
    join_gone(s);
    s->w = w;
    s->state = SLOT_LIVE;
    w->needed_ms[w->alive++] = NOT_YET;
    if (thread_start(&s->t, worker_main, s) != 0) {
        s->state = SLOT_FREE;
        w->alive--;
        return -1;
    }
    w->told_failed = 0;
    return 0;
}

static void deliver(workers *w)
{
    job *j;
    mutex_lock(&w->mu);
    j = w->done_head;
    w->done_head = w->done_tail = NULL;
    mutex_unlock(&w->mu);
    while (j) {
        job *next = j->next;
        j->done(j);
        j = next;
    }
}

static void on_wake(loop *l, sock_t s, unsigned events, void *ud)
{
    workers *w = ud;
    char drain[64];
    unsigned i;
    (void)l;
    (void)events;
    while (sock_recv(s, drain, sizeof drain) > 0)
        ;
    mutex_lock(&w->mu);
    for (i = 0; i < w->max; i++)
        join_gone(&w->slots[i]);
    mutex_unlock(&w->mu);
    deliver(w);
}

workers *workers_start(loop *l, unsigned max) { return workers_start_on(l, max, thread_cpu_count()); }

workers *workers_start_on(loop *l, unsigned max, unsigned cpus)
{
    workers *w = calloc(1, sizeof *w);
    if (w == NULL)
        return NULL;
    w->max = max == 0 ? 1u : max > WORKERS_MAX ? WORKERS_MAX : max;
    w->checking_cap = w->max > 1u ? w->max - 1u : 1u;
    if (w->checking_cap > cpus)
        w->checking_cap = cpus;
    w->checking_max = 1;
    w->checks_ms = w->calm_ms = w->look_ms = NOT_YET;
    w->l = l;
    if (sock_pair(w->wake) != 0) {
        free(w);
        return NULL;
    }
    mutex_init(&w->mu);
    cond_init(&w->cv);
    if (loop_add(l, w->wake[0], LOOP_READ, on_wake, w) != 0) {
        workers_stop(w);
        return NULL;
    }
    return w;
}

/* Out of threads: the caller does it. */
static void run_here(workers *w, job *j)
{
    int wake;
    j->run(j);
    mutex_lock(&w->mu);
    wake = finished(w, j);
    mutex_unlock(&w->mu);
    if (wake)
        wake_loop(w);
}

static int submit(workers *w, job *j, int here)
{
    queue *q = j->no_grow ? &w->checks : &w->todo;
    mutex_lock(&w->mu);
    if (w->stopping) {
        /* The threads are leaving (or gone): a queued job would never run
         * and its owner would wait forever. Run it here instead. */
        mutex_unlock(&w->mu);
        if (!here)
            return -1;
        j->run(j);
        j->done(j);
        return 0;
    }
    if (w->alive == 0 && add_thread(w) != 0) {
        int tell = !w->told_failed;
        w->told_failed = 1;
        w->submitted += here != 0;
        mutex_unlock(&w->mu);
        if (tell)
            log_error("%s", here ? TE(common_threads_log_no_worker) : TE(common_threads_log_no_worker_download));
        if (!here)
            return -1;
        run_here(w, j);
        return 0;
    }
    w->submitted++;
    push(&q->head, &q->tail, j);
    if (q->unseen == NULL)
        q->unseen = j;
    w->queued++;
    w->leave = 0; /* whoever was to go and has not gone finds work */
    if (!j->no_grow || w->checking < w->checking_max)
        cond_signal(&w->cv); /* one job, one thread (stop still broadcasts) */
    mutex_unlock(&w->mu);
    return 0;
}

void workers_submit(workers *w, job *j) { (void)submit(w, j, 1); }

int workers_try_submit(workers *w, job *j) { return submit(w, j, 0); }

/* ---- threads come and go ------------------------------------------------------ */

static void tell_time(queue *q, long long now)
{
    for (; q->unseen != NULL; q->unseen = q->unseen->next)
        q->unseen->seen_ms = now;
}

/* How many threads the checks may have. */
static void see_checks(workers *w, long long now)
{
    const job *j = w->checks.head;
    /* One that a thread is about to take does not wait. */
    int wait = j != NULL && (w->checking >= w->checking_max || now - j->seen_ms >= WORKERS_GROW_MS);
    if (w->checked_ms == NOT_YET)
        w->checked_ms = now;
    if (w->calm_ms != NOT_YET) {
        long long n = (now - w->calm_ms) / WORKERS_CALM_MS;
        w->calm_ms += n * WORKERS_CALM_MS;
        w->checking_max = n < (long long)w->checking_max ? w->checking_max - (unsigned)n : 1u;
    }
    if (wait && w->checks_ms == NOT_YET) {
        w->checks_ms = now;
        w->calm_ms = NOT_YET;
    } else if (!wait && (w->checks_ms != NOT_YET || w->calm_ms == NOT_YET)) {
        w->checks_ms = NOT_YET;
        w->calm_ms = now;
    }
}

/* What only the loop knows is the time: it goes to all that is new. */
static void see(workers *w, long long now)
{
    unsigned i;
    tell_time(&w->todo, now);
    tell_time(&w->checks, now);
    see_checks(w, now);
    for (i = w->alive; i > 0 && w->needed_ms[i - 1u] == NOT_YET; i--)
        w->needed_ms[i - 1u] = now;
    if (w->look_ms == NOT_YET)
        w->look_ms = now;
    /* The first thread stays as long as there is any work. */
    if (w->alive > 0 && (w->running > 0 || w->submitted != w->look_submitted))
        w->needed_ms[0] = now;
    if (now - w->look_ms >= WORKERS_GROW_MS) {
        for (i = 0; i < w->low; i++)
            w->needed_ms[i] = now;
        w->low = w->running;
        w->look_ms = now;
        w->look_submitted = w->submitted;
    }
}

/* When another thread is missing if none takes the oldest job before. */
static long long grow_at(const workers *w)
{
    long long at = NEVER;
    if (w->alive >= w->max)
        return NEVER;
    if (w->todo.head != NULL)
        at = w->todo.head->seen_ms + WORKERS_GROW_MS;
    if (w->checks.head != NULL && w->checking < w->checking_max && w->checks.head->seen_ms + WORKERS_GROW_MS < at)
        at = w->checks.head->seen_ms + WORKERS_GROW_MS;
    return at != NEVER && at < w->grow_ms ? w->grow_ms : at;
}

static long long checks_at(const workers *w)
{
    return w->checks_ms != NOT_YET && w->checking_max < w->checking_cap ? w->checks_ms + WORKERS_CHECKS_MS : NEVER;
}

/* When the oldest check goes before all other jobs. A pool with a single thread
 * does those for as long again after each check: there is nobody else for them. */
static long long due_at(const workers *w)
{
    long long at;
    if (w->checks.head == NULL || w->checking > 0 || w->check_due)
        return NEVER;
    at = w->checks.head->seen_ms + WORKERS_DUE_MS;
    return w->max == 1u && at < w->checked_ms + WORKERS_DUE_MS ? w->checked_ms + WORKERS_DUE_MS : at;
}

static long long leave_at(const workers *w)
{
    return w->alive > 0 && w->leave == 0 ? w->needed_ms[w->alive - 1u] + WORKERS_QUIET_MS : NEVER;
}

int workers_wait_ms(workers *w, long long now_ms, int max_ms)
{
    long long at, t;
    if (w == NULL)
        return max_ms;
    mutex_lock(&w->mu);
    see(w, now_ms);
    at = grow_at(w);
    if ((t = checks_at(w)) < at)
        at = t;
    if ((t = due_at(w)) < at)
        at = t;
    if ((t = leave_at(w)) < at)
        at = t;
    mutex_unlock(&w->mu);
    if (at == NEVER)
        return max_ms;
    t = at > now_ms ? at - now_ms : 0;
    return max_ms >= 0 && t > max_ms ? max_ms : (int)t;
}

void workers_tick(workers *w, long long now_ms)
{
    int more = 0, failed = 0;
    unsigned alive;
    if (w == NULL)
        return;
    mutex_lock(&w->mu);
    see(w, now_ms);
    if (checks_at(w) <= now_ms) {
        w->checking_max++;
        w->checks_ms = now_ms;
        cond_signal(&w->cv);
    }
    if (due_at(w) <= now_ms)
        w->check_due = 1; /* whoever is ready first */
    if (grow_at(w) <= now_ms) {
        w->grow_ms = now_ms + WORKERS_GROW_MS;
        /* A thread without a job is about to take it, or waits for a CPU as
         * the next one would. */
        if (w->running >= w->alive) {
            if (add_thread(w) != 0) {
                w->grow_ms = now_ms + WORKERS_RETRY_MS;
                failed = !w->told_failed;
                w->told_failed = 1;
            } else if (w->alive > 1u && !w->told_more) {
                more = w->told_more = 1;
            }
        }
    } else if (leave_at(w) <= now_ms) {
        w->leave = 1;
        cond_signal(&w->cv);
    }
    alive = w->alive;
    mutex_unlock(&w->mu);
    if (more)
        log_info(TE(common_threads_log_more_workers), w->max);
    if (failed)
        log_error(TE(common_threads_log_worker_not_started), alive + 1u);
}

void workers_rest(workers *w)
{
    if (w == NULL)
        return;
    mutex_lock(&w->mu);
    if (w->queued == 0 && w->leave < w->alive - w->running) {
        w->leave = w->alive - w->running;
        cond_broadcast(&w->cv);
    }
    mutex_unlock(&w->mu);
}

void workers_get_stats(workers *w, workers_stats *out)
{
    mutex_lock(&w->mu);
    out->threads = w->alive;
    out->max = w->max;
    out->queued = w->queued;
    out->running = w->running;
    out->submitted = w->submitted;
    out->completed = w->completed;
    mutex_unlock(&w->mu);
}

void workers_stop(workers *w)
{
    unsigned i;
    if (w == NULL)
        return;
    mutex_lock(&w->mu);
    w->stopping = 1; /* from here on no thread starts */
    cond_broadcast(&w->cv);
    mutex_unlock(&w->mu);
    for (i = 0; i < w->max; i++) {
        int state;
        mutex_lock(&w->mu);
        state = w->slots[i].state;
        mutex_unlock(&w->mu);
        if (state != SLOT_FREE)
            thread_join(w->slots[i].t);
    }
    deliver(w);
    loop_remove(w->l, w->wake[0]);
    sock_close(w->wake[0]);
    sock_close(w->wake[1]);
    cond_destroy(&w->cv);
    mutex_destroy(&w->mu);
    free(w);
}

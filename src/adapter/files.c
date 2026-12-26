/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "adapter/files.h"

#include <stdlib.h>
#include <string.h>

#include "net/loop.h" /* winsock2.h, before the windows.h of core/thread.h */

#include "core/log.h"
#include "core/thread.h"
#include "crypto/aead.h"

#define PUTS_MAX 64u             /* keys that wait: more than anybody has */

struct files_ask {
    struct files_ask *next;
    const files_kind *kind;
    void (*told)(void *ud);
    void *ud;
    void *job;
    int done, left;              /* left: the owner went before it was done */
};

typedef struct put {
    struct put *next;
    char *key;
    files_fn fn;
    void *data;
    size_t n;
} put;

/* A thread and whether it is there. It ends by itself when nobody uses this
 * any more and nothing is left to do. */
typedef struct {
    thread_t t;
    int running;                 /* set by who starts it, cleared as the last thing it does */
    int joinable;                /* t is to be joined */
    int busy;
} worker;

enum { SAVES, ASKS, WORKERS };

static struct {
    int ready;                   /* under process_lock */
    mutex_t mu;                  /* never held while a file is touched */
    mutex_t disk;                /* files_lock */
    cond_t work;
    unsigned users;
    worker w[WORKERS];
    put *puts, *now;             /* waiting, oldest first; being done */
    files_ask *asks;
    void (*at)(void *ud, const char *key);
    void *at_ud;
} g;

static void ready(void)
{
    process_lock();
    if (!g.ready) {
        mutex_init(&g.mu);
        mutex_init(&g.disk);
        cond_init(&g.work);
        g.ready = 1;
    }
    process_unlock();
}

static void free_put(put *p)
{
    if (p == NULL)
        return;
    if (p->data != NULL)
        crypto_wipe_mem(p->data, p->n);
    free(p->data);
    free(p->key);
    free(p);
}

static void free_ask(files_ask *q)
{
    if (q->kind->drop != NULL)
        q->kind->drop(q->job);
    free(q->job);
    free(q);
}

/* ---- the threads (mu is held on entry and on return) ------------------------------ */

static void test_at(const char *key)
{
    void (*at)(void *ud, const char *key) = g.at;
    void *ud = g.at_ud;
    if (at == NULL)
        return;
    mutex_unlock(&g.mu);
    at(ud, key);
    mutex_lock(&g.mu);
}

static int do_put(void)
{
    put *p = g.puts;
    if (p == NULL)
        return 0;
    g.puts = p->next;
    g.now = p;
    test_at(p->key);
    mutex_unlock(&g.mu);
    p->fn(p->key, p->data, p->n);
    mutex_lock(&g.mu);
    g.now = NULL;
    free_put(p);
    return 1;
}

static int do_ask(void)
{
    files_ask *q = g.asks;
    if (q == NULL)
        return 0;
    g.asks = q->next;
    test_at(NULL);
    mutex_unlock(&g.mu);
    q->kind->run(q->job);
    mutex_lock(&g.mu);
    if (q->left) {
        free_ask(q);
        return 1;
    }
    q->done = 1;
    if (q->told != NULL)
        q->told(q->ud); /* with mu: files_ask_free has not come back before this has */
    return 1;
}

static void work(int which)
{
    worker *w = &g.w[which];
    mutex_lock(&g.mu);
    for (;;) {
        w->busy = 1;
        while (which == SAVES ? do_put() : do_ask()) {
        }
        w->busy = 0;
        if (g.users == 0)
            break;
        cond_wait(&g.work, &g.mu);
    }
    w->running = 0;
    mutex_unlock(&g.mu);
}

static void save_thread(void *arg)
{
    (void)arg;
    work(SAVES);
}

static void ask_thread(void *arg)
{
    (void)arg;
    work(ASKS);
}

/* 0: there is one, and it knows. mu is held. */
static int have_worker(int which)
{
    worker *w = &g.w[which];
    if (!w->running) {
        if (w->joinable)
            thread_join(w->t); /* it is on its way out and needs mu no more */
        w->joinable = 0;
        if (thread_start(&w->t, which == SAVES ? save_thread : ask_thread, NULL) != 0)
            return -1;
        w->running = w->joinable = 1;
    }
    cond_broadcast(&g.work);
    return 0;
}

/* ---- the calls ----------------------------------------------------------------------- */

void files_use(void)
{
    ready();
    mutex_lock(&g.mu);
    g.users++;
    mutex_unlock(&g.mu);
}

void files_release(void)
{
    long long end;
    int i, left = 0;
    mutex_lock(&g.mu);
    g.users--;
    cond_broadcast(&g.work);
    end = loop_now_us() + (long long)FILES_WAIT_MS * 1000;
    while (g.users == 0 && (g.w[SAVES].running || g.w[ASKS].running) && loop_now_us() < end) {
        mutex_unlock(&g.mu);
        thread_sleep_ms(5);
        mutex_lock(&g.mu);
    }
    for (i = 0; i < WORKERS && g.users == 0; i++) {
        worker *w = &g.w[i];
        if (w->joinable && w->running)
            thread_detach(w->t);
        else if (w->joinable)
            thread_join(w->t);
        w->joinable = 0;
        left |= w->running;
    }
    mutex_unlock(&g.mu);
    if (left)
        log_warn("adapter: the disk is slow: not everything is written yet");
}

static char *copy_of(const void *p, size_t n)
{
    char *c = malloc(n + 1u);
    if (c == NULL)
        return NULL;
    if (n > 0)
        memcpy(c, p, n);
    c[n] = '\0';
    return c;
}

void files_put(const char *key, files_fn fn, const void *data, size_t n)
{
    put *p = calloc(1, sizeof *p), **at, *old;
    size_t many;
    int ok, lost = 0;
    if (p != NULL) {
        p->fn = fn;
        p->n = n;
        p->key = copy_of(key, strlen(key));
        p->data = copy_of(data, n);
    }
    ready();
    mutex_lock(&g.mu);
    /* The one before it for this key goes in any case: it must not be done later. */
    for (at = &g.puts; *at != NULL && strcmp((*at)->key, key) != 0; at = &(*at)->next) {
    }
    if ((old = *at) != NULL)
        *at = old->next;
    ok = p != NULL && p->key != NULL && p->data != NULL && have_worker(SAVES) == 0;
    if (ok) {
        for (many = 0, at = &g.puts; *at != NULL; at = &(*at)->next)
            many++;
        *at = p;
        if (many >= PUTS_MAX) { /* the disk has been gone for a long time */
            free_put(old);
            old = g.puts;
            g.puts = old->next;
            lost = 1;
        }
    }
    mutex_unlock(&g.mu);
    if (lost)
        log_error("adapter: the disk does not answer: %s is not saved", old->key);
    free_put(old);
    if (!ok) {
        free_put(p);
        log_error("adapter: out of memory: %s is not saved", key);
    }
}

int files_waiting(const char *key, void *data, size_t cap, size_t *n)
{
    const put *p;
    int found;
    ready();
    mutex_lock(&g.mu);
    for (p = g.puts; p != NULL && strcmp(p->key, key) != 0; p = p->next) {
    }
    if (p == NULL && g.now != NULL && strcmp(g.now->key, key) == 0)
        p = g.now;
    found = p != NULL;
    if (found) {
        *n = p->n < cap ? p->n : cap;
        if (*n > 0)
            memcpy(data, p->data, *n);
    }
    mutex_unlock(&g.mu);
    return found;
}

files_ask *files_ask_new(const files_kind *kind, const void *job, void (*told)(void *ud), void *ud)
{
    files_ask *q = calloc(1, sizeof *q), **at;
    int ok;
    if (q == NULL)
        return NULL;
    q->kind = kind;
    q->told = told;
    q->ud = ud;
    q->job = copy_of(job, kind->size);
    if (q->job == NULL) {
        free(q);
        return NULL;
    }
    ready();
    mutex_lock(&g.mu);
    ok = have_worker(ASKS) == 0;
    if (ok) {
        for (at = &g.asks; *at != NULL; at = &(*at)->next) {
        }
        *at = q;
    }
    mutex_unlock(&g.mu);
    if (!ok) {
        free(q->job);
        free(q);
        return NULL;
    }
    return q;
}

void *files_ask_done(files_ask *q)
{
    void *job;
    mutex_lock(&g.mu);
    job = q->done ? q->job : NULL;
    mutex_unlock(&g.mu);
    return job;
}

void files_ask_free(files_ask *q)
{
    files_ask **at;
    int mine;
    if (q == NULL)
        return;
    mutex_lock(&g.mu);
    mine = q->done;
    for (at = &g.asks; *at != NULL && *at != q; at = &(*at)->next) {
    }
    if (*at != NULL) { /* nobody has begun with it */
        *at = q->next;
        mine = 1;
    }
    q->left = 1;
    mutex_unlock(&g.mu);
    if (mine)
        free_ask(q);
}

void files_lock(void)
{
    ready();
    mutex_lock(&g.disk);
}

void files_unlock(void) { mutex_unlock(&g.disk); }

void files_set_test(void (*at)(void *ud, const char *key), void *ud)
{
    ready();
    mutex_lock(&g.mu);
    g.at = at;
    g.at_ud = ud;
    mutex_unlock(&g.mu);
}

int files_settle(unsigned ms)
{
    unsigned t;
    int idle = 0;
    ready();
    for (t = 0; !idle; t++) {
        mutex_lock(&g.mu);
        idle = g.puts == NULL && g.asks == NULL && !g.w[SAVES].busy && !g.w[ASKS].busy;
        mutex_unlock(&g.mu);
        if (!idle && t >= ms)
            return 0;
        if (!idle)
            thread_sleep_ms(1);
    }
    return 1;
}

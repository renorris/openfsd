/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Event loop on kqueue (macOS and the BSDs), level-triggered.
 *
 * Entries live in a table indexed by descriptor number. kqueue reports
 * readability and writability as separate events; they are merged so a
 * socket gets one callback per pass, as on the other backends. An event for
 * a socket that a callback has since removed (or removed and replaced by a
 * new socket with the same number) is dropped.
 */
#include "net/loop_impl.h"

#ifdef LOOP_KQUEUE
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#else
#undef _POSIX_C_SOURCE /* the BSDs hide kqueue's types from strict POSIX */
#endif
#endif

#include "net/loop_time.h"

#ifdef LOOP_KQUEUE

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/event.h>
#include <sys/time.h>
#include <unistd.h>

typedef struct {
    loop_cb cb;
    void *ud;
    unsigned want; /* LOOP_READ | LOOP_WRITE asked for */
    unsigned have; /* filters registered with the kernel */
    unsigned born; /* the pass it was added in */
    unsigned pend, pend_pass; /* events gathered for it in this pass */
    int live;
} entry;

struct loop {
    loop_clock clock; /* first: loop_part */
    loop_waker waker; /* then: loop_wake */
    int kq;
    entry *tab; /* by descriptor */
    size_t cap, count;
    unsigned pass;
    struct kevent evs[LOOP_BATCH];
    int ready[LOOP_BATCH]; /* descriptors with events, in arrival order */
};

loop *loop_new(void)
{
    loop *l = calloc(1, sizeof *l);
    if (l == NULL)
        return NULL;
    l->kq = kqueue();
    if (l->kq < 0) {
        free(l);
        return NULL;
    }
    return l;
}

void loop_free(loop *l)
{
    if (l == NULL)
        return;
    loop_waker_close(l);
    close(l->kq);
    free(l->tab);
    free(l);
}

static int change(loop *l, int fd, int filter, int flags)
{
    struct kevent kev;
    EV_SET(&kev, fd, filter, flags, 0, 0, NULL);
    return kevent(l->kq, &kev, 1, NULL, 0, NULL);
}

/* Bring the kernel's filters for fd in line with `want`. */
static int sync_filters(loop *l, int fd, entry *e, unsigned want)
{
    unsigned add = want & ~e->have, del = e->have & ~want;
    if (add & LOOP_READ) {
        if (change(l, fd, EVFILT_READ, EV_ADD) != 0)
            return -1;
        e->have |= LOOP_READ;
    }
    if (add & LOOP_WRITE) {
        if (change(l, fd, EVFILT_WRITE, EV_ADD) != 0)
            return -1;
        e->have |= LOOP_WRITE;
    }
    /* Deleting fails harmlessly if the descriptor was closed meanwhile. */
    if (del & LOOP_READ)
        (void)change(l, fd, EVFILT_READ, EV_DELETE);
    if (del & LOOP_WRITE)
        (void)change(l, fd, EVFILT_WRITE, EV_DELETE);
    e->have &= ~del;
    return 0;
}

int loop_add(loop *l, sock_t s, unsigned events, loop_cb cb, void *ud)
{
    entry *e;
    if (s < 0)
        return -1;
    if ((size_t)s >= l->cap) {
        size_t cap = l->cap ? l->cap : 64u;
        entry *nt;
        while (cap <= (size_t)s)
            cap *= 2u;
        nt = realloc(l->tab, cap * sizeof *nt);
        if (nt == NULL)
            return -1;
        memset(nt + l->cap, 0, (cap - l->cap) * sizeof *nt);
        l->tab = nt;
        l->cap = cap;
    }
    e = &l->tab[s];
    if (e->live) {
        /* Never removed: its descriptor was closed (and the kernel dropped
         * its filters) or it is being added twice. Start from nothing. */
        e->have = LOOP_READ | LOOP_WRITE;
        (void)sync_filters(l, s, e, 0);
    } else {
        l->count++;
    }
    e->have = 0;
    e->cb = cb;
    e->ud = ud;
    e->born = l->pass;
    e->pend_pass = l->pass - 1u;
    e->live = 1;
    e->want = events & (LOOP_READ | LOOP_WRITE);
    if (sync_filters(l, s, e, e->want) != 0) {
        (void)sync_filters(l, s, e, 0);
        e->live = 0;
        l->count--;
        return -1;
    }
    return 0;
}

int loop_set_events(loop *l, sock_t s, unsigned events)
{
    entry *e;
    if (s < 0 || (size_t)s >= l->cap || !l->tab[s].live)
        return -1;
    e = &l->tab[s];
    events &= LOOP_READ | LOOP_WRITE;
    if (events == e->want)
        return 0;
    if (sync_filters(l, s, e, events) != 0)
        return -1;
    e->want = events;
    return 0;
}

void loop_remove(loop *l, sock_t s)
{
    entry *e;
    if (s < 0 || (size_t)s >= l->cap || !l->tab[s].live)
        return;
    e = &l->tab[s];
    (void)sync_filters(l, s, e, 0);
    e->have = 0;
    e->live = 0;
    l->count--;
}

int loop_run_once(loop *l, int timeout_ms)
{
    struct timespec ts, *tsp = NULL;
    int n, i, nready = 0, ran = 0;
    unsigned was;
    if (l->count == 0)
        return 0;
    l->pass++;
    if (timeout_ms >= 0) {
        ts.tv_sec = timeout_ms / 1000;
        ts.tv_nsec = (long)(timeout_ms % 1000) * 1000000L;
        tsp = &ts;
    }
    was = loop_wait_begin(l, timeout_ms);
    n = kevent(l->kq, NULL, 0, l->evs, LOOP_BATCH, tsp);
    loop_wait_done(l, was, n);
    if (n < 0) /* a signal is not a failure; the caller treats -1 as fatal */
        return errno == EINTR ? 0 : -1;
    /* Gather: one set of events per descriptor. */
    for (i = 0; i < n; i++) {
        const struct kevent *k = &l->evs[i];
        unsigned ev = k->filter == EVFILT_READ ? LOOP_READ : k->filter == EVFILT_WRITE ? LOOP_WRITE : 0u;
        entry *e;
        if ((size_t)k->ident >= l->cap)
            continue;
        e = &l->tab[k->ident];
        if (!e->live || e->born == l->pass)
            continue;
        if (k->flags & (EV_EOF | EV_ERROR))
            ev |= LOOP_ERROR | LOOP_READ;
        if (e->pend_pass != l->pass) {
            e->pend_pass = l->pass;
            e->pend = 0;
            l->ready[nready++] = (int)k->ident;
        }
        e->pend |= ev;
    }
    for (i = 0; i < nready; i++) {
        int fd = l->ready[i];
        entry *e = &l->tab[fd]; /* callbacks may move the table */
        unsigned ev;
        if (!e->live || e->born == l->pass)
            continue; /* removed, or replaced, by an earlier callback */
        ev = e->pend & (e->want | LOOP_ERROR);
        if (e->pend & LOOP_ERROR)
            ev |= LOOP_READ;
        if (ev == 0)
            continue;
        e->cb(l, fd, ev, e->ud);
        ran++;
    }
    return ran;
}

#endif

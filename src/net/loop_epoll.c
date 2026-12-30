/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Event loop on Linux epoll, level-triggered.
 *
 * Entries live in a table indexed by descriptor number. An event carries
 * that number; before dispatch it is checked against the table, so an event
 * taken from the kernel for a socket that a callback has since removed (or
 * removed and replaced by a new socket with the same number) is dropped.
 */
#include "net/loop_impl.h"

#include "net/loop_time.h"

#ifdef LOOP_EPOLL

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <unistd.h>

typedef struct {
    loop_cb cb;
    void *ud;
    unsigned want; /* LOOP_READ | LOOP_WRITE */
    unsigned born; /* the pass it was added in */
    int live;
} entry;

struct loop {
    loop_clock clock; /* first: loop_part */
    loop_waker waker; /* then: loop_wake */
    int ep;
    entry *tab; /* by descriptor */
    size_t cap, count;
    unsigned pass;
    struct epoll_event evs[LOOP_BATCH];
};

loop *loop_new(void)
{
    loop *l = calloc(1, sizeof *l);
    if (l == NULL)
        return NULL;
    l->ep = epoll_create1(EPOLL_CLOEXEC);
    if (l->ep < 0) {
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
    close(l->ep);
    free(l->tab);
    free(l);
}

static uint32_t to_epoll(unsigned ev)
{
    return (ev & LOOP_READ ? (uint32_t)EPOLLIN : 0u) | (ev & LOOP_WRITE ? (uint32_t)EPOLLOUT : 0u);
}

static int ctl(loop *l, int op, int fd, unsigned ev)
{
    struct epoll_event e;
    memset(&e, 0, sizeof e);
    e.events = to_epoll(ev);
    e.data.fd = fd;
    return epoll_ctl(l->ep, op, fd, &e);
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
    /* EEXIST: the caller is adding a socket it never removed. */
    if (ctl(l, EPOLL_CTL_ADD, s, events) != 0 && (errno != EEXIST || ctl(l, EPOLL_CTL_MOD, s, events) != 0))
        return -1;
    e = &l->tab[s];
    if (!e->live)
        l->count++;
    e->cb = cb;
    e->ud = ud;
    e->want = events & (LOOP_READ | LOOP_WRITE);
    e->born = l->pass;
    e->live = 1;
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
    if (ctl(l, EPOLL_CTL_MOD, s, events) != 0)
        return -1;
    e->want = events;
    return 0;
}

void loop_remove(loop *l, sock_t s)
{
    if (s < 0 || (size_t)s >= l->cap || !l->tab[s].live)
        return;
    (void)ctl(l, EPOLL_CTL_DEL, s, 0); /* fails harmlessly if already closed */
    l->tab[s].live = 0;
    l->count--;
}

int loop_run_once(loop *l, int timeout_ms)
{
    int n, i, ran = 0;
    unsigned was;
    if (l->count == 0)
        return 0;
    l->pass++;
    was = loop_wait_begin(l, timeout_ms);
    n = epoll_wait(l->ep, l->evs, LOOP_BATCH, timeout_ms);
    loop_wait_done(l, was, n);
    if (n < 0) /* a signal is not a failure; the caller treats -1 as fatal */
        return errno == EINTR ? 0 : -1;
    for (i = 0; i < n; i++) {
        int fd = l->evs[i].data.fd;
        uint32_t re = l->evs[i].events;
        unsigned ev = 0;
        entry *e;
        if ((size_t)fd >= l->cap)
            continue;
        e = &l->tab[fd];
        if (!e->live || e->born == l->pass)
            continue; /* removed, or replaced, by an earlier callback */
        if (re & EPOLLIN)
            ev |= LOOP_READ;
        if (re & EPOLLOUT)
            ev |= LOOP_WRITE;
        ev &= e->want; /* an earlier callback may have changed its mind */
        if (re & (EPOLLERR | EPOLLHUP))
            ev |= LOOP_ERROR | LOOP_READ;
        if (ev == 0)
            continue;
        e->cb(l, fd, ev, e->ud); /* may move the table */
        ran++;
    }
    return ran;
}

#endif

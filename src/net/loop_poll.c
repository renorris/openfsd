/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Event loop on poll() / WSAPoll(): Windows, and any system without epoll
 * or kqueue. The kernel is handed every socket on every pass, so a pass
 * costs the sockets that are open; everything else here is O(1), through a
 * hash table from socket to its place in the poll array.
 *
 * An entry whose socket was closed without loop_remove (POLLNVAL) gets one
 * LOOP_ERROR callback and is dropped.
 */
#include "net/loop_impl.h"

#include "net/loop_time.h"

#ifdef LOOP_POLL

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
typedef WSAPOLLFD pollfd_t;
#define do_poll(fds, n, t) WSAPoll((fds), (ULONG)(n), (t))
#else
#include <errno.h>
#include <poll.h>
typedef struct pollfd pollfd_t;
#define do_poll(fds, n, t) poll((fds), (nfds_t)(n), (t))
#endif

typedef struct {
    loop_cb cb;
    void *ud;
    int live;
} entry;

typedef struct {
    sock_t s;
    size_t idx1; /* index into fds + 1; 0 = empty */
} mapent;

struct loop {
    loop_clock clock; /* first: loop_part */
    loop_waker waker; /* then: loop_wake */
    pollfd_t *fds;
    entry *ents;
    size_t n, cap, live;
    int dirty; /* removed entries awaiting compaction */
    mapent *map; /* live sockets only; open addressing, at most half full */
    size_t map_mask;
};

loop *loop_new(void)
{
    loop *l = calloc(1, sizeof *l);
    if (l == NULL)
        return NULL;
    l->map_mask = 127u;
    l->map = calloc(l->map_mask + 1u, sizeof *l->map);
    if (l->map == NULL) {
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
    free(l->fds);
    free(l->ents);
    free(l->map);
    free(l);
}

static short to_poll_events(unsigned ev)
{
    short e = 0;
    if (ev & LOOP_READ)
        e = (short)(e | POLLIN);
    if (ev & LOOP_WRITE)
        e = (short)(e | POLLOUT);
    return e;
}

static size_t map_home(const loop *l, sock_t s)
{
    uint64_t h = (uint64_t)s * 0x9e3779b97f4a7c15u;
    return (size_t)(h >> 32) & l->map_mask;
}

/* The slot holding s, or the empty slot where it would go. */
static mapent *map_slot(const loop *l, sock_t s)
{
    size_t i = map_home(l, s);
    while (l->map[i].idx1 != 0 && l->map[i].s != s)
        i = (i + 1u) & l->map_mask;
    return &l->map[i];
}

static long find(const loop *l, sock_t s)
{
    const mapent *m = map_slot(l, s);
    return m->idx1 ? (long)(m->idx1 - 1u) : -1;
}

static void map_put(loop *l, sock_t s, size_t idx)
{
    mapent *m = map_slot(l, s);
    m->s = s;
    m->idx1 = idx + 1u;
}

/* Without tombstones: move back every later entry of the run that may
 * live at or before the gap. */
static void map_del(loop *l, sock_t s)
{
    size_t mask = l->map_mask, i = (size_t)(map_slot(l, s) - l->map), j;
    if (l->map[i].idx1 == 0)
        return;
    for (j = (i + 1u) & mask; l->map[j].idx1 != 0; j = (j + 1u) & mask) {
        size_t home = map_home(l, l->map[j].s);
        if (((j - home) & mask) >= ((j - i) & mask)) {
            l->map[i] = l->map[j];
            i = j;
        }
    }
    l->map[i].idx1 = 0;
}

static int map_reserve(loop *l)
{
    size_t size = l->map_mask + 1u, i;
    mapent *old = l->map, *nm;
    if ((l->live + 1u) * 2u <= size)
        return 0;
    nm = calloc(size * 2u, sizeof *nm);
    if (nm == NULL)
        return -1;
    l->map = nm;
    l->map_mask = size * 2u - 1u;
    for (i = 0; i < size; i++)
        if (old[i].idx1 != 0)
            map_put(l, old[i].s, old[i].idx1 - 1u);
    free(old);
    return 0;
}

static void drop(loop *l, size_t i)
{
    map_del(l, l->fds[i].fd);
    l->ents[i].live = 0;
    l->fds[i].events = 0;
    l->dirty = 1;
    l->live--;
}

int loop_add(loop *l, sock_t s, unsigned events, loop_cb cb, void *ud)
{
    long old;
    if (map_reserve(l) != 0)
        return -1;
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2u : 64u;
        pollfd_t *nf = realloc(l->fds, cap * sizeof *nf);
        entry *ne;
        if (nf == NULL)
            return -1;
        l->fds = nf;
        ne = realloc(l->ents, cap * sizeof *ne);
        if (ne == NULL)
            return -1;
        l->ents = ne;
        l->cap = cap;
    }
    /* Never removed, and its number is in use again: the old entry goes. */
    old = find(l, s);
    if (old >= 0)
        drop(l, (size_t)old);
    l->fds[l->n].fd = s;
    l->fds[l->n].events = to_poll_events(events);
    l->fds[l->n].revents = 0;
    l->ents[l->n].cb = cb;
    l->ents[l->n].ud = ud;
    l->ents[l->n].live = 1;
    map_put(l, s, l->n);
    l->n++;
    l->live++;
    return 0;
}

int loop_set_events(loop *l, sock_t s, unsigned events)
{
    long i = find(l, s);
    if (i < 0)
        return -1;
    l->fds[i].events = to_poll_events(events);
    return 0;
}

void loop_remove(loop *l, sock_t s)
{
    long i = find(l, s);
    if (i >= 0)
        drop(l, (size_t)i);
}

static void compact(loop *l)
{
    size_t i, o = 0;
    for (i = 0; i < l->n; i++) {
        if (!l->ents[i].live)
            continue;
        if (o != i) {
            l->fds[o] = l->fds[i];
            l->ents[o] = l->ents[i];
            map_put(l, l->fds[o].fd, o);
        }
        o++;
    }
    l->n = o;
    l->dirty = 0;
}

#ifdef _WIN32
/* WSAPoll fails the whole call (WSAENOTSOCK) when an entry's socket was
 * closed without loop_remove, where poll marks that entry POLLNVAL and goes
 * on. Mark those entries POLLNVAL here, so the pass drops them the same way;
 * returns how many. */
static int mark_closed(loop *l)
{
    size_t i;
    int k = 0;
    for (i = 0; i < l->n; i++) {
        int type = 0, len = (int)sizeof type;
        l->fds[i].revents = 0;
        if (!l->ents[i].live)
            continue;
        if (getsockopt(l->fds[i].fd, SOL_SOCKET, SO_TYPE, (char *)&type, &len) != 0 &&
            WSAGetLastError() == WSAENOTSOCK) {
            l->fds[i].revents = POLLNVAL;
            k++;
        }
    }
    return k;
}
#endif

int loop_run_once(loop *l, int timeout_ms)
{
    size_t i, n;
    int r, ran = 0;
    unsigned was;
    if (l->dirty)
        compact(l);
    if (l->n == 0)
        return 0;
    was = loop_wait_begin(l, timeout_ms);
    r = do_poll(l->fds, l->n, timeout_ms);
    loop_wait_done(l, was, r);
    if (r < 0) {
        /* Transient: a signal, or the kernel briefly out of memory. The
         * caller treats -1 as fatal and stops both servers. */
#ifdef _WIN32
        int err = WSAGetLastError();
        if (err == WSAENOBUFS)
            return 0;
        if (err != WSAENOTSOCK || (r = mark_closed(l)) == 0)
            return -1;
#else
        if (errno == EINTR || errno == EAGAIN || errno == ENOMEM)
            return 0;
        return -1;
#endif
    }
    /* Entries appended by callbacks during this pass are not dispatched. */
    n = l->n;
    for (i = 0; i < n && r > 0; i++) {
        unsigned ev = 0;
        short re = l->fds[i].revents;
        if (re == 0)
            continue;
        r--;
        l->fds[i].revents = 0;
        if (!l->ents[i].live)
            continue;
        if (re & POLLIN)
            ev |= LOOP_READ;
        if (re & POLLOUT)
            ev |= LOOP_WRITE;
        if (re & (POLLERR | POLLHUP | POLLNVAL))
            ev |= LOOP_ERROR | LOOP_READ;
        l->ents[i].cb(l, l->fds[i].fd, ev, l->ents[i].ud);
        ran++;
        /* POLLNVAL: the socket was closed without loop_remove. poll would
         * report it on every pass (a busy loop), and its number may be
         * reused, so drop the entry whatever the callback did. */
        if ((re & POLLNVAL) && l->ents[i].live)
            drop(l, i);
    }
    return ran;
}

#endif

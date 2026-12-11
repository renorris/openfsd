#include "net/loop.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
typedef WSAPOLLFD pollfd_t;
#define do_poll(fds, n, t) WSAPoll((fds), (ULONG)(n), (t))
#else
#include <errno.h>
#include <poll.h>
#include <time.h>
typedef struct pollfd pollfd_t;
#define do_poll(fds, n, t) poll((fds), (nfds_t)(n), (t))
#endif

typedef struct {
    loop_cb cb;
    void *ud;
    int live;
} entry;

struct loop {
    pollfd_t *fds;
    entry *ents;
    size_t n, cap;
    int dirty; /* removed entries awaiting compaction */
};

loop *loop_new(void)
{
    loop *l = calloc(1, sizeof *l);
    return l;
}

void loop_free(loop *l)
{
    if (l == NULL)
        return;
    free(l->fds);
    free(l->ents);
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

static long find(const loop *l, sock_t s)
{
    size_t i;
    for (i = 0; i < l->n; i++)
        if (l->ents[i].live && l->fds[i].fd == s)
            return (long)i;
    return -1;
}

int loop_add(loop *l, sock_t s, unsigned events, loop_cb cb, void *ud)
{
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
    l->fds[l->n].fd = s;
    l->fds[l->n].events = to_poll_events(events);
    l->fds[l->n].revents = 0;
    l->ents[l->n].cb = cb;
    l->ents[l->n].ud = ud;
    l->ents[l->n].live = 1;
    l->n++;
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
    if (i < 0)
        return;
    l->ents[i].live = 0;
    l->fds[i].events = 0;
    l->dirty = 1;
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
        }
        o++;
    }
    l->n = o;
    l->dirty = 0;
}

int loop_run_once(loop *l, int timeout_ms)
{
    size_t i, n;
    int r, ran = 0;
    if (l->dirty)
        compact(l);
    if (l->n == 0)
        return 0;
    r = do_poll(l->fds, l->n, timeout_ms);
    if (r < 0) {
        /* Transient: a signal, or the kernel briefly out of memory. The
         * caller treats -1 as fatal and stops both servers. */
#ifdef _WIN32
        if (WSAGetLastError() == WSAENOBUFS)
            return 0;
#else
        if (errno == EINTR || errno == EAGAIN || errno == ENOMEM)
            return 0;
#endif
        return -1;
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
        if ((re & POLLNVAL) && l->ents[i].live) {
            l->ents[i].live = 0;
            l->fds[i].events = 0;
            l->dirty = 1;
        }
    }
    return ran;
}

long long loop_now_ms(void)
{
#ifdef _WIN32
    return (long long)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000L;
#endif
}

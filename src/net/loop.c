/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The parts of the event loop every backend shares. The loop itself is in
 * loop_epoll.c, loop_kqueue.c or loop_poll.c (see loop_impl.h). */
#include "net/loop_impl.h"

#include "net/clock.h"
#include "net/loop_time.h"

#include <errno.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#endif

#include "core/thread.h"

const char *loop_backend(void)
{
#if defined(LOOP_EPOLL)
    return "epoll";
#elif defined(LOOP_KQUEUE)
    return "kqueue";
#else
    return "poll";
#endif
}

long long loop_now_ms(void) { return clock_mono_ns() / 1000000; }

long long loop_now_us(void) { return clock_mono_ns() / 1000; }

long long loop_unix_us(void) { return clock_unix_ns() / 1000; }

/* ---- where the time goes ---- */

static loop_clock *clock_of(loop *l) { return (loop_clock *)(void *)l; } /* its first member */
static loop_waker *waker_of(loop *l) { return &((loop_head *)(void *)l)->waker; }

/* What has passed since the last look goes to the part it was in. */
static void count_until_now(loop_clock *c)
{
    long long now = loop_now_us();
    if (c->at_us != 0 && now > c->at_us)
        c->sum.us[c->part] += (unsigned long long)(now - c->at_us);
    c->at_us = now;
}

unsigned loop_part(loop *l, unsigned part)
{
    loop_clock *c = clock_of(l);
    unsigned was;
    if (c == NULL)
        return LOOP_T_OTHER;
    was = c->part;
    if (part != was) {
        if (!c->fresh)
            count_until_now(c);
        c->fresh = c->quiet = 0; /* now it works */
        c->part = part;
    }
    return was;
}

void loop_part_none(loop *l, unsigned was)
{
    loop_clock *c = clock_of(l);
    if (c == NULL || c->part == was)
        return;
    c->part = was;
    c->fresh = 1;
}

long long loop_look(loop *l)
{
    loop_clock *c = clock_of(l);
    if (c == NULL)
        return loop_now_us();
    count_until_now(c);
    c->fresh = 1;
    return c->at_us;
}

long long loop_time_us(loop *l)
{
    loop_clock *c = clock_of(l);
    if (c == NULL || !(c->fresh || c->quiet))
        return loop_look(l);
    c->fresh = 1;
    return c->at_us;
}

long long loop_time_ms(loop *l) { return loop_time_us(l) / 1000; }

long long loop_last_us(const loop *l)
{
    const loop_clock *c = (const loop_clock *)(const void *)l;
    return c != NULL && c->at_us != 0 ? c->at_us : loop_now_us();
}

void loop_get_times(loop *l, loop_times *out)
{
    if (l == NULL) {
        memset(out, 0, sizeof *out);
        return;
    }
    if (!clock_of(l)->fresh)
        count_until_now(clock_of(l));
    *out = clock_of(l)->sum;
}

int loop_load_due(const loop_load *ld, long long now_us)
{
    return ld->n == 0 || now_us - ld->look[(ld->n - 1u) % LOAD_LOOKS].at_us >= LOAD_STEP_US;
}

unsigned loop_load_look(loop_load *ld, long long now_us, long long idle_us, long long cpu_us)
{
    unsigned i = ld->n % LOAD_LOOKS, first = ld->n < LOAD_LOOKS ? 0u : (ld->n + 1u) % LOAD_LOOKS;
    long long all, busy;
    ld->look[i].at_us = now_us;
    ld->look[i].idle_us = idle_us;
    ld->look[i].cpu_us = cpu_us;
    ld->n++;
    if (ld->n < LOAD_LOOKS)
        return ld->pct; /* 0: too short to say */
    all = now_us - ld->look[first].at_us;
    busy = all - (idle_us - ld->look[first].idle_us);
    if (cpu_us >= 0 && cpu_us - ld->look[first].cpu_us < busy)
        busy = cpu_us - ld->look[first].cpu_us;
    ld->pct = busy <= 0 || all <= 0 ? 0u : busy >= all ? 100u : (unsigned)(busy * 100 / all);
    return ld->pct;
}

unsigned loop_busy_pct(loop *l)
{
    loop_clock *c = clock_of(l);
    if (c == NULL)
        return 0;
    if (!loop_load_due(&c->load, c->at_us)) /* at_us: when the wait in loop_run_once ended, or later */
        return c->load.pct;
    return loop_load_look(&c->load, c->at_us, (long long)c->sum.us[LOOP_T_WAIT], thread_cpu_us());
}

const char *loop_part_name(unsigned part)
{
    static const char *const name[LOOP_T_N] = {"other", "wait", "receive", "interest", "snapshot",
                                               "send", "voice", "fsd",     "web",      "sweatbox"};
    return part < LOOP_T_N ? name[part] : "";
}

unsigned loop_wait_begin(loop *l, int timeout_ms)
{
    clock_of(l)->sum.passes++;
    return timeout_ms == 0 ? clock_of(l)->part : loop_part(l, LOOP_T_WAIT);
}

static void wait_over(loop *l, unsigned was, int n)
{
    loop_clock *c = clock_of(l);
    const loop_waker *w = waker_of(l);
    c->fresh = c->quiet = 0;
    if (c->part == LOOP_T_WAIT || w->woke != NULL) {
        count_until_now(c);
        c->part = was;
        c->quiet = n <= 0; /* else the callbacks come now */
    }
    if (w->woke != NULL)
        w->woke(w->woke_ud, c->at_us);
}

void loop_wait_done(loop *l, unsigned was, int n)
{
#ifdef _WIN32
    int e = WSAGetLastError();
    wait_over(l, was, n);
    WSASetLastError(e);
#else
    int e = errno;
    wait_over(l, was, n);
    errno = e;
#endif
}

/* ---- waking it ---- */

static void on_wake(loop *l, sock_t s, unsigned events, void *ud)
{
    char drain[64];
    (void)l;
    (void)events;
    (void)ud;
    while (sock_recv(s, drain, sizeof drain) > 0) {
    }
}

int loop_wakeable(loop *l)
{
    loop_waker *w = waker_of(l);
    if (w->on)
        return 0;
    if (sock_pair(w->s) != 0)
        return -1;
    if (loop_add(l, w->s[0], LOOP_READ, on_wake, NULL) != 0) {
        sock_close(w->s[0]);
        sock_close(w->s[1]);
        return -1;
    }
    w->on = 1;
    return 0;
}

/* sock_send is one send(), which a signal handler may call. */
void loop_wake(loop *l)
{
    char b = 1;
#ifdef _WIN32
    int e = WSAGetLastError();
#else
    int e = errno;
#endif
    if (l != NULL && waker_of(l)->on)
        (void)sock_send(waker_of(l)->s[1], &b, 1); /* no room: it is about to wake anyway */
#ifdef _WIN32
    WSASetLastError(e);
#else
    errno = e;
#endif
}

void loop_on_woke(loop *l, loop_woke_fn fn, void *ud)
{
    waker_of(l)->woke = fn;
    waker_of(l)->woke_ud = ud;
}

void loop_waker_close(loop *l)
{
    loop_waker *w = waker_of(l);
    if (!w->on)
        return;
    w->on = 0;
    loop_remove(l, w->s[0]);
    sock_close(w->s[0]);
    sock_close(w->s[1]);
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The parts of the event loop every backend shares. The loop itself is in
 * loop_epoll.c, loop_kqueue.c or loop_poll.c (see loop_impl.h). */
#include "net/loop_impl.h"

#include "net/loop_time.h"

#include <errno.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#else
#include <time.h>
#endif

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

long long loop_now_us(void)
{
#ifdef _WIN32
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (long long)(c.QuadPart / f.QuadPart * 1000000LL + c.QuadPart % f.QuadPart * 1000000LL / f.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000L;
#endif
}

long long loop_unix_us(void)
{
#ifdef _WIN32
    /* The precise clock is there from Windows 8 on; the other one ticks
     * every 1 to 16 ms. Looked up, because client programs load this too. */
    typedef void(WINAPI * precise_fn)(LPFILETIME);
    HMODULE k = GetModuleHandleA("kernel32.dll");
    precise_fn fn = k ? (precise_fn)(void (*)(void))GetProcAddress(k, "GetSystemTimePreciseAsFileTime") : NULL;
    FILETIME f;
    if (fn != NULL)
        fn(&f);
    else
        GetSystemTimeAsFileTime(&f);
    return (long long)((((unsigned long long)f.dwHighDateTime << 32) | f.dwLowDateTime) / 10u) - 11644473600000000LL;
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (long long)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000L;
#endif
}

/* ---- where the time goes ---- */

static loop_clock *clock_of(loop *l) { return (loop_clock *)(void *)l; } /* its first member */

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
        count_until_now(c);
        c->part = part;
    }
    return was;
}

void loop_get_times(loop *l, loop_times *out)
{
    if (l == NULL) {
        memset(out, 0, sizeof *out);
        return;
    }
    count_until_now(clock_of(l));
    *out = clock_of(l)->sum;
}

const char *loop_part_name(unsigned part)
{
    static const char *const name[LOOP_T_N] = {"other", "wait", "receive", "interest", "snapshot",
                                               "send", "voice", "fsd",     "web"};
    return part < LOOP_T_N ? name[part] : "";
}

unsigned loop_wait_begin(loop *l, int timeout_ms)
{
    clock_of(l)->sum.passes++;
    return timeout_ms == 0 ? clock_of(l)->part : loop_part(l, LOOP_T_WAIT);
}

void loop_wait_done(loop *l, unsigned was)
{
#ifdef _WIN32
    int e = WSAGetLastError();
    (void)loop_part(l, was);
    WSASetLastError(e);
#else
    int e = errno;
    (void)loop_part(l, was);
    errno = e;
#endif
}

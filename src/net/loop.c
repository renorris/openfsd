/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The parts of the event loop every backend shares. The loop itself is in
 * loop_epoll.c, loop_kqueue.c or loop_poll.c (see loop_impl.h). */
#include "net/loop_impl.h"

#include "net/loop.h"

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

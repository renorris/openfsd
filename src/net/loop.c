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

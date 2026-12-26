/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The voice thread's wait and priority: platform code (AGENTS.md). */

/* macOS hides the thread classes under strict POSIX. */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include "audio/vthread.h"

#include <stdlib.h>

#include "core/atomic.h"
#include "core/log.h"
#include "net/loop.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */
#include "text/voice.h"

/* `set` is stored before the event or the byte is sent, and only the waiter
 * clears it. So a waiter that finds an event but nothing set has a stale one
 * and waits on, and a signal that finds it set may leave out the system call. */

#ifdef _WIN32

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

struct vwake {
    a32 set;
    HANDLE ev;
    HANDLE timer;      /* to about 0.5 ms, from Windows 10 1803 on; NULL without */
    HMODULE winmm;     /* before that: the system's clock is set to 1 ms meanwhile */
};

typedef UINT(WINAPI *time_period_fn)(UINT ms);

static FARPROC sys_fn(HMODULE m, const char *name) { return m != NULL ? GetProcAddress(m, name) : NULL; }

/* From the system's directory only: this runs inside other programs. */
static HMODULE sys_dll(const wchar_t *name) { return LoadLibraryExW(name, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32); }

vwake *vwake_new(int fine)
{
    vwake *w = calloc(1, sizeof *w);
    if (w == NULL)
        return NULL;
    w->ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (w->ev == NULL) {
        free(w);
        return NULL;
    }
    if (fine) {
        w->timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (w->timer == NULL) {
            time_period_fn begin;
            w->winmm = sys_dll(L"winmm.dll");
            begin = (time_period_fn)(void (*)(void))sys_fn(w->winmm, "timeBeginPeriod");
            if (begin != NULL)
                begin(1);
        }
    }
    return w;
}

void vwake_free(vwake *w)
{
    if (w == NULL)
        return;
    if (w->winmm != NULL) {
        time_period_fn end = (time_period_fn)(void (*)(void))sys_fn(w->winmm, "timeEndPeriod");
        if (end != NULL)
            end(1);
        FreeLibrary(w->winmm);
    }
    if (w->timer != NULL)
        CloseHandle(w->timer);
    CloseHandle(w->ev);
    free(w);
}

static void send_wake(vwake *w) { SetEvent(w->ev); }

/* Waits for a wake or `us` microseconds, or less. */
static void wait_for(vwake *w, uint64_t us)
{
    if (us > 60000000u)
        us = 60000000u;
    if (w->timer != NULL && us > 0) {
        LARGE_INTEGER due;
        due.QuadPart = -(LONGLONG)(us * 10u);
        if (SetWaitableTimer(w->timer, &due, 0, NULL, NULL, FALSE)) {
            HANDLE h[2];
            h[0] = w->ev;
            h[1] = w->timer;
            WaitForMultipleObjects(2, h, FALSE, INFINITE);
            return;
        }
    }
    WaitForSingleObject(w->ev, (DWORD)((us + 999u) / 1000u));
}

typedef struct {
    HMODULE avrt;
    HANDLE task;
} raised;

static int raise_priority(raised *r)
{
    typedef HANDLE(WINAPI * set_fn)(LPCWSTR task, LPDWORD index);
    set_fn set;
    DWORD index = 0;
    int ok = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST) != 0;
    r->task = NULL;
    r->avrt = sys_dll(L"avrt.dll");
    set = (set_fn)(void (*)(void))sys_fn(r->avrt, "AvSetMmThreadCharacteristicsW");
    if (set != NULL)
        r->task = set(L"Pro Audio", &index);
    return ok || r->task != NULL;
}

static void lower_priority(raised *r)
{
    typedef BOOL(WINAPI * revert_fn)(HANDLE task);
    revert_fn revert = (revert_fn)(void (*)(void))sys_fn(r->avrt, "AvRevertMmThreadCharacteristics");
    if (r->task != NULL && revert != NULL)
        revert(r->task);
    if (r->avrt != NULL)
        FreeLibrary(r->avrt);
}

#else

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>

/* A pipe: macOS has no semaphore with a timeout that a callback may signal,
 * and a condition variable would need a lock there. */
struct vwake {
    a32 set;
    int fd[2];
};

vwake *vwake_new(int fine)
{
    vwake *w = calloc(1, sizeof *w);
    int i;
    (void)fine; /* poll is exact to the millisecond */
    if (w == NULL)
        return NULL;
    if (pipe(w->fd) != 0) {
        free(w);
        return NULL;
    }
    for (i = 0; i < 2; i++) {
        (void)fcntl(w->fd[i], F_SETFD, FD_CLOEXEC);
        (void)fcntl(w->fd[i], F_SETFL, O_NONBLOCK);
    }
    return w;
}

void vwake_free(vwake *w)
{
    if (w == NULL)
        return;
    close(w->fd[0]);
    close(w->fd[1]);
    free(w);
}

static void send_wake(vwake *w)
{
    ssize_t n = write(w->fd[1], "", 1);
    (void)n; /* full: then it is readable already */
}

static void wait_for(vwake *w, uint64_t us)
{
    struct pollfd p;
    p.fd = w->fd[0];
    p.events = POLLIN;
    p.revents = 0;
    if (us > 60000000u)
        us = 60000000u;
    if (poll(&p, 1, (int)((us + 999u) / 1000u)) > 0) {
        char drop[16];
        while (read(w->fd[0], drop, sizeof drop) == (ssize_t)sizeof drop) {
        }
    }
}

typedef struct {
    int unused;
} raised;

static int raise_priority(raised *r)
{
    r->unused = 0;
#ifdef __APPLE__
    return pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0) == 0;
#else
    {
        struct sched_param sp = {0};
        sp.sched_priority = sched_get_priority_min(SCHED_RR) + 5;
        return pthread_setschedparam(pthread_self(), SCHED_RR, &sp) == 0;
    }
#endif
}

static void lower_priority(raised *r) { (void)r; }

#endif

void vwake_signal(vwake *w)
{
    if (a32_swap(&w->set, 1) == 0)
        send_wake(w);
}

int vwake_wait(vwake *w, uint64_t until_us)
{
    for (;;) {
        uint64_t now;
        if (a32_swap(&w->set, 0) != 0)
            return 1;
        now = (uint64_t)loop_now_us();
        if (now >= until_us)
            return 0;
        wait_for(w, until_us - now);
    }
}

struct vthread {
    vthread_config cfg;
    vwake *wake;
    thread_t thread;
    a32 stopping, raised;
};

static void run(void *arg)
{
    vthread *t = arg;
    raised r;
    int ok = raise_priority(&r), woken = 0;
    a32_store(&t->raised, (uint32_t)ok);
    if (!ok)
        log_debug(TE(voice_log_normal_priority));
    if (t->cfg.begin != NULL)
        t->cfg.begin(t->cfg.ud);
    while (a32_load(&t->stopping) == 0) {
        uint64_t next = t->cfg.step(t->cfg.ud, (uint64_t)loop_now_us(), woken);
        woken = vwake_wait(t->wake, next);
    }
    if (t->cfg.end != NULL)
        t->cfg.end(t->cfg.ud);
    lower_priority(&r);
}

vthread *vthread_start(const vthread_config *cfg)
{
    vthread *t = calloc(1, sizeof *t);
    if (t == NULL)
        return NULL;
    t->cfg = *cfg;
    t->wake = vwake_new(1);
    if (t->wake == NULL || thread_start(&t->thread, run, t) != 0) {
        vwake_free(t->wake);
        free(t);
        return NULL;
    }
    return t;
}

void vthread_wake(vthread *t) { vwake_signal(t->wake); }

int vthread_raised(const vthread *t) { return a32_load(&t->raised) != 0; }

void vthread_stop(vthread *t)
{
    if (t == NULL)
        return;
    a32_store(&t->stopping, 1);
    vwake_signal(t->wake);
    thread_join(t->thread);
    vwake_free(t->wake);
    free(t);
}

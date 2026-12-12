/* macOS hides _SC_NPROCESSORS_ONLN under strict POSIX. */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include "core/thread.h"

#include <stdlib.h>

typedef struct {
    thread_fn fn;
    void *arg;
} thread_start_ctx;

#ifdef _WIN32

static DWORD WINAPI thread_trampoline(LPVOID p)
{
    thread_start_ctx ctx = *(thread_start_ctx *)p;
    free(p);
    ctx.fn(ctx.arg);
    return 0;
}

int thread_start(thread_t *t, thread_fn fn, void *arg)
{
    thread_start_ctx *ctx = malloc(sizeof *ctx);
    if (ctx == NULL)
        return -1;
    ctx->fn = fn;
    ctx->arg = arg;
    *t = CreateThread(NULL, 0, thread_trampoline, ctx, 0, NULL);
    if (*t == NULL) {
        free(ctx);
        return -1;
    }
    return 0;
}

void thread_join(thread_t t)
{
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
}

void mutex_init(mutex_t *m) { InitializeCriticalSection(m); }
void mutex_destroy(mutex_t *m) { DeleteCriticalSection(m); }
void mutex_lock(mutex_t *m) { EnterCriticalSection(m); }
void mutex_unlock(mutex_t *m) { LeaveCriticalSection(m); }
void cond_init(cond_t *c) { InitializeConditionVariable(c); }
void cond_destroy(cond_t *c) { (void)c; }
void cond_wait(cond_t *c, mutex_t *m) { SleepConditionVariableCS(c, m, INFINITE); }
void cond_signal(cond_t *c) { WakeConditionVariable(c); }
void cond_broadcast(cond_t *c) { WakeAllConditionVariable(c); }

unsigned thread_cpu_count(void)
{
    DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return n ? (unsigned)n : 1u;
}

void thread_sleep_ms(unsigned ms) { Sleep(ms); }

#else

#include <errno.h>
#include <time.h>
#include <unistd.h>

static void *thread_trampoline(void *p)
{
    thread_start_ctx ctx = *(thread_start_ctx *)p;
    free(p);
    ctx.fn(ctx.arg);
    return NULL;
}

int thread_start(thread_t *t, thread_fn fn, void *arg)
{
    thread_start_ctx *ctx = malloc(sizeof *ctx);
    if (ctx == NULL)
        return -1;
    ctx->fn = fn;
    ctx->arg = arg;
    if (pthread_create(t, NULL, thread_trampoline, ctx) != 0) {
        free(ctx);
        return -1;
    }
    return 0;
}

void thread_join(thread_t t) { pthread_join(t, NULL); }
void mutex_init(mutex_t *m) { pthread_mutex_init(m, NULL); }
void mutex_destroy(mutex_t *m) { pthread_mutex_destroy(m); }
void mutex_lock(mutex_t *m) { pthread_mutex_lock(m); }
void mutex_unlock(mutex_t *m) { pthread_mutex_unlock(m); }
void cond_init(cond_t *c) { pthread_cond_init(c, NULL); }
void cond_destroy(cond_t *c) { pthread_cond_destroy(c); }
void cond_wait(cond_t *c, mutex_t *m) { pthread_cond_wait(c, m); }
void cond_signal(cond_t *c) { pthread_cond_signal(c); }
void cond_broadcast(cond_t *c) { pthread_cond_broadcast(c); }

unsigned thread_cpu_count(void)
{
#ifdef _SC_NPROCESSORS_ONLN
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (unsigned)n : 1u;
#else
    return 1u;
#endif
}

void thread_sleep_ms(unsigned ms)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000);
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
        ;
}

#endif

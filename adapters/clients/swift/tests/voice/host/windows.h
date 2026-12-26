/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* As much of Windows as native/sw_voice.c needs, on POSIX threads: for the test on this computer. */
#ifndef HOST_WINDOWS_H
#define HOST_WINDOWS_H

#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#define WINAPI
#define TRUE 1
#define FALSE 0
#define WAIT_OBJECT_0 0u
#define HEAP_ZERO_MEMORY 8u

typedef int32_t LONG, BOOL;
typedef uint32_t DWORD;
typedef uint64_t ULONGLONG;
typedef void *HANDLE;

typedef pthread_rwlock_t SRWLOCK;
#define SRWLOCK_INIT PTHREAD_RWLOCK_INITIALIZER
#define AcquireSRWLockExclusive(l) ((void)pthread_rwlock_wrlock(l))
#define TryAcquireSRWLockExclusive(l) (pthread_rwlock_trywrlock(l) == 0)
#define ReleaseSRWLockExclusive(l) ((void)pthread_rwlock_unlock(l))
#define AcquireSRWLockShared(l) ((void)pthread_rwlock_rdlock(l))
#define ReleaseSRWLockShared(l) ((void)pthread_rwlock_unlock(l))

#define InterlockedExchange(p, v) __atomic_exchange_n((p), (LONG)(v), __ATOMIC_SEQ_CST)
#define InterlockedIncrement(p) __atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedDecrement(p) __atomic_sub_fetch((p), 1, __ATOMIC_SEQ_CST)

extern uint64_t host_ms; /* the test moves the clock */
#define GetTickCount64() host_ms
#define GetTickCount() ((DWORD)host_ms)

#define GetProcessHeap() ((void *)0)
#define HeapAlloc(h, flags, n) ((void)(h), calloc(1, (n)))
#define HeapFree(h, flags, p) ((void)(h), free(p))

static inline DWORD GetCurrentThreadId(void)
{
    static LONG last;
    static __thread LONG id;
    if (id == 0)
        id = InterlockedIncrement(&last);
    return (DWORD)id;
}

typedef struct { pthread_t t; DWORD (*fn)(void *); void *arg; } host_thread;

static inline void *host_thread_main(void *arg)
{
    host_thread *h = arg;
    (void)h->fn(h->arg);
    return NULL;
}

static inline HANDLE CreateThread(void *sa, size_t stack, DWORD (*fn)(void *), void *arg, DWORD flags, DWORD *id)
{
    host_thread *h = malloc(sizeof *h);
    (void)sa; (void)stack; (void)flags; (void)id;
    if (h == NULL)
        return NULL;
    h->fn = fn;
    h->arg = arg;
    if (pthread_create(&h->t, NULL, host_thread_main, h) != 0) {
        free(h);
        return NULL;
    }
    return h;
}

/* Waits for as long as it takes: a thread that does not end hangs the test. */
static inline DWORD WaitForSingleObject(HANDLE h, DWORD ms)
{
    (void)ms;
    return pthread_join(((host_thread *)h)->t, NULL) == 0 ? WAIT_OBJECT_0 : 1u;
}
static inline BOOL CloseHandle(HANDLE h)
{
    free(h);
    return TRUE;
}
static inline void Sleep(DWORD ms)
{
    struct timespec t = {(time_t)(ms / 1000), (long)(ms % 1000) * 1000000L};
    (void)nanosleep(&t, NULL);
}

#endif

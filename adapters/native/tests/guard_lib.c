/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A stand-in for the adapter library that faults on demand (guard_test.c).
 * Threads and locks as in src/core/thread.c and in the sound library. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <string.h>

#define GUARD_LIB
#include "guard_lib.h"

static CRITICAL_SECTION lock, other;
static SRWLOCK slim = SRWLOCK_INIT;
static CONDITION_VARIABLE cond;
static HANDLE has_lock;
static volatile int counter, never;
static int fault, after;

/* no address the compiler knows */
static volatile int *volatile nowhere = (volatile int *)(INT_PTR)16;

static __attribute__((noinline)) int deep(volatile char *up, int n)
{
    volatile char here[4096];
    here[0] = up[0];
    here[n % 4096] = (char)n;
    return n < 0 ? 0 : deep(here, n + 1) + here[1];
}

static DWORD WINAPI worker(void *arg)
{
    (void)arg;
    if (fault == AT_LOCKED) {
        EnterCriticalSection(&other);
        EnterCriticalSection(&lock);
        EnterCriticalSection(&lock);
    } else if (fault == AT_SLIM) {
        AcquireSRWLockExclusive(&slim);
    }
    SetEvent(has_lock);
    Sleep((DWORD)after);
    switch (fault) {
    case AT_SYSTEM: {
        char b[64];
        (void)lstrcpynA((char *)(uintptr_t)nowhere, b, 1);  /* a system function that takes care of itself */
        memmove((void *)(uintptr_t)nowhere, (void *)(uintptr_t)(nowhere + 100000), 30000u + (unsigned)counter);
        break;
    }
    case AT_OVERFLOW: {
        volatile char b[2] = {0, 0};
        counter = deep(b, 1);
        break;
    }
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    case AT_HANDLED: counter = IsBadReadPtr((const void *)(uintptr_t)nowhere, 4) ? 7 : 8; break;
#pragma GCC diagnostic pop
    case AT_NOTHING: break;
    default: *nowhere = 1;
    }
    return 5;
}

void lib_open(void)
{
    InitializeCriticalSection(&lock);
    InitializeCriticalSection(&other);
    InitializeConditionVariable(&cond);
    has_lock = CreateEventW(NULL, TRUE, FALSE, NULL);
}

void lib_begin(int what, int after_ms)
{
    HANDLE t;
    fault = what;
    after = after_ms;
    ResetEvent(has_lock);
    t = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    (void)WaitForSingleObject(has_lock, INFINITE);
    CloseHandle(t);
}

int lib_ask(void)
{
    EnterCriticalSection(&lock);
    LeaveCriticalSection(&lock);
    return 42;
}

int lib_ask_slim(void)
{
    AcquireSRWLockExclusive(&slim);
    ReleaseSRWLockExclusive(&slim);
    return 42;
}

static DWORD WINAPI sleeper(void *arg)
{
    (void)arg;
    EnterCriticalSection(&other);
    while (!never)
        (void)SleepConditionVariableCS(&cond, &other, INFINITE);
    LeaveCriticalSection(&other);
    return 0;
}

void *lib_sleeper(void) { return CreateThread(NULL, 0, sleeper, NULL, 0, NULL); }

int lib_join(void *thread)
{
    (void)WaitForSingleObject(thread, INFINITE);
    return 42;
}

int lib_fault_here(int locked)
{
    if (locked)
        EnterCriticalSection(&lock);
    *nowhere = 1;
    return 42;
}

static DWORD WINAPI count(void *arg)
{
    int i;
    for (i = 0; i < 20000; i++) {
        EnterCriticalSection(&lock);
        counter = counter + 1;
        LeaveCriticalSection(&lock);
        AcquireSRWLockExclusive(&slim);
        counter = counter + 0;
        ReleaseSRWLockExclusive(&slim);
    }
    return (DWORD)(INT_PTR)arg;
}

int lib_works(void)
{
    HANDLE t[4], s;
    CRITICAL_SECTION mine;
    DWORD code = 0;
    int i;
    counter = 0;
    for (i = 0; i < 4; i++)
        if ((t[i] = CreateThread(NULL, 0, count, (void *)(INT_PTR)(i + 10), 0, NULL)) == NULL)
            return 1;
    if (WaitForMultipleObjects(4, t, FALSE, 0) != WAIT_TIMEOUT && counter == 0)
        return 2;
    if (WaitForMultipleObjects(4, t, TRUE, 20000) != WAIT_OBJECT_0)
        return 3;
    for (i = 0; i < 4; i++) {
        if (!GetExitCodeThread(t[i], &code) || code != (DWORD)i + 10u)
            return 4;
        CloseHandle(t[i]);
    }
    if (counter < 60000) /* the slim lock's part is not exact, the other one is not lost */
        return 5;
    if (WaitForSingleObject(has_lock, 30) != WAIT_TIMEOUT)
        return 6;
    InitializeCriticalSection(&mine); /* of a session that comes and goes */
    EnterCriticalSection(&mine);
    if (SleepConditionVariableCS(&cond, &mine, 40) || GetLastError() != ERROR_TIMEOUT)
        return 7;
    LeaveCriticalSection(&mine);
    DeleteCriticalSection(&mine);
    memset(&mine, 0xaa, sizeof mine);
    s = lib_sleeper();
    if (WaitForSingleObject(s, 900) != WAIT_TIMEOUT) /* longer than one look */
        return 8;
    EnterCriticalSection(&other);
    never = 1;
    LeaveCriticalSection(&other);
    WakeAllConditionVariable(&cond);
    if (WaitForSingleObject(s, 5000) != WAIT_OBJECT_0)
        return 9;
    CloseHandle(s);
    return 0;
}

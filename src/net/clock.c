/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "net/clock.h"

#include "net/clock_impl.h"

#include <stddef.h>

#ifdef _WIN32

#include <windows.h>

int64_t clock_mono_ns(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return c.QuadPart / f.QuadPart * 1000000000LL + c.QuadPart % f.QuadPart * 1000000000LL / f.QuadPart;
}

int64_t clock_unix_ns(void)
{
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
    return ((int64_t)((uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime) - 116444736000000000LL) * 100;
}

const char *clock_backend(void) { return "windows"; }

#else

#include <string.h>

#include "core/atomic.h"

/* Linux, 64 bits: the function's name in the vDSO and its version, for each
 * kind of processor (vdso(7)). Its struct timespec is the C library's. */
#if defined(__linux__) && defined(__LP64__)
#if defined(__x86_64__)
#define VDSO_NAME "__vdso_clock_gettime"
#define VDSO_VERSION "LINUX_2.6"
#elif defined(__aarch64__)
#define VDSO_NAME "__kernel_clock_gettime"
#define VDSO_VERSION "LINUX_2.6.39"
#elif defined(__riscv)
#define VDSO_NAME "__vdso_clock_gettime"
#define VDSO_VERSION "LINUX_4.15"
#endif
#endif

#ifdef VDSO_NAME

#include <sys/auxv.h>

#include "net/vdso.h"

#define FIRST 4096u /* the image begins with a page, and no page is smaller */

static clock_get_fn find(void)
{
    static const clockid_t ours[2] = {CLOCK_MONOTONIC, CLOCK_REALTIME};
    unsigned long at = getauxval(AT_SYSINFO_EHDR);
    const uint8_t *p;
    clock_get_fn fn;
    size_t len, off, i;
    if (at == 0)
        return NULL;
    memcpy(&p, &at, sizeof p);
    len = vdso_length(p, FIRST);
    off = len > 0 ? vdso_find(p, len, VDSO_NAME, VDSO_VERSION) : 0;
    if (off == 0)
        return NULL;
    p += off;
    memcpy(&fn, &p, sizeof fn); /* C99 has no cast from the one kind of pointer to the other */
    for (i = 0; i < 2; i++) {
        struct timespec ts;
        if (fn(ours[i], &ts) != 0)
            return NULL;
    }
    return fn;
}

#else
static clock_get_fn find(void) { return NULL; }
#endif

/* Which function reads the clocks is found out once, by whoever reads one
 * first. Nobody waits for that: other threads take the C library's until it is
 * done. */
enum { UNKNOWN, FOUND, NONE };
static clock_get_fn g_get; /* once g_state is FOUND */
static a32 g_state, g_looking;

static uint32_t look(void)
{
    if (a32_swap(&g_looking, 1) == 0) {
        g_get = find();
        a32_store(&g_state, g_get != NULL ? FOUND : NONE);
    }
    return a32_load(&g_state);
}

static struct timespec now(clockid_t which)
{
    struct timespec ts = {0, 0};
    uint32_t state = a32_load(&g_state);
    if (state == UNKNOWN)
        state = look();
    if (state != FOUND || g_get(which, &ts) != 0)
        (void)clock_gettime(which, &ts);
    return ts;
}

static int64_t in_ns(struct timespec ts) { return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec; }

int64_t clock_mono_ns(void) { return in_ns(now(CLOCK_MONOTONIC)); }

int64_t clock_unix_ns(void) { return in_ns(now(CLOCK_REALTIME)); }

const char *clock_backend(void)
{
    (void)clock_mono_ns();
    return a32_load(&g_state) == FOUND ? "vdso" : "libc";
}

void clock_use(clock_get_fn fn)
{
    g_get = fn;
    a32_store(&g_looking, fn != NULL);
    a32_store(&g_state, fn != NULL ? FOUND : UNKNOWN);
}

#endif

int64_t clock_unix_s(void) { return clock_unix_ns() / 1000000000; }

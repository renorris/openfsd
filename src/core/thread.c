/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* macOS hides _SC_NPROCESSORS_ONLN under strict POSIX. */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#if defined(__linux__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE 1 /* syscall() */
#endif

#include "core/thread.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "core/slice.h"

typedef struct {
    thread_fn fn;
    void *arg;
} thread_start_ctx;

static int start_allow = -1;

void thread_start_allow(int more) { start_allow = more; }

static int may_start(void)
{
    if (start_allow > 0)
        start_allow--;
    else if (start_allow == 0)
        return 0;
    return 1;
}

#ifdef _WIN32

static const char thread_pin = 0; /* an address in this program or library */

static DWORD WINAPI thread_trampoline(LPVOID p)
{
    thread_start_ctx ctx = *(thread_start_ctx *)p;
    free(p);
    ctx.fn(ctx.arg);
    return 0;
}

int thread_start(thread_t *t, thread_fn fn, void *arg)
{
    thread_start_ctx *ctx = may_start() ? malloc(sizeof *ctx) : NULL;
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

void thread_detach(thread_t t)
{
    /* It may outlive the library it runs in (the adapter library in another
     * program), so that one stays loaded. */
    HMODULE m;
    (void)GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                             (LPCWSTR)(const void *)&thread_pin, &m);
    CloseHandle(t);
}

void mutex_init(mutex_t *m) { InitializeCriticalSection(m); }
void mutex_destroy(mutex_t *m) { DeleteCriticalSection(m); }
void mutex_lock(mutex_t *m) { EnterCriticalSection(m); }
void mutex_unlock(mutex_t *m) { LeaveCriticalSection(m); }
void cond_init(cond_t *c) { InitializeConditionVariable(c); }
void cond_destroy(cond_t *c) { (void)c; }
void cond_wait(cond_t *c, mutex_t *m) { SleepConditionVariableCS(c, m, INFINITE); }
static SRWLOCK g_process = SRWLOCK_INIT;
void process_lock(void) { AcquireSRWLockExclusive(&g_process); }
void process_unlock(void) { ReleaseSRWLockExclusive(&g_process); }
static SRWLOCK g_process_log = SRWLOCK_INIT;
void process_log_lock(void) { AcquireSRWLockExclusive(&g_process_log); }
void process_log_unlock(void) { ReleaseSRWLockExclusive(&g_process_log); }
void cond_signal(cond_t *c) { WakeConditionVariable(c); }
void cond_broadcast(cond_t *c) { WakeAllConditionVariable(c); }

unsigned thread_cpu_count(void)
{
    DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return n ? (unsigned)n : 1u;
}

long long thread_cpu_us(void)
{
    FILETIME made, gone, k, u;
    if (!GetThreadTimes(GetCurrentThread(), &made, &gone, &k, &u))
        return -1;
    return (long long)((((unsigned long long)k.dwHighDateTime << 32 | k.dwLowDateTime) +
                        ((unsigned long long)u.dwHighDateTime << 32 | u.dwLowDateTime)) / 10u);
}

#include <io.h>

wchar_t *file_wide(const char *path)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    wchar_t *w = n > 0 ? malloc((size_t)n * sizeof *w) : NULL;
    if (w != NULL && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, w, n) != n) {
        free(w);
        w = NULL;
    }
    return w;
}

FILE *file_open(const char *path, const char *mode)
{
    wchar_t *w = file_wide(path), m[8];
    size_t i, n = strlen(mode);
    FILE *f;
    int e;
    if (w == NULL || n >= sizeof m / sizeof m[0]) {
        free(w);
        errno = EINVAL;
        return NULL;
    }
    for (i = 0; i <= n; i++)
        m[i] = (wchar_t)(unsigned char)mode[i];
    f = _wfopen(w, m);
    e = errno;
    /* Windows calls a path that is too long "not found". */
    if (f == NULL && e == ENOENT && _doserrno != ERROR_FILE_NOT_FOUND && wcslen(w) >= MAX_PATH)
        e = ENAMETOOLONG;
    free(w);
    errno = e;
    return f;
}

int file_remove(const char *path)
{
    wchar_t *w = file_wide(path);
    int r = w != NULL ? _wremove(w) : -1;
    free(w);
    return r == 0 ? 0 : -1;
}

int file_move(const char *from, const char *to)
{
    wchar_t *a = file_wide(from), *b = file_wide(to);
    BOOL ok = a != NULL && b != NULL && MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    free(a);
    free(b);
    return ok ? 0 : -1;
}

int file_sync(FILE *f)
{
    if (fflush(f) != 0)
        return -1;
    return _commit(_fileno(f)) == 0 ? 0 : -1;
}

int file_replace(const char *from, const char *to)
{
    return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? 0 : -1;
}

int file_erase(const char *path) { return remove(path) == 0 || errno == ENOENT ? 0 : -1; }

int file_seek(FILE *f, uint64_t at) { return at <= INT64_MAX && _fseeki64(f, (__int64)at, SEEK_SET) == 0 ? 0 : -1; }

void thread_sleep_ms(unsigned ms) { Sleep(ms); }

/* Sleep wakes at the ticks of a clock, 16 ms apart. Windows 10 has a timer that
 * does not wait for them; the older ones do. */
void thread_sleep_us(long long us)
{
    LARGE_INTEGER due;
    HANDLE t;
    if (us <= 0) {
        Sleep(0);
        return;
    }
    due.QuadPart = -us * 10; /* from now on, in 100 ns */
    t = CreateWaitableTimerExW(NULL, NULL, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
    if (t != NULL && SetWaitableTimer(t, &due, 0, NULL, NULL, FALSE))
        WaitForSingleObject(t, INFINITE);
    else
        Sleep((DWORD)(us / 1000) + 1u);
    if (t != NULL)
        CloseHandle(t);
}

#else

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
    thread_start_ctx *ctx = may_start() ? malloc(sizeof *ctx) : NULL;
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
void thread_detach(thread_t t) { pthread_detach(t); }
void mutex_init(mutex_t *m) { pthread_mutex_init(m, NULL); }
void mutex_destroy(mutex_t *m) { pthread_mutex_destroy(m); }
void mutex_lock(mutex_t *m) { pthread_mutex_lock(m); }
void mutex_unlock(mutex_t *m) { pthread_mutex_unlock(m); }
void cond_init(cond_t *c) { pthread_cond_init(c, NULL); }
void cond_destroy(cond_t *c) { pthread_cond_destroy(c); }
void cond_wait(cond_t *c, mutex_t *m) { pthread_cond_wait(c, m); }
static pthread_mutex_t g_process = PTHREAD_MUTEX_INITIALIZER;
void process_lock(void) { pthread_mutex_lock(&g_process); }
void process_unlock(void) { pthread_mutex_unlock(&g_process); }
static pthread_mutex_t g_process_log = PTHREAD_MUTEX_INITIALIZER;
void process_log_lock(void) { pthread_mutex_lock(&g_process_log); }
void process_log_unlock(void) { pthread_mutex_unlock(&g_process_log); }
void cond_signal(cond_t *c) { pthread_cond_signal(c); }
void cond_broadcast(cond_t *c) { pthread_cond_broadcast(c); }

#ifdef __linux__
#include <sys/syscall.h>

/* The processors this process may run on; 0: not known. glibc's sysconf counts
 * all that are online, musl's these. */
static unsigned cpus_allowed(void)
{
    unsigned char set[1024];
    long len = syscall(SYS_sched_getaffinity, 0, sizeof set, set), i;
    unsigned n = 0, bits;
    for (i = 0; i < len && i < (long)sizeof set; i++)
        for (bits = set[i]; bits != 0; bits &= bits - 1u)
            n++;
    return n;
}
#endif

unsigned thread_cpu_count(void)
{
    unsigned cpus = 1u;
#ifdef _SC_NPROCESSORS_ONLN
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n > 0)
        cpus = (unsigned)n;
#endif
#ifdef __linux__
    {
        unsigned quota = thread_cpu_quota("/proc/self/cgroup", "/sys/fs/cgroup"), allowed = cpus_allowed();
        if (allowed != 0 && allowed < cpus)
            cpus = allowed;
        if (quota != 0 && quota < cpus)
            cpus = quota;
    }
#endif
    return cpus;
}

long long thread_cpu_us(void)
{
#ifdef CLOCK_THREAD_CPUTIME_ID
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0)
        return (long long)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000L;
#endif
    return -1;
}

#include <fcntl.h>

FILE *file_open(const char *path, const char *mode) { return fopen(path, mode); }
int file_remove(const char *path) { return remove(path) == 0 ? 0 : -1; }
int file_move(const char *from, const char *to) { return file_replace(from, to); }

int file_sync(FILE *f)
{
    if (fflush(f) != 0)
        return -1;
    return fsync(fileno(f)) == 0 ? 0 : -1;
}

/* What changed in the folder that `path` is in, onto the disk. */
static int sync_folder(const char *path)
{
    char dir[1024];
    const char *slash = strrchr(path, '/');
    size_t n = slash ? (size_t)(slash - path) : 0;
    int fd, rc;
    if (slash == NULL) {
        dir[0] = '.';
        n = 1;
    } else if (n == 0) {
        dir[0] = '/';
        n = 1;
    } else if (n >= sizeof dir) {
        return -1;
    } else {
        memcpy(dir, path, n);
    }
    dir[n] = '\0';
    fd = open(dir, O_RDONLY);
    if (fd < 0)
        return -1;
    rc = fsync(fd);
    close(fd);
    return rc == 0 ? 0 : -1;
}

int file_replace(const char *from, const char *to) { return rename(from, to) == 0 ? sync_folder(to) : -1; }

int file_erase(const char *path)
{
    if (remove(path) == 0)
        return sync_folder(path);
    return errno == ENOENT ? 0 : -1;
}

int file_seek(FILE *f, uint64_t at)
{
    off_t to = (off_t)at;
    return to >= 0 && (uint64_t)to == at && fseeko(f, to, SEEK_SET) == 0 ? 0 : -1;
}

void thread_sleep_us(long long us)
{
    struct timespec ts;
    if (us < 0)
        us = 0; /* still lets others go first */
    ts.tv_sec = (time_t)(us / 1000000);
    ts.tv_nsec = (long)(us % 1000000) * 1000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
        ;
}

void thread_sleep_ms(unsigned ms) { thread_sleep_us((long long)ms * 1000); }

#endif

/* ---- the quota for the CPU ----------------------------------------------------- */

/* What is before the next sep of rest, which goes on behind it. */
static slice part(slice *rest, char sep)
{
    const char *q = rest->n ? memchr(rest->p, sep, rest->n) : NULL;
    slice s = slice_make(rest->p, q != NULL ? (size_t)(q - rest->p) : rest->n);
    *rest = slice_drop(*rest, s.n + 1u);
    return s;
}

static int read_text(const char *path, char *out, size_t cap)
{
    FILE *f = fopen(path, "r");
    if (f == NULL)
        return -1;
    out[fread(out, 1, cap - 1u, f)] = '\0';
    fclose(f);
    return 0;
}

/* The first line of a file in dir. */
static int read_in(const char *dir, const char *name, char *out, size_t cap)
{
    char path[1200];
    size_t d = strlen(dir), n = strlen(name) + 1u;
    if (d + 1u + n > sizeof path)
        return -1;
    memcpy(path, dir, d);
    path[d] = '/';
    memcpy(path + d + 1u, name, n);
    if (read_text(path, out, cap) != 0)
        return -1;
    out[strcspn(out, "\n")] = '\0';
    return 0;
}

/* The CPUs of the group in dir, rounded up; 0: no limit there. */
static unsigned group_cpus(const char *dir, int v2)
{
    char a[64], b[64];
    int64_t quota, period;
    slice first, rest;
    if (read_in(dir, v2 ? "cpu.max" : "cpu.cfs_quota_us", a, sizeof a) != 0)
        return 0;
    rest = slice_cstr(a); /* v2: "50000 100000" or "max 100000"; v1: "50000" or "-1" */
    first = part(&rest, ' ');
    if (!v2) {
        if (read_in(dir, "cpu.cfs_period_us", b, sizeof b) != 0)
            return 0;
        rest = slice_cstr(b);
    }
    if (slice_to_i64(first, &quota) != 0 || slice_to_i64(rest, &period) != 0 || quota <= 0 || period <= 0)
        return 0;
    quota = quota / period + (quota % period != 0);
    return quota > 65535 ? 65535u : (unsigned)quota;
}

/* The least of the group's own and those above it, up to the mount. */
static unsigned path_cpus(const char *mount, slice list, slice group, int v2)
{
    char dir[1024];
    size_t n = strlen(mount), base = n + (list.n ? 1u + list.n : 0u);
    unsigned least = 0, k;
    if (base + group.n >= sizeof dir)
        return 0;
    memcpy(dir, mount, n);
    if (list.n) {
        dir[n] = '/';
        memcpy(dir + n + 1u, list.p, list.n);
    }
    memcpy(dir + base, group.p, group.n);
    n = base + group.n;
    for (;;) {
        while (n > base && dir[n - 1u] == '/')
            n--;
        dir[n] = '\0';
        /* A group outside of the container ("/../x") is not in our mount. */
        if (strstr(dir + base, "/..") == NULL && (k = group_cpus(dir, v2)) != 0 && (least == 0 || k < least))
            least = k;
        if (n == base)
            return least;
        while (n > base && dir[n - 1u] != '/')
            n--;
    }
}

unsigned thread_cpu_quota(const char *proc, const char *mount)
{
    char text[4096];
    slice rest, line;
    unsigned least = 0;
    if (read_text(proc, text, sizeof text) != 0)
        return 0;
    /* "number:controllers:/path"; v2 has one line, "0::/path". */
    for (rest = slice_cstr(text); slice_next_line(&rest, &line);) {
        slice list, names, name;
        int v2, cpu;
        unsigned k;
        (void)part(&line, ':');
        list = names = part(&line, ':');
        v2 = cpu = list.n == 0;
        while (names.n > 0) {
            name = part(&names, ',');
            cpu |= slice_eq_cstr(name, "cpu");
        }
        k = cpu ? path_cpus(mount, list, line, v2) : 0;
        if (k != 0 && (least == 0 || k < least))
            least = k;
    }
    return least;
}

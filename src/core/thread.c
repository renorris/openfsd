/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* macOS hides _SC_NPROCESSORS_ONLN under strict POSIX. */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include "core/thread.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    thread_fn fn;
    void *arg;
} thread_start_ctx;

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

unsigned thread_cpu_count(void)
{
#ifdef _SC_NPROCESSORS_ONLN
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (unsigned)n : 1u;
#else
    return 1u;
#endif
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

void thread_sleep_ms(unsigned ms)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000);
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
        ;
}

#endif

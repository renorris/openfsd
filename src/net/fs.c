/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#ifdef __linux__
#define _XOPEN_SOURCE 700 /* realpath() is XSI: glibc and musl hide it under plain _POSIX_C_SOURCE */
#define _DEFAULT_SOURCE 1 /* MAP_ANONYMOUS */
#endif
#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1 /* MAP_ANONYMOUS, st_mtimespec */
#endif

#include "net/fs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

#include "core/atomic.h"
#include "core/buf.h"
#include "core/thread.h"

int fs_list_dir(const char *dir, void (*fn)(void *ctx, const char *name), void *ctx)
{
#ifdef _WIN32
    WIN32_FIND_DATAA fd;
    HANDLE hf;
    buf pat;
    buf_init(&pat, 4096);
    buf_puts(&pat, dir);
    buf_puts(&pat, "\\*");
    buf_putc(&pat, '\0');
    if (pat.err) {
        buf_free(&pat);
        return -1;
    }
    hf = FindFirstFileA(pat.p, &fd);
    buf_free(&pat);
    if (hf == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? 0 : -1;
    do {
        if (strcmp(fd.cFileName, ".") != 0 && strcmp(fd.cFileName, "..") != 0)
            fn(ctx, fd.cFileName);
    } while (FindNextFileA(hf, &fd));
    FindClose(hf);
    return 0;
#else
    DIR *d = opendir(dir);
    struct dirent *e;
    if (d == NULL)
        return -1;
    while ((e = readdir(d)) != NULL)
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0)
            fn(ctx, e->d_name);
    closedir(d);
    return 0;
#endif
}

int fs_mkdir(const char *dir)
{
#ifdef _WIN32
    if (CreateDirectoryA(dir, NULL) || GetLastError() == ERROR_ALREADY_EXISTS)
        return 0;
    return -1;
#else
    if (mkdir(dir, 0700) == 0 || errno == EEXIST)
        return 0;
    return -1;
#endif
}

int fs_mkdir_utf8(const char *dir)
{
#ifdef _WIN32
    wchar_t *w = file_wide(dir);
    BOOL ok = w != NULL && (CreateDirectoryW(w, NULL) || GetLastError() == ERROR_ALREADY_EXISTS);
    free(w);
    return ok ? 0 : -1;
#else
    return fs_mkdir(dir);
#endif
}

int fs_sync_dir(const char *dir)
{
#ifdef _WIN32
    (void)dir;
    return 0;
#else
    int fd = open(dir, O_RDONLY), rc;
    if (fd < 0)
        return -1;
    rc = fsync(fd);
    close(fd);
    return rc == 0 ? 0 : -1;
#endif
}

static int is_sep(char c)
{
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

void fs_dirname(const char *path, char *out, size_t cap)
{
    size_t n = strlen(path);
    if (cap == 0)
        return;
    while (n > 0 && !is_sep(path[n - 1])
#ifdef _WIN32
           && path[n - 1] != ':'
#endif
    )
        n--;
    if (n > 1 && is_sep(path[n - 1]))
        n--; /* drop the separator, but keep "/" itself */
    if (n == 0 || n >= cap) {
        if (cap >= 2) {
            out[0] = '.';
            out[1] = '\0';
        } else {
            out[0] = '\0';
        }
        return;
    }
    memcpy(out, path, n);
    out[n] = '\0';
}

int fs_exe_dir(char *out, size_t cap)
{
    char raw[4096];
#if defined(_WIN32)
    DWORD n = GetModuleFileNameA(NULL, raw, (DWORD)sizeof raw);
    if (n == 0 || n >= sizeof raw)
        return -1;
#elif defined(__APPLE__)
    uint32_t n = sizeof raw;
    if (_NSGetExecutablePath(raw, &n) != 0)
        return -1;
#elif defined(__linux__)
    ssize_t n = readlink("/proc/self/exe", raw, sizeof raw - 1u);
    if (n <= 0 || (size_t)n >= sizeof raw - 1u)
        return -1;
    raw[n] = '\0';
#else
    raw[0] = '\0';
    (void)out;
    (void)cap;
    return -1;
#endif
#if defined(__APPLE__) || defined(__linux__)
    {
        char *r = realpath(raw, NULL); /* the program itself, not a link to it */
        if (r == NULL)
            return -1;
        fs_dirname(r, out, cap);
        free(r);
        return 0;
    }
#elif defined(_WIN32)
    fs_dirname(raw, out, cap);
    return 0;
#endif
}

#ifdef _WIN32

const void *fs_map(const char *path, size_t *len)
{
    LARGE_INTEGER size;
    HANDLE f, m;
    void *p = NULL;
    *len = 0;
    /* Others may rename or delete it meanwhile, as on POSIX. */
    f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                    NULL);
    if (f == INVALID_HANDLE_VALUE)
        return NULL;
    if (GetFileSizeEx(f, &size) && size.QuadPart > 0 && (unsigned long long)size.QuadPart <= (size_t)-1) {
        m = CreateFileMappingA(f, NULL, PAGE_READONLY, 0, 0, NULL);
        if (m != NULL) {
            p = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
            CloseHandle(m); /* the view keeps it */
        }
        if (p != NULL)
            *len = (size_t)size.QuadPart;
    }
    CloseHandle(f);
    return p;
}

void fs_unmap(const void *p, size_t len)
{
    (void)len;
    if (p != NULL)
        UnmapViewOfFile(p);
}

/* What PrefetchVirtualMemory takes (WIN32_MEMORY_RANGE_ENTRY). Windows 7 lacks
 * both, so it is looked up. */
typedef struct {
    void *at;
    SIZE_T n;
} prefetch_range;
typedef BOOL(WINAPI *prefetch_fn)(HANDLE, ULONG_PTR, prefetch_range *, ULONG);

void fs_will_need(const void *p, size_t len, size_t off, size_t n)
{
    HMODULE k = GetModuleHandleA("kernel32.dll");
    prefetch_fn fn = k != NULL ? (prefetch_fn)(void (*)(void))GetProcAddress(k, "PrefetchVirtualMemory") : NULL;
    prefetch_range r;
    if (fn == NULL || p == NULL || off >= len || n == 0)
        return;
    p = (const char *)p + off;
    memcpy(&r.at, &p, sizeof r.at);
    r.n = n < len - off ? n : len - off;
    (void)fn(GetCurrentProcess(), 1, &r, 0);
}

/* Never: Windows does not let anybody shorten a file while it is mapped
 * (ERROR_USER_MAPPED_FILE), only write to it. */
int fs_map_broken(const void *p)
{
    (void)p;
    return 0;
}

/* 100 ns since 1601 -> ns since 1970 */
static unsigned long long unix_ns(FILETIME t)
{
    return (((unsigned long long)t.dwHighDateTime << 32 | t.dwLowDateTime) - 116444736000000000ULL) * 100u;
}

int fs_identify(const char *path, fs_id *id)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    memset(id, 0, sizeof *id);
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &a) || (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
        return -1;
    id->size = (unsigned long long)a.nFileSizeHigh << 32 | a.nFileSizeLow;
    id->mtime = unix_ns(a.ftLastWriteTime);
    id->changed = unix_ns(a.ftCreationTime);
    return 0;
}

int fs_free_bytes(const char *dir, unsigned long long *out)
{
    ULARGE_INTEGER n;
    if (!GetDiskFreeSpaceExA(dir, &n, NULL, NULL))
        return -1;
    *out = n.QuadPart;
    return 0;
}

#else

/* Whoever makes a mapped file shorter takes its pages out of the mapping:
 * touching one then is SIGBUS, and so is a disk that cannot be read. That must
 * not end the program, so the mappings of fs_map are kept here, and for an
 * address in one of them the handler puts zeros in the place of the whole
 * mapping and leaves a mark for the owner. Any other SIGBUS goes to whoever was
 * there before, or ends the program as it would have.
 *
 * The handler runs on the thread that touched the page, in the middle of a
 * read from memory: it may do whatever that thread could do there itself. It
 * reads this table without a lock, for others may change it at that moment;
 * but the slot of the mapping that is being read stays as it is. */
#define MAPS 16u

typedef struct {
    a32 taken; /* somebody fills it, or has it */
    a32 turn;  /* odd: at and len are those of a mapping */
    a32 broken;
    volatile uintptr_t at;
    volatile size_t len;
} map_slot;

static map_slot g_maps[MAPS];
static a32 g_watching; /* 1: somebody is at it, 2: the handler is there */
static struct sigaction g_before;

/* The slot of the mapping that has this address, or NULL. */
static map_slot *slot_of(uintptr_t a)
{
    unsigned i;
    for (i = 0; i < MAPS; i++) {
        map_slot *m = &g_maps[i];
        uint32_t turn = a32_load(&m->turn);
        uintptr_t at = m->at;
        size_t len = m->len;
        if ((turn & 1u) != 0 && a - at < len && a32_add(&m->turn, 0) == turn)
            return m;
    }
    return NULL;
}

static void on_bus(int sig, siginfo_t *info, void *context)
{
    int saved = errno;
    map_slot *m = info->si_code > 0 ? slot_of((uintptr_t)info->si_addr) : NULL; /* by the kernel, not kill() */
    if (m != NULL) {
        if (mmap((void *)m->at, m->len, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != MAP_FAILED) {
            a32_store(&m->broken, 1);
            errno = saved;
            return;
        }
    }
    errno = saved;
    if ((g_before.sa_flags & SA_SIGINFO) != 0) {
        g_before.sa_sigaction(sig, info, context);
    } else if (g_before.sa_handler != SIG_DFL && g_before.sa_handler != SIG_IGN) {
        g_before.sa_handler(sig);
    } else if (g_before.sa_handler == SIG_DFL || info->si_code > 0) {
        /* The same again without us: it waits until this function is left. */
        (void)signal(sig, SIG_DFL);
        (void)raise(sig);
    }
}

static void watch(void)
{
    struct sigaction a;
    if (a32_load(&g_watching) == 2)
        return;
    if (a32_swap(&g_watching, 1) != 0) { /* another thread, at the same moment */
        while (a32_load(&g_watching) != 2)
            thread_sleep_ms(1);
        return;
    }
    memset(&a, 0, sizeof a);
    a.sa_sigaction = on_bus;
    a.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&a.sa_mask);
    if (sigaction(SIGBUS, NULL, &g_before) == 0)
        (void)sigaction(SIGBUS, &a, NULL);
    a32_store(&g_watching, 2);
}

/* 0, or -1 when there are too many. */
static int slot_take(const void *p, size_t len)
{
    unsigned i;
    for (i = 0; i < MAPS; i++) {
        map_slot *m = &g_maps[i];
        if (a32_swap(&m->taken, 1) != 0)
            continue;
        m->at = (uintptr_t)p;
        m->len = len;
        a32_store(&m->broken, 0);
        (void)a32_add(&m->turn, 1);
        return 0;
    }
    return -1;
}

int fs_map_broken(const void *p)
{
    map_slot *m = p != NULL ? slot_of((uintptr_t)p) : NULL;
    return m != NULL && a32_load(&m->broken) != 0;
}

const void *fs_map(const char *path, size_t *len)
{
    struct stat st;
    void *p = MAP_FAILED;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    *len = 0;
    if (fd < 0)
        return NULL;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && (unsigned long long)st.st_size <= (size_t)-1)
        p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd); /* the mapping keeps the file */
    if (p == MAP_FAILED)
        return NULL;
    watch();
    if (slot_take(p, (size_t)st.st_size) != 0) {
        (void)munmap(p, (size_t)st.st_size);
        return NULL;
    }
    *len = (size_t)st.st_size;
    return p;
}

void fs_unmap(const void *p, size_t len)
{
    map_slot *m;
    void *q;
    if (p == NULL)
        return;
    m = slot_of((uintptr_t)p);
    if (m != NULL)
        (void)a32_add(&m->turn, 1);
    memcpy(&q, &p, sizeof q); /* munmap takes no const */
    (void)munmap(q, len);
    if (m != NULL)
        a32_store(&m->taken, 0);
}

void fs_will_need(const void *p, size_t len, size_t off, size_t n)
{
    long page = sysconf(_SC_PAGESIZE);
    size_t before;
    void *q;
    if (p == NULL || off >= len || n == 0 || page <= 0)
        return;
    n = n < len - off ? n : len - off;
    before = off % (size_t)page; /* a mapping begins with a page */
    p = (const char *)p + (off - before);
    memcpy(&q, &p, sizeof q);
    (void)posix_madvise(q, n + before, POSIX_MADV_WILLNEED);
}

static unsigned long long unix_ns(struct timespec t)
{
    return (unsigned long long)t.tv_sec * 1000000000u + (unsigned long long)t.tv_nsec;
}

int fs_identify(const char *path, fs_id *id)
{
    struct stat st;
    memset(id, 0, sizeof *id);
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode))
        return -1;
    id->size = (unsigned long long)st.st_size;
#ifdef __APPLE__
    id->mtime = unix_ns(st.st_mtimespec);
    id->changed = unix_ns(st.st_ctimespec);
#else
    id->mtime = unix_ns(st.st_mtim);
    id->changed = unix_ns(st.st_ctim);
#endif
    id->ino = (unsigned long long)st.st_ino;
    return 0;
}

int fs_free_bytes(const char *dir, unsigned long long *out)
{
    struct statvfs st;
    if (statvfs(dir, &st) != 0)
        return -1;
    *out = (unsigned long long)st.f_bavail * st.f_frsize;
    return 0;
}

#endif

int fs_write(const char *path, const void *p, size_t n)
{
    char tmp[1024];
    size_t len = strlen(path);
    FILE *f;
    int ok;
    if (len + sizeof ".new" > sizeof tmp)
        return -1;
    memcpy(tmp, path, len);
    memcpy(tmp + len, ".new", sizeof ".new");
    (void)remove(tmp); /* left by a program that was killed */
#ifdef _WIN32
    f = fopen(tmp, "wb");
#else
    {
        int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        f = fd >= 0 ? fdopen(fd, "wb") : NULL;
        if (f == NULL && fd >= 0) {
            close(fd);
            (void)remove(tmp);
        }
    }
#endif
    if (f == NULL)
        return -1;
    ok = fwrite(p, 1, n, f) == n && file_sync(f) == 0;
    ok = fclose(f) == 0 && ok;
    if (ok && file_replace(tmp, path) == 0)
        return 0;
    (void)remove(tmp);
    return -1;
}

/* ---- a lock between programs ---- */

struct fs_lock {
#ifdef _WIN32
    HANDLE h;
#else
    int fd;
#endif
};

fs_lock *fs_lock_take(const char *path, int *busy)
{
    fs_lock *l = calloc(1, sizeof *l);
    *busy = 0;
    if (l == NULL)
        return NULL;
#ifdef _WIN32
    /* Open to nobody else: the system closes it with the program. */
    {
        wchar_t *w = file_wide(path);
        l->h = w == NULL ? INVALID_HANDLE_VALUE
                         : CreateFileW(w, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        *busy = w != NULL && l->h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION;
        free(w);
    }
    if (l->h != INVALID_HANDLE_VALUE)
        return l;
#else
    l->fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (l->fd >= 0) {
        struct flock f; /* a record lock: children do not inherit it */
        memset(&f, 0, sizeof f);
        f.l_type = F_WRLCK;
        f.l_whence = SEEK_SET;
        if (fcntl(l->fd, F_SETLK, &f) == 0)
            return l;
        *busy = errno == EACCES || errno == EAGAIN;
        close(l->fd);
    }
#endif
    free(l);
    return NULL;
}

void fs_unlock(fs_lock *l)
{
    if (l == NULL)
        return;
#ifdef _WIN32
    CloseHandle(l->h);
#else
    close(l->fd);
#endif
    free(l);
}

void fs_utc_stamp(long long unix_s, char out[17])
{
    time_t t = (time_t)unix_s;
    struct tm tm;
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    if (strftime(out, 17, "%Y%m%dT%H%M%SZ", &tm) != 16)
        memcpy(out, "00000000T000000Z", 17);
}

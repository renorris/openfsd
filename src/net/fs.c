/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "net/fs.h"

#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "core/buf.h"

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

int fs_mtime(const char *path, long long *unix_s)
{
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA d;
    unsigned long long t;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &d))
        return -1;
    t = (unsigned long long)d.ftLastWriteTime.dwHighDateTime << 32 | d.ftLastWriteTime.dwLowDateTime;
    /* 100 ns ticks since 1601 */
    *unix_s = (long long)(t / 10000000ull) - 11644473600LL;
    return 0;
#else
    struct stat st;
    if (stat(path, &st) != 0)
        return -1;
    *unix_s = (long long)st.st_mtime;
    return 0;
#endif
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

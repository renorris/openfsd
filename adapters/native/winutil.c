/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "winutil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/text.h"
#include "text/adapters.h"
#include "wire.h"

wchar_t *oan_wide(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = n > 0 ? malloc((size_t)n * sizeof *w) : NULL;
    if (w != NULL && MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) != n) {
        free(w);
        w = NULL;
    }
    return w;
}

char *oan_utf8(const wchar_t *w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = n > 0 ? malloc((size_t)n) : NULL;
    if (s != NULL && WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL) != n) {
        free(s);
        s = NULL;
    }
    return s;
}

void oan_windows_language(char *out, size_t cap)
{
    wchar_t list[512]; /* names with a NUL after each, the most wanted first */
    ULONG n = 0, len = (ULONG)(sizeof list / sizeof list[0]);
    char *first = NULL;
    out[0] = '\0';
    if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &n, list, &len) && n > 0)
        first = oan_utf8(list);
    if (first != NULL && strlen(first) < cap)
        memcpy(out, first, strlen(first) + 1u);
    free(first);
}

wchar_t *oan_join(const wchar_t *dir, const wchar_t *name)
{
    size_t a = wcslen(dir), b = wcslen(name), k = 0;
    wchar_t *w = malloc((a + b + 2u) * sizeof *w);
    if (w == NULL)
        return NULL;
    memcpy(w, dir, a * sizeof *w);
    if (a > 0 && dir[a - 1u] != L'\\' && dir[a - 1u] != L'/')
        w[a + k++] = L'\\';
    memcpy(w + a + k, name, (b + 1u) * sizeof *w);
    return w;
}

wchar_t *oan_folder_below(const wchar_t *base, const char *rel)
{
    wchar_t *w = oan_wide(rel), *dir = w != NULL ? oan_join(base, w) : NULL;
    DWORD a = dir != NULL && wcslen(dir) < MAX_PATH - 2u ? GetFileAttributesW(dir) : INVALID_FILE_ATTRIBUTES;
    HANDLE h = INVALID_HANDLE_VALUE;
    free(w);
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0) /* opened as a new process opens it */
        h = CreateFileW(dir, FILE_TRAVERSE | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        return dir;
    }
    free(dir);
    return NULL;
}

static int write_all(HANDLE h, const char *p, size_t n)
{
    while (n > 0) {
        DWORD done = 0;
        if (!WriteFile(h, p, (DWORD)n, &done, NULL) || done == 0)
            return -1;
        p += done;
        n -= done;
    }
    return 0;
}

static int read_all(HANDLE h, char *p, size_t n)
{
    while (n > 0) {
        DWORD got = 0;
        if (!ReadFile(h, p, (DWORD)n, &got, NULL) || got == 0)
            return -1;
        p += got;
        n -= got;
    }
    return 0;
}

int oan_frame_write(HANDLE h, uint32_t type, const void *p, size_t n)
{
    uint32_t head[2];
    if (n > OAN_FRAME_MAX)
        return -1;
    head[0] = type;
    head[1] = (uint32_t)n;
    return write_all(h, (const char *)head, sizeof head) != 0 || write_all(h, p, n) != 0 ? -1 : 0;
}

int oan_frame_read(HANDLE h, uint32_t *type, char **payload, size_t *n)
{
    uint32_t head[2];
    char *p;
    if (read_all(h, (char *)head, sizeof head) != 0 || head[1] > OAN_FRAME_MAX || (p = malloc((size_t)head[1] + 1u)) == NULL)
        return -1;
    if (read_all(h, p, head[1]) != 0) {
        free(p);
        return -1;
    }
    p[head[1]] = '\0';
    *type = head[0];
    *payload = p;
    *n = head[1];
    return 0;
}

HANDLE oan_log_open(const wchar_t *path)
{
    LARGE_INTEGER size;
    HANDLE h = CreateFileW(path, FILE_APPEND_DATA | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE && GetFileSizeEx(h, &size) && size.QuadPart > 4 * 1024 * 1024) {
        CloseHandle(h);
        h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, NULL);
    }
    return h;
}

/* The line with its time, as it stands in the file. Its length; 0: none. */
static size_t stamped(char *b, size_t cap, const char *line)
{
    SYSTEMTIME t;
    int n;
    GetLocalTime(&t);
    n = snprintf(b, cap - 2u, "%04u-%02u-%02u %02u:%02u:%02u.%03u %s", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
                 t.wSecond, t.wMilliseconds, line);
    if (n < 0)
        return 0;
    if ((size_t)n > cap - 3u)
        n = (int)(cap - 3u);
    b[n++] = '\r';
    b[n++] = '\n';
    return (size_t)n;
}

void oan_log_line(HANDLE file, const char *line)
{
    char b[OAN_LOG_LINE];
    DWORD done;
    size_t n;
    if (file == INVALID_HANDLE_VALUE || file == NULL)
        return;
    n = stamped(b, sizeof b, line);
    if (n > 0)
        (void)WriteFile(file, b, (DWORD)n, &done, NULL);
}

/* ---- the log's own thread ------------------------------------------------ */

static SRWLOCK queue_lock = SRWLOCK_INIT; /* held for a memcpy, never for the disk */
static char queue[OAN_LOG_QUEUE];
static size_t queue_len;
static unsigned long queue_lost;        /* lines there was no room for */
static int queue_busy;                  /* the thread writes what it has taken */
static HANDLE queue_file, queue_wake, queue_thread;
static volatile LONG queue_on, queue_ends;

static DWORD WINAPI log_thread(void *arg)
{
    static char out[OAN_LOG_QUEUE];
    (void)arg;
    for (;;) {
        unsigned long lost;
        size_t n;
        DWORD done;
        AcquireSRWLockExclusive(&queue_lock);
        n = queue_len;
        lost = queue_lost;
        memcpy(out, queue, n);
        queue_len = 0;
        queue_lost = 0;
        queue_busy = n > 0;
        ReleaseSRWLockExclusive(&queue_lock);
        if (n == 0) {
            if (queue_ends)
                return 0;
            (void)WaitForSingleObject(queue_wake, INFINITE);
            continue;
        }
        (void)WriteFile(queue_file, out, (DWORD)n, &done, NULL);
        if (lost > 0) { /* they came after these */
            char say[80];
            (void)snprintf(say, sizeof say, TE(adapters_log_lines_missing), lost);
            oan_log_line(queue_file, say);
        }
    }
}

int oan_log_start(HANDLE file)
{
    if (file == INVALID_HANDLE_VALUE || file == NULL || queue_on || queue_ends)
        return -1;
    queue_file = file;
    if (queue_wake == NULL && (queue_wake = CreateEventW(NULL, FALSE, FALSE, NULL)) == NULL)
        return -1;
    queue_thread = CreateThread(NULL, 0, log_thread, NULL, 0, NULL);
    if (queue_thread == NULL)
        return -1;
    InterlockedExchange(&queue_on, 1);
    return 0;
}

int oan_log_put(const char *line)
{
    char b[OAN_LOG_LINE];
    size_t n;
    if (!queue_on)
        return queue_ends ? 0 : -1; /* after the end the file may hang, or be closed: left out */
    n = stamped(b, sizeof b, line);
    AcquireSRWLockExclusive(&queue_lock);
    if (n <= sizeof queue - queue_len && queue_lost == 0) {
        memcpy(queue + queue_len, b, n);
        queue_len += n;
    } else {
        queue_lost++;
    }
    ReleaseSRWLockExclusive(&queue_lock);
    SetEvent(queue_wake);
    return 0;
}

int oan_log_flush(DWORD ms, int end)
{
    ULONGLONG t0 = GetTickCount64();
    int left;
    if (!queue_on)
        return 0;
    if (end) {
        InterlockedExchange(&queue_ends, 1); /* first: oan_log_put looks at them the other way round */
        InterlockedExchange(&queue_on, 0);
        SetEvent(queue_wake);
        return WaitForSingleObject(queue_thread, ms) == WAIT_OBJECT_0 ? 0 : -1;
    }
    for (;;) {
        AcquireSRWLockExclusive(&queue_lock);
        left = queue_len > 0 || queue_busy;
        ReleaseSRWLockExclusive(&queue_lock);
        if (!left || GetTickCount64() - t0 >= ms)
            return left ? -1 : 0;
        Sleep(1);
    }
}

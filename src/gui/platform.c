/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's operating-system helpers (platform.h): POSIX and Win32. */
/* realpath() is XSI: glibc hides it under plain _POSIX_C_SOURCE */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#endif
#include "gui/platform.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32

#include <windows.h>
#include <shellapi.h>
#include <wincred.h>

struct plat_proc {
    HANDLE h;
};

/* UTF-8 -> a new wide string (free it), or NULL. */
static wchar_t *wide(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    wchar_t *w;
    if (n <= 0)
        return NULL;
    w = malloc((size_t)n * sizeof *w);
    if (w != NULL && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n) != n) {
        free(w);
        w = NULL;
    }
    return w;
}

/* One argument for a command line, quoted the way the C runtime splits it. */
static int put_arg(wchar_t *out, size_t cap, size_t *at, const wchar_t *a)
{
    size_t i, bs;
    int quote = a[0] == L'\0' || wcspbrk(a, L" \t\"") != NULL;
#define PUT(c)                                                                                                         \
    do {                                                                                                               \
        if (*at + 1u >= cap)                                                                                           \
            return -1;                                                                                                 \
        out[(*at)++] = (c);                                                                                            \
    } while (0)
    if (*at > 0)
        PUT(L' ');
    if (!quote) {
        for (i = 0; a[i]; i++)
            PUT(a[i]);
        out[*at] = L'\0';
        return 0;
    }
    PUT(L'"');
    for (i = 0;; i++) {
        for (bs = 0; a[i] == L'\\'; i++)
            bs++;
        if (a[i] == L'\0') {
            for (; bs > 0; bs--) {
                PUT(L'\\');
                PUT(L'\\');
            }
            break;
        }
        if (a[i] == L'"') {
            for (bs = bs * 2u + 1u; bs > 0; bs--)
                PUT(L'\\');
        } else {
            for (; bs > 0; bs--)
                PUT(L'\\');
        }
        PUT(a[i]);
    }
    PUT(L'"');
#undef PUT
    out[*at] = L'\0';
    return 0;
}

static wchar_t *command_line(const char *const *argv)
{
    size_t cap = 32768, at = 0, i;
    wchar_t *cl = malloc(cap * sizeof *cl);
    if (cl == NULL)
        return NULL;
    cl[0] = L'\0';
    for (i = 0; argv[i] != NULL; i++) {
        wchar_t *w = wide(argv[i]);
        int bad = w == NULL || put_arg(cl, cap, &at, w) != 0;
        free(w);
        if (bad) {
            free(cl);
            return NULL;
        }
    }
    return cl;
}

static HANDLE out_file(const char *path)
{
    SECURITY_ATTRIBUTES sa;
    wchar_t *w;
    HANDLE h;
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    w = wide(path != NULL ? path : "NUL");
    if (w == NULL)
        return INVALID_HANDLE_VALUE;
    h = CreateFileW(w, GENERIC_WRITE, FILE_SHARE_READ, &sa, path != NULL ? CREATE_ALWAYS : OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    return h;
}

static int start(const char *const *argv, const char *out_path, const char *err_path, HANDLE in, DWORD flags,
                 HANDLE *proc)
{
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    wchar_t *app = wide(argv[0]), *cl = command_line(argv);
    HANDLE o = out_file(out_path), e = out_file(err_path);
    BOOL ok = FALSE;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in;
    si.hStdOutput = o;
    si.hStdError = e;
    if (app != NULL && cl != NULL && o != INVALID_HANDLE_VALUE && e != INVALID_HANDLE_VALUE)
        ok = CreateProcessW(app, cl, NULL, NULL, TRUE, flags, NULL, NULL, &si, &pi);
    free(app);
    free(cl);
    if (o != INVALID_HANDLE_VALUE)
        CloseHandle(o);
    if (e != INVALID_HANDLE_VALUE)
        CloseHandle(e);
    if (!ok)
        return -1;
    CloseHandle(pi.hThread);
    *proc = pi.hProcess;
    return 0;
}

plat_proc *plat_spawn(const char *const *argv, const char *out_path, const char *err_path)
{
    plat_proc *p = malloc(sizeof *p);
    if (p == NULL)
        return NULL;
    if (start(argv, out_path, err_path, NULL, CREATE_NO_WINDOW, &p->h) != 0) {
        free(p);
        return NULL;
    }
    return p;
}

int plat_poll(plat_proc *p, int *code)
{
    DWORD c = 0;
    if (WaitForSingleObject(p->h, 0) != WAIT_OBJECT_0)
        return 0;
    *code = GetExitCodeProcess(p->h, &c) ? (int)c : -1;
    CloseHandle(p->h);
    free(p);
    return 1;
}

void plat_kill(plat_proc *p)
{
    if (p == NULL)
        return;
    TerminateProcess(p->h, 1);
    WaitForSingleObject(p->h, 2000);
    CloseHandle(p->h);
    free(p);
}

int plat_detach(const char *const *argv)
{
    HANDLE h;
    if (start(argv, NULL, NULL, NULL, DETACHED_PROCESS, &h) != 0)
        return -1;
    CloseHandle(h);
    return 0;
}

int plat_detach_input(const char *const *argv, const char *input, size_t n)
{
    SECURITY_ATTRIBUTES sa;
    HANDLE rd, wr, h;
    DWORD put = 0;
    int r;
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    if (n > 65536u || !CreatePipe(&rd, &wr, &sa, 65536))
        return -1;
    (void)SetHandleInformation(wr, HANDLE_FLAG_INHERIT, 0); /* the child gets the read end only */
    /* into the pipe's buffer first: no wait for the child to read */
    r = n > 0 && (!WriteFile(wr, input, (DWORD)n, &put, NULL) || put != (DWORD)n) ? -1 : 0;
    CloseHandle(wr); /* the child reads to the end, then sees it closed */
    if (r == 0 && start(argv, NULL, NULL, rd, DETACHED_PROCESS, &h) == 0)
        CloseHandle(h);
    else
        r = -1;
    CloseHandle(rd);
    return r;
}

plat_proc *plat_spawn_input(const char *const *argv, const char *input, size_t n)
{
    SECURITY_ATTRIBUTES sa;
    HANDLE rd, wr;
    DWORD put = 0;
    plat_proc *p = malloc(sizeof *p);
    int r;
    if (p == NULL)
        return NULL;
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    if (n > 65536u || !CreatePipe(&rd, &wr, &sa, 65536)) {
        free(p);
        return NULL;
    }
    (void)SetHandleInformation(wr, HANDLE_FLAG_INHERIT, 0);
    r = n > 0 && (!WriteFile(wr, input, (DWORD)n, &put, NULL) || put != (DWORD)n) ? -1 : 0;
    CloseHandle(wr);
    if (r == 0 && start(argv, NULL, NULL, rd, 0, &p->h) != 0)
        r = -1;
    CloseHandle(rd);
    if (r != 0) {
        free(p);
        return NULL;
    }
    return p;
}

void plat_release(plat_proc *p)
{
    if (p == NULL)
        return;
    CloseHandle(p->h);
    free(p);
}

/* ---- the Windows Credential Manager ---- */

static wchar_t *cred_target(const char *account)
{
    static const char pre[] = "openfsd-client:";
    char t[600];
    size_t n = strlen(account);
    if (n + sizeof pre > sizeof t)
        return NULL;
    memcpy(t, pre, sizeof pre - 1u);
    memcpy(t + sizeof pre - 1u, account, n + 1u);
    return wide(t);
}

const char *plat_secret_store(void)
{
    return "the Windows Credential Manager";
}

int plat_secret_set(const char *account, const char *label, const char *secret)
{
    CREDENTIALW c;
    wchar_t *t = cred_target(account), *l = wide(label), *u = wide("openfsd");
    size_t n = strlen(secret);
    BYTE blob[1024];
    BOOL ok = FALSE;
    if (t != NULL && l != NULL && u != NULL && n <= sizeof blob) {
        memcpy(blob, secret, n);
        memset(&c, 0, sizeof c);
        c.Type = CRED_TYPE_GENERIC;
        c.TargetName = t;
        c.Comment = l;
        c.UserName = u;
        c.CredentialBlobSize = (DWORD)n;
        c.CredentialBlob = blob;
        c.Persist = CRED_PERSIST_LOCAL_MACHINE;
        ok = CredWriteW(&c, 0);
        SecureZeroMemory(blob, sizeof blob);
    }
    free(t);
    free(l);
    free(u);
    return ok ? 0 : -1;
}

int plat_secret_get(const char *account, char *out, size_t cap)
{
    wchar_t *t = cred_target(account);
    PCREDENTIALW c = NULL;
    int r = -1;
    if (t == NULL)
        return -1;
    if (CredReadW(t, CRED_TYPE_GENERIC, 0, &c)) {
        if (c->CredentialBlobSize < cap) {
            memcpy(out, c->CredentialBlob, c->CredentialBlobSize);
            out[c->CredentialBlobSize] = '\0';
            r = 1;
        }
        SecureZeroMemory(c->CredentialBlob, c->CredentialBlobSize);
        CredFree(c);
    } else if (GetLastError() == ERROR_NOT_FOUND) {
        r = 0;
    }
    free(t);
    return r;
}

int plat_secret_delete(const char *account)
{
    wchar_t *t = cred_target(account);
    int r = -1;
    if (t == NULL)
        return -1;
    if (CredDeleteW(t, CRED_TYPE_GENERIC, 0) || GetLastError() == ERROR_NOT_FOUND)
        r = 0;
    free(t);
    return r;
}

int plat_self_path(char *out, size_t cap)
{
    wchar_t w[32768];
    DWORD n = GetModuleFileNameW(NULL, w, (DWORD)(sizeof w / sizeof w[0]));
    int k;
    if (n == 0 || n >= sizeof w / sizeof w[0] || cap > 0x7fffffff)
        return -1;
    k = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    return k > 0 ? 0 : -1;
}

const char *plat_curl(void)
{
    static char path[MAX_PATH * 3];
    wchar_t w[MAX_PATH];
    UINT n = GetSystemDirectoryW(w, MAX_PATH);
    if (n == 0 || n + 10u >= MAX_PATH)
        return "curl.exe";
    wcscat(w, L"\\curl.exe");
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, path, (int)sizeof path, NULL, NULL) <= 0)
        return "curl.exe";
    return path;
}

int plat_rename(const char *from, const char *to)
{
    wchar_t *f = wide(from), *t = wide(to);
    BOOL ok = f != NULL && t != NULL && MoveFileExW(f, t, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    free(f);
    free(t);
    return ok ? 0 : -1;
}

int plat_remove(const char *path)
{
    wchar_t *w = wide(path);
    BOOL ok = w != NULL && DeleteFileW(w);
    free(w);
    return ok ? 0 : -1;
}

int plat_exists(const char *path, uint64_t *size)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    wchar_t *w = wide(path);
    BOOL ok = w != NULL && GetFileAttributesExW(w, GetFileExInfoStandard, &d);
    free(w);
    if (!ok)
        return 0;
    if (size != NULL)
        *size = (uint64_t)d.nFileSizeHigh << 32 | d.nFileSizeLow;
    return 1;
}

int plat_age_s(const char *path, double *age)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    FILETIME now;
    ULARGE_INTEGER a, b;
    wchar_t *w = wide(path);
    BOOL ok = w != NULL && GetFileAttributesExW(w, GetFileExInfoStandard, &d);
    free(w);
    if (!ok)
        return -1;
    GetSystemTimeAsFileTime(&now);
    a.LowPart = d.ftLastWriteTime.dwLowDateTime;
    a.HighPart = d.ftLastWriteTime.dwHighDateTime;
    b.LowPart = now.dwLowDateTime;
    b.HighPart = now.dwHighDateTime;
    *age = b.QuadPart >= a.QuadPart ? (double)(b.QuadPart - a.QuadPart) / 1e7 : 0.0;
    return 0;
}

static int remove_tree_w(const wchar_t *dir)
{
    size_t n = wcslen(dir);
    wchar_t *pat = malloc((n + 3u) * sizeof *pat), *child;
    WIN32_FIND_DATAW d;
    HANDLE f;
    int bad = 0;
    if (pat == NULL)
        return -1;
    memcpy(pat, dir, n * sizeof *pat);
    pat[n] = L'\\';
    pat[n + 1u] = L'*';
    pat[n + 2u] = L'\0';
    f = FindFirstFileW(pat, &d);
    free(pat);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            size_t k = wcslen(d.cFileName);
            if (wcscmp(d.cFileName, L".") == 0 || wcscmp(d.cFileName, L"..") == 0)
                continue;
            child = malloc((n + k + 2u) * sizeof *child);
            if (child == NULL) {
                bad = 1;
                continue;
            }
            memcpy(child, dir, n * sizeof *child);
            child[n] = L'\\';
            memcpy(child + n + 1u, d.cFileName, (k + 1u) * sizeof *child);
            if ((d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                bad |= remove_tree_w(child) != 0;
            else if (!DeleteFileW(child) && !(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY && RemoveDirectoryW(child)))
                bad = 1;
            free(child);
        } while (FindNextFileW(f, &d));
        FindClose(f);
    }
    if (!RemoveDirectoryW(dir) && GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_PATH_NOT_FOUND)
        bad = 1;
    return bad ? -1 : 0;
}

int plat_remove_tree(const char *path)
{
    wchar_t *w = wide(path);
    int r = w != NULL ? remove_tree_w(w) : -1;
    free(w);
    return r;
}

int plat_mkdir(const char *path)
{
    wchar_t *w = wide(path);
    BOOL ok = w != NULL && (CreateDirectoryW(w, NULL) || GetLastError() == ERROR_ALREADY_EXISTS);
    free(w);
    return ok ? 0 : -1;
}

int plat_make_exec(const char *path)
{
    (void)path;
    return 0;
}

FILE *plat_fopen(const char *path, const char *mode)
{
    wchar_t *w = wide(path), *m = wide(mode);
    FILE *f = w != NULL && m != NULL ? _wfopen(w, m) : NULL;
    free(w);
    free(m);
    return f;
}

int plat_open_url(const char *url)
{
    wchar_t *w = wide(url);
    INT_PTR r = w != NULL ? (INT_PTR)ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL) : 0;
    free(w);
    return r > 32 ? 0 : -1;
}

#else /* POSIX */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

extern char **environ;

struct plat_proc {
    pid_t pid;
};

/* in[0] >= 0: the child's standard input (in[1], the other end, closed in it) */
static int start_in(const char *const *argv, const int in[2], const char *out_path, const char *err_path, pid_t *pid)
{
    posix_spawn_file_actions_t fa;
    int rc;
    if (posix_spawn_file_actions_init(&fa) != 0)
        return -1;
    if (in != NULL) {
        rc = posix_spawn_file_actions_adddup2(&fa, in[0], 0);
        if (rc == 0)
            rc = posix_spawn_file_actions_addclose(&fa, in[1]);
        if (rc == 0)
            rc = posix_spawn_file_actions_addclose(&fa, in[0]);
    } else {
        rc = posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    }
    if (rc == 0)
        rc = posix_spawn_file_actions_addopen(&fa, 1, out_path ? out_path : "/dev/null",
                                              O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (rc == 0)
        rc = posix_spawn_file_actions_addopen(&fa, 2, err_path ? err_path : "/dev/null",
                                              O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (rc == 0) {
        /* posix_spawn's argv is char *const[]: it does not write to them */
        char *const *av = (char *const *)(void *)(uintptr_t)argv;
        rc = strchr(argv[0], '/') != NULL ? posix_spawn(pid, argv[0], &fa, NULL, av, environ)
                                          : posix_spawnp(pid, argv[0], &fa, NULL, av, environ);
    }
    posix_spawn_file_actions_destroy(&fa);
    return rc == 0 ? 0 : -1;
}

static int start(const char *const *argv, const char *out_path, const char *err_path, pid_t *pid)
{
    return start_in(argv, NULL, out_path, err_path, pid);
}

plat_proc *plat_spawn(const char *const *argv, const char *out_path, const char *err_path)
{
    plat_proc *p = malloc(sizeof *p);
    if (p == NULL)
        return NULL;
    if (start(argv, out_path, err_path, &p->pid) != 0) {
        free(p);
        return NULL;
    }
    return p;
}

int plat_poll(plat_proc *p, int *code)
{
    int st = 0;
    pid_t r = waitpid(p->pid, &st, WNOHANG);
    if (r == 0 || (r < 0 && errno == EINTR))
        return 0;
    *code = r > 0 && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    free(p);
    return 1;
}

void plat_kill(plat_proc *p)
{
    int st;
    if (p == NULL)
        return;
    kill(p->pid, SIGTERM);
    while (waitpid(p->pid, &st, 0) < 0 && errno == EINTR) {
    }
    free(p);
}

int plat_detach(const char *const *argv)
{
    pid_t pid;
    /* The child outlives this process; init reaps it. */
    return start(argv, NULL, NULL, &pid);
}

int plat_detach_input(const char *const *argv, const char *input, size_t n)
{
    int fd[2], r = 0;
    pid_t pid;
    if (n > 4096u || pipe(fd) != 0)
        return -1;
    /* Into the pipe's buffer before the child exists: no wait, and no
     * SIGPIPE from a child that is gone already. */
    if (n > 0 && write(fd[1], input, n) != (ssize_t)n)
        r = -1;
    if (r == 0)
        r = start_in(argv, fd, NULL, NULL, &pid);
    close(fd[0]);
    close(fd[1]);
    return r;
}

plat_proc *plat_spawn_input(const char *const *argv, const char *input, size_t n)
{
    int fd[2], r = 0;
    plat_proc *p;
    if (n > 4096u || (p = malloc(sizeof *p)) == NULL)
        return NULL;
    if (pipe(fd) != 0) {
        free(p);
        return NULL;
    }
    if (n > 0 && write(fd[1], input, n) != (ssize_t)n)
        r = -1;
    if (r == 0)
        r = start_in(argv, fd, NULL, NULL, &p->pid);
    close(fd[0]);
    close(fd[1]);
    if (r != 0) {
        free(p);
        return NULL;
    }
    return p;
}

void plat_release(plat_proc *p) { free(p); }

int plat_self_path(char *out, size_t cap)
{
    char raw[4096];
#ifdef __APPLE__
    uint32_t n = sizeof raw;
    if (_NSGetExecutablePath(raw, &n) != 0)
        return -1;
#elif defined(__linux__)
    ssize_t n = readlink("/proc/self/exe", raw, sizeof raw - 1u);
    if (n <= 0 || (size_t)n >= sizeof raw - 1u)
        return -1;
    raw[n] = '\0';
#else
    (void)raw;
    (void)out;
    (void)cap;
    return -1;
#endif
#if defined(__APPLE__) || defined(__linux__)
    {
        char *r = realpath(raw, NULL);
        size_t k;
        if (r == NULL)
            return -1;
        k = strlen(r);
        if (k + 1u > cap) {
            free(r);
            return -1;
        }
        memcpy(out, r, k + 1u);
        free(r);
        return 0;
    }
#endif
}

const char *plat_curl(void)
{
    if (access("/usr/bin/curl", X_OK) == 0)
        return "/usr/bin/curl";
    if (access("/bin/curl", X_OK) == 0)
        return "/bin/curl";
    return "curl";
}

int plat_rename(const char *from, const char *to) { return rename(from, to) == 0 ? 0 : -1; }

int plat_remove(const char *path) { return unlink(path) == 0 ? 0 : -1; }

int plat_remove_tree(const char *path)
{
    const char *argv[] = {"/bin/rm", "-rf", path, NULL};
    return plat_detach(argv);
}

int plat_exists(const char *path, uint64_t *size)
{
    struct stat st;
    if (stat(path, &st) != 0)
        return 0;
    if (size != NULL)
        *size = (uint64_t)st.st_size;
    return 1;
}

int plat_age_s(const char *path, double *age)
{
    struct stat st;
    time_t now = time(NULL);
    if (stat(path, &st) != 0)
        return -1;
    *age = now >= st.st_mtime ? difftime(now, st.st_mtime) : 0.0;
    return 0;
}

int plat_mkdir(const char *path) { return mkdir(path, 0700) == 0 || errno == EEXIST ? 0 : -1; }

int plat_make_exec(const char *path) { return chmod(path, 0755) == 0 ? 0 : -1; }

FILE *plat_fopen(const char *path, const char *mode) { return fopen(path, mode); }

int plat_open_url(const char *url)
{
#ifdef __APPLE__
    const char *argv[] = {"/usr/bin/open", url, NULL};
#else
    const char *argv[] = {"xdg-open", url, NULL};
#endif
    return plat_detach(argv);
}

/* ---- the OS key store ---- */

#if defined(__APPLE__)

/* Apple's headers are not all -Wpedantic C99 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wpedantic"
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#pragma clang diagnostic pop

const char *plat_secret_store(void) { return "the macOS Keychain"; }

/* {class: generic password, service: openfsd-client, account}, plus up to two more */
static CFMutableDictionaryRef kc_query(const char *account)
{
    CFMutableDictionaryRef q = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                         &kCFTypeDictionaryValueCallBacks);
    CFStringRef a = CFStringCreateWithCString(NULL, account, kCFStringEncodingUTF8);
    if (q == NULL || a == NULL) {
        if (q != NULL)
            CFRelease(q);
        if (a != NULL)
            CFRelease(a);
        return NULL;
    }
    CFDictionarySetValue(q, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(q, kSecAttrService, CFSTR("openfsd-client"));
    CFDictionarySetValue(q, kSecAttrAccount, a);
    CFRelease(a);
    return q;
}

int plat_secret_set(const char *account, const char *label, const char *secret)
{
    CFMutableDictionaryRef q = kc_query(account);
    CFDataRef d;
    CFStringRef l;
    OSStatus st;
    if (q == NULL)
        return -1;
    (void)SecItemDelete(q);
    d = CFDataCreate(NULL, (const UInt8 *)secret, (CFIndex)strlen(secret));
    l = CFStringCreateWithCString(NULL, label, kCFStringEncodingUTF8);
    if (d == NULL || l == NULL) {
        if (d != NULL)
            CFRelease(d);
        if (l != NULL)
            CFRelease(l);
        CFRelease(q);
        return -1;
    }
    CFDictionarySetValue(q, kSecValueData, d);
    CFDictionarySetValue(q, kSecAttrLabel, l);
    st = SecItemAdd(q, NULL);
    CFRelease(d);
    CFRelease(l);
    CFRelease(q);
    return st == errSecSuccess ? 0 : -1;
}

int plat_secret_get(const char *account, char *out, size_t cap)
{
    CFMutableDictionaryRef q = kc_query(account);
    CFTypeRef res = NULL;
    OSStatus st;
    int r = -1;
    if (q == NULL)
        return -1;
    CFDictionarySetValue(q, kSecReturnData, kCFBooleanTrue);
    CFDictionarySetValue(q, kSecMatchLimit, kSecMatchLimitOne);
    st = SecItemCopyMatching(q, &res);
    CFRelease(q);
    if (st == errSecItemNotFound)
        return 0;
    if (st == errSecSuccess && res != NULL && CFGetTypeID(res) == CFDataGetTypeID()) {
        CFIndex n = CFDataGetLength((CFDataRef)res);
        if (n >= 0 && (size_t)n < cap) {
            memcpy(out, CFDataGetBytePtr((CFDataRef)res), (size_t)n);
            out[n] = '\0';
            r = 1;
        }
    }
    if (res != NULL)
        CFRelease(res);
    return r;
}

int plat_secret_delete(const char *account)
{
    CFMutableDictionaryRef q = kc_query(account);
    OSStatus st;
    if (q == NULL)
        return -1;
    st = SecItemDelete(q);
    CFRelease(q);
    return st == errSecSuccess || st == errSecItemNotFound ? 0 : -1;
}

#elif defined(__linux__)

/* libsecret, loaded when it is there (no build dependency). Its schema and
 * calls, as its stable C API declares them. */
#include <dlfcn.h>

typedef struct {
    const char *name;
    int type; /* SECRET_SCHEMA_ATTRIBUTE_STRING = 0 */
} ss_attribute;
typedef struct {
    const char *name;
    int flags;
    ss_attribute attributes[32];
    int reserved;
    void *reserved1, *reserved2, *reserved3, *reserved4, *reserved5, *reserved6, *reserved7;
} ss_schema;
typedef int (*ss_store_fn)(const ss_schema *, const char *collection, const char *label, const char *password,
                           void *cancellable, void **error, ...);
typedef char *(*ss_lookup_fn)(const ss_schema *, void *cancellable, void **error, ...);
typedef int (*ss_clear_fn)(const ss_schema *, void *cancellable, void **error, ...);
typedef void (*ss_free_fn)(char *);

static const ss_schema ss_openfsd = {"org.openfsd.Client", 0, {{"account", 0}, {NULL, 0}}, 0,
                                     NULL, NULL, NULL, NULL, NULL, NULL, NULL};
static struct {
    int tried, ok;
    ss_store_fn store;
    ss_lookup_fn lookup;
    ss_clear_fn clear;
    ss_free_fn free_pw;
} ss;

static int ss_load(void)
{
    void *h;
    if (ss.tried)
        return ss.ok;
    ss.tried = 1;
    h = dlopen("libsecret-1.so.0", RTLD_NOW | RTLD_LOCAL);
    if (h == NULL)
        return 0;
    /* POSIX's way to take a function from dlsym */
    *(void **)(&ss.store) = dlsym(h, "secret_password_store_sync");
    *(void **)(&ss.lookup) = dlsym(h, "secret_password_lookup_sync");
    *(void **)(&ss.clear) = dlsym(h, "secret_password_clear_sync");
    *(void **)(&ss.free_pw) = dlsym(h, "secret_password_free");
    ss.ok = ss.store != NULL && ss.lookup != NULL && ss.clear != NULL && ss.free_pw != NULL;
    return ss.ok;
}

const char *plat_secret_store(void) { return ss_load() ? "the system keyring" : NULL; }

int plat_secret_set(const char *account, const char *label, const char *secret)
{
    if (!ss_load())
        return -1;
    return ss.store(&ss_openfsd, NULL, label, secret, NULL, NULL, "account", account, (char *)NULL) ? 0 : -1;
}

int plat_secret_get(const char *account, char *out, size_t cap)
{
    char *pw;
    size_t n;
    if (!ss_load())
        return -1;
    pw = ss.lookup(&ss_openfsd, NULL, NULL, "account", account, (char *)NULL);
    if (pw == NULL)
        return 0;
    n = strlen(pw);
    if (n >= cap) {
        ss.free_pw(pw);
        return -1;
    }
    memcpy(out, pw, n + 1u);
    ss.free_pw(pw); /* libsecret wipes it */
    return 1;
}

int plat_secret_delete(const char *account)
{
    if (!ss_load())
        return -1;
    (void)ss.clear(&ss_openfsd, NULL, NULL, "account", account, (char *)NULL);
    return 0;
}

#else

const char *plat_secret_store(void) { return NULL; }
int plat_secret_set(const char *account, const char *label, const char *secret)
{
    (void)account;
    (void)label;
    (void)secret;
    return -1;
}
int plat_secret_get(const char *account, char *out, size_t cap)
{
    (void)account;
    (void)out;
    (void)cap;
    return -1;
}
int plat_secret_delete(const char *account)
{
    (void)account;
    return -1;
}

#endif

#endif

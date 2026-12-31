/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Child processes: posix_spawn, or CreateProcess with a handle list. See
 * child.h. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* pipe2 */
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1 /* POSIX_SPAWN_CLOEXEC_DEFAULT */
#endif

#include "net/child.h"

#include <stdlib.h>
#include <string.h>

#include "net/loop.h"

#define SLICE_MS 50 /* how often stop() is asked */

#ifdef _WIN32

#include <windows.h>

static wchar_t *wide(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    wchar_t *w = n > 0 ? malloc((size_t)n * sizeof *w) : NULL;
    if (w != NULL && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n) != n) {
        free(w);
        w = NULL;
    }
    return w;
}

/* Every argument in quotes. One with a quote in it, or a backslash at its
 * end, would need escapes: refused, no caller has any. */
static wchar_t *command_line(const char *const *argv)
{
    buf b;
    wchar_t *w = NULL;
    size_t i;
    buf_init(&b, 32000);
    for (i = 0; argv[i] != NULL; i++) {
        size_t n = strlen(argv[i]);
        if (strchr(argv[i], '"') != NULL || (n > 0 && argv[i][n - 1u] == '\\'))
            b.err = 1;
        buf_puts(&b, i ? " \"" : "\"");
        buf_puts(&b, argv[i]);
        buf_putc(&b, '"');
    }
    buf_putc(&b, '\0');
    if (!b.err)
        w = wide(b.p);
    buf_free(&b);
    return w;
}

static HANDLE spawn(const child_spec *c, HANDLE *rd)
{
    SECURITY_ATTRIBUTES sa;
    STARTUPINFOEXW si;
    PROCESS_INFORMATION pi;
    SIZE_T size = 0;
    HANDLE keep[2]; /* all the child inherits: nul and wr */
    HANDLE wr = NULL;
    wchar_t *app = wide(c->argv[0]), *cl = command_line(c->argv);
    BOOL ok = FALSE;
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    memset(&si, 0, sizeof si);
    memset(&pi, 0, sizeof pi);
    *rd = NULL;
    keep[0] = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0,
                          NULL);
    if (!CreatePipe(rd, &wr, &sa, 0))
        *rd = wr = NULL;
    keep[1] = wr;
    (void)InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    si.lpAttributeList = malloc(size);
    if (app != NULL && cl != NULL && keep[0] != INVALID_HANDLE_VALUE && wr != NULL && si.lpAttributeList != NULL &&
        SetHandleInformation(*rd, HANDLE_FLAG_INHERIT, 0) &&
        InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)) {
        si.StartupInfo.cb = sizeof si;
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = keep[0];
        si.StartupInfo.hStdOutput = wr;
        si.StartupInfo.hStdError = keep[0];
        ok = UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, keep, sizeof keep, NULL,
                                       NULL) &&
             CreateProcessW(app, cl, NULL, NULL, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, NULL, NULL,
                            &si.StartupInfo, &pi);
        DeleteProcThreadAttributeList(si.lpAttributeList);
    }
    free(si.lpAttributeList);
    free(app);
    free(cl);
    if (keep[0] != INVALID_HANDLE_VALUE)
        CloseHandle(keep[0]);
    if (wr != NULL)
        CloseHandle(wr);
    if (!ok) {
        if (*rd != NULL)
            CloseHandle(*rd);
        return NULL;
    }
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

void child_setup(void) {}

int child_run(const child_spec *c, buf *out)
{
    HANDLE rd, proc = spawn(c, &rd);
    long long deadline = loop_now_ms() + c->timeout_ms;
    int rc = 0, ended = 0;
    DWORD code = 1;
    if (proc == NULL)
        return CHILD_ESTART;
    /* A pipe cannot be waited for with a time limit: look at it often. */
    for (;;) {
        char tmp[4096];
        DWORD avail = 0, n = 0;
        if (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            if (ReadFile(rd, tmp, avail < sizeof tmp ? avail : (DWORD)sizeof tmp, &n, NULL))
                buf_put(out, tmp, n);
            if (out->err) {
                rc = CHILD_ESIZE;
                break;
            }
            continue;
        }
        if (ended)
            break; /* and nothing left in the pipe */
        if (c->stop != NULL && c->stop(c->ud)) {
            rc = CHILD_ESTOP;
            break;
        }
        if (loop_now_ms() >= deadline) {
            rc = CHILD_ETIME;
            break;
        }
        ended = WaitForSingleObject(proc, 10) == WAIT_OBJECT_0;
    }
    if (rc != 0) {
        TerminateProcess(proc, 1);
        WaitForSingleObject(proc, 5000);
    } else if (GetExitCodeProcess(proc, &code)) {
        rc = code <= 0x7fffffffu ? (int)code : CHILD_ECRASH; /* 0xC0000005 and the like */
    } else {
        rc = CHILD_ECRASH;
    }
    CloseHandle(proc);
    CloseHandle(rd);
    return rc;
}

int child_find(const char *name, char *out, size_t cap)
{
    wchar_t dir[MAX_PATH], *w;
    UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    buf b;
    int k, rc = -1;
    if (n == 0 || n >= MAX_PATH || cap > 0x7fffffffu)
        return -1;
    k = WideCharToMultiByte(CP_UTF8, 0, dir, -1, out, (int)cap, NULL, NULL);
    if (k <= 0)
        return -1;
    buf_init(&b, cap);
    buf_puts(&b, out);
    buf_putc(&b, '\\');
    buf_puts(&b, name);
    buf_puts(&b, ".exe");
    buf_putc(&b, '\0');
    w = b.err ? NULL : wide(b.p);
    if (w != NULL && GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES) {
        memcpy(out, b.p, b.len);
        rc = 0;
    }
    free(w);
    buf_free(&b);
    return rc;
}

#else /* POSIX */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_ENV 32u

extern char **environ;

/* The descriptor, or a copy of it above 2 (a server started without
 * standard streams): 0 to 2 are the child's own. -1 on failure. */
static int above_stdio(int fd)
{
    int n;
    if (fd > 2)
        return fd;
    n = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    close(fd);
    return n;
}

static int make_pipe(int p[2])
{
    int i;
#ifdef __linux__
    /* Close-on-exec from birth: a child another thread starts now must not
     * hold this pipe open. */
    if (pipe2(p, O_CLOEXEC) != 0)
        return -1;
#else
    if (pipe(p) != 0)
        return -1;
#endif
    for (i = 0; i < 2; i++) {
        p[i] = above_stdio(p[i]);
        if (p[i] >= 0)
            (void)fcntl(p[i], F_SETFD, FD_CLOEXEC);
    }
    if (p[0] >= 0 && p[1] >= 0)
        return 0;
    for (i = 0; i < 2; i++)
        if (p[i] >= 0)
            close(p[i]);
    return -1;
}

#ifndef POSIX_SPAWN_CLOEXEC_DEFAULT
static int close_one(posix_spawn_file_actions_t *fa, int fd)
{
    int fl = fcntl(fd, F_GETFD);
    if (fl < 0 || (fl & FD_CLOEXEC))
        return 0; /* not open, or gone at exec by itself */
    return posix_spawn_file_actions_addclose(fa, fd);
}

/* Close in the child what is open here and not close-on-exec. Sockets the
 * server accepts are; this is for the rest, and for what a library opens. */
static int close_rest(posix_spawn_file_actions_t *fa)
{
    DIR *d = opendir("/proc/self/fd");
    struct dirent *e;
    int rc = 0;
    if (d == NULL) { /* no /proc: try them all */
        long max = sysconf(_SC_OPEN_MAX);
        int fd;
        if (max < 0 || max > 65536)
            max = 65536;
        for (fd = 3; fd < max && rc == 0; fd++)
            rc = close_one(fa, fd);
        return rc;
    }
    while (rc == 0 && (e = readdir(d)) != NULL) {
        int fd;
        if (slice_to_int(slice_cstr(e->d_name), 3, 0x7fffffff, &fd) == 0 && fd != dirfd(d))
            rc = close_one(fa, fd);
    }
    closedir(d);
    return rc;
}
#endif

/* The variables of ours that the child keeps. */
static void pick_env(const char *const *names, char **out)
{
    size_t n = 0, i;
    char **e;
    for (e = environ; e != NULL && *e != NULL; e++)
        for (i = 0; names != NULL && names[i] != NULL; i++) {
            size_t k = strlen(names[i]);
            if (strncmp(*e, names[i], k) == 0 && (*e)[k] == '=' && n + 1u < MAX_ENV)
                out[n++] = *e;
        }
    out[n] = NULL;
}

/* Start it; *rd reads its output. 0 or -1. */
static int spawn(const child_spec *c, pid_t *pid, int *rd)
{
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    char *env[MAX_ENV];
    int p[2], rc;
    short flags = c->group ? POSIX_SPAWN_SETPGROUP : 0; /* the group of its own number: the attribute's default */
    if (make_pipe(p) != 0)
        return -1;
    if (posix_spawn_file_actions_init(&fa) != 0) {
        close(p[0]);
        close(p[1]);
        return -1;
    }
    if (posix_spawnattr_init(&at) != 0) {
        posix_spawn_file_actions_destroy(&fa);
        close(p[0]);
        close(p[1]);
        return -1;
    }
    rc = posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    if (rc == 0)
        rc = posix_spawn_file_actions_adddup2(&fa, p[1], 1);
    if (rc == 0)
        rc = posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
    /* macOS: the kernel closes everything the actions do not name. */
    flags = (short)(flags | POSIX_SPAWN_CLOEXEC_DEFAULT);
#else
    if (rc == 0)
        rc = close_rest(&fa);
#endif
    if (rc == 0 && flags != 0)
        rc = posix_spawnattr_setflags(&at, flags);
    pick_env(c->env, env);
    if (rc == 0) {
        /* posix_spawn's argv is char *const[]: it does not write to them */
        char *const *av = (char *const *)(void *)(uintptr_t)c->argv;
        rc = posix_spawn(pid, c->argv[0], &fa, &at, av, env);
    }
    posix_spawnattr_destroy(&at);
    posix_spawn_file_actions_destroy(&fa);
    close(p[1]);
    if (rc != 0) {
        close(p[0]);
        return -1;
    }
    *rd = p[0];
    return 0;
}

/* One look at the output, at most ms long. 1 more to come, 0 the end. */
static int pull(int rd, int ms, buf *out)
{
    struct pollfd pf;
    char tmp[4096];
    ssize_t n;
    pf.fd = rd;
    pf.events = POLLIN;
    pf.revents = 0;
    if (poll(&pf, 1, ms) <= 0)
        return 1;
    n = read(rd, tmp, sizeof tmp);
    if (n > 0)
        buf_put(out, tmp, (size_t)n);
    return n > 0 || (n < 0 && errno == EINTR);
}

void child_setup(void)
{
    /* Whoever started us may have left SIGCHLD ignored. Then the kernel does
     * not keep a dead child's exit code for waitpid. */
    struct sigaction sa;
    if (sigaction(SIGCHLD, NULL, &sa) == 0 && sa.sa_handler == SIG_IGN)
        signal(SIGCHLD, SIG_DFL);
}

int child_run(const child_spec *c, buf *out)
{
    long long deadline = loop_now_ms() + c->timeout_ms;
    int rd, open = 1, st = 0, rc = 0;
    pid_t pid, r = 0;
    if (spawn(c, &pid, &rd) != 0)
        return CHILD_ESTART;
    while (rc == 0 && r == 0) {
        long long left = deadline - loop_now_ms();
        if (c->stop != NULL && c->stop(c->ud)) {
            rc = CHILD_ESTOP;
        } else if (left <= 0) {
            rc = CHILD_ETIME;
        } else if (open) {
            open = pull(rd, left < SLICE_MS ? (int)left : SLICE_MS, out);
            if (out->err)
                rc = CHILD_ESIZE;
        } else {
            /* It closed its output: it is about to end. */
            r = waitpid(pid, &st, WNOHANG);
            if (r == 0)
                (void)poll(NULL, 0, 2);
        }
    }
    close(rd);
    if (r == 0) {
        kill(c->group ? -pid : pid, SIGKILL); /* it is not waited for yet, so the number is still its own */
        do
            r = waitpid(pid, &st, 0);
        while (r < 0 && errno == EINTR);
    }
    if (rc != 0)
        return rc;
    return r == pid && WIFEXITED(st) ? WEXITSTATUS(st) : CHILD_ECRASH;
}

int child_find(const char *name, char *out, size_t cap)
{
    const char *p = getenv("PATH");
    size_t n = strlen(name);
    if (p == NULL || *p == '\0')
        p = "/usr/local/bin:/usr/bin:/bin";
    while (*p) {
        size_t k = strcspn(p, ":");
        struct stat st;
        /* absolute ones only: never a program from the working directory */
        if (p[0] == '/' && k + n + 2u <= cap) {
            memcpy(out, p, k);
            out[k] = '/';
            memcpy(out + k + 1u, name, n + 1u);
            if (stat(out, &st) == 0 && S_ISREG(st.st_mode) && access(out, X_OK) == 0)
                return 0;
        }
        p += k;
        if (*p == ':')
            p++;
    }
    return -1;
}

#endif

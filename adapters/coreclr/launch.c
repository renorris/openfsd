/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* openfsd-ID: starts the client ID, a .NET program on macOS, with its openfsd adapter in memory (coreclr.h), and
 * watches it. The command line, status.json and exit codes are those of every adapter (docs/adapters.md,
 * adapters/native/wire.h). It runs as the user, changes no file of the client, and has no windows: what it has to say
 * is in status.json, for the openfsd client, and on stderr.
 *
 * The client gets its settings through a pipe. Its environment has only the pipes' numbers and the runtime's settings
 * for the library; the password is never in it, on a command line or on disk. */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wpedantic"
#include <CoreFoundation/CoreFoundation.h>
#pragma clang diagnostic pop

#include "adapters/native/wire.h"
#include "core/text.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "text/adapters.h"

extern char **environ;

#define SAY_S 30        /* the library has to be heard of by then ... */
#define READY_S 120     /* ... and the client's own start to be reached */
#define LOG_MAX (4L * 1024L * 1024L)
#define PROFILER "{7B0F5C1E-0F8D-4B52-9E55-6F70656E6673}" /* any will do: the library does not ask */

typedef struct {
    const oan_product *p;
    char state[PATH_MAX]; /* "": not there (yet) */
    char own[PATH_MAX];
    FILE *log;
} run;

/* ---- files --------------------------------------------------------------- */

static int join_path(char *out, size_t cap, const char *a, const char *b)
{
    int n = snprintf(out, cap, "%s/%s", a, b);
    return n < 0 || (size_t)n >= cap ? -1 : 0;
}

static void log_line(const run *r, const char *line)
{
    struct timeval tv;
    struct tm t;
    char at[32];
    if (r->log == NULL)
        return;
    (void)gettimeofday(&tv, NULL);
    (void)localtime_r(&tv.tv_sec, &t);
    (void)strftime(at, sizeof at, "%Y-%m-%d %H:%M:%S", &t);
    (void)fprintf(r->log, "%s.%03d %s\n", at, (int)(tv.tv_usec / 1000), line);
    (void)fflush(r->log);
}

static int write_status(const run *r, const oan_status *s, int stopped, const char *error)
{
    char path[PATH_MAX], tmp[PATH_MAX];
    FILE *f;
    buf b;
    int ok = 0;
    if (r->state[0] == '\0' || join_path(path, sizeof path, r->state, "status.json") != 0 ||
        join_path(tmp, sizeof tmp, r->state, "status.json.new") != 0)
        return -1;
    buf_init(&b, 16384);
    oan_status_json(&b, s, stopped, error, NULL);
    if (!b.err && (f = fopen(tmp, "wb")) != NULL) {
        ok = fwrite(b.p, 1, b.len, f) == b.len;
        ok = fclose(f) == 0 && ok;
        ok = ok && rename(tmp, path) == 0;
    }
    buf_free(&b);
    return ok ? 0 : -1;
}

static int make_dirs(char *path)
{
    struct stat st;
    char *s;
    for (s = path + 1; (s = strchr(s, '/')) != NULL; s++) {
        *s = '\0';
        (void)mkdir(path, 0755);
        *s = '/';
    }
    (void)mkdir(path, 0700);
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode) ? 0 : -1;
}

static int state_dir(run *r, const oan_opts *o)
{
    const char *home = getenv("HOME");
    char want[PATH_MAX], full[PATH_MAX];
    int n;
    if (o->state != NULL)
        n = snprintf(want, sizeof want, "%s", o->state);
    else if (home != NULL && home[0] == '/')
        n = snprintf(want, sizeof want, "%s/Library/Application Support/openfsd-%s", home, r->p->id);
    else
        return -1;
    if (n <= 0 || (size_t)n >= sizeof want || make_dirs(want) != 0 || realpath(want, full) == NULL)
        return -1;
    memcpy(r->state, full, sizeof r->state);
    return 0;
}

/* The client's bundle or folder: what --client names, or where programs are. exe: its program. */
static int find_client(const oan_product *p, const char *given, char dir[PATH_MAX], char exe[PATH_MAX])
{
    const char *home = getenv("HOME");
    char tries[3][PATH_MAX];
    int n = 0, i;
    if (given != NULL) {
        (void)snprintf(tries[n++], PATH_MAX, "%s", given);
        (void)snprintf(tries[n++], PATH_MAX, "%s/%s.app", given, p->name);
    } else {
        (void)snprintf(tries[n++], PATH_MAX, "/Applications/%s.app", p->name);
        (void)snprintf(tries[n++], PATH_MAX, "/Applications/%s/%s.app", p->name, p->name);
        if (home != NULL)
            (void)snprintf(tries[n++], PATH_MAX, "%s/Applications/%s.app", home, p->name);
    }
    for (i = 0; i < n; i++)
        if (realpath(tries[i], dir) != NULL && join_path(exe, PATH_MAX, dir, p->exe) == 0 && access(exe, X_OK) == 0)
            return 0;
    return -1;
}

/* Is this program running already? A client that allows itself only once would end at once, and say nothing. */
static int is_open(const char *exe)
{
    static pid_t all[16384];
    char path[PROC_PIDPATHINFO_MAXSIZE];
    int i, n = proc_listallpids(all, (int)sizeof all);
    for (i = 0; i < n && i < (int)(sizeof all / sizeof all[0]); i++)
        if (proc_pidpath(all[i], path, sizeof path) > 0 && strcmp(path, exe) == 0)
            return 1;
    return 0;
}

/* The build, or NULL; *read_ok 0: the file could not be read. */
static const oan_build *check_build(const oan_product *p, const char *exe, int *read_ok)
{
    static unsigned char block[1 << 20];
    static const char digit[] = "0123456789abcdef";
    unsigned char hash[32];
    char hex[65];
    sha256_ctx c;
    size_t n, i;
    FILE *f = fopen(exe, "rb");
    *read_ok = 0;
    if (f == NULL)
        return NULL;
    sha256_init(&c);
    while ((n = fread(block, 1, sizeof block, f)) > 0)
        sha256_update(&c, block, n);
    *read_ok = !ferror(f);
    (void)fclose(f);
    sha256_final(&c, hash);
    for (i = 0; i < 32; i++) {
        hex[2 * i] = digit[hash[i] >> 4];
        hex[2 * i + 1] = digit[hash[i] & 15];
    }
    hex[64] = '\0';
    for (i = 0; *read_ok && i < p->nbuilds; i++)
        if (strcmp(p->builds[i].sha256, hex) == 0)
            return &p->builds[i];
    return NULL;
}

/* ---- the end, with something to say -------------------------------------- */

static pthread_t busy_thread;
static pthread_mutex_t busy_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t busy_wake = PTHREAD_COND_INITIALIZER;
static int busy_on, busy_stop;

/* status.json is written once a second while files are checked and the client starts, like later: who reads it takes
 * an old one for a launcher that is gone. */
static void *busy(void *arg)
{
    const run *r = arg;
    oan_status none;
    struct timeval tv;
    struct timespec until;
    memset(&none, 0, sizeof none);
    (void)pthread_mutex_lock(&busy_lock);
    while (!busy_stop) {
        (void)gettimeofday(&tv, NULL);
        until.tv_sec = tv.tv_sec + 1;
        until.tv_nsec = tv.tv_usec * 1000L;
        if (pthread_cond_timedwait(&busy_wake, &busy_lock, &until) == ETIMEDOUT && !busy_stop)
            (void)write_status(r, &none, 0, "");
    }
    (void)pthread_mutex_unlock(&busy_lock);
    return NULL;
}

static void busy_begin(run *r) { busy_on = pthread_create(&busy_thread, NULL, busy, r) == 0; }

static void busy_end(void) /* before anyone else writes it */
{
    if (!busy_on)
        return;
    (void)pthread_mutex_lock(&busy_lock);
    busy_stop = 1;
    (void)pthread_cond_signal(&busy_wake);
    (void)pthread_mutex_unlock(&busy_lock);
    (void)pthread_join(busy_thread, NULL);
    busy_on = 0;
}

static int fail(const run *r, const oan_status *s, int code, const char *text)
{
    oan_status none;
    busy_end();
    memset(&none, 0, sizeof none);
    log_line(r, text);
    (void)write_status(r, s != NULL ? s : &none, 1, text);
    (void)fprintf(stderr, "%s\n", text);
    return code;
}

/* ---- pipes --------------------------------------------------------------- */

static int write_all(int fd, const void *data, size_t n)
{
    const char *p = data;
    while (n > 0) {
        ssize_t k = write(fd, p, n);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return -1;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

/* until: a moment of CLOCK_MONOTONIC in ms, or -1. 0, or -1: the end, or too late (*late). */
static int read_all(int fd, void *data, size_t n, long long until, int *late)
{
    char *p = data;
    while (n > 0) {
        ssize_t k;
        if (until >= 0) {
            struct pollfd w;
            struct timespec t;
            long long left;
            (void)clock_gettime(CLOCK_MONOTONIC, &t);
            left = until - (t.tv_sec * 1000LL + t.tv_nsec / 1000000);
            w.fd = fd;
            w.events = POLLIN;
            if (left <= 0) {
                *late = 1;
                return -1;
            }
            if (poll(&w, 1, left > 1000 ? 1000 : (int)left) <= 0)
                continue;
        }
        k = read(fd, p, n);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return -1;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

/* A frame; its payload with a NUL after it, malloc'd. */
static int read_frame(int fd, uint32_t *type, char **data, size_t *n, long long until, int *late)
{
    uint32_t head[2];
    if (read_all(fd, head, sizeof head, until, late) != 0 || head[1] > OAN_FRAME_MAX ||
        (*data = malloc(head[1] + 1u)) == NULL)
        return -1;
    if (read_all(fd, *data, head[1], until, late) != 0) {
        free(*data);
        return -1;
    }
    (*data)[head[1]] = '\0';
    *type = head[0];
    *n = head[1];
    return 0;
}

/* Both ends out of the way of 0 to 4, and closed in every other program. */
static int make_pipe(int p[2])
{
    int q[2], i;
    if (pipe(q) != 0)
        return -1;
    for (i = 0; i < 2; i++) {
        p[i] = fcntl(q[i], F_DUPFD_CLOEXEC, 10);
        (void)close(q[i]);
    }
    return p[0] >= 0 && p[1] >= 0 ? 0 : -1;
}

/* ---- the client ---------------------------------------------------------- */

static int starts_with(const char *s, const char *with) { return strncmp(s, with, strlen(with)) == 0; }

/* This environment, without what changes how a .NET program runs or loads code, and with ours. */
static char **client_env(const char *library, char *text, size_t cap)
{
    static char on[] = "CORECLR_ENABLE_PROFILING=1", which[] = "CORECLR_PROFILER=" PROFILER, pipes[] = "OPENFSD_ADAPTER_PIPES=3,4";
    static const char *const out[] = {"CORECLR_", "COMPlus_", "DOTNET_", "DYLD_", "COR_", "OPENFSD_ADAPTER_PIPES="};
    size_t n = 0, m = 0, i, k;
    char **e;
    int len = snprintf(text, cap, "CORECLR_PROFILER_PATH=%s", library);
    if (len < 0 || (size_t)len >= cap)
        return NULL;
    while (environ[n] != NULL)
        n++;
    if ((e = calloc(n + 5u, sizeof *e)) == NULL)
        return NULL;
    for (i = 0; i < n; i++) {
        for (k = 0; k < sizeof out / sizeof out[0] && !starts_with(environ[i], out[k]); k++) {
        }
        if (k == sizeof out / sizeof out[0])
            e[m++] = environ[i];
    }
    e[m++] = text;
    e[m++] = on;
    e[m++] = which;
    e[m] = pipes;
    return e;
}

typedef struct {
    pid_t pid;
    int from; /* frames from the library */
} child;

/* 0, or an errno. */
static int start_client(const run *r, const char *exe, const char **args, const oan_wire_settings *s, child *c)
{
    char library[PATH_MAX], out[PATH_MAX], text[PATH_MAX + 64];
    posix_spawn_file_actions_t act;
    posix_spawnattr_t attr;
    sigset_t none, all;
    char **env = NULL;
    union { /* the call changes none of them */
        const char **from;
        char *const *to;
    } argv;
    int to[2] = {-1, -1}, from[2] = {-1, -1}, e = 0;
    uint32_t head[2];
    void *test;
    buf b;
    argv.from = args;
    buf_init(&b, OAN_FRAME_MAX);
    if (join_path(library, sizeof library, r->own, "libopenfsd_host.dylib") != 0 || join_path(out, sizeof out, r->state, "client.log") != 0)
        return ENAMETOOLONG;
    /* If it did not load, the runtime would go on without it, and start the client as it is. */
    if ((test = dlopen(library, RTLD_NOW | RTLD_LOCAL)) == NULL || dlsym(test, "DllGetClassObject") == NULL) {
        log_line(r, dlerror());
        return ENOEXEC;
    }
    oan_settings_put(&b, s);
    if (b.err || (env = client_env(library, text, sizeof text)) == NULL || make_pipe(to) != 0 || make_pipe(from) != 0) {
        e = errno != 0 ? errno : ENOMEM;
        goto done;
    }
    (void)posix_spawn_file_actions_init(&act);
    (void)posix_spawnattr_init(&attr);
    (void)sigemptyset(&none);
    (void)sigfillset(&all);
    (void)posix_spawnattr_setsigmask(&attr, &none);
    (void)posix_spawnattr_setsigdefault(&attr, &all);
    (void)posix_spawnattr_setpgroup(&attr, 0); /* Ctrl-C in a terminal is for the launcher */
    (void)posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETPGROUP);
    e = posix_spawn_file_actions_addopen(&act, 0, "/dev/null", O_RDONLY, 0);
    e = e != 0 ? e : posix_spawn_file_actions_addopen(&act, 1, out, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    e = e != 0 ? e : posix_spawn_file_actions_adddup2(&act, 1, 2);
    e = e != 0 ? e : posix_spawn_file_actions_adddup2(&act, to[0], 3);
    e = e != 0 ? e : posix_spawn_file_actions_adddup2(&act, from[1], 4);
    e = e != 0 ? e : posix_spawn(&c->pid, exe, &act, &attr, argv.to, env);
    (void)posix_spawn_file_actions_destroy(&act);
    (void)posix_spawnattr_destroy(&attr);
    if (e == 0) {
        (void)close(to[0]);
        (void)close(from[1]);
        to[0] = from[1] = -1;
        head[0] = OAN_F_SETTINGS;
        head[1] = (uint32_t)b.len;
        /* smaller than what a pipe holds, or read at once: it waits only for a client that has not begun */
        if (write_all(to[1], head, sizeof head) == 0)
            (void)write_all(to[1], b.p, b.len);
        c->from = from[0];
        from[0] = -1;
    }
done:
    if (b.p != NULL)
        crypto_wipe_mem(b.p, b.cap);
    buf_free(&b);
    free(env);
    if (to[0] >= 0)
        (void)close(to[0]);
    if (to[1] >= 0)
        (void)close(to[1]);
    if (from[0] >= 0)
        (void)close(from[0]);
    if (from[1] >= 0)
        (void)close(from[1]);
    return e;
}

/* ---- watching ------------------------------------------------------------ */

typedef struct {
    int from;
    pthread_mutex_t lock;
    oan_status st;
    char error[800];
    uint32_t how; /* the frame that said it: OAN_F_* */
} watch;

static void take(watch *w, uint32_t type, const char *p, size_t n)
{
    (void)pthread_mutex_lock(&w->lock);
    if (type == OAN_F_STATUS && n == sizeof w->st) {
        memcpy(&w->st, p, sizeof w->st);
        w->st.callsign[sizeof w->st.callsign - 1u] = '\0';
        w->st.voice_error[sizeof w->st.voice_error - 1u] = '\0';
    } else if ((type == OAN_F_DISABLED && w->error[0] == '\0') || type == OAN_F_FAILED) {
        (void)snprintf(w->error, sizeof w->error, "%s", p);
        w->how = type;
    }
    (void)pthread_mutex_unlock(&w->lock);
}

static void *reader(void *arg)
{
    watch *w = arg;
    uint32_t type;
    char *p;
    size_t n;
    int late = 0;
    while (read_frame(w->from, &type, &p, &n, -1, &late) == 0) {
        take(w, type, p, n);
        free(p);
    }
    return NULL;
}

static long long now_ms(void)
{
    struct timespec t;
    (void)clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

/* Until the glue runs. 1: it does; 0: it does not, and the client is ended. */
static int wait_ready(watch *w, pid_t pid)
{
    long long begin = now_ms(), until = begin + SAY_S * 1000LL;
    uint32_t type = 0;
    char *p;
    size_t n;
    int late = 0;
    while (read_frame(w->from, &type, &p, &n, until, &late) == 0) {
        until = begin + READY_S * 1000LL;
        take(w, type, p, n);
        free(p);
        if (type == OAN_F_READY)
            return 1;
        if (type == OAN_F_FAILED)
            break;
    }
    (void)kill(pid, SIGKILL);
    return 0;
}

static int watch_client(const run *r, child *c)
{
    static watch w;
    pthread_t th;
    oan_status st;
    char error[1600] = "", why[800], part[201], number[32];
    const char *name = r->p->name;
    uint32_t how;
    int have, status = 0, ended = 0, ready;
    pid_t got;
    (void)pthread_mutex_init(&w.lock, NULL);
    w.from = c->from;
    ready = wait_ready(&w, c->pid);
    have = ready && pthread_create(&th, NULL, reader, &w) == 0;
    busy_end();
    while (!ended) {
        int told = error[0] != '\0', i;
        for (i = 0; i < 20 && !ended; i++) {
            got = waitpid(c->pid, &status, WNOHANG);
            ended = got == c->pid || (got < 0 && errno == ECHILD);
            if (!ended)
                (void)poll(NULL, 0, 50);
        }
        if (ended && have) { /* what it said last; the pipe closed with it */
            (void)pthread_join(th, NULL);
            have = 0;
        }
        (void)pthread_mutex_lock(&w.lock);
        st = w.st;
        (void)snprintf(why, sizeof why, "%s", w.error);
        how = w.how;
        (void)pthread_mutex_unlock(&w.lock);
        if (why[0] != '\0' && !told) {
            log_line(r, why);
            (void)text_snprintf(error, sizeof error, T(adapters_status_stopped), name, name);
        }
        if (!ended)
            (void)write_status(r, &st, 0, error);
    }
    st.attached = st.client_connected = st.online = st.reconnecting = 0;
    st.voice = OA_VOICE_STOPPED;
    st.voice_error[0] = '\0';
    if (how == OAN_F_FAILED) {
        if (ready)
            (void)text_snprintf(error, sizeof error, T(adapters_status_closed_does_not_fit), name, oan_part(part, sizeof part, why));
        else
            (void)text_snprintf(error, sizeof error, T(adapters_launch_does_not_fit), name, oan_part(part, sizeof part, why));
        return fail(r, &st, OAN_EXIT_ADAPTER, error);
    }
    if (!ready) {
        (void)text_snprintf(error, sizeof error, T(adapters_launch_no_answer), name);
        return fail(r, &st, OAN_EXIT_ADAPTER, error);
    }
    if (WIFSIGNALED(status)) {
        int sig = WTERMSIG(status);
        if (sig != SIGTERM && sig != SIGKILL && sig != SIGINT && sig != SIGHUP && sig != SIGQUIT) { /* those: somebody ended it */
            char at[128];
            (void)snprintf(number, sizeof number, "signal %d", sig);
            (void)snprintf(at, sizeof at, TE(adapters_launch_log_client_ended), number);
            log_line(r, at);
            (void)text_snprintf(error, sizeof error, T(adapters_status_client_crashed), name, number);
            return fail(r, &st, OAN_EXIT_CRASHED, error);
        }
    }
    if (error[0] != '\0')
        return fail(r, &st, OAN_EXIT_ADAPTER, error);
    (void)write_status(r, &st, 1, "");
    return OAN_EXIT_OK;
}

/* ---- main ---------------------------------------------------------------- */

/* The first line of standard input. 0, or -1: longer than a password may be. */
static int read_password(char out[OAN_PASSWORD_MAX + 1u])
{
    size_t n = 0;
    char c = 0;
    ssize_t k;
    while ((k = read(STDIN_FILENO, &c, 1)) == 1 || (k < 0 && errno == EINTR)) {
        if (k < 0)
            continue;
        if (c == '\n')
            break;
        if (n == OAN_PASSWORD_MAX)
            return -1;
        out[n++] = c;
    }
    if (n > 0 && out[n - 1u] == '\r')
        n--;
    out[n] = '\0';
    return 0;
}

static int copy_text(char *out, size_t cap, const char *s)
{
    size_t n = s != NULL ? strlen(s) : 0;
    if (n >= cap)
        return -1;
    memcpy(out, s != NULL ? s : "", n);
    out[n] = '\0';
    return 0;
}

/* The one that is set in macOS: a program started from another one has no LANG. */
static text_lang language(void)
{
    char tag[64] = "";
    CFArrayRef a = CFLocaleCopyPreferredLanguages(); /* the most wanted first */
    if (a != NULL && CFArrayGetCount(a) > 0)
        (void)CFStringGetCString((CFStringRef)CFArrayGetValueAtIndex(a, 0), tag, (CFIndex)sizeof tag, kCFStringEncodingUTF8);
    if (a != NULL)
        CFRelease(a);
    return tag[0] != '\0' ? text_lang_find(tag) : text_lang_env();
}

static int own_dir(char out[PATH_MAX], const char *argv0)
{
    Dl_info here;
    char *slash;
    const char *from = dladdr((const void *)&oan_product_info, &here) != 0 && here.dli_fname != NULL ? here.dli_fname : argv0;
    if (realpath(from, out) == NULL || (slash = strrchr(out, '/')) == NULL)
        return -1;
    *slash = '\0';
    return 0;
}

static int launch(run *r, const oan_opts *o, int argc, char **argv)
{
    static oan_wire_settings s;
    const oan_product *p = r->p;
    const oan_build *build;
    char client[PATH_MAX], exe[PATH_MAX], path[PATH_MAX], why[1800], part[501];
    const char **args = NULL;
    oan_status none;
    child c;
    size_t k, m = 0;
    int lock, read_ok, code, i;
    memset(&none, 0, sizeof none);
    lock = join_path(path, sizeof path, r->state, "running.lock") == 0 ? open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600) : -1;
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) != 0) {
        r->state[0] = '\0'; /* the running one's status.json stays */
        (void)text_snprintf(why, sizeof why, T(adapters_launch_running), p->name);
        return fail(r, NULL, OAN_EXIT_USAGE, why);
    }
    (void)write_status(r, &none, 0, "");
    if (o->password_stdin && read_password(s.password) != 0) {
        code = fail(r, NULL, OAN_EXIT_USAGE, T(adapters_launch_password_long));
        goto out;
    }
    if (o->join == NULL || o->join[0] == '\0') {
        (void)text_snprintf(why, sizeof why, T(adapters_launch_start_from_app), p->name);
        code = fail(r, NULL, OAN_EXIT_USAGE, why);
        goto out;
    }
    if (find_client(p, o->client, client, exe) != 0) {
        if (o->client != NULL)
            (void)text_snprintf(why, sizeof why, T(adapters_launch_not_in_folder), p->name, oan_part(part, sizeof part, o->client));
        else
            (void)text_snprintf(why, sizeof why, T(adapters_launch_not_installed), p->name);
        code = fail(r, NULL, OAN_EXIT_USAGE, why);
        goto out;
    }
    busy_begin(r);
    build = check_build(p, exe, &read_ok);
    if (build == NULL) {
        if (read_ok)
            oan_unsupported_text(p, why, sizeof why);
        else
            (void)text_snprintf(why, sizeof why, T(adapters_launch_unreadable), p->name);
        code = fail(r, NULL, OAN_EXIT_UNSUPPORTED, why);
        goto out;
    }
    if (is_open(exe)) {
        (void)text_snprintf(why, sizeof why, T(adapters_launch_client_open), p->name);
        code = fail(r, NULL, OAN_EXIT_USAGE, why);
        goto out;
    }
    s.p2p = o->p2p;
    s.hold_s = o->hold_s;
    s.cid = o->cid;
    s.build = build->bit;
    s.language_chosen = o->language != NULL;
    oan_network_name(o->network, o->join, s.network, sizeof s.network);
    oan_clean_text(o->name, s.name, sizeof s.name, 100);
    if (copy_text(s.join, sizeof s.join, o->join) != 0 || copy_text(s.p2p_group, sizeof s.p2p_group, o->p2p_group) != 0 ||
        copy_text(s.voice, sizeof s.voice, o->voice) != 0 ||
        copy_text(s.language, sizeof s.language, o->language != NULL ? o->language : text_langs[text_lang_now].tag) != 0 ||
        copy_text(s.version, sizeof s.version, build->version) != 0 ||
        copy_text(s.client_dir, sizeof s.client_dir, client) != 0 || copy_text(s.state_dir, sizeof s.state_dir, r->state) != 0) {
        code = fail(r, NULL, OAN_EXIT_USAGE, T(adapters_launch_option_too_long));
        goto out;
    }
    if ((args = calloc((size_t)argc + p->nargs + 2u, sizeof *args)) == NULL) {
        code = fail(r, NULL, OAN_EXIT_USAGE, T(adapters_launch_client_options_too_long));
        goto out;
    }
    args[m++] = exe;
    for (k = 0; k < p->nargs; k++)
        args[m++] = p->args[k];
    for (i = o->rest; i < argc; i++)
        args[m++] = argv[i];
    memset(&c, 0, sizeof c);
    i = start_client(r, exe, args, &s, &c);
    crypto_wipe_mem(&s, sizeof s);
    if (i != 0) {
        if (i == ENOEXEC || i == ENOENT)
            (void)text_snprintf(why, sizeof why, T(adapters_launch_incomplete), p->name);
        else
            (void)text_snprintf(why, sizeof why, T(adapters_launch_not_started_why), p->name, strerror(i));
        code = fail(r, NULL, OAN_EXIT_ADAPTER, why);
        goto out;
    }
    (void)snprintf(why, sizeof why, TE(adapters_launch_log_started), p->name, build->version);
    log_line(r, why);
    code = watch_client(r, &c);
out:
    crypto_wipe_mem(&s, sizeof s);
    busy_end();
    free(args);
    (void)close(lock);
    return code;
}

int main(int argc, char **argv)
{
    char why[600] = "", path[PATH_MAX];
    struct stat st;
    oan_opts o;
    run r;
    int bad;
    memset(&r, 0, sizeof r);
    r.p = &oan_product_info;
    (void)signal(SIGPIPE, SIG_IGN);
    (void)signal(SIGHUP, SIG_IGN); /* the openfsd client may close before this one */
    text_lang_set(language());
    bad = oan_opts_parse(argc, argv, r.p, &o, why, sizeof why);
    if (o.language != NULL)
        text_lang_set(text_lang_find(o.language));
    if (own_dir(r.own, argv[0]) != 0 || state_dir(&r, &o) != 0)
        return fail(&r, NULL, OAN_EXIT_USAGE, T(adapters_launch_no_folder));
    if (join_path(path, sizeof path, r.state, "launcher.log") == 0)
        r.log = fopen(path, stat(path, &st) == 0 && st.st_size > LOG_MAX ? "we" : "ae");
    if (bad != 0)
        return fail(&r, NULL, OAN_EXIT_USAGE, why);
    return launch(&r, &o, argc, argv);
}

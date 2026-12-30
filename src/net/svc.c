/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "net/svc.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/buf.h"
#include "core/log.h"
#include "core/slice.h"
#include "text/common.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#ifdef _WIN32

/* ---- Windows Service Control Manager ---- */

static SERVICE_STATUS_HANDLE scm;
static SERVICE_STATUS scm_status;
static int (*svc_fn)(int, char **);
static void (*svc_on_stop)(void);
static int svc_argc;
static char **svc_argv;
static int svc_rc = -1;

static void scm_report(DWORD state, int exit_code, DWORD wait_hint)
{
    if (scm == NULL)
        return;
    scm_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    scm_status.dwCurrentState = state;
    scm_status.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    /* A nonzero exit is a failure the recovery actions can act on
     * (sc failureflag openfsd 1). */
    scm_status.dwWin32ExitCode = exit_code ? ERROR_SERVICE_SPECIFIC_ERROR : NO_ERROR;
    scm_status.dwServiceSpecificExitCode = (DWORD)exit_code;
    scm_status.dwWaitHint = wait_hint;
    if (state == SERVICE_RUNNING || state == SERVICE_STOPPED)
        scm_status.dwCheckPoint = 0;
    else
        scm_status.dwCheckPoint++;
    SetServiceStatus(scm, &scm_status);
}

static DWORD WINAPI scm_handler(DWORD ctrl, DWORD type, LPVOID data, LPVOID ctx)
{
    (void)type;
    (void)data;
    (void)ctx;
    switch (ctrl) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
        scm_report(SERVICE_STOP_PENDING, 0, 30000);
        if (svc_on_stop)
            svc_on_stop();
        return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
        return NO_ERROR;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

static VOID WINAPI scm_main(DWORD argc, LPSTR *argv)
{
    (void)argc;
    (void)argv;
    scm = RegisterServiceCtrlHandlerExA("openfsd", scm_handler, NULL);
    if (scm == NULL)
        return;
    scm_report(SERVICE_START_PENDING, 0, 30000);
    svc_rc = svc_fn(svc_argc, svc_argv);
    scm_report(SERVICE_STOPPED, svc_rc, 0);
}

int svc_run_service(int (*fn)(int argc, char **argv), void (*on_stop)(void), int argc, char **argv)
{
    SERVICE_TABLE_ENTRYA table[2];
    char name[] = "openfsd";
    svc_fn = fn;
    svc_on_stop = on_stop;
    svc_argc = argc;
    svc_argv = argv;
    table[0].lpServiceName = name;
    table[0].lpServiceProc = scm_main;
    table[1].lpServiceName = NULL;
    table[1].lpServiceProc = NULL;
    if (!StartServiceCtrlDispatcherA(table))
        return -1; /* not started by the SCM */
    return svc_rc;
}

void svc_init(void) {}
int svc_active(void) { return scm != NULL; }
void svc_ready(const char *status)
{
    (void)status;
    scm_report(SERVICE_RUNNING, 0, 0);
}
void svc_status(const char *status) { (void)status; }
void svc_stopping(const char *status)
{
    (void)status;
    scm_report(SERVICE_STOP_PENDING, 0, 30000);
}
int svc_watchdog(long long now_ms)
{
    (void)now_ms;
    return -1;
}
int svc_watchdog_rest(long long now_ms, int sleep_ms)
{
    (void)now_ms;
    (void)sleep_ms;
    return -1;
}
void svc_watchdog_woke(long long now_ms) { (void)now_ms; }
long long svc_watchdog_interval_ms(void) { return 0; }
void svc_shutdown(int exit_code) { (void)exit_code; /* scm_main reports SERVICE_STOPPED after fn returns */ }

#else

/* ---- systemd notify protocol ---- */

static int notify_fd = -1;
static struct sockaddr_un notify_addr;
static socklen_t notify_len;
static long long wd_interval_ms; /* WATCHDOG_USEC / 1000, 0 = none */
static long long wd_last_ms;
static int wd_can_rest;            /* this systemd surely knows WATCHDOG_USEC= */
static int wd_long;                /* it was told the long period */
static long long wd_rest_ms = -1;  /* when the loop first wanted to rest; -1: not since it last worked */

static int env_u64(const char *name, uint64_t *out)
{
    const char *v = getenv(name);
    return v && *v && slice_to_u64(slice_cstr(v), 10, out) == 0 ? 0 : -1;
}

void svc_init(void)
{
    const char *p = getenv("NOTIFY_SOCKET");
    size_t n;
    uint64_t usec, pid;
    if (notify_fd >= 0 || p == NULL || (p[0] != '/' && p[0] != '@'))
        return;
    n = strlen(p);
    if (n < 2 || n >= sizeof notify_addr.sun_path) {
        log_warn(TE(common_service_log_socket_path_too_long));
        return;
    }
    memset(&notify_addr, 0, sizeof notify_addr);
    notify_addr.sun_family = AF_UNIX;
    memcpy(notify_addr.sun_path, p, n);
    if (p[0] == '@') {
        notify_addr.sun_path[0] = '\0'; /* Linux abstract namespace: exact length */
        notify_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + n);
    } else {
        notify_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + n + 1);
    }
    notify_fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (notify_fd < 0) {
        log_warn(TE(common_service_log_no_socket));
        return;
    }
    (void)fcntl(notify_fd, F_SETFD, FD_CLOEXEC);
    /* Never block the loop on a service manager that stopped reading. */
    (void)fcntl(notify_fd, F_SETFL, fcntl(notify_fd, F_GETFL) | O_NONBLOCK);
    if (env_u64("WATCHDOG_USEC", &usec) == 0 && usec >= 2000 &&
        (env_u64("WATCHDOG_PID", &pid) != 0 || pid == (uint64_t)getpid())) {
        wd_interval_ms = (long long)(usec / 1000u);
        /* WATCHDOG_USEC= is there since systemd 233, this variable since 248
         * (systemd.exec(5)). An older one could ignore the message and end a
         * server that only sleeps: there it goes on pinging. */
        wd_can_rest = env_u64("SYSTEMD_EXEC_PID", &pid) == 0 && pid == (uint64_t)getpid();
        log_info(TE(common_service_log_watchdog), wd_interval_ms);
    }
}

int svc_active(void) { return notify_fd >= 0; }

/* 1: it is on its way. */
static int notify(const char *a, const char *b)
{
    buf m;
    int sent = 0;
    if (notify_fd < 0)
        return 0;
    buf_init(&m, 1024);
    buf_puts(&m, a);
    if (b && *b) {
        const char *q;
        buf_puts(&m, "\nSTATUS=");
        for (q = b; *q; q++) /* one line */
            buf_putc(&m, *q == '\n' ? ' ' : *q);
    }
    if (!m.err && m.len)
        sent = sendto(notify_fd, m.p, m.len, 0, (const struct sockaddr *)&notify_addr, notify_len) >= 0;
    buf_free(&m);
    return sent;
}

void svc_ready(const char *status) { (void)notify("READY=1", status); }

void svc_status(const char *status)
{
    buf m;
    if (notify_fd < 0 || status == NULL)
        return;
    buf_init(&m, 1024);
    buf_puts(&m, "STATUS=");
    for (; *status; status++)
        buf_putc(&m, *status == '\n' ? ' ' : *status);
    if (!m.err)
        (void)sendto(notify_fd, m.p, m.len, 0, (const struct sockaddr *)&notify_addr, notify_len);
    buf_free(&m);
}

void svc_stopping(const char *status) { (void)notify("STOPPING=1", status); }

static int ping(long long now)
{
    long long half = wd_interval_ms / 2, next;
    if (now - wd_last_ms >= half) {
        (void)notify("WATCHDOG=1", NULL);
        wd_last_ms = now;
    }
    next = wd_last_ms + half - now;
    return next < 0 ? 0 : next > 0x7fffffff ? 0x7fffffff : (int)next;
}

/* A new period counts from the last ping, which may be long ago: so a ping
 * goes first, and the period only if that one went. */
static int set_period(long long now, long long ms)
{
    char m[48];
    snprintf(m, sizeof m, "WATCHDOG_USEC=%lld", ms * 1000);
    if (!notify("WATCHDOG=1", NULL) || !notify(m, NULL))
        return 0;
    wd_last_ms = now;
    return 1;
}

int svc_watchdog(long long now)
{
    if (notify_fd < 0 || wd_interval_ms <= 0)
        return -1;
    svc_watchdog_woke(now);
    wd_rest_ms = -1;
    return ping(now);
}

int svc_watchdog_rest(long long now, int sleep_ms)
{
    int left;
    if (notify_fd < 0 || wd_interval_ms <= 0 || wd_long)
        return -1;
    left = ping(now);
    if (!wd_can_rest || sleep_ms <= left)
        return left;
    if (wd_rest_ms < 0)
        wd_rest_ms = now;
    if (now - wd_rest_ms < wd_interval_ms / 2 || !set_period(now, 2LL * sleep_ms + wd_interval_ms))
        return left;
    wd_long = 1;
    return -1;
}

void svc_watchdog_woke(long long now)
{
    if (!wd_long || !set_period(now, wd_interval_ms))
        return; /* not told: the next call tries again */
    wd_long = 0;
    wd_rest_ms = -1;
}

long long svc_watchdog_interval_ms(void) { return notify_fd >= 0 ? wd_interval_ms : 0; }

void svc_shutdown(int exit_code)
{
    (void)exit_code;
    if (notify_fd >= 0)
        close(notify_fd);
    notify_fd = -1;
    wd_interval_ms = 0;
    wd_last_ms = 0;
    wd_can_rest = wd_long = 0;
    wd_rest_ms = -1;
}

int svc_run_service(int (*fn)(int argc, char **argv), void (*on_stop)(void), int argc, char **argv)
{
    (void)fn;
    (void)on_stop;
    (void)argc;
    (void)argv;
    return -1;
}

#endif

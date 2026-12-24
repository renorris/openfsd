/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The adapter DLL's own part, inside the client's process: settings from the
 * launcher, targets and hooks, the openfsd session, the home thread, status,
 * the end of the process. client.h describes the order of events. */
#include "winutil.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "client.h"
#include "guard.h"
#include "hook.h"
#include "ui_int.h"
#include "wire.h"

#define WM_HOME (WM_APP + 0x31)
#define POSTS 1024u
#define DRAIN_MS 10u      /* one go on the home thread: the client's own messages get their turn after it */
#define END_MS 3000u      /* a logoff may hold up the end of the process this long */

typedef struct {
    void (*fn)(void *arg);
    void *arg;
} post;

static HMODULE self;
static HANDLE to_launcher = INVALID_HANDLE_VALUE, log_file = INVALID_HANDLE_VALUE;
static HANDLE quit_event, done_event, kick_event;
static oan_wire_settings wire;
static oan_settings settings;
static oa *session;
static volatile LONG off;               /* the adapter was turned off */
static volatile LONG running;           /* the hooks are in */
static char off_why[400];
static DWORD main_tid;

static SRWLOCK post_lock = SRWLOCK_INIT;
static post posts[POSTS];
static size_t post_head, post_count;

static HWND volatile home;
static volatile LONG home_tid;
static volatile LONG wake_pending;
static volatile LONG started;           /* on_start ran */
static int in_event;                    /* home thread only */
static HHOOK pump_hook;

/* ---- log, state ---------------------------------------------------------- */

void oan_log(const char *fmt, ...)
{
    char line[2048];
    DWORD err = GetLastError();
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    oan_log_line(log_file, line);
    SetLastError(err);
}

static void on_library_log(void *ud, int32_t level, const char *line)
{
    static const char *const names[] = {"debug", "info", "warn", "error"};
    (void)ud;
    oan_log("library: %s: %s", names[level < 0 ? 0 : level > 3 ? 3 : level], line);
}

const oan_settings *oan_get_settings(void) { return &settings; }
oa *oan_session(void) { return session; }
int oan_enabled(void) { return off == 0; }

static void nudge(void)
{
    HWND h = home;
    if (h != NULL && InterlockedExchange(&wake_pending, 1) == 0 && !PostMessageW(h, WM_HOME, 0, 0))
        InterlockedExchange(&wake_pending, 0);
}

static void on_wake(void *ud)
{
    (void)ud;
    nudge();
}

void oan_disable(const char *why)
{
    DWORD err = GetLastError();
    if (InterlockedExchange(&off, 1) == 0) {
        (void)snprintf(off_why, sizeof off_why, "%s", why);
        oan_log("adapter: turned off: %s", why);
        InterlockedExchange(&off, 2); /* off_why is complete */
        if (kick_event != NULL)
            SetEvent(kick_event);
        nudge();
    }
    SetLastError(err);
}

int oan_connect(const oa_login *l)
{
    oa_login in;
    if (session == NULL || !oan_enabled())
        return -1;
    in = *l;
    in.size = (uint32_t)sizeof in;
    in.cid = wire.cid;
    in.password = wire.password;
    in.real_name = wire.name;
    return oa_connect(session, &in);
}

int oan_hooks_add(const oan_target *t, size_t n)
{
    char why[300];
    if (oan_hooks_resolve(t, n, settings.build, why, sizeof why) != 0 ||
        oan_hooks_commit(t, n, settings.build, why, sizeof why) != 0) {
        oan_log("adapter: %s", why);
        return -1;
    }
    return 0;
}

/* ---- the home thread ----------------------------------------------------- */

int oan_is_home(void) { return (DWORD)home_tid == GetCurrentThreadId(); }

int oan_post(void (*fn)(void *arg), void *arg)
{
    int r = -1;
    if (!oan_enabled())
        return -1;
    AcquireSRWLockExclusive(&post_lock);
    if (post_count < POSTS) {
        posts[(post_head + post_count) % POSTS].fn = fn;
        posts[(post_head + post_count) % POSTS].arg = arg;
        post_count++;
        r = 0;
    }
    ReleaseSRWLockExclusive(&post_lock);
    if (r == 0)
        nudge();
    else
        oan_log("adapter: the queue of posted work is full");
    return r;
}

static int next_post(post *p)
{
    int have;
    AcquireSRWLockExclusive(&post_lock);
    have = post_count > 0;
    if (have) {
        *p = posts[post_head];
        post_head = (post_head + 1u) % POSTS;
        post_count--;
    }
    ReleaseSRWLockExclusive(&post_lock);
    return have;
}

static void tell_disabled(void)
{
    static int told;
    if (told || off != 2)
        return;
    told = 1;
    if (oan_client_glue.on_disabled != NULL) {
        oan_guard g __attribute__((cleanup(oan_guard_end)));
        if (oan_guard_begin_always(&g) && oan_guard_mark(&g) == 0)
            oan_client_glue.on_disabled(off_why);
    }
}

static void drain(void)
{
    ULONGLONG t0 = GetTickCount64();
    static ULONGLONG ui_last;
    static oa_event ev; /* home thread only, and never nested */
    post p;
    int more = 1;
    InterlockedExchange(&wake_pending, 0);
    if (off != 0) {
        tell_disabled();
        return;
    }
    if (t0 - ui_last >= 1000u) {
        ui_last = t0;
        oan_ui_home();
    }
    if (!started) {
        started = 1;
        oan_log("adapter: the client is up");
        if (oan_client_glue.on_start != NULL)
            OAN_TRY {
                oan_client_glue.on_start();
            } OAN_END;
    }
    while (more && oan_enabled() && GetTickCount64() - t0 < DRAIN_MS) {
        more = 0;
        if (next_post(&p)) { /* may open a dialog and pump messages: then this runs nested, which is fine */
            more = 1;
            OAN_TRY {
                p.fn(p.arg);
            } OAN_END;
        }
        if (in_event) /* inside on_event: its event must stay valid, so no other one now */
            continue;
        ev.size = (uint32_t)sizeof ev;
        if (oan_enabled() && oa_next(session, &ev) == 1) {
            more = 1;
            in_event = 1;
            OAN_TRY {
                oan_client_glue.on_event(&ev);
            } OAN_END;
            in_event = 0;
        }
    }
    if (more || off != 0)
        nudge();
}

static LRESULT CALLBACK home_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_HOME) {
        drain();
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int oan_home_here(void)
{
    static const wchar_t cls[] = L"openfsd-adapter-home";
    DWORD err = GetLastError();
    WNDCLASSEXW c;
    HWND h, old;
    if (oan_is_home())
        return 0;
    memset(&c, 0, sizeof c);
    c.cbSize = sizeof c;
    c.lpfnWndProc = home_proc;
    c.hInstance = self;
    c.lpszClassName = cls;
    (void)RegisterClassExW(&c); /* fails when it is there already */
    h = CreateWindowExW(0, cls, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, self, NULL);
    if (h == NULL) {
        oan_log("adapter: no home window (error %lu)", GetLastError());
        SetLastError(err);
        return -1;
    }
    old = home;
    InterlockedExchange(&home_tid, (LONG)GetCurrentThreadId());
    home = h;
    if (old != NULL)
        (void)PostMessageW(old, WM_CLOSE, 0, 0); /* its own thread destroys it */
    InterlockedExchange(&wake_pending, 0);
    nudge();
    SetLastError(err);
    return 0;
}

/* The main thread handles messages for the first time: it is the home thread
 * unless the glue has chosen another. */
static LRESULT CALLBACK on_pump(int code, WPARAM w, LPARAM l)
{
    HHOOK h = pump_hook;
    if (home == NULL)
        (void)oan_home_here();
    if (h != NULL && home != NULL) {
        pump_hook = NULL;
        (void)UnhookWindowsHookEx(h);
    }
    return CallNextHookEx(NULL, code, w, l);
}

/* ---- status, and the end ------------------------------------------------- */

static int send_status(void)
{
    oa_status in;
    oan_status st;
    memset(&in, 0, sizeof in);
    in.size = (uint32_t)sizeof in;
    if (session != NULL)
        oa_get_status(session, &in);
    oan_status_from(&st, &in);
    return oan_frame_write(to_launcher, OAN_F_STATUS, &st, sizeof st);
}

static DWORD WINAPI keeper(void *arg)
{
    HANDLE ev[2];
    int launcher = 1, told_off = 0;
    DWORD wait = 25;
    (void)arg;
    ev[0] = quit_event;
    ev[1] = kick_event;
    for (;;) {
        DWORD r = WaitForMultipleObjects(2, ev, FALSE, wait);
        if (r == WAIT_OBJECT_0)
            break;
        if (home == NULL && running) {
            /* fails until the main thread has a message queue */
            if (pump_hook == NULL)
                pump_hook = SetWindowsHookExW(WH_GETMESSAGE, on_pump, NULL, main_tid);
            if (pump_hook != NULL)
                (void)PostThreadMessageW(main_tid, WM_NULL, 0, 0);
        }
        if (off == 2 && !told_off) {
            told_off = 1;
            oa_disconnect(session);
            if (launcher)
                launcher = oan_frame_write(to_launcher, OAN_F_DISABLED, off_why, strlen(off_why)) == 0;
        }
        if (home != NULL) {
            wait = 1000;
            nudge();
        }
        {
            static ULONGLONG last;
            ULONGLONG now = GetTickCount64();
            if (launcher && now - last >= 1000u) {
                last = now;
                launcher = send_status() == 0; /* the launcher may be gone: the client goes on */
            }
        }
    }
    if (session != NULL) {
        oa *k = session;
        oa_disconnect(k);
        if (launcher)
            (void)send_status();
        oa_free(k);
    }
    SecureZeroMemory(&wire, sizeof wire);
    SetEvent(done_event);
    return 0;
}

static VOID(WINAPI *exit_orig)(LONG status);

static VOID WINAPI on_exit_process(LONG status)
{
    static volatile LONG once;
    if (InterlockedExchange(&once, 1) == 0 && running) {
        oan_log("adapter: the client ends (code 0x%lX)", (unsigned long)status);
        if (oan_client_glue.on_shutdown != NULL) {
            oan_guard g __attribute__((cleanup(oan_guard_end)));
            if (oan_guard_begin_always(&g) && oan_guard_mark(&g) == 0)
                oan_client_glue.on_shutdown();
        }
        InterlockedExchange(&off, 3); /* hooks behave like the originals from here on */
        SetEvent(quit_event);
        if (WaitForSingleObject(done_event, END_MS) != WAIT_OBJECT_0)
            oan_log("adapter: the logoff took too long");
    }
    exit_orig(status);
}

/* ---- start --------------------------------------------------------------- */

static int same_dir_library(void)
{
    wchar_t mine[1100], lib[1100], *a, *b;
    HMODULE m = GetModuleHandleW(L"openfsd_adapter.dll");
    DWORD n = GetModuleFileNameW(self, mine, 1100), k = m != NULL ? GetModuleFileNameW(m, lib, 1100) : 0;
    if (n == 0 || n >= 1100u || k == 0 || k >= 1100u)
        return -1;
    a = wcsrchr(mine, L'\\');
    b = wcsrchr(lib, L'\\');
    if (a == NULL || b == NULL || a - mine != b - lib || _wcsnicmp(mine, lib, (size_t)(a - mine)) != 0)
        return -1;
    oan_guard_add_module(m);
    return 0;
}

static int read_settings(HANDLE in)
{
    uint32_t type;
    char *p = NULL;
    size_t n = 0;
    int r = -1;
    if (oan_frame_read(in, &type, &p, &n) == 0) {
        if (type == OAN_F_SETTINGS)
            r = oan_settings_get(slice_make(p, n), &wire);
        SecureZeroMemory(p, n);
        free(p);
    }
    settings.client_dir = wire.client_dir;
    settings.state_dir = wire.state_dir;
    settings.version = wire.version;
    settings.build = wire.build;
    settings.cid = wire.cid;
    settings.real_name = wire.name;
    settings.network = wire.network;
    return r;
}

static int start(char *why, size_t cap)
{
    static char client_name[160];
    char lib_err[300];
    oa_config cfg;
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    FARPROC exit_fn = nt != NULL ? GetProcAddress(nt, "RtlExitUserProcess") : NULL;
    HANDLE th;
    void *fn;
    const oan_client *c = &oan_client_glue;
    if (c->abi != OAN_ABI || oan_product_info.abi != OAN_ABI || c->on_event == NULL) {
        (void)snprintf(why, cap, "the adapter was built for another version of its library");
        return -1;
    }
    if (oan_guard_init(self) != 0 || same_dir_library() != 0 ||
        (quit_event = CreateEventW(NULL, TRUE, FALSE, NULL)) == NULL ||
        (done_event = CreateEventW(NULL, TRUE, FALSE, NULL)) == NULL ||
        (kick_event = CreateEventW(NULL, FALSE, FALSE, NULL)) == NULL) {
        (void)snprintf(why, cap, "the adapter cannot start in the client's process");
        return -1;
    }
    oan_log("adapter: %s %s, %s", oan_product_info.name, wire.version, oa_version());
    if (oan_hooks_resolve(c->targets, c->ntargets, wire.build, why, cap) != 0)
        return -1;
    (void)snprintf(client_name, sizeof client_name, "%s %s", oan_product_info.name, wire.version);
    oa_config_init(&cfg);
    cfg.join_link = wire.join;
    cfg.state_dir = wire.state_dir;
    cfg.client_name = client_name;
    cfg.p2p = wire.p2p;
    cfg.p2p_group = wire.p2p_group[0] ? wire.p2p_group : NULL;
    cfg.hold_s = wire.hold_s;
    cfg.position_ms = oan_product_info.position_ms;
    cfg.wake = on_wake;
    cfg.log = on_library_log;
    session = oa_new(&cfg, lib_err, sizeof lib_err);
    if (session == NULL) {
        (void)snprintf(why, cap, "%s", lib_err);
        return -1;
    }
    if (c->on_loaded != NULL) {
        volatile int r = -1;
        OAN_TRY {
            r = c->on_loaded();
        } OAN_END;
        if (r != 0 || !oan_enabled()) {
            (void)snprintf(why, cap, "%s", oan_enabled() ? "the adapter could not prepare (see adapter.log)" : off_why);
            return -1;
        }
    }
    if (oan_hooks_commit(c->targets, c->ntargets, wire.build, why, cap) != 0)
        return -1;
    memcpy(&fn, &exit_fn, sizeof fn);
    if (fn == NULL || oan_hook_function(fn, (oan_fn)on_exit_process, &exit_orig) != 0) {
        (void)snprintf(why, cap, "the end of the client cannot be watched");
        return -1;
    }
    th = CreateThread(NULL, 0, keeper, NULL, 0, NULL);
    if (th == NULL) {
        (void)snprintf(why, cap, "no thread");
        return -1;
    }
    CloseHandle(th);
    InterlockedExchange(&running, 1);
    return 0;
}

/* The launcher starts a thread here, with the client's main thread still
 * suspended. 0: let the client run. */
__declspec(dllexport) DWORD WINAPI oan_entry(void *param);
__declspec(dllexport) DWORD WINAPI oan_entry(void *param)
{
    oan_start s;
    HANDLE in;
    wchar_t *dir, *path;
    char why[400] = "";
    memcpy(&s, param, sizeof s);
    if (s.magic != OAN_START_MAGIC || s.abi != OAN_ABI)
        return 1;
    in = (HANDLE)(uintptr_t)s.in;
    to_launcher = (HANDLE)(uintptr_t)s.out;
    main_tid = s.main_tid;
    /* not for programs the client starts */
    (void)SetHandleInformation(in, HANDLE_FLAG_INHERIT, 0);
    (void)SetHandleInformation(to_launcher, HANDLE_FLAG_INHERIT, 0);
    if (read_settings(in) != 0) {
        (void)snprintf(why, sizeof why, "the launcher's settings did not arrive");
    } else {
        dir = oan_wide(wire.state_dir);
        path = dir != NULL ? oan_join(dir, L"adapter.log") : NULL;
        if (path != NULL)
            log_file = oan_log_open(path);
        free(path);
        free(dir);
        if (start(why, sizeof why) == 0) {
            CloseHandle(in);
            return oan_frame_write(to_launcher, OAN_F_READY, "", 0) == 0 ? 0 : 1;
        }
    }
    CloseHandle(in);
    oan_log("adapter: not started: %s", why);
    (void)oan_frame_write(to_launcher, OAN_F_FAILED, why, strlen(why));
    return 1;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID reserved);
BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        self = h;
        (void)DisableThreadLibraryCalls(h);
    }
    return TRUE;
}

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
#include "gate.h"
#include "guard.h"
#include "hook.h"
#include "sweatbox_int.h"
#include "ui_int.h"
#include "wire.h"

#include "core/text.h"
#include "text/adapters.h"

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
static char off_why[800];
static volatile LONG why_done;          /* off_why is complete */
static volatile LONG ready;             /* on_start is through, without a fault */
static volatile LONG online;            /* see oan_was_online */
static char gate_why[800];              /* a gate could not be placed */
static DWORD main_tid;
static HANDLE keeper_thread;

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
    if (oan_log_put(line) != 0)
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
int oan_was_online(void) { return online != 0; }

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

/* One frame at a time, from any thread. 0, or -1: the launcher is gone. */
static int tell(uint32_t type, const void *p, size_t n)
{
    static SRWLOCK one = SRWLOCK_INIT;
    int r;
    AcquireSRWLockExclusive(&one);
    r = oan_frame_write(to_launcher, type, p, n);
    ReleaseSRWLockExclusive(&one);
    return r;
}

void oan_kick(void)
{
    if (kick_event != NULL)
        SetEvent(kick_event);
}

void oan_disable(const char *why)
{
    DWORD err = GetLastError();
    /* first, and for every caller: a hook goes on right after this */
    oan_gates_close();
    if (InterlockedCompareExchange(&off, 1, 0) == 0) { /* the first reason counts */
        (void)snprintf(off_why, sizeof off_why, "%s", why);
        oan_log(TE(adapters_log_turned_off), why);
        InterlockedExchange(&why_done, 1);
        oan_ui_off();
        oan_sweatbox_off();
        oan_kick();
        nudge();
    } else if (oan_lib_gone()) { /* it may have died only now: the keeper has something to do */
        oan_kick();
    }
    SetLastError(err);
}

void oan_disable_exception(void) { oan_disable(T(adapters_off_exception)); }

int oan_connect(const oa_login *l)
{
    oa_login in;
    if (session == NULL || !oan_enabled() || oan_lib_gone())
        return -1;
    in = *l;
    in.size = (uint32_t)sizeof in;
    in.cid = wire.cid;
    in.password = wire.password;
    in.real_name = wire.name;
    return oa_connect(session, &in);
}

/* ---- gates --------------------------------------------------------------- */

/* Something that must be closed is open: the client must not run like this,
 * whatever the glue makes of the error. */
static void end_client(uint32_t frame, const char *why)
{
    oan_log(TE(adapters_log_client_ended), why);
    (void)oan_log_flush(500, 0);
    (void)tell(frame, why, strlen(why));
    (void)TerminateProcess(GetCurrentProcess(), 1);
}

static void no_gate(const char *why)
{
    oan_gates_close();
    if (gate_why[0] == '\0')
        (void)snprintf(gate_why, sizeof gate_why, "%s", why);
    if (!running)
        return; /* start() sees gate_why */
    end_client(OAN_F_FAILED, why);
}

/* Once a second, also when the adapter is off: its gates must hold. */
static void look(void)
{
    const char *name;
    char why[600];
    int gate;
    while (oan_hooks_look(&name, &gate)) {
        if (gate) {
            oan_gates_close();
            end_client(OAN_F_REMOVED, name);
        }
        (void)tell(OAN_F_LOST, name, strlen(name)); /* before oan_disable's own words */
        (void)text_snprintf(why, sizeof why, T(adapters_off_part_lost), name);
        oan_disable(why);
    }
}

int oan_hooks_add(const oan_target *t, size_t n)
{
    char why[600];
    size_t i;
    if (oan_hooks_resolve(t, n, settings.build, why, sizeof why) == 0 &&
        oan_hooks_commit(t, n, settings.build, why, sizeof why) == 0)
        return 0;
    oan_log("adapter: %s", why);
    for (i = 0; i < n; i++)
        if (t[i].hook != OAN_HOOK_NONE && t[i].kind != OAN_PASS) {
            no_gate(why);
            break;
        }
    return -1;
}

int oan_hook_pointer(void *cell, oan_fn detour, void *original, int kind, oan_fn refuse)
{
    if ((kind == OAN_PASS ? refuse == NULL : refuse != NULL) &&
        oan_hook_cell(cell, detour, original, kind, refuse, NULL, NULL) == 0)
        return 0;
    oan_log(TE(adapters_log_pointer));
    if (kind != OAN_PASS)
        no_gate(T(adapters_fit_pointer));
    return -1;
}

const char *oan_refusal(void)
{
    static char text[600];
    if (text[0] == '\0') /* start() is the first to call it */
        (void)text_snprintf(text, sizeof text, T(adapters_status_refusal), oan_product_info.name);
    return text;
}

#define PRESS_MS 1500u    /* a refusal this long after a press belongs to it */

static volatile LONG presses, press_at; /* keys and buttons on the home thread, and the last one's tick */
static volatile LONG box_open, ending;
static HANDLE box_thread;               /* its last one */
static DWORD box_tid;

/* Keys that make a program do something; text does not count. */
static int commands(const MSG *m)
{
    return (m->lParam & 0x40000000) == 0 && /* not held down */
           (m->message == WM_SYSKEYDOWN || m->wParam == VK_RETURN || (m->wParam >= VK_F1 && m->wParam <= VK_F24) ||
            GetKeyState(VK_CONTROL) < 0);
}

static LRESULT CALLBACK on_press(int code, WPARAM w, LPARAM l)
{
    const MSG *m = (const MSG *)l;
    if (code == HC_ACTION && w == PM_REMOVE) {
        switch (m->message) {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (!commands(m))
                break;
            /* fall through */
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
        case WM_NCLBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_POINTERDOWN: InterlockedIncrement(&presses);
            /* fall through */
        case WM_LBUTTONUP: /* where a click counts, the button may have been down for long */
        case WM_NCLBUTTONUP:
        case WM_RBUTTONUP:
        case WM_POINTERUP: InterlockedExchange(&press_at, (LONG)GetTickCount()); break;
        default: break;
        }
    }
    return CallNextHookEx(NULL, code, w, l);
}

static DWORD WINAPI refusal_box(void *arg)
{
    char name[200];
    wchar_t *text = oan_wide(oan_refusal()), *title;
    (void)arg;
    (void)text_snprintf(name, sizeof name, T(adapters_title), oan_product_info.name);
    title = oan_wide(name);
    if (text != NULL && title != NULL) /* no owner: that would tie this thread to the client's */
        (void)MessageBoxW(NULL, text, title, MB_OK | MB_ICONWARNING | MB_SETFOREGROUND | MB_TOPMOST);
    free(text);
    free(title);
    InterlockedExchange(&box_open, 0);
    return 0;
}

void oan_refused(void)
{
    static volatile LONG shown, shown_press;
    DWORD err = GetLastError();
    LONG now = presses;
    int first = shown == 0;
    if (!oan_gates_closed()) {
        oan_log(TE(adapters_log_original_early));
    } else if (!ending && (first || (now != shown_press && GetTickCount() - (DWORD)press_at <= PRESS_MS)) &&
        InterlockedExchange(&box_open, 1) == 0) {
        HANDLE t;
        if (box_thread != NULL)
            CloseHandle(box_thread);
        box_thread = t = CreateThread(NULL, 0, refusal_box, NULL, 0, &box_tid);
        InterlockedExchange(&shown_press, now);
        InterlockedExchange(&shown, 1);
        oan_log(TE(adapters_log_refused));
        if (t == NULL)
            InterlockedExchange(&box_open, 0);
    }
    SetLastError(err);
}

/* The process ends: close the box, and wait a moment for its thread. */
static void close_box(void)
{
    int i;
    for (i = 0; i < 50 && box_thread != NULL; i++) {
        (void)PostThreadMessageW(box_tid, WM_QUIT, 0, 0); /* fails until it has a message queue */
        if (WaitForSingleObject(box_thread, 10) == WAIT_OBJECT_0)
            break;
    }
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
        oan_log(TE(adapters_log_queue_full));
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
    if (told || !why_done || off == 3)
        return;
    told = 1;
    if (!ready) {
        oan_log(TE(adapters_log_off_early));
    } else if (oan_client_glue.on_disabled != NULL) {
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
    volatile int got;
    int more = 1;
    InterlockedExchange(&wake_pending, 0);
    if (t0 - ui_last >= 1000u && off != 3) {
        ui_last = t0;
        if (off == 0)
            oan_ui_home();
        oan_sweatbox_home();
    }
    if (off != 0) {
        tell_disabled();
        return;
    }
    if (!started) {
        started = 1;
        oan_log(TE(adapters_log_client_up));
        if (oan_client_glue.on_start != NULL)
            OAN_TRY {
                oan_client_glue.on_start();
            } OAN_END;
        if (oan_enabled()) {
            InterlockedExchange(&ready, 1);
            oan_gates_open();
        }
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
        got = 0;
        OAN_TRY {
            got = oa_next(session, &ev) == 1;
        } OAN_END;
        if (got && oan_enabled()) {
            more = 1;
            in_event = 1;
            if (ev.type == OA_EV_ONLINE || ev.type == OA_EV_OFFLINE)
                InterlockedExchange(&online, ev.type == OA_EV_ONLINE);
            if (ev.type == OA_EV_LANGUAGE) /* the account's: this DLL has texts of its own */
                text_lang_set(text_lang_find(ev.text));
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
        oan_log(TE(adapters_log_no_home), (unsigned)GetLastError());
        SetLastError(err);
        return -1;
    }
    (void)SetWindowsHookExW(WH_GETMESSAGE, on_press, NULL, GetCurrentThreadId()); /* for oan_refused; goes with the thread */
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

/* The library, asked by the keeper: guarded like all else, and never when it is gone. */
enum { L_STATUS, L_DISCONNECT, L_FREE };
static void library(int what, oa_status *st, oa_voice_status *voice)
{
    oan_guard g __attribute__((cleanup(oan_guard_end)));
    g.active = 0;
    if (session == NULL || oan_lib_gone() || !oan_guard_begin_always(&g) || oan_guard_mark(&g) != 0)
        return;
    switch (what) {
    case L_STATUS:
        oa_get_status(session, st);
        oa_get_voice_status(session, voice);
        break;
    case L_DISCONNECT: oa_disconnect(session); break;
    default: oa_free(session); break;
    }
}

static int send_status(void)
{
    oa_status in;
    static oa_voice_status voice; /* large; the keeper is the only one here */
    oan_status st;
    memset(&in, 0, sizeof in);
    in.size = (uint32_t)sizeof in;
    memset(&voice, 0, sizeof voice);
    voice.size = (uint32_t)sizeof voice;
    library(L_STATUS, &in, &voice);
    oan_status_from(&st, &in, session != NULL ? &voice : NULL);
    return tell(OAN_F_STATUS, &st, sizeof st);
}

/* After a fault nothing of the library runs any more, but Windows still has
 * its sound streams, the microphone's among them, until the client ends. On a
 * thread of its own, for the calls may take a moment; and again, for one that
 * was just being opened. */
static DWORD WINAPI close_streams(void *arg)
{
    static volatile LONG faulted;
    void (*stop)(void);
    HRESULT(WINAPI *com)(void *, DWORD) = NULL;
    FARPROC f = GetProcAddress(GetModuleHandleW(L"ole32.dll"), "CoInitializeEx"); /* there when streams are */
    int i;
    memcpy(&stop, &arg, sizeof stop);
    memcpy(&com, &f, sizeof f);
    if (com != NULL)
        (void)com(NULL, 0); /* COINIT_MULTITHREADED, like the library's threads */
    for (i = 0; i < 4; i++) {
        oan_soft s __attribute__((cleanup(oan_soft_end)));
        if (oan_soft_begin_always(&s, &faulted) && oan_guard_mark(&s.g) == 0)
            stop();
        Sleep(250);
    }
    return 0;
}

static void library_streams(void)
{
    FARPROC f;
    void *arg = NULL;
    HANDLE t;
    f = GetProcAddress(GetModuleHandleW(L"openfsd_adapter.dll"), "oa_sound_stop");
    memcpy(&arg, &f, sizeof f);
    t = f != NULL ? CreateThread(NULL, 0, close_streams, arg, 0, NULL) : NULL;
    if (t != NULL)
        CloseHandle(t);
    else
        oan_log(TE(adapters_log_library_sound));
}

static DWORD WINAPI keeper(void *arg)
{
    HANDLE ev[2];
    int launcher = 1, told_off = 0, streams = 0;
    DWORD wait = 25;
    (void)arg;
    ev[0] = quit_event;
    ev[1] = kick_event;
    for (;;) {
        DWORD r = WaitForMultipleObjects(2, ev, FALSE, wait);
        if (r == WAIT_OBJECT_0)
            break;
        if (oan_lib_gone() && !streams) { /* whenever that is: often after the adapter was turned off for something else */
            streams = 1;
            library_streams();
        }
        while (oan_ui_close() && WaitForSingleObject(quit_event, 5) == WAIT_TIMEOUT) {
        }
        if (home == NULL && running) {
            /* fails until the main thread has a message queue */
            if (pump_hook == NULL)
                pump_hook = SetWindowsHookExW(WH_GETMESSAGE, on_pump, NULL, main_tid);
            if (pump_hook != NULL)
                (void)PostThreadMessageW(main_tid, WM_NULL, 0, 0);
        }
        if (why_done && !told_off) {
            told_off = 1;
            library(L_DISCONNECT, NULL, NULL);
            if (launcher)
                launcher = tell(OAN_F_DISABLED, off_why, strlen(off_why)) == 0;
        }
        if (home != NULL) {
            wait = 1000;
            nudge();
        }
        {
            static ULONGLONG last, looked;
            ULONGLONG now = GetTickCount64();
            if (now - looked >= 1000u) {
                looked = now;
                look();
            }
            if (launcher && now - last >= 1000u) {
                last = now;
                launcher = send_status() == 0; /* the launcher may be gone: the client goes on */
            }
        }
    }
    if (why_done && !told_off && launcher) /* a fault just before the end */
        launcher = tell(OAN_F_DISABLED, off_why, strlen(off_why)) == 0;
    if (session != NULL) {
        library(L_DISCONNECT, NULL, NULL);
        if (launcher)
            (void)send_status();
        library(L_FREE, NULL, NULL);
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
        char code[16];
        (void)snprintf(code, sizeof code, "0x%lX", (unsigned long)status);
        oan_log(TE(adapters_log_client_ends), code);
        if (oan_client_glue.on_shutdown != NULL) {
            oan_guard g __attribute__((cleanup(oan_guard_end)));
            if (oan_guard_begin_always(&g) && oan_guard_mark(&g) == 0)
                oan_client_glue.on_shutdown();
        }
        InterlockedExchange(&ending, 1); /* nobody is told anything now */
        oan_gates_close(); /* what the client still saves on its way out must not be the account */
        InterlockedExchange(&off, 3); /* passes behave like the originals from here on */
        oan_sweatbox_end(); /* before the session is */
        SetEvent(quit_event);
        /* Done is not enough: when Windows has to kill a thread of ours that is
         * just starting or ending, it can leave out the last call to every DLL
         * of the client. */
        if (WaitForSingleObject(done_event, END_MS) != WAIT_OBJECT_0)
            oan_log(TE(adapters_log_logoff_slow));
        else if (WaitForSingleObject(keeper_thread, 1000) != WAIT_OBJECT_0)
            oan_log(TE(adapters_log_thread_stays));
        close_box();
        (void)oan_log_flush(500, 1); /* the last thread of ours */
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
    if (oan_lib_watch(m) != 0) /* before its first thread */
        oan_log(TE(adapters_log_library_threads));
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
    text_lang_set(text_lang_find(wire.language));
    settings.client_dir = wire.client_dir;
    settings.state_dir = wire.state_dir;
    settings.version = wire.version;
    settings.build = wire.build;
    settings.cid = wire.cid;
    settings.real_name = wire.name;
    settings.network = wire.network;
    settings.voice_file = wire.voice[0] != '\0' ? wire.voice : NULL;
    return r;
}

static int start(char *why, size_t cap)
{
    static char client_name[160];
    char lib_err[300];
    oa_config cfg;
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    FARPROC exit_fn = nt != NULL ? GetProcAddress(nt, "RtlExitUserProcess") : NULL;
    void *fn;
    const oan_client *c = &oan_client_glue;
    if (c->abi != OAN_ABI || oan_product_info.abi != OAN_ABI || c->on_event == NULL) {
        (void)snprintf(why, cap, "%s", T(adapters_fit_library_version));
        return -1;
    }
    if (oan_guard_init(self) != 0 || same_dir_library() != 0 ||
        (quit_event = CreateEventW(NULL, TRUE, FALSE, NULL)) == NULL ||
        (done_event = CreateEventW(NULL, TRUE, FALSE, NULL)) == NULL ||
        (kick_event = CreateEventW(NULL, FALSE, FALSE, NULL)) == NULL) {
        (void)snprintf(why, cap, "%s", T(adapters_fit_no_start));
        return -1;
    }
    oan_log(TE(adapters_log_start), oan_product_info.name, wire.version, oa_version());
    (void)oan_refusal(); /* written now, while there is one thread */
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
    cfg.language = wire.language;
    cfg.language_chosen = wire.language_chosen;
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
            (void)snprintf(why, cap, "%s", gate_why[0] != '\0' ? gate_why
                                           : oan_enabled()    ? T(adapters_fit_not_prepared)
                                                              : off_why);
            return -1;
        }
    }
    if (gate_why[0] != '\0') { /* also when the glue did not mind */
        (void)snprintf(why, cap, "%s", gate_why);
        return -1;
    }
    if (oan_hooks_commit(c->targets, c->ntargets, wire.build, why, cap) != 0)
        return -1;
    memcpy(&fn, &exit_fn, sizeof fn);
    if (fn == NULL || oan_hook_function(fn, (oan_fn)on_exit_process, &exit_orig) != 0) {
        (void)snprintf(why, cap, "%s", T(adapters_fit_end_unwatched));
        return -1;
    }
    keeper_thread = CreateThread(NULL, 0, keeper, NULL, 0, NULL);
    if (keeper_thread == NULL) {
        (void)snprintf(why, cap, "%s", T(adapters_fit_no_thread));
        return -1;
    }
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
    char why[800] = "";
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
        (void)snprintf(why, sizeof why, "%s", T(adapters_fit_no_settings));
    } else {
        dir = oan_wide(wire.state_dir);
        path = dir != NULL ? oan_join(dir, L"adapter.log") : NULL;
        if (path != NULL)
            log_file = oan_log_open(path);
        (void)oan_log_start(log_file);
        free(path);
        free(dir);
        if (start(why, sizeof why) == 0) {
            CloseHandle(in);
            return oan_frame_write(to_launcher, OAN_F_READY, "", 0) == 0 ? 0 : 1;
        }
    }
    CloseHandle(in);
    oan_log(TE(adapters_log_not_started), why);
    (void)oan_log_flush(500, 0); /* the launcher ends the client now */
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

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox's window: when it is offered, how it is opened, and its thread
 * (sweatbox.h). The window itself is in sweatbox_win.c. */
#include "sweatbox.h"

#include <stdlib.h>
#include <string.h>

#include "client.h"
#include "guard.h"
#include "sweatbox_int.h"
#include "text/adapters.h"

#define ENTRY_ID 0x6FB0u /* a system command (the low four bits are 0) and a menu's id: far from what clients use */
#define END_MS 1500u       /* the client waits this long for the window at its end, then goes on without it */
#define SLOW_MS 400u
#define KINDS 4u
#define WINDOWS 32u
#define ON_WINDOW 3        /* beside OAN_MENU_*: a button of our own */

static const wchar_t prop[] = L"openfsd-adapter-sweatbox"; /* the window procedure below ours */

typedef struct {
    wchar_t cls[128], begins[128];
    int where;
} entry;

static entry entries[KINDS];
static volatile LONG nentries;
static struct { HWND h; int where; } windows[WINDOWS]; /* home thread */
static size_t nwindows;

static wchar_t entry_text[128];          /* home thread: see entry_name */
static int way;                          /* where the entries are: OAN_MENU_* or ON_WINDOW */

static oan_sweatbox_look look_of;        /* home thread, these four */
static HWND button, button_on;
static int hot, down;

static volatile LONG used, offered;
static volatile LONG broken;             /* a fault in the entries: no more of them */

static SRWLOCK calls = SRWLOCK_INIT;     /* shared: a call to the library is under way */
static volatile LONG ended;              /* no more of them */
static SRWLOCK one = SRWLOCK_INIT;       /* the thread */
static HANDLE thread;
static DWORD thread_id;
static HWND volatile window;
static SRWLOCK turn = SRWLOCK_INIT;      /* the two below; never held for long */
static int again;                        /* opened anew while the last window was still going */
static int over;                         /* the thread does nothing more */
static volatile LONG asking;             /* see osw_asking */

/* ---- the session --------------------------------------------------------- */

oa *osw_session(void)
{
    oa *k;
    /* At the end the lock is taken for good: who waited for it then, as the window's timer did while a dialog was
     * open, would wait for ever, and the window would not close. */
    while (!TryAcquireSRWLockShared(&calls)) {
        if (ended)
            return NULL;
        Sleep(0);
    }
    k = ended || oan_lib_gone() ? NULL : oan_session();
    if (k == NULL)
        ReleaseSRWLockShared(&calls);
    return k;
}

void osw_done(void) { ReleaseSRWLockShared(&calls); }

void oan_sweatbox_use(void)
{
    oa *k = osw_session();
    if (k == NULL)
        return;
    oa_sweatbox_enable(k, 1);
    osw_done();
    InterlockedExchange(&used, 1);
}

int oan_sweatbox_offered(void) { return offered != 0 && oan_enabled(); }

static void look(void)
{
    oa_sbx_status st;
    oa *k;
    int is = 0;
    if (used && !broken && !osw_broken() && oan_enabled() && (k = osw_session()) != NULL) {
        memset(&st, 0, sizeof st);
        st.size = (uint32_t)sizeof st;
        oa_sweatbox_status(k, &st);
        osw_done();
        is = st.state >= OA_SBX_OFF || (offered && st.state == OA_SBX_UNKNOWN && oan_was_online()); /* reconnecting */
    }
    InterlockedExchange(&offered, is);
}

const char *oan_sweatbox_news(void)
{
    static int told; /* home thread, both */
    static char news[1000];
    const char *text = T(adapters_sweatbox_offer_entry);
    oa_sbx_status st;
    oa *k;
    if (told || !used || broken || osw_broken() || (k = osw_session()) == NULL)
        return NULL;
    memset(&st, 0, sizeof st);
    st.size = (uint32_t)sizeof st;
    oa_sweatbox_status(k, &st);
    osw_done();
    if (!(st.state == OA_SBX_READY && st.may_operate) && !(st.state >= OA_SBX_OFF && st.may_admin))
        return NULL;
    told = 1;
    if (way == ON_WINDOW)
        (void)text_snprintf(news, sizeof news, T(adapters_sweatbox_offer_news_button), T(adapters_sweatbox_offer_button));
    else if (way == OAN_MENU_BAR)
        (void)text_snprintf(news, sizeof news, T(adapters_sweatbox_offer_news_bar), text);
    else
        (void)text_snprintf(news, sizeof news, T(adapters_sweatbox_offer_news_title_bar), text);
    return news;
}

/* ---- the thread ---------------------------------------------------------- */

void osw_window(HWND h)
{
    HWND was;
    MSG m;
    AcquireSRWLockExclusive(&turn);
    was = window;
    window = h;
    if (h != NULL)
        again = 0;
    ReleaseSRWLockExclusive(&turn);
    if (h == NULL && was != NULL && PeekMessageW(&m, was, OSW_M_SHOW, OSW_M_SHOW, PM_REMOVE)) {
        AcquireSRWLockExclusive(&turn); /* it was wanted after it had been told to close */
        again = 1;
        ReleaseSRWLockExclusive(&turn);
    }
}

static DWORD WINAPI run(void *arg)
{
    int more;
    MSG m;
    do {
        while (PeekMessageW(&m, NULL, WM_QUIT, WM_QUIT, PM_REMOVE)) { /* the last window's */
        }
        osw_run((HINSTANCE)arg);
        AcquireSRWLockExclusive(&turn);
        window = NULL;
        more = again && !ended && oan_enabled();
        again = 0;
        over = !more;
        ReleaseSRWLockExclusive(&turn);
    } while (more);
    return 0;
}

/* The window that is open comes to the front. 0: its thread is at its end. */
static int show_again(void)
{
    int r;
    AcquireSRWLockExclusive(&turn);
    r = !over;
    if (window == NULL || !PostMessageW(window, OSW_M_SHOW, 0, 0))
        again = 1; /* it is just closing, or not open yet */
    ReleaseSRWLockExclusive(&turn);
    return r;
}

void oan_sweatbox_open(void)
{
    DWORD err = GetLastError();
    HMODULE self = NULL;
    AcquireSRWLockExclusive(&one);
    if (thread != NULL && !ended && used && oan_enabled()) {
        (void)AllowSetForegroundWindow(GetCurrentProcessId());
        if (!show_again()) {
            CloseHandle(thread);
            thread = NULL;
        }
    }
    if (thread != NULL || ended || !used || !oan_enabled()) {
        /* it is open, or not now */
    } else if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                  (const wchar_t *)(const void *)entries, &self)) {
        again = over = 0; /* there is no thread but this one */
        thread = CreateThread(NULL, 0, run, self, 0, &thread_id);
        if (thread == NULL)
            oan_log(TE(adapters_sweatbox_log_no_thread), (unsigned)GetLastError());
    }
    ReleaseSRWLockExclusive(&one);
    SetLastError(err);
}

void osw_asking(int by) { InterlockedExchangeAdd(&asking, by); }

typedef struct { HWND of, found; } over_it;

static BOOL CALLBACK find_dialog(HWND h, LPARAM l)
{
    over_it *o = (over_it *)l;
    wchar_t cls[16];
    if (GetWindow(h, GW_OWNER) == o->of && IsWindowVisible(h) && GetClassNameW(h, cls, 16) > 0 && wcscmp(cls, L"#32770") == 0)
        o->found = h;
    return o->found == NULL;
}

/* A step towards the thread's end. Its loops end by a message, but never while it is in a dialog: one of the
 * system's for files that is ended so can crash the client. A dialog is cancelled, as its user would do it, and
 * one over another first. If that does not help, the thread is left to Windows. */
static void leave(void)
{
    over_it o;
    int deep;
    if (asking == 0) {
        (void)PostThreadMessageW(thread_id, WM_QUIT, 0, 0); /* fails until it has a message queue */
        return;
    }
    o.of = window;
    o.found = NULL;
    for (deep = 0; o.of != NULL && deep < 8; deep++) {
        o.found = NULL;
        (void)EnumThreadWindows(thread_id, find_dialog, (LPARAM)&o);
        if (o.found == NULL)
            break;
        o.of = o.found;
    }
    if (deep > 0) /* one that has a "no" has no "cancel" */
        (void)PostMessageW(o.of, WM_COMMAND, GetDlgItem(o.of, IDNO) != NULL && GetDlgItem(o.of, IDCANCEL) == NULL ? IDNO : IDCANCEL, 0);
}

void oan_sweatbox_off(void)
{
    DWORD err = GetLastError();
    InterlockedExchange(&offered, 0);
    if (window != NULL)
        leave();
    SetLastError(err);
}

void oan_sweatbox_end(void)
{
    ULONGLONG t0 = GetTickCount64(), asked = 0, now;
    int said = 0;
    InterlockedExchange(&ended, 1);
    while (!TryAcquireSRWLockExclusive(&calls)) { /* a call under way takes no time; after a fault in one it is never free */
        if (oan_lib_gone()) /* a thread that was in it then does not come back here, and nothing calls it any more */
            break;
        if (GetTickCount64() - t0 > END_MS / 3u) {
            oan_log(TE(adapters_sweatbox_log_call_stuck));
            break;
        }
        Sleep(1);
    }
    AcquireSRWLockExclusive(&one);
    while (thread != NULL && thread_id != GetCurrentThreadId()) {
        now = GetTickCount64();
        if (now - asked >= 50u) {
            asked = now;
            leave();
        }
        if (WaitForSingleObject(thread, 10) == WAIT_OBJECT_0) {
            if (said)
                oan_log(TE(adapters_sweatbox_log_took), (unsigned)(GetTickCount64() - t0));
            break;
        }
        now = GetTickCount64() - t0;
        if (now > END_MS) { /* Windows ends the thread, and it uses nothing of ours until then: see osw_session */
            oan_log("%s", asking != 0 ? TE(adapters_sweatbox_log_stuck_in_dialog) : TE(adapters_sweatbox_log_stuck));
            break;
        }
        if (now > SLOW_MS && !said) {
            said = 1;
            oan_log("%s", asking != 0 ? TE(adapters_sweatbox_log_slow_in_dialog) : TE(adapters_sweatbox_log_slow));
        }
    }
    ReleaseSRWLockExclusive(&one);
}

/* ---- the entries --------------------------------------------------------- */

/* The entry's words, the same ones as long as the client runs: by them put_entry knows it again. */
static const wchar_t *entry_name(void)
{
    if (entry_text[0] == L'\0')
        (void)MultiByteToWideChar(CP_UTF8, 0, T(adapters_sweatbox_offer_entry), -1, entry_text, 128);
    return entry_text;
}

/* A window that the client's one owns: Windows keeps it above that one, and hides and ends it with it. */
static void place_button(void)
{
    RECT r;
    POINT at;
    if (button == NULL || IsIconic(button_on) || !GetClientRect(button_on, &r))
        return;
    at.x = r.right - look_of.right - look_of.width;
    at.y = look_of.top + (at.x < look_of.taken ? look_of.height : 0);
    (void)ClientToScreen(button_on, &at);
    (void)SetWindowPos(button, NULL, at.x, at.y, look_of.width, look_of.height, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER);
}

static void line(HDC dc, int x, int y, int w, int h, COLORREF c)
{
    RECT r;
    r.left = x;
    r.top = y;
    r.right = x + w;
    r.bottom = y + h;
    (void)SetBkColor(dc, c);
    (void)ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &r, NULL, 0, NULL);
}

static void draw_button(HWND h)
{
    PAINTSTRUCT p;
    RECT r;
    HDC dc = BeginPaint(h, &p);
    HFONT f = CreateFontW(-look_of.height / 2, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, VARIABLE_PITCH | FF_SWISS, L"Arial");
    HGDIOBJ was;
    wchar_t *text = oan_wide(T(adapters_sweatbox_offer_button));
    if (dc != NULL && GetClientRect(h, &r)) {
        line(dc, 0, 0, r.right, r.bottom, hot ? look_of.over : look_of.face);
        line(dc, 0, 0, r.right, 1, down ? look_of.dark : look_of.light);
        line(dc, 0, 0, 1, r.bottom, down ? look_of.dark : look_of.light);
        line(dc, 0, r.bottom - 1, r.right, 1, down ? look_of.light : look_of.dark);
        line(dc, r.right - 1, 0, 1, r.bottom, down ? look_of.light : look_of.dark);
        was = f != NULL ? SelectObject(dc, f) : NULL;
        (void)SetBkMode(dc, TRANSPARENT);
        (void)SetTextColor(dc, look_of.text);
        if (text != NULL)
            (void)DrawTextW(dc, text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        if (was != NULL)
            (void)SelectObject(dc, was);
    }
    free(text);
    if (f != NULL)
        (void)DeleteObject(f);
    (void)EndPaint(h, &p);
}

static LRESULT CALLBACK button_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    TRACKMOUSEEVENT t;
    int was;
    switch (m) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE; /* the client keeps the keyboard */
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        draw_button(h);
        return 0;
    case WM_MOUSEMOVE:
        if (!hot) {
            hot = 1;
            t.cbSize = sizeof t;
            t.dwFlags = TME_LEAVE;
            t.hwndTrack = h;
            t.dwHoverTime = 0;
            (void)TrackMouseEvent(&t);
            (void)InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        down = 1;
        (void)InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_MOUSELEAVE:
        hot = down = 0;
        (void)InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_LBUTTONUP:
        was = down;
        down = 0;
        (void)InvalidateRect(h, NULL, FALSE);
        if (was)
            oan_sweatbox_open();
        return 0;
    case WM_NCDESTROY:
        button = button_on = NULL;
        break;
    default:
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

static LRESULT CALLBACK entry_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    HANDLE p = GetPropW(h, prop);
    WNDPROC old;
    memcpy(&old, &p, sizeof old);
    if (old == NULL)
        return DefWindowProcW(h, m, w, l);
    if ((m == WM_SYSCOMMAND && (w & 0xFFF0u) == ENTRY_ID) || (m == WM_COMMAND && w == ENTRY_ID && l == 0)) {
        oan_sweatbox_open();
        return 0;
    }
    if (m == WM_NCDESTROY)
        (void)RemovePropW(h, prop);
    if (m == WM_WINDOWPOSCHANGED && h == button_on) {
        LRESULT r = IsWindowUnicode(h) ? CallWindowProcW(old, h, m, w, l) : CallWindowProcA(old, h, m, w, l);
        place_button();
        return r;
    }
    return IsWindowUnicode(h) ? CallWindowProcW(old, h, m, w, l) : CallWindowProcA(old, h, m, w, l);
}

static int listen(HWND h)
{
    int wide = IsWindowUnicode(h);
    LONG_PTR was = wide ? GetWindowLongPtrW(h, GWLP_WNDPROC) : GetWindowLongPtrA(h, GWLP_WNDPROC), p;
    WNDPROC to = entry_proc;
    HANDLE keep;
    if (GetPropW(h, prop) != NULL)
        return 0;
    memcpy(&keep, &was, sizeof keep);
    memcpy(&p, &to, sizeof p);
    if (was == 0 || !SetPropW(h, prop, keep)) /* the property first: a message may come between the two */
        return -1;
    if (wide)
        (void)SetWindowLongPtrW(h, GWLP_WNDPROC, p);
    else
        (void)SetWindowLongPtrA(h, GWLP_WNDPROC, p);
    return 0;
}

/* Before the line above "Close", which stays the last one; or at the end. */
static UINT place_in(HMENU m, int where)
{
    int i, n = GetMenuItemCount(m);
    for (i = 0; where == OAN_MENU_SYSTEM && i < n; i++)
        if (GetMenuItemID(m, i) == SC_CLOSE)
            return (UINT)(i > 0 && (GetMenuState(m, (UINT)i - 1u, MF_BYPOSITION) & MF_SEPARATOR) != 0 ? i - 1 : i);
    return (UINT)-1;
}

/* The entry is in this window's menu, or not. */
static void put_entry(HWND h, int where, int want)
{
    HMENU m = where == OAN_MENU_BAR ? GetMenu(h) : GetSystemMenu(h, FALSE);
    int have = m != NULL && GetMenuState(m, ENTRY_ID, MF_BYCOMMAND) != (UINT)-1;
    wchar_t text[128];
    if (m == NULL || have == want)
        return;
    if (have && (GetMenuStringW(m, ENTRY_ID, text, 128, MF_BYCOMMAND) == 0 || wcscmp(text, entry_name()) != 0))
        return; /* the client's own, with the same number */
    if (have) {
        (void)DeleteMenu(m, ENTRY_ID, MF_BYCOMMAND);
    } else if (listen(h) == 0) {
        MENUITEMINFOW i;
        memset(&i, 0, sizeof i);
        i.cbSize = sizeof i;
        i.fMask = MIIM_ID | MIIM_STRING;
        i.wID = ENTRY_ID;
        i.dwTypeData = (wchar_t *)(uintptr_t)entry_name();
        (void)InsertMenuItemW(m, place_in(m, where), TRUE, &i);
    }
    if (where == OAN_MENU_BAR)
        (void)DrawMenuBar(h);
}

static void put_button(HWND h, int want)
{
    static ATOM cls;
    HMODULE self = NULL;
    if (!want && h == button_on)
        (void)DestroyWindow(button);
    if (!want || button != NULL || IsIconic(h) ||
        !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (const wchar_t *)(const void *)entries, &self))
        return;
    if (cls == 0) {
        WNDCLASSEXW c;
        memset(&c, 0, sizeof c);
        c.cbSize = sizeof c;
        c.lpfnWndProc = button_proc;
        c.hInstance = self;
        c.hCursor = LoadCursorW(NULL, (const wchar_t *)IDC_ARROW);
        c.lpszClassName = L"openfsd-sweatbox-button";
        cls = RegisterClassExW(&c);
    }
    if (cls == 0 || listen(h) != 0)
        return;
    hot = down = 0;
    button = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"openfsd-sweatbox-button", entry_name(), WS_POPUP, 0, 0, 0, 0, h,
                             NULL, self, NULL);
    if (button == NULL)
        return;
    button_on = h;
    place_button();
    (void)ShowWindow(button, SW_SHOWNOACTIVATE);
}

static BOOL CALLBACK each_window(HWND h, LPARAM l)
{
    wchar_t cls[128], text[256];
    LONG i;
    if (GetPropW(h, prop) == NULL && !IsWindowVisible(h))
        return TRUE;
    if (GetClassNameW(h, cls, 128) == 0)
        return TRUE;
    text[0] = L'\0';
    (void)InternalGetWindowText(h, text, 256);
    for (i = 0; i < nentries; i++)
        if (_wcsicmp(cls, entries[i].cls) == 0 && wcsncmp(text, entries[i].begins, wcslen(entries[i].begins)) == 0) {
            if (entries[i].where == ON_WINDOW)
                put_button(h, l != 0);
            else
                put_entry(h, entries[i].where, l != 0);
            break;
        }
    return TRUE;
}

void oan_sweatbox_home(void)
{
    static int had; /* some window may have the entry */
    oan_soft s __attribute__((cleanup(oan_soft_end)));
    size_t i;
    volatile int want; /* used after the guard's mark */
    s.g.active = 0; /* before any return */
    if (!used)
        return;
    if (!oan_enabled() && window != NULL) /* it was in a dialog that was still opening */
        leave();
    look();
    want = oan_sweatbox_offered();
    if (!want && !had)
        return;
    had = want;
    if (oan_soft_begin_always(&s, &broken) && oan_guard_mark(&s.g) == 0) {
        if (nentries > 0)
            (void)EnumThreadWindows(GetCurrentThreadId(), each_window, want);
        for (i = 0; i < nwindows; i++) {
            if (IsWindow(windows[i].h))
                put_entry(windows[i].h, windows[i].where, want);
            else
                windows[i--] = windows[--nwindows];
        }
    }
}

int oan_sweatbox_entry(const char *cls, const char *begins, int where)
{
    wchar_t *c = cls != NULL ? oan_wide(cls) : NULL, *b = oan_wide(begins != NULL ? begins : "");
    int r = -1;
    way = where;
    if (c != NULL && b != NULL && wcslen(c) < 128u && wcslen(b) < 128u) {
        AcquireSRWLockExclusive(&one);
        if (nentries < (LONG)KINDS) {
            entry *e = &entries[nentries];
            (void)wcscpy_s(e->cls, 128, c);
            (void)wcscpy_s(e->begins, 128, b);
            e->where = where;
            InterlockedIncrement(&nentries);
            r = 0;
        }
        ReleaseSRWLockExclusive(&one);
    }
    free(c);
    free(b);
    return r;
}

int oan_sweatbox_button(const char *cls, const char *begins, const oan_sweatbox_look *look)
{
    look_of = *look;
    return oan_sweatbox_entry(cls, begins, ON_WINDOW);
}

int oan_sweatbox_entry_in(HWND h, int where)
{
    size_t i;
    way = where;
    for (i = 0; i < nwindows; i++)
        if (windows[i].h == h)
            return 0;
    for (i = 0; nwindows == WINDOWS && i < nwindows; i++)
        if (!IsWindow(windows[i].h))
            windows[i] = windows[--nwindows];
    if (nwindows == WINDOWS)
        return -1;
    windows[nwindows].h = h;
    windows[nwindows++].where = where;
    return 0;
}

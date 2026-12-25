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

#define ENTRY_ID 0x6FB0u /* a system command (the low four bits are 0) and a menu's id: far from what clients use */
#define END_MS 1500u
#define KINDS 4u
#define WINDOWS 32u

static const wchar_t entry_text[] = L"openfsd sweatbox...";
static const wchar_t prop[] = L"openfsd-adapter-sweatbox"; /* the window procedure below ours */

typedef struct {
    wchar_t cls[128], begins[128];
    int where;
} entry;

static entry entries[KINDS];
static volatile LONG nentries;
static struct { HWND h; int where; } windows[WINDOWS]; /* home thread */
static size_t nwindows;

static int in_bar;                       /* the entries are in menu bars */

static volatile LONG used, offered;
static volatile LONG broken;             /* a fault in the entries: no more of them */

static SRWLOCK calls = SRWLOCK_INIT;     /* shared: a call to the library is under way */
static volatile LONG ended;              /* no more of them */
static SRWLOCK one = SRWLOCK_INIT;       /* the thread */
static HANDLE thread;
static DWORD thread_id;
static HWND volatile window;

/* ---- the session --------------------------------------------------------- */

oa *osw_session(void)
{
    oa *k;
    AcquireSRWLockShared(&calls);
    k = ended ? NULL : oan_session();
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
    if (used && oan_enabled() && (k = osw_session()) != NULL) {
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
    static int told; /* home thread */
    oa_sbx_status st;
    oa *k;
    if (told || !used || broken || (k = osw_session()) == NULL)
        return NULL;
    memset(&st, 0, sizeof st);
    st.size = (uint32_t)sizeof st;
    oa_sweatbox_status(k, &st);
    osw_done();
    if (!(st.state == OA_SBX_READY && st.may_operate) && !(st.state >= OA_SBX_OFF && st.may_admin))
        return NULL;
    told = 1;
    return in_bar ? "This network has a sweatbox: training aircraft that you control. Open it with \"openfsd sweatbox...\" in "
                    "the menu bar."
                  : "This network has a sweatbox: training aircraft that you control. To open it, right-click the title bar of "
                    "the main window (or press Alt+Space) and choose \"openfsd sweatbox...\".";
}

/* ---- the thread ---------------------------------------------------------- */

void osw_window(HWND h)
{
    window = h;
}

static DWORD WINAPI run(void *arg)
{
    osw_run((HINSTANCE)arg);
    window = NULL;
    return 0;
}

void oan_sweatbox_open(void)
{
    DWORD err = GetLastError();
    HMODULE self = NULL;
    AcquireSRWLockExclusive(&one);
    if (thread != NULL && WaitForSingleObject(thread, 0) == WAIT_OBJECT_0) { /* closed */
        CloseHandle(thread);
        thread = NULL;
    }
    if (ended || !used || !oan_enabled()) {
        /* not now */
    } else if (thread != NULL) {
        HWND h = window;
        if (h != NULL) {
            (void)AllowSetForegroundWindow(GetCurrentProcessId());
            (void)PostMessageW(h, OSW_M_SHOW, 0, 0);
        }
    } else if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                  (const wchar_t *)(const void *)entries, &self)) {
        thread = CreateThread(NULL, 0, run, self, 0, &thread_id);
        if (thread == NULL)
            oan_log("sweatbox: no thread for the window (error %lu)", GetLastError());
    }
    ReleaseSRWLockExclusive(&one);
    SetLastError(err);
}

/* A message for the thread ends every loop it is in, those of dialogs too. */
void oan_sweatbox_off(void)
{
    DWORD err = GetLastError();
    InterlockedExchange(&offered, 0);
    if (window != NULL)
        (void)PostThreadMessageW(thread_id, WM_QUIT, 0, 0);
    SetLastError(err);
}

void oan_sweatbox_end(void)
{
    ULONGLONG t0 = GetTickCount64();
    InterlockedExchange(&ended, 1);
    while (!TryAcquireSRWLockExclusive(&calls)) { /* a call under way takes no time; after a fault in one it is never free */
        if (GetTickCount64() - t0 > END_MS / 3u) {
            oan_log("sweatbox: a call to the library does not end");
            break;
        }
        Sleep(1);
    }
    AcquireSRWLockExclusive(&one);
    while (thread != NULL && thread_id != GetCurrentThreadId()) {
        (void)PostThreadMessageW(thread_id, WM_QUIT, 0, 0); /* fails until it has a message queue */
        if (WaitForSingleObject(thread, 10) == WAIT_OBJECT_0)
            break;
        if (GetTickCount64() - t0 > END_MS) {
            oan_log("sweatbox: its window does not close");
            break;
        }
    }
    ReleaseSRWLockExclusive(&one);
}

/* ---- the entries --------------------------------------------------------- */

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
    wchar_t text[40];
    if (m == NULL || have == want)
        return;
    if (have && (GetMenuStringW(m, ENTRY_ID, text, 40, MF_BYCOMMAND) == 0 || wcscmp(text, entry_text) != 0))
        return; /* the client's own, with the same number */
    if (have) {
        (void)DeleteMenu(m, ENTRY_ID, MF_BYCOMMAND);
    } else if (listen(h) == 0) {
        MENUITEMINFOW i;
        memset(&i, 0, sizeof i);
        i.cbSize = sizeof i;
        i.fMask = MIIM_ID | MIIM_STRING;
        i.wID = ENTRY_ID;
        i.dwTypeData = (wchar_t *)(uintptr_t)entry_text;
        (void)InsertMenuItemW(m, place_in(m, where), TRUE, &i);
    }
    if (where == OAN_MENU_BAR)
        (void)DrawMenuBar(h);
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
    int want;
    s.g.active = 0; /* before any return */
    if (!used)
        return;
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
    in_bar = where == OAN_MENU_BAR;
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

int oan_sweatbox_entry_in(HWND h, int where)
{
    size_t i;
    in_bar = where == OAN_MENU_BAR;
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

// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: a user at the sweatbox's window (drive.h). It presses by message what a user presses, reads
// what the controls show, and takes pictures. With the stand-in library ("sweatbox...") every part of the
// window is used; with the real one and a server ("sweatbox-server") a session is run from end to end.
#include "drive.h"

#include <commctrl.h>
#include <dbghelp.h>
#include <tlhelp32.h>

#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "sweatbox_view.h" // the numbers of the parts
#include "text/adapters.h" // the words, English ones

typedef std::string str;

static drive *D;
static DWORD worst_gap; // of the client's own thread, in ms

// ---- looking ---------------------------------------------------------------

static str utf8(const wchar_t *w)
{
    char t[8192] = "";
    WideCharToMultiByte(CP_UTF8, 0, w, -1, t, sizeof t, NULL, NULL);
    return t;
}

static void say(const char *what, bool ok, const str &detail = "")
{
    str d = detail;
    for (char &c : d)
        if (c == '\r' || c == '\n')
            c = '/';
    fprintf(D->out, "sbx.%s=%d%s%s%s\n", what, ok, ok ? "" : " (", ok ? "" : d.c_str(), ok ? "" : ")");
    fflush(D->out);
}

// Until it is so. The client's own thread is watched meanwhile.
template <class F> static bool until(F f, DWORD ms = 5000)
{
    DWORD t0 = GetTickCount(), moved = t0;
    int seen = *D->ticks;
    for (;;) {
        if (f())
            return true;
        DWORD now = GetTickCount();
        if (*D->ticks != seen) {
            seen = *D->ticks;
            moved = now;
        } else if (now - moved > worst_gap) {
            worst_gap = now - moved;
        }
        if (now - t0 > ms)
            return false;
        Sleep(20);
    }
}

// Not GetCurrentProcessId: the sample adapter hooks that one (native/glue.c), and it answers with another number.
static DWORD own_pid(void) { return GetProcessId(GetCurrentProcess()); }

struct finder {
    const wchar_t *cls;
    HWND owner, found;
};
static BOOL CALLBACK find_one(HWND h, LPARAM l)
{
    finder *f = (finder *)l;
    wchar_t cls[64] = L"";
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    GetClassNameW(h, cls, 64);
    if (pid == own_pid() && wcscmp(cls, f->cls) == 0 && IsWindowVisible(h) &&
        (f->owner == NULL || GetWindow(h, GW_OWNER) == f->owner))
        f->found = h;
    return f->found == NULL;
}
static HWND top(const wchar_t *cls, HWND owner = NULL)
{
    finder f = {cls, owner, NULL};
    EnumWindows(find_one, (LPARAM)&f);
    return f.found;
}

// The window by its title: its class is another one in every kind of client, and a question has the title too.
static BOOL CALLBACK find_window(HWND h, LPARAM l)
{
    wchar_t cls[64] = L"", title[64] = L"";
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != own_pid() || !IsWindowVisible(h) || GetWindow(h, GW_OWNER) != NULL)
        return TRUE;
    GetClassNameW(h, cls, 64);
    InternalGetWindowText(h, title, 64);
    if (wcscmp(title, L"" TE(adapters_sweatbox_title)) != 0 || wcscmp(cls, L"#32770") == 0)
        return TRUE;
    *(HWND *)l = h;
    return FALSE;
}
static HWND win(void)
{
    HWND h = NULL;
    EnumWindows(find_window, (LPARAM)&h);
    return h;
}
static HWND part(int i) { return GetDlgItem(win(), OSW_ID + i); }
static str text(HWND h)
{
    static wchar_t w[70000];
    w[0] = L'\0';
    SendMessageW(h, WM_GETTEXT, 70000, (LPARAM)w);
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    str s((size_t)(n > 0 ? n : 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, NULL, NULL);
    s.resize(strlen(s.c_str()));
    return s;
}
static str text(int p) { return text(part(p)); }
static bool has(const str &s, const str &t) { return s.find(t) != str::npos; }
// A text with its value.
static str filled(const char *text, const char *value)
{
    char b[600];
    snprintf(b, sizeof b, text, value);
    return b;
}
static bool on(int p) { return IsWindowEnabled(part(p)) != 0; }
static bool shown(int p) { return (GetWindowLongW(part(p), GWL_STYLE) & WS_VISIBLE) != 0; }

static LRESULT list(UINT m, WPARAM w = 0, LPARAM l = 0) { return SendMessageW(part(OSW_LIST), m, w, l); }
static int rows(void) { return (int)list(LVM_GETITEMCOUNT); }
static str cell(int row, int col)
{
    wchar_t w[200] = L"";
    LVITEMW i = {};
    i.iSubItem = col;
    i.pszText = w;
    i.cchTextMax = 200;
    list(LVM_GETITEMTEXTW, (WPARAM)row, (LPARAM)&i);
    return utf8(w);
}
static int row_of(const char *cs)
{
    for (int i = 0; i < rows(); i++)
        if (cell(i, OSW_C_CALLSIGN) == cs)
            return i;
    return -1;
}
static int selected(void) { return (int)list(LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED); }

static str combo(int p, int i)
{
    wchar_t w[300] = L"";
    if (i >= 0 && SendMessageW(part(p), CB_GETLBTEXTLEN, (WPARAM)i, 0) < 300)
        SendMessageW(part(p), CB_GETLBTEXT, (WPARAM)i, (LPARAM)w);
    return utf8(w);
}
static str chosen(int p) { return combo(p, (int)SendMessageW(part(p), CB_GETCURSEL, 0, 0)); }
static int entries(int p) { return (int)SendMessageW(part(p), CB_GETCOUNT, 0, 0); }

// ---- doing -----------------------------------------------------------------

static bool press(int p, DWORD ms = 4000)
{
    if (!until([&] { return part(p) != NULL && on(p) && shown(p); }, ms))
        return false;
    PostMessageW(win(), WM_COMMAND, MAKEWPARAM(OSW_ID + p, BN_CLICKED), (LPARAM)part(p));
    return true;
}
static bool action(const char *label)
{
    int at = -1;
    until([&] {
        for (int i = 0; i < OSW_ACTIONS && at < 0; i++)
            if (shown(OSW_ACTION + i) && on(OSW_ACTION + i) && has(text(OSW_ACTION + i), label))
                at = OSW_ACTION + i;
        return at >= 0;
    }, 3000);
    return at >= 0 && press(at);
}
static void select(int row)
{
    LVITEMW v = {};
    v.stateMask = v.state = LVIS_SELECTED | LVIS_FOCUSED;
    list(LVM_SETITEMSTATE, (WPARAM)row, (LPARAM)&v);
}
static void key(WPARAM vk) { PostMessageW(part(OSW_LINE), WM_KEYDOWN, vk, 1); }
static void type(const char *s)
{
    for (; *s != '\0'; s++)
        PostMessageW(part(OSW_LINE), WM_CHAR, (WPARAM)(unsigned char)*s, 1);
}
static bool command(const char *s, const char *answer = NULL, DWORD ms = 5000)
{
    size_t before = text(OSW_LOG).size();
    if (!until([] { return on(OSW_LINE); }))
        return false;
    SendMessageA(part(OSW_LINE), WM_SETTEXT, 0, (LPARAM) "");
    type(s);
    if (!until([&] { return text(OSW_LINE) == s; }, 2000))
        return false;
    key(VK_RETURN);
    return until([&] {
        str t = text(OSW_LOG);
        size_t from = before < t.size() ? before : 0;
        return text(OSW_LINE).empty() && t.find(answer != NULL ? answer : s, from) != str::npos;
    }, ms);
}
static int resources(DWORD kind)
{
    if (D->settle != NULL)
        D->settle();
    return (int)GetGuiResources(GetCurrentProcess(), kind);
}
static void open_from(UINT message)
{
    if (D->open != NULL)
        D->open();
    else
        PostMessageW(D->main, message, 0x6FB0, 0);
}
static bool open_window(void)
{
    open_from(WM_SYSCOMMAND);
    return until([] { return win() != NULL && part(OSW_HINT) != NULL && IsWindowVisible(win()); });
}
static bool close_window(void)
{
    PostMessageW(win(), WM_CLOSE, 0, 0);
    return until([] { return win() == NULL; });
}

// The entry's place in a menu, or -1.
static int entry(HMENU m)
{
    for (int i = 0; m != NULL && i < GetMenuItemCount(m); i++) {
        wchar_t w[80] = L"";
        GetMenuStringW(m, (UINT)i, w, 80, MF_BYPOSITION);
        if (wcscmp(w, L"" TE(adapters_sweatbox_offer_entry)) == 0)
            return i;
    }
    return -1;
}
static HMENU system_menu(void) { return GetSystemMenu(D->main, FALSE); }
static HMENU bar(void) { return GetMenu(D->main); }
static bool offered_now(void) { return D->entry != NULL ? D->entry() != 0 : entry(system_menu()) >= 0; }
static bool offered_in_bar(void) { return D->entry != NULL ? D->entry() != 0 : entry(bar()) >= 0; }

static void picture(const char *name, HWND h = win())
{
    RECT r = {};
    char path[2 * MAX_PATH];
    BITMAPINFOHEADER b = {};
    BITMAPFILEHEADER f = {};
    void *bits = NULL;
    if (h == NULL || !GetWindowRect(h, &r))
        return;
    b.biSize = sizeof b;
    b.biWidth = r.right - r.left;
    b.biHeight = r.bottom - r.top;
    b.biPlanes = 1;
    b.biBitCount = 32;
    b.biSizeImage = (DWORD)(b.biWidth * b.biHeight * 4);
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bm = CreateDIBSection(dc, (BITMAPINFO *)&b, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ old = SelectObject(dc, bm);
    PrintWindow(h, dc, 2 /* PW_RENDERFULLCONTENT */);
    GdiFlush();
    f.bfType = 0x4d42;
    f.bfOffBits = sizeof f + sizeof b;
    f.bfSize = f.bfOffBits + b.biSizeImage;
    snprintf(path, sizeof path, "%s.%s.bmp", D->pictures, name);
    if (FILE *o = fopen(path, "wb")) {
        fwrite(&f, sizeof f, 1, o);
        fwrite(&b, sizeof b, 1, o);
        fwrite(bits, b.biSizeImage, 1, o);
        fclose(o);
    }
    SelectObject(dc, old);
    DeleteObject(bm);
    DeleteDC(dc);
}

// The first field to write in that is to be seen, as deep as it may be.
static BOOL CALLBACK find_edit(HWND h, LPARAM l)
{
    wchar_t cls[32] = L"";
    GetClassNameW(h, cls, 32);
    if (wcscmp(cls, L"Edit") != 0 || !IsWindowVisible(h))
        return TRUE;
    GetClassNameW(GetParent(h), cls, 32);
    if (wcscmp(cls, L"ComboBox") != 0)
        return TRUE;
    *(HWND *)l = h;
    return FALSE;
}
// A file in the system's dialog.
static bool answer_file(const str &path)
{
    HWND d = NULL, e = NULL;
    if (!until([&] {
            d = top(L"#32770", win());
            if (d != NULL)
                EnumChildWindows(d, find_edit, (LPARAM)&e);
            return e != NULL;
        }, 20000))
        return false;
    Sleep(700); // it fills its field itself first
    for (int i = 0; i < 3 && text(e) != path; i++) {
        // The last letter as a key: a dialog for saving takes no notice of text that nobody has typed.
        SendMessageA(e, WM_SETTEXT, 0, (LPARAM)path.substr(0, path.size() - 1).c_str());
        SendMessageW(e, EM_SETSEL, path.size(), (LPARAM)path.size());
        SendMessageW(e, WM_CHAR, (WPARAM)(unsigned char)path[path.size() - 1], 1);
        Sleep(200);
    }
    PostMessageW(d, WM_COMMAND, IDOK, 0);
    return until([&] { return !IsWindow(d) || !IsWindowVisible(d); }, 10000);
}
// A question, with yes or no; or what is only said, with IDCANCEL: the number of a lone OK.
static bool answer(int id, str *said = NULL, const char *name = NULL)
{
    HWND d = NULL;
    if (!until([&] { return (d = top(L"#32770", win())) != NULL && GetDlgItem(d, id) != NULL; }))
        return false;
    if (said != NULL)
        *said = text(GetDlgItem(d, 0xffff));
    if (name != NULL)
        picture(name, d);
    PostMessageW(d, WM_COMMAND, (WPARAM)id, 0);
    return until([&] { return !IsWindow(d); });
}

static str beside(const char *name)
{
    str p = D->pictures;
    return p.substr(0, p.find_last_of("\\/") + 1) + name;
}
static str write_file(const char *name, const char *begins, size_t n)
{
    str path = beside(name);
    if (FILE *f = fopen(path.c_str(), "wb")) {
        fwrite(begins, 1, strlen(begins), f);
        for (size_t i = strlen(begins); i < n; i++)
            fputc(i % 64 == 63 ? '\n' : 'x', f);
        fclose(f);
    }
    return path;
}

static str read_file(const char *name)
{
    char t[600];
    size_t n = 0;
    if (FILE *f = fopen(beside(name).c_str(), "rb")) {
        n = fread(t, 1, sizeof t, f);
        fclose(f);
    }
    return str(t, n);
}
static bool begins(const str &s, const char *with) { return s.compare(0, strlen(with), with) == 0; }

static bool exists(const str &path) { return GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

static int real_dpi(void)
{
    UINT(WINAPI * get)(HWND);
    FARPROC p = GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    memcpy(&get, &p, sizeof get);
    return get != NULL ? (int)get(win()) : 0;
}
// Of a line in the font that Windows' own messages have; 0: this Windows does not say.
static int line_height(int dpi)
{
    BOOL(WINAPI * get)(UINT, UINT, PVOID, UINT, UINT);
    FARPROC p = GetProcAddress(GetModuleHandleW(L"user32.dll"), "SystemParametersInfoForDpi");
    NONCLIENTMETRICSW m = {};
    TEXTMETRICW t = {};
    m.cbSize = sizeof m;
    memcpy(&get, &p, sizeof get);
    if (get == NULL || dpi == 0 || !get(SPI_GETNONCLIENTMETRICS, sizeof m, &m, 0, (UINT)dpi))
        return 0;
    HDC dc = GetDC(NULL);
    HFONT f = CreateFontIndirectW(&m.lfMessageFont);
    HGDIOBJ before = SelectObject(dc, f);
    GetTextMetricsW(dc, &t);
    SelectObject(dc, before);
    DeleteObject(f);
    ReleaseDC(NULL, dc);
    return t.tmHeight;
}

// Parts overlap, or are outside, or are lower than their text: what the layout promises, on the real window.
static bool tidy(str *why, int dpi)
{
    int line = line_height(dpi);
    std::vector<RECT> r;
    std::vector<int> id;
    RECT c;
    GetClientRect(win(), &c);
    for (int i = 0; i < OSW_PARTS; i++) {
        RECT x, both;
        if (!shown(i))
            continue;
        GetWindowRect(part(i), &x);
        MapWindowPoints(NULL, win(), (POINT *)&x, 2);
        if (x.left < 0 || x.top < 0 || x.right > c.right || x.bottom > c.bottom) {
            *why = "part " + std::to_string(i) + " is outside";
            return false;
        }
        if (x.bottom - x.top < line) {
            *why = "part " + std::to_string(i) + " is " + std::to_string(x.bottom - x.top) + " high, its text " + std::to_string(line);
            return false;
        }
        for (size_t k = 0; k < r.size(); k++)
            if (IntersectRect(&both, &r[k], &x)) {
                *why = "parts " + std::to_string(id[k]) + " and " + std::to_string(i) + " overlap";
                return false;
            }
        r.push_back(x);
        id.push_back(i);
    }
    return true;
}

// ---- where a thread is --------------------------------------------------------

static struct {
    DWORD64 at;
    size_t n;
    char bytes[262144];
} stack_copy;

static BOOL CALLBACK read_copy(HANDLE, DWORD64 at, PVOID to, DWORD n, LPDWORD got)
{
    SIZE_T done = 0;
    if (at >= stack_copy.at && at + n <= stack_copy.at + stack_copy.n) {
        memcpy(to, stack_copy.bytes + (at - stack_copy.at), n);
        done = n;
    } else {
        ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(ULONG_PTR)at, to, n, &done);
    }
    *got = (DWORD)done;
    return done == n;
}

// The thread stands still only while its stack is copied: it may hold a lock that the rest of this needs. The
// names are those that a library exports, so the nearest one before; the library and the number are what counts.
static void where_is(DWORD tid, FILE *to)
{
    static int ready = SymInitialize(GetCurrentProcess(), NULL, TRUE);
    HANDLE t = OpenThread(THREAD_ALL_ACCESS, FALSE, tid);
    CONTEXT c = {};
    MEMORY_BASIC_INFORMATION m = {};
    STACKFRAME64 f = {};
    SIZE_T n = 0;
    if (t == NULL || !ready)
        return;
    c.ContextFlags = CONTEXT_FULL;
    SuspendThread(t);
    BOOL ok = GetThreadContext(t, &c);
#ifdef _WIN64
    DWORD machine = IMAGE_FILE_MACHINE_AMD64;
    f.AddrPC.Offset = c.Rip;
    f.AddrFrame.Offset = c.Rbp;
    f.AddrStack.Offset = c.Rsp;
#else
    DWORD machine = IMAGE_FILE_MACHINE_I386;
    f.AddrPC.Offset = c.Eip;
    f.AddrFrame.Offset = c.Ebp;
    f.AddrStack.Offset = c.Esp;
#endif
    if (ok && VirtualQuery((LPCVOID)(ULONG_PTR)f.AddrStack.Offset, &m, sizeof m) != 0) {
        size_t all = (size_t)((ULONG_PTR)m.BaseAddress + m.RegionSize - (ULONG_PTR)f.AddrStack.Offset);
        ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(ULONG_PTR)f.AddrStack.Offset, stack_copy.bytes,
                          all < sizeof stack_copy.bytes ? all : sizeof stack_copy.bytes, &n);
    }
    ResumeThread(t);
    stack_copy.at = f.AddrStack.Offset;
    stack_copy.n = n;
    f.AddrPC.Mode = f.AddrFrame.Mode = f.AddrStack.Mode = AddrModeFlat;
    SymRefreshModuleList(GetCurrentProcess());
    for (int i = 0; ok && i < 60 && StackWalk64(machine, GetCurrentProcess(), t, &f, &c, read_copy, SymFunctionTableAccess64, SymGetModuleBase64, NULL) &&
                    f.AddrPC.Offset != 0; i++) {
        char room[sizeof(SYMBOL_INFO) + 200] = {}, name[MAX_PATH] = "?", *base = name;
        SYMBOL_INFO *s = (SYMBOL_INFO *)room;
        DWORD64 by = 0, in = SymGetModuleBase64(GetCurrentProcess(), f.AddrPC.Offset);
        s->SizeOfStruct = sizeof *s;
        s->MaxNameLen = 200;
        if (in != 0) {
            GetModuleFileNameA((HMODULE)(ULONG_PTR)in, name, sizeof name);
            base = strrchr(name, '\\') != NULL ? strrchr(name, '\\') + 1 : name;
        }
        BOOL named = SymFromAddr(GetCurrentProcess(), f.AddrPC.Offset, &by, s);
        fprintf(to, "  %s+0x%llx  %s+0x%llx\n", base, (unsigned long long)(f.AddrPC.Offset - in), named ? s->Name : "", (unsigned long long)by);
    }
    fflush(to);
    CloseHandle(t);
}

// Of the others of this process, whose code it may be waiting for.
static void where_all_are(DWORD first, FILE *to)
{
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 e = {};
    e.dwSize = sizeof e;
    fprintf(to, "the window's thread %lu\n", first);
    where_is(first, to);
    for (BOOL more = Thread32First(s, &e); more; more = Thread32Next(s, &e))
        if (e.th32OwnerProcessID == own_pid() && e.th32ThreadID != first && e.th32ThreadID != GetCurrentThreadId()) {
            fprintf(to, "thread %lu%s\n", e.th32ThreadID, e.th32ThreadID == GetWindowThreadProcessId(D->main, NULL) ? ", the client's" : "");
            where_is(e.th32ThreadID, to);
        }
    CloseHandle(s);
}

// The client's own thread has stopped, which is its end, and a second later the window's thread is still there.
static DWORD WINAPI watch(void *arg)
{
    DWORD tid = (DWORD)(ULONG_PTR)arg, moved = GetTickCount();
    HANDLE t = OpenThread(SYNCHRONIZE, FALSE, tid);
    HWND at = win();
    FILE *to = fopen(beside("stuck.txt").c_str(), "w");
    int seen = *D->ticks;
    while (to != NULL && t != NULL && WaitForSingleObject(t, 5) == WAIT_TIMEOUT) {
        if (D->open == NULL) // its timer, which may come at any moment of the end, comes at all of them
            PostMessageW(at, WM_TIMER, 1, 0);
        if (*D->ticks != seen) {
            seen = *D->ticks;
            moved = GetTickCount();
        } else if (GetTickCount() - moved > 1100) {
            where_all_are(tid, to);
            break;
        }
    }
    if (to != NULL)
        fclose(to);
    return 0;
}

// ---- with the stand-in library ----------------------------------------------

static void fake(int state)
{
    void (*f)(int);
    FARPROC p = GetProcAddress(GetModuleHandleW(L"openfsd_adapter.dll"), "fake_sweatbox");
    memcpy(&f, &p, sizeof f);
    if (f != NULL)
        f(state);
}

static void offered(void)
{
    say("no entry without a sweatbox", !until([] { return offered_now() || offered_in_bar(); }, 2500));
    if (D->open == NULL)
        open_from(WM_SYSCOMMAND); // nor does its number do anything
    say("no window without a sweatbox", !until([] { return win() != NULL; }, 700));
    fake(OA_SBX_OFF);
    say("an entry", until(offered_now));
    say("an entry in the menu bar", until(offered_in_bar));
    if (D->entry != NULL)
        return;
    int at = entry(system_menu()), n = GetMenuItemCount(system_menu());
    say("close stays the last entry", at >= 0 && GetMenuItemID(system_menu(), n - 1) == SC_CLOSE);
    Sleep(2200);
    say("one entry only", n == GetMenuItemCount(system_menu()));
}

static void switching(void)
{
    say("it opens", open_window(), "no window");
    say("on a thread of its own", GetWindowThreadProcessId(win(), NULL) != GetWindowThreadProcessId(D->main, NULL));
    say("without an owner", GetWindow(win(), GW_OWNER) == NULL);
    say("it is off", until([] { return has(text(OSW_SWITCH), TE(adapters_sweatbox_state_turn_on)); }), text(OSW_STATUS));
    say("nothing to press while it is off", !on(OSW_NEW) && !on(OSW_LINE) && !on(OSW_AIRPORT_UPLOAD) && on(OSW_SWITCH));
    picture("1-off");
    say("the administrator turns it on", press(OSW_SWITCH) && until([] { return rows() == 3; }), text(OSW_STATUS));
    say("and may turn it off", until([] { return has(text(OSW_SWITCH), TE(adapters_sweatbox_state_turn_off)); }));
    say("the session is chosen", until([] { return has(chosen(OSW_SESSION), "Fake class"); }), chosen(OSW_SESSION));
    say("the files are there", until([] { return has(chosen(OSW_AIRPORT), "EIDW Dublin") && has(chosen(OSW_SCENARIO), "Morning") &&
                                                 has(chosen(OSW_SAVED), "Before lunch"); }), chosen(OSW_AIRPORT));
    say("the conversation is there", until([] { return has(text(OSW_LOG), "BAW456: Dublin Tower, final 28L"); }), text(OSW_LOG));
}

static void aircraft(void)
{
    str why;
    say("sorted by callsign", cell(0, 0) == "BAW456" && cell(1, 0) == "EIN123" && cell(2, 0) == "RYR9", cell(0, 0) + cell(1, 0));
    say("status and instruction", cell(1, OSW_C_STATUS) == "Holding short of 28L" && cell(1, OSW_C_TODO) == "Taxi to 28L via B", cell(1, 2));
    select(row_of("EIN123"));
    say("the one that is chosen", until([] { return has(text(OSW_CHOSEN), "EIN123") && has(text(OSW_LINE_LABEL), "EIN123"); }), text(OSW_CHOSEN));
    say("its actions are buttons", until([] { return shown(OSW_ACTION) && text(OSW_ACTION) == "Take off" && on(OSW_ACTION); }), text(OSW_ACTION));
    say("tidy", tidy(&why, real_dpi()), why);
    picture("2-chosen");
    say("a button gives its command", action("Take off") && until([] { return has(text(OSW_LOG), "> EIN123, cto"); }), text(OSW_LOG));
    say("one with a gap begins the line", action("Heading") && until([] { return text(OSW_LINE) == "fh "; }), text(OSW_LINE));
    select(row_of("RYR9"));
    say("other actions for another one", until([] { return text(OSW_ACTION) == "Taxi..." && !shown(OSW_ACTION + 2); }), text(OSW_ACTION));

    NMLISTVIEW click = {};
    click.hdr.hwndFrom = part(OSW_LIST);
    click.hdr.idFrom = OSW_ID + OSW_LIST;
    click.hdr.code = (UINT)LVN_COLUMNCLICK;
    SendMessageW(win(), WM_NOTIFY, click.hdr.idFrom, (LPARAM)&click);
    say("a click on a heading turns it round", cell(0, 0) == "RYR9" && cell(2, 0) == "BAW456", cell(0, 0));
    say("the same one stays chosen", selected() == row_of("RYR9"), std::to_string(selected()));
    click.iSubItem = OSW_C_STATUS;
    SendMessageW(win(), WM_NOTIFY, click.hdr.idFrom, (LPARAM)&click);
    say("by status, from the stand to the sky", cell(0, 0) == "RYR9", cell(0, 0));
    click.iSubItem = OSW_C_CALLSIGN;
    SendMessageW(win(), WM_NOTIFY, click.hdr.idFrom, (LPARAM)&click);
}

static void crowd(void)
{
    select(row_of("EIN123"));
    say("200 aircraft", command("crowd") && until([] { return rows() == 200; }), std::to_string(rows()));
    say("still the one that was chosen", selected() == row_of("EIN123") && has(text(OSW_CHOSEN), "EIN123"));
    list(LVM_ENSUREVISIBLE, 150, FALSE);
    int at = (int)list(LVM_GETTOPINDEX);
    str first = cell(at, 0);
    select(at + 2);
    str second = cell(at + 2, 0);
    until([] { return has(text(OSW_CHOSEN), "TST"); });
    say("one of them goes", action("Delete") && answer(IDYES) && until([] { return rows() == 199; }), std::to_string(rows()));
    say("the list stays where it was", cell((int)list(LVM_GETTOPINDEX), 0) == first, first + " " + cell((int)list(LVM_GETTOPINDEX), 0));
    say("nothing is chosen in its stead", selected() == -1 && row_of(second.c_str()) == -1, std::to_string(selected()));
    Sleep(1500); // rows change all the time
    say("and it still stays", cell((int)list(LVM_GETTOPINDEX), 0) == first, cell((int)list(LVM_GETTOPINDEX), 0));
    picture("3-crowd");
}

static void writing(void)
{
    auto box = [] { return GetDlgItem(win(), OSW_ID + OSW_PARTS); }; // it may not exist before it is needed
    select(row_of("EIN123"));
    SendMessageA(part(OSW_LINE), WM_SETTEXT, 0, (LPARAM) "");
    type("t");
    say("completions", until([&] { return IsWindowVisible(box()) && SendMessageW(box(), LB_GETCOUNT, 0, 0) == 2; }));
    RECT seen, row;
    GetClientRect(box(), &seen);
    say("all of them can be seen", SendMessageW(box(), LB_GETITEMRECT, 1, (LPARAM)&row) != LB_ERR && row.bottom <= seen.bottom,
        std::to_string(row.bottom) + " of " + std::to_string(seen.bottom));
    picture("4-completion");
    key(VK_TAB);
    say("the tab key takes one", until([] { return text(OSW_LINE) == "taxi "; }), text(OSW_LINE));
    say("then the parameters are said", until([&] { return !IsWindowVisible(box()) && has(text(OSW_HINT), "taxiways"); }), text(OSW_HINT));
    type("b a");
    key(VK_RETURN);
    say("enter sends it to the one that is chosen", until([] { return has(text(OSW_LOG), "> EIN123, taxi b a") && text(OSW_LINE).empty(); }), text(OSW_LINE));
    say("a session command goes to the session", command("p", "> p"));
    say("paused", until([] { return has(text(OSW_PAUSE), TE(adapters_sweatbox_go_on)); }), text(OSW_PAUSE));
    say("go on", press(OSW_PAUSE) && until([] { return has(text(OSW_PAUSE), TE(adapters_sweatbox_pause)); }), text(OSW_PAUSE));
    key(VK_UP);
    say("the last line comes back", until([] { return text(OSW_LINE) == "p"; }), text(OSW_LINE));
    key(VK_UP);
    say("and the one before", until([] { return text(OSW_LINE) == "taxi b a"; }), text(OSW_LINE));
    key(VK_ESCAPE);
    say("escape empties it", until([] { return text(OSW_LINE).empty(); }), text(OSW_LINE));
    say("an error is said", command("nonsense", filled(TE(adapters_sweatbox_error), "nonsense: there is no such command").c_str()), text(OSW_LOG));
}

static void upload(int part_no, const str &path, const char *what)
{
    int before = *D->ticks;
    say((str("the dialog opens: ") + what).c_str(), press(part_no) && answer_file(path));
    say((str("the client goes on under it: ") + what).c_str(), *D->ticks > before + 5, std::to_string(*D->ticks - before));
}

static void files(void)
{
    wchar_t dir[MAX_PATH], dir2[MAX_PATH];
    str why;
    GetCurrentDirectoryW(MAX_PATH, dir);
    upload(OSW_AIRPORT_UPLOAD, write_file("EIDW east.apt", "good\n", 40000), "an airport");
    say("how far it is", until([] { return shown(OSW_FILE_TEXT) && has(text(OSW_FILE_TEXT), "EIDW east"); }), text(OSW_FILE_TEXT));
    say("tidy with a file", tidy(&why, real_dpi()), why);
    picture("5-file");
    say("it is chosen once it is there", until([] { return chosen(OSW_AIRPORT).find("EIDW east") == 0; }), chosen(OSW_AIRPORT));
    upload(OSW_SCENARIO_UPLOAD, write_file("Bad day.air", "bad\n", 3000), "a scenario with problems");
    say("its problems are in the conversation", until([] { return has(text(OSW_LOG), "Line 9: a taxiway needs two points"); }), text(OSW_LOG));
    say("and it is not in the list", entries(OSW_SCENARIO) == 1 && until([] { return has(text(OSW_FILE_TEXT), filled(TE(adapters_sweatbox_file_not_stored), "Bad day")); }), text(OSW_FILE_TEXT));
    say("which does not look like success", !shown(OSW_FILE_BAR) && !shown(OSW_FILE_CANCEL));
    say("and the next one can go at once", on(OSW_SCENARIO_UPLOAD) && on(OSW_AIRPORT_UPLOAD));
    picture("6-problems");
    upload(OSW_SCENARIO_UPLOAD, write_file("Long.scenario.json", "good\n", 900000), "one to give up");
    say("it can be given up", press(OSW_FILE_CANCEL, 1000) && until([] { return has(text(OSW_LOG), "Cancelled"); }), text(OSW_FILE_TEXT));
    upload(OSW_SCENARIO_UPLOAD, write_file("Huge.air", "good\n", 1100000), "one that is too large");
    say("too large is said", answer(IDCANCEL, &why, "6-too-large") && has(why, TE(adapters_sweatbox_file_too_large)), why);
    upload(OSW_SCENARIO_UPLOAD, write_file("Wrong.apt", "good\n", 100), "an airport for a scenario");
    say("the wrong kind is said", answer(IDCANCEL, &why) && has(why, TE(adapters_sweatbox_file_is_airport)), why);
    GetCurrentDirectoryW(MAX_PATH, dir2);
    say("the client's folder is as it was", wcscmp(dir, dir2) == 0, utf8(dir2));

    // the little menu: the first entry fetches the file
    str to = beside("fetched.airport.json");
    DeleteFileA(to.c_str());
    say("the menu of a file", press(OSW_AIRPORT_MORE) && until([] { return top(L"#32768") != NULL; }));
    PostMessageW(win(), WM_KEYDOWN, VK_DOWN, 1);
    PostMessageW(win(), WM_KEYDOWN, VK_RETURN, 1);
    say("a file is saved on this computer", answer_file(to) && until([&] { return exists(to); }), to);
}

static int height(int p)
{
    RECT r = {};
    GetWindowRect(part(p), &r);
    return r.bottom - r.top;
}

static void sizes(void)
{
    static const int dpis[] = {96, 120, 144, 168, 192};
    str why;
    RECT was;
    GetWindowRect(win(), &was);
    int real = real_dpi();
    say("it has the monitor's size, not the client's", real == 0 || real == GetDeviceCaps(GetDC(NULL), LOGPIXELSX), std::to_string(real));
    if (real == 0)
        real = 96;
    for (int dpi : dpis) { // as if it came to a monitor with that scaling, at its smallest
        char name[40];
        RECT r = {20, 20, 20 + 100, 20 + 100};
        SendMessageW(win(), WM_DPICHANGED, MAKEWPARAM(dpi, dpi), (LPARAM)&r);
        Sleep(300);
        snprintf(name, sizeof name, "tidy at %d dpi", dpi);
        say(name, tidy(&why, dpi), why);
        snprintf(name, sizeof name, "level at %d dpi", dpi);
        say(name, height(OSW_SESSION) == height(OSW_NEW) && height(OSW_AIRPORT) == height(OSW_AIRPORT_LOAD) && height(OSW_SAVED) == height(OSW_SAVED_LOAD),
            std::to_string(height(OSW_AIRPORT)) + " and " + std::to_string(height(OSW_AIRPORT_LOAD)));
        snprintf(name, sizeof name, "7-dpi-%d", dpi);
        picture(name);
    }
    SendMessageW(win(), WM_DPICHANGED, MAKEWPARAM(real, real), (LPARAM)&was);
    RECT now;
    GetWindowRect(win(), &now);
    say("and back", EqualRect(&was, &now));
}

static bool topmost(HWND h) { return (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0; }

// What Windows does here with any window: it refuses this to a program that is not in front, which another
// program on the desktop can bring about at any moment. It is not the adapter's fault then.
static bool any_on_top(void)
{
    HWND any = CreateWindowExW(0, L"Static", L"any", WS_POPUP | WS_VISIBLE, 0, 0, 40, 40, NULL, NULL, NULL, NULL);
    SetWindowPos(any, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    bool is = topmost(any);
    DestroyWindow(any);
    return is;
}

static void again(void)
{
    RECT was = {}, now = {};
    say("Windows keeps any window on top", any_on_top());
    SendMessageW(part(OSW_ON_TOP), BM_CLICK, 0, 0);
    if (SendMessageW(part(OSW_ON_TOP), BM_GETCHECK, 0, 0) != BST_CHECKED) { // it does that only in a window that is active
        SendMessageW(part(OSW_ON_TOP), BM_SETCHECK, BST_CHECKED, 0);
        press(OSW_ON_TOP);
    }
    say("it stays on top", until([] { return topmost(win()); }), std::to_string(SendMessageW(part(OSW_ON_TOP), BM_GETCHECK, 0, 0)) + " " +
                                                                      std::to_string(GetWindowLongW(win(), GWL_EXSTYLE)));
    SetWindowPos(win(), NULL, 60, 40, 940, 760, SWP_NOZORDER | SWP_NOACTIVATE);
    GetWindowRect(win(), &was);
    char want[80];
    snprintf(want, sizeof want, "v1 %ld %ld %ld %ld ", was.left, was.top, was.right - was.left, was.bottom - was.top);
    say("its place is kept while it is open", until([&] { return begins(read_file("sweatbox-window.txt"), want); }, 3000),
        read_file("sweatbox-window.txt"));
    say("it closes", close_window());
    open_from(WM_COMMAND);
    say("the menu bar opens it too", until([] { return win() != NULL && part(OSW_HINT) != NULL; }));
    until([&] { return GetWindowRect(win(), &now) && EqualRect(&was, &now); }, 2000);
    say("where it was", EqualRect(&was, &now), std::to_string(now.left) + " " + std::to_string(now.top) + " " + std::to_string(now.right));
    say("on top as before", until([] { return topmost(win()); }) || !any_on_top(), std::to_string(GetWindowLongW(win(), GWL_EXSTYLE)));
    SetWindowPos(win(), HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SendMessageW(win(), WM_ACTIVATE, WA_ACTIVE, 0);
    say("on top again when it is used", topmost(win()) || !any_on_top(), std::to_string(GetWindowLongW(win(), GWL_EXSTYLE)));
    HWND h = win();
    open_window();
    say("a second time it is the same window", win() == h);
    int lost = 0;
    for (int i = 0; i < 20; i++) { // closed, and wanted again before it is quite gone
        PostMessageW(win(), WM_CLOSE, 0, 0);
        Sleep((DWORD)i * 2);
        open_from(WM_COMMAND);
        Sleep(200);
        if (!until([] { return win() != NULL && rows() > 0; })) {
            lost++;
            open_window();
        }
    }
    say("opened while it closes, it is there", lost == 0, std::to_string(lost) + " of 20 were lost");
    until([] { return rows() > 0; });
    int seen = resources(GR_GDIOBJECTS), users = resources(GR_USEROBJECTS);
    for (int i = 0; i < 8; i++) {
        close_window();
        Sleep(150);
        open_window();
        until([] { return rows() > 0; });
    }
    int g = resources(GR_GDIOBJECTS), u = resources(GR_USEROBJECTS);
    say("nothing is left behind", g <= seen + 6 && u <= users + 6, std::to_string(seen) + ">" + std::to_string(g) + " " + std::to_string(users) + ">" + std::to_string(u));
}

static void turned_off(void)
{
    str said;
    say("off is asked first", press(OSW_SWITCH) && answer(IDNO, &said) && has(said, TE(adapters_sweatbox_question_turn_off)), said);
    say("no is no", rows() > 0 && !until([] { return has(text(OSW_SWITCH), TE(adapters_sweatbox_state_turn_on)); }, 800));
    say("yes is yes", press(OSW_SWITCH) && answer(IDYES) && until([] { return has(text(OSW_SWITCH), TE(adapters_sweatbox_state_turn_on)) && rows() == 0; }), text(OSW_STATUS));
    say("the entry stays for the administrator", offered_now());
    fake(OA_SBX_UNSUPPORTED);
    say("another server has none: the entries go", until([] { return !offered_now() && !offered_in_bar(); }, 3000));
}

static bool dialog_open(void)
{
    return press(OSW_AIRPORT_UPLOAD) && until([] { return top(L"#32770", win()) != NULL; }, 20000);
}

// ---- with a server -----------------------------------------------------------

static bool file_there(int upload_part, int list_part, const char *file, const char *name)
{
    if (!press(upload_part) || !answer_file(str(D->files) + "\\" + file))
        return false;
    HWND d = NULL; // from an earlier run
    if (until([&] { return (d = top(L"#32770", win())) != NULL || has(text(OSW_FILE_TEXT), filled(TE(adapters_sweatbox_file_sending), "")); }, 1500) && d != NULL)
        answer(IDYES);
    return until([&] { return has(text(OSW_FILE_TEXT), filled(TE(adapters_sweatbox_file_stored), "")) && has(chosen(list_part), name); }, 20000);
}

static void server(void)
{
    say("an entry once it is online", until(offered_now, 20000));
    say("it opens", open_window(), "no window");
    if (until([] { return has(text(OSW_SWITCH), TE(adapters_sweatbox_state_turn_on)) && on(OSW_SWITCH); }, 3000))
        press(OSW_SWITCH);
    say("it is on", until([] { return on(OSW_NEW); }, 10000), text(OSW_STATUS));
    picture("1-on");
    say("a new session", press(OSW_NEW) && until([] { return on(OSW_PAUSE) && on(OSW_CLOSE); }, 10000), text(OSW_LOG));
    say("an airport goes there", file_there(OSW_AIRPORT_UPLOAD, OSW_AIRPORT, "EIDW.apt", "EIDW"), text(OSW_FILE_TEXT) + " " + text(OSW_LOG));
    say("it is loaded", press(OSW_AIRPORT_LOAD) && until([] { return on(OSW_SCENARIO_UPLOAD) && has(chosen(OSW_SESSION), "EIDW"); }, 10000), text(OSW_LOG));
    say("a scenario goes there", file_there(OSW_SCENARIO_UPLOAD, OSW_SCENARIO, "EIDW.air", "EIDW"), text(OSW_FILE_TEXT) + " " + text(OSW_LOG));
    say("its aircraft come", press(OSW_SCENARIO_LOAD) && until([] { return rows() > 0; }, 15000), text(OSW_LOG));
    Sleep(1500);
    picture("2-loaded");
    select(0);
    say("an aircraft has actions", until([] { return shown(OSW_ACTION) && on(OSW_ACTION); }), text(OSW_CHOSEN));
    picture("3-chosen");
    say("a scenario begins paused", until([] { return has(text(OSW_PAUSE), TE(adapters_sweatbox_go_on)); }, 5000), text(OSW_LOG));
    say("go on", press(OSW_PAUSE) && until([] { return has(text(OSW_PAUSE), TE(adapters_sweatbox_pause)); }, 5000), text(OSW_LOG));
    say("paused", press(OSW_PAUSE) && until([] { return has(text(OSW_PAUSE), TE(adapters_sweatbox_go_on)); }, 5000), text(OSW_LOG));
    say("help is answered", command("help taxi", "taxi", 5000), text(OSW_LOG));
    say("nonsense is refused", command("qwertz", filled(TE(adapters_sweatbox_error), "").c_str(), 5000), text(OSW_LOG));
    int n = rows();
    bool kept = command("save Runner") && until([] { return has(chosen(OSW_SAVED), "Runner") || has(text(OSW_LOG), "cannot be saved"); }, 10000);
    bool cannot = has(text(OSW_LOG), "This session cannot be saved");
    if (cannot)
        fprintf(D->out, "skip.this server cannot save sessions yet: neither that nor going back to one is looked at\n");
    else
        say("saved", kept, text(OSW_LOG));
    picture("4-saved");
    say("an aircraft goes", action("Delete") && answer(IDYES) && until([&] { return rows() == n - 1; }, 5000), std::to_string(rows()));
    if (!cannot)
        say("the saved session comes back", press(OSW_SAVED_LOAD) && until([&] { return rows() == n; }, 15000), std::to_string(rows()));
    say("closed", press(OSW_CLOSE) && answer(IDYES) && until([] { return rows() == 0 && !on(OSW_CLOSE); }, 10000), text(OSW_LOG));
    picture("5-closed");
}

// ---- all of it ---------------------------------------------------------------

static void own_dpi(void) // pictures and places in the window's own pixels
{
    HANDLE(WINAPI * set)(HANDLE);
    FARPROC p = GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext");
    memcpy(&set, &p, sizeof set);
    if (set != NULL)
        set((HANDLE)(LONG_PTR)-4);
}

static bool on_screen(void)
{
    MONITORINFO m = {};
    RECT r = {}, both;
    m.cbSize = sizeof m;
    GetWindowRect(win(), &r);
    return GetMonitorInfoW(MonitorFromWindow(win(), MONITOR_DEFAULTTONEAREST), &m) && UnionRect(&both, &r, &m.rcWork) && EqualRect(&both, &m.rcWork);
}

// A client without menus of Windows': the adapter's own button in a bar of the client's.
static const wchar_t button_class[] = L"openfsd-sweatbox-button";
static HWND its_button(void)
{
    HWND h = top(button_class, D->main);
    return h != NULL && IsWindowVisible(h) ? h : NULL;
}
// How many of its heights it is below the top of the client's window; -1: there is none.
static int button_row(void)
{
    RECT r = {};
    POINT at = {0, 0};
    HWND h = its_button();
    if (h == NULL || !GetWindowRect(h, &r) || !ClientToScreen(D->main, &at) || r.bottom <= r.top)
        return -1;
    return (int)((r.top - at.y + (r.bottom - r.top) / 2) / (r.bottom - r.top));
}
static void by_button(void)
{
    RECT m = {}, b = {};
    say("no button without a sweatbox", !until([] { return its_button() != NULL; }, 1500));
    fake(OA_SBX_READY);
    say("a button with one, in the first row", until([] { return button_row() == 0; }), std::to_string(button_row()));
    picture("button", its_button());
    SetWindowPos(D->main, NULL, 0, 0, 320, 200, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    say("in the second where the window is narrow", until([] { return button_row() == 1; }), std::to_string(button_row()));
    SetWindowPos(D->main, NULL, 220, 160, 400, 200, SWP_NOZORDER | SWP_NOACTIVATE);
    say("and back", until([] { return button_row() == 0; }), std::to_string(button_row()));
    GetWindowRect(D->main, &m);
    GetWindowRect(its_button(), &b);
    say("it goes with its window", b.left > m.left && b.right < m.right && b.top >= m.top, std::to_string(b.left) + " " + std::to_string(b.top));
    say("and does not take the keyboard", (GetWindowLongW(its_button(), GWL_EXSTYLE) & WS_EX_NOACTIVATE) != 0);
    PostMessageW(its_button(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(9, 9));
    PostMessageW(its_button(), WM_LBUTTONUP, 0, MAKELPARAM(9, 9));
    say("a click opens the window", until([] { return win() != NULL && part(OSW_HINT) != NULL && IsWindowVisible(win()); }));
    say("all of it is on the screen", on_screen());
    fake(OA_SBX_UNSUPPORTED);
    say("without a sweatbox it goes", until([] { return its_button() == NULL; }));
}

DWORD WINAPI drive_run(void *arg)
{
    D = (drive *)arg;
    own_dpi();
    if (strcmp(D->mode, "sweatbox") == 0) {
        offered();
        switching();
        aircraft();
        writing();
        crowd();
        files();
        sizes();
        again();
        turned_off();
        say("the client's own thread was never held up", worst_gap < 700, std::to_string(worst_gap) + " ms");
    } else if (strcmp(D->mode, "sweatbox-server") == 0) {
        server();
    } else if (strcmp(D->mode, "sweatbox-button") == 0) {
        by_button();
    } else { // it is open when something else happens
        fake(OA_SBX_READY);
        until(offered_now);
        say("it opens", open_window() && until([] { return rows() == 3; }));
        say("all of it is on the screen", on_screen());
        if (strncmp(D->mode, "sweatbox-dialog", 15) != 0)
            picture("open");
        if (strcmp(D->mode, "sweatbox-fault") == 0) {
            D->fail();
            say("the adapter fails: it closes", until([] { return win() == NULL; }, 2000));
            say("and the entries go", until([] { return !offered_now() && !offered_in_bar(); }, 4000));
        } else if (strncmp(D->mode, "sweatbox-dialog", 15) == 0) { // and after it how long, in ms
            say("a file dialog is open when the client ends", dialog_open());
            CloseHandle(CreateThread(NULL, 0, watch, (void *)(ULONG_PTR)GetWindowThreadProcessId(win(), NULL), 0, NULL));
            Sleep((DWORD)atoi(D->mode + 15));
        } else if (strcmp(D->mode, "sweatbox-stuck") == 0) { // the thread never moves again
            say("a file dialog is open when the client ends", dialog_open());
            Sleep(1500); // it is quiet now, and holds nothing that others need
            HANDLE t = OpenThread(THREAD_SUSPEND_RESUME, FALSE, GetWindowThreadProcessId(win(), NULL));
            say("its thread stands still", t != NULL && SuspendThread(t) == 0);
        } else if (strcmp(D->mode, "sweatbox-question") == 0) {
            say("a question is open when the client ends", press(OSW_CLOSE) && until([] { return top(L"#32770", win()) != NULL; }));
        } else {
            command("crowd"); // the client ends while it is busy
        }
    }
    InterlockedExchange(&D->done, 1);
    return 0;
}

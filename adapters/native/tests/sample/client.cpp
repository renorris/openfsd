/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A made-up client for the tests of the native adapter part: a window, a
 * message loop, a class with virtual functions, functions of every calling
 * convention, a library. It knows nothing of the adapter; it writes what
 * its own functions return to the file --out names, and the tests compare.
 *
 *   sample.exe --out FILE [--mode MODE] [--font POINTS] [--dpi unaware|system|monitor] [--files DIR]
 *
 * Mode "dialog" opens its connect dialog twice and an about box, writes down
 * what is in them, and saves a picture of each beside FILE. --font makes the
 * dialogs larger the way a higher scaling does: all their measures follow
 * the font. Mode "sweatbox" and the like use the sweatbox's window (drive.h),
 * and the client ends when that is done. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drive.h"
#include "lib.h"

/* noipa: called as written, never a specialised copy */
#define KEEP extern "C" __declspec(dllexport) __attribute__((noipa))

static FILE *out;
static char mode[32] = "normal";
static DWORD ui_thread;
static int connected, received;
static volatile int ticks;
static char out_path[MAX_PATH];
static int font_points = 9;

/* The folder it was started in, as UTF-8. */
static const char *started_in(void)
{
    static char text[1024];
    wchar_t w[MAX_PATH] = L"";
    GetCurrentDirectoryW(MAX_PATH, w);
    WideCharToMultiByte(CP_UTF8, 0, w, -1, text, sizeof text, NULL, NULL);
    return text;
}

static void say_line(const char *key, long long v)
{
    if (out != NULL) {
        fprintf(out, "%s=%lld\n", key, v);
        fflush(out);
    }
}

/* ---- functions to hook --------------------------------------------------- */

KEEP int __cdecl sample_add(int a, int b)
{
    static volatile int calls;
    calls = calls + 1;
    return a + b;
}

KEEP int __stdcall sample_std(int a, double b, int c)
{
    static volatile int calls;
    calls = calls + 1;
    return a + (int)b * c;
}

KEEP int __fastcall sample_fast(int a, int b, int c)
{
    static volatile int calls;
    calls = calls + 1;
    return a * 100 + b * 10 + c;
}

/* What must never happen in a client that was started for openfsd. */
static volatile LONG own_network, account_read;

/* Logs in to the client's own network. */
KEEP int __stdcall sample_dial(const char *host, int port)
{
    InterlockedIncrement(&own_network);
    return host != NULL ? port : 0;
}

/* Reads any saved setting, the account among them. */
KEEP const char *__cdecl sample_setting(const char *name)
{
    if (strcmp(name, "account") == 0) {
        InterlockedIncrement(&account_read);
        return "7654321";
    }
    return strcmp(name, "colour") == 0 ? "blue" : "";
}

/* The same bytes in two places: an instruction that does nothing. */
#define TWIN __asm__ volatile(".byte 0x0f, 0x1f, 0x84, 0x00, 0x12, 0x34, 0x56, 0x78")

KEEP void __cdecl sample_twin(void) { TWIN; }

KEEP void __cdecl sample_hangup(void)
{
    static volatile int calls;
    TWIN;
    calls = calls + 1;
}

class Radio {
  public:
    int khz = 0;
    virtual ~Radio() {}
    virtual int tune(int f);
    virtual int say(const char *text);
    virtual int fetch(int what); /* a timer that asks the client's own servers */
};

__attribute__((noipa)) int Radio::fetch(int what)
{
    InterlockedIncrement(&own_network);
    return what;
}

__attribute__((noipa)) int Radio::tune(int f)
{
    khz = f;
    return khz;
}

__attribute__((noipa)) int Radio::say(const char *text)
{
    (void)text;
    say_line("said_by_client", 1);
    return 0;
}

static Radio *volatile radio;

/* Called by the adapter only: found through the text it refers to. */
KEEP void __cdecl sample_receive(const char *text)
{
    static const char *volatile note = "sample client: a message arrived";
    if (out != NULL)
        fprintf(out, "note=%s\nreceived=%s\n", note, text);
    say_line("received_on_ui", GetCurrentThreadId() == ui_thread);
    received = 1;
}

KEEP void __cdecl sample_connected(int on)
{
    static const wchar_t *volatile caption = L"sample client: state";
    connected = on;
    say_line("caption_length", (long long)wcslen(caption));
    say_line("connected", on);
}

/* A fault that is the client's own, which it handles itself. */
KEEP int __cdecl sample_fragile(int *p)
{
    return *p;
}

/* It has run before the adapter could, unless the adapter was there first. */
static int early = sample_add(1, 2);

/* ---- the program --------------------------------------------------------- */

static DWORD WINAPI hammer(void *arg)
{
    LONG *bad = (LONG *)arg;
    for (int i = 0; i < 200000; i++) {
        int r = sample_add(i, 1);
        if (r != i + 1 && r != i + 1001)
            InterlockedIncrement(bad);
    }
    return 0;
}

static void use_network(const char *when)
{
    char key[40];
    if (out == NULL)
        return;
    snprintf(key, sizeof key, "dial_%s", when);
    say_line(key, sample_dial("own.example", 6809));
    snprintf(key, sizeof key, "fetch_%s", when);
    say_line(key, radio->fetch(80));
    fprintf(out, "account_%s=%s.\ncolour_%s=%s.\n", when, sample_setting("account"), when, sample_setting("colour"));
    fflush(out);
}

/* After the program's own code has ended: what a client saves on its way out. No C library any more. */
static void last_words(void)
{
    char line[200];
    DWORD n, error = 0;
    HANDLE h;
    int r, tries = 0;
    const char *a;
    /* something else may be reading the file it has just closed, a virus scanner for seconds */
    while ((h = CreateFileA(out_path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0,
                            NULL)) == INVALID_HANDLE_VALUE && ++tries < 3000) {
        error = GetLastError();
        Sleep(10);
    }
    /* a fault from here on would be swallowed by the system: each step shows */
    wsprintfA(line, "\r\nexit_tries=%d\r\nexit_error=%d\r\n", tries, (int)error);
    WriteFile(h, line, (DWORD)lstrlenA(line), &n, NULL);
    r = sample_dial("own.example", 6809);
    a = sample_setting("account");
    wsprintfA(line, "\r\ndial_exit=%d\r\naccount_exit=%s.\r\nown_network=%d\r\naccount_read=%d\r\n", r, a, (int)own_network,
              (int)account_read);
    WriteFile(h, line, (DWORD)lstrlenA(line), &n, NULL);
    CloseHandle(h);
}

/* Threads that connect all the time, while the adapter is turned off. */
static volatile LONG race_stop, race_bad, race_done;
static DWORD WINAPI racer(void *)
{
    while (!race_stop) {
        int r = sample_dial("own.example", 6809);
        const char *a = sample_setting("account");
        if ((r != 77 && r != -7) || (strcmp(a, "openfsd") != 0 && a[0] != '\0'))
            InterlockedIncrement(&race_bad);
        InterlockedIncrement(&race_done);
    }
    return 0;
}

static void race(void)
{
    HANDLE t[4];
    for (int i = 0; i < 4; i++)
        t[i] = CreateThread(NULL, 0, racer, NULL, 0, NULL);
    Sleep(100);
    LONG before = race_done;
    radio->tune(121500); /* the adapter fails here */
    say_line("race_after", sample_dial("own.example", 6809));
    Sleep(100);
    race_stop = 1;
    WaitForMultipleObjects(4, t, TRUE, INFINITE);
    say_line("race_bad", race_bad);
    say_line("race_both", before > 0 && race_done > before);
}

/* The adapter's message box: write down what it says, and close it. */
static int boxes;
static void close_box(void)
{
    HWND b = NULL;
    while ((b = FindWindowExW(NULL, b, L"#32770", L"openfsd for Sample Client")) != NULL) {
        DWORD pid = 0;
        char text[300] = "";
        GetWindowThreadProcessId(b, &pid);
        if (pid != GetProcessId(GetCurrentProcess()))
            continue;
        if (boxes++ == 0) {
            GetDlgItemTextA(b, 0xffff, text, sizeof text);
            fprintf(out, "box=%s\n", text);
        }
        SendMessageW(b, WM_COMMAND, IDCANCEL, 0);
        SendMessageW(b, WM_COMMAND, IDOK, 0);
        return;
    }
}

static DWORD WINAPI quitter(void *)
{
    ExitProcess(0);
}

static void use_everything()
{
    Scaler s;
    s.factor = 2.0;
    say_line("early", early);
    fprintf(out, "started_in=%s.\n", started_in());
    SetLastError(77);
    int r = sample_add(2, 3);
    DWORD e = GetLastError();
    say_line("add", r);
    say_line("last_error", e);
    say_line("std", sample_std(1, 2.0, 3));
    say_line("fast", sample_fast(1, 2, 3));
    say_line("tune", radio->tune(118500));
    say_line("khz", radio->khz);
    say_line("scale", (long long)(s.scale(21.0) * 10.0));
    say_line("pid", (long long)GetCurrentProcessId());
    {
        const char *p = GetEnvironmentStringsA();
        int seen = strstr(GetCommandLineA(), "test-password") != NULL;
        for (; *p != '\0'; p += strlen(p) + 1)
            seen |= strstr(p, "test-password") != NULL;
        say_line("password_seen", seen);
    }
}

/* ---- dialogs ------------------------------------------------------------- */

static void save_picture(HWND h, const char *name)
{
    RECT r;
    char path[2 * MAX_PATH];
    BITMAPINFOHEADER b = {};
    BITMAPFILEHEADER f = {};
    void *bits = NULL;
    GetWindowRect(h, &r);
    b.biSize = sizeof b;
    b.biWidth = r.right - r.left;
    b.biHeight = r.bottom - r.top;
    b.biPlanes = 1;
    b.biBitCount = 32;
    b.biSizeImage = (DWORD)(b.biWidth * b.biHeight * 4);
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bm = CreateDIBSection(dc, (BITMAPINFO *)&b, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ old = SelectObject(dc, bm);
    PrintWindow(h, dc, 0);
    GdiFlush();
    f.bfType = 0x4d42;
    f.bfOffBits = sizeof f + sizeof b;
    f.bfSize = f.bfOffBits + b.biSizeImage;
    snprintf(path, sizeof path, "%s.%s.bmp", out_path, name);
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

static char dlg_name[16];

static void write_down(HWND h)
{
    RECT c, w;
    GetClientRect(h, &c);
    GetWindowRect(h, &w);
    fprintf(out, "%s.size=%ld %ld\n%s.focus=%d\n%s.default=%d\n", dlg_name, c.right, c.bottom, dlg_name,
            GetDlgCtrlID(GetFocus()), dlg_name, (int)LOWORD(SendMessageW(h, DM_GETDEFID, 0, 0)));
    for (HWND k = GetWindow(h, GW_CHILD); k != NULL; k = GetWindow(k, GW_HWNDNEXT)) {
        RECT r;
        char cls[32], text[128];
        GetWindowRect(k, &r);
        MapWindowPoints(NULL, h, (POINT *)&r, 2);
        GetClassNameA(k, cls, sizeof cls);
        GetWindowTextA(k, text, sizeof text);
        fprintf(out, "%s.ctl id=%d shown=%d on=%d at=%ld %ld %ld %ld %s \"%s\"\n", dlg_name, GetDlgCtrlID(k),
                (GetWindowLongW(k, GWL_STYLE) & WS_VISIBLE) != 0, IsWindowEnabled(k), r.left, r.top, r.right, r.bottom, cls, text);
    }
    fprintf(out, "%s.tabs=", dlg_name);
    HWND first = GetNextDlgTabItem(h, NULL, FALSE), k = first;
    int n = 0;
    do {
        fprintf(out, "%d ", GetDlgCtrlID(k));
        k = GetNextDlgTabItem(h, k, FALSE);
    } while (k != first && ++n < 30);
    fprintf(out, "\n");
    fflush(out);
}

/* What a program's manifest says about scaling; without it Windows stretches the picture. */
static void declare_dpi(const char *how)
{
    typedef BOOL(WINAPI * set_fn)(HANDLE);
    typedef UINT(WINAPI * get_fn)(void);
    HMODULE u = GetModuleHandleW(L"user32.dll");
    set_fn set;
    get_fn get;
    FARPROC f = GetProcAddress(u, "SetProcessDpiAwarenessContext"), g = GetProcAddress(u, "GetDpiForSystem");
    memcpy(&set, &f, sizeof set);
    memcpy(&get, &g, sizeof get);
    if (set == NULL || get == NULL)
        return;
    set((HANDLE)(INT_PTR)(strcmp(how, "monitor") == 0 ? -4 : strcmp(how, "system") == 0 ? -2 : -1));
    say_line("dpi", get());
}

static INT_PTR CALLBACK connect_proc(HWND h, UINT m, WPARAM w, LPARAM)
{
    static int step;
    switch (m) {
    case WM_INITDIALOG:
        /* what a client puts there from its settings */
        SetDlgItemTextA(h, 110, "7654321");
        SetDlgItemTextA(h, 111, "the user's own secret");
        SendDlgItemMessageA(h, 101, CB_ADDSTRING, 0, (LPARAM) "Some server");
        SendDlgItemMessageA(h, 101, CB_SETCURSEL, 0, 0);
        SendDlgItemMessageA(h, 121, CB_ADDSTRING, 0, (LPARAM) "A320");
        SendDlgItemMessageA(h, 121, CB_ADDSTRING, 0, (LPARAM) "B738");
        fprintf(out, "%s.visible_at_init=%d\n", dlg_name, IsWindowVisible(h));
        step = 0;
        PostMessageW(h, WM_APP, 0, 0); /* arrives before the dialog is shown */
        SetTimer(h, 1, 100, NULL);
        if (strcmp(mode, "dialog-focus") == 0) { /* it chooses the focus itself, on a field that is hidden later */
            SetFocus(GetDlgItem(h, 110));
            return FALSE;
        }
        return TRUE;
    case WM_APP:
        fprintf(out, "%s.visible_at_app=%d\n", dlg_name, IsWindowVisible(h));
        ShowWindow(GetDlgItem(h, 111), SW_SHOW);
        return TRUE;
    case WM_TIMER:
        step++;
        if (step == 1) { /* the client's own logic shows and enables its fields again */
            ShowWindow(GetDlgItem(h, 110), SW_SHOW);
            SetWindowPos(GetDlgItem(h, 101), NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_SHOWWINDOW);
        }
        if (strcmp(mode, "dialog-gate") == 0) {
            if (step == 2) /* the adapter fails while the user types */
                radio->tune(121500);
            if (step < 10)
                return TRUE;
        }
        if (step == 2 && strcmp(mode, "dialog-show") == 0) { /* for a look at it */
            write_down(h);
            return TRUE;
        }
        if (strcmp(mode, "dialog-show") == 0 && step < 200)
            return TRUE;
        if (step == 2) {
            write_down(h);
            save_picture(h, dlg_name);
            PostMessageW(GetFocus() != NULL ? GetFocus() : h, WM_KEYDOWN, VK_RETURN, 0);
        }
        if (step >= 10)
            EndDialog(h, -1);
        return TRUE;
    case WM_COMMAND:
        if (LOWORD(w) == 2 || LOWORD(w) == 3 || LOWORD(w) == 1) {
            char cid[32], secret[64], callsign[32];
            GetDlgItemTextA(h, 110, cid, sizeof cid);
            GetDlgItemTextA(h, 111, secret, sizeof secret);
            GetDlgItemTextA(h, 120, callsign, sizeof callsign);
            fprintf(out, "%s.pressed=%d\n%s.cid=%s\n%s.secret_kept=%d\n%s.callsign=%s\n", dlg_name, LOWORD(w), dlg_name, cid,
                    dlg_name, strcmp(secret, "the user's own secret") == 0, dlg_name, callsign);
            BYTE alpha = 255;
            GetLayeredWindowAttributes(h, NULL, &alpha, NULL);
            fprintf(out, "%s.steps=%d\n%s.seen=%d\n", dlg_name, step, dlg_name, IsWindowVisible(h) && alpha != 0);
            EndDialog(h, LOWORD(w));
        }
        return TRUE;
    default: return FALSE;
    }
}

static INT_PTR CALLBACK about_proc(HWND h, UINT m, WPARAM, LPARAM)
{
    if (m == WM_INITDIALOG)
        SetTimer(h, 1, 100, NULL);
    static int step;
    if (m == WM_TIMER) {
        if (strcmp(mode, "dialog-show") == 0 && ++step < 25)
            return FALSE;
        write_down(h);
        save_picture(h, dlg_name);
        EndDialog(h, 1);
    }
    return m == WM_INITDIALOG;
}

static void open_dialog(const char *name, const wchar_t *resource, DLGPROC p)
{
    HMODULE me = GetModuleHandleW(NULL);
    HRSRC r = FindResourceW(me, resource, (LPCWSTR)RT_DIALOG);
    DWORD n = SizeofResource(me, r);
    WORD *t = (WORD *)malloc(n);
    memcpy(t, LockResource(LoadResource(me, r)), n);
    /* DLGTEMPLATEEX: 13 words, menu, class, title, then the font's size */
    WORD *q = t + 13;
    q += *q == 0xffff ? 2 : wcslen((wchar_t *)q) + 1;
    q += *q == 0xffff ? 2 : wcslen((wchar_t *)q) + 1;
    q += wcslen((wchar_t *)q) + 1;
    *q = (WORD)font_points;
    snprintf(dlg_name, sizeof dlg_name, "%s", name);
    if (DialogBoxIndirectParamW(me, (LPCDLGTEMPLATEW)t, NULL, p, 0) == -1)
        fprintf(out, "%s.failed=%lu\n", name, GetLastError());
    free(t);
}

static void write_title(HWND h, const char *key)
{
    wchar_t w[256] = L"";
    char s[512] = "";
    InternalGetWindowText(h, w, 256);
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, sizeof s, NULL, NULL);
    fprintf(out, "%s=%s\n", key, s);
}

static INT_PTR CALLBACK box(HWND h, UINT m, WPARAM, LPARAM)
{
    if (m == WM_INITDIALOG)
        SetTimer(h, 1, 100, NULL);
    if (m == WM_TIMER && (received || (ticks = ticks + 1) > 100))
        EndDialog(h, 1);
    return m == WM_INITDIALOG;
}

static int sweatbox(void) { return strncmp(mode, "sweatbox", 8) == 0; }
static char files[MAX_PATH] = ".";
static void fail_now(void) { radio->tune(121500); }

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    static int said, hung;
    static drive d;
    if (m == WM_KEYDOWN && w == VK_F5) { /* the user presses Connect */
        sample_dial("own.example", 6809);
        return 0;
    }
    if (m == WM_TIMER) {
        ticks = ticks + 1;
        if (sweatbox() && !d.done) {
            if (d.main == NULL && connected) {
                d.main = h;
                d.out = out;
                d.pictures = out_path;
                d.mode = mode;
                d.files = files;
                d.ticks = &ticks;
                d.fail = fail_now;
                CloseHandle(CreateThread(NULL, 0, drive_run, &d, 0, NULL));
            }
            if (d.main != NULL || ticks < 600)
                return 0;
        }
        if (strcmp(mode, "fault-box") == 0) {
            if (ticks % 4 == 0)
                close_box();
            sample_dial("own.example", 6809); /* a reconnect that never gives up */
            if (ticks == 40)
                PostMessageW(h, WM_KEYDOWN, VK_F5, 0);
            if (ticks < 80)
                return 0;
            say_line("boxes", boxes);
        }
        if (ticks == 3) {
            write_title(h, "title");
            SetWindowTextW(h, L"Sample Client: EINN");
            write_title(h, "title_changed");
            char back[256];
            GetWindowTextA(h, back, sizeof back);
            SetWindowTextA(h, back);
            write_title(h, "title_set_back");
        }
        if (!said && (connected || ticks > 30 || sweatbox())) {
            said = 1;
            say_line("say", radio->say("hello from the client"));
            if (strcmp(mode, "fault-race") == 0)
                race();
            use_network("online");
            if (strcmp(mode, "modal") == 0) { /* its messages arrive while a dialog has the loop */
                struct {
                    DLGTEMPLATE t;
                    WORD none[3];
                } d = {{WS_POPUP, 0, 0, 0, 0, 10, 10}, {0, 0, 0}};
                DialogBoxIndirectParamW(GetModuleHandleW(NULL), &d.t, h, box, 0);
                say_line("modal_received", received);
            }
        }
        if ((received && ticks > 3 && strncmp(mode, "lost-then", 9) != 0 && ((strcmp(mode, "slow") != 0 && strncmp(mode, "lost", 4) != 0) || ticks > 50)) || ticks > 100) {
            if (!hung) { /* log off, and end a little later */
                hung = ticks;
                sample_hangup();
                return 0;
            }
            if (ticks < hung + 4)
                return 0;
            use_network("late");
            if (strcmp(mode, "terminate") == 0)
                TerminateProcess(GetCurrentProcess(), 7);
            if (strcmp(mode, "exitprocess") == 0 || strcmp(mode, "sweatbox-quit") == 0)
                CloseHandle(CreateThread(NULL, 0, quitter, NULL, 0, NULL));
            else
                DestroyWindow(h);
        }
        return 0;
    }
    if (m == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int)
{
    WNDCLASSW c = {};
    MSG m;
    if (__argc > 1 && strcmp(__argv[1], "--setup") == 0) { /* what has to run once before the client */
        if (FILE *f = fopen(getenv("OPENFSD_SAMPLE_SETUP"), "a")) {
            fprintf(f, "set up, adapter %d, value %d, in %s.\n", GetModuleHandleW(L"openfsd_adapter.dll") != NULL,
                    __argc == 3 && strcmp(__argv[2], "a value with \"quotes\"") == 0, started_in());
            fclose(f);
        }
        Sleep(2500);
        return 7;
    }
    for (int i = 1; i + 1 < __argc; i++) {
        if (strcmp(__argv[i], "--out") == 0)
            out = fopen(strncpy(out_path, __argv[++i], sizeof out_path - 1), "w");
        else if (strcmp(__argv[i], "--font") == 0)
            font_points = atoi(__argv[++i]);
        else if (strcmp(__argv[i], "--dpi") == 0)
            declare_dpi(__argv[++i]);
        else if (strcmp(__argv[i], "--files") == 0)
            snprintf(files, sizeof files, "%s", __argv[++i]);
        else if (strcmp(__argv[i], "--mode") == 0)
            snprintf(mode, sizeof mode, "%s", __argv[++i]);
    }
    ui_thread = GetCurrentThreadId();
    radio = new Radio;
    use_everything();
    use_network("early");
    sample_at_exit(last_words);
    if (strcmp(mode, "crash") == 0)
        say_line("never", sample_fragile(NULL));
    if (strcmp(mode, "hammer") == 0) {
        HANDLE t[4];
        LONG bad = 0;
        for (int i = 0; i < 4; i++)
            t[i] = CreateThread(NULL, 0, hammer, &bad, 0, NULL);
        WaitForMultipleObjects(4, t, TRUE, INFINITE);
        say_line("bad", bad);
    }
    if (strncmp(mode, "dialog", 6) == 0) { /* before the message loop, like a log-in window */
        open_dialog("first", L"connect", connect_proc);
        if (strcmp(mode, "dialog-show") != 0)
            open_dialog("again", L"connect", connect_proc);
        open_dialog("about", L"about", about_proc);
    }
    c.lpfnWndProc = proc;
    c.hInstance = inst;
    c.lpszClassName = L"sample";
    RegisterClassW(&c);
    HMENU bar = NULL;
    if (sweatbox()) {
        HMENU file = CreatePopupMenu();
        bar = CreateMenu();
        AppendMenuW(file, MF_STRING, 1, L"E&xit");
        AppendMenuW(bar, MF_POPUP, (UINT_PTR)file, L"&File");
    }
    HWND h = CreateWindowW(L"sample", L"Sample Client", WS_OVERLAPPEDWINDOW, 0, 0, bar != NULL ? 400 : 200, bar != NULL ? 200 : 100, NULL,
                           bar, inst, NULL);
    ShowWindow(h, SW_SHOWNA);
    SetTimer(h, 1, 50, NULL);
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    say_line("tune_again", radio->tune(119000));
    say_line("end", 1);
    fclose(out);
    out = NULL;
    return 0;
}

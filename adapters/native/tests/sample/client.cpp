/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A made-up client for the tests of the native adapter part: a window, a
 * message loop, a class with virtual functions, functions of every calling
 * convention, a library. It knows nothing of the adapter; it writes what
 * its own functions return to the file --out names, and the tests compare.
 *
 *   sample.exe --out FILE [--mode MODE] */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib.h"

/* noipa: called as written, never a specialised copy */
#define KEEP extern "C" __declspec(dllexport) __attribute__((noipa))

static FILE *out;
static char mode[32] = "normal";
static DWORD ui_thread;
static int connected, received, ticks;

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

class Radio {
  public:
    int khz = 0;
    virtual ~Radio() {}
    virtual int tune(int f);
    virtual int say(const char *text);
};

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

static DWORD WINAPI quitter(void *)
{
    ExitProcess(0);
}

static void use_everything()
{
    Scaler s;
    s.factor = 2.0;
    say_line("early", early);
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

static INT_PTR CALLBACK box(HWND h, UINT m, WPARAM, LPARAM)
{
    if (m == WM_INITDIALOG)
        SetTimer(h, 1, 100, NULL);
    if (m == WM_TIMER && (received || ++ticks > 100))
        EndDialog(h, 1);
    return m == WM_INITDIALOG;
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    static int said;
    if (m == WM_TIMER) {
        ticks++;
        if (!said && (connected || ticks > 30)) {
            said = 1;
            say_line("say", radio->say("hello from the client"));
            if (strcmp(mode, "modal") == 0) { /* its messages arrive while a dialog has the loop */
                struct {
                    DLGTEMPLATE t;
                    WORD none[3];
                } d = {{WS_POPUP, 0, 0, 0, 0, 10, 10}, {0, 0, 0}};
                DialogBoxIndirectParamW(GetModuleHandleW(NULL), &d.t, h, box, 0);
                say_line("modal_received", received);
            }
        }
        if ((received && (strcmp(mode, "slow") != 0 || ticks > 40)) || ticks > 100) {
            if (strcmp(mode, "terminate") == 0)
                TerminateProcess(GetCurrentProcess(), 7);
            if (strcmp(mode, "exitprocess") == 0)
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
    for (int i = 1; i + 1 < __argc; i++) {
        if (strcmp(__argv[i], "--out") == 0)
            out = fopen(__argv[++i], "w");
        else if (strcmp(__argv[i], "--mode") == 0)
            snprintf(mode, sizeof mode, "%s", __argv[++i]);
    }
    ui_thread = GetCurrentThreadId();
    radio = new Radio;
    use_everything();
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
    c.lpfnWndProc = proc;
    c.hInstance = inst;
    c.lpszClassName = L"sample";
    RegisterClassW(&c);
    HWND h = CreateWindowW(L"sample", L"Sample Client", WS_OVERLAPPEDWINDOW, 0, 0, 200, 100, NULL, NULL, inst, NULL);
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

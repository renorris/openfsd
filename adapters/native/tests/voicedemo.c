/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The voice window with made-up data, on Windows, without a client, a network
 * or sound: the real voice.c and voicewin.c between a client and a library
 * that are made up here. tests/voicedemo.sh builds it.
 *
 *   voicedemo.exe [--dark]        the window, and a small one to change what it shows
 *   voicedemo.exe --test DIR      checks it by messages, needs nobody; the result is the exit code
 *                                 (it starts itself again for: the place it remembers, faults in the window
 *                                 while one talks, no window at all, and sound devices that do not close)
 *   voicedemo.exe --pictures DIR  every state at 100 to 200 % as .bmp files, light and dark
 *
 * DIR has to exist; the window's file goes there. */
#include "guard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/text.h"
#include "text/adapters.h"
#include "voice.h"
#include "voicecore.h"
#include "voiceview.h"
#include "voicewin.h"

/* ---- the library --------------------------------------------------------- */

static CRITICAL_SECTION lock;
static oa_voice_status status;
static oa_radios radios;
static int asked;                       /* for the status */
static int nradios_set, ptt, ptt_changes, stops, loops, loop_packets;
static int fault_talking;               /* the window faults from the moment one talks on, each time it is drawn */
static volatile LONG faulty;
static uint32_t loop_khz;
static int moving = 1;                  /* the level meter */

int oa_voice_start(oa *k, const oa_voice_config *c, char *err, size_t cap)
{
    (void)k, (void)err, (void)cap;
    return c->size == sizeof *c && c->mode == OA_VOICE_DEVICES ? 0 : -1;
}
/* As long as closing the devices takes, whoever comes second waits for the first. */
static CRITICAL_SECTION control;
static volatile LONG hang_ms;
void oa_voice_stop(oa *k)
{
    (void)k;
    EnterCriticalSection(&control);
    Sleep((DWORD)InterlockedExchange(&hang_ms, 0));
    stops++;
    LeaveCriticalSection(&control);
}
int oa_set_radios(oa *k, const oa_radios *r)
{
    (void)k;
    EnterCriticalSection(&lock);
    radios = *r;
    nradios_set++;
    LeaveCriticalSection(&lock);
    return 0;
}
int oa_voice_loop(oa *k, int loop, const oa_recording *r)
{
    (void)k, (void)loop;
    loop_khz = r != NULL ? r->freq_khz : 0;
    loop_packets = r != NULL ? (int)r->npackets : 0;
    loops++;
    return 0;
}
void oa_ptt(oa *k, uint32_t r, int on)
{
    (void)k, (void)r;
    if (ptt != on)
        ptt_changes++;
    ptt = on;
    if (on && fault_talking)
        faulty = 1;
}
void oa_voice_focus(oa *k, int front) { (void)k, (void)front; }
void oa_get_voice_status(oa *k, oa_voice_status *out)
{
    uint32_t i;
    (void)k;
    asked++;
    EnterCriticalSection(&lock);
    *out = status;
    out->size = (uint32_t)sizeof *out;
    out->keyed = out->transmitting = 0;
    if (ptt && status.state == OA_VOICE_READY)
        for (i = 0; i < radios.n; i++)
            if (radios.radio[i].tx)
                out->transmitting |= 1u << radios.radio[i].index;
    if (moving)
        out->mic_level = (float)(GetTickCount() / 50u % 40u) / 40.0f * 0.5f;
    LeaveCriticalSection(&lock);
}

/* ---- the rest of the adapter --------------------------------------------- */

static HWND home;
static int enabled = 1;
static oan_settings settings;
static char state_dir[MAX_PATH] = ".", conf[MAX_PATH + 20];

static volatile int *volatile nowhere = (volatile int *)(INT_PTR)16;
const oan_settings *oan_get_settings(void)
{
    if (faulty)
        *nowhere = 1;
    return &settings;
}
oa *oan_session(void) { return (oa *)&status; }
int oan_enabled(void) { return enabled; }
void oan_disable(const char *why)
{
    printf("  the adapter is off: %s\n", why);
    enabled = 0;
}
const char *oan_refusal(void)
{
    static char t[400];
    (void)text_snprintf(t, sizeof t, T(adapters_status_refusal), "Example Radar");
    return t;
}
void oan_log(const char *fmt, ...)
{
    va_list a;
    va_start(a, fmt);
    printf("  log: ");
    (void)vprintf(fmt, a);
    printf("\n");
    (void)fflush(stdout);
    va_end(a);
}
int oan_post(void (*fn)(void *arg), void *arg)
{
    union { void (*fn)(void *); WPARAM w; } u;
    u.w = 0;
    u.fn = fn;
    return enabled && PostMessageW(home, WM_APP, u.w, (LPARAM)arg) ? 0 : -1;
}

/* ---- the client ---------------------------------------------------------- */

static vl_row rows[40];
static int nrows, announces, fault_next;
static uint32_t freqs[VL_FREQS], nfreqs, primary = 118600;

static void row(int i, uint32_t khz, int rx, int tx, const char *name)
{
    memset(&rows[i], 0, sizeof rows[i]);
    rows[i].row = i;
    rows[i].khz = khz;
    rows[i].rx = rx;
    rows[i].tx = tx;
    (void)snprintf(rows[i].name, sizeof rows[i].name, "%s", name);
}
static void usual(void)
{
    row(0, 118600, 1, 1, "EIDW_TWR");
    row(1, 121800, 1, 1, "EIDW_GND");
    row(2, 121875, 1, 0, "EIDW_DEL");
    row(3, 121100, 0, 0, "EIDW_APP");
    row(4, 124650, 1, 0, "A position with a long name");
    nrows = 5;
    primary = 118600;
}
static void poll(void)
{
    if (fault_next) {
        fault_next = 0;
        *nowhere = 1;
    }
    oan_voice_rows(rows, (size_t)nrows, primary, 0);
}
static void announce(void)
{
    nfreqs = oan_voice_freqs(primary, freqs);
    announces++;
}
static const char *const list_says[TEXT_LANGS] = {
    "RX and TX in Example Radar's own list switch text and voice together. The switches here change voice alone."};
static const char *const no_primary[TEXT_LANGS] = {
    "You have no primary frequency, so nobody can hear you. Choose one in Example Radar's own list."};
static oan_voice_client client = {"Example Radar", list_says, no_primary, 0, poll, announce, NULL, NULL, NULL};

static void event(int type, int code, int flags, const char *who, int transmission) /* home thread */
{
    static oa_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.code = code;
    ev.flags = flags;
    ev.msg.op = transmission;
    (void)snprintf(ev.peer.callsign, sizeof ev.peer.callsign, "%s", who);
    oan_voice_event(&ev);
}

static oa_radio radio(uint32_t khz)
{
    oa_radio r;
    uint32_t i;
    memset(&r, 0, sizeof r);
    EnterCriticalSection(&lock);
    for (i = 0; i < radios.n; i++)
        if (radios.radio[i].freq_khz == khz)
            r = radios.radio[i];
    LeaveCriticalSection(&lock);
    return r;
}

/* ---- what is shown ------------------------------------------------------- */

static const char *const SCENES[] = {"ready", "somebody talks", "you talk", "no voice here", "offline", "another program has it",
                                     "listen only", "muted", "cut off", "no microphone", "no primary frequency", "many stations",
                                     "no stations", "a fault in voice", "the adapter is off"};
enum { READY, TALKS, YOU, NONE, OFFLINE, ELSEWHERE, LISTEN, MUTED, CUT, NOMIC, NOPRIMARY, MANY, EMPTY, FAULT, OFF, NSCENES };

static void scene(void *arg) /* home thread */
{
    int s = (int)(INT_PTR)arg, i;
    EnterCriticalSection(&lock);
    memset(&status, 0, sizeof status);
    status.state = OA_VOICE_READY;
    status.offered = 1;
    LeaveCriticalSection(&lock);
    ptt = 0;
    usual();
    event(s == OFFLINE ? OA_EV_OFFLINE : OA_EV_ONLINE, 0, 0, "", 0);
    event(OA_EV_VOICE, OA_VOICE_OFFLINE, 0, "", 0); /* nobody talks */
    switch (s) {
    case TALKS:
        poll();
        status.receiving = 1;
        event(OA_EV_TALK, 1, radio(118600).index, "EIN123", 1);
        event(OA_EV_TALK, 1, radio(121800).index, "BAW12", 2);
        event(OA_EV_TALK, 0, radio(121800).index, "BAW12", 2);
        break;
    case YOU: ptt = 1; break;
    case NONE:
        status.state = OA_VOICE_NONE;
        status.offered = 0;
        break;
    case OFFLINE: status.state = OA_VOICE_OFFLINE; break;
    case ELSEWHERE: status.state = OA_VOICE_ELSEWHERE; break;
    case LISTEN: status.state = OA_VOICE_LISTEN_ONLY; break;
    case MUTED:
        status.state = OA_VOICE_MUTED;
        status.seconds = 540;
        break;
    case CUT: status.state = OA_VOICE_CUT; break;
    case NOMIC: status.problems = OA_VOICE_NO_MIC; break;
    case NOPRIMARY:
        primary = 0;
        rows[0].tx = 0;
        break;
    case MANY:
        for (i = 0; i < 30; i++)
            row(i, 118000u + 110u * (uint32_t)i / 5u * 5u, 1, i % 3 == 0, "EIDW_X_CTR");
        nrows = 30;
        primary = 118000;
        break;
    case EMPTY:
        nrows = 0;
        primary = 0;
        break;
    case FAULT: fault_next = 1; break;
    case OFF:
        enabled = 0;
        oan_voice_off();
        break;
    default: break;
    }
}

static void go(int s) /* any thread */
{
    (void)oan_post(scene, (void *)(INT_PTR)s);
    Sleep(500);
}

/* ---- checks -------------------------------------------------------------- */

static int checks, fails;
#define CHECK(x)                                          \
    do {                                                  \
        checks++;                                         \
        if (!(x)) {                                       \
            fails++;                                      \
            printf("FAIL line %d: %s\n", __LINE__, #x);   \
        }                                                 \
        (void)fflush(stdout);                             \
    } while (0)

static HWND find(void)
{
    HWND h = NULL;
    int i;
    for (i = 0; i < 40; i++, Sleep(50))
        while ((h = FindWindowExW(NULL, h, L"openfsd-voice", NULL)) != NULL) {
            DWORD pid = 0;
            (void)GetWindowThreadProcessId(h, &pid);
            if (pid == GetCurrentProcessId())
                return h;
        }
    return NULL;
}
static int shows(HWND h, int want)
{
    int i;
    for (i = 0; i < 60 && (IsWindowVisible(h) != 0) != want; i++)
        Sleep(50);
    return (IsWindowVisible(h) != 0) == want;
}
static int on_top(HWND h) { return (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0; }
static void press(HWND h, int key, int times)
{
    while (times-- > 0) {
        (void)SendMessageW(h, WM_KEYDOWN, (WPARAM)key, 1);
        (void)SendMessageW(h, WM_KEYUP, (WPARAM)key, (LPARAM)0xc0000001u);
    }
}
static void type(HWND h, int id, const wchar_t *text)
{
    HWND e = GetDlgItem(h, id);
    (void)SendMessageW(e, WM_SETFOCUS, 0, 0); /* as if clicked: this process may not be in front */
    (void)SendMessageW(e, WM_SETTEXT, 0, (LPARAM)text);
    (void)SendMessageW(e, WM_KEYDOWN, VK_RETURN, 1);
    Sleep(400);
}
static void write_wav(const wchar_t *path)
{
    static unsigned char w[44 + 32000];
    static const unsigned char head[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
                                           0x80, 0x3e, 0, 0, 0, 0x7d, 0, 0, 2, 0, 16, 0, 'd', 'a', 't', 'a', 0, 0x7d, 0, 0};
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD done;
    int i;
    memcpy(w, head, 44);
    for (i = 0; i < 16000; i++) /* 1 s, a buzz of 250 Hz */
        w[45 + 2 * i] = (unsigned char)(i / 32 % 2 ? 0x20 : 0xe0);
    (void)WriteFile(f, w, sizeof w, &done, NULL);
    CloseHandle(f);
}

/* The button to talk, with a mouse button that is really down: one talks for as
 * long as it is, wherever the mouse goes meanwhile. */
static void mouse(DWORD what)
{
    INPUT in;
    memset(&in, 0, sizeof in);
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = what;
    (void)SendInput(1, &in, sizeof in);
}
static void run_recording(uint32_t khz) /* the ATIS, past the dialog that asks for the file */
{
    wchar_t path[MAX_PATH + 20], t[16];
    HWND h = FindWindowW(L"openfsd-voice", NULL);
    (void)_snwprintf_s(path, MAX_PATH + 20, _TRUNCATE, L"%hs\\atis.wav", state_dir);
    write_wav(path);
    oan_voice_recording(path);
    Sleep(400); /* its field appears */
    (void)_snwprintf_s(t, 16, _TRUNCATE, L"%u.%03u", (unsigned)(khz / 1000u), (unsigned)(khz % 1000u));
    if (h != NULL)
        type(h, 101, t);
    else
        vc_atis_run("124.525");
    Sleep(400);
}

/* The window's own part fails when its button is pressed, and again when it wants to say so: at the next look while the
 * button stays held, or (quick) at once, because it was only touched. Nothing but the program itself ends voice then. */
static void fails_twice(int quick)
{
    HWND h = find();
    int swapped = GetSystemMetrics(SM_SWAPBUTTON), dpi;
    HDC dc;
    POINT was, p;
    wchar_t title[80] = L"", want[80] = L"";
    CHECK(h != NULL);
    if (h == NULL)
        return;
    go(READY);
    CHECK(shows(h, 1));
    run_recording(124525);
    CHECK(loop_khz == 124525);
    dc = GetDC(h);
    dpi = GetDeviceCaps(dc, LOGPIXELSX);
    (void)ReleaseDC(h, dc);
    p.x = MulDiv(60, dpi, 96);
    p.y = MulDiv(54, dpi, 96);
    (void)ClientToScreen(h, &p);
    if (!GetCursorPos(&was) || !SetCursorPos(p.x, p.y) || WindowFromPoint(p) != h) {
        CHECK(!"the mouse reaches the window");
        return;
    }
    Sleep(200);
    fault_talking = 1;
    mouse(swapped ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN);
    if (quick)
        mouse(swapped ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP);
    Sleep(1500);
    CHECK(faulty && ptt_changes >= 2 && !ptt); /* it was down */
    CHECK(stops >= 1 && stops <= 2);
    CHECK(loop_khz == 0);
    CHECK(enabled && oan_voice_condition() == VOICE_BROKEN && oan_voice_check() == 2);
    if (!quick)
        mouse(swapped ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP);
    Sleep(300);
    CHECK(!ptt && IsWindow(h) && SendMessageTimeoutW(h, WM_NULL, 0, 0, SMTO_BLOCK, 1000, NULL));
    (void)GetWindowTextW(h, title, 80);
    (void)MultiByteToWideChar(CP_UTF8, 0, T(adapters_voice_title_broken), -1, want, 80);
    CHECK(wcscmp(title, want) == 0 && !IsWindowVisible(GetDlgItem(h, 101)));
    faulty = 0; /* main ends in peace */
    (void)SetCursorPos(was.x, was.y);
}

static void twice(void) { fails_twice(0); }
static void quick(void) { fails_twice(1); }

/* For so long, how long the client's own thread took to answer at most. */
static DWORD home_waits(DWORD ms)
{
    DWORD t0 = GetTickCount(), most = 0;
    while (GetTickCount() - t0 < ms) {
        DWORD t = GetTickCount();
        DWORD_PTR r;
        (void)SendMessageTimeoutW(home, WM_NULL, 0, 0, SMTO_NORMAL, 10000, &r);
        if (GetTickCount() - t > most)
            most = GetTickCount() - t;
        Sleep(20);
    }
    return most;
}

/* A fault while one talks, and the sound driver hangs when the window's thread closes the devices: the client goes on.
 * After a second its own thread sends another one, which waits for the first. */
static void hang(void)
{
    HWND h = find();
    go(READY);
    CHECK(h != NULL && shows(h, 1));
    run_recording(124525);
    CHECK(loop_khz == 124525 && stops == 0);
    oa_ptt(NULL, 0, 1);
    hang_ms = 4000;
    fault_next = 1;
    CHECK(home_waits(2500) < 300u);
    CHECK(stops == 0 && !ptt && loop_khz == 0 && enabled && oan_voice_condition() == VOICE_BROKEN);
    CHECK(home_waits(2500) < 300u && stops == 2);
}

/* The window cannot be made; then the client's list cannot be read while one talks. */
static LRESULT CALLBACK refuses(HWND h, UINT m, WPARAM w, LPARAM l) { return m == WM_NCCREATE ? FALSE : DefWindowProcW(h, m, w, l); }
static void none(void)
{
    go(READY);
    CHECK(FindWindowW(L"openfsd-voice", NULL) == NULL);
    CHECK(announces > 0 && radios.n >= 5); /* voice works by the client's list and the keys */
    run_recording(124525);
    CHECK(loop_khz == 124525 && stops == 0);
    oa_ptt(NULL, 0, 1);
    hang_ms = 1500;
    fault_next = 1;
    CHECK(home_waits(1000) < 300u); /* nobody else is there to stop it, and still the client's thread does not wait */
    CHECK(stops == 0 && !ptt && loop_khz == 0 && enabled && oan_voice_condition() == VOICE_BROKEN);
    Sleep(1000);
    CHECK(stops == 1);
}

static void held(HWND h)
{
    int swapped = GetSystemMetrics(SM_SWAPBUTTON), dpi, n = ptt_changes;
    HDC dc = GetDC(h);
    POINT was, p, off;
    RECT all;
    dpi = GetDeviceCaps(dc, LOGPIXELSX);
    (void)ReleaseDC(h, dc);
    p.x = MulDiv(60, dpi, 96);
    p.y = MulDiv(54, dpi, 96);
    (void)ClientToScreen(h, &p);
    if (!GetCursorPos(&was) || !SetCursorPos(p.x, p.y) || WindowFromPoint(p) != h) {
        CHECK(!"the mouse reaches the window");
        return;
    }
    Sleep(200);
    mouse(swapped ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN);
    Sleep(700);
    CHECK(ptt && ptt_changes == n + 1);
    off.x = p.x;
    off.y = p.y - MulDiv(200, dpi, 96); /* out of the window */
    (void)SetCursorPos(off.x, off.y > 0 ? off.y : 0);
    Sleep(400);
    CHECK(ptt && ptt_changes == n + 1);
    mouse(swapped ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP);
    Sleep(400);
    CHECK(!ptt && ptt_changes == n + 2);
    (void)GetClientRect(h, &all); /* a click: On top, off from now on */
    p.x = all.right - MulDiv(35, dpi, 96);
    p.y = MulDiv(22, dpi, 96);
    (void)ClientToScreen(h, &p);
    (void)SetCursorPos(p.x, p.y);
    Sleep(200);
    mouse(swapped ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN);
    Sleep(60);
    mouse(swapped ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP);
    Sleep(400);
    CHECK(!on_top(h));
    (void)SetCursorPos(was.x, was.y);
}

/* First time: nothing is remembered yet. */
static void first(void)
{
    HWND h = find(), front = GetForegroundWindow();
    RECT r;
    int n;
    CHECK(h != NULL);
    if (h == NULL)
        return;
    go(NONE);
    CHECK(!IsWindowVisible(h)); /* a network without voice: nothing is seen */
    CHECK(announces > 0 && nradios_set > 0 && radios.n == 5);
    go(READY);
    CHECK(shows(h, 1));
    CHECK(GetForegroundWindow() == front && !IsIconic(h)); /* it does not take the keyboard away */
    (void)GetWindowRect(h, &r);
    CHECK(MonitorFromRect(&r, MONITOR_DEFAULTTONULL) != NULL && r.right - r.left > 300 && r.bottom - r.top > 200);

    /* by the keyboard alone: On top, which is on the first time, Hold to talk, then RX of the first station */
    CHECK(on_top(h));
    press(h, VK_TAB, 1);
    press(h, VK_RETURN, 1);
    CHECK(!on_top(h));
    press(h, VK_RETURN, 1);
    CHECK(on_top(h));
    press(h, VK_TAB, 2);
    press(h, VK_RETURN, 1);
    Sleep(400);
    CHECK(!radio(118600).rx && !radio(118600).tx);
    press(h, VK_RIGHT, 1); /* TX brings RX back */
    press(h, VK_SPACE, 1);
    Sleep(400);
    CHECK(radio(118600).rx && radio(118600).tx);
    press(h, VK_DOWN, 2); /* TX of the third: announced too */
    press(h, VK_SPACE, 1);
    Sleep(400);
    CHECK(radio(121875).tx && nfreqs == 3 && freqs[0] == 118600);
    press(h, VK_RIGHT, 2); /* its headset */
    press(h, VK_SPACE, 1);
    press(h, VK_RIGHT, 1);
    press(h, VK_SPACE, 3);
    Sleep(400);
    CHECK(radio(121875).speaker && radio(121875).volume > 0.48f && radio(121875).volume < 0.5f); /* 70 % */

    /* the button to talk lets go by itself when nobody really holds the key */
    press(h, VK_UP, 9);
    press(h, VK_LEFT, 9);
    press(h, VK_TAB, 1);
    n = ptt_changes;
    (void)SendMessageW(h, WM_KEYDOWN, VK_SPACE, 1);
    Sleep(400);
    CHECK(!ptt && (ptt_changes == n || ptt_changes == n + 2));

    held(h);

    type(h, 100, L"121.5");
    CHECK(radio(121500).rx && !radio(121500).tx && radios.n == 6 && GetWindowTextLengthW(GetDlgItem(h, 100)) == 0);
    type(h, 100, L"nonsense");
    CHECK(radios.n == 6 && GetWindowTextLengthW(GetDlgItem(h, 100)) == 8);

    {
        run_recording(124525);
        CHECK(loop_khz == 124525 && loop_packets == 50 && nfreqs == 4 && freqs[1] == 124525);
        CHECK(!IsWindowEnabled(GetDlgItem(h, 101)));
        n = announces;
        go(OFFLINE);
        Sleep(300);
        CHECK(loop_khz == 0 && announces == n); /* nothing is told that would count for the next login */
        type(h, 101, L"124.525"); /* Enter in its field, where Start is disabled */
        CHECK(loop_khz == 0);
    }
    go(READY);

    /* other scalings: it is as high as it needs to be, and on the screen */
    {
        static const int dpi[] = {120, 144, 192, 96};
        size_t i;
        for (i = 0; i < sizeof dpi / sizeof *dpi; i++) {
            RECT to = {40, 40, 40 + 520 * dpi[i] / 96, 40 + 400 * dpi[i] / 96}, c;
            (void)SendMessageW(h, WM_DPICHANGED, (WPARAM)MAKELONG(dpi[i], dpi[i]), (LPARAM)&to);
            Sleep(200);
            (void)GetClientRect(h, &c);
            CHECK(c.right > 420 * dpi[i] / 96 && c.bottom > 250);
        }
    }
    go(MANY); /* higher than the screen, or not: never beyond it */
    {
        MONITORINFO mi;
        mi.cbSize = sizeof mi;
        (void)GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
        (void)GetWindowRect(h, &r);
        CHECK(r.bottom - r.top <= mi.rcWork.bottom - mi.rcWork.top);
        press(h, VK_TAB, 120);
    }
    go(READY);

    /* a fault ends voice, and nothing else */
    go(FAULT);
    Sleep(500);
    CHECK(stops >= 1 && stops <= 2 && enabled && oan_voice_condition() == VOICE_BROKEN && IsWindowVisible(h));
    CHECK(IsWindow(h) && SendMessageTimeoutW(h, WM_NULL, 0, 0, SMTO_BLOCK, 1000, NULL));

    (void)SetWindowPos(h, NULL, 77, 66, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    (void)SendMessageW(h, WM_EXITSIZEMOVE, 0, 0);
    (void)SendMessageW(h, WM_CLOSE, 0, 0);
    CHECK(IsWindow(h) && IsIconic(h)); /* its cross only makes it small */
    (void)ShowWindow(h, SW_SHOWNOACTIVATE);
    Sleep(200);
}

/* Second time: it is where it was. */
static void second(void)
{
    HWND h = find();
    RECT r;
    int n;
    CHECK(h != NULL);
    if (h == NULL)
        return;
    go(READY);
    CHECK(shows(h, 1));
    Sleep(300);
    (void)GetWindowRect(h, &r);
    CHECK(r.left == 77 && r.top == 66 && !on_top(h)); /* where it was left, and how */
    CHECK(radio(121500).rx && radio(121500).freq_khz == 121500 && !radio(121500).tx);
    CHECK(radio(121875).speaker && radio(121875).volume < 0.5f && !radio(121875).tx); /* where one hears it stays, who one talks to does not */
    go(OFF);
    CHECK(stops >= 1 && stops <= 2 && ptt == 0 && IsWindow(h));
    n = asked;
    Sleep(400);
    (void)GetClientRect(h, &r);
    CHECK(asked == n && r.bottom < 100); /* the library is left alone, and one sentence says what to do */
}

/* ---- pictures ------------------------------------------------------------ */

static void picture(HWND h, const char *name)
{
    char path[MAX_PATH + 100];
    BITMAPINFO bi;
    BITMAPFILEHEADER fh;
    RECT r;
    HDC screen = GetDC(NULL), dc = CreateCompatibleDC(screen);
    HBITMAP bmp;
    void *bits = NULL;
    FILE *f;
    (void)GetClientRect(h, &r);
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = r.right;
    bi.bmiHeader.biHeight = r.bottom;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (bmp != NULL) {
        HGDIOBJ old = SelectObject(dc, bmp);
        (void)PrintWindow(h, dc, PW_CLIENTONLY);
        (void)GdiFlush();
        (void)snprintf(path, sizeof path, "%s\\%s.bmp", state_dir, name);
        f = fopen(path, "wb");
        if (f != NULL) {
            memset(&fh, 0, sizeof fh);
            fh.bfType = 0x4d42;
            fh.bfOffBits = sizeof fh + sizeof bi.bmiHeader;
            fh.bfSize = fh.bfOffBits + (DWORD)(r.right * r.bottom * 4);
            (void)fwrite(&fh, sizeof fh, 1, f);
            (void)fwrite(&bi.bmiHeader, sizeof bi.bmiHeader, 1, f);
            (void)fwrite(bits, 4, (size_t)r.right * (size_t)r.bottom, f);
            (void)fclose(f);
            printf("%s\n", path);
        }
        (void)SelectObject(dc, old);
        (void)DeleteObject(bmp);
    }
    (void)DeleteDC(dc);
    (void)ReleaseDC(NULL, screen);
}

static void pictures(void)
{
    static const int dpi[] = {96, 120, 144, 192};
    HWND h = find();
    char name[100];
    int s;
    size_t i;
    if (h == NULL)
        return;
    moving = 0;
    go(READY);
    (void)shows(h, 1);
    type(h, 100, L"121.5");
    for (i = 0; i < sizeof dpi / sizeof *dpi; i++) {
        RECT to = {20, 20, 20 + 500 * dpi[i] / 96, 20 + 400 * dpi[i] / 96};
        go(TALKS);
        status.mic_level = 0.1f;
        (void)SendMessageW(h, WM_DPICHANGED, (WPARAM)MAKELONG(dpi[i], dpi[i]), (LPARAM)&to);
        press(h, VK_TAB, i == 1);
        Sleep(200);
        (void)snprintf(name, sizeof name, "%s-%d", client.dark ? "dark" : "light", dpi[i] * 100 / 96);
        picture(h, name);
    }
    {
        RECT to = {20, 20, 520, 420};
        (void)SendMessageW(h, WM_DPICHANGED, (WPARAM)MAKELONG(96, 96), (LPARAM)&to);
    }
    for (s = 0; s < NSCENES; s++) {
        go(s);
        (void)snprintf(name, sizeof name, "%s-%02d-%s", client.dark ? "dark" : "light", s, SCENES[s]);
        picture(h, name);
        if (s == FAULT) /* for the next one, as if there had been none: only the sentence differs */
            continue;
    }
}

/* ---- the program --------------------------------------------------------- */

static void (*script)(void);
static DWORD WINAPI driver(void *arg)
{
    (void)arg;
    script();
    (void)PostMessageW(home, WM_CLOSE, 0, 0);
    return 0;
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    union { void (*fn)(void *); WPARAM w; } u;
    switch (m) {
    case WM_APP:
        u.w = w;
        u.fn((void *)l);
        return 0;
    case WM_COMMAND:
        if (LOWORD(w) >= 200 && LOWORD(w) < 200 + NSCENES)
            scene((void *)(INT_PTR)(LOWORD(w) - 200));
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    default: return DefWindowProcW(h, m, w, l);
    }
}

static int again(const char *mode, const char *option)
{
    char exe[MAX_PATH], line[3 * MAX_PATH];
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD code = 1;
    (void)GetModuleFileNameA(NULL, exe, sizeof exe);
    (void)snprintf(line, sizeof line, "\"%s\" %s \"%s\"%s", exe, mode, state_dir, option);
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessA(exe, line, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi))
        return 1;
    (void)WaitForSingleObject(pi.hProcess, 120000);
    (void)GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)code;
}

int main(int argc, char **argv)
{
    WNDCLASSW c;
    MSG m;
    FILE *f;
    DWORD t0;
    int i, test = argc > 2 && strcmp(argv[1], "--test") == 0;
    client.dark = strcmp(argv[argc - 1], "--dark") == 0;
    if (argc > 2) {
        (void)snprintf(state_dir, sizeof state_dir, "%s", argv[2]);
        script = strcmp(argv[1], "--again") == 0      ? second
                 : strcmp(argv[1], "--twice") == 0    ? twice
                 : strcmp(argv[1], "--quick") == 0    ? quick
                 : strcmp(argv[1], "--none") == 0     ? none
                 : strcmp(argv[1], "--hang") == 0     ? hang
                 : strcmp(argv[1], "--pictures") == 0 ? pictures
                                                      : first;
    }
    if (test) {
        char old[MAX_PATH + 30];
        (void)snprintf(old, sizeof old, "%s\\voice-window.txt", state_dir);
        (void)remove(old);
    }
    (void)snprintf(conf, sizeof conf, "%s\\voice.conf", state_dir);
    f = fopen(conf, "wb");
    if (f != NULL) {
        (void)fputs("push-to-talk tx key LeftCtrl; tx mouse 4\n", f);
        (void)fclose(f);
        settings.voice_file = conf;
    }
    settings.client_dir = settings.state_dir = state_dir;
    InitializeCriticalSection(&lock);
    InitializeCriticalSection(&control);
    status.state = OA_VOICE_OFFLINE;
    status.offered = -1;
    usual();
    if (oan_guard_init(GetModuleHandleW(NULL)) != 0)
        return 1;
    memset(&c, 0, sizeof c);
    c.lpfnWndProc = proc;
    c.hInstance = GetModuleHandleW(NULL);
    c.lpszClassName = L"voicedemo";
    c.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    c.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    (void)RegisterClassW(&c);
    home = CreateWindowW(L"voicedemo", L"A made-up client", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 30, 30, 260, 70 + 28 * NSCENES, NULL, NULL,
                         c.hInstance, NULL);
    for (i = 0; i < NSCENES; i++)
        (void)CreateWindowA("BUTTON", SCENES[i], WS_CHILD | WS_VISIBLE | WS_TABSTOP, 10, 10 + 28 * i, 220, 24, home, (HMENU)(INT_PTR)(200 + i),
                            c.hInstance, NULL);
    if (script == none) { /* the name of its class is taken, by one that refuses */
        c.lpfnWndProc = refuses;
        c.lpszClassName = L"openfsd-voice";
        (void)RegisterClassW(&c);
    }
    oan_voice_begin(&client);
    if (script != NULL)
        CloseHandle(CreateThread(NULL, 0, driver, NULL, 0, NULL));
    else
        scene((void *)(INT_PTR)READY);
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        (void)TranslateMessage(&m);
        (void)DispatchMessageW(&m);
    }
    t0 = GetTickCount();
    oan_voice_end();
    if (script != NULL && script != pictures) {
        CHECK(GetTickCount() - t0 < 1000u && FindWindowW(L"openfsd-voice", NULL) == NULL);
        if (test)
            fails += again("--again", "") + again("--twice", "") + again("--quick", "") + again("--none", "") +
                     again("--hang", "");
        printf("%s: %d checks, %d failed\n", test ? "first" : argv[1] + 2, checks, fails);
    } else if (script == pictures && !client.dark) {
        return again("--pictures", " --dark");
    }
    return fails;
}

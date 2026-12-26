/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Test build only (build.sh here), never shipped. Obeys files in the state directory, looked for 20 times a second:
 * An error before swift's window is up: OPENFSD_TEST_FAULT=before-ready in the launcher's environment (adapters/native/tests/fault.c).
 *   fault     an error on swift's main thread, now
 *   voice     an error on the thread of swift's voice client, with the next sound that comes in
 *   simc      loads the synthetic MSFS (tests/sim/simc.c) before swift can load the real SimConnect library; kept for the next start
 *   seed      swift's own function saves a made-up server and account, as a user of another network has them
 *   press     clicks the login page's button, also when it is hidden
 *   mic       from now on swift's microphone hears mic.wav of the same directory (48 kHz, 16 bits, mono), over and over, from its
 *             start; without that file it hears nothing again. The samples go in where Windows puts those of the real one, so
 *             everything of swift's behind it works on them: gain, meter, codec, key
 * A file is deleted when it was obeyed. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sw_glue.h"

void sw_test_start(void);
extern const void *sw_test_setup; /* swift's object that keeps the last servers, as a hook saw it */
const void *sw_test_setup;
extern void *sw_test_ok, *sw_test_cs; /* the login page's button and callsign */
void *sw_test_ok, *sw_test_cs;

extern volatile LONG sw_test_voice; /* sw_voice.c looks at it */
volatile LONG sw_test_voice;

static volatile long *volatile nowhere;

static void fault(void *arg)
{
    oan_log("test: an error on purpose (%s)", (const char *)arg);
    *nowhere = 1;
}

static void seed(void *arg)
{
    sw_user u;
    sw_server s;
    sw_setup f;
    sw_callsign none;
    static sw_msg m[2];
    void *setup = (void *)(uintptr_t)sw_test_setup;
    sw_str a, b, c, d;
    (void)arg;
    if (setup == NULL) { oan_log("test: nothing to save to"); return; }
    sw_make_callsign(&none, "", SW_CS_ANY);
    sw.user_ctor(&u, sw_qs(&a, "7654321"), sw_qs(&b, "Made Up"), sw_qs(&c, ""), sw_qs(&d, "made-up-password"), &none);
    sw.cs_dtor(&none);
    sw.q_str_dtor(&a); sw.q_str_dtor(&b); sw.q_str_dtor(&c); sw.q_str_dtor(&d);
    sw.setup_ctor(&f, 0);
    sw.server_ctor(&s, sw_qs(&a, "MADEUP-SERVER"), sw_qs(&b, "a made-up server"), sw_qs(&c, "fsd.made-up-network.example"), 6809,
                   &u, &f, sw.eco_private(), SW_SERVER_FSD, 1);
    sw.q_str_dtor(&a); sw.q_str_dtor(&b); sw.q_str_dtor(&c);
    (void)sw.h_set_last(setup, &m[0], &s);
    (void)sw.h_set_vatsim(setup, &m[1], &s);
    oan_log("test: saved a made-up server and account");
    sw.server_dtor(&s);
    sw.setup_dtor(&f);
    sw.user_dtor(&u);
}

/* As if the button could still be reached. Not through sw_on_main, which does nothing once the adapter is off. */
static void press_slot(int which, sw_slot *self, void *receiver, void **args, sw_bool *ret)
{
    (void)self; (void)args; (void)ret;
    if (which == 1) {
        void (*click)(void *) = (void (*)(void *))(void *)GetProcAddress(GetModuleHandleW(L"Qt6Widgets.dll"), "?click@QAbstractButton@@QEAAXXZ");
        sw_str s;
        if (sw_test_cs != NULL) { /* else swift stops at the empty field, before it tries to connect */
            sw.w_line_set(sw_test_cs, sw_qs(&s, "EIN15"));
            sw.q_str_dtor(&s);
        }
        if (click != NULL) click(receiver);
    }
}

static void press(void)
{
    static sw_slot slot = {.ref = 1 << 30, .impl = press_slot};
    if (sw_test_ok == NULL) { oan_log("test: no button"); return; }
    oan_log("test: the login button is pressed");
    (void)sw.q_invoke(sw_test_ok, &slot, SW_QT_QUEUED, NULL);
}

/* ---- the microphone ------------------------------------------------------ */

void sw_test_on_voice(sw_slot *s); /* sw_voice.c, both */
void sw_test_gap(const char *what, LONGLONG *last);

#define MIC_FRAME 960
static struct {
    CRITICAL_SECTION lock;
    int16_t *pcm;                  /* NULL: nothing */
    size_t n, at;
    int64_t t0, done;              /* by the performance counter; samples */
} mic;

static int64_t samples_now(void)
{
    LARGE_INTEGER c, f;
    (void)QueryPerformanceCounter(&c);
    (void)QueryPerformanceFrequency(&f);
    return (int64_t)((double)c.QuadPart * 48000.0 / (double)f.QuadPart);
}

/* On the voice client's thread: what has been spoken since the last time. */
static void mic_slot(int which, sw_slot *self, void *receiver, void **args, sw_bool *ret)
{
    typedef int64_t (*write_fn)(void *device, const char *data, int64_t n);
    static write_fn write;
    static LONGLONG gap;
    void *device;
    (void)self; (void)args; (void)ret;
    if (which != 1)
        return;
    sw_test_gap("swift's voice thread", &gap);
    if (write == NULL)
        write = (write_fn)(void *)GetProcAddress(GetModuleHandleW(L"Qt6Core.dll"), "?write@QIODevice@@QEAA_JPEBD_J@Z");
    device = sw_find(receiver, "CAudioInputBuffer"); /* there while swift's audio is started; each time another one */
    EnterCriticalSection(&mic.lock);
    while (mic.pcm != NULL && samples_now() - mic.t0 - mic.done >= MIC_FRAME) {
        int16_t x[MIC_FRAME];
        int i;
        for (i = 0; i < MIC_FRAME; i++) {
            if (mic.at == 0 && i > 0)
                oan_log("test: the microphone's file starts again, %d samples into this frame", i);
            x[i] = mic.pcm[mic.at];
            mic.at = (mic.at + 1) % mic.n;
        }
        mic.done += MIC_FRAME;
        if (write != NULL && device != NULL)
            (void)write(device, (const char *)x, (int64_t)sizeof x);
    }
    LeaveCriticalSection(&mic.lock);
}

static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static void mic_load(void)
{
    char p[700];
    uint8_t h[8], fmt[16] = {0};
    int16_t *pcm = NULL;
    size_t n = 0;
    FILE *f;
    (void)snprintf(p, sizeof p, "%s\\mic.wav", oan_get_settings()->state_dir);
    f = fopen(p, "rb");
    if (f != NULL && fseek(f, 12, SEEK_SET) == 0)
        while (fread(h, 1, 8, f) == 8) {
            uint32_t size = le32(h + 4);
            if (memcmp(h, "data", 4) == 0) {
                n = size < 200u << 20 ? size / 2 : 0;
                pcm = n > 0 ? malloc(n * 2) : NULL;
                n = pcm != NULL ? fread(pcm, 2, n, f) : 0;
                break;
            }
            if (memcmp(h, "fmt ", 4) == 0 && size >= 16 && fread(fmt, 1, 16, f) == 16)
                size -= 16;
            if (fseek(f, (long)(size + size % 2), SEEK_CUR) != 0)
                break;
        }
    if (f != NULL)
        (void)fclose(f);
    if (n == 0 || fmt[0] != 1 || fmt[2] != 1 || le32(fmt + 4) != 48000 || fmt[14] != 16) {
        free(pcm);
        pcm = NULL;
    }
    EnterCriticalSection(&mic.lock);
    free(mic.pcm);
    mic.pcm = pcm;
    mic.n = n;
    mic.at = 0;
    mic.done = 0;
    mic.t0 = samples_now();
    LeaveCriticalSection(&mic.lock);
    if (pcm != NULL)
        oan_log("test: the microphone hears mic.wav, %u ms, from its start", (unsigned)(n / 48));
    else
        oan_log("test: the microphone hears nothing");
}

static DWORD WINAPI mic_clock(void *arg)
{
    static sw_slot slot = {.ref = 1 << 30, .impl = mic_slot};
    static LONGLONG gap;
    (void)arg;
    for (;; Sleep(10)) {
        sw_test_gap("a thread that only sleeps 10 ms", &gap);
        if (mic.pcm != NULL)
            sw_test_on_voice(&slot);
    }
    return 0;
}

static int told(const char *what)
{
    char p[700];
    (void)snprintf(p, sizeof p, "%s\\%s", oan_get_settings()->state_dir, what);
    return DeleteFileA(p) != 0;
}

static DWORD WINAPI watch(void *arg)
{
    (void)arg;
    for (;; Sleep(50)) {
        if (told("fault")) (void)sw_on_main(fault, "now");
        if (told("voice")) InterlockedExchange(&sw_test_voice, 1);
        if (told("mic")) mic_load();
        if (told("press")) press();
        if (told("seed")) (void)sw_on_main(seed, NULL);
    }
    return 0;
}

void sw_test_start(void)
{
    HANDLE t;
    char p[700];
    (void)snprintf(p, sizeof p, "%s\\simc", oan_get_settings()->state_dir);
    if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES)
        oan_log("test: synthetic MSFS %s", LoadLibraryA("C:\\openfsd-test\\swift\\sim\\SimConnect.MSFS.dll") ? "loaded" : "NOT loaded");
    InitializeCriticalSection(&mic.lock);
    t = CreateThread(NULL, 0, watch, NULL, 0, NULL);
    if (t != NULL) CloseHandle(t);
    t = CreateThread(NULL, 0, mic_clock, NULL, 0, NULL);
    if (t != NULL) CloseHandle(t);
}

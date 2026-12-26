/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* As fault.c, for a client with the voice window (`build.sh --test-faults`,
 * WITH=voice): faults in the voice part alone, from the first moment the user
 * talks on, so that there is a microphone to close and a key to let go.
 *
 *   OPENFSD_TEST_FAULT=voice-window | voice-no-window | voice-hang | library-voice-late
 *
 * The first: every time the window looks at its keys, on its own thread, so
 * also when it wants to say that voice has stopped. The second: there is no
 * window at all, and the client's list cannot be read, on the home thread. The
 * third: the same with a window, whose thread then hangs for 5 s in the middle
 * of closing the devices, as with a sound driver that does not answer. The
 * last: the glue faults, which turns the adapter off; and then the library,
 * just when the window's thread wants it to close the devices.
 * The linker puts these functions before the real ones (--wrap). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <string.h>

#include "client.h"
#include "guard.h"
#include "voice.h"
#include "voicewin.h"

const char *__real_oan_voice_keys(void);
const char *__wrap_oan_voice_keys(void);
void __real_oan_voice_rows(const vl_row *r, size_t n, uint32_t primary, int anywhere);
void __wrap_oan_voice_rows(const vl_row *r, size_t n, uint32_t primary, int anywhere);
DWORD WINAPI __real_oan_voicewin_thread(void *arg);
DWORD WINAPI __wrap_oan_voicewin_thread(void *arg);

int __real_oan_lib_gone(void);
int __wrap_oan_lib_gone(void);
void oan_test_library_dies(void); /* fault.c */

static int wanted(const char *what)
{
    char moment[32];
    DWORD n = GetEnvironmentVariableA("OPENFSD_TEST_FAULT", moment, sizeof moment);
    return n > 0 && n < sizeof moment && strcmp(moment, what) == 0;
}

static void fault(const char *at)
{
    static int *volatile nowhere;
    static volatile LONG talked;
    oa_voice_status st;
    if (!wanted(at))
        return;
    memset(&st, 0, sizeof st);
    st.size = (uint32_t)sizeof st;
    if (!talked && !oan_lib_gone())
        oa_get_voice_status(oan_session(), &st);
    if (st.transmitting != 0)
        talked = 1;
    if (!talked)
        return;
    oan_log("test build: a fault, %s", at);
    *(volatile int *)nowhere = 1;
}

const char *__wrap_oan_voice_keys(void)
{
    fault("voice-window");
    return __real_oan_voice_keys();
}

void __wrap_oan_voice_rows(const vl_row *r, size_t n, uint32_t primary, int anywhere)
{
    fault("voice-no-window");
    fault("voice-hang");
    __real_oan_voice_rows(r, n, primary, anywhere);
}

static DWORD window_tid;

/* The library waits like this while it closes the devices, with its lock for that. */
static VOID WINAPI slow(DWORD ms)
{
    static volatile LONG once;
    if (GetCurrentThreadId() == window_tid && oan_voice_condition() == VOICE_BROKEN && InterlockedExchange(&once, 1) == 0) {
        oan_log("test build: the sound driver hangs for 5 s");
        ms = 5000;
    }
    Sleep(ms);
}

DWORD WINAPI __wrap_oan_voicewin_thread(void *arg)
{
    if (wanted("voice-no-window"))
        return 1;
    window_tid = GetCurrentThreadId();
    if (wanted("voice-hang"))
        (void)oan_lib_import("Sleep", (oan_fn)slow);
    return __real_oan_voicewin_thread(arg);
}

/* What the window's thread asks last before it tells the library to stop. */
int __wrap_oan_lib_gone(void)
{
    static volatile LONG once;
    int i;
    if (GetCurrentThreadId() != window_tid || oan_enabled() || !wanted("library-voice-late") || InterlockedExchange(&once, 1) != 0)
        return __real_oan_lib_gone();
    Sleep(500); /* the keeper has seen that the adapter is off, and the library was there */
    oan_log("test build: the library dies as it is told to close the devices");
    oan_test_library_dies();
    for (i = 0; i < 200 && !__real_oan_lib_gone(); i++)
        Sleep(10);
    return 0;
}

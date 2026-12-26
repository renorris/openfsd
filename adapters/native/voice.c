/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* voice.h on Windows: the library's voice, the timer on the home thread, the
 * window's thread, files, and the guards around all of it. */
#include "voicewin.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "client.h"
#include "core/text.h"
#include "text/adapters.h"
#include "voice/codec.h"
#include "voicecore.h"

#define POLL_MS 200u
#define END_MS 1500u
#define WINDOW_FIRST_MS 1000u         /* so long the home thread leaves it to the window's to stop voice */

static volatile LONG broken;            /* a fault: voice is off */
static volatile LONG window_broken;     /* another one, in what still said so */
static volatile LONG begun, ends, waking;
static volatile LONG window_stopping, window_stopped;
static HANDLE window_thread, late_thread;
static UINT_PTR timer;
static const oan_voice_client *client;

/* ---- the lock ------------------------------------------------------------ */

/* Held for microseconds, by the home thread and the window's. A fault gives it
 * back (guard_end); were a thread ended while it has it, the other one takes
 * it after a while: neither may ever stop the client. */
static volatile LONG lock_owner;

void vc_lock(void)
{
    LONG me = (LONG)GetCurrentThreadId();
    DWORD t0 = GetTickCount();
    unsigned n = 0;
    while (InterlockedCompareExchange(&lock_owner, me, 0) != 0) {
        if (GetTickCount() - t0 > 2000u) {
            oan_log(TE(adapters_voice_log_lock));
            InterlockedExchange(&lock_owner, me);
            return;
        }
        Sleep(n++ < 20u ? 0 : 1);
    }
}

void vc_unlock(void) { (void)InterlockedCompareExchange(&lock_owner, 0, (LONG)GetCurrentThreadId()); }

uint32_t vc_now(void) { return GetTickCount(); }

/* ---- guards -------------------------------------------------------------- */

static void failed(void)
{
    static volatile LONG said;
    vc_unlock();
    if (InterlockedExchange(&said, 1) == 0)
        oan_log(TE(adapters_voice_log_fault));
}

static void home_end(oan_soft *s)
{
    LONG was = broken;
    oan_soft_end(s);
    if (broken != was)
        failed();
}

/* On the home thread. */
#define HOME_TRY                                                      \
    {                                                                 \
        oan_soft s_ __attribute__((cleanup(home_end)));               \
        if (oan_soft_begin(&s_, &broken) && oan_guard_mark(&s_.g) == 0)
#define HOME_END \
    }            \
    (void)0

int oan_voice_guard_begin(oan_soft *s) { return oan_soft_begin_always(s, broken ? &window_broken : &broken); }

void oan_voice_guard_end(oan_soft *s)
{
    LONG was = broken + window_broken;
    oan_soft_end(s);
    if (broken + window_broken != was)
        failed();
}

int oan_voice_condition(void) { return ends ? VOICE_ENDS : !oan_enabled() ? VOICE_OFF : broken ? VOICE_BROKEN : VOICE_RUNS; }

/* The microphone is closed, the key is up and the recording ends, whatever happened. With a guard of its own, so also
 * when nothing else in here runs any more. It takes as long as the sound driver, for ever if that hangs: never on the
 * home thread, where the client would hang with it. */
static void stop_voice(void)
{
    static volatile LONG faulted, said;
    if (ends)
        return;
    vc_over();
    if (!oan_lib_gone()) { /* else host.c stops its streams, and a call only ends at the guard */
        oan_soft s __attribute__((cleanup(oan_soft_end)));
        if (oan_soft_begin_always(&s, &faulted) && oan_guard_mark(&s.g) == 0) {
            (void)oa_voice_loop(oan_session(), 0, NULL); /* oa_voice_stop leaves it running, over logins too */
            oa_ptt(oan_session(), 0, 0);
            oa_voice_stop(oan_session());
        }
    }
    if (InterlockedExchange(&said, 1) == 0)
        oan_log(TE(adapters_voice_log_stopped));
}

/* On the window's thread, once. */
static void window_stops(void)
{
    if (InterlockedExchange(&window_stopping, 1) != 0)
        return;
    stop_voice();
    InterlockedExchange(&window_stopped, 1); /* not before: the home thread takes it for done */
}

static DWORD WINAPI late_stop(void *arg)
{
    (void)arg;
    stop_voice();
    return 0;
}

int oan_voice_check(void)
{
    int c = oan_voice_condition();
    if (c != VOICE_BROKEN && c != VOICE_OFF)
        return 0;
    window_stops();
    return window_broken ? 2 : 1;
}

static int window_lives(void) { return window_thread != NULL && WaitForSingleObject(window_thread, 0) == WAIT_TIMEOUT; }

/* On the home thread, when voice is over: 1 when there is nothing more to do. The window's thread comes first; but it
 * may have ended, or not get to it, or hang in it. Then once more, for the home thread may have been in the middle of
 * starting a recording: on a thread of its own, because it waits for the first one as long as that takes. */
static int home_stops(void)
{
    static DWORD since;
    static int seen, done;
    if (done)
        return 1;
    if (!seen) {
        seen = 1;
        since = GetTickCount();
    }
    if (timer != 0 && !window_stopped && window_lives() && GetTickCount() - since < WINDOW_FIRST_MS)
        return 0; /* the timer looks again */
    done = 1;
    late_thread = CreateThread(NULL, 0, late_stop, NULL, 0, NULL);
    if (late_thread == NULL)
        oan_log(TE(adapters_voice_log_no_stop_thread), (unsigned)GetLastError());
    return 1;
}

/* ---- files --------------------------------------------------------------- */

/* malloc'd with a NUL behind it, or NULL. */
static char *read_file(const wchar_t *path, size_t max, size_t *n)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    LARGE_INTEGER size;
    char *p = NULL;
    DWORD got = 0;
    if (h == INVALID_HANDLE_VALUE)
        return NULL;
    if (GetFileSizeEx(h, &size) && size.QuadPart >= 0 && (ULONGLONG)size.QuadPart <= max && (p = malloc((size_t)size.QuadPart + 1u)) != NULL) {
        if (!ReadFile(h, p, (DWORD)size.QuadPart, &got, NULL)) {
            free(p);
            p = NULL;
        } else {
            p[got] = '\0';
        }
    }
    CloseHandle(h);
    *n = got;
    return p;
}

static wchar_t *place_file(const wchar_t *name)
{
    wchar_t *dir = oan_wide(oan_get_settings()->state_dir), *path = dir != NULL ? oan_join(dir, name) : NULL;
    free(dir);
    return path;
}

static void save(int now)
{
    static char text[VV_FILE_MAX]; /* the window's thread only */
    size_t n = vc_save(text, sizeof text, now);
    wchar_t *path, *fresh;
    HANDLE h;
    DWORD done = 0;
    if (n == 0)
        return;
    path = place_file(L"voice-window.txt");
    fresh = place_file(L"voice-window.new");
    if (path != NULL && fresh != NULL && (h = CreateFileW(fresh, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL)) != INVALID_HANDLE_VALUE) {
        BOOL ok = WriteFile(h, text, (DWORD)n, &done, NULL) && done == n;
        CloseHandle(h);
        if (!ok || !MoveFileExW(fresh, path, MOVEFILE_REPLACE_EXISTING))
            oan_log(TE(adapters_voice_log_settings_not_saved), (unsigned)GetLastError());
    }
    free(path);
    free(fresh);
}

const char *oan_voice_keys(void)
{
    static char keys[200];
    static FILETIME seen;
    static DWORD looked;
    static int once;
    const char *file = oan_get_settings()->voice_file;
    WIN32_FILE_ATTRIBUTE_DATA a;
    DWORD now = GetTickCount();
    wchar_t *path;
    if (file == NULL || (once && now - looked < 1000u))
        return keys;
    once = 1;
    looked = now;
    path = oan_wide(file);
    if (path != NULL && GetFileAttributesExW(path, GetFileExInfoStandard, &a) && CompareFileTime(&a.ftLastWriteTime, &seen) != 0) {
        size_t n = 0;
        char *p = read_file(path, 65536, &n);
        if (p != NULL) { /* else it is being written: next time */
            seen = a.ftLastWriteTime;
            vc_keys(p, n, keys, sizeof keys);
        }
        free(p);
    }
    free(path);
    return keys;
}

static int encode(void *e, const float *pcm, uint8_t out[VWAV_PACKET_MAX]) { return voice_encode(e, pcm, out); }

void oan_voice_recording(const wchar_t *path)
{
    size_t n = 0;
    char *name = oan_utf8(path), *file = read_file(path, VWAV_FILE_MAX, &n), why[400];
    voice_encoder *e = NULL;
    vwav w;
    vwav_recording r;
    int ok = 0;
    memset(&r, 0, sizeof r);
    (void)snprintf(why, sizeof why, "%s", T(adapters_voice_recording_unreadable));
    if (file != NULL && vwav_open(&w, file, n, why, sizeof why) == 0) {
        e = voice_encoder_new(16000, 5);
        ok = e != NULL && vwav_record(&w, encode, e, &r) == 0;
        if (!ok)
            (void)snprintf(why, sizeof why, "%s", T(adapters_voice_recording_not_prepared));
    }
    vc_atis_file(name != NULL ? name : "", ok ? &r : NULL, ok ? (w.samples + w.rate - 1u) / w.rate : 0, why);
    if (ok)
        oan_log(TE(adapters_voice_log_recording), (unsigned)w.frames);
    voice_encoder_free(e);
    free(file);
    free(name);
}

/* ---- the home thread ----------------------------------------------------- */

static void apply(void *arg)
{
    (void)arg;
    InterlockedExchange(&waking, 0);
    HOME_TRY {
        vc_apply();
    } HOME_END;
}

void vc_wake(void)
{
    if (InterlockedExchange(&waking, 1) == 0 && oan_post(apply, NULL) != 0)
        InterlockedExchange(&waking, 0); /* the timer does it, or the adapter is off */
}

static void end_timer(void)
{
    if (timer != 0)
        (void)KillTimer(NULL, timer);
    timer = 0;
}

static VOID CALLBACK on_timer(HWND h, UINT m, UINT_PTR id, DWORD t)
{
    static volatile LONG inside; /* the client may handle messages in what we call */
    (void)h;
    (void)m;
    (void)id;
    (void)t;
    if (InterlockedExchange(&inside, 1) != 0)
        return;
    HOME_TRY {
        client->poll();
        vc_apply();
    } HOME_END;
    InterlockedExchange(&inside, 0);
    if ((oan_voice_condition() == VOICE_BROKEN || oan_voice_condition() == VOICE_OFF) && home_stops())
        end_timer();
}

void oan_voice_begin(const oan_voice_client *c)
{
    if (InterlockedExchange(&begun, 1) != 0)
        return;
    client = c;
    HOME_TRY {
        oa_voice_config v;
        char why[400] = "";
        size_t n = 0;
        wchar_t *path = place_file(L"voice-window.txt");
        char *saved = path != NULL ? read_file(path, VV_FILE_MAX, &n) : NULL;
        memset(&v, 0, sizeof v);
        v.size = (uint32_t)sizeof v;
        v.mode = OA_VOICE_DEVICES;
        v.settings_file = oan_get_settings()->voice_file;
        if (oa_voice_start(oan_session(), &v, why, sizeof why) != 0) {
            if (why[0] == '\0')
                (void)snprintf(why, sizeof why, "%s", T(adapters_voice_state_not_started));
            oan_log(TE(adapters_voice_log_not_started), why);
        } else {
            oan_log(v.settings_file != NULL ? TE(adapters_voice_log_started) : TE(adapters_voice_log_started_no_settings));
        }
        vc_begin(c, oan_session(), saved != NULL ? saved : "", n, why);
        free(saved);
        free(path);
        timer = SetTimer(NULL, 0, POLL_MS, on_timer);
        if (timer == 0)
            oan_log(TE(adapters_voice_log_no_timer), (unsigned)GetLastError());
        window_thread = CreateThread(NULL, 0, oan_voicewin_thread, c->dark ? (void *)&broken : NULL, 0, NULL);
        if (window_thread == NULL)
            oan_log(TE(adapters_voice_log_no_window), (unsigned)GetLastError());
    } HOME_END;
}

void oan_voice_rows(const vl_row *r, size_t n, uint32_t primary, int anywhere)
{
    HOME_TRY {
        if (begun)
            vc_rows(r, n, primary, anywhere);
    } HOME_END;
}

void oan_voice_event(const oa_event *ev)
{
    HOME_TRY {
        if (begun)
            vc_event(ev);
    } HOME_END;
}

uint32_t oan_voice_freqs(uint32_t primary, uint32_t out[VL_FREQS])
{
    volatile uint32_t n = 0;
    HOME_TRY {
        if (begun)
            n = vc_freqs(primary, out);
    } HOME_END;
    if (n == 0) {
        memset(out, 0, VL_FREQS * sizeof out[0]);
        out[0] = primary;
        n = primary != 0;
    }
    return n;
}

void oan_voice_talkers(int row, char *out, size_t cap)
{
    volatile int done = 0;
    HOME_TRY {
        if (begun) {
            vc_talkers(row, out, cap);
            done = 1;
        }
    } HOME_END;
    if (!done)
        out[0] = '\0';
}

void oan_voice_off(void)
{
    if (!begun)
        return;
    if (home_stops()) /* else the timer looks again */
        end_timer();
}

void oan_voice_end(void)
{
    HANDLE t[2];
    DWORD n = 0;
    int i;
    InterlockedExchange(&ends, 1);
    if (!begun)
        return;
    if (window_thread != NULL)
        t[n++] = window_thread;
    if (late_thread != NULL)
        t[n++] = late_thread;
    for (i = 0; n > 0 && i < (int)(END_MS / 50u); i++) { /* again and again: a dialog of its may take the first one */
        oan_voicewin_close();
        if (WaitForMultipleObjects(n, t, TRUE, 50) == WAIT_OBJECT_0)
            return;
    }
    if (n > 0)
        oan_log(TE(adapters_voice_log_window_stays));
}

/* ---- the window's thread ------------------------------------------------- */

void oan_voice_tick(void)
{
    static int in_front = -1;
    int c = oan_voice_condition(), front;
    DWORD pid = 0;
    if (c == VOICE_ENDS) {
        save(1);
        return;
    }
    if (c != VOICE_RUNS) {
        window_stops();
        return;
    }
    (void)GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    front = pid == GetCurrentProcessId();
    if (front != in_front) {
        in_front = front;
        oa_voice_focus(oan_session(), front);
    }
    save(0);
}

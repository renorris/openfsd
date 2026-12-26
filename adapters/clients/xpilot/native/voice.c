/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice in the client: what it asks of its own voice library is answered by ours (talk.c), so its sound page, its lamps, the
 * switches beside the radios and the values it sets in the simulator go on working. Its library itself never opens a
 * microphone or a headset here, never connects and never gets the account: those of its functions are gates without a
 * way back. Everything is on the client's main thread, but for the list of devices.
 *
 * All of it is found first and compared (match.c). If that fails, none of this is hooked, and the adapter runs as it
 * does on a network without voice. */
#include "xp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "guard.h"
#include "match.h"
#include "talk.h"
#include "text/xpilot.h"
#include "ui.h"

#include "voice_302.inc"

static int g_have;            /* the places are found and hooked */
static void *g_object;        /* the client's voice object, from its first "connected" on */
static void (*f_ends)(void *);

/* ---- its library's functions ------------------------------------------------ */

typedef struct { union { char in[16]; const char *p; } s; uint64_t n, cap; } cppstr; /* std::string of its compiler */
XP_CHECK(cppstr, sizeof(cppstr) == 32 && offsetof(cppstr, n) == 16);

static double (*o_level)(void *);
static uint8_t (*o_heard)(void *, uint32_t);
static void (*o_opened)(void *);
static void (*o_closed)(void *);
static void (*o_mic)(void *, cppstr *);
static void (*o_headset)(void *, cppstr *);
static void (*o_speaker)(void *, cppstr *);
static void (*o_gain)(void *, uint32_t, float);
static void (*o_effects)(void *, uint8_t);
static void (*o_squelch)(void *, uint8_t);
static void (*o_micvol)(void *, float);
static void (*o_onheadset)(void *, uint32_t, uint8_t);
static void (*o_tune)(void *, uint32_t, uint32_t);
static void (*o_transmit)(void *, uint32_t);

/* Gates. The second of each pair is for the time after a fault: it does the same nothing. */
static uint8_t h_connect(void *lib) { (void)lib; return 0; }
static uint8_t r_connect(void *lib) { (void)lib; return 0; }
static void h_account(void *lib, const cppstr *id, const cppstr *password) { (void)lib; (void)id; (void)password; }
static void r_account(void *lib, const cppstr *id, const cppstr *password) { (void)lib; (void)id; (void)password; }
static void h_start(void *lib) { (void)lib; }
static void r_start(void *lib) { (void)lib; }
static void h_start_mic(void *lib) { (void)lib; }
static void h_start_headset(void *lib) { (void)lib; }
static void h_start_speaker(void *lib) { (void)lib; }
static void r_key(void *lib, uint8_t down) { (void)lib; (void)down; }
static void h_key(void *lib, uint8_t down)
{
    (void)lib;
    OAN_TRY {
        if (down)
            fault_at("key");
        talk_key(down, clock_s());
    } OAN_END;
}

static void device(int which, const cppstr *s)
{
    OAN_TRY {
        if (s->n < 4096)
            talk_device(which, s->cap > 15 ? s->s.p : s->s.in, (size_t)s->n);
    } OAN_END;
}
static void h_mic(void *lib, cppstr *name) { device(TALK_INPUT, name); o_mic(lib, name); } /* which frees it */
static void h_headset(void *lib, cppstr *name) { device(TALK_HEADSET, name); o_headset(lib, name); }
static void h_speaker(void *lib, cppstr *name) { device(TALK_SPEAKER, name); o_speaker(lib, name); }
static void h_gain(void *lib, uint32_t radio, float gain)
{
    OAN_TRY { talk_gain(radio, gain); } OAN_END;
    o_gain(lib, radio, gain);
}
static void h_effects(void *lib, uint8_t on)
{
    OAN_TRY { talk_effects(on); } OAN_END;
    o_effects(lib, on);
}
static void h_squelch(void *lib, uint8_t on)
{
    OAN_TRY { talk_squelch(on); } OAN_END;
    o_squelch(lib, on);
}
static void h_micvol(void *lib, float db)
{
    OAN_TRY { talk_mic(db); } OAN_END;
    o_micvol(lib, db);
}
static void h_onheadset(void *lib, uint32_t radio, uint8_t on)
{
    OAN_TRY { talk_on_headset(radio, on); } OAN_END;
    o_onheadset(lib, radio, on);
}
static void h_tune(void *lib, uint32_t radio, uint32_t hz)
{
    OAN_TRY { talk_tune(radio, hz); } OAN_END;
    o_tune(lib, radio, hz);
}
static void h_transmit(void *lib, uint32_t radio)
{
    OAN_TRY { talk_transmit(radio); } OAN_END;
    o_transmit(lib, radio);
}
static void h_opened(void *object)
{
    OAN_TRY { talk_page(1, clock_s()); } OAN_END;
    o_opened(object); /* it lists the devices twice a second while the page is there */
}
static void h_closed(void *object)
{
    OAN_TRY { talk_page(0, clock_s()); } OAN_END;
    o_closed(object);
}
static uint8_t h_heard(void *lib, uint32_t radio)
{
    volatile uint8_t on = 0;
    OAN_TRY {
        on = (uint8_t)talk_heard(radio);
    } OAN_END;
    (void)lib;
    return on;
}
static void look_at_file(double now);
/* The client asks a hundred times a second for as long as it runs, connected or not: that is the clock of talk.c. */
static double h_level(void *lib)
{
    volatile double v = 0;
    (void)lib;
    OAN_TRY {
        double now = clock_s();
        look_at_file(now);
        talk_tick(now);
        v = talk_level();
    } OAN_END;
    return v;
}

/* All of them were found and compared by now: only where to hook. */
#define VGATE(id, plain, fn, no) \
    {plain, NULL, 1u, P_##id, E_##id, NULL, OAN_HOOK_INLINE, (oan_fn)(fn), NULL, OAN_GATE, (oan_fn)(no), NULL}
#define VPASS(id, plain, fn) \
    {plain, NULL, 1u, P_##id, E_##id, NULL, OAN_HOOK_INLINE, (oan_fn)(fn), &o_##id, OAN_PASS, NULL, NULL}
static const oan_target HOOKS[] = {
    VGATE(connect, "voice library: login", h_connect, r_connect),
    VGATE(account, "voice library: account", h_account, r_account),
    VGATE(start, "voice library: sound on", h_start, r_start),
    VGATE(start_mic, "voice library: microphone on", h_start_mic, r_start),
    VGATE(start_headset, "voice library: headset on", h_start_headset, r_start),
    VGATE(start_speaker, "voice library: speaker on", h_start_speaker, r_start),
    VGATE(key, "voice library: key", h_key, r_key),
    VPASS(mic, "voice library: microphone chosen", h_mic),
    VPASS(headset, "voice library: headset chosen", h_headset),
    VPASS(speaker, "voice library: speaker chosen", h_speaker),
    VPASS(gain, "voice library: radio volume", h_gain),
    VPASS(effects, "voice library: radio effects", h_effects),
    VPASS(squelch, "voice library: HF squelch", h_squelch),
    VPASS(micvol, "voice library: microphone volume", h_micvol),
    VPASS(onheadset, "voice library: headset or speaker", h_onheadset),
    VPASS(tune, "voice library: radio tuned", h_tune),
    VPASS(transmit, "voice library: radio that transmits", h_transmit),
    VPASS(level, "voice library: microphone level", h_level),
    VPASS(heard, "voice library: radio heard", h_heard),
    VPASS(opened, "voice: sound page opened", h_opened),
    VPASS(closed, "voice: sound page closed", h_closed),
};

/* ---- setting up --------------------------------------------------------------- */

static uint64_t place(void *ud, const char *name) { (void)ud; return (uint64_t)(uintptr_t)oan_address(name); }
static const uint8_t *program(void *ud, uint64_t va, size_t n)
{
    const uint8_t *base = (const uint8_t *)GetModuleHandleW(NULL);
    LONG pe;
    DWORD size;
    (void)ud;
    memcpy(&pe, base + 0x3c, sizeof pe);
    memcpy(&size, base + pe + 24 + 56, sizeof size);
    return va >= (uintptr_t)base && va - (uintptr_t)base < size && n <= size - (size_t)(va - (uintptr_t)base) ? (const uint8_t *)(uintptr_t)va : NULL;
}
static WCHAR g_file[600];
void voice_prepare(void)
{
    static const voice_env env = {NULL, place, program};
    const char *file = oan_get_settings()->voice_file;
    char why[200] = TE(xpilot_voice_log_place_missing);
    void *ends;
    if (oan_hooks_add(VOICE_FOUND, VOICE_NFOUND) != 0 || voice_match(&env, why, sizeof why) != 0) {
        oan_log(TE(xpilot_voice_log_without), why);
        return;
    }
    if (oan_hooks_add(HOOKS, sizeof HOOKS / sizeof HOOKS[0]) != 0)
        return; /* a gate that cannot be placed: the client does not start */
    ends = oan_address("voice ends");
    memcpy(&f_ends, &ends, sizeof f_ends);
    if (file != NULL && MultiByteToWideChar(CP_UTF8, 0, file, -1, g_file, sizeof g_file / sizeof g_file[0]) <= 0)
        g_file[0] = 0;
    g_have = 1;
    talk_begin(oan_session(), file);
    oan_log(TE(xpilot_voice_log_places), (unsigned)(VOICE_NFOUND / 2), (unsigned)(sizeof HOOKS / sizeof HOOKS[0]));
}
int voice_there(void) { return g_have; }
/* The library reads the file by itself; what is only in it counts for us too (talk.h). */
static void look_at_file(double now)
{
    static double due;
    static FILETIME was;
    WIN32_FILE_ATTRIBUTE_DATA a;
    char *text = NULL;
    size_t n = 0;
    if (g_file[0] == 0 || now < due)
        return;
    due = now + 1;
    if (!GetFileAttributesExW(g_file, GetFileExInfoStandard, &a) || CompareFileTime(&a.ftLastWriteTime, &was) == 0)
        return;
    if (store_read(g_file, 1 << 16, &text, &n) == 1) {
        was = a.ftLastWriteTime;
        talk_file(text, n, now);
        free(text);
    }
}

/* ---- the connection ------------------------------------------------------------ */

void voice_online(void *object, int allowed)
{
    g_object = object;
    if (g_have)
        talk_session(1, allowed, clock_s());
}
void voice_offline(void)
{
    if (g_have)
        talk_session(0, 0, clock_s());
}
void voice_lost(void) { talk_lost(); }
void voice_sim_lost(void) { talk_key_lost(); }
void voice_event(const oa_event *ev) { if (g_have) talk_event(ev, clock_s()); }
void voice_window(void) { talk_show_again(); }
void voice_end(void) /* also when the adapter is off */
{
    OAN_TRY_ALWAYS { talk_end(!oan_lib_gone()); } OAN_END;
}

/* ---- what talk.c wants done ------------------------------------------------------ */

/* The client's own "connected" with voice, and "disconnected". The first begins its two timers, one that tells the radios
 * every five seconds and one that asks twenty times a second who is heard; the login in it meets the gates. */
void talk_client(int up)
{
    if (g_object == NULL)
        return;
    if (up) {
        qstr callsign = qs(g_callsign);
        o_voice_up(g_object, &callsign, 1); /* and frees it */
    } else
        f_ends(g_object);
}
void talk_show(int voice, uint32_t transmitting, int page, const char *text) { ui_voice(voice, transmitting, page, text); }
void talk_say(int error, const char *text)
{
    char t[1200];
    oan_clean_text(text, t, sizeof t, 600);
    oan_log(TE(xpilot_voice_log_said), t);
    note(error ? MSG_ERROR : MSG_INFO, t);
}
void talk_log(const char *text) { oan_log("%s", text); }

/* A sound driver can take seconds to say what it has: not on the client's main thread. */
enum { MOST = 64 };
typedef struct { size_t n; oa_audio_device d[MOST]; } devices;
static void listed(void *arg)
{
    devices *l = arg;
    talk_devices(l->d, l->n, clock_s());
    free(l);
}
static DWORD WINAPI list_thread(void *arg)
{
    devices *l = arg;
    OAN_TRY {
        size_t n = oa_voice_devices(NULL, l->d, MOST);
        l->n = n < MOST ? n : MOST;
    } OAN_END;
    if (oan_post(listed, l) != 0)
        free(l);
    return 0;
}
void talk_ask_devices(void)
{
    devices *l = calloc(1, sizeof *l);
    HANDLE t = l != NULL ? CreateThread(NULL, 0, list_thread, l, 0, NULL) : NULL;
    if (t != NULL)
        CloseHandle(t);
    else
        free(l); /* talk.c goes on without it after a while */
}

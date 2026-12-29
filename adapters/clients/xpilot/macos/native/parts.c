/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the glue calls, through P/Invoke, of the parts in C that both xPilots share (../../native/): the plug-in in the
 * simulator moves aircraft in the same way (follow.c, ground.c), and voice follows the same rules (talk.c). */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "adapter/adapter.h"
#include "core/buf.h"
#include "core/text.h"
#include "core/thread.h"
#include "coreclr.h"

#include "conf.h"
#include "follow.h"
#include "ground.h"
#include "talk.h"

/* ---- the language ----------------------------------------------------------- */

OCR_API void xp_language(const char *tag) { text_lang_set(text_lang_find(tag)); }

/* ---- how one aircraft moves --------------------------------------------------- */

typedef struct {
    follow f;
    f_ground g;
    double alt_ft, vu;
} air;

/* One update for the plug-in, in its own units: feet, m/s, and rad/s with its signs. As Parts.cs has it. */
typedef struct {
    double lat, lon, alt_ft, agl_ft, pitch, heading, bank;
    double east, up, north, turn_pitch, turn_heading, turn_bank;
    int32_t down, still;
} motion;

OCR_API void *xp_air_new(void) { return calloc(1, sizeof(air)); }
OCR_API void xp_air_free(void *a) { free(a); }
/* It is going to be made anew: on the ground from the first frame on, if it is. */
OCR_API void xp_air_reset(void *of)
{
    air *a = of;
    a->g.early = a->g.down = 0;
    a->g.more = a->g.back = 0;
    a->g.agl = 1000;
}
/* Before every xp_air_move of the same moment. 1: the plug-in is told that it is on the ground. */
OCR_API int xp_air_ground(void *of, double now, const char *type, const oa_pose *o)
{
    air *a = of;
    a->alt_ft = o->alt_ft;
    a->vu = o->vu;
    (void)ground_step(&a->g, now, type, o->on_ground, o->have_ground, o->alt_ft - o->ground_alt_ft, o->gs_kt, &a->alt_ft, &a->vu);
    return a->g.down;
}
/* next: s to the next update. frame: s, of the simulator. first: the plug-in may not have drawn it yet. */
OCR_API void xp_air_move(void *of, double now, double next, double frame, int first, const oa_pose *o, motion *m)
{
    air *a = of;
    f_pose x;
    f_vel v;
    x.lat = o->lat; x.lon = o->lon; x.alt_ft = a->alt_ft;
    x.pitch = o->pitch; x.bank = o->bank; x.heading = o->heading;
    x.vn = o->vn; x.ve = o->ve; x.vu = a->vu;
    x.pitch_rate = o->pitch_rate; x.bank_rate = o->bank_rate; x.yaw_rate = o->yaw_rate;
    if (first) {
        f_pose p0 = x;
        follow_start(&a->f, now, next, frame, &p0, &x, &v);
    } else {
        /* The plug-in takes an update between two frames and draws the first one a whole frame's way on. */
        follow_shift(&x, -frame / 2);
        follow_step(&a->f, now, next, &x, &v);
    }
    memset(m, 0, sizeof *m);
    m->lat = x.lat;
    m->lon = x.lon;
    m->alt_ft = x.alt_ft;
    m->agl_ft = a->g.agl; /* the plug-in knows the ground here itself (ground.h) */
    m->pitch = x.pitch;
    m->heading = x.heading;
    m->bank = x.bank;
    m->east = v.vx;
    m->up = v.vy;
    m->north = v.vz;
    m->turn_pitch = -v.rp;
    m->turn_heading = v.ry;
    m->turn_bank = -v.rr;
    m->down = a->g.down;
    m->still = fabs(o->vn) + fabs(o->ve) + fabs(o->vu) < 0.02 && fabs(o->pitch_rate) + fabs(o->bank_rate) + fabs(o->yaw_rate) < 0.02;
}

/* ---- voice -------------------------------------------------------------------- *
 * talk.h wants one thread. The glue holds one lock around every call here, and what comes back (calls) is only noted
 * there and done after it. */

typedef struct {
    void (*client)(int up);
    void (*show)(int voice, uint32_t transmitting, int page, const char *text);
    void (*say)(int error, const char *text);
    void (*log)(const char *text);
    void (*ask_devices)(void);
} calls;
static calls g_calls;
static char g_file[1024];

void talk_client(int up) { g_calls.client(up); }
void talk_show(int voice, uint32_t transmitting, int page, const char *text) { g_calls.show(voice, transmitting, page, text); }
void talk_say(int error, const char *text) { g_calls.say(error, text); }
void talk_log(const char *text) { g_calls.log(text); }
void talk_ask_devices(void) { g_calls.ask_devices(); }

OCR_API void xp_talk_begin(oa *k, const char *file, const calls *c)
{
    g_calls = *c;
    (void)snprintf(g_file, sizeof g_file, "%s", file != NULL ? file : "");
    talk_begin(k, g_file[0] != 0 ? g_file : NULL);
    talk_volume_as_given(1); /* xPilot 4 brings voices to a level of its own, as the library does: no table */
}
OCR_API void xp_talk_end(void) { talk_end(1); }
OCR_API void xp_talk_session(int online, int allowed, double now) { talk_session(online, allowed, now); }
OCR_API void xp_talk_page(int open, double now) { talk_page(open, now); }
OCR_API void xp_talk_tune(uint32_t radio, uint32_t hz) { talk_tune(radio, hz); }
OCR_API void xp_talk_transmit(uint32_t radio) { talk_transmit(radio); }
OCR_API void xp_talk_gain(uint32_t radio, float gain) { talk_gain(radio, gain); }
OCR_API void xp_talk_on_headset(uint32_t radio, int on) { talk_on_headset(radio, on); }
OCR_API void xp_talk_mic(float gain) { talk_mic(gain > 0 ? 20 * log10f(gain) : -60); }
OCR_API void xp_talk_effects(int on) { talk_effects(on); }
OCR_API void xp_talk_squelch(int on) { talk_squelch(on); }
OCR_API void xp_talk_device(int which, const char *name) { talk_device(which, name, strlen(name)); }
OCR_API void xp_talk_key(int down, double now) { talk_key(down, now); }
OCR_API void xp_talk_key_lost(void) { talk_key_lost(); }
OCR_API void xp_talk_lost(void) { talk_lost(); }
OCR_API void xp_talk_file(const char *text, size_t n, double now) { talk_file(text, n, now); }
OCR_API void xp_talk_show_again(void) { talk_show_again(); }
OCR_API void xp_talk_tick(double now) { talk_tick(now); }
OCR_API int xp_talk_heard(uint32_t radio) { return talk_heard(radio); }
OCR_API double xp_talk_level(void) { return talk_level(); }
OCR_API void xp_talk_event(int type, double now)
{
    oa_event ev;
    memset(&ev, 0, sizeof ev);
    ev.size = sizeof ev;
    ev.type = type;
    talk_event(&ev, now);
}

/* The sound devices, as talk.c and the client's lists want them. A driver can take seconds: on a thread that may wait. */
enum { MOST = 64 };
typedef struct {
    size_t n;
    oa_audio_device d[MOST];
} devices;
OCR_API void *xp_devices_new(void)
{
    devices *l = calloc(1, sizeof *l);
    if (l != NULL) {
        size_t n = oa_voice_devices(NULL, l->d, MOST);
        l->n = n < MOST ? n : MOST;
    }
    return l;
}
OCR_API void xp_devices_free(void *l) { free(l); }
OCR_API int xp_devices_count(const void *l) { return l != NULL ? (int)((const devices *)l)->n : 0; }
OCR_API const oa_audio_device *xp_devices_at(const void *l, int i) { return &((const devices *)l)->d[i]; }
OCR_API void xp_talk_devices(const void *l, double now) { talk_devices(((const devices *)l)->d, ((const devices *)l)->n, now); }

/* ---- the client's settings file --------------------------------------------------- */

/* Settings that say something about this computer or the user's taste. The account, the name and the home airport are
 * not among them: their values are skipped, never copied or decoded. */
static const char *const KEEP[] = {
    "recentConnection", "notificationSoundsAudioDeviceId", "alertPrivateMessage", "alertRadioMessage", "alertDirectRadioMessage",
    "alertNetworkBroadcast", "alertSelcalNotification", "alertDisconnected", "automaticModeC", "keepVisible", "mainWindowPosition",
    "audioBackend", "captureDeviceId", "headsetDeviceId", "speakerDeviceId", "splitAudioChannels", "hfSquelchEnabled",
    "disableAudioEffects", "incomingAgcEnabled", "com1OnHeadset", "com2OnHeadset", "com1Volume", "com2Volume", "microphoneGain",
    "xplaneAddress", "portNumber", "visualMachines", "messagesFontFamily", "messagesFontSize", "controllerListFontFamily",
    "controllerListFontSize", "serverMessageColor", "incomingPrivateMessageColor", "outgoingPrivateMessageColor",
    "incomingRadioPrimaryMessageColor", "incomingRadioSecondaryMessageColor", "outgoingRadioMessageColor", "broadcastMessageColor",
    "wallopMessageColor", "infoMessageColor", "notesMessageColor", "warningMessageColor", "errorMessageColor", "releaseChannel",
};
/* 1: `to` has what KEEP names of `from`; 0: there is no `from`; -1: it cannot be read, or `to` not written. */
OCR_API int xp_settings_take(const char *from, const char *to)
{
    FILE *f = fopen(from, "rb");
    char *in, tmp[1100];
    size_t n;
    buf out;
    int ok;
    if (f == NULL)
        return errno == ENOENT ? 0 : -1;
    in = malloc(CONF_MAX + 1);
    n = in != NULL ? fread(in, 1, CONF_MAX + 1, f) : 0;
    (void)fclose(f);
    buf_init(&out, CONF_MAX + 4096);
    ok = n > 0 && n <= CONF_MAX && conf_pick(in, n, KEEP, sizeof KEEP / sizeof KEEP[0], &out) &&
         (size_t)snprintf(tmp, sizeof tmp, "%s.new", to) < sizeof tmp && (f = fopen(tmp, "wb")) != NULL;
    if (ok) {
        ok = fwrite(out.p, 1, out.len, f) == out.len;
        ok = fclose(f) == 0 && ok && file_replace(tmp, to) == 0;
    }
    if (in != NULL)
        memset(in, 0, n);
    free(in);
    buf_free(&out);
    return ok ? 1 : -1;
}

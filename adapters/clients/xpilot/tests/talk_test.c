/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice between the client and the adapter library (native/talk.c), with a library and a client that are played here:
 * the key, retuning, volumes, devices, a network without voice, faults, and any order of everything.
 *   talk_test */
#include "../native/talk.h"
#include "core/text.h"
#include "text/xpilot.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int bad;
#define OK(c) do { if (!(c)) { printf("FAILED line %d: %s\n", __LINE__, #c); bad++; } } while (0)

/* ---- the library ------------------------------------------------------------- */

static struct {
    int started, starts, stops, refuse, sets, tunes, keys, key, after_end, ended;
    int state, offered, problems;
    uint32_t seconds, receiving, transmitting;
    float level;
    char who[2][16], text[100], input[256], headset[256], speaker[256], file[64];
    oa_voice_config cfg;
    oa_voice_settings s;
    oa_radios r;
} L;
static oa *const K = (oa *)&L;
static void call(void) { if (L.ended) L.after_end++; }
int oa_voice_start(oa *k, const oa_voice_config *c, char *err, size_t cap)
{
    call();
    OK(k == K && !L.started && c->size == sizeof *c);
    if (L.refuse) { snprintf(err, cap, "out of memory"); return -1; }
    L.cfg = *c;
    snprintf(L.file, sizeof L.file, "%s", c->settings_file ? c->settings_file : "");
    L.started = 1;
    L.starts++;
    return 0;
}
void oa_voice_stop(oa *k) { (void)k; call(); if (L.started) L.stops++; L.started = 0; L.key = 0; } /* also when it was not started */
int oa_set_radios(oa *k, const oa_radios *r) { (void)k; call(); OK(r->size == sizeof *r && r->n <= 2); L.r = *r; L.tunes++; return 0; }
void oa_ptt(oa *k, uint32_t radios, int on) { (void)k; call(); OK(radios == 0); if (on) OK(L.started); L.key = on; L.keys++; }
void oa_voice_settings_init(oa_voice_settings *s)
{
    uint32_t n = s->size;
    memset(s, 0, sizeof *s);
    s->size = n;
    s->mic_volume = s->headset_volume = s->speaker_volume = 1;
    s->auto_gain = s->effects = s->hf_squelch = 1;
}
int oa_voice_set(oa *k, const oa_voice_settings *s)
{
    const char *id[] = {s->input, s->headset, s->speaker};
    size_t w, i;
    (void)k; call();
    for (w = 0; w < 3; w++) /* as the library: one bad name, and it takes nothing */
        for (i = 0; id[w][i]; i++)
            if (id[w][i] <= 0x20 || id[w][i] >= 0x7f || id[w][i] == ';' || id[w][i] == '"')
                return -1;
    L.s = *s;
    snprintf(L.input, sizeof L.input, "%s", s->input);
    snprintf(L.headset, sizeof L.headset, "%s", s->headset);
    snprintf(L.speaker, sizeof L.speaker, "%s", s->speaker);
    L.sets++;
    return 0;
}
void oa_get_voice_status(oa *k, oa_voice_status *o)
{
    int i;
    (void)k; call();
    memset(o, 0, sizeof *o);
    o->size = sizeof *o;
    o->state = L.started ? L.state : OA_VOICE_STOPPED;
    o->offered = L.offered;
    o->problems = L.started ? L.problems : 0;
    o->seconds = L.seconds;
    o->receiving = L.started ? L.receiving : 0;
    o->transmitting = L.started && L.key && L.state == OA_VOICE_READY ? L.transmitting : 0;
    o->mic_level = L.started ? L.level : 0;
    snprintf(o->text, sizeof o->text, "%s", L.text);
    for (i = 0; i < 2; i++) snprintf(o->radio[i].callsign, 16, "%s", L.who[i]);
}

/* ---- the client --------------------------------------------------------------- */

static struct { int up, ups, downs, voice, page, shows, says, errors, asks; uint32_t tx; char text[400], said[700]; } C;
void talk_client(int up) { OK(up != C.up); C.up = up; if (up) C.ups++; else C.downs++; }
void talk_show(int voice, uint32_t tx, int page, const char *text) { C.voice = voice; C.tx = tx; C.page = page; C.shows++; snprintf(C.text, sizeof C.text, "%s", text); }
void talk_say(int error, const char *text) { C.says++; C.errors += error; snprintf(C.said, sizeof C.said, "%s", text); }
void talk_log(const char *text) { (void)text; }
void talk_ask_devices(void) { C.asks++; }

static int said(const char *text) { return strcmp(C.said, text) == 0; }
static int shows(const char *text) { return strcmp(C.text, text) == 0; }

static double t;
static void run(double s) { double end = t + s; while (t < end) { t += 0.01; talk_tick(t); } }
static void hold(double s) { double end = t + s, next = t; while (t < end) { if (t >= next) { talk_key(1, t); next += 1 / 15.0; } t += 0.01; talk_tick(t); } }
static void device(int w, const char *n) { talk_device(w, n, strlen(n)); }
static oa_audio_device D[6];
static size_t dev(size_t i, const char *id, const char *name, int input, int def)
{
    memset(&D[i], 0, sizeof D[i]);
    snprintf(D[i].id, sizeof D[i].id, "%s", id);
    snprintf(D[i].name, sizeof D[i].name, "%s", name);
    D[i].input = input;
    D[i].is_default = def;
    return i + 1;
}
static size_t all_devices(void)
{
    dev(0, "w:mic", "Mic (USB)", 1, 0); dev(1, "w:cam", "Webcam", 1, 1); dev(2, "w:hs", "Headset (USB)", 0, 0);
    return dev(3, "w:sp", "Speakers", 0, 1);
}
/* As the client begins: its settings come before there is a session. */
static void begin(const char *file)
{
    memset(&L, 0, sizeof L);
    memset(&C, 0, sizeof C);
    L.offered = -1;
    L.state = OA_VOICE_OFFLINE;
    L.transmitting = 1;
    t += 100;
    talk_begin(K, file);
    talk_effects(1); talk_squelch(1);
    device(TALK_INPUT, "Mic (USB)"); device(TALK_SPEAKER, "Speakers"); device(TALK_HEADSET, "Headset (USB)");
    talk_on_headset(0, 1); talk_on_headset(1, 1);
    talk_mic(0); talk_gain(0, 1); talk_gain(1, 0.5f);
    talk_tune(0, 118605000); talk_tune(1, 0);
    talk_transmit(0);
    run(1);
}
/* The client's own sound and ours, measured with the same speech (-20 dBFS) in LUFS: we are as loud, within 1 dB up to
 * 40 % of the slider and within 2 dB at 50 %, where it stands at first. Above that never louder than the client, and
 * never by more than 7.5 dB: that keeps one talker below the limiter. The slider's gain is 1 - sqrt(1 - v^2). */
static void loudness(void)
{
    static const struct { int percent; uint32_t khz; float lufs; } M[] = {
        {10, 118605, -40.9f}, {20, 118605, -29.2f}, {30, 118605, -23.2f}, {40, 118605, -19.7f}, {50, 118605, -17.6f},
        {60, 118605, -16.2f}, {70, 118605, -15.1f}, {80, 118605, -14.3f}, {90, 118605, -13.5f}, {100, 118605, -12.4f},
        {10, 8891, -54.9f}, {25, 8891, -38.9f}, {50, 8891, -27.0f}, {75, 8891, -20.9f}, {100, 8891, -16.2f}};
    float was = 0, v, x;
    size_t i;
    int p;
    for (i = 0; i < sizeof M / sizeof *M; i++) {
        v = (float)M[i].percent / 100;
        x = 20 * log10f(talk_volume(1 - sqrtf(1 - v * v), M[i].khz, 1)) + (M[i].khz < 30000 ? -25.7f : -24.6f);
        OK(x < M[i].lufs + 1 && (M[i].percent > 50 || x > M[i].lufs - (M[i].percent < 50 ? 1 : 2)));
    }
    for (p = 1; p <= 1000; p++) { /* always louder, no jumps, below the ceiling */
        x = talk_volume((float)p / 1000, 118605, 1);
        OK(x > was && x < 2.4f && (p < 20 || x < was * 1.12f));
        was = x;
    }
    OK(talk_volume(0, 118605, 1) <= 0 && talk_volume(-1, 118605, 1) <= 0 && talk_volume(NAN, 8891, 1) <= 0 && talk_volume(1e-9f, 8891, 1) < 1e-6f);
    OK(talk_volume(4, 118605, 1) < 2.4f && fabsf(talk_volume(0.134f, 8891, 0) - 0.134f) < 1e-6f);
}
static void online(void)
{
    L.offered = 1;
    L.state = OA_VOICE_READY;
    talk_session(1, 1, t);
    talk_devices(D, all_devices(), t);
    run(0.1);
}

static void test_start(void)
{
    begin(NULL);
    OK(L.starts == 0 && C.ups == 0); /* no microphone for a program that only stands there */
    OK(C.voice == 1 && C.page == 1);
    talk_key(1, t); /* nobody is connected */
    OK(L.keys == 0 && C.says == 0);
    run(2); /* and the simulator is gone: nothing is said about a key that nobody holds */
    L.offered = 1;
    L.state = OA_VOICE_OFFLINE;
    talk_session(1, 1, t);
    run(0.5);
    OK(L.starts == 0 && C.asks == 1 && !C.up); /* first which device is meant: no other one is opened */
    talk_devices(D, all_devices(), t);
    OK(L.started && L.cfg.mode == OA_VOICE_DEVICES && L.cfg.client_ptt == 1 && L.cfg.settings_file == NULL);
    OK(strcmp(L.input, "w:mic") == 0 && strcmp(L.headset, "w:hs") == 0 && strcmp(L.speaker, "w:sp") == 0);
    OK(L.r.n == 1 && L.r.radio[0].index == 0 && L.r.radio[0].freq_khz == 118605 && L.r.radio[0].rx && L.r.radio[0].tx);
    OK(!C.up); /* ours is not there yet */
    L.state = OA_VOICE_READY;
    run(0.1);
    OK(C.up && C.ups == 1 && said(T(xpilot_voice_on)) && shows(T(xpilot_voice_state_on)));
    talk_session(0, 0, t);
    OK(!L.started && L.stops == 1 && !C.up && C.downs == 1 && C.text[0] == 0);
    run(2);
    OK(L.starts == 1);
    /* the list never comes */
    begin(NULL);
    L.offered = 1; L.state = OA_VOICE_READY;
    talk_session(1, 1, t);
    run(5);
    OK(L.starts == 0);
    run(2);
    OK(L.starts == 1 && L.input[0] == 0);
    talk_session(0, 0, t);
}
static void test_none(void)
{
    begin(NULL);
    L.offered = 0; L.state = OA_VOICE_NONE;
    talk_session(1, 1, t);
    run(1);
    OK(L.starts == 0 && !C.up && C.voice == 0 && C.page == 0 && shows(T(xpilot_voice_state_none)));
    hold(1);
    OK(L.keys == 0 && C.says == 0); /* the window says it */
    talk_page(1, t); run(1);
    OK(L.starts == 0);
    OK(!talk_heard(0) && talk_level() <= 0);
    L.offered = 1; L.state = OA_VOICE_READY; /* the server was updated meanwhile */
    run(0.1);
    talk_devices(D, all_devices(), t);
    OK(L.started && C.up && C.voice == 1);
    talk_session(0, 0, t);
    /* it was not known at first */
    begin(NULL);
    L.offered = -1; L.state = OA_VOICE_NONE;
    talk_session(1, 1, t);
    talk_devices(D, all_devices(), t);
    OK(L.started && !C.up);
    L.offered = 0;
    run(0.1);
    OK(!L.started && C.voice == 0);
    talk_session(0, 0, t);
    /* tower view */
    begin(NULL);
    L.offered = 1; L.state = OA_VOICE_READY;
    talk_session(1, 0, t);
    run(1);
    hold(0.5);
    OK(L.starts == 0 && !C.up && L.keys == 0 && C.says == 1);
    talk_session(0, 0, t);
}
static void test_key(void)
{
    int n;
    begin(NULL); online();
    talk_key(0, t); talk_key(0, t);
    OK(L.keys == 0);
    hold(3);
    OK(L.keys == 1 && L.key == 1 && C.tx == 1); /* fifteen repeats a second are one press */
    talk_key(0, t); talk_key(0, t);
    run(0.1);
    OK(L.keys == 2 && L.key == 0 && C.tx == 0);
    hold(0.5); run(1);
    OK(L.key == 1); /* a simulator that stands still for a moment */
    run(1);
    OK(L.key == 0); /* or for good */
    hold(0.2);
    OK(L.key == 1);
    talk_key_lost(); run(0.05);
    OK(L.key == 0);
    hold(0.2);
    OK(L.key == 1);
    talk_session(0, 0, t);
    OK(L.key == 0 && !L.started);
    n = L.keys;
    hold(1);
    OK(L.keys == n);
    /* the radio that was chosen in the moment before */
    begin(NULL); online();
    talk_tune(1, 121500000); talk_transmit(1); talk_key(1, t);
    OK(L.r.n == 2 && !L.r.radio[0].tx && L.r.radio[1].tx && L.r.radio[1].index == 1 && L.r.radio[1].freq_khz == 121500 && L.key);
    talk_key(0, t);
    talk_tune(1, 0); run(0.1); C.says = 0;
    talk_key(1, t);
    OK(C.says == 1 && said(T(xpilot_voice_radio_off)));
    talk_key(0, t); talk_key(1, t);
    OK(C.says == 1);
    talk_session(0, 0, t);
}
/* What others hear. */
static int sends(void)
{
    size_t i;
    int tx = 0;
    for (i = 0; i < L.r.n; i++) tx |= L.r.radio[i].tx;
    return L.started && L.key && L.state == OA_VOICE_READY && tx;
}
/* Voice goes away while somebody talks, in each way there is, and comes back. */
enum { SERVER_GONE, SWITCHED_OFF, SWITCHED_OFF_LATE, USER, ELSEWHERE, MUTE, WAYS };
static void away(int how)
{
    switch (how) {
    case SERVER_GONE: L.state = OA_VOICE_OFFLINE; L.key = 0; break; /* the library lets go of the key by itself */
    case SWITCHED_OFF: L.offered = 0; L.state = OA_VOICE_NONE; break;
    case SWITCHED_OFF_LATE: L.state = OA_VOICE_NONE; break; /* the state is there before the rest */
    case USER: talk_session(0, 0, t); L.state = OA_VOICE_OFFLINE; L.key = 0; break;
    case ELSEWHERE: L.state = OA_VOICE_ELSEWHERE; break;
    default: L.state = OA_VOICE_MUTED; break;
    }
}
static void back(int how)
{
    L.offered = 1;
    L.state = OA_VOICE_READY;
    if (how == USER) talk_session(1, 1, t);
}
static int held_quiet(double s) /* the key is down for so long, and nobody hears anything */
{
    double end = t + s;
    int quiet = 1;
    while (t < end) { hold(0.01); quiet &= !sends(); }
    return quiet;
}
static void test_outage(void)
{
    static const double GONE[] = {0.05, 1, 5};
    int how, i;
    for (how = 0; how < WAYS; how++)
        for (i = 0; i < 3; i++) {
            /* released meanwhile: quiet when voice is back, and the next press works at once */
            begin(NULL); online();
            hold(1); OK(sends());
            away(how); OK(held_quiet(GONE[i]));
            talk_key(0, t); run(0.1);
            back(how); C.errors = 0;
            run(3); OK(!sends() && L.key == 0 && C.errors == 0);
            hold(0.1); OK(sends());
            talk_key(0, t); OK(!sends());
            /* held all the time: quiet until it is pressed anew, and the user is told, once */
            hold(1); OK(sends());
            away(how); OK(held_quiet(GONE[i]));
            C.errors = 0; back(how);
            OK(held_quiet(5) && L.key == 0 && C.errors == 1 && said(T(xpilot_voice_press_again)));
            talk_key(0, t); run(0.1); OK(!sends());
            hold(0.1); OK(sends());
            talk_key(0, t);
            /* pressed while voice is away */
            away(how); run(0.1); OK(held_quiet(1));
            back(how); OK(held_quiet(2));
            talk_key(0, t); hold(0.1); OK(sends());
            talk_key(0, t);
            /* the simulator stands still over all of it, and still says "down" after that */
            hold(1); away(how); run(3); back(how); run(1); OK(!sends());
            OK(held_quiet(1));
            talk_key(0, t); hold(0.1); OK(sends());
            talk_key(0, t); talk_session(0, 0, t);
        }
    /* lost and back between two looks: the library let go of the key, and the user is told */
    begin(NULL); online(); hold(1); C.errors = 0;
    L.key = 0; talk_lost();
    OK(held_quiet(1) && C.errors == 1);
    talk_key(0, t); hold(0.1); OK(sends());
    talk_key(0, t); talk_session(0, 0, t);
}
static void test_radios(void)
{
    int n;
    begin(NULL); online();
    n = L.tunes;
    talk_tune(0, 118605000); talk_tune(0, 118605000); run(6);
    OK(L.tunes == n); /* told every five seconds: only what is new goes on */
    talk_tune(0, 119925000); talk_tune(0, 121805000); run(0.05);
    OK(L.tunes == n + 1 && L.r.radio[0].freq_khz == 121805);
    talk_tune(0, 0); run(0.05);
    OK(L.r.n == 0);
    talk_tune(0, 118605000); talk_tune(1, 124650000);
    talk_gain(1, 0.25f); talk_gain(0, 0); talk_on_headset(1, 0); run(0.05);
    OK(L.r.n == 2 && L.r.radio[0].volume <= 0 && fabsf(L.r.radio[1].volume - talk_volume(0.25f, 124650, 1)) < 1e-6f && !L.r.radio[0].speaker && L.r.radio[1].speaker);
    talk_effects(0); run(0.05);
    OK(fabsf(L.r.radio[1].volume - 0.25f) < 1e-6f); /* clear sound: as the client says, and told at once */
    talk_effects(1); run(0.05);
    OK(L.r.radio[1].volume > 1);
    talk_volume_as_given(1); run(0.05);
    OK(fabsf(L.r.radio[1].volume - 0.25f) < 1e-6f); /* a client whose volumes are ours already */
    talk_volume_as_given(0); run(0.05);
    OK(L.r.radio[1].volume > 1);
    talk_gain(0, NAN); talk_gain(7, 1); talk_tune(9, 1); talk_transmit(5); talk_on_headset(3, 0); run(0.05);
    OK(L.r.radio[0].volume <= 0 && L.r.radio[0].tx);
    n = L.sets;
    talk_mic(6); talk_effects(0); talk_squelch(0); run(0.05);
    OK(L.sets == n + 1 && fabsf(L.s.mic_volume - 1.9953f) < 0.001f && !L.s.effects && !L.s.hf_squelch);
    talk_mic(1000); run(0.05);
    OK(L.s.mic_volume < 7.95f && L.s.mic_volume > 7.9f);
    talk_mic(NAN); run(0.05);
    OK(L.s.mic_volume > 0 && L.s.mic_volume < 0.0011f);
    talk_session(0, 0, t);
}
static void test_states(void)
{
    char now[600];
    begin(NULL); online();
    C.says = 0;
    L.receiving = 1; strcpy(L.who[0], "EIDW_TWR"); run(0.05);
    OK(talk_heard(0) && !talk_heard(1) && !talk_heard(7) && strcmp(C.text, "COM1: EIDW_TWR") == 0);
    L.receiving = 3; strcpy(L.who[1], "EI\"\n<N12"); run(0.05);
    OK(talk_heard(1) && strcmp(C.text, "COM1: EIDW_TWR, COM2: EI\"<N12") == 0);
    L.who[0][0] = 0; run(0.05);
    OK(strncmp(C.text, "COM1: ...", 9) == 0);
    L.receiving = 0;
    L.state = OA_VOICE_MUTED; L.seconds = 121; run(0.05);
    text_snprintf(now, sizeof now, TN(xpilot_voice_muted_minutes, 3), 3u);
    OK(C.up && C.says == 1 && said(now));
    hold(1); talk_key(0, t); hold(1); talk_key(0, t);
    OK(C.says == 2 && C.tx == 0);
    L.state = OA_VOICE_READY; run(0.05);
    OK(C.says == 3 && said(T(xpilot_voice_works_again)));
    hold(0.5); L.state = OA_VOICE_CUT; hold(0.5);
    OK(C.says == 4 && C.tx == 0 && C.up);
    talk_key(0, t); L.state = OA_VOICE_READY; run(0.1);
    OK(C.says == 4 && L.key == 0);
    /* reconnecting: its lamps go out, and nobody is told twice */
    L.state = OA_VOICE_OFFLINE; L.receiving = 1; run(0.1);
    OK(!C.up && C.downs == 1 && L.started && !talk_heard(0));
    L.state = OA_VOICE_READY; L.receiving = 0; run(0.1);
    OK(C.up && C.ups == 2 && C.says == 4);
    L.state = OA_VOICE_ELSEWHERE; run(0.1);
    OK(!C.up && C.says == 5 && said(T(xpilot_voice_elsewhere)));
    L.state = OA_VOICE_LISTEN_ONLY; run(0.1);
    OK(C.up && C.says == 5);
    talk_key(1, t);
    OK(C.says == 6 && said(T(xpilot_voice_no_place)));
    talk_session(0, 0, t);
    /* no microphone: everything else goes on */
    begin(NULL);
    L.problems = OA_VOICE_NO_MIC;
    online();
    OK(C.up && C.says == 1 && C.errors == 1 && said(T(xpilot_voice_no_microphone)));
    L.receiving = 1; run(0.05);
    OK(talk_heard(0));
    L.problems = OA_VOICE_NO_SPEAKER; run(0.05); /* nothing is on the speaker */
    OK(C.says == 2 && said(T(xpilot_voice_works_again)));
    talk_on_headset(1, 0); strcpy(L.text, "The speaker is gone."); run(0.05);
    OK(C.says == 3 && said("The speaker is gone."));
    run(5);
    OK(C.says == 3);
    talk_session(0, 0, t);
    /* the headset goes and comes back, and there was no microphone to begin with: the library's sentence is still that one's */
    begin(NULL);
    L.problems = OA_VOICE_NO_MIC; strcpy(L.text, "No microphone was found.");
    online();
    OK(C.says == 1 && said(T(xpilot_voice_no_microphone)));
    L.problems |= OA_VOICE_NO_HEADSET; run(0.05);
    OK(C.says == 2 && C.errors == 2 && said(T(xpilot_voice_headset_gone)));
    run(3); OK(C.says == 2 && C.up);
    L.problems = OA_VOICE_NO_MIC; run(0.05);
    OK(C.says == 3 && C.errors == 2 && said(T(xpilot_voice_headset_back)));
    L.problems = 0; L.text[0] = 0; run(0.05); C.says = C.errors = 0;
    L.problems = OA_VOICE_NO_HEADSET; strcpy(L.text, "The headset was disconnected: Headset (USB)"); run(0.05);
    OK(C.says == 1 && C.errors == 1 && said(L.text));
    talk_session(0, 0, t);
    OK(C.says == 1); /* the end of the session brings no headset back */
    /* the settings file cannot be read: said once, in words that fit here, beside anything else that is wrong */
    begin(NULL);
    L.problems = OA_VOICE_NO_SETTINGS; strcpy(L.text, "Your voice settings cannot be read: there is no push-to-talk key");
    online();
    OK(C.up && C.says == 2 && C.errors == 1 && said(T(xpilot_voice_settings_unreadable)));
    run(5); OK(C.says == 2);
    L.problems |= OA_VOICE_NO_HEADSET; run(0.05);
    OK(C.says == 3 && said(T(xpilot_voice_headset_gone)));
    L.problems = OA_VOICE_NO_HEADSET; L.text[0] = 0; run(0.05);
    OK(C.says == 4 && C.errors == 2 && said(T(xpilot_voice_settings_readable)));
    talk_session(0, 0, t);
    /* two at once: both are said; and a speaker that nobody uses any more does not "work again" */
    begin(NULL);
    online(); talk_on_headset(1, 0); run(0.05); C.says = C.errors = 0;
    L.problems = OA_VOICE_NO_SETTINGS | OA_VOICE_NO_SPEAKER; run(0.05);
    OK(C.says == 2 && C.errors == 2 && said(T(xpilot_voice_speaker_gone)));
    talk_on_headset(1, 1); run(0.05);
    OK(C.says == 2);
    talk_session(0, 0, t);
    /* it does not start */
    begin(NULL);
    L.refuse = 1;
    online();
    text_snprintf(now, sizeof now, T(xpilot_voice_cannot_start), "out of memory");
    OK(!C.up && C.errors == 1 && said(now));
    run(30);
    OK(C.errors == 1);
    L.refuse = 0; run(40);
    OK(C.up && L.starts == 1);
    talk_session(0, 0, t);
}
static void test_page(void)
{
    begin(NULL);
    L.level = 1;
    OK(talk_level() <= 0);
    talk_page(1, t);
    talk_devices(D, all_devices(), t);
    run(0.1);
    OK(L.started && !C.up);
    OK(L.s.listen && L.s.headset_volume <= 0 && L.s.speaker_volume <= 0); /* the microphone without a radio, and no echo of it */
    OK(talk_level() >= 0.999);
    L.level = 0.1f; run(0.05);
    OK(fabs(talk_level() - 0.5) < 0.001);
    L.level = 0.03f; run(0.05);
    OK(talk_level() <= 0);
    talk_page(0, t);
    OK(!L.started && L.stops == 1);
    /* while connected it makes no difference */
    online();
    talk_page(1, t); run(0.5);
    OK(!L.s.listen && L.s.headset_volume >= 1); /* everyone is still heard */
    talk_page(0, t); run(0.5);
    OK(L.started && L.starts == 2);
    talk_page(1, t);
    talk_session(0, 0, t);
    OK(L.started);
    talk_page(0, t);
    OK(!L.started);
    /* tower view, and nobody connected: the page has the microphone for its meter, no radio is tuned and the key does nothing */
    begin(NULL);
    L.level = 1; L.state = OA_VOICE_OFFLINE;
    talk_page(1, t); talk_devices(D, all_devices(), t); run(0.1);
    OK(L.started && L.r.n == 0 && L.s.listen && talk_level() >= 0.999);
    hold(0.5); OK(L.keys == 0 || L.key == 0); talk_key(0, t);
    L.offered = 1; L.state = OA_VOICE_READY; C.says = 0;
    talk_session(1, 0, t); run(0.1);
    OK(L.started && !C.up && L.r.n == 0);
    OK(held_quiet(2) && L.key == 0 && C.says == 1 && said(T(xpilot_voice_tower_view)));
    OK(L.r.n == 0 && L.s.listen && talk_level() >= 0.999);
    talk_tune(0, 121500000); talk_transmit(0); run(0.1); OK(L.r.n == 0);
    talk_key(0, t); talk_session(0, 0, t);
    /* then a flight, with the page still open: the radios are there at once */
    talk_session(1, 1, t); run(0.1);
    OK(C.up && L.r.n == 1 && L.r.radio[0].tx && L.r.radio[0].freq_khz == 121500);
    hold(0.1); OK(sends());
    talk_key(0, t); talk_session(0, 0, t); talk_page(0, t);
    OK(!L.started);
}
static void test_devices(void)
{
    char longer[200], now[600];
    int n;
    begin(NULL); online();
    n = L.sets;
    device(TALK_INPUT, "Webcam");
    talk_mic(1); run(0.05); /* a setting meanwhile: still the old one, not whatever is the default */
    OK(strcmp(L.input, "w:mic") == 0 && C.asks >= 2);
    talk_devices(D, all_devices(), t); run(0.05);
    OK(strcmp(L.input, "w:cam") == 0 && L.sets == n + 2);
    C.says = 0;
    talk_devices(D, dev(0, "w:sp", "Speakers", 0, 1), t); run(0.05); /* unplugged: it is waited for */
    text_snprintf(now, sizeof now, T(xpilot_voice_headset_waits), "Headset (USB)");
    OK(C.says == 2 && strcmp(L.input, "w:cam") == 0 && strcmp(L.headset, "w:hs") == 0 && said(now));
    talk_devices(D, 1, t);
    OK(C.says == 2);
    device(TALK_INPUT, "Never there"); run(0.05);
    text_snprintf(now, sizeof now, T(xpilot_voice_microphone_replaced), "Never there");
    talk_devices(D, all_devices(), t); run(0.05);
    OK(L.input[0] == 0 && C.says == 3 && said(now));
    memset(longer, 'x', sizeof longer); longer[150] = 0; /* longer than the library's field; an output of the same name */
    dev(0, "w:out", longer, 0, 0); dev(1, "w:long", longer, 1, 0);
    device(TALK_INPUT, longer); run(0.05);
    talk_devices(D, 2, t); run(0.05);
    OK(strcmp(L.input, "w:long") == 0);
    dev(0, "w:a", "Same", 1, 0); dev(1, "w:b", "Same", 1, 1);
    device(TALK_INPUT, "Same"); run(0.05);
    talk_devices(D, 2, t); run(0.05);
    OK(strcmp(L.input, "w:b") == 0);
    n = C.asks;
    { oa_event ev; memset(&ev, 0, sizeof ev); ev.type = OA_EV_VOICE_DEVICES; talk_event(&ev, t); OK(C.asks == n + 1); talk_event(&ev, t); OK(C.asks == n + 1); }
    talk_devices(D, 2, t);
    OK(C.asks == n + 2); /* it changed again while they were listed */
    device(TALK_INPUT, "");
    run(0.05); talk_devices(D, 2, t); run(0.05);
    OK(L.input[0] == 0);
    talk_session(0, 0, t);
}
static void test_file(void)
{
    static const char F[] = "# comment\ninput w:cam Webcam\r\nheadset w:other Some other\nspeaker\nmicrophone-auto off\nmicrophone-volume 400\n"
                            "headset-volume 200\nspeaker-volume 50\nside-tone 50\nlatency low\nradio-effects off\nhf-squelch off\npush-to-talk tx key F1\nnew-thing 5";
    int n;
    begin("C:\\voice.conf");
    device(TALK_INPUT, "");
    talk_file(F, sizeof F - 1, t);
    online();
    OK(strcmp(L.file, "C:\\voice.conf") == 0 && L.cfg.client_ptt == 1);
    OK(strcmp(L.input, "w:cam") == 0);                                  /* nothing was chosen in the client */
    OK(strcmp(L.headset, "w:hs") == 0 && strcmp(L.speaker, "w:sp") == 0); /* what was chosen there wins */
    OK(!L.s.auto_gain && L.s.latency == OA_LATENCY_LOW && fabsf(L.s.headset_volume - 4) < 1e-5f && fabsf(L.s.speaker_volume - 0.25f) < 1e-5f && fabsf(L.s.sidetone - 0.25f) < 1e-5f);
    OK(L.s.effects && L.s.hf_squelch && fabsf(L.s.mic_volume - 1) < 1e-5f && L.s.ptt == NULL);
    run(10);
    n = L.sets;
    run(10);
    OK(L.sets == n);
    talk_file("latency safe\nheadset-volume 9x\nside-tone 999", 45, t);
    run(0.1);
    OK(L.s.latency == OA_LATENCY_SAFE && fabsf(L.s.headset_volume - 1) < 1e-5f && fabsf(L.s.sidetone - 1) < 1e-5f && L.s.auto_gain && L.input[0] == 0);
    n = L.sets;
    run(10);
    OK(L.sets == n + 3); /* the library read it too, some time after us */
    talk_file("input file:C:\\Zo\303\253\\a.wav\nheadset-volume 200", 43, t); run(0.1); /* not a name for a device: the rest counts */
    OK(L.input[0] == 0 && fabsf(L.s.headset_volume - 4) < 1e-5f);
    talk_file("", 0, t);
    { char junk[3000]; memset(junk, 'a', sizeof junk); talk_file(junk, sizeof junk, t); memset(junk, ' ', sizeof junk); talk_file(junk, sizeof junk, t); }
    talk_session(0, 0, t);
}
static void after_the_end(void)
{
    oa_event ev;
    L.ended = 1;
    C.up = 0;
    memset(&ev, 0, sizeof ev);
    ev.type = OA_EV_VOICE;
    hold(1); talk_key(0, t); talk_event(&ev, t); talk_session(0, 0, t); talk_page(1, t); talk_page(0, t); talk_devices(D, 3, t); talk_mic(1);
    talk_tune(0, 1); talk_lost(); run(3); talk_end(1);
    OK(L.after_end == 0 && !talk_heard(0) && talk_level() <= 0);
}
static void test_end(void)
{
    /* while talking */
    begin(NULL); online();
    hold(0.2); OK(L.key);
    talk_end(1);
    OK(!L.key && !L.started && L.stops == 1);
    after_the_end();
    /* with the sound page open, connected or not: the microphone is closed too */
    begin(NULL);
    talk_page(1, t); talk_devices(D, all_devices(), t); run(0.1);
    OK(L.started && L.s.listen);
    talk_end(1);
    OK(!L.started && L.stops == 1);
    after_the_end();
    /* a fault in the start itself: the library has started, and nobody noted it */
    begin(NULL);
    L.started = 1;
    talk_end(1);
    OK(!L.started);
    after_the_end();
    /* the library is what failed */
    begin(NULL); online();
    L.ended = 1;
    talk_end(0);
    OK(L.after_end == 0);
    after_the_end();
}
/* Anything in any order: the microphone is never ours without a use for it, and the key never stays down,
 * and what goes out was pressed while voice was there and stayed there. */
static void test_any(void)
{
    static const char *const N[] = {"", "Webcam", "Mic (USB)", "Headset (USB)", "gone"};
    int i, on = 0, allowed = 0, page = 0, down = 0, there = 0, fresh = 0;
    double last = -1e9;
    srand(7);
    begin("x");
    for (i = 0; i < 400000; i++) {
        int v = rand() % 5;
        t += (rand() % 100) / 2000.0;
        switch (rand() % 22) {
        case 0: on = rand() % 3 != 0; allowed = rand() % 5 != 0; talk_session(on, on && allowed, t); break;
        case 1: page = rand() % 2; talk_page(page, t); break;
        case 2: L.state = 1 + rand() % 7; if (L.state == OA_VOICE_OFFLINE) L.key = 0; break;
        case 3: L.offered = rand() % 8 == 0 ? 0 : 1; break;
        case 4: L.problems = rand() % 32; break;
        case 5: device(rand() % 3, N[v]); break;
        case 6: talk_devices(D, rand() % 2 ? all_devices() : 0, t); break;
        case 7: talk_tune(rand() % 2, rand() % 3 ? 118000000u + (unsigned)(rand() % 100) * 25000u : 0); break;
        case 8: talk_transmit(rand() % 2); break;
        case 9: talk_key_lost(); break;
        case 10: case 11: case 12: case 13:
            if (!down) fresh = there;
            talk_key(1, t); last = t;
            if (!down && there && !L.key) OK(!"a press that nobody hears");
            down = 1;
            break;
        case 14: talk_key(0, t); down = 0; break;
        case 15: L.refuse = rand() % 10 == 0; break;
        case 16: L.receiving = rand() % 4; break;
        case 17: talk_file("input w:cam", 11, t); break;
        case 18: if (rand() % 20 == 0) t += 5; break;
        default: break;
        }
        talk_tick(t += 0.021);
        if (L.started && !((on && allowed) || page)) { OK(!"the microphone is open for nothing"); break; }
        there = on && allowed && L.started && L.state >= OA_VOICE_LISTEN_ONLY && L.state != OA_VOICE_MUTED;
        fresh &= there;
        if (L.key && !fresh) { OK(!"pressed while voice was not there"); break; }
        if (L.started && !(on && allowed) && L.r.n != 0) { OK(!"a radio without a flight"); break; }
        if (L.started && L.offered == 0) { OK(!"started on a network without voice"); break; }
        if (L.key && (!down || t > last + 2 || !L.started)) { OK(!"the key stays down"); break; }
        if (C.up && (!L.started || !on || !allowed || L.state < OA_VOICE_LISTEN_ONLY)) { OK(!"the client believes in voice that is not there"); break; }
        if (talk_heard(0) && !C.up) { OK(!"heard without voice"); break; }
    }
    talk_session(0, 0, t);
    talk_page(0, t);
    OK(!L.started && !L.key && !C.up);
}
int main(void)
{
    loudness();
    test_start(); test_none(); test_key(); test_outage(); test_radios(); test_states(); test_page(); test_devices(); test_file(); test_end(); test_any();
    if (bad == 0) printf("ok\n");
    return bad != 0;
}

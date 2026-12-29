/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "talk.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "core/text.h"
#include "text/xpilot.h"

#define KEY_GONE 1.5         /* s without a repeat: the simulator hangs or is gone. It repeats the key 15 to 30 times a second */
#define TICK 0.02
#define LIST_WAIT 6.0        /* s for the list of devices, before voice starts without it */
#define SAY_AGAIN 20.0

/* How it stands, for the user. The order is that of importance. */
typedef enum { V_OK, V_OFF, V_NOT_HERE, V_NONE, V_ELSEWHERE, V_WAITING, V_MUTED, V_CUT, V_NO_PLACE, V_NO_MIC, V_RADIO_OFF } how;

static struct {
    oa *k;                   /* NULL: no voice in this process */
    const char *file;
    int online, allowed, page;
    int started, up;         /* the library was told to start; the client was told that voice is there */
    int greeted;             /* in this session */
    double next, retry;
    oa_voice_status st;
    /* the client's settings */
    uint32_t hz[TALK_RADIOS], tx;
    float gain[TALK_RADIOS];
    int headset[TALK_RADIOS];
    float mic;
    int effects, squelch;
    int as_given;            /* its volumes need no table */
    char name[TALK_DEVICES][256];
    char id[TALK_DEVICES][256]; /* of the device with that name, once it was seen; "" not yet */
    int renamed[TALK_DEVICES];  /* another one was chosen: the id is still that of the last one */
    int missing[TALK_DEVICES];  /* the user knows that it is not there */
    /* voice.conf */
    char file_id[TALK_DEVICES][256];
    int auto_gain, latency;
    float headset_volume, speaker_volume, sidetone;
    /* to be told */
    int radios_due, settings_due, bad_radios, bad_settings;
    double again[3];         /* the settings once more, after the library has read the file */
    int metering;            /* the microphone is open for the meter alone */
    /* devices */
    int asked, listed, ask_more;
    double asked_at;
    /* the key: a transmission begins only when it goes down while voice is there */
    int held;                /* it is down, as the simulator says over and over */
    int down;                /* and the library was told: we transmit */
    int paused;              /* the simulator said nothing for a while: the same press goes on when it is back */
    int barred;              /* it was down while voice was not there: it must come up first */
    double down_at;
    /* what was said and shown */
    how told;
    int problems;
    how pressed;
    double pressed_at;
    int shown_voice, shown_page;
    uint32_t shown_tx;
    char shown[400];
} g;
static volatile int key_lost;

/* ---- settings -------------------------------------------------------------- */

void talk_begin(oa *k, const char *settings_file)
{
    int i;
    memset(&g, 0, sizeof g);
    g.k = k;
    g.file = settings_file;
    for (i = 0; i < TALK_RADIOS; i++) {
        g.gain[i] = 1;
        g.headset[i] = 1;
    }
    g.mic = 1;
    g.effects = g.squelch = g.auto_gain = 1;
    g.headset_volume = g.speaker_volume = 1;
    g.radios_due = g.settings_due = 1;
    g.shown_voice = -1;
    key_lost = 0;
}
/* Whatever g says: a fault may have come between a call and the note of it. */
void talk_end(int library)
{
    oa *k = g.k;
    g.k = NULL;
    g.up = g.started = g.down = 0;
    if (k != NULL && library) {
        oa_ptt(k, 0, 0);
        oa_voice_stop(k); /* else the microphone stays open for the sound page, session or not */
        talk_log(TE(xpilot_voice_log_stopped));
    }
    memset(&g.st, 0, sizeof g.st);
}
void talk_tune(uint32_t radio, uint32_t hz)
{
    if (radio < TALK_RADIOS && g.hz[radio] != hz) {
        g.hz[radio] = hz;
        g.radios_due = 1;
    }
}
void talk_transmit(uint32_t radio)
{
    if (radio < TALK_RADIOS && g.tx != radio) {
        g.tx = radio;
        g.radios_due = 1;
    }
}
void talk_gain(uint32_t radio, float gain)
{
    if (radio >= TALK_RADIOS || !(gain >= 0)) /* no for a NaN too */
        return;
    if (gain > 4)
        gain = 4;
    if (g.gain[radio] < gain || g.gain[radio] > gain) {
        g.gain[radio] = gain;
        g.radios_due = 1;
    }
}
void talk_volume_as_given(int on) { g.as_given = !!on; g.radios_due = 1; }
void talk_on_headset(uint32_t radio, int on)
{
    if (radio < TALK_RADIOS && g.headset[radio] != !!on) {
        g.headset[radio] = !!on;
        g.radios_due = 1;
    }
}
void talk_mic(float db)
{
    if (!(db >= -60))
        db = -60;
    if (db > 18)
        db = 18;
    g.mic = (float)pow(10, (double)db / 20);
    g.settings_due = 1;
}
void talk_effects(int on) { g.effects = !!on; g.settings_due = g.radios_due = 1; } /* the volumes depend on it */
void talk_squelch(int on) { g.squelch = !!on; g.settings_due = 1; }

static void ask_devices(double now)
{
    if (g.k == NULL)
        return;
    if (g.asked && now < g.asked_at + LIST_WAIT) {
        g.ask_more = 1; /* the answer on its way may be from before */
        return;
    }
    g.asked = 1;
    g.asked_at = now;
    talk_ask_devices();
}
void talk_device(int which, const char *name, size_t n)
{
    if (which < 0 || which >= TALK_DEVICES)
        return;
    if (n >= sizeof g.name[0])
        n = sizeof g.name[0] - 1;
    if (strlen(g.name[which]) == n && memcmp(g.name[which], name, n) == 0)
        return;
    memcpy(g.name[which], name, n);
    g.name[which][n] = 0;
    g.renamed[which] = 1;
    g.missing[which] = 0;
    g.listed = 0;
}
static int named_devices(void) { return g.name[0][0] || g.name[1][0] || g.name[2][0]; }
static void step(double now);
/* The library's names are cut at the size of its field, the client's are not. */
static int same_name(const char *client, const char *ours)
{
    size_t n = strlen(ours);
    if (strcmp(client, ours) == 0)
        return 1;
    return n >= sizeof((oa_audio_device *)0)->name - 4 && strncmp(client, ours, n) == 0; /* not in the middle of a character */
}
void talk_devices(const oa_audio_device *d, size_t n, double now)
{
    static const struct { text_ref waits, replaced; } GONE[TALK_DEVICES] = {
        {TR(xpilot_voice_microphone_waits), TR(xpilot_voice_microphone_replaced)},
        {TR(xpilot_voice_headset_waits), TR(xpilot_voice_headset_replaced)},
        {TR(xpilot_voice_speaker_waits), TR(xpilot_voice_speaker_replaced)}};
    int w;
    size_t i;
    g.asked = 0;
    g.listed = 1;
    if (g.k == NULL)
        return;
    for (w = 0; w < TALK_DEVICES; w++) {
        const oa_audio_device *hit = NULL;
        char text[700];
        for (i = 0; i < n && g.name[w][0]; i++)
            if (!d[i].input == (w != TALK_INPUT) && same_name(g.name[w], d[i].name) && (hit == NULL || d[i].is_default))
                hit = &d[i];
        if (g.renamed[w] && hit == NULL && g.id[w][0]) {
            g.id[w][0] = 0;
            g.settings_due = 1;
        }
        g.renamed[w] = 0;
        if (hit != NULL) {
            if (strcmp(g.id[w], hit->id) != 0)
                g.settings_due = 1;
            (void)snprintf(g.id[w], sizeof g.id[w], "%s", hit->id);
            g.missing[w] = 0;
        } else if (g.name[w][0] && !g.missing[w]) { /* seen before: the library knows it by its id, and waits for it */
            g.missing[w] = 1;
            text_snprintf(text, sizeof text, text_get(text_lang_now, g.id[w][0] ? GONE[w].waits : GONE[w].replaced), g.name[w]);
            if (g.online || g.page)
                talk_say(1, text);
            else
                talk_log(text);
        }
    }
    if (g.ask_more) {
        g.ask_more = 0;
        ask_devices(now);
    }
    step(now);
}

static int word(const char **p, const char *end, char *out, size_t cap)
{
    size_t n = 0;
    while (*p < end && (**p == ' ' || **p == '\t'))
        (*p)++;
    while (*p < end && **p != ' ' && **p != '\t' && **p != '\r') {
        if (n + 1 < cap)
            out[n++] = **p;
        else
            out[0] = 0, cap = 0; /* too long for anything here */
        (*p)++;
    }
    if (cap > 0)
        out[n] = 0;
    return out[0] != 0;
}
/* A device as the library takes it. One that it does not take would cost all the other settings too. */
static void file_device(int which, const char *id)
{
    size_t i, n = strlen(id);
    for (i = 0; i < n; i++)
        if (id[i] <= 0x20 || id[i] >= 0x7f || id[i] == ';' || id[i] == '"')
            return;
    memcpy(g.file_id[which], id, n + 1);
}
static float percent(const char *s, int max, float otherwise) /* its square: halfway down sounds half as loud */
{
    int v = 0;
    float f;
    if (*s == 0)
        return otherwise;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || v > 10000)
            return otherwise;
        v = v * 10 + (*s - '0');
    }
    f = (float)(v > max ? max : v) / 100.0f;
    return f * f;
}
static void after_file(double first)
{
    g.again[0] = first;
    g.again[1] = first + 1;
    g.again[2] = first + 3;
}
void talk_file(const char *text, size_t n, double now)
{
    const char *p = text, *end = text + n, *eol;
    memset(g.file_id, 0, sizeof g.file_id);
    g.auto_gain = 1;
    g.latency = OA_LATENCY_NORMAL;
    g.headset_volume = g.speaker_volume = 1;
    g.sidetone = 0;
    for (; p < end; p = eol + 1) {
        char what[32], v[256];
        eol = memchr(p, '\n', (size_t)(end - p));
        if (eol == NULL)
            eol = end;
        if (!word(&p, eol, what, sizeof what) || what[0] == '#' || !word(&p, eol, v, sizeof v))
            continue;
        if (strcmp(what, "input") == 0)
            file_device(TALK_INPUT, v);
        else if (strcmp(what, "headset") == 0)
            file_device(TALK_HEADSET, v);
        else if (strcmp(what, "speaker") == 0)
            file_device(TALK_SPEAKER, v);
        else if (strcmp(what, "microphone-auto") == 0)
            g.auto_gain = strcmp(v, "off") != 0;
        else if (strcmp(what, "latency") == 0)
            g.latency = strcmp(v, "low") == 0 ? OA_LATENCY_LOW : strcmp(v, "safe") == 0 ? OA_LATENCY_SAFE : OA_LATENCY_NORMAL;
        else if (strcmp(what, "headset-volume") == 0)
            g.headset_volume = percent(v, 200, 1);
        else if (strcmp(what, "speaker-volume") == 0)
            g.speaker_volume = percent(v, 200, 1);
        else if (strcmp(what, "side-tone") == 0)
            g.sidetone = percent(v, 100, 0);
    }
    g.settings_due = 1;
    after_file(now + 0.2); /* the library looks once a second too, before us or after */
}

static const char *device(int w) { return g.id[w][0] ? g.id[w] : g.name[w][0] ? "" : g.file_id[w]; }
static void push_settings(void)
{
    oa_voice_settings s;
    g.settings_due = 0;
    memset(&s, 0, sizeof s);
    s.size = sizeof s;
    oa_voice_settings_init(&s);
    s.latency = g.latency;
    s.input = device(TALK_INPUT);
    s.headset = device(TALK_HEADSET);
    s.speaker = device(TALK_SPEAKER);
    s.mic_volume = g.mic;
    s.headset_volume = g.headset_volume;
    s.speaker_volume = g.speaker_volume;
    s.sidetone = g.sidetone;
    s.auto_gain = g.auto_gain;
    s.effects = g.effects;
    s.hf_squelch = g.squelch;
    if (g.metering) { /* the library's microphone test, but nobody wants to hear themselves here */
        s.listen = 1;
        s.headset_volume = s.speaker_volume = 0;
    }
    if (oa_voice_set(g.k, &s) != 0 && !g.bad_settings) {
        g.bad_settings = 1;
        talk_log(TE(xpilot_voice_log_settings_not_taken));
    }
}
/* The volume the client asks for is meant for sound of its own making, which with radio effects is far from
 * proportional to it. Ours is as loud as that: for each 5 dB of the client's volume, from -50 dB on, what our radio
 * needs in dB. Measured as loudness (BS.1770) with speech at -20 dBFS, which is where the library brings a voice to.
 * Below the table one follows the other. On HF both start from another level. Without effects the two are the same.
 * The upper half of the slider stays below that (it would need 12 dB at the end): with more than 7.5 dB one talker
 * alone could reach the library's limiter, and then the radio would not sound as it should. */
#define LOUD_FROM (-50.0f)
#define LOUD_STEP 5.0f
#define LOUD_HF (-13.98f) /* what HF has less of the client's volume */
#define LOUD_HF_OURS 1.1f /* our HF radio is that much quieter than VHF */
static const float LOUD[] = {-20.3f, -15.3f, -10.3f, -5.5f, -1.2f, 2.6f, 5.0f, 6.2f, 6.9f, 7.3f, 7.5f};
float talk_volume(float gain, uint32_t khz, int effects)
{
    const int last = (int)(sizeof LOUD / sizeof *LOUD) - 1;
    float db, at, out;
    int i;
    if (!(gain > 0))
        return 0;
    if (!effects)
        return gain;
    db = 20 * log10f(gain) + (khz < 30000 ? LOUD_HF : 0);
    at = (db - LOUD_FROM) / LOUD_STEP;
    i = at <= 0 ? 0 : at >= (float)last ? last : (int)at;
    if (at <= 0)
        out = LOUD[0] + db - LOUD_FROM;
    else if (i == last)
        out = LOUD[last];
    else
        out = LOUD[i] + (LOUD[i + 1] - LOUD[i]) * (at - (float)i);
    if (khz < 30000)
        out += LOUD_HF_OURS;
    out = powf(10, out / 20);
    return out;
}

static void push_radios(void)
{
    oa_radios r;
    uint32_t i;
    g.radios_due = 0;
    memset(&r, 0, sizeof r);
    r.size = sizeof r;
    for (i = 0; i < TALK_RADIOS && g.online && g.allowed; i++) { /* the sound page alone, or tower view: no radio at all */
        oa_radio *q = &r.radio[r.n];
        if (g.hz[i] < 1000)
            continue;
        q->index = (int32_t)i;
        q->freq_khz = g.hz[i] / 1000;
        q->rx = 1; /* the client turns a radio off that does not receive */
        q->tx = i == g.tx;
        q->speaker = !g.headset[i];
        q->volume = g.as_given ? g.gain[i] : talk_volume(g.gain[i], q->freq_khz, g.effects);
        r.n++;
    }
    if (oa_set_radios(g.k, &r) != 0 && !g.bad_radios) {
        g.bad_radios = 1;
        talk_log(TE(xpilot_voice_log_radios_not_taken));
    }
}
static void push(void)
{
    if (g.settings_due)
        push_settings();
    if (g.radios_due)
        push_radios();
}

/* ---- how it stands ---------------------------------------------------------- */

static how stands(void)
{
    if (!g.online)
        return V_OFF;
    if (!g.allowed)
        return V_NOT_HERE;
    if (g.st.offered == 0 || g.st.state == OA_VOICE_NONE)
        return V_NONE;
    if (!g.started)
        return V_WAITING;
    switch (g.st.state) {
    case OA_VOICE_ELSEWHERE: return V_ELSEWHERE;
    case OA_VOICE_MUTED: return V_MUTED;
    case OA_VOICE_CUT: return V_CUT;
    case OA_VOICE_LISTEN_ONLY: return V_NO_PLACE;
    case OA_VOICE_READY: break;
    default: return V_WAITING;
    }
    return g.st.problems & OA_VOICE_NO_MIC ? V_NO_MIC : V_OK;
}
static void sentence(how h, char *out, size_t cap)
{
    unsigned minutes;
    switch (h) {
    case V_NOT_HERE: (void)snprintf(out, cap, "%s", T(xpilot_voice_tower_view)); return;
    case V_ELSEWHERE: (void)snprintf(out, cap, "%s", T(xpilot_voice_elsewhere)); return;
    case V_WAITING: (void)snprintf(out, cap, "%s", T(xpilot_voice_waiting)); return;
    case V_MUTED:
        minutes = (unsigned)(g.st.seconds + 59) / 60;
        if (g.st.seconds > 0)
            text_snprintf(out, cap, TN(xpilot_voice_muted_minutes, minutes), minutes);
        else
            (void)snprintf(out, cap, "%s", T(xpilot_voice_muted));
        return;
    case V_CUT: (void)snprintf(out, cap, "%s", T(xpilot_voice_cut)); return;
    case V_NO_PLACE: (void)snprintf(out, cap, "%s", T(xpilot_voice_no_place)); return;
    case V_NO_MIC: (void)snprintf(out, cap, "%s", T(xpilot_voice_no_microphone)); return;
    case V_RADIO_OFF: (void)snprintf(out, cap, "%s", T(xpilot_voice_radio_off)); return;
    default: out[0] = 0;
    }
}
static const char *in_short(how h)
{
    switch (h) {
    case V_OK: return T(xpilot_voice_state_on);
    case V_NONE: return T(xpilot_voice_state_none);
    case V_ELSEWHERE: return T(xpilot_voice_state_elsewhere);
    case V_MUTED: return T(xpilot_voice_state_muted);
    case V_CUT: return T(xpilot_voice_state_cut);
    case V_NO_PLACE: return T(xpilot_voice_state_listen_only);
    case V_NO_MIC: return T(xpilot_voice_state_no_microphone);
    default: return "";
    }
}
static void line(how h, char *out, size_t cap)
{
    const char *state = in_short(h);
    size_t at = 0;
    uint32_t i;
    out[0] = 0;
    for (i = 0; g.up && i < TALK_RADIOS; i++)
        if (g.st.receiving >> i & 1) {
            char who[sizeof g.st.radio[0].callsign];
            size_t k, n = 0;
            for (k = 0; k < sizeof who - 1 && g.st.radio[i].callsign[k]; k++)
                if (g.st.radio[i].callsign[k] > 32 && g.st.radio[i].callsign[k] < 127)
                    who[n++] = g.st.radio[i].callsign[k];
            who[n] = 0;
            at += (size_t)snprintf(out + at, cap - at, "%sCOM%u: %s", at ? ", " : "", (unsigned)i + 1, n ? who : "...");
        }
    if (at == 0 || h != V_OK)
        (void)snprintf(out + at, cap - at, "%s%s", at && state[0] ? ", " : "", state);
}
static void show(void)
{
    how h = stands();
    int voice = g.k != NULL && h != V_NONE, page = g.k != NULL && g.st.offered != 0;
    uint32_t tx = g.up ? g.st.transmitting & ((1u << TALK_RADIOS) - 1) : 0;
    char text[sizeof g.shown];
    line(h, text, sizeof text);
    if (voice == g.shown_voice && page == g.shown_page && tx == g.shown_tx && strcmp(text, g.shown) == 0)
        return;
    g.shown_voice = voice;
    g.shown_page = page;
    g.shown_tx = tx;
    memcpy(g.shown, text, sizeof text);
    talk_show(voice, tx, page, text);
}
void talk_show_again(void) { g.shown_voice = -1; }
/* What the user should know without pressing anything. */
static void tell(void)
{
    how h = stands();
    static const struct { int flag, theirs; text_ref now, over; } WRONG[] = {
        /* the library speaks of a push-to-talk key in that file: here the key is the simulator's */
        {OA_VOICE_NO_SETTINGS, 0, TR(xpilot_voice_settings_unreadable), TR(xpilot_voice_settings_readable)},
        {OA_VOICE_NO_HEADSET, 1, TR(xpilot_voice_headset_gone), TR(xpilot_voice_headset_back)},
        {OA_VOICE_NO_SPEAKER, 1, TR(xpilot_voice_speaker_gone), TR(xpilot_voice_speaker_back)},
        {OA_VOICE_NO_SOUND_IN, 1, TR(xpilot_voice_microphone_silent), NULL}};
    int problems = g.up ? g.st.problems : 0, speaker = !g.headset[0] || !g.headset[1];
    size_t i;
    char text[600];
    if (!g.online)
        return;
    if (h != g.told) {
        how was = g.told;
        g.told = h;
        if (h == V_ELSEWHERE || h == V_MUTED || h == V_CUT || h == V_NO_MIC) {
            sentence(h, text, sizeof text);
            talk_say(1, text);
        } else if (h == V_OK && (!g.greeted || was == V_ELSEWHERE || was == V_MUTED || was == V_NO_MIC)) {
            talk_say(0, g.greeted ? T(xpilot_voice_works_again) : T(xpilot_voice_on));
        }
        if (h == V_OK || h == V_NO_MIC)
            g.greeted = 1;
    }
    if (!speaker)
        problems &= ~OA_VOICE_NO_SPEAKER;
    for (i = 0; i < sizeof WRONG / sizeof *WRONG; i++) {
        int flag = WRONG[i].flag;
        if (problems & ~g.problems & flag) { /* the library's sentence is about the first of all that is wrong: only that? */
            (void)snprintf(text, sizeof text, "%s",
                           WRONG[i].theirs && problems == flag && g.st.text[0] ? g.st.text : text_get(text_lang_now, WRONG[i].now));
            talk_say(1, text);
        } else if (g.problems & ~problems & flag && g.up && WRONG[i].over != NULL && (speaker || flag != OA_VOICE_NO_SPEAKER)) {
            talk_say(0, text_get(text_lang_now, WRONG[i].over));
        }
    }
    g.problems = problems;
}

/* ---- the key ----------------------------------------------------------------- */

/* Voice is there for the key. Not while muted: what is held then does not go out when the mute ends. */
static int there(void)
{
    return g.online && g.allowed && g.started && g.st.state >= OA_VOICE_LISTEN_ONLY && g.st.state <= OA_VOICE_CUT && g.st.state != OA_VOICE_MUTED;
}
static void release(void)
{
    if (!g.down)
        return;
    g.down = 0;
    if (g.k != NULL)
        oa_ptt(g.k, 0, 0);
}
void talk_key(int down, double now)
{
    how h;
    char text[600];
    int repeated = g.held && !g.paused;
    if (g.k == NULL)
        return;
    g.held = !!down;
    g.paused = 0;
    if (!down) {
        g.barred = 0;
        release();
        return;
    }
    g.down_at = now;
    if (repeated || !g.online)
        return;
    push(); /* the radio that was chosen a moment ago */
    h = stands();
    if (h == V_NONE)
        return; /* the client's window says so */
    if (there()) {
        g.down = 1;
        oa_ptt(g.k, 0, 1); /* the library knows best what it can do with it */
    }
    if (h == V_OK && g.hz[g.tx] < 1000)
        h = V_RADIO_OFF;
    if (h != V_OK && (h != g.pressed || now >= g.pressed_at + SAY_AGAIN)) {
        g.pressed = h;
        g.pressed_at = now;
        sentence(h, text, sizeof text);
        talk_say(1, text);
    }
}
void talk_key_lost(void) { key_lost = 1; }
/* Voice went away, for however short a time. */
static void bar(void)
{
    release();
    g.paused = 0;
    g.barred = g.held;
}
void talk_lost(void) { if (g.k != NULL) bar(); }
static void pause_key(void)
{
    if (!g.down)
        return;
    release();
    g.paused = 1;
}

/* ---- life ---------------------------------------------------------------------- */

static void start(double now)
{
    oa_voice_config c;
    char err[400] = "", text[700];
    if (now < g.retry)
        return;
    if (!g.listed && named_devices()) { /* first the names' devices: never open another microphone for a moment */
        if (!g.asked)
            ask_devices(now);
        if (!g.listed && now < g.asked_at + LIST_WAIT)
            return;
    }
    memset(&c, 0, sizeof c);
    c.size = sizeof c;
    c.mode = OA_VOICE_DEVICES;
    c.client_ptt = 1;
    c.settings_file = g.file;
    g.settings_due = g.radios_due = 1;
    push();
    if (oa_voice_start(g.k, &c, err, sizeof err) != 0) {
        if (err[0])
            text_snprintf(text, sizeof text, T(xpilot_voice_cannot_start), err);
        else
            (void)snprintf(text, sizeof text, "%s", T(xpilot_voice_cannot_start_no_reason));
        talk_say(1, text);
        g.retry = now + 60;
        return;
    }
    g.started = 1;
    talk_log(g.online ? TE(xpilot_voice_log_started) : TE(xpilot_voice_log_started_for_page));
    if (g.file != NULL)
        after_file(now + 0.1); /* its thread reads the file at once: then the client's settings again */
}
static void step(double now)
{
    int want, up, meter, i;
    if (g.k == NULL)
        return;
    if (key_lost) {
        key_lost = 0;
        pause_key();
    }
    if (now > g.down_at + KEY_GONE)
        pause_key(); /* the next repeat presses it again */
    g.st.size = sizeof g.st;
    oa_get_voice_status(g.k, &g.st);
    /* The microphone is the library's from here to oa_voice_stop: only for a session with voice, or while its level is looked at. */
    meter = g.page && !g.up;
    if (meter != g.metering) {
        g.metering = meter;
        g.settings_due = 1;
    }
    want = (g.online && g.allowed && g.st.offered != 0) || (g.page && g.st.offered != 0);
    if (want && !g.started) {
        start(now);
        oa_get_voice_status(g.k, &g.st);
    } else if (!want && g.started) {
        release();
        g.started = 0;
        oa_voice_stop(g.k);
        talk_log(TE(xpilot_voice_log_stopped));
        oa_get_voice_status(g.k, &g.st);
    }
    for (i = 0; i < 3; i++)
        if (g.again[i] > 0 && now >= g.again[i]) {
            g.again[i] = 0;
            g.settings_due = 1;
        }
    if (g.started && !g.listed && !g.asked && named_devices())
        ask_devices(now); /* another one was chosen */
    if (g.started)
        push();
    up = g.online && g.allowed && g.started && g.st.state >= OA_VOICE_LISTEN_ONLY && g.st.state <= OA_VOICE_CUT;
    if (up != g.up) {
        g.up = up;
        talk_client(up);
    }
    if (!there())
        bar();
    tell();
    if (g.barred && there() && now <= g.down_at + KEY_GONE) { /* it is down as far as we know: else when it is reported again */
        g.barred = 0;
        talk_say(1, T(xpilot_voice_press_again));
    }
    show();
}
void talk_tick(double now)
{
    if (now < g.next && now > g.next - 1 && !key_lost)
        return;
    g.next = now + TICK;
    step(now);
}
void talk_session(int online, int allowed, double now)
{
    if (g.k == NULL)
        return;
    if (!online)
        release();
    if (online && !g.online) {
        g.greeted = 0;
        g.told = V_OFF;
        g.problems = 0;
        g.pressed = V_OK;
        g.retry = 0;
    }
    g.online = online;
    g.allowed = allowed;
    g.radios_due = 1;
    step(now);
}
void talk_page(int open, double now)
{
    if (g.page == open)
        return;
    g.page = open;
    step(now);
}
void talk_event(const oa_event *ev, double now)
{
    if (g.k == NULL)
        return;
    if (ev->type == OA_EV_VOICE_DEVICES)
        ask_devices(now);
    step(now); /* everything else is in the status, but now is the time to look */
}
int talk_heard(uint32_t radio) { return g.up && radio < TALK_RADIOS && (g.st.receiving >> radio & 1); }
/* The client's meter: 0 at -40 dB, 1 at full level, and nothing below 0.3. Green is up to 0.9. */
double talk_level(void)
{
    double v;
    if (!g.started || !(g.st.mic_level > 0))
        return 0;
    v = (20 * log10((double)g.st.mic_level) + 40) / 40;
    return v < 0.3 ? 0 : v > 1 ? 1 : v;
}

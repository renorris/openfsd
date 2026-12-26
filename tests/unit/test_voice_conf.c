/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The text of voice.conf. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "voice/conf.h"
#include "text/voice.h"

/* A text with its values. */
static char filled[512];
#define FILLED(...) ((void)text_snprintf(filled, sizeof filled, __VA_ARGS__), filled)

static size_t parse(voice_conf *c, const char *text, char note[VOICE_CONF_NOTE_MAX])
{
    return voice_conf_parse(c, text, strlen(text), note, VOICE_CONF_NOTE_MAX);
}

static void is_default(const voice_conf *c)
{
    voice_conf d;
    char a[VOICE_CONF_MAX], b[VOICE_CONF_MAX];
    voice_conf_defaults(&d);
    T_ASSERT(voice_conf_format(&d, a, sizeof a) > 0);
    T_ASSERT(voice_conf_format(c, b, sizeof b) > 0);
    T_EQ_STR(b, a);
}

static void defaults(void)
{
    voice_conf c;
    char out[VOICE_CONF_MAX], note[VOICE_CONF_NOTE_MAX];
    T_CASE("voice.conf: defaults");
    voice_conf_defaults(&c);
    T_EQ_INT(voice_conf_format(&c, out, sizeof out), strlen(out));
    T_EQ_STR(out, "input\n"
                  "headset\n"
                  "speaker\n"
                  "microphone-volume 100\n"
                  "headset-volume 100\n"
                  "speaker-volume 100\n"
                  "side-tone 0\n"
                  "microphone-auto on\n"
                  "radio-effects on\n"
                  "hf-squelch on\n"
                  "mute-unfocused off\n"
                  "latency normal\n"
                  "push-to-talk\n");
    T_EQ_INT(parse(&c, out, note), 0);
    T_EQ_STR(note, "");
    is_default(&c);
    T_EQ_INT(voice_conf_parse(&c, "", 0, NULL, 0), 0);
    is_default(&c);
    T_ASSERT(voice_conf_one_output(&c));
}

static const char full[] = "input {0.0.1.00000000}.{8a1f} Microphone (USB Headset)\n"
                           "headset {0.0.0.00000000}.{77} Kopfh\xc3\xb6rer (USB Headset)\n"
                           "speaker null\n"
                           "microphone-volume 250\n"
                           "headset-volume 80\n"
                           "speaker-volume 200\n"
                           "side-tone 30\n"
                           "microphone-auto off\n"
                           "radio-effects off\n"
                           "hf-squelch off\n"
                           "mute-unfocused on\n"
                           "latency low\n"
                           "push-to-talk tx key LeftCtrl; tx mouse 4; radio2 joy 044f:b10a 5 T.16000M\n";

static void round_trip(void)
{
    voice_conf c;
    char out[VOICE_CONF_MAX], note[VOICE_CONF_NOTE_MAX];
    size_t n;
    T_CASE("voice.conf: every setting, there and back");
    T_EQ_INT(parse(&c, full, note), 0);
    T_EQ_STR(note, "");
    T_EQ_STR(c.dev[AUDIO_INPUT].id, "{0.0.1.00000000}.{8a1f}");
    T_EQ_STR(c.dev[AUDIO_INPUT].name, "Microphone (USB Headset)");
    T_EQ_STR(c.dev[AUDIO_HEADSET].name, "Kopfh\xc3\xb6rer (USB Headset)");
    T_EQ_STR(c.dev[AUDIO_SPEAKER].id, "null");
    T_EQ_STR(c.dev[AUDIO_SPEAKER].name, "");
    T_EQ_INT(c.mic_volume, 250);
    T_EQ_INT(c.headset_volume, 80);
    T_EQ_INT(c.speaker_volume, 200);
    T_EQ_INT(c.sidetone, 30);
    T_ASSERT(!c.mic_auto && !c.effects && !c.hf_squelch && c.mute_unfocused);
    T_EQ_INT(c.latency, AUDIO_LATENCY_LOW);
    T_EQ_INT(c.nptt, 3);
    T_EQ_INT(c.ptt[0].kind, PTT_KEY);
    T_EQ_INT(c.ptt[1].code, 4);
    T_EQ_INT(c.ptt[2].action, 1);
    T_EQ_STR(c.ptt[2].name, "T.16000M");
    T_ASSERT(!voice_conf_one_output(&c));
    n = voice_conf_format(&c, out, sizeof out);
    T_EQ_MEM(out, n, full);
    T_EQ_INT(voice_conf_format(&c, out, n), 0); /* no room for the NUL */
    T_EQ_STR(out, "");
    T_EQ_INT(voice_conf_format(&c, out, n + 1u), n);

    T_CASE("voice.conf: Windows line ends, blanks, no line end at the end");
    T_EQ_INT(parse(&c, "\r\n  headset-volume \t 40  \r\n\r\nlatency\tsafe", note), 0);
    T_EQ_INT(c.headset_volume, 40);
    T_EQ_INT(c.latency, AUDIO_LATENCY_SAFE);
}

static void keeps(void)
{
    voice_conf c;
    char out[VOICE_CONF_MAX], again[VOICE_CONF_MAX], note[VOICE_CONF_NOTE_MAX], big[3 * VOICE_CONF_KEEP_MAX];
    size_t i, n = 0;
    T_CASE("voice.conf: what a later release wrote is kept");
    T_EQ_INT(parse(&c, "# mine\nnoise-gate 12 fast\nside-tone 5\n  radio3-volume 40\n", note), 0);
    T_EQ_STR(c.keep, "# mine\nnoise-gate 12 fast\n  radio3-volume 40\n");
    T_ASSERT(voice_conf_format(&c, out, sizeof out) > 0);
    T_ASSERT(strstr(out, "push-to-talk\n# mine\nnoise-gate 12 fast\n  radio3-volume 40\n") != NULL);
    T_EQ_INT(parse(&c, out, note), 0);
    T_ASSERT(voice_conf_format(&c, again, sizeof again) > 0);
    T_EQ_STR(again, out);

    T_CASE("voice.conf: too much to keep");
    for (i = 0; i < sizeof big; i++)
        big[i] = i % 100u == 99u ? '\n' : 'x';
    T_ASSERT(voice_conf_parse(&c, big, sizeof big, note, sizeof note) > 0);
    T_ASSERT(strlen(c.keep) < sizeof c.keep && strlen(c.keep) > sizeof c.keep - 200u);
    T_EQ_STR(note, FILLED(TE(voice_conf_log_not_kept), strtoull(note + 5, NULL, 10)));
    n = voice_conf_format(&c, out, sizeof out);
    T_ASSERT(n > 0);
    T_EQ_INT(voice_conf_parse(&c, "a\0b 1\nside-tone 9\n", 18, note, sizeof note), 1);
    T_EQ_STR(c.keep, "");
    T_EQ_INT(c.sidetone, 9);
}

static void bad_values(void)
{
    static const struct {
        const char *text;
        unsigned line;
        const char *key, *what;
    } t[] = {
        {"input a;b Mic\n", 1, "input", TE(voice_conf_log_device)},
        {"headset \"x\"\n", 1, "headset", TE(voice_conf_log_device)},
        {"\n\nmicrophone-auto yes\n", 3, "microphone-auto", TE(voice_conf_log_switch)},
        {"radio-effects\n", 1, "radio-effects", TE(voice_conf_log_switch)},
        {"side-tone loud\n", 1, "side-tone", TE(voice_conf_log_not_a_number)},
        {"side-tone 1e1\n", 1, "side-tone", TE(voice_conf_log_not_a_number)},
        {"latency 5\n", 1, "latency", TE(voice_conf_log_latency)},
        {"push-to-talk tx key NoSuchKey\n", 1, "push-to-talk", TE(voice_conf_log_keys)},
    };
    voice_conf c;
    char note[VOICE_CONF_NOTE_MAX], text[2 * AUDIO_ID_MAX], out[VOICE_CONF_MAX];
    size_t i;
    T_CASE("voice.conf: a value nobody can read leaves the default");
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        T_EQ_INT(parse(&c, t[i].text, note), 1);
        T_EQ_STR(note, FILLED(TE(voice_conf_log_line), (unsigned long long)t[i].line, t[i].key, t[i].what));
        is_default(&c);
    }
    T_CASE("voice.conf: numbers beyond their range");
    T_EQ_INT(parse(&c, "microphone-volume 401\nheadset-volume -1\nspeaker-volume 99999999999\nside-tone 100\n", note), 3);
    T_EQ_STR(note, FILLED(TE(voice_conf_log_line), 1ull, "microphone-volume", TE(voice_conf_log_too_high)));
    T_EQ_INT(c.mic_volume, 400);
    T_EQ_INT(c.headset_volume, 0);
    T_EQ_INT(c.speaker_volume, 200);
    T_EQ_INT(c.sidetone, 100);
    T_EQ_INT(voice_conf_parse(&c, "side-tone x\n", 12, note, 8), 1); /* a short note */
    T_EQ_STR(note, "line 1:");

    T_CASE("voice.conf: the bindings that can be read stay");
    T_EQ_INT(parse(&c, "push-to-talk tx key F9; tx pedal 1;; tx mouse 5\n", note), 1);
    T_EQ_INT(c.nptt, 2);
    T_EQ_INT(c.ptt[1].kind, PTT_MOUSE);

    T_CASE("voice.conf: an id that is too long, a name that is cut");
    memcpy(text, "input ", 6);
    memset(text + 6, 'i', AUDIO_ID_MAX);
    text[6 + AUDIO_ID_MAX] = '\0';
    T_EQ_INT(parse(&c, text, note), 1);
    is_default(&c);
    text[6 + AUDIO_ID_MAX - 1] = '\0';
    T_EQ_INT(parse(&c, text, note), 0);
    T_EQ_INT(strlen(c.dev[AUDIO_INPUT].id), AUDIO_ID_MAX - 1);
    T_ASSERT(voice_conf_format(&c, out, sizeof out) > 0);
    memcpy(text, "input a ", 8);
    for (i = 8; i < 8 + 2 * AUDIO_NAME_MAX; i += 2)
        memcpy(text + i, "\xc3\xb6", 2);
    text[i] = '\0';
    T_EQ_INT(parse(&c, text, note), 0);
    T_EQ_INT(strlen(c.dev[AUDIO_INPUT].name), AUDIO_NAME_MAX - 2); /* whole characters only */

    T_CASE("voice.conf: what cannot be written is not");
    voice_conf_defaults(&c);
    memcpy(c.dev[AUDIO_INPUT].id, "a b", 4);
    T_EQ_INT(voice_conf_format(&c, out, sizeof out), 0);
    voice_conf_defaults(&c);
    c.nptt = 1; /* no kind */
    T_EQ_INT(voice_conf_format(&c, out, sizeof out), 0);
    voice_conf_defaults(&c);
    memcpy(c.dev[AUDIO_INPUT].id, "a", 2);
    memcpy(c.dev[AUDIO_INPUT].name, "x\nside-tone 50", 15);
    T_ASSERT(voice_conf_format(&c, out, sizeof out) > 0);
    T_EQ_INT(parse(&c, out, note), 0);
    T_EQ_INT(c.sidetone, 0);
}

/* The largest file there can be fits. */
static void largest(void)
{
    static voice_conf c, d;
    char out[VOICE_CONF_MAX], note[VOICE_CONF_NOTE_MAX];
    size_t i;
    T_CASE("voice.conf: everything at its longest");
    voice_conf_defaults(&c);
    for (i = 0; i < AUDIO_STREAMS; i++) {
        memset(c.dev[i].id, 'i', AUDIO_ID_MAX - 1);
        memset(c.dev[i].name, 'n', AUDIO_NAME_MAX - 1);
    }
    c.nptt = PTT_BINDINGS_MAX;
    for (i = 0; i < c.nptt; i++) {
        c.ptt[i].kind = PTT_JOY;
        c.ptt[i].action = 31;
        c.ptt[i].code = PTT_BUTTONS_MAX;
        memset(c.ptt[i].joy, 'j', PTT_ID_MAX - 1);
        memset(c.ptt[i].name, 'n', PTT_NAME_MAX - 1);
    }
    memset(c.keep, 'k', sizeof c.keep - 2u);
    c.keep[sizeof c.keep - 2u] = '\n';
    i = voice_conf_format(&c, out, sizeof out);
    T_ASSERT(i > VOICE_CONF_KEEP_MAX);
    T_EQ_INT(voice_conf_parse(&d, out, i, note, sizeof note), 0);
    T_EQ_INT(d.nptt, PTT_BINDINGS_MAX);
    T_EQ_STR(d.keep, c.keep);
    T_EQ_STR(d.dev[AUDIO_SPEAKER].name, c.dev[AUDIO_SPEAKER].name);
}

static int near(float a, float b) { return fabsf(a - b) < 1e-5f; }

static void for_engine(void)
{
    voice_conf c;
    voice_settings s;
    T_CASE("voice.conf: what the engine is told");
    voice_conf_defaults(&c);
    voice_conf_settings(&c, &s);
    T_ASSERT(near(s.mic_gain, 1) && near(s.headset_volume, 1) && near(s.speaker_volume, 1) && near(s.sidetone, 0));
    T_ASSERT(s.agc && s.half_duplex && !s.listen);
    c.mic_auto = 0;
    c.mic_volume = VOICE_CONF_MIC_MAX;
    c.headset_volume = 50;
    c.speaker_volume = 0;
    c.sidetone = 100;
    voice_conf_settings(&c, &s);
    T_ASSERT(near(s.mic_gain, 16) && near(s.headset_volume, 0.25f) && near(s.speaker_volume, 0) && near(s.sidetone, 1));
    T_ASSERT(!s.agc);

    T_CASE("voice.conf: the sound of a radio");
    T_EQ_INT(voice_conf_fx(&c, 122800), VOICE_FX_VHF);
    T_EQ_INT(voice_conf_fx(&c, 8891), VOICE_FX_HF_SQUELCH);
    c.hf_squelch = 0;
    T_EQ_INT(voice_conf_fx(&c, 8891), VOICE_FX_HF);
    T_EQ_INT(voice_conf_fx(&c, 30000), VOICE_FX_VHF);
    c.effects = 0;
    T_EQ_INT(voice_conf_fx(&c, 122800), VOICE_FX_OFF);
    T_EQ_INT(voice_conf_fx(&c, 8891), VOICE_FX_OFF);
}

void suite_voice_conf(void); /* suites.h */
void suite_voice_conf(void)
{
    defaults();
    round_trip();
    keeps();
    bad_values();
    largest();
    for_engine();
}

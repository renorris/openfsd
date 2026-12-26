/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The text of voice.conf (see conf.h). */
#include "voice/conf.h"

#include <string.h>

#include "core/buf.h"
#include "core/slice.h"
#include "text/voice.h"

#define HF_BELOW_KHZ 30000u

void voice_conf_defaults(voice_conf *c)
{
    memset(c, 0, sizeof *c);
    c->mic_auto = 1;
    c->mic_volume = c->headset_volume = c->speaker_volume = 100;
    c->latency = AUDIO_LATENCY_NORMAL;
    c->effects = 1;
    c->hf_squelch = 1;
}

/* ---- the names ---------------------------------------------------------------- */

static const char *const device_key[AUDIO_STREAMS] = {"input", "headset", "speaker"};
static const char *const latency_word[] = {"normal", "low", "safe"}; /* by audio_latency */
#define LATENCIES (sizeof latency_word / sizeof latency_word[0])
#define PTT_KEYWORD "push-to-talk"

typedef struct {
    const char *key;
    uint8_t *(*at)(voice_conf *c);
} switch_key;

static uint8_t *at_auto(voice_conf *c) { return &c->mic_auto; }
static uint8_t *at_effects(voice_conf *c) { return &c->effects; }
static uint8_t *at_squelch(voice_conf *c) { return &c->hf_squelch; }
static uint8_t *at_unfocused(voice_conf *c) { return &c->mute_unfocused; }

static const switch_key switches[] = {
    {"microphone-auto", at_auto},
    {"radio-effects", at_effects},
    {"hf-squelch", at_squelch},
    {"mute-unfocused", at_unfocused},
};
#define SWITCHES (sizeof switches / sizeof switches[0])

typedef struct {
    const char *key;
    uint16_t max;
    uint16_t *(*at)(voice_conf *c);
} number_key;

static uint16_t *at_mic(voice_conf *c) { return &c->mic_volume; }
static uint16_t *at_headset(voice_conf *c) { return &c->headset_volume; }
static uint16_t *at_speaker(voice_conf *c) { return &c->speaker_volume; }
static uint16_t *at_sidetone(voice_conf *c) { return &c->sidetone; }

static const number_key numbers[] = {
    {"microphone-volume", VOICE_CONF_MIC_MAX, at_mic},
    {"headset-volume", VOICE_CONF_VOLUME_MAX, at_headset},
    {"speaker-volume", VOICE_CONF_VOLUME_MAX, at_speaker},
    {"side-tone", VOICE_CONF_SIDETONE_MAX, at_sidetone},
};
#define NUMBERS (sizeof numbers / sizeof numbers[0])

/* ---- reading ------------------------------------------------------------------ */

static slice trim(slice s)
{
    while (s.n > 0 && (s.p[0] == ' ' || s.p[0] == '\t'))
        s = slice_drop(s, 1);
    while (s.n > 0 && (s.p[s.n - 1] == ' ' || s.p[s.n - 1] == '\t'))
        s.n--;
    return s;
}

/* Takes the first word off *s. */
static slice word(slice *s)
{
    slice w;
    *s = trim(*s);
    w = *s;
    w.n = 0;
    while (w.n < s->n && s->p[w.n] != ' ' && s->p[w.n] != '\t')
        w.n++;
    *s = trim(slice_drop(*s, w.n));
    return w;
}

/* For the user: no control characters, cut between two characters. */
static void copy_name(char out[AUDIO_NAME_MAX], slice in)
{
    size_t n = in.n < AUDIO_NAME_MAX ? in.n : AUDIO_NAME_MAX - 1u, i;
    while (n > 0 && n < in.n && ((unsigned char)in.p[n] & 0xc0u) == 0x80u)
        n--;
    for (i = 0; i < n; i++)
        out[i] = (unsigned char)in.p[i] < 0x20u || in.p[i] == 0x7f ? ' ' : in.p[i];
    out[n] = '\0';
}

/* As audio.h promises an id: else audio_select refuses it. */
static int id_ok(slice id)
{
    size_t i;
    for (i = 0; i < id.n; i++)
        if (id.p[i] <= 0x20 || id.p[i] >= 0x7f || id.p[i] == ';' || id.p[i] == '"')
            return 0;
    return id.n > 0 && id.n < AUDIO_ID_MAX;
}

/* What is wrong with a value, NULL: nothing. */
static const char *read_device(voice_conf_device *d, slice v)
{
    slice id = word(&v);
    memset(d, 0, sizeof *d);
    if (id.n == 0)
        return NULL;
    if (!id_ok(id))
        return TE(voice_conf_log_device);
    memcpy(d->id, id.p, id.n);
    copy_name(d->name, v);
    return NULL;
}

static const char *read_switch(uint8_t *at, slice v)
{
    if (slice_eq_cstr(v, "on"))
        *at = 1;
    else if (slice_eq_cstr(v, "off"))
        *at = 0;
    else
        return TE(voice_conf_log_switch);
    return NULL;
}

static const char *read_number(uint16_t *at, unsigned max, slice v)
{
    int64_t k;
    if (slice_to_i64(v, &k) != 0)
        return TE(voice_conf_log_not_a_number);
    *at = (uint16_t)(k < 0 ? 0 : k > (int64_t)max ? (int64_t)max : k);
    return k < 0 ? TE(voice_conf_log_too_low) : k > (int64_t)max ? TE(voice_conf_log_too_high) : NULL;
}

static const char *read_latency(uint8_t *at, slice v)
{
    size_t i;
    for (i = 0; i < LATENCIES; i++)
        if (slice_eq_cstr(v, latency_word[i])) {
            *at = (uint8_t)i;
            return NULL;
        }
    return TE(voice_conf_log_latency);
}

static const char *read_ptt(voice_conf *c, slice v)
{
    size_t given = 0, i;
    int in = 0;
    for (i = 0; i < v.n; i++) { /* the pieces between ';' that are not blank */
        if (v.p[i] == ';')
            in = 0;
        else if (!in && v.p[i] != ' ' && v.p[i] != '\t') {
            in = 1;
            given++;
        }
    }
    memset(c->ptt, 0, sizeof c->ptt);
    c->nptt = ptt_parse_list(v, c->ptt, PTT_BINDINGS_MAX);
    return c->nptt < given ? TE(voice_conf_log_keys) : NULL;
}

/* 1: the line's setting is known, *wrong is what is the matter with it. */
static int known(voice_conf *c, slice key, slice v, const char **wrong)
{
    size_t i;
    for (i = 0; i < AUDIO_STREAMS; i++)
        if (slice_eq_cstr(key, device_key[i])) {
            *wrong = read_device(&c->dev[i], v);
            return 1;
        }
    for (i = 0; i < SWITCHES; i++)
        if (slice_eq_cstr(key, switches[i].key)) {
            *wrong = read_switch(switches[i].at(c), v);
            return 1;
        }
    for (i = 0; i < NUMBERS; i++)
        if (slice_eq_cstr(key, numbers[i].key)) {
            *wrong = read_number(numbers[i].at(c), numbers[i].max, v);
            return 1;
        }
    if (slice_eq_cstr(key, "latency"))
        *wrong = read_latency(&c->latency, v);
    else if (slice_eq_cstr(key, PTT_KEYWORD))
        *wrong = read_ptt(c, v);
    else
        return 0;
    return 1;
}

/* wrong NULL: the line is no setting, and there is no room to keep it. */
static void write_note(char *note, size_t cap, uint64_t line, slice key, const char *wrong)
{
    char name[41];
    size_t n = key.n < sizeof name ? key.n : sizeof name - 1u;
    if (note == NULL || cap == 0 || note[0] != '\0')
        return;
    memcpy(name, key.p, n);
    name[n] = '\0';
    if (wrong != NULL)
        (void)text_snprintf(note, cap, TE(voice_conf_log_line), (unsigned long long)line, name, wrong);
    else
        (void)text_snprintf(note, cap, TE(voice_conf_log_not_kept), (unsigned long long)line);
}

size_t voice_conf_parse(voice_conf *c, const char *text, size_t n, char *note, size_t cap)
{
    const char *end = text + n, *p = text;
    size_t kept = 0, bad = 0;
    uint64_t at = 0;
    voice_conf_defaults(c);
    if (note != NULL && cap > 0)
        note[0] = '\0';
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        slice raw = slice_make(p, (size_t)((nl != NULL ? nl : end) - p)), v, key;
        const char *wrong = NULL;
        int lost = 0;
        at++;
        p = nl != NULL ? nl + 1 : end;
        if (raw.n > 0 && raw.p[raw.n - 1] == '\r')
            raw.n--;
        v = raw;
        key = word(&v);
        if (key.n == 0)
            continue;
        if (key.p[0] == '#' || !known(c, key, v, &wrong)) {
            if (memchr(raw.p, '\0', raw.n) != NULL || raw.n + 2u > sizeof c->keep - kept) {
                lost = 1;
            } else {
                memcpy(c->keep + kept, raw.p, raw.n);
                kept += raw.n;
                c->keep[kept++] = '\n';
                c->keep[kept] = '\0';
            }
        }
        if (wrong != NULL || lost) {
            bad++;
            write_note(note, cap, at, key, lost ? NULL : wrong);
        }
    }
    return bad;
}

/* ---- writing ------------------------------------------------------------------- */

size_t voice_conf_format(const voice_conf *c, char *out, size_t cap)
{
    voice_conf m = *c; /* for the tables, which give places to write to */
    char list[PTT_LIST_TEXT_MAX];
    buf t;
    size_t i, n;
    buf_init(&t, VOICE_CONF_MAX - 1u);
    for (i = 0; i < AUDIO_STREAMS; i++) {
        buf_puts(&t, device_key[i]);
        if (c->dev[i].id[0] != '\0') {
            if (!id_ok(slice_cstr(c->dev[i].id)))
                t.err = 1;
            buf_putc(&t, ' ');
            buf_puts(&t, c->dev[i].id);
            if (c->dev[i].name[0] != '\0') {
                char name[AUDIO_NAME_MAX];
                copy_name(name, slice_cstr(c->dev[i].name));
                buf_putc(&t, ' ');
                buf_puts(&t, name);
            }
        }
        buf_putc(&t, '\n');
    }
    for (i = 0; i < NUMBERS; i++) {
        buf_puts(&t, numbers[i].key);
        buf_putc(&t, ' ');
        buf_put_u64(&t, *numbers[i].at(&m));
        buf_putc(&t, '\n');
    }
    for (i = 0; i < SWITCHES; i++) {
        buf_puts(&t, switches[i].key);
        buf_puts(&t, *switches[i].at(&m) ? " on\n" : " off\n");
    }
    buf_puts(&t, "latency ");
    buf_puts(&t, latency_word[c->latency < LATENCIES ? c->latency : 0]);
    buf_puts(&t, "\n" PTT_KEYWORD);
    if (c->nptt > 0) {
        if (c->nptt > PTT_BINDINGS_MAX || ptt_format_list(c->ptt, c->nptt, list, sizeof list) == 0)
            t.err = 1;
        else {
            buf_putc(&t, ' ');
            buf_puts(&t, list);
        }
    }
    buf_putc(&t, '\n');
    buf_puts(&t, c->keep);
    n = t.err || t.len >= cap ? 0 : t.len;
    if (n > 0)
        memcpy(out, t.p, n);
    if (cap > 0)
        out[n] = '\0';
    buf_free(&t);
    return n;
}

/* ---- for the engine --------------------------------------------------------------- */

/* The square: halfway down sounds about half as loud. */
float voice_conf_gain(unsigned percent)
{
    float g = (float)percent / 100.0f;
    return g * g;
}

void voice_conf_settings(const voice_conf *c, voice_settings *s)
{
    voice_settings_defaults(s);
    s->mic_gain = voice_conf_gain(c->mic_volume);
    s->headset_volume = voice_conf_gain(c->headset_volume);
    s->speaker_volume = voice_conf_gain(c->speaker_volume);
    s->sidetone = voice_conf_gain(c->sidetone);
    s->agc = c->mic_auto;
}

voice_fx_mode voice_conf_fx(const voice_conf *c, uint32_t freq_khz)
{
    if (!c->effects)
        return VOICE_FX_OFF;
    if (freq_khz >= HF_BELOW_KHZ)
        return VOICE_FX_VHF;
    return c->hf_squelch ? VOICE_FX_HF_SQUELCH : VOICE_FX_HF;
}

int voice_conf_one_output(const voice_conf *c)
{
    return strcmp(c->dev[AUDIO_HEADSET].id, c->dev[AUDIO_SPEAKER].id) == 0;
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The voice settings, their devices and tests (voiceset.h). */
#include "gui/voiceset.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "app/keys.h"
#include "core/atomic.h"
#include "core/log.h"
#include "gui/model.h"
#include "net/fs.h"
#include "voice/capture.h"
#include "voice/codec.h"
#include "voice/radiofx.h"

#define SAVE_US 400000u       /* after the last change: a slider changes all the time */
#define SAVE_TRIES 5
#define LOOK_US 1500000u      /* a new look at the devices */
#define FIRST_LOOK_US 50000u
#define WAIT_US 15000000u     /* the system may ask the user about the microphone */
#define HINT_US 1500000u
#define OPEN_US 8000000u

#define TAKE_FRAMES (GVO_TAKE_S * 50u)
#define TAKE_QUALITY 160u     /* a good signal, not the best: about 26 dB */
#define REST_FRAMES 15u       /* silence at the end: what the device still has is heard */
#define CHIME_FRAMES 70u
#define QUIET 0.002f          /* a peak below this is no speech */
#define TOO_LOUD 0.99f

/* What the sound callbacks are to do. The page's thread sets all of it up
 * while the job is JOB_NONE and no callback is inside (enter), then the job;
 * from then on the rest is the callbacks', which say how far they are in the
 * a32 below. */
enum { JOB_NONE = 0, JOB_TAKE, JOB_PLAY, JOB_CHIME };

typedef struct {
    a32 job;
    a32 inside;               /* callbacks at work */
    a32 finished;
    a32 at;                   /* frames recorded, or played */
    a32 heard;                /* the microphone gave more than silence */
    a32 peak;                 /* float: since the page looked last */
    a32 loudest;              /* float: of the microphone as it came */
    a32 mic_gain, volume;     /* floats; may change meanwhile */
    a32 agc;
    /* the recording */
    voice_capture cap;
    voice_encoder *enc;
    voice_decoder *dec;
    voice_fx fx;
    uint32_t frames;
    uint8_t len[TAKE_FRAMES];
    uint8_t opus[TAKE_FRAMES][VOICE_OPUS_MAX];
    /* the output */
    uint32_t played;
    size_t have;              /* samples left at the end of block */
    float block[VOICE_FRAME];
} take;

struct gvo {
    gvo_config cfg;
    char dir[1024];
    int keep_file;            /* it could not be read: never write over it */
    uint64_t save_us;         /* 0: saved */
    int tries;
    int shown;
    audio *a;
    audio_devinfo found[AUDIO_LIST_MAX];
    size_t nfound;
    int looked;
    uint64_t look_us;
    ptt *p;
    int next;                 /* the test to begin once the devices are closed */
    int kept;                 /* there is a recording */
    uint64_t since_us, last_us;
    take t;
    gvo_view v;
};

/* ---- pure ------------------------------------------------------------------ */

static void copy(char *out, size_t cap, const char *in)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, in);
}

void gvo_choose(gvo_choices *out, const audio_devinfo *found, size_t n, int looked, const voice_conf_device *chosen,
                int input)
{
    gvo_choice *c = &out->c[0];
    gm_str s;
    size_t i;
    memset(out, 0, sizeof *out);
    gm_str_init(&s, c->text, sizeof c->text);
    gm_str_puts(&s, "System default");
    for (i = 0; i < n; i++)
        if (!found[i].input == !input && found[i].is_default) {
            gm_str_puts(&s, " (");
            gm_str_puts(&s, found[i].name);
            gm_str_putc(&s, ')');
            break;
        }
    out->n = 1;
    for (i = 0; i < n && out->n < (int)GVO_CHOICES - 1; i++) {
        if (!found[i].input != !input)
            continue;
        c = &out->c[out->n];
        memcpy(c->dev.id, found[i].id, sizeof c->dev.id);
        memcpy(c->dev.name, found[i].name, sizeof c->dev.name);
        copy(c->text, sizeof c->text, found[i].name[0] ? found[i].name : "Unnamed device");
        if (strcmp(c->dev.id, chosen->id) == 0)
            out->sel = out->n;
        out->n++;
    }
    if (chosen->id[0] != '\0' && out->sel == 0) {
        c = &out->c[out->n];
        c->dev = *chosen;
        gm_str_init(&s, c->text, sizeof c->text);
        gm_str_puts(&s, chosen->name[0] ? chosen->name : "The chosen device");
        if (looked) {
            gm_str_puts(&s, " (not connected)");
            out->gone = 1;
        }
        out->sel = out->n++;
    }
}

float gvo_meter(float peak)
{
    float db;
    if (!(peak > 0.002f)) /* and what is not a number */
        return 0.0f;
    if (peak >= 1.0f)
        return 1.0f;
    db = 20.0f * log10f(peak);
    return db <= -54.0f ? 0.0f : 1.0f + db / 54.0f;
}

const char *gvo_allow(int os)
{
    switch (os) {
    case GVO_WINDOWS:
        return "Windows allows it under Settings, Privacy & security, Microphone: switch on microphone access, also for "
               "desktop apps.";
    case GVO_MACOS:
        return "macOS allows it under System Settings, Privacy & Security, Microphone: switch on openfsd there, then "
               "close openfsd and open it again.";
    default: return "Look in your desktop's sound settings whether it is muted.";
    }
}

/* ---- the sound callbacks ---------------------------------------------------- */

/* The job, for a callback that begins; leave when it is done. Counting before
 * the job is read, and the page's thread the other way round (idle), means
 * that one of the two always sees the other. */
static uint32_t enter(take *t)
{
    (void)a32_add(&t->inside, 1u);
    return a32_load(&t->finished) ? JOB_NONE : a32_load(&t->job);
}

static void leave(take *t) { (void)a32_add(&t->inside, 0xffffffffu); }

static void louder(a32 *at, float peak)
{
    if (peak > a32_load_f(at))
        a32_store_f(at, peak);
}

static void record(take *t, const float *pcm, size_t n)
{
    float peak = voice_peak(pcm, n);
    louder(&t->loudest, peak);
    if (a32_load(&t->heard) == 0) { /* until the user has allowed it there is digital silence */
        if (!(peak > 0.0f))
            return;
        a32_store(&t->heard, 1);
    }
    while (n > 0) {
        size_t k = voice_capture_fill(&t->cap, pcm, n);
        int len;
        pcm += k;
        n -= k;
        if (t->cap.have < VOICE_FRAME)
            break;
        voice_capture_level(&t->cap, a32_load_f(&t->mic_gain), a32_load(&t->agc) != 0, 1);
        louder(&t->peak, voice_peak(t->cap.frame, VOICE_FRAME));
        len = voice_encode(t->enc, t->cap.frame, t->opus[t->frames]);
        t->len[t->frames] = (uint8_t)(len > 0 ? len : 0);
        voice_capture_next(&t->cap, 0);
        a32_store(&t->at, ++t->frames);
        if (t->frames == TAKE_FRAMES) {
            a32_store(&t->finished, 1);
            return;
        }
    }
}

static void on_capture(void *ud, const float *pcm, size_t n)
{
    take *t = ud;
    if (enter(t) == JOB_TAKE)
        record(t, pcm, n);
    leave(t);
}

/* Two notes, the second a third below, as in a cabin. */
static float chime(uint32_t i)
{
    static const float hz[2] = {659.3f, 523.3f};
    float x = 0.0f;
    uint32_t k;
    for (k = 0; k < 2; k++) {
        uint32_t from = k * VOICE_RATE * 45u / 100u;
        float s;
        if (i < from)
            break;
        s = (float)(i - from) / (float)VOICE_RATE;
        x += 0.25f * (s < 0.005f ? s / 0.005f : 1.0f) * expf(-4.5f * s) * sinf(6.2831853f * hz[k] * s);
    }
    return x;
}

/* The next 20 ms into block. 0: there are none. */
static int next_block(take *t, uint32_t job)
{
    uint32_t i = t->played, tail = (VOICE_FX_TAIL + VOICE_FRAME - 1u) / VOICE_FRAME, k;
    uint32_t sound = job == JOB_CHIME ? CHIME_FRAMES : t->frames;
    if (i >= sound + tail + REST_FRAMES)
        return 0;
    memset(t->block, 0, sizeof t->block);
    if (job == JOB_CHIME) {
        for (k = 0; k < VOICE_FRAME && i < sound; k++)
            t->block[k] = chime(i * VOICE_FRAME + k);
    } else if (i < sound + tail) {
        voice_fx_begin(&t->fx, VOICE_FRAME);
        if (i < sound) {
            if (t->len[i] > 0)
                (void)voice_decode(t->dec, t->opus[i], t->len[i], t->block);
            else
                voice_conceal(t->dec, t->block, VOICE_FRAME);
            voice_fx_add(&t->fx, t->block, TAKE_QUALITY, 1.0f);
        }
        voice_fx_end(&t->fx, t->block);
    }
    t->have = VOICE_FRAME;
    a32_store(&t->at, ++t->played);
    return 1;
}

static void play(take *t, uint32_t job, float *pcm, size_t n)
{
    float volume = a32_load_f(&t->volume), peak = 0.0f;
    while (n > 0) {
        size_t k, i;
        if (t->have == 0 && !next_block(t, job)) {
            a32_store(&t->finished, 1);
            break;
        }
        k = n < t->have ? n : t->have;
        for (i = 0; i < k; i++)
            pcm[i] = t->block[VOICE_FRAME - t->have + i] * volume;
        if (voice_peak(pcm, k) > peak)
            peak = voice_peak(pcm, k);
        t->have -= k;
        pcm += k;
        n -= k;
    }
    louder(&t->peak, peak);
}

static void on_play(void *ud, audio_stream out, float *pcm, size_t n)
{
    take *t = ud;
    uint32_t job = enter(t);
    (void)out; /* one output at a time */
    if (job == JOB_PLAY || job == JOB_CHIME)
        play(t, job, pcm, n);
    leave(t);
}

/* ---- the settings ------------------------------------------------------------- */

int gvo_path(const gvo *g, char *out, size_t cap)
{
    gm_str s;
    if (g->dir[0] == '\0')
        return -1;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, g->dir);
#ifdef _WIN32
    gm_str_putc(&s, '\\'); /* an adapter gets it on its command line */
#else
    gm_str_putc(&s, '/');
#endif
    gm_str_puts(&s, VOICE_CONF_FILE);
    return s.n + 1u < cap ? 0 : -1;
}

static void load(gvo *g)
{
    char path[1100], text[VOICE_CONF_MAX], note[VOICE_CONF_NOTE_MAX];
    size_t n = 0;
    int r;
    voice_conf_defaults(&g->v.conf);
    if (gvo_path(g, path, sizeof path) != 0)
        return;
    r = keys_private_read(path, text, sizeof text, &n);
    if (r == 0) {
        if (voice_conf_parse(&g->v.conf, text, n, note, sizeof note) > 0)
            log_msg(LOG_WARN, "client: %s: %s", path, note);
    } else if (r != 1) {
        g->keep_file = g->v.unsaved = 1;
        log_msg(LOG_WARN, "client: cannot read %s: it stays as it is, and changes to the voice settings are not saved", path);
    }
}

int gvo_flush(gvo *g)
{
    char path[1100], text[VOICE_CONF_MAX];
    size_t n;
    if (g->save_us == 0)
        return g->v.unsaved ? -1 : 0;
    if (g->keep_file || gvo_path(g, path, sizeof path) != 0) {
        g->save_us = 0;
        return -1;
    }
    n = voice_conf_format(&g->v.conf, text, sizeof text);
    if (n > 0 && fs_mkdir(g->dir) == 0 && keys_private_write(path, text, n) == 0) {
        g->save_us = 0;
        g->tries = 0;
        g->v.unsaved = 0;
        return 0;
    }
    /* on Windows an adapter may just be reading it */
    if (++g->tries >= SAVE_TRIES) {
        g->save_us = 0;
        g->tries = 0;
        g->v.unsaved = 1;
        log_msg(LOG_WARN, "client: cannot save the voice settings in %s", path);
    }
    return -1;
}

static void choices(gvo *g)
{
    int s;
    for (s = 0; s < AUDIO_STREAMS; s++)
        gvo_choose(&g->v.dev[s], g->found, g->nfound, g->looked, &g->v.conf.dev[s], s == AUDIO_INPUT);
}

static void set_volume(gvo *g)
{
    const voice_conf *c = &g->v.conf;
    a32_store_f(&g->t.mic_gain, voice_conf_gain(c->mic_volume));
    a32_store(&g->t.agc, c->mic_auto);
    a32_store_f(&g->t.volume, voice_conf_gain(g->v.test == GVO_TEST_SPEAKER ? c->speaker_volume : c->headset_volume));
}

static void name_keys(gvo *g)
{
    size_t i;
    for (i = 0; i < g->v.conf.nptt; i++)
        if (ptt_label(g->p, &g->v.conf.ptt[i], g->v.key[i], sizeof g->v.key[i]) == 0)
            g->v.key[i][0] = '\0';
}

/* The settings to the devices and keys in use. */
static void apply(gvo *g)
{
    const voice_conf *c = &g->v.conf;
    int s;
    choices(g);
    set_volume(g);
    if (g->a != NULL) {
        for (s = 0; s < AUDIO_STREAMS; s++)
            (void)audio_select(g->a, (audio_stream)s, c->dev[s].id);
        audio_set_latency(g->a, (audio_latency)c->latency);
    }
    if (g->p != NULL)
        (void)ptt_bind(g->p, c->ptt, c->nptt);
    name_keys(g);
}

void gvo_set(gvo *g, const voice_conf *c, uint64_t now_us)
{
    if (memcmp(&g->v.conf, c, sizeof *c) == 0)
        return;
    memmove(&g->v.conf, c, sizeof *c);
    g->save_us = now_us + SAVE_US;
    apply(g);
}

/* ---- the tests ------------------------------------------------------------------ */

static void say(gvo *g, int bad, const char *a, const char *b)
{
    gm_str s;
    gm_str_init(&s, g->v.note, sizeof g->v.note);
    gm_str_puts(&s, a);
    if (b[0]) {
        gm_str_putc(&s, ' ');
        gm_str_puts(&s, b);
    }
    g->v.note_of = g->v.test;
    g->v.bad = bad;
}

static void close_all(gvo *g)
{
    int s;
    a32_store(&g->t.job, JOB_NONE);
    if (g->a != NULL)
        for (s = 0; s < AUDIO_STREAMS; s++)
            audio_use(g->a, (audio_stream)s, 0);
}

static void finish(gvo *g)
{
    close_all(g);
    g->v.test = GVO_TEST_NONE;
    g->v.phase = GVO_IDLE;
    g->v.level = g->v.done = 0.0f;
}

/* After close_all: no device is open and no callback at work. (A status may
 * be a moment old: the count is what the memory of a test goes by.) */
static int idle(gvo *g)
{
    int s;
    audio_status st;
    if (a32_add(&g->t.inside, 0) != 0)
        return 0;
    for (s = 0; s < AUDIO_STREAMS; s++) {
        audio_get_status(g->a, (audio_stream)s, &st);
        if (st.state != AUDIO_OFF)
            return 0;
    }
    return 1;
}

/* Once it is idle: nobody's voice stays here after the test. */
static void forget(gvo *g)
{
    take *t = &g->t;
    memset(t->opus, 0, sizeof t->opus);
    memset(t->len, 0, sizeof t->len);
    memset(t->block, 0, sizeof t->block);
    memset(&t->cap, 0, sizeof t->cap);
    memset(&t->fx, 0, sizeof t->fx);
    t->frames = 0;
    voice_encoder_reset(t->enc);
    voice_decoder_reset(t->dec);
    g->kept = 0;
}

/* Once it is idle. */
static void begin(gvo *g, uint32_t job, audio_stream s, uint64_t now)
{
    take *t = &g->t;
    a32_store(&t->at, 0);
    a32_store(&t->finished, 0);
    a32_store_f(&t->peak, 0.0f);
    t->played = 0;
    t->have = 0;
    if (job == JOB_TAKE) {
        g->kept = 1;
        t->frames = 0;
        a32_store(&t->heard, 0);
        a32_store_f(&t->loudest, 0.0f);
        voice_capture_init(&t->cap);
        voice_encoder_reset(t->enc);
    } else if (job == JOB_PLAY) {
        voice_decoder_reset(t->dec);
        voice_fx_init(&t->fx, g->v.conf.effects ? VOICE_FX_VHF : VOICE_FX_OFF, 1u);
    }
    set_volume(g);
    g->since_us = now;
    a32_store(&t->job, job);
    audio_use(g->a, s, 1);
}

void gvo_test(gvo *g, int test, uint64_t now_us)
{
    (void)now_us;
    if (g->a == NULL || !g->shown)
        return;
    gvo_learn(g, 0);
    finish(g);
    g->v.note[0] = '\0';
    g->next = test;
    if (test == GVO_TEST_MIC && (g->t.enc == NULL || g->t.dec == NULL)) {
        voice_config c;
        voice_config_defaults(&c); /* as it is sent later */
        if (g->t.enc == NULL)
            g->t.enc = voice_encoder_new(c.bitrate, c.complexity);
        if (g->t.dec == NULL)
            g->t.dec = voice_decoder_new();
        if (g->t.enc == NULL || g->t.dec == NULL)
            g->next = GVO_TEST_NONE;
    }
    if (g->next != GVO_TEST_NONE) { /* shown at once; it begins in gvo_step */
        g->v.test = test;
        g->v.phase = GVO_OPENING;
    }
}

/* A device that is not there or does not open. 1: the test is over. */
static int no_device(gvo *g, audio_stream s, uint64_t now)
{
    audio_status st;
    audio_get_status(g->a, s, &st);
    if (st.state != AUDIO_MISSING && st.state != AUDIO_FAILED) {
        if (st.state == AUDIO_ON || now - g->since_us < OPEN_US)
            return 0;
        say(g, 1, "The device does not answer. Choose another one.", "");
    } else if (s == AUDIO_INPUT && strstr(st.text, "privacy settings") != NULL) {
        say(g, 1, "The system does not let openfsd use the microphone.", gvo_allow(g->cfg.os));
    } else {
        say(g, 1, st.text, "");
    }
    finish(g);
    return 1;
}

static void step_mic(gvo *g, uint64_t now)
{
    take *t = &g->t;
    if (a32_load(&t->job) == JOB_TAKE) {
        if (a32_load(&t->finished)) {
            close_all(g);
            g->v.phase = GVO_PLAYING;
            g->v.done = 0.0f;
        } else if (a32_load(&t->heard)) {
            if (g->v.phase == GVO_OPENING)
                g->v.note[0] = '\0';
            g->v.phase = GVO_RECORDING;
            g->v.done = (float)a32_load(&t->at) / (float)TAKE_FRAMES;
            (void)no_device(g, AUDIO_INPUT, now); /* unplugged meanwhile */
        } else if (no_device(g, AUDIO_INPUT, now)) {
            return;
        } else if (now - g->since_us >= WAIT_US) {
            say(g, 1, "The microphone gives only silence. It may be muted, or the system does not let openfsd use it.",
                gvo_allow(g->cfg.os));
            finish(g);
        } else if (now - g->since_us >= HINT_US && g->v.note[0] == '\0') {
            say(g, 0, "Waiting for the microphone. If your system asks whether openfsd may use it, allow it.", "");
        }
        return;
    }
    if (a32_load(&t->job) == JOB_NONE) {
        if (idle(g))
            begin(g, JOB_PLAY, AUDIO_HEADSET, now);
        return;
    }
    g->v.done = (float)a32_load(&t->at) / (float)(t->frames + REST_FRAMES);
    if (a32_load(&t->finished)) {
        float loudest = a32_load_f(&t->loudest);
        if (loudest < QUIET)
            say(g, 1, "Hardly any sound came in. Is it the right microphone, and is it switched on?", "");
        else if (loudest >= TOO_LOUD)
            say(g, 1, "Your microphone is too loud and distorts. Turn it down in the system's sound settings.", "");
        else
            say(g, 0, "That is how others hear you. If you heard nothing, choose another headset below.", "");
        finish(g);
    } else {
        (void)no_device(g, AUDIO_HEADSET, now);
    }
}

static void step_chime(gvo *g, audio_stream s, uint64_t now)
{
    g->v.phase = GVO_PLAYING;
    g->v.done = (float)a32_load(&g->t.at) / (float)CHIME_FRAMES;
    if (a32_load(&g->t.finished)) {
        say(g, 0, "You should have heard two notes. If not, choose another device or turn the volume up.", "");
        finish(g);
    } else {
        (void)no_device(g, s, now);
    }
}

static void step_test(gvo *g, uint64_t now)
{
    float dt = g->last_us != 0 && now > g->last_us ? (float)(now - g->last_us) / 1e6f : 0.0f, m;
    if (g->next != GVO_TEST_NONE) {
        if (!idle(g))
            return;
        if (g->next == GVO_TEST_MIC)
            begin(g, JOB_TAKE, AUDIO_INPUT, now);
        else
            begin(g, JOB_CHIME, g->next == GVO_TEST_SPEAKER ? AUDIO_SPEAKER : AUDIO_HEADSET, now);
        g->next = GVO_TEST_NONE;
        return;
    }
    if (g->v.test == GVO_TEST_MIC)
        step_mic(g, now);
    else
        step_chime(g, g->v.test == GVO_TEST_SPEAKER ? AUDIO_SPEAKER : AUDIO_HEADSET, now);
    if (g->v.test == GVO_TEST_NONE)
        return;
    if (g->v.done > 1.0f)
        g->v.done = 1.0f;
    m = gvo_meter(a32_load_f(&g->t.peak));
    a32_store_f(&g->t.peak, 0.0f);
    g->v.level -= 1.2f * dt;
    if (g->v.level < m)
        g->v.level = m;
}

/* ---- the keys --------------------------------------------------------------------- */

/* Keys are looked at only while the page shows them. */
static void keys_need(gvo *g)
{
    int need = g->shown && (g->v.conf.nptt > 0 || g->v.learning);
    if (need && g->p == NULL) {
        ptt_config c;
        memset(&c, 0, sizeof c);
        c.source = g->cfg.keys;
        g->p = ptt_new(&c);
        if (g->p != NULL)
            (void)ptt_bind(g->p, g->v.conf.ptt, g->v.conf.nptt);
        name_keys(g);
    } else if (!need && g->p != NULL) {
        ptt_free(g->p);
        g->p = NULL;
        g->v.held = 0;
    }
}

void gvo_learn(gvo *g, int on)
{
    if (!on == !g->v.learning || !g->shown)
        return;
    if (on) {
        finish(g);
        g->next = GVO_TEST_NONE;
        g->v.note[0] = '\0';
        if (g->v.conf.nptt >= PTT_BINDINGS_MAX) {
            say(g, 1, "There is no room for another key. Remove one first.", "");
            return;
        }
    }
    g->v.learning = on != 0;
    keys_need(g);
    if (g->p != NULL)
        ptt_learn(g->p, on);
    else
        g->v.learning = 0;
}

static int step_keys(gvo *g, uint64_t now)
{
    ptt_state st;
    ptt_binding b;
    voice_conf *c = &g->v.conf;
    int was = g->v.held, r;
    size_t i;
    if (g->p == NULL)
        return 0;
    ptt_poll(g->p, now, &st);
    g->v.held = st.selected || st.radios != 0;
    if (!g->v.learning)
        return was != g->v.held;
    r = ptt_learned(g->p, &b);
    if (r == 0)
        return 0;
    g->v.learning = 0;
    if (r > 0) {
        for (i = 0; i < c->nptt; i++)
            if (c->ptt[i].kind == b.kind && c->ptt[i].code == b.code && strcmp(c->ptt[i].joy, b.joy) == 0)
                break;
        if (i < c->nptt) {
            say(g, 0, "You have that one already.", "");
        } else {
            c->ptt[c->nptt++] = b;
            g->save_us = now + SAVE_US;
            (void)ptt_bind(g->p, c->ptt, c->nptt);
            name_keys(g);
        }
    }
    keys_need(g);
    return 1;
}

int gvo_key(gvo *g, ptt_kind kind, unsigned code, int down)
{
    if (g->p == NULL)
        return 0;
    ptt_feed(g->p, kind, code, down);
    return g->v.learning && down;
}

void gvo_unfocus(gvo *g)
{
    if (g->p != NULL)
        ptt_feed_unfocus(g->p);
}

int gvo_wants_joys(const gvo *g)
{
    size_t i;
    if (g->p == NULL || g->cfg.keys != NULL) /* the system's source reads them itself */
        return 0;
    for (i = 0; i < g->v.conf.nptt; i++)
        if (g->v.conf.ptt[i].kind == PTT_JOY)
            return 1;
    return g->v.learning;
}

void gvo_joy(gvo *g, const char *guid, unsigned nth, const char *name, const unsigned char *buttons, size_t n)
{
    char id[PTT_ID_MAX];
    if (g->p == NULL)
        return;
    ptt_joy_id(guid, nth, id);
    ptt_feed_joy(g->p, id, name, buttons, n);
}

/* ---- the page ----------------------------------------------------------------------- */

static int step_devices(gvo *g, uint64_t now)
{
    audio_event ev;
    int here = 0, first, news;
    audio_devinfo *was;
    size_t nwas = g->nfound;
    while (audio_next_event(g->a, &ev))
        here |= ev.type == AUDIO_EV_LIST;
    first = here && !g->looked;
    if (now < g->look_us && !first)
        return 0;
    /* asks for another look, and gives the list of the last one */
    if ((was = malloc(sizeof g->found)) == NULL)
        return 0;
    memcpy(was, g->found, sizeof g->found);
    memset(g->found, 0, sizeof g->found);
    g->nfound = audio_list(g->a, g->found, AUDIO_LIST_MAX, 0);
    news = first || nwas != g->nfound || memcmp(was, g->found, sizeof g->found) != 0;
    free(was);
    g->looked |= here;
    g->look_us = now + (g->looked ? LOOK_US : FIRST_LOOK_US);
    if (news)
        choices(g);
    return news;
}

void gvo_show(gvo *g, int on, uint64_t now_us)
{
    if (!on == !g->shown)
        return;
    if (!on) {
        gvo_learn(g, 0);
        g->next = GVO_TEST_NONE;
        finish(g);
        g->v.note[0] = '\0';
    }
    g->shown = on != 0;
    keys_need(g);
    if (on && g->a == NULL) {
        audio_config c;
        memset(&c, 0, sizeof c);
        c.capture = on_capture;
        c.play = on_play;
        c.ud = &g->t;
        c.backend = g->cfg.backend;
        c.test_devices = g->cfg.test_devices != 0;
        c.manual = g->cfg.manual != 0;
        g->a = audio_new(&c);
        if (g->a == NULL)
            log_msg(LOG_WARN, "client: no memory for sound devices");
        apply(g);
    }
    g->look_us = now_us;
}

int gvo_step(gvo *g, uint64_t now_us)
{
    int news = 0;
    if (g->save_us != 0 && now_us >= g->save_us) {
        int was = g->v.unsaved;
        if (gvo_flush(g) != 0 && g->save_us != 0)
            g->save_us = now_us + SAVE_US;
        news |= was != g->v.unsaved;
    }
    if (g->a != NULL && g->cfg.manual)
        (void)audio_poll(g->a, now_us);
    if (g->shown && g->a != NULL) {
        news |= step_devices(g, now_us);
        if (g->v.test != GVO_TEST_NONE) {
            step_test(g, now_us);
            news = 1;
        }
    }
    if (g->kept && g->v.test == GVO_TEST_NONE && idle(g))
        forget(g);
    news |= step_keys(g, now_us);
    g->last_us = now_us;
    return news;
}

int gvo_keeps(const gvo *g) { return g->kept; }

int gvo_busy(const gvo *g) { return g->v.test != GVO_TEST_NONE || g->p != NULL; }

const gvo_view *gvo_look(const gvo *g) { return &g->v; }

gvo *gvo_new(const gvo_config *cfg)
{
    gvo *g = calloc(1, sizeof *g);
    if (g == NULL)
        return NULL;
    g->cfg = *cfg;
    if (cfg->dir != NULL && strlen(cfg->dir) < sizeof g->dir)
        copy(g->dir, sizeof g->dir, cfg->dir);
    g->cfg.dir = NULL;
    load(g);
    choices(g);
    name_keys(g);
    return g;
}

void gvo_free(gvo *g)
{
    int i;
    if (g == NULL)
        return;
    for (i = 0; i < SAVE_TRIES && g->save_us != 0; i++)
        (void)gvo_flush(g);
    ptt_free(g->p);
    audio_free(g->a); /* no callback after this */
    voice_encoder_free(g->t.enc);
    voice_decoder_free(g->t.dec);
    free(g);
}

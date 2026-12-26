/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The voice engine over a simulated network: talkers, a server that only
 * numbers and forwards, and one listener. Every device has its own clock and
 * block size. Time is virtual, everything comes from one seed. Tones, levels
 * and delays are checked, never single samples. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/atomic.h"
#include "core/thread.h"
#include "harness.h"
#include "voice/codec.h"
#include "voice/dsp.h"
#include "voice/engine.h"

void voice_engine_tests(void);

#define TAU 6.283185307179586
#define TALKERS 3
#define FLIGHTS 512
#define HEARD_S 80u
#define START 1000000.0

static uint32_t rnd(uint32_t *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return *s;
}

static double unit(uint32_t *s) { return (double)(rnd(s) >> 8) / 16777216.0; }

/* ---- sound ----------------------------------------------------------------- */

#define SPEECH_S 20u
static float *g_speech; /* gliding pitch, four syllables a second, pauses between them */

static void make_speech(void)
{
    size_t i, n = SPEECH_S * 48000u;
    g_speech = malloc(n * sizeof *g_speech);
    if (g_speech == NULL)
        return;
    for (i = 0; i < n; i++) {
        double t = (double)i / 48000.0, v = 0;
        double phase = TAU * (230.0 * t - 50.0 / (TAU * 0.7) * cos(TAU * 0.7 * t));
        double beat = fmod(t * 4.0, 1.0), env = beat < 0.7 ? sin(TAU / 2.0 * beat / 0.7) : 0.0;
        int k;
        if (env > 0)
            for (k = 1; k <= 9; k++)
                v += sin(phase * k + 0.7 * k * k) / k;
        g_speech[i] = (float)(0.12 * env * v);
    }
}

typedef struct {
    double hz;      /* 0: speech */
    double amp;
} source;

static float sample(const source *s, uint64_t i)
{
    if (s->hz <= 0)
        return (float)s->amp * g_speech[i % (SPEECH_S * 48000u)];
    return (float)(s->amp * sin(TAU * s->hz * (double)i / 48000.0));
}

/* ---- the network and the server ------------------------------------------------- */

typedef struct {
    double loss, dup;
    double delay, jitter;     /* us; jitter: up to this much more, seldom much */
    double stall_every, stall; /* us: now and then nothing comes for a while, then all at once */
    int drop_ends;
    int add_copies;           /* the server adds the frame before to each datagram */
} network;

typedef struct {
    double at;
    voice_rx p;
    int used;
} flight;

typedef struct {
    voice_engine *e;
    source src;
    double next, rate;        /* next callback; samples per us of true time */
    size_t block;
    uint64_t made;
    uint32_t tx;
    int open;
    uint8_t nheard;
    voice_heard heard[2];     /* where the listener hears it */
    voice_tx before;          /* the server's last frame, for copies */
    int have_before;
} talker;

typedef struct {
    network net;
    uint32_t rng, next_tx;
    double now;
    talker t[TALKERS];
    unsigned talkers;
    voice_engine *l;          /* the listener */
    double l_next, l_rate;
    size_t l_block;
    float *headset, *speaker;
    size_t heard;
    flight f[FLIGHTS];
    voice_event ev[64];
    unsigned nev;
    uint32_t sent, ends_sent;
    struct radio_log *log;    /* voice_engine_radios instead of voice_engine_play */
} sim;

/* What voice_engine_radios gave, without the sound: radio 0's is in headset,
 * radio 1's in speaker. */
typedef struct {
    uint32_t block;
    uint8_t radio, first, last, n;
    float peak, edge;         /* of all, of the last 10 samples */
    voice_talker t[VOICE_HEARD_MAX];
} radio_block;

struct radio_log {
    radio_block b[4096];
    unsigned n;
    uint32_t block;
    float x[2][VOICE_FRAME];
};

static void log_radio(void *ud, const voice_radio_out *r)
{
    struct radio_log *l = ud;
    radio_block *b = &l->b[l->n < 4095 ? l->n++ : 4095];
    b->block = l->block;
    b->radio = r->radio;
    b->first = r->first;
    b->last = r->last;
    b->n = r->nstreams;
    b->peak = voice_peak(r->pcm, VOICE_FRAME);
    b->edge = voice_peak(r->pcm + VOICE_FRAME - 10, 10);
    memcpy(b->t, r->stream, sizeof b->t);
    if (r->radio < 2)
        memcpy(l->x[r->radio], r->pcm, sizeof l->x[0]);
}

static void put_flight(sim *s, const voice_rx *p, double at)
{
    size_t i;
    for (i = 0; i < FLIGHTS; i++) {
        if (!s->f[i].used) {
            s->f[i].used = 1;
            s->f[i].at = at;
            s->f[i].p = *p;
            return;
        }
    }
    T_ASSERT(0);
}

static void send_on(sim *s, const voice_rx *p)
{
    double at = s->now + s->net.delay, u = unit(&s->rng);
    if ((p->flags & VOICE_F_END) != 0) {
        s->ends_sent++;
        if (s->net.drop_ends)
            return;
    }
    s->sent++;
    if (unit(&s->rng) < s->net.loss)
        return;
    at += s->net.jitter * u * u * u;
    if (s->net.stall_every > 0) {
        double in = fmod(s->now, s->net.stall_every);
        if (in < s->net.stall)
            at += s->net.stall - in;
    }
    put_flight(s, p, at);
    if (unit(&s->rng) < s->net.dup)
        put_flight(s, p, at + 5000.0 * unit(&s->rng));
}

/* A client's datagram at the server: a number for the transmission, who hears it, and on. */
static void forward(sim *s, talker *t, const voice_tx *u)
{
    voice_rx p;
    memset(&p, 0, sizeof p);
    T_ASSERT(u->radios != 0);
    if ((u->flags & VOICE_F_END) == 0 && !t->open) {
        t->open = 1;
        t->tx = s->next_tx++;
        t->have_before = 0;
    }
    if ((u->flags & VOICE_F_END) != 0)
        t->open = 0;
    p.tx = t->tx;
    p.seq = u->seq;
    p.flags = u->flags;
    p.nframes = u->nframes;
    p.nheard = t->nheard;
    memcpy(p.heard, t->heard, sizeof t->heard);
    memcpy(p.len, u->len, sizeof p.len);
    memcpy(p.opus, u->opus, sizeof p.opus);
    if (s->net.add_copies && u->nframes == 1) {
        if (t->have_before && (uint16_t)(t->before.seq + 1u) == u->seq) {
            p.seq = t->before.seq;
            p.nframes = 2;
            p.len[1] = u->len[0];
            memcpy(p.opus[1], u->opus[0], u->len[0]);
            p.len[0] = t->before.len[0];
            memcpy(p.opus[0], t->before.opus[0], t->before.len[0]);
        }
        t->before = *u;
        t->have_before = 1;
    }
    send_on(s, &p);
}

static void drain(sim *s, talker *t)
{
    voice_tx u;
    while (voice_engine_packet_out(t->e, &u, (uint64_t)s->now))
        forward(s, t, &u);
}

/* ---- the whole ---------------------------------------------------------------------- */

static voice_radio radio_on(uint32_t khz, voice_fx_mode fx)
{
    voice_radio r;
    memset(&r, 0, sizeof r);
    r.freq_khz = khz;
    r.rx = r.tx = 1;
    r.fx = (uint8_t)fx;
    r.volume = 1.0f;
    return r;
}

static void sim_init(sim *s, uint32_t seed, unsigned talkers, const voice_config *listener)
{
    voice_radio r = radio_on(118600, VOICE_FX_OFF);
    voice_settings set;
    unsigned i;
    memset(s, 0, sizeof *s);
    s->rng = seed * 2654435761u + 1u;
    s->next_tx = 1;
    s->now = START;
    s->net.delay = 10000;
    voice_settings_defaults(&set);
    set.agc = 0;
    s->talkers = talkers;
    for (i = 0; i < talkers; i++) {
        talker *t = &s->t[i];
        t->e = voice_engine_new(NULL);
        voice_engine_set(t->e, &set);
        voice_engine_set_radio(t->e, 0, &r);
        t->src.amp = 1.0;
        t->next = START + 1000.0 * (i + 1);
        t->rate = 0.048;
        t->block = 480;
        t->nheard = 1;
        t->heard[0].quality = 255;
    }
    s->l = voice_engine_new(listener);
    voice_engine_set_radio(s->l, 0, &r);
    s->l_next = START + 4300.0;
    s->l_rate = 0.048;
    s->l_block = 480;
    s->headset = calloc(HEARD_S * 48000u, sizeof(float));
    s->speaker = calloc(HEARD_S * 48000u, sizeof(float));
    T_ASSERT(s->l != NULL && s->headset != NULL && s->speaker != NULL);
}

static void sim_free(sim *s)
{
    unsigned i;
    for (i = 0; i < s->talkers; i++)
        voice_engine_free(s->t[i].e);
    voice_engine_free(s->l);
    free(s->headset);
    free(s->speaker);
}

static void events(sim *s)
{
    voice_event ev;
    while (voice_engine_event(s->l, &ev))
        if (s->nev < 64)
            s->ev[s->nev++] = ev;
}

static void run(sim *s, double seconds)
{
    double until = s->now + seconds * 1e6;
    static float x[4096], y[4096];
    for (;;) {
        double at = s->l_next;
        int what = -1, who = -1;
        unsigned i;
        for (i = 0; i < s->talkers; i++) {
            uint64_t due = voice_engine_due(s->t[i].e);
            if (s->t[i].next < at) {
                at = s->t[i].next;
                what = 1;
                who = (int)i;
            }
            if (due != VOICE_NEVER && (double)due < at) {
                at = (double)due;
                what = 2;
                who = (int)i;
            }
        }
        for (i = 0; i < FLIGHTS; i++) {
            if (s->f[i].used && s->f[i].at < at) {
                at = s->f[i].at;
                what = 3;
                who = (int)i;
            }
        }
        if (at > until)
            break;
        if (at > s->now)
            s->now = at;
        if (what < 0) {
            size_t n = s->l_block;
            if (s->log != NULL) {
                n = VOICE_FRAME;
                memset(s->log->x, 0, sizeof s->log->x);
                s->log->block++;
                (void)voice_engine_radios(s->l, log_radio, s->log, (uint64_t)s->now);
                memcpy(x, s->log->x[0], sizeof s->log->x[0]);
                memcpy(y, s->log->x[1], sizeof s->log->x[1]);
            } else {
                voice_engine_play(s->l, x, y, n, (uint64_t)s->now);
            }
            if (s->heard + n <= HEARD_S * 48000u) {
                memcpy(s->headset + s->heard, x, n * sizeof *x);
                memcpy(s->speaker + s->heard, y, n * sizeof *y);
                s->heard += n;
            }
            s->l_next += (double)n / s->l_rate;
            events(s);
        } else if (what == 1) {
            talker *t = &s->t[who];
            size_t k;
            for (k = 0; k < t->block; k++)
                x[k] = sample(&t->src, t->made + k);
            t->made += t->block;
            if (voice_engine_capture(t->e, x, t->block, (uint64_t)s->now) > 0)
                drain(s, t);
            t->next += (double)t->block / t->rate;
        } else if (what == 2) {
            s->now = ceil(s->now);
            drain(s, &s->t[who]);
        } else {
            s->f[who].used = 0;
            (void)voice_engine_packet_in(s->l, &s->f[who].p, (uint64_t)s->now);
        }
    }
    s->now = until;
}

/* ---- looking at what was heard ---------------------------------------------------------- */

/* When sample i of the talker was taken, and the listener's sample of a time.
 * Blocks are given over when their last sample was taken. */
static double taken_at(const talker *t, uint64_t i)
{
    return t->next - ((double)t->made - (double)i) / t->rate - (double)t->block / t->rate + 0.0;
}

static double heard_index(const sim *s, double at)
{
    double first = s->l_next - (double)s->heard / s->l_rate; /* the first sample ever */
    return at > first ? (at - first) * s->l_rate : 0;
}

static uint64_t index_of(const talker *t, double at)
{
    double i = (double)t->made - (t->next - (double)t->block / t->rate - at) * t->rate;
    return i > 0 ? (uint64_t)i : 0;
}

/* From microphone to headset, ms, of the 100 ms spoken from `at` on; how
 * well it fits: *fit. */
static double delay_of(const sim *s, const talker *t, double at, double *fit)
{
    uint64_t from = index_of(t, at);
    double h = heard_index(s, taken_at(t, from)), best = 0, at_best = -1;
    size_t n = 4800, lag, start, i;
    *fit = 0;
    start = (size_t)h;
    for (lag = 0; lag < 24000 && start + lag + n < s->heard; lag += 4) {
        const float *y = s->headset + start + lag;
        double xy = 0, xx = 1e-9, yy = 1e-9;
        for (i = 0; i < n; i += 3) {
            double x = sample(&t->src, from + i);
            xy += x * (double)y[i];
            xx += x * x;
            yy += (double)y[i] * (double)y[i];
        }
        xy /= sqrt(xx * yy);
        if (xy > best) {
            best = xy;
            at_best = (double)lag;
        }
    }
    *fit = best;
    return at_best / 48.0;
}

/* The same for whichever of the next four syllables fits best (they come
 * every 250 ms); < 0: none does. */
static double delay_at(const sim *s, const talker *t, double at)
{
    double best = 0.7, d = -1;
    uint64_t k = index_of(t, at) % 12000u;
    int i;
    for (i = 1; i <= 4; i++) {
        double fit, v = delay_of(s, t, at + (12000.0 * i - (double)k + 1700.0) / t->rate, &fit);
        if (fit > best) {
            best = fit;
            d = v;
        }
    }
    return d;
}

/* The longest time without sound within a tone, ms. */
static double longest_gap(const float *x, size_t n, float level)
{
    size_t i, run_ = 0, most = 0;
    for (i = 0; i + 240 <= n; i += 240) {
        float p = 0;
        size_t k;
        for (k = 0; k < 240; k++)
            p = fabsf(x[i + k]) > p ? fabsf(x[i + k]) : p;
        run_ = p < level ? run_ + 1 : 0;
        most = run_ > most ? run_ : most;
    }
    return (double)most * 5.0;
}

static double amp_of(const float *x, size_t n, double hz)
{
    double re = 0, im = 0;
    size_t i;
    for (i = 0; i < n; i++) {
        re += (double)x[i] * cos(TAU * hz * (double)i / 48000.0);
        im += (double)x[i] * sin(TAU * hz * (double)i / 48000.0);
    }
    return 2.0 * sqrt(re * re + im * im) / (double)n;
}

static double amp_at(const sim *s, const float *x, double at, double hz)
{
    double h = heard_index(s, at);
    return (size_t)h + 9600 > s->heard ? -1 : amp_of(x + (size_t)h, 9600, hz);
}

static float peak_at(const sim *s, const float *x, double from, double to)
{
    size_t a = (size_t)heard_index(s, from), b = (size_t)heard_index(s, to), i;
    float p = 0;
    for (i = a; i < b && i < s->heard; i++)
        p = fabsf(x[i]) > p ? fabsf(x[i]) : p;
    return p;
}

static unsigned count_events(const sim *s, voice_event_type type)
{
    unsigned i, n = 0;
    for (i = 0; i < s->nev; i++)
        n += s->ev[i].type == type;
    return n;
}

static sim g;

/* ---- tests ------------------------------------------------------------------------------- */

static void test_clean(void)
{
    voice_status st, me;
    double d1, d2, end;
    unsigned k;
    voice_event ev;
    T_CASE("voice engine: clean network");
    sim_init(&g, 1, 1, NULL);
    run(&g, 1.0);
    T_ASSERT(g.sent == 0 && peak_at(&g, g.headset, START + 1e5, g.now - 1e5) == 0.0f);
    voice_engine_ptt(g.t[0].e, VOICE_PTT_ALL);
    run(&g, 4.0);
    voice_engine_status(g.l, &st);
    voice_engine_status(g.t[0].e, &me);
    T_ASSERT(st.rx == 1 && st.streams == 1 && me.tx == 1 && me.keyed == 1);
    T_ASSERT(me.mic_level > 0.05f && st.headset_level > 0.05f && st.speaker_level == 0.0f);
    voice_engine_ptt(g.t[0].e, 0);
    end = g.now;
    run(&g, 1.0);
    voice_engine_status(g.l, &st);
    T_ASSERT(st.rx == 0 && st.streams == 0);
    T_ASSERT(st.lost == 0 && st.late == 0 && st.concealed_ms == 0 && st.malformed == 0 && st.dropped_in == 0);
    d1 = delay_at(&g, &g.t[0], START + 1.3e6);
    for (k = 0; k < 6; k++) { /* later ones start with what the path has shown */
        voice_engine_ptt(g.t[0].e, 1);
        run(&g, 1.5);
        voice_engine_ptt(g.t[0].e, 0);
        run(&g, 0.5);
    }
    d2 = delay_at(&g, &g.t[0], g.now - 1.6e6);
    printf("  voice: microphone to headset, 10 ms of network included: %.1f ms at first, %.1f ms later\n", d1, d2);
    T_ASSERT(d1 > 50 && d1 < 80);
    T_ASSERT(d2 > 40 && d2 < 70);
    voice_engine_status(g.l, &st);
    T_ASSERT(st.lost == 0 && st.late == 0 && st.concealed_ms == 0);
    T_ASSERT(count_events(&g, VOICE_EV_RX_BEGIN) == 7 && count_events(&g, VOICE_EV_RX_END) == 7);
    T_ASSERT(g.ev[0].type == VOICE_EV_RX_BEGIN && g.ev[0].tx == 1 && g.ev[0].radio == 0 &&
             g.ev[0].quality == 255 && g.ev[0].freq_khz == 118600);
    T_ASSERT((double)g.ev[1].at > end + 40e3 && (double)g.ev[1].at < end + 150e3);
    T_EQ_INT(g.ends_sent, 7 * 3);
    for (k = 0; voice_engine_event(g.t[0].e, &ev); k++)
        T_ASSERT(ev.type == (k % 2 == 0 ? VOICE_EV_TX_BEGIN : VOICE_EV_TX_END) && ev.radios == 1);
    T_EQ_INT(k, 14);
    sim_free(&g);
}

/* The first syllable begins 60 ms before the key is down. */
static void test_past(void)
{
    uint64_t i;
    double at, d;
    voice_config cfg;
    unsigned with;
    for (with = 0; with < 2; with++) {
        size_t h;
        T_CASE("voice engine: speech from before the key");
        sim_init(&g, 2, 1, NULL);
        voice_engine_free(g.t[0].e);
        voice_config_defaults(&cfg);
        cfg.past_ms = with ? 60 : 0;
        g.t[0].e = voice_engine_new(&cfg);
        {
            voice_radio r = radio_on(118600, VOICE_FX_OFF);
            voice_engine_set_radio(g.t[0].e, 0, &r);
        }
        run(&g, 1.0);
        i = index_of(&g.t[0], g.now);
        i += 12000u - i % 12000u;          /* the next syllable */
        at = taken_at(&g.t[0], i);
        run(&g, (at + 60e3 - g.now) / 1e6);
        voice_engine_ptt(g.t[0].e, 1);
        run(&g, 1.0);
        h = (size_t)heard_index(&g, at);
        while (h < g.heard && fabsf(g.headset[h]) < 0.004f)
            h++;
        d = (double)(h - (size_t)heard_index(&g, at)) / 48.0;
        /* with it: its start is heard as soon as the network allows */
        if (with)
            T_ASSERT(d > 60 && d < 110);
        else
            T_ASSERT(d > 110);
        sim_free(&g);
    }
}

/* A tone over a bad network: how long is it ever gone? */
static void loss_run(double loss, int copies, uint32_t seed)
{
    voice_status st;
    double gap, level;
    size_t from;
    sim_init(&g, seed, 1, NULL);
    g.t[0].src.hz = 700;
    g.t[0].src.amp = 0.2;
    g.net.loss = loss;
    g.net.jitter = 15000;
    g.net.dup = 0.01;
    voice_engine_set_copies(g.t[0].e, copies);
    run(&g, 0.2);
    voice_engine_ptt(g.t[0].e, 1);
    run(&g, 30.2);
    voice_engine_status(g.l, &st);
    from = (size_t)heard_index(&g, START + 0.5e6);
    gap = longest_gap(g.headset + from, g.heard - from, 0.02f);
    level = amp_at(&g, g.headset, g.now - 3e6, 700);
    printf("  voice: %2.0f %% loss%s: lost %u, from copies %u, late %u, concealed %u ms of 30 s, longest gap %.0f ms, delay %u ms\n",
           loss * 100, copies ? ", copies" : "        ", st.lost, st.copies_in, st.late, st.concealed_ms, gap,
           st.delay_ms);
    T_ASSERT(st.duplicate > 0 && st.malformed == 0 && st.dropped_in == 0);
    T_ASSERT((double)st.lost < 1500.0 * (copies ? loss * loss * 3 + 0.004 : loss * 1.5 + 0.002));
    T_ASSERT(gap <= (copies ? 40.0 : 60.0));
    T_ASSERT(level > 0.1 && level < 0.25);
    T_ASSERT(st.delay_ms <= 100);
    voice_engine_ptt(g.t[0].e, 0);
    run(&g, 1.0);
    voice_engine_status(g.l, &st);
    T_ASSERT(st.streams == 0 && st.rx == 0);
    sim_free(&g);
}

static void test_loss(void)
{
    static const double loss[3] = {0.01, 0.05, 0.10};
    int i;
    for (i = 0; i < 3; i++) {
        T_CASE("voice engine: loss");
        loss_run(loss[i], 0, 10u + (uint32_t)i);
        T_CASE("voice engine: loss, with copies");
        loss_run(loss[i], 1, 20u + (uint32_t)i);
    }
}

/* The server adds the copies for one listener; the talker sends none. */
static void test_server_copies(void)
{
    voice_status st;
    T_CASE("voice engine: copies added on the way");
    sim_init(&g, 31, 1, NULL);
    g.net.loss = 0.05;
    g.net.add_copies = 1;
    voice_engine_ptt(g.t[0].e, 1);
    run(&g, 20.0);
    voice_engine_status(g.l, &st);
    T_ASSERT(st.copies_in >= 30 && st.lost <= 8);
    sim_free(&g);
}

static void test_jitter_heavy(void)
{
    voice_status st;
    double d;
    unsigned k;
    T_CASE("voice engine: jitter to 80 ms, reordering, stalls of 150 ms");
    sim_init(&g, 41, 1, NULL);
    g.net.jitter = 80000;
    g.net.dup = 0.02;
    g.net.stall_every = 7e6;
    g.net.stall = 150e3;
    for (k = 0; k < 6; k++) {
        voice_engine_ptt(g.t[0].e, 1);
        run(&g, 5.0);
        voice_engine_ptt(g.t[0].e, 0);
        run(&g, 1.0);
    }
    voice_engine_status(g.l, &st);
    d = delay_at(&g, &g.t[0], g.now - 2.2e6);
    printf("  voice: jitter to 80 ms and stalls: lost %u, late %u, concealed %u ms of 30 s, microphone to headset %.0f ms\n",
           st.lost, st.late, st.concealed_ms, d);
    T_ASSERT(st.concealed_ms < 1500 && st.late < 60);
    T_ASSERT(d > 60 && d < 220);
    T_EQ_INT(count_events(&g, VOICE_EV_RX_BEGIN), count_events(&g, VOICE_EV_RX_END));
    sim_free(&g);
}

/* One talks for a minute with a sound card far off; the delay stays. */
static void drift_run(double ppm)
{
    voice_status st;
    double d1, d2;
    sim_init(&g, 51, 1, NULL);
    g.t[0].rate = 0.048 * (1.0 + ppm * 1e-6);
    g.l_rate = 0.048 * (1.0 - ppm * 1e-6);
    voice_engine_ptt(g.t[0].e, 1);
    run(&g, 60.0);
    voice_engine_status(g.l, &st);
    d1 = delay_at(&g, &g.t[0], START + 2e6);
    d2 = delay_at(&g, &g.t[0], g.now - 1.3e6);
    printf("  voice: clocks %+.0f ppm apart: %.0f ms after 2 s, %.0f ms after 59 s, concealed %u ms\n", 2 * ppm, d1,
           d2, st.concealed_ms);
    T_ASSERT(d1 > 40 && d2 > 35 && fabs(d1 - d2) < 30);
    T_ASSERT(st.lost == 0 && st.concealed_ms == 0);
    sim_free(&g);
}

static void test_drift(void)
{
    T_CASE("voice engine: the talker's clock is fast");
    drift_run(500);
    T_CASE("voice engine: the talker's clock is slow");
    drift_run(-500);
}

static void test_three(void)
{
    static const double hz[3] = {400, 1000, 1700};
    voice_status st;
    unsigned i;
    double at;
    voice_radio r = radio_on(121500, VOICE_FX_OFF);
    T_CASE("voice engine: three stations at once, two radios, two outputs");
    sim_init(&g, 61, 3, NULL);
    r.speaker = 1;
    voice_engine_set_radio(g.l, 7, &r);
    for (i = 0; i < 3; i++) {
        g.t[i].src.hz = hz[i];
        g.t[i].src.amp = 0.2;
    }
    g.t[2].heard[0].radio = 7;           /* on the speaker */
    g.t[1].nheard = 2;                   /* on both */
    g.t[1].heard[1].radio = 7;
    g.t[1].heard[1].quality = 200;
    for (i = 0; i < 3; i++) {
        voice_engine_ptt(g.t[i].e, 1);
        run(&g, 0.3);
    }
    run(&g, 1.0);
    at = g.now - 5e5;
    voice_engine_status(g.l, &st);
    T_ASSERT(st.streams == 3 && st.rx == (1u | 1u << 7) && st.concealed_ms == 0);
    T_ASSERT(fabs(amp_at(&g, g.headset, at, 400) - 0.2) < 0.05 && fabs(amp_at(&g, g.headset, at, 1000) - 0.2) < 0.05);
    T_ASSERT(amp_at(&g, g.headset, at, 1700) < 0.01 && amp_at(&g, g.speaker, at, 400) < 0.01);
    T_ASSERT(fabs(amp_at(&g, g.speaker, at, 1700) - 0.2) < 0.05 && fabs(amp_at(&g, g.speaker, at, 1000) - 0.2) < 0.05);
    T_EQ_INT(count_events(&g, VOICE_EV_RX_BEGIN), 4);
    for (i = 0; i < 3; i++)
        voice_engine_ptt(g.t[i].e, 0);
    run(&g, 1.0);
    T_EQ_INT(count_events(&g, VOICE_EV_RX_END), 4);
    T_ASSERT(peak_at(&g, g.headset, g.now - 5e5, g.now - 1e5) == 0.0f);
    sim_free(&g);
}

static void test_retune(void)
{
    voice_radio r = radio_on(125000, VOICE_FX_OFF);
    double at;
    T_CASE("voice engine: retuned while receiving");
    sim_init(&g, 71, 2, NULL);
    voice_engine_set_rtt(g.l, 40000);
    g.t[0].src.hz = 700;
    g.t[1].src.hz = 1300;
    g.t[0].src.amp = g.t[1].src.amp = 0.2;
    voice_engine_ptt(g.t[0].e, 1);
    run(&g, 1.0);
    at = g.now;
    voice_engine_set_radio(g.l, 0, &r);
    voice_engine_ptt(g.t[1].e, 1);       /* somebody is on the new frequency */
    run(&g, 0.030);
    g.t[0].nheard = 0;                   /* the server knows by now */
    g.t[0].heard[0].radio = 31;
    g.t[0].nheard = 1;
    run(&g, 1.0);
    T_ASSERT(peak_at(&g, g.headset, at - 1e5, at) > 0.15f);
    T_ASSERT(peak_at(&g, g.headset, at + 21e3, at + 45e3) < 0.001f); /* silent at once */
    T_ASSERT(amp_at(&g, g.headset, at + 5e5, 700) < 0.005 && amp_at(&g, g.headset, at + 5e5, 1300) > 0.15);
    T_ASSERT(g.nev >= 3 && g.ev[1].type == VOICE_EV_RX_END && g.ev[1].tx == 1 && (double)g.ev[1].at < at + 15e3);
    T_ASSERT(g.ev[2].type == VOICE_EV_RX_BEGIN && g.ev[2].tx == 2 && g.ev[2].freq_khz == 125000);
    T_ASSERT(count_events(&g, VOICE_EV_RX_BEGIN) == 2);
    sim_free(&g);
}

static void test_middle(void)
{
    voice_radio r = radio_on(118600, VOICE_FX_OFF);
    double at;
    T_CASE("voice engine: switched on in the middle: fades in, right after 60 ms");
    sim_init(&g, 81, 1, NULL);
    g.t[0].src.hz = 700;
    g.t[0].src.amp = 0.2;
    r.rx = 0;
    voice_engine_set_radio(g.l, 0, &r);
    g.t[0].heard[0].radio = 5;           /* the server does not send it here yet */
    voice_engine_ptt(g.t[0].e, 1);
    run(&g, 0.5);
    T_ASSERT(count_events(&g, VOICE_EV_RX_BEGIN) == 0);
    T_ASSERT(peak_at(&g, g.headset, START, g.now) == 0.0f);
    sim_free(&g);

    sim_init(&g, 82, 1, NULL);
    g.t[0].src.hz = 700;
    g.t[0].src.amp = 0.2;
    voice_engine_set_radio(g.l, 0, &r);
    voice_engine_ptt(g.t[0].e, 1);
    g.net.loss = 1.0;
    run(&g, 1.0);
    g.net.loss = 0.0;
    r.rx = 1;
    voice_engine_set_radio(g.l, 0, &r);
    at = g.now;
    run(&g, 1.0);
    {
        size_t h = (size_t)heard_index(&g, at), k;
        while (h < g.heard && fabsf(g.headset[h]) < 0.002f)
            h++;
        for (k = 0; k < 960; k++)
            T_ASSERT(fabsf(g.headset[h + k]) < 0.12f);
        T_ASSERT(fabs(amp_of(g.headset + h + 3840, 4800, 700) - 0.2) < 0.05);
    }
    sim_free(&g);
}

static void test_end_lost(void)
{
    voice_status st;
    double at;
    T_CASE("voice engine: all three ENDs lost");
    sim_init(&g, 91, 1, NULL);
    g.net.drop_ends = 1;
    voice_engine_ptt(g.t[0].e, 1);
    run(&g, 1.0);
    voice_engine_ptt(g.t[0].e, 0);
    at = g.now;
    run(&g, 1.0);
    voice_engine_status(g.l, &st);
    T_ASSERT(st.streams == 0 && st.rx == 0 && count_events(&g, VOICE_EV_RX_END) == 1);
    T_ASSERT((double)g.ev[1].at > at + 200e3 && (double)g.ev[1].at < at + 420e3);
    T_ASSERT(peak_at(&g, g.headset, at + 300e3, at + 900e3) < 1e-4f);
    g.net.drop_ends = 0;
    voice_engine_ptt(g.t[0].e, 1);
    run(&g, 0.5);
    voice_engine_status(g.l, &st);
    T_ASSERT(st.streams == 1 && st.rx == 1);
    sim_free(&g);
}

/* Settings on the way, half duplex, sidetone, limit, permission, radios. */
static void test_controls(void)
{
    voice_settings set;
    voice_status st;
    voice_radio r = radio_on(118600, VOICE_FX_OFF);
    double at;
    unsigned i, limit = 0;
    voice_event ev;
    voice_config cfg;
    T_CASE("voice engine: half duplex");
    sim_init(&g, 101, 1, NULL);
    g.t[0].src.hz = 700;
    g.t[0].src.amp = 0.2;
    voice_engine_ptt(g.t[0].e, 1);
    run(&g, 0.5);
    voice_engine_ptt(g.l, 1);
    run(&g, 0.5);
    T_ASSERT(peak_at(&g, g.headset, g.now - 4e5, g.now - 1e4) == 0.0f);
    voice_settings_defaults(&set);
    set.half_duplex = 0;
    voice_engine_set(g.l, &set);
    run(&g, 0.5);
    T_ASSERT(peak_at(&g, g.headset, g.now - 4e5, g.now - 1e4) > 0.15f);
    voice_engine_ptt(g.l, 0);
    T_CASE("voice engine: volume, mute, and the switch");
    r.volume = 0.5f;
    voice_engine_set_radio(g.l, 0, &r);
    run(&g, 0.5);
    T_ASSERT(fabs(amp_at(&g, g.headset, g.now - 3e5, 700) - 0.1) < 0.03);
    r.mute = 1;
    voice_engine_set_radio(g.l, 0, &r);
    run(&g, 0.5);
    voice_engine_status(g.l, &st);
    T_ASSERT(st.rx == 1 && peak_at(&g, g.headset, g.now - 3e5, g.now - 1e4) == 0.0f);
    r.rx = r.mute = 0;
    voice_engine_set_radio(g.l, 0, &r);
    run(&g, 0.1);
    voice_engine_status(g.l, &st);
    T_ASSERT(st.rx == 0);
    sim_free(&g);

    T_CASE("voice engine: sidetone");
    sim_init(&g, 102, 1, NULL);
    {
        static float x[480], hs[480], none[480];
        uint32_t k;
        uint64_t n = 5000000;
        float peak = 0;
        memset(none, 0, sizeof none);
        set.sidetone = 0.5f;
        set.agc = 0;
        for (k = 0; k < 300; k++) {
            source s = {500, 0.4};
            for (i = 0; i < 480; i++)
                x[i] = sample(&s, (uint64_t)k * 480u + i);
            if (k == 100) {
                T_ASSERT(peak == 0.0f); /* off */
                voice_engine_set(g.l, &set);
            }
            if (k == 200) {
                T_ASSERT(peak == 0.0f); /* not transmitting */
                voice_engine_ptt(g.l, 1);
            }
            (void)voice_engine_capture(g.l, x, 480, n);
            voice_engine_play(g.l, hs, NULL, 480, n + 100);
            for (i = 0; i < 480; i++)
                peak = fabsf(hs[i]) > peak ? fabsf(hs[i]) : peak;
            n += 10000;
        }
        T_ASSERT(fabsf(peak - 0.2f) < 0.02f);
    }
    sim_free(&g);

    T_CASE("voice engine: time limit, permission, changing radios");
    sim_init(&g, 103, 1, NULL);
    voice_engine_free(g.t[0].e);
    voice_config_defaults(&cfg);
    cfg.limit_s = 2;
    g.t[0].e = voice_engine_new(&cfg);
    r = radio_on(118600, VOICE_FX_OFF);
    voice_engine_set_radio(g.t[0].e, 0, &r);
    voice_engine_set_radio(g.t[0].e, 4, &r);
    r.tx = 0;
    voice_engine_set_radio(g.t[0].e, 5, &r);
    voice_engine_ptt(g.t[0].e, 1u << 5);  /* may not transmit */
    run(&g, 0.5);
    T_EQ_INT(g.sent, 0);
    voice_engine_ptt(g.t[0].e, VOICE_PTT_ALL);
    run(&g, 0.5);
    voice_engine_status(g.t[0].e, &st);
    T_EQ_INT(st.tx, 1u | 1u << 4);
    voice_engine_ptt(g.t[0].e, 1);
    run(&g, 0.5);
    voice_engine_status(g.t[0].e, &st);
    T_EQ_INT(st.tx, 1);
    run(&g, 2.0);
    voice_engine_status(g.t[0].e, &st);
    T_EQ_INT(st.tx, 0);
    for (i = 0; voice_engine_event(g.t[0].e, &ev); i++)
        limit += ev.type == VOICE_EV_TX_END && ev.quality == 1;
    T_ASSERT(limit == 1 && i == 3);
    voice_engine_ptt(g.t[0].e, 0);
    run(&g, 0.1);
    voice_engine_ptt(g.t[0].e, 1);
    run(&g, 0.5);
    voice_engine_status(g.t[0].e, &st);
    T_EQ_INT(st.tx, 1);
    voice_engine_allow(g.t[0].e, 0);
    at = g.now;
    run(&g, 0.5);
    voice_engine_status(g.t[0].e, &st);
    T_ASSERT(st.tx == 0 && st.keyed == 0 && peak_at(&g, g.headset, at + 2e5, at + 4e5) < 0.001f);
    sim_free(&g);
}

/* The microphone dies while the key is down: the network ends it. */
static void test_silent_device(void)
{
    voice_tx u;
    static float x[960];
    voice_engine *e = voice_engine_new(NULL);
    voice_radio r = radio_on(118600, VOICE_FX_OFF);
    uint64_t t = 7000000;
    unsigned i, audio = 0;
    uint16_t seq = 0;
    T_CASE("voice engine: the microphone falls silent");
    voice_engine_set_radio(e, 0, &r);
    voice_engine_set_gen(e, 9);
    voice_engine_ptt(e, 1);
    for (i = 0; i < 10; i++, t += 20000) {
        T_EQ_INT(voice_engine_capture(e, x, 960, t), 1);
        while (voice_engine_packet_out(e, &u, t)) {
            T_ASSERT(u.gen == 9 && u.radios == 1 && u.nframes == 1);
            seq = u.seq;
            audio++;
        }
    }
    T_EQ_INT(audio, 10);
    T_EQ_INT(voice_engine_due(e), t - 20000 + 200000);
    voice_engine_set_gen(e, 10);
    for (i = 0; i < 3; i++) {
        t = voice_engine_due(e);
        T_ASSERT(!voice_engine_packet_out(e, &u, t - 1));
        T_ASSERT(voice_engine_packet_out(e, &u, t));
        T_ASSERT(u.flags == VOICE_F_END && u.nframes == 0 && u.seq == (uint16_t)(seq + 1u) && u.gen == 10 &&
                 u.radios == 1);
    }
    T_ASSERT(voice_engine_due(e) == VOICE_NEVER);
    /* it comes back, the key still down: numbers go on after the END's */
    T_EQ_INT(voice_engine_capture(e, x, 960, t), 1);
    T_ASSERT(voice_engine_packet_out(e, &u, t) && u.seq == (uint16_t)(seq + 2u));
    T_CASE("voice engine: copies are of the same transmission, radios and table");
    voice_engine_set_copies(e, 1);
    (void)voice_engine_capture(e, x, 960, t += 20000);
    T_ASSERT(voice_engine_packet_out(e, &u, t) && u.nframes == 2 && u.seq == (uint16_t)(seq + 2u));
    voice_engine_set_gen(e, 11);
    (void)voice_engine_capture(e, x, 960, t += 20000);
    T_ASSERT(voice_engine_packet_out(e, &u, t) && u.nframes == 1 && u.seq == (uint16_t)(seq + 4u));
    T_CASE("voice engine: what waited too long is not sent");
    (void)voice_engine_capture(e, x, 960, t += 20000);
    T_ASSERT(voice_engine_packet_out(e, &u, t + 210000) && u.flags == VOICE_F_END); /* only that it is over */
    voice_engine_free(e);
}

/* The microphone was closed: what it heard before begins no transmission. */
static void test_gap(void)
{
    unsigned with, i, k;
    for (with = 0; with < 2; with++) {
        voice_engine *e = voice_engine_new(NULL);
        voice_radio r = radio_on(118600, VOICE_FX_OFF);
        voice_status st;
        uint64_t t = 7000000;
        float x[960], quiet[960];
        T_CASE("voice engine: the microphone was closed, and nothing from before is sent");
        memset(quiet, 0, sizeof quiet);
        voice_engine_set_radio(e, 0, &r);
        for (i = 0; i < 50; i++, t += 20000) {
            for (k = 0; k < 960; k++)
                x[k] = 0.3f * (float)sin(TAU * 500.0 * (double)(i * 960u + k) / 48000.0);
            T_EQ_INT(voice_engine_capture(e, x, 960, t), 0);
        }
        T_EQ_INT(voice_engine_capture(e, x, 480, t), 0); /* half a frame */
        voice_engine_status(e, &st);
        T_ASSERT(st.mic_level > 0.2f);
        if (with) {
            voice_engine_capture_gap(e);
            voice_engine_status(e, &st);
            T_ASSERT(st.mic_level == 0.0f);
        }
        voice_engine_ptt(e, 1);
        t += 600u * 1000000u;
        /* without the gap: 60 ms from before, and the half frame */
        T_EQ_INT(voice_engine_capture(e, quiet, 480, t), with ? 0 : 4);
        T_EQ_INT(voice_engine_capture(e, quiet, 480, t + 10000), with ? 1 : 0);
        voice_engine_capture_gap(e); /* in a transmission: nothing */
        T_EQ_INT(voice_engine_capture(e, quiet, 960, t + 30000), 1);
        voice_engine_free(e);
    }
}

/* Any block sizes on both sides. */
static void test_blocks(void)
{
    static const size_t size[6][2] = {{441, 441}, {64, 128}, {1024, 1024}, {960, 2048}, {4096, 480}, {1, 37}};
    voice_status st;
    double d;
    int i;
    for (i = 0; i < 6; i++) {
        T_CASE("voice engine: block sizes");
        sim_init(&g, 110u + (uint32_t)i, 1, NULL);
        g.t[0].block = size[i][0];
        g.l_block = size[i][1];
        run(&g, 0.2);
        voice_engine_ptt(g.t[0].e, 1);
        run(&g, i == 5 ? 1.5 : 4.0);
        voice_engine_status(g.l, &st);
        d = delay_at(&g, &g.t[0], g.now - 1.3e6);
        T_ASSERT(st.lost == 0 && st.late == 0 && st.rx == 1);
        T_ASSERT(st.concealed_ms <= (i == 4 ? 200u : 40u));
        T_ASSERT(d > 40 && d < 100.0 + (double)size[i][0] / 48.0 * 2.0);
        sim_free(&g);
    }
}

/* The output stands still for two seconds, and the ring of packets fills. */
static void test_pause(void)
{
    voice_status st;
    double d;
    T_CASE("voice engine: the output device stops for a moment");
    sim_init(&g, 122, 1, NULL);
    g.t[0].src.hz = 700;                     /* never quiet: nothing is made up for by and by */
    g.t[0].src.amp = 0.2;
    voice_engine_ptt(g.t[0].e, 1);
    run(&g, 2.0);
    g.l_next += 4e5;
    run(&g, 0.6);
    voice_engine_status(g.l, &st);
    T_ASSERT(st.rx == 1 && st.delay_ms < 80);
    sim_free(&g);

    T_CASE("voice engine: the output device stops and comes back");
    sim_init(&g, 121, 1, NULL);
    voice_engine_ptt(g.t[0].e, 1);
    run(&g, 2.0);
    g.l_next += 7e6;
    run(&g, 9.0);
    voice_engine_status(g.l, &st);
    T_ASSERT(st.rx == 1 && st.delay_ms < 80 && st.dropped_in > 200);
    /* the lost seconds are missing in the recording: look near the end */
    d = delay_at(&g, &g.t[0], g.now - 1.3e6);
    T_ASSERT(d > 30 && d < 110);
    sim_free(&g);
}

static float roughest(double from, double to, const float *x)
{
    size_t i, b = (size_t)heard_index(&g, to);
    float most = 0;
    for (i = (size_t)heard_index(&g, from) + 1; i < b && i < g.heard; i++)
        most = fabsf(x[i] - x[i - 1]) > most ? fabsf(x[i] - x[i - 1]) : most;
    return most;
}

/* Clear sound, a tone: 700 Hz at 0.2 moves by at most 0.0184 a sample. */
static void test_fades(void)
{
    voice_radio r = radio_on(125000, VOICE_FX_OFF);
    double at;
    T_CASE("voice engine: no click when a radio joins or leaves in the middle");
    sim_init(&g, 131, 1, NULL);
    r.speaker = 1;
    voice_engine_set_radio(g.l, 1, &r);
    voice_engine_set_rtt(g.l, 20000);
    g.t[0].src.hz = 700;
    g.t[0].src.amp = 0.2;
    voice_engine_ptt(g.t[0].e, 1);
    run(&g, 0.7);
    at = g.now;
    g.t[0].heard[1].radio = 1;
    g.t[0].heard[1].quality = 255;
    g.t[0].nheard = 2;                       /* coupled just now, say */
    run(&g, 0.5);
    T_ASSERT(peak_at(&g, g.speaker, at, g.now) > 0.15f && roughest(at, g.now, g.speaker) < 0.025f);
    at = g.now;
    r.freq_khz = 126000;
    voice_engine_set_radio(g.l, 1, &r);
    g.t[0].nheard = 1;
    run(&g, 0.5);
    T_ASSERT(roughest(at - 1e5, g.now, g.speaker) < 0.025f && peak_at(&g, g.speaker, g.now - 2e5, g.now) == 0.0f);
    T_ASSERT(roughest(at - 1e5, g.now, g.headset) < 0.025f);
    sim_free(&g);
}

static void test_split(void)
{
    voice_config cfg;
    voice_radio r = radio_on(118600, VOICE_FX_OFF);
    static float sp[480];
    static float all[48000];
    double from;
    size_t n = 0;
    int i;
    T_CASE("voice engine: the speaker is a device of its own");
    voice_config_defaults(&cfg);
    cfg.split = 1;
    sim_init(&g, 131, 1, &cfg);
    r.speaker = 1;
    voice_engine_set_radio(g.l, 0, &r);
    g.t[0].src.hz = 700;
    g.t[0].src.amp = 0.2;
    voice_engine_ptt(g.t[0].e, 1);
    from = g.now;
    for (i = 0; i < 300; i++) {
        run(&g, 0.01002); /* the second device is 0.2 % slower */
        voice_engine_play_speaker(g.l, sp, 480);
        if (i >= 200) {
            memcpy(all + n, sp, sizeof sp);
            n += 480;
        }
    }
    T_ASSERT(fabs(amp_of(all, 4800, 700) - 0.2) < 0.05 && longest_gap(all, n, 0.05f) == 0);
    T_ASSERT(peak_at(&g, g.headset, from, g.now) == 0.0f && peak_at(&g, g.speaker, from, g.now) == 0.0f);
    sim_free(&g);
}

static void test_radio_sound(void)
{
    T_CASE("voice engine: as VHF gives it");
    sim_init(&g, 141, 1, NULL);
    {
        voice_radio r = radio_on(118600, VOICE_FX_VHF);
        voice_engine_set_radio(g.l, 0, &r);
    }
    g.t[0].src.hz = 1000;
    g.t[0].src.amp = 0.1;
    g.t[0].heard[0].quality = 120;
    voice_engine_ptt(g.t[0].e, 1);
    run(&g, 2.0);
    T_ASSERT(amp_at(&g, g.headset, g.now - 5e5, 1000) > 0.05);
    voice_engine_ptt(g.t[0].e, 0);
    run(&g, 1.0);
    T_ASSERT(peak_at(&g, g.headset, g.now - 4e5, g.now - 1e4) < 1e-3f);
    sim_free(&g);
}

/* Packets that are well formed and nothing else, from somebody who means it. */
static void test_hostile(void)
{
    uint32_t s = 4711, i, k;
    voice_status st;
    double sum = 0;
    size_t n = 0;
    T_CASE("voice engine: hostile packets do not hurt");
    sim_init(&g, 151, 1, NULL);
    for (i = 0; i < 2000; i++) {
        voice_rx p;
        memset(&p, 0, sizeof p);
        p.tx = 7 + i / 100;
        p.seq = (uint16_t)i;
        p.nframes = 1;
        p.nheard = 1;
        p.heard[0].quality = 255;
        p.len[0] = (uint16_t)(1 + rnd(&s) % VOICE_OPUS_MAX);
        for (k = 0; k < p.len[0]; k++)
            p.opus[0][k] = (uint8_t)rnd(&s);
        p.opus[0][0] = (uint8_t)((p.opus[0][0] & 0x80u) != 0 ? 0x98u | (p.opus[0][0] & 0x60u)
                                                              : 0x08u | (p.opus[0][0] & 0x70u));
        (void)voice_engine_packet_in(g.l, &p, (uint64_t)g.now);
        run(&g, 0.02);
    }
    voice_engine_status(g.l, &st);
    T_ASSERT(st.frames_in > 1500);
    T_ASSERT(peak_at(&g, g.headset, START, g.now) <= 1.0f);
    for (i = 0; i + 960 <= g.heard; i += 960) {
        double e = 0;
        for (k = 0; k < 960; k++)
            e += (double)g.headset[i + k] * (double)g.headset[i + k];
        e = sqrt(e / 960);
        T_ASSERT(e < 0.51); /* -9 dBFS over a frame; 3 dB more across the border of two */
        sum += e;
        n++;
    }
    printf("  voice: hostile packets: mean level %.1f dBFS, %u refused\n", 20 * log10(sum / (double)n + 1e-9),
           st.malformed);
    T_CASE("voice engine: frames without sound do not end a transmission");
    s = count_events(&g, VOICE_EV_RX_END);
    g.nev = 0;
    for (i = 0; i < 100; i++) {
        voice_rx p;
        memset(&p, 0, sizeof p);
        p.tx = 900;
        p.seq = (uint16_t)(5000 + i);
        p.nframes = p.nheard = 1;
        p.heard[0].quality = 255;
        p.len[0] = (uint16_t)(1 + i % 2);
        p.opus[0][0] = 0x48;
        (void)voice_engine_packet_in(g.l, &p, (uint64_t)g.now);
        run(&g, 0.02);
    }
    T_ASSERT(count_events(&g, VOICE_EV_RX_BEGIN) == 1);
    for (i = 0; i < g.nev; i++)
        T_ASSERT(!(g.ev[i].type == VOICE_EV_RX_END && g.ev[i].tx == 900));
    sim_free(&g);
}

/* ---- pass-through -------------------------------------------------------------------------- */

static voice_rx opus_dgram(uint32_t tx, uint16_t seq, unsigned frames)
{
    voice_rx p;
    unsigned i;
    memset(&p, 0, sizeof p);
    p.tx = tx;
    p.seq = seq;
    p.flags = frames == 0 ? VOICE_F_END : 0;
    p.nframes = (uint8_t)frames;
    p.nheard = 2;
    p.heard[0].quality = 250;
    p.heard[1].radio = 3;
    p.heard[1].quality = 90;
    for (i = 0; i < frames; i++) {
        p.len[i] = 3;
        p.opus[i][0] = 0x48;
        p.opus[i][1] = (uint8_t)(seq + i);
    }
    return p;
}

static void test_pass_in(void)
{
    voice_config cfg;
    voice_engine *e;
    voice_radio r = radio_on(118600, VOICE_FX_OFF);
    voice_frame f;
    voice_rx p;
    voice_event ev;
    uint64_t t = 3000000, due;
    unsigned i;
    voice_config_defaults(&cfg);
    cfg.mode = VOICE_MODE_OPUS;
    cfg.stand_ins = 1;
    e = voice_engine_new(&cfg);
    voice_engine_set_radio(e, 0, &r);

    T_CASE("voice pass-through: in order, only on radios that are on");
    for (i = 0; i < 3; i++) {
        p = opus_dgram(5, (uint16_t)(65534u + i), 1);
        T_ASSERT(voice_engine_packet_in(e, &p, t) == 0);
        T_ASSERT(voice_engine_next(e, &f, t, &due) == 1 && due == t);
        T_ASSERT(f.tx == 5 && f.n == i && f.lost == 0 && f.flags == 0 && f.len == 3 && f.nheard == 1 &&
                 f.heard[0].radio == 0 && f.heard[0].quality == 250 && f.opus[1] == (uint8_t)(65534u + i));
        T_ASSERT(voice_engine_next(e, &f, t, &due) == 0 && due == t + 250000);
        t += 20000;
    }
    T_ASSERT(voice_engine_event(e, &ev) && ev.type == VOICE_EV_RX_BEGIN && !voice_engine_event(e, &ev));

    T_CASE("voice pass-through: a copy fills the gap before anything else is given");
    t += 20000; /* 1 is lost */
    p = opus_dgram(5, 1, 2);
    (void)voice_engine_packet_in(e, &p, t);
    T_ASSERT(voice_engine_next(e, &f, t, NULL) == 1 && f.n == 3 && f.lost == 0 && f.opus[1] == 1);
    T_ASSERT(voice_engine_next(e, &f, t, NULL) == 1 && f.n == 4 && f.lost == 0 && f.opus[1] == 2);

    T_CASE("voice pass-through: a gap is said once, with stand-ins");
    t += 120000;
    p = opus_dgram(5, 8, 1); /* 3..7 are lost */
    (void)voice_engine_packet_in(e, &p, t);
    T_ASSERT(voice_engine_next(e, &f, t, &due) == 0 && due == t + 20000);
    t = due;
    for (i = 0; i < 3; i++)
        T_ASSERT(voice_engine_next(e, &f, t, NULL) == 1 && f.flags == VOICE_F_STAND_IN && f.n == 5 + i &&
                 f.len == 1 && f.opus[0] == 0x48 && voice_packet_ok(f.opus, f.len));
    T_ASSERT(voice_engine_next(e, &f, t, NULL) == 1 && f.flags == 0 && f.n == 10 && f.lost == 5 && f.opus[1] == 8);

    T_CASE("voice pass-through: the end, once");
    for (i = 0; i < 3; i++) {
        p = opus_dgram(5, 9, 0);
        (void)voice_engine_packet_in(e, &p, t);
    }
    T_ASSERT(voice_engine_next(e, &f, t, NULL) == 1 && f.flags == VOICE_F_END && f.tx == 5 && f.len == 1 &&
             f.n == 11 && f.nheard == 2);
    T_ASSERT(voice_engine_next(e, &f, t, &due) == 0 && due == VOICE_NEVER);
    T_ASSERT(voice_engine_event(e, &ev) && ev.type == VOICE_EV_RX_END && !voice_engine_event(e, &ev));

    T_CASE("voice pass-through: the end when no END comes, and after a retune");
    p = opus_dgram(6, 50, 1);
    (void)voice_engine_packet_in(e, &p, t);
    T_ASSERT(voice_engine_next(e, &f, t, NULL) == 1 && f.tx == 6);
    T_ASSERT(voice_engine_next(e, &f, t, &due) == 0);
    T_ASSERT(voice_engine_next(e, &f, due, NULL) == 1 && f.flags == VOICE_F_END && f.tx == 6);
    p = opus_dgram(7, 60, 1);
    (void)voice_engine_packet_in(e, &p, t);
    T_ASSERT(voice_engine_next(e, &f, t, NULL) == 1 && f.tx == 7 && f.flags == 0);
    r.freq_khz = 119000;
    voice_engine_set_radio(e, 0, &r);
    p = opus_dgram(7, 61, 1);
    (void)voice_engine_packet_in(e, &p, t += 20000);
    T_ASSERT(voice_engine_next(e, &f, t, NULL) == 1 && f.tx == 7 && f.flags == VOICE_F_END);
    p = opus_dgram(7, 62, 1);
    (void)voice_engine_packet_in(e, &p, t += 20000);
    T_ASSERT(voice_engine_next(e, &f, t, NULL) == 0);
    voice_engine_free(e);
}

static void test_pass_out(void)
{
    voice_config cfg;
    voice_engine *e;
    voice_radio r = radio_on(118600, VOICE_FX_OFF);
    voice_tx u;
    uint8_t p[64];
    uint64_t t = 3000000;
    T_CASE("voice pass-through: out");
    voice_config_defaults(&cfg);
    cfg.mode = VOICE_MODE_OPUS;
    e = voice_engine_new(&cfg);
    voice_engine_set_radio(e, 2, &r);
    memset(p, 1, sizeof p);
    p[0] = 0x48;
    T_EQ_INT(voice_engine_send(e, 1, p, 20, 0, t), -1);      /* that radio is not on */
    p[0] = 0x4c;
    T_EQ_INT(voice_engine_send(e, 4, p, 20, 0, t), -1);      /* stereo */
    p[0] = 0x4b;                                             /* one frame with 9 bytes of padding */
    p[1] = 0x41;
    p[2] = 8;
    memset(p + 21, 0, 8);
    T_EQ_INT(voice_engine_send(e, 4, p, 29, 0, t), 1);
    T_ASSERT(voice_engine_packet_out(e, &u, t) && u.radios == 4 && u.nframes == 1);
    T_ASSERT(u.len[0] == 19 && u.opus[0][0] == 0x48 && voice_packet_ok(u.opus[0], u.len[0]));
    p[0] = 0x48;
    T_EQ_INT(voice_engine_send(e, 4, p, 20, 1, t + 20000), 2);
    T_ASSERT(voice_engine_packet_out(e, &u, t + 20000) && u.nframes == 1 && u.len[0] == 20);
    T_ASSERT(voice_engine_packet_out(e, &u, t + 20000) && u.flags == VOICE_F_END);
    T_ASSERT(!voice_engine_packet_out(e, &u, t + 20000));
    T_ASSERT(voice_engine_packet_out(e, &u, t + 40000) && u.flags == VOICE_F_END);
    T_ASSERT(voice_engine_packet_out(e, &u, t + 60000) && u.flags == VOICE_F_END);
    T_ASSERT(voice_engine_due(e) == VOICE_NEVER);
    voice_engine_free(e);
}

static void test_send_limit(void)
{
    voice_config cfg;
    voice_engine *e;
    voice_radio r = radio_on(118600, VOICE_FX_OFF);
    voice_tx u;
    uint8_t p[20];
    uint64_t t = 3000000;
    unsigned i, sent = 0, frames = 0, ends = 0;
    T_CASE("voice pass-through: over the time limit nothing goes, its last frame neither");
    voice_config_defaults(&cfg);
    cfg.mode = VOICE_MODE_RADIOS;            /* sends in the same way */
    cfg.limit_s = 1;
    e = voice_engine_new(&cfg);
    voice_engine_set_radio(e, 0, &r);
    memset(p, 1, sizeof p);
    p[0] = 0x48;
    for (i = 0; i < 70; i++) {
        sent += voice_engine_send(e, 1, p, sizeof p, i == 69, t += 20000) > 0;
        while (voice_engine_packet_out(e, &u, t)) {
            ends += (u.flags & VOICE_F_END) != 0;
            frames += u.nframes;
        }
    }
    T_EQ_INT(sent, 50);
    T_EQ_INT(ends, 3);
    T_EQ_INT(frames, 50);
    T_EQ_INT(voice_engine_send(e, 1, p, sizeof p, 0, t += 20000), 1); /* the next transmission */
    voice_engine_free(e);
}

/* ---- radios one by one ----------------------------------------------------------------------- */

static struct radio_log g_log;

static void sim_radios(uint32_t seed, unsigned talkers, uint32_t noise)
{
    voice_config cfg;
    voice_config_defaults(&cfg);
    cfg.mode = VOICE_MODE_RADIOS;
    cfg.seed = noise;
    sim_init(&g, seed, talkers, &cfg);
    memset(&g_log, 0, sizeof g_log);
    g.log = &g_log;
    g.l_block = VOICE_FRAME;
}

/* The blocks of one radio, in order; checks what always holds. */
static unsigned blocks_of(unsigned radio, const radio_block **out, unsigned cap, int hiss)
{
    unsigned i, k, j, n = 0, wrong = 0;
    for (i = 0; i < g_log.n; i++) {
        const radio_block *b = &g_log.b[i], *a = n > 0 ? out[n - 1] : NULL;
        if (b->radio != radio || n >= cap)
            continue;
        /* a frame in every block from the first to the last */
        wrong += b->first ? a != NULL && !a->last : a == NULL || a->last || a->block + 1 != b->block;
        wrong += b->n == 0 && !hiss;
        for (k = 0; k < b->n; k++) {
            int before = 0;
            for (j = 0; j < k; j++)
                wrong += b->t[j].tx == b->t[k].tx;
            for (j = 0; a != NULL && !b->first && j < a->n; j++)
                before |= a->t[j].tx == b->t[k].tx && (a->t[j].flags & VOICE_F_END) == 0;
            /* in the tail one that has ended stays, and does not begin */
            wrong += before && (b->t[k].flags & VOICE_F_BEGIN) != 0;
            wrong += !before && (b->t[k].flags & (VOICE_F_BEGIN | VOICE_F_END)) == 0;
        }
        /* nobody goes without an END */
        for (j = 0; a != NULL && !b->first && j < a->n; j++) {
            int still = (a->t[j].flags & VOICE_F_END) != 0;
            for (k = 0; k < b->n; k++)
                still |= a->t[j].tx == b->t[k].tx;
            wrong += !still;
        }
        out[n++] = b;
    }
    T_EQ_INT(wrong, 0);
    return n;
}

static unsigned with_flag(const radio_block **b, unsigned n, uint32_t tx, uint8_t flag)
{
    unsigned i, k, c = 0;
    for (i = 0; i < n; i++)
        for (k = 0; k < b[i]->n; k++)
            c += b[i]->t[k].tx == tx && (b[i]->t[k].flags & flag) != 0;
    return c;
}

static void test_radios(void)
{
    static const radio_block *b[4096];
    voice_radio r = radio_on(118600, VOICE_FX_VHF);
    voice_settings set;
    unsigned n, i, both = 0, again = 0;
    double at;

    T_CASE("voice radios one by one: two stations over each other, and a second radio");
    sim_radios(201, 2, 1);
    r.mute = 1;                              /* all of that is the client's */
    r.volume = 0.0f;
    r.speaker = 1;
    voice_engine_set_radio(g.l, 0, &r);
    voice_engine_set_radio(g.l, 1, &r);
    voice_settings_defaults(&set);
    set.headset_volume = set.speaker_volume = 0.0f;
    voice_engine_set(g.l, &set);
    voice_engine_ptt(g.l, 3);
    g.t[0].src.hz = 700;
    g.t[1].src.hz = 1300;
    g.t[0].src.amp = g.t[1].src.amp = 0.1;
    g.t[0].nheard = 2;
    g.t[0].heard[1].radio = 1;
    g.t[0].heard[1].quality = 90;
    run(&g, 0.2);
    T_EQ_INT(g_log.n, 0);                    /* shut, nobody was there */
    voice_engine_ptt(g.t[0].e, 1);
    run(&g, 0.4);
    at = g.now;
    voice_engine_ptt(g.t[1].e, 1);
    run(&g, 0.5);
    voice_engine_ptt(g.t[0].e, 0);
    run(&g, 0.5);
    voice_engine_ptt(g.t[1].e, 0);
    run(&g, 0.5);
    n = blocks_of(0, b, 4096, 0);
    T_ASSERT(n > 60 && b[0]->first && b[0]->t[0].tx == 1 && (b[0]->t[0].flags & VOICE_F_BEGIN) != 0);
    for (i = 0; i < n; i++) {
        T_ASSERT(b[i]->last == (i == n - 1));
        if (b[i]->n == 2) {
            both++;
            T_ASSERT(b[i]->t[0].tx == 1 && b[i]->t[1].tx == 2);
        }
    }
    T_ASSERT(both > 20 && both < 32);
    T_ASSERT(with_flag(b, n, 1, VOICE_F_BEGIN) == 1 && with_flag(b, n, 1, VOICE_F_END) == 1);
    T_ASSERT(with_flag(b, n, 2, VOICE_F_BEGIN) == 1);
    T_EQ_INT(with_flag(b, n, 2, VOICE_F_END), 1 + VOICE_FX_TAIL / VOICE_FRAME); /* once, and in the tail */
    T_ASSERT(b[n - 1]->n == 1 && b[n - 1]->t[0].tx == 2 && b[n - 1]->t[0].quality == 255);
    T_ASSERT(amp_at(&g, g.headset, at - 2.2e5, 700) > 0.03);
    T_ASSERT(amp_at(&g, g.headset, at + 2.0e5, 1300) > 0.01);
    n = blocks_of(1, b, 4096, 0);
    T_ASSERT(n > 40 && b[n - 1]->last && b[n - 1]->n == 1 && b[n - 1]->t[0].tx == 1 && b[0]->t[0].quality == 90);
    T_ASSERT(with_flag(b, n, 2, 0xff) == 0);
    T_ASSERT(amp_at(&g, g.speaker, at - 2.2e5, 700) > 0.03);
    sim_free(&g);

    T_CASE("voice radios one by one: clear sound, and the delay");
    sim_radios(202, 1, 1);
    run(&g, 0.1);
    for (i = 0; i < 2; i++) {
        voice_engine_ptt(g.t[0].e, 1);
        run(&g, 0.2);
        at = g.now;
        run(&g, 3.0);
        voice_engine_ptt(g.t[0].e, 0);
        run(&g, 1.0);
        {
            double d = delay_at(&g, &g.t[0], at);
            printf("  voice: radios one by one, microphone to frame, 10 ms of network included: %.1f ms\n", d);
            T_ASSERT(d > 30 && d < 90);
        }
    }
    n = blocks_of(0, b, 4096, 0);
    T_ASSERT(b[n - 1]->last && (b[n - 1]->t[0].flags & VOICE_F_END) != 0);
    T_EQ_INT(with_flag(b, n, 1, VOICE_F_END), 2); /* without an effect one frame more */
    T_ASSERT(count_events(&g, VOICE_EV_RX_BEGIN) == 2 && count_events(&g, VOICE_EV_RX_END) == 2);
    sim_free(&g);

    T_CASE("voice radios one by one: HF hisses for as long as it is on");
    sim_radios(203, 1, 1);
    r = radio_on(8891, VOICE_FX_HF);
    voice_engine_set_radio(g.l, 0, &r);
    g.t[0].src.hz = 900;
    g.t[0].src.amp = 0.1;
    run(&g, 0.3);
    T_ASSERT(peak_at(&g, g.headset, g.now - 1e5, g.now - 5e4) > 0.001f);
    voice_engine_ptt(g.t[0].e, 1);
    run(&g, 0.5);
    voice_engine_ptt(g.t[0].e, 0);
    run(&g, 0.5);
    r.rx = 0;
    voice_engine_set_radio(g.l, 0, &r);
    run(&g, 0.2);
    n = blocks_of(0, b, 4096, 1);
    T_ASSERT(b[0]->block == 1 && b[0]->first && b[0]->n == 0);
    T_ASSERT(with_flag(b, n, 1, VOICE_F_BEGIN) == 1);
    T_EQ_INT(with_flag(b, n, 1, VOICE_F_END), 1 + VOICE_FX_TAIL / VOICE_FRAME);
    T_ASSERT(b[n - 2]->n == 0 && !b[n - 2]->last && b[n - 1]->last);
    T_ASSERT(b[n - 2]->peak > 0.001f && b[n - 1]->edge < 0.05f * b[n - 2]->peak); /* no click */
    T_ASSERT(peak_at(&g, g.headset, g.now - 1e5, g.now - 2e4) == 0.0f);
    sim_free(&g);

    T_CASE("voice radios one by one: retuned, then switched off, while somebody speaks");
    sim_radios(204, 2, 1);
    r = radio_on(118600, VOICE_FX_VHF);
    voice_engine_set_radio(g.l, 0, &r);
    voice_engine_set_rtt(g.l, 40000);
    voice_engine_ptt(g.t[0].e, 1);
    run(&g, 0.5);
    r.freq_khz = 125000;
    voice_engine_set_radio(g.l, 0, &r);
    run(&g, 0.035);
    n = blocks_of(0, b, 4096, 0);
    T_ASSERT(with_flag(b, n, 1, VOICE_F_END) >= 1);
    g.t[0].heard[0].radio = 31;
    run(&g, 0.3);
    n = blocks_of(0, b, 4096, 0);
    T_ASSERT(b[n - 1]->last);
    voice_engine_ptt(g.t[1].e, 1);
    run(&g, 0.5);
    i = g_log.block;
    r.rx = 0;
    voice_engine_set_radio(g.l, 0, &r);
    run(&g, 0.3);
    n = blocks_of(0, b, 4096, 0);
    T_ASSERT(b[n - 1]->last && b[n - 1]->block == i + 1 && b[n - 1]->n == 1);
    T_ASSERT(b[n - 1]->t[0].tx == 2 && (b[n - 1]->t[0].flags & VOICE_F_END) != 0);
    sim_free(&g);

    T_CASE("voice radios one by one: given up, and there again before the radio is shut");
    for (i = 0; i <= 20; i++) {
        sim_radios(300 + i, 1, 1);
        r = radio_on(118600, VOICE_FX_VHF);
        voice_engine_set_radio(g.l, 0, &r);
        voice_engine_ptt(g.t[0].e, 1);
        run(&g, 0.5);
        g.net.loss = 1.0;
        run(&g, 0.15 + 0.01 * (int)i);
        g.net.loss = 0.0;
        run(&g, 0.5);
        n = blocks_of(0, b, 4096, 0);
        T_ASSERT(with_flag(b, n, 1, VOICE_F_BEGIN) == count_events(&g, VOICE_EV_RX_BEGIN));
        again += n > 0 && with_flag(b, n, 1, VOICE_F_BEGIN) == 2 && !b[n - 1]->first &&
                 b[n - 1]->block - b[0]->block == n - 1;
        sim_free(&g);
    }
    T_ASSERT(again > 0);

    T_CASE("voice radios one by one: no devices");
    sim_radios(205, 0, 1);
    {
        static float x[480], y[480];
        x[0] = 0.5f;
        y[0] = 1.0f;
        voice_engine_ptt(g.l, 1);
        T_EQ_INT(voice_engine_capture(g.l, x, 480, 1000000), 0);
        voice_engine_play(g.l, y, NULL, 480, 1000000);
        T_ASSERT(y[0] == 0.0f);
    }
    sim_free(&g);
}

/* ---- whose carrier it is ---------------------------------------------------------------------- */

/* The strongest tone from 60 to 3000 Hz, 200 ms from `at` on. */
static double beat_at(double at)
{
    const float *x = g.headset + (size_t)heard_index(&g, at);
    double hz, best = 0, best_hz = 0;
    for (hz = 60; hz < 3000; hz += 4) {
        double a = amp_of(x, 9600, hz);
        if (a > best) {
            best = a;
            best_hz = hz;
        }
    }
    return best > 0.01 ? best_hz : 0;
}

/* Two stations that say nothing: only the beat of their carriers is heard. */
static double beat_of(uint32_t noise, uint32_t first_tx, uint64_t a, uint64_t b, double *later)
{
    voice_config cfg;
    voice_radio r = radio_on(118600, VOICE_FX_VHF);
    double hz;
    voice_config_defaults(&cfg);
    cfg.seed = noise;
    sim_init(&g, 211, 2, &cfg);
    g.next_tx = first_tx;
    voice_engine_set_radio(g.l, 0, &r);
    g.t[0].src.hz = g.t[1].src.hz = 700;
    g.t[0].src.amp = g.t[1].src.amp = 0;
    if (a != 0) {
        voice_engine_talker(g.l, first_tx, a);
        voice_engine_talker(g.l, first_tx + 1, b);
    }
    voice_engine_ptt(g.t[0].e, 1);
    run(&g, 0.1);
    voice_engine_ptt(g.t[1].e, 1);
    run(&g, 0.8);
    hz = beat_at(g.now - 3e5);
    voice_engine_talker(g.l, first_tx, 77);  /* too late: changes nothing before the end */
    voice_engine_talker(g.l, first_tx + 1, 78);
    run(&g, 0.8);
    *later = beat_at(g.now - 3e5);
    sim_free(&g);
    return hz;
}

static void test_carriers(void)
{
    const uint64_t one = 0x1234567890abcdefu, two = 0x0fedcba987654321u;
    double l0, l1, l2, h0, h1, h2;
    T_CASE("voice engine: two at once beat alike for everybody who knows who they are");
    h0 = beat_of(1, 1, one, two, &l0);
    h1 = beat_of(99, 40, one, two, &l1);     /* another listener, other numbers */
    h2 = beat_of(1, 40, 0, 0, &l2);          /* one who was not told */
    printf("  voice: beat of two carriers: %.0f and %.0f Hz, by their numbers %.0f Hz\n", h0, h1, h2);
    T_ASSERT(h0 > 0 && fabs(h0 - h1) <= 4 && fabs(h0 - h2) > 12);
    T_ASSERT(fabs(h0 - l0) <= 4 && fabs(h1 - l1) <= 4 && fabs(h2 - l2) <= 4);
}

/* ---- threads ------------------------------------------------------------------------------- */

/* Four real threads on one engine, hearing itself: for ThreadSanitizer. */
typedef struct {
    voice_engine *e;
    a32 clock;                /* ms */
    a32 stop;
    a32 sent, got;
    int mode;
} loop;

static uint64_t loop_now(loop *l) { return 1000000u + (uint64_t)a32_load(&l->clock) * 1000u; }

static void loop_capture(void *arg)
{
    loop *l = arg;
    float x[480];
    uint8_t p[20];
    uint64_t i = 0;
    size_t k;
    memset(p, 1, sizeof p);
    p[0] = 0x48;
    while (l->mode == VOICE_MODE_RADIOS && !a32_load(&l->stop)) {
        i++;
        (void)voice_engine_send(l->e, 1, p, sizeof p, i % 70 == 0, loop_now(l));
        thread_sleep_ms(1);
    }
    while (!a32_load(&l->stop)) {
        source s = {500, 0.3};
        for (k = 0; k < 480; k++)
            x[k] = sample(&s, i++);
        (void)voice_engine_capture(l->e, x, 480, loop_now(l));
        thread_sleep_ms(1);
    }
}

static void loop_network(void *arg)
{
    loop *l = arg;
    voice_tx u;
    voice_rx p;
    uint32_t tx = 1;
    while (!a32_load(&l->stop)) {
        while (voice_engine_packet_out(l->e, &u, loop_now(l))) {
            memset(&p, 0, sizeof p);
            p.tx = tx;
            tx += (u.flags & VOICE_F_END) != 0;
            p.seq = u.seq;
            p.flags = u.flags;
            p.nframes = u.nframes;
            p.nheard = 1;
            p.heard[0].radio = 1;
            p.heard[0].quality = 255;
            memcpy(p.len, u.len, sizeof p.len);
            memcpy(p.opus, u.opus, sizeof p.opus);
            (void)a32_add(&l->sent, 1);
            (void)voice_engine_packet_in(l->e, &p, loop_now(l));
        }
        voice_engine_set_copies(l->e, (int)(tx & 1u));
        voice_engine_set_rtt(l->e, 1000);
        voice_engine_talker(l->e, tx, 1000u + tx);
        (void)voice_engine_due(l->e);
        thread_sleep_ms(1);
    }
}

static void loop_speaker(void *arg)
{
    loop *l = arg;
    float x[480];
    while (!a32_load(&l->stop)) {
        voice_engine_play_speaker(l->e, x, 480);
        thread_sleep_ms(1);
    }
}

static void count_radio(void *ud, const voice_radio_out *r) { *(uint32_t *)ud += r->nstreams; }

static void test_threads(int mode)
{
    static loop l;
    thread_t th[3];
    voice_config cfg;
    voice_radio r = radio_on(118600, VOICE_FX_VHF);
    voice_settings set;
    voice_status st;
    voice_event ev;
    float hs[480];
    uint32_t i, begins = 0, heard = 0;
    T_CASE("voice engine: four threads and a fifth that sets things");
    memset(&l, 0, sizeof l);
    l.mode = mode;
    voice_config_defaults(&cfg);
    cfg.mode = (uint8_t)mode;
    voice_settings_defaults(&set);
    cfg.split = 1;
    l.e = voice_engine_new(&cfg);
    set.sidetone = 0.3f;
    set.half_duplex = 0;
    voice_engine_set(l.e, &set);
    voice_engine_set_radio(l.e, 0, &r);
    voice_engine_set_radio(l.e, 1, &r);
    T_ASSERT(thread_start(&th[0], loop_capture, &l) == 0 && thread_start(&th[1], loop_network, &l) == 0 &&
             thread_start(&th[2], loop_speaker, &l) == 0);
    for (i = 0; i < 600; i++) {
        if (mode == VOICE_MODE_RADIOS)
            (void)voice_engine_radios(l.e, count_radio, &heard, loop_now(&l));
        else
            voice_engine_play(l.e, hs, NULL, 480, loop_now(&l));
        (void)a32_add(&l.clock, mode == VOICE_MODE_RADIOS ? 20 : 10);
        voice_engine_ptt(l.e, i % 100 < 70 ? 1 : 0);
        r.volume = (float)(int)(i % 7) / 7.0f;
        r.speaker = (uint8_t)(i / 50 & 1u);
        r.freq_khz = 118600 + i / 200;
        voice_engine_set_radio(l.e, 1, &r);
        voice_engine_set_gen(l.e, (uint8_t)(i / 200));
        voice_engine_set(l.e, &set);
        voice_engine_status(l.e, &st);
        while (voice_engine_event(l.e, &ev))
            begins += ev.type == VOICE_EV_RX_BEGIN;
        thread_sleep_ms(1);
    }
    a32_store(&l.stop, 1);
    for (i = 0; i < 3; i++)
        thread_join(th[i]);
    voice_engine_status(l.e, &st);
    T_ASSERT(begins > 0 && st.frames_in > 0 && a32_load(&l.sent) > 0);
    T_ASSERT(mode == VOICE_MODE_PCM || heard > 0);
    voice_engine_free(l.e);
}

void voice_engine_tests(void)
{
    make_speech();
    if (g_speech == NULL) {
        T_ASSERT(0);
        return;
    }
    test_clean();
    test_past();
    test_gap();
    test_loss();
    test_server_copies();
    test_jitter_heavy();
    test_drift();
    test_three();
    test_retune();
    test_middle();
    test_end_lost();
    test_controls();
    test_silent_device();
    test_blocks();
    test_pause();
    test_split();
    test_fades();
    test_radio_sound();
    test_hostile();
    test_pass_in();
    test_pass_out();
    test_send_limit();
    test_radios();
    test_carriers();
    test_threads(VOICE_MODE_PCM);
    test_threads(VOICE_MODE_RADIOS);
    free(g_speech);
    g_speech = NULL;
}

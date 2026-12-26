/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "voice/engine.h"

#include <stdlib.h>
#include <string.h>

#include "core/atomic.h"
#include "v2/opus.h"
#include "voice/bridge.h"
#include "voice/capture.h"
#include "voice/mixer.h"
#include "voice/ring.h"
#include "voice/stream.h"

#define BLOCK (VOICE_FRAME / 2u)     /* play works in pieces of 10 ms */
#define RX_RING 256u
#define TX_RING 64u
#define EVENT_RING 128u
#define WHO_RING 64u

#define END_AGAIN 2u                 /* after the first */
#define SILENT_US 200000u            /* no frame for so long: the network ends the transmission */
#define STALE_OUT_US 200000u
#define STALE_IN_US 500000
#define RTT_UNKNOWN_US 200000u
#define ENDED 32u                    /* transmissions remembered, */
#define ENDED_US 2000000             /* so long */
#define MIDDLE_US 1500000            /* after a retune a new one probably began before */
#define CLOCK_JUMP_US 80000.0

#define W_RX 1u
#define W_TX 2u
#define W_MUTE 4u
#define W_SPEAKER 8u
#define W_FX_SHIFT 4u

/* What a radio is set to. Each is one atomic; a mix of old and new for one
 * block does no harm. */
typedef struct {
    a32 word, freq, volume;
} radio_set;

/* Rings' records. */
typedef struct {
    int64_t at;
    voice_rx p;
} rx_item;

typedef struct {
    uint64_t at;
    uint32_t radios;
    uint16_t seq, len;
    uint8_t end, gen;
    uint8_t opus[VOICE_OPUS_MAX];
} tx_item;

typedef struct {
    uint32_t tx;
    uint64_t session;
} who_item;

typedef struct {
    uint32_t tx;
    int64_t until;
    uint64_t key;
    uint8_t timed_out;
} ended_tx;

/* The capture role's. */
typedef struct {
    voice_capture mic;
    voice_encoder *enc;
    uint8_t talking, spent;          /* spent: the limit was reached, wait for the release */
    uint16_t seq;
    uint32_t radios, frames, tail_left;
    float level;
    uint32_t frames_out, dropped;
} capture_role;

/* Who is heard on a radio, for voice_radio_out. */
typedef struct {
    uint8_t n;
    uint8_t seen[VOICE_HEARD_MAX];   /* in this block */
    uint8_t quiet;                   /* blocks since the last one ended */
    voice_talker t[VOICE_HEARD_MAX];
} heard_on;

/* The playback role's. */
typedef struct {
    voice_mixer *mix;
    voice_stream *streams;           /* VOICE_STREAMS of them */
    voice_path path;
    voice_counts counts;
    ended_tx ended[ENDED];
    uint32_t ended_at;
    who_item who[WHO_RING];
    uint32_t who_at;
    double clock;                    /* when the next sample is heard; 0: not running */
    double ahead;                    /* the output asks for so much in advance */
    uint32_t word[VOICE_RADIOS], freq[VOICE_RADIOS];
    int64_t tuned[VOICE_RADIOS];     /* when; nothing that arrived before `valid` counts */
    int64_t valid[VOICE_RADIOS];
    uint32_t rx, turn;
    float level[2];
    /* pass-through: per stream */
    uint32_t given[VOICE_STREAMS], gap[VOICE_STREAMS];
    uint8_t toc[VOICE_STREAMS], open[VOICE_STREAMS];
    /* radios one by one */
    heard_on list[VOICE_RADIOS];
    uint8_t radio_open[VOICE_RADIOS];
    voice_radio_out out;
} playback_role;

/* The network role's. */
typedef struct {
    tx_item last;                    /* the frame sent last */
    uint8_t open;                    /* a transmission without an END yet */
    uint8_t copies, again;
    uint16_t shift;                  /* numbers used for ENDs made here */
    uint64_t again_at, last_at;
} network_role;

struct voice_engine {
    voice_config cfg;
    voice_ring rx, tx, who, rx_ev, tx_ev;
    voice_bridge side, speaker;
    radio_set radio[VOICE_RADIOS];
    a32 gen, ptt, allow, rtt;
    a32 mic_gain, headset, spk, sidetone, agc, half_duplex, listen;
    capture_role c;
    playback_role p;
    network_role n;
    /* for voice_engine_status; each written by one role */
    struct {
        a32 rx, tx, mic, level[2], agc, streams, delay, jitter;
        a32 frames, copies, lost, late, duplicate, malformed, dropped, concealed;
        a32 out, dropped_out, dropped_net, dropped_ring;
    } st;
};

/* ---- new, free, settings -------------------------------------------------- */

void voice_config_defaults(voice_config *cfg)
{
    memset(cfg, 0, sizeof *cfg);
    cfg->complexity = 5;
    cfg->bitrate = 16000;
    cfg->past_ms = 60;
    cfg->tail_ms = 40;
    cfg->hold_ms = 20;
    cfg->limit_s = 180;
    cfg->seed = 1;
}

void voice_settings_defaults(voice_settings *s)
{
    memset(s, 0, sizeof *s);
    s->mic_gain = s->headset_volume = s->speaker_volume = 1.0f;
    s->agc = s->half_duplex = 1;
}

static int make_playback(voice_engine *e)
{
    unsigned i;
    e->p.streams = calloc(VOICE_STREAMS, sizeof *e->p.streams);
    if (e->p.streams == NULL)
        return -1;
    for (i = 0; i < VOICE_STREAMS; i++)
        if (voice_stream_init(&e->p.streams[i]) != 0)
            return -1;
    if (e->cfg.mode == VOICE_MODE_OPUS)
        return 0;
    e->p.mix = malloc(sizeof *e->p.mix);
    if (e->p.mix == NULL)
        return -1;
    voice_mixer_init(e->p.mix, e->cfg.seed);
    if (e->cfg.mode == VOICE_MODE_RADIOS)
        return 0;
    if (voice_bridge_init(&e->side) != 0 || (e->cfg.split && voice_bridge_init(&e->speaker) != 0))
        return -1;
    e->c.enc = voice_encoder_new(e->cfg.bitrate, e->cfg.complexity);
    return e->c.enc != NULL ? 0 : -1;
}

voice_engine *voice_engine_new(const voice_config *cfg)
{
    voice_engine *e = calloc(1, sizeof *e);
    voice_settings s;
    if (e == NULL)
        return NULL;
    if (cfg != NULL)
        e->cfg = *cfg;
    else
        voice_config_defaults(&e->cfg);
    if (e->cfg.past_ms > VOICE_KEEP * 20u)
        e->cfg.past_ms = VOICE_KEEP * 20u;
    if (e->cfg.tail_ms < 20u)
        e->cfg.tail_ms = 20u;
    if (e->cfg.tail_ms > 200u)
        e->cfg.tail_ms = 200u;
    if (e->cfg.hold_ms > 200u)
        e->cfg.hold_ms = 200u;
    if (voice_ring_init(&e->rx, sizeof(rx_item), RX_RING) != 0 ||
        voice_ring_init(&e->tx, sizeof(tx_item), TX_RING) != 0 ||
        voice_ring_init(&e->who, sizeof(who_item), WHO_RING) != 0 ||
        voice_ring_init(&e->rx_ev, sizeof(voice_event), EVENT_RING) != 0 ||
        voice_ring_init(&e->tx_ev, sizeof(voice_event), EVENT_RING) != 0 || make_playback(e) != 0) {
        voice_engine_free(e);
        return NULL;
    }
    voice_capture_init(&e->c.mic);
    voice_path_init(&e->p.path);
    voice_settings_defaults(&s);
    voice_engine_set(e, &s);
    a32_store(&e->rtt, RTT_UNKNOWN_US);
    a32_store(&e->allow, 1);
    a32_store_f(&e->st.agc, 1.0f);
    return e;
}

void voice_engine_free(voice_engine *e)
{
    unsigned i;
    if (e == NULL)
        return;
    voice_ring_free(&e->rx);
    voice_ring_free(&e->tx);
    voice_ring_free(&e->who);
    voice_ring_free(&e->rx_ev);
    voice_ring_free(&e->tx_ev);
    voice_bridge_free(&e->side);
    voice_bridge_free(&e->speaker);
    voice_encoder_free(e->c.enc);
    if (e->p.streams != NULL)
        for (i = 0; i < VOICE_STREAMS; i++)
            voice_stream_free(&e->p.streams[i]);
    free(e->p.streams);
    free(e->p.mix);
    free(e);
}

static float within(float v, float max)
{
    if (!(v > 0.0f)) /* not-a-number too */
        return 0.0f;
    return v < max ? v : max;
}

void voice_engine_set(voice_engine *e, const voice_settings *s)
{
    a32_store_f(&e->mic_gain, within(s->mic_gain, 16.0f));
    a32_store_f(&e->headset, within(s->headset_volume, 4.0f));
    a32_store_f(&e->spk, within(s->speaker_volume, 4.0f));
    a32_store_f(&e->sidetone, within(s->sidetone, 4.0f));
    a32_store(&e->agc, s->agc != 0);
    a32_store(&e->half_duplex, s->half_duplex != 0);
    a32_store(&e->listen, s->listen != 0);
}

void voice_engine_set_radio(voice_engine *e, unsigned radio, const voice_radio *r)
{
    uint32_t w = 0;
    if (radio >= VOICE_RADIOS)
        return;
    if (r->rx)
        w |= W_RX;
    if (r->tx)
        w |= W_TX;
    if (r->mute)
        w |= W_MUTE;
    if (r->speaker)
        w |= W_SPEAKER;
    w |= (uint32_t)(r->fx & 3u) << W_FX_SHIFT;
    a32_store_f(&e->radio[radio].volume, within(r->volume, 4.0f));
    a32_store(&e->radio[radio].freq, r->freq_khz);
    a32_store(&e->radio[radio].word, w);
}

void voice_engine_set_gen(voice_engine *e, uint8_t gen) { a32_store(&e->gen, gen); }
void voice_engine_ptt(voice_engine *e, uint32_t radios) { a32_store(&e->ptt, radios); }
void voice_engine_allow(voice_engine *e, int on) { a32_store(&e->allow, on != 0); }

/* The radios that are to transmit now. */
static uint32_t keyed(const voice_engine *e, uint32_t radios)
{
    uint32_t out = 0;
    unsigned r;
    if (radios == 0 || a32_load(&e->allow) == 0)
        return 0;
    for (r = 0; r < VOICE_RADIOS; r++)
        if ((radios >> r & 1u) != 0 && (a32_load(&e->radio[r].word) & W_TX) != 0)
            out |= 1u << r;
    return out;
}

void voice_engine_status(const voice_engine *e, voice_status *st)
{
    memset(st, 0, sizeof *st);
    st->rx = a32_load(&e->st.rx);
    st->tx = a32_load(&e->st.tx);
    st->keyed = keyed(e, a32_load(&e->ptt));
    st->mic_level = a32_load_f(&e->st.mic);
    st->headset_level = a32_load_f(&e->st.level[0]);
    st->speaker_level = a32_load_f(&e->st.level[1]);
    st->agc_gain = a32_load_f(&e->st.agc);
    st->streams = a32_load(&e->st.streams);
    st->delay_ms = a32_load(&e->st.delay);
    st->jitter_ms = a32_load(&e->st.jitter);
    st->frames_in = a32_load(&e->st.frames);
    st->copies_in = a32_load(&e->st.copies);
    st->lost = a32_load(&e->st.lost);
    st->late = a32_load(&e->st.late);
    st->duplicate = a32_load(&e->st.duplicate);
    st->malformed = a32_load(&e->st.malformed);
    st->dropped_in = a32_load(&e->st.dropped) + a32_load(&e->st.dropped_ring);
    st->concealed_ms = a32_load(&e->st.concealed);
    st->frames_out = a32_load(&e->st.out);
    st->dropped_out = a32_load(&e->st.dropped_out) + a32_load(&e->st.dropped_net);
}

/* ---- events ------------------------------------------------------------------ */

/* 0, or -1: nobody takes them. */
static int tell(voice_ring *r, const voice_event *ev)
{
    voice_event *to = voice_ring_reserve(r);
    if (to == NULL)
        return -1;
    *to = *ev;
    voice_ring_commit(r);
    return 0;
}

int voice_engine_event(voice_engine *e, voice_event *ev)
{
    const voice_event *a = voice_ring_front(&e->rx_ev), *b = voice_ring_front(&e->tx_ev);
    if (a == NULL && b == NULL)
        return 0;
    if (b == NULL || (a != NULL && a->at <= b->at)) {
        *ev = *a;
        voice_ring_drop(&e->rx_ev);
    } else {
        *ev = *b;
        voice_ring_drop(&e->tx_ev);
    }
    return 1;
}

/* A peak that falls by itself, 20 dB in about 0.4 s. */
static float falling(float level, float peak, size_t n)
{
    float t = (float)(int)n / 8000.0f;
    level *= 1.0f / (1.0f + t + 0.5f * t * t);
    if (level < 1e-6f)
        level = 0.0f;
    return peak > level ? (peak < 1.0f ? peak : 1.0f) : level;
}

/* ---- capture -------------------------------------------------------------------- */

static void tell_tx(voice_engine *e, voice_event_type type, int limit, uint64_t now)
{
    voice_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.at = now;
    ev.radios = e->c.radios;
    ev.quality = (uint8_t)(limit != 0);
    (void)tell(&e->tx_ev, &ev);
}

/* A frame, or with opus NULL the END, to the network. */
static int queue_out(voice_engine *e, const uint8_t *opus, size_t n, uint64_t now)
{
    capture_role *c = &e->c;
    tx_item *q = voice_ring_reserve(&e->tx);
    uint16_t seq = c->seq++;
    if (q == NULL) { /* the network does not take them; it ends what is open by itself */
        a32_store(&e->st.dropped_out, ++c->dropped);
        return 0;
    }
    q->at = now;
    q->radios = c->radios;
    q->seq = seq;
    q->gen = (uint8_t)a32_load(&e->gen);
    q->end = opus == NULL;
    q->len = (uint16_t)n;
    if (opus != NULL)
        memcpy(q->opus, opus, n);
    voice_ring_commit(&e->tx);
    if (opus != NULL)
        a32_store(&e->st.out, ++c->frames_out);
    return 1;
}

static void begin_talk(voice_engine *e, uint32_t radios, uint64_t now)
{
    e->c.talking = 1;
    e->c.radios = radios;
    e->c.frames = 0;
    a32_store(&e->st.tx, radios);
    tell_tx(e, VOICE_EV_TX_BEGIN, 0, now);
}

static void change_radios(voice_engine *e, uint32_t radios, uint64_t now)
{
    if (radios == e->c.radios)
        return;
    e->c.radios = radios;
    a32_store(&e->st.tx, radios);
    tell_tx(e, VOICE_EV_TX_BEGIN, 0, now);
}

static int end_talk(voice_engine *e, int limit, uint64_t now)
{
    int n = queue_out(e, NULL, 0, now);
    e->c.talking = 0;
    a32_store(&e->st.tx, 0);
    tell_tx(e, VOICE_EV_TX_END, limit, now);
    return n;
}

static int over_limit(const voice_engine *e)
{
    return e->cfg.limit_s != 0 && e->c.frames >= (uint32_t)e->cfg.limit_s * 50u;
}

static int encode(voice_engine *e, const float *pcm, uint64_t now)
{
    uint8_t opus[VOICE_OPUS_MAX];
    int n = voice_encode(e->c.enc, pcm, opus);
    e->c.frames++;
    if (n < 0 || !voice_packet_ok(opus, (size_t)n)) {
        e->c.seq++; /* the listener conceals it */
        return 0;
    }
    return queue_out(e, opus, (size_t)n, now);
}

/* A full frame from the microphone. */
static int on_frame(voice_engine *e, uint64_t now)
{
    capture_role *c = &e->c;
    uint32_t want = keyed(e, a32_load(&e->ptt)), past, i;
    int n = 0;

    if (want == 0)
        c->spent = 0;
    if (c->spent)
        want = 0;
    voice_capture_level(&c->mic, a32_load_f(&e->mic_gain), a32_load(&e->agc) != 0,
                        want != 0 || a32_load(&e->listen) != 0);
    a32_store_f(&e->st.agc, c->mic.agc.gain);
    if (want != 0) {
        c->tail_left = ((uint32_t)e->cfg.tail_ms + 19u) / 20u;
        if (!c->talking) {
            begin_talk(e, want, now);
            voice_encoder_reset(c->enc);
            past = voice_capture_past(&c->mic, (uint32_t)e->cfg.past_ms / 20u);
            for (i = 0; i < past; i++)
                n += encode(e, voice_capture_kept(&c->mic, past, i), now);
        } else {
            change_radios(e, want, now);
        }
    }
    if (c->talking) {
        n += encode(e, c->mic.frame, now);
        if (over_limit(e)) {
            c->spent = 1;
            n += end_talk(e, 1, now);
        } else if (want == 0 && --c->tail_left == 0) {
            n += end_talk(e, 0, now);
        }
        voice_capture_forget(&c->mic);
        voice_capture_next(&c->mic, 0);
    } else {
        voice_capture_next(&c->mic, 1);
    }
    return n;
}

int voice_engine_capture(voice_engine *e, const float *pcm, size_t n, uint64_t now)
{
    capture_role *c = &e->c;
    int made = 0;
    size_t i;
    if (e->cfg.mode != VOICE_MODE_PCM)
        return 0;
    if (a32_load(&e->listen) != 0 || (c->talking && a32_load_f(&e->sidetone) > 0.0f))
        voice_bridge_write(&e->side, pcm, n);
    c->level = falling(c->level, voice_peak(pcm, n) * a32_load_f(&e->mic_gain), n);
    a32_store_f(&e->st.mic, c->level);
    for (i = 0; i < n;) {
        i += voice_capture_fill(&c->mic, pcm + i, n - i);
        if (c->mic.have == VOICE_FRAME)
            made += on_frame(e, now);
    }
    return made;
}

void voice_engine_capture_gap(voice_engine *e)
{
    capture_role *c = &e->c;
    if (c->talking)
        return;
    voice_capture_drop(&c->mic);
    c->level = 0.0f;
    a32_store_f(&e->st.mic, 0.0f);
}

int voice_engine_send(voice_engine *e, uint32_t radios, const uint8_t *opus, size_t n, int last, uint64_t now)
{
    capture_role *c = &e->c;
    uint8_t slim[VOICE_OPUS_MAX];
    uint32_t want = keyed(e, radios);
    int made = 0, spent = c->spent;
    if (e->cfg.mode == VOICE_MODE_PCM)
        return -1;
    if (n > 0) { /* encoders at a constant rate pad, and servers refuse that */
        n = v2_opus_unpad(slice_make((const char *)opus, n), slim, sizeof slim);
        if (n == 0 || !voice_packet_ok(slim, n))
            return -1;
        opus = slim;
    }
    if (last)
        c->spent = 0;
    if (want == 0 || spent) /* spent: over the limit, up to and with its last frame */
        return c->talking ? end_talk(e, 0, now) : -1;
    if (n > 0) {
        if (!c->talking)
            begin_talk(e, want, now);
        else
            change_radios(e, want, now);
        c->frames++;
        made += queue_out(e, opus, n, now);
    }
    if (c->talking && (last || over_limit(e))) {
        c->spent = (uint8_t)(!last);
        made += end_talk(e, !last, now);
    }
    return made;
}

/* ---- network --------------------------------------------------------------------- */

void voice_engine_set_copies(voice_engine *e, int on) { e->n.copies = (uint8_t)(on != 0); }
void voice_engine_set_rtt(voice_engine *e, uint32_t us) { a32_store(&e->rtt, us < 2000000u ? us : 2000000u); }

int voice_engine_packet_in(voice_engine *e, const voice_rx *p, uint64_t now)
{
    rx_item *q = voice_ring_reserve(&e->rx);
    if (q == NULL) {
        (void)a32_add(&e->st.dropped_ring, 1);
        return -1;
    }
    q->at = (int64_t)now;
    q->p = *p;
    voice_ring_commit(&e->rx);
    return 0;
}

void voice_engine_talker(voice_engine *e, uint32_t tx, uint64_t session)
{
    who_item *q = voice_ring_reserve(&e->who);
    if (q == NULL)
        return; /* nobody plays */
    q->tx = tx;
    q->session = session;
    voice_ring_commit(&e->who);
}

static void put_frame(voice_tx *p, const tx_item *q)
{
    p->len[p->nframes] = q->len;
    memcpy(p->opus[p->nframes], q->opus, q->len);
    p->nframes++;
}

/* The END that belongs to the frame sent last. */
static int put_end(voice_engine *e, voice_tx *p)
{
    p->flags = VOICE_F_END;
    p->radios = e->n.last.radios;
    p->seq = (uint16_t)(e->n.last.seq + 1u);
    p->gen = (uint8_t)a32_load(&e->gen); /* it ends what goes on now, whatever was retuned */
    return 1;
}

static int again(voice_engine *e, voice_tx *p, uint64_t now)
{
    e->n.again--;
    e->n.again_at = now + VOICE_FRAME_US;
    return put_end(e, p);
}

int voice_engine_packet_out(voice_engine *e, voice_tx *p, uint64_t now)
{
    network_role *n = &e->n;
    const tx_item *q;
    memset(p, 0, offsetof(voice_tx, opus));
    while ((q = voice_ring_front(&e->tx)) != NULL) {
        uint16_t seq = (uint16_t)(q->seq + n->shift);
        if (q->end) {
            voice_ring_drop(&e->tx);
            if (!n->open) { /* ended from here meanwhile, or nothing of it was sent */
                continue;
            }
            n->open = 0;
            n->last.seq = (uint16_t)(seq - 1u);
            n->again = END_AGAIN + 1u;
            return again(e, p, now);
        }
        if (now > q->at + STALE_OUT_US) {
            voice_ring_drop(&e->tx);
            (void)a32_add(&e->st.dropped_net, 1);
            continue;
        }
        p->radios = q->radios;
        p->gen = q->gen;
        p->seq = seq;
        if (n->copies && n->open && n->last.radios == q->radios && n->last.gen == q->gen &&
            (uint16_t)(n->last.seq + 1u) == seq) {
            p->seq = n->last.seq;
            put_frame(p, &n->last);
        }
        put_frame(p, q);
        n->last = *q;
        n->last.seq = seq;
        n->last_at = now;
        n->open = 1;
        n->again = 0; /* the next transmission says as much */
        voice_ring_drop(&e->tx);
        return 1;
    }
    if (n->again > 0 && now >= n->again_at)
        return again(e, p, now);
    if (n->open && now >= n->last_at + SILENT_US) {
        n->open = 0;
        n->shift++;
        n->again = END_AGAIN + 1u;
        return again(e, p, now);
    }
    return 0;
}

uint64_t voice_engine_due(const voice_engine *e)
{
    if (e->n.again > 0)
        return e->n.again_at;
    return e->n.open ? e->n.last_at + SILENT_US : VOICE_NEVER;
}

/* ---- playback: what arrived --------------------------------------------------------- */

static void take_talkers(voice_engine *e)
{
    playback_role *p = &e->p;
    const who_item *q;
    while ((q = voice_ring_front(&e->who)) != NULL) {
        unsigned i;
        for (i = 0; i < WHO_RING && p->who[i].tx != q->tx; i++)
            ;
        if (i == WHO_RING) {
            i = p->who_at;
            p->who_at = (p->who_at + 1u) % WHO_RING;
        }
        p->who[i] = *q;
        voice_ring_drop(&e->who);
    }
}

/* What voice_fx knows the transmitter of tx by. */
static uint64_t key_of(const playback_role *p, uint32_t tx)
{
    unsigned i;
    for (i = 0; i < WHO_RING; i++)
        if (p->who[i].tx == tx && p->who[i].session != 0)
            return p->who[i].session;
    return tx;
}

/* key: what it had when it timed out. */
static int was_ended(const playback_role *p, uint32_t tx, int64_t now, int *timed_out, uint64_t *key)
{
    unsigned i;
    *timed_out = 0;
    *key = 0;
    for (i = 0; i < ENDED; i++) {
        if (p->ended[i].tx == tx && now < p->ended[i].until) {
            if (!p->ended[i].timed_out)
                return 1;
            *timed_out = 1;
            *key = p->ended[i].key;
        }
    }
    return 0;
}

static void note_ended(playback_role *p, const voice_stream *s, int64_t now)
{
    ended_tx *t = &p->ended[p->ended_at];
    p->ended_at = (p->ended_at + 1u) % ENDED;
    t->tx = s->tx;
    t->until = now + ENDED_US;
    t->key = s->key;
    t->timed_out = s->jb.timed_out;
}

static int just_tuned(const playback_role *p, const voice_rx *rx, int64_t at)
{
    unsigned i;
    for (i = 0; i < rx->nheard && i < VOICE_HEARD_MAX; i++)
        if (rx->heard[i].radio < VOICE_RADIOS && p->tuned[rx->heard[i].radio] != 0 &&
            at - p->tuned[rx->heard[i].radio] < MIDDLE_US)
            return 1;
    return 0;
}

static voice_stream *stream_for(voice_engine *e, const voice_rx *rx, int64_t at)
{
    playback_role *p = &e->p;
    voice_stream *spare = NULL;
    uint64_t key = 0;
    int timed_out;
    unsigned i;
    for (i = 0; i < VOICE_STREAMS; i++) {
        voice_stream *s = &p->streams[i];
        if (s->live && s->tx == rx->tx)
            return s;
        if (!s->live && spare == NULL)
            spare = s;
    }
    if ((rx->flags & VOICE_F_END) != 0 || was_ended(p, rx->tx, at, &timed_out, &key))
        return NULL;
    if (spare == NULL) {
        p->counts.dropped++;
        return NULL;
    }
    voice_stream_start(spare, rx->tx, timed_out || just_tuned(p, rx, at));
    spare->key = key;
    i = (unsigned)(spare - p->streams);
    p->given[i] = p->gap[i] = 0;
    p->toc[i] = p->open[i] = 0;
    return spare;
}

static void take_arrivals(voice_engine *e, int64_t now)
{
    playback_role *p = &e->p;
    const rx_item *q;
    while ((q = voice_ring_front(&e->rx)) != NULL) {
        if (now - q->at > STALE_IN_US) {
            p->counts.dropped++;
        } else {
            voice_stream *s = stream_for(e, &q->p, q->at);
            if (s != NULL) {
                voice_jitter_put(&s->jb, &p->path, &p->counts, &q->p, q->at);
                if (!s->jb.any) /* nothing in it was any good */
                    s->live = 0;
            }
        }
        voice_ring_drop(&e->rx);
    }
}

/* ---- playback: radios and events ------------------------------------------------------ */

static void look_at_radios(voice_engine *e, int64_t now)
{
    playback_role *p = &e->p;
    unsigned r;
    for (r = 0; r < VOICE_RADIOS; r++) {
        uint32_t word = a32_load(&e->radio[r].word), freq = a32_load(&e->radio[r].freq);
        if (freq != p->freq[r]) {
            if (p->freq[r] != 0)
                p->valid[r] = now + (int64_t)a32_load(&e->rtt);
            p->tuned[r] = now;
        } else if ((word & W_RX) != 0 && (p->word[r] & W_RX) == 0) {
            p->tuned[r] = now;
        }
        p->freq[r] = freq;
        p->word[r] = word;
    }
}

/* Whether what arrived at `at` for this radio is to be heard. */
static int counts(const playback_role *p, unsigned radio, int64_t at)
{
    return radio < VOICE_RADIOS && (p->word[radio] & W_RX) != 0 && at >= p->valid[radio];
}

/* Tells which radios begin or end to hear s; mask: those that do now. */
static void tell_rx(voice_engine *e, voice_stream *s, uint32_t mask, int64_t now)
{
    playback_role *p = &e->p;
    uint32_t change = mask ^ s->on;
    unsigned r, i;
    for (r = 0; change != 0 && r < VOICE_RADIOS; r++) {
        voice_event ev;
        if ((change >> r & 1u) == 0)
            continue;
        change &= ~(1u << r);
        memset(&ev, 0, sizeof ev);
        ev.type = (mask >> r & 1u) != 0 ? VOICE_EV_RX_BEGIN : VOICE_EV_RX_END;
        ev.at = (uint64_t)now;
        ev.tx = s->tx;
        ev.radio = (uint8_t)r;
        ev.freq_khz = p->freq[r];
        ev.flags = s->flags;
        for (i = 0; i < s->nheard; i++)
            if (s->heard[i].radio == r)
                ev.quality = s->heard[i].quality;
        if (tell(&e->rx_ev, &ev) == 0)
            s->on ^= 1u << r; /* else again with the next block */
    }
}

static uint32_t heard_mask(const playback_role *p, const voice_stream *s)
{
    uint32_t mask = 0;
    unsigned i;
    for (i = 0; i < s->nheard; i++)
        if (counts(p, s->heard[i].radio, s->heard_at))
            mask |= 1u << s->heard[i].radio;
    return mask;
}

static void finish_stream(voice_engine *e, voice_stream *s, int64_t now)
{
    tell_rx(e, s, 0, now);
    note_ended(&e->p, s, now);
    s->live = 0;
}

static void publish(voice_engine *e, uint32_t rx)
{
    const playback_role *p = &e->p;
    const voice_counts *c = &p->counts;
    uint32_t streams = 0, concealed = 0;
    unsigned i;
    for (i = 0; i < VOICE_STREAMS; i++) {
        const voice_stream *s = &p->streams[i];
        concealed += s->concealed_ms;
        if (s->live) {
            streams++;
            if (s->sounding)
                a32_store(&e->st.delay, (uint32_t)(s->jb.delay > 0 ? s->jb.delay / 1000 : 0));
        }
    }
    a32_store(&e->st.rx, rx);
    a32_store(&e->st.streams, streams);
    a32_store(&e->st.jitter, p->path.jitter_us / 1000u);
    a32_store(&e->st.frames, c->frames);
    a32_store(&e->st.copies, c->copies);
    a32_store(&e->st.lost, c->lost);
    a32_store(&e->st.late, c->late);
    a32_store(&e->st.duplicate, c->duplicate);
    a32_store(&e->st.malformed, c->malformed);
    a32_store(&e->st.dropped, c->dropped);
    a32_store(&e->st.concealed, concealed);
}

/* ---- playback: sound ---------------------------------------------------------------------- */

/* The device's callbacks come early and late; what is heard goes on evenly.
 * p->clock follows the callbacks slowly, and p->ahead is how far they are
 * before it at most, lately. */
static void run_clock(voice_engine *e, size_t n, uint64_t now)
{
    playback_role *p = &e->p;
    double t = (double)now, off = t - p->clock, lead;
    unsigned i;
    if (p->clock <= 0.0 || off > CLOCK_JUMP_US || off < -CLOCK_JUMP_US) {
        int32_t ahead = (int32_t)((double)n * 1e6 / (double)VOICE_RATE);
        p->clock = t;
        for (i = 0; i < VOICE_STREAMS; i++) {
            voice_stream *s = &p->streams[i];
            if (s->live && s->jb.started)
                voice_jitter_skip(&s->jb, &p->counts, voice_jitter_target(&s->jb, &p->path, ahead), (int64_t)t);
        }
    } else {
        p->clock += off * 0.02;
    }
    lead = p->clock + (double)n * 1e6 / (double)VOICE_RATE - t;
    p->ahead -= p->ahead * 0.002;
    if (lead > p->ahead)
        p->ahead = lead;
    if (p->ahead > 200000.0)
        p->ahead = 200000.0;
}

static void set_mixer(voice_engine *e, size_t n)
{
    playback_role *p = &e->p;
    uint32_t sending = a32_load(&e->half_duplex) != 0 ? keyed(e, a32_load(&e->ptt)) : 0;
    unsigned r;
    for (r = 0; r < VOICE_RADIOS; r++) {
        uint32_t w = p->word[r];
        voice_mix_radio m;
        m.rx = (uint8_t)((w & W_RX) != 0);
        m.muted = (uint8_t)((w & W_MUTE) != 0 || (sending >> r & 1u) != 0);
        m.speaker = (uint8_t)((w & W_SPEAKER) != 0);
        m.fx = (uint8_t)(w >> W_FX_SHIFT & 3u);
        m.gain = a32_load_f(&e->radio[r].volume);
        voice_mixer_set(p->mix, r, &m);
    }
    voice_mixer_begin(p->mix, n);
}

static int has_radio(const voice_heard *h, unsigned n, uint8_t radio)
{
    while (n > 0)
        if (h[--n].radio == radio)
            return 1;
    return 0;
}

/* s on its radios: x, n samples. Where it comes in later than it began, or
 * goes before it is over (a retune), it is faded over 5 ms. */
static void add_stream(playback_role *p, voice_stream *s, uint32_t mask, const float *x, size_t n)
{
    float y[VOICE_FRAME];
    voice_heard now[VOICE_HEARD_MAX];
    unsigned k, i, m = 0, fade = n < 240u ? (unsigned)n : 240u;
    int before = s->nadded > 0;
    for (k = 0; k < s->nheard; k++) {
        if ((mask >> (s->heard[k].radio & 31u) & 1u) == 0)
            continue;
        now[m++] = s->heard[k];
        if (before && !has_radio(s->added, s->nadded, s->heard[k].radio)) {
            memcpy(y, x, n * sizeof *y);
            for (i = 0; i < fade; i++)
                y[i] *= (float)(int)i / (float)(int)fade;
            voice_mixer_add(p->mix, s->heard[k].radio, y, s->heard[k].quality, s->key);
        } else {
            voice_mixer_add(p->mix, s->heard[k].radio, x, s->heard[k].quality, s->key);
        }
    }
    for (k = 0; k < s->nadded; k++) {
        if (has_radio(now, m, s->added[k].radio))
            continue;
        memset(y, 0, n * sizeof *y);
        for (i = 0; i < fade; i++)
            y[i] = x[i] * (float)(int)(fade - i) / (float)(int)fade;
        voice_mixer_add(p->mix, s->added[k].radio, y, s->added[k].quality, s->key);
    }
    memcpy(s->added, now, m * sizeof *now);
    s->nadded = (uint8_t)m;
}

static void list_stream(playback_role *p, const voice_stream *s, int over)
{
    unsigned k, i;
    for (k = 0; k < s->nadded; k++) {
        heard_on *h = &p->list[s->added[k].radio];
        uint8_t flags = (uint8_t)(s->flags & VOICE_F_COUPLED);
        for (i = 0; i < h->n && h->t[i].tx != s->tx; i++)
            ;
        if (i == VOICE_HEARD_MAX)
            continue;
        if (i == h->n) {
            h->n++;
            flags |= VOICE_F_BEGIN;
        } else if ((h->t[i].flags & VOICE_F_END) != 0) {
            flags |= VOICE_F_BEGIN; /* back again */
        }
        h->t[i].tx = s->tx;
        h->t[i].quality = s->added[k].quality;
        h->t[i].flags = (uint8_t)(flags | (over ? VOICE_F_END : 0u));
        h->seen[i] = 1;
    }
}

/* All transmissions into the mixer; x has room for n samples. */
static void hear_streams(voice_engine *e, float *x, size_t n, int64_t now)
{
    playback_role *p = &e->p;
    uint32_t rx = 0;
    unsigned i;
    for (i = 0; i < VOICE_STREAMS; i++) {
        voice_stream *s = &p->streams[i];
        uint32_t mask;
        int on;
        if (!s->live)
            continue;
        on = voice_stream_pull(s, &p->counts, voice_jitter_target(&s->jb, &p->path, (int32_t)p->ahead),
                               (int64_t)p->clock, x, n);
        mask = s->sounding ? heard_mask(p, s) : 0;
        if (mask != 0 && s->key == 0)
            s->key = key_of(p, s->tx);
        add_stream(p, s, mask, x, n);
        if (e->cfg.mode == VOICE_MODE_RADIOS)
            list_stream(p, s, !on);
        if (on)
            tell_rx(e, s, mask, now);
        else
            finish_stream(e, s, now);
        rx |= s->on;
    }
    p->rx = rx;
    p->clock += (double)n * 1e6 / (double)VOICE_RATE;
}

static void play_block(voice_engine *e, float *headset, float *speaker, size_t n, int64_t now)
{
    float x[BLOCK], tone;
    set_mixer(e, n);
    hear_streams(e, x, n, now);
    memset(x, 0, n * sizeof *x);
    tone = a32_load_f(&e->sidetone);
    if (tone <= 0.0f)
        tone = 1.0f; /* nothing comes then but for the microphone test */
    voice_bridge_mix(&e->side, x, n, tone);
    voice_mixer_end(e->p.mix, x, a32_load_f(&e->headset), a32_load_f(&e->spk), headset, speaker);
}

void voice_engine_play(voice_engine *e, float *headset, float *speaker, size_t n, uint64_t now)
{
    playback_role *p = &e->p;
    float hs[BLOCK], sp[BLOCK], peak[2] = {0.0f, 0.0f};
    size_t done, k, i;
    if (e->cfg.mode != VOICE_MODE_PCM || n == 0) {
        memset(headset, 0, n * sizeof *headset);
        if (speaker != NULL)
            memset(speaker, 0, n * sizeof *speaker);
        return;
    }
    take_arrivals(e, (int64_t)now);
    take_talkers(e);
    look_at_radios(e, (int64_t)now);
    run_clock(e, n, now);
    for (done = 0; done < n; done += k) {
        float a, b;
        k = n - done < BLOCK ? n - done : BLOCK;
        play_block(e, hs, sp, k, (int64_t)now);
        a = voice_peak(hs, k);
        b = voice_peak(sp, k);
        peak[0] = a > peak[0] ? a : peak[0];
        peak[1] = b > peak[1] ? b : peak[1];
        for (i = 0; i < k; i++)
            headset[done + i] = hs[i];
        if (e->cfg.split)
            voice_bridge_write(&e->speaker, sp, k);
        else if (speaker != NULL)
            memcpy(speaker + done, sp, k * sizeof *speaker);
    }
    if (e->cfg.split && speaker != NULL)
        memset(speaker, 0, n * sizeof *speaker);
    for (i = 0; i < 2; i++) {
        p->level[i] = falling(p->level[i], peak[i], n);
        a32_store_f(&e->st.level[i], p->level[i]);
    }
    publish(e, p->rx);
}

void voice_engine_play_speaker(voice_engine *e, float *out, size_t n)
{
    memset(out, 0, n * sizeof *out);
    if (e->cfg.mode == VOICE_MODE_PCM && e->cfg.split)
        voice_bridge_mix(&e->speaker, out, n, 1.0f);
}

/* ---- radios one by one -------------------------------------------------------------------- */

/* Those not seen in this block have ended, and those that had are gone; but
 * the last one stays while the radio is open. */
static void settle_list(heard_on *h, voice_radio_out *o)
{
    unsigned i, n = 0, last = VOICE_HEARD_MAX;
    voice_talker keep;
    memset(&keep, 0, sizeof keep);
    for (i = 0; i < h->n; i++) {
        voice_talker t = h->t[i];
        int over = (t.flags & VOICE_F_END) != 0;
        if (!h->seen[i] && over) {
            last = i;
            keep = t;
            continue;
        }
        if (!h->seen[i])
            t.flags = (uint8_t)((t.flags & VOICE_F_COUPLED) | VOICE_F_END);
        h->t[n++] = t;
    }
    h->quiet = (uint8_t)(n > 0 ? 0 : h->quiet < 255u ? h->quiet + 1u : 255u);
    if (n == 0 && last < VOICE_HEARD_MAX && h->quiet <= VOICE_FX_TAIL / VOICE_FRAME) {
        keep.flags &= (uint8_t)~VOICE_F_BEGIN;
        h->t[n++] = keep;
    }
    h->n = (uint8_t)n;
    memset(h->seen, 0, sizeof h->seen);
    o->nstreams = h->n;
    memcpy(o->stream, h->t, sizeof o->stream);
}

int voice_engine_radios(voice_engine *e, void (*out)(void *ud, const voice_radio_out *r), void *ud, uint64_t now)
{
    playback_role *p = &e->p;
    float x[VOICE_FRAME];
    unsigned r;
    int n = 0;
    if (e->cfg.mode != VOICE_MODE_RADIOS)
        return 0;
    take_arrivals(e, (int64_t)now);
    take_talkers(e);
    look_at_radios(e, (int64_t)now);
    run_clock(e, VOICE_FRAME, now);
    set_mixer(e, VOICE_FRAME);
    hear_streams(e, x, VOICE_FRAME, (int64_t)now);
    for (r = 0; r < VOICE_RADIOS; r++) {
        int is = voice_mixer_radio(p->mix, r, p->out.pcm);
        settle_list(&p->list[r], &p->out);
        if (is == VOICE_MIX_SHUT) {
            p->list[r].n = 0;
            continue;
        }
        p->out.radio = (uint8_t)r;
        p->out.first = (uint8_t)!p->radio_open[r];
        p->out.last = (uint8_t)(is == VOICE_MIX_LAST);
        p->radio_open[r] = (uint8_t)(is == VOICE_MIX_OPEN);
        if (p->out.last)
            p->list[r].n = 0;
        out(ud, &p->out);
        n++;
    }
    publish(e, p->rx);
    return n;
}

/* ---- pass-through ------------------------------------------------------------------------- */

/* What tells an Opus decoder of a lost frame: the first byte of the one before
 * it, for one frame, and no frame. */
static void stand_in(voice_frame *f, uint8_t toc)
{
    f->opus[0] = (uint8_t)(toc & 0xfcu);
    f->len = 1;
}

/* The radios of s that count now, into f. */
static uint32_t heard_now(const playback_role *p, const voice_stream *s, voice_frame *f)
{
    uint32_t mask = heard_mask(p, s);
    unsigned i;
    f->nheard = 0;
    for (i = 0; i < s->nheard; i++)
        if ((mask >> (s->heard[i].radio & 31u) & 1u) != 0)
            f->heard[f->nheard++] = s->heard[i];
    return mask;
}

/* The client's engine has begun on it and has to be told that it ends. */
static int give_end(voice_engine *e, unsigned i, voice_frame *f)
{
    playback_role *p = &e->p;
    f->flags = (uint8_t)(VOICE_F_END | (p->streams[i].flags & VOICE_F_COUPLED));
    f->n = p->given[i];
    f->lost = p->gap[i];
    f->nheard = p->streams[i].nheard;
    memcpy(f->heard, p->streams[i].heard, sizeof f->heard);
    stand_in(f, p->toc[i]);
    p->open[i] = 0;
    return 1;
}

/* 1: f is filled. 0: nothing now, *wait says for how long. -1: ask again. */
static int next_of(voice_engine *e, unsigned i, voice_frame *f, int64_t now, int64_t *wait)
{
    playback_role *p = &e->p;
    voice_stream *s = &p->streams[i];
    voice_step st = voice_jitter_take(&s->jb, &p->counts, (int32_t)e->cfg.hold_ms * 1000, now);
    uint32_t mask;
    int open = p->open[i];

    memset(f, 0, offsetof(voice_frame, opus));
    f->tx = s->tx;
    switch (st.what) {
    case VOICE_PLAY:
        s->flags = st.slot->flags;
        s->nheard = st.slot->nheard;
        memcpy(s->heard, st.slot->heard, sizeof s->heard);
        s->heard_at = st.slot->at;
        s->sounding = 1;
        mask = heard_now(p, s, f);
        tell_rx(e, s, mask, now);
        f->n = p->given[i]++;
        f->lost = p->gap[i];
        p->gap[i] = 0;
        if (mask == 0) /* on no radio any more */
            return open ? give_end(e, i, f) : -1;
        f->flags = (uint8_t)(st.slot->flags & VOICE_F_COUPLED);
        f->len = st.slot->len;
        memcpy(f->opus, st.slot->opus, st.slot->len);
        p->toc[i] = st.slot->opus[0];
        p->open[i] = 1;
        return 1;
    case VOICE_LOST:
        f->n = p->given[i]++;
        p->gap[i]++;
        if (!e->cfg.stand_ins || !open || p->gap[i] > 3u || heard_now(p, s, f) == 0)
            return -1;
        f->flags = VOICE_F_STAND_IN;
        stand_in(f, p->toc[i]);
        return 1;
    case VOICE_OVER:
        finish_stream(e, s, now);
        return open ? give_end(e, i, f) : -1;
    case VOICE_WAIT:
    case VOICE_LATE:
    default:
        *wait = st.us;
        return 0;
    }
}

int voice_engine_next(voice_engine *e, voice_frame *f, uint64_t now, uint64_t *due)
{
    playback_role *p = &e->p;
    int64_t least = -1;
    unsigned tried, i;
    uint32_t rx = 0;
    int got = 0;

    if (due != NULL)
        *due = VOICE_NEVER;
    if (e->cfg.mode != VOICE_MODE_OPUS)
        return 0;
    take_arrivals(e, (int64_t)now);
    take_talkers(e);
    look_at_radios(e, (int64_t)now);
    for (tried = 0; tried < VOICE_STREAMS && got <= 0; tried++) {
        int64_t wait = -1;
        i = (p->turn + tried) % VOICE_STREAMS;
        got = 0;
        while (p->streams[i].live) {
            if (p->streams[i].sounding) { /* a retune is told at once: the server sends nothing more */
                uint32_t mask = heard_mask(p, &p->streams[i]);
                tell_rx(e, &p->streams[i], mask, (int64_t)now);
                if (mask == 0 && p->open[i]) {
                    memset(f, 0, offsetof(voice_frame, opus));
                    f->tx = p->streams[i].tx;
                    got = give_end(e, i, f);
                    break;
                }
            }
            if ((got = next_of(e, i, f, (int64_t)now, &wait)) >= 0)
                break;
        }
        if (got == 0 && wait >= 0 && (least < 0 || wait < least))
            least = wait;
        if (got > 0)
            p->turn = (i + 1u) % VOICE_STREAMS;
    }
    for (i = 0; i < VOICE_STREAMS; i++)
        if (p->streams[i].live)
            rx |= p->streams[i].on;
    publish(e, rx);
    if (got > 0) {
        if (due != NULL)
            *due = now;
        return 1;
    }
    if (due != NULL && least >= 0)
        *due = now + (uint64_t)least;
    return 0;
}

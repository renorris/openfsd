/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice: engine, session and the client's calls joined (see voice.h). */
#include "adapter/voice.h"

#include <stdlib.h>
#include <string.h>

#include "core/atomic.h"
#include "core/buf.h"
#include "core/thread.h"
#include "v2/opus.h"
#include "voice/codec.h"

#define FRAME_US 20000u
#define NAME_WAIT_US 60000u      /* a first frame and OA_EV_TALK wait this long for the callsign */
#define LOOK_US 20000u           /* events are looked for this often while somebody is heard */
#define HEARD_US 1000000u        /* for this long after the last datagram */
#define SLOW_US 500000u          /* round trip, copies, loss */
#define OWN_AGAIN_US 2000000u    /* another program has voice: try again */
#define LET_GO_US 50000u         /* the thread that reads the keys of the settings has let go of them by then */
#define PAUSE_US 200000u         /* no frame of the client's for so long: it stopped talking */

/* oa_voice_send: this much of a head start goes at once (an engine that gives
 * 40 or 60 ms in one go), the rest waits here: the server allows bursts of 25,
 * but those are for what the network and stalls hold back. */
#define AHEAD_US 60000u
#define OUT_MAX 250u             /* 5 s */

#define TALKERS 64u              /* names of transmissions */
#define OLD_US 1000000u          /* the last frames of who was heard keep the name for so long */
#define HEARINGS 64u             /* transmissions times radios */
#define RAW_TX VOICE_STREAMS
#define RAW_MAX 64u              /* frames that wait for a name */
#define BEHIND_US 100000u        /* RENDERED: the client did not ask for so long: do not make up for it */
#define LOSS_SLOTS 10u

typedef struct {
    uint32_t tx;                 /* 0: unused */
    uint64_t sid;                /* 0: nobody said yet */
    int known;
    int old;                     /* of a connection that is gone: another server counts anew */
    uint64_t used;               /* when it was heard last */
    oa_peer who;
} talker;

typedef struct {
    uint32_t tx, freq_khz;
    uint8_t radio, quality;
    uint8_t told;                /* 1: without a name, 2: with it */
    uint8_t over;
    uint64_t since;
} hearing;

typedef struct {
    uint32_t radios;
    uint16_t len;
    uint8_t last;
    uint8_t opus[VOICE_OPUS_MAX];
} out_frame;

typedef struct {
    uint32_t tx;                 /* 0: unused */
    uint32_t base;               /* seq of its frame 0 */
    uint64_t since;
    uint8_t begun;
} raw_tx;

typedef struct {
    uint8_t radio, first, last, n;
    uint16_t len;
    voice_talker t[VOICE_HEARD_MAX];
} ready_frame;

typedef struct {
    uint8_t *data;               /* framed as in LOOP_PUT */
    size_t n;
    uint32_t freq_khz;
    uint8_t nsites, site[OA_SITES];
    uint8_t fresh;               /* the client core does not have it (or that it is gone) yet */
} recording;

struct avoice {
    avoice_config cfg;

    /* the gate: enter() */
    a32 open, users;
    a32 run;                     /* counts avoice_open */

    /* set before the gate opens */
    voice_engine *e;
    int mode, receive, format, client_ptt;
    int32_t bitrate;

    /* atomics */
    a32 key_client, key_set;     /* keys, as VOICE_PTT_ALL or radios */
    a32 finishing, quiet;
    a32 allow;                   /* the server takes voice from us now */
    a32 pcm;                     /* the mode is OA_VOICE_PCM */
    a32 cut;                     /* it was too long: not before the key was up */
    a32 freq[OA_RADIOS];         /* as oa_set_radios has them */
    a32 wants;                   /* counts changes of what lies under mu */

    mutex_t mu;                  /* held only to copy */
    oa_radios radios;
    v2_site_set sites;
    int sites_fresh;
    recording loop[OA_LOOPS];
    avoice_settings set;
    int unfocused;
    talker who[TALKERS];
    hearing on[HEARINGS];
    unsigned non;
    oa_voice_status pub;         /* what does not come from the engine */
    avoice_needs needs;

    /* the client's own frames */
    mutex_t send_mu;
    out_frame *out;              /* OUT_MAX of them */
    unsigned out_at, nout;
    uint64_t pace;               /* when the frame after the last one would be due */
    uint64_t sent_at;            /* the client gave the last one; 0: it does not talk */

    /* whoever calls avoice_next */
    raw_tx raw[RAW_TX];
    voice_frame *held;           /* RAW_MAX of them */
    uint8_t order[RAW_MAX];
    unsigned nheld;
    uint32_t high;               /* the highest seq given */
    voice_encoder *enc[OA_RADIOS];
    uint32_t seq[OA_RADIOS];
    ready_frame ready[OA_RADIOS];
    unsigned nready, ready_at;
    uint8_t *ready_mem;          /* kept until the end: the client may still play the last frame */
    size_t ready_size;           /* of one frame's data */
    uint64_t tick_at;
    voice_frame raw_out;

    /* the library's thread */
    struct {
        v2c *c;
        int fresh;               /* c was told nothing */
        uint32_t run, wants;
        int live, own;
        int own_asked;           /* somebody may have it: not known yet */
        int own_other;           /* somebody had it when last known */
        uint32_t cid;            /* whose lock is held */
        uint64_t own_at, slow_at, heard_at;
        int was_online, barred;
        uint64_t free_at;        /* no longer barred: keys count from then on */
        int said;                /* V2_VOICE_* of the last poll */
        int transmitting;
        /* OA_EV_VOICE told last */
        int told, told_problems;
        char told_text[sizeof ((oa_voice_status *)0)->text];
        int problems;
        char problem[sizeof ((oa_voice_status *)0)->text];
        uint32_t frames, lost, slot_frames[LOSS_SLOTS], slot_lost[LOSS_SLOTS];
        unsigned slot;
        voice_conf fx;           /* its two switches for effects count */
    } n;
};

/* ---- the gate ---------------------------------------------------------------------- */

/* Both sides change one atomic and then look at the other with a change too,
 * so one of them sees the other (core/atomic.h). */
static int enter(avoice *av)
{
    (void)a32_add(&av->users, 1u);
    if (a32_add(&av->open, 0u) != 0)
        return 1;
    (void)a32_add(&av->users, (uint32_t)-1);
    return 0;
}

static void leave(avoice *av) { (void)a32_add(&av->users, (uint32_t)-1); }

static void poke(avoice *av)
{
    if (av->cfg.poke != NULL)
        av->cfg.poke(av->cfg.ud);
}

static void copy_text(char *dst, size_t cap, const char *src)
{
    size_t n = src != NULL ? strlen(src) : 0u;
    if (n >= cap)
        n = cap - 1u;
    memset(dst, 0, cap);
    if (n)
        memcpy(dst, src, n);
}

/* How much of the caller's struct there is (see "ABI" in adapter.h). */
static size_t theirs(uint32_t size, size_t ours) { return size == 0 || size > ours ? ours : size; }

/* ---- life ---------------------------------------------------------------------------- */

static void default_settings(avoice_settings *s)
{
    memset(s, 0, sizeof *s);
    voice_settings_defaults(&s->engine);
    s->effects = s->hf_squelch = 1;
}

avoice *avoice_new(const avoice_config *cfg)
{
    avoice *av = calloc(1, sizeof *av);
    if (av == NULL)
        return NULL;
    av->cfg = *cfg;
    mutex_init(&av->mu);
    mutex_init(&av->send_mu);
    default_settings(&av->set);
    av->pub.offered = -1;
    a32_store(&av->quiet, 1);
    return av;
}

void avoice_free(avoice *av)
{
    unsigned i;
    if (av == NULL)
        return;
    avoice_close(av);
    for (i = 0; i < OA_LOOPS; i++)
        free(av->loop[i].data);
    free(av->ready_mem);
    mutex_destroy(&av->mu);
    mutex_destroy(&av->send_mu);
    free(av);
}

static void free_run(avoice *av)
{
    unsigned i;
    voice_engine_free(av->e);
    av->e = NULL;
    free(av->out);
    av->out = NULL;
    free(av->held);
    av->held = NULL;
    for (i = 0; i < OA_RADIOS; i++) {
        voice_encoder_free(av->enc[i]);
        av->enc[i] = NULL;
    }
    av->mode = 0;
}

static const char *check_config(const oa_voice_config *c)
{
    if (c->mode != OA_VOICE_OPUS && c->mode != OA_VOICE_DEVICES && c->mode != OA_VOICE_PCM)
        return "voice: no such mode";
    if (c->mode == OA_VOICE_OPUS) {
        if (c->receive != OA_RECEIVE_RENDERED && c->receive != OA_RECEIVE_RAW)
            return "voice: no such way to receive";
        if (c->format != OA_SOUND_OPUS && c->format != OA_SOUND_F32 && c->format != OA_SOUND_S16)
            return "voice: no such format";
        if (c->bitrate != 0 && (c->bitrate < 64000 || c->bitrate > 256000))
            return "voice: the bit rate is not between 64000 and 256000";
    }
    return NULL;
}

const char *avoice_open(avoice *av, const oa_voice_config *in)
{
    oa_voice_config c;
    voice_config vc;
    const char *why;
    unsigned i;
    int raw;
    memset(&c, 0, sizeof c);
    if (in == NULL)
        return "voice: no configuration";
    memcpy(&c, in, theirs(in->size, sizeof c));
    if (av->e != NULL)
        return "voice: started already";
    if ((why = check_config(&c)) != NULL)
        return why;
    raw = c.mode == OA_VOICE_OPUS && c.receive == OA_RECEIVE_RAW;
    voice_config_defaults(&vc);
    vc.mode = c.mode != OA_VOICE_OPUS ? VOICE_MODE_PCM : raw ? VOICE_MODE_OPUS : VOICE_MODE_RADIOS;
    vc.stand_ins = (uint8_t)(raw && c.stand_ins != 0);
    av->e = voice_engine_new(&vc);
    if (c.mode == OA_VOICE_OPUS) {
        av->out = calloc(OUT_MAX, sizeof *av->out);
        av->ready_size = c.format == OA_SOUND_F32   ? OA_SOUND_SAMPLES * sizeof(float)
                         : c.format == OA_SOUND_S16 ? OA_SOUND_SAMPLES * sizeof(int16_t)
                                                    : VOICE_LOCAL_MAX;
        if (raw)
            av->held = calloc(RAW_MAX, sizeof *av->held);
        else if (av->ready_mem == NULL)
            av->ready_mem = calloc(OA_RADIOS, OA_SOUND_SAMPLES * sizeof(float));
    }
    if (av->e == NULL ||
        (c.mode == OA_VOICE_OPUS && (av->out == NULL || (raw ? av->held == NULL : av->ready_mem == NULL)))) {
        free_run(av);
        return "out of memory";
    }
    av->mode = c.mode;
    av->receive = c.receive;
    av->format = raw ? OA_SOUND_OPUS : c.format;
    av->bitrate = c.bitrate != 0 ? c.bitrate : VOICE_LOCAL_BITRATE;
    av->client_ptt = c.client_ptt != 0;
    memset(av->raw, 0, sizeof av->raw);
    memset(av->seq, 0, sizeof av->seq);
    for (i = 0; i < RAW_MAX; i++)
        av->order[i] = (uint8_t)i;
    av->nheld = av->nready = av->ready_at = 0;
    av->high = 0;
    av->tick_at = 0;
    av->out_at = av->nout = 0;
    av->pace = av->sent_at = 0;
    a32_store(&av->key_client, 0);
    a32_store(&av->key_set, 0);
    a32_store(&av->finishing, 0);
    a32_store(&av->quiet, 1);
    a32_store(&av->allow, 0);
    a32_store(&av->cut, 0);
    voice_engine_allow(av->e, 0); /* until the server says that it may */
    mutex_lock(&av->mu);
    av->pub.state = OA_VOICE_OFFLINE;
    memset(av->who, 0, sizeof av->who);
    mutex_unlock(&av->mu);
    a32_store(&av->pcm, (uint32_t)(c.mode == OA_VOICE_PCM));
    (void)a32_add(&av->run, 1u);
    (void)a32_swap(&av->open, 1u);
    poke(av);
    return NULL;
}

int avoice_is_open(const avoice *av) { return a32_load(&av->open) != 0; }

/* The radios keyed by whoever; also from sound callbacks. */
static void press(avoice *av)
{
    uint32_t r = a32_load(&av->key_client) | a32_load(&av->key_set);
    voice_engine_ptt(av->e, a32_load(&av->finishing) != 0 ? 0u : r);
}

void avoice_finish(avoice *av)
{
    if (!enter(av))
        return;
    a32_store(&av->quiet, 0);
    (void)a32_swap(&av->finishing, 1u);
    press(av);
    leave(av);
    poke(av);
}

int avoice_quiet(const avoice *av) { return a32_load(&av->quiet) != 0; }

void avoice_shut(avoice *av)
{
    (void)a32_swap(&av->open, 0u);
    poke(av);
}

void avoice_close(avoice *av)
{
    avoice_shut(av);
    while (a32_add(&av->users, 0u) != 0)
        thread_sleep_ms(1);
    if (av->e == NULL)
        return;
    free_run(av);
    mutex_lock(&av->mu);
    av->pub.state = OA_VOICE_STOPPED;
    av->pub.problems = 0;
    copy_text(av->pub.text, sizeof av->pub.text, "");
    memset(&av->needs, 0, offsetof(avoice_needs, lost));
    mutex_unlock(&av->mu);
}

/* ---- what the client wants ------------------------------------------------------------- */

static void changed(avoice *av)
{
    (void)a32_add(&av->wants, 1u);
    poke(av);
}

void avoice_set(avoice *av, const avoice_settings *s)
{
    mutex_lock(&av->mu);
    av->set = *s;
    mutex_unlock(&av->mu);
    changed(av);
}

void avoice_focus(avoice *av, int in_front)
{
    mutex_lock(&av->mu);
    av->unfocused = !in_front;
    mutex_unlock(&av->mu);
    changed(av);
}

static int is_off(const oa_radio *r) { return r->rx == 0 && r->tx == 0; }

/* The radios that are switched on, as the server is told. */
static size_t for_server(const oa_radios *r, v2c_radio *out)
{
    size_t i, k = 0;
    for (i = 0; i < r->n; i++) {
        const oa_radio *q = &r->radio[i];
        if (is_off(q))
            continue;
        memset(&out[k], 0, sizeof out[k]);
        out[k].index = (uint8_t)q->index;
        out[k].flags = (uint8_t)((q->rx ? V2_RADIO_RX : 0u) | (q->tx ? V2_RADIO_TX : 0u));
        out[k].group = (uint8_t)q->group;
        out[k].freq_khz = q->freq_khz;
        out[k].nsites = (uint8_t)q->nsites;
        memcpy(out[k].site, q->site, q->nsites);
        k++;
    }
    return k;
}

int avoice_radios(avoice *av, const oa_radios *in)
{
    oa_radios r;
    v2c_radio *w;
    v2_msg m;
    uint32_t seen = 0;
    size_t i, n;
    int ok = 1;
    memset(&r, 0, sizeof r);
    memcpy(&r, in, theirs(in->size, sizeof r));
    r.size = sizeof r;
    if (r.n > OA_RADIOS)
        return -1;
    for (i = 0; i < r.n; i++) {
        const oa_radio *q = &r.radio[i];
        if (q->index < 0 || q->index >= (int32_t)OA_RADIOS || (seen >> q->index & 1u) != 0 || q->group < 0 ||
            q->group > (int32_t)V2_MAX_RADIOS || q->nsites > OA_SITES || !(q->volume >= 0.0f && q->volume <= 4.0f))
            return -1;
        seen |= 1u << q->index;
    }
    w = malloc(OA_RADIOS * sizeof *w);
    if (w == NULL)
        return -1;
    n = for_server(&r, w);
    v2_msg_init(&m, V2_MSG_RADIO_SET);
    m.u.radio_set.count = (uint8_t)n;
    for (i = 0; i < n; i++) {
        m.u.radio_set.r[i].index = w[i].index;
        m.u.radio_set.r[i].flags = w[i].flags;
        m.u.radio_set.r[i].group = w[i].group;
        m.u.radio_set.r[i].freq_khz = w[i].freq_khz;
        m.u.radio_set.r[i].sites = slice_make((const char *)w[i].site, w[i].nsites);
    }
    ok = v2_msg_check(&m, NULL) == V2_MSG_OK;
    free(w);
    if (!ok)
        return -1;
    mutex_lock(&av->mu);
    av->radios = r;
    mutex_unlock(&av->mu);
    for (i = 0; i < OA_RADIOS; i++)
        if ((seen >> i & 1u) == 0)
            a32_store(&av->freq[i], 0);
    for (i = 0; i < r.n; i++)
        a32_store(&av->freq[r.radio[i].index], is_off(&r.radio[i]) ? 0u : r.radio[i].freq_khz);
    changed(av);
    return 0;
}

/* Degrees, to the nearest 1e-7; 0 or -1. */
static int e7(double deg, double max, int32_t *out)
{
    if (!(deg >= -max && deg <= max))
        return -1;
    *out = (int32_t)(deg * 1e7 + (deg < 0.0 ? -0.5 : 0.5));
    return 0;
}

int avoice_sites(avoice *av, const oa_sites *in)
{
    oa_sites s;
    v2_msg m;
    size_t i;
    memset(&s, 0, sizeof s);
    memcpy(&s, in, theirs(in->size, sizeof s));
    if (s.n > OA_SITES)
        return -1;
    v2_msg_init(&m, V2_MSG_SITE_SET);
    m.u.site_set.count = (uint8_t)s.n;
    for (i = 0; i < s.n; i++) {
        v2_site *o = &m.u.site_set.s[i];
        if (s.site[i].id > 255u || e7(s.site[i].lat, 90.0, &o->lat_e7) != 0 ||
            e7(s.site[i].lon, 180.0, &o->lon_e7) != 0 ||
            !(s.site[i].height_ft >= -10000.0 && s.site[i].height_ft <= 1e6))
            return -1;
        o->id = (uint8_t)s.site[i].id;
        o->height_ft = (int32_t)s.site[i].height_ft;
        o->ref = s.site[i].above_ground ? V2_SITE_AGL : V2_SITE_MSL;
    }
    if (v2_msg_check(&m, NULL) != V2_MSG_OK)
        return -1;
    mutex_lock(&av->mu);
    av->sites = m.u.site_set;
    av->sites_fresh = 1;
    mutex_unlock(&av->mu);
    changed(av);
    return 0;
}

/* The packets, and the pause as packets without sound; padding is taken off. */
static int frame_recording(const oa_recording *r, buf *b)
{
    uint8_t one[VOICE_OPUS_MAX], toc = 0;
    size_t at = 0, i, n;
    if (r->npackets == 0 || r->npackets > V2_LOOP_MAX || r->data == NULL || r->len == NULL || r->pause_ms > 10000u)
        return -1;
    for (i = 0; i < r->npackets; i++) {
        n = v2_opus_unpad(slice_make((const char *)r->data + at, r->len[i]), one, sizeof one);
        if (n == 0 || !voice_packet_ok(one, n) || v2_voice_rec_put(b, slice_make((const char *)one, n)) != 0)
            return -1;
        toc = one[0];
        at += r->len[i];
    }
    toc &= 0xfcu;
    for (i = 0; i < (r->pause_ms + 19u) / 20u; i++)
        if (v2_voice_rec_put(b, slice_make((const char *)&toc, 1)) != 0)
            return -1;
    return b->err ? -1 : 0;
}

int avoice_loop(avoice *av, int nth, const oa_recording *in)
{
    oa_recording r;
    recording *l;
    uint8_t *data = NULL;
    size_t n = 0;
    if (nth < 0 || nth >= (int)OA_LOOPS)
        return -1;
    memset(&r, 0, sizeof r);
    if (in != NULL) {
        buf b;
        int ok;
        v2_msg m;
        memcpy(&r, in, theirs(in->size, sizeof r));
        if (r.nsites > OA_SITES)
            return -1;
        buf_init(&b, V2_LOOP_MAX);
        ok = frame_recording(&r, &b) == 0;
        if (ok) {
            v2_msg_init(&m, V2_MSG_LOOP_PUT);
            m.u.loop_put.loop = (uint8_t)nth;
            m.u.loop_put.freq_khz = r.freq_khz;
            m.u.loop_put.sites = slice_make((const char *)r.site, r.nsites);
            m.u.loop_put.total = (uint32_t)b.len;
            m.u.loop_put.data = slice_make(b.p, b.len < V2_LOOP_CHUNK_MAX ? b.len : V2_LOOP_CHUNK_MAX);
            ok = v2_msg_check(&m, NULL) == V2_MSG_OK && (data = malloc(b.len)) != NULL;
        }
        if (ok) {
            memcpy(data, b.p, b.len);
            n = b.len;
        }
        buf_free(&b);
        if (!ok)
            return -1;
    }
    mutex_lock(&av->mu);
    l = &av->loop[nth];
    free(l->data);
    l->data = data;
    l->n = n;
    l->freq_khz = r.freq_khz;
    l->nsites = (uint8_t)r.nsites;
    memcpy(l->site, r.site, sizeof l->site);
    l->fresh = 1;
    mutex_unlock(&av->mu);
    changed(av);
    return 0;
}

/* ---- settings ----------------------------------------------------------------------------- */

void avoice_settings_conf(const voice_conf *c, avoice_settings *out)
{
    unsigned i;
    default_settings(out);
    voice_conf_settings(c, &out->engine);
    out->latency = c->latency;
    out->effects = c->effects;
    out->hf_squelch = c->hf_squelch;
    out->mute_unfocused = c->mute_unfocused;
    for (i = 0; i < AUDIO_STREAMS; i++)
        memcpy(out->dev[i], c->dev[i].id, sizeof out->dev[i]);
    out->nptt = c->nptt;
    memcpy(out->ptt, c->ptt, sizeof out->ptt);
}

/* As audio_select takes it. */
static int device_id(const char *id, char out[AUDIO_ID_MAX])
{
    size_t i, n = id != NULL ? strlen(id) : 0u;
    if (n >= AUDIO_ID_MAX)
        return -1;
    for (i = 0; i < n; i++)
        if (id[i] <= 0x20 || id[i] >= 0x7f || id[i] == ';' || id[i] == '"')
            return -1;
    memset(out, 0, AUDIO_ID_MAX);
    if (n)
        memcpy(out, id, n);
    return 0;
}

static int in_range(float v, float max) { return v >= 0.0f && v <= max; }

/* The bindings, all of them good, or -1. */
static int bindings(const char *text, avoice_settings *out)
{
    slice s = slice_cstr(text != NULL ? text : "");
    size_t i, asked = 0;
    int any = 0;
    for (i = 0; i <= s.n; i++) {
        if (i == s.n || s.p[i] == ';') {
            asked += (size_t)any;
            any = 0;
        } else if (s.p[i] != ' ') {
            any = 1;
        }
    }
    if (asked > PTT_BINDINGS_MAX)
        return -1;
    out->nptt = ptt_parse_list(s, out->ptt, PTT_BINDINGS_MAX);
    return out->nptt == asked ? 0 : -1;
}

int avoice_settings_abi(const oa_voice_settings *in, avoice_settings *out)
{
    oa_voice_settings s;
    memset(&s, 0, sizeof s);
    s.size = sizeof s;
    oa_voice_settings_init(&s);
    memcpy(&s, in, theirs(in->size, sizeof s));
    default_settings(out);
    if (!in_range(s.mic_volume, 16.0f) || !in_range(s.headset_volume, 4.0f) || !in_range(s.speaker_volume, 4.0f) ||
        !in_range(s.sidetone, 1.0f) || s.latency < OA_LATENCY_NORMAL || s.latency > OA_LATENCY_SAFE ||
        device_id(s.input, out->dev[AUDIO_INPUT]) != 0 || device_id(s.headset, out->dev[AUDIO_HEADSET]) != 0 ||
        device_id(s.speaker, out->dev[AUDIO_SPEAKER]) != 0 || bindings(s.ptt, out) != 0)
        return -1;
    out->engine.mic_gain = s.mic_volume;
    out->engine.headset_volume = s.headset_volume;
    out->engine.speaker_volume = s.speaker_volume;
    out->engine.sidetone = s.sidetone;
    out->engine.agc = s.auto_gain != 0;
    out->engine.listen = s.listen != 0;
    out->latency = (uint8_t)s.latency;
    out->effects = s.effects != 0;
    out->hf_squelch = s.hf_squelch != 0;
    return 0;
}

void oa_voice_settings_init(oa_voice_settings *out)
{
    oa_voice_settings s;
    size_t n = theirs(out->size, sizeof s);
    memset(&s, 0, sizeof s);
    s.size = (uint32_t)n;
    s.mic_volume = s.headset_volume = s.speaker_volume = 1.0f;
    s.auto_gain = s.effects = s.hf_squelch = 1;
    memcpy(out, &s, n);
}

/* ---- keys and samples ------------------------------------------------------------------------ */

void avoice_ptt(avoice *av, uint32_t radios, int on)
{
    if (!enter(av))
        return;
    if (av->mode != OA_VOICE_OPUS) {
        (void)a32_swap(&av->key_client, !on ? 0u : radios != 0 ? radios : VOICE_PTT_ALL);
        press(av);
        poke(av); /* released: a cut one may transmit again */
    }
    leave(av);
}

void avoice_keys(avoice *av, uint32_t radios)
{
    if (!enter(av))
        return;
    if (!av->client_ptt && av->mode != OA_VOICE_OPUS) {
        uint32_t was = a32_swap(&av->key_set, radios);
        press(av);
        if (was != radios)
            poke(av);
    }
    leave(av);
}

void avoice_capture(avoice *av, const float *pcm, size_t n, uint64_t now)
{
    int made = 0;
    if (!enter(av))
        return;
    if (av->mode != OA_VOICE_OPUS)
        made = voice_engine_capture(av->e, pcm, n, now);
    leave(av);
    if (made > 0)
        poke(av);
}

void avoice_capture_gap(avoice *av)
{
    if (!enter(av))
        return;
    voice_engine_capture_gap(av->e);
    leave(av);
}

int avoice_talking(avoice *av)
{
    voice_status st;
    if (!enter(av))
        return 0;
    voice_engine_status(av->e, &st);
    leave(av);
    return st.tx != 0;
}

void avoice_play(avoice *av, float *headset, float *speaker, size_t n, uint64_t now)
{
    float sp[OA_SOUND_SAMPLES];
    size_t at, k, i;
    if (!enter(av)) {
        memset(headset, 0, n * sizeof *headset);
        if (speaker != NULL)
            memset(speaker, 0, n * sizeof *speaker);
        return;
    }
    for (at = 0; at < n; at += k) {
        k = n - at < OA_SOUND_SAMPLES ? n - at : OA_SOUND_SAMPLES;
        voice_engine_play(av->e, headset + at, sp, k, now);
        if (av->mode == OA_VOICE_OPUS)
            memset(sp, 0, sizeof sp);
        if (speaker != NULL)
            memcpy(speaker + at, sp, k * sizeof *sp);
        for (i = 0; speaker == NULL && i < k; i++) {
            float x = headset[at + i] + sp[i];
            headset[at + i] = x > 1.0f ? 1.0f : x < -1.0f ? -1.0f : x;
        }
    }
    leave(av);
}

/* oa_voice_put_pcm and oa_voice_get_pcm: in mode DEVICES these roles are the
 * voice thread's. */
void avoice_put(avoice *av, const float *pcm, size_t n, uint64_t now)
{
    if (a32_load(&av->pcm) != 0)
        avoice_capture(av, pcm, n, now);
}

void avoice_get(avoice *av, float *headset, float *speaker, size_t n, uint64_t now)
{
    if (a32_load(&av->pcm) != 0) {
        avoice_play(av, headset, speaker, n, now);
        return;
    }
    memset(headset, 0, n * sizeof *headset);
    if (speaker != NULL)
        memset(speaker, 0, n * sizeof *speaker);
}

/* ---- the client's own frames -------------------------------------------------------------------- */

/* One to the engine (send_mu is held). */
static int give(avoice *av, const out_frame *f, uint64_t now)
{
    int r = voice_engine_send(av->e, f->radios, f->opus, f->len, f->last, now);
    if (f->len > 0) {
        if (av->pace < now)
            av->pace = now;
        av->pace += FRAME_US;
    }
    return r;
}

static int in_pace(const avoice *av, uint64_t now) { return av->pace <= now + AHEAD_US; }

int avoice_send(avoice *av, uint32_t radios, const void *opus, size_t len, int last, uint64_t now)
{
    out_frame f;
    int r = -1, made = 0;
    memset(&f, 0, offsetof(out_frame, opus));
    if (len > 0) {
        size_t n = opus != NULL ? v2_opus_unpad(slice_make(opus, len), f.opus, sizeof f.opus) : 0u;
        if (n == 0 || !voice_packet_ok(f.opus, n))
            return -1;
        f.len = (uint16_t)n;
    } else if (!last) {
        return -1;
    }
    f.radios = radios;
    f.last = last != 0;
    if (!enter(av))
        return -1;
    if (av->mode == OA_VOICE_OPUS) {
        mutex_lock(&av->send_mu);
        if (a32_load(&av->allow) == 0 || a32_load(&av->finishing) != 0) {
            av->nout = 0;
            made = voice_engine_send(av->e, 0, NULL, 0, 1, now); /* ends what was going out */
            if (last)
                a32_store(&av->cut, 0);
        } else if (av->nout == 0 && in_pace(av, now)) {
            made = give(av, &f, now);
            r = made < 0 && f.len > 0 ? -1 : 0; /* nothing there to end is as good */
        } else if (av->nout < OUT_MAX) {
            av->out[(av->out_at + av->nout++) % OUT_MAX] = f;
            r = 0;
            made = 1;
        }
        av->sent_at = last ? 0 : now;
        mutex_unlock(&av->send_mu);
    }
    leave(av);
    if (made > 0)
        poke(av);
    return r;
}

/* What waits, at the right pace; the end when the client says nothing more.
 * Returns when to go on. */
static uint64_t send_queued(avoice *av, uint64_t now)
{
    uint64_t next = UINT64_MAX;
    mutex_lock(&av->send_mu);
    if (a32_load(&av->allow) == 0 && (av->nout > 0 || av->sent_at != 0)) {
        av->nout = 0;
        (void)voice_engine_send(av->e, 0, NULL, 0, 1, now);
    }
    while (av->nout > 0 && in_pace(av, now)) {
        (void)give(av, &av->out[av->out_at], now);
        av->out_at = (av->out_at + 1u) % OUT_MAX;
        av->nout--;
        if (av->sent_at != 0)
            av->sent_at = now;
    }
    if (av->nout > 0) {
        next = av->pace - AHEAD_US;
    } else if (av->sent_at != 0) {
        uint64_t end = (av->sent_at > av->pace ? av->sent_at : av->pace) + PAUSE_US;
        if (now >= end) {
            (void)voice_engine_send(av->e, 0, NULL, 0, 1, now);
            a32_store(&av->cut, 0);
            av->sent_at = 0;
        } else {
            next = end;
        }
    }
    if (a32_load(&av->finishing) != 0) {
        av->nout = 0;
        av->sent_at = 0;
        (void)voice_engine_send(av->e, 0, NULL, 0, 1, now);
        next = UINT64_MAX;
    }
    mutex_unlock(&av->send_mu);
    return next;
}

/* ---- what is received, for the client's own engine -------------------------------------------------- */

static int name_known(avoice *av, uint32_t tx)
{
    unsigned i;
    int r = 0;
    mutex_lock(&av->mu);
    for (i = 0; i < TALKERS && !r; i++)
        r = av->who[i].tx == tx && av->who[i].known;
    mutex_unlock(&av->mu);
    return r;
}

static void fill_talker(avoice *av, oa_talker *out, uint32_t tx, uint8_t quality, int flags)
{
    unsigned i;
    memset(out, 0, sizeof *out);
    out->transmission = tx;
    out->quality = quality;
    out->ratio = voice_fx_ratio(quality);
    out->flags = flags;
    mutex_lock(&av->mu);
    for (i = 0; i < TALKERS; i++)
        if (av->who[i].tx == tx && av->who[i].known) {
            out->session = av->who[i].who.session;
            memcpy(out->callsign, av->who[i].who.callsign, sizeof out->callsign);
            break;
        }
    mutex_unlock(&av->mu);
}

static void fill_heard(const avoice *av, oa_heard *out, unsigned radio, uint8_t quality)
{
    out->index = (int32_t)radio;
    out->freq_khz = a32_load(&av->freq[radio]);
    out->quality = quality;
    out->ratio = voice_fx_ratio(quality);
}

static raw_tx *raw_of(avoice *av, uint32_t tx, uint64_t now)
{
    raw_tx *spare = NULL, *old = &av->raw[0];
    unsigned i;
    for (i = 0; i < RAW_TX; i++) {
        if (av->raw[i].tx == tx)
            return &av->raw[i];
        if (av->raw[i].tx == 0 && spare == NULL)
            spare = &av->raw[i];
        if (av->raw[i].since < old->since)
            old = &av->raw[i];
    }
    if (spare == NULL)
        spare = old; /* cannot be: the engine has no more than these */
    memset(spare, 0, sizeof *spare);
    spare->tx = tx;
    spare->since = now;
    return spare;
}

static void give_raw(avoice *av, oa_voice_frame *o, unsigned at)
{
    unsigned slot = av->order[at], i;
    const voice_frame *f = &av->raw_out;
    raw_tx *t = raw_of(av, av->held[slot].tx, 0);
    av->raw_out = av->held[slot];
    for (i = at; i + 1u < av->nheld; i++)
        av->order[i] = av->order[i + 1u];
    av->order[--av->nheld] = (uint8_t)slot;
    if (!t->begun)
        t->base = av->high + 1u - f->n;
    o->seq = t->base + f->n;
    if (!t->begun || o->seq > av->high)
        av->high = o->seq;
    o->flags = (t->begun ? 0 : OA_FRAME_BEGIN) | ((f->flags & VOICE_F_END) != 0 ? OA_FRAME_END : 0) |
               ((f->flags & VOICE_F_STAND_IN) != 0 ? OA_FRAME_STAND_IN : 0) |
               ((f->flags & VOICE_F_COUPLED) != 0 ? OA_FRAME_COUPLED : 0);
    t->begun = 1;
    o->lost = f->lost;
    o->format = OA_SOUND_OPUS;
    o->len = f->len;
    o->data = f->opus;
    o->nheard = f->nheard < OA_HEARD_MAX ? f->nheard : OA_HEARD_MAX;
    for (i = 0; i < o->nheard; i++)
        fill_heard(av, &o->heard[i], f->heard[i].radio, f->heard[i].quality);
    o->ntalkers = 1;
    fill_talker(av, &o->talker[0], f->tx, o->nheard > 0 ? f->heard[0].quality : (uint8_t)V2_VOICE_QUALITY_MIN,
                (o->flags & OA_FRAME_BEGIN ? OA_TALKER_BEGIN : 0) | (o->flags & OA_FRAME_END ? OA_TALKER_END : 0));
    if (o->flags & OA_FRAME_END)
        t->tx = 0;
}

static int next_raw(avoice *av, oa_voice_frame *o, uint64_t now, uint64_t *due)
{
    unsigned i;
    *due = VOICE_NEVER;
    while (av->nheld < RAW_MAX && voice_engine_next(av->e, &av->held[av->order[av->nheld]], now, due)) {
        (void)raw_of(av, av->held[av->order[av->nheld]].tx, now);
        av->nheld++;
    }
    for (i = 0; i < av->nheld; i++) {
        uint32_t tx = av->held[av->order[i]].tx;
        const raw_tx *t = raw_of(av, tx, now);
        if (t->begun || av->nheld == RAW_MAX || now >= t->since + NAME_WAIT_US || name_known(av, tx)) {
            give_raw(av, o, i);
            return 1;
        }
        if (t->since + NAME_WAIT_US < *due)
            *due = t->since + NAME_WAIT_US;
    }
    return 0;
}

/* A radio of voice_engine_radios, into the row of finished frames. */
static void on_radio(void *ud, const voice_radio_out *r)
{
    avoice *av = ud;
    ready_frame *f = &av->ready[av->nready];
    uint8_t *mem = av->ready_mem + av->nready * av->ready_size;
    unsigned i;
    if (av->nready == OA_RADIOS || r->radio >= OA_RADIOS)
        return;
    if (av->format == OA_SOUND_F32) {
        memcpy(mem, r->pcm, sizeof r->pcm);
        f->len = sizeof r->pcm;
    } else if (av->format == OA_SOUND_S16) {
        int16_t s[OA_SOUND_SAMPLES];
        for (i = 0; i < OA_SOUND_SAMPLES; i++) {
            float x = r->pcm[i] * 32767.0f;
            s[i] = (int16_t)(x >= 32767.0f ? 32767 : x <= -32767.0f ? -32767 : (int)(x < 0.0f ? x - 0.5f : x + 0.5f));
        }
        memcpy(mem, s, sizeof s);
        f->len = sizeof s;
    } else {
        int n;
        if (av->enc[r->radio] == NULL)
            av->enc[r->radio] = voice_encoder_new_local(av->bitrate);
        else if (r->first)
            voice_encoder_reset(av->enc[r->radio]);
        if (av->enc[r->radio] == NULL || (n = voice_encode_local(av->enc[r->radio], r->pcm, mem, av->ready_size)) <= 0)
            return;
        f->len = (uint16_t)n;
    }
    f->radio = r->radio;
    f->first = r->first;
    f->last = r->last;
    f->n = r->nstreams;
    memcpy(f->t, r->stream, sizeof f->t);
    av->nready++;
}

static int next_rendered(avoice *av, oa_voice_frame *o, uint64_t now, uint64_t *due)
{
    const ready_frame *f;
    uint8_t best = V2_VOICE_QUALITY_MIN;
    unsigned i;
    if (av->tick_at == 0)
        av->tick_at = now;
    while (av->ready_at == av->nready) {
        if (now < av->tick_at) {
            *due = av->tick_at;
            return 0;
        }
        av->tick_at = now - av->tick_at > BEHIND_US ? now + FRAME_US : av->tick_at + FRAME_US;
        av->nready = av->ready_at = 0;
        (void)voice_engine_radios(av->e, on_radio, av, now);
    }
    f = &av->ready[av->ready_at];
    o->flags = (f->first ? OA_FRAME_BEGIN : 0) | (f->last ? OA_FRAME_END : 0);
    o->seq = ++av->seq[f->radio];
    o->format = av->format;
    o->len = f->len;
    o->data = av->ready_mem + av->ready_at * av->ready_size;
    o->ntalkers = f->n < OA_HEARD_MAX ? f->n : OA_HEARD_MAX;
    for (i = 0; i < o->ntalkers; i++) {
        fill_talker(av, &o->talker[i], f->t[i].tx, f->t[i].quality,
                    ((f->t[i].flags & VOICE_F_BEGIN) != 0 ? OA_TALKER_BEGIN : 0) |
                        ((f->t[i].flags & VOICE_F_END) != 0 ? OA_TALKER_END : 0));
        if (f->t[i].quality > best)
            best = f->t[i].quality;
    }
    o->nheard = 1;
    fill_heard(av, &o->heard[0], f->radio, best);
    av->ready_at++;
    return 1;
}

int avoice_next(avoice *av, oa_voice_frame *out, uint64_t now, uint64_t *due)
{
    oa_voice_frame o;
    int r = -1;
    *due = VOICE_NEVER;
    if (!enter(av))
        return -1;
    if (av->mode == OA_VOICE_OPUS) {
        memset(&o, 0, sizeof o);
        r = av->receive == OA_RECEIVE_RAW ? next_raw(av, &o, now, due) : next_rendered(av, &o, now, due);
        if (r == 1) {
            size_t n = theirs(out->size, sizeof o);
            o.size = (uint32_t)n;
            memcpy(out, &o, n);
        }
    }
    leave(av);
    return r;
}

/* ---- the library's thread: what comes from the server --------------------------------------------------- */

void avoice_packet(avoice *av, const v2_voice_down *d, uint64_t now)
{
    voice_rx p;
    unsigned i, k;
    memset(&p, 0, offsetof(voice_rx, opus));
    if (d->nheard > VOICE_HEARD_MAX || d->audio.n > 2u || !av->n.live)
        return;
    p.tx = d->tx;
    p.seq = d->audio.seq;
    p.nframes = d->audio.n;
    p.flags = (uint8_t)((d->audio.n == 0 ? VOICE_F_END : 0u) | (d->coupled ? VOICE_F_COUPLED : 0u));
    p.nheard = d->nheard;
    for (i = 0; i < d->nheard; i++) {
        p.heard[i].radio = d->heard[i].radio;
        p.heard[i].quality = d->heard[i].quality;
    }
    for (i = 0; i < d->audio.n; i++) {
        if (d->audio.frame[i].n > sizeof p.opus[i])
            return;
        p.len[i] = (uint16_t)d->audio.frame[i].n;
        memcpy(p.opus[i], d->audio.frame[i].p, d->audio.frame[i].n);
    }
    if (!enter(av))
        return;
    (void)voice_engine_packet_in(av->e, &p, now);
    av->n.heard_at = now;
    leave(av);
    if (p.nframes > 0) {
        mutex_lock(&av->mu);
        for (i = 0; i < av->non; i++)
            for (k = 0; av->on[i].tx == p.tx && k < p.nheard; k++)
                if (p.heard[k].radio == av->on[i].radio)
                    av->on[i].quality = p.heard[k].quality;
        mutex_unlock(&av->mu);
    }
    if (av->cfg.frames != NULL)
        av->cfg.frames(av->cfg.ud);
}

/* The transmission's name, taken new for one that was not there (mu is held). */
static talker *talker_of(avoice *av, uint32_t tx, uint64_t now)
{
    talker *old = NULL;
    unsigned i, k;
    for (i = 0; i < TALKERS; i++)
        if (av->who[i].tx == tx) {
            av->who[i].used = now;
            return &av->who[i];
        }
    for (i = 0; i < TALKERS; i++) {
        for (k = 0; k < av->non && av->on[k].tx != av->who[i].tx; k++) {
        }
        if (av->who[i].tx != 0 && k < av->non)
            continue; /* still heard */
        if (old == NULL || av->who[i].used < old->used)
            old = &av->who[i];
    }
    if (old == NULL)
        old = &av->who[tx % TALKERS];
    memset(old, 0, sizeof *old);
    old->tx = tx;
    old->used = now;
    return old;
}

void avoice_talk(avoice *av, const v2_voice_talk *t, uint64_t now)
{
    talker *k;
    if (!t->on || !enter(av))
        return;
    voice_engine_talker(av->e, t->tx, t->session);
    leave(av);
    mutex_lock(&av->mu);
    k = talker_of(av, t->tx, now);
    k->old = 0;
    if (k->sid != t->session) {
        k->sid = t->session;
        k->known = 0; /* the next poll asks for it */
    }
    mutex_unlock(&av->mu);
}

/* The connection is gone. A server that was started anew gives the numbers of
 * transmissions again, to others; one that knows the session says VOICE_TALK
 * again for who is heard. So the names hold for what is still being heard, and
 * no longer. */
static void names_old(avoice *av)
{
    unsigned i;
    mutex_lock(&av->mu);
    for (i = 0; i < TALKERS; i++)
        av->who[i].old = av->who[i].tx != 0;
    mutex_unlock(&av->mu);
}

/* all: there is a connection again. */
static void forget_names(avoice *av, int all, uint64_t now)
{
    unsigned i, k;
    mutex_lock(&av->mu);
    for (i = 0; i < TALKERS; i++) {
        talker *t = &av->who[i];
        if (!t->old)
            continue;
        for (k = 0; k < av->non && av->on[k].tx != t->tx; k++) {
        }
        if (k < av->non)
            t->used = now;
        else if (all || now - t->used >= OLD_US)
            memset(t, 0, sizeof *t);
    }
    mutex_unlock(&av->mu);
}

/* ---- the library's thread: events ----------------------------------------------------------------------- */

static void event_of(oa_event *ev, int type, int code, int flags)
{
    memset(ev, 0, sizeof *ev);
    ev->type = type;
    ev->code = code;
    ev->flags = flags;
}

/* mu is held. */
static const talker *known_talker(const avoice *av, uint32_t tx)
{
    unsigned i;
    for (i = 0; i < TALKERS; i++)
        if (av->who[i].tx == tx)
            return av->who[i].known ? &av->who[i] : NULL;
    return NULL;
}

/* What the next change of a hearing is, into *ev: 1, or 0 none now. mu is
 * held; the hub gets it afterwards. */
static int talk_event(avoice *av, unsigned i, uint64_t now, oa_event *ev)
{
    hearing *h = &av->on[i];
    const talker *t = known_talker(av, h->tx);
    int code;
    if (h->told == 0 && (t != NULL || h->over || now >= h->since + NAME_WAIT_US)) {
        code = 1;
        h->told = t != NULL ? 2 : 1;
    } else if (h->told == 1 && t != NULL && !h->over) {
        code = 2;
        h->told = 2;
    } else if (h->told != 0 && h->over) {
        code = 0;
    } else {
        return 0;
    }
    event_of(ev, OA_EV_TALK, code, h->radio);
    if (t != NULL) {
        ev->session = t->who.session;
        ev->peer = t->who;
    }
    ev->msg.freq_khz[0] = h->freq_khz;
    ev->msg.nfreq = 1;
    ev->msg.op = (int32_t)h->tx;
    ev->msg.code = h->quality;
    if (code == 0) {
        av->non--;
        memmove(&av->on[i], &av->on[i + 1u], (av->non - i) * sizeof *h);
    }
    return 1;
}

/* Returns when the next name is given up. */
static uint64_t tell_talk(avoice *av, uint64_t now)
{
    uint64_t next = UINT64_MAX;
    unsigned i = 0;
    oa_event ev;
    for (;;) {
        int got = 0;
        mutex_lock(&av->mu);
        for (; i < av->non && !got; i += got ? 0u : 1u) {
            got = talk_event(av, i, now, &ev);
            if (!got && av->on[i].told == 0 && av->on[i].since + NAME_WAIT_US < next)
                next = av->on[i].since + NAME_WAIT_US;
        }
        mutex_unlock(&av->mu);
        if (!got)
            return next;
        hub_voice(av->cfg.h, &ev);
    }
}

static void tell_transmit(avoice *av, uint32_t radios, int on, int cut)
{
    oa_event ev;
    event_of(&ev, OA_EV_TRANSMIT, on, 0);
    memcpy(&ev.flags, &radios, sizeof ev.flags);
    ev.msg.code = cut;
    av->n.transmitting = on;
    hub_voice(av->cfg.h, &ev);
}

static void hears(avoice *av, const voice_event *v)
{
    unsigned i;
    mutex_lock(&av->mu);
    if (v->type == VOICE_EV_RX_BEGIN && av->non < HEARINGS) {
        hearing *h = &av->on[av->non++];
        memset(h, 0, sizeof *h);
        h->tx = v->tx;
        h->radio = v->radio;
        h->freq_khz = v->freq_khz;
        h->quality = v->quality;
        h->since = v->at;
    } else if (v->type == VOICE_EV_RX_END) {
        for (i = 0; i < av->non; i++)
            if (av->on[i].tx == v->tx && av->on[i].radio == v->radio)
                av->on[i].over = 1;
    }
    mutex_unlock(&av->mu);
}

static void take_events(avoice *av)
{
    voice_event v;
    while (voice_engine_event(av->e, &v)) {
        switch (v.type) {
        case VOICE_EV_TX_BEGIN: tell_transmit(av, v.radios, 1, 0); break;
        case VOICE_EV_TX_END:
            if (v.quality != 0)
                a32_store(&av->cut, 1);
            tell_transmit(av, v.radios, 0, a32_load(&av->cut) != 0);
            break;
        case VOICE_EV_RX_BEGIN:
        case VOICE_EV_RX_END: hears(av, &v); break;
        }
    }
}

/* Everything that is heard ends: voice was stopped. */
static void silence(avoice *av, uint64_t now)
{
    unsigned i;
    mutex_lock(&av->mu);
    for (i = 0; i < av->non; i++)
        av->on[i].over = 1;
    mutex_unlock(&av->mu);
    (void)tell_talk(av, now);
    if (av->n.transmitting)
        tell_transmit(av, 0, 0, 0);
}

/* The names that were not known when somebody began to talk. */
static void find_names(avoice *av, const avoice_session *s)
{
    unsigned i;
    int found = 0;
    if (s->who == NULL || s->c == NULL)
        return;
    for (i = 0; i < TALKERS; i++) {
        uint64_t sid;
        oa_peer p;
        /* Only this thread writes the table; the others read it under mu. */
        sid = av->who[i].tx != 0 && !av->who[i].known ? av->who[i].sid : 0u;
        if (sid == 0 || !s->who(s->ud, sid, &p))
            continue;
        mutex_lock(&av->mu);
        av->who[i].who = p;
        av->who[i].known = 1;
        mutex_unlock(&av->mu);
        found = 1;
    }
    if (found && av->cfg.frames != NULL)
        av->cfg.frames(av->cfg.ud);
}

/* ---- the library's thread: how it stands -------------------------------------------------------------------- */

static const char *text_of(int state)
{
    switch (state) {
    case OA_VOICE_OFFLINE: return "Not connected";
    case OA_VOICE_NONE: return "This network has no voice";
    case OA_VOICE_ELSEWHERE: return "Another program on this computer has voice for this account";
    case OA_VOICE_LISTEN_ONLY: return "Receive only: the server does not know yet where your radios are";
    case OA_VOICE_MUTED: return "A supervisor has muted you: you hear the others, but they do not hear you";
    case OA_VOICE_CUT: return "You transmitted for too long: release the key";
    default: return "";
    }
}

static int state_of(const avoice *av, const avoice_session *s, const v2c_voice_info *vi)
{
    if (!s->up)
        return OA_VOICE_OFFLINE;
    if (vi->offered == 0 || vi->state == V2_VOICE_OFF)
        return OA_VOICE_NONE;
    if (vi->offered == 1 && !av->n.own && (!av->n.own_asked || av->n.own_other))
        return OA_VOICE_ELSEWHERE;
    if (!s->online || vi->state < 0 || !av->n.own)
        return OA_VOICE_OFFLINE;
    if (vi->state == V2_VOICE_MUTED)
        return OA_VOICE_MUTED;
    if (vi->state == V2_VOICE_RECEIVE_ONLY)
        return OA_VOICE_LISTEN_ONLY;
    return vi->state == V2_VOICE_CUT || a32_load(&av->cut) != 0 ? OA_VOICE_CUT : OA_VOICE_READY;
}

/* One program at a time; asked for when the session is there, and again while
 * another has it. */
static uint64_t take_turn(avoice *av, const avoice_session *s, int wanted, uint64_t now)
{
    if ((av->n.own || av->n.own_asked) && (!wanted || s->cid != av->n.cid)) {
        if (av->cfg.own != NULL)
            (void)av->cfg.own(av->cfg.ud, av->n.cid, 0);
        av->n.own = av->n.own_asked = 0;
        av->n.own_at = 0;
    }
    if (!wanted || s->cid != av->n.cid)
        av->n.own_other = 0;
    if (!wanted || (av->n.own && !av->n.own_asked))
        return UINT64_MAX;
    if (av->n.own_asked || now >= av->n.own_at) {
        int got = av->cfg.own == NULL ? 1 : av->cfg.own(av->cfg.ud, s->cid, 1);
        av->n.cid = s->cid;
        av->n.own = got > 0;
        av->n.own_asked = got < 0 || got == 2;
        if (got >= 0)
            av->n.own_other = got == 0;
        av->n.own_at = now + (got < 0 ? LOOK_US : OWN_AGAIN_US);
    }
    return av->n.own && !av->n.own_asked ? UINT64_MAX : av->n.own_at;
}

/* The engine's radios, and the number of the set the server has for them. */
static void set_engine(avoice *av, const oa_radios *r, const avoice_settings *set, int unfocused, uint8_t gen)
{
    voice_radio one[OA_RADIOS];
    unsigned i;
    memset(one, 0, sizeof one);
    av->n.fx.effects = set->effects;
    av->n.fx.hf_squelch = (uint8_t)(set->hf_squelch || av->mode == OA_VOICE_OPUS);
    for (i = 0; i < r->n; i++) {
        const oa_radio *q = &r->radio[i];
        voice_radio *o = &one[q->index];
        o->freq_khz = q->freq_khz;
        o->rx = q->rx != 0;
        o->tx = q->tx != 0;
        o->mute = (uint8_t)(q->mute != 0 || (unfocused && set->mute_unfocused));
        o->speaker = q->speaker != 0;
        o->fx = (uint8_t)voice_conf_fx(&av->n.fx, q->freq_khz);
        o->volume = q->volume;
        if (av->mode == OA_VOICE_OPUS) { /* the client does these */
            o->mute = 0;
            o->volume = 1.0f;
        }
    }
    voice_engine_set(av->e, &set->engine);
    for (i = 0; i < OA_RADIOS; i++)
        voice_engine_set_radio(av->e, i, &one[i]);
    voice_engine_set_gen(av->e, gen);
    if (av->cfg.frames != NULL) /* what is heard on a radio of before ends now */
        av->cfg.frames(av->cfg.ud);
}

/* What the client set since the last time: to the client core, which tells
 * the server, and to the engine. */
static void apply(avoice *av, v2c *c, int running, uint64_t now)
{
    oa_radios r;
    avoice_settings set;
    v2c_radio w[OA_RADIOS];
    v2c_voice_info vi;
    int unfocused;
    unsigned i;
    mutex_lock(&av->mu);
    r = av->radios;
    set = av->set;
    unfocused = av->unfocused;
    if (c != NULL && (av->sites_fresh || av->n.fresh)) {
        (void)v2c_voice_sites(c, av->sites.s, av->sites.count, now);
        av->sites_fresh = 0;
    }
    mutex_unlock(&av->mu);
    memset(&vi, 0, sizeof vi);
    if (c != NULL) {
        /* Voice of another program, or none: this session has no radios. */
        (void)v2c_voice_radios(c, w, av->n.live ? for_server(&r, w) : 0u, now);
        v2c_voice_get(c, &vi);
    }
    if (running)
        set_engine(av, &r, &set, unfocused, vi.gen);
    mutex_lock(&av->mu);
    for (i = 0; c != NULL && i < OA_LOOPS; i++) {
        recording *l = &av->loop[i];
        if (l->fresh || (av->n.fresh && l->data != NULL))
            (void)v2c_voice_loop(c, i, l->freq_khz, l->site, l->nsites, slice_make((const char *)l->data, l->n), now);
        l->fresh = 0;
    }
    av->needs.test = set.engine.listen;
    av->needs.tx = 0;
    for (i = 0; i < r.n; i++)
        av->needs.tx |= r.radio[i].tx != 0;
    mutex_unlock(&av->mu);
    if (c != NULL)
        av->n.fresh = 0;
}

/* The session is gone: whoever transmits has to press anew. */
static void let_go(avoice *av)
{
    (void)a32_swap(&av->key_client, 0u);
    (void)a32_swap(&av->key_set, 0u);
    press(av);
    mutex_lock(&av->mu);
    av->needs.lost++;
    mutex_unlock(&av->mu);
}

/* For the devices: a server without voice, and one that switched it off,
 * needs none. */
static void need(avoice *av, int live, int online)
{
    mutex_lock(&av->mu);
    av->needs.live = live;
    av->needs.online = live && online;
    mutex_unlock(&av->mu);
}

/* The engine's datagrams to the server. Returns when there is another. */
static uint64_t send_out(avoice *av, v2c *c, uint64_t now)
{
    voice_tx t;
    while (voice_engine_packet_out(av->e, &t, now)) {
        v2_voice_audio a;
        unsigned i;
        memset(&a, 0, sizeof a);
        a.seq = t.seq;
        a.n = t.nframes;
        for (i = 0; i < t.nframes && i < 2u; i++)
            a.frame[i] = slice_make((const char *)t.opus[i], t.len[i]);
        if (c != NULL)
            (void)v2c_voice_send(c, t.radios, t.gen, &a, now);
    }
    return voice_engine_due(av->e);
}

static uint32_t loss_in(avoice *av)
{
    voice_status st;
    uint64_t frames = 0, lost = 0;
    unsigned i;
    voice_engine_status(av->e, &st);
    av->n.slot = (av->n.slot + 1u) % LOSS_SLOTS;
    av->n.slot_frames[av->n.slot] = st.frames_in - av->n.frames;
    av->n.slot_lost[av->n.slot] = st.lost - av->n.lost;
    av->n.frames = st.frames_in;
    av->n.lost = st.lost;
    for (i = 0; i < LOSS_SLOTS; i++) {
        frames += av->n.slot_frames[i];
        lost += av->n.slot_lost[i];
    }
    return frames + lost > 0 ? (uint32_t)(lost * 1000u / (frames + lost)) : 0u;
}

/* What the client can ask for, and OA_EV_VOICE when it is new. */
static void publish(avoice *av, int state, const v2c_voice_info *vi, uint32_t seconds, int running)
{
    const char *text = state != OA_VOICE_READY ? text_of(state) : av->n.problems != 0 ? av->n.problem : "";
    oa_event ev;
    mutex_lock(&av->mu);
    if (vi->offered >= 0)
        av->pub.offered = vi->offered;
    if (running) {
        av->pub.state = state;
        av->pub.problems = av->n.problems;
        av->pub.seconds = seconds;
        av->pub.loss_out = vi->loss;
        av->pub.copies = vi->copies;
        copy_text(av->pub.text, sizeof av->pub.text, text);
    }
    mutex_unlock(&av->mu);
    if (!running || (state == av->n.told && av->n.problems == av->n.told_problems &&
                     strcmp(text, av->n.told_text) == 0))
        return;
    av->n.told = state;
    av->n.told_problems = av->n.problems;
    copy_text(av->n.told_text, sizeof av->n.told_text, text);
    event_of(&ev, OA_EV_VOICE, state, av->n.problems);
    ev.msg.code = (int32_t)(seconds < 0x7fffffffu ? seconds : 0x7fffffffu);
    ev.text = av->n.told_text;
    hub_voice(av->cfg.h, &ev);
}

void avoice_attach(avoice *av, v2c *c)
{
    av->n.c = c;
    av->n.fresh = 1;
    names_old(av);
}

/* Another run than before, or none any more. */
static void turn_over(avoice *av, uint32_t run, uint64_t now)
{
    silence(av, now);
    av->n.run = run;
    av->n.told = -1;
    av->n.told_text[0] = '\0';
    av->n.was_online = av->n.barred = 0;
    av->n.free_at = 0;
    av->n.said = -1;
    av->n.heard_at = 0;
    av->n.problems = 0;
    av->n.problem[0] = '\0';
    av->n.frames = av->n.lost = 0;
    memset(av->n.slot_frames, 0, sizeof av->n.slot_frames);
    memset(av->n.slot_lost, 0, sizeof av->n.slot_lost);
}

static uint64_t soonest(uint64_t a, uint64_t b) { return a < b ? a : b; }

uint64_t avoice_poll(avoice *av, const avoice_session *s, uint64_t now)
{
    int running = enter(av), online = s->up && s->online, state, live, ok, barred;
    uint32_t run = running ? a32_load(&av->run) : 0u, wants = a32_load(&av->wants), seconds;
    uint64_t next = UINT64_MAX, due;
    v2c_voice_info vi;
    memset(&vi, 0, sizeof vi);
    vi.offered = -1;
    vi.state = -1;
    if (s->c != NULL)
        v2c_voice_get(s->c, &vi);
    if (run != av->n.run) {
        turn_over(av, run, now);
        av->n.wants = wants - 1u;
    }
    next = soonest(next, take_turn(av, s, running && s->up && vi.offered == 1, now));
    live = running && s->up && vi.offered == 1 && av->n.own;
    if (wants != av->n.wants || live != av->n.live || (av->n.fresh && s->c != NULL)) {
        av->n.wants = wants;
        av->n.live = live;
        apply(av, s->c, running, now);
        if (s->c != NULL)
            v2c_voice_get(s->c, &vi);
    }
    need(av, live && vi.state != V2_VOICE_OFF, online);
    state = running ? state_of(av, s, &vi) : OA_VOICE_STOPPED;
    if (!running) {
        publish(av, state, &vi, 0, 0);
        return next;
    }

    if (vi.state == V2_VOICE_CUT && av->n.said != V2_VOICE_CUT)
        a32_store(&av->cut, 1);
    av->n.said = vi.state;
    if (av->mode != OA_VOICE_OPUS && (a32_load(&av->key_client) | a32_load(&av->key_set)) == 0)
        a32_store(&av->cut, 0); /* released */
    /* No session, muted, or voice switched off or taken by another program:
     * a key that is down when that begins, or goes down meanwhile, is up until
     * it is pressed anew, so nothing goes out by itself when it is over. The
     * keys of the settings hear of it a moment later: nothing goes out before.
     * (Too long has its own rule: av->cut.) */
    barred = state != OA_VOICE_READY && state != OA_VOICE_LISTEN_ONLY && state != OA_VOICE_CUT;
    if (barred != av->n.barred) {
        let_go(av);
        av->n.free_at = barred ? 0 : now + LET_GO_US;
    }
    av->n.barred = barred;
    ok = state == OA_VOICE_READY && a32_load(&av->cut) == 0 && now >= av->n.free_at;
    a32_store(&av->allow, (uint32_t)ok);
    voice_engine_allow(av->e, ok);
    if (!barred && now < av->n.free_at)
        next = soonest(next, av->n.free_at);
    if (av->n.was_online && !online)
        names_old(av);
    forget_names(av, online && !av->n.was_online, now);
    av->n.was_online = online;

    if (av->mode == OA_VOICE_OPUS)
        next = soonest(next, send_queued(av, now));
    due = send_out(av, online ? s->c : NULL, now);
    next = soonest(next, due);
    find_names(av, s);
    take_events(av);
    next = soonest(next, tell_talk(av, now));
    if (av->n.heard_at != 0 && now - av->n.heard_at < HEARD_US)
        next = soonest(next, now + LOOK_US);
    {
        voice_status st;
        voice_engine_status(av->e, &st);
        a32_store(&av->quiet, (uint32_t)(st.tx == 0 && due == VOICE_NEVER));
    }
    if (now >= av->n.slow_at) {
        uint32_t loss = loss_in(av);
        av->n.slow_at = now + SLOW_US;
        voice_engine_set_copies(av->e, vi.copies);
        if (vi.rtt_us != 0)
            voice_engine_set_rtt(av->e, vi.rtt_us);
        mutex_lock(&av->mu);
        av->pub.loss_in = loss;
        mutex_unlock(&av->mu);
    }
    state = state_of(av, s, &vi); /* a cut of the engine's own */
    seconds = vi.state >= 0 ? vi.seconds : 0u;
    if (state == OA_VOICE_MUTED) {
        uint64_t gone = (now - vi.said_at) / 1000000u;
        seconds = gone < seconds ? seconds - (uint32_t)gone : 0u;
    }
    publish(av, state, &vi, seconds, 1);
    leave(av);
    return soonest(next, av->n.slow_at);
}

/* ---- status -------------------------------------------------------------------------------------------- */

void avoice_get_needs(const avoice *av, avoice_needs *out)
{
    avoice *w;
    memcpy(&w, &av, sizeof w); /* the mutex */
    mutex_lock(&w->mu);
    *out = av->needs;
    mutex_unlock(&w->mu);
    out->mode = a32_load(&av->open) != 0 ? av->mode : 0;
}

void avoice_devices(avoice *av, int problems, const char *text, const char *const name[AUDIO_STREAMS])
{
    av->n.problems = problems;
    copy_text(av->n.problem, sizeof av->n.problem, text);
    mutex_lock(&av->mu);
    copy_text(av->pub.input, sizeof av->pub.input, name[AUDIO_INPUT]);
    copy_text(av->pub.headset, sizeof av->pub.headset, name[AUDIO_HEADSET]);
    copy_text(av->pub.speaker, sizeof av->pub.speaker, name[AUDIO_SPEAKER]);
    mutex_unlock(&av->mu);
}

void avoice_get_status(avoice *av, oa_voice_status *out)
{
    oa_voice_status st;
    size_t n = theirs(out->size, sizeof st);
    unsigned i;
    mutex_lock(&av->mu);
    st = av->pub;
    memset(st.radio, 0, sizeof st.radio);
    for (i = 0; i < av->non; i++) { /* in the order they began */
        const hearing *h = &av->on[i];
        const talker *t = known_talker(av, h->tx);
        oa_radio_state *r = &st.radio[h->radio];
        if (h->over)
            continue;
        r->receiving = 1;
        r->quality = h->quality;
        r->session = t != NULL ? t->who.session : 0u;
        memset(r->callsign, 0, sizeof r->callsign);
        if (t != NULL)
            memcpy(r->callsign, t->who.callsign, sizeof r->callsign);
    }
    mutex_unlock(&av->mu);
    if (enter(av)) {
        voice_status e;
        voice_engine_status(av->e, &e);
        st.receiving = e.rx;
        st.transmitting = e.tx;
        st.keyed = av->mode == OA_VOICE_OPUS ? e.tx : e.keyed;
        st.mic_level = e.mic_level;
        st.headset_level = e.headset_level;
        st.speaker_level = e.speaker_level;
        st.delay_ms = av->mode == OA_VOICE_OPUS && av->receive == OA_RECEIVE_RAW ? 0u : e.delay_ms;
        st.jitter_ms = e.jitter_ms;
        st.frames_in = e.frames_in;
        st.copies_in = e.copies_in;
        st.lost = e.lost;
        st.late = e.late;
        st.duplicate = e.duplicate;
        st.dropped_in = e.dropped_in + e.malformed;
        st.concealed_ms = e.concealed_ms;
        st.frames_out = e.frames_out;
        st.dropped_out = e.dropped_out;
        leave(av);
    }
    for (i = 0; i < OA_RADIOS; i++) {
        st.radio[i].freq_khz = a32_load(&av->freq[i]);
        st.radio[i].transmitting = (int32_t)(st.transmitting >> i & 1u);
    }
    st.size = (uint32_t)n;
    memcpy(out, &st, n);
}

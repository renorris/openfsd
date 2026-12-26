/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* TEST ONLY: a stand-in for the adapter library, built from the same header, for the tests of the
 * .NET binding. It gives back what it was given, field by field, so that a field the binding puts in
 * the wrong place shows. No network, no threads of its own: wake runs on the caller's thread. */
#ifndef _WIN32
#define _XOPEN_SOURCE 700
#endif
#define OA_BUILD_DLL
#include "../../../../src/adapter/adapter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* oa_voice_next alone is called on a thread of its own, beside the others. */
#ifdef _WIN32
#include <windows.h>
typedef CRITICAL_SECTION lock_t;
#define lock_init InitializeCriticalSection
#define lock_on EnterCriticalSection
#define lock_off LeaveCriticalSection
static void nap(void) { Sleep(1); }
#else
#include <pthread.h>
#include <time.h>
typedef pthread_mutex_t lock_t;
#define lock_init(m) pthread_mutex_init((m), NULL)
#define lock_on pthread_mutex_lock
#define lock_off pthread_mutex_unlock
static void nap(void)
{
    struct timespec t = {0, 1000000};
    nanosleep(&t, NULL);
}
#endif

#define FAKE_ONE 7u /* the aircraft that is always there */

typedef struct node {
    struct node *next;
    oa_event ev;
    oa_plan plan;
    char *strings[64]; /* freed when the event is done with */
    int nstr;
} node;

struct oa {
    oa_config cfg;
    char seen[1024]; /* what oa_new and oa_connect got */
    node *head, **tail, *out;
    oa_own own;
    int state, holding;
    /* voice */
    lock_t vlock;        /* the four below */
    int voice, inside;   /* the mode; a call of oa_voice_next is under way */
    int frames, format;  /* waiting to be received */
    int played;
    char heard[16384];   /* what the last call of voice got */
    short pcm16[OA_SOUND_SAMPLES];
    float pcm[OA_SOUND_SAMPLES];
    unsigned char packet[1275];
};

static int live; /* sessions not freed */

OA_API int fake_live(void);
OA_API void fake_burst(oa *k, int n);
OA_API const char *fake_seen(oa *k);
OA_API const char *fake_heard(oa *k);
OA_API void fake_frames(oa *k, int n, int format);
OA_API void fake_voice_events(oa *k);

static char *dup_str(const char *s)
{
    char *d;
    size_t n;
    if (!s)
        return NULL;
    n = strlen(s) + 1;
    d = malloc(n);
    if (!d)
        exit(9);
    memcpy(d, s, n);
    return d;
}

static node *add(oa *k, int type)
{
    node *n = calloc(1, sizeof *n);
    if (!n)
        exit(9);
    n->ev.size = sizeof n->ev;
    n->ev.type = type;
    n->ev.text = "";
    *k->tail = n;
    k->tail = &n->next;
    return n;
}

static void wake(oa *k)
{
    if (k->cfg.wake)
        k->cfg.wake(k->cfg.ud);
}

/* A copy that the event owns; never NULL. */
static const char *keep(node *n, const char *s)
{
    n->strings[n->nstr] = dup_str(s ? s : "");
    return n->strings[n->nstr++];
}

static void done(node *n)
{
    int i;
    if (!n)
        return;
    for (i = 0; i < n->nstr; i++) {
        memset(n->strings[i], '#', strlen(n->strings[i])); /* a pointer kept too long shows */
        free(n->strings[i]);
    }
    free(n);
}

static void peer(oa_peer *p, uint64_t id)
{
    memset(p, 0, sizeof *p);
    p->session = id;
    p->cid = 1000 + (uint32_t)id;
    p->sim_type = 25;
    p->kind = id % 2 ? OA_PILOT : OA_ATC;
    p->rating = 3;
    p->verified = id % 2 ? 0 : 1;
    snprintf(p->callsign, sizeof p->callsign, "PEER%u", (unsigned)id);
    snprintf(p->label, sizeof p->label, "LABEL%u", (unsigned)id);
    snprintf(p->aircraft, sizeof p->aircraft, "%s", id % 2 ? "A320" : "");
    memset(p->real_name, 'n', sizeof p->real_name); /* full: no terminating zero */
}

void (oa_config_init)(oa_config *cfg)
{
    cfg->size = cfg->abi = 0; /* the adapter's, as in the real library */
    cfg->p2p = OA_P2P_UNSET;
    cfg->hold_s = 60;
    cfg->log_level = OA_LOG_INFO;
}

oa *oa_new(const oa_config *cfg, char *err, size_t err_cap)
{
    oa *k;
    if (cfg->abi != OA_ABI) {
        snprintf(err, err_cap, "ABI %u, not %u", (unsigned)cfg->abi, (unsigned)OA_ABI);
        return NULL;
    }
    if (cfg->size != sizeof *cfg || !cfg->join_link || strncmp(cfg->join_link, "openfsd://", 10)) {
        snprintf(err, err_cap, "bad join link: %s", cfg->join_link ? cfg->join_link : "(null)");
        return NULL;
    }
    k = calloc(1, sizeof *k);
    if (!k)
        return NULL;
    k->cfg = *cfg;
    k->tail = &k->head;
    lock_init(&k->vlock);
    snprintf(k->seen, sizeof k->seen, "%s|%s|%s|%s|%d|%d|%u|%d|%s|%d", cfg->join_link, cfg->state_dir ? cfg->state_dir : "-",
             cfg->client_name ? cfg->client_name : "-", cfg->p2p_group ? cfg->p2p_group : "-", (int)cfg->p2p,
             (int)cfg->hold_s, (unsigned)cfg->position_ms, (int)cfg->log_level, cfg->language ? cfg->language : "-",
             (int)cfg->language_chosen);
    live++;
    if (k->cfg.log)
        k->cfg.log(k->cfg.ud, OA_LOG_WARN, "a line from the library: \xc3\xa9");
    return k;
}

void oa_free(oa *k)
{
    node *n, *next;
    if (!k)
        return;
    if (k->cfg.log)
        k->cfg.log(k->cfg.ud, OA_LOG_DEBUG, "logging off");
    oa_voice_stop(k);
    for (n = k->head; n; n = next) {
        next = n->next;
        done(n);
    }
    done(k->out);
    free(k);
    live--;
}

int fake_live(void)
{
    return live;
}

const char *fake_seen(oa *k)
{
    return k->seen;
}

int oa_connect(oa *k, const oa_login *l)
{
    node *n;
    if (l->size != sizeof *l || k->state || !l->callsign[0])
        return -1;
    snprintf(k->seen, sizeof k->seen, "%s|%s|%s|%d|%u|%d|%u", l->callsign, l->password, l->real_name, (int)l->role,
             (unsigned)l->cid, (int)l->rating, (unsigned)l->sim_type);
    k->state = 2;
    k->holding = 0;
    add(k, OA_EV_CONNECTING);
    n = add(k, OA_EV_ONLINE);
    n->ev.session = 0x1122334455667788ull;
    n->ev.flags = 0;
    n = add(k, OA_EV_PEER_APPEAR);
    peer(&n->ev.peer, FAKE_ONE);
    n->ev.session = FAKE_ONE;
    n->ev.pose.lat = 53.42;
    n->ev.pose.age_ms = 77;
    wake(k);
    return 0;
}

static void offline(oa *k, int code, const char *text)
{
    node *n;
    if (!k->state)
        return;
    k->state = 0;
    n = add(k, OA_EV_PEER_LEAVE);
    peer(&n->ev.peer, FAKE_ONE);
    n->ev.code = 2;
    n = add(k, OA_EV_OFFLINE);
    n->ev.code = code;
    n->ev.error = 6;
    n->ev.text = keep(n, text);
    wake(k);
}

void oa_disconnect(oa *k)
{
    offline(k, OA_OFF_REQUESTED, "bye");
}

void oa_abandon(oa *k)
{
    k->holding = k->state != 0;
    offline(k, OA_OFF_ERROR, "abandoned");
}

/* n text messages, numbered, with a wake for each. */
void fake_burst(oa *k, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        char t[16];
        node *e = add(k, OA_EV_MESSAGE);
        snprintf(t, sizeof t, "%d", i);
        e->ev.msg.type = OA_MSG_TEXT;
        e->ev.msg.text = keep(e, t);
        e->ev.msg.from_name = e->ev.msg.to_name = e->ev.msg.target_name = e->ev.msg.name = "";
        wake(k);
    }
}

int oa_next(oa *k, oa_event *out)
{
    done(k->out);
    k->out = NULL;
    if (out->size != sizeof *out || !k->head)
        return 0;
    k->out = k->head;
    k->head = k->head->next;
    if (!k->head)
        k->tail = &k->head;
    *out = k->out->ev;
    return 1;
}

int oa_set_own(oa *k, const oa_own *own)
{
    if (own->size != sizeof *own)
        return -1;
    k->own = *own;
    return 0;
}

int oa_set_controller(oa *k, const oa_controller *c)
{
    node *n;
    uint32_t i;
    int at;
    char t[512];
    if (c->size != sizeof *c)
        return -1;
    at = snprintf(t, sizeof t, "%d|%u", (int)c->facility, (unsigned)c->range_nm);
    for (i = 0; i < c->nfreq; i++)
        at += snprintf(t + at, sizeof t - (size_t)at, "|%u", (unsigned)c->freq_khz[i]);
    for (i = 0; i < c->ncentres; i++)
        at += snprintf(t + at, sizeof t - (size_t)at, "|%.2f,%.2f", c->lat[i], c->lon[i]);
    n = add(k, OA_EV_RECONNECTING);
    n->ev.text = keep(n, t);
    wake(k);
    return 0;
}

/* The message comes back as an event: every field, every string. */
int oa_send(oa *k, const oa_msg *m)
{
    node *n;
    uint32_t i;
    if (m->size != sizeof *m || !k->state)
        return -1;
    n = add(k, OA_EV_MESSAGE);
    n->ev.msg = *m;
    n->ev.msg.from = 99;
    n->ev.msg.from_name = keep(n, "ECHO");
    n->ev.msg.to_name = keep(n, m->to_name);
    n->ev.msg.target_name = keep(n, m->target_name);
    n->ev.msg.name = keep(n, m->name);
    n->ev.msg.text = keep(n, m->text);
    for (i = 0; i < m->argc; i++)
        n->ev.msg.argv[i] = keep(n, m->argv[i]);
    if (m->plan) {
        const char *const *from = &m->plan->rules;
        const char **to = &n->plan.rules;
        for (i = 0; i < sizeof(oa_plan) / sizeof(char *); i++)
            to[i] = keep(n, from[i]);
        n->ev.msg.plan = &n->plan;
    }
    wake(k);
    return 0;
}

/* The own aircraft's fields, each in the pose's field of that name. */
int oa_pose_now(oa *k, uint64_t session, oa_pose *out)
{
    const oa_own *o = &k->own;
    memset(out, 0, sizeof *out);
    if (session != FAKE_ONE)
        return -1;
    out->lat = o->lat;
    out->lon = o->lon;
    out->alt_ft = o->alt_ft;
    out->pressure_alt_ft = o->pressure_alt_ft;
    out->ground_alt_ft = o->ground_alt_ft;
    out->have_ground = o->have_ground;
    out->pitch = o->pitch;
    out->bank = o->bank;
    out->heading = o->heading;
    out->vn = o->vn;
    out->ve = o->ve;
    out->vu = o->vu;
    out->pitch_rate = o->pitch_rate;
    out->bank_rate = o->bank_rate;
    out->yaw_rate = o->yaw_rate;
    out->gs_kt = 250.5;
    out->track = 90.25;
    out->on_ground = o->on_ground;
    out->paused = o->paused;
    out->teleported = o->teleported;
    out->squawk = o->squawk;
    out->xpdr = o->xpdr;
    out->lights = o->lights;
    out->config = o->config;
    out->flaps = o->flaps;
    out->engines = o->engines;
    out->age_ms = (uint32_t)o->have_velocity;
    return 0;
}

size_t oa_peers(oa *k, oa_peer *out, size_t cap)
{
    size_t i;
    (void)k;
    for (i = 0; i < 700 && i < cap; i++)
        peer(&out[i], i + 1);
    return 700;
}

int oa_find(oa *k, const char *callsign, oa_peer *out)
{
    (void)k;
    if (strcmp(callsign, "PEER7"))
        return -1;
    peer(out, FAKE_ONE);
    return 0;
}

void oa_get_status(oa *k, oa_status *out)
{
    out->state = k->state;
    out->holding = k->holding;
    out->device_login = 1;
    out->peers = 11;
    out->peers_direct = 12;
    out->rtt_ms = 13;
    out->demand_hz = 14.5f;
    out->events = 15;
    out->messages_in = 16;
    out->messages_out = 17;
    out->states_in = 18;
    out->states_out = 19;
    out->reconnects = 20;
    out->resumes = 21;
    snprintf(out->callsign, sizeof out->callsign, "VPT123");
}

const char *oa_version(void)
{
    return "openfsd-adapter fake";
}

/* ---- voice: every call leaves what it got in k->heard, field by field ---- */

const char *fake_heard(oa *k)
{
    return k->heard;
}

/* From now on n frames can be received. */
void fake_frames(oa *k, int n, int format)
{
    lock_on(&k->vlock);
    k->frames += n;
    k->format = format;
    lock_off(&k->vlock);
}

/* One of each event of voice. */
void fake_voice_events(oa *k)
{
    node *n = add(k, OA_EV_VOICE);
    n->ev.code = OA_VOICE_MUTED;
    n->ev.flags = OA_VOICE_NO_MIC | OA_VOICE_NO_SPEAKER;
    n->ev.msg.code = 90;
    n->ev.text = keep(n, "A supervisor muted you.");
    n = add(k, OA_EV_TALK);
    n->ev.code = 1;
    n->ev.flags = 1; /* the second radio */
    n->ev.session = 5;
    n->ev.peer.session = 5;
    n->ev.peer.kind = OA_ATC;
    memcpy(n->ev.peer.callsign, "EIDW_TWR", 9);
    n->ev.msg.nfreq = 1;
    n->ev.msg.freq_khz[0] = 118600;
    n->ev.msg.op = 65535;
    n->ev.msg.code = 200;
    n = add(k, OA_EV_TRANSMIT);
    n->ev.flags = (int32_t)0x80000001u;
    n->ev.msg.code = 1;
    n = add(k, OA_EV_VOICE_KEY);
    n->ev.code = 1;
    n->ev.text = keep(n, "key LeftCtrl");
    n->ev.msg.name = keep(n, "Left Ctrl");
    add(k, OA_EV_VOICE_KEY);
    add(k, OA_EV_VOICE_DEVICES);
    wake(k);
}

int oa_voice_start(oa *k, const oa_voice_config *c, char *err, size_t err_cap)
{
    if (c->size != sizeof *c || c->mode < OA_VOICE_OPUS || c->mode > OA_VOICE_PCM || k->voice) {
        snprintf(err, err_cap, "%s", k->voice ? "voice has started already" : "no such mode");
        return -1;
    }
    snprintf(k->heard, sizeof k->heard, "%d|%d|%d|%d|%d|%d|%s", (int)c->mode, (int)c->receive, (int)c->format,
             (int)c->bitrate, (int)c->stand_ins, (int)c->client_ptt, c->settings_file ? c->settings_file : "-");
    lock_on(&k->vlock);
    k->voice = c->mode;
    k->frames = k->played = 0;
    lock_off(&k->vlock);
    return 0;
}

void oa_voice_stop(oa *k)
{
    int wait = 1;
    lock_on(&k->vlock);
    k->voice = 0;
    lock_off(&k->vlock);
    while (wait) {
        lock_on(&k->vlock);
        wait = k->inside;
        lock_off(&k->vlock);
        if (wait)
            nap();
    }
}

static int put_sites(char *t, size_t cap, uint32_t n, const uint8_t *site)
{
    int at = snprintf(t, cap, "|%u:", (unsigned)n);
    uint32_t i;
    for (i = 0; i < n; i++)
        at += snprintf(t + at, cap - (size_t)at, "%u,", (unsigned)site[i]);
    return at;
}

int oa_set_radios(oa *k, const oa_radios *r)
{
    uint32_t i;
    int at = 0;
    if (r->size != sizeof *r)
        return -1;
    for (i = 0; i < r->n; i++) {
        const oa_radio *a = &r->radio[i];
        at += snprintf(k->heard + at, sizeof k->heard - (size_t)at, "%d|%u|%d|%d|%d|%d|%d|%.2f", (int)a->index,
                       (unsigned)a->freq_khz, (int)a->rx, (int)a->tx, (int)a->group, (int)a->mute, (int)a->speaker,
                       (double)a->volume);
        at += put_sites(k->heard + at, sizeof k->heard - (size_t)at, a->nsites, a->site);
        at += snprintf(k->heard + at, sizeof k->heard - (size_t)at, ";");
    }
    return 0;
}

int oa_set_sites(oa *k, const oa_sites *s)
{
    uint32_t i;
    int at = 0;
    if (s->size != sizeof *s)
        return -1;
    for (i = 0; i < s->n; i++)
        at += snprintf(k->heard + at, sizeof k->heard - (size_t)at, "%u|%.2f|%.2f|%.1f|%d;", (unsigned)s->site[i].id,
                       s->site[i].lat, s->site[i].lon, s->site[i].height_ft, (int)s->site[i].above_ground);
    return 0;
}

void oa_ptt(oa *k, uint32_t radios, int on)
{
    snprintf(k->heard, sizeof k->heard, "ptt %x %d", (unsigned)radios, on);
}

int oa_voice_send(oa *k, uint32_t radios, const void *opus, size_t len, int last)
{
    if (k->voice != OA_VOICE_OPUS || len > 160)
        return -1;
    snprintf(k->heard, sizeof k->heard, "send %x %u %d %d", (unsigned)radios, (unsigned)len,
             len ? ((const unsigned char *)opus)[len - 1] : -1, last);
    return 0;
}

static void frame(oa *k, oa_voice_frame *f)
{
    int i;
    f->flags = OA_FRAME_BEGIN | OA_FRAME_COUPLED;
    f->seq = (uint32_t)++k->played;
    f->lost = 2;
    f->format = k->format;
    for (i = 0; i < OA_SOUND_SAMPLES; i++) {
        k->pcm[i] = (float)i / 1024.0f;
        k->pcm16[i] = (short)-i;
    }
    memset(k->packet, 0xab, sizeof k->packet);
    f->data = k->format == OA_SOUND_F32 ? (const void *)k->pcm : k->format == OA_SOUND_S16 ? (const void *)k->pcm16 : k->packet;
    f->len = k->format == OA_SOUND_F32 ? sizeof k->pcm : k->format == OA_SOUND_S16 ? sizeof k->pcm16 : sizeof k->packet;
    f->nheard = f->ntalkers = OA_HEARD_MAX;
    for (i = 0; i < OA_HEARD_MAX; i++) {
        f->heard[i].index = i;
        f->heard[i].freq_khz = 118000u + (uint32_t)i;
        f->heard[i].ratio = 0.5f + (float)i / 16.0f;
        f->heard[i].quality = 100u + (uint32_t)i;
        f->talker[i].session = 0x100000000ull + (uint64_t)i;
        snprintf(f->talker[i].callsign, sizeof f->talker[i].callsign, "TALK%d", i);
        f->talker[i].transmission = 60000u + (uint32_t)i;
        f->talker[i].flags = i % 4;
        f->talker[i].ratio = 0.25f + (float)i / 16.0f;
        f->talker[i].quality = 200u + (uint32_t)i;
    }
}

int oa_voice_next(oa *k, oa_voice_frame *out, int timeout_ms)
{
    int r = 0;
    lock_on(&k->vlock);
    k->inside++;
    for (;;) {
        if (k->voice != OA_VOICE_OPUS || out->size != sizeof *out) {
            r = -1;
            break;
        }
        if (k->frames > 0) {
            k->frames--;
            frame(k, out);
            r = 1;
            break;
        }
        if (timeout_ms-- <= 0)
            break;
        lock_off(&k->vlock);
        nap();
        lock_on(&k->vlock);
    }
    k->inside--;
    lock_off(&k->vlock);
    return r;
}

void oa_voice_put_pcm(oa *k, const float *pcm, size_t n)
{
    snprintf(k->heard, sizeof k->heard, "put %u %.2f", (unsigned)n, n ? (double)pcm[n - 1] : 0.0);
}

void oa_voice_get_pcm(oa *k, float *headset, float *speaker, size_t n)
{
    size_t i;
    (void)k;
    for (i = 0; i < n; i++) {
        headset[i] = 0.25f;
        if (speaker)
            speaker[i] = 0.5f;
    }
}

void oa_voice_settings_init(oa_voice_settings *s)
{
    uint32_t size = s->size;
    memset(s, 0, sizeof *s);
    s->size = size;
}

int oa_voice_set(oa *k, const oa_voice_settings *s)
{
    if (s->size != sizeof *s)
        return -1;
    snprintf(k->heard, sizeof k->heard, "%d|%s|%s|%s|%.2f|%.2f|%.2f|%.2f|%d|%d|%d|%d|%s", (int)s->latency,
             s->input ? s->input : "-", s->headset ? s->headset : "-", s->speaker ? s->speaker : "-",
             (double)s->mic_volume, (double)s->headset_volume, (double)s->speaker_volume, (double)s->sidetone,
             (int)s->auto_gain, (int)s->effects, (int)s->hf_squelch, (int)s->listen, s->ptt ? s->ptt : "-");
    return 0;
}

void oa_voice_focus(oa *k, int in_front)
{
    snprintf(k->heard, sizeof k->heard, "focus %d", in_front);
}

void oa_voice_learn(oa *k, int on)
{
    snprintf(k->heard, sizeof k->heard, "learn %d", on);
}

size_t oa_voice_devices(oa *k, oa_audio_device *out, size_t cap)
{
    (void)k;
    if (cap < 2)
        return 2;
    memset(out, 0, 2 * sizeof *out);
    snprintf(out[0].id, sizeof out[0].id, "{0.0.1}.mic");
    snprintf(out[0].name, sizeof out[0].name, "Microphone \xc3\xa9");
    out[0].input = 1;
    snprintf(out[1].id, sizeof out[1].id, "{0.0.0}.out");
    snprintf(out[1].name, sizeof out[1].name, "Headset");
    out[1].is_default = 1;
    return 2;
}

int oa_voice_loop(oa *k, int loop, const oa_recording *r)
{
    uint32_t i, bytes = 0;
    int at;
    if (!r) {
        snprintf(k->heard, sizeof k->heard, "loop %d off", loop);
        return 0;
    }
    if (r->size != sizeof *r || !r->npackets)
        return -1;
    at = snprintf(k->heard, sizeof k->heard, "loop %d|%u|%u|", loop, (unsigned)r->freq_khz, (unsigned)r->pause_ms);
    for (i = 0; i < r->npackets; i++) {
        at += snprintf(k->heard + at, sizeof k->heard - (size_t)at, "%u=%u,", (unsigned)r->len[i], (unsigned)r->data[bytes]);
        bytes += r->len[i];
    }
    (void)put_sites(k->heard + at, sizeof k->heard - (size_t)at, r->nsites, r->site);
    return 0;
}

void oa_get_voice_status(oa *k, oa_voice_status *out)
{
    uint32_t size = out->size;
    uint32_t *u = &out->frames_in;
    int i;
    memset(out, 0, sizeof *out);
    out->size = size;
    out->state = k->voice ? OA_VOICE_READY : OA_VOICE_STOPPED;
    out->offered = 1;
    out->problems = OA_VOICE_NO_SOUND_IN;
    out->seconds = 120;
    out->receiving = 2;
    out->transmitting = 3;
    out->keyed = 4;
    out->mic_level = 0.25f;
    out->headset_level = 0.5f;
    out->speaker_level = 0.75f;
    out->delay_ms = 60;
    out->jitter_ms = 5;
    out->loss_in = 10;
    out->loss_out = 20;
    out->copies = 1;
    for (i = 0; i < 9; i++)
        u[i] = 101u + (uint32_t)i;
    snprintf(out->input, sizeof out->input, "in");
    snprintf(out->headset, sizeof out->headset, "head");
    snprintf(out->speaker, sizeof out->speaker, "speak");
    snprintf(out->text, sizeof out->text, "a sentence");
    for (i = 0; i < OA_RADIOS; i++) {
        out->radio[i].session = 500u + (uint64_t)i;
        snprintf(out->radio[i].callsign, sizeof out->radio[i].callsign, "R%d", i);
        out->radio[i].freq_khz = 118000u + (uint32_t)i;
        out->radio[i].receiving = i % 2;
        out->radio[i].transmitting = i % 3 == 0;
        out->radio[i].quality = 200u + (uint32_t)i;
    }
}

#include "../../../../tests/adapter/fake_sweatbox.h"

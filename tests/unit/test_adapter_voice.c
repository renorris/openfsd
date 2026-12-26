/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice in the adapter library (src/adapter/voice.c), from one adapter's
 * calls to another's through the real v2 server on the simulated network: a
 * tone that has to arrive, whose it is, and what the client is told of it, in
 * every mode and with loss. The clients here do what adapter.h asks of them:
 * one takes frames, one has samples, each at its own pace. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "sim.h"
#include "suites.h"

#include "adapter/adapter.h"
#include "adapter/core.h"
#include "adapter/files.h"
#include "adapter/hub.h"
#include "adapter/voice.h"
#include "adapter/voicerun.h"
#include "audio/backend.h"
#include "core/atomic.h"
#include "core/buf.h"
#include "crypto/keytext.h"
#include "crypto/noise.h"
#include "net/fs.h"
#include "net/loop.h"
#include "store/store.h"
#include "v2/opus.h"
#include "v2srv/v2srv.h"
#include "voice/codec.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */
#include "text/adapter.h"
#include "text/voice.h"

#define SEC 1000000ull
#define MS 1000ull
#define MAXC 4
#define PI 3.14159265358979323846
#define TOWER 118600u
#define APPROACH 121100u
#define BURST 24130u             /* samples: 100 ms of tone in every half second, never at the same place in a frame */

/* ---- the network and its clients ----------------------------------------------------- */

typedef struct {
    int type, code, flags, mcode, op;
    uint32_t freq;
    uint64_t session, t;
    char callsign[16], text[160], label[16];
} vrec;

typedef struct vw vw;
typedef struct {
    vw *w;
    int idx;
    int64_t off;
    uint16_t port;
    hub *hb;
    acore *a;
    avoice *av;
    acore_config cfg;
    sim_node *n;
    int own, asked;              /* the lock: what it says, how often it was asked */
    double lat, lon, alt;
    uint64_t own_at;
    vrec *ev;
    size_t nev, capev;
    int state;                   /* of the last OA_EV_VOICE */
    /* its engine */
    int mode, receive, format;
    uint64_t sound_at, next_due;
    voice_encoder *enc;
    voice_decoder *dec;
    double tone, phase;          /* the microphone hears this many Hz; 0: silence */
    int bursts;                  /* a tone now and then, for the delay */
    size_t burst_at;
    int sending;                 /* mode OPUS: its key is down */
    uint32_t send_radios;
    unsigned made;
    /* what it heard */
    float *pcm;                  /* all of it, by the clock: silence where nothing came */
    size_t npcm, cappcm;
    unsigned frames, begins, ends, stand_ins, lost, named, unnamed, wrong, coupled;
    uint32_t seq, tx;
    oa_voice_frame last;
    char heard[16];
    uint32_t quality;
    uint64_t first_at, last_at;
} cl;

struct vw {
    sim sm;
    sim_node *sn;
    v2srv *v;
    v2srv_config cfg;
    store *db;
    tp_addr saddr;
    cl c[MAXC];
    int nc;
    uint64_t voice_up;           /* VOICE packets the clients gave to the network */
};

static void w_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    memset(out, 0, sizeof *out);
    if (len != 2 || memcmp(secret, "pw", 2) != 0)
        return;
    out->ok = 1;
    out->max_rating = cid == 1000 ? 12 : 5;
}

static uint64_t w_clock(void *ud) { return ((vw *)ud)->sm.now; }
static long long w_unix(void *ud) { return 1800000000000LL + (long long)(((vw *)ud)->sm.now / 1000u); }
static void w_emit(void *ud, const tp_addr *to, const uint8_t *p, size_t n)
{
    vw *w = ud;
    sim_transmit(&w->sm, w->sn, to, p, n);
}
static uint64_t w_pump(sim *s, sim_node *n, uint64_t now)
{
    vw *w = n->ud;
    (void)s;
    return w->v ? v2srv_poll(w->v, now) : UINT64_MAX;
}

static void server_up(vw *w)
{
    w->v = v2srv_start(&w->cfg, NULL, NULL, NULL);
    T_ASSERT(w->v != NULL);
    if (w->sn == NULL) {
        w->sn = sim_add(&w->sm, v2srv_endpoint(w->v), &w->saddr, 0);
        w->sn->pump = w_pump;
        w->sn->ud = w;
        w->sn->out.delay_us = 5 * MS;
    } else {
        w->sn->ep = v2srv_endpoint(w->v);
    }
}

static void w_init(vw *w, uint64_t seed, int voice)
{
    uint8_t priv[32];
    int i;
    memset(w, 0, sizeof *w);
    sim_init(&w->sm, seed);
    memset(priv, 0x21, sizeof priv);
    w->saddr = sim_addr4(10, 0, 0, 1, 6810);
    w->db = store_open(":memory:");
    T_ASSERT(w->db != NULL);
    for (i = 1000; i <= 1010; i++) {
        store_user u;
        memset(&u, 0, sizeof u);
        u.cid = i;
        memcpy(u.first_name, "User", 5);
        memcpy(u.password_hash, "x", 2);
        u.network_rating = 5;
        T_EQ_INT(store_user_create(w->db, &u), 0);
    }
    v2srv_config_defaults(&w->cfg);
    w->cfg.external = 1;
    w->cfg.listen = "10.0.0.1:6810";
    noise_keypair_from_private(&w->cfg.key, priv);
    w->cfg.auth = w_auth;
    w->cfg.emit = w_emit;
    w->cfg.emit_ud = w;
    w->cfg.random = sim_random_cb;
    w->cfg.random_ud = &w->sm;
    w->cfg.build_threads = 0;
    w->cfg.db = w->db;
    w->cfg.unix_ms = w_unix;
    w->cfg.unix_ud = w;
    w->cfg.clock = w_clock;
    w->cfg.clock_ud = w;
    w->cfg.voice = voice;
    server_up(w);
}

static uint64_t c_now(const cl *c) { return (uint64_t)((int64_t)c->w->sm.now + c->off); }

static void cut(char *dst, size_t cap, const char *src)
{
    size_t n = src ? strlen(src) : 0u;
    if (n >= cap)
        n = cap - 1u;
    if (n)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

static void c_events(cl *c)
{
    oa_event ev;
    memset(&ev, 0, sizeof ev);
    ev.size = sizeof ev;
    while (hub_next(c->hb, c_now(c), &ev)) {
        vrec *r;
        if (c->nev == c->capev) {
            c->capev = c->capev ? 2u * c->capev : 64u;
            c->ev = realloc(c->ev, c->capev * sizeof *c->ev);
            T_ASSERT(c->ev != NULL);
        }
        r = &c->ev[c->nev++];
        memset(r, 0, sizeof *r);
        r->type = ev.type;
        r->code = ev.code;
        r->flags = ev.flags;
        r->session = ev.session;
        r->t = c->w->sm.now;
        r->mcode = ev.msg.code;
        r->op = ev.msg.op;
        r->freq = ev.msg.freq_khz[0];
        cut(r->callsign, sizeof r->callsign, ev.peer.callsign);
        cut(r->label, sizeof r->label, ev.peer.label);
        cut(r->text, sizeof r->text, ev.text);
        T_ASSERT(ev.text != NULL);
        if (ev.type == OA_EV_VOICE)
            c->state = ev.code;
        ev.size = sizeof ev;
    }
}

static size_t count(const cl *c, int type, int code)
{
    size_t i, n = 0;
    for (i = 0; i < c->nev; i++)
        n += c->ev[i].type == type && (code < 0 || c->ev[i].code == code);
    return n;
}

static const vrec *last_ev(const cl *c, int type)
{
    size_t i;
    for (i = c->nev; i-- > 0;)
        if (c->ev[i].type == type)
            return &c->ev[i];
    return NULL;
}

/* ---- its sound ---- */

static void tone(cl *c, float *x, size_t n)
{
    size_t i;
    for (i = 0; c->bursts && i < n; i++) {
        size_t at = c->burst_at++ % BURST;
        x[i] = at < BURST / 5u ? (float)(0.3 * sin(2.0 * PI * 1000.0 * (double)at / 48000.0)) : 0.0f;
    }
    for (i = 0; !c->bursts && i < n; i++) {
        x[i] = c->tone > 0.0 ? (float)(0.3 * sin(c->phase)) : 0.0f;
        c->phase = fmod(c->phase + 2.0 * PI * c->tone / 48000.0, 2.0 * PI);
    }
}

static void hear(cl *c, const float *x, size_t n)
{
    if (c->npcm + n > c->cappcm) {
        c->cappcm = c->cappcm ? 2u * c->cappcm : 65536u;
        c->pcm = realloc(c->pcm, c->cappcm * sizeof *c->pcm);
        T_ASSERT(c->pcm != NULL);
    }
    memcpy(c->pcm + c->npcm, x, n * sizeof *x);
    c->npcm += n;
}

/* The share of the sound since sample `from` that is at hz, and how loud it
 * is altogether. */
static double share(const cl *c, size_t from, double hz, double *rms)
{
    double all = 0.0, s0, s1 = 0.0, s2 = 0.0, k = 2.0 * cos(2.0 * PI * hz / 48000.0), p = 0.0;
    size_t i, n = 0;
    for (i = from; i < c->npcm; i++) {
        double x = (double)c->pcm[i];
        s0 = x + k * s1 - s2;
        s2 = s1;
        s1 = s0;
        all += x * x;
        if (++n % 960u == 0) { /* 20 ms at a time: the phase may jump at a lost frame */
            p += (s1 * s1 + s2 * s2 - k * s1 * s2) * 2.0 / 960.0;
            s1 = s2 = 0.0;
        }
    }
    if (rms != NULL)
        *rms = n > 0 ? sqrt(all / (double)n) : 0.0;
    return all > 0.0 ? p / all : 0.0;
}

static void c_frame(cl *c, const oa_voice_frame *f)
{
    float x[OA_SOUND_SAMPLES];
    size_t i;
    const oa_talker *t = &f->talker[0];
    T_ASSERT(f->nheard >= 1 && f->ntalkers >= 1);
    T_EQ_INT(f->size, sizeof *f);
    T_ASSERT(f->seq > c->seq || c->receive == OA_RECEIVE_RAW);
    if (c->receive == OA_RECEIVE_RENDERED)
        T_EQ_INT(f->seq, c->seq + 1u);
    else if ((f->flags & OA_FRAME_BEGIN) != 0)
        T_ASSERT(f->seq > c->seq);
    else if (t->transmission == c->tx)
        T_EQ_INT(f->seq, c->seq + 1u + f->lost);
    c->seq = f->seq;
    c->tx = t->transmission;
    c->begins += (f->flags & OA_FRAME_BEGIN) != 0;
    c->ends += (f->flags & OA_FRAME_END) != 0;
    c->stand_ins += (f->flags & OA_FRAME_STAND_IN) != 0;
    c->lost += f->lost;
    c->coupled += (f->flags & OA_FRAME_COUPLED) != 0;
    c->frames++;
    if (c->first_at == 0)
        c->first_at = c->w->sm.now;
    c->last_at = c->w->sm.now;
    c->quality = f->heard[0].quality;
    T_ASSERT(f->heard[0].quality >= 26 && f->heard[0].quality <= 255);
    T_ASSERT(f->heard[0].ratio >= 0.1f && f->heard[0].ratio <= 1.0f);
    if (t->session != 0) {
        c->named++;
        T_ASSERT(t->callsign[0] != '\0');
        cut(c->heard, sizeof c->heard, t->callsign);
    } else {
        c->unnamed++;
        T_EQ_STR(t->callsign, "");
    }
    c->last = *f;
    if (f->format == OA_SOUND_F32) {
        T_EQ_INT(f->len, 960 * sizeof(float));
        memcpy(x, f->data, sizeof x);
    } else if (f->format == OA_SOUND_S16) {
        int16_t s[OA_SOUND_SAMPLES];
        T_EQ_INT(f->len, sizeof s);
        memcpy(s, f->data, sizeof s);
        for (i = 0; i < OA_SOUND_SAMPLES; i++)
            x[i] = (float)s[i] / 32768.0f;
    } else if (c->receive == OA_RECEIVE_RAW) {
        T_ASSERT(f->len >= 1 && f->len <= VOICE_OPUS_MAX);
        if (f->flags & (OA_FRAME_END | OA_FRAME_STAND_IN))
            voice_conceal(c->dec, x, VOICE_FRAME);
        else if (voice_decode(c->dec, f->data, f->len, x) != 0)
            c->wrong++;
    } else if (voice_decode_local(c->dec, f->data, f->len, x) != 0) {
        c->wrong++;
    }
    hear(c, x, OA_SOUND_SAMPLES);
}

static void c_sound(cl *c, uint64_t now)
{
    float x[OA_SOUND_SAMPLES], y[OA_SOUND_SAMPLES];
    oa_voice_frame f;
    uint64_t due;
    if (c->mode == 0)
        return;
    if (c->mode == OA_VOICE_OPUS) {
        int r;
        memset(&f, 0, sizeof f);
        f.size = sizeof f;
        while ((r = avoice_next(c->av, &f, now, &due)) == 1)
            c_frame(c, &f);
        c->next_due = due;
    }
    if (now < c->sound_at)
        return;
    if (c->mode == OA_VOICE_PCM) { /* 10 ms blocks */
        c->sound_at += 10 * MS;
        tone(c, x, 480);
        avoice_put(c->av, x, 480, now);
        avoice_get(c->av, x, y, 480, now);
        hear(c, x, 480);
    } else {
        c->sound_at += 20 * MS;
        if (c->sending) {
            uint8_t opus[VOICE_OPUS_MAX];
            int n;
            tone(c, x, OA_SOUND_SAMPLES);
            n = voice_encode(c->enc, x, opus);
            T_ASSERT(n > 0);
            if (avoice_send(c->av, c->send_radios, opus, (size_t)n, 0, now) == 0)
                c->made++;
        }
    }
}

static uint64_t c_step(cl *c)
{
    uint64_t now = c_now(c), next;
    if (c->alt > 0.0 && now >= c->own_at) { /* a simulator at 5 Hz */
        oa_own o;
        memset(&o, 0, sizeof o);
        o.size = sizeof o;
        o.lat = c->lat;
        o.lon = c->lon;
        o.alt_ft = c->alt;
        o.have_velocity = 1;
        o.xpdr = OA_XPDR_MODE_C;
        o.squawk = 2000;
        T_EQ_INT(hub_set_own(c->hb, &o, now), 0);
        c->own_at = now + 200 * MS;
    }
    c_sound(c, now);
    next = acore_poll(c->a, now);
    c_events(c);
    c_sound(c, now); /* what the poll brought */
    if (c->alt > 0.0 && c->own_at < next)
        next = c->own_at;
    if (c->mode != 0 && c->sound_at < next)
        next = c->sound_at;
    if (c->mode == OA_VOICE_OPUS && c->next_due < next)
        next = c->next_due;
    return next;
}

static uint64_t c_pump(sim *s, sim_node *n, uint64_t now)
{
    cl *c = n->ud;
    (void)s;
    (void)now;
    return c->a != NULL ? c_step(c) : UINT64_MAX;
}

static int c_created(void *ud, v2c *v)
{
    cl *c = ud;
    tp_addr a = sim_addr4(10, 0, 2, (uint8_t)(c->idx + 1), c->port++);
    c->n = sim_add(&c->w->sm, v2c_endpoint(v), &a, c->off);
    c->n->pump = c_pump;
    c->n->ud = c;
    c->n->out.delay_us = 5 * MS;
    return 0;
}
static void c_freeing(void *ud, v2c *v)
{
    cl *c = ud;
    size_t i;
    for (i = 0; i < c->w->sm.nnodes; i++)
        if (c->w->sm.nodes[i].ep == v2c_endpoint(v))
            c->w->sm.nodes[i].ep = NULL;
}
static void c_voice_out(void *ud, const tp_addr *to, const uint8_t *p, size_t n)
{
    cl *c = ud;
    c->w->voice_up++;
    sim_transmit(&c->w->sm, c->n, to, p, n);
}
static int c_own(void *ud, uint32_t cid, int take)
{
    cl *c = ud;
    T_ASSERT(cid >= 1000);
    c->asked += take;
    return take ? c->own : 0;
}

static cl *c_new(vw *w)
{
    cl *c = &w->c[w->nc];
    avoice_config vc;
    memset(c, 0, sizeof *c);
    c->w = w;
    c->idx = w->nc++;
    c->off = (int64_t)(c->idx + 1) * 700001;
    c->port = 40000;
    c->own = 1;
    c->state = -1;
    c->hb = hub_new(NULL, NULL);
    memset(&vc, 0, sizeof vc);
    vc.h = c->hb;
    vc.own = c_own;
    vc.ud = c;
    c->av = avoice_new(&vc);
    c->cfg.servers[0].addr = w->saddr;
    memcpy(c->cfg.servers[0].pub, w->cfg.key.pub, 32);
    c->cfg.nservers = 1;
    c->cfg.network = "testnet";
    c->cfg.client_name = "unit test";
    c->cfg.hold_ms = 60000;
    c->cfg.v2c_created = c_created;
    c->cfg.v2c_freeing = c_freeing;
    c->cfg.ud = c;
    c->cfg.random = sim_random_cb;
    c->cfg.random_ud = &w->sm;
    c->cfg.voice = c->av;
    c->cfg.voice_out = c_voice_out;
    c->cfg.voice_out_ud = c;
    c->a = acore_new(&c->cfg, c->hb, c_now(c));
    c->enc = voice_encoder_new(16000, 5);
    c->dec = voice_decoder_new();
    T_ASSERT(c->hb && c->av && c->a && c->enc && c->dec);
    return c;
}

static void w_run(vw *w, uint64_t us)
{
    uint64_t end = w->sm.now + us;
    while (w->sm.now < end) {
        int i;
        for (i = 0; i < w->nc; i++) /* also those without a connection */
            if (w->c[i].a != NULL)
                (void)c_step(&w->c[i]);
        (void)sim_run(&w->sm, w->sm.now + 20 * MS < end ? w->sm.now + 20 * MS : end, NULL, NULL);
    }
}

static void w_free(vw *w)
{
    int i;
    size_t k;
    for (i = 0; i < w->nc; i++) {
        cl *c = &w->c[i];
        acore_free(c->a);
        c->a = NULL;
        avoice_free(c->av);
        hub_free(c->hb);
        voice_encoder_free(c->enc);
        voice_decoder_free(c->dec);
        free(c->ev);
        free(c->pcm);
    }
    for (k = 0; k < w->sm.nnodes; k++)
        w->sm.nodes[k].ep = NULL;
    v2srv_stop(w->v);
    store_close(w->db);
    sim_free(&w->sm);
}

static void login(cl *c, int role, const char *cs, uint32_t cid, int rating)
{
    oa_login l;
    memset(&l, 0, sizeof l);
    l.size = sizeof l;
    l.role = role;
    l.callsign = cs;
    l.password = "pw";
    l.real_name = "Test User";
    l.cid = cid;
    l.rating = rating;
    T_EQ_INT(hub_connect(c->hb, &l), 0);
}

/* In an aircraft, some miles north of Dublin. */
static void pilot(cl *c, const char *cs, uint32_t cid, double miles, double alt)
{
    c->lat = 53.42 + miles / 60.0;
    c->lon = -6.27;
    c->alt = alt;
    login(c, OA_PILOT, cs, cid, 1);
}

static void tower(cl *c, const char *cs, uint32_t cid, uint32_t freq, int rating)
{
    oa_controller p;
    login(c, OA_ATC, cs, cid, rating);
    memset(&p, 0, sizeof p);
    p.size = sizeof p;
    p.facility = 4;
    p.range_nm = 50;
    p.nfreq = freq != 0 ? 1u : 0u;
    p.freq_khz[0] = freq;
    p.ncentres = 1;
    p.lat[0] = 53.42;
    p.lon[0] = -6.27;
    T_EQ_INT(hub_set_controller(c->hb, &p), 0);
}

static void voice_on(cl *c, int mode, int receive, int format)
{
    oa_voice_config v;
    const char *why;
    memset(&v, 0, sizeof v);
    v.size = sizeof v;
    v.mode = mode;
    v.receive = receive;
    v.format = format;
    why = avoice_open(c->av, &v);
    if (why != NULL)
        t_fail(__FILE__, __LINE__, "avoice_open: %s", why);
    c->mode = mode;
    c->receive = receive;
    c->format = format;
    c->seq = 0;
    c->sound_at = c_now(c);
}

static void voice_off(cl *c)
{
    avoice_close(c->av);
    c->mode = 0;
}

static oa_radios g_radios;
static void radio(int i, uint32_t freq, int tx)
{
    oa_radio *r = &g_radios.radio[g_radios.n++];
    g_radios.size = sizeof g_radios;
    memset(r, 0, sizeof *r);
    r->index = i;
    r->freq_khz = freq;
    r->rx = 1;
    r->tx = tx;
    r->volume = 1.0f;
}
/* An observer in a chair at Dublin. */
static void observer(cl *c, const char *cs, uint32_t cid)
{
    oa_controller p;
    login(c, OA_OBSERVER, cs, cid, 1);
    memset(&p, 0, sizeof p);
    p.size = sizeof p;
    p.range_nm = 50;
    p.ncentres = 1;
    p.lat[0] = 53.42;
    p.lon[0] = -6.27;
    T_EQ_INT(hub_set_controller(c->hb, &p), 0);
}

/* The set made with radio() since the last tune(). */
static void tune(cl *c)
{
    g_radios.size = sizeof g_radios;
    T_EQ_INT(avoice_radios(c->av, &g_radios), 0);
    memset(&g_radios, 0, sizeof g_radios);
}
static void tune1(cl *c, uint32_t freq)
{
    radio(0, freq, 1);
    tune(c);
}

/* Press or let go, whichever way the client has. */
static void key(cl *c, int on)
{
    if (c->mode == OA_VOICE_PCM) {
        avoice_ptt(c->av, 0, on);
        return;
    }
    if (c->sending && !on)
        (void)avoice_send(c->av, c->send_radios, NULL, 0, 1, c_now(c));
    c->sending = on;
    c->send_radios = 1;
}

static void forget(cl *c)
{
    c->nev = 0;
    c->npcm = 0;
    c->frames = c->begins = c->ends = c->stand_ins = c->lost = c->named = c->unnamed = c->wrong = c->coupled = 0;
    c->first_at = c->last_at = 0;
    c->heard[0] = '\0';
}

static oa_voice_status status(cl *c)
{
    static oa_voice_status st;
    memset(&st, 0, sizeof st);
    st.size = sizeof st;
    avoice_get_status(c->av, &st);
    return st;
}

static uint64_t session(cl *c)
{
    oa_status st;
    v2c *v = acore_v2c(c->a);
    memset(&st, 0, sizeof st);
    st.size = sizeof st;
    hub_get_status(c->hb, &st);
    return st.state == 2 && v != NULL ? v2c_session(v) : 0;
}

/* ---- the tests ------------------------------------------------------------------------------ */

/* From one to the other: 4 s of a tone. */
static void talk(uint64_t seed, double loss, int from, int mode, int receive, int format)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b;
    double rms, part;
    const vrec *e;
    oa_voice_status st;
    T_ASSERT(w != NULL);
    w_init(w, seed, 1);
    a = c_new(w);
    b = c_new(w);
    pilot(a, "EIN123", 1001, 5.0, 5000.0);
    pilot(b, "BAW456", 1002, 12.0, 7000.0);
    voice_on(a, from, OA_RECEIVE_RAW, OA_SOUND_OPUS);
    voice_on(b, mode, receive, format);
    tune1(a, TOWER);
    radio(0, 123450, 1);
    radio(3, TOWER, 0);
    tune(b);
    w_run(w, 4 * SEC);
    T_EQ_INT(a->state, OA_VOICE_READY);
    T_EQ_INT(b->state, OA_VOICE_READY);
    a->n->out.loss = loss;
    w->sn->out.loss = loss;
    a->tone = 1000.0;
    key(a, 1); /* the first seconds teach the sender that it loses some */
    w_run(w, 4 * SEC);
    if (loss == 0.0)
        T_EQ_INT(status(a).copies, 0);
    else if (loss >= 0.1)
        T_EQ_INT(status(a).copies, 1);
    st = status(b);
    T_EQ_INT(st.receiving, 1u << 3);
    T_EQ_INT(st.radio[3].receiving, 1);
    T_EQ_INT(st.radio[3].freq_khz, TOWER);
    T_EQ_STR(st.radio[3].callsign, "EIN123");
    T_ASSERT(st.radio[3].quality > 200);
    T_EQ_INT(status(a).transmitting, 1);
    T_EQ_INT(status(a).radio[0].transmitting, 1);
    key(a, 0);
    w_run(w, 1 * SEC);
    T_EQ_INT(status(a).transmitting, 0);
    T_EQ_INT(status(b).receiving, 0);
    T_EQ_INT(count(a, OA_EV_TRANSMIT, 1), 1);
    T_EQ_INT(count(a, OA_EV_TRANSMIT, 0), 1);
    T_EQ_INT(last_ev(a, OA_EV_TRANSMIT)->flags, 1);
    T_EQ_INT(count(b, OA_EV_TALK, 1), 1);
    T_EQ_INT(count(b, OA_EV_TALK, 0), 1);
    e = last_ev(b, OA_EV_TALK);
    T_EQ_INT(e->flags, 3);
    T_EQ_INT(e->freq, TOWER);
    T_EQ_STR(e->callsign, "EIN123");
    T_EQ_STR(e->label, "EIN123");
    T_ASSERT(e->session == session(a) && e->session != 0);
    T_ASSERT(e->op >= 1 && e->mcode >= 26);

    /* and what it sounds like, the key pressed again */
    forget(b);
    key(a, 1);
    w_run(w, 4 * SEC);
    key(a, 0);
    w_run(w, 500 * MS);
    part = share(b, 0, 1000.0, &rms);
    if (loss == 0.0) {
        T_ASSERT(part > (receive == OA_RECEIVE_RAW && mode == OA_VOICE_OPUS ? 0.95 : 0.8));
        T_EQ_INT(b->lost, 0);
    } else {
        T_ASSERT(part > 0.6);
    }
    T_ASSERT(rms > 0.05);
    if (mode == OA_VOICE_OPUS) {
        T_EQ_INT(b->begins, 1);
        T_EQ_INT(b->ends, 1);
        T_EQ_INT(b->wrong, 0);
        T_EQ_STR(b->heard, "EIN123");
        T_EQ_INT(b->last.heard[0].index, 3);
        T_EQ_INT(b->last.heard[0].freq_khz, TOWER);
        T_ASSERT((b->last.flags & OA_FRAME_END) != 0 && (b->last.talker[0].flags & OA_TALKER_END) != 0);
        T_ASSERT(b->frames >= 180 && b->frames <= 230);
        if (loss <= 0.02) {
            /* the noise opens with the first packet, maybe a moment before the name */
            T_ASSERT(b->unnamed <= (receive == OA_RECEIVE_RAW ? 0u : 1u) || loss > 0.0);
            T_ASSERT(b->lost <= (loss > 0.0 ? 12u : 0u));
        }
        T_ASSERT(b->lost < b->frames / 6u);
    }
    w_free(w);
    free(w);
}

static void tones(void)
{
    static const double loss[] = {0.0, 0.02, 0.1};
    int i;
    for (i = 0; i < 3; i++) {
        T_CASE("adapter voice: frames as they come");
        talk(11u + (unsigned)i, loss[i], OA_VOICE_OPUS, OA_VOICE_OPUS, OA_RECEIVE_RAW, OA_SOUND_OPUS);
        T_CASE("adapter voice: finished sound as Opus");
        talk(21u + (unsigned)i, loss[i], OA_VOICE_PCM, OA_VOICE_OPUS, OA_RECEIVE_RENDERED, OA_SOUND_OPUS);
        T_CASE("adapter voice: finished sound as samples");
        talk(31u + (unsigned)i, loss[i], OA_VOICE_OPUS, OA_VOICE_OPUS, OA_RECEIVE_RENDERED,
             i == 1 ? OA_SOUND_S16 : OA_SOUND_F32);
        T_CASE("adapter voice: samples in and out");
        talk(41u + (unsigned)i, loss[i], OA_VOICE_PCM, OA_VOICE_PCM, 0, 0);
    }
}

/* A pilot and the tower, who are both in the air already. */
static void pair(vw *w, uint64_t seed, int mode_a, int mode_b)
{
    cl *a, *b;
    w_init(w, seed, 1);
    a = c_new(w);
    b = c_new(w);
    pilot(a, "EIN123", 1001, 5.0, 5000.0);
    tower(b, "EIDW_TWR", 1002, TOWER, 5);
    if (mode_a)
        voice_on(a, mode_a, OA_RECEIVE_RAW, OA_SOUND_OPUS);
    if (mode_b)
        voice_on(b, mode_b, OA_RECEIVE_RAW, OA_SOUND_OPUS);
    tune1(a, TOWER);
    tune1(b, TOWER);
    a->tone = b->tone = 1000.0;
    w_run(w, 4 * SEC);
}

/* Whether b hears a now, for the next 600 ms. */
static int hears(vw *w, cl *a, cl *b)
{
    int r;
    key(a, 1);
    w_run(w, 600 * MS);
    r = status(b).receiving != 0;
    key(a, 0);
    w_run(w, 600 * MS);
    return r;
}

/* Someone far outside the view: no peer, but a name. */
static void far_away(void)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b;
    oa_peer p;
    T_CASE("adapter voice: a talker out of view has a name");
    T_ASSERT(w != NULL);
    w_init(w, 51, 1);
    a = c_new(w);
    b = c_new(w);
    pilot(a, "SHAMROCK", 1001, 200.0, 38000.0);
    pilot(b, "BAW456", 1002, 0.0, 38000.0);
    voice_on(a, OA_VOICE_OPUS, OA_RECEIVE_RAW, OA_SOUND_OPUS);
    voice_on(b, OA_VOICE_OPUS, OA_RECEIVE_RAW, OA_SOUND_OPUS);
    tune1(a, 122800);
    tune1(b, 122800);
    a->tone = 1000.0;
    w_run(w, 4 * SEC);
    T_EQ_INT(count(b, OA_EV_PEER_APPEAR, -1), 0);
    T_EQ_INT(hub_find(b->hb, "SHAMROCK", &p), -1);
    T_ASSERT(hears(w, a, b));
    T_EQ_STR(b->heard, "SHAMROCK");
    T_EQ_INT(b->unnamed, 0);
    T_EQ_INT(count(b, OA_EV_TALK, 1), 1);
    T_EQ_STR(last_ev(b, OA_EV_TALK)->callsign, "SHAMROCK");
    T_EQ_INT(count(b, OA_EV_PEER_APPEAR, -1), 0);
    w_free(w);
    free(w);
}

static void retune(void)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b;
    size_t n;
    unsigned gen;
    v2c_voice_info vi;
    T_CASE("adapter voice: retune");
    T_ASSERT(w != NULL);
    pair(w, 52, OA_VOICE_OPUS, OA_VOICE_OPUS);
    a = &w->c[0];
    b = &w->c[1];
    /* the listener turns away in the middle */
    key(a, 1);
    w_run(w, 400 * MS);
    T_EQ_INT(status(b).receiving, 1);
    tune1(b, APPROACH);
    w_run(w, 60 * MS);
    T_EQ_INT(status(b).receiving, 0);
    T_EQ_INT(b->ends, 1);
    n = b->frames;
    w_run(w, 500 * MS);
    T_EQ_INT(b->frames, n);
    T_EQ_INT(count(b, OA_EV_TALK, 0), 1);
    /* and back: the rest of it is a stream of its own */
    tune1(b, TOWER);
    w_run(w, 400 * MS);
    T_EQ_INT(status(b).receiving, 1);
    T_EQ_INT(b->begins, 2);
    T_EQ_STR(b->heard, "EIN123");
    /* the talker turns away: nothing of it on the new frequency */
    forget(b);
    v2c_voice_get(acore_v2c(a->a), &vi);
    gen = vi.gen;
    tune1(a, APPROACH);
    w_run(w, 300 * MS);
    v2c_voice_get(acore_v2c(a->a), &vi);
    T_EQ_INT(vi.gen, gen + 1u);
    T_EQ_INT(status(b).receiving, 0);
    T_EQ_INT(b->ends, 1);
    key(a, 0);
    w_run(w, 300 * MS);
    /* A volume is nobody's business but ours; a second radio is told the
     * server but does not cut off the first. */
    radio(0, APPROACH, 1);
    g_radios.radio[0].volume = 0.5f;
    tune(a);
    w_run(w, 100 * MS);
    v2c_voice_get(acore_v2c(a->a), &vi);
    T_EQ_INT(vi.gen, gen + 1u);
    radio(0, APPROACH, 1);
    radio(1, 124650, 0);
    tune(a);
    w_run(w, 100 * MS);
    v2c_voice_get(acore_v2c(a->a), &vi);
    T_EQ_INT(vi.gen, gen + 1u);
    tune1(b, APPROACH);
    w_run(w, 200 * MS);
    T_ASSERT(hears(w, a, b));
    w_free(w);
    free(w);
}

static void back_again(int mode)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b;
    T_CASE("adapter voice: after a reconnect");
    T_ASSERT(w != NULL);
    pair(w, 53, mode, OA_VOICE_OPUS);
    a = &w->c[0];
    b = &w->c[1];
    T_ASSERT(hears(w, a, b));
    /* the key is down when the connection goes */
    key(a, 1);
    w_run(w, 300 * MS);
    a->n->out.down = a->n->in_down = 1;
    w_run(w, 40 * SEC);
    T_EQ_INT(count(a, OA_EV_RECONNECTING, -1), 1);
    T_EQ_INT(a->state, OA_VOICE_OFFLINE);
    T_EQ_INT(status(a).transmitting, 0);
    a->sending = 0;
    w->c[0].n->out.down = w->c[0].n->in_down = 0;
    w_run(w, 20 * SEC);
    T_EQ_INT(count(a, OA_EV_ONLINE, -1), 2);
    T_EQ_INT(a->state, OA_VOICE_READY);
    T_EQ_INT(status(a).transmitting, 0); /* up until it is pressed anew */
    forget(b);
    T_ASSERT(hears(w, a, b));
    T_EQ_STR(b->heard, "EIN123");
    T_ASSERT(hears(w, b, a));

    /* a server that has forgotten everybody */
    w->sn->ep = NULL;
    v2srv_stop(w->v);
    w->v = NULL;
    w_run(w, 2 * SEC);
    server_up(w);
    w_run(w, 60 * SEC);
    T_EQ_INT(a->state, OA_VOICE_READY);
    T_EQ_INT(b->state, OA_VOICE_READY);
    forget(b);
    T_ASSERT(hears(w, a, b));
    T_EQ_STR(b->heard, "EIN123");
    w_free(w);
    free(w);
}

static void without_voice(void)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b;
    oa_msg m;
    oa_voice_status st;
    uint8_t one[4] = {0x78, 1, 2, 3};
    T_CASE("adapter voice: a server without voice");
    T_ASSERT(w != NULL);
    w_init(w, 54, 0);
    a = c_new(w);
    b = c_new(w);
    pilot(a, "EIN123", 1001, 5.0, 5000.0);
    tower(b, "EIDW_SUP", 1000, TOWER, 11);
    voice_on(a, OA_VOICE_OPUS, OA_RECEIVE_RENDERED, OA_SOUND_OPUS);
    tune1(a, TOWER);
    T_EQ_INT(status(a).offered, -1);
    w_run(w, 6 * SEC);
    T_EQ_INT(count(a, OA_EV_ONLINE, -1), 1);
    T_EQ_INT(count(a, OA_EV_PEER_APPEAR, -1), 1); /* the rest works */
    memset(&m, 0, sizeof m);
    m.size = sizeof m;
    m.type = OA_MSG_TEXT;
    m.dest = OA_TO_PEER;
    m.to_name = "EIN123";
    m.text = "good evening";
    T_EQ_INT(hub_send(b->hb, &m), 0);
    w_run(w, 200 * MS);
    T_ASSERT(last_ev(a, OA_EV_MESSAGE) != NULL);
    T_EQ_INT(count(a, OA_EV_OFFLINE, -1) + count(a, OA_EV_RECONNECTING, -1), 0);
    st = status(a);
    T_EQ_INT(st.state, OA_VOICE_NONE);
    T_EQ_INT(st.offered, 0);
    T_ASSERT(st.text[0] != '\0');
    T_EQ_INT(a->state, OA_VOICE_NONE);
    T_EQ_INT(avoice_send(a->av, 1, one, sizeof one, 0, c_now(a)), -1);
    w_run(w, 200 * MS);
    T_EQ_INT(w->voice_up, 0);
    T_EQ_INT(a->asked, 0); /* nothing to keep others from */
    memset(&m, 0, sizeof m);
    m.size = sizeof m;
    m.type = OA_MSG_VOICE_MUTE;
    m.target_name = "EIN123";
    m.code = 5;
    T_EQ_INT(hub_send(b->hb, &m), -1);
    T_EQ_INT(status(b).offered, 0); /* known without oa_voice_start */
    T_EQ_INT(status(b).state, OA_VOICE_STOPPED);
    voice_off(a);
    T_EQ_INT(status(a).state, OA_VOICE_STOPPED);
    T_EQ_INT(count(a, OA_EV_RECONNECTING, -1), 0);
    w_free(w);
    free(w);
}

/* a is muted and its key is down: the mute ends, and nobody hears a. keys: it
 * is one of the settings, and we are the thread that reads them. */
static void held_past(vw *w, cl *a, cl *b, cl *sup, oa_msg *m, int keys)
{
    size_t talks = count(b, OA_EV_TALK, 1);
    avoice_needs first, n;
    int i, on = 0, late = 0;
    avoice_get_needs(a->av, &first);
    for (i = 0; i < 500; i++) {
        if (i == 100) {
            m->code = 0;
            T_EQ_INT(hub_send(sup->hb, m), 0);
        }
        if (keys) {
            avoice_keys(a->av, VOICE_PTT_ALL);
            avoice_get_needs(a->av, &n);
            late += n.lost != first.lost;
            keys = late < 5; /* the computer is busy: it hears of it 25 ms later */
        } else {
            avoice_keys(a->av, 0);
        }
        w_run(w, 5 * MS);
        on |= status(a).transmitting != 0;
    }
    T_EQ_INT(a->state, OA_VOICE_READY);
    T_EQ_INT(on, 0);
    T_EQ_INT(count(b, OA_EV_TALK, 1), talks);
}
static void mute(void)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b, *c;
    oa_msg m;
    T_CASE("adapter voice: muted by a supervisor");
    T_ASSERT(w != NULL);
    pair(w, 55, OA_VOICE_PCM, OA_VOICE_OPUS);
    a = &w->c[0];
    b = &w->c[1];
    c = c_new(w);
    tower(c, "SUP_1", 1000, 0, 11);
    w_run(w, 3 * SEC);
    T_ASSERT(hears(w, a, b));
    memset(&m, 0, sizeof m);
    m.size = sizeof m;
    m.type = OA_MSG_VOICE_MUTE;
    m.target_name = "EIN123";
    m.code = 2;
    m.text = "Music";
    key(a, 1); /* in the middle of it */
    w_run(w, 200 * MS);
    T_EQ_INT(hub_send(c->hb, &m), 0);
    w_run(w, 1 * SEC);
    T_EQ_INT(a->state, OA_VOICE_MUTED);
    T_ASSERT(last_ev(a, OA_EV_VOICE)->mcode > 100 && last_ev(a, OA_EV_VOICE)->mcode <= 120);
    T_EQ_INT(status(a).transmitting, 0);
    T_EQ_INT(status(b).receiving, 0);
    T_ASSERT(hears(w, b, a)); /* it goes on hearing */
    T_ASSERT(!hears(w, a, b));
    w_run(w, 50 * SEC);
    T_ASSERT(status(a).seconds < 70 && status(a).seconds > 50); /* still to go */
    m.code = 0;
    T_EQ_INT(hub_send(c->hb, &m), 0);
    w_run(w, 1 * SEC);
    T_EQ_INT(a->state, OA_VOICE_READY);
    T_ASSERT(hears(w, a, b));
    /* The key is held through all of it: up until it is pressed anew. */
    key(a, 1);
    w_run(w, 300 * MS);
    T_ASSERT(status(a).transmitting != 0);
    m.code = 1;
    T_EQ_INT(hub_send(c->hb, &m), 0);
    w_run(w, 1 * SEC);
    T_EQ_INT(a->state, OA_VOICE_MUTED);
    m.code = 0;
    T_EQ_INT(hub_send(c->hb, &m), 0);
    w_run(w, 2 * SEC);
    T_EQ_INT(a->state, OA_VOICE_READY);
    T_EQ_INT(status(a).transmitting, 0);
    T_EQ_INT(status(b).receiving, 0);
    T_ASSERT(hears(w, a, b));
    /* It goes down in the middle of it, and is held past the end. */
    m.code = 1;
    T_EQ_INT(hub_send(c->hb, &m), 0);
    w_run(w, 1 * SEC);
    T_EQ_INT(a->state, OA_VOICE_MUTED);
    key(a, 1);
    held_past(w, a, b, c, &m, 0);
    key(a, 0);
    T_ASSERT(hears(w, a, b));
    /* So does one of the settings: its thread says over and over that it is
     * down, and once more after it was told to let go. */
    m.code = 1;
    T_EQ_INT(hub_send(c->hb, &m), 0);
    w_run(w, 1 * SEC);
    held_past(w, a, b, c, &m, 1);
    avoice_keys(a->av, VOICE_PTT_ALL); /* pressed anew: it counts */
    w_run(w, 200 * MS);
    T_ASSERT(status(a).transmitting != 0);
    avoice_keys(a->av, 0);
    w_run(w, 200 * MS);
    T_ASSERT(hears(w, a, b));
    m.code = -1;
    T_EQ_INT(hub_send(c->hb, &m), -1);
    w_free(w);
    free(w);
}
/* The same without a session: it was pressed while nobody was there. */
static void pressed_offline(void)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b;
    size_t talks;
    T_CASE("adapter voice: a key pressed during an outage does not count after it");
    T_ASSERT(w != NULL);
    pair(w, 53, OA_VOICE_PCM, OA_VOICE_OPUS);
    a = &w->c[0];
    b = &w->c[1];
    T_ASSERT(hears(w, a, b));
    a->n->out.down = a->n->in_down = 1;
    w_run(w, 40 * SEC);
    T_EQ_INT(a->state, OA_VOICE_OFFLINE);
    talks = count(b, OA_EV_TALK, 1);
    key(a, 1);
    w_run(w, 1 * SEC);
    a->n->out.down = a->n->in_down = 0;
    w_run(w, 20 * SEC);
    T_EQ_INT(a->state, OA_VOICE_READY);
    T_EQ_INT(status(a).transmitting, 0);
    T_EQ_INT(count(b, OA_EV_TALK, 1), talks);
    key(a, 0);
    T_ASSERT(hears(w, a, b));
    w_free(w);
    free(w);
}

/* A key that is stuck. */
static void too_long(int mode)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b;
    T_CASE("adapter voice: too long");
    T_ASSERT(w != NULL);
    pair(w, 56, mode, OA_VOICE_OPUS);
    a = &w->c[0];
    b = &w->c[1];
    T_EQ_INT(status(a).seconds, 60); /* a pilot's */
    key(a, 1);
    w_run(w, 59 * SEC);
    T_EQ_INT(status(b).receiving, 1);
    w_run(w, 3 * SEC);
    T_EQ_INT(a->state, OA_VOICE_CUT);
    T_EQ_INT(status(a).transmitting, 0);
    T_EQ_INT(last_ev(a, OA_EV_TRANSMIT)->code, 0);
    T_EQ_INT(last_ev(a, OA_EV_TRANSMIT)->mcode, 1);
    w_run(w, 5 * SEC); /* it stays silent as long as the key is down */
    T_EQ_INT(a->state, OA_VOICE_CUT);
    T_EQ_INT(status(a).transmitting, 0);
    T_EQ_INT(status(b).receiving, 0);
    T_EQ_INT(count(b, OA_EV_TALK, 1), 1);
    key(a, 0);
    w_run(w, 1 * SEC);
    T_EQ_INT(a->state, OA_VOICE_READY);
    T_ASSERT(hears(w, a, b));
    w_free(w);
    free(w);
}

/* Another program on the computer has voice for the account. */
static void elsewhere(void)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b;
    int i;
    T_CASE("adapter voice: one program at a time");
    T_ASSERT(w != NULL);
    w_init(w, 57, 1);
    a = c_new(w);
    b = c_new(w);
    b->own = 0;
    pilot(a, "EIN123", 1001, 5.0, 5000.0);
    tower(b, "EIDW_TWR", 1002, TOWER, 5);
    voice_on(a, OA_VOICE_OPUS, OA_RECEIVE_RAW, OA_SOUND_OPUS);
    voice_on(b, OA_VOICE_OPUS, OA_RECEIVE_RAW, OA_SOUND_OPUS);
    tune1(a, TOWER);
    tune1(b, TOWER);
    a->tone = b->tone = 1000.0;
    w_run(w, 4 * SEC);
    T_EQ_INT(b->state, OA_VOICE_ELSEWHERE);
    T_ASSERT(!hears(w, a, b) && !hears(w, b, a));
    T_ASSERT(b->asked >= 2);
    b->own = -1; /* asked again: until the answer comes, that program still has it */
    for (i = 0; i < 40; i++) {
        w_run(w, 100 * MS);
        T_EQ_INT(b->state, OA_VOICE_ELSEWHERE);
    }
    b->own = 1; /* that program ends */
    w_run(w, 3 * SEC);
    T_EQ_INT(b->state, OA_VOICE_READY);
    T_ASSERT(hears(w, a, b) && hears(w, b, a));
    voice_off(b);
    w_run(w, 100 * MS);
    b->mode = 0;
    T_EQ_INT(count(b, OA_EV_TALK, 1), count(b, OA_EV_TALK, 0));

    T_CASE("adapter voice: whether another program has it is not known yet");
    b->own = -1;
    voice_on(b, OA_VOICE_OPUS, OA_RECEIVE_RAW, OA_SOUND_OPUS);
    tune1(b, TOWER);
    w_run(w, 1 * SEC);
    T_EQ_INT(b->state, OA_VOICE_OFFLINE);
    T_ASSERT(!hears(w, a, b) && !hears(w, b, a));
    b->own = 2; /* nor for a long time: without */
    w_run(w, 3 * SEC);
    T_EQ_INT(b->state, OA_VOICE_READY);
    T_ASSERT(hears(w, a, b) && hears(w, b, a));
    b->own = 0; /* it is known, and somebody has it */
    w_run(w, 3 * SEC);
    T_EQ_INT(b->state, OA_VOICE_ELSEWHERE);
    T_ASSERT(!hears(w, a, b) && !hears(w, b, a));
    b->own = 1;
    w_run(w, 3 * SEC);
    T_EQ_INT(b->state, OA_VOICE_READY);
    T_ASSERT(hears(w, a, b) && hears(w, b, a));
    w_free(w);
    free(w);
}

/* A controller's ATIS: a session that never calls oa_voice_start. */
static void atis(void)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b;
    voice_encoder *enc = voice_encoder_new(16000, 5);
    float x[VOICE_FRAME];
    uint8_t *data = malloc(150u * VOICE_OPUS_MAX);
    uint16_t len[150];
    size_t at = 0, i, k;
    oa_recording r;
    double rms;
    T_CASE("adapter voice: a recording");
    T_ASSERT(w != NULL && enc != NULL && data != NULL);
    for (i = 0; i < 150; i++) { /* 3 s */
        int n;
        for (k = 0; k < VOICE_FRAME; k++)
            x[k] = (float)(0.3 * sin(2.0 * PI * 700.0 * (double)(i * VOICE_FRAME + k) / 48000.0));
        n = voice_encode(enc, x, data + at);
        T_ASSERT(n > 0);
        len[i] = (uint16_t)n;
        at += (size_t)n;
    }
    voice_encoder_free(enc);
    w_init(w, 58, 1);
    a = c_new(w);
    b = c_new(w);
    memset(&r, 0, sizeof r);
    r.size = sizeof r;
    r.freq_khz = 124525;
    r.data = data;
    r.len = len;
    r.npackets = 150;
    r.pause_ms = 1000;
    T_EQ_INT(avoice_loop(a->av, 0, &r), 0); /* before the login */
    T_EQ_INT(avoice_loop(a->av, 4, &r), -1);
    T_EQ_INT(avoice_loop(a->av, -1, NULL), -1);
    len[3] = 200;
    T_EQ_INT(avoice_loop(a->av, 1, &r), -1);
    r.npackets = 0;
    T_EQ_INT(avoice_loop(a->av, 1, &r), -1);
    tower(a, "EIDW_ATIS", 1002, 124525, 5);
    pilot(b, "EIN123", 1001, 5.0, 5000.0);
    voice_on(b, OA_VOICE_OPUS, OA_RECEIVE_RENDERED, OA_SOUND_F32);
    tune1(b, 124525);
    w_run(w, 10 * SEC);
    T_EQ_INT(status(b).receiving, 1);
    T_EQ_STR(b->heard, "EIDW_ATIS");
    T_EQ_INT(count(a, OA_EV_VOICE, -1), 0);
    T_ASSERT(share(b, b->npcm > 96000 ? b->npcm - 96000 : 0, 700.0, &rms) > 0.4);
    T_EQ_INT(avoice_loop(a->av, 0, NULL), 0);
    w_run(w, 1 * SEC);
    T_EQ_INT(status(b).receiving, 0);
    free(data);
    w_free(w);
    free(w);
}

/* Two seconds of frames given at once, as a program that makes tones does. */
static void all_at_once(void)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b;
    uint8_t opus[VOICE_OPUS_MAX];
    float x[VOICE_FRAME];
    int i, n;
    double t;
    T_CASE("adapter voice: faster than real time");
    T_ASSERT(w != NULL);
    pair(w, 59, OA_VOICE_OPUS, OA_VOICE_OPUS);
    a = &w->c[0];
    b = &w->c[1];
    for (i = 0; i < 100; i++) {
        tone(a, x, VOICE_FRAME);
        n = voice_encode(a->enc, x, opus);
        T_EQ_INT(avoice_send(a->av, 1, opus, (size_t)n, i == 99, c_now(a)), 0);
    }
    w_run(w, 4 * SEC);
    T_EQ_INT(b->frames, 101); /* and the end */
    T_EQ_INT(b->lost, 0);
    T_EQ_INT(b->begins, 1);
    T_EQ_INT(b->ends, 1);
    t = (double)(b->last_at - b->first_at) / 1e6;
    T_ASSERT(t > 1.8 && t < 2.1);
    /* no more than five seconds */
    n = voice_encode(a->enc, x, opus);
    for (i = 0; i < 300 && avoice_send(a->av, 1, opus, (size_t)n, 0, c_now(a)) == 0; i++) {
    }
    T_ASSERT(i >= 250 && i < 260);
    w_run(w, 7 * SEC); /* it says nothing more: over */
    T_EQ_INT(status(a).transmitting, 0);
    T_EQ_INT(b->ends, 2);
    /* not a frame */
    memset(opus, 0xff, sizeof opus);
    T_EQ_INT(avoice_send(a->av, 1, opus, 100, 0, c_now(a)), -1);
    T_EQ_INT(avoice_send(a->av, 1, NULL, 0, 0, c_now(a)), -1);
    T_EQ_INT(avoice_send(a->av, 2, opus, 0, 1, c_now(a)), 0); /* nothing to end */
    w_free(w);
    free(w);
}

/* The first sound may come before the name: only the sound is said at once. */
static void late_name(void)
{
    vw *w = malloc(sizeof *w);
    cl *b;
    v2_voice_down d;
    v2_voice_talk t;
    uint8_t opus[VOICE_OPUS_MAX];
    float x[VOICE_FRAME];
    int i, n;
    uint64_t sid;
    T_CASE("adapter voice: the name comes later");
    T_ASSERT(w != NULL);
    pair(w, 60, OA_VOICE_OPUS, OA_VOICE_OPUS);
    b = &w->c[1];
    sid = session(&w->c[0]);
    memset(x, 0, sizeof x);
    n = voice_encode(b->enc, x, opus);
    memset(&d, 0, sizeof d);
    d.tx = 777;
    d.nheard = 1;
    d.heard[0].radio = 0;
    d.heard[0].quality = 100;
    d.audio.n = 1;
    d.audio.frame[0] = slice_make((const char *)opus, (size_t)n);
    for (i = 0; i < 10; i++) {
        avoice_packet(b->av, &d, c_now(b));
        d.audio.seq++;
        w_run(w, 20 * MS);
        if (i == 1) {
            T_EQ_INT(b->frames, 0); /* it waits for up to 60 ms */
            T_EQ_INT(count(b, OA_EV_TALK, -1), 0);
        }
    }
    T_EQ_INT(b->named, 0);
    T_EQ_INT(b->unnamed, 10);
    T_EQ_INT(count(b, OA_EV_TALK, 1), 1);
    T_EQ_INT(last_ev(b, OA_EV_TALK)->session, 0);
    T_EQ_INT(last_ev(b, OA_EV_TALK)->mcode, 100);
    memset(&t, 0, sizeof t);
    t.tx = 777;
    t.session = sid;
    t.freq_khz = TOWER;
    t.on = 1;
    avoice_talk(b->av, &t, c_now(b));
    w_run(w, 5 * MS); /* the library's thread finds who that is */
    avoice_packet(b->av, &d, c_now(b));
    w_run(w, 20 * MS);
    T_EQ_INT(b->named, 1);
    T_EQ_STR(b->heard, "EIN123");
    T_EQ_INT(count(b, OA_EV_TALK, 2), 1);
    T_ASSERT(last_ev(b, OA_EV_TALK)->session == sid);
    T_EQ_STR(last_ev(b, OA_EV_TALK)->callsign, "EIN123");
    w_run(w, 1 * SEC); /* no END came */
    T_EQ_INT(b->ends, 1);
    T_EQ_INT(count(b, OA_EV_TALK, 0), 1);
    /* one that is known when it begins does not wait */
    forget(b);
    t.tx = 778;
    d.tx = 778;
    avoice_talk(b->av, &t, c_now(b));
    avoice_packet(b->av, &d, c_now(b));
    w_run(w, 1 * MS);
    T_EQ_INT(b->named, 1);
    /* a server that breaks its own rules */
    d.audio.frame[0].n = 200;
    avoice_packet(b->av, &d, c_now(b));
    d.nheard = 9;
    avoice_packet(b->av, &d, c_now(b));
    w_free(w);
    free(w);
}

static void bad_calls(void)
{
    vw *w = malloc(sizeof *w);
    cl *a;
    oa_voice_config v;
    oa_voice_settings set;
    avoice_settings s;
    oa_sites *sites = calloc(1, sizeof *sites);
    oa_voice_frame f;
    uint64_t due;
    int i;
    T_CASE("adapter voice: what is not valid");
    T_ASSERT(w != NULL && sites != NULL);
    w_init(w, 61, 1);
    a = c_new(w);
    memset(&v, 0, sizeof v);
    v.size = sizeof v;
    T_ASSERT(avoice_open(a->av, &v) != NULL);
    v.mode = OA_VOICE_OPUS;
    v.bitrate = 5000;
    T_ASSERT(avoice_open(a->av, &v) != NULL);
    v.bitrate = 0;
    v.format = 3;
    T_ASSERT(avoice_open(a->av, &v) != NULL);
    v.format = 0;
    memset(&f, 0, sizeof f);
    f.size = sizeof f;
    T_EQ_INT(avoice_next(a->av, &f, 0, &due), -1);
    T_ASSERT(avoice_open(a->av, &v) == NULL);
    T_ASSERT(avoice_open(a->av, &v) != NULL); /* it runs */
    T_EQ_INT(avoice_next(a->av, &f, 5, &due), 0);
    avoice_close(a->av);
    avoice_close(a->av);
    T_EQ_INT(avoice_next(a->av, &f, 0, &due), -1);

    memset(&g_radios, 0, sizeof g_radios);
    radio(0, TOWER, 1);
    radio(0, APPROACH, 1);
    T_EQ_INT(avoice_radios(a->av, &g_radios), -1); /* twice the same */
    g_radios.radio[1].index = 32;
    T_EQ_INT(avoice_radios(a->av, &g_radios), -1);
    g_radios.radio[1].index = 1;
    g_radios.radio[1].volume = 5.0f;
    T_EQ_INT(avoice_radios(a->av, &g_radios), -1);
    g_radios.radio[1].volume = 0.0f;
    g_radios.radio[1].freq_khz = 0;
    T_EQ_INT(avoice_radios(a->av, &g_radios), -1);
    g_radios.radio[1].rx = g_radios.radio[1].tx = 0; /* off */
    T_EQ_INT(avoice_radios(a->av, &g_radios), 0);
    T_EQ_INT(status(a).radio[0].freq_khz, TOWER);
    T_EQ_INT(status(a).radio[1].freq_khz, 0);
    g_radios.n = 33;
    T_EQ_INT(avoice_radios(a->av, &g_radios), -1);
    memset(&g_radios, 0, sizeof g_radios);

    sites->size = sizeof *sites;
    sites->n = OA_SITES;
    for (i = 0; i < OA_SITES; i++) {
        sites->site[i].id = (uint32_t)i;
        sites->site[i].lat = 53.0 + i * 0.01;
        sites->site[i].lon = -6.27;
        sites->site[i].height_ft = 50;
        sites->site[i].above_ground = 1;
    }
    T_EQ_INT(avoice_sites(a->av, sites), 0);
    sites->site[5].id = 6;
    T_EQ_INT(avoice_sites(a->av, sites), -1);
    sites->site[5].id = 256;
    T_EQ_INT(avoice_sites(a->av, sites), -1);
    sites->site[5].id = 5;
    sites->site[5].lat = 91.0;
    T_EQ_INT(avoice_sites(a->av, sites), -1);
    sites->n = 65;
    T_EQ_INT(avoice_sites(a->av, sites), -1);
    free(sites);

    memset(&set, 0, sizeof set);
    set.size = sizeof set;
    oa_voice_settings_init(&set);
    T_EQ_INT(set.size, sizeof set);
    T_ASSERT(set.mic_volume == 1.0f && set.auto_gain == 1 && set.effects == 1);
    T_EQ_INT(avoice_settings_abi(&set, &s), 0);
    T_EQ_INT(s.nptt, 0);
    set.ptt = "tx key LeftCtrl; radio2 joy 044f:b10a 5 T.16000M";
    set.headset = "some-device";
    T_EQ_INT(avoice_settings_abi(&set, &s), 0);
    T_EQ_INT(s.nptt, 2);
    T_EQ_STR(s.dev[AUDIO_HEADSET], "some-device");
    set.ptt = "tx key LeftCtrl; tx key Nonsense";
    T_EQ_INT(avoice_settings_abi(&set, &s), -1);
    set.ptt = NULL;
    set.input = "with blanks";
    T_EQ_INT(avoice_settings_abi(&set, &s), -1);
    set.input = NULL;
    set.sidetone = 2.0f;
    T_EQ_INT(avoice_settings_abi(&set, &s), -1);
    w_free(w);
    free(w);
}

/* Two at once: one hears both, each with a name. */
static void overlap(int mode)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b, *c;
    double low, high, rms;
    oa_voice_status st;
    T_CASE("adapter voice: two talk at once");
    T_ASSERT(w != NULL);
    w_init(w, 63, 1);
    a = c_new(w);
    b = c_new(w);
    c = c_new(w);
    pilot(a, "EIN123", 1001, 5.0, 5000.0);
    pilot(b, "BAW456", 1002, 12.0, 7000.0);
    pilot(c, "RYR789", 1003, 8.0, 5000.0);
    voice_on(a, OA_VOICE_PCM, 0, 0);
    voice_on(b, mode, OA_RECEIVE_RENDERED, OA_SOUND_F32);
    voice_on(c, OA_VOICE_PCM, 0, 0);
    tune1(a, TOWER);
    tune1(b, TOWER);
    tune1(c, TOWER);
    a->tone = 900.0;
    c->tone = 1700.0;
    w_run(w, 4 * SEC);
    key(a, 1);
    w_run(w, 1 * SEC);
    T_EQ_STR(status(b).radio[0].callsign, "EIN123");
    if (mode == OA_VOICE_OPUS)
        T_EQ_INT(b->last.ntalkers, 1);
    key(c, 1);
    w_run(w, 500 * MS);
    forget(b);
    w_run(w, 3 * SEC);
    st = status(b);
    T_EQ_INT(st.receiving, 1);
    T_EQ_STR(st.radio[0].callsign, "RYR789"); /* the last to begin */
    if (mode == OA_VOICE_OPUS) {
        T_EQ_INT(b->last.ntalkers, 2);
        T_EQ_STR(b->last.talker[0].callsign, "EIN123");
        T_EQ_STR(b->last.talker[1].callsign, "RYR789");
        T_ASSERT(b->last.talker[0].transmission != b->last.talker[1].transmission);
    }
    low = share(b, 0, 900.0, &rms);
    high = share(b, 0, 1700.0, NULL);
    T_ASSERT(rms > 0.05 && low > 0.08 && high > 0.08);
    key(a, 0);
    w_run(w, 500 * MS);
    st = status(b);
    T_EQ_INT(st.receiving, 1); /* the other goes on */
    T_EQ_INT(count(b, OA_EV_TALK, 0), 1);
    T_EQ_STR(last_ev(b, OA_EV_TALK)->callsign, "EIN123");
    forget(b);
    w_run(w, 2 * SEC);
    T_ASSERT(share(b, 0, 1700.0, NULL) > 0.7 && share(b, 0, 900.0, NULL) < 0.02);
    key(c, 0);
    w_run(w, 500 * MS);
    T_EQ_INT(status(b).receiving, 0);
    w_free(w);
    free(w);
}

/* Beyond the horizon, then near, then gone again, with the key down all the
 * time. */
static void comes_near(void)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b;
    double rms;
    T_CASE("adapter voice: somebody comes into range");
    T_ASSERT(w != NULL);
    w_init(w, 64, 1);
    a = c_new(w);
    b = c_new(w);
    pilot(a, "EIN123", 1001, 300.0, 3000.0);
    pilot(b, "BAW456", 1002, 0.0, 3000.0);
    voice_on(a, OA_VOICE_PCM, 0, 0);
    voice_on(b, OA_VOICE_PCM, 0, 0);
    tune1(a, TOWER);
    tune1(b, TOWER);
    a->tone = 1000.0;
    w_run(w, 4 * SEC);
    forget(b);
    key(a, 1);
    w_run(w, 5 * SEC);
    T_EQ_INT(status(a).transmitting, 1);
    T_EQ_INT(status(b).receiving, 0);
    (void)share(b, 0, 1000.0, &rms);
    T_ASSERT(rms == 0.0);
    T_EQ_INT(count(b, OA_EV_TALK, -1), 0);
    a->lat = 53.42 + 10.0 / 60.0;
    w_run(w, 6 * SEC);
    T_EQ_INT(status(b).receiving, 1);
    T_EQ_STR(status(b).radio[0].callsign, "EIN123");
    T_EQ_INT(count(b, OA_EV_TALK, 1), 1);
    T_ASSERT(share(b, b->npcm - 48000u, 1000.0, &rms) > 0.8 && rms > 0.05);
    a->lat = 53.42 + 300.0 / 60.0;
    w_run(w, 6 * SEC);
    T_EQ_INT(status(b).receiving, 0);
    T_EQ_INT(count(b, OA_EV_TALK, 0), 1);
    T_EQ_INT(status(a).transmitting, 1);
    w_free(w);
    free(w);
}

/* Two seconds without a network, which nobody is told of: the key stays down
 * and the rest is heard. */
static void short_outage(int mode)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b;
    T_CASE("adapter voice: the network stands still while the key is down");
    T_ASSERT(w != NULL);
    pair(w, 65, mode, OA_VOICE_PCM);
    a = &w->c[0];
    b = &w->c[1];
    key(a, 1);
    w_run(w, 1 * SEC);
    T_EQ_INT(status(b).receiving, 1);
    a->n->out.down = a->n->in_down = 1;
    w_run(w, 2 * SEC);
    T_EQ_INT(status(b).receiving, 0);
    a->n->out.down = a->n->in_down = 0;
    w_run(w, 2 * SEC);
    T_EQ_INT(count(a, OA_EV_RECONNECTING, -1), 0);
    T_EQ_INT(status(a).transmitting, 1);
    T_EQ_INT(status(b).receiving, 1);
    T_EQ_STR(status(b).radio[0].callsign, "EIN123");
    forget(b);
    w_run(w, 2 * SEC);
    T_ASSERT(share(b, 0, 1000.0, NULL) > 0.8);
    key(a, 0);
    w_run(w, 500 * MS);
    T_EQ_INT(status(b).receiving, 0);
    w_free(w);
    free(w);
}

static void observers(void)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b;
    T_CASE("adapter voice: an observer talks");
    T_ASSERT(w != NULL);
    w_init(w, 66, 1);
    a = c_new(w);
    b = c_new(w);
    observer(a, "DUB_OBS", 1001);
    pilot(b, "BAW456", 1002, 10.0, 7000.0);
    voice_on(a, OA_VOICE_OPUS, OA_RECEIVE_RAW, OA_SOUND_OPUS);
    voice_on(b, OA_VOICE_OPUS, OA_RECEIVE_RAW, OA_SOUND_OPUS);
    tune1(a, 122800);
    tune1(b, 122800);
    a->tone = b->tone = 1000.0;
    w_run(w, 4 * SEC);
    T_EQ_INT(a->state, OA_VOICE_READY);
    T_ASSERT(hears(w, a, b));
    T_EQ_STR(b->heard, "DUB_OBS");
    T_ASSERT(hears(w, b, a));
    T_EQ_STR(a->heard, "BAW456");
    w_free(w);
    free(w);
}

/* A controller couples two frequencies: pilots on them hear each other. */
static void coupled(int mode)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b, *c;
    oa_controller p;
    int i;
    T_CASE("adapter voice: two frequencies coupled");
    T_ASSERT(w != NULL);
    w_init(w, 67, 1);
    a = c_new(w);
    b = c_new(w);
    c = c_new(w);
    pilot(a, "EIN123", 1001, 5.0, 5000.0);
    pilot(c, "RYR789", 1003, -8.0, 5000.0);
    tower(b, "EIDW_TWR", 1002, TOWER, 5);
    memset(&p, 0, sizeof p);
    p.size = sizeof p;
    p.facility = 4;
    p.range_nm = 50;
    p.nfreq = 2;
    p.freq_khz[0] = TOWER;
    p.freq_khz[1] = APPROACH;
    p.ncentres = 1;
    p.lat[0] = 53.42;
    p.lon[0] = -6.27;
    T_EQ_INT(hub_set_controller(b->hb, &p), 0);
    voice_on(a, OA_VOICE_OPUS, OA_RECEIVE_RAW, OA_SOUND_OPUS);
    voice_on(b, mode, OA_RECEIVE_RAW, OA_SOUND_OPUS);
    voice_on(c, OA_VOICE_OPUS, OA_RECEIVE_RAW, OA_SOUND_OPUS);
    tune1(a, TOWER);
    tune1(c, APPROACH);
    for (i = 0; i < 2; i++) {
        radio(i, i == 0 ? TOWER : APPROACH, 1);
        g_radios.radio[i].group = 1;
    }
    tune(b);
    a->tone = b->tone = c->tone = 1000.0;
    w_run(w, 4 * SEC);
    T_ASSERT(hears(w, a, c));
    T_EQ_STR(c->heard, "EIN123");
    T_ASSERT(c->frames > 20 && c->coupled == c->frames); /* the end too */
    T_EQ_INT(count(b, OA_EV_TALK, 1), 1); /* the controller hears it on the one it was sent on */
    T_EQ_INT(last_ev(b, OA_EV_TALK)->flags, 0);
    T_ASSERT(hears(w, c, a));
    T_EQ_STR(a->heard, "RYR789");
    T_EQ_INT(last_ev(b, OA_EV_TALK)->flags, 1);
    /* and both hear the controller */
    forget(a);
    forget(c);
    if (mode == OA_VOICE_OPUS) {
        b->sending = 1;
        b->send_radios = 3;
    } else {
        key(b, 1);
    }
    w_run(w, 600 * MS);
    T_EQ_INT(status(b).transmitting, 3);
    T_EQ_INT(status(a).receiving, 1);
    T_EQ_INT(status(c).receiving, 1);
    T_ASSERT(a->coupled == 0 && c->coupled == 0);
    key(b, 0);
    w_run(w, 600 * MS);
    T_EQ_STR(a->heard, "EIDW_TWR");
    T_EQ_STR(c->heard, "EIDW_TWR");
    /* coupled no more */
    radio(0, TOWER, 1);
    radio(1, APPROACH, 1);
    tune(b);
    w_run(w, 500 * MS);
    T_ASSERT(!hears(w, a, c));
    w_free(w);
    free(w);
}

/* Each frame twice while frames get lost, and only then. */
static void copies(void)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b;
    oa_voice_status st;
    uint32_t saved, lost;
    T_CASE("adapter voice: copies come and go with the loss");
    T_ASSERT(w != NULL);
    pair(w, 68, OA_VOICE_PCM, OA_VOICE_PCM);
    a = &w->c[0];
    b = &w->c[1];
    key(a, 1);
    w_run(w, 5 * SEC);
    T_EQ_INT(status(a).copies, 0);
    T_EQ_INT(status(b).lost, 0);
    a->n->out.loss = 0.05;
    w_run(w, 8 * SEC);
    st = status(a);
    T_EQ_INT(st.copies, 1);
    T_ASSERT(st.loss_out > 10 && st.loss_out < 150);
    lost = status(b).lost;
    w_run(w, 20 * SEC);
    T_EQ_INT(status(a).copies, 1);
    T_ASSERT(status(b).lost <= lost + 12u); /* of 1000 frames 50 are lost, nearly all come back */
    a->n->out.loss = 0.0;
    w_run(w, 20 * SEC);
    T_EQ_INT(status(a).copies, 0);
    T_EQ_INT(status(a).loss_out, 0);
    key(a, 0);
    w_run(w, 1 * SEC);
    /* the same on the way from the server, which does it by itself */
    w->sn->out.loss = 0.05;
    key(a, 1);
    w_run(w, 10 * SEC);
    saved = status(b).copies_in;
    lost = status(b).lost;
    w_run(w, 20 * SEC);
    T_ASSERT(status(b).copies_in >= saved + 25u);
    T_ASSERT(status(b).lost <= lost + 12u);
    T_ASSERT(status(b).loss_in < 20);
    key(a, 0);
    w_free(w);
    free(w);
}

/* ---- the delay ---- */

static int by_size(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

/* From the sample that the microphone took to the same sample at the headset,
 * without what the sound card and its driver add: median and worst of 100
 * beginnings of a tone. 10 ms of network, the blocks of both sound cards at
 * times of their own. */
static void delay(double out[2], double jitter_ms, int mode, int receive, int format)
{
    static const char *const kind[] = {"Opus", "float", "16 bits"};
    vw *w = malloc(sizeof *w);
    cl *a, *b;
    double *d = calloc(128, sizeof *d);
    size_t n = 0, i, last_on = 0;
    uint64_t start_in, start_out, out_at;
    unsigned k = 0, buffer;
    T_ASSERT(w != NULL && d != NULL);
    pair(w, 69, OA_VOICE_PCM, 0);
    a = &w->c[0];
    b = &w->c[1];
    voice_on(b, mode, receive, format);
    a->tone = 0.0;
    a->sound_at = c_now(a) + 3700; /* its blocks end at other times than the other's begin */
    w_run(w, 20 * MS);
    a->n->out.jitter_us = w->sn->out.jitter_us = (uint64_t)(jitter_ms * 500.0);
    key(a, 1);
    w_run(w, 5 * SEC); /* the buffer finds its size */
    forget(b);
    start_in = a->sound_at - (uint64_t)a->off - 10 * MS; /* when the first sample of the next block was taken */
    out_at = b->sound_at - (uint64_t)b->off; /* the block after this one is the first */
    a->burst_at = 0;
    a->bursts = 1;
    w_run(w, 50 * SEC);
    buffer = status(b).delay_ms;
    start_out = mode == OA_VOICE_PCM ? out_at : b->first_at;
    key(a, 0);
    for (i = 0; i + 48 < b->npcm && n < 128; i += 12) { /* half a millisecond's peak */
        double top = 0.0;
        size_t j;
        for (j = i; j < i + 48; j++)
            top = fabs((double)b->pcm[j]) > top ? fabs((double)b->pcm[j]) : top;
        if (top < 0.1)
            continue;
        if (last_on == 0 || i - last_on > BURST / 4u) {
            double heard = (double)start_out + (double)(i + 24) / 0.048;
            double said = (double)start_in + (double)k * (double)BURST / 0.048;
            while (heard - said > 400000.0) { /* one that was lost */
                k++;
                said += (double)BURST / 0.048;
            }
            d[n++] = (heard - said) / 1000.0;
            k++;
        }
        last_on = i;
    }
    T_ASSERT(n >= 95 && n <= 101);
    qsort(d, n, sizeof *d, by_size);
    out[0] = d[n / 2];
    out[1] = d[n - 1];
    if (getenv("OPENFSD_VOICE_DELAY") != NULL)
        printf("  adapter voice: %s%s, 10 ms of network and up to %.0f ms more: %.1f ms from sample to sample (median), "
               "%.1f to %.1f, %u bursts; the buffer has %u ms\n",
               mode == OA_VOICE_PCM            ? "PCM"
               : receive == OA_RECEIVE_RAW     ? "RAW"
                                               : "RENDERED ",
               mode == OA_VOICE_OPUS && receive != OA_RECEIVE_RAW ? kind[format] : "", jitter_ms, d[n / 2], d[0],
               d[n - 1], (unsigned)n, buffer);
    free(d);
    w_free(w);
    free(w);
}

static void delays(void)
{
    double d[2], raw[2];
    T_CASE("adapter voice: the delay");
    delay(d, 0.0, OA_VOICE_PCM, 0, 0);
    T_ASSERT(d[0] > 20.0 && d[0] < 80.0 && d[1] < 90.0);
    delay(d, 10.0, OA_VOICE_PCM, 0, 0);
    T_ASSERT(d[0] < 80.0 && d[1] < 90.0);
    delay(d, 60.0, OA_VOICE_PCM, 0, 0);
    T_ASSERT(d[0] < 140.0 && d[1] < 200.0);
    delay(raw, 0.0, OA_VOICE_OPUS, OA_RECEIVE_RAW, 0);
    T_ASSERT(raw[1] < 45.0);
    delay(d, 0.0, OA_VOICE_OPUS, OA_RECEIVE_RENDERED, OA_SOUND_F32);
    T_ASSERT(d[0] - raw[0] < 60.0);
    delay(d, 0.0, OA_VOICE_OPUS, OA_RECEIVE_RENDERED, OA_SOUND_OPUS);
    T_ASSERT(d[0] - raw[0] < 65.0);
}

/* A controller with far antennas, one radio on the speaker, one muted, and two
 * that are coupled. */
static void sites_and_outputs(void)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b, *c;
    oa_sites *s = calloc(1, sizeof *s);
    oa_voice_status st;
    T_CASE("adapter voice: sites, speaker, mute, coupling");
    T_ASSERT(w != NULL && s != NULL);
    w_init(w, 62, 1);
    a = c_new(w);
    b = c_new(w);
    c = c_new(w);
    pilot(a, "EIN123", 1001, 240.0, 3000.0); /* low, and far from Dublin */
    pilot(c, "BAW456", 1003, 5.0, 3000.0);
    tower(b, "EIDW_CTR", 1002, TOWER, 5);
    voice_on(a, OA_VOICE_PCM, 0, 0);
    voice_on(b, OA_VOICE_PCM, 0, 0);
    voice_on(c, OA_VOICE_PCM, 0, 0);
    tune1(a, TOWER);
    tune1(b, TOWER);
    tune1(c, APPROACH);
    a->tone = 1000.0;
    w_run(w, 4 * SEC);
    T_ASSERT(!hears(w, a, b));
    s->size = sizeof *s;
    s->n = 1;
    s->site[0].id = 9;
    s->site[0].lat = 53.42 + 235.0 / 60.0;
    s->site[0].lon = -6.27;
    s->site[0].height_ft = 100;
    s->site[0].above_ground = 1;
    T_EQ_INT(avoice_sites(b->av, s), 0);
    radio(0, TOWER, 1);
    g_radios.radio[0].nsites = 1;
    g_radios.radio[0].site[0] = 9;
    g_radios.radio[0].group = 1;
    g_radios.radio[0].speaker = 1;
    radio(1, TOWER + 5000, 0);
    tune(b);
    w_run(w, 500 * MS);
    forget(b);
    key(a, 1);
    w_run(w, 1 * SEC);
    st = status(b);
    T_EQ_INT(st.receiving, 1);
    T_ASSERT(st.speaker_level > 0.05f && st.headset_level < 0.001f);
    radio(0, TOWER, 1);
    g_radios.radio[0].nsites = 1;
    g_radios.radio[0].site[0] = 9;
    g_radios.radio[0].mute = 1;
    tune(b);
    w_run(w, 3 * SEC);
    st = status(b);
    T_EQ_INT(st.receiving, 1); /* received, but unheard */
    T_ASSERT(st.speaker_level < 0.01f && st.headset_level < 0.01f);
    key(a, 0);
    free(s);
    w_free(w);
    free(w);
}

/* ---- files ---- */

/* A folder of this run's own: several may run at once, and the lock of voice is
 * a file in it. */
static char g_dir[64];

static const char *in_dir(char out[128], const char *before, const char *name)
{
    if (g_dir[0] == '\0') {
        int here;
        (void)snprintf(g_dir, sizeof g_dir, "build/oa-voice-%llx-%llx", (unsigned long long)loop_now_us(),
                       (unsigned long long)((uintptr_t)&here >> 4));
        T_EQ_INT(fs_mkdir(g_dir), 0);
    }
    (void)snprintf(out, 128, "%s%s/%s", before, g_dir, name);
    return out;
}

static void drop_file(const char *name)
{
    char path[128];
    (void)remove(in_dir(path, "", name));
}

/* ---- the devices that were chosen, and no others ----------------------------------------------- */

/* A computer with a microphone and speakers of its own, the defaults, and
 * two headsets. It notes every device that is opened. */
#define PC_LOG 64u
typedef struct {
    mutex_t mu;
    size_t n;
    struct {
        audio_stream stream;
        char id[32];
    } open[PC_LOG];
    int mics, outs;              /* open now */
    int hold;                    /* they give and take nothing yet */
    int loud;                    /* what the microphone hears */
} pc;

typedef struct {
    pc *p;
    audio_port *port;
    int input;
    uint64_t at;
} pc_dev;

static const char *const pc_ids[] = {"room", "one", "two"};

static audio_err pc_start(void *arg, void **ctx)
{
    *ctx = arg;
    return AUDIO_OK;
}
static int pc_list(void *ctx, audio_devinfo *out, size_t max)
{
    size_t i;
    (void)ctx;
    if (max < 6) /* no T_ASSERT: this is the devices' thread */
        return 0;
    memset(out, 0, 6 * sizeof *out);
    for (i = 0; i < 6; i++) {
        cut(out[i].id, sizeof out[i].id, pc_ids[i % 3u]);
        cut(out[i].name, sizeof out[i].name, pc_ids[i % 3u]);
        out[i].input = i < 3;
        out[i].is_default = i % 3u == 0;
    }
    return 6;
}
static audio_err pc_open(void *ctx, const audio_want *w, void **dev, audio_opened *out)
{
    pc *p = ctx;
    pc_dev *d = calloc(1, sizeof *d);
    if (d == NULL)
        return AUDIO_ERR_OTHER;
    d->p = p;
    d->port = w->port;
    d->input = w->stream == AUDIO_INPUT;
    d->at = w->now_us;
    cut(out->name, sizeof out->name, w->id);
    mutex_lock(&p->mu);
    p->mics += d->input;
    p->outs += !d->input;
    if (p->n < PC_LOG) {
        p->open[p->n].stream = w->stream;
        cut(p->open[p->n].id, sizeof p->open[p->n].id, w->id);
        p->n++;
    }
    mutex_unlock(&p->mu);
    *dev = d;
    return AUDIO_OK;
}
static void pc_close(void *dev)
{
    pc_dev *d = dev;
    mutex_lock(&d->p->mu);
    d->p->mics -= d->input;
    d->p->outs -= !d->input;
    mutex_unlock(&d->p->mu);
    free(d);
}
static uint64_t pc_pump(void *dev, uint64_t now)
{
    float x[480];
    pc_dev *d = dev;
    int hold, loud, i;
    mutex_lock(&d->p->mu);
    hold = d->p->hold;
    loud = d->p->loud;
    mutex_unlock(&d->p->mu);
    for (; d->at <= now; d->at += 10u * MS) {
        if (hold)
            continue;
        memset(x, 0, sizeof x);
        for (i = 0; i < 480 && loud && d->input; i++)
            x[i] = i % 48 < 24 ? 0.3f : -0.3f;
        if (d->input)
            audio_port_capture(d->port, x, 480);
        else
            audio_port_play(d->port, x, 480);
    }
    return d->at;
}
static const audio_backend pc_backend = {"test", pc_start, NULL, pc_list, pc_open, pc_close, NULL, pc_pump};

/* How often a stream was opened with this device. */
static size_t opened(pc *p, int stream, const char *id)
{
    size_t i, n = 0;
    mutex_lock(&p->mu);
    for (i = 0; i < p->n; i++)
        n += (stream < 0 || (int)p->open[i].stream == stream) && strcmp(p->open[i].id, id) == 0;
    mutex_unlock(&p->mu);
    return n;
}

static void no_poke(void *ud) { (void)ud; }

typedef struct {
    vrun *r;
    cl *c;
    pc *p;
    vrun_test t;
    oa_voice_config v;
    int where, times, again;     /* what to do where */
} meeting;

/* The library's thread, once. */
static void pass(meeting *m)
{
    uint64_t now = c_now(m->c);
    (void)acore_poll(m->c->a, now);
    (void)vrun_poll(m->r, (uint64_t)loop_now_us());
    T_ASSERT(files_settle(5000));
}

static void other_devices(meeting *m, const char *id)
{
    char text[200];
    FILE *f = fopen(m->v.settings_file, "wb");
    T_ASSERT(f != NULL);
    if (f == NULL)
        return;
    (void)snprintf(text, sizeof text, "input %s X\nheadset %s X\nspeaker %s X\n", id, id, id);
    (void)fwrite(text, 1, strlen(text), f);
    fclose(f);
}

static void meet(void *ud, int where)
{
    meeting *m = ud;
    if (where != m->where || m->times == 0)
        return;
    m->times--;
    if (m->again) { /* in the library's thread: the client stops, chooses others and starts */
        char err[160];
        vrun_stop(m->r);
        mutex_lock(&m->p->mu);
        m->p->n = 0;
        mutex_unlock(&m->p->mu);
        other_devices(m, "two");
        T_EQ_INT(vrun_start(m->r, &m->v, err, sizeof err), 0);
    } else { /* in the client's: the library's thread comes by */
        pass(m);
        pass(m);
    }
}

/* Voice starts while the library's thread is at `where`, or with again, the
 * thread is there while voice stops and starts with other devices. */
static void chosen_only(int where, int again)
{
    char conf[128];
    vw *w = malloc(sizeof *w);
    static pc p;
    meeting m;
    cl *c;
    avoice *mine;
    char err[160] = "";
    const char *want = again ? "two" : "one";
    int i;
    T_ASSERT(w != NULL);
    memset(&p, 0, sizeof p);
    mutex_init(&p.mu);
    memset(&m, 0, sizeof m);
    w_init(w, 70, 1);
    c = c_new(w);
    m.r = vrun_new(c->hb, no_poke, NULL, NULL);
    T_ASSERT(m.r != NULL);
    m.c = c;
    m.p = &p;
    m.where = where;
    m.times = where != 0;
    m.again = again;
    m.t.backend = &pc_backend;
    m.t.backend_arg = &p;
    m.t.at = meet;
    m.t.ud = &m;
    vrun_set_test(m.r, &m.t);
    m.v.size = sizeof m.v;
    m.v.mode = OA_VOICE_DEVICES;
    m.v.client_ptt = 1;
    m.v.settings_file = in_dir(conf, "", "voice.conf");
    acore_free(c->a); /* the same client with the voice of a real one */
    mine = c->av;
    c->av = vrun_voice(m.r);
    c->cfg.voice = c->av;
    c->a = acore_new(&c->cfg, c->hb, c_now(c));
    pilot(c, "EIN123", 1001, 5.0, 5000.0);
    tune1(c, TOWER);
    w_run(w, 3 * SEC); /* online before voice starts: devices are wanted at once */
    other_devices(&m, "one");
    if (again)
        m.times = 0;
    T_EQ_INT(vrun_start(m.r, &m.v, err, sizeof err), 0);
    T_EQ_STR(err, "");
    if (again) {
        for (i = 0; i < 200 && opened(&p, -1, "one") < 3; i++) {
            pass(&m);
            thread_sleep_ms(2);
        }
        T_ASSERT(opened(&p, -1, "one") >= 2);
        T_EQ_INT(opened(&p, -1, "room"), 0);
        m.times = 1;
    }
    for (i = 0; i < 200 && opened(&p, AUDIO_INPUT, want) == 0; i++) {
        pass(&m);
        thread_sleep_ms(2);
    }
    for (i = 0; i < 20; i++) {
        pass(&m);
        thread_sleep_ms(2);
    }
    T_EQ_INT(m.times, 0); /* they did meet there */
    T_EQ_INT(opened(&p, AUDIO_INPUT, want), 1);
    T_EQ_INT(opened(&p, AUDIO_HEADSET, want), 1); /* the speaker is the same device */
    T_EQ_INT(opened(&p, -1, "room"), 0);
    T_EQ_INT(opened(&p, -1, again ? "one" : "two"), 0);
    vrun_stop(m.r);
    acore_free(c->a);
    c->a = NULL;
    vrun_free(m.r);
    c->av = mine;
    w_free(w);
    free(w);
    mutex_destroy(&p.mu);
    drop_file("voice.conf");
    drop_file("voice-1001.lock");
}

/* ---- when the devices are open ----------------------------------------------------------------- */

typedef struct {
    vw *w;
    pc p;
    meeting m;
    cl *c;
    avoice *mine;
    char conf[128];
} desk;

/* A client with devices that takes its time from the simulation. */
static void desk_new(desk *d, const char *file)
{
    char err[160] = "";
    memset(d, 0, sizeof *d);
    d->w = malloc(sizeof *d->w);
    T_ASSERT(d->w != NULL);
    mutex_init(&d->p.mu);
    w_init(d->w, 70, 1);
    d->c = c_new(d->w);
    d->m.r = vrun_new(d->c->hb, no_poke, NULL, NULL);
    T_ASSERT(d->m.r != NULL);
    d->m.c = d->c;
    d->m.p = &d->p;
    d->m.t.backend = &pc_backend;
    d->m.t.backend_arg = &d->p;
    vrun_set_test(d->m.r, &d->m.t);
    d->m.v.size = sizeof d->m.v;
    d->m.v.mode = OA_VOICE_DEVICES;
    d->m.v.client_ptt = 1;
    d->m.v.settings_file = in_dir(d->conf, "", file);
    acore_free(d->c->a);
    d->mine = d->c->av;
    d->c->av = vrun_voice(d->m.r);
    d->c->cfg.voice = d->c->av;
    d->c->a = acore_new(&d->c->cfg, d->c->hb, c_now(d->c));
    T_EQ_INT(vrun_start(d->m.r, &d->m.v, err, sizeof err), 0);
    T_EQ_STR(err, "");
}

static void desk_free(desk *d)
{
    vrun_stop(d->m.r);
    T_ASSERT(d->p.mics == 0 && d->p.outs == 0);
    acore_free(d->c->a);
    d->c->a = NULL;
    vrun_free(d->m.r);
    d->c->av = d->mine;
    w_free(d->w);
    free(d->w);
    mutex_destroy(&d->p.mu);
    drop_file("voice-1001.lock");
}

static void desk_open(desk *d, int *mics, int *outs)
{
    mutex_lock(&d->p.mu);
    *mics = d->p.mics;
    *outs = d->p.outs;
    mutex_unlock(&d->p.mu);
}

/* Time goes by in the simulation, and the library's thread comes by. Devices
 * have a thread of their own: *mic says whether one was open at any look. */
static void desk_run(desk *d, uint64_t us, int *mic)
{
    uint64_t end = d->w->sm.now + us, part = us > 20u * SEC ? SEC : 100u * MS;
    int mics, outs;
    if (mic != NULL)
        *mic = 0;
    while (d->w->sm.now < end) {
        w_run(d->w, part);
        (void)vrun_poll(d->m.r, c_now(d->c));
        T_ASSERT(files_settle(5000)); /* the simulation's time does not wait for a disk */
        thread_sleep_ms(1);
        desk_open(d, &mics, &outs);
        if (mic != NULL)
            *mic |= mics;
    }
}

/* So many are open, once the devices' thread has done what it was told. */
static int desk_has(desk *d, int mics, int outs)
{
    int i, m = -1, o = -1;
    for (i = 0; i < 500; i++) {
        desk_open(d, &m, &o);
        if (m == mics && (o > 0) == (outs > 0))
            break;
        thread_sleep_ms(2);
    }
    if (i < 100) /* and it stays so */
        thread_sleep_ms(10);
    desk_open(d, &m, &o);
    if (m != mics || (o > 0) != (outs > 0))
        printf("  adapter voice: %d microphones and %d outputs are open\n", m, o);
    return m == mics && (o > 0) == (outs > 0);
}

static void net_down(cl *c, int down) { c->n->out.down = c->n->in_down = down; }

static void set_test(desk *d, int listen)
{
    oa_voice_settings s;
    memset(&s, 0, sizeof s);
    s.size = sizeof s;
    oa_voice_settings_init(&s);
    s.listen = listen;
    T_EQ_INT(vrun_set(d->m.r, &s), 0);
}

static void microphone(void)
{
    static desk d;
    size_t n;
    int seen;
    T_CASE("adapter voice: the microphone is closed before a radio transmits");
    desk_new(&d, "voice.conf");
    desk_run(&d, SEC, NULL);
    T_ASSERT(desk_has(&d, 0, 0)); /* not connected */
    pilot(d.c, "EIN123", 1001, 5.0, 5000.0);
    desk_run(&d, 3 * SEC, NULL);
    T_EQ_INT(d.c->state, OA_VOICE_READY);
    T_ASSERT(desk_has(&d, 0, 1)); /* no radio */
    radio(0, TOWER, 0);
    tune(d.c);
    desk_run(&d, 5 * SEC, &seen);
    T_ASSERT(!seen && desk_has(&d, 0, 1)); /* one to listen to */

    T_CASE("adapter voice: the microphone is open while a radio transmits");
    tune1(d.c, TOWER);
    desk_run(&d, 200 * MS, NULL);
    T_ASSERT(desk_has(&d, 1, 1)); /* before any key */
    desk_run(&d, 60 * SEC, NULL);
    T_ASSERT(desk_has(&d, 1, 1));
    n = opened(&d.p, AUDIO_INPUT, "room") + opened(&d.p, AUDIO_INPUT, "");
    T_EQ_INT(n, 1);

    T_CASE("adapter voice: another frequency or radio does not close it");
    radio(0, TOWER, 0);
    tune(d.c);
    desk_run(&d, 2 * SEC, NULL);
    T_ASSERT(desk_has(&d, 1, 1));
    radio(1, 121800, 1);
    tune(d.c);
    desk_run(&d, 10 * SEC, NULL);
    T_ASSERT(desk_has(&d, 1, 1));
    T_EQ_INT(opened(&d.p, AUDIO_INPUT, "room") + opened(&d.p, AUDIO_INPUT, ""), 1);

    T_CASE("adapter voice: it closes three seconds after the last radio that transmits");
    mutex_lock(&d.p.mu);
    d.p.loud = 1;
    mutex_unlock(&d.p.mu);
    radio(1, 121800, 0);
    tune(d.c);
    desk_run(&d, 2800 * MS, NULL);
    T_ASSERT(desk_has(&d, 1, 1));
    for (n = 0; n < 500 && status(d.c).mic_level < 0.1f; n++)
        thread_sleep_ms(2);
    T_ASSERT(status(d.c).mic_level >= 0.1f);
    desk_run(&d, 500 * MS, NULL);
    T_ASSERT(desk_has(&d, 0, 1));
    for (n = 0; n < 500 && status(d.c).mic_level > 0.0f; n++)
        thread_sleep_ms(2);
    T_ASSERT(status(d.c).mic_level == 0.0f); /* what it heard is forgotten */
    desk_run(&d, 600 * SEC, &seen);
    T_ASSERT(!seen && desk_has(&d, 0, 1));
    tune(d.c); /* all radios off */
    desk_run(&d, 10 * SEC, &seen);
    T_ASSERT(!seen);

    T_CASE("adapter voice: a key before the microphone gives sound transmits nothing");
    forget(d.c);
    mutex_lock(&d.p.mu);
    d.p.hold = 1;
    mutex_unlock(&d.p.mu);
    tune1(d.c, TOWER);
    desk_run(&d, 200 * MS, NULL);
    T_ASSERT(desk_has(&d, 1, 1));
    avoice_ptt(d.c->av, 0, 1);
    thread_sleep_ms(250); /* more than the silence that ends a transmission */
    desk_run(&d, SEC, NULL);
    T_EQ_INT(status(d.c).keyed, 1);
    T_EQ_INT(status(d.c).transmitting, 0);
    T_EQ_INT(count(d.c, OA_EV_TRANSMIT, -1), 0);
    mutex_lock(&d.p.mu);
    d.p.hold = 0;
    mutex_unlock(&d.p.mu);
    for (n = 0; n < 500 && status(d.c).transmitting == 0; n++)
        thread_sleep_ms(2);
    T_EQ_INT(status(d.c).transmitting, 1);
    desk_run(&d, 200 * MS, NULL);
    T_EQ_INT(count(d.c, OA_EV_TRANSMIT, 1), 1);
    avoice_ptt(d.c->av, 0, 0);

    T_CASE("adapter voice: a short loss of the connection closes nothing");
    desk_run(&d, 5 * SEC, NULL);
    n = opened(&d.p, -1, "room") + opened(&d.p, -1, "");
    forget(d.c);
    net_down(d.c, 1);
    while (d.c->state != OA_VOICE_OFFLINE && d.w->sm.now < 2000 * SEC)
        desk_run(&d, 100 * MS, NULL);
    T_EQ_INT(count(d.c, OA_EV_RECONNECTING, -1), 1);
    desk_run(&d, 5 * SEC, NULL);
    T_ASSERT(desk_has(&d, 1, 1));
    T_CASE("adapter voice: everything is closed ten seconds after the connection");
    desk_run(&d, 6 * SEC, NULL);
    T_ASSERT(desk_has(&d, 0, 0));
    T_EQ_INT(opened(&d.p, -1, "room") + opened(&d.p, -1, ""), n);
    radio(0, TOWER, 0);
    tune(d.c);
    tune1(d.c, TOWER); /* does not open it */
    desk_run(&d, 25 * SEC, &seen);
    T_ASSERT(!seen && desk_has(&d, 0, 0));
    T_CASE("adapter voice: and open again with the next connection");
    net_down(d.c, 0);
    desk_run(&d, 60 * SEC, NULL);
    T_EQ_INT(d.c->state, OA_VOICE_READY);
    T_ASSERT(desk_has(&d, 1, 1));
    T_CASE("adapter voice: closed for an hour without a server");
    net_down(d.c, 1);
    desk_run(&d, 60 * SEC, NULL);
    desk_run(&d, 3600 * SEC, &seen);
    T_ASSERT(!seen && desk_has(&d, 0, 0));

    T_CASE("adapter voice: the microphone test");
    set_test(&d, 1);
    desk_run(&d, SEC, NULL);
    T_ASSERT(desk_has(&d, 1, 1));
    set_test(&d, 0);
    desk_run(&d, 200 * MS, NULL);
    T_ASSERT(desk_has(&d, 0, 0));

    T_CASE("adapter voice: logged off: closed at once");
    net_down(d.c, 0);
    desk_run(&d, 60 * SEC, NULL);
    T_ASSERT(desk_has(&d, 1, 1));
    acore_logoff(d.c->a, c_now(d.c));
    desk_run(&d, 300 * MS, NULL);
    T_ASSERT(desk_has(&d, 0, 0));
    desk_free(&d);
}

/* The settings are named, but cannot be read. */
static void no_settings(void)
{
    static desk d;
    oa_voice_status st;
    char path[128];
    FILE *f;
    int seen;
    T_CASE("adapter voice: no settings yet: the defaults");
    desk_new(&d, "voice.conf"); /* the folder is there */
    pilot(d.c, "EIN123", 1001, 5.0, 5000.0);
    tune1(d.c, TOWER);
    desk_run(&d, 3 * SEC, NULL);
    st = status(d.c);
    T_EQ_INT(st.problems & OA_VOICE_NO_SETTINGS, 0);
    T_ASSERT(desk_has(&d, 1, 1));
    desk_free(&d);

    T_CASE("adapter voice: the settings cannot be read");
    desk_new(&d, "Zo\xc3\xab/voice.conf");
    pilot(d.c, "EIN123", 1001, 5.0, 5000.0);
    tune1(d.c, TOWER);
    w_run(d.w, 3 * SEC);
    (void)vrun_poll(d.m.r, c_now(d.c));
    desk_run(&d, 400 * MS, &seen);
    T_ASSERT(!seen); /* it looks again before it opens anything */
    desk_run(&d, 2 * SEC, NULL);
    st = status(d.c);
    T_ASSERT((st.problems & OA_VOICE_NO_SETTINGS) != 0);
    T_EQ_STR(st.text, T(adapter_voice_defaults_devices));
    T_EQ_INT(st.state, OA_VOICE_READY);
    T_ASSERT((last_ev(d.c, OA_EV_VOICE)->flags & OA_VOICE_NO_SETTINGS) != 0);
    T_ASSERT(desk_has(&d, 1, 1));

    T_CASE("adapter voice: the settings can be read again, in a folder with an accent");
    T_EQ_INT(fs_mkdir_utf8(in_dir(path, "", "Zo\xc3\xab")), 0);
    f = file_open(d.m.v.settings_file, "wb");
    T_ASSERT(f != NULL);
    if (f != NULL) {
        (void)fputs("input two X\nheadset two X\nspeaker two X\n", f);
        fclose(f);
    }
    desk_run(&d, 3 * SEC, NULL);
    T_EQ_INT(status(d.c).problems & OA_VOICE_NO_SETTINGS, 0);
    T_ASSERT(opened(&d.p, AUDIO_INPUT, "two") == 1 && opened(&d.p, AUDIO_HEADSET, "two") == 1);
    (void)file_remove(d.m.v.settings_file);
    desk_run(&d, 3 * SEC, NULL); /* those that were read count on */
    T_EQ_INT(status(d.c).problems & OA_VOICE_NO_SETTINGS, 0);
    T_EQ_INT(opened(&d.p, AUDIO_INPUT, "two"), 1);
    T_ASSERT(desk_has(&d, 1, 1));
    desk_free(&d);
    drop_file("Zo\xc3\xab"); /* the folder */
}

/* The disk with the settings does not answer. */
static a32 hang_on, hang_in;

static void hang_at(void *ud, const char *key)
{
    (void)ud;
    if (key != NULL)
        return;
    a32_store(&hang_in, 1);
    while (a32_load(&hang_on) != 0)
        thread_sleep_ms(1);
    a32_store(&hang_in, 0);
}

/* As desk_run, without waiting for the disk. */
static void desk_hang(desk *d, uint64_t us, int *mic)
{
    uint64_t end = d->w->sm.now + us;
    int mics, outs;
    *mic = 0;
    while (d->w->sm.now < end) {
        long long t0;
        w_run(d->w, 100 * MS);
        t0 = loop_now_us();
        (void)vrun_poll(d->m.r, c_now(d->c));
        T_ASSERT(loop_now_us() - t0 < 1000 * 1000);
        thread_sleep_ms(1);
        desk_open(d, &mics, &outs);
        *mic |= mics;
    }
}

static void slow_settings(void)
{
    static desk d;
    FILE *f;
    int seen, i;
    T_CASE("adapter voice: the settings are on a disk that hangs: no device before they are known");
    desk_new(&d, "voice.conf");
    f = file_open(d.m.v.settings_file, "wb");
    T_ASSERT(f != NULL);
    if (f != NULL) {
        (void)fputs("input two X\nheadset two X\nspeaker two X\n", f);
        fclose(f);
    }
    a32_store(&hang_on, 1);
    files_set_test(hang_at, NULL);
    pilot(d.c, "EIN123", 1001, 5.0, 5000.0);
    tune1(d.c, TOWER);
    desk_hang(&d, 9 * SEC, &seen);
    T_ASSERT(a32_load(&hang_in) != 0);
    T_ASSERT(!seen);
    T_EQ_INT(status(d.c).problems & OA_VOICE_NO_SETTINGS, 0);
    T_CASE("adapter voice: but not for ever");
    desk_hang(&d, 3 * SEC, &seen);
    T_ASSERT((status(d.c).problems & OA_VOICE_NO_SETTINGS) != 0);
    T_ASSERT(desk_has(&d, 1, 1));
    T_EQ_INT(opened(&d.p, AUDIO_INPUT, "two"), 0);
    T_CASE("adapter voice: and the user's own once it answers");
    a32_store(&hang_on, 0);
    for (i = 0; i < 3; i++)
        desk_run(&d, 1 * SEC, NULL);
    T_EQ_INT(status(d.c).problems & OA_VOICE_NO_SETTINGS, 0);
    T_EQ_INT(opened(&d.p, AUDIO_INPUT, "two"), 1);
    files_set_test(NULL, NULL);
    (void)file_remove(d.m.v.settings_file);
    desk_free(&d);
}

/* ---- names over a new connection ------------------------------------------------------------------ */

/* A server that was started anew counts transmissions from 1 again: nobody may
 * be shown with the name of who had the number before. */
static void names_after_restart(double loss, uint64_t seed)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b, *c;
    size_t i, right = 0;
    int k;
    T_ASSERT(w != NULL);
    w_init(w, seed, 1);
    a = c_new(w);
    b = c_new(w);
    c = c_new(w);
    pilot(a, "EIN123", 1001, 5.0, 5000.0);
    tower(b, "EIDW_TWR", 1002, TOWER, 5);
    pilot(c, "BAW456", 1003, 6.0, 6000.0);
    voice_on(a, OA_VOICE_PCM, 0, 0);
    voice_on(b, OA_VOICE_PCM, 0, 0);
    voice_on(c, OA_VOICE_PCM, 0, 0);
    tune1(a, TOWER);
    tune1(b, TOWER);
    tune1(c, TOWER);
    a->tone = c->tone = 1000.0;
    w_run(w, 4 * SEC);
    for (k = 0; k < 6; k++)
        T_ASSERT(hears(w, a, b));
    w->sn->ep = NULL;
    v2srv_stop(w->v);
    w->v = NULL;
    w_run(w, 2 * SEC);
    server_up(w);
    w_run(w, 60 * SEC);
    T_EQ_INT(b->state, OA_VOICE_READY);
    w->sn->out.loss = loss;
    for (k = 0; k < 6; k++) {
        forget(b);
        key(c, 1);
        w_run(w, 1500 * MS);
        key(c, 0);
        w_run(w, SEC);
        for (i = 0; i < b->nev; i++)
            if (b->ev[i].type == OA_EV_TALK) {
                T_ASSERT(strcmp(b->ev[i].callsign, "EIN123") != 0);
                right += b->ev[i].code != 0 && strcmp(b->ev[i].callsign, "BAW456") == 0;
            }
    }
    T_ASSERT(right >= (loss > 0.05 ? 4u : 6u));
    w_free(w);
    free(w);
}

/* The connection goes and comes back at the same server while somebody talks:
 * the callsign is there again, and never another. */
static void names_after_resume(void)
{
    vw *w = malloc(sizeof *w);
    cl *a, *b;
    size_t i;
    int k;
    T_ASSERT(w != NULL);
    w_init(w, 71, 1);
    a = c_new(w);
    b = c_new(w);
    pilot(a, "EIN123", 1001, 5.0, 5000.0);
    tower(b, "EIDW_TWR", 1002, TOWER, 5);
    voice_on(a, OA_VOICE_PCM, 0, 0);
    voice_on(b, OA_VOICE_PCM, 0, 0);
    tune1(a, TOWER);
    tune1(b, TOWER);
    a->tone = 1000.0;
    w_run(w, 4 * SEC);
    key(a, 1);
    w_run(w, SEC);
    T_EQ_STR(status(b).radio[0].callsign, "EIN123");
    forget(b);
    net_down(b, 1);
    for (k = 0; k < 400 && count(b, OA_EV_RECONNECTING, -1) == 0; k++)
        w_run(w, 100 * MS);
    T_EQ_INT(count(b, OA_EV_TALK, 0), 1); /* it ended here, with its name */
    T_EQ_STR(last_ev(b, OA_EV_TALK)->callsign, "EIN123");
    net_down(b, 0);
    for (k = 0; k < 400 && status(b).receiving == 0; k++)
        w_run(w, 100 * MS);
    w_run(w, 500 * MS);
    T_EQ_INT(count(b, OA_EV_ONLINE, -1), 1);
    T_EQ_INT(status(b).receiving, 1);
    T_EQ_STR(status(b).radio[0].callsign, "EIN123");
    for (i = 0; i < b->nev; i++)
        if (b->ev[i].type == OA_EV_TALK)
            T_EQ_STR(b->ev[i].callsign, "EIN123"); /* and not without one first */
    key(a, 0);
    w_free(w);
    free(w);
}

static void names(void)
{
    static const double loss[] = {0.0, 0.02, 0.1};
    unsigned i, seed;
    T_CASE("adapter voice: no name of before after the server was started anew");
    for (i = 0; i < 3; i++)
        for (seed = 0; seed < 4; seed++)
            names_after_restart(loss[i], 900u + seed);
    T_CASE("adapter voice: the name stays when the same server goes on");
    names_after_resume();
}

static void chosen_devices(void)
{
    T_CASE("adapter voice: the chosen devices, and no others");
    chosen_only(0, 0);
    T_CASE("adapter voice: the chosen devices, the library's thread is quicker");
    chosen_only(VRUN_AT_OPEN, 0);
    T_CASE("adapter voice: the chosen devices, the library's thread is in between");
    chosen_only(VRUN_AT_DEVICES, 0);
    T_CASE("adapter voice: the chosen devices, the client is quicker");
    chosen_only(VRUN_AT_CHOSEN, 1);
}

/* ---- as a client has it: threads, sockets, devices ------------------------------------------- */

typedef struct {
    v2srv_config cfg;
    store *db;
    thread_t t;
    mutex_t mu;
    int stop, port;
} place;

static void serve(void *ud)
{
    place *p = ud;
    loop *l = loop_new();
    v2srv *v = l != NULL ? v2srv_start(&p->cfg, l, NULL, NULL) : NULL;
    int stop = v == NULL;
    mutex_lock(&p->mu);
    p->port = v != NULL ? (int)v2srv_port(v) : -1;
    mutex_unlock(&p->mu);
    while (!stop) {
        (void)loop_run_once(l, v2srv_timeout_ms(v, 20));
        v2srv_service(v);
        mutex_lock(&p->mu);
        stop = p->stop;
        mutex_unlock(&p->mu);
    }
    if (v != NULL)
        v2srv_stop(v);
    loop_free(l);
}

static void write_tone(const char *path)
{
    uint8_t h[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0,
                     1, 0, 0x80, 0xbb, 0, 0, 0, 0x77, 1, 0, 2, 0, 16, 0, 'd', 'a', 't', 'a', 0, 0, 0, 0};
    uint32_t i, n = 48000u * 2u;
    FILE *f = fopen(path, "wb");
    T_ASSERT(f != NULL);
    if (f == NULL)
        return;
    for (i = 0; i < 4; i++) {
        h[4u + i] = (uint8_t)((n + 36u) >> (8u * i));
        h[40u + i] = (uint8_t)(n >> (8u * i));
    }
    (void)fwrite(h, 1, sizeof h, f);
    for (i = 0; i < n / 2u; i++) {
        int v = (int)(10000.0 * sin(2.0 * PI * 1000.0 * i / 48000.0));
        uint16_t u = (uint16_t)v;
        (void)fputc(u & 0xff, f);
        (void)fputc(u >> 8, f);
    }
    fclose(f);
}

/* The last seconds of a written file, as if c had heard them. */
static void read_wav(cl *c, const char *path)
{
    uint8_t b[2];
    FILE *f = fopen(path, "rb");
    memset(c, 0, sizeof *c);
    T_ASSERT(f != NULL);
    if (f == NULL)
        return;
    (void)fseek(f, 44, SEEK_SET);
    while (fread(b, 1, 2, f) == 2) {
        float x = (float)(int16_t)(uint16_t)(b[0] | b[1] << 8) / 32768.0f;
        hear(c, &x, 1);
    }
    fclose(f);
}

typedef struct {
    oa *k;
    int state, talks, transmits, devices, problems;
    char talker[16];
} user;

static void look(user *u, int ms)
{
    oa_event ev;
    memset(&ev, 0, sizeof ev);
    for (; ms >= 0; ms -= 5) {
        ev.size = sizeof ev;
        while (oa_next(u->k, &ev)) {
            if (ev.type == OA_EV_VOICE) {
                u->state = ev.code;
                u->problems = ev.flags;
            } else if (ev.type == OA_EV_TALK && ev.code == 1) {
                u->talks++;
                cut(u->talker, sizeof u->talker, ev.peer.callsign);
            } else if (ev.type == OA_EV_TRANSMIT) {
                u->transmits++;
            }
            ev.size = sizeof ev;
        }
        thread_sleep_ms(5);
    }
}

static int until(user *u, int state)
{
    int i;
    for (i = 0; i < 100 && u->state != state; i++)
        look(u, 20);
    return u->state == state;
}

static void fly(user *u, double lat)
{
    oa_own o;
    memset(&o, 0, sizeof o);
    o.size = sizeof o;
    o.lat = lat;
    o.lon = -6.27;
    o.alt_ft = 5000;
    o.have_velocity = 1;
    o.xpdr = OA_XPDR_MODE_C;
    o.squawk = 2000;
    T_EQ_INT(oa_set_own(u->k, &o), 0);
}

static void arrive(user *u, const char *link, const char *cs, uint32_t cid, const char *state)
{
    oa_config c;
    oa_login l;
    char err[160] = "";
    memset(u, 0, sizeof *u);
    u->state = -1;
    oa_config_init(&c);
    c.join_link = link;
    c.client_name = "unit test";
    c.state_dir = state;
    u->k = oa_new(&c, err, sizeof err);
    T_EQ_STR(err, "");
    T_ASSERT(u->k != NULL);
    memset(&l, 0, sizeof l);
    l.size = sizeof l;
    l.role = OA_PILOT;
    l.callsign = cs;
    l.password = "pw";
    l.real_name = "Test User";
    l.cid = cid;
    l.rating = 1;
    fly(u, 53.5);
    T_EQ_INT(oa_connect(u->k, &l), 0);
}

static int voice_of(user *u, int mode, const char *in, const char *hs, const char *sp)
{
    oa_voice_config c;
    oa_voice_settings s;
    oa_radios r;
    char err[160] = "";
    int ok;
    memset(&s, 0, sizeof s);
    s.size = sizeof s;
    oa_voice_settings_init(&s);
    s.input = in;
    s.headset = hs;
    s.speaker = sp;
    s.auto_gain = 0;
    T_EQ_INT(oa_voice_set(u->k, &s), 0);
    memset(&c, 0, sizeof c);
    c.size = sizeof c;
    c.mode = mode;
    c.client_ptt = 1;
    ok = oa_voice_start(u->k, &c, err, sizeof err);
    T_EQ_STR(err, "");
    memset(&r, 0, sizeof r);
    r.size = sizeof r;
    r.n = 1;
    r.radio[0].freq_khz = TOWER;
    r.radio[0].rx = r.radio[0].tx = 1;
    r.radio[0].volume = 1.0f;
    T_EQ_INT(oa_set_radios(u->k, &r), 0);
    return ok;
}

static oa_voice_status stand(user *u)
{
    oa_voice_status st;
    memset(&st, 0, sizeof st);
    st.size = sizeof st;
    oa_get_voice_status(u->k, &st);
    return st;
}

typedef struct {
    oa *k;
    int left, frames;
    long long last, gap;         /* the longest time between two frames, us */
} taker;

static void take_frames(void *ud)
{
    taker *t = ud;
    oa_voice_frame f;
    int r;
    memset(&f, 0, sizeof f);
    f.size = sizeof f;
    while ((r = oa_voice_next(t->k, &f, 100)) >= 0) {
        long long now = loop_now_us();
        if (r > 0 && t->frames > 0 && (f.flags & OA_FRAME_BEGIN) == 0 && now - t->last > t->gap)
            t->gap = now - t->last;
        t->frames += r;
        t->last = r > 0 ? now : t->last;
    }
    t->left = 1;
}

static void test_mode(int on)
{
#ifdef _WIN32
    (void)_putenv(on ? "OPENFSD_VOICE_TEST=1" : "OPENFSD_VOICE_TEST=");
#else
    (void)setenv("OPENFSD_VOICE_TEST", on ? "1" : "", 1);
#endif
}

/* A server with two accounts on a thread of its own. */
static int town_open(place *p, char link[JOINLINK_MAX + 1])
{
    uint8_t priv[32];
    noise_keypair key;
    store_user u;
    int i, port = 0;
    memset(p, 0, sizeof *p);
    mutex_init(&p->mu);
    p->db = store_open(":memory:");
    T_ASSERT(p->db != NULL);
    for (i = 1001; i <= 1002; i++) {
        memset(&u, 0, sizeof u);
        u.cid = i;
        memcpy(u.first_name, "User", 5);
        memcpy(u.password_hash, "x", 2);
        u.network_rating = 5;
        T_EQ_INT(store_user_create(p->db, &u), 0);
    }
    v2srv_config_defaults(&p->cfg);
    p->cfg.listen = "127.0.0.1:0";
    memset(priv, 0x21, sizeof priv);
    noise_keypair_from_private(&key, priv);
    p->cfg.key = key;
    p->cfg.auth = w_auth;
    p->cfg.build_threads = 0;
    p->cfg.db = p->db;
    T_EQ_INT(thread_start(&p->t, serve, p), 0);
    for (i = 0; i < 500 && port == 0; i++) {
        thread_sleep_ms(10);
        mutex_lock(&p->mu);
        port = p->port;
        mutex_unlock(&p->mu);
    }
    T_ASSERT(port > 0);
    if (port <= 0)
        return -1;
    T_ASSERT(joinlink_format(link, JOINLINK_MAX + 1u, "127.0.0.1", (uint16_t)port, key.pub) >= 0);
    return 0;
}

static void town_close(place *p)
{
    mutex_lock(&p->mu);
    p->stop = 1;
    mutex_unlock(&p->mu);
    thread_join(p->t);
    store_close(p->db);
    mutex_destroy(&p->mu);
}

static void with_devices(void)
{
    char tone_wav[128], out_wav[128], tone_id[128], out_id[128];
    static place p;
    static cl heard;
    static user a, b;
    char link[JOINLINK_MAX + 1];
    oa_voice_status st;
    thread_t ct;
    taker tk;
    double rms;
    int i;
    T_CASE("adapter voice: devices, threads and sockets");
    if (town_open(&p, link) != 0)
        return;
    test_mode(1); /* no device of this computer can be opened from here on */
    T_ASSERT(getenv("OPENFSD_VOICE_TEST") != NULL && strcmp(getenv("OPENFSD_VOICE_TEST"), "1") == 0);
    (void)in_dir(tone_id, "file:", "tone.wav");
    (void)in_dir(out_id, "file:", "out.wav");
    (void)in_dir(out_wav, "", "out.wav");
    write_tone(in_dir(tone_wav, "", "tone.wav"));
    arrive(&a, link, "EIN123", 1001, NULL);
    arrive(&b, link, "BAW456", 1002, NULL);
    T_EQ_INT(voice_of(&a, OA_VOICE_DEVICES, tone_id, "null", "null"), 0);
    T_EQ_INT(voice_of(&b, OA_VOICE_DEVICES, "null", out_id, "null"), 0);
    T_ASSERT(until(&a, OA_VOICE_READY) && until(&b, OA_VOICE_READY));
    look(&b, 500);
    oa_ptt(a.k, 0, 1);
    look(&b, 1200);
    st = stand(&b);
    T_EQ_INT(st.receiving, 1);
    T_EQ_INT(st.problems & ~OA_VOICE_NO_SOUND_IN, 0); /* its microphone is "null": silent */
    T_EQ_STR(st.radio[0].callsign, "EIN123");
    T_ASSERT(st.headset_level > 0.05f);
    T_EQ_STR(st.input, T(voice_device_none));
    T_EQ_STR(st.headset, "out.wav"); /* those that were chosen */
    st = stand(&a);
    T_EQ_INT(st.transmitting, 1);
    T_EQ_STR(st.input, "tone.wav");
    T_ASSERT(st.mic_level > 0.2f);
    oa_ptt(a.k, 0, 0);
    look(&b, 400);
    look(&a, 0);
    T_EQ_INT(stand(&b).receiving, 0);
    T_EQ_INT(b.talks, 1);
    T_EQ_STR(b.talker, "EIN123");
    T_EQ_INT(a.transmits, 2);
    if (getenv("OPENFSD_VOICE_DELAY") != NULL) {
        st = stand(&b);
        printf("  adapter voice: devices: %u frames in, %u lost, %u late, %u ms concealed\n", st.frames_in, st.lost,
               st.late, st.concealed_ms);
    }
    oa_voice_stop(b.k); /* closes the file */
    read_wav(&heard, out_wav);
    T_ASSERT(heard.npcm > 48000);
    T_ASSERT(share(&heard, 0, 1000.0, &rms) > 0.8 && rms > 0.01);
    free(heard.pcm);

    T_CASE("adapter voice: started and stopped, with other devices and modes");
    T_EQ_INT(voice_of(&b, OA_VOICE_DEVICES, "no-such-device", "null", NULL), 0);
    for (i = 0; i < 50 && (stand(&b).problems & OA_VOICE_NO_MIC) == 0; i++)
        look(&b, 20);
    st = stand(&b);
    T_ASSERT((st.problems & OA_VOICE_NO_MIC) != 0 && st.text[0] != '\0');
    look(&b, 20);
    T_ASSERT((b.problems & OA_VOICE_NO_MIC) != 0);
    T_EQ_INT(b.state, OA_VOICE_READY); /* the rest works */
    for (i = 0; i < 5; i++) {
        oa_voice_stop(b.k);
        T_EQ_INT(voice_of(&b, i % 2 == 0 ? OA_VOICE_PCM : OA_VOICE_DEVICES, "null", "null", "null"), 0);
    }
    oa_voice_stop(b.k);
    T_EQ_INT(voice_of(&b, OA_VOICE_OPUS, NULL, NULL, NULL), 0);
    memset(&tk, 0, sizeof tk);
    tk.k = b.k;
    T_EQ_INT(thread_start(&ct, take_frames, &tk), 0);
    b.state = -1;
    T_ASSERT(until(&b, OA_VOICE_READY));
    oa_ptt(a.k, 0, 1);
    look(&b, 600);
    oa_voice_stop(b.k); /* waits for the consumer */
    thread_join(ct);
    T_ASSERT(tk.left == 1 && tk.frames > 15);

    T_CASE("adapter voice: freed while it transmits");
    T_EQ_INT(stand(&a).transmitting, 1);
    oa_free(a.k);
    oa_free(b.k);
    test_mode(0);
    town_close(&p);
    drop_file("tone.wav");
    drop_file("out.wav");
    (void)remove(g_dir);
}

/* A disk that takes five seconds for the session's token. */
typedef struct {
    mutex_t mu;
    int on, inside, saves;
} slow_disk;

static void slow_at(void *ud, const char *key)
{
    slow_disk *d = ud;
    int i, on;
    if (key == NULL || strstr(key, "resume-pilot-") == NULL) /* Windows has a backslash before it */
        return;
    mutex_lock(&d->mu);
    d->saves++;
    d->inside = on = d->on;
    mutex_unlock(&d->mu);
    for (i = 0; i < 500 && on; i++) {
        thread_sleep_ms(10);
        mutex_lock(&d->mu);
        on = d->on;
        mutex_unlock(&d->mu);
    }
    mutex_lock(&d->mu);
    d->inside = 0;
    mutex_unlock(&d->mu);
}

static int slow_get(slow_disk *d, const int *what)
{
    int r;
    mutex_lock(&d->mu);
    r = *what;
    mutex_unlock(&d->mu);
    return r;
}

static int there(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f != NULL)
        fclose(f);
    return f != NULL;
}

static void with_slow_disk(void)
{
    char tone_wav[128], tone_id[128], state[128], token[200], path[200], link[JOINLINK_MAX + 1];
    static place p;
    static user a, b;
    static slow_disk d;
    long long t0, took;
    thread_t ct;
    taker tk;
    int k, before;
    T_CASE("adapter: a disk that takes seconds holds up neither login nor voice");
    if (town_open(&p, link) != 0)
        return;
    test_mode(1);
    memset(&d, 0, sizeof d);
    mutex_init(&d.mu);
    d.on = 1;
    files_set_test(slow_at, &d);
    (void)in_dir(tone_id, "file:", "tone.wav");
    write_tone(in_dir(tone_wav, "", "tone.wav"));
    (void)in_dir(state, "", "state");
    (void)snprintf(token, sizeof token, "%s/resume-pilot-BAW456.state", state);
    arrive(&a, link, "EIN123", 1001, NULL);
    T_EQ_INT(voice_of(&a, OA_VOICE_DEVICES, tone_id, "null", "null"), 0);
    T_ASSERT(until(&a, OA_VOICE_READY));
    t0 = loop_now_us();
    arrive(&b, link, "BAW456", 1002, state);
    T_EQ_INT(voice_of(&b, OA_VOICE_OPUS, NULL, NULL, NULL), 0);
    T_ASSERT(until(&b, OA_VOICE_READY));
    T_ASSERT(loop_now_us() - t0 < 2000 * 1000);
    T_EQ_INT(slow_get(&d, &d.inside), 1); /* it began with the login */
    memset(&tk, 0, sizeof tk);
    tk.k = b.k;
    T_EQ_INT(thread_start(&ct, take_frames, &tk), 0);
    oa_ptt(a.k, 0, 1);
    for (k = 0; k < 400 && !stand(&a).transmitting; k++)
        look(&b, 0);
    T_ASSERT(k < 60); /* 5 ms each: at once, also the first time */
    look(&b, 2000);
    T_EQ_INT(stand(&b).receiving, 1);
    T_EQ_INT(b.talks, 1);
    T_EQ_INT(slow_get(&d, &d.inside), 1); /* all the time */
    oa_ptt(a.k, 0, 0);
    look(&b, 300);
    oa_voice_stop(b.k);
    thread_join(ct);
    T_ASSERT(tk.frames >= 100); /* two seconds, all of it */
    T_ASSERT(tk.gap < 150 * 1000);
    if (getenv("OPENFSD_VOICE_DELAY") != NULL)
        printf("  adapter: while a save hangs: %d frames, %lld ms between two at most\n", tk.frames, tk.gap / 1000);

    T_CASE("adapter: the end does not wait for that disk, and the log-off is not undone");
    T_ASSERT(!there(token));
    oa_free(a.k);
    t0 = loop_now_us();
    oa_free(b.k); /* the last one: waits a second for the disk */
    took = loop_now_us() - t0;
    T_ASSERT(took >= 900 * 1000 && took < 2500 * 1000);
    T_EQ_INT(slow_get(&d, &d.inside), 1);
    mutex_lock(&d.mu);
    d.on = 0;
    mutex_unlock(&d.mu);
    T_ASSERT(files_settle(5000));
    T_ASSERT(!there(token)); /* saved late, and then deleted */
    T_EQ_INT(slow_get(&d, &d.saves), 2);

    T_CASE("adapter: a program that ends has saved or deleted the last one");
    arrive(&b, link, "BAW456", 1002, state);
    for (k = 0; k < 200 && !there(token); k++)
        look(&b, 10);
    T_ASSERT(there(token));
    before = slow_get(&d, &d.saves);
    oa_free(b.k);
    T_ASSERT(!there(token)); /* at once: nothing has to settle */
    T_EQ_INT(slow_get(&d, &d.saves), before + 1);
    files_set_test(NULL, NULL);
    mutex_destroy(&d.mu);
    test_mode(0);
    town_close(&p);
    drop_file("tone.wav");
    (void)snprintf(path, sizeof path, "%s/device.key", state);
    (void)remove(path);
    (void)snprintf(path, sizeof path, "%s/link.conf", state);
    (void)remove(path);
    (void)remove(state);
}

void suite_adapter_voice(void)
{
    tones();
    far_away();
    retune();
    back_again(OA_VOICE_OPUS);
    back_again(OA_VOICE_PCM);
    without_voice();
    mute();
    pressed_offline();
    too_long(OA_VOICE_OPUS);
    too_long(OA_VOICE_PCM);
    elsewhere();
    atis();
    all_at_once();
    late_name();
    bad_calls();
    sites_and_outputs();
    overlap(OA_VOICE_PCM);
    overlap(OA_VOICE_OPUS);
    comes_near();
    short_outage(OA_VOICE_OPUS);
    short_outage(OA_VOICE_PCM);
    observers();
    coupled(OA_VOICE_OPUS);
    coupled(OA_VOICE_PCM);
    copies();
    delays();
    names();
    chosen_devices();
    microphone();
    no_settings();
    slow_settings();
    with_slow_disk();
    with_devices();
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice in the client core (src/client/voice.c), on the simulated network
 * against stand-in servers that say exactly what a test wants and keep all
 * that a client tells them: what is told, in which order and how often, the
 * generation of the radios, that every new connection hears all of it again,
 * servers without voice, and copies while datagrams get lost. With the real
 * server the client core runs in test_v2srv_voice.c and test_adapter_voice.c. */
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "sim.h"
#include "suites.h"

#include "client/client.h"
#include "core/buf.h"
#include "v2/msg.h"
#include "v2/voice.h"

#define SEC 1000000ull
#define MS 1000ull
#define HAS (V2_CAP_RESUME | V2_CAP_SESSION_NAMES | V2_CAP_VOICE)

/* ---- stand-in servers ------------------------------------------------------------------ */

typedef struct {
    uint32_t type;
    uint64_t at;
    int conn;                  /* the how manieth of this server */
    v2_radio_set radios;       /* its sites point into site */
    uint8_t site[V2_MAX_RADIOS][V2_MAX_SITES];
    v2_site_set sites;
    uint8_t loop, nsites;
    uint32_t freq_khz, total, offset;
    size_t n;
} said;

#define MAXSAID 600

typedef struct {
    tp_endpoint *ep;
    sim_node *n;
    noise_keypair key;
    tp_addr addr;
    uint64_t caps;             /* that it announces */
    uint8_t max_radios;        /* of its VOICE_STATE */
    tp_conn *c;
    int conns, logins;
    uint64_t client_caps;
    said *s;                   /* the messages of voice, 0x60 and up */
    size_t ns;
    uint8_t rec[4][20000];     /* recordings, as they come */
    /* audio */
    unsigned long long datagrams, frames, twos, ends;
    uint8_t last_gen;
    uint32_t last_mask;
} standin;

typedef struct {
    sim sm;
    standin sv[2];
    v2c *c;
    sim_node *cn;
    int online, offline, voice_events, talks;
    v2_voice_talk talk;
    unsigned long long heard;
    v2_voice_down down;
    uint8_t frame[2][V2_VOICE_FRAME_MAX];
    /* talking */
    int down_key;
    uint16_t seq;
    uint64_t next;
    unsigned long long sent;
    uint8_t before[40];
    int have_before, copies_on;
} world;

static void say(standin *v, const v2_msg *m)
{
    buf b;
    buf_init(&b, V2_MSG_MAX + 64u);
    T_EQ_INT(v2_msg_encode(&b, m), V2_MSG_OK);
    T_ASSERT(v->c != NULL);
    if (v->c != NULL)
        T_EQ_INT(tp_conn_send_message(v->c, b.p, b.len), 0);
    buf_free(&b);
}

static void say_state(standin *v, uint8_t state, uint8_t max_radios, uint32_t seconds)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_VOICE_STATE);
    m.u.voice_state.state = state;
    m.u.voice_state.max_radios = max_radios;
    m.u.voice_state.max_sites = V2_MAX_SITES;
    m.u.voice_state.seconds = seconds;
    say(v, &m);
}

static void keep(standin *v, const v2_msg *m, uint64_t now)
{
    said *s;
    unsigned i;
    T_ASSERT(v->ns < MAXSAID);
    if (v->ns >= MAXSAID)
        return;
    s = &v->s[v->ns++];
    memset(s, 0, sizeof *s);
    s->type = m->type;
    s->at = now;
    s->conn = v->conns;
    if (m->type == V2_MSG_RADIO_SET) {
        s->radios = m->u.radio_set;
        for (i = 0; i < s->radios.count; i++) {
            slice *l = &s->radios.r[i].sites;
            memcpy(s->site[i], l->p, l->n);
            *l = slice_make((const char *)s->site[i], l->n);
        }
    } else if (m->type == V2_MSG_SITE_SET) {
        s->sites = m->u.site_set;
    } else if (m->type == V2_MSG_LOOP_PUT) {
        const v2_loop_put *l = &m->u.loop_put;
        s->loop = l->loop;
        s->nsites = (uint8_t)l->sites.n;
        s->freq_khz = l->freq_khz;
        s->total = l->total;
        s->offset = l->offset;
        s->n = l->data.n;
        T_ASSERT(l->offset + l->data.n <= sizeof v->rec[0]);
        if (l->offset + l->data.n <= sizeof v->rec[0])
            memcpy(v->rec[l->loop] + l->offset, l->data.p, l->data.n);
    } else if (m->type == V2_MSG_LOOP_DROP) {
        s->loop = m->u.loop_drop.loop;
    }
}

static void sv_message(standin *v, const tp_event *ev)
{
    v2_msg m;
    T_EQ_INT(v2_msg_decode(slice_make((const char *)ev->data, ev->len), &m), V2_MSG_OK);
    if (m.type == V2_MSG_CLIENT_INFO) {
        v->client_caps = m.u.client_info.caps;
        (void)tp_conn_set_caps(v->c, v->caps, v->client_caps);
    } else if (m.type == V2_MSG_LOGIN) {
        v->logins++;
        v2_msg_init(&m, V2_MSG_LOGIN_RESULT);
        m.u.login_result.result = V2_EC_OK;
        m.u.login_result.session = 77;
        m.u.login_result.cid = 1001;
        m.u.login_result.rating = 1;
        say(v, &m);
        v2_msg_init(&m, V2_MSG_RESUME_TOKEN);
        m.u.resume_token.token = slice_cstr("a token of the stand-in");
        m.u.resume_token.lifetime_s = 600;
        say(v, &m);
        if (v->caps & v->client_caps & V2_CAP_VOICE)
            say_state(v, V2_VOICE_READY, v->max_radios, 60);
    } else if (m.type >= 0x60u && m.type < 0x70u) {
        keep(v, &m, tp_endpoint_now(v->ep));
    }
}

static void sv_event(void *ud, const tp_event *ev)
{
    standin *v = ud;
    v2_msg m;
    switch (ev->type) {
    case TP_EV_ESTABLISHED:
        v->c = ev->conn;
        v->conns++;
        v2_msg_init(&m, V2_MSG_SERVER_INFO);
        m.u.server_info.version = V2_APP_VERSION;
        m.u.server_info.caps = v->caps;
        m.u.server_info.software = slice_cstr("stand-in");
        m.u.server_info.network = slice_cstr("Test");
        say(v, &m);
        break;
    case TP_EV_MESSAGE:
        sv_message(v, ev);
        break;
    case TP_EV_CLOSED:
        if (ev->conn == v->c)
            v->c = NULL;
        break;
    default: break;
    }
}

static void sv_voice(void *ud, const tp_voice_rx *r)
{
    standin *v = ud;
    v2_voice_up u;
    T_EQ_INT(v2_voice_up_decode(r->data, r->len, &u), 0);
    v->datagrams++;
    v->frames += u.audio.n;
    v->twos += u.audio.n == 2;
    v->ends += u.audio.n == 0;
    v->last_gen = u.gen;
    v->last_mask = u.radios;
}

static uint64_t sv_pump(sim *s, sim_node *n, uint64_t now)
{
    (void)s;
    (void)n;
    (void)now;
    return UINT64_MAX;
}

static void standin_start(world *w, int i, uint64_t caps, uint8_t max_radios)
{
    standin *v = &w->sv[i];
    uint8_t priv[32];
    tp_config tc;
    sim_random_cb(&w->sm, priv, sizeof priv);
    noise_keypair_from_private(&v->key, priv);
    v->addr = sim_addr4(10, 0, 0, (uint8_t)(1 + i), 6810);
    v->caps = caps;
    v->max_radios = max_radios;
    v->s = calloc(MAXSAID, sizeof *v->s);
    T_ASSERT(v->s != NULL);
    tp_config_default(&tc);
    tc.static_key = v->key;
    tc.accept_incoming = 1;
    tc.random = sim_random_cb;
    tc.random_ud = &w->sm;
    tc.on_event = sv_event;
    tc.on_voice = sv_voice;
    tc.ud = v;
    v->ep = tp_endpoint_new(&tc, w->sm.now);
    T_ASSERT(v->ep != NULL);
    v->n = sim_add(&w->sm, v->ep, &v->addr, 0);
    v->n->pump = sv_pump;
    v->n->ud = v;
}

/* ---- the client ------------------------------------------------------------------------- */

static void on_voice(void *ud, v2c *c, const v2_voice_down *d, uint64_t now)
{
    world *w = ud;
    unsigned i;
    (void)c;
    (void)now;
    w->heard++;
    w->down = *d;
    for (i = 0; i < d->audio.n; i++) {
        memcpy(w->frame[i], d->audio.frame[i].p, d->audio.frame[i].n);
        w->down.audio.frame[i] = slice_make((const char *)w->frame[i], d->audio.frame[i].n);
    }
}

static void voice_out(void *ud, const tp_addr *to, const uint8_t *p, size_t n)
{
    world *w = ud;
    sim_transmit(&w->sm, w->cn, to, p, n);
}

static void on_event(void *ud, v2c *c, const v2c_event *ev)
{
    world *w = ud;
    (void)c;
    if (ev->type == V2C_EV_ONLINE)
        w->online++;
    else if (ev->type == V2C_EV_OFFLINE || ev->type == V2C_EV_FAILOVER)
        w->offline++;
    else if (ev->type == V2C_EV_VOICE)
        w->voice_events++;
    else if (ev->type == V2C_EV_TALK) {
        w->talks++;
        w->talk = ev->msg->u.voice_talk;
    }
}

/* As an owner sends: a frame every 20 ms, with the one before when it is told to. */
static void speak(world *w, uint64_t now)
{
    uint8_t f[40];
    v2_voice_audio a;
    v2c_voice_info in;
    size_t i;
    v2c_voice_get(w->c, &in);
    f[0] = 0x78;
    for (i = 1; i < sizeof f; i++)
        f[i] = (uint8_t)(w->seq + i);
    memset(&a, 0, sizeof a);
    a.seq = w->seq;
    a.n = 1;
    a.frame[0] = slice_make((const char *)f, sizeof f);
    if (in.copies && w->have_before) {
        a.seq = (uint16_t)(w->seq - 1u);
        a.n = 2;
        a.frame[1] = a.frame[0];
        a.frame[0] = slice_make((const char *)w->before, sizeof w->before);
    }
    w->copies_on += in.copies;
    w->sent += (unsigned)v2c_voice_send(w->c, 1u, in.gen, &a, now);
    memcpy(w->before, f, sizeof f);
    w->have_before = 1;
    w->seq++;
}

static uint64_t c_pump(sim *s, sim_node *n, uint64_t now)
{
    world *w = n->ud;
    uint64_t next = v2c_poll(w->c, now);
    (void)s;
    if (!w->down_key)
        return next;
    if (now >= w->next) {
        speak(w, now);
        w->next = now + 20 * MS;
        (void)v2c_poll(w->c, now);
    }
    return w->next < next ? w->next : next;
}

static void world_new(world *w, uint64_t seed)
{
    memset(w, 0, sizeof *w);
    sim_init(&w->sm, seed);
    w->sm.now = 1000 * SEC;
}

/* Knows the first n servers. */
static void client_new(world *w, uint8_t role, int with_voice, size_t n)
{
    v2c_config cc;
    tp_addr a = sim_addr4(10, 0, 1, 1, 40000);
    size_t i;
    v2c_config_defaults(&cc);
    for (i = 0; i < n; i++) {
        cc.servers[i].addr = w->sv[i].addr;
        memcpy(cc.servers[i].pub, w->sv[i].key.pub, 32);
    }
    cc.nservers = n;
    cc.cid = 1001;
    cc.secret = "pw";
    cc.label = role == V2_ROLE_ATC ? "EIDW_TWR" : "EIN123";
    cc.real_name = "Test User";
    cc.role = role;
    cc.rating = role == V2_ROLE_ATC ? 5 : 1;
    cc.random = sim_random_cb;
    cc.random_ud = &w->sm;
    cc.on_event = on_event;
    cc.on_voice = with_voice ? on_voice : NULL;
    cc.voice_out = with_voice ? voice_out : NULL;
    cc.ud = w;
    w->c = v2c_new(&cc, w->sm.now);
    T_ASSERT(w->c != NULL);
    w->cn = sim_add(&w->sm, v2c_endpoint(w->c), &a, 0);
    w->cn->pump = c_pump;
    w->cn->ud = w;
    w->cn->out.delay_us = 5 * MS;
    for (i = 0; i < 2; i++)
        if (w->sv[i].n != NULL)
            w->sv[i].n->out.delay_us = 5 * MS;
}

static void run(world *w, uint64_t us) { (void)sim_run(&w->sm, w->sm.now + us, NULL, NULL); }

static void go(world *w)
{
    T_EQ_INT(v2c_start(w->c, w->sm.now), 0);
    run(w, SEC);
    T_EQ_INT(v2c_online(w->c), 1);
}

static void world_free(world *w)
{
    size_t i;
    w->cn->ep = NULL;
    v2c_free(w->c);
    for (i = 0; i < 2; i++) {
        if (w->sv[i].ep == NULL)
            continue;
        w->sv[i].n->ep = NULL;
        tp_endpoint_free(w->sv[i].ep);
        free(w->sv[i].s);
    }
    sim_free(&w->sm);
}

static v2c_radio radio(uint8_t index, uint32_t khz, uint8_t flags)
{
    v2c_radio r;
    memset(&r, 0, sizeof r);
    r.index = index;
    r.freq_khz = khz;
    r.flags = flags;
    return r;
}

static size_t count(const standin *v, uint32_t type)
{
    size_t i, n = 0;
    for (i = 0; i < v->ns; i++)
        n += v->s[i].type == type;
    return n;
}

static const said *newest(const standin *v, uint32_t type)
{
    static const said none;
    size_t i;
    for (i = v->ns; i > 0; i--)
        if (v->s[i - 1u].type == type)
            return &v->s[i - 1u];
    T_ASSERT(v->ns > MAXSAID); /* it was never told */
    return &none;
}

static v2c_voice_info info(const world *w)
{
    v2c_voice_info in;
    v2c_voice_get(w->c, &in);
    return in;
}

static v2_site site(uint8_t id, double lat, double lon)
{
    v2_site s;
    memset(&s, 0, sizeof s);
    s.id = id;
    s.lat_e7 = (int32_t)(lat * 1e7);
    s.lon_e7 = (int32_t)(lon * 1e7);
    s.height_ft = 100;
    return s;
}

/* A recording of so many frames. */
static void recording(buf *b, unsigned frames, uint8_t what)
{
    uint8_t f[100];
    unsigned i;
    buf_init(b, V2_LOOP_MAX);
    for (i = 0; i < frames; i++) {
        memset(f, (int)(what + i), sizeof f);
        f[0] = 0x78;
        T_EQ_INT(v2_voice_rec_put(b, slice_make((const char *)f, sizeof f)), 0);
    }
}

/* ---- cases -------------------------------------------------------------------------------- */

/* All of it is wanted before there is a connection: sites first, then the
 * radios on them, then recordings, whose parts make up the whole. */
static void order(void)
{
    static world w;
    standin *v = &w.sv[0];
    v2c_radio r[2];
    v2_site s[2];
    uint8_t on = 7;
    buf rec;
    size_t i, at = 0;
    T_CASE("client voice: order");
    world_new(&w, 1);
    standin_start(&w, 0, HAS, 32);
    client_new(&w, V2_ROLE_ATC, 1, 1);
    T_EQ_INT(info(&w).offered, -1);
    T_EQ_INT(info(&w).state, -1);
    r[0] = radio(0, 118600, V2_RADIO_RX | V2_RADIO_TX);
    r[0].nsites = 2;
    r[0].site[0] = 7;
    r[0].site[1] = 9;
    r[1] = radio(4, 121500, V2_RADIO_RX);
    s[0] = site(7, 53.42, -6.27);
    s[1] = site(9, 52.70, -8.92);
    recording(&rec, 100, 1); /* 10,100 bytes: three parts */
    T_EQ_INT(v2c_voice_loop(w.c, 1, 124530, &on, 1, slice_make((const char *)rec.p, rec.len), w.sm.now), 0);
    T_EQ_INT(v2c_voice_radios(w.c, r, 2, w.sm.now), 0);
    T_EQ_INT(v2c_voice_sites(w.c, s, 2, w.sm.now), 0);
    T_EQ_INT(v2c_voice_on(w.c), 0);
    go(&w);
    T_EQ_INT(v2c_voice_on(w.c), 1);
    T_EQ_INT(info(&w).offered, 1);
    T_EQ_INT(info(&w).state, V2_VOICE_READY);
    T_EQ_INT(info(&w).seconds, 60);
    T_ASSERT(info(&w).rtt_us >= 10 * MS && info(&w).rtt_us < 40 * MS);
    T_EQ_INT(w.voice_events, 1);
    T_ASSERT((v->client_caps & V2_CAP_VOICE) != 0 && (v->client_caps & V2_CAP_SESSION_NAMES) != 0);
    T_EQ_INT(v->ns, 5);
    T_EQ_INT(v->s[0].type, V2_MSG_SITE_SET);
    T_EQ_INT(v->s[0].sites.count, 2);
    T_EQ_INT(v->s[0].sites.s[1].id, 9);
    T_EQ_INT(v->s[0].sites.s[0].lat_e7, 534200000);
    T_EQ_INT(v->s[1].type, V2_MSG_RADIO_SET);
    T_EQ_INT(v->s[1].radios.count, 2);
    T_EQ_INT(v->s[1].radios.gen, info(&w).gen);
    T_EQ_MEM(v->s[1].radios.r[0].sites.p, v->s[1].radios.r[0].sites.n, "\x07\x09");
    T_EQ_INT(v->s[1].radios.r[1].index, 4);
    T_EQ_INT(v->s[1].radios.r[1].freq_khz, 121500);
    for (i = 2; i < v->ns; i++) {
        T_EQ_INT(v->s[i].type, V2_MSG_LOOP_PUT);
        T_EQ_INT(v->s[i].loop, 1);
        T_EQ_INT(v->s[i].freq_khz, 124530);
        T_EQ_INT(v->s[i].nsites, 1);
        T_EQ_INT(v->s[i].total, rec.len);
        T_EQ_INT(v->s[i].offset, at);
        at += v->s[i].n;
    }
    T_EQ_INT(at, rec.len);
    T_ASSERT(memcmp(v->rec[1], rec.p, rec.len) == 0);
    buf_free(&rec);
    world_free(&w);
}

/* A pilot's radios are where the aircraft is, whatever the owner says. */
static void pilot(void)
{
    static world w;
    v2c_radio r = radio(0, 118600, V2_RADIO_RX | V2_RADIO_TX);
    v2_site s = site(7, 53.42, -6.27);
    T_CASE("client voice: pilot");
    world_new(&w, 2);
    standin_start(&w, 0, HAS, 32);
    client_new(&w, V2_ROLE_PILOT, 1, 1);
    r.nsites = 1;
    r.site[0] = 7;
    T_EQ_INT(v2c_voice_sites(w.c, &s, 1, w.sm.now), 0);
    T_EQ_INT(v2c_voice_radios(w.c, &r, 1, w.sm.now), 0);
    go(&w);
    T_EQ_INT(w.sv[0].ns, 1);
    T_EQ_INT(newest(&w.sv[0], V2_MSG_RADIO_SET)->radios.r[0].sites.n, 0);
    world_free(&w);
}

/* What is not valid changes nothing and is not said. */
static void refused(void)
{
    static world w;
    v2c_radio r[33];
    v2_site s[2];
    size_t i;
    buf rec;
    T_CASE("client voice: refused");
    world_new(&w, 3);
    standin_start(&w, 0, HAS, 32);
    client_new(&w, V2_ROLE_ATC, 1, 1);
    go(&w);
    for (i = 0; i < 33; i++)
        r[i] = radio((uint8_t)i, 118000u + 25u * (uint32_t)i, V2_RADIO_RX);
    T_EQ_INT(v2c_voice_radios(w.c, r, 33, w.sm.now), -1);
    r[1].index = 0; /* twice */
    T_EQ_INT(v2c_voice_radios(w.c, r, 2, w.sm.now), -1);
    r[1] = radio(1, 0, V2_RADIO_RX); /* no frequency */
    T_EQ_INT(v2c_voice_radios(w.c, r, 2, w.sm.now), -1);
    r[1] = radio(1, 118025, V2_RADIO_RX);
    r[1].nsites = V2_MAX_SITES + 1u;
    T_EQ_INT(v2c_voice_radios(w.c, r, 2, w.sm.now), -1);
    s[0] = s[1] = site(3, 53.42, -6.27); /* the same id twice */
    T_EQ_INT(v2c_voice_sites(w.c, s, 2, w.sm.now), -1);
    recording(&rec, 2, 1);
    T_EQ_INT(v2c_voice_loop(w.c, V2_MAX_LOOPS, 124530, NULL, 0, slice_make((const char *)rec.p, rec.len), w.sm.now),
             -1);
    buf_free(&rec);
    run(&w, SEC);
    T_EQ_INT(w.sv[0].ns, 0);
    T_EQ_INT(info(&w).gen, 0);
    world_free(&w);
}

/* The generation changes with the radios one can speak on, and only then. */
static void generation(void)
{
    static world w;
    standin *v = &w.sv[0];
    v2c_radio r[2];
    uint8_t g;
    T_CASE("client voice: generation");
    world_new(&w, 4);
    standin_start(&w, 0, HAS, 32);
    client_new(&w, V2_ROLE_ATC, 1, 1);
    go(&w);
    r[0] = radio(0, 118600, V2_RADIO_RX | V2_RADIO_TX);
    r[1] = radio(1, 121500, V2_RADIO_RX);
    T_EQ_INT(v2c_voice_radios(w.c, r, 2, w.sm.now), 0);
    g = info(&w).gen;
    T_EQ_INT(g, 1);
    run(&w, SEC);
    T_EQ_INT(v->ns, 1);
    T_EQ_INT(v2c_voice_radios(w.c, r, 2, w.sm.now), 0); /* the same */
    run(&w, SEC);
    T_EQ_INT(v->ns, 1);
    r[1].freq_khz = 119100; /* one that is only listened to */
    T_EQ_INT(v2c_voice_radios(w.c, r, 2, w.sm.now), 0);
    run(&w, SEC);
    T_EQ_INT(v->ns, 2);
    T_EQ_INT(v->s[1].radios.gen, g);
    r[0].freq_khz = 118700;
    T_EQ_INT(v2c_voice_radios(w.c, r, 2, w.sm.now), 0);
    run(&w, SEC);
    T_EQ_INT(v->s[2].radios.gen, g + 1);
    r[0].flags = V2_RADIO_RX; /* no longer spoken on */
    T_EQ_INT(v2c_voice_radios(w.c, r, 2, w.sm.now), 0);
    run(&w, SEC);
    T_EQ_INT(v->s[3].radios.gen, g + 2);
    T_EQ_INT(v2c_voice_radios(w.c, NULL, 0, w.sm.now), 0);
    run(&w, SEC);
    T_EQ_INT(v->ns, 5);
    T_EQ_INT(v->s[4].radios.count, 0);
    T_EQ_INT(v->s[4].radios.gen, g + 2);
    world_free(&w);
}

/* A knob is turned fast for ten seconds: the server's limit of messages is
 * never near, and what it hears last is where the knob stopped. */
static void turning(void)
{
    static world w;
    standin *v = &w.sv[0];
    v2c_radio r = radio(0, 118000, V2_RADIO_RX | V2_RADIO_TX);
    size_t i, k, most = 0;
    T_CASE("client voice: turning");
    world_new(&w, 5);
    standin_start(&w, 0, HAS, 32);
    client_new(&w, V2_ROLE_PILOT, 1, 1);
    go(&w);
    for (i = 0; i < 500; i++) {
        r.freq_khz = 118000u + 25u * (uint32_t)(1u + i % 300u);
        T_EQ_INT(v2c_voice_radios(w.c, &r, 1, w.sm.now), 0);
        run(&w, 20 * MS);
    }
    run(&w, SEC);
    T_ASSERT(v->ns > 100 && v->ns <= 24 + 111);
    for (i = 0; i < v->ns; i++) {
        for (k = i; k < v->ns && v->s[k].at < v->s[i].at + SEC; k++) {
        }
        most = k - i > most ? k - i : most;
    }
    T_ASSERT(most <= 36);
    T_EQ_INT(newest(v, V2_MSG_RADIO_SET)->radios.r[0].freq_khz, r.freq_khz);
    T_EQ_INT(newest(v, V2_MSG_RADIO_SET)->radios.gen, info(&w).gen);
    world_free(&w);
}

/* A new connection hears all of it again, as it is now; the generation goes on. */
static void again(void)
{
    static world w;
    standin *v = &w.sv[0];
    v2c_radio r = radio(0, 118600, V2_RADIO_RX | V2_RADIO_TX);
    v2_site s = site(7, 53.42, -6.27);
    buf rec;
    uint8_t g;
    T_CASE("client voice: again");
    world_new(&w, 6);
    standin_start(&w, 0, HAS, 32);
    client_new(&w, V2_ROLE_ATC, 1, 1);
    recording(&rec, 30, 1);
    r.nsites = 1;
    r.site[0] = 7;
    T_EQ_INT(v2c_voice_sites(w.c, &s, 1, w.sm.now), 0);
    T_EQ_INT(v2c_voice_radios(w.c, &r, 1, w.sm.now), 0);
    T_EQ_INT(v2c_voice_loop(w.c, 0, 124530, &s.id, 1, slice_make((const char *)rec.p, rec.len), w.sm.now), 0);
    go(&w);
    T_EQ_INT(v->ns, 3);
    g = info(&w).gen;
    tp_conn_close(v->c, TP_CLOSE_BUSY, "again, please");
    run(&w, 100 * MS);
    T_EQ_INT(v2c_online(w.c), 0);
    T_EQ_INT(info(&w).state, -1);
    T_EQ_INT(info(&w).offered, 1); /* the network's, as far as is known */
    r.freq_khz = 118700; /* while it is away */
    T_EQ_INT(v2c_voice_radios(w.c, &r, 1, w.sm.now), 0);
    run(&w, 5 * SEC);
    T_EQ_INT(v2c_online(w.c), 1);
    T_EQ_INT(v->conns, 2);
    T_EQ_INT(v->ns, 6);
    T_EQ_INT(v->s[3].type, V2_MSG_SITE_SET);
    T_EQ_INT(v->s[4].type, V2_MSG_RADIO_SET);
    T_EQ_INT(v->s[4].conn, 2);
    T_EQ_INT(v->s[4].radios.r[0].freq_khz, 118700);
    T_EQ_INT(v->s[4].radios.gen, g + 1);
    T_EQ_INT(v->s[5].type, V2_MSG_LOOP_PUT);
    T_EQ_INT(v->s[5].offset, 0);
    T_EQ_INT(v->s[5].n, rec.len);
    T_EQ_INT(info(&w).state, V2_VOICE_READY);
    buf_free(&rec);
    world_free(&w);
}

/* The session goes over to a server without voice (an older release), which
 * hears nothing of it, and the audio stops; and the other way around. */
static void failover(int first_has)
{
    static world w;
    v2c_radio r = radio(0, 118600, V2_RADIO_RX | V2_RADIO_TX);
    standin *has = &w.sv[first_has ? 0 : 1], *lacks = &w.sv[first_has ? 1 : 0];
    unsigned long long sent;
    T_CASE("client voice: failover");
    world_new(&w, 7);
    standin_start(&w, 0, first_has ? HAS : HAS & ~(uint64_t)V2_CAP_VOICE, 32);
    standin_start(&w, 1, first_has ? HAS & ~(uint64_t)V2_CAP_VOICE : HAS, 32);
    client_new(&w, V2_ROLE_PILOT, 1, 2);
    T_EQ_INT(v2c_voice_radios(w.c, &r, 1, w.sm.now), 0);
    go(&w);
    w.next = w.sm.now;
    w.down_key = 1;
    run(&w, SEC);
    T_EQ_INT(v2c_voice_on(w.c), first_has);
    T_EQ_INT(info(&w).offered, first_has);
    sent = w.sent;
    T_ASSERT(first_has ? sent > 45 : sent == 0);
    w.sv[0].n->in_down = 1; /* gone */
    w.sv[0].n->out.down = 1;
    run(&w, 12 * SEC);
    T_EQ_INT(v2c_online(w.c), 1);
    T_EQ_INT(w.sv[1].logins, 1);
    T_EQ_INT(v2c_voice_on(w.c), !first_has);
    T_EQ_INT(info(&w).offered, !first_has);
    T_EQ_INT(lacks->ns, 0);
    T_EQ_INT(lacks->datagrams, 0);
    T_EQ_INT(count(has, V2_MSG_RADIO_SET), 1);
    T_ASSERT(has->datagrams > 40);
    T_EQ_INT(has->last_gen, info(&w).gen);
    T_EQ_INT(has->last_mask, 1);
    world_free(&w);
}

/* A client whose owner wants no voice says so, and nothing comes of a server
 * that has it. */
static void not_wanted(void)
{
    static world w;
    v2c_radio r = radio(0, 118600, V2_RADIO_RX);
    T_CASE("client voice: not wanted");
    world_new(&w, 8);
    standin_start(&w, 0, HAS, 32);
    client_new(&w, V2_ROLE_PILOT, 0, 1);
    T_EQ_INT(v2c_voice_radios(w.c, &r, 1, w.sm.now), -1);
    go(&w);
    T_EQ_INT(v2c_voice_on(w.c), 0);
    T_ASSERT((w.sv[0].client_caps & V2_CAP_VOICE) == 0);
    T_EQ_INT(info(&w).offered, 1);
    T_EQ_INT(info(&w).state, -1);
    T_EQ_INT(w.sv[0].ns, 0);
    world_free(&w);
}

/* A server that takes fewer radios gets the first ones, and the others as
 * soon as it takes them. */
static void fewer(void)
{
    static world w;
    standin *v = &w.sv[0];
    v2c_radio r[8];
    size_t i;
    T_CASE("client voice: fewer radios");
    world_new(&w, 9);
    standin_start(&w, 0, HAS, 4);
    client_new(&w, V2_ROLE_ATC, 1, 1);
    for (i = 0; i < 8; i++)
        r[i] = radio((uint8_t)i, 118000u + 100u * (uint32_t)i, V2_RADIO_RX);
    T_EQ_INT(v2c_voice_radios(w.c, r, 8, w.sm.now), 0);
    go(&w);
    T_EQ_INT(newest(v, V2_MSG_RADIO_SET)->radios.count, 4);
    T_EQ_INT(newest(v, V2_MSG_RADIO_SET)->radios.r[3].freq_khz, 118300);
    say_state(v, V2_VOICE_READY, 32, 60);
    run(&w, SEC);
    T_EQ_INT(newest(v, V2_MSG_RADIO_SET)->radios.count, 8);
    i = v->ns;
    say_state(v, V2_VOICE_MUTED, 32, 300); /* says nothing new of the radios */
    run(&w, SEC);
    T_EQ_INT(v->ns, i);
    T_EQ_INT(info(&w).state, V2_VOICE_MUTED);
    T_EQ_INT(info(&w).seconds, 300);
    T_EQ_INT(w.voice_events, 3);
    world_free(&w);
}

/* A recording is replaced while it is on its way, and withdrawn. */
static void recordings(void)
{
    static world w;
    standin *v = &w.sv[0];
    buf one, two;
    const said *l;
    size_t i;
    T_CASE("client voice: recordings");
    world_new(&w, 10);
    standin_start(&w, 0, HAS, 32);
    client_new(&w, V2_ROLE_ATC, 1, 1);
    go(&w);
    T_EQ_INT(v2c_voice_loop(w.c, 2, 124530, NULL, 0, slice_cstr(""), w.sm.now), 0); /* none there */
    run(&w, SEC);
    T_EQ_INT(v->ns, 0);
    recording(&one, 190, 1);
    recording(&two, 60, 100);
    T_EQ_INT(v2c_voice_loop(w.c, 0, 124530, NULL, 0, slice_make((const char *)one.p, one.len), w.sm.now), 0);
    T_EQ_INT(v2c_voice_loop(w.c, 0, 124530, NULL, 0, slice_make((const char *)two.p, two.len), w.sm.now), 0);
    run(&w, 2 * SEC);
    l = newest(v, V2_MSG_LOOP_PUT);
    T_EQ_INT(l->total, two.len);
    T_EQ_INT(l->offset + l->n, two.len);
    T_ASSERT(memcmp(v->rec[0], two.p, two.len) == 0);
    for (i = v->ns; i > 0 && v->s[i - 1u].offset != 0; i--) {
    }
    T_ASSERT(i > 0 && v->s[i - 1u].total == two.len); /* the new one from its beginning */
    T_EQ_INT(v2c_voice_loop(w.c, 0, 0, NULL, 0, slice_cstr(""), w.sm.now), 0);
    run(&w, SEC);
    T_EQ_INT(count(v, V2_MSG_LOOP_DROP), 1);
    T_EQ_INT(v->s[v->ns - 1u].type, V2_MSG_LOOP_DROP);
    T_EQ_INT(v->s[v->ns - 1u].loop, 0);
    tp_conn_close(v->c, TP_CLOSE_BUSY, "again");
    i = v->ns;
    run(&w, 5 * SEC);
    T_EQ_INT(v2c_online(w.c), 1);
    T_EQ_INT(v->ns, i); /* a new connection has none to withdraw */
    buf_free(&one);
    buf_free(&two);
    world_free(&w);
}

/* A recording is withdrawn when nothing may be said just then: at once after
 * a new one (1), or twice (2). The server must hear of it all the same, or it
 * would go on playing it. */
static void withdrawn(int how)
{
    static world w;
    standin *v = &w.sv[0];
    buf one, two;
    unsigned i;
    size_t puts;
    T_CASE("client voice: a recording is withdrawn while little may be said");
    world_new(&w, 10);
    standin_start(&w, 0, HAS, 32);
    client_new(&w, V2_ROLE_ATC, 1, 1);
    go(&w);
    recording(&one, 190, 1);
    recording(&two, 60, 100);
    T_EQ_INT(v2c_voice_loop(w.c, 0, 124530, NULL, 0, slice_make((const char *)one.p, one.len), w.sm.now), 0);
    run(&w, 20 * SEC);
    T_ASSERT(memcmp(v->rec[0], one.p, one.len) == 0);
    puts = count(v, V2_MSG_LOOP_PUT);
    for (i = 0; i < 30; i++) { /* somebody turns the knob */
        v2c_radio r = radio(0, 118000u + 25u * i, V2_RADIO_RX);
        T_EQ_INT(v2c_voice_radios(w.c, &r, 1, w.sm.now), 0);
    }
    if (how == 1)
        T_EQ_INT(v2c_voice_loop(w.c, 0, 124530, NULL, 0, slice_make((const char *)two.p, two.len), w.sm.now), 0);
    T_EQ_INT(v2c_voice_loop(w.c, 0, 0, NULL, 0, slice_cstr(""), w.sm.now), 0);
    if (how == 2) {
        run(&w, 50000);
        T_EQ_INT(v2c_voice_loop(w.c, 0, 0, NULL, 0, slice_cstr(""), w.sm.now), 0);
    }
    run(&w, 30 * SEC);
    T_EQ_INT(count(v, V2_MSG_LOOP_DROP), 1);
    T_EQ_INT(count(v, V2_MSG_LOOP_PUT), puts);
    /* it is gone there, and that is known: nothing more to withdraw */
    T_EQ_INT(v2c_voice_loop(w.c, 0, 0, NULL, 0, slice_cstr(""), w.sm.now), 0);
    run(&w, SEC);
    T_EQ_INT(count(v, V2_MSG_LOOP_DROP), 1);
    buf_free(&one);
    buf_free(&two);
    world_free(&w);
}

/* Copies go with the frames while datagrams get lost, and not otherwise. */
static void copies(void)
{
    static world w;
    standin *v = &w.sv[0];
    v2c_radio r = radio(0, 118600, V2_RADIO_RX | V2_RADIO_TX);
    unsigned long long twos;
    T_CASE("client voice: copies");
    world_new(&w, 11);
    standin_start(&w, 0, HAS, 32);
    client_new(&w, V2_ROLE_PILOT, 1, 1);
    T_EQ_INT(v2c_voice_radios(w.c, &r, 1, w.sm.now), 0);
    go(&w);
    w.next = w.sm.now;
    w.down_key = 1;
    run(&w, 20 * SEC);
    T_EQ_INT(v->twos, 0);
    T_EQ_INT(info(&w).copies, 0);
    T_EQ_INT(info(&w).loss, 0);
    T_ASSERT(v->datagrams <= w.sent && v->datagrams + 1u >= w.sent); /* one is on its way */
    w.cn->out.loss = 0.05;
    run(&w, 8 * SEC); /* of 200 seeds half take 2.5 s, the slowest 6 */
    T_EQ_INT(info(&w).copies, 1);
    run(&w, 15 * SEC);
    T_EQ_INT(info(&w).copies, 1);
    T_ASSERT(info(&w).loss >= 15 && info(&w).loss <= 100);
    T_ASSERT(v->twos > 800); /* of 400 seeds one in eleven has fewer than 900, the fewest are 816 */
    w.cn->out.loss = 0;
    run(&w, 12 * SEC); /* the slowest: 10.5 s */
    T_EQ_INT(info(&w).copies, 0);
    twos = v->twos;
    run(&w, 5 * SEC);
    T_EQ_INT(v->twos, twos);
    /* silent for a minute: nothing is learnt, nothing is asked for */
    w.down_key = 0;
    w.cn->out.loss = 0.2;
    run(&w, 60 * SEC);
    T_EQ_INT(info(&w).copies, 0);
    world_free(&w);
}

/* Audio and names of talkers from the server; what is not a body is dropped. */
static void heard(void)
{
    static world w;
    standin *v = &w.sv[0];
    uint8_t body[V2_VOICE_DOWN_MAX], pk[V2_MAX_PACKET], f[50];
    v2_voice_heard on = {3, 200};
    v2_voice_audio a;
    v2_msg m;
    tp_addr to;
    size_t n, k;
    T_CASE("client voice: heard");
    world_new(&w, 12);
    standin_start(&w, 0, HAS, 32);
    client_new(&w, V2_ROLE_PILOT, 1, 1);
    go(&w);
    v2_msg_init(&m, V2_MSG_VOICE_TALK);
    m.u.voice_talk.tx = 9;
    m.u.voice_talk.session = 4242; /* nobody this client sees */
    m.u.voice_talk.freq_khz = 118600;
    m.u.voice_talk.on = 1;
    say(v, &m);
    memset(f, 0x33, sizeof f);
    f[0] = 0x78;
    memset(&a, 0, sizeof a);
    a.seq = 65535;
    a.n = 1;
    a.frame[0] = slice_make((const char *)f, sizeof f);
    n = v2_voice_put_head(body, sizeof body, 9, 1, 1, &on, 1);
    n += v2_voice_put_tail(body + n, sizeof body - n, &a);
    k = tp_conn_voice(v->c, w.sm.now, V2_DGRAM_VOICE, body, n, pk, sizeof pk, &to);
    T_ASSERT(k > 0);
    sim_transmit(&w.sm, v->n, &to, pk, k);
    run(&w, SEC);
    T_EQ_INT(w.talks, 1);
    T_ASSERT(w.talk.session == 4242 && w.talk.tx == 9 && w.talk.on == 1);
    T_EQ_INT(w.heard, 1);
    T_EQ_INT(w.down.tx, 9);
    T_EQ_INT(w.down.coupled, 1);
    T_EQ_INT(w.down.nheard, 1);
    T_EQ_INT(w.down.heard[0].radio, 3);
    T_EQ_INT(w.down.heard[0].quality, 200);
    T_EQ_INT(w.down.audio.seq, 65535);
    T_ASSERT(w.down.audio.frame[0].n == sizeof f && memcmp(w.frame[0], f, sizeof f) == 0);
    body[0] = 0xff;
    k = tp_conn_voice(v->c, w.sm.now, V2_DGRAM_VOICE, body, n, pk, sizeof pk, &to);
    T_ASSERT(k > 0);
    sim_transmit(&w.sm, v->n, &to, pk, k);
    run(&w, SEC);
    T_EQ_INT(w.heard, 1);
    T_EQ_INT(v2c_online(w.c), 1);
    world_free(&w);
}

void suite_client_voice(void)
{
    order();
    pilot();
    refused();
    generation();
    turning();
    again();
    failover(1);
    failover(0);
    not_wanted();
    fewer();
    recordings();
    withdrawn(1);
    withdrawn(2);
    copies();
    heard();
}

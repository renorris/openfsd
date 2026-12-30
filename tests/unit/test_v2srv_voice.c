/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice in the v2 server (src/v2srv/voice.c), with v2 client cores on the
 * simulated network (sim.h) and the real router, terrain and transport:
 * who hears whom, rights, limits, mutes, recordings, copies under loss, the
 * seam for other edges, and that the fork-join pool changes nothing. Every
 * frame has bytes of its own that follow from the talker and its number, so
 * every test also checks that what is heard is what was said. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "harness.h"
#include "sim.h"
#include "suites.h"

#include "client/client.h"
#include "client/internal.h"
#include "core/buf.h"
#include "crypto/crypto.h"
#include "net/clock.h"
#include "net/fjpool.h"
#include "net/fs.h"
#include "radio/terrain.h"
#include "store/store.h"
#include "v2/opus.h"
#include "v2/voice.h"
#include "v2srv/internal.h"
#include "v2srv/terrain_note.h"
#include "v2srv/v2srv.h"

#define SEC 1000000ull
#define MS 1000ull
#define MAXV 48
#define NM 1852.0

/* ---- harness --------------------------------------------------------------------------- */

typedef struct {
    uint16_t tx, seq;
    uint8_t len, radio, quality, nheard, coupled;
    uint64_t at;
    uint8_t b[V2_VOICE_FRAME_MAX];
} hrec;

typedef struct {
    uint16_t tx;
    uint8_t on;
    uint64_t session;
    uint32_t freq_khz;
    char callsign[V2_LABEL_MAX + 1];
    size_t nheard; /* frames heard before it came */
} trec;

typedef struct vh vh;
typedef struct {
    vh *h;
    int idx;
    v2c *c;
    sim_node *n;
    int online, offline, failed, binds;
    uint64_t session;
    int fly, ground;
    double lat, lon, alt_m;
    uint64_t next_pos;
    /* talking */
    int down;
    uint32_t mask;
    uint8_t gen;
    uint16_t seq;
    uint64_t next_frame, every;
    int ends, no_end, copies;
    uint8_t last[V2_VOICE_FRAME_MAX];
    size_t last_len;
    int junk; /* send this instead: 1 a frame of 161 bytes, 2 stereo, 3 not a body */
    uint64_t frames_sent;
    /* heard */
    hrec *rec;
    size_t nrec, caprec;
    unsigned long long twos, ends_heard;
    uint16_t end_tx, end_seq;
    trec talk[256];
    size_t ntalk;
    struct { int state; uint32_t seconds; } st[32];
    int nst;
    int errors[32], nerrors;
    char notice[256];
    double lose; /* share of the packets to it that are lost */
    /* who talks, by what it was told */
    struct { uint64_t session; uint16_t tx; } now[80];
    size_t nnow;
    int untrue; /* told what cannot be: on twice, or the end of what never began */
} vcl;

struct vh {
    sim sm;
    sim_node *sn;
    v2srv *v;
    v2srv_config cfg;
    store *db;
    tp_addr saddr;
    vcl cl[MAXV];
    int ncl;
    int watch; /* count radio paths: calls that computed some, and the most in one */
    unsigned long long calls, most;
    int cid; /* the next client's account; 0: one of its own */
    int stall; /* the server does not get to run */
    int juggle; /* threads come and go all the time */
    long long juggled_ms;
    int slow_us; /* what a datagram takes to send, of real time */
};

static void vauth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    (void)secret;
    (void)len;
    memset(out, 0, sizeof *out);
    out->ok = 1;
    out->max_rating = cid == 1000 ? 12 : 5;
}

static uint64_t vclock(void *ud) { return ((vh *)ud)->sm.now; }
/* 2026-06-01 12:00 UTC: HF paths depend on it. */
static long long vunix(void *ud) { return 1780315200000LL + (long long)(((vh *)ud)->sm.now / 1000u); }

static void vemit(void *ud, const tp_addr *to, const uint8_t *p, size_t n)
{
    vh *h = ud;
    long long until = h->slow_us ? loop_now_us() + h->slow_us : 0;
    sim_transmit(&h->sm, h->sn, to, p, n);
    while (h->slow_us && loop_now_us() < until)
        ;
}

/* One thread more at a time up to all there may be, then none again. */
static void juggle(vh *h)
{
    if (fj_helpers(h->v->pool) == fj_max(h->v->pool)) {
        v2srv_threads_rest(h->v);
    } else {
        fj_alone(h->v->pool, FJ_LOOK_MS * 1000u);
        v2srv_threads_tick(h->v, h->juggled_ms += FJ_LOOK_MS, 100);
    }
}

static uint64_t vpump(sim *s, sim_node *n, uint64_t now)
{
    vh *h = n->ud;
    uint64_t next;
    v2srv_stats a, b;
    (void)s;
    if (h->v == NULL)
        return UINT64_MAX;
    if (h->stall)
        return now + MS;
    if (h->juggle)
        juggle(h);
    if (!h->watch)
        return v2srv_poll(h->v, now);
    v2srv_get_stats(h->v, &a);
    next = v2srv_poll(h->v, now);
    v2srv_get_stats(h->v, &b);
    h->calls += b.voice_paths > a.voice_paths;
    h->most = b.voice_paths - a.voice_paths > h->most ? b.voice_paths - a.voice_paths : h->most;
    return next;
}

static int vpass(void *ud, const sim_node *to, const tp_addr *src, const tp_addr *dst, const uint8_t *p, size_t n)
{
    vh *h = ud;
    int i;
    (void)src;
    (void)dst;
    (void)p;
    (void)n;
    for (i = 0; i < h->ncl; i++)
        if (h->cl[i].n == to)
            return h->cl[i].lose <= 0 || sim_uniform(&h->sm) >= h->cl[i].lose;
    return 1;
}

static uint32_t ang_lat(double d) { return (uint32_t)((d + 90.0) * 4294967296.0 / 360.0); }
static uint32_t ang_lon(double d) { return (uint32_t)(int64_t)(d * 4294967296.0 / 360.0); }

/* The frame number seq of talker id: a 20 ms mono packet of 1 to 160 bytes. */
static size_t mkframe(int id, uint16_t seq, uint8_t out[V2_VOICE_FRAME_MAX])
{
    uint32_t x = (uint32_t)id * 2654435761u ^ (uint32_t)seq * 40503u ^ 0x5bd1e995u;
    size_t n, i;
    x ^= x >> 15;
    n = 1u + x % V2_VOICE_FRAME_MAX;
    out[0] = 0x78; /* 20 ms, mono, one frame */
    for (i = 1; i < n; i++) {
        x = x * 1664525u + 1013904223u;
        out[i] = (uint8_t)(x >> 24);
    }
    return n;
}

static void voice_send(vcl *t, const uint8_t *body, size_t n, uint64_t now)
{
    uint8_t pk[V2_MAX_PACKET];
    tp_addr to;
    size_t k;
    if (t->c->conn == NULL)
        return;
    k = tp_conn_voice(t->c->conn, now, V2_DGRAM_VOICE, body, n, pk, sizeof pk, &to);
    if (k > 0)
        sim_transmit(&t->h->sm, t->n, &to, pk, k);
}

static void say_one(vcl *t, uint64_t now)
{
    uint8_t body[V2_VOICE_UP_MAX + 1u], f[V2_VOICE_FRAME_MAX];
    v2_voice_audio a;
    size_t n;
    memset(&a, 0, sizeof a);
    if (!t->down) {
        a.seq = t->seq;
        t->ends--;
        if (t->ends == 0)
            t->last_len = 0;
        n = v2_voice_up_encode(body, sizeof body, t->gen, t->mask, &a);
        if (!t->no_end)
            voice_send(t, body, n, now);
        if (t->ends == 0)
            t->seq++; /* the next transmission begins higher */
        return;
    }
    n = mkframe(t->idx, t->seq, f);
    if (t->junk == 1) {
        memset(f, 0x11, sizeof f);
        f[0] = 0x78;
        n = sizeof f;
    } else if (t->junk == 2) {
        f[0] = 0x7c;
    }
    a.seq = t->seq;
    a.n = 1;
    a.frame[0] = slice_make((const char *)f, n);
    if (t->copies && t->last_len > 0) {
        a.seq = (uint16_t)(t->seq - 1u);
        a.n = 2;
        a.frame[1] = a.frame[0];
        a.frame[0] = slice_make((const char *)t->last, t->last_len);
    }
    {
        size_t k = v2_voice_up_encode(body, sizeof body, t->gen, t->mask, &a);
        T_ASSERT(k > 0);
        if (t->junk == 1)
            body[k++] = 0x11; /* the encoder does not write a frame of 161 bytes */
        else if (t->junk == 3)
            body[0] = 0xff;
        voice_send(t, body, k, now);
    }
    memcpy(t->last, f, n);
    t->last_len = n;
    t->seq++;
    t->frames_sent++;
}

static uint64_t cpump(sim *s, sim_node *n, uint64_t now)
{
    vcl *t = n->ud;
    uint64_t next;
    (void)s;
    if (t->c == NULL)
        return UINT64_MAX;
    next = v2c_poll(t->c, now);
    if (!v2c_online(t->c))
        return next;
    if (t->fly) {
        if (now >= t->next_pos) {
            v2_motion m;
            memset(&m, 0, sizeof m);
            m.kind = V2_MODEL_FULL;
            m.lat = ang_lat(t->lat);
            m.lon = ang_lon(t->lon);
            m.alt = (int32_t)(t->alt_m * 100.0);
            m.flags = t->ground ? V2_MF_ON_GROUND : 0;
            m.disc.xpdr_code = 01200;
            (void)v2c_set_own(t->c, &m, now);
            t->next_pos = now + 200 * MS;
            (void)v2c_poll(t->c, now);
        }
        next = t->next_pos < next ? t->next_pos : next;
    }
    if (t->down || t->ends > 0) {
        if (now >= t->next_frame) {
            say_one(t, now);
            t->next_frame += t->every;
        }
        if (t->down || t->ends > 0)
            next = t->next_frame < next ? t->next_frame : next;
    }
    return next;
}

static void heard_put(vcl *t, const v2_voice_down *d, slice f, uint16_t seq)
{
    hrec *r;
    size_t i;
    /* every frame once, whatever brought it */
    for (i = t->nrec; i > 0 && i + 64u > t->nrec; i--)
        if (t->rec[i - 1u].tx == d->tx && t->rec[i - 1u].seq == seq)
            return;
    if (t->nrec == t->caprec) {
        size_t cap = t->caprec ? t->caprec * 2u : 256u;
        hrec *n = realloc(t->rec, cap * sizeof *n);
        T_ASSERT(n != NULL);
        if (n == NULL)
            return;
        t->rec = n;
        t->caprec = cap;
    }
    r = &t->rec[t->nrec++];
    memset(r, 0, sizeof *r);
    r->tx = d->tx;
    r->seq = seq;
    r->radio = d->heard[0].radio;
    r->quality = d->heard[0].quality;
    r->nheard = d->nheard;
    r->coupled = d->coupled;
    r->at = t->h->sm.now;
    r->len = (uint8_t)(f.n < 255u ? f.n : 255u);
    if (f.n <= sizeof r->b)
        memcpy(r->b, f.p, f.n);
}

static void on_vrx(void *ud, v2c *c, const v2_voice_down *d, uint64_t now)
{
    vcl *t = ud;
    unsigned i;
    (void)c;
    (void)now;
    if (d->audio.n == 0) {
        t->ends_heard++;
        t->end_tx = d->tx;
        t->end_seq = d->audio.seq;
        return;
    }
    t->twos += d->audio.n == 2;
    for (i = 0; i < d->audio.n; i++)
        heard_put(t, d, d->audio.frame[i], (uint16_t)(d->audio.seq + i));
}

static void on_vev(void *ud, v2c *c, const v2c_event *ev)
{
    vcl *t = ud;
    const v2_msg *m = ev->msg;
    if (ev->type == V2C_EV_ONLINE) {
        t->online++;
        t->session = ev->session;
        t->nst = 0;
    } else if (ev->type == V2C_EV_OFFLINE) {
        t->offline++;
    } else if (ev->type == V2C_EV_LOGIN_FAILED) {
        t->failed++;
    } else if (ev->type == V2C_EV_BIND) {
        t->binds++;
    }
    if (ev->type == V2C_EV_TALK) {
        size_t i;
        for (i = 0; i < t->nnow && !(t->now[i].tx == m->u.voice_talk.tx && t->now[i].session == m->u.voice_talk.session);
             i++) {
        }
        if (m->u.voice_talk.on ? i < t->nnow || i == 80 : i == t->nnow) {
            t->untrue++;
        } else if (m->u.voice_talk.on) {
            t->now[i].session = m->u.voice_talk.session;
            t->now[t->nnow++].tx = m->u.voice_talk.tx;
        } else {
            t->now[i] = t->now[--t->nnow];
        }
    }
    if (ev->type == V2C_EV_VOICE && t->nst < 32) {
        v2c_voice_info vi;
        v2c_voice_get(c, &vi);
        t->st[t->nst].state = ev->code;
        t->st[t->nst++].seconds = vi.seconds;
    } else if (ev->type == V2C_EV_TALK && t->ntalk < 256) {
        trec *r = &t->talk[t->ntalk++];
        uint8_t kind;
        const char *cs = v2c_callsign(c, m->u.voice_talk.session, &kind);
        r->tx = m->u.voice_talk.tx;
        r->on = m->u.voice_talk.on;
        r->session = m->u.voice_talk.session;
        r->freq_khz = m->u.voice_talk.freq_khz;
        r->nheard = t->nrec;
        snprintf(r->callsign, sizeof r->callsign, "%s", cs ? cs : "");
    }
    if (ev->type != V2C_EV_MESSAGE)
        return;
    if (m->type == V2_MSG_ERROR && t->nerrors < 32) {
        t->errors[t->nerrors++] = m->u.error.code;
    } else if (m->type == V2_MSG_SERVER_NOTICE) {
        snprintf(t->notice, sizeof t->notice, "%.*s", (int)m->u.notice.text.n, m->u.notice.text.p);
    }
}

static void vh_config(vh *h, uint64_t seed)
{
    uint8_t priv[32];
    size_t i;
    memset(h, 0, sizeof *h);
    sim_init(&h->sm, seed);
    h->sm.pass = vpass;
    h->sm.pass_ud = h;
    for (i = 0; i < sizeof priv; i++)
        priv[i] = (uint8_t)(i * 5u + 3u);
    h->saddr = sim_addr4(10, 0, 0, 1, 6810);
    h->db = store_open(":memory:");
    T_ASSERT(h->db != NULL);
    for (i = 1000; i < 1000 + MAXV; i++) {
        store_user u;
        memset(&u, 0, sizeof u);
        u.cid = (int)i;
        snprintf(u.first_name, sizeof u.first_name, "User");
        snprintf(u.password_hash, sizeof u.password_hash, "x");
        u.network_rating = 5;
        (void)store_user_create(h->db, &u);
    }
    v2srv_config_defaults(&h->cfg);
    h->cfg.external = 1;
    h->cfg.listen = "10.0.0.1:6810";
    noise_keypair_from_private(&h->cfg.key, priv);
    h->cfg.auth = vauth;
    h->cfg.emit = vemit;
    h->cfg.emit_ud = h;
    h->cfg.random = sim_random_cb;
    h->cfg.random_ud = &h->sm;
    h->cfg.build_threads = 0;
    h->cfg.db = h->db;
    h->cfg.unix_ms = vunix;
    h->cfg.unix_ud = h;
    h->cfg.clock = vclock;
    h->cfg.clock_ud = h;
}

static void vh_start(vh *h)
{
    h->v = v2srv_start(&h->cfg, NULL, NULL, NULL);
    T_ASSERT(h->v != NULL);
    h->sn = sim_add(&h->sm, v2srv_endpoint(h->v), &h->saddr, 0);
    h->sn->pump = vpump;
    h->sn->ud = h;
}

static void vh_init(vh *h, uint64_t seed)
{
    vh_config(h, seed);
    vh_start(h);
}

static void vh_free(vh *h)
{
    int i;
    for (i = 0; i < h->ncl; i++) {
        h->cl[i].n->ep = NULL;
        v2c_free(h->cl[i].c);
        free(h->cl[i].rec);
    }
    h->sn->ep = NULL;
    v2srv_stop(h->v);
    store_close(h->db);
    sim_free(&h->sm);
}

static vcl *client(vh *h, const char *label, uint8_t role, uint64_t caps)
{
    vcl *t = &h->cl[h->ncl];
    v2c_config cc;
    tp_addr a = sim_addr4(10, 0, 1, (uint8_t)(h->ncl + 1), 40000);
    int64_t off = (int64_t)h->ncl * 1000003;
    int cid = role == V2_ROLE_OBSERVER && strcmp(label, "SUP") == 0 ? 1000 : h->cid ? h->cid : 1001 + h->ncl;
    memset(t, 0, sizeof *t);
    t->h = h;
    t->idx = h->ncl++;
    t->every = 20 * MS;
    t->seq = (uint16_t)(65500 + t->idx * 7); /* the numbers wrap in every longer test */
    v2c_config_defaults(&cc);
    cc.on_voice = caps & V2_CAP_VOICE ? on_vrx : NULL;
    cc.servers[0].addr = h->saddr;
    memcpy(cc.servers[0].pub, h->cfg.key.pub, 32);
    cc.nservers = 1;
    cc.cid = (uint32_t)cid;
    cc.secret = "pw";
    cc.label = label;
    cc.role = role;
    cc.rating = cid == 1000 ? 11 : role == V2_ROLE_ATC ? 5 : 1;
    cc.real_name = "Test User";
    cc.caps = caps;
    cc.random = sim_random_cb;
    cc.random_ud = &h->sm;
    cc.on_event = on_vev;
    cc.ud = t;
    t->c = v2c_new(&cc, (uint64_t)((int64_t)h->sm.now + off));
    T_ASSERT(t->c != NULL);
    t->n = sim_add(&h->sm, v2c_endpoint(t->c), &a, off);
    t->n->pump = cpump;
    t->n->ud = t;
    T_EQ_INT(v2c_start(t->c, sim_node_now(t->n)), 0);
    return t;
}

static vcl *vclient(vh *h, const char *label, uint8_t role) { return client(h, label, role, V2C_CAPS | V2_CAP_VOICE); }

static void run(vh *h, uint64_t us) { (void)sim_run(&h->sm, h->sm.now + us, NULL, NULL); }

static void at(vcl *t, double lat, double lon, double alt_m)
{
    t->fly = 1;
    t->lat = lat;
    t->lon = lon;
    t->alt_m = alt_m;
    t->next_pos = 0;
}

static void send_msg(vcl *t, v2_msg *m)
{
    int r = v2c_send(t->c, m);
    t_checks++;
    if (r != 0)
        t_fail(__FILE__, __LINE__, "client %d cannot send message 0x%02x", t->idx, (unsigned)m->type);
}

typedef struct {
    uint32_t khz;
    uint8_t flags, group;
    const char *sites; /* ids as characters, NULL none */
} rdef;
#define RXTX (V2_RADIO_RX | V2_RADIO_TX)

static void radios(vcl *t, const rdef *r, size_t n)
{
    static v2_msg m;
    size_t i;
    v2_msg_init(&m, V2_MSG_RADIO_SET);
    m.u.radio_set.gen = ++t->gen;
    m.u.radio_set.count = (uint8_t)n;
    for (i = 0; i < n; i++) {
        m.u.radio_set.r[i].index = (uint8_t)i;
        m.u.radio_set.r[i].freq_khz = r[i].khz;
        m.u.radio_set.r[i].flags = r[i].flags;
        m.u.radio_set.r[i].group = r[i].group;
        if (r[i].sites != NULL)
            m.u.radio_set.r[i].sites = slice_cstr(r[i].sites);
    }
    send_msg(t, &m);
}

static void tune(vcl *t, uint32_t khz)
{
    rdef r = {0, RXTX, 0, NULL};
    r.khz = khz;
    radios(t, &r, 1);
}

static void atc(vcl *t, uint8_t facility, uint32_t khz, double lat, double lon)
{
    static v2_msg m;
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    m.u.atc_config.facility = facility;
    m.u.atc_config.range_nm = 50;
    m.u.atc_config.nfreq = 1;
    m.u.atc_config.freq_khz[0] = khz;
    send_msg(t, &m);
    v2_msg_init(&m, V2_MSG_VIS_CENTER);
    m.u.vis_center.lat_e7 = (int32_t)(lat * 1e7);
    m.u.vis_center.lon_e7 = (int32_t)(lon * 1e7);
    send_msg(t, &m);
}

static void press(vcl *t, uint32_t mask)
{
    t->mask = mask;
    t->down = 1;
    t->ends = 0;
    t->last_len = 0;
    t->next_frame = sim_node_now(t->n);
}

static void release(vcl *t)
{
    t->down = 0;
    t->ends = 3;
}

/* Key down for so long, then up and everything told. */
static void say(vcl *t, uint32_t mask, uint64_t us)
{
    press(t, mask);
    run(t->h, us);
    release(t);
    run(t->h, 300 * MS);
}

/* Frames of `from` that t heard; each must be the talker's bytes. */
static int got(const vcl *t, const vcl *from)
{
    int n = 0;
    size_t i, k;
    for (i = 0; i < t->nrec; i++) {
        const hrec *r = &t->rec[i];
        uint8_t want[V2_VOICE_FRAME_MAX];
        size_t len;
        for (k = 0; k < t->ntalk && !(t->talk[k].tx == r->tx && t->talk[k].on); k++) {
        }
        if (k == t->ntalk) {
            T_ASSERT(k < t->ntalk); /* a transmission without VOICE_TALK */
            continue;
        }
        if (t->talk[k].session != from->session)
            continue;
        len = mkframe(from->idx, r->seq, want);
        T_ASSERT(r->len == len && memcmp(r->b, want, len) == 0);
        n++;
    }
    return n;
}

static void forget(vcl *t)
{
    t->nrec = t->ntalk = 0;
    t->twos = t->ends_heard = 0;
    t->frames_sent = 0;
    t->nerrors = 0;
}

static int last_state(const vcl *t) { return t->nst > 0 ? t->st[t->nst - 1].state : -1; }

static int errors_of(const vcl *t, int code)
{
    int i, n = 0;
    for (i = 0; i < t->nerrors; i++)
        n += t->errors[i] == code;
    return n;
}

static unsigned long long dropped(vh *h, unsigned why)
{
    v2srv_stats st;
    v2srv_get_stats(h->v, &st);
    return st.voice_dropped[why];
}

/* ---- who hears whom -------------------------------------------------------------------- */

/* Two pilots far beyond each other's view, at cruise: they hear one another
 * and are told who it is. A third is over the horizon for both. */
static void test_far_apart(void)
{
    static vh h;
    vcl *a, *b, *c;
    T_CASE("voice: pilots who never see each other hear one another");
    vh_init(&h, 1);
    a = vclient(&h, "EIN1", V2_ROLE_PILOT);
    b = vclient(&h, "BAW2", V2_ROLE_PILOT);
    c = vclient(&h, "DLH3", V2_ROLE_PILOT);
    run(&h, 2 * SEC);
    T_ASSERT(a->online && b->online && c->online);
    T_EQ_INT(last_state(a), V2_VOICE_RECEIVE_ONLY); /* no position yet */
    at(a, 53.42, -6.27, 11000);
    at(b, 53.42 + 300.0 / 60.0, -6.27, 11000);  /* 300 nm: far out of view, well within the horizon */
    at(c, 53.42 - 700.0 / 60.0, -6.27, 11000);  /* 700 nm: beyond it */
    tune(a, 124650);
    tune(b, 124650);
    tune(c, 124650);
    run(&h, 2 * SEC);
    T_EQ_INT(last_state(a), V2_VOICE_READY);
    T_EQ_INT(a->st[a->nst - 1].seconds, 60);
    T_EQ_INT(a->binds + b->binds + c->binds, 0); /* nobody sees anybody */
    say(a, 1, 1 * SEC);
    T_EQ_INT(got(b, a), (long long)a->frames_sent);
    T_ASSERT(a->frames_sent >= 49 && a->frames_sent <= 51);
    T_EQ_INT(b->ntalk, 2);
    T_EQ_STR(b->talk[0].callsign, "EIN1");
    T_EQ_INT(b->talk[0].on, 1);
    T_EQ_INT(b->talk[0].freq_khz, 124650);
    T_EQ_INT(b->talk[1].on, 0);
    T_ASSERT(b->talk[0].session == a->session && b->talk[1].session == a->session);
    T_EQ_INT(b->talk[1].tx, b->talk[0].tx);
    T_EQ_INT(b->ends_heard, 3);
    T_EQ_INT(b->end_seq, (uint16_t)(a->seq - 1u));
    T_ASSERT(b->rec[0].quality >= 26 && b->rec[0].nheard == 1 && !b->rec[0].coupled);
    T_EQ_INT(a->nrec, 0); /* never one's own voice */
    T_EQ_INT(c->nrec, 0);
    T_EQ_INT(c->ntalk, 0);
    /* and the other way, on a name of the same channel */
    tune(a, 124655);
    tune(b, 124650);
    run(&h, SEC);
    forget(a);
    say(b, 1, 500 * MS);
    T_EQ_INT(got(a, b), (long long)b->frames_sent);
    T_EQ_INT(a->talk[0].freq_khz, 124655); /* as the listener has it tuned */
    T_EQ_STR(a->talk[0].callsign, "BAW2");
    /* another frequency: silence */
    tune(b, 124700);
    run(&h, SEC);
    forget(b);
    say(a, 1, 300 * MS);
    T_EQ_INT(b->nrec + b->ntalk, 0);
    vh_free(&h);
}

/* ---- terrain --------------------------------------------------------------------------------- */

static void le16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void le32(uint8_t *p, uint32_t v)
{
    le16(p, v);
    le16(p + 2, v >> 16);
}

/* Sea, and a wall 3000 m high in the blocks (of 16 x 16 cells) from row to
 * row: with 13 bits a block is 0.7 degrees. All of it in one tile, which has
 * 16 x 16 blocks, none of them with cells of its own. */
static int wall_file(const char *path, uint32_t row0, uint32_t row1, uint32_t col0, uint32_t col1)
{
    enum { BITS = 13, TILES = 1 << (2 * BITS - 17), HEAD = TERRAIN_HDR + 16 * TILES, TILE = 3424 };
    uint8_t *f = calloc(HEAD + TILE, 1), *p = f + HEAD, *d, *from = p, *to = p + 1024;
    uint32_t r, c, k, side;
    FILE *out;
    int ok = 0;
    if (f == NULL)
        return -1;
    memcpy(f, "OFSDTERR\2\0", 10);
    f[10] = BITS;
    f[11] = 4;
    f[12] = 8;
    le32(f + 16, HEAD + TILE);
    d = f + TERRAIN_HDR + 16u * ((row0 >> 4) * (1u << (BITS - 8)) + (col0 >> 4));
    le32(d, HEAD / 32);
    le32(d + 4, TILE / 32);
    for (r = row0; r <= row1; r++)
        for (c = col0; c <= col1; c++) {
            uint32_t i = (r & 15u) * 16u + (c & 15u);
            le16(p + 1376 + 8 * i, 3000);
            le16(p + 4 * i, 3000);
            le16(p + 4 * i + 2, 3000);
        }
    for (side = 8; side > 0; side /= 2) { /* highest and mean of ever larger squares, then of the tile */
        uint8_t *at = side > 1 ? to : d + 10;
        for (r = 0; r < side * side; r++) {
            uint32_t max = 0, sum = 3;
            for (k = 0; k < 4; k++) {
                const uint8_t *q = from + 4 * ((2 * (r / side) + k / 2) * 2 * side + 2 * (r % side) + k % 2);
                uint32_t v = q[0] | (uint32_t)q[1] << 8;
                max = v > max ? v : max;
                sum += q[2] | (uint32_t)q[3] << 8;
            }
            le16(at + 4 * r, max);
            le16(at + 4 * r + 2, sum / 4);
        }
        from = to;
        to += 4 * side * side;
    }
    sha256(f + TERRAIN_HDR, HEAD + TILE - TERRAIN_HDR, f + 32);
    out = fopen(path, "wb");
    if (out != NULL) {
        ok = fwrite(f, 1, HEAD + TILE, out) == HEAD + TILE;
        ok = fclose(out) == 0 && ok;
    }
    free(f);
    return ok ? 0 : -1;
}

/* Two aircraft at 1,500 m, 47 nm apart, clean over the sea; with a ridge
 * between them there is nothing. High enough above it they hear again. */
static void test_hill(void)
{
    static const char path[] = "test_v2srv_voice.terrain";
    int with;
    for (with = 0; with < 2; with++) {
        static vh h;
        vcl *a, *b, *c;
        v2srv_stats st;
        /* The ridge: longitude -6.33 to -5.63, latitude 51.3 to 54.8. */
        double lat = 53.1, west = -6.63, east = -5.32;
        T_CASE(with ? "voice: a ridge between them" : "voice: the same places over the sea");
        vh_config(&h, 2);
        if (with) {
            T_EQ_INT(wall_file(path, 201, 205, 503, 503), 0);
            h.cfg.terrain = path;
        }
        vh_start(&h);
        v2srv_get_stats(h.v, &st);
        T_EQ_INT(st.voice, 1);
        T_EQ_INT(st.voice_terrain, with);
        a = vclient(&h, "EIN1", V2_ROLE_PILOT);
        b = vclient(&h, "BAW2", V2_ROLE_PILOT);
        c = vclient(&h, "DLH3", V2_ROLE_PILOT);
        at(a, lat, west, 1500);
        at(b, lat, east, 1500);
        at(c, lat, east, 12000);
        run(&h, 2 * SEC);
        tune(a, 118600);
        tune(b, 118600);
        tune(c, 118600);
        run(&h, SEC);
        say(a, 1, 400 * MS);
        T_EQ_INT(got(b, a), with ? 0 : (long long)a->frames_sent);
        T_EQ_INT(got(c, a), (long long)a->frames_sent);
        vh_free(&h);
        if (with)
            (void)remove(path);
    }
    T_CASE("voice: a terrain file that is none");
    {
        static vh h;
        FILE *f = fopen(path, "wb");
        v2srv_stats st;
        T_ASSERT(f != NULL);
        if (f != NULL) {
            fputs("not a terrain", f);
            fclose(f);
        }
        vh_config(&h, 2);
        h.cfg.terrain = path;
        vh_start(&h); /* goes on without */
        v2srv_get_stats(h.v, &st);
        T_EQ_INT(st.voice, 1);
        T_EQ_INT(st.voice_terrain, 0);
        vh_free(&h);
        (void)remove(path);
    }
}

/* The file comes, changes and goes while the server runs. */
static void test_terrain_live(void)
{
    static const char path[] = "test_v2srv_voice.live", other[] = "test_v2srv_voice.next";
    static vh h;
    v2srv_stats st;
    vcl *a, *b;
    FILE *f;
    double lat = 53.1, west = -6.63, east = -5.32;
    T_CASE("voice: a terrain file that comes later");
    (void)remove(path);
    vh_config(&h, 2);
    h.cfg.terrain = path;
    vh_start(&h);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_terrain, 0);
    a = vclient(&h, "EIN1", V2_ROLE_PILOT);
    b = vclient(&h, "BAW2", V2_ROLE_PILOT);
    at(a, lat, west, 1500);
    at(b, lat, east, 1500);
    run(&h, 2 * SEC);
    tune(a, 118600);
    tune(b, 118600);
    run(&h, SEC);
    say(a, 1, 400 * MS);
    T_EQ_INT(got(b, a), (long long)a->frames_sent);

    T_EQ_INT(wall_file(path, 201, 205, 503, 503), 0);
    run(&h, 65 * SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_terrain, 1);
    run(&h, 2 * SEC);
    {
        long long before = got(b, a);
        say(a, 1, 400 * MS);
        T_EQ_INT(got(b, a), before); /* the ridge */
    }

    T_CASE("voice: another terrain file in its place, and one that is damaged");
    T_EQ_INT(wall_file(other, 10, 12, 10, 12), 0); /* the ridge is elsewhere */
    (void)remove(path);
    T_EQ_INT(rename(other, path), 0);
    run(&h, 65 * SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_terrain, 1);
    run(&h, 2 * SEC);
    {
        long long before = got(b, a), sent = (long long)a->frames_sent;
        say(a, 1, 400 * MS);
        T_EQ_INT(got(b, a) - before, (long long)a->frames_sent - sent);
    }
    f = fopen(other, "wb");
    T_ASSERT(f != NULL);
    if (f != NULL) {
        fputs("not a terrain", f);
        fclose(f);
    }
    (void)remove(path);
    T_EQ_INT(rename(other, path), 0);
    run(&h, 65 * SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_terrain, 1); /* the one from before */

    T_CASE("voice: the terrain file goes");
    (void)remove(path);
    run(&h, 35 * SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_terrain, 0);
    vh_free(&h);
}

/* The antennas of the radios that listen. */
typedef struct {
    unsigned n;
    int32_t alt_cm; /* of the last */
} antennas;

static void count_antennas(void *ctx, uint32_t channel_khz, const v2srv_voice_place *at)
{
    antennas *a = ctx;
    (void)channel_khz;
    a->n++;
    a->alt_cm = at->alt_cm;
}

/* The ground under a controller is asked for first and read later: until then
 * its radios are not tuned, and then they stand on it. */
static void test_terrain_ground(void)
{
    static const char path[] = "test_v2srv_voice.ground", other[] = "test_v2srv_voice.higher";
    static vh h;
    vcl *twr;
    antennas a = {0, 0};
    unsigned i, early = 0;
    const int32_t mast = 3048;
    T_CASE("voice: the ground under a controller, from the disk");
    T_EQ_INT(wall_file(path, 201, 205, 503, 503), 0);
    vh_config(&h, 2);
    h.cfg.terrain = path;
    vh_start(&h);
    twr = vclient(&h, "EIDW_TWR", V2_ROLE_ATC);
    run(&h, SEC);
    atc(twr, 4, 118600, 53.1, -6.0);
    tune(twr, 118600);
    for (i = 0; i < 400 && a.n == 0; i++) {
        run(&h, 5 * MS);
        v2srv_voice_receivers(h.v, count_antennas, &a);
        early += a.n == 0;
    }
    T_EQ_INT(a.n, 1);
    T_ASSERT(early >= 100u / 5u);
    T_EQ_INT(a.alt_cm, 300000 + mast);

    T_CASE("voice: and when there is another terrain");
    T_EQ_INT(wall_file(other, 10, 12, 10, 12), 0); /* sea here */
    (void)remove(path);
    T_EQ_INT(rename(other, path), 0);
    for (i = 0; i < 70 * 20; i++) { /* it stands on the one or the other, never in between, and is always tuned */
        antennas now = {0, 0};
        run(&h, 50 * MS);
        v2srv_voice_receivers(h.v, count_antennas, &now);
        T_ASSERT(now.n == 1 && (now.alt_cm == 300000 + mast || (now.alt_cm == mast && i > 0)));
        a = now;
    }
    T_EQ_INT(a.alt_cm, mast);
    vh_free(&h);
    (void)remove(path);
}

#ifndef _WIN32 /* where nobody can do this to a mapped file, or sees it */
/* Somebody writes to the file that is in use, or cuts it short: voice goes on
 * without terrain, and then with the new one if that is good. */
static void test_terrain_spoiled(void)
{
    static const char path[] = "test_v2srv_voice.spoiled", other[] = "test_v2srv_voice.good";
    static vh h;
    v2srv_stats st;
    vcl *a, *b;
    int pass;
    for (pass = 0; pass < 2; pass++) {
        static uint8_t bytes[1 << 20];
        size_t n = 0;
        FILE *f;
        long long before, sent;
        unsigned i;
        T_CASE(pass ? "voice: the terrain file is cut short while it is in use" : "voice: the terrain file is written to while it is in use");
        T_EQ_INT(wall_file(path, 201, 205, 503, 503), 0);
        T_EQ_INT(wall_file(other, 10, 12, 10, 12), 0);
        f = fopen(other, "rb");
        T_ASSERT(f != NULL);
        if (f != NULL) {
            n = fread(bytes, 1, sizeof bytes, f);
            fclose(f);
        }
        (void)remove(other);
        vh_config(&h, 2);
        h.cfg.terrain = path;
        vh_start(&h);
        a = vclient(&h, "EIN1", V2_ROLE_PILOT);
        b = vclient(&h, "BAW2", V2_ROLE_PILOT);
        at(a, 53.1, -6.63, 1500);
        at(b, 53.1, -5.32, 1500);
        run(&h, 2 * SEC);
        tune(a, 118600);
        tune(b, 118600);
        run(&h, SEC);
        say(a, 1, 400 * MS);
        T_EQ_INT(got(b, a), 0); /* the ridge */
        f = fopen(path, "wb");  /* as cp does it */
        T_ASSERT(f != NULL);
        if (f != NULL) {
            T_EQ_INT(fwrite(bytes, 1, pass ? 100 : n, f), pass ? 100 : (long long)n);
            fclose(f);
        }
        for (i = 0; i < 35; i++) {
            say(a, 1, 200 * MS);
            run(&h, SEC);
        }
        v2srv_get_stats(h.v, &st);
        T_EQ_INT(st.voice_terrain, 0);
        before = got(b, a);
        sent = (long long)a->frames_sent;
        say(a, 1, 400 * MS);
        T_EQ_INT(got(b, a) - before, (long long)a->frames_sent - sent); /* over a smooth earth */
        run(&h, 65 * SEC);
        v2srv_get_stats(h.v, &st);
        T_EQ_INT(st.voice_terrain, !pass);
        before = got(b, a);
        sent = (long long)a->frames_sent;
        say(a, 1, 400 * MS);
        T_EQ_INT(got(b, a) - before, (long long)a->frames_sent - sent); /* no ridge there in the new one */
        vh_free(&h);
        (void)remove(path);
    }
}
#endif

/* The real time, as the file system has it, and some: a file counts as settled 3 s after its last change. */
static long long g_ahead_ms;
static long long real_unix(void *ud)
{
    (void)ud;
    return (long long)(clock_unix_ns() / 1000000) + g_ahead_ms;
}

static const char noted[] = "test_v2srv_voice.noted", note[] = "test_v2srv_voice.checked";

/* A server starts with that terrain file and that note, and runs for a while: how often it read all of the file.
 * *with: whether it uses one. */
static unsigned checks(const char *at, int *with, uint64_t us)
{
    static vh h;
    v2srv_stats st;
    vh_config(&h, 2);
    h.cfg.terrain = noted;
    h.cfg.terrain_note = at;
    h.cfg.unix_ms = real_unix;
    vh_start(&h);
    if (us > 0)
        run(&h, us);
    v2srv_get_stats(h.v, &st);
    *with = st.voice_terrain;
    vh_free(&h);
    return st.voice_terrain_checks;
}

static int read_note(terrain_note *n)
{
    char text[2 * TERRAIN_NOTE_MAX];
    size_t len;
    FILE *f = fopen(note, "rb");
    if (f == NULL)
        return -1;
    len = fread(text, 1, sizeof text, f);
    fclose(f);
    return terrain_note_parse(slice_make(text, len), n);
}

static void write_text(const char *path, const char *text, size_t n)
{
    FILE *f = fopen(path, "wb");
    T_ASSERT(f != NULL);
    if (f != NULL) {
        T_EQ_INT(fwrite(text, 1, n, f), (long long)n);
        fclose(f);
    }
}

static void write_note(const terrain_note *n)
{
    char text[TERRAIN_NOTE_MAX];
    write_text(note, text, terrain_note_format(text, n));
}

/* What one start found good the next one does not read again. */
static void test_terrain_noted(void)
{
    static const char other[] = "test_v2srv_voice.othernote";
    terrain_note n, m;
    int with = 0, i;
    g_ahead_ms = 10000;
    (void)remove(note);
    T_CASE("voice: a terrain file is checked once, not at every start");
    T_EQ_INT(wall_file(noted, 201, 205, 503, 503), 0);
    T_EQ_INT(checks(note, &with, 0), 1);
    T_EQ_INT(with, 1);
    T_EQ_INT(read_note(&n), 0);
    for (i = 0; i < 3; i++) {
        T_EQ_INT(checks(note, &with, (uint64_t)i * 65 * SEC), 0);
        T_EQ_INT(with, 1);
    }
    T_EQ_INT(read_note(&m), 0);
    T_EQ_INT(m.at_ms, n.at_ms); /* it stays as it was */

    T_CASE("voice: without a data directory it is checked at every start");
    for (i = 0; i < 2; i++) {
        T_EQ_INT(checks(NULL, &with, 0), 1);
        T_EQ_INT(with, 1);
    }

    T_CASE("voice: whatever is different brings the check back");
    for (i = 0; i < 8; i++) {
        T_EQ_INT(read_note(&m), 0);
        switch (i) {
        case 0: m.file.size++; break;
        case 1: m.file.mtime--; break;
        case 2: m.file.changed--; break;
        case 3: m.file.ino++; break;
        case 4: m.id[33] ^= 1u; break;            /* another SHA-256 in the header */
        case 5: m.id[9] ^= 1u; break;             /* and another version */
        case 6: m.at_ms += 3600 * 1000; break;    /* from the future */
        default: m.at_ms = (long long)(m.file.changed / 1000000u) + 2000; break; /* when it had only just changed */
        }
        write_note(&m);
        T_EQ_INT(checks(note, &with, 0), 1);
        T_EQ_INT(with, 1);
        T_EQ_INT(checks(note, &with, 0), 0); /* and that check is noted */
        T_EQ_INT(with, 1);
    }

    T_CASE("voice: a note that is damaged");
    write_text(note, "", 0);
    T_EQ_INT(checks(note, &with, 0), 1);
    T_EQ_INT(checks(note, &with, 0), 0);
    write_text(note, "openfsd-terrain-checked-v1 1 2 3", 32);
    T_EQ_INT(checks(note, &with, 0), 1);
    T_EQ_INT(checks(note, &with, 0), 0);
    T_EQ_INT(with, 1);

    T_CASE("voice: another terrain file under the same name");
    T_EQ_INT(wall_file(other, 10, 12, 10, 12), 0); /* of the same length */
    (void)remove(noted);
    T_EQ_INT(rename(other, noted), 0);
    T_EQ_INT(checks(note, &with, 0), 1);
    T_EQ_INT(checks(note, &with, 0), 0);
    T_EQ_INT(wall_file(noted, 201, 205, 503, 503), 0); /* written over */
#ifndef _WIN32 /* there within one tick, and the time it was made is the same: write_note above has the rest */
    T_EQ_INT(checks(note, &with, 0), 1);
    T_EQ_INT(checks(note, &with, 0), 0);
    T_EQ_INT(chmod(noted, 0644), 0);
    T_EQ_INT(chmod(noted, 0600), 0); /* the same bytes, but somebody was there */
    T_EQ_INT(checks(note, &with, 0), 1);
#endif
    T_EQ_INT(with, 1);

    T_CASE("voice: a file that has only just changed is checked again");
    g_ahead_ms = 0;
    T_EQ_INT(wall_file(noted, 201, 205, 503, 503), 0);
    (void)remove(note);
    T_EQ_INT(checks(note, &with, 0), 1);
    T_EQ_INT(read_note(&m), -1);
    T_EQ_INT(checks(note, &with, 0), 1);
    T_EQ_INT(with, 1);
    g_ahead_ms = 10000;

    T_CASE("voice: a terrain file that is none is not noted");
    write_text(noted, "not a terrain", 13);
    T_EQ_INT(checks(note, &with, 0), 1);
    T_EQ_INT(with, 0);
    T_EQ_INT(read_note(&m), -1);
    T_EQ_INT(checks(note, &with, 0), 1);

    T_CASE("voice: the note cannot be written, which is no error");
    T_EQ_INT(wall_file(noted, 201, 205, 503, 503), 0);
    for (i = 0; i < 2; i++) {
        T_EQ_INT(checks("test_v2srv_voice.nowhere/checked", &with, 0), 1);
        T_EQ_INT(with, 1);
    }
#ifndef _WIN32
    {
        static const char dir[] = "test_v2srv_voice.dir", in[] = "test_v2srv_voice.dir/checked";
        (void)remove(in);
        T_EQ_INT(fs_mkdir(dir), 0);
        T_EQ_INT(chmod(dir, 0500), 0);
        if (access(dir, W_OK) != 0) { /* root may write there */
            T_EQ_INT(checks(in, &with, 0), 1);
            T_EQ_INT(checks(in, &with, 0), 1);
            T_EQ_INT(with, 1);
        }
        T_EQ_INT(chmod(dir, 0700), 0);
        T_EQ_INT(checks(in, &with, 0), 1);
        T_EQ_INT(chmod(dir, 0500), 0);
        T_EQ_INT(checks(in, &with, 0), 0); /* what is there is read all the same */
        T_EQ_INT(with, 1);
        T_EQ_INT(chmod(dir, 0700), 0);
        (void)remove(in);
        (void)remove(dir);
    }
#endif
    (void)remove(note);
    (void)remove(noted);
}

/* A file that came while the server ran is noted too. And one that is not what the note says, though nothing shows it:
 * it is used unread, so it can be anything behind its directory. */
static void test_terrain_unread(void)
{
    static vh h;
    v2srv_stats st;
    terrain_note n;
    vcl *a, *b;
    fs_id id;
    int with = 0;
    FILE *f;
    g_ahead_ms = 10000;
    T_CASE("voice: a terrain file that comes later is noted");
    (void)remove(note);
    (void)remove(noted);
    vh_config(&h, 2);
    h.cfg.terrain = noted;
    h.cfg.terrain_note = note;
    h.cfg.unix_ms = real_unix;
    vh_start(&h);
    T_EQ_INT(wall_file(noted, 201, 205, 503, 503), 0);
    run(&h, 65 * SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_terrain, 1);
    T_EQ_INT(st.voice_terrain_checks, 1);
    vh_free(&h);
    T_EQ_INT(checks(note, &with, 0), 0);
    T_EQ_INT(with, 1);

    T_CASE("voice: with a note the start reads the header and the directory, and no more");
    T_EQ_INT(read_note(&n), 0);
    f = fopen(noted, "r+b");
    T_ASSERT(f != NULL);
    if (f != NULL) {
        unsigned i;
        T_EQ_INT(fseek(f, -3424, SEEK_END), 0); /* the one tile */
        for (i = 0; i < 3424; i++)
            fputc((int)(i * 151u + 3u) & 0xff, f);
        fclose(f);
    }
    T_EQ_INT(checks(NULL, &with, 0), 1);
    T_EQ_INT(with, 0); /* a check would see it */
    T_EQ_INT(fs_identify(noted, &id), 0);
    n.file = id;
    n.at_ms = real_unix(NULL);
    write_note(&n);
    vh_config(&h, 2);
    h.cfg.terrain = noted;
    h.cfg.terrain_note = note;
    h.cfg.unix_ms = real_unix;
    vh_start(&h);
    a = vclient(&h, "EIN1", V2_ROLE_PILOT);
    b = vclient(&h, "BAW2", V2_ROLE_PILOT);
    at(a, 53.1, -6.63, 1500);
    at(b, 53.1, -5.32, 1500);
    run(&h, 2 * SEC);
    tune(a, 118600);
    tune(b, 118600);
    run(&h, SEC);
    say(a, 1, 400 * MS); /* heard or not: over ground that is anything */
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_terrain, 1);
    T_EQ_INT(st.voice_terrain_checks, 0);
    T_ASSERT(a->online == 1 && b->online == 1 && a->offline == 0 && b->offline == 0);
    vh_free(&h);
    (void)remove(note);
    (void)remove(noted);
}

/* ---- roles -------------------------------------------------------------------------------------- */

static void test_roles(void)
{
    static vh h;
    vcl *p, *obs, *twr, *sup;
    T_CASE("voice: observers and controllers");
    vh_init(&h, 3);
    p = vclient(&h, "EIN1", V2_ROLE_PILOT);
    obs = vclient(&h, "EIDW_OBS", V2_ROLE_OBSERVER);
    twr = vclient(&h, "EIDW_TWR", V2_ROLE_ATC);
    sup = vclient(&h, "SUP", V2_ROLE_OBSERVER);
    at(p, 53.5, -6.3, 1500);
    run(&h, 2 * SEC);
    T_EQ_INT(last_state(twr), V2_VOICE_RECEIVE_ONLY);
    atc(twr, 4, 118600, 53.42, -6.27);
    at(obs, 53.42, -6.27, 0);
    at(sup, 53.42, -6.27, 0);
    tune(p, 118600);
    tune(obs, 118600);
    {
        rdef r[2] = {{118600, RXTX, 0, NULL}, {121500, RXTX, 0, NULL}};
        radios(twr, r, 2);
    }
    tune(sup, 118600);
    run(&h, 2 * SEC);
    T_EQ_INT(last_state(twr), V2_VOICE_READY);
    T_EQ_INT(twr->st[twr->nst - 1].seconds, 180);
    T_EQ_INT(last_state(obs), V2_VOICE_READY);
    /* an observer transmits like anybody */
    say(obs, 1, 300 * MS);
    T_EQ_INT(got(p, obs), (long long)obs->frames_sent);
    T_EQ_INT(got(twr, obs), (long long)obs->frames_sent);
    T_EQ_STR(p->talk[0].callsign, "EIDW_OBS");
    /* the tower on its own frequency */
    forget(p);
    say(twr, 1, 300 * MS);
    T_EQ_INT(got(p, twr), (long long)twr->frames_sent);
    /* not on one that is not its own */
    forget(p);
    forget(twr);
    tune(p, 119925);
    tune(twr, 119925);
    run(&h, SEC);
    say(twr, 1, 300 * MS);
    T_EQ_INT(p->nrec + p->ntalk, 0);
    T_ASSERT(dropped(&h, V2SRV_VDROP_REFUSED) >= twr->frames_sent);
    /* though it hears there */
    say(p, 1, 300 * MS);
    T_ASSERT(got(twr, p) > 0);
    /* when it becomes its own, it may at once, without a new RADIO_SET */
    atc(twr, 4, 119925, 53.42, -6.27);
    run(&h, SEC);
    forget(p);
    forget(twr);
    say(twr, 1, 300 * MS);
    T_EQ_INT(got(p, twr), (long long)twr->frames_sent);
    /* and everybody on guard */
    tune(p, 121500);
    tune(twr, 121500);
    run(&h, SEC);
    forget(p);
    forget(twr);
    say(twr, 1, 300 * MS);
    T_EQ_INT(got(p, twr), (long long)twr->frames_sent);
    /* a supervisor anywhere */
    tune(p, 133000);
    tune(sup, 133000);
    run(&h, SEC);
    forget(p);
    forget(sup);
    say(sup, 1, 300 * MS);
    T_EQ_INT(got(p, sup), (long long)sup->frames_sent);
    vh_free(&h);
}

/* Two pilots on two channels far apart, beyond each other's horizon; a
 * centre with a site near each and both channels cross-coupled. */
static void test_coupling(void)
{
    static vh h;
    static v2_msg m;
    vcl *a, *b, *ctr;
    rdef r[2] = {{124650, RXTX, 0, "\1"}, {132150, RXTX, 0, "\2"}};
    T_CASE("voice: cross-coupling");
    vh_init(&h, 4);
    a = vclient(&h, "EIN1", V2_ROLE_PILOT);
    b = vclient(&h, "BAW2", V2_ROLE_PILOT);
    ctr = vclient(&h, "EISN_CTR", V2_ROLE_ATC);
    at(a, 53.4, -6.3, 1000);
    at(b, 57.4, -6.3, 1000);
    run(&h, 2 * SEC);
    tune(a, 124650);
    tune(b, 132150);
    atc(ctr, 6, 124650, 53.4, -6.3);
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    m.u.atc_config.facility = 6;
    m.u.atc_config.range_nm = 400;
    m.u.atc_config.nfreq = 2;
    m.u.atc_config.freq_khz[0] = 124650;
    m.u.atc_config.freq_khz[1] = 132150;
    send_msg(ctr, &m);
    v2_msg_init(&m, V2_MSG_SITE_SET);
    m.u.site_set.count = 2;
    m.u.site_set.s[0].id = 1;
    m.u.site_set.s[0].ref = V2_SITE_AGL;
    m.u.site_set.s[0].lat_e7 = 534000000;
    m.u.site_set.s[0].lon_e7 = -63000000;
    m.u.site_set.s[0].height_ft = 100;
    m.u.site_set.s[1] = m.u.site_set.s[0];
    m.u.site_set.s[1].id = 2;
    m.u.site_set.s[1].lat_e7 = 574000000;
    send_msg(ctr, &m);
    radios(ctr, r, 2);
    run(&h, SEC);
    say(a, 1, 300 * MS);
    T_EQ_INT(b->nrec, 0);
    T_EQ_INT(got(ctr, a), (long long)a->frames_sent);
    r[0].group = r[1].group = 1;
    radios(ctr, r, 2);
    run(&h, SEC);
    forget(b);
    forget(ctr);
    forget(a);
    say(a, 1, 300 * MS);
    T_EQ_INT(got(b, a), (long long)a->frames_sent);
    T_ASSERT(b->nrec > 0 && b->rec[0].coupled);
    T_EQ_STR(b->talk[0].callsign, "EIN1"); /* the talker, not the station between them */
    T_EQ_INT(b->talk[0].freq_khz, 132150);
    T_EQ_INT(got(ctr, a), (long long)a->frames_sent);
    T_ASSERT(ctr->nrec > 0 && !ctr->rec[0].coupled);
    /* the controller itself reaches both */
    forget(a);
    forget(b);
    forget(ctr);
    say(ctr, 3, 300 * MS);
    T_EQ_INT(got(a, ctr), (long long)ctr->frames_sent);
    T_EQ_INT(got(b, ctr), (long long)ctr->frames_sent);
    /* a pilot has no sites */
    v2_msg_init(&m, V2_MSG_SITE_SET);
    send_msg(a, &m);
    run(&h, 500 * MS);
    T_EQ_INT(errors_of(a, V2_EC_NOT_AUTHORIZED), 1);
    vh_free(&h);
}

/* ---- the life of a transmission --------------------------------------------------------------------- */

static void near_two(vh *h, uint64_t seed, vcl **a, vcl **b)
{
    vh_init(h, seed);
    *a = vclient(h, "EIN1", V2_ROLE_PILOT);
    *b = vclient(h, "BAW2", V2_ROLE_PILOT);
    at(*a, 53.4, -6.3, 3000);
    at(*b, 53.6, -6.3, 3000);
    run(h, 2 * SEC);
    tune(*a, 122800);
    tune(*b, 122800);
    run(h, SEC);
}

static void test_retune(void)
{
    static vh h;
    vcl *a, *b, *c;
    size_t before;
    rdef two[2] = {{122800, RXTX, 0, NULL}, {118100, V2_RADIO_RX, 0, NULL}};
    T_CASE("voice: retuning while talking");
    near_two(&h, 5, &a, &b);
    c = vclient(&h, "DLH3", V2_ROLE_PILOT);
    at(c, 53.5, -6.3, 3000);
    run(&h, SEC);
    tune(c, 119000);
    run(&h, SEC);
    press(a, 1);
    run(&h, 300 * MS);
    T_ASSERT(b->nrec > 10);
    /* a radio that only listens: the client may keep gen, and nothing is cut */
    a->gen--;
    radios(a, two, 2);
    run(&h, 300 * MS);
    T_EQ_INT(b->ntalk, 1);
    T_ASSERT(b->nrec > 25);
    /* the transmitting one: over on the old channel, and on the new one with
     * the new gen only */
    before = a->frames_sent;
    tune(a, 119000); /* gen + 1; frames go on under it */
    run(&h, 300 * MS);
    T_EQ_INT(b->ntalk, 2);
    T_EQ_INT(b->ends_heard, 3);
    T_ASSERT(b->nrec <= before + 1);
    T_ASSERT(c->nrec > 10);
    release(a);
    run(&h, 300 * MS);
    T_EQ_INT(got(c, a), (long long)c->nrec);
    T_EQ_INT(got(b, a), (long long)b->nrec);
    T_EQ_INT(c->ntalk, 2);
    T_EQ_INT(c->talk[1].on, 0);
    /* a stale gen */
    forget(c);
    a->gen--;
    say(a, 1, 200 * MS);
    a->gen++;
    T_EQ_INT(c->nrec, 0);
    T_ASSERT(dropped(&h, V2SRV_VDROP_STALE) >= 10);
    vh_free(&h);
}

static void test_end(void)
{
    static vh h;
    vcl *a, *b;
    v2srv_stats st;
    uint16_t tx;
    T_CASE("voice: END lost, then a new transmission");
    near_two(&h, 6, &a, &b);
    a->no_end = 1;
    press(a, 1);
    run(&h, 300 * MS);
    release(a);
    run(&h, 300 * MS);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_transmitting, 1);
    T_EQ_INT(b->ends_heard, 0);
    run(&h, 400 * MS); /* 500 ms of silence ends it */
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_transmitting, 0);
    T_EQ_INT(st.voice_listeners, 0);
    T_EQ_INT(b->ends_heard, 3);
    T_EQ_INT(b->ntalk, 2);
    tx = b->talk[0].tx;
    a->no_end = 0;
    say(a, 1, 200 * MS);
    T_EQ_INT(b->ntalk, 4);
    T_ASSERT(b->talk[2].tx != tx);
    T_EQ_INT(got(b, a), (long long)a->frames_sent);
    T_CASE("voice: the key again right after END");
    forget(a);
    forget(b);
    press(a, 1);
    run(&h, 200 * MS);
    a->down = 0;
    a->ends = 1; /* one END, and down again 20 ms later */
    run(&h, 20 * MS);
    press(a, 1);
    run(&h, 200 * MS);
    release(a);
    run(&h, 300 * MS);
    T_EQ_INT(got(b, a), (long long)a->frames_sent);
    T_EQ_INT(b->ntalk, 4);
    T_CASE("voice: the talker goes");
    forget(b);
    press(a, 1);
    run(&h, 200 * MS);
    v2c_stop(a->c, sim_node_now(a->n));
    run(&h, 300 * MS);
    T_EQ_INT(b->ntalk, 2);
    T_EQ_INT(b->talk[1].on, 0);
    T_EQ_INT(b->ends_heard, 3);
    vh_free(&h);
}

static void test_limit(void)
{
    static vh h;
    vcl *a, *b;
    size_t n;
    T_CASE("voice: a transmission takes 60 s at most");
    near_two(&h, 7, &a, &b);
    press(a, 1);
    run(&h, 59 * SEC);
    T_EQ_INT(b->ends_heard, 0);
    run(&h, 3 * SEC);
    T_EQ_INT(b->ends_heard, 3);
    T_EQ_INT(last_state(a), V2_VOICE_CUT);
    n = b->nrec;
    T_ASSERT(n >= 2999 && n <= 3001);
    run(&h, SEC);
    T_EQ_INT(b->nrec, (long long)n);
    release(a);
    run(&h, 300 * MS);
    T_EQ_INT(last_state(a), V2_VOICE_READY);
    forget(b);
    forget(a);
    say(a, 1, 200 * MS);
    T_EQ_INT(got(b, a), (long long)a->frames_sent);
    vh_free(&h);
}

static void test_flood(void)
{
    static vh h;
    vcl *a, *b;
    unsigned long long was, n;
    int i;
    T_CASE("voice: a flood");
    near_two(&h, 8, &a, &b);
    a->every = 2 * MS; /* 500 a second */
    press(a, 1);
    run(&h, 2 * SEC);
    release(a);
    run(&h, 300 * MS);
    T_ASSERT(b->nrec >= 135 && b->nrec <= 150); /* 60 a second and the burst */
    T_ASSERT(dropped(&h, V2SRV_VDROP_RATE) > 800);
    T_EQ_INT(got(b, a), (long long)b->nrec);
    T_ASSERT(b->online && a->online && a->offline == 0);
    a->every = 20 * MS;
    T_CASE("voice: what a stall held back is no flood");
    for (i = 0; i < 2; i++) { /* 400 ms of sound at once, to a server or by one that stood still */
        run(&h, SEC);
        forget(b);
        was = dropped(&h, V2SRV_VDROP_RATE);
        n = a->frames_sent;
        press(a, 1);
        a->every = 20 * MS / 20;
        run(&h, 20 * MS);
        a->every = 20 * MS;
        a->next_frame = sim_node_now(a->n) + 20 * MS;
        run(&h, SEC);
        release(a);
        run(&h, 300 * MS);
        T_ASSERT(a->frames_sent - n >= 65);
        T_EQ_INT(got(b, a), (long long)(a->frames_sent - n));
        T_EQ_INT(dropped(&h, V2SRV_VDROP_RATE), (long long)was);
    }
    T_CASE("voice: bytes that are no frame of a radio");
    run(&h, SEC);
    for (a->junk = 1; a->junk <= 3; a->junk++) {
        forget(b);
        was = dropped(&h, V2SRV_VDROP_MALFORMED);
        say(a, 1, 200 * MS);
        T_EQ_INT(b->nrec + b->ntalk, 0);
        T_ASSERT(dropped(&h, V2SRV_VDROP_MALFORMED) >= was + 9);
    }
    a->junk = 0;
    forget(b);
    forget(a);
    say(a, 1, 200 * MS);
    T_EQ_INT(got(b, a), (long long)a->frames_sent);
    T_EQ_INT(a->offline, 0);
    vh_free(&h);
}

static void quiet_message(v2s_sess *s, const v2_msg *m)
{
    (void)s;
    (void)m;
}

static void quiet_closed(v2s_sess *s, const char *why)
{
    (void)s;
    (void)why;
}

static const v2s_virtual quiet_ops = {quiet_message, quiet_closed};

static void test_mute(void)
{
    static vh h;
    static v2_msg m;
    vcl *a, *b, *sup;
    size_t n;
    T_CASE("voice: a supervisor mutes an account");
    near_two(&h, 9, &a, &b);
    sup = vclient(&h, "SUP", V2_ROLE_OBSERVER);
    run(&h, SEC);
    v2_msg_init(&m, V2_MSG_VOICE_MUTE); /* not everybody may */
    m.u.voice_mute.session = a->session;
    m.u.voice_mute.minutes = 2;
    m.u.voice_mute.reason = slice_cstr("Music on the frequency");
    send_msg(b, &m);
    press(a, 1);
    run(&h, 300 * MS);
    T_EQ_INT(errors_of(b, V2_EC_NOT_AUTHORIZED), 1);
    T_ASSERT(b->nrec > 10);
    send_msg(sup, &m);
    run(&h, 100 * MS);
    n = b->nrec;
    run(&h, 500 * MS);
    T_EQ_INT(b->nrec, (long long)n); /* in the middle of a word */
    T_EQ_INT(b->ends_heard, 3);
    T_EQ_INT(b->ntalk, 2);
    T_EQ_INT(last_state(a), V2_VOICE_MUTED);
    T_ASSERT(a->st[a->nst - 1].seconds > 110 && a->st[a->nst - 1].seconds <= 120);
    T_ASSERT(strstr(a->notice, "Music on the frequency") != NULL);
    T_ASSERT(dropped(&h, V2SRV_VDROP_MUTED) > 10);
    release(a);
    /* it goes on hearing */
    forget(b);
    say(b, 1, 200 * MS);
    T_EQ_INT(got(a, b), (long long)b->frames_sent);
    /* a new login of the account is muted too */
    v2c_stop(a->c, sim_node_now(a->n));
    run(&h, SEC);
    h.cid = 1001 + a->idx;
    a = vclient(&h, "EIN1", V2_ROLE_PILOT);
    h.cid = 0;
    at(a, 53.4, -6.3, 3000);
    run(&h, 2 * SEC);
    T_ASSERT(a->online);
    T_EQ_INT(last_state(a), V2_VOICE_MUTED);
    /* lifted */
    m.u.voice_mute.session = a->session;
    m.u.voice_mute.minutes = 0;
    m.u.voice_mute.reason = slice_make(NULL, 0);
    send_msg(sup, &m);
    tune(a, 122800);
    run(&h, SEC);
    T_EQ_INT(last_state(a), V2_VOICE_READY);
    forget(b);
    say(a, 1, 200 * MS);
    T_EQ_INT(got(b, a), (long long)a->frames_sent);
    /* and one that runs out */
    m.u.voice_mute.minutes = 1;
    send_msg(sup, &m);
    run(&h, SEC);
    T_EQ_INT(last_state(a), V2_VOICE_MUTED);
    run(&h, 62 * SEC);
    T_EQ_INT(last_state(a), V2_VOICE_READY);
    /* nobody can mute the training aircraft of a sweatbox: nothing speaks there, and the account behind it is nobody's */
    {
        world_info in;
        v2s_sess *t;
        memset(&in, 0, sizeof in);
        in.kind = V2_ROLE_PILOT;
        snprintf(in.label, sizeof in.label, "SIM1");
        t = v2s_virtual_open(h.v, &quiet_ops, &h, &in);
        T_ASSERT(t != NULL && t->voice == NULL);
        n = (size_t)errors_of(sup, V2_EC_NOT_AUTHORIZED);
        m.u.voice_mute.session = t != NULL ? t->id : 0;
        send_msg(sup, &m);
        run(&h, SEC);
        T_EQ_INT(errors_of(sup, V2_EC_NOT_AUTHORIZED), (long long)n + 1);
        forget(b);
        n = a->frames_sent;
        say(a, 1, 200 * MS);
        T_EQ_INT(got(b, a), (long long)(a->frames_sent - n)); /* and voice goes on beside it */
        if (t != NULL)
            v2s_virtual_close(t, V2_UNBIND_LOGOFF, "done");
        run(&h, SEC);
    }
    m.u.voice_mute.session = 0x1234567;
    send_msg(sup, &m);
    run(&h, SEC);
    T_EQ_INT(errors_of(sup, V2_EC_NO_SUCH_SESSION), 1);
    vh_free(&h);
}

static void test_keying(void)
{
    static vh h;
    vcl *a, *b, *c;
    v2srv_stats was, st;
    int i;
    T_CASE("voice: a key that flutters");
    near_two(&h, 16, &a, &b);
    v2srv_get_stats(h.v, &was);
    for (i = 0; i < 50; i++) { /* 4 s */
        press(a, 1);
        run(&h, 40 * MS);
        release(a);
        a->ends = 1;
        run(&h, 40 * MS);
    }
    run(&h, 400 * MS);
    v2srv_get_stats(h.v, &st);
    T_ASSERT(st.voice_transmissions - was.voice_transmissions >= 16);
    T_ASSERT(st.voice_transmissions - was.voice_transmissions <= 20); /* 8, and one each 400 ms */
    T_EQ_INT(st.voice_transmitting, 0);
    run(&h, 4 * SEC);
    forget(a);
    forget(b);
    say(a, 1, 200 * MS);
    T_EQ_INT(got(b, a), (long long)a->frames_sent);
    T_CASE("voice: a knob that is turned fast");
    for (i = 0; i < 60; i++) {
        tune(b, 118000 + 25u * (uint32_t)i);
        run(&h, 10 * MS);
    }
    tune(b, 133300);
    tune(a, 133300);
    run(&h, 300 * MS); /* one setting in 200 ms: the last one counts */
    forget(b);
    forget(a);
    say(a, 1, 300 * MS);
    T_EQ_INT(got(b, a), (long long)a->frames_sent);
    T_EQ_INT(b->nerrors, 0);
    T_CASE("voice: an aircraft that is suddenly here");
    c = vclient(&h, "DLH3", V2_ROLE_PILOT);
    at(c, 10.0, 100.0, 10000);
    run(&h, SEC);
    tune(c, 133300);
    run(&h, SEC);
    press(a, 1);
    run(&h, 200 * MS);
    T_EQ_INT(c->nrec, 0);
    at(c, 53.5, -6.3, 3000);
    { /* nobody sees it, so its client reports only every 10 s; from then on at once */
        const v2_motion *m;
        for (i = 0; i < 300; i++) {
            run(&h, 50 * MS);
            m = world_latest(h.v->wd, v2s_find(h.v, c->session)->slot);
            if (m != NULL && m->lat == ang_lat(53.5))
                break;
        }
        T_ASSERT(i < 300);
    }
    run(&h, 200 * MS);
    T_ASSERT(c->nrec > 5);
    release(a);
    run(&h, 300 * MS);
    T_ASSERT(got(c, a) > 5);
    vh_free(&h);
}

static void test_reconnect(void)
{
    static vh h;
    vcl *a, *b;
    v2srv_stats st;
    int i;
    T_CASE("voice: a connection lost in mid-word, and resumed");
    near_two(&h, 17, &a, &b);
    press(a, 1);
    run(&h, 300 * MS);
    a->n->out.down = 1;
    a->n->in_down = 1;
    run(&h, 800 * MS);
    T_EQ_INT(b->ends_heard, 3); /* it fell silent */
    T_EQ_INT(b->ntalk, 2);
    a->down = 0;
    run(&h, 12 * SEC);
    a->n->out.down = 0;
    a->n->in_down = 0;
    for (i = 0; i < 100 && a->online < 2; i++)
        run(&h, 100 * MS);
    T_EQ_INT(a->online, 2);
    run(&h, SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_sessions, 2);
    T_ASSERT(last_state(a) == V2_VOICE_READY || last_state(a) == V2_VOICE_RECEIVE_ONLY);
    /* the server knows nothing of its radios until the client says it again */
    forget(b);
    say(a, 1, 200 * MS);
    T_EQ_INT(b->nrec, 0);
    tune(a, 122800);
    run(&h, SEC);
    T_EQ_INT(last_state(a), V2_VOICE_READY);
    forget(a);
    say(a, 1, 200 * MS);
    T_EQ_INT(got(b, a), (long long)a->frames_sent);
    say(b, 1, 200 * MS);
    T_ASSERT(got(a, b) > 5);
    vh_free(&h);
}

/* ---- the way out ------------------------------------------------------------------------------------------ */

static void test_copies(void)
{
    static vh h;
    vcl *a, *b, *c;
    size_t n;
    T_CASE("voice: copies for the listener that loses packets");
    near_two(&h, 10, &a, &b);
    c = vclient(&h, "DLH3", V2_ROLE_PILOT);
    at(c, 53.5, -6.3, 3000);
    run(&h, SEC);
    tune(c, 122800);
    b->lose = 0.08;
    run(&h, SEC);
    press(a, 1);
    run(&h, 20 * SEC);
    T_ASSERT(b->twos > 200);
    T_EQ_INT(c->twos, 0);
    n = b->nrec;
    b->twos = 0;
    a->frames_sent = 0;
    run(&h, 20 * SEC); /* now nearly nothing is missing: 0.6 % instead of 8 % */
    T_ASSERT(b->nrec - n > a->frames_sent - a->frames_sent / 50u);
    T_ASSERT(b->twos > a->frames_sent * 4u / 5u);
    b->lose = 0;
    run(&h, 15 * SEC);
    b->twos = 0;
    run(&h, SEC);
    T_EQ_INT(b->twos, 0); /* and off again */
    release(a);
    run(&h, 300 * MS);
    T_ASSERT(got(b, a) > 0);
    T_EQ_INT(got(c, a), (long long)c->nrec);
    T_CASE("voice: copies from the talker");
    forget(a);
    forget(b);
    forget(c);
    a->copies = 1;
    say(a, 1, SEC);
    T_EQ_INT(got(b, a), (long long)a->frames_sent);
    T_EQ_INT(b->twos, 0); /* they are for the server's way, not for the listeners' */
    vh_free(&h);
}

static void test_old_client(void)
{
    static vh h;
    static v2_msg m;
    vcl *a, *b, *old;
    v2srv_stats st;
    T_CASE("voice: a client without it notices nothing");
    near_two(&h, 11, &a, &b);
    old = client(&h, "RYR4", V2_ROLE_PILOT, V2C_CAPS);
    at(old, 53.5, -6.3, 3000);
    run(&h, 2 * SEC);
    T_EQ_INT(old->nst, 0);
    say(a, 1, 500 * MS);
    T_EQ_INT(got(b, a), (long long)a->frames_sent);
    T_EQ_INT(old->ntalk + old->nrec, 0);
    T_EQ_INT(old->nst, 0);
    T_ASSERT(old->online && old->offline == 0);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_sessions, 2);
    v2_msg_init(&m, V2_MSG_RADIO_SET);
    T_EQ_INT(v2c_send_msg(old->c, &m), 0); /* the client core would not */
    run(&h, SEC);
    T_EQ_INT(errors_of(old, V2_EC_UNKNOWN_MESSAGE), 1);
    T_EQ_INT(old->offline, 0);
    vh_free(&h);
    T_CASE("voice: switched off");
    vh_config(&h, 11);
    h.cfg.voice = 0;
    vh_start(&h);
    a = vclient(&h, "EIN1", V2_ROLE_PILOT);
    at(a, 53.4, -6.3, 3000);
    run(&h, 2 * SEC);
    T_ASSERT(a->online);
    T_EQ_INT(a->nst, 0);
    T_ASSERT(!tp_conn_can_voice(a->c->conn));
    v2_msg_init(&m, V2_MSG_RADIO_SET);
    T_EQ_INT(v2c_send_msg(a->c, &m), 0);
    run(&h, SEC);
    T_EQ_INT(errors_of(a, V2_EC_UNKNOWN_MESSAGE), 1);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice, 0);
    vh_free(&h);
}

/* A frame as a client of any kind may send it: past the client core, which
 * knows better. */
static void raw_frame(vcl *t, uint16_t seq)
{
    uint8_t body[V2_VOICE_UP_MAX], f[V2_VOICE_FRAME_MAX];
    v2_voice_audio a;
    size_t n;
    memset(&a, 0, sizeof a);
    a.n = 1;
    a.seq = seq;
    a.frame[0] = slice_make((const char *)f, mkframe(t->idx, seq, f));
    n = v2_voice_up_encode(body, sizeof body, t->gen, 1, &a);
    T_ASSERT(n > 0);
    voice_send(t, body, n, sim_node_now(t->n));
}

/* The server's connection to a client: as long as it is there, frames get
 * to the voice code. */
static v2s_sess *server_side(vh *h, uint64_t session)
{
    v2s_sess *s;
    for (s = h->v->all; s != NULL; s = s->all_next)
        if (s->id == session)
            return s;
    return NULL;
}

static void test_no_session(void)
{
    static vh h;
    vcl *a, *b, *late, *old;
    v2srv_stats st, was;
    v2s_sess *s;
    tp_voice_rx rx;
    uint8_t body[V2_VOICE_UP_MAX], f[V2_VOICE_FRAME_MAX];
    v2_voice_audio au;
    uint16_t i;
    int early = 0;
    T_CASE("voice: a frame before the login is through");
    near_two(&h, 23, &a, &b);
    late = vclient(&h, "RYR9", V2_ROLE_PILOT);
    late->n->out.delay_us = 20 * MS;
    at(late, 53.42, -6.2, 3000);
    v2srv_get_stats(h.v, &was);
    for (i = 0; i < 4000 && !late->online; i++) {
        run(&h, MS / 4);
        if (late->online || late->c->conn == NULL || !tp_conn_set_caps(late->c->conn, V2_CAP_VOICE, V2_CAP_VOICE))
            continue; /* (our own client waits for SERVER_INFO) */
        raw_frame(late, i);
        early++;
    }
    T_ASSERT(late->online);
    T_ASSERT(early > 0); /* the connection was up, the login was not */
    run(&h, 500 * MS);
    v2srv_get_stats(h.v, &st);
    T_ASSERT(st.voice_dropped[V2SRV_VDROP_STALE] > was.voice_dropped[V2SRV_VDROP_STALE]);
    T_EQ_INT(st.voice_transmissions, was.voice_transmissions);
    T_EQ_INT(b->nrec + b->ntalk, 0);
    tune(late, 122800); /* and it is none the worse for it */
    run(&h, SEC);
    late->seq = 30000;
    say(late, 1, 200 * MS);
    T_EQ_INT(got(b, late), (long long)late->frames_sent);

    T_CASE("voice: a frame from a session without the capability");
    old = vclient(&h, "RYR4", V2_ROLE_PILOT);
    old->c->cfg.caps &= ~V2_CAP_VOICE; /* CLIENT_INFO is still to come */
    at(old, 53.42, -6.25, 3000);
    run(&h, 2 * SEC);
    T_ASSERT(old->online);
    T_EQ_INT(old->nst, 0);
    forget(b);
    v2srv_get_stats(h.v, &was);
    T_ASSERT(tp_conn_set_caps(old->c->conn, V2_CAP_VOICE, V2_CAP_VOICE));
    raw_frame(old, 1); /* the transport hands it on: whose it is, voice.c looks at */
    run(&h, 100 * MS);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_dropped[V2SRV_VDROP_STALE], was.voice_dropped[V2SRV_VDROP_STALE] + 1);
    T_EQ_INT(st.voice_transmissions, was.voice_transmissions);
    T_EQ_INT(b->nrec + b->ntalk, 0);
    T_ASSERT(old->online && old->offline == 0);

    T_CASE("voice: frames after the log-off");
    memset(&au, 0, sizeof au);
    memset(&rx, 0, sizeof rx);
    au.n = 1;
    au.frame[0] = slice_make((const char *)f, mkframe(a->idx, 2, f));
    rx.type = V2_DGRAM_VOICE;
    rx.data = body;
    press(a, 1);
    run(&h, 300 * MS);
    T_ASSERT(b->nrec > 5);
    s = server_side(&h, a->session);
    T_ASSERT(s != NULL && s->voice != NULL);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_transmitting, 1);
    a->down = 0;
    a->ends = 0;
    v2s_close(s, V2_UNBIND_LOGOFF, "logoff"); /* what LOGOFF does; the connection goes a little later */
    T_ASSERT(s->state == VS_CLOSING && s->conn != NULL);
    b->nrec = 0;
    v2srv_get_stats(h.v, &was);
    rx.user = s;
    for (i = 0; i < 5; i++) {
        au.seq = (uint16_t)(a->seq + i);
        rx.len = v2_voice_up_encode(body, sizeof body, a->gen, 1, &au);
        v2s_voice_frame(h.v, &rx);
    }
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_dropped[V2SRV_VDROP_STALE], was.voice_dropped[V2SRV_VDROP_STALE] + 5);
    T_EQ_INT(st.voice_transmissions, was.voice_transmissions);
    run(&h, 2 * SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_transmitting, 0);
    T_EQ_INT(b->talk[b->ntalk - 1].on, 0);
    T_EQ_INT(b->nrec, 0);
    /* the same over the network: LOGOFF, and frames right behind it */
    say(late, 1, 200 * MS);
    T_ASSERT(b->nrec > 5);
    forget(b);
    v2srv_get_stats(h.v, &was);
    v2c_stop(late->c, sim_node_now(late->n));
    for (i = 0; i < 40; i++) {
        run(&h, 5 * MS);
        if (late->c->conn != NULL && i > 5)
            raw_frame(late, (uint16_t)(late->seq + 1u + i));
    }
    run(&h, 2 * SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_transmissions, was.voice_transmissions);
    T_EQ_INT(st.voice_sessions, 2); /* b, and a: its client has come back. old has no voice */
    T_EQ_INT(b->nrec, 0);
    vh_free(&h);
}

/* Frames that lay in this server until they were no use any more are not
 * sent; frames that were late on their way here are. */
static void test_old_frames(void)
{
    static vh h;
    vcl *a, *b;
    v2s_sess *s;
    tp_voice_rx rx;
    uint8_t body[V2_VOICE_UP_MAX], f[V2_VOICE_FRAME_MAX];
    v2_voice_audio au;
    unsigned i, stall;
    for (stall = 0; stall < 2; stall++) {
        size_t n, was;
        T_CASE(stall ? "voice: frames that lay here for 160 ms" : "voice: frames that came 160 ms late");
        near_two(&h, 32, &a, &b);
        press(a, 1);
        run(&h, SEC);
        T_ASSERT(b->nrec > 45);
        a->down = 0; /* the next eight are given to the server by hand, all at once */
        s = server_side(&h, a->session);
        T_ASSERT(s != NULL);
        run(&h, 5 * MS); /* the last of its own goes out */
        h.stall = (int)stall;
        run(&h, 160 * MS);
        n = b->nrec;
        memset(&rx, 0, sizeof rx);
        rx.type = V2_DGRAM_VOICE;
        rx.data = body;
        rx.user = s;
        memset(&au, 0, sizeof au);
        au.n = 1;
        for (i = 0; i < 8; i++) {
            au.seq = (uint16_t)(a->seq + i);
            au.frame[0] = slice_make((const char *)f, mkframe(a->idx, au.seq, f));
            rx.len = v2_voice_up_encode(body, sizeof body, a->gen, 1, &au);
            v2s_voice_frame(h.v, &rx);
        }
        h.stall = 0;
        run(&h, 100 * MS);
        was = b->nrec - n;
        if (stall) {
            T_ASSERT(was >= 3 && was <= 4); /* 60 ms of them */
            T_EQ_INT(dropped(&h, V2SRV_VDROP_OLD), (long long)(8 - was));
        } else {
            T_EQ_INT(was, 8);
            T_EQ_INT(dropped(&h, V2SRV_VDROP_OLD), 0);
        }
        T_EQ_INT(b->nrec ? b->rec[b->nrec - 1].seq : 0, a->seq + 7);
        T_ASSERT(got(b, a) > 45); /* and all of it is what was said */
        vh_free(&h);
    }
}

/* ---- recordings --------------------------------------------------------------------------------------------- */

static uint8_t put_part(vcl *t, uint8_t k, uint32_t khz, const buf *rec, size_t off, size_t n)
{
    static v2_msg m;
    v2_msg_init(&m, V2_MSG_LOOP_PUT);
    m.u.loop_put.loop = k;
    m.u.loop_put.freq_khz = khz;
    m.u.loop_put.total = (uint32_t)rec->len;
    m.u.loop_put.offset = (uint32_t)off;
    m.u.loop_put.data = slice_make((const char *)rec->p + off, n);
    send_msg(t, &m);
    return 0;
}

static void put_all(vcl *t, uint8_t k, uint32_t khz, const buf *rec)
{
    size_t off, n;
    for (off = 0; off < rec->len; off += n) {
        n = rec->len - off < 1000 ? rec->len - off : 1000;
        put_part(t, k, khz, rec, off, n);
    }
}

static void test_loop(void)
{
    static vh h;
    static v2_msg m;
    vcl *a, *b, *app;
    buf rec;
    unsigned i;
    v2srv_stats st;
    size_t first;
    T_CASE("voice: an ATIS recording");
    near_two(&h, 12, &a, &b);
    app = vclient(&h, "EIDW_APP", V2_ROLE_ATC);
    run(&h, SEC);
    atc(app, 5, 121100, 53.42, -6.27);
    run(&h, SEC);
    buf_init(&rec, 65536);
    for (i = 0; i < 100; i++) { /* two seconds */
        uint8_t f[V2_VOICE_FRAME_MAX];
        size_t n = mkframe(77, (uint16_t)i, f);
        T_EQ_INT(v2_voice_rec_put(&rec, slice_make((const char *)f, n)), 0);
    }
    tune(b, 124525);
    put_all(app, 0, 124525, &rec);
    run(&h, 1500 * MS);
    T_EQ_INT(app->nerrors, 0);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_recordings, 1);
    T_EQ_INT(st.voice_recording_bytes, (long long)rec.len);
    T_ASSERT(b->nrec > 50 && b->nrec < 100);
    T_EQ_STR(b->talk[0].callsign, "EIDW_APP");
    run(&h, 12 * SEC); /* 2 s and a pause of 2.5 s each time */
    T_ASSERT(b->ntalk >= 5);
    first = b->talk[2].nheard;
    T_ASSERT(first >= 100 && first <= 101); /* the name comes behind the first frame */
    for (i = 0; i < 200; i++) { /* the same bytes, once more, and every one */
        uint8_t f[V2_VOICE_FRAME_MAX];
        size_t n = mkframe(77, (uint16_t)(i % 100u), f);
        T_ASSERT(b->rec[i].len == n && memcmp(b->rec[i].b, f, n) == 0);
    }
    T_ASSERT(b->talk[2].tx != b->talk[0].tx);
    T_ASSERT(b->rec[100].at - b->rec[99].at > 2 * SEC && b->rec[100].at - b->rec[99].at < 3 * SEC);
    /* the talk of the controller itself goes on beside it */
    tune(a, 121100);
    tune(app, 121100);
    run(&h, SEC);
    forget(a);
    say(app, 1, 300 * MS);
    T_EQ_INT(got(a, app), (long long)app->frames_sent);
    T_CASE("voice: recordings refused");
    put_all(a, 0, 124525, &rec); /* a pilot */
    run(&h, SEC);
    T_ASSERT(errors_of(a, V2_EC_NOT_AUTHORIZED) >= 1);
    put_all(app, 1, 121500, &rec);
    run(&h, SEC);
    T_ASSERT(errors_of(app, V2_EC_NOT_AUTHORIZED) >= 1);
    put_part(app, 1, 124525, &rec, 500, 100); /* not from the beginning */
    run(&h, SEC);
    T_EQ_INT(errors_of(app, V2_EC_SYNTAX), 1);
    {
        buf bad;
        uint8_t f[2u + V2_VOICE_FRAME_MAX + 1u] = {0x7c, 1, 2, 3}; /* stereo */
        buf_init(&bad, 4096);
        buf_put(&bad, rec.p, 4096u - 1000u > rec.len ? rec.len : 0u); /* good ones before it */
        T_EQ_INT(v2_voice_rec_put(&bad, slice_make((const char *)f, 4)), 0);
        put_all(app, 1, 124525, &bad);
        run(&h, SEC);
        T_EQ_INT(errors_of(app, V2_EC_SYNTAX), 2);
        /* one packet of 161 bytes: the encoder does not write it */
        buf_reset(&bad);
        memset(f, 0x11, sizeof f);
        f[0] = 0x78;
        T_EQ_INT(v2_voice_rec_put(&bad, slice_make((const char *)f, V2_VOICE_FRAME_MAX)), 0);
        f[0] = 0xa1; /* 161 as a varint */
        f[1] = 0x01;
        f[2] = 0x78;
        buf_put(&bad, f, sizeof f);
        T_EQ_INT(bad.err, 0);
        put_all(app, 1, 124525, &bad);
        run(&h, SEC);
        T_EQ_INT(errors_of(app, V2_EC_SYNTAX), 3);
        T_EQ_INT(app->offline, 0);
        buf_free(&bad);
    }
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_recordings, 1);
    T_EQ_INT(st.voice_recording_bytes, (long long)rec.len);
    T_CASE("voice: a recording dropped, and one whose controller goes");
    v2_msg_init(&m, V2_MSG_LOOP_DROP);
    send_msg(app, &m);
    run(&h, SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_recordings, 0);
    T_EQ_INT(st.voice_recording_bytes, 0);
    T_EQ_INT(b->talk[b->ntalk - 1u].on, 0);
    put_all(app, 3, 124525, &rec);
    run(&h, SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_recordings, 1);
    T_EQ_INT(b->talk[b->ntalk - 1u].on, 1);
    v2c_stop(app->c, sim_node_now(app->n));
    run(&h, SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_recordings, 0);
    T_EQ_INT(st.voice_recording_bytes, 0);
    T_EQ_INT(st.voice_transmitting, 0);
    T_EQ_INT(b->talk[b->ntalk - 1u].on, 0);
    vh_free(&h);
    T_CASE("voice: no room for recordings");
    vh_config(&h, 12);
    h.cfg.voice_loop_bytes = rec.len - 1u;
    vh_start(&h);
    app = vclient(&h, "EIDW_APP", V2_ROLE_ATC);
    run(&h, 2 * SEC);
    put_part(app, 0, 124525, &rec, 0, 1000);
    run(&h, SEC);
    T_EQ_INT(errors_of(app, V2_EC_SERVER_FULL), 1);
    vh_free(&h);
    buf_free(&rec);
}

/* The last thing other edges were told of what a session repeats. */
static size_t coupled_radios;
static unsigned couple_calls;
static void see_couple(void *ud, uint64_t session, const v2srv_voice_radio *r, size_t n)
{
    couple_calls++;
    (void)ud;
    (void)session;
    (void)r;
    coupled_radios = n;
}

/* A mute is for all that goes out under the account: what its radios repeat
 * and its recordings too, not only what it says itself. */
static void test_mute_all(void)
{
    static vh h;
    static v2_msg m;
    vcl *a, *b, *c, *ctr, *sup;
    rdef r[2] = {{124650, RXTX, 1, NULL}, {132150, RXTX, 1, NULL}};
    v2srv_stats st;
    buf rec;
    unsigned i;
    size_t nb, nc, nctr;
    uint64_t at_us;
    T_CASE("voice: a mute covers coupled radios and recordings");
    vh_config(&h, 31);
    h.cfg.hooks.voice_couple = see_couple;
    vh_start(&h);
    a = vclient(&h, "EIN1", V2_ROLE_PILOT);
    b = vclient(&h, "BAW2", V2_ROLE_PILOT);
    c = vclient(&h, "DLH3", V2_ROLE_PILOT);
    ctr = vclient(&h, "EIDW_CTR", V2_ROLE_ATC);
    sup = vclient(&h, "SUP", V2_ROLE_OBSERVER);
    at(a, 53.4, -6.3, 3000);
    at(b, 53.5, -6.3, 3000);
    at(c, 53.6, -6.3, 3000);
    run(&h, 2 * SEC);
    tune(a, 124650);
    tune(b, 132150);
    tune(c, 125100);
    v2_msg_init(&m, V2_MSG_VIS_CENTER);
    m.u.vis_center.lat_e7 = 534200000;
    m.u.vis_center.lon_e7 = -62700000;
    send_msg(ctr, &m);
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    m.u.atc_config.facility = 6;
    m.u.atc_config.range_nm = 400;
    m.u.atc_config.nfreq = 2;
    m.u.atc_config.freq_khz[0] = 124650;
    m.u.atc_config.freq_khz[1] = 132150;
    send_msg(ctr, &m);
    radios(ctr, r, 2);
    run(&h, SEC);
    buf_init(&rec, 65536);
    for (i = 0; i < 200; i++) { /* four seconds */
        uint8_t f[V2_VOICE_FRAME_MAX];
        size_t n = mkframe(77, (uint16_t)i, f);
        T_EQ_INT(v2_voice_rec_put(&rec, slice_make((const char *)f, n)), 0);
    }
    put_all(ctr, 0, 125100, &rec);
    run(&h, 500 * MS);
    press(a, 1);
    run(&h, 500 * MS);
    T_ASSERT(b->nrec > 20 && b->rec[0].coupled);
    T_ASSERT(c->nrec > 20);
    T_EQ_INT(coupled_radios, 2);
    v2_msg_init(&m, V2_MSG_VOICE_MUTE);
    m.u.voice_mute.session = ctr->session;
    m.u.voice_mute.minutes = 5;
    send_msg(sup, &m);
    run(&h, 50 * MS); /* at once, and in the middle of both */
    T_EQ_INT(last_state(ctr), V2_VOICE_MUTED);
    T_EQ_INT(coupled_radios, 0);
    T_EQ_INT(b->ntalk, 2);
    T_EQ_INT(c->ntalk, 2);
    T_EQ_INT(c->ends_heard, 3);
    nb = b->nrec;
    nc = c->nrec;
    nctr = ctr->nrec;
    run(&h, 8 * SEC);
    T_EQ_INT(b->nrec, (long long)nb);
    T_EQ_INT(c->nrec, (long long)nc);
    T_EQ_INT(b->nnow + c->nnow, 0);
    T_ASSERT(ctr->nrec >= nctr + 399); /* it goes on hearing */
    radios(ctr, r, 2);                 /* and does not get round it with its radios */
    run(&h, SEC);
    T_EQ_INT(b->nrec, (long long)nb);
    T_EQ_INT(coupled_radios, 0);
    m.u.voice_mute.minutes = 0;
    send_msg(sup, &m);
    run(&h, 100 * MS); /* and back: in the middle of what a says */
    T_ASSERT(b->nrec > nb && b->rec[b->nrec - 1].coupled);
    T_ASSERT(c->nrec > nc);
    T_EQ_INT(coupled_radios, 2);
    release(a);
    run(&h, 5 * SEC);
    /* one that runs out: at its minute, not at the next look at everybody */
    m.u.voice_mute.minutes = 1;
    at_us = h.sm.now;
    send_msg(sup, &m);
    run(&h, 59 * SEC);
    press(a, 1);
    forget(b);
    forget(c);
    run(&h, 3 * SEC);
    release(a);
    run(&h, 500 * MS);
    T_ASSERT(b->nrec > 50 && c->nrec > 50);
    T_ASSERT(b->nrec > 0 && b->rec[0].at > at_us + 60 * SEC && b->rec[0].at < at_us + 60 * SEC + 100 * MS);
    T_ASSERT(c->nrec > 0 && c->rec[0].at > at_us + 60 * SEC && c->rec[0].at < at_us + 60 * SEC + 100 * MS);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_recordings, 1);
    buf_free(&rec);
    vh_free(&h);
}

static struct {
    int cid;
    uint32_t left_ms;
    unsigned calls;
} decided;
static void see_mute(void *ud, int cid, uint32_t left_ms)
{
    (void)ud;
    decided.cid = cid;
    decided.left_ms = left_ms;
    decided.calls++;
}

static void mute_in(vh *h, int cid, uint32_t left_ms)
{
    v2srv_voice_muted m[2];
    m[0].cid = 4711; /* nobody here */
    m[0].left_ms = 60000;
    m[1].cid = cid;
    m[1].left_ms = left_ms;
    v2srv_voice_mutes_in(h->v, m, 2);
}

/* What supervisors decided on other edges. */
static void test_mute_edges(void)
{
    static vh h;
    static v2_msg m;
    vcl *a, *b, *ctr, *sup;
    rdef r[2] = {{124650, RXTX, 1, NULL}, {132150, RXTX, 1, NULL}};
    size_t nb, nst;
    unsigned calls;
    int cid, i;
    T_CASE("voice: a mute from another edge");
    vh_config(&h, 41);
    h.cfg.hooks.voice_couple = see_couple;
    h.cfg.hooks.voice_mute = see_mute;
    memset(&decided, 0, sizeof decided);
    vh_start(&h);
    a = vclient(&h, "EIN1", V2_ROLE_PILOT);
    b = vclient(&h, "BAW2", V2_ROLE_PILOT);
    ctr = vclient(&h, "EIDW_CTR", V2_ROLE_ATC);
    sup = vclient(&h, "SUP", V2_ROLE_OBSERVER);
    at(a, 53.4, -6.3, 3000);
    at(b, 53.5, -6.3, 3000);
    run(&h, 2 * SEC);
    tune(a, 124650);
    tune(b, 132150);
    v2_msg_init(&m, V2_MSG_VIS_CENTER);
    m.u.vis_center.lat_e7 = 534200000;
    m.u.vis_center.lon_e7 = -62700000;
    send_msg(ctr, &m);
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    m.u.atc_config.facility = 6;
    m.u.atc_config.range_nm = 400;
    m.u.atc_config.nfreq = 2;
    m.u.atc_config.freq_khz[0] = 124650;
    m.u.atc_config.freq_khz[1] = 132150;
    send_msg(ctr, &m);
    radios(ctr, r, 2);
    run(&h, SEC);
    cid = 1001 + ctr->idx;
    press(a, 1);
    run(&h, 500 * MS);
    T_ASSERT(b->nrec > 20 && b->rec[0].coupled);
    T_EQ_INT(coupled_radios, 2);
    mute_in(&h, cid, 300000);
    run(&h, 100 * MS);
    T_EQ_INT(last_state(ctr), V2_VOICE_MUTED);
    T_ASSERT(ctr->st[ctr->nst - 1].seconds >= 299 && ctr->st[ctr->nst - 1].seconds <= 300);
    T_EQ_INT(coupled_radios, 0);
    nb = b->nrec;
    /* the same mute again and again, a little later or earlier: nothing happens */
    nst = (size_t)ctr->nst;
    calls = couple_calls;
    for (i = 1; i <= 20; i++) {
        mute_in(&h, cid, 300000u - (uint32_t)i * 1000u + (i & 1 ? 400u : 0u));
        run(&h, SEC);
    }
    T_EQ_INT(ctr->nst, (long long)nst);
    T_EQ_INT(couple_calls, (long long)calls);
    T_EQ_INT(b->nrec, (long long)nb);
    mute_in(&h, cid, 900000); /* longer: that is told, and nothing else */
    run(&h, 100 * MS);
    T_EQ_INT(ctr->nst, (long long)nst + 1);
    T_ASSERT(ctr->st[ctr->nst - 1].seconds >= 899 && ctr->st[ctr->nst - 1].seconds <= 900);
    T_EQ_INT(couple_calls, (long long)calls);
    /* lifted, in the middle of what a says */
    release(a);
    run(&h, SEC);
    press(a, 1);
    run(&h, 300 * MS);
    T_EQ_INT(b->nrec, (long long)nb);
    mute_in(&h, cid, 0);
    run(&h, 200 * MS);
    T_EQ_INT(last_state(ctr), V2_VOICE_READY);
    T_EQ_INT(coupled_radios, 2);
    T_ASSERT(b->nrec > nb + 5 && b->rec[b->nrec - 1].coupled);
    release(a);
    run(&h, 500 * MS);
    mute_in(&h, cid, 0); /* again: nothing */
    run(&h, 100 * MS);
    T_EQ_INT(last_state(ctr), V2_VOICE_READY);

    T_CASE("voice: a mute that was there before the login, and runs out");
    cid = 1001 + a->idx;
    v2c_stop(a->c, sim_node_now(a->n));
    run(&h, SEC);
    mute_in(&h, cid, 10000);
    h.cid = cid;
    a = vclient(&h, "EIN1", V2_ROLE_PILOT);
    h.cid = 0;
    at(a, 53.4, -6.3, 3000);
    run(&h, 2 * SEC);
    T_EQ_INT(last_state(a), V2_VOICE_MUTED);
    run(&h, 8200 * MS);
    T_EQ_INT(last_state(a), V2_VOICE_READY);

    T_CASE("voice: other edges hear of a mute once, from the edge where it was given");
    T_EQ_INT((long long)decided.calls, 0); /* of none of those above */
    v2_msg_init(&m, V2_MSG_VOICE_MUTE);
    m.u.voice_mute.session = b->session;
    m.u.voice_mute.minutes = 65535;
    send_msg(sup, &m);
    run(&h, 100 * MS);
    T_EQ_INT((long long)decided.calls, 1);
    T_EQ_INT(decided.cid, 1001 + b->idx);
    T_EQ_INT((long long)decided.left_ms, 65535ll * 60000);
    m.u.voice_mute.minutes = 0;
    send_msg(sup, &m);
    run(&h, 100 * MS);
    T_EQ_INT((long long)decided.calls, 2);
    T_EQ_INT((long long)decided.left_ms, 0);
    vh_free(&h);
}

/* ---- many -------------------------------------------------------------------------------------------------- */

#define CROWD 46
#define TALKERS 23
#define JUGGLED (-3) /* up to three helpers that come and go */

/* Everybody on one channel, half of them talking at once, and what each of
 * the others got, byte for byte and in order. */
static void crowd(int threads, unsigned budget, unsigned slice_us, unsigned gather_us, uint8_t sum[CROWD][32],
                  v2srv_stats *st)
{
    static vh h;
    vcl *t[CROWD];
    int i;
    size_t k;
    vh_config(&h, 13);
    h.cfg.build_threads = threads < 0 ? -threads : threads;
    h.cfg.voice_budget = budget;
    h.cfg.voice_gather_us = gather_us;
    if (slice_us)
        h.cfg.voice_slice_us = slice_us;
    vh_start(&h);
    h.juggle = threads < 0;
    if (!h.juggle) {
        fj_fill(h.v->pool);
        v2s_snap_threads(h.v);
        T_EQ_INT(fj_helpers(h.v->pool), threads);
    }
    for (i = 0; i < CROWD; i++) {
        char label[16];
        rdef r[2] = {{122800, RXTX, 0, NULL}, {122800, V2_RADIO_RX, 0, NULL}};
        snprintf(label, sizeof label, "EIN%d", i + 100);
        t[i] = vclient(&h, label, V2_ROLE_PILOT);
        at(t[i], 53.0 + 0.05 * i, -6.3, 3000 + 10 * i);
        run(&h, 100 * MS);
        T_ASSERT(t[i]->online);
        radios(t[i], r, 2);
    }
    run(&h, 2 * SEC);
    for (i = 0; i < TALKERS; i++)
        press(t[i], 1);
    if (slice_us) {
        /* What a slice may cost: no call of the server computes more paths
         * than its budget, and yet every list is looked at once a second. */
        unsigned long long was;
        v2srv_stats s;
        run(&h, 200 * MS); /* the beginnings have budgets of their own */
        v2srv_get_stats(h.v, &s);
        was = s.voice_paths;
        h.watch = 1;
        for (i = 0; i < 15; i++) {
            run(&h, 100 * MS);
            v2srv_get_stats(h.v, &s);
            T_EQ_INT(s.voice_overdue, 0);
        }
        h.watch = 0;
        T_EQ_INT(s.voice_slice_paths, 200);
        T_ASSERT(h.most > 100 && h.most <= 200);
        T_ASSERT(h.calls >= TALKERS * (CROWD - TALKERS) / 200);
        T_ASSERT(s.voice_paths - was >= TALKERS * (CROWD - TALKERS));
    }
    run(&h, slice_us ? 100 * MS : SEC);
    for (i = 0; i < TALKERS; i++)
        release(t[i]);
    run(&h, 400 * MS);
    v2srv_get_stats(h.v, st);
    for (i = 0; i < CROWD; i++) {
        sha256_ctx c;
        sha256_init(&c);
        for (k = 0; k < t[i]->nrec; k++) {
            hrec r = t[i]->rec[k];
            r.at = 0;
            sha256_update(&c, &r, sizeof r);
        }
        sha256_final(&c, sum[i]);
        if (budget == 0) {
            long long want = 0;
            int j;
            for (j = 0; j < TALKERS; j++)
                if (j != i) {
                    T_EQ_INT(got(t[i], t[j]), (long long)t[j]->frames_sent);
                    want += (long long)t[j]->frames_sent;
                }
            T_EQ_INT(t[i]->nrec, want);
        }
        T_EQ_INT(t[i]->offline, 0);
    }
    if (budget != 0) {
        /* The nearest hear best: what is left out is the weakest first. */
        double lo = 0, hi = 0;
        size_t nlo = 0;
        for (i = TALKERS; i < CROWD; i++)
            for (k = 0; k < t[i]->nrec; k++) {
                hi += t[i]->rec[k].quality;
                nlo++;
            }
        lo = hi / (double)(nlo ? nlo : 1);
        T_ASSERT(lo > 26);
    }
    vh_free(&h);
}

/* Voice asks for no thread that is not there, so it has to tell what it could
 * have shared: a server that is busy with nothing else gets its threads too. */
static void test_threads_for_voice(void)
{
    static vh h;
    vcl *t[CROWD];
    rdef r = {122800, RXTX, 0, NULL};
    int i;
    T_CASE("voice: when it keeps the loop busy, threads come for it, one at a time");
    vh_config(&h, 14);
    h.cfg.build_threads = 2;
    vh_start(&h);
    for (i = 0; i < CROWD; i++) {
        char label[16];
        snprintf(label, sizeof label, "EIN%d", i + 100);
        t[i] = vclient(&h, label, V2_ROLE_PILOT);
        at(t[i], 53.0 + 0.05 * i, -6.3, 3000 + 10 * i);
        run(&h, 100 * MS);
        radios(t[i], &r, 1);
    }
    run(&h, 2 * SEC);
    T_EQ_INT(fj_helpers(h.v->pool), 0);
    v2srv_threads_rest(h.v);
    v2srv_threads_tick(h.v, 1000, 100);
    for (i = 0; i < TALKERS; i++)
        press(t[i], 1);
    run(&h, 100 * MS);
    v2srv_threads_tick(h.v, 1300, 0); /* what it was until now does not count */
    h.slow_us = 10; /* some 10 ms for each round of frames */
    for (i = 0; i < 3; i++) {
        v2srv_stats st;
        run(&h, 200 * MS);
        v2srv_threads_tick(h.v, 1600 + 300 * i, 100);
        T_EQ_INT(fj_helpers(h.v->pool), i < 1 ? 1 : 2);
        v2srv_get_stats(h.v, &st);
        T_EQ_INT(st.build_threads, fj_helpers(h.v->pool) + 1u);
        T_EQ_INT(st.build_threads_max, 3);
        T_EQ_INT(st.voice_budget_now, 3 * 6000); /* that of all there may be: else none would be needed */
    }
    h.slow_us = 0;
    v2srv_threads_rest(h.v);
    T_EQ_INT(fj_helpers(h.v->pool), 0);
    run(&h, 100 * MS);
    vh_free(&h);
}

static void test_crowd(void)
{
    static uint8_t one[CROWD][32], many[CROWD][32];
    v2srv_stats a, b, c;
    T_CASE("voice: the pool gives everybody the same bytes as the loop thread");
    crowd(0, 0, 0, 0, one, &a);
    T_CASE("voice: the pool gives everybody the same bytes as the loop thread (3 helpers)");
    crowd(3, 0, 0, 0, many, &b);
    T_ASSERT(memcmp(one, many, sizeof one) == 0);
    T_EQ_INT(a.voice_frames_out, (long long)b.voice_frames_out);
    T_ASSERT(b.voice_frames_out / b.voice_rounds > 600); /* large enough to be split, on average */
    T_EQ_INT(b.voice_dropped[V2SRV_VDROP_OVERLOAD], 0);
    T_CASE("voice: the same bytes, whoever comes to the pool and leaves it meanwhile");
    crowd(JUGGLED, 0, 0, 0, many, &b);
    T_ASSERT(memcmp(one, many, sizeof one) == 0);
    T_EQ_INT(a.voice_frames_out, (long long)b.voice_frames_out);
    T_CASE("voice: the pool gives everybody the same bytes when frames wait for others");
    crowd(0, 0, 0, 2000, one, &a);
    crowd(3, 0, 0, 2000, many, &b);
    T_ASSERT(memcmp(one, many, sizeof one) == 0);
    T_EQ_INT(a.voice_frames_out, (long long)b.voice_frames_out);
    T_CASE("voice: over the budget");
    crowd(3, 300, 0, 0, many, &c);
    T_ASSERT(c.voice_dropped[V2SRV_VDROP_OVERLOAD] > 10000);
    T_ASSERT(c.voice_frames_out > 300u * 45u && c.voice_frames_out < 300u * 60u + 10000u);
    T_CASE("voice: over the budget, whoever comes to the pool and leaves it meanwhile");
    memcpy(one, many, sizeof one);
    crowd(JUGGLED, 300, 0, 0, many, &c);
    T_ASSERT(memcmp(one, many, sizeof one) == 0);
    T_CASE("voice: over the budget, on the loop thread");
    crowd(0, 300, 0, 0, one, &c);
    T_ASSERT(memcmp(one, many, sizeof one) == 0);
    T_CASE("voice: the lists are refreshed in slices");
    crowd(0, 0, 1, 0, one, &c);
}

/* Many who key again and again before many listeners: what waits to be told
 * stays small, and in the end everybody was told the truth. */
static void test_names(void)
{
    static vh h;
    vcl *t[CROWD];
    v2srv_stats st;
    size_t most = 0;
    int i, k;
    T_CASE("voice: keying faster than names can be told");
    vh_init(&h, 33);
    for (i = 0; i < CROWD; i++) {
        char label[16];
        snprintf(label, sizeof label, "EIN%d", i + 100);
        t[i] = vclient(&h, label, V2_ROLE_PILOT);
        at(t[i], 53.0 + 0.02 * i, -6.3, 3000);
        run(&h, 100 * MS);
    }
    run(&h, 2 * SEC);
    for (i = 0; i < CROWD; i++) { /* a second receiver, to hear the others while it talks */
        rdef r[2] = {{122800, RXTX, 0, NULL}, {122800, V2_RADIO_RX, 0, NULL}};
        radios(t[i], r, 2);
    }
    run(&h, 2 * SEC);
    for (k = 0; k < 7; k++) {
        for (i = 0; i < CROWD; i++)
            press(t[i], 1);
        run(&h, 25 * MS);
        v2srv_get_stats(h.v, &st);
        most = st.voice_talk_waiting > most ? st.voice_talk_waiting : most;
        for (i = 0; i < CROWD; i++)
            release(t[i]);
        run(&h, 35 * MS);
        v2srv_get_stats(h.v, &st);
        most = st.voice_talk_waiting > most ? st.voice_talk_waiting : most;
    }
    T_EQ_INT(st.voice_transmissions, 7 * CROWD);
    T_ASSERT(most > CROWD * CROWD / 2);  /* there was something to hold back */
    T_ASSERT(most <= 3 * CROWD * CROWD); /* a few for each pair, not 14 */
    for (i = 0; i < CROWD; i++)
        press(t[i], 1);
    run(&h, 2 * SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_talk_waiting, 0);
    for (i = 0; i < CROWD; i++) {
        T_EQ_INT(t[i]->nnow, CROWD - 1);
        T_EQ_INT(t[i]->untrue, 0);
    }
    for (i = 0; i < CROWD; i++)
        release(t[i]);
    run(&h, SEC);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_talk_waiting, 0);
    for (i = 0; i < CROWD; i++) {
        T_EQ_INT(t[i]->nnow, 0);
        T_EQ_INT(t[i]->untrue, 0);
    }
    vh_free(&h);
}

#define OUTSIDE 100

/* `event` for the transmissions a to b of another edge. */
static void outside(vh *h, int event, unsigned a, unsigned b, uint16_t seq)
{
    v2srv_voice_place p = {0, 0, 300000};
    v2srv_voice_radio r;
    v2srv_voice_tx t;
    p.lat = ang_lat(53.6);
    p.lon = ang_lon(-6.3);
    memset(&r, 0, sizeof r);
    r.freq_khz = 122800;
    r.nplaces = 1;
    r.place = &p;
    memset(&t, 0, sizeof t);
    t.nradios = 1;
    t.radio = &r;
    for (; a < b; a++) {
        uint8_t f[V2_VOICE_FRAME_MAX], tail[V2_VOICE_TAIL_MAX];
        v2_voice_audio au;
        size_t n = 0;
        memset(&au, 0, sizeof au);
        au.seq = seq;
        if (event == V2SRV_VOICE_FRAME) {
            au.n = 1;
            au.frame[0] = slice_make((const char *)f, mkframe((int)a, seq, f));
            n = v2_voice_put_tail(tail, sizeof tail, &au);
        }
        t.tx = (uint16_t)(a + 1u);
        t.session = 0x500000u + a;
        T_EQ_INT(v2srv_voice_in(h->v, event, &t, n > 0, n > 0 ? tail : NULL, n), 0);
    }
}

/* More at once than a client keeps names for. */
static void test_names_full(void)
{
    static vh h;
    vcl *a, *b;
    v2srv_stats st;
    unsigned i;
    uint16_t seq = 0;
    T_CASE("voice: more transmissions at once than a client remembers");
    near_two(&h, 34, &a, &b);
    outside(&h, V2SRV_VOICE_BEGIN, 0, OUTSIDE, 0);
    for (i = 0; i < 100; i++) {
        outside(&h, V2SRV_VOICE_FRAME, 0, OUTSIDE, seq++);
        run(&h, 20 * MS);
        T_ASSERT(b->nnow <= 64);
    }
    T_EQ_INT(b->nnow, 64);
    outside(&h, V2SRV_VOICE_END, 0, 40, seq);
    for (i = 0; i < 80; i++) {
        outside(&h, V2SRV_VOICE_FRAME, 40, OUTSIDE, seq++);
        run(&h, 20 * MS);
    }
    T_EQ_INT(b->nnow, OUTSIDE - 40); /* the others were told when there was room */
    for (i = 0; i < b->nnow; i++)
        T_ASSERT(b->now[i].session >= 0x500000u + 40u);
    outside(&h, V2SRV_VOICE_END, 40, OUTSIDE, seq);
    run(&h, SEC);
    T_EQ_INT(b->nnow, 0);
    T_EQ_INT(b->untrue, 0);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_talk_waiting, 0);
    vh_free(&h);
}

/* Too much for the budget on two channels: 24 listeners on one, 8 on the
 * other. first: whose frames come a millisecond before the others'. */
static void two_channels(int first, int strong_crowd, unsigned budget, int threads, uint8_t sum[32], double share[2],
                         double *best, int *breaks)
{
    static vh h;
    vcl *t[2], *l[32];
    int i, crowded = strong_crowd ? 1 : 0;
    size_t k;
    sha256_ctx c;
    vh_config(&h, 35);
    h.cfg.voice_budget = budget;
    h.cfg.build_threads = threads;
    vh_start(&h);
    t[0] = vclient(&h, "AAA", V2_ROLE_PILOT); /* the weaker signals */
    t[1] = vclient(&h, "BBB", V2_ROLE_PILOT);
    at(t[0], 40, 0, 10000);
    at(t[1], 53.4, -6.3, 3000);
    for (i = 0; i < 32; i++) {
        char label[16];
        int ch = i < 24 ? crowded : !crowded;
        snprintf(label, sizeof label, "L%d", i);
        l[i] = vclient(&h, label, V2_ROLE_PILOT);
        if (ch == 0)
            at(l[i], 43.0, 0.01 * i, 10000);
        else
            at(l[i], 53.41, -6.3 + 0.001 * i, 3000);
    }
    run(&h, 3 * SEC);
    tune(t[0], 118100);
    tune(t[1], 121900);
    for (i = 0; i < 32; i++)
        tune(l[i], (i < 24 ? crowded : !crowded) ? 121900 : 118100);
    run(&h, 2 * SEC);
    if (first >= 0) {
        press(t[first], 1);
        run(&h, MS);
        press(t[!first], 1);
    } else {
        press(t[0], 1);
        press(t[1], 1);
    }
    run(&h, 5 * SEC);
    release(t[0]);
    release(t[1]);
    run(&h, 500 * MS);
    share[0] = share[1] = *best = 0;
    *breaks = 0;
    sha256_init(&c);
    for (i = 0; i < 32; i++) {
        int ch = i < 24 ? crowded : !crowded;
        double part = (double)got(l[i], t[ch]) / (double)t[ch]->frames_sent;
        T_EQ_INT(l[i]->ends_heard, 3); /* everybody hears that it is over */
        share[ch] += part / (i < 24 ? 24.0 : 8.0);
        if (ch == 0 && part > *best)
            *best = part;
        for (k = 0; k < l[i]->nrec; k++) {
            hrec r = l[i]->rec[k];
            r.at = 0;
            sha256_update(&c, &r, sizeof r);
            *breaks += k > 0 && r.seq != (uint16_t)(l[i]->rec[k - 1].seq + 1u);
        }
    }
    sha256_final(&c, sum);
    vh_free(&h);
}

static void test_overload(void)
{
    uint8_t one[32], many[32];
    double share[2], best;
    int first, breaks;
    for (first = -1; first < 2; first++) {
        T_CASE("voice: over the budget the weakest of all channels go first");
        two_channels(first, 0, 20, 0, one, share, &best, &breaks);
        T_ASSERT(share[1] > 0.97); /* the 8 with the best signals, whoever came first */
        T_ASSERT(share[0] > 0.35 && share[0] < 0.55);
        T_ASSERT(breaks <= 24 * 6); /* whole words: others have their turn once a second, not every other frame */
        T_CASE("voice: over the budget nobody falls silent");
        two_channels(first, 1, 20, 0, one, share, &best, &breaks);
        T_ASSERT(share[1] > 0.55 && share[1] < 0.8);
        T_ASSERT(share[0] > 0.2 && share[0] < 0.4);
        T_ASSERT(best > 0.35);
    }
    T_CASE("voice: over the budget, 3 helpers");
    two_channels(first - 1, 1, 20, 3, many, share, &best, &breaks);
    T_ASSERT(memcmp(one, many, sizeof one) == 0);
    T_CASE("voice: enough for all of them");
    two_channels(0, 0, 40, 0, one, share, &best, &breaks);
    T_ASSERT(share[0] > 0.999 && share[1] > 0.999);
}

/* What waiting frames do to the share of the time that voice gets. */
static void test_share(void)
{
    double s = 1.0, lo = 1.0, hi = 0.0;
    int i;
    T_CASE("voice: the share under load");
    for (i = 0; i < 50 * 60; i++) /* one long wait a second */
        s = v2s_voice_share(s, i % 50 ? 12000 : 21000);
    T_ASSERT(s > 0.9);
    for (i = 0; i < 50; i++) /* a second of real overload */
        s = v2s_voice_share(s, 80000);
    T_ASSERT(s >= 0.2 && s < 0.21);
    for (i = 0; i < 50 * 15; i++) /* and it is over */
        s = v2s_voice_share(s, 15000);
    T_ASSERT(s > 0.99);
    for (i = 0; i < 50 * 60; i++) { /* the wait is of our own making: 40 ms at the full share */
        s = v2s_voice_share(s, (uint64_t)(40000.0 * s));
        if (i >= 50 * 30) {
            lo = s < lo ? s : lo;
            hi = s > hi ? s : hi;
        }
    }
    T_ASSERT(lo > 0.45 && hi < 0.52 && hi - lo < 0.02);
    T_ASSERT(v2s_voice_share(1.0, 0) <= 1.0 && v2s_voice_share(0.1, UINT64_MAX) >= 0.1);
}

/* How long datagrams wait in the server, looked at every STEP: from when they
 * are in until all that came of them is out. */
#define STEP 100u
typedef struct {
    unsigned long long in, out, rounds;
    uint64_t since;            /* the oldest that waits came then; 0: none waits */
    uint64_t least, most, sum; /* of all waits */
    unsigned n;
} waits;

static void waits_run(vh *h, waits *w, uint64_t us)
{
    uint64_t end = h->sm.now + us;
    v2srv_stats st;
    v2srv_get_stats(h->v, &st);
    w->in = st.voice_frames_in;
    w->out = st.voice_frames_out;
    w->rounds = st.voice_rounds;
    w->since = 0;
    while (h->sm.now < end) {
        run(h, STEP);
        v2srv_get_stats(h->v, &st);
        if (st.voice_frames_in > w->in && w->since == 0)
            w->since = h->sm.now;
        w->in = st.voice_frames_in;
        if (st.voice_frames_out > w->out && w->since != 0) {
            uint64_t d = h->sm.now - w->since;
            w->least = w->n == 0 || d < w->least ? d : w->least;
            w->most = d > w->most ? d : w->most;
            w->sum += d;
            w->n++;
            w->since = 0;
        }
        w->out = st.voice_frames_out;
        if (w->since != 0) /* it asks to be called in time */
            T_ASSERT(v2srv_poll(h->v, h->sm.now) <= w->since + h->cfg.voice_gather_us);
    }
    w->rounds = st.voice_rounds - w->rounds;
}

/* t's next frame comes so long after that of the other, whose clock is another. */
static void beside(vcl *t, const vcl *other, uint64_t after)
{
    t->next_frame = sim_node_now(t->n) + (other->next_frame - sim_node_now(other->n)) + after;
}

static void in_order(const vcl *t)
{
    size_t i, k;
    for (i = 0; i < t->nrec; i++)
        for (k = i; k-- > 0;)
            if (t->rec[k].tx == t->rec[i].tx) {
                T_ASSERT(v2_voice_newer(t->rec[i].seq, t->rec[k].seq));
                break;
            }
}

/* Frames wait for others to go out with, but only so long, and all alike. */
static void test_gather(void)
{
    static vh h;
    vcl *a, *b, *c, *d;
    unsigned i, was = 0;
    waits w;
    T_CASE("voice: how long to gather, by the load");
    T_EQ_INT(v2s_voice_gather(0), 0);
    T_EQ_INT(v2s_voice_gather(0.1), 0);
    T_EQ_INT(v2s_voice_gather(0.25), 2000);
    T_EQ_INT(v2s_voice_gather(1.0), 2000);
    for (i = 0; i <= 100; i++) {
        unsigned us = v2s_voice_gather((double)i / 100.0);
        T_ASSERT(us >= was && us <= 2000);
        was = us;
    }
    for (i = 0; i < 2; i++) {
        unsigned most = i ? 2000 : 0;
        T_CASE(i ? "voice: frames go out together" : "voice: a frame goes out at once");
        vh_config(&h, 37);
        h.cfg.voice_gather_us = most;
        vh_start(&h);
        a = vclient(&h, "EIN1", V2_ROLE_PILOT);
        b = vclient(&h, "BAW2", V2_ROLE_PILOT);
        c = vclient(&h, "RYR3", V2_ROLE_PILOT);
        d = vclient(&h, "SAS4", V2_ROLE_PILOT);
        at(a, 53.4, -6.3, 3000);
        at(b, 53.6, -6.3, 3000);
        at(c, 53.5, -6.3, 3000);
        at(d, 53.3, -6.3, 3000);
        run(&h, 2 * SEC);
        tune(a, 122800);
        tune(b, 122800);
        tune(c, 122800);
        tune(d, 122800);
        run(&h, SEC);
        /* the first frame of all */
        memset(&w, 0, sizeof w);
        press(a, 1);
        waits_run(&h, &w, 70 * MS);
        T_ASSERT(w.n >= 1 && w.n <= 4);
        T_ASSERT(w.most <= most + STEP);
        /* one talker: each waits its time, unless a snapshot tick comes first */
        memset(&w, 0, sizeof w);
        waits_run(&h, &w, 2 * SEC);
        T_ASSERT(w.n >= 95 && w.n <= 105);
        T_ASSERT(w.most <= most + STEP);
        T_ASSERT(w.sum / w.n >= most * 8u / 10u);
        /* another begins a millisecond later: they share their rounds */
        run(&h, MS);
        press(b, 1);
        beside(b, a, MS);
        run(&h, 100 * MS);
        memset(&w, 0, sizeof w);
        waits_run(&h, &w, 2 * SEC);
        T_ASSERT(w.most <= most + STEP);
        T_ASSERT(i ? w.rounds < 130 : w.rounds >= 195);
        /* the end, with its copies */
        release(b);
        run(&h, 200 * MS);
        while (a->next_frame < sim_node_now(a->n) + 15 * MS)
            run(&h, MS); /* the last frame is through */
        release(a);
        memset(&w, 0, sizeof w);
        waits_run(&h, &w, 200 * MS);
        T_ASSERT(w.n >= 1 && w.most <= most + STEP);
        run(&h, SEC);
        T_ASSERT(c->ends_heard > 0 && c->nnow == 0);
        T_EQ_INT(got(c, a), (long long)a->frames_sent);
        T_EQ_INT(got(c, b), (long long)b->frames_sent);
        T_EQ_INT(got(d, a), (long long)a->frames_sent);
        in_order(c);
        in_order(d);
        vh_free(&h);
    }
}

/* What is worth the threads by itself does not wait. */
static void test_gather_enough(void)
{
    static vh h;
    vcl *t[MAXV];
    waits w;
    int i;
    T_CASE("voice: many listeners are enough");
    vh_config(&h, 38);
    h.cfg.voice_gather_us = 2000;
    vh_start(&h);
    for (i = 0; i < MAXV; i++) {
        char label[16];
        snprintf(label, sizeof label, "EIN%d", i + 100);
        t[i] = vclient(&h, label, V2_ROLE_PILOT);
        at(t[i], 53.0 + 0.02 * i, -6.3, 3000);
        run(&h, 100 * MS);
        tune(t[i], 122800);
    }
    run(&h, 2 * SEC);
    press(t[0], 1);
    run(&h, 100 * MS);
    memset(&w, 0, sizeof w);
    waits_run(&h, &w, SEC);
    T_ASSERT(w.most <= 2000 + STEP && w.sum / w.n > 1500); /* 47 datagrams */
    for (i = 1; i < 4; i++) {
        press(t[i], 1);
        beside(t[i], t[0], 0);
    }
    run(&h, 100 * MS);
    memset(&w, 0, sizeof w);
    waits_run(&h, &w, SEC);
    T_ASSERT(w.n > 0 && w.sum / w.n < 1000); /* 188 */
    vh_free(&h);
}

/* What the metrics say was sent is what was sent. */
static void test_counts(void)
{
    static vh h;
    vcl *a, *b;
    v2s_sess *s;
    v2srv_stats was, st;
    unsigned long long out, over;
    T_CASE("voice: sent, and dropped by the connection");
    near_two(&h, 36, &a, &b);
    v2srv_get_stats(h.v, &was);
    say(a, 1, 500 * MS);
    v2srv_get_stats(h.v, &st);
    T_EQ_INT(st.voice_frames_out - was.voice_frames_out, (long long)(b->nrec + b->ends_heard));
    s = server_side(&h, b->session);
    T_ASSERT(s != NULL && s->conn != NULL);
    tp_conn_set_budget(s->conn, 2000); /* bytes a second */
    was = st;
    forget(a);
    forget(b);
    say(a, 1, 5 * SEC);
    run(&h, 1500 * MS);
    v2srv_get_stats(h.v, &st);
    out = st.voice_frames_out - was.voice_frames_out;
    over = st.voice_dropped[V2SRV_VDROP_BUDGET] - was.voice_dropped[V2SRV_VDROP_BUDGET];
    T_EQ_INT(out, (long long)(b->nrec + b->ends_heard));
    T_ASSERT(over > 50);
    T_EQ_INT(out + over, (long long)a->frames_sent + 3);
    vh_free(&h);
}

/* ---- other edges -------------------------------------------------------------------------------------------- */

static struct {
    vh *to;
    int begins, places, frames, ends, refused, flushes;
    uint32_t khz;
} edge;

/* What edge A's hook says goes straight into edge B. */
static void edge_voice(void *ud, int event, const v2srv_voice_tx *t, unsigned frames, const uint8_t *tail, size_t n)
{
    (void)ud;
    if (event == V2SRV_VOICE_FLUSH) {
        edge.flushes++;
        return;
    }
    edge.begins += event == V2SRV_VOICE_BEGIN;
    edge.places += event == V2SRV_VOICE_PLACE;
    edge.frames += event == V2SRV_VOICE_FRAME;
    edge.ends += event == V2SRV_VOICE_END;
    if (event == V2SRV_VOICE_BEGIN)
        edge.khz = t->nradios ? t->radio[0].freq_khz : 0;
    if (v2srv_voice_in(edge.to->v, event, t, frames, tail, n) != 0)
        edge.refused++;
}

static struct {
    int n;
    uint32_t khz;
    v2srv_voice_place at;
} rxs;

static void count_rx(void *ctx, uint32_t khz, const v2srv_voice_place *p)
{
    (void)ctx;
    rxs.n++;
    rxs.khz = khz;
    rxs.at = *p;
}

/* What the hook says goes on into another edge; how many antennas each radio
 * had. */
static struct {
    vh *to;
    unsigned nradios, nplaces[4];
} seam;

static void seam_voice(void *ud, int event, const v2srv_voice_tx *t, unsigned frames, const uint8_t *tail, size_t n)
{
    unsigned i;
    (void)ud;
    if (event == V2SRV_VOICE_FLUSH)
        return;
    if (event == V2SRV_VOICE_BEGIN) {
        seam.nradios = t->nradios;
        for (i = 0; i < t->nradios && i < 4; i++)
            seam.nplaces[i] = t->radio[i].nplaces;
    }
    if (v2srv_voice_in(seam.to->v, event, t, frames, tail, n) != 0)
        T_EQ_INT(event, V2SRV_VOICE_END); /* it knew by the END frames already */
}

/* Three radios with forty antennas each: the other edge gets all of them, and
 * who is there hears the last one of the last radio. */
static void test_edge_places(void)
{
    static vh ha, hb;
    static v2_msg m;
    static const uint32_t khz[3] = {124650, 132150, 127900};
    char ids[40];
    vcl *ctr, *l[3];
    uint64_t end;
    unsigned i, k;
    T_CASE("voice: all antennas of all radios go to other edges");
    vh_config(&ha, 37);
    vh_init(&hb, 38);
    memset(&seam, 0, sizeof seam);
    seam.to = &hb;
    ha.cfg.hooks.voice = seam_voice;
    vh_start(&ha);
    ctr = vclient(&ha, "EISN_CTR", V2_ROLE_ATC);
    for (k = 0; k < 3; k++) {
        char label[16];
        snprintf(label, sizeof label, "BAW%u", k);
        l[k] = vclient(&hb, label, V2_ROLE_PILOT);
        l[k]->idx = 10 + (int)k;
        at(l[k], 10.0 + 39.0, -6.0, 300); /* low, at the last site: no other is in sight */
    }
    run(&ha, 2 * SEC);
    run(&hb, 2 * SEC);
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    m.u.atc_config.facility = 6;
    m.u.atc_config.range_nm = 400;
    m.u.atc_config.nfreq = 3;
    for (k = 0; k < 3; k++)
        m.u.atc_config.freq_khz[k] = khz[k];
    send_msg(ctr, &m);
    v2_msg_init(&m, V2_MSG_SITE_SET);
    m.u.site_set.count = 40;
    for (i = 0; i < 40; i++) { /* a degree of latitude between them */
        ids[i] = (char)(i + 1u);
        m.u.site_set.s[i].id = (uint8_t)(i + 1u);
        m.u.site_set.s[i].ref = V2_SITE_AGL;
        m.u.site_set.s[i].lat_e7 = 100000000 + (int32_t)i * 10000000;
        m.u.site_set.s[i].lon_e7 = -60000000;
        m.u.site_set.s[i].height_ft = 100;
    }
    send_msg(ctr, &m);
    v2_msg_init(&m, V2_MSG_RADIO_SET);
    m.u.radio_set.gen = ++ctr->gen;
    m.u.radio_set.count = 3;
    for (k = 0; k < 3; k++) {
        m.u.radio_set.r[k].index = (uint8_t)k;
        m.u.radio_set.r[k].freq_khz = khz[k];
        m.u.radio_set.r[k].flags = RXTX;
        m.u.radio_set.r[k].sites = slice_make(ids, 40);
    }
    send_msg(ctr, &m);
    for (k = 0; k < 3; k++)
        tune(l[k], khz[k]);
    run(&ha, SEC);
    run(&hb, SEC);
    press(ctr, 7);
    for (end = ha.sm.now + 300 * MS; ha.sm.now < end;) {
        run(&ha, 5 * MS);
        run(&hb, 5 * MS);
    }
    release(ctr);
    for (end = ha.sm.now + 300 * MS; ha.sm.now < end;) {
        run(&ha, 5 * MS);
        run(&hb, 5 * MS);
    }
    T_EQ_INT(seam.nradios, 3);
    for (k = 0; k < 3; k++) {
        T_EQ_INT(seam.nplaces[k], 40);
        T_EQ_INT(got(l[k], ctr), (long long)ctr->frames_sent);
        T_ASSERT(l[k]->ntalk > 0 && l[k]->talk[0].freq_khz == khz[k]);
    }
    vh_free(&ha);
    vh_free(&hb);
}

static void test_edges(void)
{
    static vh ha, hb;
    vcl *a, *b, *far_;
    v2srv_stats st;
    uint64_t end;
    T_CASE("voice: a transmission from another edge");
    vh_config(&ha, 14);
    vh_init(&hb, 15);
    memset(&edge, 0, sizeof edge);
    edge.to = &hb;
    ha.cfg.hooks.voice = edge_voice;
    vh_start(&ha);
    a = vclient(&ha, "EIN1", V2_ROLE_PILOT);
    b = vclient(&hb, "BAW2", V2_ROLE_PILOT);
    b->idx = 1;
    far_ = vclient(&hb, "DLH3", V2_ROLE_PILOT);
    at(a, 53.4, -6.3, 3000);
    at(b, 54.4, -6.3, 3000);
    at(far_, 20.0, -6.3, 3000);
    run(&ha, 2 * SEC);
    run(&hb, 2 * SEC);
    tune(a, 122800);
    tune(b, 122805);
    tune(far_, 122800);
    run(&ha, SEC);
    run(&hb, SEC);
    memset(&rxs, 0, sizeof rxs);
    v2srv_voice_receivers(hb.v, count_rx, NULL);
    T_EQ_INT(rxs.n, 2);
    T_EQ_INT(rxs.khz, 122800);
    T_ASSERT(rxs.at.alt_cm > 299000 && rxs.at.alt_cm < 301000);
    press(a, 1);
    for (end = ha.sm.now + 2500 * MS; ha.sm.now < end;) { /* in step */
        run(&ha, 5 * MS);
        run(&hb, 5 * MS);
    }
    release(a);
    for (end = ha.sm.now + 500 * MS; ha.sm.now < end;) {
        run(&ha, 5 * MS);
        run(&hb, 5 * MS);
    }
    T_EQ_INT(edge.begins, 1);
    T_EQ_INT(edge.khz, 122800);
    T_ASSERT(edge.places >= 2);
    T_EQ_INT(edge.frames, (long long)a->frames_sent + 3);
    T_EQ_INT(edge.ends, 1);
    T_EQ_INT(got(b, a), (long long)a->frames_sent);
    T_EQ_INT(b->ntalk, 2);
    T_EQ_INT(b->talk[0].freq_khz, 122805);
    T_EQ_INT(b->ends_heard, 3);
    T_EQ_INT(far_->nrec, 0);
    v2srv_get_stats(hb.v, &st);
    T_EQ_INT(st.voice_transmitting, 0);
    T_CASE("voice: the other edge falls silent");
    ha.cfg.hooks.voice = NULL;
    {
        v2srv_voice_place p = {0, 0, 300000};
        v2srv_voice_radio r;
        v2srv_voice_tx t;
        uint8_t f[V2_VOICE_FRAME_MAX], tail[V2_VOICE_TAIL_MAX];
        v2_voice_audio au;
        size_t n;
        p.lat = ang_lat(54.0);
        p.lon = ang_lon(-6.3);
        memset(&r, 0, sizeof r);
        r.freq_khz = 122800;
        r.nplaces = 1;
        r.place = &p;
        memset(&t, 0, sizeof t);
        t.tx = 9;
        t.session = a->session;
        T_EQ_INT(v2srv_voice_in(hb.v, V2SRV_VOICE_FRAME, &t, 1, tail, 5), -1); /* not begun */
        T_EQ_INT(v2srv_voice_in(hb.v, V2SRV_VOICE_BEGIN, &t, 0, NULL, 0), -1); /* no radio */
        t.nradios = 1;
        t.radio = &r;
        T_EQ_INT(v2srv_voice_in(hb.v, V2SRV_VOICE_BEGIN, &t, 0, NULL, 0), 0);
        memset(&au, 0, sizeof au);
        au.seq = 5;
        au.n = 1;
        au.frame[0] = slice_make((const char *)f, mkframe(a->idx, 5, f));
        n = v2_voice_put_tail(tail, sizeof tail, &au);
        forget(b);
        T_EQ_INT(v2srv_voice_in(hb.v, V2SRV_VOICE_FRAME, &t, 1, tail, n), 0);
        T_EQ_INT(v2srv_voice_in(hb.v, V2SRV_VOICE_FRAME, &t, 1, tail, 2), -2); /* no frame in it */
        run(&hb, 300 * MS);
        T_EQ_INT(b->nrec, 1);
        run(&hb, SEC);
        T_EQ_INT(b->ends_heard, 3);
        T_EQ_INT(b->ntalk, 2);
        v2srv_get_stats(hb.v, &st);
        T_EQ_INT(st.voice_transmitting, 0);
    }
    vh_free(&ha);
    vh_free(&hb);
}

void suite_v2srv_voice(void)
{
    test_far_apart();
    test_hill();
    test_terrain_live();
    test_terrain_ground();
    test_terrain_noted();
    test_terrain_unread();
#ifndef _WIN32
    test_terrain_spoiled();
#endif
    test_roles();
    test_coupling();
    test_retune();
    test_end();
    test_limit();
    test_flood();
    test_keying();
    test_reconnect();
    test_mute();
    test_copies();
    test_old_client();
    test_no_session();
    test_old_frames();
    test_loop();
    test_mute_all();
    test_mute_edges();
    test_crowd();
    test_threads_for_voice();
    test_names();
    test_names_full();
    test_overload();
    test_share();
    test_gather();
    test_gather_enough();
    test_counts();
    test_edges();
    test_edge_places();
}

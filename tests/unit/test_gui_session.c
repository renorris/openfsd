/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's session (src/gui/session.c) against a real v2 server on
 * loopback (gui_world.c: the server and simulated pilots on the same
 * loop), with no window: login as an observer through the join link, the
 * traffic the view model shows and its motion, private and frequency text
 * both ways, a flight plan query, a label search, transport statistics,
 * then the device key: registered after the password login, used by the
 * next login without a password, and a refused key asking for the
 * password. */
#include <math.h>
#include <string.h>

#include "gui_world.h"
#include "harness.h"
#include "suites.h"

#include "crypto/aead.h"
#include "gui/model.h"
#include "gui/session.h"
#include "text/gui.h"
#include "transport/driver.h"

#define WAIT_MS 20000
#define PILOTS 4

typedef struct {
    loop *l;
    gw *w;
    gs *s;
    gm_model *m;
    gm_view v;
    int dev_events, dev_registered;
} fx;

typedef int (*cond_fn)(fx *f, void *ctx);

/* Run everything until cond holds (or WAIT_MS of wall time). */
static int run_until(fx *f, cond_fn cond, void *ctx)
{
    long long until = loop_now_ms() + WAIT_MS;
    while (loop_now_ms() < until) {
        int t = gw_timeout_ms(f->w, 20);
        if (f->s != NULL)
            t = gs_timeout_ms(f->s, t);
        loop_run_once(f->l, t);
        gw_service(f->w);
        if (f->s != NULL) {
            gs_service(f->s);
            gs_frame(f->s, &f->v);
        }
        if (cond(f, ctx))
            return 1;
    }
    return cond(f, ctx);
}

static void run_for(fx *f, int ms)
{
    long long until = loop_now_ms() + ms;
    while (loop_now_ms() < until) {
        loop_run_once(f->l, 10);
        gw_service(f->w);
        if (f->s != NULL) {
            gs_service(f->s);
            gs_frame(f->s, &f->v);
        }
    }
}

static int pilots_online(fx *f, void *ctx) { return gw_online(f->w) == *(size_t *)ctx && gw_planned(f->w) == *(size_t *)ctx; }
static int is_state(fx *f, void *ctx) { return f->m->st.state == *(int *)ctx; }

static int traffic_shown(fx *f, void *ctx)
{
    size_t i, n = 0;
    (void)ctx;
    for (i = 0; i < f->m->ntr; i++)
        n += f->m->tr[i].have_pose && f->m->tr[i].kind == V2_ROLE_PILOT && f->m->tr[i].aircraft[0] != '\0';
    return n == PILOTS;
}

static int dev_seen(fx *f, void *ctx)
{
    (void)ctx;
    return f->dev_events > 0;
}

static int pilot_got(fx *f, void *ctx)
{
    uint64_t from = 0;
    const char *t = gw_pilot_text(f->w, 0, &from);
    return strcmp(t, (const char *)ctx) == 0 && from == f->m->st.session;
}

typedef struct {
    int ch;
    const char *text;
} line_want;

static int channel_has(fx *f, void *ctx)
{
    line_want *lw = ctx;
    unsigned i;
    if (lw->ch < 0)
        return 0;
    for (i = 0; i < f->m->ch[lw->ch].count; i++)
        if (strcmp(gm_chat_line(f->m, lw->ch, i)->text, lw->text) == 0)
            return 1;
    return 0;
}

static int freq_has(fx *f, void *ctx)
{
    int k;
    for (k = 0; k < GM_CHANNELS; k++)
        if (f->m->ch[k].used && f->m->ch[k].kind == GM_CH_FREQ && f->m->ch[k].freq_khz == 122800) {
            line_want lw;
            lw.ch = k;
            lw.text = ctx;
            return channel_has(f, &lw);
        }
    return 0;
}

static int plan_known(fx *f, void *ctx)
{
    gm_plan *p = gm_plan_find(f->m, *(uint64_t *)ctx);
    return p != NULL && (p->state == GM_PLAN_HAVE || p->state == GM_PLAN_MISSING);
}

static int looked(fx *f, void *ctx)
{
    (void)ctx;
    return gs_looked(f->s);
}

static int search_done(fx *f, void *ctx)
{
    (void)ctx;
    return f->m->search.state == GM_SEARCH_DONE;
}

static void on_device(void *ud, int registered)
{
    fx *f = ud;
    f->dev_events++;
    f->dev_registered = registered;
}

static gs *connect_as(fx *f, const char *password, const uint8_t *dev, int device_login)
{
    gs_config c;
    char err[160];
    gs *s;
    gs_config_defaults(&c);
    c.link = gw_link(f->w);
    c.cid = 2001;
    c.password = password;
    c.label = "OBS1";
    c.real_name = "Test Observer";
    c.device_secret = dev;
    c.device_name = "unit test";
    c.device_login = device_login;
    c.l = f->l;
    c.on_device = on_device;
    c.ud = f;
    err[0] = '\0';
    s = gs_new(&c, f->m, err, sizeof err);
    if (s == NULL)
        t_fail(__FILE__, __LINE__, "gs_new: %s", err);
    return s;
}

static uint64_t session_of(fx *f, const char *label)
{
    size_t i;
    for (i = 0; i < f->m->ntr; i++)
        if (strcmp(f->m->tr[i].label, label) == 0)
            return f->m->tr[i].session;
    return 0;
}

static void test_observer(void)
{
    fx f;
    gw_config wc;
    size_t want = PILOTS, i;
    int st = GM_ONLINE;
    uint8_t seed[32], pub[32], dev[64], other[64];
    uint64_t p0, p1, p3;
    T_CASE("gui session: an observer on a real server, headless");
    memset(&f, 0, sizeof f);
    f.l = loop_new();
    T_ASSERT(f.l != NULL);
    memset(&wc, 0, sizeof wc);
    wc.listen = "127.0.0.1:0";
    wc.pilots = PILOTS;
    wc.lat = 53.42;
    wc.lon = -6.27;
    wc.l = f.l;
    f.w = gw_start(&wc);
    T_ASSERT(f.w != NULL);
    f.m = gm_new();
    if (f.w == NULL || f.m == NULL)
        goto out;
    T_ASSERT(run_until(&f, pilots_online, &want));
    memset(seed, 0x5a, sizeof seed);
    ed25519_keypair(pub, dev, seed);
    gm_view_init(&f.v, 53.42, -6.27, 40.0, 1000, 700);

    /* log in with the password; the device key gets registered */
    f.s = connect_as(&f, GW_PASSWORD, dev, 0);
    if (f.s == NULL)
        goto out;
    T_EQ_INT(f.m->st.state, GM_CONNECTING);
    T_ASSERT(run_until(&f, is_state, &st));
    T_EQ_INT(f.m->st.auth, V2_AUTH_PASSWORD);
    T_EQ_STR(f.m->st.label, "OBS1");
    T_ASSERT(strncmp(f.m->st.server, "127.0.0.1:", 10) == 0);
    T_ASSERT(run_until(&f, dev_seen, NULL));
    T_EQ_INT(f.dev_registered, 1);
    T_EQ_INT(f.m->st.device_registered, 1);
    T_EQ_INT(f.m->st.p2p_offered, 0); /* this server has it off, as they do by default */
    T_EQ_INT(f.m->st.sweatbox, 0);    /* and no sweatbox */
    T_EQ_STR(f.m->st.network, "openfsd demo");

    /* the traffic: every pilot, with its type (from its flight plan), moving */
    T_ASSERT(run_until(&f, traffic_shown, NULL));
    for (i = 0; i < f.m->ntr; i++) {
        gm_traffic *t = &f.m->tr[i];
        T_ASSERT(gm_dist_nm(53.42, -6.27, t->lat, t->lon) < 40.0);
    }
    p0 = session_of(&f, gw_pilot_label(f.w, 0));
    p1 = session_of(&f, gw_pilot_label(f.w, 1));
    p3 = session_of(&f, gw_pilot_label(f.w, 3));
    T_ASSERT(p0 != 0 && p1 != 0 && p3 != 0);
    T_EQ_STR(gm_find(f.m, p0)->aircraft, "A320");
    {
        /* smooth motion: the shown position moves at the aircraft's speed */
        gm_traffic *t = gm_find(f.m, p0);
        double lat = t->lat, lon = t->lon, speed = t->gs_kt, moved;
        long long t0 = loop_now_ms(), dt;
        run_for(&f, 1000);
        t = gm_find(f.m, p0);
        dt = loop_now_ms() - t0;
        moved = gm_dist_nm(lat, lon, t->lat, t->lon);
        T_ASSERT(speed > 100.0);
        T_ASSERT(moved > 0.5 * speed * (double)dt / 3.6e6 && moved < 1.5 * speed * (double)dt / 3.6e6);
    }

    /* text: to a pilot by session, from a pilot, on 122.800 */
    {
        int ch = gm_chat_channel(f.m, GM_CH_PRIVATE, p0, 0);
        line_want lw;
        char hello[] = "hello from the scope", onfreq[] = "on frequency";
        T_EQ_INT(gs_send_text(f.s, ch, "hello from the scope"), 0);
        T_ASSERT(run_until(&f, pilot_got, hello));
        T_EQ_INT(f.m->ch[ch].count, 1);
        T_ASSERT(f.m->ch[ch].lines[0].outgoing);
        T_EQ_INT(gw_pilot_say(f.w, 1, f.m->st.session, "roger, observer"), 0);
        lw.text = "roger, observer";
        lw.ch = -1;
        {
            long long until = loop_now_ms() + WAIT_MS;
            while (lw.ch < 0 && loop_now_ms() < until) {
                int k;
                run_for(&f, 20);
                for (k = 0; k < GM_CHANNELS; k++)
                    if (f.m->ch[k].used && f.m->ch[k].kind == GM_CH_PRIVATE && f.m->ch[k].session == p1)
                        lw.ch = k;
            }
        }
        T_ASSERT(run_until(&f, channel_has, &lw));
        T_EQ_STR(gm_chat_line(f.m, lw.ch, 0)->who, gw_pilot_label(f.w, 1));
        T_EQ_INT(gw_pilot_say(f.w, 2, 0, "on frequency"), 0);
        T_ASSERT(run_until(&f, freq_has, onfreq));
        T_EQ_INT(gs_send_text(f.s, 0, "to the server channel"), -1); /* nowhere to send */
    }

    /* a flight plan */
    T_EQ_INT(gs_query_plan(f.s, p0), 0);
    T_EQ_INT(gm_plan_find(f.m, p0)->state, GM_PLAN_ASKED);
    T_ASSERT(run_until(&f, plan_known, &p0));
    {
        gm_plan *p = gm_plan_find(f.m, p0);
        T_EQ_INT(p->state, GM_PLAN_HAVE);
        T_EQ_STR(p->dep, "EIDW");
        T_EQ_STR(p->dest, "EGLL");
        T_EQ_STR(p->aircraft, "A320/L");
        T_ASSERT(strstr(p->route, "LIFFY") != NULL);
    }

    /* a label search, case-insensitive on the way in */
    {
        char lower[16];
        const char *l3 = gw_pilot_label(f.w, 3);
        size_t k;
        for (k = 0; l3[k] && k < sizeof lower - 1u; k++)
            lower[k] = (char)(l3[k] >= 'A' && l3[k] <= 'Z' ? l3[k] - 'A' + 'a' : l3[k]);
        lower[k] = '\0';
        T_EQ_INT(gs_search(f.s, lower), 0);
        T_ASSERT(run_until(&f, search_done, NULL));
        T_ASSERT(f.m->search.count >= 1);
        T_ASSERT(f.m->search.c[0].session == p3);
        T_EQ_STR(f.m->search.c[0].label, l3);
    }

    /* the status bar's numbers */
    T_ASSERT(f.m->st.have_rtt);
    T_ASSERT(f.m->st.rtt_ms > 0.0 && f.m->st.rtt_ms < 1000.0);
    T_ASSERT(f.m->st.bytes_rx > 0);
    T_EQ_INT(f.m->st.p2p_mode, V2_P2P_OFF);

    /* log off; the next login uses the device key and no password */
    gs_free(f.s);
    f.s = NULL;
    gm_disconnected(f.m, "logged off");
    T_EQ_INT(f.m->ntr, 0);
    f.dev_events = 0;
    f.s = connect_as(&f, NULL, dev, 1);
    if (f.s == NULL)
        goto out;
    T_ASSERT(run_until(&f, is_state, &st));
    T_EQ_INT(f.m->st.auth, V2_AUTH_DEVICE);
    T_ASSERT(run_until(&f, traffic_shown, NULL));
    gs_free(f.s);
    f.s = NULL;

    /* a key the server does not know, and no password: ask for it */
    memset(seed, 0x77, sizeof seed);
    ed25519_keypair(pub, other, seed);
    f.dev_events = 0;
    st = GM_FAILED;
    f.s = connect_as(&f, NULL, other, 1);
    if (f.s == NULL)
        goto out;
    T_ASSERT(run_until(&f, is_state, &st));
    T_EQ_INT(f.m->st.need_password, 1);
    T_EQ_INT(f.dev_events, 1);
    T_EQ_INT(f.dev_registered, 0);
    run_for(&f, 100); /* the session stops itself */
    T_ASSERT(!gs_online(f.s));
    {
        /* no password and no registered key: refused before connecting */
        gs_config c;
        char err[160];
        gs_config_defaults(&c);
        c.link = gw_link(f.w);
        c.cid = 2001;
        c.label = "OBS1";
        c.l = f.l;
        T_ASSERT(gs_new(&c, f.m, err, sizeof err) == NULL);
        T_EQ_STR(err, T(gui_session_no_password));
        c.password = "x";
        c.label = "bad label";
        T_ASSERT(gs_new(&c, f.m, err, sizeof err) == NULL);
        T_EQ_STR(err, T(gui_session_bad_callsign));
        c.label = "OBS1";
        c.link = "openfsd://nokey";
        T_ASSERT(gs_new(&c, f.m, err, sizeof err) == NULL);
        T_EQ_STR(err, T(gui_session_bad_link));
    }
    {
        /* only a look: what the server says of itself, and nobody logs in */
        gs_config c;
        char err[160];
        gs_free(f.s);
        gs_config_defaults(&c);
        c.link = gw_link(f.w);
        c.cid = 1;
        c.label = "LOOK";
        c.look = 1;
        c.l = f.l;
        f.s = gs_new(&c, f.m, err, sizeof err);
        T_ASSERT(f.s != NULL);
        if (f.s == NULL)
            goto out;
        T_EQ_STR(f.m->st.network, "");
        T_EQ_INT(gs_looked(f.s), 0);
        T_ASSERT(run_until(&f, looked, NULL));
        T_EQ_STR(f.m->st.network, "openfsd demo");
        T_EQ_INT(f.m->st.p2p_offered, 0);
        run_for(&f, 300);
        T_ASSERT(!gs_online(f.s) && f.m->st.state == GM_CONNECTING);
    }
out:
    gs_free(f.s);
    gw_stop(f.w);
    gm_free(f.m);
    if (f.l)
        loop_free(f.l);
}

void suite_gui_session(void) { test_observer(); }

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A small v2 world for the GUI client (see gui_world.h). */
#include "gui_world.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "crypto/crypto.h"
#include "gui/model.h"
#include "store/store.h"
#include "transport/driver.h"
#include "v2srv/v2srv.h"

#define PI 3.14159265358979323846
#define FRAME_US 200000u   /* 5 simulator frames a second */
#define CHATTER_US 4000000u

typedef struct {
    gw *w;
    size_t i;
    v2c *c;
    char label[V2_LABEL_MAX + 1];
    const char *type;
    double clat, clon, radius_nm, gs_kt, alt_ft, phase_deg;
    int dir;          /* +1 clockwise, -1 the other way, 0 parked */
    int filed;
    uint64_t next_frame;
    char text[256];
    uint64_t text_from;
} pilot;

struct gw {
    gw_config cfg;
    loop *l;
    v2srv *v;
    store *db;
    pilot p[GW_MAX_PILOTS];
    size_t n;
    uint64_t t0, next_chat;
    unsigned chat_seq;
};

static void world_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    memset(out, 0, sizeof *out);
    if (cid > 0 && len == strlen(GW_PASSWORD) && memcmp(secret, GW_PASSWORD, len) == 0) {
        out->ok = 1;
        out->max_rating = 5;
        memcpy(out->first_name, "Demo", 5);
    }
}

static void on_pilot(void *ud, v2c *c, const v2c_event *ev)
{
    pilot *p = ud;
    (void)c;
    if (ev->type == V2C_EV_MESSAGE && ev->msg != NULL) {
        if (ev->msg->type == V2_MSG_TEXT) {
            size_t k = ev->msg->u.text.text.n < sizeof p->text - 1u ? ev->msg->u.text.text.n : sizeof p->text - 1u;
            memcpy(p->text, ev->msg->u.text.text.p, k);
            p->text[k] = '\0';
            p->text_from = ev->msg->u.text.from;
        } else if (ev->msg->type == V2_MSG_FLIGHT_PLAN && ev->msg->u.fp.op == V2_FP_RESULT) {
            p->filed = 2; /* the server has it */
        }
    } else if (ev->type == V2C_EV_ONLINE) {
        p->filed = 0;
        p->next_frame = 0;
    }
}

static void file_plan(pilot *p)
{
    static const char *const deps[] = {"EIDW", "EIDW", "EIDW", "EGLL", "EHAM", "LEMD"};
    static const char *const dests[] = {"EGLL", "LFPG", "KJFK", "EIDW", "EIDW", "EIDW"};
    char ac[24];
    v2_msg m;
    size_t k = p->i % 6u;
    memset(ac, 0, sizeof ac);
    memcpy(ac, p->type, strlen(p->type));
    memcpy(ac + strlen(p->type), "/L", 3);
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp.op = V2_FP_FILE;
    m.u.fp.to.kind = V2_DEST_SERVER;
    m.u.fp.plan.rules = slice_cstr("I");
    m.u.fp.plan.aircraft = slice_cstr(ac);
    m.u.fp.plan.tas = slice_cstr("450");
    m.u.fp.plan.dep = slice_cstr(deps[k]);
    m.u.fp.plan.dep_time = slice_cstr("1200");
    m.u.fp.plan.act_dep_time = slice_cstr("1205");
    m.u.fp.plan.alt = slice_cstr("FL350");
    m.u.fp.plan.dest = slice_cstr(dests[k]);
    m.u.fp.plan.hrs_enroute = slice_cstr("2");
    m.u.fp.plan.min_enroute = slice_cstr("10");
    m.u.fp.plan.hrs_fuel = slice_cstr("4");
    m.u.fp.plan.min_fuel = slice_cstr("0");
    m.u.fp.plan.alternate = slice_cstr("EINN");
    m.u.fp.plan.remarks = slice_cstr("PBN/A1B1D1 /V/ DEMO TRAFFIC");
    m.u.fp.plan.route = slice_cstr("LIFFY UL975 WAL UY53 NUGRA DCT DEMO");
    if (v2c_send(p->c, &m) == 0)
        p->filed = 1;
}

static void truth(const pilot *p, uint64_t now, uint64_t t0, v2_motion *m)
{
    double t = (double)(now - t0) / 1e6, lat, lon, ang, trk, gs_ms;
    memset(m, 0, sizeof *m);
    if (p->dir == 0) {
        m->kind = V2_MODEL_STATIC;
        m->flags = V2_MF_ON_GROUND;
        m->lat = gm_lat_bin(p->clat);
        m->lon = gm_lon_bin(p->clon);
        m->alt = (int32_t)(p->alt_ft * 30.48);
        m->hdg = (uint16_t)(p->phase_deg * 65536.0 / 360.0);
    } else {
        /* a circle: the angle around the centre grows with time */
        double w_deg = p->gs_kt / 3600.0 / (2.0 * PI * p->radius_nm) * 360.0; /* deg/s */
        ang = p->phase_deg + (double)p->dir * w_deg * t;
        gm_destination(p->clat, p->clon, ang, p->radius_nm, &lat, &lon);
        trk = fmod(ang + (double)p->dir * 90.0 + 720.0, 360.0);
        gs_ms = p->gs_kt * 0.514444;
        m->kind = V2_MODEL_TURN;
        m->lat = gm_lat_bin(lat);
        m->lon = gm_lon_bin(lon);
        m->alt = (int32_t)(p->alt_ft * 30.48);
        m->hdg = (uint16_t)((uint32_t)(trk * 65536.0 / 360.0) & 0xffffu);
        m->vn = (int32_t)(gs_ms * 100.0 * cos(trk * PI / 180.0));
        m->ve = (int32_t)(gs_ms * 100.0 * sin(trk * PI / 180.0));
        m->yaw_rate = (int32_t)((double)p->dir * w_deg * 524288.0 / 360.0);
    }
    m->disc.lights = V2_LIGHT_NAV | V2_LIGHT_BEACON;
    m->disc.engines = 3;
    m->disc.xpdr_code = (uint16_t)(01000u + (unsigned)p->i);
    m->disc.xpdr_mode = V2_XPDR_MODE_C;
}

gw *gw_start(const gw_config *cfg)
{
    static const char *const airlines[] = {"EIN", "RYR", "BAW", "DLH", "KLM", "AFR", "EAI", "UAE"};
    static const char *const types[] = {"A320", "B738", "A321", "E190", "A20N", "B77W", "A359", "CRJ9"};
    gw *w;
    v2srv_config vc;
    noise_keypair key;
    uint8_t priv[32];
    size_t i;
    int cid;
    if (cfg->pilots > GW_MAX_PILOTS)
        return NULL;
    w = calloc(1, sizeof *w);
    if (w == NULL)
        return NULL;
    w->cfg = *cfg;
    w->l = cfg->l;
    w->db = store_open(":memory:");
    if (w->db == NULL) {
        free(w);
        return NULL;
    }
    for (cid = 2000; cid < 2100; cid++) {
        store_user u;
        memset(&u, 0, sizeof u);
        u.cid = cid;
        memcpy(u.first_name, "Observer", 9);
        memcpy(u.password_hash, "x", 2);
        u.network_rating = 5;
        (void)store_user_create(w->db, &u);
    }
    if (crypto_random(priv, sizeof priv) != 0) {
        store_close(w->db);
        free(w);
        return NULL;
    }
    noise_keypair_from_private(&key, priv);
    crypto_wipe_mem(priv, sizeof priv);
    v2srv_config_defaults(&vc);
    vc.listen = cfg->listen ? cfg->listen : "127.0.0.1:0";
    vc.key = key;
    vc.auth = world_auth;
    vc.db = w->db;
    vc.build_threads = 1;
    vc.hs_threads = 0;
    vc.login_burst = 0; /* everyone comes from one address */
    vc.network_name = "openfsd demo";
    w->v = v2srv_start(&vc, w->l, NULL, NULL);
    crypto_wipe_mem(&key, sizeof key);
    if (w->v == NULL) {
        store_close(w->db);
        free(w);
        return NULL;
    }
    w->t0 = tp_driver_now();
    w->next_chat = w->t0 + CHATTER_US;
    for (i = 0; i < cfg->pilots; i++) {
        pilot *p = &w->p[i];
        v2c_config cc;
        int row = (int)(i / 5u) - 2, col = (int)(i % 5u) - 2;
        p->w = w;
        p->i = i;
        snprintf(p->label, sizeof p->label, "%s%u", airlines[i % 8u], (unsigned)(100u + i * 7u));
        p->type = types[(i * 3u) % 8u];
        gm_destination(cfg->lat, cfg->lon, 0.0, (double)row * 9.0, &p->clat, &p->clon);
        gm_destination(p->clat, p->clon, 90.0, (double)col * 9.0, &p->clat, &p->clon);
        p->radius_nm = 3.0 + (double)(i % 4u) * 2.0;
        p->gs_kt = 160.0 + 25.0 * (double)(i % 7u);
        p->alt_ft = 2000.0 + 1500.0 * (double)(i % 9u);
        p->phase_deg = (double)((i * 47u) % 360u);
        p->dir = i % 11u == 10u ? 0 : (i % 2u ? 1 : -1);
        if (p->dir == 0)
            p->alt_ft = 360.0;
        v2c_config_defaults(&cc);
        if (v2c_config_link(&cc, v2srv_join_link(w->v)) != 0) {
            gw_stop(w);
            return NULL;
        }
        cc.cid = (uint32_t)(1000u + i);
        cc.secret = GW_PASSWORD;
        cc.label = p->label;
        cc.real_name = "Demo Pilot";
        cc.client_name = "gui-world";
        cc.on_event = on_pilot;
        cc.ud = p;
        p->c = v2c_new(&cc, tp_driver_now());
        if (p->c == NULL || v2c_attach(p->c, w->l) != 0 || v2c_start(p->c, tp_driver_now()) != 0) {
            w->n = i + 1u;
            gw_stop(w);
            return NULL;
        }
        w->n = i + 1u;
    }
    return w;
}

void gw_stop(gw *w)
{
    size_t i;
    if (w == NULL)
        return;
    for (i = 0; i < w->n; i++)
        if (w->p[i].c != NULL) {
            v2c_stop(w->p[i].c, tp_driver_now());
            v2c_service(w->p[i].c);
            v2c_free(w->p[i].c);
        }
    if (w->v != NULL)
        v2srv_stop(w->v);
    if (w->db != NULL)
        store_close(w->db);
    free(w);
}

const char *gw_link(const gw *w) { return v2srv_join_link(w->v); }

int gw_timeout_ms(gw *w, int max_ms)
{
    uint64_t now = tp_driver_now(), next = UINT64_MAX;
    size_t i;
    int t = v2srv_timeout_ms(w->v, max_ms);
    for (i = 0; i < w->n; i++) {
        t = v2c_timeout_ms(w->p[i].c, t);
        if (v2c_online(w->p[i].c) && w->p[i].next_frame < next)
            next = w->p[i].next_frame;
    }
    if (next != UINT64_MAX) {
        uint64_t ms = next > now ? (next - now + 999u) / 1000u : 0u;
        if (ms < (uint64_t)t)
            t = (int)ms;
    }
    return t;
}

void gw_service(gw *w)
{
    static const char *const lines[] = {"request descent", "leaving FL100", "established on the localiser",
                                        "with you, climbing", "ready for departure", "say again?"};
    uint64_t now = tp_driver_now();
    size_t i;
    v2srv_service(w->v);
    for (i = 0; i < w->n; i++) {
        pilot *p = &w->p[i];
        if (!v2c_online(p->c))
            continue;
        if (!p->filed)
            file_plan(p);
        if (now >= p->next_frame) {
            v2_motion m;
            truth(p, now, w->t0, &m);
            (void)v2c_set_own(p->c, &m, now);
            p->next_frame = now + FRAME_US;
        }
    }
    if (w->cfg.chatter && w->n > 0 && now >= w->next_chat) {
        pilot *p = &w->p[w->chat_seq % w->n];
        char text[96];
        snprintf(text, sizeof text, "%s %s", p->label, lines[w->chat_seq % 6u]);
        (void)gw_pilot_say(w, p->i, 0, text);
        w->chat_seq++;
        w->next_chat = now + CHATTER_US;
    }
    for (i = 0; i < w->n; i++)
        v2c_service(w->p[i].c);
}

size_t gw_online(const gw *w)
{
    size_t i, n = 0;
    for (i = 0; i < w->n; i++)
        n += v2c_online(w->p[i].c) != 0;
    return n;
}

size_t gw_planned(const gw *w)
{
    size_t i, n = 0;
    for (i = 0; i < w->n; i++)
        n += w->p[i].filed >= 1;
    return n;
}

v2c *gw_pilot(gw *w, size_t i) { return i < w->n ? w->p[i].c : NULL; }
const char *gw_pilot_label(const gw *w, size_t i) { return i < w->n ? w->p[i].label : ""; }

const char *gw_pilot_text(const gw *w, size_t i, uint64_t *from)
{
    if (i >= w->n)
        return "";
    if (from)
        *from = w->p[i].text_from;
    return w->p[i].text;
}

int gw_pilot_say(gw *w, size_t i, uint64_t to, const char *text)
{
    v2_msg m;
    if (i >= w->n || !v2c_online(w->p[i].c))
        return -1;
    v2_msg_init(&m, V2_MSG_TEXT);
    if (to != 0) {
        m.u.text.to.kind = V2_DEST_SESSION;
        m.u.text.to.session = to;
    } else {
        m.u.text.to.kind = V2_DEST_FREQUENCY;
        m.u.text.to.nfreq = 1;
        m.u.text.to.freq_khz[0] = 122800;
    }
    m.u.text.text = slice_cstr(text);
    return v2c_send(w->p[i].c, &m);
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: demo traffic (cfg.demo_pilots, docs/v2-server.md).
 *
 * Simulated aircraft the server flies itself, so a network with nobody on
 * it still has something to show. Each one is a world entity without a
 * connection (it observes nothing, so it adds no demand), fed through a
 * sender filter like a plaintext client's positions: v2 clients get it
 * bound and its STATE by tier like anyone else's. With an FSD server it
 * also has an FSD peer, so plaintext clients and the web view list it; the
 * peer gets an `@` every 5 s while plaintext clients are online, every
 * 30 s otherwise (as v2 sessions' peers do).
 *
 * They fly circles 3 to 9 nm across, at 2,000 to 14,000 ft, in a square
 * grid 9 nm apart around (demo_lat, demo_lon). A kicked one (the web
 * view, a supervisor) leaves and comes back DEMO_RESPAWN_MS later. While
 * nobody could see them (nobody connected, no live stream of the website)
 * they stand still, and then fly on from there. They
 * file no flight plans and answer no messages: nothing about them is ever
 * written to the store.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/text.h"
#include "text/server.h"
#include "v2/fsdmotion.h"
#include "v2srv/internal.h"

#define PI 3.14159265358979323846
#define TWO32 4294967296.0
#define DEMO_FRAME_MS 200u      /* simulator frames: 5 a second */
#define DEMO_RESPAWN_MS 60000u  /* a kicked one comes back after this */
#define DEMO_STANDS_MS 60000u   /* one that stands still is told again so often: its time is never old */
#define DEMO_CID 999000         /* + index: the CIDs they log in with */
#define DEMO_SPACING_NM 9.0

typedef struct v2s_demo {
    uint32_t magic;             /* V2S_DEMO_MAGIC: the first member (bridge.c tells peers apart by it) */
    v2srv *v;
    unsigned i;
    uint64_t id;
    uint32_t slot;              /* world slot; WORLD_NONE while away */
    fsd_peer *peer;             /* NULL without an FSD server (or no alias) */
    char label[V2_LABEL_MAX + 1];
    const char *type;
    double clat, clon;          /* centre of its circle */
    double radius_nm, gs_kt, alt_ft;
    double ang;                 /* degrees around the centre, true bearing from it */
    int dir;                    /* +1 clockwise, -1 counter-clockwise */
    v2_filter f;
    uint16_t seq;
    uint32_t last_ms;           /* network time ang was last advanced */
    uint32_t next_frame, next_fsd_pos, back_at;
    uint8_t up;                 /* in the world now */
    uint8_t stands;             /* told as standing still, since: */
    uint32_t stood_ms;
} v2s_demo;

static uint32_t lat_bin(double deg)
{
    double b = (deg + 90.0) * (TWO32 / 360.0);
    if (b < 0.0)
        b = 0.0;
    if (b > (double)V2_LAT_MAX)
        b = (double)V2_LAT_MAX;
    return (uint32_t)b;
}

static uint32_t lon_bin(double deg)
{
    double d = fmod(deg + 180.0, 360.0);
    if (d < 0.0)
        d += 360.0;
    d -= 180.0;
    return (uint32_t)((uint64_t)(int64_t)floor(d * (TWO32 / 360.0) + 0.5) & 0xffffffffu);
}

/* A point nm away on bearing brg (flat earth: circles of a few miles). */
static void offset(double lat, double lon, double brg_deg, double nm, double *lat2, double *lon2)
{
    double c = cos(lat * PI / 180.0);
    if (c < 0.05)
        c = 0.05;
    *lat2 = lat + nm * cos(brg_deg * PI / 180.0) / 60.0;
    *lon2 = lon + nm * sin(brg_deg * PI / 180.0) / (60.0 * c);
}

/* Where d is at network time now: a TURN state at t0 = now. */
static void truth(v2s_demo *d, uint32_t now, v2_motion *m)
{
    double w_deg = d->gs_kt / 3600.0 / (2.0 * PI * d->radius_nm) * 360.0; /* deg/s around the circle */
    double lat, lon, trk, gs_ms = d->gs_kt * 0.514444;
    int32_t dt = v2_time_diff(now, d->last_ms);
    if (dt > 0) {
        d->ang = fmod(d->ang + (double)d->dir * w_deg * (double)dt / 1000.0 + 360.0, 360.0);
        d->last_ms = now;
    }
    offset(d->clat, d->clon, d->ang, d->radius_nm, &lat, &lon);
    trk = fmod(d->ang + (double)d->dir * 90.0 + 360.0, 360.0);
    memset(m, 0, sizeof *m);
    m->t0 = now;
    m->kind = V2_MODEL_TURN;
    m->lat = lat_bin(lat);
    m->lon = lon_bin(lon);
    m->alt = (int32_t)(d->alt_ft * 30.48);
    m->hdg = (uint16_t)((uint32_t)(trk * 65536.0 / 360.0) & 0xffffu);
    m->vn = (int32_t)(gs_ms * 100.0 * cos(trk * PI / 180.0));
    m->ve = (int32_t)(gs_ms * 100.0 * sin(trk * PI / 180.0));
    m->yaw_rate = (int32_t)((double)d->dir * w_deg * 524288.0 / 360.0);
    m->disc.lights = V2_LIGHT_NAV | V2_LIGHT_BEACON | V2_LIGHT_STROBE;
    m->disc.engines = 3;
    m->disc.xpdr_code = (uint16_t)(01000u + d->i % 01000u);
    m->disc.xpdr_mode = V2_XPDR_MODE_C;
    v2_motion_canon(m);
}

/* From here, now: whatever the world knew of it is told anew. */
static void fly_on(v2s_demo *d, uint32_t now)
{
    v2_filter_params fp;
    v2_filter_params_default(&fp);
    v2_filter_init(&d->f, &fp);
    d->last_ms = now;
    d->next_frame = d->next_fsd_pos = now;
    d->stands = 0;
}

/* Its time does not pass. */
static void stand_still(v2srv *v, v2s_demo *d, uint32_t now)
{
    v2_motion m;
    d->last_ms = now;
    if (d->stands && v2_time_diff(now, d->stood_ms) < (int32_t)DEMO_STANDS_MS)
        return;
    truth(d, now, &m);
    m.kind = V2_MODEL_STATIC;
    v2_motion_canon(&m);
    m.seq = ++d->seq;
    world_update(v->wd, d->slot, &m);
    d->stands = 1;
    d->stood_ms = now;
}

static void demo_up(v2s_demo *d)
{
    v2srv *v = d->v;
    world_info in;
    d->back_at = v->now_ms + DEMO_RESPAWN_MS; /* if this fails: try again then */
    d->id = v2s_new_session_id(v);
    if (d->id == 0)
        return;
    memset(&in, 0, sizeof in);
    in.kind = V2_ROLE_PILOT;
    v2s_strcpy(in.label, sizeof in.label, d->label);
    in.cid = (uint32_t)(DEMO_CID + (int)d->i);
    in.rating = 1;
    v2s_strcpy(in.aircraft, sizeof in.aircraft, d->type);
    v2s_strcpy(in.real_name, sizeof in.real_name, "Demo Pilot");
    d->slot = world_add(v->wd, d->id, 0, &in, d); /* observes nothing */
    if (d->slot == WORLD_NONE)
        return;
    if (v->fsd != NULL) {
        fsd_peer_info pi;
        memset(&pi, 0, sizeof pi);
        pi.id = d->id;
        pi.label = d->label;
        pi.cid = (int)in.cid;
        pi.real_name = in.real_name;
        pi.rating = pi.max_rating = 1;
        pi.client_name = "openfsd demo";
        pi.ip = "";
        pi.user = d;
        d->peer = fsd_peer_add(v->fsd, &pi);
        if (d->peer == NULL)
            log_debug(TE(server_v2_log_demo_no_fsd_alias), d->label);
    }
    d->seq = 0;
    fly_on(d, v->now_ms);
    d->up = 1;
    v->ndemo_up++;
}

static void demo_down(v2s_demo *d, uint8_t reason, const char *why)
{
    v2srv *v = d->v;
    if (!d->up)
        return;
    if (d->peer != NULL)
        fsd_peer_remove(d->peer, why);
    d->peer = NULL;
    world_remove(v->wd, d->slot, reason);
    d->slot = WORLD_NONE;
    d->up = 0;
    v->ndemo_up--;
}

int v2s_demo_start(v2srv *v)
{
    static const char *const airlines[] = {"EIN", "RYR", "BAW", "DLH", "KLM", "AFR", "EAI", "UAE"};
    static const char *const types[] = {"A320", "B738", "A321", "E190", "A20N", "B77W", "A359", "CRJ9"};
    unsigned n = v->cfg.demo_pilots, cols, rows, i;
    if (n == 0)
        return 0;
    if (n > V2SRV_DEMO_MAX || !(v->cfg.demo_lat >= -80.0 && v->cfg.demo_lat <= 80.0) ||
        !(v->cfg.demo_lon >= -180.0 && v->cfg.demo_lon <= 180.0))
        return -1;
    v->demo = calloc(n, sizeof *v->demo);
    if (v->demo == NULL)
        return -1;
    for (cols = 1; cols * cols < n; cols++) {
    }
    rows = (n + cols - 1u) / cols;
    for (i = 0; i < n; i++) {
        v2s_demo *d = &v->demo[i];
        unsigned row = i / cols, col = i % cols;
        double north = ((double)row - (double)(rows - 1u) / 2.0) * DEMO_SPACING_NM;
        double east = ((double)col - (double)(cols - 1u) / 2.0) * DEMO_SPACING_NM;
        size_t k;
        d->magic = V2S_DEMO_MAGIC;
        d->v = v;
        d->i = i;
        d->slot = WORLD_NONE;
        memcpy(d->label, airlines[i % 8u], 3);
        k = v2s_putu(d->label, sizeof d->label, 3, 100u + i * 7u, 10);
        d->label[k] = '\0';
        d->type = types[(i * 3u) % 8u];
        offset(v->cfg.demo_lat, v->cfg.demo_lon, 0.0, north, &d->clat, &d->clon);
        offset(d->clat, d->clon, 90.0, east, &d->clat, &d->clon);
        d->radius_nm = 1.5 + (double)(i % 4u);
        d->gs_kt = 160.0 + 25.0 * (double)(i % 7u);
        d->alt_ft = 2000.0 + 1500.0 * (double)(i % 9u);
        d->ang = (double)((i * 47u) % 360u);
        d->dir = i % 2u ? 1 : -1;
        demo_up(d);
    }
    log_info(TE(server_v2_log_demo_traffic), n, v->cfg.demo_lat, v->cfg.demo_lon, (unsigned)v->ndemo_up);
    return 0;
}

static void fsd_position(v2srv *v, v2s_demo *d, const v2_motion *m)
{
    v2_fsd_position p;
    if (v2_fsd_from_motion(m, v->now_ms, V2_POS_PILOT, &p) != 0)
        return;
    p.rating = 1;
    p.flags |= V2_POS_HAS_PDELTA; /* 0: standard pressure */
    buf_reset(&v->lb);
    if (v2_fsd_put_position(&v->lb, slice_cstr(fsd_peer_alias(d->peer)), &p) != 0 || v->lb.err)
        return;
    v2s_bridge_lines(d->peer, v->lb.p, v->lb.len);
}

void v2s_demo_step(v2srv *v)
{
    uint32_t now = v->now_ms;
    unsigned i;
    int real, seen = !v->empty || v->watchers > 0;
    if (v->demo == NULL)
        return;
    real = v->fsd != NULL && fsd_real_online(v->fsd) > 0;
    for (i = 0; i < v->cfg.demo_pilots; i++) {
        v2s_demo *d = &v->demo[i];
        world_ent *e;
        v2_motion m, out;
        if (!d->up) {
            if (!v->draining && !v->stopping && v2_time_diff(now, d->back_at) >= 0)
                demo_up(d);
            continue;
        }
        if (!seen) {
            stand_still(v, d, now);
            continue;
        }
        if (d->stands)
            fly_on(d, now);
        if (v2_time_diff(now, d->next_frame) < 0)
            continue;
        d->next_frame = now + DEMO_FRAME_MS;
        if ((e = world_get(v->wd, d->slot)) == NULL)
            continue;
        truth(d, now, &m);
        v2_filter_set_demand(&d->f, &e->demand);
        if (v2_filter_step(&d->f, &m, &out) != 0) {
            out.seq = ++d->seq;
            v2_filter_commit(&d->f, &out);
            world_update(v->wd, d->slot, &out);
        }
        if (d->peer != NULL && v2_time_diff(now, d->next_fsd_pos) >= 0) {
            d->next_fsd_pos = now + v2s_fsd_pos_ms(v, real);
            fsd_position(v, d, &m); /* may close the peer (v2s_demo_peer_closed) */
        }
    }
}

/* A kicked one comes back also while nobody is here. */
uint64_t v2s_demo_due_in(const v2srv *v, uint64_t most_ms)
{
    unsigned i;
    for (i = 0; v->demo != NULL && v->ndemo_up < v->cfg.demo_pilots && i < v->cfg.demo_pilots; i++) {
        int32_t left = v2_time_diff(v->demo[i].back_at, v->now_ms);
        if (!v->demo[i].up && (left <= 0 || (uint64_t)left < most_ms))
            most_ms = left <= 0 ? 0 : (uint64_t)left;
    }
    return most_ms;
}

double v2s_demo_angle(const v2srv *v, unsigned i) { return v->demo[i].ang; }

void v2s_demo_peer_closed(void *v2srv_ud, void *demo)
{
    v2s_demo *d = demo;
    (void)v2srv_ud;
    if (d == NULL || d->magic != V2S_DEMO_MAGIC)
        return;
    d->peer = NULL; /* FSD freed it */
    demo_down(d, V2_UNBIND_KILLED, NULL);
    d->back_at = d->v->now_ms + DEMO_RESPAWN_MS;
    log_info(TE(server_v2_log_demo_removed), d->label, DEMO_RESPAWN_MS / 1000u);
}

uint64_t v2s_demo_id(const void *user)
{
    const v2s_demo *d = user;
    return d != NULL && d->magic == V2S_DEMO_MAGIC && d->up ? d->id : 0;
}

fsd_peer *v2s_demo_peer(v2srv *v, uint64_t id, uint32_t *slot)
{
    unsigned i;
    for (i = 0; v->demo != NULL && i < v->cfg.demo_pilots; i++) {
        if (v->demo[i].up && v->demo[i].id == id) {
            *slot = v->demo[i].slot;
            return v->demo[i].peer;
        }
    }
    return NULL;
}

void v2s_demo_free(v2srv *v)
{
    unsigned i;
    if (v->demo == NULL)
        return;
    for (i = 0; i < v->cfg.demo_pilots; i++)
        demo_down(&v->demo[i], V2_UNBIND_LOGOFF, TE(server_v2_log_closed_stopping));
    free(v->demo);
    v->demo = NULL;
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* See sbxpose.h. */
#include "gui/sbxpose.h"

#include "gui/model.h"

#include <math.h>
#include <string.h>

#define ALONE_S 2.0       /* so long an aircraft goes on without a word from the server */
#define QUIET_CM 50u      /* so little is not worth a blend: as in src/client */
#define QUIET_ATT 30u
/* an older server's */
#define SETTLE_S 0.5      /* a correction is made good in about three times this; a word that came later
                           * than this would draw an aircraft backwards */
#define JUMP_NM 0.2       /* moved farther than that: it was put there */

/* The shortest way from b to a, -180 to 180. */
static double turn(double a, double b)
{
    double d = fmod(a - b, 360.0);
    return d > 180.0 ? d - 360.0 : d < -180.0 ? d + 360.0 : d;
}

/* An older server's record has whole degrees and no rates: it goes straight on from there, and what the next one corrects is
 * made good over a moment. */
static int older(sbp_pose *p, const sbp_pose *was, const v2_sbx_aircraft *a, const sbp_frame *f)
{
    int word = was == NULL || was->lat_e7 != a->lat_e7 || was->lon_e7 != a->lon_e7 || was->rec_alt != a->alt_ft ||
               was->rec_hdg != a->hdg;
    double dir = a->hdg - f->magvar, alt, keep = exp(-f->dt / SETTLE_S);
    sbx_pt at;
    p->lat_e7 = a->lat_e7;
    p->lon_e7 = a->lon_e7;
    p->rec_alt = a->alt_ft;
    p->rec_hdg = a->hdg;
    p->gs_kt = a->gs_kt;
    p->track = a->track;
    p->age = word ? 0.0 : f->paused ? was->age : was->age + f->dt;
    p->age = p->age > ALONE_S ? ALONE_S : p->age;
    at.lat = a->lat_e7 * 1e-7;
    at.lon = a->lon_e7 * 1e-7;
    gm_destination(at.lat, at.lon, a->track, a->gs_kt * p->age / 3600.0, &at.lat, &at.lon);
    alt = a->alt_ft + a->vs_fpm * p->age / 60.0;
    if (word && was != NULL) {
        sbx_pt had = was->at; /* and it would be here now */
        if (!f->paused)
            gm_destination(had.lat, had.lon, a->track, a->gs_kt * f->dt / 3600.0, &had.lat, &had.lon);
        if (sbx_dist_nm(had, at) < JUMP_NM) {
            p->off_lat = had.lat - at.lat;
            p->off_lon = had.lon - at.lon;
            p->off_dir = turn(was->dir, dir);
            p->off_alt = was->alt_ft - alt;
        }
    } else if (was != NULL) {
        p->off_lat = was->off_lat;
        p->off_lon = was->off_lon;
        p->off_dir = was->off_dir;
        p->off_alt = was->off_alt;
    }
    p->off_lat *= keep;
    p->off_lon *= keep;
    p->off_dir *= keep;
    p->off_alt *= keep;
    p->at.lat = at.lat + p->off_lat;
    p->at.lon = at.lon + p->off_lon;
    p->dir = dir + p->off_dir;
    p->alt_ft = alt + p->off_alt;
    return (a->gs_kt > 0 && !f->paused) || fabs(p->off_dir) > 0.5 || fabs(p->off_lat) + fabs(p->off_lon) > 1e-6;
}

/* Now, or when it was given up to go on by itself. */
static uint32_t until(const sbp_pose *p, uint32_t now)
{
    uint32_t end = p->came + (uint32_t)(ALONE_S * 1000.0);
    return v2_time_diff(now, end) > 0 ? end : now;
}

int sbp_step(sbp_pose *p, const sbp_pose *was, const v2_sbx_aircraft *a, const sbp_frame *f)
{
    v2_motion m;
    v2_pose at;
    uint32_t t;
    double vs;
    memset(p, 0, sizeof *p);
    p->id = a->session;
    if (!v2_sbx_motion(a, &m))
        return older(p, was, a, f);
    p->told = 1;
    p->m = m;
    if (was != NULL && was->told) {
        p->blend = was->blend;
        p->came = was->came;
    }
    if (was == NULL || !was->told) {
        p->came = f->net_ms; /* placed */
    } else if (m.t0 != was->m.t0 || m.flags != was->m.flags) { /* a new one */
        v2_blend_pose(&was->blend, &was->m, until(was, f->net_ms), &at);
        v2_blend_start(&p->blend, &at, &m, f->net_ms, QUIET_CM, QUIET_ATT);
        p->came = f->net_ms;
    }
    t = until(p, f->net_ms);
    v2_blend_pose(&p->blend, &p->m, t, &at);
    gm_pose_to(&at, &p->at.lat, &p->at.lon, &p->alt_ft, &p->gs_kt, &p->track, &p->dir, &vs);
    if (p->gs_kt < 0.5)
        p->track = p->dir;
    p->bank = at.bank * (360.0 / 65536.0);
    p->pitch = at.pitch * (360.0 / 65536.0);
    p->age = (m.flags & V2_MF_PAUSED) ? 0.0 : fmax(0.0, v2_time_diff(t, m.t0) / 1000.0);
    return t == f->net_ms && (at.vn != 0 || at.ve != 0 || at.vu != 0 || m.yaw_rate != 0 ||
                              v2_time_diff(t, p->blend.start + p->blend.dur_ms) < 0);
}

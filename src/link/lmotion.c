/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The link's motion jobs (see lmotion.h). */
#include "link/lmotion.h"

#include <string.h>

#include "v2/fsdmotion.h"

#define YAW_MAX V2_RATE_PER_DEG(6)     /* a derived turn rate beyond 6 deg/s is noise */
#define TURN_MIN_GS_CMS 1500           /* derive turns only when moving (15 m/s) */
#define REST_CMS 26                    /* 0.5 kt */
#define AIRBORNE_AGL_MIN_E2 20000      /* 200 ft: see lnk_down_line */
#define TELEPORT_BASE_CM 100000        /* 1 km beyond what the speed explains */

static int32_t clamp(int64_t v, int32_t lim) { return v < -lim ? -lim : v > lim ? lim : (int32_t)v; }

void lnk_up_init(lnk_up *u) { memset(u, 0, sizeof *u); }

void lnk_up_now(const lnk_up *u, uint32_t now, v2_motion *out)
{
    v2_pose p;
    v2_rates r;
    *out = u->truth;
    if (!u->have)
        return;
    v2_model(&u->truth, now, &p);
    v2_model_rates(&u->truth, now, &r);
    out->t0 = now;
    out->kind = V2_MODEL_FULL;
    out->lat = p.lat;
    out->lon = p.lon;
    out->alt = p.alt;
    out->hdg = p.hdg;
    out->pitch = p.pitch;
    out->bank = p.bank;
    out->vn = p.vn;
    out->ve = p.ve;
    out->vu = p.vu;
    out->yaw_rate = r.yaw;
    out->roll_rate = r.roll;
    out->pitch_rate = r.pitch;
    out->acc_along = r.acc_along;
    out->acc_vert = r.acc_vert;
    out->flags &= (uint8_t)~V2_MF_TELEPORT;
    v2_motion_canon(out);
}

static uint64_t gs_of(const v2_motion *m) { return v2_isqrt((uint64_t)((int64_t)m->vn * m->vn + (int64_t)m->ve * m->ve)); }

int lnk_up_feed(lnk_up *u, const v2_fsd_position *p, uint32_t now, v2_motion *out)
{
    v2_motion m, prev = u->truth;
    int had = u->have;
    if (p->kind == V2_POS_PILOT && u->have_vel && (uint32_t)(now - u->vel_ms) < LNK_VEL_FRESH_MS) {
        /* The velocity packets carry the kinematics; `@` adds the transponder. */
        lnk_up_now(u, now, &m);
        if (p->squawk <= V2_XPDR_CODE_MAX)
            m.disc.xpdr_code = p->squawk;
        m.disc.xpdr_mode = (uint8_t)(p->xpdr_mode == 'Y'   ? V2_XPDR_IDENT
                                     : p->xpdr_mode == 'N' ? V2_XPDR_MODE_C
                                                           : V2_XPDR_STANDBY);
        u->truth = m;
        *out = m;
        return 0;
    }
    if (!had)
        memset(&m, 0, sizeof m);
    else
        m = u->truth;
    if (v2_motion_from_fsd(p, now, &m) != 0)
        return -1;
    if (p->kind == V2_POS_ATC) {
        u->truth = m;
        u->have = 1;
        *out = m;
        return 0;
    }
    if (p->kind == V2_POS_FAST || p->kind == V2_POS_SLOW || p->kind == V2_POS_STOPPED) {
        uint32_t dt = now - u->vel_ms;
        if (p->kind != V2_POS_STOPPED && u->have_vel && dt >= 100u && dt <= 2000u) {
            /* FSD carries no accelerations: from successive velocities. */
            int64_t dgs = (int64_t)gs_of(&m) - (int64_t)gs_of(&prev);
            m.acc_along = clamp(dgs * 1000 / (int64_t)dt, V2_ACC_MAX);
            m.acc_vert = clamp(((int64_t)m.vu - prev.vu) * 1000 / (int64_t)dt, V2_ACC_MAX);
        }
        if (p->agl_ft_e2 <= LNK_GROUND_AGL_E2 && m.vu < LNK_GROUND_VS_CMS && m.vu > -LNK_GROUND_VS_CMS)
            m.flags |= V2_MF_ON_GROUND;
        u->have_vel = 1;
        u->vel_ms = now;
    } else { /* @ alone (no velocity packets from this client) */
        uint32_t dt = now - u->slow_ms;
        if (u->have_slow && dt >= 1000u && dt <= 20000u) {
            int32_t dh = v2_ang16_diff(m.hdg, u->slow_hdg);
            int64_t yaw = (int64_t)dh * 8 * 1000 / (int64_t)dt;
            if (!(m.flags & V2_MF_ON_GROUND))
                m.vu = clamp(((int64_t)m.alt - u->slow_alt) * 1000 / (int64_t)dt, V2_VEL_V_MAX);
            m.yaw_rate = gs_of(&m) >= TURN_MIN_GS_CMS && yaw <= YAW_MAX && yaw >= -YAW_MAX ? (int32_t)yaw : 0;
        }
        u->have_slow = 1;
        u->slow_ms = now;
        u->slow_alt = m.alt;
        u->slow_hdg = m.hdg;
    }
    if (had) {
        /* A jump the speed does not explain is a teleport (slew, a new
         * flight): receivers snap instead of blending. */
        v2_pose pp, np;
        uint32_t dt = now - prev.t0, d;
        uint64_t sp = gs_of(&prev) > gs_of(&m) ? gs_of(&prev) : gs_of(&m);
        v2_model(&prev, now, &pp);
        v2_pose_of(&m, &np);
        d = v2_dist_cm(&pp, &np, 1);
        if (dt < 3600000u && (uint64_t)d > TELEPORT_BASE_CM + sp * dt / 1000u * 2u)
            m.flags |= V2_MF_TELEPORT;
    }
    v2_motion_canon(&m);
    u->truth = m;
    u->have = 1;
    *out = m;
    return 0;
}

int lnk_at_rest(const v2_motion *m, uint32_t now)
{
    v2_pose p;
    if (m->kind == V2_MODEL_STATIC)
        return 1;
    v2_model(m, now, &p);
    return v2_isqrt((uint64_t)((int64_t)p.vn * p.vn + (int64_t)p.ve * p.ve)) < REST_CMS && p.vu < REST_CMS &&
           p.vu > -REST_CMS;
}

int lnk_down_line(buf *out, slice name, const v2_motion *m, uint32_t now, int kind, int rating, const lnk_atc *atc,
                  int32_t pdelta_ft)
{
    v2_fsd_position p;
    int k = kind;
    if (k == V2_POS_SLOW && lnk_at_rest(m, now))
        k = V2_POS_STOPPED;
    if (v2_fsd_from_motion(m, now, k == V2_POS_ATC ? V2_POS_PILOT : k, &p) != 0)
        return -1;
    p.rating = rating;
    if (k == V2_POS_ATC) {
        p.kind = V2_POS_ATC;
        p.flags = V2_POS_HAS_ELEVATION;
        p.elevation = 0;
        p.facility = atc ? atc->facility : 0;
        p.vis_range_nm = atc ? atc->range_nm : 0;
        p.nfreq = atc ? atc->nfreq : 0;
        if (atc)
            memcpy(p.freq_khz, atc->freq_khz, sizeof p.freq_khz);
        if (p.nfreq == 0) {
            p.nfreq = 1;
            p.freq_khz[0] = 199998u; /* FSD 99998: no frequency */
        }
    } else if (k == V2_POS_PILOT) {
        p.flags = V2_POS_HAS_PDELTA; /* VRC needs all ten fields */
        p.pdelta_ft = pdelta_ft;
    } else {
        /* v2 has no height above ground: 0 on the ground (receivers place
         * it on their own terrain, as v2 does); in the air the altitude, at
         * least 200 ft, so xPilot never takes an airborne aircraft's AGL for
         * terrain data (it does below 100 ft). */
        p.flags = V2_POS_HAS_NOSE_GEAR;
        p.nose_gear_e2 = 0;
        if (m->flags & V2_MF_ON_GROUND)
            p.agl_ft_e2 = 0;
        else
            p.agl_ft_e2 = p.alt_ft_e2 > AIRBORNE_AGL_MIN_E2 ? p.alt_ft_e2 : AIRBORNE_AGL_MIN_E2;
    }
    return v2_fsd_put_position(out, name, &p) == 0 && !out->err ? 0 : -1;
}

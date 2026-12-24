/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* FSD positions <-> motion state (see fsdmotion.h). */
#include "v2/fsdmotion.h"

#include <string.h>

#define LAT_E7_MAX 900000000LL
#define TURN_E7 3600000000LL          /* 360 degrees x 1e7 */
#define TWO32 4294967296LL
#define KT_CMS_E4 514444LL            /* 1 kt = 51.4444 cm/s */
#define RAD_E4_PER_TURN_E3 62831853LL /* 2 pi x 1e4, x 1e3 */
#define ROT_E4_CLAMP 200000           /* 20 rad/s: beyond V2_RATE_MAX */
#define FT_E2_CM 3048LL               /* ft x 100 -> cm: x 3048 / 10000 */
#define GROUND_SLACK_E2 5000          /* 50 ft below the terrain may still be right */
#define AIRBORNE_AGL_MIN_E2 20000     /* 200 ft: see agl_of */

static int32_t clamp32(int64_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : (int32_t)v; }

/* PBH field (10 bits, 1/1024 turn, FSD stores the negated angle for pitch
 * and bank) -> 16-bit angle. */
static uint16_t pbh_angle(uint32_t bits, int negate)
{
    uint32_t a = (bits & 0x3ffu) << 6;
    return (uint16_t)((negate ? 0x10000u - a : a) & 0xffffu);
}

static int16_t s16(uint16_t v) { return (int16_t)(v >= 0x8000u ? (int32_t)v - 65536 : (int32_t)v); }

/* rad/s x 1e4 -> rate units (2^-19 turn/s) */
static int32_t rot_to_rate(int32_t e4)
{
    int64_t v = clamp32(e4, -ROT_E4_CLAMP, ROT_E4_CLAMP);
    return (int32_t)v2_rdiv(v * 524288 * 1000, RAD_E4_PER_TURN_E3);
}

/* rate units -> rad/s x 1e4 */
static int32_t rate_to_rot(int32_t r) { return (int32_t)v2_rdiv((int64_t)r * RAD_E4_PER_TURN_E3, 524288LL * 1000); }

int v2_motion_from_fsd(const v2_fsd_position *p, uint32_t t0, v2_motion *truth)
{
    v2_motion m;
    v2_rates r;
    int64_t lat, lon;
    if (p->kind < V2_POS_PILOT || p->kind > V2_POS_ATC || p->lat_e7 < -LAT_E7_MAX || p->lat_e7 > LAT_E7_MAX)
        return -1;
    m = *truth;
    m.t0 = t0;
    m.kind = V2_MODEL_FULL;
    m.acc_along = m.acc_vert = 0;
    lat = v2_rdiv(((int64_t)p->lat_e7 + LAT_E7_MAX) * TWO32, TURN_E7);
    m.lat = (uint32_t)lat; /* 0 .. 2^31 */
    lon = v2_rdiv((int64_t)p->lon_e7 * TWO32, TURN_E7);
    m.lon = (uint32_t)((uint64_t)lon & 0xffffffffu);
    if (p->kind == V2_POS_ATC) {
        m.kind = V2_MODEL_STATIC;
        m.flags = V2_MF_ON_GROUND;
        m.alt = 0;
        m.hdg = 0;
        m.pitch = m.bank = 0;
        m.vn = m.ve = m.vu = 0;
        m.yaw_rate = m.roll_rate = m.pitch_rate = 0;
        v2_motion_canon(&m);
        *truth = m;
        return 0;
    }
    m.flags = (uint8_t)(((p->pbh >> 1) & 1u) ? V2_MF_ON_GROUND : 0u);
    m.alt = clamp32(v2_rdiv((int64_t)p->alt_ft_e2 * FT_E2_CM, 10000), V2_ALT_MIN, V2_ALT_MAX);
    m.hdg = pbh_angle(p->pbh >> 2, 0);
    m.pitch = s16(pbh_angle(p->pbh >> 22, 1));
    m.bank = s16(pbh_angle(p->pbh >> 12, 1));
    switch (p->kind) {
    case V2_POS_FAST:
    case V2_POS_SLOW: /* FSD order: x east, y up, z north; pitch, heading, bank rate */
        m.ve = clamp32(v2_rdiv(p->vel_e4[0], 100), -V2_VEL_H_MAX, V2_VEL_H_MAX);
        m.vu = clamp32(v2_rdiv(p->vel_e4[1], 100), -V2_VEL_V_MAX, V2_VEL_V_MAX);
        m.vn = clamp32(v2_rdiv(p->vel_e4[2], 100), -V2_VEL_H_MAX, V2_VEL_H_MAX);
        /* Body rates; those about the pitch and bank axes are negated on the
         * wire, like the angles in PBH. */
        memset(&r, 0, sizeof r);
        r.pitch = -rot_to_rate(p->rot_e4[0]);
        r.yaw = rot_to_rate(p->rot_e4[1]);
        r.roll = -rot_to_rate(p->rot_e4[2]);
        v2_rates_from_body(m.pitch, m.bank, &r);
        m.pitch_rate = r.pitch;
        m.yaw_rate = r.yaw;
        m.roll_rate = r.roll;
        break;
    case V2_POS_STOPPED:
        m.vn = m.ve = m.vu = 0;
        m.yaw_rate = m.roll_rate = m.pitch_rate = 0;
        break;
    default: { /* @: ground speed along the heading */
        int64_t gs = v2_rdiv((int64_t)clamp32(p->groundspeed_kt, 0, 5000) * KT_CMS_E4, 10000);
        uint32_t h = (uint32_t)m.hdg << 16;
        m.vn = (int32_t)v2_rdiv(gs * v2_cos(h), 1 << 30);
        m.ve = (int32_t)v2_rdiv(gs * v2_sin(h), 1 << 30);
        m.vu = 0;
        m.disc.xpdr_code = (uint16_t)(p->squawk & V2_XPDR_CODE_MAX);
        m.disc.xpdr_mode = (uint8_t)(p->xpdr_mode == 'Y'   ? V2_XPDR_IDENT
                                     : p->xpdr_mode == 'N' ? V2_XPDR_MODE_C
                                                           : V2_XPDR_STANDBY);
        break;
    }
    }
    v2_motion_canon(&m);
    *truth = m;
    return 0;
}

/* The height above ground of ^ #SL #ST while the terrain below is not known
 * (v2_fsd_set_ground). Pilot clients use it: near the ground they fit others to their own terrain with it (below
 * about 100 ft). So 0 on the ground, where receivers of v2 do the same, and
 * in the air the altitude, but at least AIRBORNE_AGL_MIN_E2: an aircraft in
 * the air is never taken for one near the ground, wherever sea level is. */
static int32_t agl_of(const v2_motion *m, int32_t alt_ft_e2)
{
    if (m->flags & V2_MF_ON_GROUND)
        return 0;
    return alt_ft_e2 > AIRBORNE_AGL_MIN_E2 ? alt_ft_e2 : AIRBORNE_AGL_MIN_E2;
}

void v2_fsd_set_ground(v2_fsd_position *p, int32_t ground_ft)
{
    int64_t h = (int64_t)p->alt_ft_e2 - (int64_t)ground_ft * 100;
    /* Twice the limit: it climbs while "not low any more" is on its way. A
     * little below the terrain: the two were not measured together. */
    if (p->kind != V2_POS_PILOT && h > -GROUND_SLACK_E2 && h < 2 * V2_GROUND_LOW_FT * 100)
        p->agl_ft_e2 = h > 0 ? (int32_t)h : 0;
}

int v2_fsd_ground(const v2_fsd_position *p, int32_t *ground_ft)
{
    int64_t ft;
    int on_ground = (int)((p->pbh >> 1) & 1u);
    if (p->kind != V2_POS_FAST && p->kind != V2_POS_SLOW && p->kind != V2_POS_STOPPED)
        return -1;
    /* 0 in the air: a client that does not fill the field in */
    if (p->agl_ft_e2 >= V2_GROUND_LOW_FT * 100 || p->agl_ft_e2 <= (on_ground ? -GROUND_SLACK_E2 : 0))
        return 0;
    ft = v2_rdiv((int64_t)p->alt_ft_e2 - p->agl_ft_e2, 100);
    if (ft < -V2_GROUND_MAX_FT || ft > V2_GROUND_MAX_FT)
        return 0;
    *ground_ft = (int32_t)ft;
    return 1;
}

int v2_fsd_from_motion(const v2_motion *m, uint32_t now, int kind, v2_fsd_position *out)
{
    v2_pose p;
    v2_rates r;
    int64_t lat_e7, lon_e7;
    uint32_t pitch, bank;
    if (kind != V2_POS_FAST && kind != V2_POS_SLOW && kind != V2_POS_STOPPED && kind != V2_POS_PILOT)
        return -1;
    v2_model(m, now, &p);
    v2_model_rates(m, now, &r);
    memset(out, 0, sizeof *out);
    out->kind = (uint8_t)kind;
    lat_e7 = v2_rdiv((int64_t)p.lat * TURN_E7, TWO32) - LAT_E7_MAX;
    lon_e7 = v2_rdiv(((int64_t)p.lon - (p.lon >= 0x80000000u ? TWO32 : 0)) * TURN_E7, TWO32); /* -180..180 */
    out->lat_e7 = (int32_t)lat_e7;
    out->lon_e7 = (int32_t)lon_e7;
    out->alt_ft_e2 = clamp32(v2_rdiv((int64_t)p.alt * 10000, FT_E2_CM), INT32_MIN, INT32_MAX);
    pitch = ((0x10000u - (uint32_t)(uint16_t)p.pitch) & 0xffffu) >> 6;
    bank = ((0x10000u - (uint32_t)(uint16_t)p.bank) & 0xffffu) >> 6;
    out->pbh = pitch << 22 | bank << 12 | (uint32_t)(p.hdg >> 6) << 2 |
               ((m->flags & V2_MF_ON_GROUND) ? 1u : 0u) << 1;
    if (kind != V2_POS_PILOT) {
        out->agl_ft_e2 = agl_of(m, out->alt_ft_e2);
        out->flags = V2_POS_HAS_NOSE_GEAR; /* 0: the lines need the field */
    }
    if (kind == V2_POS_FAST || kind == V2_POS_SLOW) {
        out->vel_e4[0] = clamp32((int64_t)p.ve * 100, INT32_MIN, INT32_MAX);
        out->vel_e4[1] = clamp32((int64_t)p.vu * 100, INT32_MIN, INT32_MAX);
        out->vel_e4[2] = clamp32((int64_t)p.vn * 100, INT32_MIN, INT32_MAX);
        v2_rates_to_body(p.pitch, p.bank, &r);
        out->rot_e4[0] = -rate_to_rot(r.pitch); /* negated, like PBH */
        out->rot_e4[1] = rate_to_rot(r.yaw);
        out->rot_e4[2] = -rate_to_rot(r.roll);
    } else if (kind == V2_POS_PILOT) {
        uint64_t gs = v2_isqrt((uint64_t)((int64_t)p.vn * p.vn + (int64_t)p.ve * p.ve));
        out->groundspeed_kt = (int32_t)v2_rdiv((int64_t)gs * 10000, KT_CMS_E4);
        out->squawk = m->disc.xpdr_code;
        out->xpdr_mode = m->disc.xpdr_mode == V2_XPDR_IDENT ? 'Y' : m->disc.xpdr_mode == V2_XPDR_MODE_C ? 'N' : 'S';
    }
    return 0;
}

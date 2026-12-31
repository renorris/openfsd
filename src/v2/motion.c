/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The v2 motion model: integer and fixed-point only (see motion.h and
 * docs/protocol-v2-motion.md, which this file implements step by step).
 *
 * Overflow discipline: every product below is bounded by the clamps applied
 * on entry (velocity, rates, accelerations, horizon); the bound is noted
 * where it is tightest. Right shifts are never applied to negative values
 * (implementation-defined in C99): signed scaling goes through v2_rdiv.
 */
#include "v2/motion.h"

#include "v2/sintab.h"

#define Q30 (INT64_C(1) << 30)
/* round(pi * 2^20) */
#define PI_Q20 INT64_C(3294199)
/* Smallest cosine used to scale longitude: about 89.94 degrees latitude. */
#define COS_MIN_Q30 (INT64_C(1) << 20)
/* Accelerations use the ground velocity's direction from 1 m/s up. */
#define DIR_MIN_CMS 100

/* ---- arithmetic -------------------------------------------------------------- */

int32_t v2_time_diff(uint32_t a, uint32_t b)
{
    uint32_t d = a - b;
    if (d <= 0x7fffffffu)
        return (int32_t)d;
    return -(int32_t)(~d) - 1;
}

int32_t v2_seq_diff(uint16_t a, uint16_t b)
{
    uint32_t d = (uint32_t)(a - b) & 0xffffu;
    return d >= 0x8000u ? (int32_t)d - 65536 : (int32_t)d;
}

int64_t v2_rdiv(int64_t a, int64_t b)
{
    int64_t q = a / b, r = a % b;
    if (r >= 0) {
        if (r >= b - r)
            q++;
    } else {
        if (-r >= b + r)
            q--;
    }
    return q;
}

/* Signed divisor allowed (non-zero). */
static int64_t rdiv_s(int64_t a, int64_t b)
{
    return b < 0 ? v2_rdiv(-a, -b) : v2_rdiv(a, b);
}

int32_t v2_sin(uint32_t angle)
{
    uint32_t quad = angle >> 30, a = angle & 0x3fffffffu, p, i, f;
    int64_t v;
    p = (quad & 1u) ? 0x40000000u - a : a; /* 0 .. 2^30 */
    i = p >> 20;
    f = p & 0xfffffu;
    if (i >= 1024u) {
        v = V2_SIN_Q30[1024];
    } else {
        int64_t lo = V2_SIN_Q30[i], hi = V2_SIN_Q30[i + 1u];
        v = lo + (((hi - lo) * (int64_t)f + (INT64_C(1) << 19)) >> 20); /* hi >= lo */
    }
    return (int32_t)((quad & 2u) ? -v : v);
}

int32_t v2_cos(uint32_t angle) { return v2_sin(angle + 0x40000000u); }

uint64_t v2_isqrt(uint64_t x)
{
    uint64_t r = 0, bit = UINT64_C(1) << 62;
    while (bit > x)
        bit >>= 2;
    while (bit != 0) {
        if (x >= r + bit) {
            x -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return r;
}

int32_t v2_ang16_diff(uint16_t a, uint16_t b) { return v2_seq_diff(a, b); }

int64_t v2_lon_diff(uint32_t a, uint32_t b) { return (int64_t)v2_time_diff(a, b); }

static uint32_t u32_of(int64_t v) { return (uint32_t)((uint64_t)v & 0xffffffffu); }

static uint16_t u16_add(uint16_t a, int64_t d) { return (uint16_t)(((uint64_t)a + (uint64_t)d) & 0xffffu); }

static int16_t s16_add(int16_t a, int64_t d)
{
    uint32_t u = (uint32_t)(((uint64_t)(int64_t)a + (uint64_t)d) & 0xffffu);
    return (int16_t)(u >= 0x8000u ? (int32_t)u - 65536 : (int32_t)u);
}

static int64_t clamp64(int64_t v, int64_t lo, int64_t hi) { return v < lo ? lo : v > hi ? hi : v; }

static int32_t clamp32(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }

/* (n, e) rotated clockwise (towards east) by a 32-bit binary angle, scaled
 * by 2^30. |n|, |e| < 2^32 keeps the result below 2^63. */
static void rot_q30(int64_t n, int64_t e, uint32_t ang, int64_t *on, int64_t *oe)
{
    int64_t c = v2_cos(ang), s = v2_sin(ang);
    *on = n * c - e * s;
    *oe = n * s + e * c;
}

/* ---- state ---------------------------------------------------------------------- */

int v2_discrete_eq(const v2_discrete *a, const v2_discrete *b)
{
    return a->lights == b->lights && a->config == b->config && a->flaps == b->flaps &&
           a->engines == b->engines && a->xpdr_code == b->xpdr_code && a->xpdr_mode == b->xpdr_mode;
}

static int in32(int32_t v, int32_t lim) { return v >= -lim && v <= lim; }

int v2_motion_valid(const v2_motion *m)
{
    if (m->kind > V2_MODEL_FULL || (m->flags & ~V2_MF_ALL) != 0)
        return 0;
    if ((m->flags & V2_MF_PAUSED) && m->kind != V2_MODEL_STATIC)
        return 0;
    if (m->lat > V2_LAT_MAX || m->alt < V2_ALT_MIN || m->alt > V2_ALT_MAX)
        return 0;
    if (!in32(m->vn, V2_VEL_H_MAX) || !in32(m->ve, V2_VEL_H_MAX) || !in32(m->vu, V2_VEL_V_MAX) ||
        !in32(m->yaw_rate, V2_RATE_MAX) || !in32(m->roll_rate, V2_RATE_MAX) ||
        !in32(m->pitch_rate, V2_RATE_MAX) || !in32(m->acc_along, V2_ACC_MAX) || !in32(m->acc_vert, V2_ACC_MAX))
        return 0;
    if (m->kind < V2_MODEL_LINEAR && (m->vn != 0 || m->ve != 0 || m->vu != 0))
        return 0;
    if (m->kind < V2_MODEL_TURN && m->yaw_rate != 0)
        return 0;
    if (m->kind < V2_MODEL_FULL &&
        (m->acc_along != 0 || m->acc_vert != 0 || m->roll_rate != 0 || m->pitch_rate != 0))
        return 0;
    if ((m->flags & V2_MF_ON_GROUND) && (m->vu != 0 || m->acc_vert != 0))
        return 0;
    if ((m->disc.config & ~V2_CFG_ALL) != 0 || m->disc.flaps > V2_FLAPS_MAX ||
        m->disc.xpdr_code > V2_XPDR_CODE_MAX || m->disc.xpdr_mode > V2_XPDR_MODE_MAX)
        return 0;
    return 1;
}

void v2_motion_canon(v2_motion *m)
{
    m->kind &= 3u;
    m->flags &= V2_MF_ALL;
    if (m->flags & V2_MF_PAUSED)
        m->kind = V2_MODEL_STATIC;
    if (m->lat > V2_LAT_MAX)
        m->lat = V2_LAT_MAX;
    m->alt = clamp32(m->alt, V2_ALT_MIN, V2_ALT_MAX);
    m->vn = clamp32(m->vn, -V2_VEL_H_MAX, V2_VEL_H_MAX);
    m->ve = clamp32(m->ve, -V2_VEL_H_MAX, V2_VEL_H_MAX);
    m->vu = clamp32(m->vu, -V2_VEL_V_MAX, V2_VEL_V_MAX);
    m->yaw_rate = clamp32(m->yaw_rate, -V2_RATE_MAX, V2_RATE_MAX);
    m->roll_rate = clamp32(m->roll_rate, -V2_RATE_MAX, V2_RATE_MAX);
    m->pitch_rate = clamp32(m->pitch_rate, -V2_RATE_MAX, V2_RATE_MAX);
    m->acc_along = clamp32(m->acc_along, -V2_ACC_MAX, V2_ACC_MAX);
    m->acc_vert = clamp32(m->acc_vert, -V2_ACC_MAX, V2_ACC_MAX);
    if (m->kind < V2_MODEL_LINEAR)
        m->vn = m->ve = m->vu = 0;
    if (m->kind < V2_MODEL_TURN)
        m->yaw_rate = 0;
    if (m->kind < V2_MODEL_FULL)
        m->acc_along = m->acc_vert = m->roll_rate = m->pitch_rate = 0;
    if (m->flags & V2_MF_ON_GROUND)
        m->vu = m->acc_vert = 0;
    m->disc.config &= V2_CFG_ALL;
    if (m->disc.flaps > V2_FLAPS_MAX)
        m->disc.flaps = V2_FLAPS_MAX;
    if (m->disc.xpdr_code > V2_XPDR_CODE_MAX)
        m->disc.xpdr_code = V2_XPDR_CODE_MAX;
    if (m->disc.xpdr_mode > V2_XPDR_MODE_MAX)
        m->disc.xpdr_mode = V2_XPDR_STANDBY;
}

void v2_pose_of(const v2_motion *m, v2_pose *out) { v2_model(m, m->t0, out); }

/* ---- body rates ------------------------------------------------------------------ */

#define COS_PITCH_FULL_Q30 INT64_C(186453111) /* cos(V2_PITCH_FULL_DEG) */

static uint32_t ang32(int16_t a) { return (uint32_t)(uint16_t)a << 16; }

static int32_t rate_of(int64_t v) { return (int32_t)clamp64(v, -V2_RATE_MAX, V2_RATE_MAX); }

void v2_rates_from_body(int16_t pitch, int16_t bank, v2_rates *r)
{
    int64_t sb = v2_sin(ang32(bank)), cb = v2_cos(ang32(bank));
    int64_t sp = v2_sin(ang32(pitch)), cp = v2_cos(ang32(pitch));
    int64_t p = rate_of(r->roll), q = rate_of(r->pitch), w = rate_of(r->yaw);
    int64_t x = q * sb + w * cb; /* heading rate x cos(pitch), Q30: below 2^52 */
    int64_t yaw;
    if (cp >= COS_PITCH_FULL_Q30 || cp <= -COS_PITCH_FULL_Q30)
        yaw = rdiv_s(x, cp);
    else /* x cos / cos(full)^2: continuous there, 0 at the vertical */
        yaw = v2_rdiv(v2_rdiv(x, COS_PITCH_FULL_Q30) * cp, COS_PITCH_FULL_Q30);
    yaw = rate_of(yaw);
    r->yaw = (int32_t)yaw;
    r->pitch = rate_of(v2_rdiv(q * cb - w * sb, INT64_C(1) << 30));
    r->roll = rate_of(p + v2_rdiv(yaw * sp, INT64_C(1) << 30));
}

void v2_rates_to_body(int16_t pitch, int16_t bank, v2_rates *r)
{
    int64_t sb = v2_sin(ang32(bank)), cb = v2_cos(ang32(bank));
    int64_t sp = v2_sin(ang32(pitch)), cp = v2_cos(ang32(pitch));
    int64_t yaw = rate_of(r->yaw), dp = rate_of(r->pitch), db = rate_of(r->roll);
    int64_t flat = v2_rdiv(yaw * cp, INT64_C(1) << 20); /* heading rate x cos(pitch), Q10 */
    r->roll = rate_of(db - v2_rdiv(yaw * sp, INT64_C(1) << 30));
    r->pitch = rate_of(v2_rdiv(dp * cb + v2_rdiv(flat * sb, 1 << 10), INT64_C(1) << 30));
    r->yaw = rate_of(v2_rdiv(v2_rdiv(flat * cb, 1 << 10) - dp * sb, INT64_C(1) << 30));
}

/* ---- the model ------------------------------------------------------------------ */

/* Chord factor of a turn, in microseconds: the displacement over `dur` ms is
 * K * (velocity rotated by half the turn angle), K = 2 sin(h) / w, which is
 * dur exactly without a turn. `half` is half the turn angle (2^32 per turn). */
static int64_t chord_us(int64_t half, int32_t yaw, int64_t dur)
{
    if (half > -(INT64_C(1) << 24) && half < (INT64_C(1) << 24)) {
        /* |h| < 1/256 turn: K = dur * (1 - h^2/6), h in radians (Q30). */
        int64_t x = v2_rdiv(half * PI_Q20, INT64_C(1) << 21);
        int64_t x2 = v2_rdiv(x * x, Q30);
        int64_t f = Q30 - v2_rdiv(x2, 6);
        return v2_rdiv(dur * 1000 * f, Q30);
    }
    /* K[us] = sin(h) * 2^19 * 10^6 / (pi * yaw) = sin_q30 * 512e6 / (PI_Q20 * yaw) */
    return rdiv_s((int64_t)v2_sin(u32_of(half)) * INT64_C(512000000), PI_Q20 * (int64_t)yaw);
}

/* Half the heading change of `yaw` over `dur` ms, as a 32-bit binary angle
 * (not reduced): yaw * dur * 2^13 / 1000 / 2. */
static int64_t half_turn(int32_t yaw, int64_t dur) { return v2_rdiv((int64_t)yaw * dur * 4096, 1000); }

/* Displacement (Q8 cm, added to dn and de) of velocity (vn, ve), in Q8 cm/s
 * (1/256 cm/s), turning at `yaw` for `dur` ms; returns the half angle. */
static int64_t turn_disp(int64_t vn, int64_t ve, int32_t yaw, int64_t dur, int64_t *dn, int64_t *de)
{
    int64_t half = half_turn(yaw, dur), k = chord_us(half, yaw, dur), rn, re;
    rot_q30(vn, ve, u32_of(half), &rn, &re); /* |v| < 2^26: products < 2^57 */
    rn = v2_rdiv(rn, Q30);
    re = v2_rdiv(re, Q30);
    *dn += v2_rdiv(rn * k, INT64_C(1000000)); /* Q8 cm/s * us / 10^6 = Q8 cm; < 2^55 */
    *de += v2_rdiv(re * k, INT64_C(1000000));
    return half;
}

/* Velocity (Q8 cm/s) rotated by 2 * half. */
static void turn_vel(int64_t *vn, int64_t *ve, int64_t half)
{
    int64_t rn, re;
    rot_q30(*vn, *ve, u32_of(2 * half), &rn, &re);
    *vn = v2_rdiv(rn, Q30);
    *ve = v2_rdiv(re, Q30);
}

typedef struct {
    uint8_t kind, flags;
    int64_t vn, ve, vu, yaw, roll, pitchr, acc_a, acc_v;
} terms;

static void load_terms(const v2_motion *m, terms *t)
{
    t->kind = (uint8_t)(m->kind & 3u);
    t->flags = (uint8_t)(m->flags & V2_MF_ALL);
    if (t->flags & V2_MF_PAUSED)
        t->kind = V2_MODEL_STATIC;
    t->vn = t->ve = t->vu = t->yaw = t->roll = t->pitchr = t->acc_a = t->acc_v = 0;
    if (t->kind >= V2_MODEL_LINEAR) {
        t->vn = clamp32(m->vn, -V2_VEL_H_MAX, V2_VEL_H_MAX);
        t->ve = clamp32(m->ve, -V2_VEL_H_MAX, V2_VEL_H_MAX);
        t->vu = clamp32(m->vu, -V2_VEL_V_MAX, V2_VEL_V_MAX);
    }
    if (t->kind >= V2_MODEL_TURN)
        t->yaw = clamp32(m->yaw_rate, -V2_RATE_MAX, V2_RATE_MAX);
    if (t->kind >= V2_MODEL_FULL) {
        t->acc_a = clamp32(m->acc_along, -V2_ACC_MAX, V2_ACC_MAX);
        t->acc_v = clamp32(m->acc_vert, -V2_ACC_MAX, V2_ACC_MAX);
        t->roll = clamp32(m->roll_rate, -V2_RATE_MAX, V2_RATE_MAX);
        t->pitchr = clamp32(m->pitch_rate, -V2_RATE_MAX, V2_RATE_MAX);
    }
    if (t->flags & V2_MF_ON_GROUND)
        t->vu = t->acc_v = 0;
}

static int64_t elapsed_ms(const v2_motion *m, uint32_t now)
{
    return clamp64(v2_time_diff(now, m->t0), 0, V2_HORIZON_MS);
}

void v2_model(const v2_motion *m, uint32_t now, v2_pose *out)
{
    terms t;
    int64_t dt, d1, dy, dn = 0, de = 0, vn, ve, half1 = 0, dlat, lat, mid, cosv, eq4, dlon;
    uint32_t lat0 = m->lat > V2_LAT_MAX ? V2_LAT_MAX : m->lat;
    int32_t alt0 = clamp32(m->alt, V2_ALT_MIN, V2_ALT_MAX);

    load_terms(m, &t);
    out->lat = lat0;
    out->lon = m->lon;
    out->alt = alt0;
    out->hdg = m->hdg;
    out->pitch = m->pitch;
    out->bank = m->bank;
    out->vn = out->ve = out->vu = 0;
    if (t.kind == V2_MODEL_STATIC)
        return;

    dt = elapsed_ms(m, now);
    d1 = t.kind == V2_MODEL_FULL ? (dt < V2_HIGH_ORDER_MS ? dt : V2_HIGH_ORDER_MS) : 0;
    dy = t.kind >= V2_MODEL_TURN ? (dt < V2_YAW_HOLD_MS ? dt : V2_YAW_HOLD_MS) : 0;
    vn = t.vn * 256; /* Q8 cm/s from here on */
    ve = t.ve * 256;

    /* Segment 1 (FULL): [0, d1] turning at yaw with along-track acceleration. */
    if (d1 > 0) {
        int64_t un, ue, h2 = vn * vn + ve * ve, s8, rn, re;
        if (h2 >= (int64_t)DIR_MIN_CMS * DIR_MIN_CMS * 65536) {
            int64_t mag = (int64_t)v2_isqrt((uint64_t)h2);
            un = v2_rdiv(vn * Q30, mag);
            ue = v2_rdiv(ve * Q30, mag);
        } else {
            uint32_t h32 = (uint32_t)m->hdg << 16;
            un = v2_cos(h32);
            ue = v2_sin(h32);
        }
        half1 = turn_disp(vn, ve, (int32_t)t.yaw, d1, &dn, &de);
        /* 0.5 * a * d1^2 along the direction at mid-segment, Q8 cm */
        s8 = v2_rdiv(t.acc_a * d1 * d1 * 128, INT64_C(1000000));
        rot_q30(un, ue, u32_of(half1), &rn, &re);
        dn += v2_rdiv(s8 * v2_rdiv(rn, Q30), Q30);
        de += v2_rdiv(s8 * v2_rdiv(re, Q30), Q30);
        /* a * d1 along u, in Q8 cm/s: a * d1 * u_q30 * 256 / (1000 * 2^30) */
        vn += v2_rdiv(t.acc_a * d1 * un, INT64_C(1000) << 22);
        ve += v2_rdiv(t.acc_a * d1 * ue, INT64_C(1000) << 22);
        turn_vel(&vn, &ve, half1);
    }
    /* Segment 2 (TURN, FULL): [d1, dy] turning at yaw. */
    if (dy > d1) {
        int64_t h = turn_disp(vn, ve, (int32_t)t.yaw, dy - d1, &dn, &de);
        turn_vel(&vn, &ve, h);
    }
    /* Segment 3: [max(d1, dy), dt] straight. */
    if (dt > (dy > d1 ? dy : d1))
        (void)turn_disp(vn, ve, 0, dt - (dy > d1 ? dy : d1), &dn, &de);

    /* Horizontal displacement to binary angles: north at the start latitude
     * scale, east at the mid latitude. */
    dlat = v2_rdiv(dn * (INT64_C(1) << 24), V2_EARTH_CIRC_CM);
    lat = clamp64((int64_t)lat0 + dlat, 0, V2_LAT_MAX);
    mid = clamp64((int64_t)lat0 + v2_rdiv(dlat, 2), 0, V2_LAT_MAX);
    cosv = v2_cos(u32_of(mid - V2_LAT_EQUATOR));
    if (cosv < COS_MIN_Q30)
        cosv = COS_MIN_Q30;
    /* east in 1/16 cm (|.| < 2^30), to 1/16 binary angle at the equator,
     * then divided by the cosine (Q30) */
    eq4 = v2_rdiv(v2_rdiv(de, 16) * (INT64_C(1) << 32), V2_EARTH_CIRC_CM);
    dlon = v2_rdiv(eq4 * (INT64_C(1) << 26), cosv);
    out->lat = (uint32_t)lat;
    out->lon = m->lon + u32_of(dlon);
    out->vn = (int32_t)v2_rdiv(vn, 256);
    out->ve = (int32_t)v2_rdiv(ve, 256);

    /* Vertical: vu for dt, plus acc_v for d1 then held. Held on the ground. */
    if (!(t.flags & V2_MF_ON_GROUND)) {
        int64_t num = 2 * t.vu * dt * 1000 + t.acc_v * (d1 * d1 + 2 * d1 * (dt - d1));
        out->alt = (int32_t)(alt0 + v2_rdiv(num, INT64_C(2000000)));
        out->vu = (int32_t)(t.vu + v2_rdiv(t.acc_v * d1, 1000));
    }

    /* Attitude: yaw for dy, roll and pitch rates for d1. */
    out->hdg = u16_add(m->hdg, v2_rdiv(t.yaw * dy, 8000));
    out->pitch = s16_add(m->pitch, v2_rdiv(t.pitchr * d1, 8000));
    out->bank = s16_add(m->bank, v2_rdiv(t.roll * d1, 8000));
}

void v2_model_rates(const v2_motion *m, uint32_t now, v2_rates *out)
{
    terms t;
    int64_t dt = elapsed_ms(m, now);
    load_terms(m, &t);
    out->yaw = out->roll = out->pitch = out->acc_along = out->acc_vert = 0;
    if (t.kind >= V2_MODEL_TURN && dt < V2_YAW_HOLD_MS)
        out->yaw = (int32_t)t.yaw;
    if (t.kind == V2_MODEL_FULL && dt < V2_HIGH_ORDER_MS) {
        out->roll = (int32_t)t.roll;
        out->pitch = (int32_t)t.pitchr;
        out->acc_along = (int32_t)t.acc_a;
        out->acc_vert = (int32_t)t.acc_v;
    }
}

/* ---- distances ------------------------------------------------------------------ */

#define SAT_CM (INT64_C(1) << 30)

void v2_offset_cm(const v2_pose *a, const v2_pose *b, int64_t *dn, int64_t *de, int64_t *du)
{
    int64_t la = a->lat > V2_LAT_MAX ? V2_LAT_MAX : a->lat, lb = b->lat > V2_LAT_MAX ? V2_LAT_MAX : b->lat;
    int64_t mid = (la + lb) / 2, e;
    int64_t c = v2_cos(u32_of(mid - V2_LAT_EQUATOR));
    /* |lb - la| <= 2^31: the product stays below 2^63. */
    *dn = clamp64(v2_rdiv((lb - la) * V2_EARTH_CIRC_CM, INT64_C(1) << 32), -SAT_CM, SAT_CM);
    e = v2_rdiv(v2_lon_diff(b->lon, a->lon) * V2_EARTH_CIRC_CM, INT64_C(1) << 32);
    *de = clamp64(v2_rdiv(e * c, Q30), -SAT_CM, SAT_CM);
    *du = clamp64((int64_t)b->alt - (int64_t)a->alt, -SAT_CM, SAT_CM);
}

uint32_t v2_dist_cm(const v2_pose *a, const v2_pose *b, int ignore_vertical)
{
    int64_t dn, de, du;
    uint64_t s, r;
    v2_offset_cm(a, b, &dn, &de, &du);
    if (ignore_vertical)
        du = 0;
    s = (uint64_t)(dn * dn) + (uint64_t)(de * de) + (uint64_t)(du * du); /* < 2^62 */
    r = v2_isqrt(s);
    return r > 0xffffffffu ? 0xffffffffu : (uint32_t)r;
}

static uint32_t abs16(int32_t d) { return (uint32_t)(d < 0 ? -d : d); }

uint32_t v2_att_err(const v2_pose *a, const v2_pose *b, int heading_only)
{
    uint32_t e = abs16(v2_ang16_diff(a->hdg, b->hdg)), x;
    if (heading_only)
        return e;
    x = abs16(v2_ang16_diff((uint16_t)a->pitch, (uint16_t)b->pitch));
    if (x > e)
        e = x;
    x = abs16(v2_ang16_diff((uint16_t)a->bank, (uint16_t)b->bank));
    return x > e ? x : e;
}

void v2_pose_shift(v2_pose *p, int64_t dn, int64_t de, int64_t du)
{
    int64_t lat0 = p->lat > V2_LAT_MAX ? V2_LAT_MAX : p->lat, lat, c, e;
    dn = clamp64(dn, -SAT_CM, SAT_CM);
    de = clamp64(de, -SAT_CM, SAT_CM);
    du = clamp64(du, -SAT_CM, SAT_CM);
    lat = clamp64(lat0 + v2_rdiv(dn * (INT64_C(1) << 32), V2_EARTH_CIRC_CM), 0, V2_LAT_MAX);
    c = v2_cos(u32_of((lat0 + lat) / 2 - V2_LAT_EQUATOR));
    if (c < COS_MIN_Q30)
        c = COS_MIN_Q30;
    e = v2_rdiv(de * (INT64_C(1) << 32), V2_EARTH_CIRC_CM);
    p->lat = (uint32_t)lat;
    p->lon += u32_of(v2_rdiv(e * Q30, c));
    p->alt = (int32_t)clamp64((int64_t)p->alt + du, INT32_MIN, INT32_MAX);
}

/* ---- convergence ---------------------------------------------------------------- */

/* The offset from the new model to what is shown, now; its square. */
static uint64_t blend_offset(v2_blend *b, const v2_pose *shown, const v2_pose *fresh, const v2_motion *m, uint32_t now)
{
    b->start = now;
    v2_offset_cm(fresh, shown, &b->dn, &b->de, &b->du);
    if (m->flags & V2_MF_ON_GROUND)
        b->du = 0;
    b->dhdg = v2_ang16_diff(shown->hdg, fresh->hdg);
    b->dpitch = v2_ang16_diff((uint16_t)shown->pitch, (uint16_t)fresh->pitch);
    b->dbank = v2_ang16_diff((uint16_t)shown->bank, (uint16_t)fresh->bank);
    return (uint64_t)(b->dn * b->dn) + (uint64_t)(b->de * b->de) + (uint64_t)(b->du * b->du);
}

static void blend_none(v2_blend *b)
{
    b->dur_ms = 0;
    b->soft = 0;
    b->dn = b->de = b->du = 0;
    b->dhdg = b->dpitch = b->dbank = 0;
}

void v2_blend_start(v2_blend *b, const v2_pose *shown, const v2_motion *m, uint32_t now, uint32_t quiet_cm,
                    uint32_t quiet_att)
{
    v2_pose fresh;
    int64_t left = b->soft ? (int64_t)b->dur_ms - v2_time_diff(now, b->start) : 0;
    uint64_t d2;
    uint32_t dist;
    v2_model(m, now, &fresh);
    d2 = blend_offset(b, shown, &fresh, m, now);
    if (left > V2_BLEND_MAX_MS && left <= (int64_t)b->dur_ms && !(m->flags & V2_MF_TELEPORT) &&
        d2 <= (uint64_t)V2_SOFT_CM * V2_SOFT_CM) {
        b->dur_ms = (uint32_t)left;
        return;
    }
    b->soft = 0;
    dist = (uint32_t)(d2 > (uint64_t)V2_SNAP_CM * V2_SNAP_CM ? V2_SNAP_CM + 1u : v2_isqrt(d2));
    if ((m->flags & V2_MF_TELEPORT) || dist > V2_SNAP_CM ||
        (dist <= quiet_cm && v2_att_err(shown, &fresh, 0) <= quiet_att)) {
        blend_none(b);
        return;
    }
    b->dur_ms = V2_BLEND_MIN_MS + (uint32_t)((uint64_t)(V2_BLEND_MAX_MS - V2_BLEND_MIN_MS) * dist / V2_SNAP_CM);
}

#define SOFT_MIN_CMS 2000 /* a slow one gets there as if it did 20 m/s */

void v2_blend_soft(v2_blend *b, const v2_pose *shown, const v2_motion *m, uint32_t now)
{
    v2_pose fresh;
    uint64_t d2, v, ms;
    v2_model(m, now, &fresh);
    d2 = blend_offset(b, shown, &fresh, m, now);
    if ((m->flags & V2_MF_TELEPORT) || d2 > (uint64_t)V2_SOFT_CM * V2_SOFT_CM) {
        blend_none(b);
        return;
    }
    v = v2_isqrt((uint64_t)((int64_t)fresh.vn * fresh.vn) + (uint64_t)((int64_t)fresh.ve * fresh.ve));
    ms = v2_isqrt(d2) * 5000u / (v > SOFT_MIN_CMS ? v : SOFT_MIN_CMS);
    b->dur_ms = (uint32_t)(ms < V2_SOFT_MIN_MS ? V2_SOFT_MIN_MS : ms > V2_SOFT_MAX_MS ? V2_SOFT_MAX_MS : ms);
    b->soft = 1;
}

void v2_blend_pose(const v2_blend *b, const v2_motion *m, uint32_t now, v2_pose *out)
{
    int64_t el, rem, dur = b->dur_ms;
    v2_model(m, now, out);
    if (dur == 0)
        return;
    el = v2_time_diff(now, b->start);
    if (el >= dur)
        return;
    rem = el < 0 ? dur : dur - el;
    v2_pose_shift(out, v2_rdiv(b->dn * rem, dur), v2_rdiv(b->de * rem, dur), v2_rdiv(b->du * rem, dur));
    out->hdg = u16_add(out->hdg, v2_rdiv((int64_t)b->dhdg * rem, dur));
    out->pitch = s16_add(out->pitch, v2_rdiv((int64_t)b->dpitch * rem, dur));
    out->bank = s16_add(out->bank, v2_rdiv((int64_t)b->dbank * rem, dur));
}

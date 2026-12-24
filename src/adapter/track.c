/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The adapter library's motion (see track.h). */
#include "adapter/track.h"

#include <math.h>
#include <string.h>

#define DEG (3.14159265358979323846 / 180.0)
#define M_PER_DEG 111194.92664455873 /* the model's sphere: 6371 km */
#define FT_M 0.3048
#define MS_KT 1.9438444924406048
#define UNIT_DEG (360.0 / 4294967296.0)
#define ANG_DEG (360.0 / 65536.0)
#define RATE_DEG (360.0 / 524288.0)

/* Derivation: over the youngest frame at least WINDOW old (or the oldest
 * there is, if at least WINDOW_MIN old), and never over a gap. */
#define WINDOW_US 180000u
#define WINDOW_MIN_US 90000u
#define GAP_US 2500000u
/* Off the course of the last frame by more than this (plus the acceleration
 * an aircraft can have) is a jump. Within what the server accepts from a
 * sender (V2_JUMP_BASE_CM, V2_JUMP_ACC_CMS2): it refuses larger ones that are
 * not flagged. */
#define JUMP_M 100.0
#define JUMP_ACC_MS2 15.0
#define UNKNOWN_SPEED_MS 350.0 /* no velocity known yet */
#define COS_PITCH_MIN 0.1      /* straight up or down, heading and bank turn about the same axis */

static int32_t to_i32(double v, int32_t lim)
{
    if (v >= (double)lim)
        return lim;
    if (v <= -(double)lim)
        return -lim;
    return (int32_t)(v < 0 ? v - 0.5 : v + 0.5);
}

static uint32_t lat_unit(double deg)
{
    double v = (deg + 90.0) / UNIT_DEG + 0.5;
    return v >= 2147483648.0 ? V2_LAT_MAX : v <= 0.0 ? 0u : (uint32_t)v;
}

static uint32_t lon_unit(double deg)
{
    double d = fmod(deg, 360.0);
    if (d < 0.0)
        d += 360.0;
    return (uint32_t)(uint64_t)(d / UNIT_DEG + 0.5);
}

static uint16_t ang_unit(double deg)
{
    double d = fmod(deg, 360.0);
    if (d < 0.0)
        d += 360.0;
    return (uint16_t)((uint32_t)(d / ANG_DEG + 0.5) & 0xffffu);
}

/* Simulators have rotation rates about the aircraft's own axes, the model the
 * change of pitch, bank and heading (degrees and degrees/s). */
void track_rates_in(double pitch, double bank, const double body[3], double angle[3])
{
    double sb = sin(bank * DEG), cb = cos(bank * DEG), cp = cos(pitch * DEG), yaw;
    if (fabs(cp) < COS_PITCH_MIN)
        cp = cp < 0.0 ? -COS_PITCH_MIN : COS_PITCH_MIN;
    yaw = (body[0] * sb + body[2] * cb) / cp;
    angle[0] = body[0] * cb - body[2] * sb;
    angle[1] = body[1] + yaw * sin(pitch * DEG);
    angle[2] = yaw;
}

void track_rates_out(double pitch, double bank, const double angle[3], double body[3])
{
    double sb = sin(bank * DEG), cb = cos(bank * DEG), cp = cos(pitch * DEG);
    body[0] = angle[0] * cb + angle[2] * sb * cp;
    body[1] = angle[1] - angle[2] * sin(pitch * DEG);
    body[2] = angle[2] * cb * cp - angle[0] * sb;
}

static double wrap180(double d)
{
    d = fmod(d, 360.0);
    return d > 180.0 ? d - 360.0 : d <= -180.0 ? d + 360.0 : d;
}

int track_squawk_in(int32_t decimal, uint16_t *code)
{
    int32_t v = decimal;
    unsigned c = 0, i;
    if (v < 0 || v > 7777)
        return -1;
    for (i = 0; i < 4; i++, v /= 10) {
        if (v % 10 > 7)
            return -1;
        c |= (unsigned)(v % 10) << (3u * i);
    }
    *code = (uint16_t)c;
    return 0;
}

int32_t track_squawk_out(uint16_t code)
{
    return ((code >> 9) & 7) * 1000 + ((code >> 6) & 7) * 100 + ((code >> 3) & 7) * 10 + (code & 7);
}

void track_init(track *t) { memset(t, 0, sizeof *t); }

/* The frame `back` places before the newest (0: the newest). */
static const track_frame *frame_at(const track *t, unsigned back)
{
    return &t->h[(t->at + TRACK_HISTORY - 1u - back) % TRACK_HISTORY];
}

/* The frame to derive from at now, or NULL. */
static const track_frame *baseline(const track *t, uint64_t now)
{
    const track_frame *f = NULL;
    unsigned i;
    for (i = 0; i < t->n; i++) {
        f = frame_at(t, i);
        if (now - f->t >= WINDOW_US)
            break;
    }
    return f != NULL && now - f->t >= WINDOW_MIN_US && now - f->t <= GAP_US ? f : NULL;
}

/* Is a frame at lat, lon off the course of the newest one? */
static int jumped(const track *t, const oa_own *o, uint64_t now)
{
    const track_frame *p = frame_at(t, 0);
    v2_motion here, was;
    v2_pose a, b;
    double dt, lim;
    if (now < p->t || now - p->t > 60000000u)
        return 1;
    dt = (double)(now - p->t) / 1e6;
    lim = JUMP_M + JUMP_ACC_MS2 * dt * dt;
    if (t->n < 2 && !o->have_velocity)
        lim += UNKNOWN_SPEED_MS * dt;
    track_carry(&t->truth, t->truth.t0 + (uint32_t)((now - p->t) / 1000u), &was);
    track_still(o->lat, o->lon, &here);
    v2_pose_of(&was, &a);
    v2_pose_of(&here, &b);
    return (double)v2_dist_cm(&a, &b, 1) / 100.0 > lim;
}

int track_feed(track *t, const oa_own *o, uint64_t now, uint32_t net_ms, v2_motion *out)
{
    const double all[] = {o->lat, o->lon, o->alt_ft, o->pitch, o->bank, o->heading};
    const double vel[] = {o->vn, o->ve, o->vu, o->pitch_rate, o->bank_rate, o->yaw_rate};
    const track_frame *b;
    track_frame f;
    v2_motion m;
    double pr = 0, br = 0, yr = 0, aa = 0, av = 0;
    int tele = o->teleported != 0;
    size_t i;
    for (i = 0; i < sizeof all / sizeof all[0]; i++)
        if (!isfinite(all[i]))
            return -1;
    if (o->lat < -90.0 || o->lat > 90.0)
        return -1;
    memset(&f, 0, sizeof f);
    f.t = now;
    f.lat = o->lat;
    f.lon = o->lon;
    f.alt_m = o->alt_ft * FT_M;
    f.pitch = o->pitch;
    f.bank = o->bank;
    f.heading = o->heading;
    if (t->n > 0 && jumped(t, o, now))
        tele = 1;
    if (tele)
        t->n = 0; /* nothing is derived across a jump */
    b = baseline(t, now);
    if (o->have_velocity) {
        for (i = 0; i < sizeof vel / sizeof vel[0]; i++)
            if (!isfinite(vel[i]))
                return -1;
        f.vn = o->vn;
        f.ve = o->ve;
        f.vu = o->vu;
        {
            const double body[3] = {o->pitch_rate, o->bank_rate, o->yaw_rate};
            double angle[3];
            track_rates_in(o->pitch, o->bank, body, angle);
            pr = angle[0];
            br = angle[1];
            yr = angle[2];
        }
        if (b != NULL) {
            double dt = (double)(now - b->t) / 1e6;
            aa = (hypot(f.vn, f.ve) - hypot(b->vn, b->ve)) / dt;
            av = (f.vu - b->vu) / dt;
        }
    } else if (b != NULL) {
        double dt = (double)(now - b->t) / 1e6;
        f.vn = (f.lat - b->lat) * M_PER_DEG / dt;
        f.ve = wrap180(f.lon - b->lon) * M_PER_DEG * cos(f.lat * DEG) / dt;
        f.vu = (f.alt_m - b->alt_m) / dt;
        pr = wrap180(f.pitch - b->pitch) / dt;
        br = wrap180(f.bank - b->bank) / dt;
        yr = wrap180(f.heading - b->heading) / dt;
    } else if (t->n > 0) { /* too soon to tell: as it was */
        const track_frame *p = frame_at(t, 0);
        f.vn = p->vn;
        f.ve = p->ve;
        f.vu = p->vu;
    }
    if (t->n == 0 || now > frame_at(t, 0)->t) {
        t->h[t->at] = f;
        t->at = (t->at + 1u) % TRACK_HISTORY;
        t->n += t->n < TRACK_HISTORY;
    }
    memset(&m, 0, sizeof m);
    m.t0 = net_ms;
    m.kind = V2_MODEL_FULL;
    m.flags = (uint8_t)((o->on_ground ? V2_MF_ON_GROUND : 0u) | (o->paused ? V2_MF_PAUSED : 0u) |
                        (tele ? V2_MF_TELEPORT : 0u));
    m.lat = lat_unit(f.lat);
    m.lon = lon_unit(f.lon);
    m.alt = to_i32(f.alt_m * 100.0, V2_ALT_MAX);
    m.hdg = ang_unit(f.heading);
    m.pitch = (int16_t)ang_unit(f.pitch);
    m.bank = (int16_t)ang_unit(f.bank);
    m.vn = to_i32(f.vn * 100.0, V2_VEL_H_MAX);
    m.ve = to_i32(f.ve * 100.0, V2_VEL_H_MAX);
    m.vu = to_i32(f.vu * 100.0, V2_VEL_V_MAX);
    m.pitch_rate = to_i32(pr / RATE_DEG, V2_RATE_MAX);
    m.roll_rate = to_i32(br / RATE_DEG, V2_RATE_MAX);
    m.yaw_rate = to_i32(yr / RATE_DEG, V2_RATE_MAX);
    m.acc_along = to_i32(aa * 100.0, V2_ACC_MAX);
    m.acc_vert = to_i32(av * 100.0, V2_ACC_MAX);
    m.disc.lights = (uint8_t)(o->lights & 0xff);
    m.disc.config = (uint8_t)(o->config & (int)V2_CFG_ALL);
    m.disc.flaps = (uint8_t)(o->flaps < 0 ? 0 : o->flaps > V2_FLAPS_MAX ? V2_FLAPS_MAX : o->flaps);
    m.disc.engines = (uint8_t)(o->engines & 0xff);
    m.disc.xpdr_code = t->truth.disc.xpdr_code; /* kept if the new one is no code */
    (void)track_squawk_in(o->squawk, &m.disc.xpdr_code);
    m.disc.xpdr_mode = (uint8_t)(o->xpdr == OA_XPDR_IDENT    ? V2_XPDR_IDENT
                                 : o->xpdr == OA_XPDR_MODE_C ? V2_XPDR_MODE_C
                                                             : V2_XPDR_STANDBY);
    v2_motion_canon(&m);
    t->truth = m;
    t->have = 1;
    *out = m;
    return 0;
}

void track_carry(const v2_motion *m, uint32_t net_ms, v2_motion *out)
{
    v2_pose p;
    v2_rates r;
    v2_motion t = *m;
    v2_model(m, net_ms, &p);
    v2_model_rates(m, net_ms, &r);
    t.t0 = net_ms;
    t.kind = V2_MODEL_FULL;
    t.lat = p.lat;
    t.lon = p.lon;
    t.alt = p.alt;
    t.hdg = p.hdg;
    t.pitch = p.pitch;
    t.bank = p.bank;
    t.vn = p.vn;
    t.ve = p.ve;
    t.vu = p.vu;
    t.yaw_rate = r.yaw;
    t.roll_rate = r.roll;
    t.pitch_rate = r.pitch;
    t.acc_along = r.acc_along;
    t.acc_vert = r.acc_vert;
    t.flags &= (uint8_t)~V2_MF_TELEPORT;
    v2_motion_canon(&t);
    *out = t;
}

void track_still(double lat, double lon, v2_motion *out)
{
    memset(out, 0, sizeof *out);
    out->kind = V2_MODEL_STATIC;
    out->flags = V2_MF_ON_GROUND;
    out->lat = lat_unit(lat);
    out->lon = lon_unit(lon);
}

void track_place(const v2_motion *m, oa_pose *out)
{
    memset(out, 0, sizeof *out);
    out->lat = m->lat * UNIT_DEG - 90.0;
    out->lon = wrap180(m->lon * UNIT_DEG);
}

static double mix(double a, double b, double f) { return a + (b - a) * f; }

void track_pose(const v2_motion *m, const v2_blend *b, uint64_t net_us, oa_pose *out)
{
    uint32_t ms = (uint32_t)(net_us / 1000u);
    double f = (double)(net_us % 1000u) / 1000.0, hdg, angle[3], body[3];
    v2_pose p, q;
    v2_rates r;
    v2_blend_pose(b, m, ms, &p);
    v2_blend_pose(b, m, ms + 1u, &q);
    v2_model_rates(m, ms, &r);
    memset(out, 0, sizeof *out);
    out->lat = mix(p.lat, q.lat, f) * UNIT_DEG - 90.0;
    out->lon = wrap180(((double)p.lon + (double)v2_lon_diff(q.lon, p.lon) * f) * UNIT_DEG);
    out->alt_ft = mix(p.alt, q.alt, f) / 100.0 / FT_M;
    out->pressure_alt_ft = out->alt_ft; /* until the protocol carries it */
    out->pitch = (p.pitch + v2_ang16_diff((uint16_t)q.pitch, (uint16_t)p.pitch) * f) * ANG_DEG;
    out->bank = (p.bank + v2_ang16_diff((uint16_t)q.bank, (uint16_t)p.bank) * f) * ANG_DEG;
    hdg = (p.hdg + v2_ang16_diff(q.hdg, p.hdg) * f) * ANG_DEG;
    out->heading = hdg < 0.0 ? hdg + 360.0 : hdg >= 360.0 ? hdg - 360.0 : hdg;
    out->vn = mix(p.vn, q.vn, f) / 100.0;
    out->ve = mix(p.ve, q.ve, f) / 100.0;
    out->vu = mix(p.vu, q.vu, f) / 100.0;
    angle[0] = r.pitch * RATE_DEG;
    angle[1] = r.roll * RATE_DEG;
    angle[2] = r.yaw * RATE_DEG;
    track_rates_out(out->pitch, out->bank, angle, body);
    out->pitch_rate = body[0];
    out->bank_rate = body[1];
    out->yaw_rate = body[2];
    out->gs_kt = hypot(out->vn, out->ve) * MS_KT;
    out->track = out->heading;
    if (out->gs_kt >= 0.5) {
        double tr = atan2(out->ve, out->vn) / DEG;
        out->track = tr < 0.0 ? tr + 360.0 : tr;
    }
    out->on_ground = (m->flags & V2_MF_ON_GROUND) != 0;
    out->paused = (m->flags & V2_MF_PAUSED) != 0;
    out->squawk = track_squawk_out(m->disc.xpdr_code);
    out->xpdr = m->disc.xpdr_mode;
    out->lights = m->disc.lights;
    out->config = m->disc.config;
    out->flaps = m->disc.flaps;
    out->engines = m->disc.engines;
}

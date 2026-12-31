/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Aircraft in the air: they bank to turn, roll in and out at a rate, change
 * speed and climb as fast as their type does. Everything that wants something
 * of an aircraft says it as a bank, a speed and a climb; fly_go does it. */
#include <math.h>
#include <string.h>

#include "sweatbox/fms.h"
#include "text/sweatbox.h"

#define OUT_FT 1500.0        /* so near the line of its runway, */
#define OUT_DEG 30.0         /* and along it: it is on its way out */

double roll_rate(const ac *c)
{
    if (c->t->engine == 'H')
        return 14.0;
    switch (c->t->weight) {
    case 'S': return 12.0;
    case 'M': return 9.0;
    case 'L': return 7.0;
    default: return 5.0;
    }
}

static double air_fps(const ac *c)
{
    double v = air_tas(c) * KT;
    return v < 40.0 ? 40.0 : v; /* a helicopter that hovers turns as one that flies slowly */
}

static double way_fps(const ac *c)
{
    double v = ac_fps(c);
    return v < 40.0 ? 40.0 : v;
}

/* Its usual bank, less if that turned it faster than rate_dps. */
double bank_limit(const ac *c, double rate_dps)
{
    double b = atan(rate_dps * RAD * air_fps(c) / G_FT) / RAD;
    return b < c->t->bank ? b : c->t->bank;
}

/* The speed over the ground, at most, on the way round. */
static double most_gs(const ac *c, double tas, double h, double deg)
{
    return air_blows(c) ? tas + fmax(air_most_tail(c->felt, h, deg), 0.6 * c->t->min_kt - tas) : tas;
}

double turn_radius_gs(const ac *c, double tas, double gs, double part)
{
    double v = gs * KT, b = c->t->bank * part, r = 6.0 * RAD, air = tas * KT;
    double by_bank = v * v / (G_FT * tan(b * RAD));
    double by_rate = v / r * (v / air); /* its nose turns so fast */
    return by_bank > by_rate ? by_bank : by_rate;
}

double turn_radius_air(const ac *c, double tas, double part, double h, double deg) { return turn_radius_gs(c, tas, most_gs(c, tas, h, deg), part); }

double turn_lead_ft(const ac *c, double tas, double part, double h, double deg)
{
    return turn_radius_air(c, tas, part, h, deg) + most_gs(c, tas, h, deg) * KT * c->t->bank * part / roll_rate(c) * 0.5;
}

double look_ft(const ac *c)
{
    double tau = c->t->weight == 'S' || c->t->weight == 'M' ? 6.5 : 8.0;
    double l = way_fps(c) * tau;
    return l < 300.0 ? 300.0 : l;
}

/* Bank that turns the velocity over the ground onto a point `look` feet away at angle eta. */
static double bank_onto(const ac *c, double eta, double look, double limit)
{
    double v = way_fps(c), a;
    if (fabs(eta) > 80.0)
        return eta > 0.0 ? limit : -limit;
    a = 2.0 * v * v / look * sin(eta * RAD);
    return clampd(atan(a / (G_FT * air_lean(c))) / RAD, -limit, limit);
}

double fly_line(const ac *c, xy at, double course)
{
    double e = (c->p.x - at.x) * cos(course * RAD) - (c->p.y - at.y) * sin(course * RAD); /* right of it */
    double look = look_ft(c), aim = sbx_norm360(course - asin(clampd(e / look, -0.7071, 0.7071)) / RAD);
    return bank_onto(c, sbx_angle(air_way(c), aim), look, bank_limit(c, 6.0));
}

double fly_point(const ac *c, xy to)
{
    double look = sbx_xy_dist(c->p, to);
    if (look < 60.0)
        return 0.0;
    return bank_onto(c, sbx_angle(air_way(c), xy_bearing(c->p, to)), look, bank_limit(c, 6.0));
}

double fly_to_heading(const ac *c, double hdg, int dir, double most)
{
    double e = sbx_angle(air_dir(c), hdg), v = air_fps(c), b1, b2, b;
    if (dir > 0 && e < -4.0)
        e += 360.0;
    else if (dir < 0 && e > 4.0)
        e -= 360.0;
    /* what can still be rolled out in time, and gently at the end */
    b1 = sqrt(2.0 * roll_rate(c) * RAD * v * fabs(e) * RAD / G_FT) / RAD * 0.92;
    b2 = v * fabs(e) * RAD / (G_FT * 2.0) / RAD;
    b = fmin(fmin(b1, b2), most);
    return e < 0.0 ? -b : b;
}

double speed_limits(const ac *c, double kt)
{
    return clampd(kt, c->t->min_kt, air_shown(c, sbx_type_max_kt(c->t, c->pub.alt_ft)));
}

double vs_for_alt(const ac *c, double alt)
{
    double e = alt - c->pub.alt_ft, up = c->t->climb_fpm, r, ceil = c->t->engine == 'J' ? 52000.0 : c->t->engine == 'T' ? 36000.0 : 24000.0;
    up *= clampd(1.0 - c->pub.alt_ft / ceil, 0.12, 1.0);
    r = e > 0.0 ? up : air_descend_fpm(c, c->pub.alt_ft);
    r = fmin(r, 60.0 * sqrt(2.0 * 2.2 * fabs(e)));
    r = fmin(r, 60.0 * fabs(e) / 2.0);
    return e < 0.0 ? -r : r;
}

void fly_go(sbx_sim *s, ac *c, double bank_cmd, double kt_cmd, double vs_cmd, double va, double nose)
{
    double v, dv, v2, p = roll_rate(c) * DT, w, h0, vs = c->pub.vs_fpm / 60.0, vs2, aoa, pitch, mid, f, ias;
    double field = fms_ground(s, c);
    sbx_pt q = c->pub.pos;
    sbx_uv felt = c->felt;
    int wind;
    air_feel(s, c);
    wind = air_blows(c);
    v = air_tas(c); /* all of this is its flight through the air */
    h0 = air_dir(c);
    kt_cmd = air_true(c, speed_limits(c, law_fly(s, c, kt_cmd, &vs_cmd)));
    dv = clampd((kt_cmd - v) / 1.5, -c->t->decel, c->t->accel) * DT;
    v2 = v + dv;
    c->pub.bank += clampd(bank_cmd - c->pub.bank, -p, p);
    f = (v + v2) * 0.5 * KT;
    if (c->t->engine == 'H' && f < 60.0)
        w = c->pub.bank / 20.0 * 12.0; /* pedals */
    else
        w = G_FT * tan(c->pub.bank * RAD) / fmax(f, 50.0) / RAD;
    /* integrated on the globe, so that speed and track stay true far away */
    mid = sbx_norm360(h0 + w * DT * 0.5);
    {
        double dn = cos(mid * RAD) * f * DT, de = sin(mid * RAD) * f * DT, ky = s->f->g.pl.ky, cl;
        if (wind) { /* and the air takes it along */
            dn += 0.5 * (felt.v + c->felt.v) * KT * DT;
            de += 0.5 * (felt.u + c->felt.u) * KT * DT;
        }
        c->pub.track = f > 0.3 ? mid : h0;
        if (wind && hypot(de, dn) > 0.01)
            c->pub.track = sbx_norm360(atan2(de, dn) / RAD);
        q.lat += dn / ky;
        q.lat = clampd(q.lat, -89.0, 89.0);
        cl = cos((q.lat - dn / ky * 0.5) * RAD);
        q.lon += de / (ky * (cl < 0.01 ? 0.01 : cl));
        if (q.lon > 180.0)
            q.lon -= 360.0;
        else if (q.lon < -180.0)
            q.lon += 360.0;
    }
    c->pub.pos = q;
    c->p = sbx_to_xy(&s->f->g.pl, q);
    if (wind)
        air_moves(c, sbx_norm360(h0 + w * DT), v2, nose);
    else {
        c->pub.turn_dps = w;
        c->pub.hdg = sbx_norm360(h0 + w * DT);
        c->pub.gs_kt = v2;
        if (!(f > 0.3))
            c->pub.track = c->pub.hdg;
    }
    /* never into the ground, whatever was asked */
    vs_cmd = fmax(vs_cmd, -60.0 * fmax(1.8, sqrt(2.0 * 3.0 * fmax(c->pub.alt_ft - field, 0.0))));
    if (vs_cmd / 60.0 > vs && c->pub.alt_ft - field < 100.0)
        va = fmax(va, 5.0);
    vs2 = vs + clampd(vs_cmd / 60.0 - vs, -va * DT, va * DT);
    c->pub.alt_ft += (vs + vs2) * 0.5 * DT;
    if (c->pub.alt_ft < field) {
        c->pub.alt_ft = field;
        vs2 = fmax(vs2, 0.0);
    }
    c->pub.vs_fpm = vs2 * 60.0;
    ias = air_shown(c, v2);
    if (c->t->engine == 'H')
        aoa = 2.0 - 5.0 * clampd(ias / c->t->cruise_kt, 0.0, 1.0);
    else
        aoa = 1.5 + 4.0 * clampd((1.6 * c->t->final_kt - ias) / (0.6 * c->t->final_kt), 0.0, 1.5);
    pitch = aoa + (f > 20.0 ? atan2((vs + vs2) * 0.5, f) / RAD : 0.0);
    pitch = clampd(pitch, -12.0, 18.0);
    c->pub.pitch += clampd(pitch - c->pub.pitch, -2.5 * DT, 2.5 * DT);
}

void fly_heading(ac *c, double true_deg, int dir)
{
    c->nav = NAV_HEADING;
    c->want = sbx_norm360(true_deg);
    c->want_dir = dir;
    c->man = MAN_NONE;
    c->fms.loose = 0;
    if (c->fms.cleared == 0)
        c->fms.join = 0; /* another heading: only for an approach it goes on to look for its course */
}

void fly_free(ac *c)
{
    fly_heading(c, c->pub.hdg, 0);
}

void fly_direct(ac *c, xy to)
{
    c->nav = NAV_DIRECT;
    c->aim = to;
    c->man = MAN_NONE;
    c->fms.join = 0;
}

void fly_360(sbx_sim *s, ac *c, int dir, int n)
{
    (void)s;
    c->man = MAN_360;
    c->man_dir = dir;
    c->man_n = n;
    c->man_left = 360.0;
    c->man_hdg = c->nav == NAV_HEADING ? c->want : c->pub.hdg;
    c->man_alt = c->pub.alt_ft;
}

static double climb_from(const sbx_apt *p, int jet)
{
    double a = jet ? p->climb_jets_ft : p->climb_props_ft;
    if (a < p->field_ft + 300.0)
        a = p->field_ft + (jet ? 5000.0 : 3000.0);
    return a;
}

double first_climb(const sbx_sim *s, int jet) { return climb_from(&s->f->apt, jet); }

double initial_climb(const sbx_sim *s, const ac *c)
{ /* of the airport that it departs from, also when it belongs to the next one already */
    int k = s->nfield > 1u && c->plan != NULL && c->plan->sid[0] != '\0' ? sim_slot(s, c->plan->dep) : -1;
    return climb_from(k >= 0 ? &sim_field_of(s, (unsigned)k)->apt : &s->f->apt, c->t->engine == 'J');
}

double fly_runway_ahead(const sbx_sim *s, const ac *c)
{
    const sbx_field *f = sim_field_of(s, c->slot);
    const int rw = c->pub.st == SBX_ST_DEPARTING && c->t->engine != 'H' ? field_from_rw(f, c) : 0;
    rwview v;
    if (rw <= 0 || rw_view(&f->g, (rw - 1) / 2, (rw - 1) % 2, &v) != 0)
        return 0.0;
    /* on its way out, that is: not one that comes back over the airport later in its departure */
    if (fabs(rw_w(&v, c->p)) > OUT_FT || fabs(sbx_angle(v.course, air_way(c))) > OUT_DEG)
        return 0.0;
    return fmax(v.len - rw_u(&v, c->p), 0.0);
}

/* ---- helicopters --------------------------------------------------------------- */

void fly_lift(sbx_sim *s, ac *c, double hdg_true)
{
    ground_no_way(c);
    c->nav = NAV_LIFT;
    c->man = MAN_NONE;
    c->want = hdg_true;
    c->want_dir = 0;
    c->hold_alt = fms_departs_to(s, c);
    c->hold_kt = 0.0;
    c->pub.st = SBX_ST_DEPARTING;
    c->pub.on_ground = 0;
    c->pub.traffic = 0;
    c->pub.cleared_takeoff = 0;
    c->line_up = 0;
    c->rw_surf = c->rw_end = -1;
    c->surf = c->at_park = -1;
    c->counted &= ~1;
    sim_took_off(s, c);
    if (!(c->counted & 2)) {
        sim_counts(s, 1);
        c->counted |= 2;
    }
}

void fly_spot(sbx_sim *s, ac *c, int parking, xy to)
{
    (void)s;
    pattern_leave(c);
    c->nav = NAV_SPOT;
    c->man = MAN_NONE;
    c->aim = to;
    c->spot = parking;
    c->pub.st = SBX_ST_FINAL;
    c->pub.landing = SBX_LAND_FULL_STOP;
}

/* To a place on the ground: slower and lower the nearer it is, the last feet straight
 * down. */
static void spot_step(sbx_sim *s, ac *c)
{
    double d = sbx_xy_dist(c->p, c->aim), agl = c->pub.alt_ft - sim_field(s), v = ac_fps(c), trk = air_way(c), kt, vs, bank = 0.0, e, h;
    e = d > 12.0 ? sbx_angle(trk, xy_bearing(c->p, c->aim)) : 0.0;
    kt = c->hold_kt > 0.0 ? c->hold_kt : fmin(c->t->downwind_kt, 90.0);
    kt = fmin(kt, sqrt(2.0 * 2.0 * fmax(d - 1.0, 0.0)) / KT);
    if (fabs(e) > 20.0) /* slow enough to get round to it */
        kt = fmin(kt, fmax(4.0, d * 0.08 / KT));
    if (d < 12.0 && fabs(sbx_angle(trk, xy_bearing(c->p, c->aim))) > 60.0)
        kt = 0.0;
    h = d > 40.0 ? 12.0 + (d - 40.0) * 0.13 : 0.0;
    if (agl > 500.0 && (agl - h) * 60.0 / (0.8 * c->t->descend_fpm) > d / (60.0 * KT)) {
        /* too high to come straight down to it: round it, lower and lower */
        double side = e < 0.0 ? -1.0 : 1.0, round = 2000.0;
        e = sbx_angle(trk, xy_bearing(c->p, c->aim) - side * (90.0 - clampd((d - round) / round * 60.0, -45.0, 80.0)));
        kt = c->hold_kt > 0.0 ? fmin(c->hold_kt, 60.0) : 60.0;
    }
    bank = fly_to_heading(c, air_nose(c, sbx_norm360(trk + e)), 0, v < 60.0 ? 18.0 : bank_limit(c, 8.0));
    if (agl > h + 3.0) {
        double most = d > 250.0 ? c->t->descend_fpm * 0.8 : agl > 40.0 ? 450.0 : agl > 12.0 ? 250.0 : 130.0;
        vs = -fmin(most, 60.0 * ((agl - h) / 4.0) + v * 0.13 * 60.0 * (d > 40.0 ? 1.0 : 0.0));
        if (h == 0.0)
            vs = -most;
    } else if (h == 0.0)
        vs = -110.0;
    else
        vs = agl < h - 6.0 && agl < 60.0 ? 200.0 : 0.0;
    if (kt < 1.5 && d < 12.0)
        kt = 0.0;
    /* fly_go keeps a type's limits; for a helicopter the least is standing still */
    fly_go(s, c, bank, kt, vs, 5.0, -1.0);
    agl = c->pub.alt_ft - sim_field(s);
    if (agl < 0.2 && c->pub.gs_kt < 6.0) {
        int park = c->spot;
        c->pub.alt_ft = sim_field(s);
        c->pub.vs_fpm = 0.0;
        c->pub.on_ground = 1;
        c->nav = NAV_HEADING;
        c->pub.st = SBX_ST_PARKED;
        c->pub.traffic = 0;
        c->counted &= ~2;
        c->surf = -1;
        if (!(c->counted & 1)) {
            sim_counts(s, 0);
            c->counted |= 1;
        }
        c->spot = -1;
        if (park >= 0)
            ground_parked(s, c, park);
        else
            sim_report(s, c, "%s", TL(s->cfg.lang, sweatbox_report_on_the_ground));
    }
}

/* ---- the step -------------------------------------------------------------------- */

static double free_speed(const sbx_sim *s, const ac *c)
{
    double agl = c->pub.alt_ft - sim_field(s);
    if (c->hold_kt > 0.0)
        return c->hold_kt;
    if (c->pub.st == SBX_ST_DEPARTING) {
        if (agl < (c->t->engine == 'J' ? 1200.0 : 500.0))
            return fmin(c->t->climb_kt, c->t->rotate_kt * 1.15 + 5.0);
        return fabs(c->hold_alt - c->pub.alt_ft) < 150.0 ? c->t->cruise_kt : c->t->climb_kt;
    }
    return c->hold_alt > c->pub.alt_ft + 300.0 ? c->t->climb_kt : c->t->cruise_kt;
}

double fly_own_kt(const ac *c) { return air_ias(c) - c->off_kt; }

/* What is flown instead of w->kt. An autothrottle keeps a speed; people do not: each has a habit of some knots, and drifts slowly
 * about that, more in turns, climbs and descents, less on final, where they watch it. By hand at most 5 knots in all, with an
 * autopilot 3, on final 3, and never more than 4 % of the speed; it changes by a knot in five seconds at most. It depends on the
 * pilot and the time alone, so it is the same again after a rewind. */
static double fly_astray(const sbx_sim *s, ac *c, const want *w)
{
    double off = 0.0, low = c->t->min_kt, high = w->most;
    if (!c->t->autothrottle) {
        double habit = pilot_habit(c), drift = 0.6 * pilot_drift(s, c, 1.7) + 0.4 * pilot_drift(s, c, 1.0);
        int by_hand = c->t->engine == 'H' || in_pattern(c) || (c->t->engine == 'P' && c->pub.rules != 'I');
        int busy = fabs(c->pub.bank) > 10.0 || fabs(c->pub.vs_fpm) > 300.0;
        if (c->pub.st == SBX_ST_FINAL || c->pub.st == SBX_ST_BASE)
            off = by_hand ? 1.2 * habit + 1.5 * drift : 0.6 * habit + drift;
        else
            off = by_hand ? 2.2 * habit + (busy ? 2.5 : 1.5) * drift : 0.8 * habit + (busy ? 1.9 : 1.2) * drift;
        off = clampd(off, -0.04 * w->kt, 0.04 * w->kt);
    }
    c->off_kt += clampd(off - c->off_kt, -0.2 * DT, 0.2 * DT);
    if (c->hold_kt > 0.0) { /* "or less" and "or more" mean what they say */
        int k = c->fms.spd_kind;
        high = k == FSPD_FASTEST ? w->kt : k == FSPD_MOST ? fmin(high, c->hold_kt) : high;
        low = k == FSPD_SLOWEST ? w->kt : k == FSPD_LEAST ? fmax(low, c->hold_kt) : low;
    }
    return clampd(w->kt + c->off_kt, fmin(low, w->kt), fmax(high, w->kt));
}

/* Not inside the circle it would turn on. Once it turns, it does not give up for a few feet. */
static int turn_leads_to(const ac *c, xy to, double side)
{
    double trk = air_way(c), r = turn_radius_air(c, air_tas(c), 0.9, trk, 360.0);
    xy mid = xy_go(c->p, trk + 90.0 * side, r);
    return sbx_xy_dist(mid, to) > r * (c->pub.bank * side > 5.0 ? 0.95 : 1.1);
}

void fly_step(sbx_sim *s, ac *c)
{
    want w;
    w.bank = 0.0;
    w.va = 4.0;
    w.most = 1e9;
    w.nose = -1.0;
    w.kt = free_speed(s, c);
    w.vs = vs_for_alt(c, c->hold_alt);

    switch (c->nav) {
    case NAV_SPOT:
        spot_step(s, c);
        return;
    case NAV_LIFT: {
        double agl = c->pub.alt_ft - sim_field(s);
        w.kt = agl < 15.0 ? 0.0 : fmin(c->t->climb_kt, 20.0 + agl * 0.4);
        w.vs = agl < 25.0 ? 250.0 : fmin(w.vs, 300.0 + agl * 4.0);
        w.bank = agl > 20.0 ? fly_to_heading(c, c->want, 0, agl < 100.0 ? 8.0 : 18.0) : 0.0;
        if (agl > 300.0)
            c->nav = NAV_HEADING;
        break;
    }
    case NAV_DIRECT: {
        double d = sbx_xy_dist(c->p, c->aim), trk = air_way(c), e = sbx_angle(trk, xy_bearing(c->p, c->aim));
        if (d < ac_fps(c) * 1.5 || (d < ac_fps(c) * 4.0 && fabs(e) > 80.0)) {
            fly_heading(c, c->pub.hdg, 0);
            sim_report(s, c, TL(s->cfg.lang, sweatbox_report_passed_point), to_mag(s, c->pub.hdg));
        } else if (fly_runway_ahead(s, c) > 0.0 || !turn_leads_to(c, c->aim, e < 0.0 ? -1.0 : 1.0)) {
            e = 0.0; /* too close beside it: away from it first, then back */
        }
        w.bank = fly_to_heading(c, air_nose(c, sbx_norm360(trk + e)), 0, bank_limit(c, 3.0));
        break;
    }
    case NAV_LEG:
        pattern_step(s, c, &w);
        break;
    case NAV_PATH:
        pattern_path(s, c, &w);
        break;
    case NAV_FMS:
        fms_step(s, c, &w);
        break;
    default:
        if (c->pub.st == SBX_ST_DEPARTING && c->dep_hdg >= 0.0 && c->pub.alt_ft - sim_field(s) > 400.0 && fly_runway_ahead(s, c) <= 0.0) {
            c->want = c->dep_hdg;
            c->want_dir = c->dep_turn;
            c->dep_hdg = -1.0;
        }
        if (c->want_dir != 0 && fabs(sbx_angle(c->pub.hdg, c->want)) < 4.0)
            c->want_dir = 0;
        /* A heading is the nose's, and it drifts. But out along the runway, until it is told a heading and is high enough for it, it stays on its line. */
        w.bank = fly_to_heading(c, c->pub.st == SBX_ST_DEPARTING && (c->dep_hdg >= 0.0 || !c->told_hdg) ? air_nose(c, c->want) : c->want, c->want_dir,
                                bank_limit(c, 3.0));
        break;
    }
    fms_off_plan(s, c, &w);
    if (c->fms.join && c->nav == NAV_HEADING)
        fms_watch(s, c);
    if (c->pub.on_ground) { /* it has just touched down */
        c->off_kt = 0.0;
        ground_step(s, c);
        return;
    }
    if (c->man == MAN_360 || c->man == MAN_ORBIT) {
        double most = bank_limit(c, in_pattern(c) ? 6.0 : 3.0);
        w.bank = c->man_dir * most;
        if (c->man == MAN_ORBIT && air_blows(c)) /* it stays where it is: round the same circle over the ground */
            w.bank = c->man_dir * fmin(atan(ac_fps(c) * ac_fps(c) / (turn_radius_air(c, air_tas(c), 1.0, 0.0, 360.0) * G_FT * air_lean(c))) / RAD, most);
        if (c->nav != NAV_HEADING && c->nav != NAV_DIRECT && c->man == MAN_360)
            w.vs = vs_for_alt(c, c->man_alt);
        if (c->man == MAN_360) {
            double out = c->pub.turn_dps * c->pub.bank / roll_rate(c) * 0.5; /* degrees while it rolls out */
            c->man_left -= c->man_dir * c->pub.turn_dps * DT;
            if (c->man_left <= fabs(out) + 1.0) {
                if (c->man_n > 1) {
                    c->man_n--;
                    c->man_left += 360.0;
                } else {
                    w.bank = 0.0;
                    c->man = MAN_NONE;
                    c->man_n = 0;
                    if (c->nav == NAV_HEADING) {
                        c->want = c->man_hdg;
                        c->want_dir = 0;
                    }
                }
            }
        }
    }
    fly_go(s, c, w.bank, fly_astray(s, c, &w), w.vs, w.va, w.nose);
}

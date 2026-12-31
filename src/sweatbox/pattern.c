/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The traffic pattern, final and landing. The legs are lines in the frame of
 * the runway: u feet along it from the beginning of the pavement, w feet to
 * the side the pattern is on. An aircraft flies along a leg's line, begins the
 * turn to the next early enough to roll out on it, and descends so that it is
 * on a 3 degree path to the touchdown zone, turns included. */
#include <math.h>
#include <string.h>

#include "sweatbox/fms.h"
#include "text/sweatbox.h"

#define TAN3 0.0524078
#define SLOW_NM(c) ((c)->t->engine == 'J' ? 5.0 : 2.5) /* from there to the runway it slows down, whatever speed it was told */
#define LOW_FT 300.0
#define TURN_PART 0.88   /* legs are laid out for that part of the usual bank */
#define STEEP 1.2        /* and in the wind it may bank so much more: 30 degrees instead of 25 */

int in_pattern(const ac *c)
{
    return !c->pub.on_ground && c->nav == NAV_LEG;
}

int on_final(const ac *c)
{
    return !c->pub.on_ground && c->nav == NAV_LEG && c->leg == SBX_ST_FINAL;
}

double pattern_alt(const sbx_sim *s, const ac *c)
{
    double field = sim_field(s), a = s->f->apt.pattern_ft;
    (void)c;
    return a < field + 300.0 ? field + 1000.0 : a;
}

double aim_ft(const rwview *rv, const sbx_type *t)
{
    double a = t->weight == 'S' || t->engine == 'P' ? 450.0 : t->weight == 'M' ? 800.0 : 1000.0, len = rv->len - rv->thr;
    return fmin(a, len * 0.14);
}

double glide_ft(double dtg, double aim)
{
    return fmax(0.0, (dtg + aim) * TAN3);
}

/* Piecewise by distance: far out, coming closer, over the threshold. */
double final_speed(const ac *c, double nm)
{
    const sbx_type *t = c->t;
    double far_kt = t->engine == 'J' ? fmin(t->cruise_kt, 220.0) : fmin(t->cruise_kt, 190.0), v;
    double d1 = t->engine == 'J' ? 15.0 : 8.0, d2 = t->engine == 'J' ? 8.0 : 4.5, d3 = t->engine == 'J' ? 5.0 : 2.8,
           d4 = t->engine == 'J' ? 3.0 : 1.3;
    if (t->engine == 'P' || t->engine == 'H') {
        d1 = 6.0;
        d2 = 3.0;
        d3 = 1.8;
        d4 = 0.9;
    }
    far_kt = fmax(far_kt, t->downwind_kt);
    if (nm >= d1)
        v = far_kt;
    else if (nm >= d2)
        v = t->downwind_kt + (far_kt - t->downwind_kt) * (nm - d2) / (d1 - d2);
    else if (nm >= d3)
        v = t->base_kt + (t->downwind_kt - t->base_kt) * (nm - d3) / (d2 - d3);
    else if (nm >= d4)
        v = t->final_kt + (t->base_kt - t->final_kt) * (nm - d4) / (d3 - d4);
    else
        v = t->final_kt;
    if (t->engine == 'H' && nm < 0.35)
        v = fmax(22.0, t->final_kt * nm / 0.35);
    return v;
}

static double size_ft(const sbx_sim *s, const ac *c)
{
    double p = c->ps_nm > 0.0 ? c->ps_nm : s->f->apt.pattern_nm;
    if (!(p >= 0.1))
        p = 1.0;
    return clampd(p, 0.5, 20.0) * NM_FT;
}

void pattern_said(const sbx_sim *s, ac *c)
{
    const int in = !c->pub.on_ground && c->pub.traffic != 0 && c->rw_surf >= 0 && (c->nav == NAV_LEG || c->nav == NAV_PATH);
    c->pub.circuit = !in ? 0u : (c->short_app ? SBX_CIRCUIT_SHORT : 0u) | (c->extend ? SBX_CIRCUIT_EXTENDS : 0u) |
                                (c->want_270 ? SBX_CIRCUIT_270 : 0u);
    if (in && c->nav == NAV_PATH && c->leg == SBX_ST_FINAL && c->pub.st == SBX_ST_BASE)
        c->pub.circuit |= SBX_CIRCUIT_SHORT; /* it is on its way round */
    c->pub.circuit_nm = in ? size_ft(s, c) / NM_FT : 0.0;
}

/* Feet of flight to lose that height, as steeply as it comfortably does, at that speed over the ground. */
static double descent_ft(const ac *c, double h, double kt)
{
    double by_rate = h * kt * KT / (0.8 * c->t->descend_fpm / 60.0), by_angle = h / tan((c->t->engine == 'J' ? 4.0 : 5.5) * RAD);
    return fmax(by_rate, by_angle);
}

static double side_of(const ac *c) { return c->pub.traffic >= 0 ? 1.0 : -1.0; }

static double leg_course(const ac *c, const rwview *rv, int leg)
{
    double sg = side_of(c);
    switch (leg) {
    case SBX_ST_CROSSWIND: return sbx_norm360(rv->course + 90.0 * sg);
    case SBX_ST_DOWNWIND: return sbx_norm360(rv->course + 180.0);
    case SBX_ST_BASE: return sbx_norm360(rv->course - 90.0 * sg);
    default: return rv->course;
    }
}

/* Of the turn at the end of a leg, at that true airspeed. With the wind behind it on the way round it banks more, so that the circuit keeps
 * its shape; the turn is wider only when that is not enough. */
static double leg_radius(const ac *c, const rwview *rv, int leg, double tas)
{
    double r = turn_radius_gs(c, tas, tas, TURN_PART);
    return air_blows(c) ? fmax(r, turn_radius_air(c, tas, TURN_PART * STEEP, leg_course(c, rv, leg), 90.0 * side_of(c))) : r;
}

/* So much shorter is the way round that corner than the corner. */
static double leg_cut(const ac *c, const rwview *rv, int leg, double tas) { return (2.0 - PI / 2.0) * leg_radius(c, rv, leg, tas); }

static double leg_lead(const ac *c, const rwview *rv, int leg, double tas)
{
    double h = leg_course(c, rv, leg), deg = 90.0 * side_of(c), lead = turn_lead_ft(c, tas, TURN_PART, h, deg);
    return air_blows(c) ? lead - turn_radius_air(c, tas, TURN_PART, h, deg) + leg_radius(c, rv, leg, tas) : lead;
}

void pattern_geometry(sbx_sim *s, ac *c)
{
    rwview rv;
    double p = size_ft(s, c), kt = c->t->base_kt, turns, straight, low, h;
    if (ground_rolling_view(s, c, &rv) != 0)
        return;
    turns = air_true(c, 0.5 * (c->t->downwind_kt + kt));
    c->u_cross = rv.len + p;
    c->w_down = fmax(p, fmax(leg_lead(c, &rv, SBX_ST_UPWIND, turns) + leg_lead(c, &rv, SBX_ST_CROSSWIND, turns),
                             leg_lead(c, &rv, SBX_ST_DOWNWIND, turns) + leg_lead(c, &rv, SBX_ST_BASE, turns)) + 100.0);
    straight = (c->t->weight == 'S' ? 14.0 : c->t->weight == 'M' ? 20.0 : 25.0) * air_gs(c, rv.course, air_true(c, c->t->final_kt)) * KT;
    low = fmax(p, leg_lead(c, &rv, SBX_ST_BASE, turns) + straight);
    /* room to come down from the pattern */
    h = fmax(0.0, c->hold_alt - sim_field(s)) - glide_ft(0.0, aim_ft(&rv, c->t));
    h = descent_ft(c, fmin(h, 3000.0), air_gs(c, rv.course, air_true(c, 0.5 * (kt + c->t->final_kt))));
    low = fmax(low, 0.5 * (h + 0.86 * leg_radius(c, &rv, SBX_ST_BASE, turns) - c->w_down));
    c->u_base = rv.thr - low;
}

/* The line of a leg: a point on it and its course. */
static void leg_line(const ac *c, const rwview *rv, int leg, xy *at, double *course)
{
    *course = leg_course(c, rv, leg);
    switch (leg) {
    case SBX_ST_CROSSWIND: *at = rw_at(rv, c->u_cross, 0.0); break;
    case SBX_ST_DOWNWIND: *at = rw_at(rv, 0.0, c->w_down * side_of(c)); break;
    case SBX_ST_BASE: *at = rw_at(rv, c->u_base, 0.0); break;
    default: *at = rv->o; break;
    }
}

/* Feet to the next leg's line. */
static double leg_left(const ac *c, const rwview *rv)
{
    double sg = c->pub.traffic >= 0 ? 1.0 : -1.0, u = rw_u(rv, c->p), w = sg * rw_w(rv, c->p);
    switch (c->leg) {
    case SBX_ST_UPWIND: return c->u_cross - u;
    case SBX_ST_CROSSWIND: return c->w_down - w;
    case SBX_ST_DOWNWIND: return u - c->u_base;
    case SBX_ST_BASE: return w;
    default: return rv->thr - u;
    }
}

/* Feet of flight from where it is on a leg to the threshold, the rest of the
 * turn it is in and the turns to come included. */
static double to_go(const ac *c, const rwview *rv, int leg, pose at)
{
    double sg = c->pub.traffic >= 0 ? 1.0 : -1.0, u = rw_u(rv, at.p), w = sg * rw_w(rv, at.p);
    double r = leg_radius(c, rv, SBX_ST_BASE, air_true(c, c->t->base_kt)), cut = (2.0 - PI / 2.0) * r, e;
    switch (leg) {
    case SBX_ST_DOWNWIND:
        cut += leg_cut(c, rv, SBX_ST_DOWNWIND, air_true(c, c->t->base_kt));
        return fmax(0.0, u - c->u_base) + c->w_down + rv->thr - c->u_base - cut;
    case SBX_ST_BASE:
        e = fmin(fabs(sbx_angle(at.h, rv->course - 90.0 * sg)), 120.0) * RAD;
        w = fmax(0.0, w - r * sin(e));
        return r * e + w + rv->thr - fmin(u - r * (1.0 - cos(e)), rv->thr) - cut * clampd(w / r, 0.0, 1.0);
    default:
        e = fmin(fabs(sbx_angle(at.h, rv->course)), 120.0) * RAD;
        return r * e + rv->thr - u - r * sin(e);
    }
}

double pattern_to_go(const ac *c, const rwview *rv)
{
    double sg = side_of(c), tas = air_tas(c), base = air_true(c, c->t->base_kt), u, w, d = 0.0;
    double u_cross = c->u_cross, w_down = c->w_down, u_base = c->u_base;
    pose at;
    at.p = c->p;
    at.h = air_way(c);
    if (c->nav == NAV_PATH) {
        at = dubins_at(&c->path, c->path.total);
        d = fmax(0.0, c->path.total - c->path_s);
    }
    if (c->leg != SBX_ST_UPWIND && c->leg != SBX_ST_CROSSWIND && c->leg != SBX_ST_DOWNWIND)
        return d + to_go(c, rv, c->leg, at);
    u = rw_u(rv, at.p);
    w = sg * rw_w(rv, at.p);
    if (c->leg == SBX_ST_DOWNWIND) {
        u_base = fmin(u_base, u - leg_lead(c, rv, SBX_ST_DOWNWIND, tas));
        d += u - u_base;
    } else {
        w_down = c->leg == SBX_ST_CROSSWIND ? fmax(w_down, w + leg_lead(c, rv, SBX_ST_CROSSWIND, tas)) : w_down;
        u_cross = c->leg == SBX_ST_UPWIND ? fmax(u_cross, u + leg_lead(c, rv, SBX_ST_UPWIND, tas)) : u_cross;
        d += (c->leg == SBX_ST_UPWIND ? u_cross - u + w_down - leg_cut(c, rv, SBX_ST_UPWIND, base) : w_down - w) + u_cross - u_base -
             leg_cut(c, rv, SBX_ST_CROSSWIND, base);
    }
    return d + w_down + rv->thr - u_base - (leg_cut(c, rv, SBX_ST_DOWNWIND, base) + leg_cut(c, rv, SBX_ST_BASE, base));
}

static int next_leg(int leg)
{
    switch (leg) {
    case SBX_ST_UPWIND: return SBX_ST_CROSSWIND;
    case SBX_ST_CROSSWIND: return SBX_ST_DOWNWIND;
    case SBX_ST_DOWNWIND: return SBX_ST_BASE;
    default: return SBX_ST_FINAL;
    }
}

static void go_leg(ac *c, int leg)
{
    c->nav = NAV_LEG;
    c->leg = leg;
    c->pub.st = (sbx_status)leg;
    c->turning = 0;
    c->turn_270 = 0;
    c->extend = 0;
    c->turn_now = 0;
    if (leg == SBX_ST_DOWNWIND)
        c->midfield = 0;
}

void pattern_leave(ac *c)
{
    c->fms.tan_gp = 0.0;
    c->leg = 0;
    c->turning = c->turn_270 = c->extend = c->turn_now = c->want_270 = c->short_app = 0;
    c->going_around = 0;
    c->man = MAN_NONE;
    c->pub.traffic = 0;
    c->rw_surf = c->rw_end = -1;
    c->lahso = -1;
    if (c->exit_to >= 0)
        ground_any_exit(c);
    c->pub.cleared_takeoff = 0;
}

/* ---- into it ------------------------------------------------------------------- */

static pose leg_pose(const ac *c, const rwview *rv, int leg, double u, double w)
{
    double sg = c->pub.traffic >= 0 ? 1.0 : -1.0;
    pose q;
    xy at;
    leg_line(c, rv, leg, &at, &q.h);
    q.p = rw_at(rv, u, leg == SBX_ST_FINAL ? 0.0 : w * sg);
    return q;
}

/* The true airspeed on its way into the circuit: it slows down to that of downwind. */
static double joins_kt(const ac *c)
{
    double tas = air_tas(c), slow = air_true(c, c->t->downwind_kt);
    return tas > slow ? 0.5 * (tas + slow) : slow;
}

/* Where it is in a second. */
static pose soon(const ac *c)
{
    pose q;
    q.h = air_way(c);
    q.p = xy_go(c->p, q.h, ac_fps(c) * 1.0);
    return q;
}

int pattern_enter(sbx_sim *s, ac *c, const rwview *rv, int side, int leg)
{
    double kt, tas, r, best = 1e18, len = 0.0, h, alt0 = c->pub.alt_ft, field = sim_field(s), need, extra = 0.0, base_kt = air_true(c, c->t->base_kt);
    pose me;
    dubins d, pick;
    int i, j, found = 0;
    c->rw_surf = rv->surf;
    c->rw_end = rv->end;
    c->fms.join = 0;
    c->fms.tan_gp = 0.0;
    if (leg != SBX_ST_FINAL)
        c->pub.traffic = side;
    c->hold_alt = pattern_alt(s, c);
    c->hold_kt = 0.0;
    c->man = MAN_NONE;
    c->turning = c->turn_270 = c->extend = c->turn_now = c->want_270 = c->midfield = c->short_app = 0;
    c->going_around = 0;
    c->pub.cleared_takeoff = 0;
    pattern_geometry(s, c);
    tas = air_tas(c);
    kt = joins_kt(c);
    r = turn_radius_air(c, kt, 0.8, 0.0, 360.0) * 1.05;
    me = soon(c);
    memset(&pick, 0, sizeof pick);
    h = alt0 - field;
    /* slowing down also takes room */
    need = fmax(0.0, (tas - base_kt) / c->t->decel) * air_gs(c, rv->course, 0.5 * (tas + base_kt)) * KT;
    if (leg == SBX_ST_FINAL || leg == SBX_ST_BASE)
        need = fmax(need, descent_ft(c, fmax(0.0, h - 50.0), air_gs(c, rv->course, 0.5 * (kt + air_true(c, c->t->final_kt)))));
    if (leg == SBX_ST_DOWNWIND || leg == SBX_ST_CROSSWIND) {
        static const double UD[] = {1.0, 0.75, 0.5, 0.3, 0.1};
        static const double WC[] = {-1.0, -0.4, 0.0, 0.25};
        int n = leg == SBX_ST_DOWNWIND ? 5 : 4;
        for (i = 0; i < n; i++) {
            pose to = leg == SBX_ST_DOWNWIND ? leg_pose(c, rv, leg, rv->thr + (rv->len - rv->thr) * UD[i], c->w_down)
                                             : leg_pose(c, rv, leg, c->u_cross, c->w_down * WC[i]);
            double after = leg == SBX_ST_DOWNWIND ? (rv->len - rv->thr) * UD[i] : c->w_down * (1.0 - WC[i]), q;
            dubins_plan(me, to, r, &d);
            /* turning less counts, and so does joining before the middle */
            q = d.total + after + (d.a1 + d.a2) * RAD * r * 0.3 + (leg == SBX_ST_DOWNWIND ? fabs(UD[i] - 0.5) * 1500.0 : 0.0);
            if (q < best) {
                best = q;
                pick = d;
                len = d.total;
                found = 1;
            }
        }
        /* far too high: down in circles first */
        if (alt0 > c->hold_alt + 200.0) {
            double t_down = (alt0 - c->hold_alt - 200.0) / (0.75 * c->t->descend_fpm) * 60.0;
            extra = t_down * kt * KT - len - (leg == SBX_ST_CROSSWIND ? rv->len : 0.5 * rv->len);
        }
    } else {
        double base = rv->thr - c->u_base;
        for (i = 0; i < 60; i++) {
            for (j = 0; j < (leg == SBX_ST_BASE ? 8 : 1); j++) {
                double fin = (leg == SBX_ST_FINAL ? fmax(1.2 * r / 3.0 + 25.0 * air_gs(c, rv->course, air_true(c, c->t->final_kt)) * KT * (c->t->weight == 'S' ? 0.6 : 1.0), 0.5 * base)
                                                  : base) * pow(1.09, i);
                double w = c->w_down * (0.8 + 0.4 * j), total, q;
                pose to = leg_pose(c, rv, leg, rv->thr - fin, w);
                if (fin > 45.0 * NM_FT && found)
                    break;
                dubins_plan(me, to, r, &d);
                total = d.total + fin + (leg == SBX_ST_BASE ? w - 0.43 * r : 0.0);
                q = total + (d.a1 + d.a2) * RAD * r * 0.5;
                if (total < need) /* too steep: only if nothing else will do */
                    q += 1e9 + 100.0 * (need - total);
                if (q < best) {
                    best = q;
                    pick = d;
                    len = d.total;
                    if (leg == SBX_ST_BASE)
                        c->u_base = rv->thr - fin;
                    found = 1;
                }
            }
        }
    }
    if (!found)
        return -1;
    (void)len;
    c->path = pick;
    c->path_s = 0.0;
    c->enter_s = 0.0;
    c->nav = NAV_PATH;
    c->leg = leg;
    c->pub.st = SBX_ST_FLYING;
    if (extra > 0.3 * 2.0 * PI * r) {
        int n = (int)ceil(extra / (2.0 * PI * r));
        fly_360(s, c, side, n > 12 ? 12 : n);
    }
    return 0;
}

/* To the final after vectors: at the altitude it was told until the glide path, not down to the pattern's. */
static int vectored(sbx_sim *s, ac *c, const rwview *rv)
{
    double told = c->hold_alt;
    if (pattern_enter(s, c, rv, c->pub.traffic, SBX_ST_FINAL) != 0)
        return -1;
    c->hold_alt = told;
    return 1;
}

/* On its present heading, if that meets the final far enough out: 0. Else straight there: 1. */
int pattern_app(sbx_sim *s, ac *c, const rwview *rv)
{
    double u = rw_u(rv, c->p), w = rw_w(rv, c->p), turn = sbx_angle(air_way(c), rv->course), out, r, x;
    pose me, to;
    if (fabs(turn) > 100.0)
        return vectored(s, c, rv);
    r = turn_radius_air(c, joins_kt(c), 0.8, 0.0, 360.0) * 1.05;
    me = soon(c);
    u = rw_u(rv, me.p);
    w = rw_w(rv, me.p);
    if (fabs(w) < 400.0 && fabs(turn) < 15.0) {
        x = u + 6.0 * look_ft(c); /* on it already, nearly */
    } else {
        double sn = sin(turn * RAD); /* a heading right of the course (turn < 0) goes to larger w */
        if (fabs(sn) < 0.05 || (w > 0.0) != (sn > 0.0))
            return vectored(s, c, rv);
        x = u + fabs(w / sn) * cos(turn * RAD); /* where the lines meet */
        if (fabs(w / sn) < r * tan(fabs(turn) * 0.5 * RAD))
            return vectored(s, c, rv);
        x += r * tan(fabs(turn) * 0.5 * RAD);
    }
    out = rv->thr - x;
    if (out < fmax(2.2 * NM_FT * (c->t->weight == 'S' ? 0.4 : 1.0), 0.6 * (rv->thr - c->u_base)) || out > 60.0 * NM_FT)
        return vectored(s, c, rv);
    if (vectored(s, c, rv) < 0)
        return -1;
    to.p = rw_at(rv, x, 0.0);
    to.h = rv->course;
    dubins_plan(me, to, r, &c->path);
    c->path_s = 0.0;
    return 0;
}

void pattern_final_from(sbx_sim *s, ac *c, const rwview *rv)
{
    c->rw_surf = rv->surf;
    c->rw_end = rv->end;
    c->pub.traffic = 0;
    c->hold_alt = fmax(c->pub.alt_ft, pattern_alt(s, c));
    pattern_geometry(s, c);
    go_leg(c, SBX_ST_FINAL);
}

/* On the way down with dtg feet to go: straight to the aim point as soon as
 * that is 3 degrees steep (or what its approach has), and steeper if it began too high. */
static void glide(sbx_sim *s, ac *c, const rwview *rv, double dtg, want *w)
{
    double h = c->pub.alt_ft - sim_field(s), v = ac_fps(c), far_ft = fmax(dtg + aim_ft(rv, c->t), 60.0), angle = h / far_ft;
    double vs = -60.0 * v * angle * clampd((angle / (c->fms.tan_gp > 0.0 ? c->fms.tan_gp : TAN3) - 0.9) / 0.1, 0.0, 1.0);
    vs = fmax(vs, -c->t->descend_fpm);
    /* sooner, if it was told to keep a lower altitude */
    if (c->hold_alt < c->pub.alt_ft - 20.0)
        vs = fmin(vs, vs_for_alt(c, c->hold_alt));
    w->vs = vs;
    w->va = 3.0;
}

void pattern_path(sbx_sim *s, ac *c, want *w)
{
    rwview rv;
    double look = look_ft(c), v = ac_fps(c), rest, dtg, nm;
    int i;
    pose q;
    if (ground_rolling_view(s, c, &rv) != 0) {
        pattern_leave(c);
        fly_free(c);
        return;
    }
    c->enter_s += DT;
    if (c->man != MAN_NONE) { /* circling down before it: the way in is worked out again afterwards */
        w->kt = fmin(fmax(c->t->downwind_kt, 0.0), fly_own_kt(c));
        c->path_s = 0.0;
        c->man_alt = c->hold_alt;
        if (c->man == MAN_360 && c->man_n <= 1 && c->man_left < 20.0) {
            c->man = MAN_NONE;
            if (pattern_enter(s, c, &rv, c->pub.traffic, c->leg) != 0)
                fly_free(c);
        }
        return;
    }
    for (i = 0; i < 60 && c->path_s < c->path.total; i++) {
        q = dubins_at(&c->path, c->path_s);
        if (sbx_xy_dist(q.p, c->p) >= look)
            break;
        c->path_s += v * DT * 0.2 + 5.0;
    }
    c->path_s += v * DT * 0.6; /* and on in any case: it never waits for a point it cannot reach */
    if (c->path_s >= c->path.total) {
        go_leg(c, c->leg);
        pattern_step(s, c, w);
        return;
    }
    q = dubins_at(&c->path, c->path_s);
    w->bank = fly_point(c, q.p);
    rest = c->path.total - c->path_s + sbx_xy_dist(q.p, c->p);
    q = dubins_at(&c->path, c->path.total);
    if (c->leg == SBX_ST_FINAL || c->leg == SBX_ST_BASE) {
        dtg = rest + to_go(c, &rv, c->leg, q);
        nm = dtg / NM_FT;
        w->kt = c->hold_kt > 0.0 && nm > 4.0 ? c->hold_kt : fmin(final_speed(c, nm), fmax(fly_own_kt(c), c->t->downwind_kt));
        if (c->leg == SBX_ST_BASE)
            w->kt = fmin(w->kt, fmax(c->t->base_kt, c->t->base_kt + (nm - 4.0) * 15.0));
        w->kt = follow_kt(c, w->kt, fmax(c->t->base_kt, c->hold_kt));
        glide(s, c, &rv, dtg, w);
        if (c->pub.alt_ft < sim_field(s) + LOW_FT && glide_ft(dtg, 0.0) > LOW_FT) /* told so over the runway: not all the way at that height */
            w->vs = vs_for_alt(c, sim_field(s) + LOW_FT);
    } else {
        double slow = fmax(0.0, air_ias(c) - c->t->downwind_kt) / c->t->decel * c->pub.gs_kt * KT + 4000.0;
        w->kt = c->hold_kt > 0.0 ? c->hold_kt : rest > slow ? fly_own_kt(c) : c->t->downwind_kt;
        w->kt = fmin(fmax(w->kt, c->t->downwind_kt), c->t->cruise_kt);
        w->vs = vs_for_alt(c, c->hold_alt);
    }
}

/* ---- out of it -------------------------------------------------------------------- */

void pattern_climb_out(sbx_sim *s, ac *c)
{
    rwview rv;
    c->man = MAN_NONE;
    c->short_app = 0;
    c->pub.cleared_takeoff = 0;
    c->counted &= ~1;
    sim_took_off(s, c);
    if (ground_rolling_view(s, c, &rv) != 0) {
        fly_free(c);
        c->pub.st = SBX_ST_DEPARTING;
        return;
    }
    c->from_rw = 1 + 2 * rv.surf + rv.end;
    if (fms_airborne(s, c)) {
        c->dep_alt = -1.0;
        return;
    }
    if (c->pub.traffic != 0) {
        c->hold_alt = pattern_alt(s, c);
        pattern_geometry(s, c);
        go_leg(c, SBX_ST_UPWIND);
    } else {
        c->hold_alt = fms_departs_to(s, c);
        fly_heading(c, rv.course, 0);
        c->pub.st = SBX_ST_DEPARTING;
        c->leg = 0;
    }
    c->dep_alt = -1.0;
}

void pattern_go_around(sbx_sim *s, ac *c, int why)
{
    text_lang l = s->cfg.lang;
    int missed = fms_can_miss(c);
    if (c->pub.traffic == 0)
        c->pub.traffic = -1;
    c->man = MAN_NONE;
    c->hold_alt = pattern_alt(s, c);
    c->hold_kt = 0.0;
    c->short_app = 0;
    c->want_270 = 0;
    pattern_geometry(s, c);
    go_leg(c, SBX_ST_UPWIND);
    c->going_around = 1;
    follow_no_more(c);
    switch (why) {
    case AROUND_NOT_LINED_UP: sim_report(s, c, "%s", TL(l, sweatbox_report_around_not_lined_up)); break;
    case AROUND_TOO_HIGH: sim_report(s, c, "%s", TL(l, sweatbox_report_around_too_high)); break;
    case AROUND_TOO_FAST: sim_report(s, c, "%s", TL(l, sweatbox_report_around_too_fast)); break;
    case AROUND_WIND: sim_report(s, c, "%s", TL(l, sweatbox_report_around_wind)); break;
    default: break; /* the operator said so */
    }
    if (missed)
        fms_around(s, c); /* it came along an approach: as that one says */
}

/* ---- along it ----------------------------------------------------------------------- */

/* The next leg begins here and now: its line is where the turn comes out. */
static void turn_now(ac *c, const rwview *rv)
{
    double lead = leg_lead(c, rv, c->leg, air_tas(c));
    if (c->leg == SBX_ST_UPWIND)
        c->u_cross = rw_u(rv, c->p) + lead;
    else if (c->leg == SBX_ST_CROSSWIND)
        c->w_down = side_of(c) * rw_w(rv, c->p) + lead;
    else if (c->leg == SBX_ST_DOWNWIND)
        c->u_base = rw_u(rv, c->p) - lead;
}

void pattern_base_here(ac *c, const rwview *rv)
{
    double lead = leg_lead(c, rv, SBX_ST_DOWNWIND, air_tas(c));
    if (c->nav == NAV_LEG && c->leg == SBX_ST_DOWNWIND && !c->extend)
        c->u_base = fmin(c->u_base, rw_u(rv, c->p) + (c->want_270 ? lead : -lead));
}

void pattern_resize(sbx_sim *s, ac *c)
{
    double u_cross = c->u_cross, w_down = c->w_down, u_base = c->u_base;
    pattern_geometry(s, c);
    if (c->leg != SBX_ST_UPWIND)
        c->u_cross = u_cross;
    if (c->leg == SBX_ST_DOWNWIND || c->leg == SBX_ST_BASE || c->leg == SBX_ST_FINAL)
        c->w_down = w_down;
    if (c->leg == SBX_ST_BASE || c->leg == SBX_ST_FINAL)
        c->u_base = u_base;
}

int pattern_s_turns(sbx_sim *s, ac *c, int dir, int n)
{
    rwview rv;
    double r = turn_radius_air(c, air_tas(c), 0.8, 0.0, 360.0), each = 3.6 * r, left, u;
    if (ground_rolling_view(s, c, &rv) != 0)
        return -1;
    u = rw_u(&rv, c->p);
    left = rv.thr - u - (c->t->weight == 'S' ? 0.45 : c->t->weight == 'M' ? 0.8 : 1.3) * NM_FT;
    if (left < n * each)
        return -1;
    c->man = MAN_S;
    c->man_dir = dir;
    c->man_n = n;
    c->man_x = u;
    c->man_len = each;
    return 0;
}

/* Straight to the threshold from where it is, with a short piece of final. */
static void short_approach(sbx_sim *s, ac *c, const rwview *rv)
{
    double base = air_true(c, c->t->base_kt), v = air_gs(c, rv->course, air_true(c, c->t->final_kt)) * KT, h = c->pub.alt_ft - sim_field(s), fin, best = 1e18;
    double r = turn_radius_air(c, base, 0.92, 0.0, 360.0), need = h * air_gs(c, rv->course, base) * KT / (0.92 * c->t->descend_fpm / 60.0) - 0.25 * (rv->len - rv->thr);
    pose me, to;
    dubins d;
    int i;
    me = soon(c);
    for (i = 0; i < 40; i++) {
        double q;
        fin = v * (c->t->weight == 'S' ? 5.0 : 12.0) + i * 0.1 * NM_FT;
        to.p = rw_at(rv, rv->thr - fin, 0.0);
        to.h = rv->course;
        dubins_plan(me, to, r, &d);
        q = d.total + fin;
        if (q < need)
            q += 1e8;
        if (q < best) {
            best = q;
            c->path = d;
        }
    }
    c->path_s = c->enter_s = 0.0;
    c->nav = NAV_PATH;
    c->leg = SBX_ST_FINAL;
    c->pub.st = SBX_ST_BASE;
    c->turning = 0;
}

/* It may be over the middle of the runway, but it flies across it. */
static int across(const ac *c, const rwview *rv)
{
    return c->t->engine != 'H' && (fabs(sbx_angle(air_way(c), rv->course)) > 15.0 || fabs(c->pub.bank) > 15.0);
}

/* So much faster on final because of the wind: half of what is against it, and the gusts, 5 to 15 knots once it blows with 10. Light
 * aircraft half of the gusts. */
static double adds_kt(const sbx_sim *s, const ac *c, const rwview *rv)
{
    air_rwy a;
    if (!air_blows(c) || c->t->engine == 'H')
        return 0.0;
    air_runway(s, rv, &a);
    if (hypot(a.head, a.across) + a.gust < 10.0)
        return 0.0;
    return c->t->weight == 'S' ? fmin(0.5 * a.gust, 10.0) : clampd(0.5 * fmax(a.head, 0.0) + a.gust, 5.0, 15.0);
}

static void final_step(sbx_sim *s, ac *c, const rwview *rv, want *w)
{
    double field = sim_field(s), h = c->pub.alt_ft - field, u = rw_u(rv, c->p), x = rw_w(rv, c->p), v = ac_fps(c);
    double dtg = rv->thr - u, nm = dtg / NM_FT, len = rv->len - rv->thr, flare, hg, near_ft, add = adds_kt(s, c, rv);
    int low = c->pub.landing == SBX_LAND_LOW_APP;
    xy at = rv->o;

    if (c->man == MAN_S) {
        double k = (u + look_ft(c) - c->man_x) / c->man_len;
        if (k >= c->man_n || u - c->man_x > c->man_n * c->man_len) {
            c->man = MAN_NONE;
        } else {
            double side = c->man_dir * 0.058 * c->man_len * sin(2.0 * PI * k);
            w->bank = fly_point(c, rw_at(rv, u + look_ft(c), side));
        }
    }
    if (c->man != MAN_S)
        w->bank = fly_line(c, at, rv->course);
    near_ft = v * 6.0;
    w->kt = final_speed(c, fmax(nm, 0.0));
    if (c->t->engine == 'H' && nm < 0.35 && air_blows(c)) /* it slows down over the ground, to put itself down there */
        w->kt = clampd(air_shown(c, air_true(c, w->kt) - air_tail(c)), 0.0, c->t->cruise_kt);
    if (add > 0.0) /* and less of that over the last 200 ft */
        w->kt = fmax(w->kt, c->t->final_kt + add * fmin(h / 200.0, 1.0));
    w->kt = follow_kt(c, w->kt, nm > SLOW_NM(c) ? c->t->base_kt : c->t->final_kt);
    if (c->hold_kt > 0.0 && nm > SLOW_NM(c))
        w->kt = c->hold_kt;
    if (c->pub.bank > 5.0 || c->pub.bank < -5.0)
        w->kt = fmax(w->kt, c->t->final_kt); /* not slower in a turn */

    if (low) {
        double floor_ft = 200.0;
        hg = fmax(glide_ft(dtg, aim_ft(rv, c->t)), floor_ft);
        if (h < hg + 30.0 && hg <= floor_ft + 0.1)
            w->vs = vs_for_alt(c, field + floor_ft);
        else
            glide(s, c, rv, dtg, w);
        if (h < floor_ft + 40.0 && w->vs < vs_for_alt(c, field + floor_ft))
            w->vs = vs_for_alt(c, field + floor_ft);
        w->kt = fmax(w->kt, c->t->final_kt);
        if (u > rv->len * 0.92) {
            sim_counts(s, 0);
            sim_counts(s, 1);
            if (c->pub.traffic == 0)
                c->pub.traffic = -1;
            pattern_climb_out(s, c);
            c->nav = NAV_LEG;
        }
        return;
    }
    glide(s, c, rv, dtg, w);

    if (!c->winds && h < 300.0 && h > 60.0 && air_too_much(s, c, rv)) {
        c->winds = 1; /* who is told to land there all the same does it the next time */
        pattern_go_around(s, c, AROUND_WIND);
        return;
    }
    if (h < 60.0 && h > 5.0 && across(c, rv)) {
        pattern_go_around(s, c, AROUND_NOT_LINED_UP);
        return;
    }
    /* It has to work out by the threshold, else around again. */
    if (dtg < near_ft && h > 12.0) {
        double down = fmax(0.0, h - 15.0) / (c->t->descend_fpm * 0.9 / 60.0) * v;
        if (fabs(x) > fmax(rv->half + 60.0, fabs(dtg) * 0.12 + 60.0)) {
            pattern_go_around(s, c, AROUND_NOT_LINED_UP);
            return;
        }
        if (dtg - down < -0.55 * len || (dtg < 0.0 && fabs(x) > rv->half * 0.8)) {
            pattern_go_around(s, c, fabs(x) > rv->half * 0.8 ? AROUND_NOT_LINED_UP : AROUND_TOO_HIGH);
            return;
        }
        if (dtg < v * 3.0 && air_ias(c) > c->t->final_kt * 1.2 + 5.0 + add) {
            pattern_go_around(s, c, AROUND_TOO_FAST);
            return;
        }
    }
    /* flare */
    flare = c->t->engine == 'H' ? 12.0 : c->t->weight == 'S' ? 16.0 : c->t->weight == 'M' ? 22.0 : c->t->weight == 'L' ? 30.0 : 36.0;
    flare = fmax(flare, c->pub.vs_fpm * c->pub.vs_fpm / 3600.0 / 8.0 + 4.0);
    if (h < flare && dtg < 200.0) {
        double sink = v * TAN3, most = fmin(-c->pub.vs_fpm / 60.0, fmax(sink, 8.0) * 1.3);
        double k = clampd(h / flare, 0.0, 1.0);
        w->vs = -60.0 * fmax(2.0, fmin(most, 2.0 + (fmax(sink, 4.0) - 2.0) * k));
        w->va = 6.0;
        w->kt = c->t->final_kt * 0.94;
        w->bank = clampd(w->bank, -5.0, 5.0);
        w->nose = rv->course;
        if (h < 0.25) {
            ground_touchdown(s, c);
            return;
        }
    }
}

/* What it was told where `usual` is the speed there. A faster one only while there is room to slow down for base and final behind it. */
static double told_kt(const ac *c, const rwview *rv, pose me, double usual)
{
    double room = 1e9, base = air_true(c, c->t->base_kt), tail = air_tail(c), x = base + tail;
    if (c->hold_kt <= usual)
        return c->hold_kt;
    if (c->leg == SBX_ST_DOWNWIND && !c->extend)
        room = rw_u(rv, c->p) - c->u_base - leg_lead(c, rv, SBX_ST_DOWNWIND, base);
    else if (c->leg == SBX_ST_BASE || c->leg == SBX_ST_FINAL)
        room = to_go(c, rv, c->leg, me) - SLOW_NM(c) * NM_FT;
    return fmin(c->hold_kt, fmax(usual, air_shown(c, sqrt(x * x + 2.0 * c->t->decel * 3600.0 * fmax(room, 0.0) / NM_FT) - tail)));
}

void pattern_step(sbx_sim *s, ac *c, want *w)
{
    rwview rv;
    xy at;
    pose me;
    double course, left, lead, agl = c->pub.alt_ft - sim_field(s), u;
    double sg = c->pub.traffic >= 0 ? 1.0 : -1.0;
    int behind = c->after != 0 && !c->after_turns && c->leg == SBX_ST_DOWNWIND; /* it cannot turn base yet */
    if (ground_rolling_view(s, c, &rv) != 0) {
        pattern_leave(c);
        fly_free(c);
        c->pub.st = SBX_ST_FLYING;
        return;
    }
    if (c->man == MAN_360 || c->man == MAN_ORBIT) { /* fly_step turns it; the leg waits */
        w->kt = c->hold_kt > 0.0 ? c->hold_kt : c->leg == SBX_ST_FINAL ? fmax(c->t->base_kt, c->t->final_kt) : c->t->downwind_kt;
        w->vs = vs_for_alt(c, c->leg == SBX_ST_FINAL || c->leg == SBX_ST_BASE ? c->man_alt : c->hold_alt);
        return;
    }
    if (c->leg == SBX_ST_FINAL && !c->turning) {
        final_step(s, c, &rv, w);
        return;
    }
    me.p = c->p;
    me.h = air_way(c);
    u = rw_u(&rv, c->p);
    leg_line(c, &rv, c->leg, &at, &course);
    if (c->turning) {
        double most = bank_limit(c, 6.0) * (air_blows(c) ? STEEP : 1.0);
        if (c->turn_270) {
            c->turn_left -= fabs(c->pub.turn_dps) * DT;
            w->bank = -sg * most;
            if (c->turn_left < 60.0)
                c->turning = c->turn_270 = 0;
        } else {
            /* one turn that comes out on the line: as tight as that takes */
            double e = sg * sbx_angle(me.h, course), v = ac_fps(c), d, r, b;
            d = sg * ((c->p.x - at.x) * cos(course * RAD) - (c->p.y - at.y) * sin(course * RAD)); /* feet short of it */
            if (e < 6.0 || (d < 0.0 && e < 50.0)) {
                c->turning = 0;
            } else {
                r = d > 1.0 ? d / (1.0 - cos(fmin(e, 150.0) * RAD)) : 1.0;
                b = atan(v * v / (G_FT * r * air_lean(c))) / RAD;
                b = fmin(b, fabs(fly_to_heading(c, air_nose(c, course), (int)sg, most)) + 3.0);
                w->bank = sg * clampd(b, 0.0, most);
            }
        }
    }
    if (!c->turning)
        w->bank = fly_line(c, at, course);

    /* speed */
    switch (c->leg) {
    case SBX_ST_UPWIND:
        w->kt = agl < 400.0 ? fmin(c->t->downwind_kt, c->t->rotate_kt * 1.15 + 5.0) : c->t->downwind_kt;
        if (c->going_around)
            w->kt = fmax(w->kt, c->t->final_kt * 1.05);
        break;
    case SBX_ST_DOWNWIND: w->kt = u < rv.thr ? 0.5 * (c->t->downwind_kt + c->t->base_kt) : c->t->downwind_kt; break;
    case SBX_ST_BASE: w->kt = c->t->base_kt; break;
    case SBX_ST_FINAL: w->kt = fmax(c->t->final_kt, final_speed(c, (rv.thr - u) / NM_FT)); break;
    default: w->kt = c->t->downwind_kt; break;
    }
    w->kt = follow_kt(c, w->kt, c->leg == SBX_ST_FINAL ? c->t->final_kt : c->t->base_kt);
    if (c->hold_kt > 0.0)
        w->kt = told_kt(c, &rv, me, w->kt);
    /* height */
    w->vs = vs_for_alt(c, c->hold_alt);
    if ((c->leg == SBX_ST_DOWNWIND && u < rv.thr && !c->extend && !behind) || c->leg == SBX_ST_BASE || c->leg == SBX_ST_FINAL) {
        want g = *w;
        glide(s, c, &rv, to_go(c, &rv, c->leg, me), &g);
        w->vs = c->leg == SBX_ST_DOWNWIND ? fmin(w->vs, g.vs) : g.vs;
        if (c->pub.landing == SBX_LAND_LOW_APP && agl < 260.0)
            w->vs = fmax(w->vs, 0.0);
    }
    if (c->leg == SBX_ST_FINAL && agl < 200.0) { /* still in its turn */
        int fast = air_ias(c) > c->t->final_kt * 1.2 + 5.0 + adds_kt(s, c, &rv);
        if (fast || (across(c, &rv) && agl < 60.0)) {
            pattern_go_around(s, c, fast ? AROUND_TOO_FAST : AROUND_NOT_LINED_UP);
            return;
        }
    }
    if (c->leg == SBX_ST_DOWNWIND && !c->midfield && !c->turning && u < rv.len * 0.5 && u > 0.0) {
        c->midfield = 1;
        sim_report(s, c, TL(s->cfg.lang, sweatbox_report_midfield), rw_name(&s->f->g, c->rw_surf, c->rw_end));
    }
    if (c->turning || c->leg == SBX_ST_FINAL)
        return;

    /* the next leg */
    if (c->short_app && ((c->leg == SBX_ST_DOWNWIND && u < rv.thr) || c->leg == SBX_ST_BASE)) {
        c->short_app = 0;
        short_approach(s, c, &rv);
        return;
    }
    left = leg_left(c, &rv);
    lead = leg_lead(c, &rv, c->leg, air_tas(c));
    if (c->turn_now)
        turn_now(c, &rv);
    else if (c->extend || behind)
        return;
    if (c->want_270 ? left <= -lead : (c->turn_now || left <= lead)) {
        int now = c->want_270 && left <= -lead;
        if (c->want_270 && !now)
            return;
        go_leg(c, next_leg(c->leg));
        c->turning = 1;
        c->turn_270 = now;
        c->turn_left = 270.0;
        if (now)
            c->want_270 = 0;
        c->going_around = 0;
    }
}

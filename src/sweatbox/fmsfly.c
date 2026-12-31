/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Along a plan: which leg, the bank that keeps it on its path, joining a course from a
 * heading, holds, the runway at the end, and going around. The path of a leg is worked
 * out once, from where the aircraft is when it begins (fmspath.c); here it follows it. */
#include <math.h>
#include <string.h>

#include "sweatbox/cmd.h"
#include "sweatbox/fms.h"
#include "text/sweatbox.h"

#define TURN_BANK 0.84     /* paths are laid out for that part of the usual bank: the rest is for keeping on them */
#define HOLD_BANK 25.0     /* in holds: the FAA's AIM, 5-3-8, with a flight director... */
#define HOLD_DPS 3.0       /* ...or so many degrees a second, when that needs less bank */
#define HOLD_PART 0.91     /* their turns are laid out for that part of it: the rest is to keep on them */
#define LOST_FT 2500.0     /* so far beside its path it works out another one */
#define FIRST_TURN_FT 400.0 /* above the field, after a take-off */
#define NO_SID_FT 1000.0   /* and without a departure that says so; jets half as much again */

gpose fms_pose(const ac *c)
{
    gpose q;
    q.p = c->pub.pos;
    q.h = air_way(c);
    return q;
}

fcond fms_cond_in(const ac *c, double tas, double alt, sbx_uv w)
{
    fcond k;
    double v, by_rate, nose; /* nose: over the ground its way turns more slowly than that, by so much */
    k.kt = fmax(tas, fmax(c->t->min_kt, 40.0));
    k.w = w;
    k.pull = w.u < 0.0 || w.u > 0.0 || w.v < 0.0 || w.v > 0.0 ? G_FT * tan(c->t->bank * TURN_BANK * RAD) : 0.0;
    v = (k.pull > 0.0 ? k.kt + hypot(w.u, w.v) : k.kt) * KT;
    k.r = v * v / (G_FT * tan(c->t->bank * TURN_BANK * RAD));
    nose = v / (k.kt * KT);
    by_rate = v / (3.0 * RAD) * nose; /* standard rate */
    k.roll = v * atan(v * v / fmax(k.r, by_rate) / G_FT) / RAD / roll_rate(c) * 0.5;
    k.r = fmax(k.r, by_rate);
    k.hold_r = fmax(v * v / (G_FT * tan(HOLD_BANK * RAD)), v / (HOLD_DPS * RAD) * nose) / HOLD_PART;
    k.alt_ft = alt;
    return k;
}

fcond fms_cond(const ac *c, double tas) { return fms_cond_in(c, tas, c->pub.alt_ft, c->felt); }

/* ---- along the path ------------------------------------------------------------------ */

/* The curve of the path so many feet ahead of where it is, right positive, 1/ft. */
static double curve_at(const ac *c, double ft)
{
    const fmsstate *f = &c->fms;
    double s = f->s + ft;
    int i = f->seg;
    while (i < f->way.n && s > f->way.v[i].len) {
        s -= f->way.v[i].len;
        i++;
    }
    if (i < f->way.n)
        return f->way.v[i].r > 0.0 ? f->way.v[i].dir / f->way.v[i].r : 0.0;
    /* the next leg is an arc that this one leads into */
    if ((size_t)f->leg + 1u < c->plan->n && !c->plan->v[f->leg].gap) {
        const fleg *z = &c->plan->v[f->leg + 1];
        const sbx_nav_pt *m = z->d.term == SBX_PT_RF ? &z->center : &z->rec;
        if ((z->d.term == SBX_PT_RF || z->d.term == SBX_PT_AF) && z->on_line && m->kind != 0 && fabsf(z->bend) < 15.0f)
            return (z->d.turn == 'L' ? -1.0 : 1.0) / fmax(sbx_dist_ft(m->pos, z->fix.pos), 1000.0);
    }
    return 0.0;
}

/* The bank for it, and how far beside it is in *off. */
static double steer(ac *c, double *off)
{
    fmsstate *f = &c->fms;
    const fseg *g = &f->way.v[f->seg];
    double right, crs, v = fmax(ac_fps(c), 40.0), e, psi, most = bank_limit(c, 5.0), curve, ahead, a, side;
    const double k1 = 0.27, k2 = 0.085;
    if (fleg_is_hold(&c->plan->v[f->leg]) && f->hold_n > 0)
        most = fmin(atan(HOLD_DPS * RAD * fmax(air_tas(c) * KT, 40.0) / G_FT) / RAD, HOLD_BANK);
    fseg_where(g, c->pub.pos, f->s, &right, &crs);
    if (f->off_now != f->offset_ft) /* 25 degrees across to the parallel line */
        f->off_now += clampd(f->offset_ft - f->off_now, -v * 0.42 * DT, v * 0.42 * DT);
    e = right - f->off_now;
    *off = e;
    psi = sbx_angle(crs, air_way(c));
    /* it rolls into a turn, and out of it, half before and half after where it begins */
    ahead = v * fmin(fabs(atan(v * v * (curve_at(c, v * 2.5) - curve_at(c, 0.0)) / G_FT)) / RAD / roll_rate(c) * 0.5, 4.0);
    curve = curve_at(c, ahead);
    side = clampd(k2 * e, -0.7 * v, 0.7 * v);
    if (fabs(psi) > 100.0)
        a = psi > 0.0 ? -1e4 : 1e4;
    else
        a = v * v * curve - k1 * (v * sin(psi * RAD) + side);
    return clampd(atan(a / (G_FT * air_lean(c))) / RAD, -most, most);
}

static double way_left(const fmsstate *f)
{
    double l = -f->s;
    int i;
    for (i = f->seg; i < f->way.n; i++)
        l += f->way.v[i].len;
    return l;
}

/* ---- one leg after the other --------------------------------------------------------------- */

static void say_waits(sbx_sim *s, ac *c)
{
    if (c->fms.told & FTOLD_WAITS)
        return;
    c->fms.told |= FTOLD_WAITS;
    sim_report(s, c, TL(s->cfg.lang, sweatbox_fmsreport_vectors), (int)floor(to_mag(s, c->pub.hdg) + 0.5));
}

static void say_holds(sbx_sim *s, ac *c, const fleg *l)
{
    char z[16];
    if (c->fms.told & FTOLD_HOLDS) { /* it has said that, and why */
        c->fms.told &= ~FTOLD_HOLDS;
        return;
    }
    fleg_name(l, z, sizeof z);
    if (l->fix.id[0] == '\0' && strcmp(z, FMS_HERE) == 0)
        sim_report(s, c, "%s", TL(s->cfg.lang, sweatbox_fmsreport_holding_here));
    else
        sim_report(s, c, TL(s->cfg.lang, sweatbox_fmsreport_holding), z);
}

static int start_leg(sbx_sim *s, ac *c);

/* The way of the plan ends here: it waits for its approach in a hold (1: it still flies along its plan), or on, as it flies. The
 * leg stays for `rejoin`. */
static int leave_plan(sbx_sim *s, ac *c, size_t done)
{
    const fplan *p = c->plan;
    char z[16];
    int more = done + 1u < p->n;
    fleg hold;
    if (fms_there(s, c, !more && p->v[done].gap != FGAP_TOLD)) {
        fly_free(c);
        return 0;
    }
    fleg_name(&p->v[done], z, sizeof z);
    if (fms_end_hold(s, c, done, &hold)) {
        fdraft d;
        fplan *q;
        fleg *l;
        fdraft_init(&d, p);
        l = fdraft_add(&d, done + 1u);
        if (l != NULL) {
            *l = hold;
            l->gap = d.v[done].gap;
            l->put = FPUT_HERE;
            if (!(d.v[done].d.flags & SBX_NL_OVERFLY))
                l->put |= FPUT_OVER;
            d.v[done].gap = FGAP_NONE;
            d.v[done].d.flags |= SBX_NL_OVERFLY;
        }
        q = fdraft_plan(s, &d);
        if (q != NULL) {
            fms_take(s, c, q, (int)done + 1, FHOW_PLAN, 0.0, 1);
            sim_report(s, c, TL(s->cfg.lang, sweatbox_fmsreport_no_approach), z);
            c->fms.told |= FTOLD_HOLDS;
            c->fms.loose = 1;
            return start_leg(s, c) == 0;
        }
    }
    c->fms.leg = (int)done + 1;
    c->fms.hold_n = c->fms.hold_out = 0;
    fms_no_way(&c->fms);
    if (fms_climbing(&p->v[done]) || c->fms.vnav == VNAV_VIA || c->fms.vnav == VNAV_CROSS || c->fms.vnav == VNAV_GLIDE) {
        /* it stays where it was going */
        if (c->fms.vnav == VNAV_GLIDE || c->hold_alt < c->fms.level)
            c->hold_alt = c->fms.level > 0.0 && c->pub.alt_ft > c->fms.level ? c->fms.level : floor(c->pub.alt_ft / 100.0 + 0.5) * 100.0;
        c->fms.vnav = VNAV_OFF;
    }
    fly_free(c);
    c->told_hdg = 0;
    c->fms.loose = 1;
    c->fms.wait_s = 0.0;
    c->pub.st = SBX_ST_FLYING;
    if (p->v[done].gap == FGAP_TOLD)
        sim_report(s, c, TL(s->cfg.lang, sweatbox_fmsreport_only), z, to_mag(s, c->pub.hdg));
    else if (more)
        sim_report(s, c, TL(s->cfg.lang, sweatbox_fmsreport_gap), z, to_mag(s, c->pub.hdg));
    else
        sim_report(s, c, TL(s->cfg.lang, sweatbox_fmsreport_end), z, to_mag(s, c->pub.hdg));
    return 0;
}

/* ...for a hold: it may get slower on its way round, and then the minutes are those of that speed; or faster, also because it climbs
 * into thinner air, and then its turns are wide enough for the end of them. */
static fcond hold_cond(sbx_sim *s, const ac *c)
{
    double kt = air_tas(c), soon;
    fcond k;
    ac then = *c; /* in four minutes */
    then.pub.alt_ft += clampd(c->hold_alt - c->pub.alt_ft, 0.0, 4.0 * fms_climb_fpm(c, c->pub.alt_ft));
    soon = air_true(&then, fmin(fmin(fms_knots(s, &then, NULL), law_most(s, &then)), fms_holding_kt(c, &c->plan->v[c->fms.leg], then.pub.alt_ft)));
    k = fms_cond(c, soon > kt + 5.0 ? soon : kt);
    if (soon < kt - 5.0)
        k.kt = fmax(soon, c->t->min_kt);
    return k;
}

/* The path of the leg from here. Where it turns far and gets faster on the way, the last of the turn is wider than the
 * first: then for that speed. */
static void lay_out(sbx_sim *s, ac *c)
{
    fmsstate *f = &c->fms;
    gpose at = fms_pose(c); /* or, beside its route, where it would be on it */
    double kt = air_tas(c), soon, turns = 0.0;
    int i, level = fabs(c->pub.bank) <= 8.0, hold = fleg_is_hold(&c->plan->v[f->leg]);
    fcond k = hold ? hold_cond(s, c) : fms_cond(c, kt);
    if (f->off_now < 0.0 || f->off_now > 0.0)
        at.p = sbx_offset(at.p, sbx_norm360(at.h - 90.0), f->off_now / NM_FT);
    if (!level)
        k.roll = 0.0;
    fpath_leg(c->plan, (size_t)f->leg, f->how, f->crs, &at, &k, &f->way);
    for (i = 0; i < f->way.n; i++)
        if (f->way.v[i].r > 0.0)
            turns += f->way.v[i].len / f->way.v[i].r / RAD;
    if (turns > 110.0 && !hold && c->plan->v[f->leg].d.term != SBX_PT_RF && c->plan->v[f->leg].d.term != SBX_PT_AF) {
        ac high = *c; /* after a take-off it waits with that until it is higher */
        high.pub.alt_ft = fmax(high.pub.alt_ft, sim_field(s) + 1300.0);
        soon = air_true(c, fms_knots(s, &high, NULL));
        if (soon > kt + 5.0) {
            k = fms_cond(c, kt + 0.7 * fmin(soon - kt, 60.0));
            if (!level)
                k.roll = 0.0;
            fpath_leg(c->plan, (size_t)f->leg, f->how, f->crs, &at, &k, &f->way);
        }
    }
}

/* A published heading leads another way in another wind, or at another speed: its line follows that. */
static void drifts(sbx_sim *s, ac *c)
{
    fmsstate *f = &c->fms;
    const fleg *l = &c->plan->v[f->leg];
    fway was;
    if (!air_blows(c) || !fterm_heading(l->d.term) || l->crs_true < 0.0f || f->way.n == 0 || f->seg != f->way.n - 1 || f->way.v[f->seg].r > 0.0 ||
        fabs(sbx_angle(f->way.v[f->seg].h, air_drift(c, (double)l->crs_true))) < 2.0)
        return;
    was = f->way;
    lay_out(s, c);
    if (f->way.n == 0 || f->way.skip) {
        f->way = was;
        return;
    }
    f->seg = 0;
    f->s = 0.0;
}

int fms_beside(const ac *c, size_t i)
{
    const fplan *p = c->plan;
    size_t k;
    for (k = i; k < p->n && k <= i + 1u; k++)
        if (p->v[k].sec >= FSEC_APPROACH || fleg_is_hold(&p->v[k]))
            return 0;
    return 1;
}

/* Works out the way of the leg it flies now. 0, or -1: there was none, and it has left its plan. */
static int start_leg(sbx_sim *s, ac *c)
{
    fmsstate *f = &c->fms;
    const fplan *p = c->plan;
    int guard;
    for (guard = 0; guard < 40; guard++) {
        const fleg *l;
        if ((size_t)f->leg >= p->n)
            return leave_plan(s, c, p->n - 1u) ? 0 : -1;
        l = &p->v[f->leg];
        if (l->sec == FSEC_MISSED && !f->around) { /* it has not been told to land, and cannot */
            if (fms_there(s, c, 1)) {
                fly_free(c);
                return -1;
            }
            if (!fms_around(s, c) || c->nav != NAV_FMS)
                return leave_plan(s, c, (size_t)f->leg - 1u) ? 0 : -1;
            continue;
        }
        f->seg = 0;
        f->s = 0.0;
        f->off_s = 0.0;
        f->hold_n = 0;
        if (!fms_beside(c, (size_t)f->leg))
            f->offset_ft = 0.0;
        if (f->hold_out == 2)
            f->hold_out = 0;
        lay_out(s, c);
        if (f->way.n > 0 && !f->way.skip) {
            if (fleg_is_hold(l) && !f->way.before) {
                f->hold_n = 1;
                if (l->d.term == SBX_PT_HM)
                    say_holds(s, c, l);
            }
            return 0;
        }
        /* it is there already, or cannot get there: the next one */
        fms_passed(c, (size_t)f->leg);
        if (fleg_ends_at_fix(l)) /* its limits hold until it is beside it */
            f->over_ft = fmin(sbx_dist_ft(c->pub.pos, l->fix.pos), 5.0 * NM_FT);
        if (l->gap || (size_t)f->leg + 1u >= p->n)
            return leave_plan(s, c, (size_t)f->leg) ? 0 : -1;
        f->leg++;
        f->how = FHOW_PLAN;
    }
    return leave_plan(s, c, (size_t)f->leg < p->n ? (size_t)f->leg : p->n - 1u) ? 0 : -1;
}

/* At the fix of a hold: once more round, or on. 1: on */
static int hold_over(sbx_sim *s, ac *c)
{
    fmsstate *f = &c->fms;
    const fleg *l = &c->plan->v[f->leg];
    gpose at = fms_pose(c);
    fcond k = hold_cond(s, c);
    int first = f->hold_n == 0;
    if (f->hold_out) /* told to leave it, also before it was there */
        return 1;
    if (!first) {
        if (l->d.term == SBX_PT_HF) {
            char z[16];
            if (f->hold_n > 1 || l->crs_true < 0.0f || fabs(sbx_angle((double)l->crs_true, at.h)) <= HOLD_OFF_DEG)
                return 1;
            fleg_name(l, z, sizeof z);
            sim_report(s, c, TL(s->cfg.lang, sweatbox_fmsreport_once_more), z);
        }
        if (l->d.term == SBX_PT_HA && c->pub.alt_ft > fmin(l->d.alt1, c->hold_alt) - 50.0)
            return 1;
    }
    if (first && l->d.term == SBX_PT_HA && c->pub.alt_ft > l->d.alt1 - 50.0)
        return 1; /* high enough already */
    fpath_hold(c->plan, (size_t)f->leg, &at, &k, !first, &f->way);
    f->seg = 0;
    f->s = 0.0;
    f->hold_n++;
    if (first && l->d.term == SBX_PT_HM)
        say_holds(s, c, l);
    return f->way.n == 0;
}

/* Is the leg flown? */
static int leg_over(sbx_sim *s, ac *c)
{
    fmsstate *f = &c->fms;
    const fplan *p = c->plan;
    const fleg *l = &p->v[f->leg];
    double left;
    if (fleg_is_hold(l) && f->hold_n > 0 && f->hold_out == 1 && f->way.n - f->seg > 1) {
        /* told to leave: back to the fix now */
        gpose at = fms_pose(c);
        fcond k = fms_cond(c, air_tas(c));
        fway w;
        k.roll = 0.0;
        fpath_hold_end(p, (size_t)f->leg, &at, &k, &w);
        if (w.n > 0 && fway_len(&w) < way_left(f)) {
            f->way = w;
            f->seg = 0;
            f->s = 0.0;
        }
        f->hold_out = 2;
    }
    if (f->way.end == FEND_ALT && f->way.before == 0) {
        double to = f->way.alt;
        /* no higher than it is cleared to, or it would fly on for ever */
        if (c->hold_alt < to && c->pub.alt_ft > c->hold_alt - 60.0 && c->pub.alt_ft < to)
            to = c->hold_alt - 60.0;
        if (fms_climbing(l) || c->pub.alt_ft < to)
            return c->pub.alt_ft >= to - 30.0;
        return 1;
    }
    if (f->way.end == FEND_NEVER) {
        if (f->seg == f->way.n - 1 && fabs(c->pub.bank) < 5.0)
            say_waits(s, c);
        return 0;
    }
    left = way_left(f);
    if (fleg_is_hold(l))
        return left <= ac_fps(c) * DT * 0.6 && hold_over(s, c);
    if (left <= ac_fps(c) * DT * 0.6) {
        /* it was carried far out in a turn: not there yet */
        if (f->way.end == FEND_PATH && fleg_ends_at_fix(l) && f->way.n > 1 &&
            sbx_dist_ft(c->pub.pos, l->fix.pos) > fmax(4.0 * LOST_FT / 5.0, 0.5 * fms_cond(c, air_tas(c)).r) + fabs(f->off_now)) {
            start_leg(s, c);
            return 0;
        }
        return 1;
    }
    if (left < 40.0 * NM_FT) {
        fcond k = fms_cond(c, air_tas(c));
        if (left <= fpath_lead(p, (size_t)f->leg, &f->way, &k))
            return 1;
    }
    return 0;
}

/* ---- the runway ---------------------------------------------------------------------------------- */

/* The runway its approach leads to, as the airport's file has it: 0 or -1. */
static int its_runway(const sbx_sim *s, const ac *c, rwview *v)
{
    const fplan *p = c->plan;
    if (!sim_have(s) || p->rwy_arr[0] == '\0' || !sbxt_ieq(slice_cstr(p->arr), s->f->apt.icao))
        return -1;
    return rw_find(&s->f->g, p->rwy_arr, v);
}

/* To another runway than that of the approach, or from an approach that is for none: beside it straight in, else round by
 * sight. to: feet to the end of the approach. */
static int land_elsewhere(sbx_sim *s, ac *c, double to)
{
    fmsstate *f = &c->fms;
    rwview v;
    double turn, away, was_total;
    int left, right, leg, over = (size_t)f->leg == c->plan->map && way_left(f) < ac_fps(c) * 1.5;
    ac was;
    if (f->circle != 0) {
        if (rw_view(&s->f->g, f->circle - 1, f->circle_end, &v) != 0)
            return 0;
    } else {
        size_t i;
        int end;
        double best = 91.0;
        if (!sim_have(s) || !sbxt_ieq(slice_cstr(c->plan->arr), s->f->apt.icao))
            return 0;
        memset(&v, 0, sizeof v);
        for (i = 0; i < s->f->apt.ns; i++) /* the one that lies best */
            for (end = 0; end < 2 && s->f->apt.s[i].kind == SBX_RUNWAY; end++) {
                rwview o;
                if (rw_view(&s->f->g, (int)i, end, &o) == 0 && fabs(sbx_angle(air_way(c), o.course)) < best) {
                    best = fabs(sbx_angle(air_way(c), o.course));
                    v = o;
                }
            }
        if (best > 90.0)
            return 0;
    }
    turn = fabs(sbx_angle(air_way(c), v.course));
    away = sbx_xy_dist(c->p, rw_at(&v, v.thr, 0.0));
    if (turn < 35.0 && v.thr - rw_u(&v, c->p) > 1.5 * NM_FT) {
        if (!over && (away > 4.5 * NM_FT || to > 5.0 * NM_FT))
            return 0;
        c->pub.traffic = 0;
        return pattern_enter(s, c, &v, 0, SBX_ST_FINAL) == 0;
    }
    if (!over && sbx_xy_dist(c->p, rw_at(&v, 0.5 * v.len, 0.0)) > 2.2 * NM_FT)
        return 0;
    leg = turn > 120.0 ? SBX_ST_DOWNWIND : SBX_ST_BASE;
    was = *c; /* the shorter way round */
    left = pattern_enter(s, c, &v, -1, leg);
    was_total = c->path.total;
    *c = was;
    right = pattern_enter(s, c, &v, 1, leg);
    if (right != 0 || (left == 0 && was_total < c->path.total)) {
        *c = was;
        if (left != 0 || pattern_enter(s, c, &v, -1, leg) != 0) {
            *c = was;
            return 0;
        }
    }
    /* about as low as it is: nobody climbs to the altitude of the pattern for this */
    c->hold_alt = fmin(c->hold_alt, fmax(ceil(c->pub.alt_ft / 100.0) * 100.0, sim_field(s) + 800.0));
    return 1;
}

/* It belongs to the airport that it lands at: 0, or -1. */
static int arrives(sbx_sim *s, ac *c)
{
    int k = fms_not_here(s, c->plan) ? sim_slot(s, c->plan->arr) : (int)c->slot;
    return k >= 0 ? sim_rebind(s, c, (unsigned)k) : -1;
}

/* On the way in: the final of the runway takes over once it is on it. 1: it has. */
static int try_land(sbx_sim *s, ac *c)
{
    fmsstate *f = &c->fms;
    const fplan *p = c->plan;
    rwview v;
    double to = fms_to_runway(c), u, x, turn, r, dtg, path;
    int last, over;
    size_t i;
    if (fms_elsewhere(s, c, p)) /* it leaves the session there */
        return 0;
    if (f->cleared != 1 || f->around || p->map >= p->n || (size_t)f->leg < p->app_at || (size_t)f->leg > p->map || to < 0.0)
        return 0;
    if (!(f->told & FTOLD_ESTABLISHED) && (size_t)f->leg >= p->faf && f->seg == f->way.n - 1 &&
        (fabs(c->pub.bank) < 3.0 || p->v[f->leg].d.term == SBX_PT_RF)) {
        char name[24];
        f->told |= FTOLD_ESTABLISHED;
        sbx_app_words(name, sizeof name, p->app_type, p->app, p->rwy_arr);
        sim_report(s, c, TL(s->cfg.lang, sweatbox_fmsreport_established), name);
    }
    over = (size_t)f->leg == p->map && way_left(f) < ac_fps(c) * 1.5; /* the approach ends here: the rest by sight */
    if ((to > 9.0 * NM_FT && !over) || to > 16.0 * NM_FT || f->seg < f->way.n - 1 || arrives(s, c) != 0)
        return 0;
    if (f->circle != 0 || p->rwy_arr[0] == '\0')
        return land_elsewhere(s, c, to);
    if (its_runway(s, c, &v) != 0) {
        if (!(f->told & FTOLD_NO_RUNWAY) && p->rwy_arr[0] != '\0' && to < 4.0 * NM_FT) {
            f->told |= FTOLD_NO_RUNWAY;
            sim_report(s, c, TL(s->cfg.lang, sweatbox_fmsreport_no_runway), p->rwy_arr);
        }
        return 0;
    }
    u = rw_u(&v, c->p);
    x = rw_w(&v, c->p);
    dtg = v.thr - u;
    turn = sbx_angle(v.course, air_way(c));
    if (over && fabs(turn) > 40.0) { /* round to it by sight */
        f->circle = v.surf + 1;
        f->circle_end = v.end;
        if (land_elsewhere(s, c, to))
            return 1;
        f->circle = 0;
        return 0;
    }
    if (dtg < -200.0 || (dtg > 9.0 * NM_FT && !over) || fabs(turn) > 60.0)
        return 0;
    last = 1; /* no more altitudes to keep */
    for (i = (size_t)f->leg; i < p->map; i++)
        if (p->v[i].d.alt != SBX_ALT_NONE)
            last = 0;
    path = fms_glide_at(s, c, dtg);
    r = fms_cond(c, air_tas(c)).r;
    if (fabs(x) < 120.0 + dtg * 0.004 && fabs(turn) < 1.5 && !over) {
        if (!last || dtg > 5.0 * NM_FT || (c->pub.alt_ft > path + 150.0 && dtg > 2.0 * NM_FT))
            return 0;
    } else {
        /* It comes from the side: onto the runway's line where that takes a gentle turn, at the latest before it is
         * too near to line up. */
        double need = r * (1.0 - cos(turn * RAD)) + ac_fps(c) * 3.0 * fabs(sin(turn * RAD));
        int to_it = x * turn < 0.0;
        double latest = fmax(ac_fps(c) * 22.0, 0.55 * NM_FT);
        if (over)
            latest = 1e9;
        if (!((to_it && fabs(x) <= need && dtg < 5.0 * NM_FT && last) || dtg < latest || (size_t)f->leg > p->map))
            return 0;
    }
    {
        double kt = c->hold_kt, alt = c->pub.alt_ft;
        if (f->tan_gp == 0.0)
            (void)fms_glide_at(s, c, 0.0);
        c->man = MAN_NONE;
        c->short_app = c->want_270 = c->going_around = 0;
        pattern_final_from(s, c, &v);
        c->hold_kt = kt;
        c->hold_alt = fmax(alt, c->hold_alt);
    }
    return 1;
}

/* ---- the step --------------------------------------------------------------------------------------- */

void fms_step(sbx_sim *s, ac *c, want *w)
{
    fmsstate *f = &c->fms;
    double off;
    int i;
    if (c->plan == NULL || c->plan->n == 0) {
        fly_free(c);
        return;
    }
    if (f->way.end == FEND_NEVER && f->way.n > 0) {
        fms_no_vectors(s, c);
        fms_adrift(s, c);
    }
    if (f->way.n == 0) {
        int sid = (size_t)f->leg < c->plan->n && c->plan->v[f->leg].sec == FSEC_SID;
        if (c->pub.st == SBX_ST_DEPARTING &&
            (c->pub.alt_ft - sim_field(s) < (sid ? FIRST_TURN_FT : c->t->engine == 'J' ? NO_SID_FT * 1.5 : NO_SID_FT) || fly_runway_ahead(s, c) > 0.0)) {
            /* just airborne: along the runway first */
            w->bank = fly_to_heading(c, air_nose(c, c->want), 0, bank_limit(c, 3.0));
            fms_vertical(s, c, w);
            w->kt = fms_knots(s, c, &w->most);
            return;
        }
        if (c->pub.st == SBX_ST_DEPARTING && f->how == FHOW_PLAN && !sid && f->leg == 0) {
            fjoin j; /* the first place ahead */
            if (fms_ahead_of(c->plan, 0, c->pub.pos, air_way(c), fms_cond(c, air_tas(c)).r, FAHEAD_FIRST, &j) == 0) {
                f->leg = j.leg;
                f->how = j.how;
                f->crs = j.crs;
            }
        } else if (c->pub.st == SBX_ST_DEPARTING && f->how == FHOW_PLAN) {
            /* places at the runway it has passed on the way up */
            const fplan *p = c->plan;
            while ((size_t)f->leg + 1u < p->n && !p->v[f->leg].gap && fleg_ends_at_fix(&p->v[f->leg]) &&
                   (p->v[f->leg].d.term == SBX_PT_IF || p->v[f->leg].fix.kind == SBX_NV_RUNWAY || f->leg == 0)) {
                double nm = sbx_dist_nm(c->pub.pos, p->v[f->leg].fix.pos);
                double side = fabs(sbx_angle(air_way(c), sbx_bearing(c->pub.pos, p->v[f->leg].fix.pos)));
                if (nm > 3.0 || side < (nm < 0.3 ? 20.0 : 60.0))
                    break;
                f->leg++;
            }
        }
        if (start_leg(s, c) != 0) {
            fms_vertical(s, c, w);
            w->kt = fms_knots(s, c, &w->most);
            w->bank = 0.0;
            return;
        }
    }
    if (s->st.ms % 1000u == 0)
        fms_down_in_time(s, c);
    if (!f->around && f->cleared == 0 && (size_t)f->leg >= c->plan->app_at && fms_elsewhere(s, c, c->plan)) {
        f->cleared = 1; /* there nobody else says so */
        if (f->vnav != VNAV_GLIDE) {
            f->vnav = VNAV_GLIDE;
            f->level = c->hold_alt;
        }
    }
    if (f->efc_ms != 0 && s->st.ms >= f->efc_ms) {
        f->efc_ms = 0;
        if (f->hold_out == 0)
            f->hold_out = 1;
    }
    if (f->over_ft > 0.0)
        f->over_ft = fmax(f->over_ft - ac_fps(c) * DT, 0.0);
    if ((f->how == FHOW_LEFT || f->how == FHOW_RIGHT) && f->way.n > 0 && f->way.v[f->seg].r <= 0.0 && f->seg == f->way.n - 1)
        f->how = FHOW_DIRECT; /* it has turned */
    fms_speed_until(c, fms_to_runway(c));
    drifts(s, c);
    for (i = 0; i < 24; i++) {
        double right, crs;
        f->s = fseg_where(&f->way.v[f->seg], c->pub.pos, f->s, &right, &crs);
        if (f->s >= f->way.v[f->seg].len && f->seg + 1 < f->way.n) {
            f->seg++;
            f->s = 0.0;
            continue;
        }
        if (!leg_over(s, c))
            break;
        if (fleg_is_hold(&c->plan->v[f->leg]) && f->hold_out)
            f->hold_out = 0;
        f->over_ft = f->way.end == FEND_PATH ? fmax(way_left(f), 0.0) : 0.0;
        fms_passed(c, (size_t)f->leg);
        if (c->plan->v[f->leg].gap || (size_t)f->leg + 1u >= c->plan->n) {
            (void)leave_plan(s, c, (size_t)f->leg);
            break;
        }
        f->leg++;
        f->how = FHOW_PLAN;
        if (start_leg(s, c) != 0)
            break;
    }
    if (c->nav == NAV_FMS && fms_there(s, c, 0))
        fly_free(c);
    if (c->nav != NAV_FMS) {
        w->bank = 0.0;
        fms_vertical(s, c, w);
        return;
    }
    if (c->pub.st == SBX_ST_DEPARTING && c->plan->v[f->leg].sec != FSEC_SID)
        c->pub.st = SBX_ST_FLYING;
    w->bank = steer(c, &off);
    if (fabs(off) > LOST_FT + fabs(f->offset_ft - f->off_now))
        f->off_s += DT;
    else
        f->off_s = 0.0;
    if (f->off_s > 8.0) { /* the wind of a speed that changed much: anew from here */
        int n = f->hold_n;
        f->off_s = 0.0;
        if (n == 0)
            start_leg(s, c);
        else {
            gpose at = fms_pose(c);
            fcond k = fms_cond(c, air_tas(c));
            fpath_hold_end(c->plan, (size_t)f->leg, &at, &k, &f->way);
            f->seg = 0;
            f->s = 0.0;
        }
        if (c->nav != NAV_FMS || f->way.n == 0) {
            w->bank = 0.0;
            return;
        }
    }
    fms_vertical(s, c, w);
    w->kt = fms_knots(s, c, &w->most);
    w->va = f->vnav == VNAV_GLIDE ? 3.0 : 4.0;
    if (try_land(s, c)) {
        if (c->nav == NAV_LEG)
            pattern_step(s, c, w);
        else if (c->nav == NAV_PATH)
            pattern_path(s, c, w);
    }
}

/* On a heading, waiting for the line of the leg it is to join. */
/* The line of the course it is to join. 0, or -1: there is none. */
static int line_to_join(const ac *c, fseg *g)
{
    const fmsstate *f = &c->fms;
    const fplan *p = c->plan;
    size_t i = f->leg > 0 ? (size_t)f->leg : 0;
    memset(g, 0, sizeof *g);
    if (p == NULL || i >= p->n)
        return -1;
    if (f->how == FHOW_COURSE && p->v[i].fix.kind != 0) {
        g->p = p->v[i].fix.pos;
        g->h = f->crs;
        return 0;
    }
    return fpath_line(p, i, &g->p, &g->h);
}

/* It is to join the final of an approach. */
static int joins_final(const ac *c)
{
    const fplan *p = c->plan;
    return (size_t)c->fms.leg <= p->map && p->map < p->n && p->v[c->fms.leg].sec == FSEC_APPROACH;
}

/* May it join its course where it meets it, u feet along the line g and at the angle psi? The final of an approach only on the
 * approach's side of the runway, before the final approach fix, and not from behind. */
static int may_join(const ac *c, const fseg *g, double u, double psi)
{
    const fplan *p = c->plan;
    double w, k, until;
    if (!joins_final(c))
        return 1;
    until = p->faf < p->map ? fseg_where(g, p->v[p->faf].fix.pos, 0.0, &w, &k)
                            : fseg_where(g, p->v[p->map].fix.pos, 0.0, &w, &k) - 4.0 * NM_FT;
    return fabs(psi) <= FMS_JOIN_DEG && u <= until;
}

/* Where somebody meets the line who is u along it, `right` of it, and flies at the angle psi to it. 0, or -1: nowhere. */
static int meets(double u, double right, double psi, double *there)
{
    double sn = sin(psi * RAD);
    *there = u;
    if (fabs(right) < 0.08 * NM_FT && fabs(psi) < 25.0)
        return 0;
    if (right * sn >= 0.0 || fabs(sn) < 0.02)
        return -1;
    *there = u + fabs(right / sn) * cos(psi * RAD);
    return 0;
}

int fms_will_join(const ac *c, gpose *at)
{
    fseg g;
    double u, right, crs, psi, there;
    if (line_to_join(c, &g) != 0)
        return 0;
    u = fseg_where(&g, c->pub.pos, 0.0, &right, &crs);
    psi = sbx_angle(crs, air_drift(c, c->want));
    if (meets(u, right, psi, &there) != 0 || !may_join(c, &g, there, psi))
        return 0;
    if (at != NULL)
        *at = fseg_at(&g, there);
    return 1;
}

void fms_watch(sbx_sim *s, ac *c)
{
    fmsstate *f = &c->fms;
    const fplan *p = c->plan;
    size_t i;
    fseg g;
    double right, crs, psi, u, v = ac_fps(c), lead, sn, there;
    fcond k;
    if (line_to_join(c, &g) != 0) {
        f->join = 0;
        return;
    }
    i = (size_t)f->leg;
    u = fseg_where(&g, c->pub.pos, 0.0, &right, &crs);
    psi = sbx_angle(crs, air_way(c));
    k = fms_cond(c, air_tas(c));
    sn = sin(psi * RAD);
    lead = fcond_r(&k, crs, psi) * (1.0 - cos(psi * RAD)) + k.roll * fabs(sn);
    if (fabs(sbx_angle(c->pub.hdg, c->want)) >= 2.0)
        f->told &= ~FTOLD_JOIN; /* another heading: what it said was about the one before */
    else if ((f->told & FTOLD_JOIN) == 0 && !fms_will_join(c, NULL)) {
        int hdg = (int)floor(to_mag(s, c->want) + 0.5);
        f->told |= FTOLD_JOIN;
        if (joins_final(c)) {
            char name[24];
            sbx_app_words(name, sizeof name, p->app_type, p->app, p->rwy_arr);
            sim_report(s, c, TL(s->cfg.lang, sweatbox_fmsreport_no_final), name, hdg);
        } else
            sim_report(s, c, TL(s->cfg.lang, sweatbox_fmsreport_no_join), hdg);
    }
    if (right * psi < 0.0 && fabs(psi) > 0.5 ? fabs(right) > lead + v * DT * fabs(sn) : fabs(right) > 0.08 * NM_FT || fabs(psi) > 25.0)
        return;
    if (joins_final(c) && (meets(u, right, psi, &there) != 0 || !may_join(c, &g, there - 0.1 * NM_FT, psi))) /* over it, and on */
        return;
    /* On it now. The first fix of the line that is still ahead: */
    while (i + 1u < p->n && f->how == FHOW_COURSE && !p->v[i].gap && p->v[i + 1u].on_line && u > -k.r * tan(fmin(fabs(psi), 120.0) * 0.5 * RAD) - v * 2.0 &&
           fabsf(p->v[i + 1u].bend) < 5.0f && p->v[i + 1u].sec == p->v[i].sec) {
        i++;
        memset(&g, 0, sizeof g);
        if (fpath_line(p, i, &g.p, &g.h) != 0)
            break;
        u = fseg_where(&g, c->pub.pos, 0.0, &right, &crs);
        f->crs = g.h;
    }
    f->leg = (int)i;
    f->join = 0;
    fms_no_way(f);
    c->nav = NAV_FMS;
    c->man = MAN_NONE;
    c->pub.st = SBX_ST_FLYING;
    if (f->cleared == 1) {
        f->level = c->hold_alt;
        f->vnav = VNAV_GLIDE;
    } else if (f->cleared == 2)
        sim_report(s, c, TL(s->cfg.lang, sweatbox_fmsreport_localizer), p->rwy_arr);
}

/* ---- beginning and end --------------------------------------------------------------------------------- */

int fms_airborne(sbx_sim *s, ac *c)
{
    rwview rv;
    char rw[4];
    c->told_hdg = c->dep_hdg >= 0.0;
    if (c->plan == NULL || c->plan->n == 0)
        return 0;
    if (c->fms.filed != FFILED_NO && c->dep_alt < 0.0 && c->pub.cruise_ft > 0 && c->pub.traffic == 0)
        c->dep_alt = c->pub.cruise_ft;
    if (c->fms.leg > 0 || c->dep_hdg >= 0.0 || c->pub.traffic != 0 || ground_rolling_view(s, c, &rv) != 0)
        return 0;
    fms_rwy(rw, rw_name(&s->f->g, c->rw_surf, c->rw_end));
    if (s->nav != NULL && c->plan->v[0].sec == FSEC_SID && strcmp(rw, c->plan->rwy_dep) != 0) {
        /* it was planned for another runway */
        fdraft d;
        fplan *p;
        char id[8], tr[6], other[8], other_tr[6];
        fdraft_init(&d, c->plan);
        copy_str(id, sizeof id, d.h.sid);
        copy_str(tr, sizeof tr, d.h.sid_trans);
        if (d.err || froute_sid(s, &d, id, tr, rw) != 0) {
            if (!d.err && froute_sid_like(s, &d, id, tr, rw, other, other_tr) == 0 && froute_sid(s, &d, other, other_tr, rw) == 0)
                sim_report(s, c, TL(s->cfg.lang, sweatbox_fmsreport_sid_instead), id, rw, other);
            else {
                size_t k = 0; /* without one: along the runway, then to the rest of the plan */
                while (k < d.n && d.v[k].sec == FSEC_SID)
                    k++;
                sim_report(s, c, TL(s->cfg.lang, sweatbox_fmsreport_sid_runway), id, rw);
                if (d.err || k >= d.n) {
                    fdraft_free(&d);
                    return 0;
                }
                fdraft_cut(&d, 0, k);
                d.h.sid[0] = d.h.sid_trans[0] = '\0';
            }
        }
        p = fdraft_plan(s, &d);
        if (p != NULL)
            fms_take(s, c, p, 0, FHOW_PLAN, 0.0, 0);
    }
    c->hold_alt = fms_departs_to(s, c);
    fly_heading(c, rv.course, 0);
    c->pub.st = SBX_ST_DEPARTING;
    c->leg = 0;
    c->fms.leg = 0;
    c->fms.how = FHOW_PLAN;
    fms_no_way(&c->fms);
    c->fms.over_ft = 0.0;
    c->fms.vnav = VNAV_VIA;
    c->fms.level = c->hold_alt;
    c->fms.around = 0;
    c->nav = NAV_FMS;
    if (c->dep_alt >= 0.0)
        fms_over_top(s, c, c->dep_alt);
    clr_airborne(s, c);
    return 1;
}

int fms_around(sbx_sim *s, ac *c)
{
    fmsstate *f = &c->fms;
    const fplan *p = c->plan;
    size_t i, leg;
    double top = -1.0, crs = air_way(c);
    int how = FHOW_PLAN;
    if (p == NULL || p->missed_at >= p->n || f->around)
        return 0;
    for (i = p->missed_at; i < p->n; i++)
        if (p->v[i].d.alt != SBX_ALT_NONE && (p->v[i].d.alt1 > top) && p->v[i].d.alt != SBX_ALT_BELOW)
            top = p->v[i].d.alt1;
    if (top < sim_field(s) + 800.0)
        top = fmax(pattern_alt(s, c), top);
    leg = p->missed_at;
    if (p->map < p->n && (size_t)f->leg <= p->map && p->v[p->map].fix.kind != 0) {
        /* along the final to the point where the missed approach begins, climbing */
        sbx_pt at;
        double line, b = sbx_bearing(c->pub.pos, p->v[p->map].fix.pos);
        if (fpath_line(p, p->map, &at, &line) == 0)
            crs = line;
        if (sbx_dist_ft(c->pub.pos, p->v[p->map].fix.pos) > 1500.0 && fabs(sbx_angle(crs, b)) < 60.0) {
            leg = p->map;
            how = FHOW_COURSE;
        }
        if ((size_t)f->leg < p->map && c->nav == NAV_FMS && f->way.n > 0) { /* on the way there still */
            leg = (size_t)f->leg;
            how = -1;
        }
    }
    f->around = 1;
    f->cleared = 0;
    f->vnav = VNAV_VIA;
    f->tan_gp = 0.0;
    f->circle = 0;
    f->limit = 0.0;
    f->unable = 0;
    fms_normal_speed(c);
    f->rate = 0.0;
    c->hold_alt = top;
    f->level = top;
    f->top = 0.0;
    if (c->nav != NAV_FMS && c->nav != NAV_HEADING)
        pattern_leave(c);
    c->want = c->pub.hdg;
    fms_take(s, c, c->plan, (int)leg, how, crs, 1);
    c->pub.st = SBX_ST_FLYING;
    c->pub.cleared_takeoff = 0;
    if (!(f->told & FTOLD_MISSED))
        sim_report(s, c, "%s", TL(s->cfg.lang, sweatbox_fmsreport_missed));
    f->told |= FTOLD_MISSED;
    return 1;
}

/* ---- on it from the beginning ---------------------------------------------------------------------------- */

int fms_put(sbx_sim *s, ac *c, const char *fix, double alt, fms_answer *a)
{
    const fplan *p = c->plan;
    size_t i = 0, k;
    double h = -1.0, up = 1e9, low = 0.0, nm = -2.0;
    gpose at;
    if (fms_has_plan(s, c, a) != 0)
        return -1;
    if (fix != NULL && fix[0] != '\0') {
        int j;
        c->fms.leg = 0;
        j = fms_find(c, fix);
        if (j < 0)
            return fms_refuse(s, a, TL(s->cfg.lang, sweatbox_fms_not_in_plan), fix);
        i = (size_t)j;
    } else
        while (i + 1u < p->n && !fleg_ends_at_fix(&p->v[i]))
            i++;
    if (!fleg_ends_at_fix(&p->v[i]))
        return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_plan_over));
    at.p = p->v[i].fix.pos;
    for (k = i + 1u; k < p->n && h < 0.0; k++)
        if (p->v[k].fix.kind != 0 && sbx_dist_nm(at.p, p->v[k].fix.pos) > 0.3)
            h = sbx_bearing(at.p, p->v[k].fix.pos);
    at.h = h >= 0.0 ? h : air_way(c);
    if (i + 1u < p->n && !p->v[i].gap && fpath_begins(p, i + 1u, at.p, &h) == 0)
        at.h = h;
    if (alt < 0.0) {
        /* what is published there, else the lowest that the way ahead allows on a usual descent */
        for (k = i; k < p->n && p->v[k].sec != FSEC_MISSED; k++) {
            const sbx_nav_leg *d = &p->v[k].d;
            if (k > i)
                nm += (double)p->v[k].nm;
            if (d->alt == SBX_ALT_AT || d->alt == SBX_ALT_BELOW || d->alt == SBX_ALT_BETWEEN)
                up = fmin(up, d->alt1 + fmax(nm, 0.0) * 240.0);
            if (d->alt == SBX_ALT_AT || d->alt == SBX_ALT_ABOVE || d->alt == SBX_ALT_GLIDE)
                low = fmax(low, d->alt1);
            if (d->alt == SBX_ALT_BETWEEN)
                low = fmax(low, d->alt2);
        }
        if (up > 1e8)
            up = fms_field(s, c, p) + 3000.0 + fmax(nm, 0.0) * 240.0;
        alt = floor(fmax(up, low) / 1000.0) * 1000.0;
        alt = fmax(fmax(alt, low), sim_field(s) + 1500.0);
        if (c->pub.cruise_ft > 0)
            alt = fmin(alt, c->pub.cruise_ft);
        alt = fmin(alt, 41000.0);
    }
    c->fms.leg = 0;
    c->pub.on_ground = 0;
    ac_place(s, c, at.p, alt, at.h, air_ias(c));
    c->hold_alt = alt;
    c->fms.top = 0.0;
    c->pub.st = SBX_ST_FLYING;
    if (i + 1u < p->n && !p->v[i].gap) {
        fms_passed(c, i);
        fms_take(s, c, c->plan, (int)i + 1, FHOW_PLAN, 0.0, 1);
        if (c->fms.vnav == VNAV_GLIDE)
            c->fms.level = alt;
    } else {
        fly_heading(c, at.h, 0);
        c->fms.leg = (int)i + 1;
    }
    air_speed(c, speed_limits(c, fmin(fms_knots(s, c, NULL), law_most(s, c))));
    return 0;
}

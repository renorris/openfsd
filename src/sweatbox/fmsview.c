/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What others read of a flight plan: its legs, and the line that will be flown, made
 * with the same geometry that flies it, leg after leg from where the aircraft is now. */
#include <math.h>
#include <string.h>

#include "sweatbox/fms.h"

#define NO_CAP 1e9

/* ---- the line ------------------------------------------------------------------------- */

static void put_pt(sbx_fms *o, sbx_pt p)
{
    if (o->npt > 0 && sbx_dist_ft(o->pt[o->npt - 1u], p) < 60.0)
        return;
    if (o->npt < SBX_FMS_POINTS)
        o->pt[o->npt++] = p;
}

/* From s feet along the way until `to`, so many feet to the right of it. */
static void put_way(sbx_fms *o, const fway *w, double from, double to, double off)
{
    double at = 0.0;
    int i;
    for (i = 0; i < w->n && at < to; i++) {
        const fseg *g = &w->v[i];
        double a = fmax(from - at, 0.0), b = fmin(to - at, g->len), step, s;
        at += g->len;
        if (b <= a)
            continue;
        step = g->r > 0.0 ? fmax(g->r * 12.0 * RAD, 300.0) : 50.0 * NM_FT;
        for (s = a; s < b + step; s += step) {
            gpose q = fseg_at(g, fmin(s, b));
            if (off < 0.0 || off > 0.0)
                q.p = sbx_offset(q.p, sbx_norm360(q.h + 90.0), off / NM_FT);
            put_pt(o, q.p);
        }
    }
}

static gpose way_at_ft(const fway *w, const gpose *from, double ft)
{
    int i;
    for (i = 0; i < w->n; i++) {
        if (ft <= w->v[i].len || i + 1 == w->n)
            return fseg_at(&w->v[i], fmin(ft, w->v[i].len));
        ft -= w->v[i].len;
    }
    return *from;
}

/* About how fast it will be there. */
static double kt_then(const ac *c, size_t leg, double run_nm, double now, double alt)
{
    const fplan *p = c->plan;
    double k = now, lim = 0.0;
    size_t i, from = c->fms.leg > 0 ? (size_t)c->fms.leg : 0;
    if (fms_climbing(&p->v[leg])) {
        k = fmax(k, fmin(c->t->climb_kt, 250.0));
        for (i = leg; i < p->n && fms_climbing(&p->v[i]); i++)
            if (p->v[i].d.spd == SBX_SPD_MOST || p->v[i].d.spd == SBX_SPD_AT) {
                lim = p->v[i].d.kt;
                break;
            }
    } else {
        lim = c->fms.limit; /* of the last one that it flew over */
        for (i = leg; i-- > from && !fms_climbing(&p->v[i]);)
            if (p->v[i].d.spd == SBX_SPD_MOST || p->v[i].d.spd == SBX_SPD_AT) {
                lim = p->v[i].d.kt;
                break;
            }
        if (p->v[leg].sec == FSEC_APPROACH && run_nm >= 0.0)
            k = fmin(k, final_speed(c, run_nm));
    }
    if (lim > 0.0 && !c->fms.no_limits)
        k = fmin(k, fmax(lim, c->t->min_kt));
    if (c->hold_kt > 0.0)
        k = fmin(k, c->hold_kt);
    if (fleg_is_hold(&p->v[leg]))
        k = fmin(k, fms_holding_kt(c, &p->v[leg], alt));
    return k;
}

/* ...and how high at the end of that leg, about: what its turns need depends on that. A climb goes on. */
static double alt_then(const sbx_sim *s, const ac *c, size_t leg, double run_nm, double alt)
{
    const fmsstate *f = &c->fms;
    const fleg *l = &c->plan->v[leg];
    if (fms_climbing(l))
        return NO_CAP;
    if (f->vnav == VNAV_OFF && l->sec != FSEC_APPROACH)
        return f->level > 0.0 ? f->level : c->hold_alt;
    if (l->d.alt != SBX_ALT_NONE && l->d.alt != SBX_ALT_ABOVE)
        alt = fmin(alt, (double)l->d.alt1);
    return run_nm >= 0.0 ? fmin(alt, sim_field_of(s, c->slot)->apt.field_ft + 318.0 * fmax(run_nm - (double)l->nm, 0.0)) : alt; /* 3 degrees */
}

/* How its speed and altitude change while it flies ft feet towards the speed `to` and the altitude `up`, or until it is at the
 * altitude `until` (< 0: none). Feet that it took. */
static double goes(const sbx_sim *s, const ac *c, double ft, double to, double up, double until, double *kt, double *alt)
{
    const sbx_type *t = c->t;
    double gone = 0.0, low = fmin(t->climb_kt, fmax(t->rotate_kt * 1.15 + 5.0, t->final_kt * 1.05));
    double begins = sim_field_of(s, c->slot)->apt.field_ft + (t->engine == 'J' ? 1200.0 : 500.0); /* after a take-off it gets faster from there */
    while (gone < ft && !(until >= 0.0 && *alt >= until)) {
        double step = fmin(ft - gone, 1500.0), secs = step / fmax((air_true_at(c, *kt, *alt) + air_tail(c)) * KT, 60.0), next = c->pub.st <= SBX_ST_DEPARTING && *alt < begins ? low : to;
        gone += step;
        *kt += clampd(next - *kt, -t->decel * secs, t->accel * secs);
        *alt += clampd(up - *alt, -air_descend_fpm(c, *alt) / 60.0 * secs, fms_climb_fpm(c, *alt) * 0.92 / 60.0 * secs);
    }
    return gone;
}

static double turned(const fway *w)
{
    double a = 0.0;
    int i;
    for (i = 0; i < w->n; i++)
        if (w->v[i].r > 0.0)
            a += w->v[i].len / w->v[i].r / RAD;
    return a;
}

static void draw(const sbx_sim *s, const ac *c, sbx_fms *o)
{
    const fmsstate *f = &c->fms;
    const fplan *p = c->plan;
    const sbx_field *g = sim_field_of(s, c->slot);
    gpose at = fms_pose(c);
    double kt = air_ias(c), alt = c->pub.alt_ft, run = -1.0;
    size_t i = f->leg > 0 ? (size_t)f->leg : 0;
    int first = 1, how = f->how;
    if (i >= p->n)
        return;
    if (c->pub.on_ground) { /* from the end of its runway */
        rwview v;
        if (!sim_have(s) || rw_find(&g->g, p->rwy_dep[0] != '\0' ? p->rwy_dep : c->pub.runway, &v) != 0)
            return;
        at.p = sbx_from_xy(&g->g.pl, rw_at(&v, v.len, 0.0));
        at.h = v.course;
        kt = fmin(c->t->climb_kt, c->t->rotate_kt * 1.15 + 5.0);
        alt = g->apt.field_ft + FMS_DRAW_ALT;
        while (i + 1u < p->n && fleg_ends_at_fix(&p->v[i]) && !p->v[i].gap && sbx_dist_nm(at.p, p->v[i].fix.pos) < 3.0 &&
               (p->v[i].d.term == SBX_PT_IF || p->v[i].fix.kind == SBX_NV_RUNWAY))
            i++;
        how = FHOW_PLAN;
    } else if (c->nav == NAV_FMS && f->way.n > 0) {
        double done = f->s, end;
        int k;
        gpose none = at;
        fcond q = fms_cond(c, air_tas(c));
        const fleg *l = &p->v[i];
        put_pt(o, at.p);
        for (k = 0; k < f->seg; k++)
            done += f->way.v[k].len;
        end = fway_len(&f->way);
        if (f->way.end == FEND_NEVER)
            end = done + 20.0 * NM_FT;
        else if (f->way.end == FEND_ALT)
            end = done + goes(s, c, 100.0 * NM_FT, kt_then(c, i, run, kt, alt), NO_CAP, f->way.alt - 30.0, &kt, &alt);
        else if (!fleg_is_hold(l)) {
            end = fmax(done, end - fpath_lead(p, i, &f->way, &q));
            goes(s, c, end - done, fms_climbing(l) ? kt_then(c, i, run, kt, alt) : kt, alt_then(s, c, i, run, alt), -1.0, &kt, &alt);
        }
        put_way(o, &f->way, done, end, f->offset_ft);
        at = way_at_ft(&f->way, &none, end);
        if (f->way.end == FEND_NEVER || l->gap)
            return;
        if (!f->way.before) {
            i++;
            how = FHOW_PLAN;
        } else {
            fway w;
            fpath_hold(p, i, &at, &q, 0, &w);
            put_way(o, &w, 0.0, 1e9, 0.0);
            i++;
            how = FHOW_PLAN;
        }
        first = 0;
    } else if (c->nav == NAV_FMS && fly_runway_ahead(s, c) > 0.0) { /* along its runway first */
        const double left = fly_runway_ahead(s, c);
        put_pt(o, at.p);
        goes(s, c, left, kt_then(c, i, run, kt, alt), NO_CAP, -1.0, &kt, &alt);
        at.p = sbx_offset(at.p, at.h, left / NM_FT);
        put_pt(o, at.p);
        first = 0;
    } else if (f->join) { /* from where it will meet the line */
        put_pt(o, at.p);
        if (!fms_will_join(c, &at)) { /* it does not: along its heading */
            put_pt(o, sbx_offset(at.p, air_drift(c, c->want), 20.0));
            return;
        }
        put_pt(o, at.p);
        first = 0;
    }
    for (; i < p->n && o->npt < SBX_FMS_POINTS; i++) {
        const fleg *l = &p->v[i];
        fcond k;
        fway w;
        sbx_air_now air;
        double len, end, to;
        int again;
        if (l->sec == FSEC_MISSED && !f->around)
            break;
        if (p->map < p->n && i <= p->map) {
            size_t j;
            run = (double)p->to_rwy;
            for (j = i; j <= p->map; j++)
                run += (double)p->v[j].nm;
        } else
            run = -1.0;
        to = kt_then(c, i, run, kt, alt);
        kt = fms_climbing(l) && air_ias(c) < to ? kt : to; /* it gets faster on its way; slower it is in time */
        (void)wind_here(s, at.p, alt, &air);
        k = fms_cond_in(c, air_true_at(c, kt, alt), alt, air.w);
        for (again = 0; again < 2; again++) {
            fpath_leg(p, i, how, f->crs, &at, &k, &w);
            if (w.skip || w.n == 0)
                break;
            if (to > kt + 5.0 && !w.before && turned(&w) > 110.0) { /* as it is flown then: wide enough for the end of the turn */
                k = fms_cond_in(c, air_true_at(c, kt + 0.7 * fmin(to - kt, 60.0), alt), alt, air.w);
                fpath_leg(p, i, how, f->crs, &at, &k, &w);
            }
            if (first)
                put_pt(o, at.p);
            first = 0;
            len = fway_len(&w);
            if (w.end == FEND_NEVER)
                end = 20.0 * NM_FT;
            else if (w.end == FEND_ALT)
                end = goes(s, c, 100.0 * NM_FT, to, NO_CAP, w.alt - 30.0, &kt, &alt);
            else {
                end = fmax(0.0, len - (w.before ? 0.0 : fpath_lead(p, i, &w, &k)));
                goes(s, c, end, to, alt_then(s, c, i, run, alt), -1.0, &kt, &alt);
            }
            put_way(o, &w, 0.0, fmin(end, len), fms_beside(c, i) ? f->offset_ft : 0.0);
            at = way_at_ft(&w, &at, fmin(end, len));
            if (w.end == FEND_NEVER)
                return;
            how = FHOW_PLAN;
            if (!w.before)
                break;
        }
        if (l->gap)
            return;
        if (i == p->map && p->rwy.kind != 0)
            put_pt(o, p->rwy.pos);
    }
}

/* ---- the legs ---------------------------------------------------------------------------- */

/* The first leg that it passed over for the places it flies to now; no such places: the one it flies. */
static size_t left_from(const ac *c)
{
    const fmsstate *f = &c->fms;
    size_t leg = f->leg > 0 ? (size_t)f->leg : 0;
    return f->chosen > 0 && f->put_n > 0 && f->leg < f->put && (size_t)f->chosen - 1u < leg ? (size_t)f->chosen - 1u : leg;
}

/* The legs between where it was in the plan when those places were told and where it goes on now: it passes them over, or flies
 * them once more. */
static int passed_over(const ac *c, int i)
{
    const fmsstate *f = &c->fms;
    if (f->chosen <= 0 || f->put_n <= 0 || f->leg >= f->put || (i >= f->put - f->put_n && i < f->put))
        return 0;
    return i < f->leg ? i >= f->chosen - 1 : i >= f->put && i - f->put_n < f->chosen - 1;
}

static int put_last(const fmsstate *f, int i) { return f->leg < f->put && i >= f->put - (f->put_n > 0 ? f->put_n : 1) && i < f->put; }

static void put_leg(const sbx_sim *s, const ac *c, size_t i, sbx_fms_leg *o)
{
    const fleg *l = &c->plan->v[i];
    double var = fms_sec_var(s, c->plan, l->sec);
    memset(o, 0, sizeof *o);
    fleg_name(l, o->name, sizeof o->name);
    copy_str(o->via, sizeof o->via, l->via);
    o->sec = l->sec;
    o->flags = ((int)i < c->fms.leg ? SBX_FL_DONE : 0u) | ((int)i == c->fms.leg && c->nav == NAV_FMS ? SBX_FL_ACTIVE : 0u) |
               ((l->d.flags & SBX_NL_OVERFLY) ? SBX_FL_OVERFLY : 0u) | (fleg_is_hold(l) ? SBX_FL_HOLD : 0u) | (l->gap ? SBX_FL_GAP : 0u) |
               (l->told_alt || l->told_spd ? SBX_FL_TOLD : 0u) | ((l->d.flags & SBX_NL_IAF) ? SBX_FL_IAF : 0u) |
               ((l->d.flags & SBX_NL_FAF) ? SBX_FL_FAF : 0u) | ((l->d.flags & SBX_NL_MAP) ? SBX_FL_MAP : 0u) |
               (fleg_open(l) ? SBX_FL_OPEN : 0u) | ((l->put & FPUT_HERE) ? SBX_FL_HERE : 0u) | ((l->put & FPUT_PLACE) ? SBX_FL_PLACE : 0u) |
               (l->gap == FGAP_TOLD ? SBX_FL_END : 0u) | (passed_over(c, (int)i) ? SBX_FL_LEFT : 0u) |
               (put_last(&c->fms, (int)i) ? SBX_FL_LAST : 0u);
    o->turn = l->d.turn == 'L' ? 'L' : l->d.turn == 'R' || fleg_is_hold(l) ? 'R' : '\0';
    if (l->fix.kind != 0)
        o->pos = l->fix.pos;
    else { /* the last place before it that is known */
        size_t k = i;
        while (k > 0 && c->plan->v[k].fix.kind == 0)
            k--;
        o->pos = c->plan->v[k].fix.kind != 0 ? c->plan->v[k].fix.pos : c->pub.pos;
    }
    o->alt = l->d.alt;
    o->alt1 = l->d.alt1;
    o->alt2 = l->d.alt2;
    o->spd = l->d.spd;
    o->kt = l->d.kt;
    o->crs = l->crs_true >= 0.0f && l->d.term != SBX_PT_TF ? sbx_norm360((double)l->crs_true - (var != 0.0 ? var : -sim_field_of(s, c->slot)->apt.magvar)) : -1.0;
    if (l->d.term == SBX_PT_TF && i > 0 && fleg_ends_at_fix(&c->plan->v[i - 1u]) && l->fix.kind != 0)
        o->crs = sbx_norm360(sbx_bearing(c->plan->v[i - 1u].fix.pos, l->fix.pos) - var);
    o->nm = (double)l->nm;
}

int sbx_sim_fms(const sbx_sim *s, uint32_t id, sbx_fms *out)
{
    const sbx_ac *q = sbx_sim_get(s, id);
    const ac *c = NULL;
    const fplan *p;
    size_t i;
    memset(out, 0, sizeof *out);
    for (i = 0; q != NULL && i < s->st.n; i++)
        if (&s->st.a[i].pub == q)
            c = &s->st.a[i];
    if (c == NULL || c->plan == NULL)
        return 0;
    p = c->plan;
    out->no = p->no;
    copy_str(out->dep, sizeof out->dep, p->dep);
    copy_str(out->arr, sizeof out->arr, p->arr);
    copy_str(out->rwy_dep, sizeof out->rwy_dep, p->rwy_dep);
    copy_str(out->rwy_arr, sizeof out->rwy_arr, p->rwy_arr);
    copy_str(out->sid, sizeof out->sid, p->sid);
    copy_str(out->sid_trans, sizeof out->sid_trans, p->sid_trans);
    copy_str(out->star, sizeof out->star, p->star);
    copy_str(out->star_trans, sizeof out->star_trans, p->star_trans);
    copy_str(out->app, sizeof out->app, p->app);
    copy_str(out->app_trans, sizeof out->app_trans, p->app_trans);
    for (i = fms_first_shown(c); i < p->n && out->nleg < SBX_FMS_LEGS; i++)
        put_leg(s, c, i, &out->leg[out->nleg++]);
    draw(s, c, out);
    return 1;
}

size_t fms_first_shown(const ac *c)
{
    size_t leg = left_from(c), last = c->fms.leg > 0 ? (size_t)c->fms.leg : 0;
    if (last > leg + 30u) /* there is no room for all of them */
        leg = last;
    if (c->fms.around && c->plan != NULL && c->plan->app_at < leg && last <= c->plan->app_at + 30u) /* the approach is flown once more */
        return c->plan->app_at;
    return leg > 3u ? leg - 3u : 0;
}

void fms_publish(ac *c)
{
    sbx_ac *a = &c->pub;
    const fplan *p = c->plan;
    if (p == NULL) {
        if (a->fms == 0)
            return;
        a->fms = 0;
        a->fms_leg = -1;
        a->lnav = a->vnav = a->app_cleared = a->missed = 0;
        a->next[0] = a->approach[0] = '\0';
        a->next_nm = a->next_s = -1.0;
        return;
    }
    a->fms = p->no;
    a->lnav = fms_lnav(c);
    a->vnav = a->lnav == LNAV_OFF ? VNAV_OFF : c->fms.vnav;
    a->fms_leg = (a->lnav == LNAV_ON || a->lnav == LNAV_HOLD) && (size_t)c->fms.leg < p->n ? c->fms.leg - (int)fms_first_shown(c) : -1;
    copy_str(a->approach, sizeof a->approach, p->app);
    a->app_cleared = c->fms.cleared;
    a->missed = c->fms.around;
    a->next[0] = '\0';
    a->next_nm = a->next_s = -1.0;
    if (a->fms_leg >= 0) {
        const fleg *l = &p->v[c->fms.leg];
        fleg_name(l, a->next, sizeof a->next);
        if (!fleg_open(l) && a->lnav != LNAV_HOLD) {
            a->next_nm = fms_ahead(c, (size_t)c->fms.leg) / NM_FT;
            a->next_s = a->next_nm * NM_FT / fmax(ac_fps(c), 1.0);
        }
    }
}

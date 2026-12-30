/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A flight plan back from what others read of it (fmsview.c): so that somebody with a simulation of their own can try a
 * command with the plan that an aircraft of another one has now, whatever was done to it before. The names, places,
 * limits and marks of the legs are the ones that were read. How a leg of a procedure leads to its fix (an arc, a course,
 * a radial) comes from the navigation data here, if that has the procedure; else, and for all other legs, it is the
 * straight way. */
#include <math.h>
#include <string.h>

#include "sweatbox/fms.h"

#define NEAR_FT 600.0      /* places on the wire are rounded, and another cycle may have moved one a little */

static int near_ft(sbx_pt a, sbx_pt b) { return sbx_dist_ft(a, b) < NEAR_FT; }

/* What is ahead of it in the plan that is being made: where the leg begins, if that is a place. */
static const fleg *before(const fdraft *d)
{
    const fleg *l = d->n > 0 ? &d->v[d->n - 1u] : NULL;
    return l != NULL && !l->gap && fleg_ends_at_fix(l) ? l : NULL;
}

/* How well leg k of a published route is the leg that was read: 0 not at all. *on: it follows the leg that is before it here too,
 * as far as that is known: the plan that was read may begin in the middle. */
static int fits(const sbx_sim *s, const sbx_nav_route *r, size_t k, const sbx_fms_leg *o, const fdraft *d, fleg *l, int *on)
{
    char name[12];
    int hold = (o->flags & SBX_FL_HOLD) != 0, score = 1;
    const fleg *was = before(d);
    *on = 1;
    *l = fleg_of(s->nav, &r->leg[k], o->sec, r->id, fms_sec_var(s, &d->h, o->sec));
    fleg_name(l, name, sizeof name);
    if (fleg_is_hold(l) != hold || fleg_open(l) != (strcmp(o->name, "(VECT)") == 0))
        return 0;
    if (fleg_ends_at_fix(l) ? !near_ft(l->fix.pos, o->pos) : strcmp(name, o->name) != 0)
        return 0;
    score += strcmp(name, o->name) == 0;
    score += l->d.alt == o->alt && l->d.alt1 == o->alt1;
    score += o->crs >= 0.0 && l->d.course >= 0.0f && fabs(sbx_angle(o->crs, (double)l->d.course)) < 3.0;
    if (k > 0 && was != NULL) {
        const sbx_nav_pt *q = r->leg[k - 1u].fix != SBX_NAV_NONE ? sbx_nav_point(s->nav, r->leg[k - 1u].fix) : NULL;
        *on = q == NULL || near_ft(q->pos, was->fix.pos);
        score += *on ? 4 : 0;
    } else if (k > 0 && d->n > 0) /* behind a gap, or behind one that ends at an altitude */
        *on = !d->v[d->n - 1u].gap && d->v[d->n - 1u].d.term == r->leg[k - 1u].term;
    else
        score += k == 0 && d->n > 0 ? 4 : 0;
    return score;
}

static int published(const sbx_sim *s, const char *apt, const sbx_fms_leg *o, const fdraft *d, fleg *out, int *on)
{
    int kind = o->sec == FSEC_SID ? SBX_NP_SID : o->sec == FSEC_STAR ? SBX_NP_STAR : o->sec == FSEC_ENROUTE ? 0 : SBX_NP_APPROACH, best = 0;
    const sbx_nav_route *r;
    size_t i, k, m = s->nav != NULL && kind != 0 && o->via[0] != '\0' && apt[0] != '\0' ? sbx_nav_routes(s->nav, apt, &r) : 0;
    for (i = 0; i < m; i++) {
        int missed = 0;
        if (r[i].kind != kind || strcmp(r[i].id, o->via) != 0)
            continue;
        for (k = 0; k < r[i].nleg; k++) {
            fleg l;
            int score, follows;
            missed |= (r[i].leg[k].flags & SBX_NL_MISSED) != 0;
            if (kind == SBX_NP_APPROACH && missed != (o->sec == FSEC_MISSED))
                continue;
            score = fits(s, &r[i], k, o, d, &l, &follows);
            if (score > best) {
                best = score;
                *out = l;
                *on = follows;
            }
        }
    }
    return best > 0;
}

/* The place it ends at: the point of that name there, or just the place. */
static sbx_nav_pt place_of(const sbx_nav *n, const char *apt, const sbx_fms_leg *o)
{
    sbx_nav_pt q;
    uint32_t i = n != NULL ? sbx_nav_find(n, o->name, o->pos, apt, (1u << SBX_NV_KINDS) - 2u) : SBX_NAV_NONE;
    const sbx_nav_pt *p = i != SBX_NAV_NONE ? sbx_nav_point(n, i) : NULL;
    if (p != NULL && near_ft(p->pos, o->pos))
        return *p;
    memset(&q, 0, sizeof q);
    q.kind = SBX_NV_FIX;
    q.pos = o->pos;
    copy_str(q.name, sizeof q.name, o->name);
    if (strlen(o->name) < sizeof q.id)
        copy_str(q.id, sizeof q.id, o->name);
    return q;
}

static double true_of(const sbx_sim *s, const fdraft *d, const sbx_fms_leg *o) { return sbx_norm360(o->crs + fms_sec_var(s, &d->h, o->sec)); }

/* The course that was read is only the way there from the fix before, behind a gap too: no course that somebody gave. */
static int runs(const sbx_sim *s, const fdraft *d, const sbx_fms_leg *o, sbx_pt to)
{
    const fleg *l = d->n > 0 ? &d->v[d->n - 1u] : NULL;
    return l != NULL && fleg_ends_at_fix(l) && !near_ft(l->fix.pos, to) && fabs(sbx_angle(sbx_bearing(l->fix.pos, to), true_of(s, d, o))) < 1.0;
}

/* A leg that no procedure has: 0, or -1: it is nothing that can be flown. */
static int made(const sbx_sim *s, const char *apt, const sbx_fms_leg *o, const fdraft *d, fleg *l)
{
    const fleg *was = before(d);
    double crs = o->crs >= 0.0 ? true_of(s, d, o) : -1.0;
    sbx_nav_pt q;
    if (o->name[0] == '(') {
        int open = strcmp(o->name, "(VECT)") == 0;
        if (crs < 0.0 || (!open && (o->alt1 <= 0 || o->name[1] < '0' || o->name[1] > '9')))
            return -1;
        memset(&q, 0, sizeof q);
        if (open && (was == NULL || !near_ft(was->fix.pos, o->pos))) { /* a course out from a place */
            q.kind = SBX_NV_FIX;
            q.pos = o->pos;
        }
        *l = fleg_to(&q, !open ? SBX_PT_CA : q.kind != 0 ? SBX_PT_FM : SBX_PT_VM, o->sec, o->via);
        l->d.course = (float)o->crs;
        l->crs_true = (float)crs;
        return 0;
    }
    q = place_of(s->nav, apt, o);
    if (o->flags & SBX_FL_HOLD) {
        *l = fms_hold_at(s, &q, NULL, crs >= 0.0 ? crs : was != NULL ? sbx_bearing(was->fix.pos, q.pos) : 0.0);
        if (crs >= 0.0 && fabs(sbx_angle((double)l->crs_true, crs)) > 1.5) {
            l->crs_true = (float)crs;
            l->d.course = (float)o->crs;
        }
        l->sec = o->sec;
        copy_str(l->via, sizeof l->via, o->via);
        return 0;
    }
    *l = fleg_to(&q, SBX_PT_DF, o->sec, o->via);
    if (crs < 0.0)
        return 0;
    if (runs(s, d, o, q.pos))
        l->d.term = SBX_PT_TF;
    else {
        l->d.term = SBX_PT_CF;
        l->d.course = (float)o->crs;
        l->crs_true = (float)crs;
    }
    return 0;
}

static void limits(const sbx_fms_leg *o, fleg *l)
{
    int same = l->d.alt == o->alt && l->d.alt1 == o->alt1 && l->d.alt2 == o->alt2, told = (o->flags & SBX_FL_TOLD) != 0;
    l->told_alt = told && !same;
    l->told_spd = told && (same || l->d.spd != o->spd || l->d.kt != o->kt);
    l->d.alt = o->alt;
    l->d.alt1 = o->alt1;
    l->d.alt2 = o->alt2;
    l->d.spd = o->spd;
    l->d.kt = o->kt;
}

static void marks(const sbx_fms_leg *o, fleg *l)
{
    static const struct { unsigned read, flag; } M[] = {
        {SBX_FL_OVERFLY, SBX_NL_OVERFLY}, {SBX_FL_IAF, SBX_NL_IAF}, {SBX_FL_FAF, SBX_NL_FAF}, {SBX_FL_MAP, SBX_NL_MAP}};
    size_t i;
    for (i = 0; i < sizeof M / sizeof M[0]; i++)
        l->d.flags = (uint16_t)((o->flags & M[i].read) ? l->d.flags | M[i].flag : l->d.flags & ~M[i].flag);
    l->gap = !(o->flags & SBX_FL_GAP) ? FGAP_NONE : (o->flags & SBX_FL_END) ? FGAP_TOLD : FGAP_UNKNOWN;
    l->put = (unsigned char)((o->flags & SBX_FL_HERE ? FPUT_HERE : 0) | (o->flags & SBX_FL_PLACE ? FPUT_PLACE : 0));
}

static void names(const sbx_sim *s, const sbx_fms *f, fplan *h)
{
    const sbx_nav *n = s->nav;
    const sbx_nav_route *r;
    size_t i, m;
    uint32_t k;
    copy_str(h->dep, sizeof h->dep, f->dep);
    copy_str(h->arr, sizeof h->arr, f->arr);
    copy_str(h->rwy_dep, sizeof h->rwy_dep, f->rwy_dep);
    copy_str(h->rwy_arr, sizeof h->rwy_arr, f->rwy_arr);
    copy_str(h->sid, sizeof h->sid, f->sid);
    copy_str(h->sid_trans, sizeof h->sid_trans, f->sid_trans);
    copy_str(h->star, sizeof h->star, f->star);
    copy_str(h->star_trans, sizeof h->star_trans, f->star_trans);
    copy_str(h->app, sizeof h->app, f->app);
    copy_str(h->app_trans, sizeof h->app_trans, f->app_trans);
    if (n == NULL || h->arr[0] == '\0')
        return;
    if ((k = sbx_nav_find(n, h->arr, s->f->g.pl.o, NULL, 1u << SBX_NV_AIRPORT)) != SBX_NAV_NONE)
        h->there = *sbx_nav_point(n, k);
    if (h->app[0] == '\0')
        return;
    if (h->rwy_arr[0] != '\0' && (k = sbx_nav_find(n, h->rwy_arr, h->there.kind != 0 ? h->there.pos : s->f->g.pl.o, h->arr, 1u << SBX_NV_RUNWAY)) != SBX_NAV_NONE)
        h->rwy = *sbx_nav_point(n, k);
    m = sbx_nav_routes(n, h->arr, &r);
    for (i = 0; i < m && h->app_type == '\0'; i++)
        if (r[i].kind == SBX_NP_APPROACH && r[i].part == SBX_NR_FINAL && strcmp(r[i].id, h->app) == 0)
            h->app_type = r[i].type;
}

/* Is it on the line of that leg, or in the turn onto it, and not on a way of its own to the fix? */
static int along(const ac *c, const fplan *p, size_t i)
{
    const fleg *l = &p->v[i];
    fseg g;
    double w, crs, r = fms_cond(c, air_tas(c)).r;
    if (!fleg_ends_at_fix(l) || fleg_is_hold(l) || l->d.term == SBX_PT_RF || l->d.term == SBX_PT_AF)
        return 1;
    memset(&g, 0, sizeof g);
    if (!l->on_line || fpath_line(p, i, &g.p, &g.h) != 0)
        return 0;
    fseg_where(&g, c->pub.pos, 0.0, &w, &crs);
    if (fabs(w) < 0.1 * NM_FT)
        return 1;
    return fabs(w) < 2.5 * r && fabs(sbx_angle(c->pub.track, sbx_bearing(c->pub.pos, l->fix.pos))) > 4.0;
}

static ac *ac_of(sbx_sim *s, uint32_t id)
{
    size_t i;
    for (i = 0; i < s->st.n; i++)
        if (s->st.a[i].pub.id == id)
            return &s->st.a[i];
    return NULL;
}

void sbx_sim_look(sbx_sim *s, uint32_t id)
{
    ac *c = ac_of(s, id);
    if (c == NULL)
        return;
    fms_abeam(c);
    fms_publish(c);
}

static int take_fms(sbx_sim *s, ac *c, const sbx_fms *f, const sbx_fms_now *now)
{
    fdraft d;
    fplan *p;
    fmsstate *m;
    size_t i, leg = SBX_FMS_LEGS, nput = 0, put = 0, left = 0;
    int on = now->lnav == LNAV_ON || now->lnav == LNAV_HOLD, bent = 0, any_left = 0, how;
    double crs = 0.0;
    sbx_pt at;
    fms_forget(s, c);
    if (f == NULL)
        return 0;
    s->looks = NAV_WORK_MAX; /* as for a command */
    fdraft_init(&d, NULL);
    d.h.var = (float)fms_var(s);
    names(s, f, &d.h);
    for (i = 0; i < f->nleg; i++) {
        const sbx_fms_leg *o = &f->leg[i];
        const char *apt = o->sec == FSEC_SID ? d.h.dep : d.h.arr;
        fleg l, *z;
        int over, follows = 1, own = published(s, apt, o, &d, &l, &follows);
        if (!own && made(s, apt, o, &d, &l) != 0) {
            if (d.n > 0 && (o->flags & SBX_FL_GAP))
                d.v[d.n - 1u].gap = FGAP_UNKNOWN;
            continue;
        }
        over = (l.d.flags & SBX_NL_OVERFLY) != 0;
        if (own && d.n > 0 && (l.d.term == SBX_PT_IF || !follows)) { /* something else is in front of it than published */
            if (!fleg_is_hold(&l) && fleg_ends_at_fix(&l))
                l.d.term = SBX_PT_TF;
            if (!fleg_is_hold(&l))
                l.d.turn = 0;
        }
        if ((o->flags & SBX_FL_HOLD) && o->turn != '\0')
            l.d.turn = (unsigned char)o->turn;
        if (own && o->crs >= 0.0 && l.d.course < 0.0f && !runs(s, &d, o, l.fix.pos) &&
            (l.d.term == SBX_PT_IF || l.d.term == SBX_PT_DF || l.d.term == SBX_PT_TF)) { /* onto a course to it, as for vectors */
            l.d.term = SBX_PT_CF;
            l.d.course = (float)o->crs;
            l.crs_true = (float)true_of(s, &d, o);
        }
        if (own && o->crs < 0.0 && l.d.term == SBX_PT_TF && before(&d) != NULL && !near_ft(before(&d)->fix.pos, l.fix.pos)) /* a way of its own there */
            l.d.term = SBX_PT_DF;
        limits(o, &l);
        marks(o, &l);
        if ((l.put & FPUT_HERE) && fleg_is_hold(&l) && bent)
            l.put |= FPUT_OVER;
        bent = (o->flags & SBX_FL_OVERFLY) != 0 && !over; /* over it only for the hold that follows */
        if ((z = fdraft_add(&d, d.n)) == NULL)
            break;
        *z = l;
        if (o->flags & SBX_FL_LEFT) {
            if (!(o->flags & SBX_FL_DONE)) /* it had been passed, and is ahead once more */
                left = d.n - nput;
            else if (!any_left)
                left = d.n - 1u;
            any_left = 1;
        }
        if (o->flags & SBX_FL_LAST) {
            put = d.n;
            nput += (o->flags & (SBX_FL_HERE | SBX_FL_PLACE)) != 0; /* else: only where the next `then` goes on */
        }
        if (o->flags & SBX_FL_DONE)
            continue;
        leg = leg == SBX_FMS_LEGS ? d.n - 1u : leg;
    }
    if ((p = fdraft_plan(s, &d)) == NULL)
        return -1;
    leg = leg < p->n ? leg : p->n;
    m = &c->fms;
    m->around = now->missed != 0;
    if (now->want_alt >= 0.0)
        c->hold_alt = now->want_alt;
    how = leg < p->n && (on ? !along(c, p, leg) : leg == 0) ? FHOW_DIRECT : FHOW_PLAN;
    if (now->lnav == LNAV_JOIN && leg < p->n && (fpath_line(p, leg, &at, &crs) == 0 || p->v[leg].crs_true >= 0.0f)) {
        how = p->v[leg].d.term == SBX_PT_FM ? FHOW_PLAN : FHOW_COURSE;
        crs = p->v[leg].crs_true >= 0.0f ? (double)p->v[leg].crs_true : crs;
    }
    fms_take(s, c, p, (int)leg, how, crs, on);
    m->vnav = now->vnav;
    m->level = c->hold_alt;
    m->cleared = now->app_cleared;
    m->hold_n = now->lnav == LNAV_HOLD;
    if (nput > 0) {
        m->put = (int)put;
        m->put_n = (int)nput;
        m->chosen = (int)(any_left ? left : put - nput) + 1;
    } else if (put > leg)
        m->put = (int)put;
    if (!on && !c->pub.on_ground) {
        fly_free(c);
        if (now->want_hdg >= 0.0)
            c->want = sbx_norm360(now->want_hdg - s->f->apt.magvar);
        m->join = now->lnav == LNAV_JOIN;
    }
    fms_goal(s, c);
    if (c->nav == NAV_FMS && now->lnav == LNAV_ON) { /* the way to its next fix: some commands go by it */
        want w;
        memset(&w, 0, sizeof w);
        fms_step(s, c, &w);
    }
    fms_publish(c);
    return 0;
}

int sbx_sim_take_fms(sbx_sim *s, uint32_t id, const sbx_fms *f, const sbx_fms_now *now)
{
    ac *c = ac_of(s, id);
    int rc;
    if (c == NULL)
        return -1;
    sim_about(s, c);
    rc = take_fms(s, c, f, now);
    sim_rest(s);
    return rc;
}

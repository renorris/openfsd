/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A flight plan as legs: making one, what follows from its legs, and the changes
 * that need no procedure: direct to a fix, joining a course, arcs, holds, limits. */
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/fms.h"
#include "text/sweatbox.h"

/* ---- counted ------------------------------------------------------------------- */

fplan *fplan_keep(fplan *p)
{
    if (p != NULL)
        p->by.refs++;
    return p;
}

void fplan_drop(fplan *p)
{
    if (p == NULL || --p->by.refs > 0)
        return;
    free(p->v);
    free(p);
}

size_t fplan_bytes(const fplan *p)
{
    return sizeof *p + p->n * sizeof *p->v;
}

/* ---- how much is looked at --------------------------------------------------------- */

int nav_spend(sbx_sim *s, size_t n)
{
    if (s->looks >= 0)
        s->looks -= n < (size_t)NAV_WORK_MAX ? (long)n : NAV_WORK_MAX + 1;
    return s->looks < 0;
}

uint32_t fnav_find(sbx_sim *s, const char *name, sbx_pt near, const char *apt, unsigned kinds)
{
    return nav_spend(s, 30u + 5u * sbx_nav_named(s->nav, name)) ? SBX_NAV_NONE : sbx_nav_find(s->nav, name, near, apt, kinds);
}

int fnav_place(sbx_sim *s, const char *name, sbx_pt near, const char *apt, sbx_nav_pt *out, uint32_t *i)
{
    char fix[8];
    size_t n = strlen(name), k = strcspn(name, "/"); /* "DUB/090/20", "DUB090020": those points too */
    k = k == n && n > 6u ? n - 6u : k;
    copy_str(fix, k + 1u < sizeof fix ? k + 1u : sizeof fix, name);
    return nav_spend(s, 100u + 7u * (sbx_nav_named(s->nav, name) + (k < n ? sbx_nav_named(s->nav, fix) : 0u))) ? -1 : sbx_nav_place(s->nav, name, near, apt, out, i);
}

/* ---- in the making ----------------------------------------------------------------- */

void fdraft_init(fdraft *d, const fplan *like)
{
    memset(d, 0, sizeof *d);
    if (like == NULL)
        return;
    d->h = *like;
    d->h.by.refs = d->h.by.past = 0;
    d->h.v = NULL;
    d->h.n = 0;
    if (like->n > 0) {
        d->v = malloc((like->n + 16u) * sizeof *d->v);
        if (d->v == NULL) {
            d->err = 1;
            return;
        }
        memcpy(d->v, like->v, like->n * sizeof *d->v);
        d->n = like->n;
        d->cap = like->n + 16u;
    }
}

void fdraft_free(fdraft *d)
{
    free(d->v);
    d->v = NULL;
    d->n = d->cap = 0;
}

fleg *fdraft_add(fdraft *d, size_t at)
{
    if (d->err)
        return NULL;
    if (d->n >= FMS_LEGS_MAX) {
        d->err = 2;
        return NULL;
    }
    if (d->n == d->cap) {
        size_t cap = d->cap < 16u ? 32u : d->cap * 2u;
        fleg *v = realloc(d->v, cap * sizeof *v);
        if (v == NULL) {
            d->err = 1;
            return NULL;
        }
        d->v = v;
        d->cap = cap;
    }
    if (at > d->n)
        at = d->n;
    memmove(&d->v[at + 1u], &d->v[at], (d->n - at) * sizeof *d->v);
    d->n++;
    memset(&d->v[at], 0, sizeof *d->v);
    d->v[at].crs_true = -1.0f;
    d->v[at].d.course = d->v[at].d.theta = d->v[at].d.rho = d->v[at].d.dist = -1.0f;
    d->v[at].d.fix = d->v[at].d.rec = d->v[at].d.center = SBX_NAV_NONE;
    return &d->v[at];
}

void fdraft_cut(fdraft *d, size_t from, size_t to)
{
    if (to > d->n)
        to = d->n;
    if (from >= to)
        return;
    memmove(&d->v[from], &d->v[to], (d->n - to) * sizeof *d->v);
    d->n -= to - from;
}

fplan *fdraft_plan(sbx_sim *s, fdraft *d)
{
    fplan *p;
    if (nav_spend(s, 10u + 60u * d->n) && !d->err)
        d->err = 3;
    if (d->err || d->n == 0) {
        fdraft_free(d);
        return NULL;
    }
    p = malloc(sizeof *p);
    if (p == NULL) {
        d->err = 1;
        fdraft_free(d);
        return NULL;
    }
    *p = d->h;
    p->by.refs = 1;
    p->by.past = 0;
    p->no = ++s->plans;
    p->v = d->v;
    p->n = d->n;
    d->v = NULL;
    d->n = d->cap = 0;
    fplan_finish(p);
    return p;
}

/* ---- legs ---------------------------------------------------------------------------- */

int fms_same_place(const sbx_nav_pt *a, const sbx_nav_pt *b)
{
    return a->kind != 0 && b->kind != 0 && fabs(a->pos.lat - b->pos.lat) < 0.001 && sbx_dist_ft(a->pos, b->pos) < 300.0;
}

int fms_climbing(const fleg *l) { return l->sec == FSEC_SID || l->sec == FSEC_MISSED; }

fleg fleg_of(const sbx_nav *n, const sbx_nav_leg *d, int sec, const char *via, double var)
{
    static const fleg none;
    const sbx_nav_pt *q;
    fleg l = none;
    l.d = *d;
    if (n != NULL && d->fix != SBX_NAV_NONE && (q = sbx_nav_point(n, d->fix)) != NULL)
        l.fix = *q;
    if (n != NULL && d->rec != SBX_NAV_NONE && (q = sbx_nav_point(n, d->rec)) != NULL)
        l.rec = *q;
    if (n != NULL && d->center != SBX_NAV_NONE && (q = sbx_nav_point(n, d->center)) != NULL)
        l.center = *q;
    l.d.fix = l.d.rec = l.d.center = SBX_NAV_NONE;
    l.sec = (unsigned char)sec;
    copy_str(l.via, sizeof l.via, via);
    l.crs_true = -1.0f;
    if (d->course >= 0.0f) {
        /* A localizer's variation is the one that makes its course the true one; a radial's is its VOR's. */
        double v = (d->flags & SBX_NL_TRUE) ? 0.0 : l.rec.kind == SBX_NV_LOC || (l.rec.kind == SBX_NV_VOR && d->theta >= 0.0f) ? (double)l.rec.var : var;
        l.crs_true = (float)sbx_norm360((double)d->course + v);
    }
    return l;
}

fleg fleg_to(const sbx_nav_pt *fix, int term, int sec, const char *via)
{
    sbx_nav_leg d;
    fleg l;
    memset(&d, 0, sizeof d);
    d.term = (unsigned char)term;
    d.fix = d.rec = d.center = SBX_NAV_NONE;
    d.course = d.theta = d.rho = d.dist = -1.0f;
    l = fleg_of(NULL, &d, sec, via, 0.0);
    l.fix = *fix;
    return l;
}

void fleg_name(const fleg *l, char *out, size_t cap)
{
    switch (l->d.term) {
    case SBX_PT_CA: case SBX_PT_VA: case SBX_PT_FA:
        text_snprintf(out, cap, "(%d)", (int)l->d.alt1);
        return;
    case SBX_PT_CD: case SBX_PT_VD: case SBX_PT_FD:
        text_snprintf(out, cap, "(D%.1f)", (double)l->d.dist);
        return;
    case SBX_PT_CR: case SBX_PT_VR:
        text_snprintf(out, cap, "(R%03.0f)", (double)l->d.theta);
        return;
    case SBX_PT_CI: case SBX_PT_VI: copy_str(out, cap, "(INTC)"); return;
    case SBX_PT_FM: case SBX_PT_VM: copy_str(out, cap, "(VECT)"); return;
    case SBX_PT_PI: copy_str(out, cap, "(PT)"); return;
    default: break;
    }
    copy_str(out, cap, l->fix.id[0] != '\0' ? l->fix.id : l->fix.name);
}

/* Where leg i begins, if the one before it ends at a place. */
static const sbx_nav_pt *begins_at(const fplan *p, size_t i)
{
    return i > 0 && !p->v[i - 1u].gap && fleg_ends_at_fix(&p->v[i - 1u]) ? &p->v[i - 1u].fix : NULL;
}

static double beside(sbx_pt at, double crs, sbx_pt q)
{
    fseg g;
    double w, c;
    memset(&g, 0, sizeof g);
    g.p = at;
    g.h = crs;
    fseg_where(&g, q, 0.0, &w, &c);
    return w;
}

void fplan_finish(fplan *p)
{
    size_t i;
    double was = -1.0; /* the course it comes with */
    p->app_at = p->missed_at = p->faf = p->map = p->n;
    p->to_rwy = 0.0f;
    for (i = 0; i < p->n; i++) {
        fleg *l = &p->v[i];
        const sbx_nav_pt *from = begins_at(p, i);
        double begins = -1.0, ends = -1.0, nm = 0.0;
        sbx_pt at;
        double crs = -1.0, d = from != NULL && l->fix.kind != 0 ? sbx_dist_nm(from->pos, l->fix.pos) : 0.0;
        if (l->sec == FSEC_APPROACH && p->app_at == p->n)
            p->app_at = i;
        if (l->sec == FSEC_MISSED && p->missed_at == p->n)
            p->missed_at = i;
        l->on_line = 0;
        /* A course of whole degrees does not quite lead from one fix to the next: the line between them does. */
        if (from != NULL && l->d.term == SBX_PT_CF && l->crs_true >= 0.0f && d > 0.3) {
            double b = sbx_norm360(sbx_bearing(l->fix.pos, from->pos) + 180.0);
            if (fabs(sbx_angle(b, (double)l->crs_true)) < 2.5)
                l->crs_true = (float)b;
        }
        if (fpath_line(p, i, &at, &crs) == 0) {
            ends = crs;
            begins = from != NULL && l->d.term == SBX_PT_TF ? sbx_bearing(from->pos, l->fix.pos) : crs;
            l->on_line = from != NULL && fabs(beside(at, crs, from->pos)) < 0.3 * NM_FT;
        } else if ((l->d.term == SBX_PT_RF && l->center.kind != 0) || (l->d.term == SBX_PT_AF && l->rec.kind != 0)) {
            sbx_pt c = l->d.term == SBX_PT_RF ? l->center.pos : l->rec.pos;
            double R = sbx_dist_nm(c, l->fix.pos), b1 = sbx_bearing(c, l->fix.pos), side = l->d.turn == 'L' ? -1.0 : 1.0, b0;
            ends = sbx_norm360(b1 + 90.0 * side);
            if (from != NULL) {
                b0 = sbx_bearing(c, from->pos);
                begins = sbx_norm360(b0 + 90.0 * side);
                d = sbx_norm360(side * (b1 - b0)) * RAD * R;
                l->on_line = fabs(sbx_dist_nm(c, from->pos) - R) < 0.3;
            }
        }
        switch (l->d.term) {
        case SBX_PT_TF: case SBX_PT_CF: case SBX_PT_DF: case SBX_PT_RF: case SBX_PT_AF: case SBX_PT_IF:
            nm = from != NULL ? d : l->d.term == SBX_PT_CF && l->d.dist > 0.0f && !(l->d.flags & SBX_NL_MINUTES) ? (double)l->d.dist : i > 0 && !p->v[i - 1u].gap ? 5.0 : 0.0;
            break;
        case SBX_PT_FC: nm = l->d.dist > 0.0f ? (double)l->d.dist : 1.0; break;
        case SBX_PT_PI: nm = l->d.dist > 0.0f ? 1.5 * clampd((double)l->d.dist, 3.0, 40.0) : 15.0; break;
        case SBX_PT_HF: nm = 8.0; break;
        case SBX_PT_HA: case SBX_PT_HM: case SBX_PT_FM: case SBX_PT_VM: nm = 0.0; break;
        default: nm = 3.0; break;
        }
        l->nm = (float)nm;
        l->begins = (float)begins;
        l->ends = (float)ends;
        l->bend = was >= 0.0 && begins >= 0.0 ? (float)sbx_angle(was, begins) : 0.0f;
        was = ends;
        if (l->gap)
            was = -1.0;
    }
    for (i = 1; i < p->n; i++) { /* two turns by flying past need room for both */
        fleg *l = &p->v[i];
        double a = l->on_line && !(p->v[i - 1u].d.flags & SBX_NL_OVERFLY) ? fabs((double)l->bend) : 0.0, b = 0.0;
        if (i + 1u < p->n && p->v[i + 1u].on_line && !l->gap && !(l->d.flags & SBX_NL_OVERFLY))
            b = fabs((double)p->v[i + 1u].bend);
        l->fit = 0.0f;
        if ((l->d.term == SBX_PT_TF || l->d.term == SBX_PT_CF) && a + b > 40.0 && a <= 120.0 && b <= 120.0 && l->nm > 0.2f)
            l->fit = (float)((double)l->nm / (tan(a * 0.5 * RAD) + tan(b * 0.5 * RAD)));
    }
    if (p->app_at < p->n) {
        size_t end = p->missed_at > p->app_at ? p->missed_at : p->n;
        for (i = p->app_at; i < end; i++) {
            if (p->v[i].d.flags & SBX_NL_FAF)
                p->faf = i;
            if (p->v[i].d.flags & SBX_NL_MAP)
                p->map = i;
        }
        if (p->map == p->n) /* the last one that ends at a place */
            for (i = end; i-- > p->app_at;)
                if (fleg_ends_at_fix(&p->v[i]) && !fleg_is_hold(&p->v[i])) {
                    p->map = i;
                    break;
                }
        if (p->map < p->n) {
            if (p->faf == p->n || p->faf >= p->map)
                p->faf = p->map > p->app_at ? p->map - 1u : p->map;
            if (p->rwy.kind != 0 && p->v[p->map].fix.kind != 0)
                p->to_rwy = (float)sbx_dist_nm(p->v[p->map].fix.pos, p->rwy.pos);
        } else
            p->faf = p->n;
    }
}

/* ---- the plan of an aircraft ------------------------------------------------------------ */

void fms_no_way(fmsstate *f)
{
    memset(&f->way, 0, sizeof f->way);
    f->seg = 0;
    f->s = 0.0;
}

void fms_take(sbx_sim *s, ac *c, fplan *p, int leg, int how, double crs, int on)
{
    fmsstate *f = &c->fms;
    int joining = f->join;
    if (p != c->plan) {
        if (f->spd_leg > 0) { /* "until BANOR": that leg has another number now, or is gone */
            const fleg *until = c->plan != NULL && (size_t)f->spd_leg <= c->plan->n ? &c->plan->v[f->spd_leg - 1] : NULL;
            size_t i = leg > 0 ? (size_t)leg : 0;
            f->spd_leg = 0;
            for (; until != NULL && fleg_ends_at_fix(until) && i < p->n && f->spd_leg == 0; i++)
                if (fleg_ends_at_fix(&p->v[i]) && fms_same_place(&p->v[i].fix, &until->fix))
                    f->spd_leg = (int)i + 1;
        }
        fplan_drop(c->plan);
        c->plan = p;
    }
    f->leg = leg;
    if (how >= 0) { /* else it goes on along the path it has */
        f->how = how;
        f->crs = crs;
        fms_no_way(f);
        f->over_ft = 0.0;
        f->off_s = 0.0;
        f->hold_n = f->hold_out = 0;
        f->offset_ft = f->off_now = 0.0;
        f->join = 0;
        f->wait_s = 0.0;
        f->told &= ~(FTOLD_WAITS | FTOLD_JOIN | FTOLD_HOLDS);
    }
    f->put = f->put_n = f->chosen = 0;
    if (f->unable > leg)
        f->unable = 0;
    if (on && !c->pub.on_ground) {
        if (c->nav != NAV_FMS) {
            sbx_status st = c->pub.st;
            joining |= f->vnav == VNAV_OFF && !f->around && p->app_at < p->n && (size_t)leg <= p->map; /* it was led off its approach */
            pattern_leave(c);
            c->nav = NAV_FMS;
            c->pub.st = st == SBX_ST_DEPARTING ? SBX_ST_DEPARTING : SBX_ST_FLYING;
        }
        c->man = MAN_NONE;
        c->told_hdg = 0;
        c->dep_hdg = -1.0;
        f->loose = 0;
        f->join = 0;
        if (joining && f->cleared == 1 && f->vnav != VNAV_GLIDE) { /* still cleared for its approach: down when that leads down */
            f->vnav = VNAV_GLIDE;
            f->level = c->hold_alt;
        }
    }
    fms_follow_top(s, c);
}

void fms_forget(sbx_sim *s, ac *c)
{
    (void)s;
    if (c->nav == NAV_FMS)
        fly_free(c);
    fplan_drop(c->plan);
    c->plan = NULL;
    memset(&c->fms, 0, sizeof c->fms);
}

void fms_landed(ac *c)
{
    int leg = c->fms.leg;
    c->chose[0] = '\0'; /* that was for this flight */
    memset(&c->fms, 0, sizeof c->fms);
    if (c->pub.landing == SBX_LAND_FULL_STOP) {
        fplan_drop(c->plan);
        c->plan = NULL;
    } else if (c->plan != NULL) /* it takes off again: not a second time along its departure */
        c->fms.leg = leg > 0 ? leg : (int)c->plan->n;
}

int fms_lnav(const ac *c)
{
    if (c->plan == NULL || c->pub.on_ground)
        return LNAV_OFF;
    if (c->nav != NAV_FMS)
        return c->fms.join && c->nav == NAV_HEADING ? LNAV_JOIN : LNAV_OFF;
    return c->fms.hold_n > 0 ? LNAV_HOLD : LNAV_ON;
}

int fms_at_hold(const ac *c)
{
    const fmsstate *f = &c->fms;
    const fleg *l;
    if (c->nav != NAV_FMS || c->plan == NULL || f->leg < 0 || (size_t)f->leg >= c->plan->n || !fleg_is_hold(&c->plan->v[f->leg]))
        return 0;
    l = &c->plan->v[f->leg];
    return f->hold_n > 0 || (f->way.n == 0 && (l->fix.kind == 0 || sbx_dist_nm(c->pub.pos, l->fix.pos) < 0.25));
}

/* ---- saying no --------------------------------------------------------------------------- */

int fms_refuse(sbx_sim *s, fms_answer *a, const char *fmt, ...)
{
    va_list ap;
    if (s->looks < 0) { /* what was not found may well be there */
        copy_str(a->err, sizeof a->err, TL(s->cfg.lang, sweatbox_fms_too_much));
        return -1;
    }
    va_start(ap, fmt);
    text_vsnprintf(a->err, sizeof a->err, fmt, ap);
    va_end(ap);
    sbxt_mend(a->err, sizeof a->err);
    return -1;
}

void fms_note(fms_answer *a, const char *fmt, ...)
{
    size_t n = strlen(a->note);
    va_list ap;
    if (n + 20u > sizeof a->note)
        return;
    if (n > 0)
        a->note[n++] = ' ';
    va_start(ap, fmt);
    text_vsnprintf(a->note + n, sizeof a->note - n, fmt, ap);
    va_end(ap);
    sbxt_mend(a->note, sizeof a->note);
}

int fms_flying(sbx_sim *s, const ac *c, fms_answer *a)
{
    text_lang l = s->cfg.lang;
    if (c->pub.on_ground)
        return fms_refuse(s, a, "%s", TL(l, sweatbox_fms_on_ground));
    if (c->nav == NAV_SPOT || c->nav == NAV_LIFT)
        return fms_refuse(s, a, "%s", TL(l, sweatbox_fms_helicopter));
    if (c->nav == NAV_LEG && c->leg == SBX_ST_FINAL && c->pub.alt_ft - sim_field(s) < 300.0)
        return fms_refuse(s, a, "%s", TL(l, sweatbox_fms_too_low));
    return 0;
}

int fms_has_plan(sbx_sim *s, const ac *c, fms_answer *a)
{
    return c->plan != NULL ? 0 : fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_no_plan));
}

int fms_has_data(sbx_sim *s, fms_answer *a)
{
    return s->nav != NULL ? 0 : fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_no_data));
}

static int no_room(sbx_sim *s, const fdraft *d, fms_answer *a)
{
    return fms_refuse(s, a, "%s", d->err == 2 ? TL(s->cfg.lang, sweatbox_fms_too_long) : TL(s->cfg.lang, sweatbox_fms_no_memory));
}

/* ---- finding ------------------------------------------------------------------------------- */

double fms_var_at(const sbx_sim *s, const sbx_field *f)
{
    if (s->nav != NULL) {
        uint32_t i = sbx_nav_airport(s->nav, f->apt.icao);
        const sbx_nav_pt *q = i != SBX_NAV_NONE ? sbx_nav_point(s->nav, i) : NULL;
        if (q != NULL)
            return (double)q->var;
    }
    return -f->apt.magvar;
}

double fms_var(const sbx_sim *s) { return fms_var_at(s, s->f); }

double fms_sec_var(const sbx_sim *s, const fplan *h, int sec)
{
    int k = sec == FSEC_SID ? sim_slot(s, h->dep) : sec == FSEC_STAR || sec == FSEC_APPROACH || sec == FSEC_MISSED ? sim_slot(s, h->arr) : -1;
    return k >= 0 && s->nfield > 1u ? fms_var_at(s, sim_field_of(s, (unsigned)k)) : (double)h->var;
}

/* That very name: ends there, or a runway "28L" also as "RW28L". */
static int named(const fleg *l, const char *name)
{
    char z[16];
    if (!fleg_ends_at_fix(l))
        return 0;
    fleg_name(l, z, sizeof z);
    if (sbxt_ieq(slice_cstr(z), name))
        return 1;
    return l->fix.kind == SBX_NV_RUNWAY && upper(name[0]) == 'R' && upper(name[1]) == 'W' && sbxt_ieq(slice_cstr(z), name + 2);
}

int fms_find(const ac *c, const char *fix)
{
    const fplan *p = c->plan;
    size_t i, at;
    int missed; /* the missed approach is for an aircraft that goes around: nobody means its fixes before */
    if (p == NULL || fix == NULL || fix[0] == '\0')
        return -1;
    at = c->fms.leg > 0 ? (size_t)c->fms.leg : 0;
    missed = c->fms.around || (at < p->n && p->v[at].sec == FSEC_MISSED);
    for (i = at; i < p->n; i++)
        if ((missed || p->v[i].sec != FSEC_MISSED) && named(&p->v[i], fix))
            return (int)i;
    for (i = at < p->n ? at : p->n; i-- > 0;)
        if ((missed || p->v[i].sec != FSEC_MISSED) && named(&p->v[i], fix))
            return (int)i;
    return -1;
}

static int find_ahead(const ac *c, const char *fix)
{
    int i = fms_find(c, fix);
    return i >= c->fms.leg ? i : -1;
}

/* An airport's file has "9L", the data "09L": as the data has it. */
void fms_rwy(char out[4], const char *name)
{
    size_t n = 0;
    out[0] = '\0';
    if (name == NULL)
        return;
    while (*name == ' ')
        name++;
    if (upper(name[0]) == 'R' && upper(name[1]) == 'W')
        name += 2;
    if (name[0] >= '0' && name[0] <= '9' && (name[1] < '0' || name[1] > '9'))
        out[n++] = '0';
    while (*name != '\0' && *name != ' ' && n < 3)
        out[n++] = upper(*name++);
    out[n] = '\0';
}

/* A place that is not in the data has no id in a plan, and the first 11 characters of what was typed as its name. */
void fms_own_place(sbx_nav_pt *q, const char *typed)
{
    if (q->kind == 0)
        q->kind = SBX_NV_FIX;
    if (strcmp(q->id, SBX_NAV_PLACE) == 0)
        q->id[0] = '\0';
    if (q->id[0] == '\0') {
        memset(q->name, 0, sizeof q->name);
        copy_upper(q->name, 12, typed);
    }
}

int fms_place(sbx_sim *s, const ac *c, const char *name, sbx_nav_pt *out, fms_answer *a)
{
    uint32_t i;
    char big[32];
    const char *apt = c != NULL && c->plan != NULL && c->plan->arr[0] != '\0' ? c->plan->arr : s->f->apt.icao;
    if (name == NULL || name[0] == '\0')
        return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_which_fix));
    if (c != NULL && c->plan != NULL) {
        int k = fms_find(c, name);
        if (k >= 0) {
            *out = c->plan->v[k].fix;
            return 0;
        }
    }
    copy_upper(big, sizeof big, name);
    if (s->nav == NULL)
        return fms_has_data(s, a);
    if (fnav_place(s, big, c != NULL ? c->pub.pos : s->f->g.pl.o, apt, out, &i) != 0)
        return fms_refuse(s, a, TL(s->cfg.lang, sweatbox_fms_no_fix), big);
    fms_own_place(out, big);
    return 0;
}

/* ---- out of a hold ------------------------------------------------------------------------- */

static int hold_of(const fleg *hold, const fleg *l) { return fleg_is_hold(hold) && fleg_ends_at_fix(l) && fms_same_place(&hold->fix, &l->fix); }

/* The first hold from leg i on that it will fly; plan->n: none. */
static size_t hold_from(const ac *c, size_t i)
{
    const fplan *p = c->plan;
    for (; i < p->n && !(p->v[i].sec == FSEC_MISSED && !c->fms.around); i++)
        if (fleg_is_hold(&p->v[i]))
            return i;
    return p->n;
}

/* The hold of leg i goes, and nothing else: behind its fix the plan goes on, or does not, as behind the hold. */
static void drop_hold(fdraft *d, size_t i)
{
    const unsigned char gap = d->v[i].gap;
    const int of = i > 0 && hold_of(&d->v[i], &d->v[i - 1u]);
    fdraft_undo(d, i);
    if (of && gap != FGAP_NONE)
        d->v[i - 1u].gap = gap;
}

/* The plan of an aircraft that is in the hold of leg i, or flies straight to it, without that hold: *at is the leg that ends at its fix. */
static fplan *fix_only(sbx_sim *s, const ac *c, size_t i, int *at, fms_answer *a)
{
    fdraft d;
    fplan *p;
    fdraft_init(&d, c->plan);
    *at = (int)i;
    if (!d.err && i > 0 && hold_of(&d.v[i], &d.v[i - 1u])) {
        drop_hold(&d, i);
        *at = (int)i - 1;
    } else if (!d.err) { /* its fix is in the plan only as that of the hold */
        fleg *l = &d.v[i];
        l->d.term = SBX_PT_DF;
        l->d.turn = '\0';
        l->d.dist = -1.0f;
        l->d.flags = (uint16_t)((l->d.flags & ~(unsigned)SBX_NL_MINUTES) | SBX_NL_OVERFLY);
        l->crs_true = -1.0f;
        l->put = 0;
        if (!l->told_spd) { /* how fast one may hold there */
            l->d.spd = SBX_SPD_NONE;
            l->d.kt = 0;
        }
    }
    p = fdraft_plan(s, &d);
    if (p == NULL)
        no_room(s, &d, a);
    return p;
}

/* ---- direct to, joining --------------------------------------------------------------------- */

double fms_course_at(const sbx_sim *s, const sbx_nav_pt *q, double mag)
{
    return sbx_norm360(mag + (q->kind == SBX_NV_VOR ? (double)q->var : fms_var(s)));
}

/* A plan with one leg in front of the one it flies: *at. NULL: a->err says why. */
static fplan *in_front(sbx_sim *s, const ac *c, const fleg *l, int *at, fms_answer *a)
{
    fdraft d;
    fleg *n;
    fplan *p;
    fdraft_init(&d, c->plan);
    if (c->plan == NULL) {
        copy_str(d.h.arr, sizeof d.h.arr, strlen(s->f->apt.icao) < sizeof d.h.arr ? s->f->apt.icao : "");
        d.h.var = (float)fms_var(s);
    }
    *at = c->plan != NULL ? (int)clampd(c->fms.leg, 0.0, (double)d.n) : 0;
    /* what it has flown long ago makes room */
    if (d.n > FMS_LEGS_MAX - 4u && *at > 8) {
        fdraft_cut(&d, 0, (size_t)*at - 4u);
        *at = 4;
    }
    n = fdraft_add(&d, (size_t)*at);
    if (n != NULL)
        *n = *l;
    p = fdraft_plan(s, &d);
    if (p == NULL)
        no_room(s, &d, a);
    return p;
}

int fms_beyond(const ac *c, const fplan *p, int i)
{
    const fleg *l = &p->v[i], *next = l + 1;
    double nm;
    if ((size_t)i + 1u >= p->n || l->gap || !fleg_ends_at_fix(l) || fleg_is_hold(l) ||
        (next->d.term != SBX_PT_TF && next->d.term != SBX_PT_CF && next->d.term != SBX_PT_DF) || fms_same_place(&l->fix, &next->fix))
        return i;
    nm = sbx_dist_nm(c->pub.pos, l->fix.pos);
    return nm < 0.25 || (nm < 1.0 && fabs(sbx_angle(air_way(c), sbx_bearing(c->pub.pos, l->fix.pos))) > 90.0) ? i + 1 : i;
}

int fms_direct(sbx_sim *s, ac *c, const char *fix, double course, fms_answer *a)
{
    int i = fms_find(c, fix), at;
    double crs;
    fplan *p;
    char z[16];
    if (fms_flying(s, c, a) != 0)
        return -1;
    if (i >= 0 && !c->fms.around && i < c->fms.leg && c->plan->v[i].sec == FSEC_SID && s->nav != NULL)
        i = -1; /* one behind it that is only part of how it got here */
    if (i < 0)
        return fms_direct_over(s, c, &fix, 1, course, FDCT_ON, a);
    p = c->plan;
    if (i == c->fms.leg && fms_at_hold(c)) { /* to the fix that it holds at: out of the hold */
        if ((p = fix_only(s, c, (size_t)i, &i, a)) == NULL)
            return -1;
        c->fms.efc_ms = 0;
    }
    crs = course >= 0.0 ? fms_course_at(s, &p->v[i].fix, course) : 0.0;
    at = course >= 0.0 ? i : fms_beyond(c, p, i);
    fleg_name(&p->v[at], z, sizeof z);
    copy_str(a->joins, sizeof a->joins, z);
    if (at > i) /* not a circle back to it */
        fms_take(s, c, p, at, FHOW_PLAN, 0.0, 1);
    else
        fms_take(s, c, p, i, course >= 0.0 ? FHOW_COURSE : FHOW_DIRECT, crs, 1);
    return 0;
}

int fms_direct_turn(sbx_sim *s, ac *c, const char *fix, int dir, fms_answer *a)
{
    if (fms_direct(s, c, fix, -1.0, a) != 0)
        return -1;
    if (dir != 0 && c->fms.how == FHOW_DIRECT)
        c->fms.how = dir < 0 ? FHOW_LEFT : FHOW_RIGHT;
    return 0;
}

int fms_join(sbx_sim *s, ac *c, const char *fix, double course, int out, fms_answer *a)
{
    int i, at;
    sbx_nav_pt q;
    double crs;
    fplan *p;
    fleg l;
    if (fms_flying(s, c, a) != 0)
        return -1;
    if (!(course >= 0.0 && course <= 360.0))
        return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_which_course));
    i = find_ahead(c, fix);
    if (i >= 0 && !out) {
        crs = fms_course_at(s, &c->plan->v[i].fix, course);
        fms_take(s, c, c->plan, i, FHOW_COURSE, crs, 0);
    } else {
        if (fms_place(s, c, fix, &q, a) != 0)
            return -1;
        crs = fms_course_at(s, &q, course);
        l = fleg_to(&q, out ? SBX_PT_FM : SBX_PT_CF, FSEC_ENROUTE, "");
        l.d.course = (float)course;
        l.crs_true = (float)crs;
        l.put = out ? FPUT_HERE : 0;
        l.gap = FGAP_TOLD;
        if (!out && c->plan != NULL) { /* and on from there */
            fdraft d, pts;
            fleg *z;
            size_t first = 0, from = (size_t)clampd(c->fms.leg, 0.0, (double)c->plan->n);
            int join = -1;
            fdraft_init(&d, c->plan);
            if (from < d.n && fms_told_leg(c)) {
                if (d.v[from].put)
                    fdraft_undo(&d, from);
                else
                    from++;
            }
            fdraft_init(&pts, NULL);
            if ((z = fdraft_add(&pts, 0)) != NULL) {
                *z = l;
                fms_put_in(s, c, &d, from, &pts, FDCT_ON, crs, &first, &join);
            } else
                d.err = pts.err;
            fdraft_free(&pts);
            p = fdraft_plan(s, &d);
            if (p == NULL)
                return no_room(s, &d, a);
            at = (int)first;
            if (join >= 0) {
                char name[16];
                fleg_name(&p->v[join], name, sizeof name);
                copy_str(a->joins, sizeof a->joins, name);
            }
        } else if ((p = in_front(s, c, &l, &at, a)) == NULL)
            return -1;
        fms_take(s, c, p, at, out ? FHOW_PLAN : FHOW_COURSE, crs, 0);
    }
    if (c->nav != NAV_HEADING || c->man != MAN_NONE) {
        if (c->nav != NAV_FMS && c->nav != NAV_HEADING)
            pattern_leave(c);
        fly_free(c);
        c->pub.st = SBX_ST_FLYING;
    }
    c->fms.join = 1;
    return 0;
}

int fms_offset(sbx_sim *s, ac *c, double nm, fms_answer *a)
{
    if (fms_flying(s, c, a) != 0 || fms_has_plan(s, c, a) != 0)
        return -1;
    if (fabs(nm) > 20.0)
        return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_offset));
    if (nm != 0.0 && c->nav != NAV_FMS)
        return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_not_along));
    if (nm != 0.0 && !fms_beside(c, (size_t)c->fms.leg))
        return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_offset_approach));
    c->fms.offset_ft = nm * NM_FT;
    return 0;
}

int fms_arc(sbx_sim *s, ac *c, const char *navaid, double nm, int dir, double until, fms_answer *a)
{
    sbx_nav_pt q, end;
    double b, t;
    fplan *p;
    fleg l;
    int at;
    if (fms_flying(s, c, a) != 0 || fms_place(s, c, navaid, &q, a) != 0)
        return -1;
    if (!(nm >= 2.0 && nm <= 60.0))
        return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_arc_miles));
    if (fabs(sbx_dist_nm(c->pub.pos, q.pos) - nm) > 40.0)
        return fms_refuse(s, a, TL(s->cfg.lang, sweatbox_fms_arc_far), q.id[0] != '\0' ? q.id : q.name);
    b = sbx_bearing(q.pos, c->pub.pos);
    t = until >= 0.0 ? fms_course_at(s, &q, until) : sbx_norm360(b - dir * 20.0);
    memset(&end, 0, sizeof end);
    end.kind = SBX_NV_FIX;
    end.pos = sbx_offset(q.pos, t, nm);
    text_snprintf(end.name, 12, "%s-%.0f", q.id[0] != '\0' ? q.id : "ARC", nm);
    l = fleg_to(&end, SBX_PT_AF, FSEC_ENROUTE, "");
    l.rec = q;
    l.d.turn = dir < 0 ? 'L' : 'R';
    l.d.rho = (float)nm;
    l.put = FPUT_HERE;
    l.gap = FGAP_TOLD;
    if ((p = in_front(s, c, &l, &at, a)) == NULL)
        return -1;
    fms_take(s, c, p, at, FHOW_PLAN, 0.0, 1);
    return 0;
}

/* The plan with a leg behind leg i. */
static fplan *behind(sbx_sim *s, const ac *c, size_t i, const fleg *l, fms_answer *a)
{
    fdraft d;
    fleg *n;
    fplan *p;
    fdraft_init(&d, c->plan);
    n = fdraft_add(&d, i + 1u);
    if (n != NULL) {
        *n = *l;
        n->sec = d.v[i].sec == FSEC_MISSED || d.v[i].sec == FSEC_SID ? d.v[i].sec : l->sec;
    }
    p = fdraft_plan(s, &d);
    if (p == NULL)
        no_room(s, &d, a);
    return p;
}

int fms_depart(sbx_sim *s, ac *c, const char *fix, double heading, fms_answer *a)
{
    int i, on = c->nav == NAV_FMS;
    sbx_nav_pt q;
    fplan *p;
    fleg l;
    if (fms_flying(s, c, a) != 0)
        return -1;
    i = find_ahead(c, fix);
    if (i < 0) {
        if (fms_direct(s, c, fix, -1.0, a) != 0)
            return -1;
        i = c->fms.leg;
        on = 1;
    }
    q = c->plan->v[i].fix;
    l = fleg_to(&q, SBX_PT_VM, FSEC_ENROUTE, "");
    memset(&l.fix, 0, sizeof l.fix);
    l.d.course = (float)heading;
    l.crs_true = (float)sbx_norm360(heading + fms_var(s));
    l.put = FPUT_HERE;
    l.gap = FGAP_TOLD;
    if ((p = behind(s, c, (size_t)i, &l, a)) == NULL)
        return -1;
    p->v[i].gap = 0;
    fplan_finish(p); /* nobody has seen it yet */
    fms_take(s, c, p, c->fms.leg, on ? -1 : FHOW_DIRECT, 0.0, 1);
    return 0;
}

int fms_skip(sbx_sim *s, ac *c, const char *fix, fms_answer *a)
{
    int i, leg = c->fms.leg, now;
    size_t end, hold;
    unsigned stays;
    fdraft d;
    fplan *p;
    if (fms_has_plan(s, c, a) != 0)
        return -1;
    i = find_ahead(c, fix);
    if (i < 0)
        return fms_refuse(s, a, TL(s->cfg.lang, sweatbox_fms_not_in_plan), fix != NULL ? fix : "");
    stays = c->plan->v[i].d.flags;
    for (end = (size_t)i + 1u; end < c->plan->n && hold_of(&c->plan->v[end], &c->plan->v[i]); end++) /* whoever does not fly there does not hold there */
        stays |= c->plan->v[end].d.flags;
    if (end >= c->plan->n || (stays & (SBX_NL_FAF | SBX_NL_MAP)))
        return fms_refuse(s, a, TL(s->cfg.lang, sweatbox_fms_cannot_skip), fix);
    hold = hold_from(c, leg > 0 ? (size_t)leg : 0);
    fdraft_init(&d, c->plan);
    if (!d.err) {
        d.v[end].gap |= d.v[end - 1u].gap && !fleg_ends_at_fix(&d.v[end]);
        if (d.v[end].d.term == SBX_PT_RF || d.v[end].d.term == SBX_PT_AF) /* the arc began there */
            d.v[end].d.term = SBX_PT_TF;
        fdraft_cut(&d, (size_t)i, end);
    }
    p = fdraft_plan(s, &d);
    if (p == NULL)
        return no_room(s, &d, a);
    if (hold >= (size_t)i && hold < end) /* when to leave it was said of that one */
        c->fms.efc_ms = 0, c->fms.hold_out = 0;
    now = leg == i;
    fms_take(s, c, p, leg, now ? FHOW_DIRECT : -1, 0.0, c->nav == NAV_FMS);
    return 0;
}

/* ---- holds -------------------------------------------------------------------------------------- */

static void hold_leg(const sbx_sim *s, const sbx_nav_pt *q, const fms_holding *h, double comes, fleg *l)
{
    const sbx_nav_hold *pub = NULL;
    *l = fleg_to(q, SBX_PT_HM, FSEC_ENROUTE, "");
    l->d.turn = 'R';
    l->crs_true = (float)comes;
    l->d.dist = -1.0f;
    if (s->nav != NULL && q->id[0] != '\0') {
        size_t n = sbx_nav_named(s->nav, q->id);
        uint32_t i = sbx_nav_first(s->nav, q->id);
        for (; n > 0 && pub == NULL; n--, i++)
            if (fms_same_place(sbx_nav_point(s->nav, i), q))
                pub = sbx_nav_hold_at(s->nav, i);
    }
    if (h == NULL && pub != NULL) {
        l->d.turn = pub->turn == 'L' ? 'L' : 'R';
        l->d.course = pub->inbound;
        l->crs_true = (float)sbx_norm360((double)pub->inbound + (q->kind == SBX_NV_VOR ? (double)q->var : fms_var(s)));
        if (pub->miles > 0.0f)
            l->d.dist = pub->miles;
        else if (pub->minutes > 0.0f) {
            l->d.dist = pub->minutes;
            l->d.flags |= SBX_NL_MINUTES;
        }
        if (pub->kt > 0) {
            l->d.spd = SBX_SPD_MOST;
            l->d.kt = pub->kt;
        }
    }
    if (h == NULL)
        return;
    if (h->turn != 0)
        l->d.turn = h->turn < 0 ? 'L' : 'R';
    if (h->inbound >= 0.0) {
        l->d.course = (float)h->inbound;
        l->crs_true = (float)fms_course_at(s, q, h->inbound);
    } else if (pub != NULL && h->turn == 0)
        l->crs_true = (float)sbx_norm360((double)pub->inbound + fms_var(s));
    if (h->nm > 0.0)
        l->d.dist = (float)clampd(h->nm, 1.0, 50.0);
    else if (h->minutes > 0.0) {
        l->d.dist = (float)clampd(h->minutes, 0.5, 10.0);
        l->d.flags |= SBX_NL_MINUTES;
    }
}

fleg fms_hold_at(const sbx_sim *s, const sbx_nav_pt *q, const fms_holding *h, double comes)
{
    fleg l;
    hold_leg(s, q, h, comes, &l);
    return l;
}

int fms_hold(sbx_sim *s, ac *c, const char *fix, const fms_holding *h, fms_answer *a)
{
    sbx_nav_pt q;
    fdraft d;
    fplan *p;
    fleg l, *n;
    int i = -1, at, leg = c->fms.leg, on = c->nav == NAV_FMS;
    double comes = air_way(c);
    if (fms_flying(s, c, a) != 0)
        return -1;
    if (c->plan == NULL || hold_from(c, leg > 0 ? (size_t)leg : 0) >= c->plan->n) /* what was said of one that is over */
        c->fms.efc_ms = 0, c->fms.hold_out = 0;
    if (fix == NULL || fix[0] == '\0') {
        memset(&q, 0, sizeof q);
        q.kind = SBX_NV_FIX;
        q.pos = c->pub.pos;
        copy_str(q.name, 12, FMS_HERE);
        hold_leg(s, &q, h, comes, &l);
        l.put = FPUT_HERE;
        if ((p = in_front(s, c, &l, &at, a)) == NULL)
            return -1;
        fms_take(s, c, p, at, FHOW_PLAN, 0.0, 1);
        return 0;
    }
    i = find_ahead(c, fix);
    if (i < 0) {
        if (fms_direct(s, c, fix, -1.0, a) != 0)
            return -1;
        i = leg = c->fms.leg;
        on = 1;
    }
    q = c->plan->v[i].fix;
    if (i == leg)
        comes = sbx_dist_nm(c->pub.pos, q.pos) > 0.5 ? sbx_norm360(sbx_bearing(q.pos, c->pub.pos) + 180.0) : air_way(c);
    else if (begins_at(c->plan, (size_t)i) != NULL)
        comes = sbx_norm360(sbx_bearing(q.pos, c->plan->v[i - 1].fix.pos) + 180.0);
    hold_leg(s, &q, h, comes, &l);
    l.sec = c->plan->v[i].sec;
    copy_str(l.via, sizeof l.via, c->plan->v[i].via);
    l.put = FPUT_HERE;
    fdraft_init(&d, c->plan);
    at = i;
    if (!d.err && !fleg_is_hold(&d.v[i]) && (size_t)i + 1u < d.n && (d.v[i + 1].put & FPUT_HERE) && hold_of(&d.v[i + 1], &d.v[i]))
        at = i + 1; /* the one that it was told before */
    if (!d.err && fleg_is_hold(&d.v[at])) { /* another hold there takes its place */
        l.d.alt = d.v[at].d.alt;
        l.d.alt1 = d.v[at].d.alt1;
        l.d.alt2 = d.v[at].d.alt2;
        l.gap = d.v[at].gap;
        l.put = d.v[at].put; /* a published one: there is one there anyway */
        d.v[at] = l;
        if (at == leg)
            on = 0; /* begins it anew */
    } else if ((n = fdraft_add(&d, (size_t)i + 1u)) != NULL) {
        *n = l;
        n->gap = d.v[i].gap;
        d.v[i].gap = 0;
        if (!(d.v[i].d.flags & SBX_NL_OVERFLY))
            n->put |= FPUT_OVER;
        d.v[i].d.flags |= SBX_NL_OVERFLY;
    }
    p = fdraft_plan(s, &d);
    if (p == NULL)
        return no_room(s, &d, a);
    fms_take(s, c, p, leg, on ? -1 : FHOW_DIRECT, 0.0, 1);
    return 0;
}

void fdraft_undo(fdraft *d, size_t i)
{
    if (i > 0) {
        if (d->v[i].gap == FGAP_UNKNOWN)
            d->v[i - 1u].gap = FGAP_UNKNOWN;
        if (d->v[i].put & FPUT_OVER)
            d->v[i - 1u].d.flags &= (uint16_t)~(unsigned)SBX_NL_OVERFLY;
    }
    fdraft_cut(d, i, i + 1u);
}

int fms_leave_hold(sbx_sim *s, ac *c, const char *fix, fms_answer *a)
{
    const int on = c->nav == NAV_FMS, leg = c->fms.leg;
    size_t i, first;
    int at = leg;
    fdraft d;
    fplan *p;
    if (fms_flying(s, c, a) != 0 || fms_has_plan(s, c, a) != 0)
        return -1;
    i = first = hold_from(c, leg > 0 ? (size_t)leg : 0);
    if (fix != NULL && fix[0] != '\0') {
        while (i < c->plan->n && !named(&c->plan->v[i], fix))
            i = hold_from(c, i + 1u);
        if (i >= c->plan->n)
            return fms_refuse(s, a, TL(s->cfg.lang, sweatbox_fms_no_hold_at), fix);
    }
    if (i >= c->plan->n)
        return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_no_hold));
    if ((int)i == leg && fms_at_hold(c)) {
        c->fms.efc_ms = 0;
        if (c->fms.hold_out == 0)
            c->fms.hold_out = 1;
        return 0;
    }
    /* one that is still ahead: not at all */
    if ((int)i == leg && on) {
        if ((p = fix_only(s, c, i, &at, a)) == NULL)
            return -1;
    } else {
        fdraft_init(&d, c->plan);
        if (!d.err)
            drop_hold(&d, i);
        if (!d.err && d.n == 0) { /* there was nothing else in it */
            fdraft_free(&d);
            fms_forget(s, c);
            return 0;
        }
        if ((p = fdraft_plan(s, &d)) == NULL)
            return no_room(s, &d, a);
    }
    if (i == first)
        c->fms.efc_ms = 0, c->fms.hold_out = 0;
    fms_take(s, c, p, at, (int)i == leg && on ? FHOW_DIRECT : -1, 0.0, on);
    return 0;
}

int fms_hold_until(sbx_sim *s, ac *c, uint32_t ms, fms_answer *a)
{
    size_t i;
    if (fms_flying(s, c, a) != 0 || fms_has_plan(s, c, a) != 0)
        return -1;
    for (i = (size_t)c->fms.leg; i < c->plan->n; i++)
        if (fleg_is_hold(&c->plan->v[i])) {
            c->fms.efc_ms = ms;
            return 0;
        }
    return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_no_hold));
}

/* ---- altitudes ------------------------------------------------------------------------------------ */

double fms_via_end(const ac *c, int up)
{
    const fplan *p = c->plan;
    double v = -1.0;
    size_t i;
    for (i = (size_t)c->fms.leg; i < p->n; i++) {
        const fleg *l = &p->v[i];
        double x = l->d.alt == SBX_ALT_BETWEEN && !up ? l->d.alt2 : l->d.alt1;
        if (up ? !fms_climbing(l) : l->sec != FSEC_STAR && !(l->sec == FSEC_APPROACH && i <= p->app_at))
            continue;
        if (l->d.alt == SBX_ALT_NONE || x <= 0.0 || (l->sec == FSEC_MISSED && !c->fms.around) || l->d.term == SBX_PT_CA ||
            l->d.term == SBX_PT_VA || l->d.term == SBX_PT_FA)
            continue;
        if (v < 0.0 || (up ? x > v : x < v))
            v = x;
    }
    return v;
}

int fms_via(sbx_sim *s, ac *c, int up, double alt, fms_answer *a)
{
    text_lang l = s->cfg.lang;
    double end, top = 0.0;
    int by;
    if (fms_flying(s, c, a) != 0 || fms_has_plan(s, c, a) != 0)
        return -1;
    if (c->nav != NAV_FMS)
        return fms_refuse(s, a, "%s", TL(l, sweatbox_fms_not_along));
    end = alt >= 0.0 ? alt : fms_via_end(c, up);
    if (up && alt < 0.0 && fms_climbs_to(s, c, &by) >= 0.0) {
        double t = fms_sid_top(s, c, &by);
        if (by != FTOP_AIRPORT || t > end) /* else as high as the altitudes ahead lead it */
            top = end = t;
    }
    if (end < 0.0)
        return up ? fms_refuse(s, a, "%s", TL(l, sweatbox_fms_no_climb_via)) : fms_refuse(s, a, "%s", TL(l, sweatbox_fms_no_descend_via));
    if (up ? end < c->pub.alt_ft - 200.0 : end > c->pub.alt_ft + 200.0)
        return up ? fms_refuse(s, a, TL(l, sweatbox_fms_above_already), (int)end) : fms_refuse(s, a, TL(l, sweatbox_fms_below_already), (int)end);
    c->fms.level = fmax(c->pub.alt_ft, end);
    if (c->fms.vnav == VNAV_OFF && c->hold_alt < c->pub.alt_ft && c->hold_alt > end)
        c->fms.level = c->hold_alt; /* on its way down to there */
    c->fms.vnav = VNAV_VIA;
    c->fms.filed = FFILED_NO;
    c->fms.top = top;
    c->hold_alt = end;
    c->fms.unable = 0;
    if (up && alt >= 0.0)
        fms_over_top(s, c, alt);
    fms_goal(s, c);
    return 0;
}

static const char *place_name(const fleg *l, char *z, size_t cap)
{
    fleg_name(l, z, cap);
    return z;
}

int fms_cross(sbx_sim *s, ac *c, const char *fix, double before_nm, int alt_kind, double alt, int spd_kind, double kt, fms_answer *a)
{
    int i, leg = c->fms.leg, how = -1;
    fdraft d;
    fplan *p;
    fleg *l;
    if (fms_has_plan(s, c, a) != 0)
        return -1;
    i = find_ahead(c, fix);
    if (i < 0)
        return fms_refuse(s, a, TL(s->cfg.lang, sweatbox_fms_not_in_plan), fix != NULL ? fix : "");
    fdraft_init(&d, c->plan);
    if (!d.err && before_nm > 0.0) {
        /* a point of its own on the way there */
        double left = i == leg && c->nav == NAV_FMS ? fms_ahead(c, (size_t)i) / NM_FT : (double)c->plan->v[i].nm;
        const sbx_nav_pt *from = begins_at(c->plan, (size_t)i);
        sbx_nav_pt q;
        double crs;
        if (left < before_nm + 0.5 || !(c->plan->v[i].d.term == SBX_PT_TF || c->plan->v[i].d.term == SBX_PT_CF || c->plan->v[i].d.term == SBX_PT_DF)) {
            fdraft_free(&d);
            return fms_refuse(s, a, TL(s->cfg.lang, sweatbox_fms_not_so_far), before_nm, fix);
        }
        crs = i == leg && c->nav == NAV_FMS && c->fms.way.n > 0 ? fway_end(&c->fms.way, NULL).h
              : from != NULL                                   ? sbx_norm360(sbx_bearing(c->plan->v[i].fix.pos, from->pos) + 180.0)
                                                               : sbx_norm360(sbx_bearing(c->plan->v[i].fix.pos, c->pub.pos) + 180.0);
        memset(&q, 0, sizeof q);
        q.kind = SBX_NV_FIX;
        q.pos = sbx_offset(c->plan->v[i].fix.pos, sbx_norm360(crs + 180.0), before_nm);
        text_snprintf(q.name, 12, "%s-%.0f", c->plan->v[i].fix.id, before_nm);
        l = fdraft_add(&d, (size_t)i);
        if (l != NULL) {
            fleg was = d.v[i + 1];
            *l = was;
            l->fix = q;
            l->gap = 0;
            l->d.flags = 0;
            l->d.alt = SBX_ALT_NONE;
            l->d.spd = SBX_SPD_NONE;
            l->d.vangle = 0.0f;
            if (was.d.term == SBX_PT_CF)
                l->crs_true = (float)crs;
            if (was.d.term != SBX_PT_CF)
                d.v[i + 1].d.term = SBX_PT_TF;
            if (i == leg)
                how = c->fms.how == FHOW_PLAN || c->fms.how == FHOW_COURSE ? FHOW_PLAN : FHOW_DIRECT;
        }
    }
    if (!d.err) {
        l = &d.v[i];
        if (alt_kind != SBX_ALT_NONE) {
            l->d.alt = (unsigned char)alt_kind;
            l->d.alt1 = (int32_t)clampd(alt, 0.0, SBX_CRUISE_MAX);
            l->d.alt2 = 0;
            l->told_alt = 1;
        }
        if (spd_kind != SBX_SPD_NONE) {
            l->d.spd = (unsigned char)spd_kind;
            l->d.kt = (int32_t)clampd(kt, 0.0, 700.0);
            l->told_spd = 1;
        }
    }
    p = fdraft_plan(s, &d);
    if (p == NULL)
        return no_room(s, &d, a);
    fms_take(s, c, p, leg, how, c->fms.crs, how >= 0);
    if (alt_kind != SBX_ALT_NONE) {
        c->fms.unable = 0;
        if (c->fms.vnav == VNAV_OFF) {
            c->fms.vnav = VNAV_CROSS;
            c->fms.level = fmin(c->pub.alt_ft, c->hold_alt); /* on its way down: it goes on, as far as that lets it */
        }
        /* an altitude to cross at is cleared too */
        if (c->fms.filed == FFILED_NO && (alt_kind == SBX_ALT_AT || alt_kind == SBX_ALT_BELOW) && c->hold_alt > alt && c->pub.alt_ft > alt)
            c->hold_alt = alt;
        if ((alt_kind == SBX_ALT_AT || alt_kind == SBX_ALT_ABOVE) && c->hold_alt < alt && c->pub.alt_ft < alt)
            c->hold_alt = alt;
        c->fms.top = 0.0;
        fms_goal(s, c);
    }
    if (c->nav != NAV_FMS && !c->pub.on_ground)
        fms_note(a, "%s", TL(s->cfg.lang, sweatbox_fms_when_along));
    return 0;
}

int fms_altitude_by(sbx_sim *s, ac *c, double alt, const char *fix, double nm, fms_answer *a)
{
    double time_s, left;
    if (fms_flying(s, c, a) != 0)
        return -1;
    left = nm;
    if (fix != NULL && fix[0] != '\0') {
        int i = find_ahead(c, fix);
        if (i < 0)
            return fms_refuse(s, a, TL(s->cfg.lang, sweatbox_fms_not_in_plan), fix);
        left = fms_nm_to(s, c, i);
    }
    if (!(left > 0.0))
        return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_how_far));
    fms_told_altitude(c, alt);
    time_s = left / fmax(c->pub.gs_kt, 40.0) * 3600.0;
    c->fms.rate = fabs(alt - c->pub.alt_ft) / fmax(time_s - 15.0, 10.0) * 60.0;
    if (c->fms.rate > (alt > c->pub.alt_ft ? c->t->climb_fpm : air_descend_fpm(c, 0.5 * (alt + c->pub.alt_ft))))
        fms_note(a, "%s", TL(s->cfg.lang, sweatbox_fms_not_in_time));
    c->fms.rate = clampd(c->fms.rate, 300.0, 10000.0);
    return 0;
}

int fms_discretion(sbx_sim *s, ac *c, double alt, fms_answer *a)
{
    if (fms_flying(s, c, a) != 0)
        return -1;
    if (alt > c->pub.alt_ft + 100.0)
        return fms_refuse(s, a, TL(s->cfg.lang, sweatbox_fms_only_down), (int)alt);
    if (c->nav != NAV_FMS || fms_to_runway(c) < 0.0) { /* nothing says how late it can: now */
        fms_told_altitude(c, alt);
        return 0;
    }
    c->fms.vnav = VNAV_VIA;
    c->fms.filed = FFILED_NO;
    c->fms.level = c->pub.alt_ft;
    c->hold_alt = alt;
    c->fms.top = 0.0;
    fms_goal(s, c);
    return 0;
}

/* Takes limits out of the plan. */
static int without(sbx_sim *s, ac *c, const char *fix, int alts, fms_answer *a)
{
    int one = -1, some = 0;
    size_t i;
    fdraft d;
    fplan *p;
    if (fms_has_plan(s, c, a) != 0)
        return -1;
    if (fix != NULL && fix[0] != '\0' && (one = find_ahead(c, fix)) < 0)
        return fms_refuse(s, a, TL(s->cfg.lang, sweatbox_fms_not_in_plan), fix);
    fdraft_init(&d, c->plan);
    for (i = one >= 0 ? (size_t)one : (size_t)c->fms.leg; i < d.n && (one < 0 || i == (size_t)one); i++) {
        fleg *l = &d.v[i];
        if (one < 0 && l->sec >= FSEC_APPROACH)
            break; /* those keep it off the ground */
        if (l->d.term == SBX_PT_CA || l->d.term == SBX_PT_VA || l->d.term == SBX_PT_FA || l->d.term == SBX_PT_HA)
            continue;
        if (alts && l->d.alt != SBX_ALT_NONE) {
            l->d.alt = SBX_ALT_NONE;
            some = 1;
        }
        if (!alts && l->d.spd != SBX_SPD_NONE) {
            l->d.spd = SBX_SPD_NONE;
            some = 1;
        }
    }
    p = fdraft_plan(s, &d);
    if (p == NULL)
        return no_room(s, &d, a);
    if (!some && one >= 0) {
        char z[16];
        place_name(&p->v[one], z, sizeof z);
        fplan_drop(p);
        return fms_refuse(s, a, TL(s->cfg.lang, sweatbox_fms_no_limit), z);
    }
    fms_take(s, c, p, c->fms.leg, -1, 0.0, 0);
    return 0;
}

int fms_no_altitudes(sbx_sim *s, ac *c, const char *fix, fms_answer *a)
{
    if (without(s, c, fix, 1, a) != 0)
        return -1;
    if ((fix == NULL || fix[0] == '\0') && c->fms.vnav != VNAV_GLIDE)
        c->fms.vnav = VNAV_OFF;
    return 0;
}

int fms_no_speeds(sbx_sim *s, ac *c, const char *fix, fms_answer *a)
{
    if (without(s, c, fix, 0, a) != 0)
        return -1;
    if (fix == NULL || fix[0] == '\0') {
        c->fms.no_limits = 1;
        c->fms.limit = 0.0;
    }
    return 0;
}

void fms_rate(ac *c, int how, double fpm)
{
    c->fms.alt_how = how;
    c->fms.rate = fpm > 0.0 ? clampd(fpm, 100.0, 10000.0) : 0.0;
}

/* `cm`: that altitude and nothing else. On an approach it is what it keeps until its path leads lower. */
void fms_told_altitude(ac *c, double alt)
{
    c->hold_alt = alt;
    c->fms.top = 0.0;
    c->fms.given = 1;
    c->fms.rate = 0.0;
    c->fms.alt_how = FALT_NORMAL;
    c->fms.filed = FFILED_NO;
    if (c->fms.vnav == VNAV_GLIDE && c->nav == NAV_FMS && !c->fms.around) {
        c->fms.level = alt;
        return;
    }
    c->fms.vnav = VNAV_OFF;
    c->fms.level = 0.0;
}

void fms_told_and_cross(sbx_sim *s, ac *c, double alt)
{
    fms_told_altitude(c, alt);
    c->fms.vnav = VNAV_CROSS;
    c->fms.level = fmin(alt, c->pub.alt_ft); /* down at once, as far as those let it */
    fms_goal(s, c);
}

/* ---- speeds ------------------------------------------------------------------------------------------ */

void fms_told_speed(ac *c)
{
    c->fms.spd_kind = FSPD_EXACT;
    c->fms.spd_leg = 0;
    c->fms.spd_nm = 0.0;
    c->fms.mach = 0.0;
    c->law.lifted = 0;
}

void fms_normal_speed(ac *c)
{
    fms_told_speed(c);
    c->hold_kt = 0.0;
    c->fms.no_limits = 0;
}

int fms_speed(sbx_sim *s, ac *c, int kind, double kt, const char *fix, double nm, fms_answer *a)
{
    int leg = 0;
    if (fms_flying(s, c, a) != 0)
        return -1;
    if (fix != NULL && fix[0] != '\0') {
        leg = find_ahead(c, fix) + 1;
        if (leg <= 0)
            return fms_refuse(s, a, TL(s->cfg.lang, sweatbox_fms_not_in_plan), fix);
    }
    if (kind == FSPD_SLOWEST)
        kt = c->t->downwind_kt;
    else if (kind == FSPD_FASTEST)
        kt = air_shown(c, sbx_type_max_kt(c->t, c->pub.alt_ft));
    else if (kind == FSPD_FINAL)
        kt = c->t->final_kt;
    if (!(kt >= c->t->min_kt * 0.95) || kt > air_shown(c, sbx_type_max_kt(c->t, c->pub.alt_ft)) + 1.0) {
        double can = speed_limits(c, kt);
        fms_note(a, TL(s->cfg.lang, sweatbox_fms_speed_can), (int)floor(can + 0.5));
        kt = can;
    }
    fms_told_speed(c);
    c->hold_kt = kt;
    c->fms.spd_kind = kind;
    c->fms.spd_leg = leg;
    c->fms.spd_nm = nm > 0.0 ? nm : 0.0;
    return 0;
}

int fms_mach(sbx_sim *s, ac *c, double mach, fms_answer *a)
{
    if (fms_flying(s, c, a) != 0)
        return -1;
    if (c->t->engine != 'J')
        return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_mach_jets));
    if (!(mach >= 0.4 && mach <= 0.95))
        return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_mach_range));
    fms_told_speed(c);
    c->hold_kt = 0.0;
    c->fms.mach = mach;
    return 0;
}

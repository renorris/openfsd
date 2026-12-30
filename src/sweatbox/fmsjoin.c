/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Back onto a flight plan, or onto a new one: where an aircraft that is somewhere beside
 * it joins it. Always ahead: it never goes back to a fix that it has passed abeam, and it
 * does not fly past a place twice. It flies all that is left of the plan: a fix that needs a
 * sharp turn is left out for a later one only when that costs less than the way there. The
 * same choice for `rejoin`, for places in front of the plan ("direct X, then on course"),
 * for a route that was changed, and after a take-off without a departure. */
#include <math.h>
#include <string.h>

#include "sweatbox/fms.h"
#include "text/sweatbox.h"

#define CONE 50.0          /* degrees: joining a leg at its fix by a larger angle is no way to join it */
#define FAR_NM 60.0        /* from the first fix of a plan: farther away "abeam" says little */
#define NEAR_NM 10.0       /* so near the line of a leg it meets the line, else it flies straight to the fix */
#define BACK 110.0         /* degrees: with a larger turn it goes back: a later fix is better, if little is left out */
#define PAST_NM 3.0        /* so near a fix it flies past it */

/* ---- what is ahead ------------------------------------------------------------------ */

/* A leg that can be joined: it ends at a fix, and is no hold. */
static int stop(const fleg *l) { return fleg_ends_at_fix(l) && !fleg_is_hold(l); }

/* The course that the plan goes on with behind the fix of leg i; < 0: it does not say. */
static double course_out(const fplan *p, size_t i)
{
    size_t j;
    for (j = i + 1u; j < p->n && !p->v[j - 1u].gap; j++) {
        const fleg *l = &p->v[j];
        if (l->fix.kind != 0 && fms_same_place(&l->fix, &p->v[i].fix) && !fleg_open(l))
            continue; /* a hold there */
        if (l->begins >= 0.0f)
            return (double)l->begins;
        if (l->fix.kind != 0)
            return sbx_bearing(p->v[i].fix.pos, l->fix.pos);
        return l->crs_true >= 0.0f ? (double)l->crs_true : -1.0;
    }
    return -1.0;
}

/* Has it passed the fix of leg i, on it or abeam: is it beyond the line through the fix that halves the turn there? */
static int beyond(const fplan *p, size_t i, sbx_pt at)
{
    const fleg *l = &p->v[i];
    double in = (double)l->ends, out = course_out(p, i), b, x = 0.0;
    if (sbx_dist_nm(at, l->fix.pos) < 0.1)
        return in >= 0.0 || out >= 0.0;
    b = sbx_bearing(l->fix.pos, at);
    if (in >= 0.0)
        x += cos((b - in) * RAD);
    if (out >= 0.0 && !(in >= 0.0 && fabs(sbx_angle(in, out)) > 150.0)) /* it does not turn round there */
        x += cos((b - out) * RAD);
    return x > 1e-6;
}

/* How near the route comes to that place behind the fix of leg i, in miles. */
static double nearest_after(const fplan *p, size_t i, sbx_pt at)
{
    const sbx_nav_pt *a = &p->v[i].fix;
    double best = 1e9;
    for (i++; i < p->n && i < p->missed_at; i++) {
        const sbx_nav_pt *b = &p->v[i].fix;
        double leg, d, along;
        if (!fleg_ends_at_fix(&p->v[i]) || (leg = sbx_dist_nm(a->pos, b->pos)) < 0.1)
            continue;
        d = sbx_dist_nm(a->pos, at);
        along = d * cos((sbx_bearing(a->pos, at) - sbx_bearing(a->pos, b->pos)) * RAD);
        if (along > 0.0 && along < leg)
            best = fmin(best, sqrt(fmax(d * d - along * along, 0.0)));
        best = fmin(best, sbx_dist_nm(b->pos, at));
        a = b;
    }
    return best;
}

/* The same for the first fix of the plan, which it may never have been near. From far away everything there is abeam: it
 * has passed that fix only when it is clearly nearer to what comes later, or would have to turn back for it. */
static int beyond_first(const fplan *p, size_t i, sbx_pt at)
{
    double d = sbx_dist_nm(at, p->v[i].fix.pos), out = course_out(p, i);
    return d < FAR_NM || (out >= 0.0 && fabs(sbx_angle(sbx_bearing(at, p->v[i].fix.pos), out)) > 110.0) || nearest_after(p, i, at) < 0.8 * d;
}

/* The first leg from `from` on whose fix it has not passed (or one before it that ends at no fix), at most `end`. */
static size_t not_passed(const fplan *p, size_t from, size_t end, sbx_pt at)
{
    size_t i = from;
    while (i < end) {
        size_t j = i;
        while (j < end && !stop(&p->v[j]))
            j++;
        if (j >= end || !beyond(p, j, at) || (p->v[j].ends < 0.0f && !beyond_first(p, j, at)))
            return i;
        for (i = j + 1u; i < end && fleg_is_hold(&p->v[i]) && fms_same_place(&p->v[i].fix, &p->v[j].fix);)
            i++;
    }
    return end;
}

/* Is it near the line of leg i, with room to meet it at 45 degrees or less before its fix? r: feet of its turn. */
static int near_line(const fplan *p, size_t i, sbx_pt at, double r)
{
    const fleg *l = &p->v[i];
    fseg g;
    double u, w, crs, room;
    if ((l->d.term != SBX_PT_TF && l->d.term != SBX_PT_CF) || !l->on_line || i == 0)
        return 0;
    memset(&g, 0, sizeof g);
    if (fpath_line(p, i, &g.p, &g.h) != 0)
        return 0;
    u = -fseg_where(&g, at, 0.0, &w, &crs); /* feet to go to the fix */
    room = fabs(w) + 1.5 * r;
    return fabs(w) < NEAR_NM * NM_FT && u > room && u < (double)l->nm * NM_FT + 1.0 * NM_FT;
}

static void join_at(const fplan *p, size_t i, int near, fjoin *j)
{
    const fleg *l = &p->v[i];
    j->leg = (int)i;
    j->crs = 0.0;
    j->how = near ? FHOW_PLAN : FHOW_DIRECT;
    if (near && l->d.turn != 0 && l->ends >= 0.0f) { /* the turn that is published is one from the leg before it */
        j->how = FHOW_COURSE;
        j->crs = (double)l->ends;
    }
}

/* The fixes of a plan as they lie around the place from where it goes on: miles in a plane with its centre there, in which
 * every way from there is a straight line. */
typedef struct {
    double x, y, d, b; /* east, north; how far, in which direction (degrees) */
    double off;        /* how far from there the leg to this fix is: 1e9, not known where it begins */
    double again;      /* and how near the legs behind this fix come there once more, in the direction in which it is flying */
} around_it;

/* How near a leg from a to b comes to the centre. */
static double leg_off(const around_it *a, const around_it *b)
{
    double x = b->x - a->x, y = b->y - a->y, l = x * x + y * y, t = l > 1e-6 ? clampd(-(a->x * x + a->y * y) / l, 0.0, 1.0) : 0.0;
    return hypot(a->x + t * x, a->y + t * y);
}

/* v[i] for the legs `from` to last - 1 that can be joined. */
static void look_around(const fplan *p, size_t from, size_t last, sbx_pt at, double hdg, around_it *v)
{
    around_it was;
    size_t i, next = last;
    int have = 0;
    double again = 1e9;
    memset(&was, 0, sizeof was);
    for (i = from; i > 0 && !have && !p->v[i - 1u].gap; i--)
        if (stop(&p->v[i - 1u])) {
            was.d = sbx_dist_nm(at, p->v[i - 1u].fix.pos);
            was.b = sbx_bearing(at, p->v[i - 1u].fix.pos);
            was.x = was.d * sin(was.b * RAD);
            was.y = was.d * cos(was.b * RAD);
            have = 1;
        }
    for (i = from; i < last; i++) {
        around_it *q = &v[i];
        if (i > from && p->v[i - 1u].gap)
            have = 0;
        if (!stop(&p->v[i]))
            continue;
        q->d = sbx_dist_nm(at, p->v[i].fix.pos);
        q->b = q->d > 0.05 ? sbx_bearing(at, p->v[i].fix.pos) : hdg;
        q->x = q->d * sin(q->b * RAD);
        q->y = q->d * cos(q->b * RAD);
        q->off = have ? leg_off(&was, q) : 1e9;
        was = *q;
        have = 1;
    }
    for (i = last; i-- > from;) {
        around_it *q = &v[i];
        if (!stop(&p->v[i]))
            continue;
        if (next < last && v[next].off < 1e8 && fabs(sbx_angle(hdg, atan2(v[next].x - q->x, v[next].y - q->y) / RAD)) < BACK)
            again = fmin(again, v[next].off);
        q->again = again;
        next = i;
    }
}

/* Would it fly past a part of the route twice when it goes to the fix of leg k from there: past a later fix on the way, or later
 * once more past where it is now? Not when it is on the way to that fix: that is how the route goes. */
static int twice(const fplan *p, size_t k, size_t last, const around_it *v)
{
    const around_it *q = &v[k];
    double x, y;
    size_t i;
    if (q->off < PAST_NM || q->d < PAST_NM)
        return 0;
    if (q->again < fmin(0.5 * q->d, fmin(0.7 * q->off, 2.0 * PAST_NM)))
        return 1;
    x = q->x / q->d;
    y = q->y / q->d;
    for (i = k + 1u; i < last; i++)
        if (stop(&p->v[i])) {
            double on = v[i].x * x + v[i].y * y;
            if (on > 1.0 && on < q->d - PAST_NM && fabs(v[i].x * y - v[i].y * x) < PAST_NM)
                return 1;
        }
    return 0;
}

/* The approach once more, from where that takes the least: before its final, so that it is established when that begins. */
static int approach_again(const fplan *p, sbx_pt at, double hdg, fjoin *j)
{
    size_t i, k, last = p->faf < p->n ? p->faf : p->n;
    double best = 1e18;
    int best_class = 4;
    around_it v[FMS_LEGS_MAX];
    if (p->n > FMS_LEGS_MAX)
        return -1;
    look_around(p, p->app_at, last, at, hdg, v);
    for (i = p->app_at; i < last; i++) {
        double out = course_out(p, i), b, x;
        int class;
        if (!stop(&p->v[i]) || p->v[i].put || p->v[i].sec != FSEC_APPROACH)
            continue;
        class = twice(p, i, last, v);
        b = v[i].b;
        x = v[i].d + fabs(sbx_angle(hdg, b)) * 0.03;
        if (out >= 0.0)
            x += fmax(fabs(sbx_angle(b, out)) - CONE, 0.0) * 0.2;
        for (k = i + 1u; k <= p->faf && k < p->n; k++)
            x += (double)p->v[k].nm;
        if (class < best_class || (class == best_class && x < best)) {
            best = x;
            best_class = class;
            join_at(p, i, 0, j);
        }
    }
    if (best > 1e17 && p->faf < p->n && stop(&p->v[p->faf])) {
        join_at(p, p->faf, 0, j);
        best = 0.0;
    }
    return best < 1e17 ? 0 : -1;
}

int fms_ahead_of(const fplan *p, size_t from, sbx_pt at, double hdg, double r, int how, fjoin *j)
{
    int around = (how & FAHEAD_AROUND) != 0, best_class = 4;
    size_t end = around ? p->n : p->missed_at < p->n ? p->missed_at : p->n, last, k, first = p->n;
    double best = 1e18, skipped = 0.0, there = 0.0;
    around_it v[FMS_LEGS_MAX];
    memset(j, 0, sizeof *j);
    if (p->n == 0 || p->n > FMS_LEGS_MAX)
        return -1;
    k = not_passed(p, from, end, at);
    last = !around && p->faf < p->n && k <= p->faf ? p->faf + 1u : end;
    look_around(p, k, last, at, hdg, v);
    for (; k < last; k++) {
        const fleg *l = &p->v[k];
        double b, d, rel, cut = 0.0, out, x, turned;
        int near, class = 0;
        if (first < p->n)
            skipped += (double)l->nm;
        if (!stop(l))
            continue;
        d = v[k].d;
        if (first == p->n) {
            first = k;
            there = 2.0 * d + 2.0 * PI * r / NM_FT;
        } else if (skipped > there) /* leaving out more than the way to the first one and back is worth no turn */
            break;
        else if (beyond(p, k, at))
            continue;
        b = v[k].b;
        rel = fabs(sbx_angle(hdg, b));
        near = near_line(p, k, at, r);
        if (!around && p->faf < p->n && k > p->faf && !near) /* the final from the side: not any more */
            continue;
        if (!(how & FAHEAD_FIRST))
            class = 2 * twice(p, k, last, v) + (rel > BACK);
        if (class >= best_class && (class & 1)) /* behind it: only the first of those, and only when none is ahead */
            continue;
        if (class > best_class)
            continue;
        out = course_out(p, k);
        if (l->ends >= 0.0f) {
            cut = fabs(sbx_angle((double)l->ends, b));
            if (out >= 0.0)
                cut = fmin(cut, fabs(sbx_angle(out, b)));
        }
        if (near)
            cut = 0.0;
        /* What is left out costs its miles: a long way round is flown, not cut short. A sharp turn costs too, but never
         * more than the way there and back: that is all that leaving the fix out can save. */
        x = skipped + fmin(fmax(cut - CONE, 0.0) * fmax(1.0, d / 40.0), 2.0 * d);
        turned = hypot(d * NM_FT * cos(rel * RAD), d * NM_FT * sin(rel * RAD) - r);
        if (turned < r * 0.98 && k + 1u < last) /* inside the turn to it: that would be a circle */
            x += 2.0 * PI * r / NM_FT;
        x += rel * RAD * r / NM_FT * 0.25;
        if (class < best_class || x < best) {
            best = x;
            best_class = class;
            join_at(p, k, near, j);
        }
    }
    if (best < 1e17)
        return 0;
    if (!around && p->app_at < p->n)
        return approach_again(p, at, hdg, j);
    return -1;
}

/* ---- the aircraft and its plan ------------------------------------------------------------ */

/* The leg it flies is what it was told instead of its plan, or nothing leads on from there: a hold it is in, a heading, an arc. */
int fms_told_leg(const ac *c)
{
    const fmsstate *f = &c->fms;
    const fleg *l;
    if (c->plan == NULL || f->leg < 0 || (size_t)f->leg >= c->plan->n)
        return 0;
    l = &c->plan->v[f->leg];
    return fleg_open(l) || l->gap == FGAP_TOLD || (fleg_is_hold(l) && f->hold_n > 0);
}

/* The course it is on: in a turn the one it turns to. In circles or a hold its heading says nothing: the one it had before them, or
 * the course to the fix of the hold. leg: the one it flies or flew, NULL: none. */
static double course_flown(const ac *c, const fleg *leg)
{
    double hdg = air_way(c), to = air_drift(c, c->want);
    if (c->nav == NAV_FMS && leg != NULL) {
        if (fleg_is_hold(leg) && c->fms.hold_n > 0 && leg->crs_true >= 0.0f)
            return (double)leg->crs_true;
        if (c->man != MAN_NONE && fleg_ends_at_fix(leg) && sbx_dist_nm(c->pub.pos, leg->fix.pos) > 0.3)
            return sbx_bearing(c->pub.pos, leg->fix.pos);
    }
    if (c->nav == NAV_HEADING && (c->man != MAN_NONE || fabs(sbx_angle(to, hdg)) <= 90.0))
        hdg = to;
    return hdg;
}

int fms_choose(const sbx_sim *s, const ac *c, const fplan *p, size_t from, int begun, fjoin *j, int *stays)
{
    const fmsstate *f = &c->fms;
    double r = fms_cond(c, air_tas(c)).r;
    double hdg = course_flown(c, c->plan != NULL && f->leg >= 0 && (size_t)f->leg < c->plan->n ? &c->plan->v[f->leg] : NULL);
    size_t end = p->app_at, i;
    *stays = 0;
    memset(j, 0, sizeof *j);
    if (from < p->n && begun) {
        if (fms_told_leg(c))
            from++;
        else if (c->nav == NAV_FMS && c->man == MAN_NONE) {
            j->leg = f->leg;
            j->how = -1;
            *stays = 1;
            return 0;
        } else if (fleg_is_hold(&p->v[from])) { /* it was on its way to it */
            j->leg = f->leg;
            return 0;
        }
    }
    if (fms_ahead_of(p, from, c->pub.pos, hdg, r, f->around ? FAHEAD_AROUND : 0, j) == 0)
        return 0;
    if (f->around && p->app_at < p->n && fms_elsewhere(s, c, p))
        return approach_again(p, c->pub.pos, hdg, j);
    if (end < p->n || f->around || p->n == 0)
        return -1;
    if (fms_elsewhere(s, c, p)) { /* the airport itself */
        join_at(p, p->n - 1u, 0, j);
        return p->there.kind != 0 && stop(&p->v[p->n - 1u]) && fms_same_place(&p->there, &p->v[p->n - 1u].fix) ? 0 : -1;
    }
    /* the end of its arrival, where it waits for an approach: unless it is there */
    for (i = p->n; i-- > 0 && !stop(&p->v[i]);)
        ;
    if (i >= p->n || p->arr[0] == '\0' || !sim_have(s) || (c->nav == NAV_FMS && c->plan->n > 0 && (size_t)f->leg < c->plan->n && fleg_is_hold(&c->plan->v[f->leg])))
        return -1;
    join_at(p, i, 0, j);
    return 0;
}

/* The same without what was told instead of the plan: d has the plan then, if anything had to be taken out (*out). */
static int pick(const sbx_sim *s, const ac *c, fdraft *d, int *out, fjoin *j, int *stays)
{
    const fplan *p = c->plan;
    size_t leg = c->fms.leg > 0 ? (size_t)c->fms.leg : 0, i, k = leg;
    int begun = 1;
    fplan t;
    *out = 0;
    fdraft_init(d, NULL);
    for (i = leg; i < p->n && !(p->v[i].put & FPUT_HERE); i++)
        ;
    if (i >= p->n) {
        if (fms_choose(s, c, p, leg, 1, j, stays) != 0)
            return -1;
        for (i = (size_t)j->leg; i < leg && !p->v[i].put; i++)
            ;
        if (i >= leg)
            return 0;
    }
    /* legs go: also those behind it, when it begins its approach again */
    fdraft_init(d, p);
    *out = 1;
    for (i = leg; !d->err && i < d->n;) {
        if (!(d->v[i].put & FPUT_HERE)) {
            i++;
            continue;
        }
        begun = begun && i != leg;
        fdraft_undo(d, i);
    }
    if (d->err || d->n == 0)
        return -1;
    t = d->h;
    t.v = d->v;
    t.n = d->n;
    fplan_finish(&t);
    if (fms_choose(s, c, &t, k, begun, j, stays) != 0)
        return -1;
    for (i = k; i-- > (size_t)j->leg;)
        if (d->v[i].put)
            fdraft_undo(d, i);
    return d->err || d->n == 0 || (size_t)j->leg >= d->n ? -1 : 0;
}

static void named_leg(const fleg *v, size_t n, int leg, char out[12])
{
    size_t i = (size_t)leg;
    char z[16];
    out[0] = '\0';
    while (i < n && !fleg_ends_at_fix(&v[i]))
        i++;
    if (i < n) {
        fleg_name(&v[i], z, sizeof z);
        copy_str(out, 12, z);
    }
}

int fms_would_join(const sbx_sim *s, const ac *c, char out[12])
{
    fdraft d;
    fjoin j;
    int stays, other;
    out[0] = '\0';
    if (c->plan == NULL || c->plan->n == 0)
        return 0;
    if (pick(s, c, &d, &other, &j, &stays) == 0)
        named_leg(other ? d.v : c->plan->v, other ? d.n : c->plan->n, j.leg, out);
    fdraft_free(&d);
    return out[0] != '\0';
}

/* Its altitudes were its own before it was led away: they are again. */
static void again_filed(sbx_sim *s, ac *c)
{
    if (c->fms.filed != FFILED_NO && (c->fms.vnav == VNAV_OFF || (c->fms.vnav == VNAV_VIA && c->fms.filed == FFILED_DOWN)))
        fms_filed(s, c);
}

/* It was cleared for the approach that it flies to again: down when that leads down. */
static void still_cleared(ac *c)
{
    fmsstate *f = &c->fms;
    if (f->cleared != 1 || f->vnav == VNAV_GLIDE || f->around || c->plan->app_at >= c->plan->n)
        return;
    f->vnav = VNAV_GLIDE;
    f->level = c->hold_alt;
}

int fms_on_course(sbx_sim *s, ac *c, char joins[12])
{
    fmsstate *f = &c->fms;
    fdraft d;
    fjoin j;
    fplan *p = c->plan;
    int stays, other, final = on_final(c);
    if (p == NULL || p->n == 0)
        return -1;
    if (pick(s, c, &d, &other, &j, &stays) != 0 || (other && (p = fdraft_plan(s, &d)) == NULL)) {
        fdraft_free(&d);
        return -1;
    }
    named_leg(p->v, p->n, j.leg, joins);
    f->circle = 0;
    f->offset_ft = 0.0;
    if (final) /* what the runway's final has made of it */
        f->tan_gp = 0.0;
    if (stays) {
        c->told_hdg = 0;
        if (p != c->plan)
            fms_take(s, c, p, j.leg, -1, 0.0, 1);
        again_filed(s, c);
        return 0;
    }
    if (f->around && (size_t)j.leg < p->missed_at) {
        f->around = 0;
        f->told &= ~FTOLD_MISSED;
    }
    if ((size_t)j.leg <= p->faf)
        f->told &= ~FTOLD_ESTABLISHED;
    fms_take(s, c, p, j.leg, j.how, j.crs, 1);
    still_cleared(c);
    again_filed(s, c);
    fms_goal(s, c);
    return 0;
}

static int nothing_ahead(sbx_sim *s, const ac *c, fms_answer *a)
{
    const fplan *p = c->plan;
    int waits = p->arr[0] != '\0' && !fms_elsewhere(s, c, p) && p->app_at >= p->n;
    return fms_refuse(s, a, "%s", waits ? TL(s->cfg.lang, sweatbox_fms_needs_approach) : TL(s->cfg.lang, sweatbox_fms_plan_over));
}

int fms_rejoin(sbx_sim *s, ac *c, const char *fix, fms_answer *a)
{
    if (fms_flying(s, c, a) != 0 || fms_has_plan(s, c, a) != 0)
        return -1;
    if (fix != NULL && fix[0] != '\0') {
        int k = fms_find(c, fix);
        fjoin j;
        if (k < 0)
            return fms_refuse(s, a, TL(s->cfg.lang, sweatbox_fms_not_in_plan), fix);
        join_at(c->plan, (size_t)k, near_line(c->plan, (size_t)k, c->pub.pos, fms_cond(c, air_tas(c)).r), &j);
        c->fms.circle = 0;
        c->fms.offset_ft = 0.0;
        if (c->fms.around && (size_t)k < c->plan->missed_at)
            c->fms.around = 0;
        named_leg(c->plan->v, c->plan->n, k, a->joins);
        fms_take(s, c, c->plan, j.leg, j.how, j.crs, 1);
        again_filed(s, c);
        return 0;
    }
    if (fms_on_course(s, c, a->joins) != 0)
        return nothing_ahead(s, c, a);
    return 0;
}

/* The altitude it keeps when nothing leads it down any more. */
double fms_settled(const ac *c)
{
    double keep = floor(c->pub.alt_ft / 100.0 + 0.5) * 100.0, level = c->fms.level;
    if (level > c->pub.alt_ft + 50.0 && (c->fms.given || c->pub.vs_fpm > 200.0)) /* on its way up to what it was told */
        return level;
    return level > 0.0 && c->pub.alt_ft > level ? level : keep;
}

/* Every step while something else than its plan flies it: what it passes abeam is behind it. */
void fms_abeam(ac *c)
{
    fmsstate *f = &c->fms;
    const fplan *p = c->plan;
    size_t end, i, from;
    if (p == NULL || c->nav == NAV_FMS || c->pub.on_ground || on_final(c) || f->leg < 0 || (size_t)f->leg >= p->n)
        return;
    if (f->vnav == VNAV_GLIDE && !f->around && (c->nav == NAV_HEADING || c->nav == NAV_DIRECT)) { /* it stays as low as it was led */
        c->hold_alt = fms_settled(c);
        f->vnav = VNAV_OFF;
    }
    if (f->join) /* on its way to a course: the leg is the one it was told */
        return;
    if (fleg_is_hold(&p->v[f->leg]) && f->hold_n > 0) { /* it was in it */
        f->hold_n = f->hold_out = 0;
        if (f->leg + 1 < (int)p->n)
            f->leg++;
    }
    end = f->around ? p->n : p->faf < p->n ? p->faf : p->n;
    from = (size_t)f->leg;
    if (from >= end)
        return;
    i = not_passed(p, from, end, c->pub.pos);
    if (i == from)
        return;
    for (; from < i; from++)
        fms_passed(c, from);
    f->leg = (int)i;
    fms_no_way(f);
    f->over_ft = 0.0;
}

/* ---- places in front of the plan -------------------------------------------------------------- */

/* The legs of pts into d, where the plan then goes on from the last of them: the leg that ends there too, or the next one ahead
 * of it from leg `from` on (on == FDCT_ON), or nothing (FDCT_ONLY). hdg: how it comes to the last one. The first of them is leg
 * *first then, and *join the one that follows, -1: none. What of the plan it passes over stays in front of them. */
void fms_put_in(const sbx_sim *s, const ac *c, fdraft *d, size_t from, fdraft *pts, int on, double hdg, size_t *first, int *join)
{
    const fleg *end = &pts->v[pts->n - 1u];
    size_t i, at = from, n = pts->n;
    int same = 0;
    fplan t = d->h;
    fjoin j;
    *join = -1;
    if (d->err || pts->err)
        return;
    t.v = d->v;
    t.n = d->n;
    if (t.n > 0)
        fplan_finish(&t);
    if (on == FDCT_ON && fleg_ends_at_fix(end))
        for (i = from; i < t.n && !same; i++)
            if (stop(&t.v[i]) && (t.v[i].sec != FSEC_MISSED || c->fms.around) && fms_same_place(&t.v[i].fix, &end->fix)) {
                same = 1;
                at = i;
                *join = (int)i;
                n--;
            }
    if (!same && on == FDCT_ON && t.n > from && fleg_ends_at_fix(end) &&
        fms_ahead_of(&t, from, end->fix.pos, hdg, fms_cond(c, air_tas(c)).r, c->fms.around ? FAHEAD_AROUND : 0, &j) == 0) {
        *join = j.leg;
        at = (size_t)j.leg;
        for (i = from; i-- > at;) /* the approach once more: without what was put into it */
            if (d->v[i].put)
                fdraft_undo(d, i);
        if (j.how == FHOW_DIRECT && d->v[at].d.term == SBX_PT_CF)
            d->v[at].d.term = SBX_PT_TF;
        d->v[at].d.turn = 0;
    }
    if (!same && *join < 0 && on == FDCT_ON && !c->fms.around && d->n > 0) { /* all of it is behind: at its end */
        t = d->h;
        t.v = d->v;
        t.n = d->n;
        fplan_finish(&t);
        at = t.app_at < t.missed_at ? t.app_at : t.missed_at;
        if (at < from)
            at = from;
    }
    (void)s;
    if (*join >= 0 && n > 0 && (d->v[at].d.term == SBX_PT_DF || d->v[at].d.term == SBX_PT_IF || d->v[at].d.term == SBX_PT_RF || d->v[at].d.term == SBX_PT_AF))
        d->v[at].d.term = SBX_PT_TF;
    for (i = 0; i < n; i++) {
        fleg *z = fdraft_add(d, at + i);
        if (z == NULL)
            return;
        *z = pts->v[i];
        z->put = on == FDCT_ONLY ? FPUT_HERE : FPUT_PLACE;
        z->gap = i + 1u < n || *join >= 0 ? FGAP_NONE : on == FDCT_ONLY || d->n == n ? FGAP_TOLD : FGAP_UNKNOWN;
    }
    *first = at;
    if (*join >= 0)
        *join += (int)n;
}

static int no_room(sbx_sim *s, const fdraft *d, fms_answer *a)
{
    return fms_refuse(s, a, "%s", d->err == 2 ? TL(s->cfg.lang, sweatbox_fms_too_long) : TL(s->cfg.lang, sweatbox_fms_no_memory));
}

int fms_direct_over(sbx_sim *s, ac *c, const char *const *fix, size_t n, double course, int then, fms_answer *a)
{
    text_lang l = s->cfg.lang;
    fdraft d, pts;
    fplan *p;
    size_t i, from, first = 0;
    int join = -1;
    double crs = -1.0, hdg = air_way(c);
    sbx_pt was = c->pub.pos;
    if (fms_flying(s, c, a) != 0)
        return -1;
    if (n == 0 || n > FDCT_MOST)
        return n == 0 ? fms_refuse(s, a, "%s", TL(l, sweatbox_fms_which_fix)) : fms_refuse(s, a, TL(l, sweatbox_fms_too_many_fixes), (unsigned)FDCT_MOST);
    fdraft_init(&pts, NULL);
    for (i = 0; i < n; i++) {
        sbx_nav_pt q;
        fleg *z;
        int k = fms_find(c, fix[i]);
        if (fms_place(s, c, fix[i], &q, a) != 0) {
            fdraft_free(&pts);
            return -1;
        }
        if (sbx_dist_nm(was, q.pos) > 3000.0) {
            fdraft_free(&pts);
            return fms_refuse(s, a, TL(l, sweatbox_fms_too_far), q.id[0] != '\0' ? q.id : q.name);
        }
        z = fdraft_add(&pts, pts.n);
        if (z == NULL)
            break;
        *z = fleg_to(&q, i > 0 ? SBX_PT_TF : SBX_PT_DF, FSEC_ENROUTE, "");
        if (k >= c->fms.leg && c->plan != NULL) { /* with what is published there */
            const fleg *old = &c->plan->v[k];
            z->d.alt = old->d.alt;
            z->d.alt1 = old->d.alt1;
            z->d.alt2 = old->d.alt2;
            z->d.spd = old->d.spd;
            z->d.kt = old->d.kt;
            z->told_alt = old->told_alt;
            z->told_spd = old->told_spd;
        }
        if (sbx_dist_nm(was, q.pos) > 0.05)
            hdg = sbx_bearing(was, q.pos);
        if (i == 0 && course >= 0.0)
            hdg = crs = fms_course_at(s, &q, course);
        was = q.pos;
    }
    fdraft_init(&d, c->plan);
    if (c->plan == NULL) {
        copy_str(d.h.arr, sizeof d.h.arr, strlen(s->f->apt.icao) < sizeof d.h.arr ? s->f->apt.icao : "");
        d.h.var = (float)fms_var(s);
    }
    from = c->plan != NULL ? (size_t)clampd(c->fms.leg, 0.0, (double)d.n) : 0;
    if (!d.err && c->fms.chosen > 0 && c->fms.put_n > 0 && c->fms.leg < c->fms.put) { /* these places instead of those before */
        fdraft_cut(&d, (size_t)(c->fms.put - c->fms.put_n), (size_t)c->fms.put);
        from = (size_t)c->fms.chosen - 1u;
    } else if (from < d.n && fms_told_leg(c)) { /* what it was told before this is over */
        if (d.v[from].put)
            fdraft_undo(&d, from);
        else
            from++;
    }
    if (d.n + n + 4u > FMS_LEGS_MAX && from > 8u) { /* what it has flown long ago makes room */
        fdraft_cut(&d, 0, from - 4u);
        from = 4;
    }
    if (!d.err && !pts.err)
        fms_put_in(s, c, &d, from, &pts, then, hdg, &first, &join);
    if (pts.err)
        d.err = pts.err;
    fdraft_free(&pts);
    p = fdraft_plan(s, &d);
    if (p == NULL)
        return no_room(s, &d, a);
    if (c->fms.around && first < p->missed_at)
        c->fms.around = 0;
    if (join < 0 && c->fms.cleared != 0) { /* the approach does not follow any more */
        if (c->fms.vnav == VNAV_GLIDE) {
            c->hold_alt = fms_settled(c);
            c->fms.vnav = VNAV_OFF;
        }
        c->fms.cleared = 0;
        c->fms.tan_gp = 0.0;
    }
    fms_take(s, c, p, (int)first, crs >= 0.0 ? FHOW_COURSE : FHOW_DIRECT, crs >= 0.0 ? crs : 0.0, 1);
    if (join >= 0) {
        named_leg(p->v, p->n, join, a->joins);
        if (then == FDCT_ON && (size_t)join == first + n) {
            c->fms.put = join;
            c->fms.put_n = (int)n;
            c->fms.chosen = (int)from + 1;
        } else
            c->fms.put = join + 1;
    } else {
        c->fms.put = (int)(first + n);
        c->fms.put_n = (int)n;
        c->fms.chosen = (int)from + 1;
    }
    again_filed(s, c);
    return 0;
}

int fms_direct_to(sbx_sim *s, ac *c, const char *const *fix, size_t n, int then, fms_answer *a)
{
    if (n == 1u && then == FDCT_ON)
        return fms_direct(s, c, fix[0], -1.0, a);
    return fms_direct_over(s, c, fix, n, -1.0, then, a);
}

/* ---- as it was filed ------------------------------------------------------------------------------ */

int fms_as_filed(sbx_sim *s, ac *c, fms_answer *a)
{
    fmsstate *f = &c->fms;
    if (fms_has_plan(s, c, a) != 0)
        return -1;
    if (!c->pub.on_ground) {
        if (fms_flying(s, c, a) != 0)
            return -1;
        if (fms_on_course(s, c, a->joins) != 0)
            return nothing_ahead(s, c, a);
    } else {
        c->dep_hdg = c->dep_alt = -1.0;
        c->told_hdg = 0;
        named_leg(c->plan->v, c->plan->n, 0, a->joins);
    }
    fms_normal_speed(c);
    fms_rate(c, FALT_NORMAL, 0.0);
    if (c->pub.cruise_ft <= 0) {
        fms_note(a, "%s", TL(s->cfg.lang, sweatbox_fms_no_level));
        return 0;
    }
    f->unable = 0;
    if (c->pub.on_ground) {
        f->filed = FFILED_UP;
        return 0;
    }
    fms_filed(s, c);
    return 0;
}

/* Its altitudes are its own from now on. */
void fms_filed(sbx_sim *s, ac *c)
{
    fmsstate *f = &c->fms;
    const fplan *p = c->plan;
    size_t i = f->leg > 0 ? (size_t)f->leg : 0, end = p->missed_at < p->n ? p->missed_at : p->n;
    double alt = c->pub.alt_ft, level = c->pub.cruise_ft;
    f->filed = FFILED_UP;
    if (f->around || f->cleared == 1)
        return; /* those altitudes are published */
    /* near its destination it does not climb to its level once more */
    if (i < p->n && level > alt && !fms_climbing(&p->v[i]) &&
        (p->v[i].sec >= FSEC_STAR || (!fms_elsewhere(s, c, p) && end > i && fms_ahead(c, end - 1u) < 150.0 * NM_FT)))
        level = fmax(alt, fmin(c->hold_alt, level));
    c->hold_alt = f->level = level;
    f->top = 0.0;
    f->vnav = VNAV_VIA;
    fms_down_in_time(s, c);
    fms_goal(s, c);
}

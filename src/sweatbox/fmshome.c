/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Back to the airport of the session, wherever a flight was to go: straight there, or to where an approach begins, and
 * there it waits until somebody clears it. */
#include <math.h>
#include <string.h>

#include "sweatbox/fms.h"
#include "text/sweatbox.h"

/* ---- another destination ------------------------------------------------------------------------- */

void fms_uncleared(ac *c)
{
    if (c->fms.vnav == VNAV_GLIDE && !c->fms.around) {
        c->hold_alt = fms_settled(c);
        c->fms.vnav = VNAV_OFF;
    }
    c->fms.cleared = c->fms.circle = 0;
    c->fms.tan_gp = 0.0;
}

void fdest_keep_approach(fdraft *d, const fplan *was)
{
    size_t i;
    if (d->n > 0)
        d->v[d->n - 1u].gap = FGAP_UNKNOWN;
    for (i = was->app_at; i < was->n && !d->err; i++) {
        fleg *z = fdraft_add(d, d->n);
        if (z != NULL)
            *z = was->v[i];
    }
    copy_str(d->h.app, sizeof d->h.app, was->app);
    copy_str(d->h.app_trans, sizeof d->h.app_trans, was->app_trans);
    copy_str(d->h.rwy_arr, sizeof d->h.rwy_arr, was->rwy_arr);
    d->h.app_type = was->app_type;
    d->h.rwy = was->rwy;
}

/* The approach in its plan is one of the session's airport, and still ahead of it. */
static int approach_ahead(const sbx_sim *s, const ac *c)
{
    const fplan *p = c->plan;
    return p != NULL && p->arr[0] != '\0' && !fms_elsewhere(s, p) && p->app_at < p->n && (size_t)c->fms.leg < p->app_at && !c->fms.around;
}

static int no_room(sbx_sim *s, const fdraft *d, fms_answer *a)
{
    return fms_refuse(s, a, "%s", d->err == 2 ? TL(s->cfg.lang, sweatbox_fms_too_long) : TL(s->cfg.lang, sweatbox_fms_no_memory));
}

int fms_home_over(sbx_sim *s, ac *c, const char *const *fix, size_t n, fms_answer *a)
{
    text_lang l = s->cfg.lang;
    fdraft d;
    fplan *p;
    size_t i;
    int filed = c->fms.filed;
    if (fms_flying(s, c, a) != 0)
        return -1;
    if (!s->have_apt)
        return fms_refuse(s, a, "%s", TL(l, sweatbox_refused_no_airport));
    if (n > FDCT_MOST)
        return fms_refuse(s, a, TL(l, sweatbox_fms_too_many_fixes), (unsigned)FDCT_MOST);
    fdraft_init(&d, NULL);
    d.h.var = (float)fms_var(s);
    if (c->plan != NULL)
        copy_str(d.h.dep, sizeof d.h.dep, c->plan->dep);
    fdest_goes_to(s, &d, s->apt.icao);
    for (i = 0; i <= n && !d.err; i++) {
        sbx_nav_pt q = d.h.there;
        fleg *z;
        if (i < n && fms_place(s, c, fix[i], &q, a) != 0) {
            fdraft_free(&d);
            return -1;
        }
        z = fdraft_add(&d, d.n);
        if (z != NULL)
            *z = fleg_to(&q, i > 0 ? SBX_PT_TF : SBX_PT_DF, FSEC_ENROUTE, "");
    }
    if (!d.err && approach_ahead(s, c)) /* the approach that it expects is still the one */
        fdest_keep_approach(&d, c->plan);
    p = fdraft_plan(s, &d);
    if (p == NULL)
        return no_room(s, &d, a);
    fms_uncleared(c);
    c->fms.around = 0;
    fms_take(s, c, p, 0, FHOW_DIRECT, 0.0, 1);
    c->fms.put = (int)n + 1;
    if (filed != FFILED_NO)
        fms_filed(s, c);
    return 0;
}

/* ---- to where an approach begins ------------------------------------------------------------------ */

/* A sensible altitude to wait at over a place near the airport: what it keeps of its own, within what is published there or, where
 * nothing is, between 3000 feet above the airport and what is usual so far from it. No lower than it needs to be: the approach leads
 * down when it is cleared. */
static double wait_altitude(const sbx_sim *s, const ac *c, const fleg *at)
{
    double field = sim_field(s), nm = sbx_dist_nm(at->fix.pos, s->g.pl.o), alt = c->pub.alt_ft;
    double low = ceil((field + 3000.0) / 1000.0) * 1000.0, high = ceil((field + 3000.0 + 250.0 * nm) / 1000.0) * 1000.0, own;
    switch (at->d.alt) {
    case SBX_ALT_AT: low = high = (double)at->d.alt1; break;
    case SBX_ALT_ABOVE:
        low = (double)at->d.alt1;
        high = fmax(high, low);
        break;
    case SBX_ALT_BELOW:
        high = (double)at->d.alt1;
        low = fmin(low, high);
        break;
    case SBX_ALT_BETWEEN:
        high = (double)at->d.alt1;
        low = (double)at->d.alt2;
        break;
    default: break;
    }
    own = ceil((alt - 100.0) / 1000.0) * 1000.0; /* where its climb can stop */
    if (c->hold_alt < alt + 100.0 && c->hold_alt > field + 1000.0)
        own = c->hold_alt;
    return clampd(own, low, fmax(low, high));
}

/* Along its new plan, down in time or up at once. */
static void home_altitude(sbx_sim *s, ac *c)
{
    double level = fmin(ceil((c->pub.alt_ft - 100.0) / 1000.0) * 1000.0, fmax(c->hold_alt, c->pub.alt_ft)), alt = wait_altitude(s, c, &c->plan->v[0]);
    fms_told_altitude(c, alt);
    if (alt < c->pub.alt_ft - 100.0) {
        c->fms.level = fmax(level, c->pub.alt_ft);
        c->fms.vnav = VNAV_VIA;
    }
}

int fms_home(sbx_sim *s, ac *c, const char *name, const char *from, fms_answer *a)
{
    fdraft d;
    fplan *p;
    size_t at;
    char dep[5] = "";
    if (fms_flying(s, c, a) != 0)
        return -1;
    fms_uncleared(c);
    if (name == NULL) { /* nothing is known but where the airport is */
        c->fms.filed = FFILED_NO;
        if (fms_home_over(s, c, NULL, 0, a) != 0)
            return -1;
    } else {
        if (c->plan != NULL)
            copy_str(dep, sizeof dep, c->plan->dep);
        fplan_drop(c->plan); /* all of the old one: nothing leads from there to here */
        c->plan = NULL;
        c->fms.leg = c->fms.around = 0;
        if (fapp_load(s, c, name, from, 0, s->apt.icao, a) != 0)
            return -1;
        /* It waits where that begins: its first leg is only the way there, and nothing says yet that it goes on. */
        fdraft_init(&d, c->plan);
        copy_str(d.h.dep, sizeof d.h.dep, dep);
        for (at = 0; !d.err && at < d.n && (!fleg_ends_at_fix(&d.v[at]) || fleg_is_hold(&d.v[at])); at++) {
        }
        if (!d.err && at < d.n) {
            fdraft_cut(&d, 0, at);
            d.v[0].sec = FSEC_ENROUTE;
            d.v[0].gap = FGAP_UNKNOWN;
            d.v[0].d.term = SBX_PT_DF;
            d.v[0].d.flags |= SBX_NL_IF;
        }
        p = fdraft_plan(s, &d);
        if (p == NULL)
            return no_room(s, &d, a);
        fms_take(s, c, p, 0, FHOW_DIRECT, 0.0, 1);
        c->fms.around = 0;
    }
    c->fms.told = 0;
    c->fms.unable = 0;
    c->dep_alt = -1.0;
    c->pub.st = SBX_ST_FLYING;
    fms_normal_speed(c);
    home_altitude(s, c);
    fleg_name(&c->plan->v[0], a->joins, sizeof a->joins);
    return 0;
}

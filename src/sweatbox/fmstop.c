/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* How high a departure climbs by itself: to the top altitude of its SID. An altitude that an operator gives the aircraft comes
 * first. Else it is the one set for that SID (`topalt`, or the scenario), else where the path of the SID ends "at" or "at or
 * below" an altitude, else the airport's initial climb. The limits at the fixes on the way are fmsvert.c's; nothing but an operator
 * takes it higher. */
#include <math.h>
#include <string.h>

#include "sweatbox/fms.h"

static size_t find(const sbx_sim *s, const char *apt, const char *stem)
{
    size_t i;
    for (i = 0; i < s->st.ntop; i++)
        if (strcmp(s->st.top[i].apt, apt) == 0 && strcmp(s->st.top[i].sid, stem) == 0)
            break;
    return i;
}

int fms_top_set(const sbx_sim *s, const char *apt, const char *sid)
{
    char stem[SBX_SID_STEM + 1];
    size_t i;
    sbx_sid_stem(sid, stem);
    i = find(s, apt, stem);
    return i < s->st.ntop ? s->st.top[i].ft : -1;
}

int fms_set_top(sbx_sim *s, const char *apt, const char *sid, int ft)
{
    char stem[SBX_SID_STEM + 1];
    size_t i, k;
    unsigned at = s->at;
    sbx_sid_stem(sid, stem);
    i = find(s, apt, stem);
    if (i == s->st.ntop) {
        if (ft < 0)
            return 0;
        if (i == SBX_TOPS_MAX || stem[0] == '\0' || strlen(apt) >= sizeof s->st.top[i].apt)
            return -1;
        for (i = 0; i < s->st.ntop && (strcmp(s->st.top[i].apt, apt) < 0 || (strcmp(s->st.top[i].apt, apt) == 0 && strcmp(s->st.top[i].sid, stem) < 0)); i++)
            ; /* in the order of their names */
        memmove(&s->st.top[i + 1u], &s->st.top[i], (s->st.ntop - i) * sizeof s->st.top[0]);
        s->st.ntop++;
        memset(&s->st.top[i], 0, sizeof s->st.top[i]);
        copy_str(s->st.top[i].apt, sizeof s->st.top[i].apt, apt);
        copy_str(s->st.top[i].sid, sizeof s->st.top[i].sid, stem);
    }
    if (ft < 0) {
        s->st.ntop--;
        memmove(&s->st.top[i], &s->st.top[i + 1u], (s->st.ntop - i) * sizeof s->st.top[0]);
    } else
        s->st.top[i].ft = ft;
    for (k = 0; k < s->st.n; k++) {
        ac *c = &s->st.a[k];
        sim_about(s, c);
        fms_follow_top(s, c);
        if (c->pub.sid_top_by != FTOP_NONE)
            ac_refresh(s, c); /* people see it at once, also while time stands still */
    }
    sim_about_slot(s, at);
    return 0;
}

/* Where that leg leaves an aircraft that has no other altitude; -1: nothing is said, -2: it goes on with vectors. */
static int ends_at(const sbx_nav_leg *d, int open)
{
    if (d->alt == SBX_ALT_NONE && open)
        return -2;
    if (d->term == SBX_PT_CA || d->term == SBX_PT_VA || d->term == SBX_PT_FA || d->term == SBX_PT_HA)
        return -1; /* that altitude is where the leg ends */
    return d->alt == SBX_ALT_AT || d->alt == SBX_ALT_BELOW || d->alt == SBX_ALT_BETWEEN ? (int)d->alt1 : -1;
}

static int coded_top(const fplan *p, size_t *leg) /* leg: that has it */
{
    size_t i = 0;
    int ft = -1;
    while (i < p->n && p->v[i].sec == FSEC_SID)
        i++;
    while (i > 0 && (ft = ends_at(&p->v[i - 1u].d, fleg_open(&p->v[i - 1u]))) == -2)
        i--;
    *leg = i > 0 ? i - 1u : 0;
    return ft > 0 ? ft : -1;
}

/* The airport that its departure is of. */
static const char *departs_from(const sbx_sim *s, const ac *c)
{
    const fplan *p = c->plan;
    return p->dep[0] != '\0' ? p->dep : s->nfield > 1u && c->pub.dep[0] != '\0' ? c->pub.dep : s->f->apt.icao;
}

void fms_over_top(sbx_sim *s, ac *c, double alt)
{
    fplan *p = c->plan;
    fdraft d;
    sbx_nav_leg *l;
    size_t leg;
    int top, set;
    if (p == NULL || p->sid[0] == '\0' || (top = coded_top(p, &leg)) < 0 || alt <= top || (int)leg < c->fms.leg || p->v[leg].told_alt)
        return;
    set = fms_top_set(s, departs_from(s, c), p->sid);
    if (set >= 0 && set != top) /* then the end of the path is a restriction like others */
        return;
    fdraft_init(&d, p);
    if (d.err) {
        fdraft_free(&d);
        return;
    }
    l = &d.v[leg].d;
    if (l->alt == SBX_ALT_BELOW)
        l->alt = SBX_ALT_NONE;
    else {
        l->alt1 = l->alt == SBX_ALT_BETWEEN ? l->alt2 : l->alt1;
        l->alt = SBX_ALT_ABOVE;
    }
    p = fdraft_plan(s, &d);
    if (p != NULL)
        fms_take(s, c, p, c->fms.leg, -1, 0.0, c->nav == NAV_FMS);
    else
        fdraft_free(&d);
}

int fms_sid_paths(sbx_sim *s, const char *apt, const char *sid, int *low, int *high)
{
    const sbx_nav_route *r;
    char stem[SBX_SID_STEM + 1], its[SBX_SID_STEM + 1];
    size_t n, i, k;
    int some = 0, none = 0;
    sbx_sid_stem(sid, stem);
    *low = *high = 0;
    if (s->nav == NULL || stem[0] == '\0' || nav_spend(s, 50))
        return 0;
    n = sbx_nav_routes_from(s->nav, apt, SBX_NP_SID, stem, &r);
    for (i = 0; i < n && strncmp(r[i].id, stem, strlen(stem)) == 0 && !nav_spend(s, 5); i++) {
        int on = 0, ft = -2;
        sbx_sid_stem(r[i].id, its);
        if (strcmp(its, stem) != 0)
            continue;
        for (k = i + 1u; k < n && strcmp(r[k].id, r[i].id) == 0 && !on; k++)
            on = r[k].part > r[i].part; /* its path goes on in that part */
        for (k = on ? 0 : r[i].nleg; k > 0 && ft == -2; k--) {
            fleg l = fleg_of(s->nav, &r[i].leg[k - 1u], FSEC_SID, r[i].id, 0.0);
            ft = ends_at(&l.d, fleg_open(&l));
        }
        if (on)
            continue;
        if (ft <= 0) {
            none = 1;
            continue;
        }
        *low = some ? (ft < *low ? ft : *low) : ft;
        *high = ft > *high ? ft : *high;
        some = 1;
    }
    if (some && none) { /* others end without one */
        *low = (int)fmin(*low, first_climb(s, 0));
        *high = (int)fmax(*high, first_climb(s, 1));
    }
    return some;
}

double fms_sid_top(const sbx_sim *s, const ac *c, int *by)
{
    const fplan *p = c->plan;
    size_t leg;
    int ft;
    *by = FTOP_NONE;
    if (p == NULL || p->sid[0] == '\0')
        return initial_climb(s, c);
    *by = FTOP_SET;
    if ((ft = fms_top_set(s, departs_from(s, c), p->sid)) >= 0)
        return ft;
    *by = FTOP_PATH;
    if ((ft = coded_top(p, &leg)) >= 0)
        return ft;
    *by = FTOP_AIRPORT;
    return initial_climb(s, c);
}

/* It flies its departure, is before it, or was led away from it. */
static int departs(const ac *c)
{
    const fplan *p = c->plan;
    return p != NULL && p->sid[0] != '\0' && !c->fms.around && c->fms.leg >= 0 && (size_t)c->fms.leg < p->n && p->v[c->fms.leg].sec == FSEC_SID;
}

double fms_departs_to(const sbx_sim *s, ac *c)
{
    int by;
    c->fms.top = 0.0;
    if (c->dep_alt >= 0.0)
        return c->dep_alt;
    if (!departs(c) || c->fms.leg > 0) /* with none, or once more after a touch-and-go */
        return initial_climb(s, c);
    return c->fms.top = fms_sid_top(s, c, &by);
}

void fms_follow_top(sbx_sim *s, ac *c)
{
    double top, alt = c->pub.alt_ft;
    int by;
    if (c->pub.on_ground || !(c->fms.top > 0.0) || !departs(c))
        return;
    top = fms_sid_top(s, c, &by);
    if (by == FTOP_NONE || fabs(top - c->fms.top) < 0.5)
        return;
    c->fms.top = top;
    if (top < alt) /* it does not descend for that: no higher than where its climb can stop */
        top = fmin(c->hold_alt, (floor(alt / 100.0) + 2.0) * 100.0);
    c->hold_alt = top;
    if (c->fms.vnav != VNAV_OFF)
        c->fms.level = top;
    fms_goal(s, c);
}

double fms_climbs_to(const sbx_sim *s, const ac *c, int *by)
{
    double top;
    *by = FTOP_NONE;
    if (!departs(c) || c->pub.traffic != 0)
        return -1.0;
    if (!c->pub.on_ground) {
        if (c->fms.top > 0.0)
            (void)fms_sid_top(s, c, by);
        else
            *by = FTOP_TOLD;
        return c->hold_alt;
    }
    top = fms_sid_top(s, c, by);
    if (c->dep_alt >= 0.0 || (c->fms.filed != FFILED_NO && c->pub.cruise_ft > 0)) {
        *by = FTOP_TOLD;
        return c->dep_alt >= 0.0 ? c->dep_alt : c->pub.cruise_ft;
    }
    return top;
}

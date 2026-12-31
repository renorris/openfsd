/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The command `clr`: an aircraft gets its IFR clearance (clearance.h), all of it or nothing. On the ground its flight plan becomes
 * what was cleared, and how it climbs is decided when it takes off (clr_airborne), so that a correction before that changes only what
 * it says. In the air it is done at once.
 *
 * What the altitude means, and where that is written:
 *
 *   cvia        climb via SID: up to the SID's top altitude, with its altitudes and speeds (JO 7110.65 4-3-2 e, Doc 4444 6.3.2.4)
 *   cvia X      except maintain X, or to level X: X in place of the top altitude, below it or above. The restrictions on the way there
 *               still hold. The one where the path of the SID ends is its top altitude and no restriction
 *   cm X        maintain X: the altitudes of the SID do not hold any more, its speeds and its track do (7110.65 4-5-7, note in 4-2-5)
 *   climb X     the one or the other, as the words are meant in that country (sbx_clr_climb_cancels)
 *   unr X       climb unrestricted: neither altitudes nor speeds hold, the track does (Doc 4444 6.3.2.4.1 f)
 *   xalt, xspd  those restrictions are cancelled, all or at fixes (Doc 4444 6.3.2.4.1 b to e)
 *   expect X    only for an aircraft whose radio has failed (14 CFR 91.185): nothing happens
 *
 * What the law says about speeds holds with all of them. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "sweatbox/clearance.h"
#include "sweatbox/obey.h"
#include "text/sweatbox.h"

static text_lang lang(const call *k) { return k->s->cfg.lang; }

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static void tell(call *k, const char *fmt, ...)
{
    char text[SAY_MAX];
    va_list ap;
    va_start(ap, fmt);
    text_vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    sbxt_mend(text, sizeof text);
    obey_say(k, text);
}

static int is(const char *a, const char *b) { return sbxt_ieq(slice_cstr(a), b); }

/* ---- what an aircraft has ----------------------------------------------------------------------- */

static void has(const ac *c, sbx_clearance *out)
{
    (void)sbx_clr_read(c->pub.clr, out, NULL); /* always one that was written by keep() */
}

static void keep(ac *c, sbx_clearance *all)
{
    if (sbx_clr_write(all, c->pub.clr, sizeof c->pub.clr) != 0) { /* its route is what can be long */
        all->has &= ~(unsigned)SBX_CLR_ROUTE;
        (void)sbx_clr_write(all, c->pub.clr, sizeof c->pub.clr);
    }
}

/* It is going to leave the session's airport by instruments. */
static int waits_for_one(const sbx_sim *s, const ac *c)
{
    const char *home = s->f->apt.icao;
    switch (c->pub.st) {
    case SBX_ST_PARKED: case SBX_ST_TAXI: case SBX_ST_HOLD: case SBX_ST_HOLD_SHORT: case SBX_ST_FOLLOW: case SBX_ST_POSITION: break;
    default: return 0; /* flies, or has landed */
    }
    return c->pub.rules == 'I' && c->pub.on_ground && c->pub.traffic == 0 && (c->pub.dep[0] == '\0' || is(c->pub.dep, home)) &&
           (c->pub.route[0] != '\0' || c->pub.arr[0] != '\0') && !(c->from_rw != 0 && is(c->pub.arr, home));
}

void clr_refresh(const sbx_sim *s, ac *c)
{
    if (c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_STOPPED || c->pub.st == SBX_ST_CLEARING || c->pub.st == SBX_ST_CLEAR || c->pub.rules != 'I')
        c->pub.clr[0] = '\0'; /* that flight is over */
    c->pub.clearance = c->pub.clr[0] != '\0' ? SBX_CLR_GIVEN : waits_for_one(s, c) ? SBX_CLR_WAITS : SBX_CLR_NEEDS_NONE;
}

void clr_loaded(ac *c)
{
    sbx_clearance x;
    if (sbx_clr_read(c->pub.clr, &x, NULL) != 0)
        c->pub.clr[0] = '\0';
    else if (c->pub.clr[0] != '\0')
        keep(c, &x);
}

/* ---- its flight plan ------------------------------------------------------------------------------- */

static fms_answer nothing(void)
{
    fms_answer a;
    a.err[0] = a.note[0] = a.joins[0] = '\0';
    return a;
}

/* The legs of the draft for the plan it has. On: along it, as it did. */
static int take_legs(sbx_sim *s, ac *c, fdraft *d)
{
    fplan *p = fdraft_plan(s, d);
    if (p == NULL) {
        fdraft_free(d);
        return -1;
    }
    fms_take(s, c, p, c->pub.on_ground ? 0 : c->fms.leg, -1, 0.0, c->nav == NAV_FMS);
    return 0;
}

static int ends_with_altitude(const fleg *l) /* that is where such a leg ends, and no restriction */
{
    return l->d.term == SBX_PT_CA || l->d.term == SBX_PT_VA || l->d.term == SBX_PT_FA || l->d.term == SBX_PT_HA;
}

/* The restrictions of its departure, all or at one fix, do not hold any more. How many there were. */
static int lift(sbx_sim *s, ac *c, const char *fix, int alts, int speeds)
{
    fdraft d;
    char z[16];
    size_t i;
    int n = 0;
    if (c->plan == NULL)
        return 0;
    fdraft_init(&d, c->plan);
    for (i = c->fms.leg > 0 ? (size_t)c->fms.leg : 0; !d.err && i < d.n; i++) {
        fleg *l = &d.v[i];
        if (l->sec != FSEC_SID)
            continue;
        fleg_name(l, z, sizeof z);
        if (fix[0] != '\0' && !is(z, fix))
            continue;
        if (alts && l->d.alt != SBX_ALT_NONE && !ends_with_altitude(l)) {
            l->d.alt = SBX_ALT_NONE;
            n++;
        }
        if (speeds && l->d.spd != SBX_SPD_NONE) {
            l->d.spd = SBX_SPD_NONE;
            n++;
        }
    }
    if (n == 0 || d.err) {
        fdraft_free(&d);
        return 0;
    }
    if (speeds && fix[0] == '\0')
        c->fms.limit = 0.0;
    return take_legs(s, c, &d) == 0 ? n : 0;
}

/* Has it such a restriction at that fix? */
static int restricted(const ac *c, const char *fix, int alts)
{
    size_t i;
    char z[16];
    for (i = 0; c->plan != NULL && i < c->plan->n; i++) {
        const fleg *l = &c->plan->v[i];
        fleg_name(l, z, sizeof z);
        if (l->sec == FSEC_SID && is(z, fix) && (alts ? l->d.alt != SBX_ALT_NONE && !ends_with_altitude(l) : l->d.spd != SBX_SPD_NONE))
            return 1;
    }
    return 0;
}

static void lift_said(sbx_sim *s, ac *c, const sbx_clearance *x)
{
    size_t i;
    if (x->has & SBX_CLR_NO_ALTS) {
        if (x->no_alt[0][0] == '\0')
            (void)lift(s, c, "", 1, 0);
        for (i = 0; i < SBX_CLR_FIXES && x->no_alt[i][0] != '\0'; i++)
            (void)lift(s, c, x->no_alt[i], 1, 0);
    }
    if (x->has & SBX_CLR_NO_SPEEDS) {
        if (x->no_speed[0][0] == '\0')
            (void)lift(s, c, "", 0, 1);
        for (i = 0; i < SBX_CLR_FIXES && x->no_speed[i][0] != '\0'; i++)
            (void)lift(s, c, x->no_speed[i], 0, 1);
    }
}

/* It waits over its clearance limit, on the ground still only in its plan: 0, or -1 */
static int holds_at(sbx_sim *s, ac *c, const char *fix)
{
    fdraft d;
    fleg l, *n;
    const int i = fms_find(c, fix);
    const fleg *at, *before;
    double comes;
    if (i < 0)
        return -1;
    at = &c->plan->v[i];
    if (fleg_is_hold(at) || ((size_t)i + 1u < c->plan->n && fleg_is_hold(at + 1) && fms_same_place(&at->fix, &at[1].fix)))
        return 0;
    before = i > 0 && fleg_ends_at_fix(at - 1) ? at - 1 : NULL;
    comes = sbx_norm360(sbx_bearing(at->fix.pos, before != NULL ? before->fix.pos : c->pub.pos) + 180.0);
    l = fms_hold_at(s, &at->fix, NULL, comes);
    l.sec = at->sec;
    copy_str(l.via, sizeof l.via, at->via);
    l.put = FPUT_HERE;
    fdraft_init(&d, c->plan);
    if (!d.err && (n = fdraft_add(&d, (size_t)i + 1u)) != NULL) {
        *n = l;
        n->gap = d.v[i].gap;
        d.v[i].gap = 0;
        if (!(d.v[i].d.flags & SBX_NL_OVERFLY))
            n->put |= FPUT_OVER;
        d.v[i].d.flags |= SBX_NL_OVERFLY;
    }
    return take_legs(s, c, &d);
}

void clr_airborne(sbx_sim *s, ac *c)
{
    sbx_clearance x;
    if (c->pub.clr[0] == '\0')
        return;
    has(c, &x);
    if (x.limit[0] != '\0') /* a SID for another runway has taken it out again */
        (void)holds_at(s, c, x.limit);
    if (x.up == SBX_CLR_UNRESTRICTED)
        (void)lift(s, c, "", 1, 1);
    lift_said(s, c, &x);
    if (c->dep_alt >= 0.0 && (x.up == SBX_CLR_MAINTAIN || x.up == SBX_CLR_UNRESTRICTED)) {
        c->fms.vnav = VNAV_OFF; /* straight to it */
        c->fms.level = 0.0;
    }
}

int clr_departs(const sbx_sim *s, ac *c)
{
    sbx_clearance x;
    if (c->pub.clr[0] == '\0')
        return CLR_DEP_ANY;
    has(c, &x);
    switch (x.by) {
    case SBX_CLR_BY_VECTORS: case SBX_CLR_BY_RUNWAY_HEADING: return CLR_DEP_RUNWAY_HEADING;
    case SBX_CLR_BY_HEADING:
        c->dep_hdg = sbx_norm360(to_true(s, x.heading));
        c->dep_turn = x.turn;
        return CLR_DEP_NO_SID;
    case SBX_CLR_BY_DIRECT: case SBX_CLR_BY_ITSELF: return CLR_DEP_NO_SID;
    default: return CLR_DEP_ANY;
    }
}

int clr_frequency(const ac *c)
{
    sbx_clearance x;
    has(c, &x);
    return x.khz;
}

/* ---- giving one ----------------------------------------------------------------------------------------- */

#define NOTES 6
typedef struct {
    call *k;
    sbx_clearance *now;        /* what is said */
    sbx_clearance all;         /* with what was cleared before */
    char note[NOTES][SAY_MAX];
    int n;
} giving;

static void heard(void *ctx, const char *text)
{
    giving *g = ctx;
    if (g->n < NOTES)
        copy_str(g->note[g->n++], SAY_MAX, text);
}

static ac *its(giving *g) { return g->k->c = sim_get(g->k->s, g->k->id); }

/* Refused, and which part it is about. */
static int no_part(call *k, unsigned part, const char *why)
{
    switch (part) {
    case SBX_CLR_LIMIT: case SBX_CLR_FURTHER: tell(k, TL(lang(k), sweatbox_clearance_no_limit), why); break;
    case SBX_CLR_RUNWAY: tell(k, TL(lang(k), sweatbox_clearance_no_runway), why); break;
    case SBX_CLR_DEPARTURE: tell(k, TL(lang(k), sweatbox_clearance_no_departure), why); break;
    case SBX_CLR_ROUTE: tell(k, TL(lang(k), sweatbox_clearance_no_route), why); break;
    case SBX_CLR_ALTITUDE: case SBX_CLR_NO_ALTS: case SBX_CLR_NO_SPEEDS: case SBX_CLR_EXPECT: tell(k, TL(lang(k), sweatbox_clearance_no_altitude), why); break;
    case SBX_CLR_SQUAWK: tell(k, TL(lang(k), sweatbox_clearance_no_squawk), why); break;
    case SBX_CLR_FREQUENCY: tell(k, TL(lang(k), sweatbox_clearance_no_frequency), why); break;
    default: tell(k, "%s", why); break;
    }
    return -1;
}

/* Another command does a part of it. */
static int step(giving *g, unsigned part, const char *line)
{
    int had = g->n, rc = sbx_sim_command(g->k->s, g->k->id, line, heard, g);
    (void)its(g);
    if (rc == 0)
        return 0;
    return no_part(g->k, part, g->n > had ? g->note[g->n - 1] : "");
}

/* Its flight plan as legs, if it has filed one that can be read. */
static void own_plan(giving *g)
{
    ac *c = g->k->c;
    fms_answer a = nothing();
    if (c->plan == NULL && g->k->s->nav != NULL && c->pub.route[0] != '\0' &&
        fms_route(g->k->s, c, c->pub.route, c->pub.dep, c->pub.arr, &a) == 0)
        fms_destination(c);
}

/* The next word of a route, without a speed and level behind a stroke. */
static const char *route_word(const char *p, char *w, size_t cap)
{
    size_t n = 0;
    while (*p == ' ')
        p++;
    for (; p[n] != '\0' && p[n] != ' ' && p[n] != '/' && n + 1u < cap; n++)
        w[n] = upper(p[n]);
    w[n] = '\0';
    return p + strcspn(p, " ");
}

/* Is there a word like that in its flight plan, or in the route that it is cleared for? */
static int in_route(const giving *g, const char *name)
{
    const char *p;
    char w[SBX_NAME_MAX + 1];
    int i;
    for (i = 0; i < 2; i++)
        for (p = route_word(i ? g->all.route : g->k->c->pub.route, w, sizeof w); w[0] != '\0'; p = route_word(p, w, sizeof w))
            if (is(w, name))
                return 1;
    return 0;
}

/* "LUMIX UX14 BANOR, then as filed": what was filed goes on behind the last fix. */
static int join_filed(giving *g, const char *first, char *out, size_t cap)
{
    ac *c = g->k->c;
    const char *p = first, *rest = NULL;
    char last[SBX_NAME_MAX + 1] = "", w[SBX_NAME_MAX + 1], legs[SBX_ROUTE_MAX + 1] = "", why[SAY_MAX];
    fms_answer a = nothing();
    int i;
    for (p = route_word(p, w, sizeof w); w[0] != '\0'; p = route_word(p, w, sizeof w))
        copy_str(last, sizeof last, w);
    for (p = route_word(c->pub.route, w, sizeof w); w[0] != '\0' && rest == NULL; p = route_word(p, w, sizeof w))
        if (strcmp(w, last) == 0)
            rest = p;
    if (rest == NULL && g->k->s->nav != NULL && fms_route(g->k->s, c, c->pub.route, c->pub.dep, c->pub.arr, &a) == 0 && /* on an airway? */
        (i = fms_find(c, last)) >= 0) {
        (void)fms_route_text(c->plan, (size_t)i + 1u, legs, sizeof legs);
        rest = legs;
    }
    if (rest == NULL) {
        text_snprintf(why, sizeof why, TL(lang(g->k), sweatbox_clearance_not_filed), last, c->pub.route);
        return no_part(g->k, SBX_CLR_ROUTE, why);
    }
    text_snprintf(out, cap, "rte %s %s", first, rest + strspn(rest, " "));
    return 0;
}

/* The SID in its plan is the cleared one. */
static void sid_of(const ac *c, sbx_clearance *x)
{
    if (c->plan == NULL || c->plan->sid[0] == '\0') {
        if (x->by == SBX_CLR_BY_SID) {
            x->by = 0;
            x->has &= ~(unsigned)SBX_CLR_DEPARTURE;
        }
        return;
    }
    x->by = SBX_CLR_BY_SID;
    x->has |= SBX_CLR_DEPARTURE;
    text_snprintf(x->sid, sizeof x->sid, c->plan->sid_trans[0] != '\0' ? "%s.%s" : "%s", c->plan->sid, c->plan->sid_trans);
}

/* A route in which something is not known, or a SID that is not for its runway: it is not guessed what was meant. */
static int route_known(giving *g, const char *text)
{
    sbx_sim *s = g->k->s;
    ac t = *g->k->c; /* only to try it */
    fms_answer a = nothing();
    char why[SAY_MAX];
    int rc;
    way_keep(t.way);
    way_keep(t.then);
    fplan_keep(t.plan);
    a.left[0] = '\0';
    rc = fms_route(s, &t, text, t.plan != NULL && t.plan->dep[0] != '\0' ? t.plan->dep : t.pub.dep, t.pub.arr, &a);
    way_drop(t.way);
    way_drop(t.then);
    fplan_drop(t.plan);
    if (rc == 0 && a.left[0] == '\0')
        return 0;
    if (rc == 0)
        text_snprintf(why, sizeof why, TL(lang(g->k), sweatbox_clearance_unknown), a.left);
    return no_part(g->k, SBX_CLR_ROUTE, rc != 0 ? a.err : why);
}

static int route(giving *g)
{
    ac *c = g->k->c;
    const sbx_clearance *x = g->now;
    char text[2u * SBX_LINE_MAX];
    fms_answer a = nothing();
    if (c->pub.route[0] == '\0' && x->filed)
        return no_part(g->k, SBX_CLR_ROUTE, TL(lang(g->k), sweatbox_navcmd_nothing_filed));
    if (g->k->s->nav == NULL) {
        heard(g, TL(lang(g->k), sweatbox_clearance_no_data));
        return 0;
    }
    if (x->route[0] == '\0') {
        if (c->plan == NULL || !c->pub.rerouted) /* it is what it has */
            return 0;
        text_snprintf(text, sizeof text, "rte %s", c->pub.route);
    } else if (!x->filed)
        text_snprintf(text, sizeof text, "rte %s", x->route);
    else if (join_filed(g, x->route, text, sizeof text) != 0)
        return -1;
    if (x->route[0] != '\0' && route_known(g, text + 4) != 0)
        return -1;
    if (!c->pub.on_ground)
        return step(g, SBX_CLR_ROUTE, text);
    if (fms_route(g->k->s, c, text + 4, c->plan != NULL && c->plan->dep[0] != '\0' ? c->plan->dep : c->pub.dep, c->pub.arr, &a) != 0)
        return no_part(g->k, SBX_CLR_ROUTE, a.err);
    fms_destination(c);
    c->pub.rerouted = x->route[0] != '\0';
    return 0;
}

/* Takes the SID out of its plan: from the runway to where the route goes on, or straight to `fix` on it. */
static int without_sid(giving *g, const char *fix)
{
    sbx_sim *s = g->k->s;
    ac *c = g->k->c;
    fdraft d;
    fleg *l;
    char why[SAY_MAX], z[16];
    size_t i = 0;
    int at = 0;
    own_plan(g);
    if (c->plan == NULL)
        return 0;
    if (fix[0] != '\0' && (at = fms_find(c, fix)) < 0) {
        text_snprintf(why, sizeof why, TL(lang(g->k), sweatbox_clearance_not_in_route), fix);
        return no_part(g->k, SBX_CLR_DEPARTURE, why);
    }
    while (i < c->plan->n && (c->plan->v[i].sec == FSEC_SID || i < (size_t)at))
        i++;
    if (i > 0 && fix[0] == '\0' && fleg_ends_at_fix(&c->plan->v[i - 1u])) { /* it ends at the first fix of the route */
        fleg_name(&c->plan->v[i - 1u], z, sizeof z);
        i -= in_route(g, z) ? 1u : 0u;
    }
    if (i == 0 && c->plan->sid[0] == '\0')
        return 0;
    if (i == c->plan->n) { /* a flight plan of nothing but a SID */
        fms_forget(s, c);
        return 0;
    }
    fdraft_init(&d, c->plan);
    fdraft_cut(&d, 0, i);
    d.h.sid[0] = d.h.sid_trans[0] = '\0';
    if (c->pub.runway[0] == '\0')
        d.h.rwy_dep[0] = '\0'; /* it had that one from its SID */
    if (d.err) {
        fdraft_free(&d);
        return no_part(g->k, SBX_CLR_DEPARTURE, "");
    }
    l = &d.v[0];
    if (l->sec == FSEC_SID)
        *l = fleg_to(&l->fix, SBX_PT_TF, FSEC_ENROUTE, "");
    return take_legs(s, c, &d);
}

/* A SID that has ways from some runways, and none from this one. */
static int other_ways(giving *g, const char *id, const char *runway, char rw[4])
{
    const sbx_nav_route *r;
    const ac *c = g->k->c;
    const char *apt = c->plan != NULL && c->plan->dep[0] != '\0' ? c->plan->dep : g->k->s->f->apt.icao;
    size_t i, n = sbx_nav_procedure(g->k->s->nav, apt, SBX_NP_SID, id, &r);
    int some = 0;
    fms_rwy(rw, runway);
    if (rw[0] == '\0' || nav_spend(g->k->s, 5u * n))
        return 0;
    for (i = 0; i < n; i++)
        if (r[i].part == SBX_NR_RUNWAY || (r[i].part == SBX_NR_COMMON && r[i].trans[0] != '\0')) {
            if (sbx_nav_serves(r[i].trans, rw))
                return 0;
            some = 1;
        }
    return some;
}

static int not_from(giving *g, const char *id, const char *runway)
{
    char rw[4], why[SAY_MAX];
    if (!other_ways(g, id, runway, rw))
        return 0;
    text_snprintf(why, sizeof why, TL(lang(g->k), sweatbox_fms_not_for_runway), id, rw);
    return no_part(g->k, SBX_CLR_DEPARTURE, why);
}

/* Nobody has named a runway, and the SID is not for the one that its plan began with: then for the SID's own, the one that
 * points most nearly the same way. "" when the plan's is right, or the airport has none for this SID. */
static void runway_of_sid(giving *g, const char *id, char out[4])
{
    const net *n = &g->k->s->f->g;
    const ac *c = g->k->c;
    rwview was, v;
    double off, least = 999.0;
    char rw[4], why[SAY_MAX];
    size_t i;
    out[0] = '\0';
    if (c->plan == NULL || !c->pub.on_ground || !other_ways(g, id, c->plan->rwy_dep, rw))
        return;
    if (rw_find(n, rw, &was) != 0)
        was.course = -1.0;
    for (i = 0; i < 2u * g->k->s->f->apt.ns; i++) {
        if (rw_view(n, (int)(i / 2u), (int)(i % 2u), &v) != 0 || other_ways(g, id, rw_name(n, v.surf, v.end), rw))
            continue;
        off = was.course < 0.0 ? 0.0 : fabs(sbx_angle(v.course, was.course));
        if (off < least - 0.01) {
            least = off;
            copy_str(out, 4, rw);
        }
    }
    if (out[0] == '\0')
        return;
    text_snprintf(why, sizeof why, TL(lang(g->k), sweatbox_clearance_runway_of_sid), id, out);
    heard(g, why);
}

static int runway(giving *g)
{
    ac *c = g->k->c;
    const char *rw = g->now->runway;
    char text[40], why[SAY_MAX];
    rwview rv;
    if (rw[0] == '\0')
        return 0;
    if (rw_find(&g->k->s->f->g, rw, &rv) != 0) {
        text_snprintf(why, sizeof why, TL(lang(g->k), sweatbox_refused_runway), rw);
        return no_part(g->k, SBX_CLR_RUNWAY, why);
    }
    if (c->pub.runway[0] != '\0' && !is(c->pub.runway, rw_name(&g->k->s->f->g, rv.surf, rv.end))) {
        text_snprintf(why, sizeof why, TL(lang(g->k), sweatbox_clearance_other_runway), c->pub.runway, rw);
        heard(g, why);
    }
    if (g->k->s->nav == NULL || (g->all.by != 0 && g->all.by != SBX_CLR_BY_SID))
        return 0;
    own_plan(g);
    if (c->plan == NULL || c->plan->sid[0] == '\0' || (g->now->has & SBX_CLR_DEPARTURE)) /* the SID is looked for with it */
        return 0;
    if (not_from(g, c->plan->sid, rw) != 0)
        return -1;
    text_snprintf(text, sizeof text, "rwy %s", rw);
    return step(g, SBX_CLR_RUNWAY, text);
}

/* That SID in place of the one in its plan, up to the fix where the route begins. */
static int sid(giving *g)
{
    sbx_sim *s = g->k->s;
    ac *c = g->k->c;
    const sbx_clearance *x = &g->all;
    const char *id, *rw = x->runway[0] != '\0' ? x->runway : c->pub.runway;
    char name[SBX_NAME_MAX + 1], first[16] = "", text[60], its_own[4];
    const char *dep;
    size_t n = strcspn(x->sid, ".");
    if (s->nav == NULL) {
        heard(g, TL(lang(g->k), sweatbox_clearance_no_data));
        return 0;
    }
    own_plan(g);
    c = g->k->c;
    dep = c->plan != NULL && c->plan->dep[0] != '\0' ? c->plan->dep : s->f->apt.icao;
    text_snprintf(name, sizeof name, "%.*s", (int)n, x->sid);
    id = froute_find(s, dep, SBX_NP_SID, name);
    if (id != NULL && not_from(g, id, rw) != 0)
        return -1;
    if (id != NULL && rw[0] == '\0') {
        runway_of_sid(g, id, its_own);
        rw = its_own;
    }
    if (id != NULL && c->pub.on_ground && without_sid(g, "") != 0)
        return -1;
    if (id != NULL && x->sid[n] == '\0' && c->pub.on_ground && c->plan != NULL && c->plan->n > 0) {
        fleg_name(&c->plan->v[0], first, sizeof first);
        if (sbx_nav_route_find(s->nav, dep, SBX_NP_SID, id, SBX_NR_ENROUTE, first) == NULL)
            first[0] = '\0';
    }
    text_snprintf(text, sizeof text, first[0] != '\0' ? "sid %s.%s %s" : "sid %s%s %s", x->sid, first, rw);
    return step(g, SBX_CLR_DEPARTURE, text);
}

static int departure(giving *g)
{
    ac *c = g->k->c;
    const sbx_clearance *x = &g->all;
    char text[60];
    switch (x->by) {
    case SBX_CLR_BY_SID: return sid(g);
    case SBX_CLR_BY_DIRECT:
        if (c->pub.on_ground)
            return without_sid(g, x->direct);
        text_snprintf(text, sizeof text, "dct %s", x->direct);
        return step(g, SBX_CLR_DEPARTURE, text);
    case SBX_CLR_BY_ITSELF: return c->pub.on_ground ? without_sid(g, "") : step(g, SBX_CLR_DEPARTURE, "rejoin");
    default:
        return c->pub.on_ground ? without_sid(g, "") : no_part(g->k, SBX_CLR_DEPARTURE, TL(lang(g->k), sweatbox_clearance_heading_airborne));
    }
}

/* Names behind xalt and xspd are fixes of the departure with such a restriction. */
static int restrictions(giving *g)
{
    const sbx_clearance *x = g->now;
    char why[SAY_MAX];
    size_t i;
    if (g->k->c->plan == NULL)
        return 0;
    for (i = 0; i < 2u * SBX_CLR_FIXES; i++) {
        int alts = i < SBX_CLR_FIXES;
        const char *fix = alts ? x->no_alt[i] : x->no_speed[i - SBX_CLR_FIXES];
        if (fix[0] != '\0' && !restricted(g->k->c, fix, alts)) {
            text_snprintf(why, sizeof why, alts ? TL(lang(g->k), sweatbox_clearance_no_restriction) : TL(lang(g->k), sweatbox_clearance_no_speed_restriction), fix);
            return no_part(g->k, alts ? SBX_CLR_NO_ALTS : SBX_CLR_NO_SPEEDS, why);
        }
    }
    return 0;
}

static int altitude(giving *g)
{
    ac *c = g->k->c;
    sbx_clearance *x = g->now;
    char text[40], why[SAY_MAX];
    double ft = x->alt.ft, field = sim_field(g->k->s);
    if (x->up == SBX_CLR_CLIMB) {
        int has_sid = c->plan != NULL ? c->plan->sid[0] != '\0' : g->all.by == SBX_CLR_BY_SID;
        x->up = g->all.up = has_sid && !sbx_clr_climb_cancels(c->plan != NULL && c->plan->dep[0] != '\0' ? c->plan->dep : g->k->s->f->apt.icao) ? SBX_CLR_VIA : SBX_CLR_MAINTAIN;
    }
    if (restrictions(g) != 0)
        return -1;
    if ((x->has & SBX_CLR_ALTITUDE) && x->alt.ft > 0 && ft < field + 100.0) {
        text_snprintf(why, sizeof why, TL(lang(g->k), sweatbox_refused_below_field), ft, field);
        return no_part(g->k, SBX_CLR_ALTITUDE, why);
    }
    if (c->pub.on_ground) {
        if (!(x->has & SBX_CLR_ALTITUDE))
            return 0;
        own_plan(g);
        if (x->up == SBX_CLR_VIA && c->plan != NULL && c->plan->sid[0] == '\0') {
            if (g->all.by == 0) {
                nav_fit_departure(g->k, g->all.runway[0] != '\0' ? g->all.runway : c->pub.runway, heard, g);
                sid_of(c, &g->all);
            }
            if (c->plan->sid[0] == '\0')
                return no_part(g->k, SBX_CLR_ALTITUDE, TL(lang(g->k), sweatbox_clearance_via_what));
        }
        c->dep_alt = x->alt.ft > 0 ? ft : -1.0;
        c->fms.filed = FFILED_NO;
        return 0;
    }
    if (x->has & SBX_CLR_ALTITUDE) {
        if (x->alt.ft > 0)
            text_snprintf(text, sizeof text, x->up == SBX_CLR_VIA ? "cvia %dft" : "cm %dft", x->alt.ft);
        else
            copy_str(text, sizeof text, "cvia");
        if (step(g, SBX_CLR_ALTITUDE, text) != 0)
            return -1;
        c = g->k->c;
        if (x->up == SBX_CLR_UNRESTRICTED)
            (void)lift(g->k->s, c, "", 1, 1);
    }
    lift_said(g->k->s, c, x);
    if ((x->has & SBX_CLR_NO_ALTS) && x->no_alt[0][0] == '\0' && c->fms.vnav == VNAV_VIA)
        c->fms.vnav = VNAV_OFF;
    return 0;
}

/* The time of day as that of the session. 0, or -1: refused */
static int further_at(giving *g, uint32_t *ms)
{
    long gone;
    char z[8], why[SAY_MAX];
    if (g->k->s->utc_s < 0)
        return no_part(g->k, SBX_CLR_FURTHER, TL(lang(g->k), sweatbox_navcmd_time_unknown));
    gone = (long)(g->all.efc / 100) * 3600 + (long)(g->all.efc % 100) * 60 - (long)g->k->s->utc_s;
    gone += gone <= 0 ? 86400 : 0;
    if (gone > 43200) {
        snprintf(z, sizeof z, "%04d", g->all.efc % 10000);
        text_snprintf(why, sizeof why, TL(lang(g->k), sweatbox_navcmd_time_past), z);
        return no_part(g->k, SBX_CLR_FURTHER, why);
    }
    *ms = g->k->s->st.ms + (uint32_t)gone * 1000u;
    return 0;
}

/* The holds that somebody put into its plan. */
static int no_holds(giving *g)
{
    ac *c = g->k->c;
    fdraft d;
    size_t i;
    int n = 0;
    if (c->plan == NULL)
        return 0;
    fdraft_init(&d, c->plan);
    for (i = d.n; !d.err && i-- > (size_t)(c->fms.leg > 0 ? c->fms.leg : 0);)
        if ((d.v[i].put & FPUT_HERE) && fleg_is_hold(&d.v[i]) && !(!c->pub.on_ground && i == (size_t)c->fms.leg)) {
            fdraft_undo(&d, i);
            n++;
        }
    if (n == 0) {
        fdraft_free(&d);
        return 0;
    }
    return take_legs(g->k->s, c, &d);
}

static const char *goes_to(const ac *c) { return c->plan != NULL && c->plan->arr[0] != '\0' ? c->plan->arr : c->pub.arr; }

/* A departure that nobody has filed a route for has its SID and no destination. The airport that it is cleared to is that. */
static void first_destination(giving *g)
{
    ac *c = g->k->c;
    char to[5];
    if (!(g->now->has & SBX_CLR_LIMIT) || g->now->limit[0] == '\0' || goes_to(c)[0] != '\0' || !fms_route_to(g->k->s, c->pub.pos, g->now->limit, to))
        return;
    copy_str(c->pub.arr, sizeof c->pub.arr, to);
    c->pub.plan_rev++;
}

/* The same in the plan that it has already: its legs stay, and from the last one it goes there. */
static int leads_there(giving *g)
{
    ac *c = g->k->c;
    fms_answer a = nothing();
    fdraft d;
    if (c->plan == NULL || c->plan->arr[0] != '\0')
        return 0;
    fdraft_init(&d, c->plan);
    fdest_goes_to(g->k->s, &d, c->pub.arr);
    fdest_complete(g->k->s, c, &d, &a);
    return take_legs(g->k->s, c, &d);
}

/* As far as `limit`: there it holds. On the ground that is put into its plan already. */
static int limit(giving *g)
{
    sbx_sim *s = g->k->s;
    ac *c = g->k->c;
    sbx_clearance *x = &g->all;
    char why[SAY_MAX], text[40];
    uint32_t ms = 0;
    own_plan(g);
    if (x->limit[0] != '\0' && is(x->limit, goes_to(c))) {
        if (leads_there(g) != 0)
            return no_part(g->k, SBX_CLR_LIMIT, "");
        x->limit[0] = '\0'; /* its destination: nothing to stop at */
        x->has &= ~(unsigned)(SBX_CLR_LIMIT | SBX_CLR_FURTHER);
        x->efc = -1;
    }
    if (no_holds(g) != 0)
        return no_part(g->k, SBX_CLR_LIMIT, "");
    c->fms.efc_ms = 0;
    if (x->limit[0] == '\0') {
        if ((g->now->has & SBX_CLR_FURTHER) && g->now->efc >= 0)
            return no_part(g->k, SBX_CLR_FURTHER, TL(lang(g->k), sweatbox_clearance_further_what));
        if (!c->pub.on_ground && c->nav == NAV_FMS && (size_t)c->fms.leg < c->plan->n && fleg_is_hold(&c->plan->v[c->fms.leg])) /* no_holds() left it */
            return step(g, SBX_CLR_LIMIT, "xhold");
        return 0;
    }
    if (x->efc >= 0 && further_at(g, &ms) != 0)
        return -1;
    if (s->nav == NULL && c->plan == NULL) {
        heard(g, TL(lang(g->k), sweatbox_clearance_no_data));
        return 0;
    }
    if (c->plan == NULL || fms_find(c, x->limit) < c->fms.leg) {
        if (strlen(x->limit) == 4u && c->plan != NULL && goes_to(c)[0] != '\0')
            text_snprintf(why, sizeof why, TL(lang(g->k), sweatbox_clearance_other_destination), goes_to(c), x->limit);
        else
            text_snprintf(why, sizeof why, TL(lang(g->k), sweatbox_clearance_not_in_route), x->limit);
        return no_part(g->k, SBX_CLR_LIMIT, why);
    }
    if (!c->pub.on_ground) {
        text_snprintf(text, sizeof text, "hfix %s", x->limit);
        if (step(g, SBX_CLR_LIMIT, text) != 0)
            return -1;
    } else if (holds_at(s, c, x->limit) != 0)
        return no_part(g->k, SBX_CLR_LIMIT, "");
    g->k->c->fms.efc_ms = ms;
    return 0;
}

static void squawk(giving *g)
{
    sbx_sim *s = g->k->s;
    ac *c = g->k->c;
    char z[SAY_MAX];
    size_t i;
    int code = g->now->squawk, kind = sbx_code_kind(code);
    c->pub.squawk = code;
    if (kind == SBX_CODE_VFR) {
        text_snprintf(z, sizeof z, TL(lang(g->k), sweatbox_clearance_code_vfr), code);
        heard(g, z);
    }
    for (i = 0; kind == SBX_CODE_FREE && i < s->st.n; i++)
        if (s->st.a[i].pub.id != c->pub.id && s->st.a[i].pub.squawk == code) {
            text_snprintf(z, sizeof z, TL(lang(g->k), sweatbox_clearance_code_taken), s->st.a[i].pub.callsign, code);
            heard(g, z);
            break;
        }
}

static int give(giving *g)
{
    const unsigned has_now = g->now->has, ways = SBX_CLR_ROUTE | SBX_CLR_DEPARTURE;
    unsigned was;
    sbx_clearance before;
    has(g->k->c, &before);
    was = before.has;
    if (!g->k->c->pub.on_ground && (has_now & SBX_CLR_RUNWAY) && g->now->runway[0] != '\0')
        return no_part(g->k, SBX_CLR_RUNWAY, TL(lang(g->k), sweatbox_clearance_runway_airborne));
    first_destination(g); /* a route in the same clearance goes there, too */
    if (has_now & SBX_CLR_ROUTE) {
        if (route(g) != 0)
            return -1;
    } else if (g->k->c->pub.on_ground)
        own_plan(g);
    if ((has_now & SBX_CLR_RUNWAY) && runway(g) != 0)
        return -1;
    if ((has_now & ways) == SBX_CLR_ROUTE && g->all.by == SBX_CLR_BY_DIRECT) { /* that was on the other route */
        g->all.by = 0;
        g->all.has &= ~(unsigned)SBX_CLR_DEPARTURE;
    }
    if (((has_now & SBX_CLR_DEPARTURE) || ((has_now & SBX_CLR_ROUTE) && (g->all.has & SBX_CLR_DEPARTURE) && g->k->c->pub.on_ground)) && departure(g) != 0)
        return -1;
    if ((has_now & (SBX_CLR_ALTITUDE | SBX_CLR_NO_ALTS | SBX_CLR_NO_SPEEDS)) && altitude(g) != 0)
        return -1;
    if (((has_now & (SBX_CLR_LIMIT | SBX_CLR_FURTHER)) || ((has_now & ways) && (was & SBX_CLR_LIMIT))) && limit(g) != 0)
        return -1;
    if (has_now & SBX_CLR_SQUAWK)
        squawk(g);
    return 0;
}

/* In the air the restrictions that were cancelled once stay cancelled, whatever altitude comes then. */
static void stays_lifted(const ac *c, const sbx_clearance *was, sbx_clearance *x)
{
    if (c->pub.on_ground)
        return;
    if (x->up == SBX_CLR_VIA && (was->has & ~x->has & SBX_CLR_NO_ALTS)) {
        memcpy(x->no_alt, was->no_alt, sizeof x->no_alt);
        x->has |= SBX_CLR_NO_ALTS;
    }
    if (x->up != SBX_CLR_UNRESTRICTED && (was->has & ~x->has & SBX_CLR_NO_SPEEDS)) {
        memcpy(x->no_speed, was->no_speed, sizeof x->no_speed);
        x->has |= SBX_CLR_NO_SPEEDS;
    }
}

static int on_sid(const ac *c) /* or is going to be */
{
    size_t i;
    for (i = c->fms.leg > 0 ? (size_t)c->fms.leg : 0; c->plan != NULL && i < c->plan->n; i++)
        if (c->plan->v[i].sec == FSEC_SID)
            return 1;
    return 0;
}

int clr_obey(call *k)
{
    sbx_clearance now, before;
    sbx_clr_bad bad;
    giving g;
    ac was, *c = k->c;
    char text[SAY_MAX];
    const char *icao = k->s->f->apt.icao;
    int i, rc, first = c->pub.clr[0] == '\0', trans = sbx_clr_trans_ft(icao);
    if (c->pub.rules != 'I')
        return obey_no(k, TR(sweatbox_clearance_not_ifr));
    if (k->args[0] == '\0' || is(k->args, "?")) {
        if (first)
            tell(k, "%s", TL(lang(k), sweatbox_clearance_none));
        else {
            has(c, &now);
            sbx_clr_say(lang(k), &now, sbx_clr_words(icao), trans, c->pub.arr, 0, on_sid(c), text, sizeof text);
            tell(k, TL(lang(k), sweatbox_clearance_is), text);
        }
        return 0;
    }
    if (is(k->args, "off") || is(k->args, "cancel")) {
        if (first)
            return obey_no(k, TR(sweatbox_clearance_none));
        c->pub.clr[0] = '\0';
        if (c->pub.on_ground)
            c->dep_alt = -1.0;
        tell(k, "%s", TL(lang(k), sweatbox_clearance_off));
        return 0;
    }
    if (sbx_clr_read(k->args, &now, &bad) != 0) {
        sbx_clr_why(lang(k), &bad, text, sizeof text);
        return no_part(k, bad.part, text);
    }
    memset(&g, 0, sizeof g);
    g.k = k;
    g.now = &now;
    has(c, &before);
    g.all = before;
    sbx_clr_merge(&g.all, &now);
    stays_lifted(c, &before, &g.all);
    was = *c;
    way_keep(was.way);
    way_keep(was.then);
    fplan_keep(was.plan);
    rc = give(&g);
    c = its(&g);
    if (rc != 0) { /* all of it or nothing */
        way *w = c->way, *then = c->then;
        fplan *p = c->plan;
        *c = was;
        way_drop(w);
        way_drop(then);
        fplan_drop(p);
        return -1;
    }
    way_drop(was.way);
    way_drop(was.then);
    fplan_drop(was.plan);
    keep(c, &g.all);
    if (c->pub.clr[0] == '\0') /* "to eidw": as filed */
        copy_str(c->pub.clr, sizeof c->pub.clr, "rte filed");
    sbx_clr_say(lang(k), &now, sbx_clr_words(icao), trans, first ? c->pub.arr : "", first, on_sid(c), text, sizeof text);
    tell(k, TL(lang(k), sweatbox_clearance_reads_back), text);
    for (i = 0; i < g.n; i++)
        obey_say(k, g.note[i]);
    return 0;
}

/* ---- in step ------------------------------------------------------------------------------------------------ */

static void route_said(sbx_clearance *x, const char *p)
{
    size_t n = strlen(p), i;
    if (*p == '\0')
        return;
    x->filed = 0;
    x->has &= ~(unsigned)SBX_CLR_ROUTE;
    x->route[0] = '\0';
    if (n >= sizeof x->route)
        return;
    for (i = 0; i <= n; i++)
        x->route[i] = upper(p[i]);
    x->has |= SBX_CLR_ROUTE;
}

static void up_to(sbx_clearance *x, int up, double ft)
{
    x->up = up;
    memset(&x->alt, 0, sizeof x->alt);
    x->alt.ft = ft > 0.0 ? (int)floor(ft / 100.0 + 0.5) * 100 : 0;
    x->has |= SBX_CLR_ALTITUDE;
    x->has &= ~(unsigned)(SBX_CLR_NO_ALTS | SBX_CLR_NO_SPEEDS);
}

void clr_in_step(const call *k, ac *c)
{
    const char *cmd = k->cmd->name;
    sbx_clearance x, before;
    if (c->pub.clr[0] == '\0') { /* "cleared as filed" is a clearance */
        if (strcmp(cmd, "asfiled") == 0 && waits_for_one(k->s, c))
            copy_str(c->pub.clr, sizeof c->pub.clr, "rte filed");
        return;
    }
    has(c, &x);
    before = x;
    if (strcmp(cmd, "sq") == 0 || strcmp(cmd, "sqi") == 0) {
        x.squawk = c->pub.squawk;
        x.has |= SBX_CLR_SQUAWK;
    } else if (strcmp(cmd, "sid") == 0)
        sid_of(c, &x);
    else if (strcmp(cmd, "rte") == 0) {
        route_said(&x, k->args);
        if (k->args[0] != '\0')
            sid_of(c, &x);
    } else if (strcmp(cmd, "asfiled") == 0) {
        x.has = (x.has & (unsigned)(SBX_CLR_SQUAWK | SBX_CLR_FREQUENCY)) | SBX_CLR_ROUTE;
        x.filed = 1;
        x.route[0] = '\0';
    } else if (strcmp(cmd, "cm") == 0)
        up_to(&x, SBX_CLR_MAINTAIN, c->pub.on_ground ? c->dep_alt : c->hold_alt);
    else if (strcmp(cmd, "cvia") == 0)
        up_to(&x, SBX_CLR_VIA, c->pub.on_ground ? c->dep_alt : c->fms.top > 0.0 ? 0.0 : c->hold_alt);
    else if (strcmp(cmd, "rwy") == 0 && c->pub.on_ground && c->plan != NULL) {
        copy_str(x.runway, sizeof x.runway, c->plan->rwy_dep);
        x.has |= SBX_CLR_RUNWAY;
        sid_of(c, &x);
    } else
        return;
    stays_lifted(c, &before, &x);
    keep(c, &x);
}

void clr_filed_again(sbx_sim *s, ac *c)
{
    char text[SBX_CLR_MAX + 8u];
    sbx_clearance x;
    uint32_t id = c->pub.id;
    if (c->pub.clr[0] == '\0' || !c->pub.on_ground)
        return;
    has(c, &x);
    x.has &= ~(unsigned)SBX_CLR_ROUTE; /* the new one is the route now */
    x.route[0] = '\0';
    x.filed = 0;
    if (sbx_clr_write(&x, c->pub.clr, sizeof c->pub.clr) != 0 || c->pub.clr[0] == '\0')
        copy_str(c->pub.clr, sizeof c->pub.clr, "rte filed");
    text_snprintf(text, sizeof text, "clr %s", c->pub.clr);
    s->depth++; /* a part of what is done now */
    c->pub.clr[0] = '\0';
    if (sbx_sim_command(s, id, text, NULL, NULL) != 0 && (c = sim_get(s, id)) != NULL) {
        c->dep_alt = -1.0;
        sim_say(s, SBX_SAY_NOTICE, c, TL(s->cfg.lang, sweatbox_notice_clearance_gone), c->pub.callsign);
    }
    s->depth--;
}

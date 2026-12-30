/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* "Number two, follow EIN123": in the circuit an aircraft lands behind another one that comes down before it.
 *
 * Before every step it is worked out how far both still have to fly, and whether that leaves the distance that the two
 * types need (after_room). As long as it does not, the aircraft is slower where it can be, and on downwind it goes on
 * instead of turning base (pattern.c), also until the other one has turned. It ends when the other one has landed, or does not land there any more. */
#include <math.h>
#include <string.h>

#include "sweatbox/fms.h"
#include "sweatbox/internal.h"
#include "text/sweatbox.h"

#define MOST_NM 15.0                /* one that is farther out is not followed yet */
#define JUMP_FT (1.5 * NM_FT)       /* so much farther in one step: it goes around, or was sent another way */
#define PAST_NM(t) ((t)->weight == 'S' ? 4.0 : 7.0) /* so far past its base turn it says that it is far out; three times that, and it turns */

static int circuit(const ac *c) { return !c->pub.on_ground && (c->nav == NAV_LEG || c->nav == NAV_PATH) && c->leg >= SBX_ST_UPWIND && c->leg <= SBX_ST_FINAL; }

int follow_leg(const ac *o) { return circuit(o) ? o->leg : SBX_ST_FINAL; }

/* Two landings that have to do with each other: on one runway, or on two whose finals or pavements cross. */
static int meets(const rwview *a, const rwview *b)
{
    double t;
    if (a->surf == b->surf)
        return a->end == b->end;
    return seg_cross(rw_at(a, a->thr - 5.0 * NM_FT, 0.0), rw_at(a, a->len, 0.0), rw_at(b, b->thr - 5.0 * NM_FT, 0.0), rw_at(b, b->len, 0.0), &t);
}

/* Feet of flight to the threshold. */
static double to_fly(const ac *o, const rwview *rv)
{
    double d = circuit(o) ? pattern_to_go(o, rv) : o->nav == NAV_FMS ? fms_to_runway(o) : -1.0;
    return d >= 0.0 || circuit(o) ? d : sbx_xy_dist(o->p, rw_at(rv, rv->thr, 0.0));
}

/* And the circles before that. One that orbits has at least one more to do. */
static double circles_ft(const ac *o)
{
    double deg = o->man == MAN_ORBIT ? 360.0 : o->man == MAN_360 ? fmax(o->man_left, 0.0) + 360.0 * (o->man_n > 1 ? o->man_n - 1 : 0) : 0.0;
    return deg > 0.0 ? deg * RAD * turn_radius_air(o, fmax(air_tas(o), 40.0), 1.0, 0.0, 360.0) : 0.0;
}

/* How fast it is over the ground so many feet before the threshold, feet a second, about: most of that is its final, on that course. */
static double fps_at(const ac *c, double course, double ft)
{
    return air_gs(c, course, air_true(c, fmax(fmin(final_speed(c, fmax(ft, 0.0) / NM_FT), fmax(air_ias(c), c->t->base_kt)), 20.0))) * KT;
}

/* As slow as it can be on final. */
static double slow_fps(const ac *c, double course) { return air_gs(c, course, air_true(c, fmax(c->t->base_kt, c->t->final_kt))) * KT; }

/* The least feet of flight between them, now and when the other one lands. */
static double between(const ac *c, const rwview *me, double mine, const ac *o, const rwview *to, double theirs)
{
    double now = mine - theirs;
    int i;
    for (i = 0; i < 400 && theirs > 0.0 && mine > 0.0; i++) {
        theirs -= fps_at(o, to->course, theirs) * 4.0;
        mine -= fps_at(c, me->course, mine) * 4.0;
    }
    return fmin(now, mine);
}

/* Where it is on its leg, or will come onto it. */
static xy on_leg(const ac *c) { return c->nav == NAV_PATH ? dubins_at(&c->path, c->path.total).p : c->p; }

/* So many feet before the threshold its final begins, for one that is on base. */
static double final_ft(const ac *c, const rwview *rv) { return follow_leg(c) == SBX_ST_BASE ? fmax(rv->thr - rw_u(rv, on_leg(c)), 0.0) : 1e12; }

/* Both are on base or final: the least feet between them until the first one lands, in a straight line, which is up to a third less than
 * along their ways when one is on base. At the worst: c is as slow as it can be from now on, and so is the other one if it has to
 * keep its distance itself. */
static double nearest(const ac *c, const rwview *me, double mine, const ac *o, const rwview *to, double theirs)
{
    int same = me->surf == to->surf, i;
    double f = same ? final_ft(c, me) : 1e12, g = same ? final_ft(o, to) : 1e12, least = 1e12;
    for (i = 0; i < 400; i++) {
        least = fmin(least, hypot(fmin(mine, f) - fmin(theirs, g), fmax(mine - f, 0.0) - fmax(theirs - g, 0.0)));
        if (mine <= 0.0 || theirs <= 0.0)
            break;
        theirs -= (o->after != 0 ? fmin(slow_fps(o, to->course), fps_at(o, to->course, theirs)) : fps_at(o, to->course, theirs)) * 4.0;
        mine -= slow_fps(c, me->course) * 4.0;
    }
    return least;
}

/* c has not begun its base yet: does o come before it? */
static int before(const ac *c, const rwview *me, double mine, const ac *o, const rwview *to, double theirs)
{
    int leg = follow_leg(o), first;
    xy p = on_leg(c), q;
    double u, v;
    if (leg == SBX_ST_BASE || leg == SBX_ST_FINAL)
        return 1; /* however far out: c goes on until that one is past */
    if (me->surf != to->surf)
        return theirs < mine;
    q = on_leg(o);
    u = rw_u(me, p);
    v = rw_u(to, q);
    first = leg != c->leg ? leg > c->leg : leg == SBX_ST_UPWIND ? v > u : leg == SBX_ST_DOWNWIND ? v < u : fabs(rw_w(to, q)) > fabs(rw_w(me, p));
    if (first ? o->nav == NAV_LEG : c->nav == NAV_LEG)
        return first;
    return theirs < mine; /* the one that would be first is still on its way there */
}

/* Is c behind o already, or behind one that is? */
static int follows_it(sbx_sim *s, const ac *o, const ac *c)
{
    int n;
    for (n = 0; o != NULL && o->after != 0 && circuit(o) && n < 100; n++) {
        if (o->after == c->pub.id)
            return 1;
        o = sim_get(s, o->after);
    }
    return 0;
}

/* Another one that lands behind o already, or NULL. Two of them would come down side by side. */
static const ac *taken(const sbx_sim *s, const ac *c, const ac *o)
{
    size_t i;
    for (i = 0; i < s->st.n; i++) {
        const ac *a = &s->st.a[i];
        if (a != c && a->after == o->pub.id && !a->dead && circuit(a))
            return a;
    }
    return NULL;
}

int follow_can(sbx_sim *s, const ac *c, const ac *o, char *err, size_t cap)
{
    text_lang l = s->cfg.lang;
    const char *cs = o->pub.callsign, *there = sim_same_field(c, o) ? lands_at(s, o) : "";
    rwview me, to;
    double mine, theirs, straight;
    if (c == o)
        copy_str(err, cap, TL(l, sweatbox_refused_after_itself));
    else if (!circuit(c) || ground_rolling_view(s, c, &me) != 0)
        copy_str(err, cap, TL(l, sweatbox_refused_not_in_pattern));
    else if (o->pub.on_ground)
        text_snprintf(err, cap, TL(l, sweatbox_refused_after_on_ground), cs);
    else if (there[0] == '\0' || rw_find(&s->f->g, there, &to) != 0)
        text_snprintf(err, cap, TL(l, sweatbox_refused_after_not_landing), cs);
    else if (!meets(&me, &to))
        text_snprintf(err, cap, TL(l, sweatbox_refused_after_other_runway), cs, there);
    else if (follows_it(s, o, c))
        text_snprintf(err, cap, TL(l, sweatbox_refused_after_each_other), cs);
    else {
        mine = pattern_to_go(c, &me);
        theirs = to_fly(o, &to);
        straight = sbx_xy_dist(o->p, rw_at(&to, to.thr, 0.0)) / NM_FT;
        if (on_final(o) && rw_u(&to, o->p) > to.thr)
            text_snprintf(err, cap, TL(l, sweatbox_refused_after_over_runway), cs);
        else if (c->leg >= SBX_ST_BASE && follow_leg(o) < SBX_ST_BASE)
            text_snprintf(err, cap, TL(l, sweatbox_refused_after_not_turned), cs);
        else if (c->leg >= SBX_ST_BASE ? theirs >= mine : !before(c, &me, mine, o, &to, theirs))
            text_snprintf(err, cap, TL(l, sweatbox_refused_after_behind), cs);
        else if (c->leg >= SBX_ST_BASE && nearest(c, &me, mine, o, &to, theirs) < 0.5 * room_nm(o, c) * NM_FT)
            text_snprintf(err, cap, TL(l, sweatbox_refused_after_close), cs);
        else if (straight > MOST_NM)
            text_snprintf(err, cap, TL(l, sweatbox_refused_after_far), cs, (int)floor(straight + 0.5));
        else if (taken(s, c, o) != NULL)
            text_snprintf(err, cap, TL(l, sweatbox_refused_after_taken), taken(s, c, o)->pub.callsign, cs, taken(s, c, o)->pub.callsign);
        else
            return 0;
    }
    return -1;
}

void follow_no_more(ac *c)
{
    c->after = 0;
    c->after_far = c->after_turns = 0;
    c->after_ft = c->after_room = 0.0;
}

void follow_begin(sbx_sim *s, ac *c, const ac *o)
{
    rwview to;
    follow_no_more(c);
    c->after = o->pub.id;
    c->extend = c->short_app = 0;
    if (rw_find(&s->f->g, lands_at(s, o), &to) == 0)
        c->after_ft = to_fly(o, &to);
}

const ac *follow_whom(sbx_sim *s, const ac *c) { return c->after != 0 && circuit(c) ? sim_get(s, c->after) : NULL; }

/* It flies its circuit as if nobody were ahead: its base turn is here now, if it is past it. */
static void alone(ac *c, const rwview *me)
{
    follow_no_more(c);
    pattern_base_here(c, me);
}

void follow_step(sbx_sim *s, ac *c)
{
    text_lang l = s->cfg.lang;
    ac *o = sim_get(s, c->after);
    const char *there;
    rwview me, to;
    double theirs, room, past;
    if (!circuit(c) || ground_rolling_view(s, c, &me) != 0 || (on_final(c) && rw_u(&me, c->p) > me.thr)) {
        follow_no_more(c); /* it was told something else, or lands itself */
        return;
    }
    if (o == NULL || o->dead) {
        alone(c, &me);
        sim_report(s, c, "%s", TL(l, sweatbox_report_after_gone));
        return;
    }
    if (o->pub.on_ground) {
        alone(c, &me);
        return;
    }
    there = sim_same_field(c, o) ? lands_at(s, o) : "";
    if (there[0] == '\0' || rw_find(&s->f->g, there, &to) != 0 || !meets(&me, &to)) {
        alone(c, &me);
        sim_report(s, c, TL(l, sweatbox_report_after_away), o->pub.callsign);
        return;
    }
    if (on_final(o) && rw_u(&to, o->p) > to.thr) {
        alone(c, &me);
        return;
    }
    theirs = to_fly(o, &to);
    room = between(c, &me, pattern_to_go(c, &me) + circles_ft(c), o, &to, theirs + circles_ft(o)) - room_nm(o, c) * NM_FT;
    if (circuit(o) && theirs > c->after_ft + JUMP_FT && room < 0.0) { /* an approach can have a turn in a hold, which is as far */
        alone(c, &me);
        sim_report(s, c, TL(l, sweatbox_report_after_away), o->pub.callsign);
        return;
    }
    c->after_ft = theirs;
    c->after_room = room;
    c->after_turns = room >= 0.0 && follow_leg(o) >= SBX_ST_BASE; /* never before the other one: nobody knows when that turns */
    if (c->after_turns) {
        if (c->man == MAN_NONE)
            pattern_base_here(c, &me);
        return;
    }
    past = c->nav == NAV_LEG && c->leg == SBX_ST_DOWNWIND ? c->u_base - rw_u(&me, c->p) : 0.0;
    if (past > 3.0 * PAST_NM(c->t) * NM_FT) {
        alone(c, &me);
        sim_report(s, c, TL(l, sweatbox_report_after_long), o->pub.callsign);
    } else if (past > PAST_NM(c->t) * NM_FT && !c->after_far) {
        c->after_far = 1;
        sim_report(s, c, TL(l, sweatbox_report_after_far), o->pub.callsign);
    }
}

double follow_kt(const ac *c, double kt, double slow)
{
    if (c->after == 0 || slow >= kt)
        return kt;
    return slow + (kt - slow) * clampd(c->after_room / NM_FT, 0.0, 1.0);
}

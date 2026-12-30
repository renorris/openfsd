/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "fms_fly.h"

#include <math.h>
#include <string.h>

#include "nav_world.h"

void (*fly_weather)(sbx_sim *s);

sbx_sim *fly_world(void)
{
    sbx_sim_config cfg;
    sbx_apt a;
    const sbx_nav *n = nav_world();
    sbx_sim *s;
    buf text;
    char err[200] = "";
    memset(&cfg, 0, sizeof cfg);
    cfg.seed = 5;
    cfg.say = play_hear;
    s = sbx_sim_new(&cfg);
    buf_init(&text, SBX_FILE_MAX);
    T_EQ_INT(nav_world_apt(&a), 0);
    T_EQ_INT(sbx_airport_write(&a, &text), 0);
    T_EQ_INT(sbx_sim_set_airport_file(s, buf_slice(&text), err, sizeof err), 0);
    buf_free(&text);
    sbx_apt_free(&a);
    T_ASSERT(n != NULL);
    sbx_sim_set_nav(s, n, "world.nav");
    sbx_nav_drop(n);
    if (fly_weather != NULL)
        fly_weather(s);
    play_heard[0] = '\0';
    sbx_check_init(&play_check);
    return s;
}

sbx_nav_pt fly_pt(const sbx_sim *s, const char *id)
{
    sbx_nav_pt q;
    sbx_pt here;
    uint32_t i;
    const sbx_nav_pt *p;
    memset(&q, 0, sizeof q);
    here.lat = NAV_WORLD_LAT;
    here.lon = NAV_WORLD_LON;
    i = sbx_nav_find(sbx_sim_nav(s), id, here, "XXDB", 0);
    p = i == SBX_NAV_NONE ? NULL : sbx_nav_point(sbx_sim_nav(s), i);
    if (p == NULL)
        t_fail(__FILE__, __LINE__, "no point %s", id);
    return p != NULL ? *p : q;
}

ac *fly_ac(sbx_sim *s, const char *type, sbx_pt at, double alt, double hdg, double kt)
{
    const sbx_type *t = sbx_type_find(type);
    char line[80];
    uint32_t id;
    ac *c;
    snprintf(line, sizeof line, "i %s -90 20 8000 %s", t->engine == 'P' ? "s p" : t->engine == 'T' ? "l t" : t->weight == 'H' ? "h j" : "l j", type);
    id = play_add(s, line);
    c = sim_get(s, id);
    ac_place(s, c, at, alt, hdg, fmin(kt, fmin(t->cruise_kt, air_shown_at(c, sbx_type_max_kt(t, alt), alt))));
    c->want = hdg;
    c->hold_alt = alt;
    c->pub.cruise_ft = 35000;
    ac_refresh(s, c);
    return c;
}

/* ---- plans ------------------------------------------------------------------------- */

fleg *fly_leg(fdraft *d, int term, const char *name, sbx_pt at)
{
    fleg *l = fdraft_add(d, d->n);
    l->d.term = (unsigned char)term;
    l->d.flags = SBX_NL_TRUE;
    if (name != NULL) {
        snprintf(l->fix.id, sizeof l->fix.id, "%s", name);
        l->fix.kind = SBX_NV_FIX;
        l->fix.pos = at;
    }
    return l;
}

fleg *fly_course(fdraft *d, int term, const char *name, sbx_pt at, double crs)
{
    fleg *l = fly_leg(d, term, name, at);
    l->d.course = l->crs_true = (float)sbx_norm360(crs);
    return l;
}

void fly_alt(fleg *l, int kind, int ft)
{
    l->d.alt = (unsigned char)kind;
    l->d.alt1 = ft;
}

void fly_rec(fleg *l, const char *name, int kind, sbx_pt at)
{
    snprintf(l->rec.id, sizeof l->rec.id, "%s", name);
    l->rec.kind = (unsigned char)kind;
    l->rec.pos = at;
}

void fly_plan(sbx_sim *s, ac *c, fdraft *d)
{
    fplan *p = fdraft_plan(s, d);
    T_ASSERT(p != NULL);
    fms_take(s, c, p, 0, FHOW_PLAN, 0.0, 1);
}

/* ---- watching ------------------------------------------------------------------------ */

void flown_begin(flown *f, sbx_sim *s, uint32_t id)
{
    const ac *c = sim_get(s, id);
    size_t i;
    memset(f, 0, sizeof *f);
    f->s = s;
    f->id = id;
    f->p = fplan_keep(c->plan);
    f->leg = c->fms.leg;
    for (i = 0; i < sizeof f->at / sizeof f->at[0]; i++)
        f->at[i].nm = 1e9;
    f->at[f->leg].from = fms_pose(c);
    f->at[f->leg].from_alt = c->pub.alt_ft;
}

void flown_end(flown *f)
{
    fplan_drop(f->p);
    f->p = NULL;
}

/* The course the plan has where a leg begins, < 0: none. */
static double begins(const flown *f, int leg)
{
    const fplan *p = f->p;
    sbx_pt at;
    double crs = -1.0;
    if ((size_t)leg >= p->n)
        return -1.0;
    if (leg > 0 && fleg_ends_at_fix(&p->v[leg - 1]) && fpath_begins(p, (size_t)leg, p->v[leg - 1].fix.pos, &crs) == 0)
        return crs;
    if (p->v[leg].crs_true >= 0.0f)
        return (double)p->v[leg].crs_true;
    if (fpath_line(p, (size_t)leg, &at, &crs) == 0)
        return crs;
    return leg > 0 && p->v[leg].fix.kind != 0 && p->v[leg - 1].fix.kind != 0 ? sbx_bearing(p->v[leg - 1].fix.pos, p->v[leg].fix.pos) : -1.0;
}

static void beside(flown *f, const ac *c)
{
    const fleg *l = &f->p->v[f->leg];
    flown_leg *o = &f->at[f->leg];
    const sbx_nav_pt *m = l->d.term == SBX_PT_RF ? &l->center : &l->rec;
    if ((l->d.term == SBX_PT_TF || l->d.term == SBX_PT_CF) && c->fms.how == FHOW_PLAN) {
        fseg g;
        double right, crs;
        memset(&g, 0, sizeof g);
        if (fpath_line(f->p, (size_t)f->leg, &g.p, &g.h) != 0)
            return;
        fseg_where(&g, c->pub.pos, 0.0, &right, &crs);
        right = fabs(right) / NM_FT;
        if (right < 0.05 && fabs(sbx_angle(crs, c->pub.track)) < 3.0)
            f->settled = 1;
        if (f->settled)
            o->line = fmax(o->line, right);
    } else if ((l->d.term == SBX_PT_RF || l->d.term == SBX_PT_AF) && m->kind != 0) {
        double e = fabs(sbx_dist_nm(m->pos, c->pub.pos) - sbx_dist_nm(m->pos, l->fix.pos));
        if (e < 0.05)
            f->settled = 1;
        if (f->settled || l->d.term == SBX_PT_RF)
            o->arc = fmax(o->arc, e);
    }
}

void flown_step(flown *f)
{
    const ac *c;
    int i;
    play_step(f->s);
    f->t += DT;
    c = sim_get(f->s, f->id);
    if (c == NULL || c->plan != f->p)
        return;
    for (i = c->fms.leg - 1; i <= c->fms.leg; i++) {
        double d;
        if (i < 0 || (size_t)i >= f->p->n || f->p->v[i].fix.kind == 0 || c->fms.hold_n > 1)
            continue;
        d = sbx_dist_nm(c->pub.pos, f->p->v[i].fix.pos);
        if (d < f->at[i].nm) {
            f->at[i].nm = d;
            f->at[i].alt = c->pub.alt_ft;
            f->at[i].kt = c->pub.ias_kt;
            f->at[i].wind = hypot(c->felt.u, c->felt.v);
        }
    }
    if (c->fms.leg != f->leg) {
        double next = begins(f, c->fms.leg);
        flown_leg *o = &f->at[f->leg];
        o->to = fms_pose(c);
        o->to_alt = c->pub.alt_ft;
        o->to_s = f->t;
        o->turn = next >= 0.0 ? fabs(sbx_angle(c->pub.hdg, next)) : 0.0;
        for (i = f->leg; i < c->fms.leg; i++)
            f->at[i].flown = 1;
        f->leg = c->fms.leg;
        f->settled = 0;
        f->at[f->leg].from = fms_pose(c);
        f->at[f->leg].from_alt = c->pub.alt_ft;
        f->at[f->leg].from_s = f->t;
    }
    if (c->nav == NAV_FMS && (size_t)f->leg < f->p->n)
        beside(f, c);
}

int flown_until(flown *f, double secs, int hold_ends)
{
    double end = f->t + secs;
    int held = 0;
    while (f->t < end) {
        const ac *c;
        flown_step(f);
        c = sim_get(f->s, f->id);
        if (c == NULL)
            return FLY_GONE;
        if (c->pub.on_ground && c->pub.st == SBX_ST_LANDING)
            return FLY_LANDED;
        if (c->pub.on_ground)
            continue;
        if (c->nav == NAV_HEADING && c->pub.st == SBX_ST_FLYING)
            return FLY_LEFT;
        held = c->fms.hold_n >= 2;
        if (hold_ends && held)
            return FLY_HOLDS;
        if (c->nav == NAV_FMS && (c->fms.told & FTOLD_WAITS))
            return FLY_WAITS;
    }
    return FLY_TIME;
}

int flown_leg_over(flown *f, int leg, double secs)
{
    double end = f->t + secs;
    while (f->t < end && f->leg <= leg && sim_get(f->s, f->id) != NULL && sim_get(f->s, f->id)->plan == f->p)
        flown_step(f);
    return f->leg > leg;
}

/* How far a turn past a fix leads by it: 1/cos of half the angle, for the radius it had there. */
static double cut(const flown *f, int i)
{
    const ac *c = sim_get(f->s, f->id);
    const fleg *l = &f->p->v[i];
    double turn = f->at[i].turn, v, r;
    if ((size_t)i + 1u < f->p->n && f->p->v[i + 1].on_line)
        turn = fmax(turn, fabs((double)f->p->v[i + 1].bend));
    if ((size_t)i + 1u >= f->p->n || (l->d.flags & SBX_NL_OVERFLY) || l->gap || c == NULL)
        return 0.1;
    if (turn > 125.0)
        return 3.0;
    v = (air_true_at(c, f->at[i].kt, f->at[i].alt) + f->at[i].wind + 15.0) * KT; /* at the worst place of the turn */
    r = fmax(v * v / (G_FT * tan(c->t->bank * 0.84 * RAD)), v / (3.0 * RAD));
    return 0.15 + 1.1 * r * (1.0 / cos(turn * 0.5 * RAD) - 1.0) / NM_FT;
}

void flown_judge(const flown *f, const char *what)
{
    size_t i;
    for (i = 0; i < f->p->n; i++) {
        const fleg *l = &f->p->v[i];
        const flown_leg *o = &f->at[i];
        double lo = -1e9, hi = 1e9;
        char z[16];
        if (!o->flown)
            continue;
        fleg_name(l, z, sizeof z);
        t_checks += 5;
        if (o->line > 0.1)
            t_fail(__FILE__, __LINE__, "%s: %.2f NM beside its line to %s", what, o->line, z);
        if (o->arc > (l->d.term == SBX_PT_RF ? 0.2 : 0.3))
            t_fail(__FILE__, __LINE__, "%s: %.2f NM from the arc to %s", what, o->arc, z);
        if (!fleg_ends_at_fix(l) || o->nm > 1e8)
            continue;
        if (o->nm > cut(f, (int)i))
            t_fail(__FILE__, __LINE__, "%s: %.2f NM from %s, not %.2f", what, o->nm, z, cut(f, (int)i));
        switch (l->d.alt) {
        case SBX_ALT_AT: lo = hi = l->d.alt1; break;
        case SBX_ALT_ABOVE: lo = l->d.alt1; break;
        case SBX_ALT_GLIDE: lo = l->d.alt2 > 0 ? l->d.alt2 : l->d.alt1; break;
        case SBX_ALT_BELOW: hi = l->d.alt1; break;
        case SBX_ALT_BETWEEN: lo = l->d.alt2, hi = l->d.alt1; break;
        default: break;
        }
        if (l->d.term == SBX_PT_HA || (i >= f->p->map && l->sec == FSEC_APPROACH)) /* the runway has its own checks */
            lo = -1e9, hi = 1e9;
        if (o->alt < lo - 110.0 || o->alt > hi + 110.0)
            t_fail(__FILE__, __LINE__, "%s: %s at %.0f ft, not %.0f to %.0f", what, z, o->alt, lo, hi);
        if ((l->d.spd == SBX_SPD_MOST || l->d.spd == SBX_SPD_AT) && o->kt > l->d.kt + 6.0)
            t_fail(__FILE__, __LINE__, "%s: %s at %.0f kt, limit %d", what, z, o->kt, (int)l->d.kt);
    }
}

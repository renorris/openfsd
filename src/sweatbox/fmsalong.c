/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* An aircraft that begins somewhere on the way of its flight plan, as if it had flown
 * there: at a fix, so many miles before or after one, before its destination, or at a
 * share of the way. Its altitude and speed come from flying the way before that place in
 * long steps, with the same code that flies it (fmsvert.c), so that whatever holds for
 * an aircraft that came the whole way holds for this one. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/fms.h"
#include "text/sweatbox.h"

#define BACK_NM 250.0      /* before the first fix it can come from outside the data, so far */
#define CLIMB_NM 260.0     /* nobody climbs for longer than that */
#define DOWN_NM 230.0      /* and nobody has to look further back for how it came down */
#define OFF_NM 3.0         /* the first miles after a take-off belong to the runway */
#define STEP_NM 0.5        /* the long steps, while it climbs or descends */
#define LEVEL_NM 2.5       /* and while it is level */
#define SMALL_FPM 1000.0   /* it only corrects its altitude */
#define QUIET 1000000      /* fmsstate.unable: it says nothing about limits */

/* ---- the way of a plan, in miles --------------------------------------------------------- */

typedef struct {
    int leg;               /* it flies that leg here, and the piece ends at its fix */
    int how;               /* FHOW_*: straight there where the leg has no line of its own */
    sbx_pt a, b;
    double from, nm;       /* miles from where the way begins, and how long it is */
    double longer;         /* so many times as long is what it flies there: past a fix it goes out and turns back, on a departure */
    sbx_pt mid;            /* an arc: around that place, */
    double r;              /* miles; 0: straight */
    int dir;               /* 1 right, -1 left */
} piece;

struct fms_line {
    piece *v;
    size_t n;
    double least, most;    /* the places that there are on it */
    double all;            /* miles to the destination, also where the plan ends before it */
    int begins;            /* it begins at the airport it departs from */
};

static double end_of(const piece *q) { return q->from + q->nm; }

static const sbx_nav_pt *airport(sbx_sim *s, const char *name)
{
    uint32_t i = name[0] != '\0' && s->nav != NULL ? fnav_find(s, name, s->f->g.pl.o, NULL, 1u << SBX_NV_AIRPORT) : SBX_NAV_NONE;
    return i != SBX_NAV_NONE ? sbx_nav_point(s->nav, i) : NULL;
}

/* Where it takes off, and how high that is: 0, or -1: not known. */
static int takes_off(sbx_sim *s, const fplan *p, sbx_pt *at, double *elev)
{
    const sbx_nav_pt *q;
    int k = sim_slot(s, p->dep);
    if (p->dep[0] == '\0')
        return -1;
    if (k >= 0) {
        *at = sim_field_of(s, (unsigned)k)->g.pl.o;
        *elev = sim_field_of(s, (unsigned)k)->apt.field_ft;
        return 0;
    }
    if ((q = airport(s, p->dep)) == NULL)
        return -1;
    *at = q->pos;
    *elev = (double)q->elev_ft;
    return 0;
}

static int plain(const fleg *l) { return fleg_ends_at_fix(l) && !fleg_is_hold(l) && l->d.term != SBX_PT_PI; }

/* A piece of the way that ends with leg i, from a. */
static void put_piece(fms_line *o, const fplan *p, size_t i, sbx_pt a, int linked, double flown)
{
    const fleg *l = &p->v[i];
    piece *q = &o->v[o->n];
    memset(q, 0, sizeof *q);
    q->leg = (int)i;
    q->a = a;
    q->b = l->fix.pos;
    q->from = o->n > 0 ? o->v[o->n - 1u].from + o->v[o->n - 1u].nm : 0.0;
    q->nm = sbx_dist_nm(a, q->b);
    q->how = linked && l->on_line ? FHOW_PLAN : FHOW_DIRECT;
    if (q->how == FHOW_PLAN && (l->d.term == SBX_PT_RF || l->d.term == SBX_PT_AF)) {
        q->mid = l->d.term == SBX_PT_RF ? l->center.pos : l->rec.pos;
        q->r = sbx_dist_nm(q->mid, q->b);
        q->dir = l->d.turn == 'L' ? -1 : 1;
        q->nm = (double)l->nm;
    }
    if (q->nm > 0.05) {
        q->longer = clampd(flown / q->nm, 1.0, 4.0);
        o->n++;
    }
}

fms_line *fms_line_of(sbx_sim *s, const ac *c)
{
    const fplan *p = c->plan;
    fms_line *o;
    size_t i, end = p->app_at, first = p->n;
    sbx_pt at;
    double elev, rest = 0.0, flown = 0.0;
    int have, linked = 0;
    if (nav_spend(s, 20u * p->n) || (o = calloc(1, sizeof *o)) == NULL)
        return NULL;
    if ((o->v = calloc(p->n + 1u, sizeof *o->v)) == NULL) {
        free(o);
        return NULL;
    }
    if (p->app_at < p->n && p->faf < p->n) /* on an approach up to the final: behind that it is about to land */
        end = p->faf + 1u;
    have = o->begins = takes_off(s, p, &at, &elev) == 0;
    for (i = 0; i < end && i < p->missed_at && i < p->n; i++) {
        flown += (double)p->v[i].nm;
        if (!plain(&p->v[i])) {
            linked = 0;
            continue;
        }
        if (have)
            put_piece(o, p, i, at, linked, flown);
        else
            first = i;
        at = p->v[i].fix.pos;
        linked = !p->v[i].gap;
        have = 1;
        flown = 0.0;
    }
    if (!o->begins && first < p->n) { /* it came from somewhere: straight in to the first fix */
        double h = o->n > 0 ? sbx_bearing(o->v[0].a, o->v[0].b) : p->there.kind != 0 ? sbx_bearing(at, p->there.pos) : 0.0;
        piece *q = o->v;
        memmove(o->v + 1, o->v, o->n * sizeof *o->v);
        o->n++;
        memset(q, 0, sizeof *q);
        q->leg = (int)first;
        q->how = FHOW_DIRECT;
        q->b = p->v[first].fix.pos;
        q->a = sbx_offset(q->b, h + 180.0, BACK_NM);
        q->from = -BACK_NM;
        q->nm = BACK_NM;
        q->longer = 1.0;
    }
    if (o->n == 0) {
        fms_line_free(o);
        return NULL;
    }
    o->least = o->begins ? OFF_NM : -BACK_NM;
    o->most = end_of(&o->v[o->n - 1u]);
    if (p->map < p->n) {
        for (i = (size_t)o->v[o->n - 1u].leg + 1u; i <= p->map; i++)
            rest += (double)p->v[i].nm;
        rest += (double)p->to_rwy;
    } else if (p->there.kind != 0)
        rest = sbx_dist_nm(at, p->there.pos);
    o->all = o->most + rest;
    return o;
}

void fms_line_free(fms_line *o)
{
    if (o != NULL)
        free(o->v);
    free(o);
}

static size_t piece_at(const fms_line *o, double x)
{
    size_t i;
    for (i = 0; i + 1u < o->n && x >= end_of(&o->v[i]) - 1e-6; i++)
        ;
    return i;
}

/* Where that is, as if it turned right over each fix. */
static gpose on_piece(const piece *q, double x)
{
    double left = clampd(q->from + q->nm - x, 0.0, q->nm);
    gpose o;
    if (q->r > 0.0) {
        double b = sbx_bearing(q->mid, q->b) - q->dir * left / q->r / RAD;
        o.p = sbx_offset(q->mid, sbx_norm360(b), q->r);
        o.h = sbx_norm360(b + 90.0 * q->dir);
        return o;
    }
    o.h = sbx_bearing(q->b, q->a);
    o.p = left > 0.0 ? sbx_offset(q->b, o.h, left) : q->b;
    o.h = left > 0.05 ? sbx_bearing(o.p, q->b) : sbx_norm360(o.h + 180.0);
    return o;
}

/* ---- which place ---------------------------------------------------------------------------- */

int fms_spot_read(const char *w, fms_spot *o)
{
    size_t n = strlen(w), k = n;
    double v;
    memset(o, 0, sizeof *o);
    if (n > 1u && w[n - 1u] == '%') {
        char z[16];
        if (n > sizeof z)
            return -1;
        copy_str(z, n, w);
        if (word_num(z, 0.0, 100.0, &v) != 0)
            return -1;
        o->kind = FSPOT_SHARE;
        o->share = v / 100.0;
        return 0;
    }
    while (k > 0 && ((w[k - 1u] >= '0' && w[k - 1u] <= '9') || w[k - 1u] == '.'))
        k--;
    if (k > 1u && k < n && (w[k - 1u] == '-' || w[k - 1u] == '+')) {
        if (word_num(w + k, 0.0, 500.0, &v) != 0)
            return -1;
        o->nm = w[k - 1u] == '-' ? -v : v;
        n = k - 1u;
    }
    if (n == 0 || n >= sizeof o->name)
        return -1;
    o->kind = FSPOT_NAME;
    copy_upper(o->name, n + 1u, w);
    return 0;
}

/* Where a procedure begins whose first leg ends piece i: at the fix before it, which can belong to the airway that leads there. */
static double begins_at(const fms_line *o, const fplan *p, size_t i)
{
    return i > 0 && o->v[i].how == FHOW_PLAN && p->v[o->v[i].leg].d.term != SBX_PT_IF ? end_of(&o->v[i - 1u]) : end_of(&o->v[i]);
}

/* Miles from the beginning to a fix by its name, or to where a departure, an arrival or an airport of the route is. 0, or -1. */
static int named(const fms_line *o, const fplan *p, const char *name, double *x)
{
    size_t i;
    if (strcmp(name, p->arr) == 0) {
        *x = o->all;
        return 0;
    }
    if (o->begins && strcmp(name, p->dep) == 0) {
        *x = 0.0;
        return 0;
    }
    for (i = 0; i < o->n; i++) {
        const fleg *l = &p->v[o->v[i].leg];
        char z[16];
        fleg_name(l, z, sizeof z);
        if (sbxt_ieq(slice_cstr(z), name)) {
            *x = end_of(&o->v[i]);
            return 0;
        }
        if (l->sec != FSEC_ENROUTE && l->via[0] != '\0' && sbxt_ieq(slice_cstr(l->via), name)) {
            *x = begins_at(o, p, i);
            return 0;
        }
    }
    return -1;
}

/* Where an instructor would want it at this airport: an arrival before the first fix of its STAR; one that flies through where it comes into the
 * airport's area; one that has departed there where its departure ends. */
static double usual(const sbx_sim *s, const fms_line *o, const fplan *p)
{
    int here = sim_have(s) && !fms_not_here(s, p), from = sim_have(s) && sbxt_ieq(slice_cstr(p->dep), s->f->apt.icao);
    double x, best = -1.0, near = 1e9;
    size_t i;
    if (here && p->arr[0] != '\0') {
        for (i = 0; i < o->n; i++)
            if (p->v[o->v[i].leg].sec == FSEC_STAR)
                break;
        if (i < o->n)
            return begins_at(o, p, i) - FSPOT_BEFORE;
        return fmin(o->all - FSPOT_OUT, end_of(&o->v[o->n - 1u]) - FSPOT_BEFORE);
    }
    if (from) {
        for (i = o->n; i-- > 0;)
            if (p->v[o->v[i].leg].sec == FSEC_SID)
                return end_of(&o->v[i]);
        return FSPOT_OUT;
    }
    for (x = o->begins ? FSPOT_OUT : -BACK_NM; x < o->most; x += 2.0) {
        double d = sbx_dist_nm(on_piece(&o->v[piece_at(o, x)], x).p, s->f->g.pl.o);
        if (d < FMS_AREA_NM)
            return x;
        if (d < near) {
            near = d;
            best = x;
        }
    }
    return best;
}

int fms_spot_at(sbx_sim *s, const ac *c, const fms_line *o, const fms_spot *w, double *x, fms_answer *a)
{
    const fplan *p = c->plan;
    text_lang l = s->cfg.lang;
    char z[16];
    switch (w->kind) {
    case FSPOT_SHARE:
        *x = w->share * o->all;
        break;
    case FSPOT_NAME:
        if (named(o, p, w->name, x) != 0) {
            (void)fms_refuse(s, a, TL(l, sweatbox_fms_not_on_route), w->name);
            return 1;
        }
        *x += w->nm;
        break;
    default:
        *x = clampd(usual(s, o, p), o->least, o->most);
        break;
    }
    fleg_name(&p->v[o->v[o->n - 1u].leg], z, sizeof z);
    if (*x > o->most + 0.05)
        return p->map < p->n ? fms_refuse(s, a, TL(l, sweatbox_fms_too_near), o->all - o->most)
                             : fms_refuse(s, a, TL(l, sweatbox_fms_route_ends), z, o->all - o->most);
    if (*x < o->least - 0.05) {
        if (!o->begins)
            return fms_refuse(s, a, "%s", TL(l, sweatbox_fms_too_far_before));
        if (w->kind != FSPOT_SHARE)
            return fms_refuse(s, a, TL(l, sweatbox_fms_still_taking_off), p->dep, o->least);
    }
    *x = clampd(*x, o->least, o->most);
    return 0;
}

/* ---- how high, and how fast -------------------------------------------------------------------- */

/* What it does there about its altitude: feet a minute. */
static double wants_vs(sbx_sim *s, ac *g)
{
    want w;
    memset(&w, 0, sizeof w);
    g->fms.unable = QUIET;
    fms_vertical(s, g, &w);
    return w.vs;
}

/* No higher than one is there who goes down in time. */
static void settle(sbx_sim *s, ac *g)
{
    double lo = fms_ground(s, g) + 500.0, hi = g->pub.alt_ft;
    int i;
    ac z = *g;
    if (hi <= lo || wants_vs(s, &z) > -1.0)
        return;
    for (i = 0; i < 16; i++) {
        double h = 0.5 * (lo + hi);
        z = *g;
        z.pub.alt_ft = h;
        z.fms.level = fmin(z.fms.level, h);
        if (wants_vs(s, &z) < -1.0)
            hi = h;
        else
            lo = h;
    }
    g->pub.alt_ft = lo;
    g->fms.level = fmin(g->fms.level, lo);
}

static void put_on(sbx_sim *s, ac *g, const fms_line *o, size_t i, double x)
{
    gpose q = on_piece(&o->v[i], x);
    g->pub.pos = q.p;
    air_there(s, g, q.h);
}

/* Past the fixes in front of piece i. */
static void past(ac *g, const fms_line *o, size_t i)
{
    int k;
    for (k = g->fms.leg > 0 ? g->fms.leg : 0; k < o->v[i].leg; k++)
        fms_passed(g, (size_t)k);
    g->fms.leg = o->v[i].leg;
}

/* The miles more that it flies behind piece i where it turns nearly right round: past the fix, round, and back onto its line at 45 degrees. */
static double round_nm(const ac *g, const fms_line *o, size_t i)
{
    const piece *q = &o->v[i];
    double deg;
    if (i + 1u >= o->n || q[0].r > 0.0 || q[1].r > 0.0)
        return 0.0;
    deg = fabs(sbx_angle(sbx_bearing(q[0].a, q[0].b), sbx_bearing(q[1].a, q[1].b)));
    return deg <= 120.0 ? 0.0 : fms_cond(g, air_tas(g)).r / NM_FT * (deg * RAD - sin(deg * RAD) + 0.41 * (1.0 - cos(deg * RAD)));
}

/* The speed that it reads where it is: as its plan says, and never faster than the law. */
static double knots_here(sbx_sim *s, const ac *g) { return speed_limits(g, fmin(fms_knots(s, g, NULL), law_most(s, g))); }

/* Flies g, which is not there yet, to x in long steps. */
static void fly_to(sbx_sim *s, ac *g, const fms_line *o, double x)
{
    const fplan *p = g->plan;
    sbx_pt off;
    double elev = 0.0, at = fmin(o->begins ? 0.5 : 0.0, x), kt, more = 0.0; /* more: the miles of a turn right round that are left */
    size_t i;
    int climbs = o->begins && x <= CLIMB_NM && takes_off(s, p, &off, &elev) == 0;
    fmsstate *f = &g->fms;
    if (!climbs)
        at = fmax(at, x - DOWN_NM);
    i = piece_at(o, at);
    put_on(s, g, o, i, at);
    past(g, o, i);
    f->filed = FFILED_UP;
    f->vnav = VNAV_VIA;
    g->hold_alt = f->level = g->pub.cruise_ft > 0 ? g->pub.cruise_ft : g->t->engine == 'J' ? 34000.0 : g->t->engine == 'T' ? 16000.0 : 6000.0;
    g->pub.alt_ft = climbs ? fmin(elev + 300.0, g->hold_alt) : g->hold_alt;
    fms_down_in_time(s, g);
    if (!climbs)
        settle(s, g);
    put_on(s, g, o, i, at); /* in the wind of that altitude */
    air_speed(g, knots_here(s, g));
    while (at < x - 1e-6) {
        double vs, nm, secs, up;
        fms_down_in_time(s, g);
        vs = wants_vs(s, g);
        nm = fmin(vs > -1.0 && vs < 1.0 && g->pub.alt_ft > g->hold_alt - 20.0 ? LEVEL_NM : STEP_NM, x - at);
        nm = more > 0.0 ? 0.0 : fmin(nm, fmax(end_of(&o->v[i]) - at, 0.02)); /* what holds at a fix is looked at there; and first the way round */
        g->pub.vs_fpm = vs;
        secs = (more > 0.0 ? fmin(more, 1.0) : nm * o->v[i].longer) * NM_FT / fmax(ac_fps(g), 60.0);
        more = fmax(more - 1.0, 0.0);
        kt = air_tas(g);
        kt += clampd(air_true(g, knots_here(s, g)) - kt, -g->t->decel * secs, g->t->accel * secs);
        air_set(g, kt, -1.0);
        up = f->goal - g->pub.alt_ft;
        g->pub.alt_ft += vs * up > 0.0 && fabs(vs) / 60.0 * secs > fabs(up) ? up : vs / 60.0 * secs; /* it levels off there */
        at += nm;
        while (i + 1u < o->n && at >= end_of(&o->v[i]) - 1e-6)
            more += round_nm(g, o, i++);
        put_on(s, g, o, i, at);
        past(g, o, i);
    }
    fms_down_in_time(s, g);
    g->pub.vs_fpm = wants_vs(s, g);
}

/* Beside a fix that it flies past in a turn: where it is in that turn, or -1: it is not in one there. *i: the piece it flies then. */
static int in_turn(const ac *c, const fms_line *o, size_t *i, double x, gpose *at, double *bank, double *over_ft)
{
    const fplan *p = c->plan;
    size_t k = *i;
    const piece *a, *b;
    double left, deg, r, t, h, phi;
    fcond q = fms_cond(c, air_tas(c));
    if (end_of(&o->v[k]) - x > 0.5 * o->v[k].nm && k > 0)
        k--; /* the nearer end */
    if (k + 1u >= o->n)
        return -1;
    a = &o->v[k];
    b = &o->v[k + 1u];
    left = a->from + a->nm - x; /* < 0: it is behind the fix */
    if (a->r > 0.0 || b->r > 0.0 || b->how != FHOW_PLAN || (p->v[a->leg].d.flags & SBX_NL_OVERFLY) || fabs(left) < 0.01)
        return -1;
    h = sbx_norm360(sbx_bearing(a->b, a->a) + 180.0);
    deg = sbx_angle(h, sbx_bearing(b->a, b->b));
    if (fabs(deg) < 4.0 || fabs(deg) > 120.0)
        return -1;
    r = q.r / NM_FT;
    t = r * tan(fabs(deg) * 0.5 * RAD);
    if (t > 0.5 * fmin(a->nm, b->nm)) {
        t = 0.5 * fmin(a->nm, b->nm);
        r = t / tan(fabs(deg) * 0.5 * RAD);
    }
    if (fabs(left) >= t)
        return -1;
    phi = 0.5 * fabs(deg) * (1.0 - left / t); /* so far round already */
    {
        double side = deg > 0.0 ? 90.0 : -90.0;
        sbx_pt mid = sbx_offset(sbx_offset(a->b, h + 180.0, t), h + side, r);
        at->h = sbx_norm360(h + (deg > 0.0 ? phi : -phi));
        at->p = sbx_offset(mid, sbx_norm360(at->h - side), r);
    }
    *bank = clampd(atan(ac_fps(c) * ac_fps(c) / (r * NM_FT) / (G_FT * air_lean(c))) / RAD, 0.0, c->t->bank) * (deg > 0.0 ? 1.0 : -1.0);
    *over_ft = fmax(left, 0.0) * NM_FT;
    *i = k + 1u;
    return 0;
}

int fms_begin(sbx_sim *s, ac *c, const fms_line *o, double x, double alt, fms_answer *a)
{
    const fplan *p = c->plan;
    ac g = *c;
    size_t i = piece_at(o, x);
    gpose at;
    double bank = 0.0, over = 0.0;
    if (nav_spend(s, 4000u)) /* what the steps take, about */
        return fms_refuse(s, a, "%s", TL(s->cfg.lang, sweatbox_fms_too_much));
    memset(&g.fms, 0, sizeof g.fms);
    g.nav = NAV_FMS;
    g.man = MAN_NONE;
    g.pub.st = SBX_ST_FLYING;
    g.pub.on_ground = 0;
    g.hold_kt = 0.0;
    if (alt >= 0.0) { /* that altitude, until somebody says otherwise */
        past(&g, o, i);
        g.pub.alt_ft = g.hold_alt = alt;
        put_on(s, &g, o, i, x);
        g.pub.vs_fpm = 0.0;
        g.fms.unable = QUIET;
        fms_down_in_time(s, &g);
        fms_goal(s, &g);
        air_speed(&g, knots_here(s, &g));
    } else
        fly_to(s, &g, o, x);
    at = on_piece(&o->v[i], x);
    if (fabs(end_of(&o->v[i]) - x) < 0.01 && i + 1u < o->n)
        i++; /* over a fix it goes to the next one */
    else if (in_turn(&g, o, &i, x, &at, &bank, &over) != 0 && i > 0 && x - o->v[i].from < 0.01)
        at.h = on_piece(&o->v[i], x).h;
    past(&g, o, i);
    c->fms = g.fms;
    c->fms.unable = 0;
    ac_place(s, c, at.p, g.pub.alt_ft, at.h, air_ias(&g));
    c->pub.vs_fpm = g.pub.vs_fpm;
    if (g.hold_alt < g.pub.alt_ft - 50.0 && g.pub.vs_fpm > 0.0 && g.pub.vs_fpm < SMALL_FPM)
        c->pub.vs_fpm = 0.0; /* a little below its way down: it does not begin with a climb */
    c->pub.bank = bank;
    c->pub.on_ground = 0;
    c->pub.st = SBX_ST_FLYING;
    c->hold_alt = g.hold_alt;
    fms_take(s, c, c->plan, o->v[i].leg, o->v[i].how, 0.0, 1);
    c->fms.over_ft = over;
    fleg_name(&p->v[o->v[i].leg], a->joins, sizeof a->joins);
    return 0;
}

/* ---- room ------------------------------------------------------------------------------------------ */

/* How far back along the way it has to begin at the least, so that nobody is where it is: miles, 0: there is room. who: because of
 * that one. gap: miles to those who fly the same way, always (in_trail), or only when they are at about its altitude, or could be
 * soon because the lower one climbs or the higher one descends. */
double fms_room(const sbx_sim *s, const ac *c, const fms_line *o, double x, double gap, int in_trail, const ac **who)
{
    double back = 0.0, near = fmax(gap, FMS_ROOM_NM) + 1.0;
    size_t i, k;
    for (i = 0; i < s->st.n; i++) {
        const ac *q = &s->st.a[i];
        double ft = fabs(q->pub.alt_ft - c->pub.alt_ft);
        const sbx_ac *low = q->pub.alt_ft < c->pub.alt_ft ? &q->pub : &c->pub, *high = low == &c->pub ? &q->pub : &c->pub;
        int same = ft < FMS_ROOM_FT, meet = low->vs_fpm > 300.0 || high->vs_fpm < -300.0;
        double b = 0.0;
        if (q == c || q->dead || q->pub.on_ground || fabs(q->pub.pos.lat - c->pub.pos.lat) * 60.0 > near ||
            sbx_dist_nm(q->pub.pos, c->pub.pos) > near)
            continue;
        if (same && sbx_dist_nm(q->pub.pos, c->pub.pos) < FMS_ROOM_NM)
            b = 1.0;
        for (k = 0; k < o->n && (same || in_trail || (meet && ft < FMS_ROOM_UP_FT)); k++) { /* is it on that way? */
            const piece *z = &o->v[k];
            double to, y;
            gpose on;
            if (z->from > x + near + 1.0 || z->from + z->nm < x - near - 1.0)
                continue;
            if (z->r > 0.0)
                to = z->nm - sbx_norm360(z->dir * (sbx_bearing(z->mid, z->b) - sbx_bearing(z->mid, q->pub.pos))) * RAD * z->r;
            else
                to = z->nm - sbx_dist_nm(z->b, q->pub.pos) * cos(sbx_angle(sbx_bearing(z->b, z->a), sbx_bearing(z->b, q->pub.pos)) * RAD);
            y = z->from + to;
            if (to < -0.5 || to > z->nm + 0.5)
                continue;
            on = on_piece(z, y);
            if (sbx_dist_nm(on.p, q->pub.pos) > 2.0 || fabs(sbx_angle(on.h, air_way(q))) > 60.0)
                continue;
            if (fabs(y - x) < gap - 0.02)
                b = fmax(b, x - (y - gap));
        }
        if (b > back) {
            back = b;
            *who = q;
        }
    }
    return back;
}

double fms_line_least(const fms_line *o) { return o->least; }
int fms_line_has(const fms_line *o, const ac *c, const char *name, double *x) { return named(o, c->plan, name, x) == 0; }

/* ---- as others see it --------------------------------------------------------------------------- */

static void put_along(sbx_along *o, const char *name, unsigned sec, sbx_pt at, double nm)
{
    sbx_along_pt *q;
    if (o->n == SBX_ALONG_MAX)
        return;
    q = &o->p[o->n++];
    copy_str(q->name, sizeof q->name, name);
    q->sec = (unsigned char)sec;
    q->pos = at;
    q->nm = nm;
}

void sbx_sim_climbs(sbx_sim *s, uint32_t id, double fpm)
{
    ac *c = sim_get(s, id);
    if (c != NULL && !c->pub.on_ground)
        c->pub.vs_fpm = fpm;
}

int sbx_sim_along(sbx_sim *s, uint32_t id, sbx_along *out)
{
    ac *c = sim_get(s, id);
    fms_line *o;
    size_t i;
    memset(out, 0, sizeof *out);
    if (c == NULL || c->plan == NULL)
        return 0;
    sim_about(s, c);
    o = fms_line_of(s, c);
    sim_rest(s);
    if (o == NULL)
        return 0;
    out->least = o->least;
    out->most = o->most;
    out->all = o->all;
    out->at = o->most;
    if (o->begins)
        put_along(out, c->plan->dep, FSEC_ENROUTE, o->v[0].a, 0.0);
    else /* from outside: not all of it, that is only a straight line */
        put_along(out, "", FSEC_ENROUTE, on_piece(&o->v[0], -FSPOT_OUT).p, -FSPOT_OUT);
    for (i = 0; i < o->n; i++) {
        const piece *q = &o->v[i];
        const fleg *l = &c->plan->v[q->leg];
        char z[16];
        double x;
        int k, bends = q->r > 0.0 ? (int)(q->nm / 1.5) : 0;
        for (k = 1; k <= bends && k < 40; k++) {
            x = q->from + q->nm * k / (double)(bends + 1);
            put_along(out, "", l->sec, on_piece(q, x).p, x);
        }
        fleg_name(l, z, sizeof z);
        put_along(out, z, l->sec, q->b, end_of(q));
        if (q->leg >= c->fms.leg && out->at >= o->most)
            out->at = end_of(q) - fmin(sbx_dist_nm(c->pub.pos, q->b), i > 0 ? q->nm : BACK_NM);
    }
    fms_line_free(o);
    return 1;
}

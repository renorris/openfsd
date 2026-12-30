/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Aircraft in the air keep to the legal speeds (speedlaw.h), however they fly: fly_go asks here before each step. Once a
 * second it looks what holds where the aircraft is, and along its way, so that it is slow enough when it gets there; in
 * between that is only counted on.
 *
 * All depends on where the aircraft is. The country is that of the airport nearest to it in the navigation data; without
 * data there are no airspaces, and the airport it belongs to says which country it is.
 *
 * What is near a place is looked up once for each square of a fifth of a degree and kept: that changes nothing but the
 * time it takes. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/fms.h"
#include "sweatbox/speedlaw.h"

#define LOOK_MS 1000u
#define SQUARES 5.0           /* for each degree */
#define SQUARE_NM 8.6         /* from its middle to a corner */
#define SLOTS 1024u
#define LIST_MAX 256u         /* airspaces near one square */
#define LIST_CORNERS 12000u   /* and all their corners */
#define FAR_NM 200.0          /* an airport farther away does not say which country it is */
#define SLACK_FT 50.0         /* one that keeps an altitude is not always exactly at it */
#define HABIT_FT 10000.0
#define HABIT_KT 250.0
#define EARLY_FT 1500.0       /* at the limit so long before it begins */
#define WAIT_FT (4.0 * NM_FT) /* not faster for a stretch that is shorter than this */
#define MOST_FT (24.0 * NM_FT)

struct law_square {
    int32_t key;              /* 0: nothing is kept here */
    int country;
    uint32_t n, zones;        /* of idx: airspaces, and behind them airports */
    uint32_t *idx;
};

void law_forget(sbx_sim *s)
{
    size_t i;
    for (i = 0; s->law != NULL && i < SLOTS; i++)
        free(s->law[i].idx);
    free(s->law);
    s->law = NULL;
}

/* ---- what is near a place ------------------------------------------------------------------------ */

static void fill(const sbx_nav *n, struct law_square *q, sbx_pt mid)
{
    const sbx_nav_space *a;
    size_t all = sbx_nav_spaces(n, &a), i, k, sum = 0;
    uint32_t list[2u * LIST_MAX], zones[LIST_MAX];
    char region[3];
    sbx_nav_region(n, mid, FAR_NM, region);
    q->country = speedlaw_country(region);
    for (i = 0; i < all; i++) {
        if (a[i].n > 0 && q->n < LIST_MAX && sum + a[i].n <= LIST_CORNERS && sbx_nav_space_near(&a[i], mid, SQUARE_NM)) {
            list[q->n++] = (uint32_t)i;
            sum += a[i].n;
        }
        if (a[i].apt != SBX_NAV_NONE && q->zones < LIST_MAX && sbx_dist_nm(sbx_nav_point(n, a[i].apt)->pos, mid) < SPEEDLAW_NEAR_NM + SQUARE_NM) {
            for (k = 0; k < q->zones && zones[k] != a[i].apt; k++)
                ;
            if (k == q->zones)
                zones[q->zones++] = a[i].apt;
        }
    }
    if (q->n + q->zones == 0)
        return;
    memcpy(list + q->n, zones, q->zones * sizeof zones[0]);
    q->idx = malloc((q->n + q->zones) * sizeof *q->idx);
    if (q->idx == NULL)
        q->n = q->zones = 0;
    else
        memcpy(q->idx, list, (q->n + q->zones) * sizeof *q->idx);
}

/* NULL: no memory. */
static const struct law_square *square_at(sbx_sim *s, sbx_pt at)
{
    int la = (int)floor((at.lat + 90.0) * SQUARES), lo = (int)floor((at.lon + 180.0) * SQUARES);
    int32_t key = la * (int32_t)(360.0 * SQUARES + 1.0) + lo + 1;
    struct law_square *q;
    sbx_pt mid;
    if (s->law == NULL && (s->law = calloc(SLOTS, sizeof *s->law)) == NULL)
        return NULL;
    q = &s->law[((uint32_t)key * 2654435761u) >> 22];
    if (q->key == key)
        return q;
    free(q->idx);
    memset(q, 0, sizeof *q);
    q->key = key;
    mid.lat = (la + 0.5) / SQUARES - 90.0;
    mid.lon = (lo + 0.5) / SQUARES - 180.0;
    fill(s->nav, q, mid);
    return q;
}

/* Without navigation data: the country of the airport that it belongs to. Every aircraft asks several times a step, and an
 * airport stays where it is. */
static int country_here(sbx_sim *s)
{
    const char *icao = sim_have(s) ? s->f->apt.icao : "";
    const size_t n = strlen(icao);
    if (n == 0 || n >= sizeof s->law_of[0].icao)
        return speedlaw_country(icao);
    if (strcmp(s->law_of[s->at].icao, icao) != 0) {
        s->law_of[s->at].country = speedlaw_country(icao);
        memcpy(s->law_of[s->at].icao, icao, n + 1u);
    }
    return s->law_of[s->at].country;
}

/* A controller wants it to fly that fast. Where the law lets them, that is enough. */
static int told_to(const ac *c)
{
    return c->fms.mach > 0.0 || (c->hold_kt > 0.0 && (c->fms.spd_kind == FSPD_EXACT || c->fms.spd_kind == FSPD_LEAST || c->fms.spd_kind == FSPD_FASTEST));
}

speedlaw_limit law_at(sbx_sim *s, const ac *c, sbx_pt at, double alt, int lifted)
{
    const struct law_square *q = s->nav != NULL ? square_at(s, at) : NULL;
    const sbx_nav_space *a = NULL;
    speedlaw_here h;
    uint32_t i;
    memset(&h, 0, sizeof h);
    h.alt_ft = alt;
    h.near_nm = -1.0;
    h.vfr = c->pub.rules != 'I';
    h.piston = c->t->engine == 'P';
    h.lifted = lifted;
    if (q == NULL)
        return speedlaw_at(country_here(s), &h);
    if (q->n > 0)
        (void)sbx_nav_spaces(s->nav, &a);
    for (i = 0; i < q->n; i++) {
        const sbx_nav_space *v = &a[q->idx[i]];
        unsigned bit = 1u << v->kind | (v->ground ? SPEEDLAW_GROUND : 0u);
        int in = v->ground || alt >= v->low_ft - SLACK_FT;
        if (alt <= v->high_ft + SLACK_FT && ((in ? h.in : h.under) & bit) != bit && sbx_nav_space_has(v, at)) {
            h.in |= in ? bit : 0u;
            h.under |= in ? 0u : bit;
        }
    }
    for (; i < q->n + q->zones; i++) {
        const sbx_nav_pt *p = sbx_nav_point(s->nav, q->idx[i]);
        double d = sbx_dist_nm(at, p->pos);
        if (h.near_nm < 0.0 || d < h.near_nm) {
            h.near_nm = d;
            h.near_ft = alt - (double)p->elev_ft;
        }
    }
    return speedlaw_at(q->country, &h);
}

/* The most that it flies there. Below 10,000 ft pilots keep 250 knots where no law asks for it too, until a controller says
 * something else. */
static double most_at(sbx_sim *s, const ac *c, sbx_pt at, double alt)
{
    int lifted = c->law.lifted || told_to(c);
    double kt = speedlaw_kt(law_at(s, c, at, alt, lifted), c->t->min_kt);
    return lifted || alt >= HABIT_FT - SLACK_FT ? kt : fmin(kt, fmax(HABIT_KT, c->t->min_kt));
}

double law_most(sbx_sim *s, const ac *c) { return c->pub.on_ground ? 1e9 : most_at(s, c, c->pub.pos, c->pub.alt_ft); }

/* ---- its way ---------------------------------------------------------------------------------------- */

typedef struct {
    sbx_pt p;
    double h;                /* straight on from there, when nothing else is known */
    double turn, bend;       /* but first so many degrees to the right (< 0: left), and how many for each mile */
    int to;                  /* there is a next place */
    sbx_pt next;
    size_t leg;              /* of the plan: the one that ends at it */
} track;

/* The next place behind leg i, or straight on. */
static void aim_at(const ac *c, track *t, size_t i)
{
    const fplan *p = c->plan;
    t->to = 0;
    t->leg = i;
    if (i >= p->n || !fleg_ends_at_fix(&p->v[i]) || (i > (size_t)c->fms.leg && p->v[i - 1u].gap) || (p->v[i].sec == FSEC_MISSED && !c->fms.around))
        return;
    t->to = 1;
    t->next = p->v[i].fix.pos;
}

static void track_begin(const sbx_sim *s, const ac *c, track *t)
{
    memset(t, 0, sizeof *t);
    t->p = c->pub.pos;
    t->h = air_way(c);
    if (c->nav == NAV_FMS && c->plan != NULL && (size_t)c->fms.leg < c->plan->n)
        aim_at(c, t, (size_t)c->fms.leg);
    else if (c->nav == NAV_HEADING) {
        double v = fmax(air_tas(c), 60.0) * KT;
        t->turn = sbx_angle(t->h, air_drift(c, c->want));
        if (c->want_dir * t->turn < -4.0)
            t->turn += c->want_dir * 360.0;
        if (c->man != MAN_NONE)
            t->turn = c->man_dir * 720.0;
        t->bend = NM_FT * G_FT * tan(c->t->bank * RAD) / (v * v) / RAD;
    } else if (c->nav == NAV_DIRECT) {
        t->to = 1;
        t->next = sbx_from_xy(&s->f->g.pl, c->aim);
    }
}

static void track_on(const ac *c, track *t, double ft)
{
    double nm = ft / NM_FT;
    int most = 40;
    while (t->to && most-- > 0) {
        double d = sbx_dist_nm(t->p, t->next);
        if (d > 0.01)
            t->h = sbx_bearing(t->p, t->next);
        if (d > nm)
            break;
        t->p = t->next;
        nm -= d;
        t->to = 0;
        if (c->nav == NAV_FMS && !fleg_is_hold(&c->plan->v[t->leg]))
            aim_at(c, t, t->leg + 1u);
        else if (c->nav == NAV_FMS)
            return; /* it goes round there */
    }
    if (t->turn != 0.0) {
        double d = clampd(t->turn, -t->bend * nm, t->bend * nm);
        t->p = sbx_offset(t->p, sbx_norm360(t->h + 0.5 * d), nm);
        t->h = sbx_norm360(t->h + d);
        t->turn -= d;
        return;
    }
    t->p = sbx_offset(t->p, t->h, nm);
}

/* ---- how fast ------------------------------------------------------------------------------------------- */

/* So fast it may be that far before a limit, to have slowed down there. */
static double before(const ac *c, double kt, double ft)
{
    double tail = air_tail(c), x = air_true(c, kt) + tail;
    return air_shown(c, sqrt(x * x + 2.0 * 0.8 * c->t->decel * fmax(ft, 0.0) / KT) - tail);
}

/* Its altitude so many feet on, as it climbs or descends now. */
static double alt_after(const ac *c, double goal, double vs, double ft)
{
    double alt = c->pub.alt_ft, then = alt + vs / 60.0 * ft / (fmax(c->pub.gs_kt, 60.0) * KT);
    return vs < 0.0 ? fmax(then, fmin(goal, alt)) : fmin(then, fmax(goal, alt));
}

/* The lowest altitude from which it can still go lower without being too fast there, when it comes to that soon; else 0. */
static double too_fast_below(sbx_sim *s, const ac *c, double now, double vs)
{
    double hi = c->pub.alt_ft, lo = hi - 200.0 + vs / 60.0 * 4.0, then = most_at(s, c, c->pub.pos, lo);
    int i;
    if (then >= now || then >= air_ias(c) - 2.0)
        return 0.0;
    for (i = 0; i < 6; i++) {
        double mid = 0.5 * (hi + lo);
        if (most_at(s, c, c->pub.pos, mid) < now)
            lo = mid;
        else
            hi = mid;
    }
    return hi + 10.0;
}

static void look(sbx_sim *s, ac *c, double kt, double vs)
{
    lawful *w = &c->law;
    double least = fmax(speedlaw_least(c->t->engine == 'P'), c->t->min_kt), low = least, goal = c->nav == NAV_FMS ? c->fms.goal : c->hold_alt, now, from, far, x, best = 1e9;
    track t;
    now = most_at(s, c, c->pub.pos, c->pub.alt_ft);
    w->kt = now < 1e9 ? now : 0.0;
    w->then = w->then_ft = w->stay = 0.0;
    if (vs < -100.0)
        w->stay = too_fast_below(s, c, now, vs);
    kt = fmin(kt, now);
    if (low >= kt)
        return; /* nothing ahead can be lower */
    from = air_true(c, fmax(kt, air_ias(c))) + air_tail(c); /* over the ground */
    low = air_true(c, low) + air_tail(c);
    far = fmin((from * from - low * low) / (2.0 * 0.8 * c->t->decel) * KT + EARLY_FT + WAIT_FT, MOST_FT);
    track_begin(s, c, &t);
    for (x = 0.0; x < far; x += NM_FT) {
        track was = t;
        double k, ft = NM_FT, at = x;
        int i;
        track_on(c, &t, NM_FT);
        k = most_at(s, c, t.p, alt_after(c, goal, vs, x + NM_FT));
        if (k >= kt || (w->then > 0.0 && k >= w->then))
            continue;
        for (i = 0; i < 3; i++) { /* where between the two it begins */
            track half = was;
            ft *= 0.5;
            track_on(c, &half, ft);
            if (most_at(s, c, half.p, alt_after(c, goal, vs, at + ft)) > k) {
                was = half;
                at += ft;
            }
        }
        at = fmax(at - EARLY_FT, 0.0);
        if (before(c, k, at) < best) {
            best = before(c, k, at);
            w->then = k;
            w->then_ft = at;
        }
        if (k <= least)
            break;
    }
}

double law_fly(sbx_sim *s, ac *c, double kt, double *vs)
{
    lawful *w = &c->law;
    double v = air_ias(c);
    if (fmax(kt, v) <= speedlaw_least(c->t->engine == 'P')) {
        w->next_ms = 0;
        w->kt = w->then = w->then_ft = w->stay = 0.0;
        return kt;
    }
    if (s->st.ms >= w->next_ms || w->next_ms - s->st.ms > LOOK_MS) {
        look(s, c, kt, *vs);
        w->next_ms = s->st.ms + LOOK_MS;
    }
    if (w->kt > 0.0)
        kt = fmin(kt, w->kt);
    if (w->then > 0.0) {
        kt = fmin(kt, before(c, w->then, w->then_ft));
        if (w->then_ft < WAIT_FT)
            kt = fmin(kt, fmax(w->then, v)); /* not faster, only to slow down again */
        w->then_ft = fmax(w->then_ft - c->pub.gs_kt * KT * DT, 0.0);
    }
    if (w->stay > 0.0 && c->pub.alt_ft > w->stay - SLACK_FT)
        *vs = fmax(*vs, vs_for_alt(c, w->stay)); /* first slower, then lower */
    return kt;
}

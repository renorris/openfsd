/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Altitude and speed along a plan. For every step it looks ahead along the plan: how
 * high it may be here to make every limit ahead on a descent of about three degrees,
 * how low, and how fast it may still be to have slowed down in time. */
#include <math.h>
#include <string.h>

#include "sweatbox/fms.h"
#include "text/sweatbox.h"

#define TAN3 0.0524078
#define LOOK_NM 180.0      /* it plans no further ahead */
#define NO_CAP 1e9

/* ---- how far ------------------------------------------------------------------------ */

double fms_climb_fpm(const ac *c, double alt)
{
    double ceil = c->t->engine == 'J' ? 52000.0 : c->t->engine == 'T' ? 36000.0 : 24000.0;
    return c->t->climb_fpm * clampd(1.0 - alt / ceil, 0.12, 1.0);
}

/* Feet to the end of the leg it flies. */
static double this_leg(const ac *c)
{
    const fmsstate *f = &c->fms;
    const fleg *l = &c->plan->v[f->leg];
    double d = -f->s;
    int i;
    if (c->nav != NAV_FMS || f->way.n == 0)
        return fleg_ends_at_fix(l) ? sbx_dist_ft(c->pub.pos, l->fix.pos) : 0.0;
    if (f->way.end == FEND_ALT)
        return fmax(0.0, f->way.alt - c->pub.alt_ft) / fmax(fms_climb_fpm(c, c->pub.alt_ft), 200.0) * 60.0 * ac_fps(c);
    if (f->way.end == FEND_NEVER || (fleg_is_hold(l) && f->hold_n > 0))
        return 0.0;
    for (i = f->seg; i < f->way.n; i++)
        d += f->way.v[i].len;
    return fmax(d, 0.0);
}

/* Feet of leg i after the one before it: a turn that is flown by makes it shorter. */
static double whole_leg(const ac *c, size_t i)
{
    const fleg *l = &c->plan->v[i];
    double d = (double)l->nm * NM_FT, t = fabs((double)l->bend);
    if (l->on_line && t > 2.0 && t <= 120.0 && !(c->plan->v[i - 1u].d.flags & SBX_NL_OVERFLY)) {
        double r = fmax(ac_fps(c), 60.0), cut;
        r = fmin(r, 420.0);
        r = r * r / (G_FT * tan(c->t->bank * 0.84 * RAD));
        cut = r * (2.0 * tan(t * 0.5 * RAD) - t * RAD);
        d = fmax(d - cut, 0.3 * d);
    }
    return d;
}

/* Feet before the end of leg i where the turn to the next one begins, about. */
static double turns_before(const ac *c, size_t i)
{
    const fplan *p = c->plan;
    double t, v = fmax(ac_fps(c), 60.0);
    if (i + 1u >= p->n || !p->v[i + 1u].on_line || (p->v[i].d.flags & SBX_NL_OVERFLY) || p->v[i].gap)
        return 0.0;
    t = fabs((double)p->v[i + 1u].bend);
    if (t < 2.0 || t > 120.0)
        return 0.0;
    return v * v / (G_FT * tan(c->t->bank * 0.84 * RAD)) * tan(t * 0.5 * RAD) + v * 2.0;
}

double fms_ahead(const ac *c, size_t leg)
{
    double d;
    size_t i;
    if (c->plan == NULL || leg >= c->plan->n || c->fms.leg < 0 || (size_t)c->fms.leg > leg)
        return 0.0;
    d = this_leg(c);
    for (i = (size_t)c->fms.leg + 1u; i <= leg; i++)
        d += whole_leg(c, i);
    return d;
}

double fms_nm_to(const sbx_sim *s, const ac *c, int leg)
{
    (void)s;
    if (c->plan == NULL || leg < c->fms.leg || (size_t)leg >= c->plan->n)
        return -1.0;
    return fms_ahead(c, (size_t)leg) / NM_FT;
}

double fms_to_runway(const ac *c)
{
    const fplan *p = c->plan;
    if (p == NULL || p->map >= p->n || c->fms.around || (size_t)c->fms.leg > p->map)
        return -1.0;
    return fms_ahead(c, p->map) + (double)p->to_rwy * NM_FT;
}

/* ---- the slope of the final ------------------------------------------------------------ */

/* What the path ends at: the field, or, when the approach leads to no runway, the altitude where it ends. */
static double base_of(const sbx_sim *s, const ac *c)
{
    const fplan *p = c->plan;
    if (p->rwy.kind == 0 && p->map < p->n && p->v[p->map].d.alt != SBX_ALT_NONE && p->v[p->map].d.alt1 > fms_field(s, c, p))
        return p->v[p->map].d.alt == SBX_ALT_BETWEEN ? p->v[p->map].d.alt2 : p->v[p->map].d.alt1;
    return fms_field(s, c, p);
}

static double aim_of(const sbx_sim *s, const ac *c)
{
    rwview v;
    if (c->plan->rwy.kind == 0)
        return base_of(s, c) > fms_field(s, c, c->plan) ? 0.0 : 1000.0;
    if (sim_have(s) && !fms_not_here(s, c->plan) && c->plan->rwy_arr[0] != '\0' && rw_find(&s->f->g, c->plan->rwy_arr, &v) == 0)
        return aim_ft(&v, c->t);
    return 1000.0;
}

/* The one from the altitude at the final fix to the runway, if that is about what is published; and over every
 * step-down fix on the way. */
static double slope_of(const sbx_sim *s, const ac *c)
{
    const fplan *p = c->plan;
    double field = base_of(s, c), aim = aim_of(s, c), told = 0.0, d = (double)p->to_rwy * NM_FT, best, faf = 0.0, steps = 0.0;
    size_t i;
    if (p->map >= p->n || p->faf >= p->n)
        return TAN3;
    for (i = p->map + 1u; i-- > p->faf;) {
        const fleg *l = &p->v[i];
        if (told == 0.0 && l->d.vangle < -1.5f && l->d.vangle > -9.0f)
            told = tan(-(double)l->d.vangle * RAD);
        if (told == 0.0 && l->rec.kind == SBX_NV_LOC && l->rec.gs > 1.5f && l->rec.gs < 9.0f)
            told = tan((double)l->rec.gs * RAD);
    }
    for (i = p->map; i > p->faf; i--) {
        d += (double)p->v[i].nm * NM_FT;
        if (i - 1u > p->faf && p->v[i - 1u].d.alt != SBX_ALT_NONE && p->v[i - 1u].d.alt != SBX_ALT_BELOW && d > 2000.0) {
            double h = (p->v[i - 1u].d.alt == SBX_ALT_BETWEEN ? p->v[i - 1u].d.alt2 : p->v[i - 1u].d.alt1) - field;
            steps = fmax(steps, h / (d + aim));
        }
    }
    if (p->v[p->faf].d.alt != SBX_ALT_NONE && d > 2.0 * NM_FT) {
        const sbx_nav_leg *l = &p->v[p->faf].d;
        double h = l->alt == SBX_ALT_GLIDE && l->alt2 > 0 ? l->alt2 : l->alt1;
        faf = (h - field) / (d + aim);
    }
    best = told > 0.0 ? told : TAN3;
    if (faf > 0.0 && fabs(atan(faf) - atan(best)) < (told > 0.0 ? 0.4 : 0.8) * RAD)
        best = faf;
    if (steps > best && steps < best * 1.35)
        best = steps;
    return clampd(best, tan(2.3 * RAD), tan(8.0 * RAD));
}

double fms_glide_at(const sbx_sim *s, const ac *c, double ft)
{
    double t = c->fms.tan_gp > 0.0 ? c->fms.tan_gp : slope_of(s, c);
    return base_of(s, c) + fmax(ft + aim_of(s, c), 0.0) * t;
}

/* ---- altitude ------------------------------------------------------------------------------ */

/* The limits a leg sets at its end: upper NO_CAP, lower 0: none. */
static void limits_of(const fleg *l, double *up, double *low)
{
    *up = NO_CAP;
    *low = 0.0;
    if (l->d.term == SBX_PT_CA || l->d.term == SBX_PT_VA || l->d.term == SBX_PT_FA || l->d.term == SBX_PT_HA)
        return; /* that is where the leg ends */
    switch (l->d.alt) {
    case SBX_ALT_AT: *up = *low = l->d.alt1; break;
    case SBX_ALT_ABOVE: case SBX_ALT_GLIDE: *low = l->d.alt1; break;
    case SBX_ALT_BELOW: *up = l->d.alt1; break;
    case SBX_ALT_BETWEEN: *up = l->d.alt1; *low = l->d.alt2; break;
    default: break;
    }
}

static double told_rate(const ac *c, double vs)
{
    double r = c->fms.rate;
    if (c->fms.alt_how == FALT_SLOW)
        r = r > 0.0 ? r : (vs < 0.0 ? air_descend_fpm(c, c->pub.alt_ft) : fms_climb_fpm(c, c->pub.alt_ft)) * 0.5;
    if (r > 0.0)
        return clampd(vs, -r, r);
    return vs;
}

static void cannot(sbx_sim *s, ac *c, size_t i, double alt)
{
    char z[16];
    if (c->fms.unable > (int)i)
        return;
    c->fms.unable = (int)i + 1;
    if (c->plan->v[i].sec >= FSEC_STAR && fms_elsewhere(s, c, c->plan)) /* nobody controls it there */
        return;
    fleg_name(&c->plan->v[i], z, sizeof z);
    sim_report(s, c, TL(s->cfg.lang, sweatbox_fmsreport_cannot_cross), z, (int)alt);
}

/* As fast as it flies by itself where it neither climbs nor slows down for anything: high up near the most that it can, which is less and
 * less on its instrument. */
static double cruises_kt(const ac *c, double alt)
{
    const sbx_type *t = c->t;
    double k = t->cruise_kt;
    if (t->engine == 'J' || t->engine == 'T')
        k += (air_shown_at(c, sbx_type_max_kt(t, alt) * 0.94, alt) - k) * clampd((alt - 10000.0) / 14000.0, 0.0, 1.0);
    return alt < 10000.0 ? fmin(k, 250.0) : k;
}

/* The tailwind on its way from there to the end of that leg: with what it feels here, not on the course that it happens to fly now. */
static double tail_from(const ac *c, sbx_pt at, const fleg *l)
{
    if (!air_blows(c) || !fleg_ends_at_fix(l) || sbx_dist_nm(at, l->fix.pos) < 1.0)
        return air_tail(c);
    return air_gs(c, sbx_bearing(at, l->fix.pos), c->tas_kt) - c->tas_kt;
}

static double tail_to(const ac *c, const fleg *l) { return tail_from(c, c->pub.pos, l); }

/* Knots over the ground with that indicated airspeed at that altitude. */
static double over_kt(const ac *c, double ias, double alt, double tail) { return air_true_at(c, ias, alt) + tail; }

/* Feet a second over the ground at that altitude on the way down, at v now: slower lower down, unless somebody told it how fast. */
static double fps_at(const ac *c, double alt, double v, double tail)
{
    if (c->fms.spd_kind != 0 || c->fms.mach > 0.0)
        return alt < 10000.0 ? fmin(v, over_kt(c, 250.0, alt, tail) * KT) : v;
    return fmin(v, over_kt(c, cruises_kt(c, alt), alt, tail) * KT);
}

/* Seconds to a leg's end so many feet ahead, at v now: it is slower by then, because of a limit there or lower down. */
static double time_to(const ac *c, const fleg *l, double up, double d, double v, double tail)
{
    double then = fps_at(c, up, v, tail);
    if (l->d.kt > 0 && (l->d.spd == SBX_SPD_MOST || l->d.spd == SBX_SPD_AT))
        then = fmin(then, over_kt(c, l->d.kt, up, tail) * KT);
    if (up < 10000.0)
        then = fmin(then, over_kt(c, 250.0, up, tail) * KT);
    return d / fmax(0.5 * (v + then), 60.0);
}

/* Fixes on the way that must not be passed lower than this, the nearest first. */
#define LOWS 24
typedef struct {
    double d, ft;
} low_at;

/* So high it is at that fix on its way down to h, gap feet behind it. */
static double over_low(const ac *c, const low_at *low, double h, double gap, double slope, double v, double tail)
{
    double x = h + gap * slope;
    if (x < low->ft)
        x = fmax(x, fmin(low->ft, h + gap * 0.92 * air_descend_fpm(c, 0.5 * (h + low->ft)) / 60.0 / fps_at(c, 0.5 * (h + low->ft), v, tail)));
    return x;
}

/* How high it may be now, to be at h after d feet: down the usual slope. Where that would pass a fix too low, it stays up
 * until there and goes down more steeply after it, as far as it can. v: feet a second over the ground now, in that tailwind. */
static double way_down(const ac *c, const low_at *low, int n, double h, double d, double slope, double v, double tail)
{
    while (n-- > 0) {
        h = over_low(c, &low[n], h, fmax(0.0, d - low[n].d), slope, v, tail);
        d = fmin(d, low[n].d);
    }
    return h + fmax(0.0, d) * slope;
}

/* The usual way down: 3 degrees through the air, which is steeper over the ground against the wind and flatter with it; less where it
 * could not go down so fast. v: feet a second over the ground, in that tailwind. */
static double usual_slope(const ac *c, double v, double tail)
{
    return fmin(TAN3 * clampd((v - tail * KT) / v, 0.7, 1.4), 0.8 * air_descend_fpm(c, c->pub.alt_ft) / 60.0 / v);
}

void fms_vertical(sbx_sim *s, ac *c, want *w)
{
    fmsstate *f = &c->fms;
    const fplan *p = c->plan;
    double alt = c->pub.alt_ft, now = fmax(ac_fps(c), 60.0), v = now, tail = air_tail(c), cap = NO_CAP, floor_ft = 0.0, ceiling = NO_CAP, d, slope, cap_slope = TAN3, end = c->hold_alt, vs, a;
    double run = -1.0, first_up = NO_CAP; /* first_up: the lowest upper limit up to that fix */
    low_at lows[LOWS];
    size_t i;
    int glide = f->vnav == VNAV_GLIDE && !f->around, nlow = 0;
    f->goal = c->hold_alt;
    if (f->vnav == VNAV_OFF || c->nav != NAV_FMS || (size_t)f->leg >= p->n) {
        w->vs = told_rate(c, vs_for_alt(c, c->hold_alt));
        return;
    }
    slope = usual_slope(c, v, tail);
    if (glide) {
        if (f->tan_gp <= 0.0)
            f->tan_gp = slope_of(s, c);
        run = fms_to_runway(c);
        end = fms_field(s, c, p);
    }
    if (f->over_ft > 0.0 && f->leg > 0 && (f->vnav != VNAV_CROSS || p->v[f->leg - 1].told_alt) &&
        (p->v[f->leg - 1].sec != FSEC_APPROACH || glide) && !(glide && (size_t)f->leg > p->map)) {
        double up, low; /* beside the last fix, on the way round it */
        limits_of(&p->v[f->leg - 1], &up, &low);
        first_up = up;
        if (fms_climbing(&p->v[f->leg - 1]))
            ceiling = up;
        else {
            if (up < NO_CAP) {
                cap = up;
                cap_slope = 0.0;
            }
            floor_ft = low;
        }
    }
    d = this_leg(c);
    for (i = (size_t)f->leg; i < p->n && d < LOOK_NM * NM_FT; i++) {
        const fleg *l = &p->v[i];
        double up, low;
        if (i > (size_t)f->leg)
            d += whole_leg(c, i);
        if (l->sec == FSEC_MISSED && !f->around)
            break;
        if (l->sec == FSEC_APPROACH && !glide && !l->told_alt)
            break; /* it has not been cleared for that */
        if (fleg_open(l))
            break;
        if (f->vnav == VNAV_CROSS && !l->told_alt)
            continue;
        tail = tail_to(c, l);
        v = fmax(now + (tail - air_tail(c)) * KT, 60.0);
        slope = usual_slope(c, v, tail);
        limits_of(l, &up, &low);
        if (glide && i >= p->map) /* the runway's own */
            up = NO_CAP, low = 0.0;
        first_up = fmin(first_up, up);
        if (fms_climbing(l) && !l->told_alt) {
            ceiling = fmin(ceiling, up);
            if (low > alt + 100.0 && c->hold_alt >= low - 50.0 && ceiling >= low - 50.0 && f->unable <= (int)i && c->pub.vs_fpm > 200.0 &&
                alt + d / v / 60.0 * fms_climb_fpm(c, 0.5 * (alt + low)) < low - 200.0)
                cannot(s, c, i, low);
        } else {
            if (up < NO_CAP) {
                double early = 0.3 * NM_FT + turns_before(c, i), x = way_down(c, lows, nlow, up, fmax(0.0, d - early), slope, v, tail);
                if (x < cap) {
                    cap = x;
                    cap_slope = d > early ? slope : 0.0;
                }
                if (alt > up + 200.0 && f->unable <= (int)i && (glide || c->hold_alt <= up + 50.0) &&
                    alt - up > time_to(c, l, up, d, v, tail) / 60.0 * air_descend_fpm(c, 0.5 * (alt + up)) * 0.95 + 150.0)
                    cannot(s, c, i, up);
            }
            if (low > alt + 100.0 && (l->told_alt || c->pub.vs_fpm > 200.0) && c->hold_alt >= low - 50.0 && f->unable <= (int)i &&
                alt + d / v / 60.0 * fms_climb_fpm(c, 0.5 * (alt + low)) < low - 200.0)
                cannot(s, c, i, low);
            if (low > first_up + 100.0 && alt < low - 100.0 && c->hold_alt < low - 50.0 && f->unable <= (int)i)
                cannot(s, c, i, low); /* a lower limit before it: it does not climb again */
            floor_ft = fmax(floor_ft, fmin(low, first_up)); /* what it must be further on does not count before a lower limit */
            if (low > 0.0 && nlow < LOWS) {
                lows[nlow].d = d;
                lows[nlow++].ft = low;
            }
        }
        if (fleg_is_hold(l) && l->d.term == SBX_PT_HM)
            break;
    }
    if (glide && run >= 0.0) {
        /* the glide path itself, and before the final fix a usual descent to where it begins */
        double at_faf = run, gp, x;
        if ((size_t)f->leg < p->faf) {
            at_faf = run - fms_ahead(c, p->faf);
            gp = fms_glide_at(s, c, at_faf);
            x = way_down(c, lows, nlow, gp, fmax(0.0, run - at_faf - 0.3 * NM_FT), slope, v, tail);
            if (x < cap) {
                cap = x;
                cap_slope = slope;
            }
        } else {
            gp = fms_glide_at(s, c, run);
            if (gp < cap) {
                cap = gp;
                cap_slope = f->tan_gp;
            }
            if (gp > floor_ft - 60.0 || p->app_type == 'I' || p->app_type == 'J' || p->app_type == 'G')
                floor_ft = fmin(floor_ft, gp); /* the slope clears them */
        }
    } else if (!glide && c->hold_alt < alt && p->app_at < p->n && f->vnav == VNAV_VIA && !f->around && (size_t)f->leg <= p->app_at) {
        /* nothing published says how high: a usual descent to where the approach begins */
        double x = way_down(c, lows, nlow, c->hold_alt, fmax(0.0, fms_ahead(c, p->app_at < p->n ? p->app_at : p->n - 1u) - 2.0 * NM_FT), slope, v, tail);
        if (x < cap) {
            cap = x;
            cap_slope = slope;
        }
    } else if (!glide && c->hold_alt < alt && f->vnav == VNAV_VIA && !f->around) {
        double x = way_down(c, lows, nlow, c->hold_alt, fmax(0.0, fms_ahead(c, p->n - 1u) - 2.0 * NM_FT), slope, v, tail);
        if (x < cap) {
            cap = x;
            cap_slope = slope;
        }
    }

    if (!glide && c->hold_alt > alt - 50.0 && !(f->filed == FFILED_DOWN && f->level > c->hold_alt)) { /* up, or level */
        a = fmin(fmin(c->hold_alt, ceiling), fmax(cap, 0.0));
        f->goal = fmin(c->hold_alt, ceiling);
        vs = vs_for_alt(c, a);
        if (cap < c->hold_alt && a < alt && alt - a < 3000.0)
            vs = clampd(-60.0 * now * cap_slope + 9.0 * (cap - alt), -air_descend_fpm(c, alt), 0.0);
        floor_ft = fmin(floor_ft, c->hold_alt);
        if (vs < 0.0 && alt > floor_ft - 50.0)
            vs = fmax(vs, vs_for_alt(c, floor_ft));
        w->vs = told_rate(c, vs);
        f->level = c->hold_alt;
        return;
    }
    /* down */
    end = fmax(end, floor_ft);
    a = fmin(f->level, ceiling);
    if (alt > end - 50.0)
        a = fmax(a, end);
    f->goal = cap >= a && (f->filed != FFILED_NO || fms_elsewhere(s, c, p)) ? a : end; /* it goes down later */
    vs = vs_for_alt(c, a);
    if (cap < a) {
        double follow = -60.0 * now * cap_slope + 9.0 * (cap - alt); /* 0.15 of the difference each second */
        vs = fmin(vs, clampd(follow, -air_descend_fpm(c, alt), 0.0));
        if (alt > end - 50.0)
            vs = fmax(vs, vs_for_alt(c, end));
        else
            vs = fmax(vs, 0.0);
        if (alt < f->level - 50.0 && vs < -200.0)
            f->level = alt; /* never up again */
    }
    if (cap >= a || c->fms.alt_how != FALT_SLOW)
        vs = cap < a ? vs : told_rate(c, vs);
    w->vs = vs;
}

int fms_on_glide(sbx_sim *s, const ac *c)
{
    const fplan *p = c->plan;
    double run;
    if (c->nav != NAV_FMS || p == NULL || c->fms.vnav != VNAV_GLIDE || c->fms.around || c->fms.cleared != 1 || !(c->fms.told & FTOLD_ESTABLISHED))
        return 0;
    run = fms_to_runway(c);
    return run >= 0.0 && fms_glide_at(s, c, run) < c->pub.alt_ft + 200.0;
}

/* ---- the top of descent ---------------------------------------------------------------------- */

#define HIGH_FT 18000.0     /* level so high it cruises, also below the level it has filed */
#define NOTICE_S 120.0      /* so long before it has to go down its pilot asks for that */
#define NOWHERE 1e18

/* The same way down, backwards: how many feet ahead it leaves alt, to be at h after d feet. < 0: it should have. */
static double leaves_at(const ac *c, const low_at *low, int n, double alt, double h, double d, double slope, double v, double tail)
{
    while (n-- > 0) {
        double gap = fmax(0.0, d - low[n].d), x = over_low(c, &low[n], h, gap, slope, v, tail);
        if (h + gap * slope >= alt)
            break;
        if (x >= alt)
            return low[n].d; /* not before that fix */
        h = x;
        d = fmin(d, low[n].d);
    }
    return d - (alt - h) / slope;
}

/* Where it is so many feet ahead, about: as if it turned right over each fix. */
static sbx_pt place_ahead(const ac *c, double ft)
{
    const fplan *p = c->plan;
    sbx_pt was = c->pub.pos;
    double d = this_leg(c);
    size_t i;
    for (i = (size_t)c->fms.leg; i < p->n; i++) {
        const fleg *l = &p->v[i];
        if (i > (size_t)c->fms.leg)
            d += whole_leg(c, i);
        if (!fleg_ends_at_fix(l))
            continue;
        if (d >= ft) {
            double back = fmin((d - ft) / NM_FT, sbx_dist_nm(l->fix.pos, was));
            return back > 0.0 ? sbx_offset(l->fix.pos, sbx_bearing(l->fix.pos, was), back) : l->fix.pos;
        }
        was = l->fix.pos;
    }
    return was;
}

/* How many feet ahead it leaves alt when it flies like that (VNAV_*) down to `end`: what fms_vertical does then, there (`at`). NOWHERE: it
 * stays at that altitude. */
static double top_from(const sbx_sim *s, const ac *c, int vnav, double alt, double end, sbx_pt at)
{
    const fmsstate *f = &c->fms;
    const fplan *p = c->plan;
    double now = fmax(ac_fps(c), 60.0), v = now, tail = air_tail(c), slope = usual_slope(c, v, tail), d = this_leg(c), first = NOWHERE, run;
    low_at lows[LOWS];
    size_t i;
    int glide = vnav == VNAV_GLIDE, nlow = 0;
    for (i = (size_t)f->leg; i < p->n; i++) {
        const fleg *l = &p->v[i];
        double up, low;
        if (i > (size_t)f->leg)
            d += whole_leg(c, i);
        if (l->sec == FSEC_MISSED || (l->sec == FSEC_APPROACH && !glide && !l->told_alt) || fleg_open(l) || (glide && i >= p->map))
            break;
        if ((vnav == VNAV_CROSS || fms_climbing(l)) && !l->told_alt)
            continue;
        tail = tail_from(c, at, l);
        v = fmax(now + (tail - air_tail(c)) * KT, 60.0);
        slope = usual_slope(c, v, tail);
        limits_of(l, &up, &low);
        if (up < alt - 50.0)
            first = fmin(first, leaves_at(c, lows, nlow, alt, up, fmax(0.0, d - 0.3 * NM_FT - turns_before(c, i)), slope, v, tail));
        if (low > 0.0 && nlow < LOWS) {
            lows[nlow].d = d;
            lows[nlow++].ft = low;
        }
        if (fleg_is_hold(l) && l->d.term == SBX_PT_HM)
            break;
    }
    run = glide && (size_t)f->leg < p->faf ? fms_to_runway(c) : -1.0;
    if (run >= 0.0) {
        double at_faf = run - fms_ahead(c, p->faf), gp = fms_glide_at(s, c, at_faf);
        if (gp < alt - 50.0)
            first = fmin(first, leaves_at(c, lows, nlow, alt, gp, fmax(0.0, run - at_faf - 0.3 * NM_FT), slope, v, tail));
    } else if (vnav == VNAV_VIA && end < alt - 50.0)
        first = fmin(first, leaves_at(c, lows, nlow, alt, end, fmax(0.0, fms_ahead(c, (size_t)f->leg <= p->app_at && p->app_at < p->n ? p->app_at : p->n - 1u) - 2.0 * NM_FT),
                                      slope, v, tail));
    return first;
}

static double top_of(const sbx_sim *s, const ac *c, int vnav, double alt, double end)
{
    double d = top_from(s, c, vnav, alt, end, c->pub.pos);
    return d == NOWHERE || d <= 0.0 || !air_blows(c) ? d : top_from(s, c, vnav, alt, end, place_ahead(c, d)); /* the wind blows on another course there */
}

/* Level, and high enough that its descent is still to come: the altitude, or < 0. */
static double cruises_at(const sbx_sim *s, const ac *c)
{
    const fmsstate *f = &c->fms;
    const fplan *p = c->plan;
    double alt = c->pub.alt_ft, level = c->hold_alt < alt - 250.0 && f->vnav != VNAV_OFF ? f->level : c->hold_alt;
    const fleg *l;
    if (c->pub.on_ground || c->nav != NAV_FMS || p == NULL || f->leg < 0 || (size_t)f->leg >= p->n || p->arr[0] == '\0' || c->pub.rules == 'V' || f->around || f->hold_n > 0)
        return -1.0;
    l = &p->v[f->leg];
    if (l->sec == FSEC_SID || l->sec >= FSEC_APPROACH || fleg_open(l) || fabs(alt - level) > 250.0 || fabs(c->pub.vs_fpm) > 400.0)
        return -1.0;
    return fabs(alt - c->pub.cruise_ft) <= 300.0 || alt >= fms_field(s, c, p) + HIGH_FT ? level : -1.0;
}

void fms_top_of_descent(const sbx_sim *s, ac *c)
{
    const fmsstate *f = &c->fms;
    const fplan *p = c->plan;
    double alt = cruises_at(s, c), d = NOWHERE;
    int away, how = SBX_TOD_ITSELF, was = c->pub.waits == SBX_WAITS_YOU; /* that is in a saved session too */
    c->pub.tod = SBX_TOD_NONE;
    c->pub.tod_nm = 0.0;
    c->pub.tod_due = 0;
    if (alt < 0.0)
        return;
    if (f->vnav != VNAV_OFF && f->filed != FFILED_UP)
        d = top_of(s, c, f->vnav, alt, c->hold_alt);
    if (d == NOWHERE) { /* nothing takes it down yet: as it will be when it is told to, or when it does by itself (fms_down_in_time) */
        size_t end = p->missed_at < p->n ? p->missed_at : p->n;
        away = fms_elsewhere(s, c, p);
        if ((away && p->there.kind == 0) || (size_t)f->leg >= end)
            return;
        d = top_of(s, c, away && p->app_at < p->n ? VNAV_GLIDE : VNAV_VIA, alt, fms_down_to(s, c, end, away));
        how = away || f->filed == FFILED_UP ? SBX_TOD_ITSELF : SBX_TOD_TOLD;
    }
    if (d == NOWHERE || (d <= 0.0 && how == SBX_TOD_ITSELF))
        return;
    c->pub.tod = how;
    c->pub.tod_nm = d / NM_FT;
    c->pub.tod_due = how == SBX_TOD_TOLD && d < NOTICE_S * (was ? 1.2 : 1.0) * fmax(ac_fps(c), 60.0); /* once it has asked, a gust takes nothing back */
}

void fms_goal(sbx_sim *s, ac *c)
{
    want w;
    memset(&w, 0, sizeof w);
    if (c->nav == NAV_FMS && c->plan != NULL && (size_t)c->fms.leg < c->plan->n)
        fms_vertical(s, c, &w);
    else
        c->fms.goal = c->hold_alt;
}

/* ---- speed ------------------------------------------------------------------------------------- */

/* So fast it may be that far before a limit, to have slowed down there. */
static double before_limit(const ac *c, double kt, double ft, double tail)
{
    double dec = c->t->decel * 0.8, x = air_true(c, kt) + tail; /* knots a second */
    return air_shown(c, sqrt(x * x + 2.0 * dec * fmax(ft - 1.5 * ac_fps(c), 0.0) / KT) - tail);
}

/* The highest speed at which it can turn on a circle over the ground, with that part of its usual bank and all of the wind behind it.
 * gr: G_FT times its radius. */
static double turns_kt(const ac *c, double gr, double part)
{
    return air_shown(c, sqrt(gr * tan(c->t->bank * part * RAD)) / KT - hypot(c->felt.u, c->felt.v));
}

/* The FAA's limits: AIM 5-3-8. */
double fms_holding_kt(const ac *c, const fleg *l, double alt)
{
    double m = l->d.term == SBX_PT_HA ? 310.0 : alt <= 6000.0 ? 200.0 : alt <= 14000.0 ? 230.0 : 265.0; /* HA: it climbs in the hold */
    if (l->d.spd == SBX_SPD_MOST || l->d.spd == SBX_SPD_AT)
        m = fmin(m, fmax(l->d.kt, c->t->min_kt));
    return m;
}

/* As fast as it flies by itself: by the altitude, and whether it climbs. */
static double own_knots(const sbx_sim *s, const ac *c)
{
    const sbx_type *t = c->t;
    double alt = c->pub.alt_ft, agl = alt - sim_field(s), fast, k;
    int up = c->pub.vs_fpm > 500.0 || c->fms.goal > alt + 500.0;
    if ((c->pub.st == SBX_ST_DEPARTING || c->fms.around) && agl < (t->engine == 'J' ? 1200.0 : 500.0))
        return fmin(t->climb_kt, fmax(t->rotate_kt * 1.15 + 5.0, t->final_kt * 1.05));
    k = up ? t->climb_kt : t->cruise_kt;
    if (c->fms.around && agl < 6000.0)
        return fmin(k, t->downwind_kt);
    fast = air_shown(c, sbx_type_max_kt(t, alt) * 0.94);
    if (t->engine == 'J' || t->engine == 'T')
        k += (fast - k) * clampd(((c->law.lifted ? fmax(alt, 16000.0) : alt) - 10000.0) / 14000.0, 0.0, 1.0);
    if (c->law.lifted)
        return k; /* as fast low down as it is a little higher; law.c knows how fast it may be */
    if (alt < 10000.0)
        k = fmin(k, 250.0);
    else if (c->pub.vs_fpm < -300.0 && (c->hold_alt < 10000.0 || (c->plan != NULL && c->fms.goal < 10000.0))) /* slows down on its way through it */
        k = fmin(k, 250.0 + t->decel * 0.7 * fmax(alt - 10300.0, 0.0) / (-c->pub.vs_fpm / 60.0));
    return k;
}

double fms_mach_kt(const ac *c) { return air_mach_kt(c, c->fms.mach); }

double fms_knots(sbx_sim *s, const ac *c, double *pub)
{
    const fmsstate *f = &c->fms;
    const fplan *p = c->plan;
    double k = own_knots(s, c), most = 1e9, steep = 1e9, least = 0.0, d, limited = 0.0, run = c->nav == NAV_FMS ? fms_to_runway(c) : -1.0, near_nm = c->t->engine == 'J' ? 5.0 : 2.5;
    int kind = f->spd_kind, climb = 0, joins = c->nav == NAV_HEADING && f->join && f->cleared && p != NULL && p->rwy.kind != 0;
    size_t i;
    if (joins) /* on radar vectors to the final */
        run = sbx_dist_ft(c->pub.pos, p->rwy.pos);
    if (f->mach > 0.0)
        k = fms_mach_kt(c);
    if (p != NULL && c->nav == NAV_FMS && (size_t)f->leg < p->n) {
        d = this_leg(c);
        if (!f->no_limits && f->limit > 0.0)
            most = f->limit;
        if (!f->no_limits && f->over_ft > 0.0 && f->leg > 0 && (p->v[f->leg - 1].d.spd == SBX_SPD_MOST || p->v[f->leg - 1].d.spd == SBX_SPD_AT) &&
            p->v[f->leg - 1].d.kt > 0)
            most = fmin(most, p->v[f->leg - 1].d.kt);
        for (i = (size_t)f->leg; i < p->n && d < 40.0 * NM_FT; i++) {
            const fleg *l = &p->v[i];
            double tail = tail_to(c, l);
            if (i > (size_t)f->leg)
                d += whole_leg(c, i);
            if (l->sec == FSEC_MISSED && !f->around)
                break;
            if (fleg_is_hold(l)) { /* it slows down for it three minutes before the fix, or earlier if it has to */
                double kt = fms_holding_kt(c, l, c->pub.alt_ft), fast = kind == FSPD_EXACT && c->hold_kt > 0.0 ? c->hold_kt : fmin(k, most);
                int slow = (i == (size_t)f->leg && f->hold_n > 0) || d < 180.0 * (air_true(c, fast) + tail) * KT;
                most = fmin(most, slow ? kt : before_limit(c, kt, d, tail));
            }
            if (l->d.term == SBX_PT_RF && l->center.kind != 0) { /* tighter than it could turn */
                double r = sbx_dist_ft(l->center.pos, l->fix.pos), kt = turns_kt(c, G_FT * r, 0.86);
                most = fmin(most, before_limit(c, fmax(kt, c->t->min_kt), i == (size_t)f->leg ? 0.0 : d - (double)l->nm * NM_FT - 0.3 * NM_FT, tail));
            }
            if (l->fit > 0.0f && l->fit < 6.0f) { /* and where one turn follows soon after the other */
                double kt = turns_kt(c, G_FT * (double)l->fit * NM_FT, 0.84);
                if (kt < 330.0)
                    most = fmin(most, before_limit(c, fmax(kt, c->t->downwind_kt * 1.15), i == (size_t)f->leg ? 0.0 : d - (double)l->nm * NM_FT - 1.0 * NM_FT, tail));
            }
            if (fms_climbing(l) && (l->d.alt == SBX_ALT_ABOVE || l->d.alt == SBX_ALT_AT || l->d.alt == SBX_ALT_BETWEEN) && fleg_ends_at_fix(l)) {
                double low = l->d.alt == SBX_ALT_BETWEEN ? l->d.alt2 : l->d.alt1; /* slower is steeper */
                if (low > c->pub.alt_ft + 300.0 && c->hold_alt >= low - 50.0 && d > 1000.0)
                    steep = fmin(steep, air_shown(c, d / (low - c->pub.alt_ft) * fms_climb_fpm(c, 0.5 * (low + c->pub.alt_ft)) * 0.9 / 60.0 / KT - tail));
            }
            if (l->d.spd != SBX_SPD_NONE && l->d.kt > 0 && (!f->no_limits || l->told_spd)) {
                if (fms_climbing(l) && !l->told_spd) {
                    /* holds for all of the way there */
                    if (!climb) {
                        if (l->d.spd != SBX_SPD_LEAST)
                            most = fmin(most, l->d.kt);
                        if (l->d.spd != SBX_SPD_MOST)
                            least = fmax(least, l->d.kt);
                    } else if (l->d.spd != SBX_SPD_LEAST)
                        most = fmin(most, before_limit(c, l->d.kt, limited, tail)); /* from the fix with the limit before it */
                    climb = 1;
                    limited = d;
                } else {
                    if (l->d.spd != SBX_SPD_LEAST)
                        most = fmin(most, before_limit(c, l->d.kt, d, tail));
                    if (l->d.spd != SBX_SPD_MOST && d < 5.0 * NM_FT)
                        least = fmax(least, l->d.kt);
                }
            }
            if (l->gap || fleg_open(l))
                break;
        }
    }
    if (steep < k)
        k = fmin(k, fmax(steep, c->t->downwind_kt * 1.1));
    k = clampd(k, fmin(least, most), most);
    if (run >= 0.0 && (joins || (c->nav == NAV_FMS && (f->cleared == 1 || (size_t)f->leg >= p->app_at)))) {
        double nm = run / NM_FT, x = final_speed(c, nm);
        if (nm > 15.0)
            x = before_limit(c, x, run - 15.0 * NM_FT, air_tail(c));
        k = fmin(k, x);
        if (f->tan_gp > 0.06 && !joins) { /* steep: where it meets that slope no faster than it can come down on it */
            double meets = fmax((c->pub.alt_ft - base_of(s, c)) / f->tan_gp - aim_of(s, c), (size_t)f->leg < p->faf ? run - fms_ahead(c, p->faf) : 0.0);
            k = fmin(k, before_limit(c, fmax(c->t->final_kt, air_shown(c, 0.85 * c->t->descend_fpm / 60.0 / f->tan_gp / KT - air_tail(c))), fmax(run - meets - 0.3 * NM_FT, 0.0), air_tail(c)));
        }
    }
    if (pub != NULL)
        *pub = most;
    if (c->hold_kt > 0.0 && (run < 0.0 || run > near_nm * NM_FT || kind == FSPD_FINAL)) {
        if (pub != NULL && kind != FSPD_LEAST && kind != FSPD_MOST)
            *pub = 1e9; /* told, instead of what is published */
        switch (kind) {
        case FSPD_LEAST: k = fmin(fmax(k, c->hold_kt), fmax(most, 0.0)); break;
        case FSPD_MOST: k = fmin(k, c->hold_kt); break;
        case FSPD_SLOWEST: k = fmin(k, c->t->downwind_kt); break;
        case FSPD_FASTEST: k = air_shown(c, sbx_type_max_kt(c->t, c->pub.alt_ft)); break;
        case FSPD_FINAL: k = c->t->final_kt; break;
        default: k = c->hold_kt; break;
        }
    }
    if (c->pub.bank > 10.0 || c->pub.bank < -10.0) /* not too slow in a turn */
        k = fmax(k, c->t->final_kt);
    return k;
}

void fms_speed_until(ac *c, double ft)
{
    if (c->fms.spd_nm > 0.0 && ft >= 0.0 && ft < c->fms.spd_nm * NM_FT) {
        fms_told_speed(c);
        c->hold_kt = 0.0;
    }
}

/* On a heading, or on its way to a final. Without a plan, and with nothing of this told, it flies as it always did. */
void fms_off_plan(sbx_sim *s, ac *c, want *w)
{
    fmsstate *f = &c->fms;
    fms_abeam(c);
    f->given = 0;
    fms_adrift(s, c);
    if (c->nav == NAV_HEADING || c->nav == NAV_DIRECT) {
        w->vs = told_rate(c, w->vs);
        if (c->plan != NULL || c->law.lifted || f->mach > 0.0 || (f->spd_kind != FSPD_EXACT && c->hold_kt > 0.0))
            w->kt = fms_knots(s, c, &w->most);
        return;
    }
    if (c->nav != NAV_LEG && c->nav != NAV_PATH)
        return;
    if (c->leg != SBX_ST_FINAL && c->leg != SBX_ST_BASE)
        w->vs = told_rate(c, w->vs);
    if (f->spd_nm > 0.0 || f->spd_kind == FSPD_LEAST || f->spd_kind == FSPD_MOST) {
        rwview rv;
        double ft = c->leg == SBX_ST_FINAL && ground_rolling_view(s, c, &rv) == 0 ? fmax(rv.thr - rw_u(&rv, c->p), 0.0) : -1.0;
        double own = ft >= 0.0 ? final_speed(c, ft / NM_FT) : c->t->downwind_kt;
        if (c->hold_kt > 0.0 && f->spd_kind == FSPD_LEAST)
            w->kt = fmax(w->kt, own);
        else if (c->hold_kt > 0.0 && f->spd_kind == FSPD_MOST)
            w->kt = fmin(w->kt, own);
        fms_speed_until(c, ft);
    }
}

void fms_passed(ac *c, size_t leg)
{
    fmsstate *f = &c->fms;
    const fleg *l = &c->plan->v[leg];
    if (f->spd_leg == (int)leg + 1) {
        fms_told_speed(c);
        c->hold_kt = 0.0;
    }
    if (fms_climbing(l))
        f->limit = 0.0;
    else if ((l->d.spd == SBX_SPD_MOST || l->d.spd == SBX_SPD_AT) && l->d.kt > 0)
        f->limit = l->d.kt;
    else if (l->d.spd == SBX_SPD_LEAST)
        f->limit = 0.0;
}

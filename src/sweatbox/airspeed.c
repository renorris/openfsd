/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the air does to an aircraft: the wind it is in, and the three speeds of flying. All of them in knots:
 *
 *   indicated   what the pilot reads: every speed that somebody says, that is published or the law, and those of its type but
 *               the cruise and the highest one
 *   true        through the air around it: what a turn and its bank depend on
 *   ground      pub.gs_kt: what ways and times depend on
 *
 * High up the air is thin: 250 knots indicated are 290 through the air at 10,000 ft. In calm air its true airspeed is its speed
 * over the ground, and it flies where its nose points: then all here that is about the wind gives back exactly what it is given.
 *
 * An aircraft does not feel another wind at once: `felt` follows the wind where it is, by a knot each second. */
#include <math.h>

#include "sweatbox/internal.h"

#define FEEL_KT 1.0        /* a second */
#define GUST_A_S 23.0      /* gusts come and go: two waves that never meet in the same way */
#define GUST_B_S 37.0
#define TAIL_KT 15.0       /* more than any lands with behind it */
#define STRAIGHTEN_DPS 5.0 /* the nose into the direction of the runway */
#define CRAB_DPS 3.0       /* and back into the wind */

int air_blows(const ac *c) { return c->felt.u < 0.0 || c->felt.u > 0.0 || c->felt.v < 0.0 || c->felt.v > 0.0; }

double air_tas(const ac *c) { return air_blows(c) ? c->tas_kt : c->pub.gs_kt; }

/* ---- indicated and true ------------------------------------------------------------------- */

static double outside_c(const ac *c, double alt) { return sbx_isa_c(alt) + c->warm_c; }

double air_true_at(const ac *c, double ias, double alt) { return ias > 0.0 ? sbx_tas_kt(ias, alt, outside_c(c, alt)) : ias; }
double air_shown_at(const ac *c, double tas, double alt) { return tas > 0.0 ? sbx_ias_kt(tas, alt, outside_c(c, alt)) : tas; }
double air_mach_kt(const ac *c, double mach) { return air_shown(c, mach * sbx_mach_kt(outside_c(c, c->pub.alt_ft))); }

double air_true(const ac *c, double ias) { return air_true_at(c, ias, c->pub.alt_ft); }
double air_shown(const ac *c, double tas) { return air_shown_at(c, tas, c->pub.alt_ft); }

/* Asked for several times in each step, mostly with nothing changed since ac_refresh: then it is the same number, not worked out again. */
double air_ias(const ac *c)
{
    double tas = air_tas(c);
    return tas == c->known.tas && c->pub.alt_ft == c->known.alt && c->warm_c == c->known.warm ? c->known.ias : air_shown(c, tas);
}

void air_know_ias(ac *c)
{
    double ias = air_ias(c);
    c->known.tas = air_tas(c);
    c->known.alt = c->pub.alt_ft;
    c->known.warm = c->warm_c;
    c->known.ias = ias;
}

/* Down at the same angle it loses more height in thin air, because it is faster there. */
double air_descend_fpm(const ac *c, double alt) { return c->t->descend_fpm * (alt > 0.0 ? air_true_at(c, 250.0, alt) / 250.0 : 1.0); }

/* ---- the wind triangle ----------------------------------------------------------------------- */

double air_dir(const ac *c) { return c->slip < 0.0 || c->slip > 0.0 ? sbx_norm360(c->pub.hdg - c->slip) : c->pub.hdg; }

double air_way(const ac *c)
{
    double trk, gs;
    if (!air_blows(c))
        return c->pub.hdg;
    sbx_wind_drift(c->felt, air_dir(c), c->tas_kt, &trk, &gs);
    return trk;
}

double air_nose(const ac *c, double course)
{
    double hdg, gs;
    if (!air_blows(c))
        return course;
    (void)sbx_wind_crab(c->felt, course, c->tas_kt, &hdg, &gs);
    return hdg;
}

double air_drift(const ac *c, double hdg)
{
    double trk, gs;
    if (!air_blows(c))
        return hdg;
    sbx_wind_drift(c->felt, hdg, c->tas_kt, &trk, &gs);
    return trk;
}

double air_gs(const ac *c, double course, double tas)
{
    double hdg, gs;
    if (!air_blows(c))
        return tas;
    (void)sbx_wind_crab(c->felt, course, tas, &hdg, &gs);
    return fmax(gs, 1.0);
}

double air_tas_for(const ac *c, double course, double gs)
{
    double a = course * RAD;
    return air_blows(c) ? hypot(gs * sin(a) - c->felt.u, gs * cos(a) - c->felt.v) : gs;
}

double air_tail(const ac *c) { return air_blows(c) ? c->pub.gs_kt - c->tas_kt : 0.0; }

double air_most_tail(sbx_uv w, double h, double deg)
{
    double dir = atan2(w.u, w.v) / RAD, kt = hypot(w.u, w.v), to = sbx_angle(h, dir), a, b;
    if (deg < 0.0) { /* as if it turned right */
        to = -to;
        deg = -deg;
    }
    if (to < 0.0 && to + 360.0 <= deg)
        to += 360.0;
    if (to >= 0.0 && to <= deg)
        return kt; /* on the way round it has all of the wind behind it */
    a = cos(to * RAD);
    b = cos((to - deg) * RAD);
    return kt * fmax(a, b);
}

double air_lean(const ac *c)
{
    return air_blows(c) ? fmax(cos(sbx_angle(air_dir(c), air_way(c)) * RAD), 0.5) : 1.0;
}

/* ---- in it --------------------------------------------------------------------------------------- */

void air_runway(const sbx_sim *s, const rwview *rv, air_rwy *out)
{
    air_runway_at(s, sbx_from_xy(&s->f->g.pl, rw_at(rv, 0.5 * rv->len, 0.0)), sim_field(s), rv->course, out);
}

void air_runway_at(const sbx_sim *s, sbx_pt at, double ft, double course, air_rwy *out)
{
    sbx_air_now a;
    double e = sin(course * RAD), n = cos(course * RAD);
    (void)wind_here(s, at, ft, &a);
    out->head = 0.0 - (a.w.u * e + a.w.v * n);
    out->across = a.w.u * n - a.w.v * e;
    out->gust = a.gust;
}

int air_too_much(const sbx_sim *s, const ac *c, const rwview *rv)
{
    air_rwy a;
    double most = c->t->weight == 'S' ? 15.0 : c->t->weight == 'M' ? 25.0 : 35.0;
    if (!air_blows(c) || c->t->engine == 'H')
        return 0;
    air_runway(s, rv, &a);
    return fabs(a.across) + 0.5 * a.gust > most || 0.0 - a.head + 0.5 * a.gust > TAIL_KT;
}

double air_costs(const air_rwy *a)
{
    return 10.0 * fmax(0.0 - a->head - 5.0, 0.0) + 3.0 * fmax(fabs(a->across) - 20.0, 0.0);
}

/* What there is where it is, with the gusts of this moment. Every aircraft meets others, but the same after a rewind. */
static sbx_uv wind_on(const sbx_sim *s, ac *c)
{
    sbx_air_now a;
    sbx_uv w;
    double t = s->st.ms * 0.001, no = (double)(c->pilot % 997u);
    if (!wind_here(s, c->pub.pos, c->pub.alt_ft, &a)) {
        c->warm_c = 0.0;
        w.u = w.v = 0.0;
        return w;
    }
    c->warm_c = a.temp_c - sbx_isa_c(c->pub.alt_ft);
    w = a.w;
    if (a.gust > 0.0) {
        double kt = hypot(w.u, w.v), e = kt > 0.1 ? w.u / kt : 0.0, n = kt > 0.1 ? w.v / kt : 1.0;
        double x = 2.0 * PI * t / GUST_A_S + no, y = 2.0 * PI * t / GUST_B_S + 1.7 * no;
        double along = a.gust * (0.3 * sin(x) + 0.2 * sin(y)), across = a.gust * (0.09 * cos(x) + 0.06 * cos(y));
        w.u += e * along + n * across;
        w.v += n * along - e * across;
    }
    return w;
}

static void over_ground(ac *c)
{
    double trk;
    sbx_wind_drift(c->felt, air_dir(c), c->tas_kt, &trk, &c->pub.gs_kt);
}

static void calm(ac *c)
{
    c->felt.u = c->felt.v = c->tas_kt = c->slip = 0.0;
}

void air_set(ac *c, double tas, double course)
{
    if (!air_blows(c)) {
        c->pub.gs_kt = tas;
        return;
    }
    c->tas_kt = tas;
    if (course >= 0.0)
        c->pub.hdg = air_nose(c, course);
    over_ground(c);
}

void air_there(sbx_sim *s, ac *c, double course)
{
    c->pub.gs_kt = air_tas(c);
    calm(c);
    c->pub.hdg = course;
    c->felt = wind_on(s, c);
    if (!air_blows(c))
        return;
    c->tas_kt = c->pub.gs_kt;
    c->pub.hdg = air_nose(c, course);
    over_ground(c);
}

void air_begin(sbx_sim *s, ac *c, double course, double ias)
{
    calm(c);
    c->pub.hdg = c->pub.track = sbx_norm360(course);
    c->pub.gs_kt = ias;
    if (c->pub.on_ground)
        return;
    air_there(s, c, c->pub.track);
    air_set(c, air_true(c, ias), c->pub.track);
}

void air_faces(ac *c, double hdg)
{
    c->slip = 0.0;
    c->pub.hdg = c->pub.track = sbx_norm360(hdg);
    if (air_blows(c)) {
        over_ground(c);
        c->pub.track = air_way(c);
    }
}

void air_speed(ac *c, double ias) { air_set(c, air_true(c, ias), c->nav == NAV_HEADING ? -1.0 : air_way(c)); }

void air_lift(sbx_sim *s, ac *c)
{
    double trk = c->pub.hdg, e = c->pub.gs_kt * sin(trk * RAD), n = c->pub.gs_kt * cos(trk * RAD);
    calm(c);
    c->felt = wind_on(s, c);
    if (!air_blows(c))
        return;
    e -= c->felt.u;
    n -= c->felt.v;
    c->tas_kt = hypot(e, n);
    c->slip = sbx_angle(atan2(e, n) / RAD, trk);
}

void air_land(ac *c)
{
    calm(c);
    c->warm_c = 0.0;
}

void air_feel(sbx_sim *s, ac *c)
{
    sbx_uv to;
    double du, dv, d, most = FEEL_KT * DT;
    int was = air_blows(c);
    if (c->nav == NAV_SPOT || c->nav == NAV_LIFT) /* a helicopter that lands or lifts off flies by the ground */
        to.u = to.v = 0.0;
    else
        to = wind_on(s, c);
    if (!was && !(to.u < 0.0) && !(to.u > 0.0) && !(to.v < 0.0) && !(to.v > 0.0))
        return;
    du = to.u - c->felt.u;
    dv = to.v - c->felt.v;
    d = hypot(du, dv);
    if (d > most) {
        du *= most / d;
        dv *= most / d;
        to.u = c->felt.u + du;
        to.v = c->felt.v + dv;
    }
    if (!was)
        c->tas_kt = c->pub.gs_kt;
    c->felt = to;
    if (!air_blows(c)) {
        double kt = c->tas_kt;
        calm(c);
        c->pub.gs_kt = kt;
    }
}

void air_moves(ac *c, double dir, double tas, double nose)
{
    double to = 0.0, most = CRAB_DPS * DT, was = c->pub.hdg;
    if (nose >= 0.0) {
        to = sbx_angle(dir, nose);
        most = STRAIGHTEN_DPS * DT;
    }
    c->slip += clampd(to - c->slip, -most, most);
    c->tas_kt = tas;
    c->pub.hdg = sbx_norm360(dir + c->slip);
    c->pub.turn_dps = sbx_angle(was, c->pub.hdg) / DT;
    over_ground(c);
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Diffraction loss, ITU-R P.526-16: knife edge, Bullington's construction and
 * the spherical earth. Everything in metres and dB, vertical polarisation. */
#include <math.h>

#include "radio/internal.h"

#define PI 3.14159265358979323846
#define LIGHT_M_S 299792458.0
#define AE_CUBE_ROOT 204.0400621904648 /* of RADIO_AE_M */

/* Average ground and the sea (the constants are those of ITU-R P.1812). */
#define LAND_EPS 22.0
#define LAND_SIGMA 0.003
#define SEA_EPS 80.0
#define SEA_SIGMA 5.0

static double db(double x) { return 10.0 * log10(x); }

/* p: the cube root of pi / wavelength. */
static void surface_of(radio_surface *s, double wave, double p, double eps, double sigma, int one)
{
    double g = 60.0 * wave * sigma, r = p * (1.2599210498948732 * AE_CUBE_ROOT); /* cbrt(2 pi AE / wave) */
    s->k2 = (eps * eps + g * g) / (r * r * sqrt((eps - 1.0) * (eps - 1.0) + g * g));
    s->floor = 2.0 + db(s->k2);
    s->one = one;
}

void radio_wave_of(radio_wave *w, uint32_t freq_hz, double log_mhz)
{
    const double a = 1.0 / AE_CUBE_ROOT;
    double p;
    w->length = LIGHT_M_S / freq_hz;
    w->spread_db = 20.0 * log_mhz - 27.552216778116623; /* P.525: 20 log(4 pi / wavelength) */
    p = 0.21883144254787965 * exp(log_mhz * (2.302585092994046 / 3.0));
    w->x1 = p * a * a;
    w->y1 = 2.0 * p * p * a;
    surface_of(&w->land, w->length, p, LAND_EPS, LAND_SIGMA, 1); /* above 20 MHz */
    surface_of(&w->sea, w->length, p, SEA_EPS, SEA_SIGMA, freq_hz >= 300000000u);
}

/* Section 4.1, eq. 31. */
static double knife_edge(double nu)
{
    double v = nu - 0.1;
    if (nu <= -RADIO_NU_CLEAR)
        return 0.0;
    return 6.9 + 2.0 * db(sqrt(v * v + 1.0) + v);
}

/* Section 4.5.1, eq. 57. */
double radio_bullington(double nu, double length)
{
    double j = knife_edge(nu);
    if (j <= 0.0)
        return 0.0;
    return j + (1.0 - exp(j * (-1.0 / 6.0))) * (10.0 + 2e-5 * length);
}

/* How low the line between two antennas comes over a smooth earth, less the
 * room it needs half way: more than it needs anywhere else. low <= high. */
double radio_least_height(const radio_wave *w, double length, double low, double high)
{
    double dip = 0.5 * length - RADIO_AE_M * (high - low) / length; /* where, from the lower end */
    dip = dip > 0.0 ? dip : 0.0;
    return low - dip * dip * (0.5 / RADIO_AE_M) - RADIO_NU_CLEAR * sqrt(0.125 * w->length * length);
}

/* Whether a smooth earth is clear of the line between two antennas by enough
 * for no loss at all; no when in doubt. The least clearance^2 / (d1 d2) is
 * over 4 low (high - bulge) / length^2, the first and quicker test: good for a
 * low antenna, and up to the horizon of the higher one. */
int radio_smooth_clear(const radio_wave *w, double length, double low, double high)
{
    return 8.0 * low * (high - length * length * (0.5 / RADIO_AE_M)) >= RADIO_NU_CLEAR * RADIO_NU_CLEAR * w->length * length ||
           radio_least_height(w, length, low, high) > 0.0;
}

void radio_smooth_of(radio_smooth *s, double length, double ha, double hb)
{
    const double bulge = 0.5 / RADIO_AE_M;
    double c = length * length * bulge, ra = sqrt(ha), rb = sqrt(hb), low, high, v, g;
    int i;
    s->over = c >= (ra + rb) * (ra + rb);
    s->q = s->sa = s->sb = 0.0;
    if (s->over) {
        g = 2.0 * sqrt(bulge);
        s->sa = length * bulge - (hb - ha) / length - g * ra;
        s->sb = length * bulge + (hb - ha) / length - g * rb;
        s->sa = s->sa > 0.0 ? s->sa : 0.0;
        s->sb = s->sb > 0.0 ? s->sb : 0.0;
        return;
    }
    low = ha < hb ? ha : hb;
    high = ha < hb ? hb : ha;
    /* With v = d1 / d2 the clearance over sqrt(d1 d2) is (low + v (high -
     * c / (1 + v))) / sqrt(v) / length. Its least is where h below is 0; h is
     * convex there and h(1) >= 0, so Newton's steps from 1 come down to it.
     * At a minimum an error in v hardly counts: 1e-9 of q is left. */
    v = 1.0;
    for (i = 0; i < 12; i++) {
        double w = 1.0 / (1.0 + v), h, slope, step;
        h = v * (high - c * (1.0 - v) * w * w) - low;
        slope = high - c * (1.0 - 3.0 * v) * w * w * w;
        step = h / slope;
        v -= step;
        if (step < 1e-4 * v)
            break;
    }
    g = low + v * (high - c / (1.0 + v));
    s->q = g > 0.0 ? g * g / (v * length * length) : 0.0;
}

double radio_smooth_bullington(const radio_wave *w, const radio_smooth *s, double length)
{
    double scale = 2.0 * length / w->length;
    return radio_bullington(s->over ? sqrt(scale * s->sa * s->sb) : -sqrt(scale * s->q), length);
}

/* Section 3.1.1.2, eq. 18. */
static double height_gain(double b, double floor)
{
    double g = b > 2.0 ? 17.6 * sqrt(b - 1.1) - 0.5 * db(b - 1.1) - 8.0 : 2.0 * db(b + 0.1 * b * b * b);
    return g > floor ? g : floor;
}

/* Eq. 16. */
static double beta_of(const radio_surface *s, double r)
{
    double k2 = s->k2 * r * r;
    return s->one ? 1.0 : (1.0 + k2 * (1.6 + 0.67 * k2)) / (1.0 + k2 * (4.5 + 1.53 * k2));
}

/* Section 3.1.1.2: the loss beyond the horizon of an earth whose radius is
 * RADIO_AE_M / r^3, sea being the share of the path over it. */
static double beyond(const radio_wave *w, double sea, double r, double length, double h1, double h2)
{
    double land = beta_of(&w->land, r), beta = land + sea * (beta_of(&w->sea, r) - land);
    double floor = w->land.floor + sea * (w->sea.floor - w->land.floor) + 2.0 * db(r);
    double x = beta * w->x1 * r * r * length, y = beta * beta * w->y1 * r, f;
    if (x >= 1.6)
        f = 11.0 + db(x) - 17.6 * x;
    else
        f = -2.0 * db(x) - 5.6488 * exp(1.425 * log(x));
    return -(f + (height_gain(y * h1, floor) + height_gain(y * h2, floor))); /* the same either way round */
}

/* Section 3.2: a spherical earth, at any distance. */
double radio_spherical(const radio_wave *w, double sea, double length, double h1, double h2)
{
    double roots = sqrt(h1) + sqrt(h2), los = sqrt(2.0 * RADIO_AE_M) * roots, m, c, cosine, half, d1, d2, h, need, a;
    if (length >= los) {
        a = beyond(w, sea, 1.0, length, h1, h2);
        return a > 0.0 ? a : 0.0;
    }
    if (h1 < h2) {
        h = h1;
        h1 = h2;
        h2 = h;
    }
    /* the clearance where the reflected ray would touch */
    m = length * length / (4.0 * RADIO_AE_M * (h1 + h2));
    c = (h1 - h2) / (h1 + h2);
    cosine = 1.5 * c * sqrt(3.0 * m / ((m + 1.0) * (m + 1.0) * (m + 1.0)));
    half = 2.0 * sqrt((m + 1.0) / (3.0 * m)) * cos(PI / 3.0 + acos(cosine < 1.0 ? cosine : 1.0) / 3.0);
    d1 = 0.5 * length * (1.0 + half);
    d2 = length - d1;
    h = ((h1 - d1 * d1 * (0.5 / RADIO_AE_M)) * d2 + (h2 - d2 * d2 * (0.5 / RADIO_AE_M)) * d1) / length;
    need = 0.552 * sqrt(d1 * d2 * w->length / length);
    if (h >= need)
        return 0.0;
    a = beyond(w, sea, cbrt(los * los / (length * length)), length, h1, h2);
    return a > 0.0 ? (1.0 - h / need) * a : 0.0;
}

/* The height gain, but never less for a greater height: the two halves of the
 * formula meet at 2 with a step down of 0.02 dB. */
static double rising_gain(double b, double floor)
{
    double g = height_gain(b, floor);
    return b > 2.0 ? fmax(g, height_gain(2.0, floor)) : g;
}

/* 10 log of a length and of the square of its chord's share of it. */
static double spread(double length)
{
    double bent = length / RADIO_EARTH_M;
    bent = bent < 1.0 ? bent : 1.0;
    return db(length) + 2.0 * db(1.0 - bent * bent * (1.0 / 24.0));
}

/* Beyond the horizon, and where eq. 17a holds, the loss is steep x length +
 * 10 log length and a constant. A line through two points of that lies under
 * it between them, so it meets the most that may be lost no sooner. Heights
 * count through the constant alone, and all begins from a place that does not
 * depend on them: so the result never falls as one of them rises. */
double radio_horizon(const radio_wave *w, int sea, double h1, double h2, double most)
{
    const radio_surface *s = sea ? &w->sea : &w->land;
    double beta = beta_of(s, 1.0), y = beta * beta * w->y1, steep = 17.6 * beta * w->x1, from = 1.6 / (beta * w->x1);
    double sight = sqrt(2.0 * RADIO_AE_M) * (sqrt(h1) + sqrt(h2)), left, at, start, over, low, under;
    if (sight > RADIO_EARTH_M)
        return 1e9; /* from space: all of the earth */
    sight = sight > from ? sight : from;
    start = spread(from);
    left = most - (w->spread_db - 11.0 - db(beta * w->x1) + steep * from + start) + rising_gain(y * h1, s->floor) +
           rising_gain(y * h2, s->floor);
    if (left <= 0.0)
        return sight;
    /* Twice: the line from there to a place beyond, and between one short of
     * it and that. */
    at = from + left / steep;
    at = from + (at - from) * left / (steep * (at - from) + spread(at) - start);
    over = steep * (at - from) + spread(at) - start - left;
    low = at - over / steep;
    if (over > 0.0 && low > from) {
        under = left - (steep * (low - from) + spread(low) - start);
        at = low + (at - low) * under / (under + over);
    }
    return at > sight ? at : sight;
}

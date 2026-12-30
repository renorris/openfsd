/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The wind by itself (src/sweatbox/wind.h) and the weather model's files that it comes from (windgrib.h). The files are invented and made by
 * another program: tests/fixtures/sweatbox/wind/gen.py. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/buf.h"
#include "crypto/crypto.h"
#include "crypto_util.h"
#include "harness.h"
#include "suites.h"
#include "sweatbox/wind.h"
#include "sweatbox/windgrib.h"

#define FILES "tests/fixtures/sweatbox/wind/grib.tsv"
#define KT_MS 1.9438445

#define NEAR(got, want, within)                                                                  \
    do {                                                                                         \
        double g_ = (got), w_ = (want);                                                          \
        t_checks++;                                                                              \
        if (!(fabs(g_ - w_) <= (within)))                                                        \
            t_fail(__FILE__, __LINE__, "%s is %g, want %g within %g", #got, g_, w_, (double)(within)); \
    } while (0)

static sbx_pt pt(double lat, double lon)
{
    sbx_pt p;
    p.lat = lat;
    p.lon = lon;
    return p;
}

/* ---- the files ------------------------------------------------------------------ */

static slice cell(slice *line)
{
    const char *tab = memchr(line->p, '\t', line->n);
    size_t n = tab != NULL ? (size_t)(tab - line->p) : line->n;
    slice s = slice_make(line->p, n);
    *line = slice_drop(*line, n + 1u);
    return s;
}

static double num(slice s)
{
    double v = 0.0;
    T_EQ_INT(slice_to_double(s, &v), 0);
    return v;
}

/* The next line of that kind, with its name, from *at on. */
static int line_of(slice *at, const char *kind, slice *name, slice *line)
{
    while (at->n > 0) {
        const char *nl = memchr(at->p, '\n', at->n);
        size_t n = nl != NULL ? (size_t)(nl - at->p) : at->n;
        *line = slice_make(at->p, n);
        *at = slice_drop(*at, n + 1u);
        if (slice_eq_cstr(cell(line), kind)) {
            *name = cell(line);
            return 1;
        }
    }
    return 0;
}

static unsigned char *file_of(slice all, slice want, size_t *n)
{
    slice name, line;
    unsigned char *f = malloc(all.n);
    *n = 0;
    while (f != NULL && line_of(&all, "file", &name, &line))
        if (slice_eq(name, want)) {
            *n = base64_decode(line, f, all.n);
            break;
        }
    return f;
}

static int why_not(slice w)
{
    static const char *const names[] = {"OK", "NOT", "DAMAGED", "PACKING", "REGION", "NO_WIND", "TIMES", "MEMORY"};
    int i;
    for (i = 0; i < 8; i++)
        if (slice_eq_cstr(w, names[i]))
            return i;
    return -1;
}

static sbx_wind of_grid(const sbx_windgrid *g)
{
    sbx_wind w;
    memset(&w, 0, sizeof w);
    w.real = 1;
    w.g[0] = g;
    w.t0 = 1767225600;
    return w;
}

static void test_files(void)
{
    size_t size, n;
    char *text = t_read_file(FILES, &size);
    slice all = slice_make(text, text != NULL ? size : 0), at = all, name, line, was = {"", 0};
    sbx_windgrid *g = NULL;
    unsigned seen = 0;
    T_ASSERT(text != NULL);
    T_CASE("GRIB: what is in the files is what the program that made them says");
    while (line_of(&at, "at", &name, &line)) {
        double hpa = num(cell(&line)), lat = num(cell(&line)), lon = num(cell(&line)), u = num(cell(&line)), v = num(cell(&line));
        slice t = cell(&line);
        sbx_air_now a;
        sbx_wind w;
        unsigned l;
        if (!slice_eq(name, was)) {
            unsigned char *f = file_of(all, name, &n);
            sbx_windgrid_drop(g);
            T_EQ_INT(sbx_grib_winds(slice_make((const char *)f, n), &g), SBX_GRIB_OK);
            free(f);
            was = name;
            seen++;
            if (g == NULL)
                break;
            T_EQ_INT(sbx_windgrid_valid(g), 1767225600 + 12 * 3600); /* 2026-01-01 00:00 and twelve hours */
        }
        for (l = 0; sbx_wg_hpa[l] != (int)hpa; l++) {
        }
        w = of_grid(g);
        sbx_wind_at(&w, pt(lat, lon > 180.0 ? lon - 360.0 : lon), (double)sbx_wg_ft[l], 0, &a);
        NEAR(a.w.u / KT_MS, u, 0.051);
        NEAR(a.w.v / KT_MS, v, 0.051);
        if (!slice_eq_cstr(t, "-"))
            NEAR(a.temp_c, num(t), 0.051);
        else
            NEAR(a.temp_c, sbx_isa_c((double)sbx_wg_ft[l]), 0.051);
    }
    T_EQ_INT(seen, 7);
    sbx_windgrid_drop(g);
    T_CASE("GRIB: what cannot be used is refused, and why");
    at = all;
    seen = 0;
    while (line_of(&at, "why", &name, &line)) {
        unsigned char *f = file_of(all, name, &n);
        int rc = sbx_grib_winds(slice_make((const char *)f, n), &g);
        t_checks++;
        if (rc != why_not(line) || g != NULL)
            t_fail(__FILE__, __LINE__, "%.*s: %d, want %.*s", (int)name.n, name.p, rc, (int)line.n, line.p);
        free(f);
        seen++;
    }
    T_EQ_INT(seen, 14);
    T_CASE("GRIB: no byte of a file makes it read what is not there");
    {
        slice second = slice_cstr("second");
        unsigned char *f = file_of(all, second, &n), *z = malloc(n);
        size_t i;
        T_ASSERT(z != NULL && n > 0);
        for (i = 0; i < n; i += i < 400u ? 1u : 7u) {
            memcpy(z, f, n);
            z[i] ^= (unsigned char)(i % 3u == 0 ? 0xffu : 1u << (i % 8u));
            (void)sbx_grib_winds(slice_make((const char *)z, n), &g);
            sbx_windgrid_drop(g);
            (void)sbx_grib_winds(slice_make((const char *)f, i), &g); /* and cut there */
            sbx_windgrid_drop(g);
        }
        free(z);
        free(f);
    }
    free(text);
}

static void test_index(void)
{
    static const char idx[] =
        "1:0:d=2026122900:PRMSL:mean sea level:12 hour fcst:\n"
        "2:1000:d=2026122900:TMP:500 mb:12 hour fcst:\n"
        "3:3000:d=2026122900:RH:500 mb:12 hour fcst:\n"
        "4:4000:d=2026122900:UGRD:500 mb:12 hour fcst:\n"
        "5:6000:d=2026122900:VGRD:500 mb:12 hour fcst:\n"
        "6:8000:d=2026122900:UGRD:525 mb:12 hour fcst:\n"
        "7:9000:d=2026122900:UGRD:10 m above ground:12 hour fcst:\n"
        "8.1:9500:d=2026122900:UGRD:1000 mb:12 hour fcst:\n"
        "8.2:9500:d=2026122900:VGRD:1000 mb:12 hour fcst:\n";
    sbx_grib_piece p[SBX_GRIB_PIECES_MAX];
    T_CASE("the index of a file: which bytes have the winds");
    T_EQ_INT(sbx_grib_pieces(slice_cstr(idx), p), 3);
    T_EQ_INT(p[0].from, 1000);
    T_EQ_INT(p[0].to, 2999);
    T_EQ_INT(p[1].from, 4000);
    T_EQ_INT(p[1].to, 7999);
    T_EQ_INT(p[2].from, 9500);
    T_ASSERT(p[2].to == UINT64_MAX);
    T_EQ_INT(sbx_grib_pieces(slice_cstr("<html>no</html>\n"), p), 0);
    T_EQ_INT(sbx_grib_pieces(slice_cstr(""), p), 0);
    T_EQ_INT(sbx_grib_pieces(slice_cstr("1:500:d=1:UGRD:500 mb:x:\n2:400:d=1:VGRD:500 mb:x:\n"), p), 0); /* backwards */
}

/* ---- the forecast in space and time --------------------------------------------------- */

/* The same wind (m/s) everywhere on a level. */
static sbx_windgrid *even(int64_t valid, double u, double v, double more_each_level)
{
    unsigned l, i, j;
    const unsigned have[SBX_WG_WHAT] = {(1u << SBX_WG_LEVELS) - 1u, (1u << SBX_WG_LEVELS) - 1u, 0};
    sbx_windgrid *g = sbx_windgrid_new(valid);
    T_ASSERT(g != NULL);
    for (l = 0; l < SBX_WG_LEVELS; l++)
        for (i = 0; i < SBX_WG_LATS; i++)
            for (j = 0; j < SBX_WG_LONS; j++) {
                sbx_windgrid_set(g, l, SBX_WG_U, i, j, u + more_each_level * l);
                sbx_windgrid_set(g, l, SBX_WG_V, i, j, v);
            }
    T_EQ_INT(sbx_windgrid_finish(g, have), 0);
    return g;
}

static void test_between(void)
{
    sbx_windgrid *a = even(1000000, 10.0, 0.0, 0.0), *b = even(1000000 + SBX_WIND_STEP_S, 0.0, 20.0, 0.0), *c = even(1000000, 10.0, 0.0, 2.0);
    sbx_wind w = of_grid(a);
    sbx_air_now o;
    double was = 0.0;
    int i;
    T_CASE("between two forecasts and between two levels");
    w.g[1] = b;
    w.t0 = 1000000;
    for (i = 0; i <= 6; i++) {
        sbx_wind_at(&w, pt(50.0, -30.0), 20000.0, (uint32_t)i * 3600000u, &o);
        NEAR(o.w.u, 10.0 * KT_MS * (1.0 - i / 6.0), 1e-6);
        NEAR(o.w.v, 20.0 * KT_MS * i / 6.0, 1e-6);
    }
    sbx_wind_at(&w, pt(50.0, -30.0), 20000.0, 40000000u, &o); /* later than both */
    NEAR(o.w.v, 20.0 * KT_MS, 1e-9);
    w.t0 = 900000; /* before both */
    sbx_wind_at(&w, pt(50.0, -30.0), 20000.0, 0, &o);
    NEAR(o.w.u, 10.0 * KT_MS, 1e-9);
    w = of_grid(c);
    for (i = 3000; i < 60000; i += 100) { /* no steps in it */
        sbx_wind_at(&w, pt(50.0, -30.0), i, 0, &o);
        T_ASSERT(i == 3000 || (o.w.u >= was && o.w.u - was < 0.3));
        was = o.w.u;
    }
    NEAR(was, 28.0 * KT_MS, 1e-9);
    sbx_windgrid_drop(a);
    sbx_windgrid_drop(b);
    sbx_windgrid_drop(c);
}

/* Around the world and over the poles: nowhere a step. */
static void test_everywhere(void)
{
    const unsigned have[SBX_WG_WHAT] = {3, 3, 0};
    sbx_windgrid *g = sbx_windgrid_new(1);
    sbx_wind w = of_grid(g);
    unsigned l, i, j;
    sbx_air_now o, p;
    double x;
    for (l = 0; l < 2; l++)
        for (i = 0; i < SBX_WG_LATS; i++)
            for (j = 0; j < SBX_WG_LONS; j++) {
                sbx_windgrid_set(g, l, SBX_WG_U, i, j, 30.0 * sin(j * 2.0 * 3.14159265358979 / 180.0));
                sbx_windgrid_set(g, l, SBX_WG_V, i, j, i * 0.1);
            }
    T_EQ_INT(sbx_windgrid_finish(g, have), 0);
    T_CASE("no step at the date line, at Greenwich or at a pole");
    for (x = -400.0; x < 400.0; x += 0.25) {
        sbx_wind_at(&w, pt(10.0, x), 5000.0, 0, &o);
        sbx_wind_at(&w, pt(10.0, x + 0.25), 5000.0, 0, &p);
        T_ASSERT(fabs(o.w.u - p.w.u) < 0.4);
        sbx_wind_at(&w, pt(10.0, x + 360.0), 5000.0, 0, &p);
        T_ASSERT(fabs(o.w.u - p.w.u) < 1e-6);
    }
    for (x = -90.0; x < 90.0; x += 0.25) {
        sbx_wind_at(&w, pt(x, 20.0), 5000.0, 0, &o);
        NEAR(o.w.v, (x + 90.0) / 2.0 * 0.1 * KT_MS, 0.11);
    }
    sbx_wind_at(&w, pt(90.0, 0.0), 5000.0, 0, &o);
    NEAR(o.w.v, 9.0 * KT_MS, 1e-6);
    sbx_windgrid_drop(g);
}

/* ---- the ground ------------------------------------------------------------------------------ */

static void test_ground(void)
{
    sbx_windgrid *g = even(1000000, 20.0, 0.0, 0.0); /* from 270 at 38.9 kt */
    sbx_wind w = of_grid(g);
    sbx_wind_report r;
    sbx_wind_station *t = sbx_wind_station_at(&w, "XXDB", pt(52.0, -14.0), 500.0);
    sbx_blow blow;
    sbx_air_now o;
    double dir, kt, was = 0.0, d, k;
    int i;
    T_CASE("the wind on the ground: estimated, reported, by hand");
    T_EQ_INT(sbx_wind_ground(&w, t, 0, &blow), SBX_BLOW_ESTIMATE);
    sbx_uv_say(blow.w, &dir, &kt);
    NEAR(dir, 245.0, 0.1); /* the ground turns it to the left, */
    NEAR(kt, 38.9 * pow(33.0 / 2000.0, 1.0 / 7.0), 0.1);
    t->pos.lat = -52.0;
    (void)sbx_wind_ground(&w, t, 0, &blow);
    sbx_uv_say(blow.w, &dir, &kt);
    NEAR(dir, 295.0, 0.1); /* and in the south to the right */
    t->pos.lat = 52.0;
    T_EQ_INT(sbx_wind_group(slice_cstr("18010G18KT"), &r), 0);
    t->report = sbx_blow_of(&r);
    t->have = SBX_BLOW_REPORT;
    T_EQ_INT(sbx_wind_ground(&w, t, 0, &blow), SBX_BLOW_REPORT);
    sbx_wind_at(&w, t->pos, 510.0, 0, &o);
    sbx_uv_say(o.w, &dir, &kt);
    NEAR(dir, 180.0, 1e-6);
    NEAR(kt, 10.0, 1e-6);
    NEAR(o.gust, 8.0, 1e-6);
    T_CASE("from there up to the forecast without a step");
    for (i = 500; i <= 2600; i += 10) {
        sbx_wind_at(&w, t->pos, i, 0, &o);
        d = sqrt(o.w.u * o.w.u + (o.w.v - 10.0) * (o.w.v - 10.0));
        T_ASSERT(d >= was - 1e-9 && d - was < 7.0);
        T_ASSERT(o.gust <= 8.0);
        was = d;
    }
    NEAR(o.w.u, 20.0 * KT_MS, 1e-6);
    NEAR(o.w.v, 0.0, 1e-6);
    NEAR(o.gust, 0.0, 1e-9);
    T_CASE("and away from it without a step, to the forecast 30 miles from there");
    for (k = 0.0, was = 10.0; k < 40.0; k += 0.1) {
        sbx_wind_at(&w, sbx_offset(t->pos, 90.0, k), 520.0, 0, &o);
        T_ASSERT(fabs(o.w.v - was) < 0.2);
        was = o.w.v;
    }
    NEAR(o.w.v, 0.0, 1e-9);
    sbx_wind_at(&w, sbx_offset(t->pos, 90.0, 9.0), 520.0, 0, &o);
    NEAR(o.w.v, 10.0, 1e-6);
    T_CASE("two airports: each has its own, and between them it changes over");
    T_EQ_INT(sbx_wind_group(slice_cstr("36020KT"), &r), 0);
    {
        sbx_pt there = sbx_offset(pt(52.0, -14.0), 90.0, 20.0);
        sbx_wind_station *u = sbx_wind_station_at(&w, "XXNB", there, 0.0);
        u->report = sbx_blow_of(&r);
        u->have = SBX_BLOW_REPORT;
        sbx_wind_at(&w, there, 30.0, 0, &o);
        NEAR(o.w.v, -20.0, 0.01);
        sbx_wind_at(&w, pt(52.0, -14.0), 520.0, 0, &o);
        NEAR(o.w.v, 10.0, 0.01);
        for (k = 0.0, was = 10.0; k < 20.0; k += 0.1) {
            sbx_wind_at(&w, sbx_offset(pt(52.0, -14.0), 90.0, k), 200.0, 0, &o);
            T_ASSERT(o.w.v <= was + 0.01 && was - o.w.v < 0.7);
            was = o.w.v;
        }
    }
    T_CASE("by hand goes before all, for that airport or for all");
    w.have_all = 1;
    w.all.w = sbx_uv_from(90.0, 5.0);
    T_EQ_INT(sbx_wind_ground(&w, &w.st[0], 0, &blow), SBX_BLOW_HAND);
    NEAR(blow.w.u, -5.0, 1e-9);
    w.st[0].have |= SBX_BLOW_HAND;
    w.st[0].hand.w = sbx_uv_from(90.0, 7.0);
    (void)sbx_wind_ground(&w, &w.st[0], 0, &blow);
    NEAR(blow.w.u, -7.0, 1e-9);
    sbx_windgrid_drop(g);
}

static void test_by_hand(void)
{
    sbx_wind w;
    sbx_air_now o;
    double dir, kt;
    int i;
    memset(&w, 0, sizeof w);
    T_CASE("nothing: calm, exactly");
    sbx_wind_at(&w, pt(53.4, -6.3), 5000.0, 0, &o);
    T_ASSERT(o.w.u <= 0.0 && o.w.u >= 0.0 && o.w.v <= 0.0 && o.w.v >= 0.0 && o.gust <= 0.0);
    NEAR(o.temp_c, 5.09, 0.01);
    T_CASE("only on the ground: that is the wind up to the circuit, and gone at 2000 ft");
    w.have_all = 1;
    w.all.w = sbx_uv_from(270.0, 15.0);
    w.all.gust = 10.0;
    for (i = 0; i < 40000; i += 500) {
        sbx_wind_at(&w, pt(53.4, -6.3), i, 0, &o);
        NEAR(o.w.u, i <= 1000 ? 15.0 : i == 1500 ? 7.5 : 0.0, 1e-9);
    }
    T_CASE("everywhere and at every altitude");
    sbx_wind_everywhere(&w, sbx_uv_from(270.0, 15.0), 0.0);
    for (i = 0; i < 60000; i += 500) {
        sbx_wind_at(&w, pt(53.4, -6.3), i, 0, &o);
        NEAR(o.w.u, 15.0, 1e-9);
    }
    T_CASE("for altitudes too: evenly to the next standard one, or to the next that is set when none is between them");
    w.nlevel = 0;
    T_EQ_INT(sbx_wind_level_set(&w, 30000.0, sbx_uv_from(270.0, 95.0)), 0);
    T_EQ_INT(sbx_wind_level_set(&w, 10000.0, sbx_uv_from(270.0, 35.0)), 0);
    T_EQ_INT(sbx_wind_level_set(&w, 10800.0, sbx_uv_from(270.0, 45.0)), 0);
    sbx_wind_at(&w, pt(53.4, -6.3), 10400.0, 0, &o);
    NEAR(o.w.u, 40.0, 1e-9);
    sbx_wind_at(&w, pt(53.4, -6.3), 9500.0, 0, &o);
    NEAR(o.w.u, 17.5, 1e-9);
    sbx_wind_at(&w, pt(53.4, -6.3), 8999.0, 0, &o);
    NEAR(o.w.u, 0.0, 1e-9);
    sbx_wind_at(&w, pt(53.4, -6.3), 12000.0, 0, &o);
    NEAR(o.w.u, 0.0, 1e-9);
    sbx_wind_at(&w, pt(53.4, -6.3), 27000.0, 0, &o);
    NEAR(o.w.u, 47.5, 1e-9);
    sbx_wind_at(&w, pt(53.4, -6.3), 34000.0, 0, &o);
    NEAR(o.w.u, 0.0, 1e-9);
    T_EQ_INT(sbx_wind_level_off(&w, 10800.0), 0);
    T_CASE("above the highest standard altitude: as at the highest that is set");
    T_EQ_INT(sbx_wind_level_set(&w, 55000.0, sbx_uv_from(270.0, 30.0)), 0);
    sbx_wind_at(&w, pt(53.4, -6.3), 59000.0, 0, &o);
    NEAR(o.w.u, 30.0, 1e-9);
    T_EQ_INT(sbx_wind_level_off(&w, 55000.0), 0);
    T_EQ_INT(sbx_wind_level_set(&w, 30000.0, sbx_uv_from(270.0, 95.0)), 0);
    T_EQ_INT(sbx_wind_level_set(&w, 10000.0, sbx_uv_from(270.0, 35.0)), 0);
    T_CASE("set again, and taken away");
    T_EQ_INT(sbx_wind_level_set(&w, 10000.0, sbx_uv_from(270.0, 45.0)), 0);
    T_EQ_INT(w.nlevel, 2);
    T_EQ_INT(sbx_wind_level_off(&w, 12000.0), -1);
    T_EQ_INT(sbx_wind_level_off(&w, 10000.0), 0);
    T_EQ_INT(sbx_wind_level_off(&w, 30000.0), 0);
    for (i = 0; i < (int)SBX_WIND_BY_HAND; i++)
        T_EQ_INT(sbx_wind_level_set(&w, 1000.0 * (SBX_WIND_BY_HAND - (unsigned)i), sbx_uv_from(10.0 * i, 20.0)), 0);
    T_EQ_INT(sbx_wind_level_set(&w, 50000.0, w.all.w), -1);
    for (i = 1; i < (int)SBX_WIND_BY_HAND; i++)
        T_ASSERT(w.level[i].ft > w.level[i - 1].ft);
    T_CASE("directions through north, and back");
    for (i = 0; i <= 360; i += 5) {
        sbx_uv_say(sbx_uv_from(i, 30.0), &dir, &kt);
        NEAR(fabs(sbx_angle(dir, i)), 0.0, 1e-9);
        NEAR(kt, 30.0, 1e-9);
        T_ASSERT(dir > 0.0 && dir <= 360.0);
    }
    T_CASE("more airports than there is room for: the farthest goes that nobody set by hand");
    for (i = 0; i < (int)SBX_WIND_STATIONS + 5; i++) {
        char icao[8] = "XA00";
        icao[2] = (char)('0' + i / 10);
        icao[3] = (char)('0' + i % 10);
        T_ASSERT(sbx_wind_station_at(&w, icao, pt(50.0, i), 0.0) != NULL);
        if (i == 0)
            w.st[0].have = SBX_BLOW_HAND;
    }
    T_EQ_INT(w.nst, SBX_WIND_STATIONS);
    T_ASSERT(sbx_wind_find(&w, "XA00") != NULL && sbx_wind_find(&w, "XA52") != NULL && sbx_wind_find(&w, "XA01") == NULL);
    sbx_wind_forget(&w, "XA00");
    T_ASSERT(sbx_wind_find(&w, "XA00") == NULL);
    for (i = 0; i < (int)w.nst; i++)
        w.st[i].have = SBX_BLOW_HAND;
    T_ASSERT(sbx_wind_station_at(&w, "XB01", pt(0.0, 0.0), 0.0) != NULL && w.nst == SBX_WIND_STATIONS);
    sbx_wind_find(&w, "XB01")->have = SBX_BLOW_HAND;
    T_ASSERT(sbx_wind_station_at(&w, "XB02", pt(0.0, 0.0), 0.0) == NULL);
}

static void test_reports(void)
{
    static const struct {
        const char *metar;
        int rc, known;
        double dir, kt, gust;
        int vrb;
    } T[] = {
        {"XXDB 291730Z 27015G25KT 9999 SCT020 08/04 Q1003", 0, 1, 270, 15, 25, 0},
        {"XXDB 291730Z AUTO 00000KT 0800 FG", 0, 1, 0, 0, 0, 0},
        {"XXDB 291730Z VRB03KT CAVOK", 0, 1, 0, 3, 0, 1},
        {"XXDB 291730Z 360105G120KT 9999", 0, 1, 360, 105, 120, 0},
        {"XXDB 291730Z 09010MPS 9999", 0, 1, 90, 19.438, 0, 0},
        {"XXDB 291730Z 09037KMH 9999", 0, 1, 90, 19.978, 0, 0},
        {"XXDB 291730Z /////KT 9999", 0, 0, 0, 0, 0, 0},
        {"XXDB 291730Z 9999 SCT020 08/04 Q1003", -1, 0, 0, 0, 0, 0},
        {"XXDB 291730Z NIL TEMPO 27015KT", -1, 0, 0, 0, 0, 0},
        {"XXDB 291730Z 37015KT", -1, 0, 0, 0, 0, 0},
        {"", -1, 0, 0, 0, 0, 0},
    };
    static const char *const bad[] = {"291708G12MPS", "270260KT", "27020G999KT", "27015", "KT", "2701KT", "27015GKT", "27015G5KT", "27015G2555KT", "270A5KT", "27015G25GKT", "270150000KT", "VRBKT", "27015G25KT5555555555"};
    sbx_wind_report r;
    size_t i;
    T_CASE("weather reports");
    for (i = 0; i < sizeof T / sizeof T[0]; i++) {
        T_EQ_INT(sbx_wind_metar(slice_cstr(T[i].metar), &r), T[i].rc);
        T_EQ_INT(r.known, T[i].known);
        T_EQ_INT(r.vrb, T[i].vrb);
        NEAR(r.dir, T[i].dir, 1e-9);
        NEAR(r.kt, T[i].kt, 0.01);
        NEAR(r.gust_kt, T[i].gust, 0.01);
    }
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++)
        T_EQ_INT(sbx_wind_group(slice_cstr(bad[i]), &r), -1);
    T_EQ_INT(sbx_wind_group(slice_cstr("27015g25kt"), &r), 0);
    (void)sbx_wind_group(slice_cstr("VRB04KT"), &r);
    T_ASSERT(sbx_blow_of(&r).vrb);
    NEAR(sbx_blow_of(&r).gust, 4.0, 1e-9);
    NEAR(sbx_blow_of(&r).w.u, 0.0, 1e-9);
}

/* ---- in a saved session ------------------------------------------------------------------------ */

static void test_tiles(void)
{
    char *text = malloc(SBX_WG_TILE_TEXT + 1u);
    unsigned char have[SBX_WG_TILES];
    size_t size, n;
    char *all = t_read_file(FILES, &size);
    unsigned char *f = file_of(slice_make(all, size), slice_cstr("second"), &n);
    sbx_windgrid *g = NULL, *h = sbx_windgrid_new(1767268800);
    sbx_wind a, b;
    sbx_air_now o, p;
    unsigned t = sbx_windgrid_tile(pt(53.4, -6.3)), pole = sbx_windgrid_tile(pt(90.0, 15.0));
    double x;
    T_CASE("a piece of a forecast as text: exact inside, as at its edge outside");
    T_EQ_INT(sbx_grib_winds(slice_make((const char *)f, n), &g), 0);
    memset(have, 0, sizeof have);
    sbx_windgrid_tile_write(g, t, text);
    T_EQ_INT(strlen(text), SBX_WG_TILE_TEXT);
    T_EQ_INT(sbx_windgrid_tile_read(h, t, slice_cstr(text)), 0);
    have[t] = 1;
    sbx_windgrid_tile_write(g, pole, text);
    T_EQ_INT(sbx_windgrid_tile_read(h, pole, slice_cstr(text)), 0);
    have[pole] = 1;
    T_ASSERT(!sbx_windgrid_part(g));
    sbx_windgrid_tiles_finish(h, have);
    T_ASSERT(sbx_windgrid_part(h));
    a = of_grid(g);
    b = of_grid(h);
    for (x = 50.0; x < 68.0; x += 0.37) {
        sbx_wind_at(&a, pt(x, -20.0 + (x - 50.0)), x * 600.0, 0, &o);
        sbx_wind_at(&b, pt(x, -20.0 + (x - 50.0)), x * 600.0, 0, &p);
        T_ASSERT(memcmp(&o, &p, sizeof o) == 0);
    }
    sbx_wind_at(&a, pt(60.0, -2.0), 20000.0, 0, &o); /* the last column of the tile */
    sbx_wind_at(&b, pt(60.0, 9.0), 20000.0, 0, &p);
    NEAR(p.w.u, o.w.u, 1e-9);
    T_CASE("text that is no such piece");
    T_EQ_INT(sbx_windgrid_tile_read(h, t, slice_make(text, SBX_WG_TILE_TEXT - 1u)), -1);
    T_EQ_INT(sbx_windgrid_tile_read(h, SBX_WG_TILES, slice_cstr(text)), -1);
    text[77] = '*';
    T_EQ_INT(sbx_windgrid_tile_read(h, t, slice_cstr(text)), -1);
    text[77] = text[76] = 'A';
    T_EQ_INT(sbx_windgrid_tile_read(h, t, slice_cstr(text)), -1);
    sbx_windgrid_drop(g);
    sbx_windgrid_drop(h);
    free(f);
    free(all);
    free(text);
}

/* ---- speeds --------------------------------------------------------------------------------------- */

static void test_speeds(void)
{
    double hdg, gs, track, back;
    int i;
    T_CASE("the wind triangle, both ways");
    for (i = 0; i < 360; i += 15) {
        T_EQ_INT(sbx_wind_crab(sbx_uv_from(240.0, 60.0), i, 250.0, &hdg, &gs), 1);
        sbx_wind_drift(sbx_uv_from(240.0, 60.0), hdg, 250.0, &track, &back);
        NEAR(sbx_angle(track, i), 0.0, 1e-9);
        NEAR(back, gs, 1e-9);
    }
    T_EQ_INT(sbx_wind_crab(sbx_uv_from(90.0, 60.0), 360.0, 120.0, &hdg, &gs), 1);
    NEAR(hdg, 30.0, 1e-9); /* half its speed from the side: 30 degrees */
    NEAR(gs, 120.0 * cos(3.14159265358979 / 6.0), 1e-9);
    T_EQ_INT(sbx_wind_crab(sbx_uv_from(270.0, 50.0), 270.0, 120.0, &hdg, &gs), 1);
    NEAR(gs, 70.0, 1e-9);
    T_EQ_INT(sbx_wind_crab(sbx_uv_from(90.0, 130.0), 360.0, 120.0, &hdg, &gs), 0);
    NEAR(hdg, 90.0, 1e-9);
    NEAR(gs, 10.0, 1e-9);
    T_EQ_INT(sbx_wind_crab(sbx_uv_from(90.0, 130.0), 90.0, 120.0, &hdg, &gs), 0);
    T_CASE("indicated and true airspeed, and Mach");
    NEAR(sbx_tas_kt(250.0, 0.0, 15.0), 250.0, 0.01);
    NEAR(sbx_tas_kt(250.0, 10000.0, sbx_isa_c(10000.0)), 288.7, 0.1);
    NEAR(sbx_tas_kt(280.0, 35000.0, sbx_isa_c(35000.0)), 473.4, 0.1);
    NEAR(sbx_mach_kt(sbx_isa_c(36089.0)), 573.6, 0.2);
    NEAR(sbx_tas_kt(280.0, 35000.0, sbx_isa_c(35000.0)) / sbx_mach_kt(sbx_isa_c(35000.0)), 0.8214, 0.0002);
    for (i = 60; i < 340; i += 20)
        NEAR(sbx_ias_kt(sbx_tas_kt(i, 100.0 * i, -20.0), 100.0 * i, -20.0), i, 1e-6);
}

void suite_sbx_wind(void)
{
    test_files();
    test_index();
    test_between();
    test_everywhere();
    test_ground();
    test_by_hand();
    test_reports();
    test_tiles();
    test_speeds();
}

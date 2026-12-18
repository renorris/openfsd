/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The STARS automation's rules (src/nas/starsgeo.c), its records and the
 * adaptation and aircraft data it reads, as tables with the documented
 * parameters. The engines that run them are in test_nas_engine.c. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "core/buf.h"
#include "core/msgpack.h"
#include "core/slice.h"
#include "atc/acdata.h"
#include "atc/defaults.h"
#include "atc/demo.h"
#include "atc/eramgeo.h"
#include "atc/surface.h"
#include "atc/strips.h"
#include "atc/facility.h"
#include "atc/nasrec.h"
#include "atc/starsgeo.h"

/* EIDW runway 28L: threshold, true course, field elevation. */
#define THR_LAT 53.4213
#define THR_LON (-6.2505)
#define CRS 275.3
#define ELEV 242

/* The point nm from (lat, lon) on bearing brg. */
static void along(double lat, double lon, double brg, double nm, double *olat, double *olon)
{
    nas_auto_trk t;
    int alt;
    memset(&t, 0, sizeof t);
    t.lat = lat;
    t.lon = lon;
    t.gs_kt = 3600.0; /* a nm a second */
    t.trk_deg = brg;
    nas_auto_ahead(&t, nm, olat, olon, &alt);
}

/* A track nm out on 28L's final (off nm to the right, seen on final),
 * flying trk at gs, at alt. */
static nas_auto_trk final(double out, double off, int alt, double trk, double gs)
{
    nas_auto_trk t;
    double lat, lon;
    memset(&t, 0, sizeof t);
    along(THR_LAT, THR_LON, CRS + 180.0, out, &lat, &lon);
    if (off != 0.0)
        along(lat, lon, CRS + (off > 0 ? 90.0 : -90.0), fabs(off), &lat, &lon);
    t.lat = lat;
    t.lon = lon;
    t.has_alt = 1;
    t.alt_ft = alt;
    t.trk_deg = trk;
    t.gs_kt = gs;
    return t;
}

static nas_auto_trk at(double lat, double lon, int alt, double trk, double gs, int vs)
{
    nas_auto_trk t;
    memset(&t, 0, sizeof t);
    t.lat = lat;
    t.lon = lon;
    t.has_alt = 1;
    t.alt_ft = alt;
    t.trk_deg = trk;
    t.gs_kt = gs;
    t.vs_fpm = vs;
    return t;
}

static void test_stca(void)
{
    nas_auto_trk a, b;
    double lat, lon;
    T_CASE("nas auto: STCA: 3 nm and 1000 ft now, or 5 s ahead, unless the separation is increasing");
    /* head-on at 300 kt each: 600 kt closing is 0.83 nm in 5 s */
    a = at(53.0, -6.0, 5000, 90.0, 300.0, 0);
    along(53.0, -6.0, 90.0, 2.5, &lat, &lon);
    b = at(lat, lon, 5000, 270.0, 300.0, 0);
    T_EQ_INT(nas_stca_conflict(&a, &b), 1);
    T_EQ_INT(nas_stca_conflict(&b, &a), 1);
    along(53.0, -6.0, 90.0, 3.5, &lat, &lon); /* 3.5 now, 2.67 in 5 s */
    b = at(lat, lon, 5000, 270.0, 300.0, 0);
    T_EQ_INT(nas_stca_conflict(&a, &b), 1);
    along(53.0, -6.0, 90.0, 4.0, &lat, &lon); /* 3.17 in 5 s */
    b = at(lat, lon, 5000, 270.0, 300.0, 0);
    T_EQ_INT(nas_stca_conflict(&a, &b), 0);
    /* 1000 ft apart is separated */
    along(53.0, -6.0, 90.0, 2.0, &lat, &lon);
    b = at(lat, lon, 6000, 270.0, 300.0, 0);
    T_EQ_INT(nas_stca_conflict(&a, &b), 0);
    b.alt_ft = 5999;
    T_EQ_INT(nas_stca_conflict(&a, &b), 1);
    /* diverging at 2 nm: the separation is increasing */
    b = at(lat, lon, 5000, 90.0, 300.0, 0);
    a.trk_deg = 270.0;
    T_EQ_INT(nas_stca_conflict(&a, &b), 0);
    /* in trail at the same speed: not increasing, a conflict */
    a.trk_deg = 90.0;
    T_EQ_INT(nas_stca_conflict(&a, &b), 1);
    /* 1200 ft apart now, closing to 950 ft in 5 s */
    b = at(lat, lon, 6200, 90.0, 300.0, -3000);
    T_EQ_INT(nas_stca_conflict(&a, &b), 1);
    b.vs_fpm = -1800; /* 1050 ft in 5 s */
    T_EQ_INT(nas_stca_conflict(&a, &b), 0);
    /* climbing away from a 900 ft separation: increasing */
    b = at(lat, lon, 5900, 90.0, 300.0, 3000);
    T_EQ_INT(nas_stca_conflict(&a, &b), 0);
    /* no Mode C: none */
    b = at(lat, lon, 5000, 90.0, 300.0, 0);
    b.has_alt = 0;
    T_EQ_INT(nas_stca_conflict(&a, &b), 0);

    T_CASE("nas auto: STCA suppression zone: 4 nm wide, 30 nm out, field to 1500 ft above the glideslope");
    {
        nas_stca_zone z;
        nas_auto_trk t;
        z.lat = THR_LAT;
        z.lon = THR_LON;
        z.course_deg = CRS;
        z.elev_ft = ELEV;
        /* 10 nm out the glideslope is 242 + 3184 ft: the top 4926 ft */
        t = final(10.0, 0.0, 3000, CRS, 160.0);
        T_EQ_INT(nas_stca_in_zone(&z, &t), 1);
        t = final(10.0, 0.0, 4900, CRS, 160.0);
        T_EQ_INT(nas_stca_in_zone(&z, &t), 1);
        t = final(10.0, 0.0, 5000, CRS, 160.0);
        T_EQ_INT(nas_stca_in_zone(&z, &t), 0);
        t = final(10.0, 0.0, 200, CRS, 160.0); /* below the field */
        T_EQ_INT(nas_stca_in_zone(&z, &t), 0);
        t = final(10.0, 1.9, 3000, CRS, 160.0);
        T_EQ_INT(nas_stca_in_zone(&z, &t), 1);
        t = final(10.0, -1.9, 3000, CRS, 160.0);
        T_EQ_INT(nas_stca_in_zone(&z, &t), 1);
        t = final(10.0, 2.1, 3000, CRS, 160.0);
        T_EQ_INT(nas_stca_in_zone(&z, &t), 0);
        t = final(29.9, 0.0, 9000, CRS, 160.0);
        T_EQ_INT(nas_stca_in_zone(&z, &t), 1);
        t = final(30.1, 0.0, 9000, CRS, 160.0);
        T_EQ_INT(nas_stca_in_zone(&z, &t), 0);
        t = final(-1.0, 0.0, 1000, CRS, 160.0); /* past the threshold */
        T_EQ_INT(nas_stca_in_zone(&z, &t), 0);
    }
}

static void test_atpa(void)
{
    nas_atpa_geom v;
    nas_auto_trk t, l, f;
    nas_wake A = {'A', 'J', 0}, B = {'B', 'H', 0}, C = {'C', 'H', 0}, E = {'E', 'L', 1}, F = {'F', 'L', 0},
             I = {'I', 'S', 0}, none = {0, 0, 0};
    T_CASE("nas auto: ATPA volume: on final within its length, widths, floor and ceiling, and heading");
    v.lat = THR_LAT;
    v.lon = THR_LON;
    v.course_deg = CRS;
    v.length_nm = 20.0;
    v.left_nm = 6000.0 / 6076.12;
    v.right_nm = 3000.0 / 6076.12;
    v.floor_ft = 0;
    v.ceiling_ft = 6000;
    v.max_dev = 90;
    t = final(8.0, 0.0, 3000, CRS, 160.0);
    T_ASSERT(fabs(nas_atpa_inside(&v, &t) - 8.0) < 0.01);
    t = final(8.0, 0.0, 3000, CRS + 85.0, 160.0);
    T_ASSERT(nas_atpa_inside(&v, &t) > 0.0);
    t = final(8.0, 0.0, 3000, CRS + 95.0, 160.0);
    T_ASSERT(nas_atpa_inside(&v, &t) < 0.0);
    t = final(8.0, 0.0, 3000, CRS + 180.0, 160.0);
    T_ASSERT(nas_atpa_inside(&v, &t) < 0.0);
    t = final(20.5, 0.0, 3000, CRS, 160.0);
    T_ASSERT(nas_atpa_inside(&v, &t) < 0.0);
    t = final(8.0, 0.0, 6100, CRS, 160.0);
    T_ASSERT(nas_atpa_inside(&v, &t) < 0.0);
    t = final(8.0, -0.9, 3000, CRS, 160.0); /* 0.9 nm left: inside 6000 ft */
    T_ASSERT(nas_atpa_inside(&v, &t) > 0.0);
    t = final(8.0, 0.9, 3000, CRS, 160.0); /* 0.9 nm right: outside 3000 ft */
    T_ASSERT(nas_atpa_inside(&v, &t) < 0.0);
    t = final(8.0, 0.4, 3000, CRS, 160.0);
    T_ASSERT(nas_atpa_inside(&v, &t) > 0.0);

    T_CASE("nas auto: ATPA in-trail minima: CWT categories, weight classes, radar 3 nm or 2.5 nm");
    T_ASSERT(nas_atpa_required(1, &A, &I, 0) == 8.0);
    T_ASSERT(nas_atpa_required(1, &A, &B, 0) == 5.0);
    T_ASSERT(nas_atpa_required(1, &B, &F, 0) == 5.0);
    T_ASSERT(nas_atpa_required(1, &B, &C, 0) == 4.0);
    T_ASSERT(nas_atpa_required(1, &C, &E, 0) == 3.5);
    T_ASSERT(nas_atpa_required(1, &E, &I, 0) == 4.0);
    T_ASSERT(nas_atpa_required(1, &F, &F, 0) == 3.0);
    T_ASSERT(nas_atpa_required(1, &F, &F, 1) == 2.5);
    T_ASSERT(nas_atpa_required(1, &B, &A, 1) == 2.5); /* a lighter leader: no wake minimum */
    T_ASSERT(nas_atpa_required(1, &none, &F, 0) == 3.0);
    /* weight classes when the facility does not use CWT, or a category is unknown */
    T_ASSERT(nas_atpa_required(0, &A, &B, 0) == 6.0);
    T_ASSERT(nas_atpa_required(0, &A, &F, 0) == 7.0);
    T_ASSERT(nas_atpa_required(0, &A, &I, 0) == 8.0);
    T_ASSERT(nas_atpa_required(0, &B, &C, 0) == 4.0);
    T_ASSERT(nas_atpa_required(0, &B, &F, 0) == 5.0);
    T_ASSERT(nas_atpa_required(0, &B, &I, 0) == 6.0);
    T_ASSERT(nas_atpa_required(0, &E, &I, 0) == 5.0);
    T_ASSERT(nas_atpa_required(0, &F, &I, 0) == 4.0);
    T_ASSERT(nas_atpa_required(0, &F, &F, 0) == 3.0);
    T_ASSERT(nas_atpa_required(0, &F, &F, 1) == 2.5);

    T_CASE("nas auto: ATPA alerts: 24 s ahead alert, 45 s ahead warning, else monitor");
    l = final(6.0, 0.0, 2000, CRS, 140.0);
    f = final(11.0, 0.0, 3500, CRS, 140.0);
    T_ASSERT(fabs(nas_atpa_least(&f, &l, NAS_ATPA_WARNING_S) - 5.0) < 0.01);
    T_EQ_INT(nas_atpa_status(&f, &l, 4.0), NAS_ATPA_MONITOR);
    /* 30 kt faster from 5.3 nm: 5.1 nm in 24 s, 4.93 nm in 45 s */
    f = final(11.3, 0.0, 3500, CRS, 170.0);
    T_EQ_INT(nas_atpa_status(&f, &l, 5.0), NAS_ATPA_WARNING);
    /* 60 kt faster: 4.9 nm in 24 s */
    f = final(11.3, 0.0, 3500, CRS, 200.0);
    T_EQ_INT(nas_atpa_status(&f, &l, 5.0), NAS_ATPA_ALERT);
    /* already inside the minimum */
    f = final(10.5, 0.0, 3500, CRS, 140.0);
    T_EQ_INT(nas_atpa_status(&f, &l, 5.0), NAS_ATPA_ALERT);
    /* the follower slower: the gap opens, the least is now */
    f = final(11.3, 0.0, 3500, CRS, 120.0);
    T_ASSERT(fabs(nas_atpa_least(&f, &l, NAS_ATPA_WARNING_S) - 5.3) < 0.01);
    T_EQ_INT(nas_atpa_status(&f, &l, 5.0), NAS_ATPA_MONITOR);
}

static void test_rules(void)
{
    unsigned char used[NAS_LINE_MAX + 1];
    int i;
    T_CASE("nas auto: coasting: 30 s on the display, then 5 min on the Coast/Suspend list, then gone");
    T_EQ_INT(nas_coast_phase(1000, 1000, 0, 0), 1);
    T_EQ_INT(nas_coast_phase(1000, 30999, 0, 0), 1);
    T_EQ_INT(nas_coast_phase(1000, 31000, 0, 0), 2);
    T_EQ_INT(nas_coast_phase(1000, 330999, 0, 0), 2);
    T_EQ_INT(nas_coast_phase(1000, 331000, 0, 0), 0);
    T_EQ_INT(nas_coast_phase(0xfffff000u, 0xfffff000u + 40000u, 0, 0), 2); /* across the wrap */
    T_EQ_INT(nas_coast_phase(5000, 4000, 0, 0), 1);                         /* a clock a little behind */
    T_EQ_INT(nas_coast_phase(0, 1500, 1000, 2000), 2);
    T_EQ_INT(nas_coast_phase(0, 3000, 1000, 2000), 0);

    T_CASE("nas auto: association: the assigned code squawked, and the callsign is the plan's");
    T_EQ_INT(nas_auto_associated(1, 02000, 02000, "EIN123", "EIN123"), 1);
    T_EQ_INT(nas_auto_associated(1, 00000, 00000, "EIN123", "EIN123"), 1);
    T_EQ_INT(nas_auto_associated(0, 02000, 02000, "EIN123", "EIN123"), 0);
    T_EQ_INT(nas_auto_associated(1, 02001, 02000, "EIN123", "EIN123"), 0);
    T_EQ_INT(nas_auto_associated(1, 02000, 0xffff, "EIN123", "EIN123"), 0);
    T_EQ_INT(nas_auto_associated(1, 02000, 02000, "EIN124", "EIN123"), 0);
    T_EQ_INT(nas_auto_associated(1, 02000, 02000, "EIN123", ""), 0);

    T_CASE("nas auto: a departure: the auto-tracker, else whoever assigned the code, else WHO");
    T_EQ_INT(nas_departure_acquirer(1, 0, 0), 1);
    T_EQ_INT(nas_departure_acquirer(1, 1, 1), 1);
    T_EQ_INT(nas_departure_acquirer(0, 1, 1), 2);
    T_EQ_INT(nas_departure_acquirer(0, 1, 0), 0);
    T_EQ_INT(nas_departure_acquirer(0, 0, 1), 0);

    T_CASE("nas auto: line numbers: the lowest free of 1 .. 99");
    memset(used, 0, sizeof used);
    T_EQ_INT(nas_line_alloc(used), 1);
    used[1] = used[2] = used[3] = 1;
    T_EQ_INT(nas_line_alloc(used), 4);
    used[2] = 0;
    T_EQ_INT(nas_line_alloc(used), 2);
    for (i = 1; i <= NAS_LINE_MAX; i++)
        used[i] = 1;
    T_EQ_INT(nas_line_alloc(used), 0);
    used[99] = 0;
    T_EQ_INT(nas_line_alloc(used), 99);

    T_CASE("nas auto: a plan's cruise altitude in hundreds of feet");
    T_EQ_INT(nas_cruise_100ft("FL350"), 350);
    T_EQ_INT(nas_cruise_100ft("F350"), 350);
    T_EQ_INT(nas_cruise_100ft("350"), 350);
    T_EQ_INT(nas_cruise_100ft("35000"), 350);
    T_EQ_INT(nas_cruise_100ft("6500"), 65);
    T_EQ_INT(nas_cruise_100ft("A065"), 65);
    T_EQ_INT(nas_cruise_100ft("VFR"), -1);
    T_EQ_INT(nas_cruise_100ft(""), -1);
    T_EQ_INT(nas_cruise_100ft(NULL), -1);

    T_CASE("nas auto: scratchpad rules: route prefix with # digits, exclusive altitude bounds, ### the cruise");
    {
        nas_sp_rule r;
        char out[16];
        memset(&r, 0, sizeof r);
        snprintf(r.pattern, sizeof r.pattern, "SUROX");
        snprintf(r.tmpl, sizeof r.tmpl, "SUR");
        r.has_max = 1;
        r.max = 250;
        T_EQ_INT(nas_sprule_match(&r, "SUROX UL975 LAPEN", 240), 1);
        T_EQ_INT(nas_sprule_match(&r, "SUROX UL975 LAPEN", 250), 0);
        T_EQ_INT(nas_sprule_match(&r, "SUROX UL975 LAPEN", 350), 0);
        T_EQ_INT(nas_sprule_match(&r, "SUROX UL975 LAPEN", -1), 0);
        T_EQ_INT(nas_sprule_match(&r, "LAPMO SUROX", 240), 0);
        T_EQ_INT(nas_sprule_match(&r, "SURO", 240), 0);
        r.has_max = 0;
        r.has_min = 1;
        r.min = 100;
        T_EQ_INT(nas_sprule_match(&r, "SUROX", 101), 1);
        T_EQ_INT(nas_sprule_match(&r, "SUROX", 100), 0);
        snprintf(r.pattern, sizeof r.pattern, "LAP#");
        r.has_min = 0;
        T_EQ_INT(nas_sprule_match(&r, "LAP1W LAPMO", 100), 1);
        T_EQ_INT(nas_sprule_match(&r, "LAPMO", 100), 0);
        r.pattern[0] = '\0'; /* every route */
        T_EQ_INT(nas_sprule_match(&r, "", 100), 1);
        snprintf(r.tmpl, sizeof r.tmpl, "###");
        T_EQ_INT(nas_sprule_match(&r, "", -1), 0); /* ### needs a cruise altitude */
        nas_sprule_text(&r, 350, out, sizeof out);
        T_EQ_STR(out, "350");
        nas_sprule_text(&r, 65, out, sizeof out);
        T_EQ_STR(out, "065");
        snprintf(r.tmpl, sizeof r.tmpl, "X###");
        nas_sprule_text(&r, 240, out, sizeof out);
        T_EQ_STR(out, "X240");
        snprintf(r.tmpl, sizeof r.tmpl, "SUR");
        nas_sprule_text(&r, 240, out, sizeof out);
        T_EQ_STR(out, "SUR");
    }

    T_CASE("nas auto: the altimeter from a METAR; altitudes shown corrected below 18,000 ft");
    T_EQ_INT(nas_metar_altimeter("EIDW 171200Z 27010KT 9999 FEW020 08/04 Q1013 NOSIG"), 2991);
    T_EQ_INT(nas_metar_altimeter("KJFK 171151Z 31012KT 10SM FEW250 03/M08 A3012 RMK AO2"), 3012);
    T_EQ_INT(nas_metar_altimeter("EIDW 171200Z 27010KT 9999"), -1);
    T_EQ_INT(nas_metar_altimeter(""), -1);
    T_EQ_INT(nas_display_alt(17000, 3012), 170);
    T_EQ_INT(nas_display_alt(20000, 3012), 198); /* pressure altitude above the transition */
    T_EQ_INT(nas_display_alt(18100, 3012), 181); /* 17,900 ft pressure: below it */
    T_EQ_INT(nas_display_alt(20000, 2972), 202);
    T_EQ_INT(nas_display_alt(4960, -1), 50);
    T_EQ_INT(nas_display_alt(-40, 2992), 0);
}

static void test_acdata(void)
{
    nas_acdata d;
    const nas_actype *t;
    char ty[8];
    static const char CWT[] = "[{\"typeCode\":\"ZZ01\",\"weightCode\":\"H\",\"cwtCode\":\"C\"},"
                              "{\"typeCode\":\"B744\",\"weightCode\":\"H\",\"cwtCode\":\"B\"}]";
    static const char SPECS[] = "[{\"Designator\":\"ZZ02\",\"ManufacturerCode\":\"X\",\"WTC\":\"M\"},"
                                "{\"Designator\":\"ZZ01\",\"WTC\":\"H\"}]";
    T_CASE("nas auto: aircraft types: the built-in table and the data files");
    memset(&d, 0, sizeof d);
    T_EQ_INT(nas_acdata_builtin(&d), 0);
    t = nas_acdata_find(&d, "H/B744/L");
    T_ASSERT(t != NULL && t->cwt == 'B' && t->weight == 'H' && t->wtc == 'H');
    t = nas_acdata_find(&d, "A320/M-SDE2E3FGHIJ1J5RWY/LB1");
    T_ASSERT(t != NULL && t->cwt == 'F' && t->weight == 'L' && t->wtc == 'M');
    t = nas_acdata_find(&d, "B752");
    T_ASSERT(t != NULL && t->cwt == 'E');
    t = nas_acdata_find(&d, "A388");
    T_ASSERT(t != NULL && t->cwt == 'A' && t->weight == 'J');
    T_ASSERT(nas_acdata_find(&d, "ZZ99") == NULL);
    nas_acdata_free(&d);
    nas_actype_of("H/B744/L", ty);
    T_EQ_STR(ty, "B744");
    nas_actype_of("B738/L", ty);
    T_EQ_STR(ty, "B738");
    nas_actype_of("C172", ty);
    T_EQ_STR(ty, "C172");
    memset(&d, 0, sizeof d);
    T_EQ_INT(nas_acdata_load_cwt(&d, CWT, sizeof CWT - 1u), 0);
    T_EQ_INT(nas_acdata_load_specs(&d, SPECS, sizeof SPECS - 1u), 0);
    t = nas_acdata_find(&d, "ZZ01");
    T_ASSERT(t != NULL && t->cwt == 'C' && t->weight == 'H' && t->wtc == 'H');
    t = nas_acdata_find(&d, "ZZ02");
    T_ASSERT(t != NULL && t->cwt == 0 && t->wtc == 'M');
    nas_acdata_free(&d);
    T_EQ_INT(nas_acdata_load_cwt(&d, "{", 1), -1);
    nas_acdata_free(&d);
    {
        buf b;
        buf_init(&b, 1u << 16);
        nas_acdata_builtin_cwt_json(&b);
        memset(&d, 0, sizeof d);
        T_EQ_INT(nas_acdata_load_cwt(&d, b.p, b.len), 0);
        t = nas_acdata_find(&d, "B744");
        T_ASSERT(t != NULL && t->cwt == 'B');
        nas_acdata_free(&d);
        buf_reset(&b);
        nas_acdata_builtin_specs_json(&b);
        T_EQ_INT(nas_acdata_load_specs(&d, b.p, b.len), 0);
        t = nas_acdata_find(&d, "A320");
        T_ASSERT(t != NULL && t->wtc == 'M');
        nas_acdata_free(&d);
        buf_free(&b);
    }
}

static void test_adaptation(void)
{
    buf b;
    nas_artcc a;
    char err[200];
    int sf;
    const nas_area *ar;
    T_CASE("nas auto: the demo's STARS automation adaptation reads");
    buf_init(&b, 1u << 20);
    nas_demo_artcc(&b);
    T_EQ_INT(nas_artcc_parse(&a, b.p, b.len, err, sizeof err), 0);
    sf = nas_artcc_facility(&a, "DUB");
    T_ASSERT(sf >= 0);
    if (sf < 0) {
        buf_free(&b);
        return;
    }
    T_EQ_INT(a.fac[sf].recat, 1);
    ar = nas_artcc_area(&a, sf, "dub-a");
    T_ASSERT(ar != NULL && ar->nssa == 1 && strcmp(a.ids[ar->ssa0], "EIDW") == 0);
    T_ASSERT(ar != NULL && ar->ntwr == 1 && strcmp(ar->twr_apt[0], "EIDW") == 0 && ar->twr_range[0] == 30);
    T_EQ_STR(nas_artcc_primary_airport(&a, sf, ar), "EIDW");
    T_EQ_INT(nas_artcc_ssa_airport(&a, sf, "EIDW"), 1);
    T_EQ_INT(nas_artcc_ssa_airport(&a, sf, "EICK"), 0);
    T_EQ_INT(a.nsprule, 2);
    T_ASSERT(!a.sprule[0].secondary && strcmp(a.sprule[0].pattern, "SUROX") == 0 &&
             strcmp(a.sprule[0].tmpl, "SUR") == 0 && !a.sprule[0].has_min && a.sprule[0].has_max &&
             a.sprule[0].max == 250 && a.sprule[0].napt == 1);
    T_ASSERT(a.sprule[1].secondary && strcmp(a.sprule[1].tmpl, "###") == 0 && a.sprule[1].has_min &&
             a.sprule[1].min == 100 && a.sprule[1].napt == 0);
    T_EQ_INT(a.natpa, 1);
    if (a.natpa == 1) {
        const nas_atpa_vol *v = &a.atpa[0];
        T_EQ_STR(v->id, "EIDW28L");
        T_EQ_STR(v->airport, "EIDW");
        T_EQ_INT(v->fac, sf);
        T_EQ_INT(v->mag_hdg, 277);
        T_EQ_INT(v->max_dev, 90);
        T_ASSERT(v->length_nm == 20.0 && v->rs_on && v->rs_nm == 10.0);
        T_EQ_INT(v->width_l_ft, 6000);
        T_EQ_INT(v->ceiling_ft, 6000);
        T_EQ_INT(v->nsp, 2);
        T_ASSERT(strcmp(a.atpasp[v->sp0].entry, "VIS") == 0 && a.atpasp[v->sp0].ineligible &&
                 !a.atpasp[v->sp0].sp2);
        T_ASSERT(strcmp(a.atpasp[v->sp0 + 1].entry, "R16") == 0 && !a.atpasp[v->sp0 + 1].ineligible);
        T_EQ_INT(v->ntd, 2);
        T_ASSERT(strcmp(a.atpatcp[v->td0].tcp, "dub-tcp-1d") == 0 && a.atpatcp[v->td0].monitor);
        T_ASSERT(strcmp(a.atpatcp[v->td0 + 1].tcp, "dub-tcp-1t") == 0 && !a.atpatcp[v->td0 + 1].monitor);
    }
    nas_artcc_free(&a);
    buf_free(&b);
}

static void test_records(void)
{
    buf b;
    buf_init(&b, 4096);
    T_CASE("nas auto: line number, coast, conflict and ATPA records round-trip");
    {
        nas_linerec r, k;
        memset(&r, 0, sizeof r);
        r.number = 42;
        r.at_ms = 4000000000u;
        r.free_ms = 17;
        nas_put_linerec(&b, &r);
        T_EQ_INT(nas_read_linerec(slice_make(b.p, b.len), &k), 0);
        T_EQ_INT(k.number, 42);
        T_EQ_INT(k.at_ms, (long long)4000000000u);
        T_EQ_INT(k.free_ms, 17);
        T_EQ_INT(nas_read_linerec(slice_cstr("\x91\x02"), &k), -1);
    }
    {
        nas_coastrec r, k;
        memset(&r, 0, sizeof r);
        memcpy(r.aid, "EIN123", 7);
        r.lat = 53.5;
        r.lon = -6.1;
        r.has_alt = 1;
        r.alt_ft = 5000;
        r.gs_kt = 250;
        r.trk_deg = 275.5;
        r.start_ms = 123456;
        r.owner = 0x0001aaaabbbbccccull;
        memcpy(r.owner_label, "EIDW_APP", 9);
        r.code = 00000;
        memcpy(r.sp1, "SUR", 4);
        memcpy(r.sp2, "350", 4);
        r.temp_alt = 80;
        memcpy(r.voice, "v", 2);
        buf_reset(&b);
        nas_put_coastrec(&b, &r);
        T_EQ_INT(nas_read_coastrec(slice_make(b.p, b.len), &k), 0);
        T_EQ_STR(k.aid, "EIN123");
        T_ASSERT(k.lat == 53.5 && k.lon == -6.1 && k.trk_deg == 275.5);
        T_EQ_INT(k.has_alt, 1);
        T_EQ_INT(k.alt_ft, 5000);
        T_EQ_INT(k.gs_kt, 250);
        T_EQ_INT(k.start_ms, 123456);
        T_ASSERT(k.owner == r.owner);
        T_EQ_STR(k.owner_label, "EIDW_APP");
        T_EQ_INT(k.code, 0);
        T_EQ_STR(k.sp1, "SUR");
        T_EQ_STR(k.sp2, "350");
        T_EQ_INT(k.temp_alt, 80);
        T_EQ_STR(k.voice, "v");
        r.code = 0xffff;
        r.temp_alt = -1;
        buf_reset(&b);
        nas_put_coastrec(&b, &r);
        T_EQ_INT(nas_read_coastrec(slice_make(b.p, b.len), &k), 0);
        T_EQ_INT(k.code, 0xffff);
        T_EQ_INT(k.temp_alt, -1);
    }
    {
        nas_carec r, k;
        memset(&r, 0, sizeof r);
        memcpy(r.a, "00000000000000aa", 17);
        memcpy(r.b, "00000000000000bb", 17);
        r.since_ms = 99;
        buf_reset(&b);
        nas_put_carec(&b, &r);
        T_EQ_INT(nas_read_carec(slice_make(b.p, b.len), &k), 0);
        T_EQ_STR(k.a, "00000000000000aa");
        T_EQ_STR(k.b, "00000000000000bb");
        T_EQ_INT(k.since_ms, 99);
    }
    {
        nas_atparec r, k;
        memset(&r, 0, sizeof r);
        memcpy(r.lead, "00000000000000aa", 17);
        r.sep10 = 50;
        r.status = NAS_ATPA_WARNING;
        memcpy(r.volume, "EIDW28L", 8);
        buf_reset(&b);
        nas_put_atparec(&b, &r);
        T_EQ_INT(nas_read_atparec(slice_make(b.p, b.len), &k), 0);
        T_EQ_STR(k.lead, "00000000000000aa");
        T_EQ_INT(k.sep10, 50);
        T_EQ_INT(k.status, NAS_ATPA_WARNING);
        T_EQ_STR(k.volume, "EIDW28L");
    }
    T_CASE("nas auto: a track record carries the scratchpad rules applied; an older one reads without them");
    {
        nas_trackrec r, k;
        mp_reader m;
        uint32_t n, i;
        buf c;
        nas_trackrec_init(&r);
        r.sprules = 3;
        buf_reset(&b);
        nas_put_trackrec(&b, &r);
        T_EQ_INT(nas_read_trackrec(slice_make(b.p, b.len), &k), 0);
        T_EQ_INT(k.sprules, 3);
        /* the same record as a release before 6e wrote it: the fields 6e and 6f appended left out */
        mp_reader_init(&m, b.p, b.len);
        T_EQ_INT(mp_read_array(&m, &n), 0);
        buf_init(&c, 1024);
        mp_array(&c, n - 3u);
        for (i = 0; i + 3u < n; i++) {
            size_t at = m.off;
            T_EQ_INT(mp_skip(&m), 0);
            buf_put(&c, b.p + at, m.off - at);
        }
        T_EQ_INT(nas_read_trackrec(slice_make(c.p, c.len), &k), 0);
        T_EQ_INT(k.sprules, 0);
        buf_free(&c);
    }
    buf_free(&b);
}

/* Integration tests shorten these intervals. Check the shipping values
 * separately so that a change cannot pass unnoticed. */
static void test_defaults(void)
{
    T_CASE("nas auto: normal scan rates, history and alert refresh");
    T_EQ_INT(NAS_STARS_SCAN_US, 1000000);
    T_EQ_INT(NAS_ERAM_SWEEP_US, 12000000);
    T_EQ_INT(NAS_ERAM_HIST, 5);
    T_EQ_INT(NAS_TOWER_SWEEP_US, 1000000);
    T_EQ_INT(NAS_PASS_MS, 1000);
    T_EQ_INT(NAS_CA_CLEAR_PASSES, 2);
    T_EQ_INT(NAS_ERAM_CA_MS, 5000);

    T_CASE("nas auto: release, warning and recall intervals");
    T_EQ_INT(NAS_COORD_ACK_LIFE_MS, 180000);
    T_EQ_INT(NAS_COORD_WARN_MS, 60000);
    T_EQ_INT(NAS_COORD_RECALL_MS, 10000);

    T_CASE("nas auto: departure and display limits");
    T_ASSERT(NAS_DEPART_NM == 3.0);
    T_ASSERT(NAS_CAB_RANGE_NM == 20.0);
    T_ASSERT(NAS_SAID_RANGE_NM == 100.0);

    T_CASE("nas auto: coasts, plan and identifier retention");
    T_EQ_INT(NAS_ERAM_COAST_MS, 300000);
    T_EQ_INT(NAS_ERAM_ROUTE_MS, 30000);
    T_EQ_INT(NAS_CID_HOLD_MS, 300000);
    T_EQ_INT(NAS_PLAN_KEEP_MS, 600000);
    T_EQ_INT(NAS_LINE_HOLD_MS, 300000);
    T_EQ_INT(NAS_COAST_LIST_MS, 30000);
    T_EQ_INT(NAS_COAST_KEEP_MS, 300000);
    T_EQ_INT(NAS_ASDEX_COAST_MS, 45000);
    T_EQ_INT(NAS_ASDEX_SUSPEND_MS, 3600000);
    T_EQ_INT(NAS_ASDEX_INHIBIT_MS, 180000);
    T_EQ_INT(NAS_STRIP_CLOSE_MS, 300000);
}

void suite_nas_auto(void)
{
    test_defaults();
    test_stca();
    test_atpa();
    test_rules();
    test_acdata();
    test_adaptation();
    test_records();
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The ERAM display's pure parts as tables with their documented
 * parameters: magnetic variation (WMM2025), route expansion, direct-to and
 * dot-notation amendments against a NavData fixture, conflict alert
 * prediction, target symbols, range readouts, and the records the
 * displays share. The engines that run them are in test_nas_engine.c. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "core/buf.h"
#include "core/msgpack.h"
#include "core/slice.h"
#include "atc/demo.h"
#include "nas/eram.h"
#include "atc/eramgeo.h"
#include "nas/eramroute.h"
#include "nas/internal.h"
#include "atc/magvar.h"
#include "atc/nasrec.h"
#include "atc/navdata.h"

static int near(double a, double b, double tol) { return fabs(a - b) <= tol; }

static void test_magvar(void)
{
    /* NOAA's WMM2025 test values: year, height (km), latitude, longitude, declination */
    static const struct {
        double year, alt_km, lat, lon, decl;
    } V[] = {
        {2025.0, 28, 89, -121, -99.77}, {2025.0, 48, 80, -96, -29.91}, {2025.0, 54, 82, 87, 54.89},
        {2025.0, 65, 43, 93, 0.50},     {2025.0, 51, -33, 109, -5.49}, {2025.5, 6, -36, -137, 20.28},
    };
    size_t i;
    T_CASE("nas eram: magnetic variation is WMM2025's");
    for (i = 0; i < sizeof V / sizeof V[0]; i++)
        T_ASSERT(near(nas_magvar_km(V[i].lat, V[i].lon, V[i].alt_km, V[i].year), V[i].decl, 0.01));
    /* Dublin, late 2026: about a degree west */
    T_ASSERT(near(nas_magvar(53.42, -6.27, 2026.96), -1.127, 0.01));
    T_ASSERT(near(nas_true_to_mag(90.0, 53.42, -6.27, 2026.96), 91.127, 0.01));
    T_ASSERT(near(nas_decimal_year(1767225600), 2026.0, 1e-6)); /* 2026-01-01T00:00:00Z */
    T_ASSERT(near(nas_decimal_year(-5), 1970.0, 1e-9));
}

/* A route as one line: "dep route dest". */
static void line_of(const nas_rt_text *t, char *out, size_t cap)
{
    char route[1024], dep[16], dest[16];
    nas_rt_join(t, route, sizeof route, dep, sizeof dep, dest, sizeof dest);
    snprintf(out, cap, "%s%s%s%s%s", dep, dep[0] ? " " : "", route, dest[0] && route[0] ? " " : "", dest);
}

static void ids_of(const nas_rt_exp *x, char *out, size_t cap)
{
    size_t i, at = 0;
    out[0] = '\0';
    for (i = 0; i < x->n && at + 1u < cap; i++)
        at += (size_t)snprintf(out + at, cap - at, "%s%s", i ? " " : "", x->p[i].id);
}

static int splice(const char *dep, const char *route, const char *dest, const char *amend, char *out, size_t cap)
{
    nas_rt_text t, o;
    nas_rt_split(dep, route, dest, &t);
    if (nas_rt_splice(&t, amend, &o) != 0)
        return -1;
    line_of(&o, out, cap);
    return 0;
}

static void test_routes(void)
{
    nas_navdata nav;
    buf b;
    char err[128], s[256];
    nas_rt_text t, o;
    nas_rt_exp *x = malloc(sizeof *x);
    nas_geo g, pts[64];
    size_t n;
    int term;
    memset(&nav, 0, sizeof nav);
    buf_init(&b, 4096);
    nas_demo_navdata(&b);
    T_ASSERT(x != NULL);
    T_EQ_INT(nas_navdata_parse(&nav, (const uint8_t *)b.p, b.len, err, sizeof err), 0);

    T_CASE("nas eram: a route field as elements");
    nas_rt_split("EIDW", "N0450F350 DCT SUROX2A.LAPEN DCT LIFFY/N0450F350 UL975 LAPEN", "EGLL", &t);
    line_of(&t, s, sizeof s);
    T_EQ_STR(s, "EIDW SUROX2A LAPEN LIFFY UL975 LAPEN EGLL");
    T_ASSERT(t.has_dep && t.has_dest);

    T_CASE("nas eram: routes expand through SIDs, airways and STARs");
    nas_rt_split("EIDW", "SUROX2A LAPEN", "", &t);
    nas_rt_expand(&nav, &t, 2026.5, x);
    ids_of(x, s, sizeof s);
    T_EQ_STR(s, "EIDW DUB SUROX LAPEN");
    nas_rt_split("", "LIFFY UL975 LAPEN", "", &t);
    nas_rt_expand(&nav, &t, 2026.5, x);
    ids_of(x, s, sizeof s);
    T_EQ_STR(s, "LIFFY SUROX LAPEN");
    nas_rt_split("", "LIFFY LAPMO1W", "EIDW", &t);
    nas_rt_expand(&nav, &t, 2026.5, x);
    ids_of(x, s, sizeof s);
    T_EQ_STR(s, "LIFFY LAPMO DUB EIDW");
    /* fix-radial-distance and latitude/longitude elements are places too */
    nas_rt_split("", "DUB090010 5325N/00616W", "", &t);
    nas_rt_expand(&nav, &t, 2026.5, x);
    T_EQ_INT((long)x->n, 2);
    T_ASSERT(near(x->p[1].lat, 53.0 + 25.0 / 60.0, 1e-9) && near(x->p[1].lon, -(6.0 + 16.0 / 60.0), 1e-9));
    T_ASSERT(near(nas_rt_dist(53.5065, -6.3041, x->p[0].lat, x->p[0].lon), 10.0, 0.01));
    /* the radial is magnetic: true bearing = 090 + variation (west: less) */
    T_ASSERT(near(nas_rt_bearing(53.5065, -6.3041, x->p[0].lat, x->p[0].lon), 90.0 + nas_magvar(53.5065, -6.3041, 2026.5),
                  0.1));

    T_CASE("nas eram: locations as messages type them");
    T_EQ_INT(nas_rt_location(&nav, "//SUROX", NULL, 2026.5, &g), 0);
    T_ASSERT(near(g.lat, 53.2667, 1e-9));
    T_EQ_INT(nas_rt_location(&nav, "4220N/7110W", NULL, 2026.5, &g), 0);
    T_ASSERT(near(g.lat, 42.0 + 20.0 / 60.0, 1e-9) && near(g.lon, -(71.0 + 10.0 / 60.0), 1e-9));
    T_EQ_INT(nas_rt_location(&nav, "EIDW", NULL, 2026.5, &g), 0);
    T_EQ_INT(nas_rt_location(&nav, "NOWHERE", NULL, 2026.5, &g), -1);
    T_EQ_INT(nas_rt_location(&nav, "9999N/00000W", NULL, 2026.5, &g), -1);

    T_CASE("nas eram: present positions as FRDs from the reference fixes");
    {
        const char *refs[] = {"DUB"};
        nas_geo p = nas_rt_dest(53.5065, -6.3041, 90.0 + nas_magvar(53.5065, -6.3041, 2026.5), 12.0);
        nas_rt_frd(&nav, refs, 1, p, 2026.5, s, sizeof s);
        T_EQ_STR(s, "DUB090012");
        p.lat = 10.0;
        p.lon = 10.0; /* far from every fix: latitude/longitude */
        nas_rt_frd(&nav, refs, 1, p, 2026.5, s, sizeof s);
        T_EQ_STR(s, "1000N/01000E");
    }

    T_CASE("nas eram: route display lines are the route ahead for the minutes asked");
    nas_rt_split("EIDW", "SUROX2A LAPEN", "", &t);
    nas_rt_expand(&nav, &t, 2026.5, x);
    g.lat = 53.48;
    g.lon = -6.0; /* past DUB, towards SUROX */
    T_EQ_INT((long)nas_rt_next(x, g), 2);
    n = nas_rt_line(&t, x, g, 480.0, 0.0, pts, 64, &term);
    T_EQ_INT((long)n, 3); /* here, SUROX, LAPEN */
    T_ASSERT(near(pts[2].lat, 52.95, 1e-9));
    T_EQ_INT(term, 0); /* no destination */
    n = nas_rt_line(&t, x, g, 480.0, 2.0, pts, 64, &term); /* 16 nm */
    T_EQ_INT((long)n, 2);
    T_ASSERT(near(nas_rt_dist(g.lat, g.lon, pts[1].lat, pts[1].lon), 16.0, 0.05));
    nas_rt_split("", "LIFFY LAPMO1W", "EIDW", &t);
    nas_rt_expand(&nav, &t, 2026.5, x);
    g.lat = 53.5;
    g.lon = -5.3;
    n = nas_rt_line(&t, x, g, 300.0, 0.0, pts, 64, &term);
    T_EQ_INT(term, 1); /* to the destination: marked */
    T_ASSERT(near(pts[n - 1u].lat, 53.4213, 1e-9));

    T_CASE("nas eram: QU direct to a fix on the route (BOS V1 JFK + QU GDM BOSOX)");
    nas_rt_split("EIDW", "DUB LIFFY UL975 LAPEN", "", &t);
    nas_rt_expand(&nav, &t, 2026.5, x);
    g.lat = 53.50;
    g.lon = -6.10;
    {
        const char *fx[] = {"DUBTS", "SUROX"};
        T_EQ_INT(nas_rt_direct(&t, x, g, fx, 2, "DUB078008", &o), 0);
        line_of(&o, s, sizeof s);
        T_EQ_STR(s, "EIDW DUB078008 DUBTS SUROX UL975 LAPEN");
        fx[1] = "LAPMO"; /* not on the route */
        T_EQ_INT(nas_rt_direct(&t, x, g, fx, 2, "DUB078008", &o), -1);
    }
    {
        const char *fx[] = {"LAPEN"};
        T_EQ_INT(nas_rt_direct(&t, x, g, fx, 1, "DUB078008", &o), 0);
        line_of(&o, s, sizeof s);
        T_EQ_STR(s, "EIDW DUB078008 LAPEN");
    }

    T_CASE("nas eram: AM RTE dot notation");
    /* each on KBOS SSOXS SEY PARCH3 KJFK; the documented results of the
     * first and third rows were made after the second (BUZRD in them) */
    T_EQ_INT(splice("KBOS", "SSOXS BUZRD SEY PARCH3", "KJFK", "LOGAN4.SSOXS", s, sizeof s), 0);
    T_EQ_STR(s, "KBOS LOGAN4 SSOXS BUZRD SEY PARCH3 KJFK");
    T_EQ_INT(splice("KBOS", "SSOXS SEY PARCH3", "KJFK", "SSOXS.BUZRD.SEY", s, sizeof s), 0);
    T_EQ_STR(s, "KBOS SSOXS BUZRD SEY PARCH3 KJFK");
    T_EQ_INT(splice("KBOS", "SSOXS BUZRD SEY PARCH3", "KJFK", "SEY.ROBER2", s, sizeof s), 0);
    T_EQ_STR(s, "KBOS SSOXS BUZRD SEY ROBER2 KJFK");
    T_EQ_INT(splice("KBOS", "SSOXS SEY PARCH3", "KJFK", "LOGAN4.BOSOX.JFK", s, sizeof s), 0);
    T_EQ_STR(s, "KBOS LOGAN4 BOSOX JFK KJFK");
    T_EQ_INT(splice("KBOS", "SSOXS SEY PARCH3", "KJFK", "KBED[", s, sizeof s), 0);
    T_EQ_STR(s, "KBED SSOXS SEY PARCH3 KJFK");
    T_EQ_INT(splice("KBOS", "SSOXS SEY PARCH3", "KJFK", "KBED\xE2\x86\x91", s, sizeof s), 0); /* U+2191 */
    T_EQ_STR(s, "KBED SSOXS SEY PARCH3 KJFK");
    T_EQ_INT(splice("KBOS", "SSOXS SEY PARCH3", "KJFK", "SEY.VALRE.HAARP3.KLGA]", s, sizeof s), 0);
    T_EQ_STR(s, "KBOS SSOXS SEY VALRE HAARP3 KLGA");
    T_EQ_INT(splice("KBOS", "SSOXS SEY PARCH3", "KJFK", "SEY.VALRE.HAARP3.KLGA\xC2\x81", s, sizeof s), 0); /* U+0081 */
    T_EQ_STR(s, "KBOS SSOXS SEY VALRE HAARP3 KLGA");
    /* the departure must be the only element; the destination comes last */
    T_EQ_INT(splice("KBOS", "SSOXS SEY PARCH3", "KJFK", "KBED[.SSOXS", s, sizeof s), -1);
    T_EQ_INT(splice("KBOS", "SSOXS SEY PARCH3", "KJFK", "KLGA].SEY", s, sizeof s), -1);
    T_EQ_INT(splice("KBOS", "SSOXS SEY PARCH3", "KJFK", "SSOXS..SEY", s, sizeof s), -1);

    nas_navdata_free(&nav);
    buf_free(&b);
    free(x);
}

/* A message: tokens split on spaces; "^AID" a picked aircraft, "@lat,lon"
 * a picked place. */
static void msg_of(const char *text, nas_eram_msg *m)
{
    const char *s = text;
    memset(m, 0, sizeof *m);
    while (*s) {
        size_t n = 0;
        nas_eram_element *e;
        while (*s == ' ')
            s++;
        while (s[n] && s[n] != ' ')
            n++;
        if (n == 0 || m->n == NAS_ERAM_MAX_ELEMENTS)
            break;
        e = &m->el[m->n++];
        if (s[0] == '^') {
            e->is_pick = 1;
            memcpy(e->text, s + 1, n - 1u);
        } else if (s[0] == '@') {
            char tmp[64];
            char *end;
            memcpy(tmp, s + 1, n - 1u);
            tmp[n - 1u] = '\0';
            e->is_pick = 1;
            e->has_loc = 1;
            e->lat = strtod(tmp, &end);
            e->lon = strtod(end + 1, NULL);
        } else {
            memcpy(e->text, s, n < NAS_ERAM_TOKEN_MAX - 1u ? n : NAS_ERAM_TOKEN_MAX - 1u);
        }
        s += n;
    }
}

static int parse(const char *text, nas_eram_cmd *c)
{
    nas_eram_msg m;
    msg_of(text, &m);
    return nas_eram_parse(&m, c);
}

static void test_grammar(void)
{
    /* every documented form, and what is wrong with the rest */
    static const struct {
        const char *text;
        int kind;
        const char *err; /* NAS_EM_BAD */
    } G[] = {
        /* implied, with or without QN, and QZ for the forms without an altitude */
        {"12A", NAS_EM_PICK, NULL},
        {"^EIN123", NAS_EM_PICK, NULL},
        {"QN 12A", NAS_EM_PICK, NULL},
        {"QZ 12A", NAS_EM_PICK, NULL},
        {"/OK 12A", NAS_EM_PICK, NULL},
        {"QN /OK ^EIN123", NAS_EM_PICK, NULL},
        {"/OK", NAS_EM_BAD, "NOT ENOUGH PARAMETERS"},
        {"/OK 02 12A", NAS_EM_BAD, "FORMAT"},
        {"//12A", NAS_EM_ON_FREQ, NULL},
        {"// 12A", NAS_EM_ON_FREQ, NULL},
        {"QN // ^EIN123", NAS_EM_ON_FREQ, NULL},
        {"//", NAS_EM_BAD, "NOT ENOUGH PARAMETERS"},
        {"6 12A", NAS_EM_LEADER, NULL},
        {"/0 12A", NAS_EM_LEADER, NULL},
        {"9/3 ^EIN123", NAS_EM_LEADER, NULL},
        {"02 12A", NAS_EM_HANDOFF, NULL},
        {"EIDW_APP ^EIN123", NAS_EM_HANDOFF, NULL},
        {"350 12A", NAS_EM_ASSIGNED, NULL},
        {"QN 350 12A", NAS_EM_HANDOFF, NULL}, /* QN takes no altitude: "350" is a sector */
        {"A B 12A", NAS_EM_BAD, "FORMAT"},
        {"@53.4,-6.2", NAS_EM_BAD, "FORMAT"},
        /* QZ */
        {"QZ 240 12A", NAS_EM_ASSIGNED, NULL},
        {"QZ VFR 12A", NAS_EM_ASSIGNED, NULL},
        {"QZ VFR/055 12A", NAS_EM_ASSIGNED, NULL},
        {"QZ OTP 12A", NAS_EM_ASSIGNED, NULL},
        {"QZ OTP/105 12A", NAS_EM_ASSIGNED, NULL},
        {"QZ 200B250 12A", NAS_EM_ASSIGNED, NULL},
        {"QZ 250B200 12A", NAS_EM_BAD, "FORMAT"},
        {"QZ 350", NAS_EM_BAD, "NOT ENOUGH PARAMETERS"},
        /* QQ, QR */
        {"QQ 110 12A", NAS_EM_INTERIM, NULL},
        {"QQ R110 12A", NAS_EM_INTERIM, NULL},
        {"QQ L090 12A", NAS_EM_INTERIM, NULL},
        {"QQ L 12A", NAS_EM_INTERIM, NULL},
        {"QQ P110 12A", NAS_EM_INTERIM, NULL},
        {"QQ 12A", NAS_EM_INTERIM, NULL},
        {"QQ /// 110 12A", NAS_EM_INTERIM, NULL},
        {"QQ /TT L090 12A", NAS_EM_INTERIM, NULL},
        {"QQ 110 12A/34B/EIN123", NAS_EM_INTERIM, NULL},
        {"QQ R 12A", NAS_EM_BAD, "FORMAT"},
        {"QQ 1100 12A", NAS_EM_BAD, "FORMAT"},
        {"QQ 110 120 12A", NAS_EM_BAD, "FORMAT"},
        {"QR 123 12A", NAS_EM_REPORTED, NULL},
        {"QR 12A", NAS_EM_REPORTED, NULL},
        /* QS */
        {"QS H270 12A", NAS_EM_HSF, NULL},
        {"QS /250 12A", NAS_EM_HSF, NULL},
        {"QS */ 12A", NAS_EM_HSF, NULL},
        {"QS /* 12A", NAS_EM_HSF, NULL},
        {"QS * 12A", NAS_EM_HSF, NULL},
        {"QS 12A", NAS_EM_HSF_TOGGLE, NULL},
        /* QP */
        {"QP 02 12A", NAS_EM_POINTOUT, NULL},
        {"QP A 12A", NAS_EM_PO_ACK, NULL},
        {"QP A 02 12A", NAS_EM_PO_ACK, NULL},
        {"QP 12A", NAS_EM_PO_LDB, NULL},
        {"QP J 12A", NAS_EM_HALO, NULL},
        {"QP T ^EIN123", NAS_EM_HALO, NULL},
        {"QP A 02 03 12A", NAS_EM_BAD, "FORMAT"},
        /* QT, QX, QH */
        {"QT 12A", NAS_EM_TRACK_START, NULL},
        {"QT @53.4,-6.2 EIN123", NAS_EM_TRACK_START, NULL},
        {"QT //DUB EIN123", NAS_EM_TRACK_START, NULL},
        {"QT D ^EIN123 EIN123", NAS_EM_TRACK_START, NULL},
        {"QT DUB EIN123", NAS_EM_BAD, "FORMAT"},
        {"QT D EIN123", NAS_EM_BAD, "NOT ENOUGH PARAMETERS"},
        {"QX 12A", NAS_EM_TRACK_DROP, NULL},
        {"QX /OK 12A", NAS_EM_TRACK_DROP, NULL},
        {"QX", NAS_EM_BAD, "NOT ENOUGH PARAMETERS"},
        {"QX 02 12A", NAS_EM_BAD, "FORMAT"},
        {"QH F @53.4,-6.2 12A", NAS_EM_FREEZE, NULL},
        {"QH F //SUROX 12A", NAS_EM_FREEZE, NULL},
        {"QH 12A", NAS_EM_BAD, "NOT ENOUGH PARAMETERS"},
        {"QH X //SUROX 12A", NAS_EM_BAD, "FORMAT"},
        {"QH F 12A", NAS_EM_BAD, "NOT ENOUGH PARAMETERS"},
        /* QF, DM, QB */
        {"QF 12A", NAS_EM_READOUT, NULL},
        {"QF", NAS_EM_BAD, "NOT ENOUGH PARAMETERS"},
        {"DM EIN123", NAS_EM_DM, NULL},
        {"DM 02 EIN123", NAS_EM_BAD, "FORMAT"},
        {"QB 4601 12A", NAS_EM_BEACON, NULL},
        {"QB 12A", NAS_EM_BEACON, NULL},
        {"QB L 12A", NAS_EM_EQUIP, NULL},
        {"QB /V 12A", NAS_EM_VOICE, NULL},
        {"QB /r 12A", NAS_EM_VOICE, NULL},
        {"QB /t 12A", NAS_EM_VOICE, NULL},
        {"QB /X 12A", NAS_EM_BAD, "FORMAT"},
        {"QB 4681 12A", NAS_EM_BAD, "BCN CODE FORMAT"},
        /* QU */
        {"QU", NAS_EM_ROUTE_CLEAR, NULL},
        {"QU 12A", NAS_EM_ROUTE_CLEAR, NULL},
        {"QU 12A/34B", NAS_EM_ROUTE_CLEAR, NULL},
        {"QU 20 12A", NAS_EM_ROUTE_SHOW, NULL},
        {"QU /M 12A", NAS_EM_ROUTE_SHOW, NULL},
        {"QU 20 12A/34B/EIN123", NAS_EM_ROUTE_SHOW, NULL},
        {"QU /OK 20 12A", NAS_EM_ROUTE_SHOW, NULL},
        {"QU 0 12A", NAS_EM_BAD, "FORMAT"},
        {"QU SUROX 12A", NAS_EM_DIRECT, NULL},
        {"QU DUBTS SUROX 12A", NAS_EM_DIRECT, NULL},
        {"QU @53.4,-6.2 SUROX 12A", NAS_EM_DIRECT, NULL},
        {"QU /OK SUROX ^EIN123", NAS_EM_DIRECT, NULL},
        {"QU SUROX 12A/34B", NAS_EM_BAD, "FORMAT"},
        {"QU ^RYR1 12A", NAS_EM_BAD, "FORMAT"},
        {"QU /OK", NAS_EM_BAD, "NOT ENOUGH PARAMETERS"},
        /* QL */
        {"QL", NAS_EM_QUICKLOOK, NULL},
        {"QL 02", NAS_EM_QUICKLOOK, NULL},
        {"QL 02 37 Z12", NAS_EM_QUICKLOOK, NULL},
        {"QL ^EIN123", NAS_EM_BAD, "FORMAT"},
        /* LF */
        {"LF @53.4,-6.2", NAS_EM_CRR, NULL},
        {"LF //SUROX", NAS_EM_CRR, NULL},
        {"LF @53.4,-6.2 WX1", NAS_EM_CRR, NULL},
        {"LF @53.4,-6.2 WX1 ^EIN123 ^RYR1", NAS_EM_CRR, NULL},
        {"LF //SUROX EIN123/RYR1/12A/4601", NAS_EM_CRR, NULL},
        {"LF //SUROX A/B/C/D/E", NAS_EM_BAD, "FORMAT"},
        {"LF WX1 ^EIN123", NAS_EM_CRR_TOGGLE, NULL},
        {"LF WX1 EIN123/RYR1", NAS_EM_CRR_TOGGLE, NULL},
        {"LF WX1", NAS_EM_BAD, "NOT ENOUGH PARAMETERS"},
        {"LF TOOLONG ^EIN123", NAS_EM_BAD, "FORMAT"},
        {"LF", NAS_EM_BAD, "NOT ENOUGH PARAMETERS"},
        /* LA, LB, LC */
        {"LA @53.4,-6.2 @53.5,-6.0", NAS_EM_RANGE, NULL},
        {"LA ^EIN123 //SUROX", NAS_EM_RANGE, NULL},
        {"LA ^EIN123 //SUROX /450", NAS_EM_RANGE, NULL},
        {"LA ^EIN123 //SUROX T/450", NAS_EM_RANGE, NULL},
        {"LA //DUB //SUROX T", NAS_EM_RANGE, NULL},
        {"LA //DUB //SUROX X", NAS_EM_BAD, "FORMAT"},
        {"LA //DUB", NAS_EM_BAD, "NOT ENOUGH PARAMETERS"},
        {"LA DUB SUROX", NAS_EM_BAD, "FORMAT"},
        {"LB SUROX @53.4,-6.2", NAS_EM_RANGE_FIX, NULL},
        {"LB SUROX ^EIN123", NAS_EM_RANGE_FIX, NULL},
        {"LB SUROX/450 ^EIN123", NAS_EM_RANGE_FIX, NULL},
        {"LB //SUROX ^EIN123", NAS_EM_BAD, "FORMAT"},
        {"LB SUROX/0 ^EIN123", NAS_EM_BAD, "FORMAT"},
        {"LC SUROX/1230 ^EIN123", NAS_EM_SPEED_ADJ, NULL},
        {"LC SUROX ^EIN123", NAS_EM_BAD, "NOT ENOUGH PARAMETERS"},
        {"LC SUROX/2460 ^EIN123", NAS_EM_BAD, "FORMAT"},
        {"LC SUROX/1230 @53.4,-6.2", NAS_EM_BAD, "FORMAT"},
        /* AM, VP, RF */
        {"AM EIN123", NAS_EM_READOUT, NULL},
        {"AM EIN123 TYP B737/L", NAS_EM_AMEND, NULL},
        {"AM EIN123 3 B737/L", NAS_EM_AMEND, NULL},
        {"AM EIN123 BCN 1301", NAS_EM_AMEND, NULL},
        {"AM EIN123 BCN 1381", NAS_EM_BAD, "BCN CODE FORMAT"},
        {"AM EIN123 SPD 450", NAS_EM_AMEND, NULL},
        {"AM EIN123 SPD FAST", NAS_EM_BAD, "FORMAT"},
        {"AM EIN123 ALT 300", NAS_EM_AMEND, NULL},
        {"AM EIN123 8 VFR/055", NAS_EM_AMEND, NULL},
        {"AM EIN123 ALT HIGH", NAS_EM_BAD, "FORMAT"},
        {"AM EIN123 RTE LOGAN4.SSOXS", NAS_EM_AMEND, NULL},
        {"AM EIN123 RMK ++NEW PILOT++", NAS_EM_AMEND, NULL},
        {"AM EIN123 RMK ++NEW PILOT", NAS_EM_BAD, "FORMAT"},
        {"AM EIN123 RMK", NAS_EM_AMEND, NULL},
        {"AM EIN123 ALT 300 SPD 450 RMK", NAS_EM_AMEND, NULL},
        {"AM EIN123 ALT", NAS_EM_BAD, "NOT ENOUGH PARAMETERS"},
        {"AM EIN123 EQP L", NAS_EM_BAD, "FORMAT"},
        {"AM", NAS_EM_BAD, "NOT ENOUGH PARAMETERS"},
        {"VP C172 EIDW.EIWT N123AB", NAS_EM_VFR_PLAN, NULL},
        {"VP C172/G EIDW DCT EIWT N123AB", NAS_EM_VFR_PLAN, NULL},
        {"VP C172 N123AB", NAS_EM_BAD, "NOT ENOUGH PARAMETERS"},
        {"RF EIN123 EGPX", NAS_EM_TRANSFER, NULL},
        {"RF ^EIN123 EGPX", NAS_EM_TRANSFER, NULL},
        {"RF EIN123", NAS_EM_BAD, "NOT ENOUGH PARAMETERS"},
        /* messages the client keeps, and those the engine does not take */
        {"FP EIN123", NAS_EM_BAD, "FORMAT"},
        {"UM EIN123", NAS_EM_BAD, "FORMAT"},
        {"SR EIN123", NAS_EM_BAD, "FORMAT"},
        {"QM EIN123", NAS_EM_BAD, "FORMAT"},
    };
    nas_eram_cmd c;
    size_t i;
    T_CASE("nas eram: the message grammar, form by form");
    for (i = 0; i < sizeof G / sizeof G[0]; i++) {
        int k = parse(G[i].text, &c);
        if (k != G[i].kind || (G[i].err != NULL && (c.err == NULL || strcmp(c.err, G[i].err) != 0)))
            fprintf(stderr, "grammar: \"%s\": %d (%s), want %d (%s)\n", G[i].text, k, c.err ? c.err : "-",
                    G[i].kind, G[i].err ? G[i].err : "-");
        T_EQ_INT(k, G[i].kind);
        if (G[i].err != NULL)
            T_ASSERT(c.err != NULL && strcmp(c.err, G[i].err) == 0);
    }

    T_CASE("nas eram: what each form carries");
    T_EQ_INT(parse("QN /OK ^EIN123", &c), NAS_EM_PICK);
    T_ASSERT(c.ok && c.flid_pick);
    T_EQ_STR(c.flid, "EIN123");
    T_EQ_INT(parse("//12A", &c), NAS_EM_ON_FREQ);
    T_EQ_STR(c.flid, "12A");
    T_EQ_INT(parse("QZ 200B250 12A", &c), NAS_EM_ASSIGNED);
    T_ASSERT(c.alt_kind == NAS_EA_BLOCK && c.low == 200 && c.alt == 250);
    T_EQ_INT(parse("QZ OTP 12A", &c), NAS_EM_ASSIGNED);
    T_ASSERT(c.alt_kind == NAS_EA_OTP && !c.has_alt);
    T_EQ_INT(parse("QQ R110 12A", &c), NAS_EM_INTERIM);
    T_ASSERT(c.with_cera && c.has_alt && c.alt == 110 && c.alt_kind == NAS_EA_PLAIN);
    T_EQ_INT(parse("QQ L 12A", &c), NAS_EM_INTERIM);
    T_ASSERT(c.alt_kind == NAS_EA_LOCAL && !c.has_alt);
    T_EQ_INT(parse("QQ /TT L090 12A", &c), NAS_EM_INTERIM);
    T_ASSERT(c.ok && c.alt == 90);
    T_EQ_INT(parse("QQ 110 12A/34B/EIN123", &c), NAS_EM_INTERIM);
    T_EQ_STR(c.flid, "12A/34B/EIN123");
    T_EQ_INT(parse("QP A 02 12A", &c), NAS_EM_PO_ACK);
    T_EQ_STR(c.sector, "02");
    T_EQ_INT(parse("QP T ^EIN123", &c), NAS_EM_HALO);
    T_EQ_INT(c.halo, 2);
    T_EQ_INT(parse("QT @53.4,-6.2 EIN123", &c), NAS_EM_TRACK_START);
    T_ASSERT(c.nwhere == 1 && c.where[0].kind == NAS_EW_POINT && c.where[0].lat == 53.4);
    T_EQ_INT(parse("QT //DUB EIN123", &c), NAS_EM_TRACK_START);
    T_ASSERT(c.nwhere == 1 && c.where[0].kind == NAS_EW_TOKEN);
    T_EQ_STR(c.where[0].text, "DUB");
    T_EQ_INT(parse("QX /OK 12A", &c), NAS_EM_TRACK_DROP);
    T_ASSERT(c.ok);
    T_EQ_INT(parse("QH F //SUROX 12A", &c), NAS_EM_FREEZE);
    T_EQ_STR(c.where[0].text, "SUROX");
    T_EQ_INT(parse("QB L 12A", &c), NAS_EM_EQUIP);
    T_EQ_INT(c.equip, 'L');
    T_EQ_INT(parse("QB /r 12A", &c), NAS_EM_VOICE);
    T_EQ_INT(c.voice, 'R');
    T_EQ_INT(parse("QU 20 12A/34B/EIN123", &c), NAS_EM_ROUTE_SHOW);
    T_ASSERT(c.minutes == 20);
    T_EQ_STR(c.flid, "12A/34B/EIN123");
    T_EQ_INT(parse("QU /M 12A", &c), NAS_EM_ROUTE_SHOW);
    T_EQ_INT(c.minutes, 0); /* to the destination */
    T_EQ_INT(parse("QU @53.4,-6.2 SUROX 12A", &c), NAS_EM_DIRECT);
    T_ASSERT(c.nwhere == 2 && c.where[0].kind == NAS_EW_POINT && c.where[1].kind == NAS_EW_TOKEN);
    T_EQ_INT(parse("QU /OK SUROX ^EIN123", &c), NAS_EM_DIRECT);
    T_ASSERT(c.ok && c.flid_pick);
    T_EQ_INT(parse("QL 02 37 Z12", &c), NAS_EM_QUICKLOOK);
    T_ASSERT(c.nsectors == 3);
    T_EQ_STR(c.sectors[2], "Z12");
    T_EQ_INT(parse("LF @53.4,-6.2 WX1 ^EIN123 ^RYR1", &c), NAS_EM_CRR);
    T_ASSERT(c.nacs == 2 && c.ac_pick[0] && c.ac_pick[1]);
    T_EQ_STR(c.label, "WX1");
    T_EQ_INT(parse("LF //SUROX EIN123/RYR1/12A/4601", &c), NAS_EM_CRR);
    T_ASSERT(c.nacs == 4 && !c.ac_pick[0] && c.label[0] == '\0');
    T_EQ_STR(c.acs[3], "4601");
    T_EQ_INT(parse("LA ^EIN123 //SUROX T/450", &c), NAS_EM_RANGE);
    T_ASSERT(c.bearing_true && c.has_speed && c.speed_kt == 450 && c.where[0].kind == NAS_EW_TRACK);
    T_EQ_INT(parse("LA //DUB //SUROX T", &c), NAS_EM_RANGE);
    T_ASSERT(c.bearing_true && !c.has_speed);
    T_EQ_INT(parse("LB SUROX/450 ^EIN123", &c), NAS_EM_RANGE_FIX);
    T_ASSERT(c.has_speed && c.speed_kt == 450);
    T_EQ_STR(c.fix, "SUROX");
    T_EQ_INT(parse("LC SUROX/1230 ^EIN123", &c), NAS_EM_SPEED_ADJ);
    T_EQ_INT(c.hhmm, 1230);
    T_EQ_INT(parse("AM EIN123 ALT 300 SPD 450 RMK", &c), NAS_EM_AMEND);
    T_ASSERT(c.nam == 3 && c.am[0].field == NAS_AM_ALT && c.am[1].field == NAS_AM_SPD && c.am[2].field == NAS_AM_RMK);
    T_EQ_STR(c.am[2].value, "");
    T_EQ_INT(parse("AM EIN123 RMK ++NEW PILOT++", &c), NAS_EM_AMEND);
    T_EQ_STR(c.am[0].value, "NEW PILOT");
    T_EQ_INT(parse("AM EIN123 BCN 1301", &c), NAS_EM_AMEND);
    T_ASSERT(c.has_beacon && c.beacon == 1301);
    T_EQ_INT(parse("VP C172/G EIDW.EIWT N123AB", &c), NAS_EM_VFR_PLAN);
    T_EQ_STR(c.type, "C172/G");
    T_EQ_STR(c.route, "EIDW EIWT");
    T_EQ_STR(c.flid, "N123AB");
    T_EQ_INT(parse("RF EIN123 EGPX", &c), NAS_EM_TRANSFER);
    T_EQ_STR(c.facility, "EGPX");
}

static nas_eca_ac ac(double lat, double lon, int alt, double gs, double trk, int vs, int db)
{
    nas_eca_ac a;
    a.lat = lat;
    a.lon = lon;
    a.alt_ft = alt;
    a.gs_kt = gs;
    a.trk_deg = trk;
    a.vs_fpm = vs;
    a.db_alt_ft = db;
    return a;
}

static void test_conflict_alert(void)
{
    nas_eca_ac a, b;
    T_CASE("nas eram: reaching within 200 feet persists only for that assignment");
    T_EQ_INT(nas_eram_level(0, 35000, 1, 34800), 35000);
    T_EQ_INT(nas_eram_level(0, 35000, 1, 35201), 0);
    T_EQ_INT(nas_eram_level(0, 35000, 0, 35000), 0);
    T_EQ_INT(nas_eram_level(35000, 35000, 1, 35500), 35000);
    T_EQ_INT(nas_eram_level(35000, 36000, 1, 35500), 0);
    T_EQ_INT(nas_eram_level(35000, 0, 0, 0), 0);

    T_CASE("nas eram: conflict alert looks four minutes ahead at 5 nm and 1000 ft");
    /* head on, 60 nm apart, 900 kt closing: 4 min = 60 nm */
    a = ac(53.0, -8.0, 35000, 450, 90, 0, 35000);
    b = ac(53.0, -8.0 + 59.0 / (60.0 * cos(53.0 * 3.14159265358979 / 180.0)), 35000, 450, 270, 0, 35000);
    T_ASSERT(nas_eca_conflict(&a, &b, NAS_ECA_LATERAL_NM, NAS_ECA_LOOKAHEAD_S));
    b.lon = -8.0 + 70.0 / (60.0 * cos(53.0 * 3.14159265358979 / 180.0)); /* reached in 4.4 minutes */
    T_ASSERT(!nas_eca_conflict(&a, &b, NAS_ECA_LATERAL_NM, NAS_ECA_LOOKAHEAD_S));
    /* parallel 4 nm apart: inside 5, outside the reduced 3 */
    a = ac(53.0, -8.0, 20000, 300, 90, 0, 20000);
    b = ac(53.0 + 4.0 / 60.0, -8.0, 20000, 300, 90, 0, 20000);
    T_ASSERT(nas_eca_conflict(&a, &b, NAS_ECA_LATERAL_NM, NAS_ECA_LOOKAHEAD_S));
    T_ASSERT(!nas_eca_conflict(&a, &b, NAS_ECA_REDUCED_NM, NAS_ECA_LOOKAHEAD_S));
    /* 1000 ft apart, level, data blocks at their altitudes: separated */
    a = ac(53.0, -8.0, 34000, 300, 90, 0, 34000);
    b = ac(53.0, -8.0, 35000, 300, 90, 0, 35000);
    T_ASSERT(!nas_eca_conflict(&a, &b, NAS_ECA_LATERAL_NM, NAS_ECA_LOOKAHEAD_S));
    a.alt_ft = 34100; /* 900 ft */
    a.db_alt_ft = 34100;
    T_ASSERT(nas_eca_conflict(&a, &b, NAS_ECA_LATERAL_NM, NAS_ECA_LOOKAHEAD_S));

    T_CASE("nas eram: conflict alert uses the data block altitude (the documented examples)");
    /* A FL370 descending to FL350, B level FL330: no alert */
    a = ac(53.0, -8.0, 37000, 450, 90, -3000, 35000);
    b = ac(53.0, -8.0 + 0.05, 33000, 450, 90, 0, 33000);
    T_ASSERT(!nas_eca_conflict(&a, &b, NAS_ECA_LATERAL_NM, NAS_ECA_LOOKAHEAD_S));
    a.db_alt_ft = 30000; /* cleared lower: it will pass through */
    T_ASSERT(nas_eca_conflict(&a, &b, NAS_ECA_LATERAL_NM, NAS_ECA_LOOKAHEAD_S));
    /* A level FL350 with a lower data block altitude, B level FL340: alert */
    a = ac(53.0, -8.0, 35000, 450, 90, 0, 33000);
    b = ac(53.0, -8.0 + 0.05, 34000, 450, 90, 0, 34000);
    T_ASSERT(nas_eca_conflict(&a, &b, NAS_ECA_LATERAL_NM, NAS_ECA_LOOKAHEAD_S));
    /* B level FL340 with a higher one: alert too */
    a.db_alt_ft = 35000;
    b.db_alt_ft = 36000;
    T_ASSERT(nas_eca_conflict(&a, &b, NAS_ECA_LATERAL_NM, NAS_ECA_LOOKAHEAD_S));
    /* both holding their altitudes: none */
    b.db_alt_ft = 34000;
    T_ASSERT(!nas_eca_conflict(&a, &b, NAS_ECA_LATERAL_NM, NAS_ECA_LOOKAHEAD_S));

    T_CASE("nas eram: reduced separation at or below FL230, inside ASR coverage");
    {
        nas_asr s;
        memset(&s, 0, sizeof s);
        s.loc.lat = 53.42;
        s.loc.lon = -6.27;
        s.range_nm = 60;
        s.ceiling_ft = 23000;
        T_ASSERT(nas_eram_reduced(NULL, 0, 53.0, -8.0, 23000));
        T_ASSERT(!nas_eram_reduced(NULL, 0, 53.0, -8.0, 23100));
        T_ASSERT(nas_eram_reduced(&s, 1, 53.5, -6.0, 15000));
        T_ASSERT(!nas_eram_reduced(&s, 1, 51.0, -9.0, 15000)); /* outside the site's range */
    }

    T_CASE("nas eram: target symbols");
    T_EQ_INT(nas_eram_symbol(0, 0, 0, 0, 0, 3000, 0), NAS_ESYM_PRIMARY);
    T_EQ_INT(nas_eram_symbol(0, 0, 1, 0, 0, 3000, 0), NAS_ESYM_CORR_PRIMARY);
    T_EQ_INT(nas_eram_symbol(1, 0, 0, 1200, 2500, 3000, 0), NAS_ESYM_VFR);
    T_EQ_INT(nas_eram_symbol(1, 1, 0, 1200, 2500, 3000, 0), NAS_ESYM_IDENT);
    T_EQ_INT(nas_eram_symbol(1, 0, 0, 4601, 2500, 3000, 0), NAS_ESYM_BEACON);
    T_EQ_INT(nas_eram_symbol(1, 0, 0, 4601, 3500, 3000, 0), NAS_ESYM_MCI);
    T_EQ_INT(nas_eram_symbol(1, 0, 0, 1200, 3500, 3000, 0), NAS_ESYM_MCI);
    T_EQ_INT(nas_eram_symbol(1, 0, 1, 4601, 35000, 3000, 0), NAS_ESYM_CORR_BEACON);
    T_EQ_INT(nas_eram_symbol(1, 0, 1, 4601, 15000, 3000, 1), NAS_ESYM_REDUCED);

    T_CASE("nas eram: range readouts");
    {
        char s[64];
        nas_eram_range_text(274.4, 0, 12.36, 0, s, sizeof s);
        T_EQ_STR(s, "BRG 274 RNG 12.4");
        nas_eram_range_text(0.2, 1, 30.0, 450, s, sizeof s);
        T_EQ_STR(s, "BRG 360T RNG 30.0 GS 450 TIME 4.0");
        nas_eram_speed_text(80.0, 600.0, 450, s, sizeof s); /* 80 nm in 10 min: 480 kt */
        T_EQ_STR(s, "SPD 480 +30");
    }
}

static void test_eram_recs(void)
{
    buf b;
    T_CASE("nas eram: a track record says when its fourth line changed; an older writer's copy: when written");
    buf_init(&b, 8192);
    {
        nas_trackrec r, k;
        mp_reader m;
        uint32_t n, i;
        buf c;
        nas_trackrec_init(&r);
        r.at_ms = 9000;
        r.hsf_ms = 7000;
        r.ho_forced = 1;
        memcpy(r.heading, "H270", 5);
        nas_put_trackrec(&b, &r);
        T_EQ_INT(nas_read_trackrec(slice_make(b.p, b.len), &k), 0);
        T_EQ_INT(k.hsf_ms, 7000);
        T_EQ_INT(k.ho_forced, 1);
        T_EQ_STR(k.heading, "H270");
        mp_reader_init(&m, b.p, b.len);
        T_EQ_INT(mp_read_array(&m, &n), 0);
        buf_init(&c, 1024);
        mp_array(&c, n - 2u); /* before 6f */
        for (i = 0; i + 2u < n; i++) {
            size_t at = m.off;
            T_EQ_INT(mp_skip(&m), 0);
            buf_put(&c, b.p + at, m.off - at);
        }
        T_EQ_INT(nas_read_trackrec(slice_make(c.p, c.len), &k), 0);
        T_EQ_INT(k.hsf_ms, 9000);
        T_EQ_INT(k.ho_forced, 0);
        buf_free(&c);
        buf_reset(&b);
    }
    T_CASE("nas eram: route line, quick look, CRR and record track records round trip");
    {
        nas_erouterec r, k;
        memset(&r, 0, sizeof r);
        snprintf(r.aid, sizeof r.aid, "EIN123");
        r.added_ms = 123456;
        r.to_term = 1;
        r.n = 2;
        r.pt[0][0] = 53.4;
        r.pt[0][1] = -6.2;
        r.pt[1][0] = 52.95;
        r.pt[1][1] = -5.0;
        nas_put_erouterec(&b, &r);
        T_EQ_INT(nas_read_erouterec(slice_make(b.p, b.len), &k), 0);
        T_EQ_STR(k.aid, "EIN123");
        T_ASSERT(k.added_ms == 123456 && k.to_term == 1 && k.n == 2 && k.pt[1][1] == -5.0);
    }
    {
        nas_eqlrec r, k;
        memset(&r, 0, sizeof r);
        r.n = 2;
        snprintf(r.sector[0], sizeof r.sector[0], "37");
        snprintf(r.sector[1], sizeof r.sector[1], "Z12");
        buf_reset(&b);
        nas_put_eqlrec(&b, &r);
        T_EQ_INT(nas_read_eqlrec(slice_make(b.p, b.len), &k), 0);
        T_ASSERT(k.n == 2);
        T_EQ_STR(k.sector[1], "Z12");
    }
    {
        nas_ecrrrec r, k;
        memset(&r, 0, sizeof r);
        r.color = NAS_CRR_CORAL;
        r.lat = 53.2667;
        r.lon = -5.5333;
        r.n = 1;
        snprintf(r.member[0], sizeof r.member[0], "EIN123");
        buf_reset(&b);
        nas_put_ecrrrec(&b, &r);
        T_EQ_INT(nas_read_ecrrrec(slice_make(b.p, b.len), &k), 0);
        T_ASSERT(k.color == NAS_CRR_CORAL && k.n == 1);
        T_EQ_STR(k.member[0], "EIN123");
    }
    {
        nas_etrkrec r, k;
        memset(&r, 0, sizeof r);
        r.mode = NAS_ETRK_FROZEN;
        snprintf(r.aid, sizeof r.aid, "EIN123");
        r.lat = 53.0;
        r.lon = -6.0;
        r.has_alt = 1;
        r.alt_ft = 35000;
        r.gs_kt = 450;
        r.trk_deg = 90.0;
        r.owner = 0x1234;
        snprintf(r.owner_label, sizeof r.owner_label, "EISN_CTR");
        r.code = 04601;
        r.temp_alt = 240;
        snprintf(r.voice, sizeof r.voice, "v");
        buf_reset(&b);
        nas_put_etrkrec(&b, &r);
        T_EQ_INT(nas_read_etrkrec(slice_make(b.p, b.len), &k), 0);
        T_ASSERT(k.mode == NAS_ETRK_FROZEN && k.alt_ft == 35000 && k.owner == 0x1234 && k.code == 04601 &&
                 k.temp_alt == 240);
        T_EQ_STR(k.owner_label, "EISN_CTR");
        b.p[b.len - 1u] = 'x'; /* the voice: still a string */
        T_EQ_INT(nas_read_etrkrec(slice_make(b.p, b.len), &k), 0);
        buf_reset(&b);
        r.mode = 9; /* not a mode */
        nas_put_etrkrec(&b, &r);
        T_EQ_INT(nas_read_etrkrec(slice_make(b.p, b.len), &k), -1);
    }
    T_CASE("nas eram: a block record carries the halo and point-out hold; an older one reads without them");
    {
        nas_blockrec r, k;
        mp_reader m;
        uint32_t n, i;
        buf c;
        nas_blockrec_init(&r);
        r.halo = NAS_HALO_REDUCED;
        r.po_held = 1;
        buf_reset(&b);
        nas_put_blockrec(&b, &r);
        T_EQ_INT(nas_read_blockrec(slice_make(b.p, b.len), &k), 0);
        T_ASSERT(k.halo == NAS_HALO_REDUCED && k.po_held == 1);
        mp_reader_init(&m, b.p, b.len);
        T_EQ_INT(mp_read_array(&m, &n), 0);
        buf_init(&c, 1024);
        mp_array(&c, n - 2u);
        for (i = 0; i + 2u < n; i++) {
            size_t at = m.off;
            T_EQ_INT(mp_skip(&m), 0);
            buf_put(&c, b.p + at, m.off - at);
        }
        T_EQ_INT(nas_read_blockrec(slice_make(c.p, c.len), &k), 0);
        T_ASSERT(k.halo == 0 && k.po_held == 0);
        buf_free(&c);
    }
    T_CASE("nas eram: a NEXRAD chunk ties to its head by checksum");
    {
        static const uint8_t png[] = {0x89, 'P', 'N', 'G'};
        nas_nexrad_head h;
        uint32_t sig;
        slice d;
        buf_reset(&b);
        mp_array(&b, 8);
        mp_uint(&b, 1);
        mp_f64(&b, 54.0);
        mp_f64(&b, -7.0);
        mp_uint(&b, 300);
        mp_uint(&b, 200);
        mp_uint(&b, 4);
        mp_uint(&b, nas_nexrad_sig(png, 4));
        mp_uint(&b, 1);
        T_EQ_INT(nas_read_nexrad_head(slice_make(b.p, b.len), &h), 0);
        T_ASSERT(h.width == 300 && h.height == 200 && h.len == 4 && h.nchunks == 1 && h.top == 54.0);
        buf_reset(&b);
        mp_array(&b, 3);
        mp_uint(&b, 1);
        mp_uint(&b, nas_nexrad_sig(png, 4));
        mp_bin(&b, png, 4);
        T_EQ_INT(nas_read_nexrad_chunk(slice_make(b.p, b.len), &sig, &d), 0);
        T_ASSERT(sig == h.sig && d.n == 4 && memcmp(d.p, png, 4) == 0);
        T_EQ_INT((long)nas_nexrad_sig((const uint8_t *)"", 0), (long)2166136261u);
    }
    buf_free(&b);
}

static void test_banks(void)
{
    v2_code_request q;
    T_CASE("nas eram: code banks as request ranges; terminal banks are discrete only");
    memset(&q, 0, sizeof q);
    nas_bank_ranges(&q, 04600, 04777, 1);
    T_EQ_INT(q.nranges, 2);
    T_ASSERT(q.r[0].first == 04601 && q.r[0].last == 04677 && q.r[1].first == 04701 && q.r[1].last == 04777);
    memset(&q, 0, sizeof q);
    nas_bank_ranges(&q, 02201, 02277, 1);
    T_ASSERT(q.nranges == 1 && q.r[0].first == 02201 && q.r[0].last == 02277);
    memset(&q, 0, sizeof q);
    nas_bank_ranges(&q, 02100, 02377, 0);
    T_ASSERT(q.nranges == 1 && q.r[0].first == 02100 && q.r[0].last == 02377);
    memset(&q, 0, sizeof q);
    nas_bank_ranges(&q, 00000, 07777, 1); /* 64 blocks: as many as a request takes */
    T_EQ_INT(q.nranges, V2_MAX_CODE_RANGES);
    T_ASSERT(q.r[7].first == 00701 && q.r[7].last == 00777);
}

void suite_nas_eram(void)
{
    test_magvar();
    test_routes();
    test_grammar();
    test_conflict_alert();
    test_eram_recs();
    test_banks();
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* ASDE-X safety logic (src/nas/surface.c) as tables: the geometry from
 * NavData runways and from a safety logic GeoJSON file, what targets are
 * doing, every alert type with MIL, inhibits and their 3 minute expiry,
 * runway configurations and LAHSO, hold bars, the shared records, coast and
 * suspend ids; the surface data block rules (towerrec.c); tower cab image
 * corners and the dates that make clients download new data (files.c). The
 * engines that run them are in test_nas_engine.c (test_tower6g). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "core/buf.h"
#include "core/json.h"
#include "core/msgpack.h"
#include "core/slice.h"
#include "atc/acdata.h"
#include "atc/demo.h"
#include "atc/facility.h"
#include "nas/files.h"
#include "atc/nasrec.h"
#include "atc/navdata.h"
#include "atc/strips.h"
#include "atc/surface.h"
#include "nas/tower.h"

#define ELEV 242.0
#define NM 1852.0
#define INHIBIT 180000u

/* A point along a surface's end e: along metres past its threshold
 * (negative: short of it), off metres right of its course. */
static void at(const nas_sl_airport *ap, const nas_sl_surface *s, int e, double along, double off, double *lat,
               double *lon)
{
    nas_sl_xy p;
    nas_point g;
    p.x = s->thr[e].x + s->ux[e] * along + s->uy[e] * off;
    p.y = s->thr[e].y + s->uy[e] * along - s->ux[e] * off;
    g = nas_sl_point_of(ap, p);
    *lat = g.lat;
    *lon = g.lon;
}

/* An aircraft on final to end e of runway r, nm out. */
static void arrival(nas_sl_target *t, const nas_sl_airport *ap, int r, int e, double nm, const char *aid)
{
    memset(t, 0, sizeof *t);
    t->aid = aid;
    t->label = aid;
    at(ap, &ap->rwy[r], e, -nm * NM, 0.0, &t->lat, &t->lon);
    t->alt_ft = ap->elev_ft + 300.0 * nm;
    t->gs_kt = 140.0;
    t->trk_deg = ap->rwy[r].dir[e];
    t->vs_fpm = -700.0;
}

/* An aircraft on the ground on runway r, along metres from end e, moving
 * gs knots on course crs. */
static void ground(nas_sl_target *t, const nas_sl_airport *ap, int r, int e, double along, double gs, double crs,
                   const char *aid)
{
    memset(t, 0, sizeof *t);
    t->aid = aid;
    t->label = aid;
    at(ap, &ap->rwy[r], e, along, 0.0, &t->lat, &t->lon);
    t->alt_ft = ap->elev_ft;
    t->on_ground = 1;
    t->gs_kt = gs;
    t->trk_deg = crs;
}

static size_t run(const nas_sl_airport *ap, const nas_sl_rules *ru, const nas_sl_state *st, uint32_t now,
                  nas_sl_target *t, size_t n, nas_sl_alert *out)
{
    nas_sl_class cls[8];
    size_t i;
    for (i = 0; i < n; i++)
        nas_sl_classify(ap, &t[i], &cls[i]);
    return nas_sl_alerts(ap, ru, st, now, INHIBIT, t, cls, n, out, 16);
}

static const nas_sl_alert *find(const nas_sl_alert *a, size_t n, int type)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (a[i].type == type)
            return &a[i];
    return NULL;
}

static int has_rwy(const nas_sl_alert *a, const char *id)
{
    size_t i;
    for (i = 0; a != NULL && i < a->nrwys; i++)
        if (strcmp(a->rwys[i], id) == 0)
            return 1;
    return 0;
}

static nas_artcc *demo(void)
{
    static nas_artcc a;
    static int done;
    buf d;
    char err[200];
    if (done)
        return &a;
    buf_init(&d, 1u << 16);
    nas_demo_artcc(&d);
    memset(&a, 0, sizeof a);
    T_EQ_INT(nas_artcc_parse(&a, d.p, d.len, err, sizeof err), 0);
    buf_free(&d);
    done = 1;
    return &a;
}

/* ---- geometry ------------------------------------------------------------------------------- */

static void navdata_eidw(nas_navdata *nav, nas_sl_airport *ap)
{
    buf b;
    char err[128];
    const nas_airport *apt;
    buf_init(&b, 4096);
    nas_demo_navdata(&b);
    T_EQ_INT(nas_navdata_parse(nav, (const uint8_t *)b.p, b.len, err, sizeof err), 0);
    buf_free(&b);
    apt = nas_navdata_airport(nav, "EIDW");
    T_ASSERT(apt != NULL);
    T_EQ_INT(nas_sl_from_navdata(ap, nav, apt), 0);
}

static void test_navdata_geometry(void)
{
    nas_navdata nav;
    static nas_sl_airport ap;
    int end;
    T_CASE("nas surface: EIDW runways from NavData: ids, corners in the documented order, elevation");
    navdata_eidw(&nav, &ap);
    T_EQ_INT(ap.nrwy, 2);
    T_EQ_STR(ap.rwy[0].id, "10R - 28L");
    T_EQ_STR(ap.rwy[0].key, "10R-28L");
    T_EQ_STR(ap.rwy[0].end[0], "10R");
    T_EQ_STR(ap.rwy[0].end[1], "28L");
    T_EQ_STR(ap.rwy[1].id, "16 - 34");
    T_ASSERT(fabs(ap.elev_ft - 242.0) < 1e-9);
    /* landing on 10R (east): its left corner is north, then across the threshold */
    T_ASSERT(ap.rwy[0].c[0].lat > ap.rwy[0].c[1].lat);
    T_ASSERT(ap.rwy[0].c[2].lon > ap.rwy[0].c[0].lon && ap.rwy[0].c[2].lat < ap.rwy[0].c[3].lat);
    /* courses from the thresholds' positions (the demo's are 89.4 true) */
    T_ASSERT(fabs(ap.rwy[0].dir[0] - 89.4) < 0.5 && fabs(ap.rwy[0].dir[1] - ap.rwy[0].dir[0] - 180.0) < 1e-9);
    T_ASSERT(fabs(ap.rwy[0].width_m - 148.0 * 0.3048) < 0.5);
    T_EQ_INT(nas_sl_runway(&ap, "28L", &end), 0);
    T_EQ_INT(end, 1);
    T_EQ_INT(nas_sl_runway(&ap, "16 - 34", &end), 1);
    T_EQ_INT(end, -1);
    T_EQ_INT(nas_sl_runway(&ap, "16-34", NULL), 1);
    T_EQ_INT(nas_sl_runway(&ap, "09", NULL), -1);
    /* 16/34 ends short of 10R/28L: no crossing, no hold bars */
    T_ASSERT(!ap.cross[0][1]);
    T_EQ_INT(ap.nbar, 0);
    nas_sl_free(&ap);
    nas_navdata_free(&nav);

    T_CASE("nas surface: crossing NavData runways get runway/runway hold bars 250 ft from the centreline");
    {
        nas_navdata n;
        nas_airport apt;
        nas_runway rw[4];
        size_t i;
        memset(&n, 0, sizeof n);
        memset(&apt, 0, sizeof apt);
        memset(rw, 0, sizeof rw);
        memcpy(apt.icao, "EIDW", 5);
        apt.elevation_ft = ELEV;
        apt.has_loc = 1;
        apt.loc.lat = 53.4210;
        apt.loc.lon = -6.2700;
        apt.nrw = 4;
        /* 10/28 east-west, 16/34 north-south, crossing at the reference */
        memcpy(rw[0].id, "10", 3);
        rw[0].width_ft = 150;
        rw[0].has_start = rw[0].has_end = 1;
        rw[0].start.lat = 53.4210, rw[0].start.lon = -6.2900, rw[0].end.lat = 53.4210, rw[0].end.lon = -6.2500;
        memcpy(rw[1].id, "28", 3);
        rw[1].width_ft = 150;
        rw[1].has_start = rw[1].has_end = 1;
        rw[1].start = rw[0].end, rw[1].end = rw[0].start;
        memcpy(rw[2].id, "16", 3);
        rw[2].width_ft = 150;
        rw[2].has_start = rw[2].has_end = 1;
        rw[2].start.lat = 53.4300, rw[2].start.lon = -6.2700, rw[2].end.lat = 53.4120, rw[2].end.lon = -6.2700;
        memcpy(rw[3].id, "34", 3);
        rw[3].width_ft = 150;
        rw[3].has_start = rw[3].has_end = 1;
        rw[3].start = rw[2].end, rw[3].end = rw[2].start;
        n.rw = rw;
        n.nrw = 4;
        T_EQ_INT(nas_sl_from_navdata(&ap, &n, &apt), 0);
        T_EQ_INT(ap.nrwy, 2);
        T_ASSERT(ap.cross[0][1] && ap.cross[1][0]);
        T_EQ_INT(ap.nbar, 4); /* two on each runway, either side of the other */
        for (i = 0; i < ap.nbar; i++) {
            const nas_sl_bar *b = &ap.bar[i];
            const nas_sl_surface *r = &ap.rwy[b->rwy];
            nas_sl_xy m = nas_sl_xy_of(&ap, (b->pts[0].lat + b->pts[1].lat) / 2, (b->pts[0].lon + b->pts[1].lon) / 2);
            double d = fabs((m.x - r->thr[0].x) * r->uy[0] - (m.y - r->thr[0].y) * r->ux[0]);
            T_EQ_INT(b->kind, NAS_HB_RUNWAY);
            T_ASSERT(b->cross == 1 - b->rwy);
            T_ASSERT(fabs(d - 250.0 * 0.3048) < 0.5);
        }
        T_EQ_STR(ap.bar[0].id, "16-34@10-28/1");
        nas_sl_free(&ap);
    }
}

/* Crossing runways, an alert taxiway and the three kinds of hold bars. */
static const char GEOJSON[] =
    "{\"type\":\"FeatureCollection\",\"features\":["
    "{\"type\":\"Feature\",\"properties\":{\"id\":\"10 - 28\"},\"geometry\":{\"type\":\"Polygon\",\"coordinates\":[["
    "[-6.29,53.4212025],[-6.29,53.4207975],[-6.25,53.4207975],[-6.25,53.4212025],[-6.29,53.4212025]]]}},"
    "{\"type\":\"Feature\",\"properties\":{\"id\":\"16 - 34\"},\"geometry\":{\"type\":\"Polygon\",\"coordinates\":[["
    "[-6.2696603,53.43],[-6.2703397,53.43],[-6.2703397,53.412],[-6.2696603,53.412],[-6.2696603,53.43]]]}},"
    "{\"type\":\"Feature\",\"properties\":{\"id\":\"M\"},\"geometry\":{\"type\":\"Polygon\",\"coordinates\":[["
    "[-6.29,53.4193035],[-6.29,53.4190965],[-6.275,53.4190965],[-6.275,53.4193035],[-6.29,53.4193035]]]}},"
    "{\"type\":\"Feature\",\"properties\":{\"runwayId\":\"10 - 28\"},\"geometry\":{\"type\":\"LineString\","
    "\"coordinates\":[[-6.2802,53.4214],[-6.2798,53.4214]]}},"
    "{\"type\":\"Feature\",\"properties\":{\"runwayId\":\"10 - 28\",\"crossRunwayId\":\"16 - 34\"},"
    "\"geometry\":{\"type\":\"LineString\",\"coordinates\":[[-6.2703397,53.4217],[-6.2696603,53.4217]]}},"
    "{\"type\":\"Feature\",\"properties\":{\"taxiwayId\":\"M\",\"crossRunwayId\":\"16 - 34\"},"
    "\"geometry\":{\"type\":\"LineString\",\"coordinates\":[[-6.2703397,53.4195],[-6.2696603,53.4195]]}},"
    "{\"type\":\"Feature\",\"properties\":{\"runwayId\":\"16 - 34\",\"crossRunwayId\":\"10 - 28\"},"
    "\"geometry\":{\"type\":\"LineString\",\"coordinates\":[[-6.2711,53.4212025],[-6.2711,53.4207975]]}},"
    "{\"type\":\"Feature\",\"properties\":{\"runwayId\":\"99 - 27\"},\"geometry\":{\"type\":\"LineString\","
    "\"coordinates\":[[-6.28,53.42],[-6.27,53.42]]}}"
    "]}";

static void geojson(nas_sl_airport *ap)
{
    char err[128];
    T_EQ_INT(nas_sl_from_geojson(ap, GEOJSON, sizeof GEOJSON - 1u, ELEV, err, sizeof err), 0);
}

static void test_geojson_geometry(void)
{
    static nas_sl_airport ap;
    char err[128];
    T_CASE("nas surface: a safety logic GeoJSON file: runways, an alert taxiway, hold bars by kind");
    geojson(&ap);
    T_EQ_INT(ap.nrwy, 2);
    T_EQ_INT(ap.ntwy, 1);
    T_EQ_STR(ap.twy[0].id, "M");
    T_ASSERT(ap.cross[0][1]);
    T_EQ_INT(ap.nbar, 4); /* the bar naming a runway the file lacks is dropped */
    T_EQ_STR(ap.bar[0].id, "hb1");
    T_EQ_INT(ap.bar[0].kind, NAS_HB_STANDARD);
    T_EQ_INT(ap.bar[1].kind, NAS_HB_RUNWAY);
    T_EQ_INT(ap.bar[1].rwy, 0);
    T_EQ_INT(ap.bar[1].cross, 1);
    T_EQ_INT(ap.bar[2].kind, NAS_HB_TAXIWAY_LAHSO);
    T_EQ_STR(ap.bar[2].taxiway, "M");
    T_EQ_STR(ap.bar[3].id, "hb4");
    T_ASSERT(fabs(ap.rwy[0].dir[0] - 90.0) < 0.1 && fabs(ap.rwy[1].dir[0] - 180.0) < 0.1);
    nas_sl_free(&ap);
    T_ASSERT(nas_sl_from_geojson(&ap, "[1,2]", 5, ELEV, err, sizeof err) != 0);
    T_ASSERT(nas_sl_from_geojson(&ap, "{\"type\":\"FeatureCollection\",\"features\":[]}", 43, ELEV, err, sizeof err) !=
             0);
    nas_sl_free(&ap);
}

/* ---- what targets are doing ----------------------------------------------------------------- */

static void test_classify(void)
{
    nas_navdata nav;
    static nas_sl_airport ap;
    nas_sl_target t;
    nas_sl_class c;
    T_CASE("nas surface: arrivals: lined up within 2 NM, 1,000 ft and 0.3 NM of the centreline");
    navdata_eidw(&nav, &ap);
    arrival(&t, &ap, 0, 1, 1.5, "EIN1");
    nas_sl_classify(&ap, &t, &c);
    T_EQ_INT(c.phase, NAS_SL_ARRIVAL);
    T_EQ_INT(c.rwy, 0);
    T_EQ_INT(c.end, 1);
    T_ASSERT(fabs(c.to_thr_s - 1.5 * NM / (140.0 * 0.514444)) < 0.5);
    arrival(&t, &ap, 0, 1, 2.5, "EIN1");
    nas_sl_classify(&ap, &t, &c);
    T_EQ_INT(c.phase, NAS_SL_NONE);
    arrival(&t, &ap, 0, 1, 1.0, "EIN1");
    t.alt_ft = ELEV + 1100.0;
    nas_sl_classify(&ap, &t, &c);
    T_EQ_INT(c.phase, NAS_SL_NONE);
    arrival(&t, &ap, 0, 1, 1.0, "EIN1");
    t.trk_deg += 25.0;
    nas_sl_classify(&ap, &t, &c);
    T_EQ_INT(c.phase, NAS_SL_NONE);
    arrival(&t, &ap, 0, 1, 1.0, "EIN1");
    at(&ap, &ap.rwy[0], 1, -NM, 0.4 * NM, &t.lat, &t.lon);
    nas_sl_classify(&ap, &t, &c);
    T_EQ_INT(c.phase, NAS_SL_NONE);
    arrival(&t, &ap, 0, 1, 1.0, "EIN1");
    t.vs_fpm = 1500.0; /* climbing away: a go-around, not an arrival */
    nas_sl_classify(&ap, &t, &c);
    T_EQ_INT(c.phase, NAS_SL_NONE);

    T_CASE("nas surface: departures roll aligned at 30 kt; a landing rolls out; crossing is unaligned");
    ground(&t, &ap, 0, 1, 200.0, 45.0, ap.rwy[0].dir[1], "RYR2");
    nas_sl_classify(&ap, &t, &c);
    T_EQ_INT(c.phase, NAS_SL_DEPARTURE);
    T_EQ_INT(c.end, 1);
    T_ASSERT(c.rolling && c.on_rwy[0] && !c.on_rwy[1]);
    t.landed = 1;
    nas_sl_classify(&ap, &t, &c);
    T_EQ_INT(c.phase, NAS_SL_NONE);
    T_ASSERT(c.rolling && c.rwy == 0);
    ground(&t, &ap, 0, 1, 200.0, 20.0, ap.rwy[0].dir[1], "RYR2");
    nas_sl_classify(&ap, &t, &c);
    T_EQ_INT(c.phase, NAS_SL_NONE);
    T_ASSERT(!c.rolling && !c.crossing && c.on_rwy[0]);
    ground(&t, &ap, 0, 1, 900.0, 12.0, 10.0, "RYR2");
    nas_sl_classify(&ap, &t, &c);
    T_ASSERT(c.crossing && c.on_rwy[0]);
    ground(&t, &ap, 0, 1, 900.0, 0.0, 10.0, "RYR2");
    nas_sl_classify(&ap, &t, &c);
    T_ASSERT(!c.crossing && c.on_rwy[0]);
    nas_sl_free(&ap);
    nas_navdata_free(&nav);
}

/* ---- alerts ---------------------------------------------------------------------------------- */

/* The demo's EIDW rules: configuration "west" or LIMITED, position LC. */
static void eidw_rules(const nas_sl_state *st, nas_sl_rules *r)
{
    nas_artcc *a = demo();
    int fi = nas_artcc_facility(a, "EIDW");
    memset(r, 0, sizeof *r);
    r->a = a;
    r->cfg = strcmp(st->config, "limited") == 0 ? NULL : nas_artcc_rwy_cfg(a, fi, st->config);
    r->pos = &a->slpos[a->fac[fi].slpos0];
    r->npos = a->fac[fi].nslpos;
}

static void test_alerts_eidw(void)
{
    nas_navdata nav;
    static nas_sl_airport ap;
    nas_sl_state st;
    nas_sl_rules ru;
    nas_sl_target t[4];
    nas_sl_alert al[16];
    const nas_sl_alert *a;
    size_t n;
    const uint32_t now = 1000000u;
    navdata_eidw(&nav, &ap);
    nas_sl_state_init(&st);

    T_CASE("nas surface: the demo facility's safety logic adaptation");
    T_EQ_INT(demo()->fac[nas_artcc_facility(demo(), "EIDW")].nrcfg, 1);
    T_EQ_STR(demo()->fac[nas_artcc_facility(demo(), "EIDW")].asdex_default_pos, "eidw-asdex-lc");

    T_CASE("nas surface: LIMITED: only a closed runway alerts");
    eidw_rules(&st, &ru);
    arrival(&t[0], &ap, 0, 1, 1.0, "EIN1");
    ground(&t[1], &ap, 0, 1, 300.0, 0.0, ap.rwy[0].dir[1], "RYR2");
    T_EQ_INT(run(&ap, &ru, &st, now, t, 2, al), 0);
    memcpy(st.closed[0], "10R-28L", 8);
    st.nclosed = 1;
    n = run(&ap, &ru, &st, now, t, 2, al);
    T_EQ_INT(n, 1);
    a = find(al, n, NAS_SLA_ARR_CLOSED);
    T_ASSERT(a != NULL);
    if (a != NULL) {
        static const uint8_t want[] = {0, 1, 4, 10, 12, 20}; /* Warning Runway Two Eight Left Closed */
        T_EQ_STR(a->id, "AC/EIN1");
        T_EQ_STR(a->lines[0], "RWY 28L");
        T_EQ_STR(a->lines[1], "EIN1");
        T_EQ_STR(a->lines[2], "LANDING CLOSED RWY");
        T_EQ_STR(a->aid[0], "EIN1");
        T_ASSERT(has_rwy(a, "28L"));
        T_EQ_INT(a->naural, 6);
        T_ASSERT(a->naural == 6 && memcmp(a->aural, want, 6) == 0);
    }
    arrival(&t[0], &ap, 0, 1, 1.5, "EIN1"); /* 39 s out: not yet */
    T_EQ_INT(run(&ap, &ru, &st, now, t, 1, al), 0);

    T_CASE("nas surface: departing a closed runway");
    ground(&t[0], &ap, 0, 0, 100.0, 40.0, ap.rwy[0].dir[0], "RYR3");
    n = run(&ap, &ru, &st, now, t, 1, al);
    a = find(al, n, NAS_SLA_DEP_CLOSED);
    T_ASSERT(a != NULL && strcmp(a->lines[0], "RWY 10R") == 0 && strcmp(a->lines[2], "DEPARTURE CLOSED RWY") == 0);
    st.nclosed = 0;

    T_CASE("nas surface: landing on an occupied runway; what occupies it is spoken");
    memcpy(st.config, "west", 5);
    eidw_rules(&st, &ru);
    arrival(&t[0], &ap, 0, 1, 1.0, "EIN1");
    ground(&t[1], &ap, 0, 1, 300.0, 0.0, ap.rwy[0].dir[1], "RYR2");
    n = run(&ap, &ru, &st, now, t, 2, al);
    T_EQ_INT(n, 1);
    a = find(al, n, NAS_SLA_ARR_OCCUPIED);
    T_ASSERT(a != NULL && strcmp(a->id, "AO/EIN1/RYR2") == 0 && strcmp(a->lines[1], "EIN1 RYR2") == 0);
    T_ASSERT(a != NULL && a->naural == 6 && a->aural[5] == 16); /* Occupied */
    ground(&t[1], &ap, 0, 0, 2000.0, 50.0, ap.rwy[0].dir[0], "RYR2"); /* departing 10R towards it */
    n = run(&ap, &ru, &st, now, t, 2, al);
    a = find(al, n, NAS_SLA_ARR_OCCUPIED);
    T_ASSERT(a != NULL && a->aural[a->naural - 1u] == 18); /* OppDirDeparture */
    ground(&t[1], &ap, 0, 1, 1500.0, 70.0, ap.rwy[0].dir[1], "RYR2"); /* rotating ahead of it */
    T_EQ_INT(run(&ap, &ru, &st, now, t, 2, al), 0);

    T_CASE("nas surface: MIL in both scratchpads, or an inhibited target, never alert");
    ground(&t[1], &ap, 0, 1, 300.0, 0.0, ap.rwy[0].dir[1], "RYR2");
    t[0].mil = t[1].mil = 1;
    T_EQ_INT(run(&ap, &ru, &st, now, t, 2, al), 0);
    t[1].mil = 0;
    T_EQ_INT(run(&ap, &ru, &st, now, t, 2, al), 1);
    t[0].mil = 0;
    t[1].inhibited = 1;
    T_EQ_INT(run(&ap, &ru, &st, now, t, 2, al), 0);
    t[1].inhibited = 0;

    T_CASE("nas surface: a position's arrival alerts inhibited for exactly 3 minutes");
    memcpy(st.inhib[0], "eidw-asdex-lc", 14);
    st.inhib_ms[0] = now;
    st.ninhib = 1;
    T_EQ_INT(run(&ap, &ru, &st, now, t, 2, al), 0);
    T_EQ_INT(run(&ap, &ru, &st, now + INHIBIT - 1u, t, 2, al), 0);
    T_EQ_INT(run(&ap, &ru, &st, now + INHIBIT, t, 2, al), 1);
    T_EQ_INT(nas_sl_expire(&st, now + INHIBIT - 1u, INHIBIT), 0);
    T_EQ_INT(nas_sl_expire(&st, now + INHIBIT, INHIBIT), 1);
    T_EQ_INT(st.ninhib, 0);

    T_CASE("nas surface: departing with a target ahead on the runway; one behind is no conflict");
    ground(&t[0], &ap, 0, 1, 100.0, 40.0, ap.rwy[0].dir[1], "RYR3");
    ground(&t[1], &ap, 0, 1, 1200.0, 0.0, ap.rwy[0].dir[1], "EIN4");
    n = run(&ap, &ru, &st, now, t, 2, al);
    a = find(al, n, NAS_SLA_DEP_OCCUPIED);
    T_ASSERT(a != NULL && strcmp(a->lines[0], "RWY 28L") == 0);
    ground(&t[1], &ap, 0, 1, 20.0, 0.0, ap.rwy[0].dir[1], "EIN4");
    T_EQ_INT(run(&ap, &ru, &st, now, t, 2, al), 0);

    T_CASE("nas surface: taxiing onto a runway with an arrival or a departure");
    arrival(&t[0], &ap, 0, 1, 1.0, "EIN1");
    ground(&t[1], &ap, 0, 1, 900.0, 12.0, 10.0, "EIN5");
    n = run(&ap, &ru, &st, now, t, 2, al);
    T_EQ_INT(n, 1);
    a = find(al, n, NAS_SLA_TAXI_ONTO);
    T_ASSERT(a != NULL && strcmp(a->id, "TO/EIN5/EIN1") == 0 && has_rwy(a, "28L"));
    ground(&t[0], &ap, 0, 1, 100.0, 40.0, ap.rwy[0].dir[1], "RYR3");
    n = run(&ap, &ru, &st, now, t, 2, al);
    T_ASSERT(find(al, n, NAS_SLA_TAXI_ONTO) != NULL && find(al, n, NAS_SLA_DEP_OCCUPIED) == NULL);
    nas_sl_free(&ap);
    nas_navdata_free(&nav);
}

/* GeoJSON rules: a configuration landing 28 and 34, perhaps with 34 land
 * and hold short of 10 - 28; a position with both runways. */
static char IDS[][NAS_ID_MAX + 1] = {"28", "34", "28", "10-28", "16-34"};
static nas_lahso LAHSO[] = {{"34", "10 - 28"}};

static void geo_rules(nas_artcc *a, nas_rwy_cfg *cfg, nas_sl_pos *pos, nas_sl_rules *r, int lahso, int both)
{
    memset(a, 0, sizeof *a);
    a->ids = IDS;
    a->nids = 5;
    a->lahso = LAHSO;
    a->nlahso = 1;
    memset(cfg, 0, sizeof *cfg);
    memcpy(cfg->id, "x", 2);
    cfg->arr0 = 0;
    cfg->narr = both ? 2u : 1u;
    cfg->dep0 = 2;
    cfg->ndep = 1;
    cfg->lahso0 = 0;
    cfg->nlahso = lahso ? 1u : 0u;
    memset(pos, 0, sizeof *pos);
    memcpy(pos->id, "lc", 3);
    pos->rw0 = 3;
    pos->nrw = 2;
    memset(r, 0, sizeof *r);
    r->a = a;
    r->cfg = cfg;
    r->pos = pos;
    r->npos = 1;
}

static void test_alerts_crossing(void)
{
    static nas_sl_airport ap;
    nas_artcc a;
    nas_rwy_cfg cfg;
    nas_sl_pos pos;
    nas_sl_rules ru;
    nas_sl_state st;
    nas_sl_target t[3];
    nas_sl_alert al[16];
    const nas_sl_alert *x;
    size_t n;
    geojson(&ap);
    nas_sl_state_init(&st);
    memcpy(st.config, "x", 2);
    geo_rules(&a, &cfg, &pos, &ru, 0, 1);

    T_CASE("nas surface: two arrivals to crossing runways, both short of the crossing");
    arrival(&t[0], &ap, 0, 1, 1.0, "EIN1");
    arrival(&t[1], &ap, 1, 1, 0.9, "EIN2");
    n = run(&ap, &ru, &st, 1000u, t, 2, al);
    x = find(al, n, NAS_SLA_CONV_ARR);
    T_ASSERT(x != NULL && strcmp(x->lines[0], "RWY 28 34") == 0 && has_rwy(x, "28") && has_rwy(x, "34"));
    T_ASSERT(x != NULL && x->aural[x->naural - 1u] == 21); /* Converging */
    T_CASE("nas surface: a land and hold short pair exempts the crossing");
    geo_rules(&a, &cfg, &pos, &ru, 1, 1);
    T_EQ_INT(run(&ap, &ru, &st, 1000u, t, 2, al), 0);
    geo_rules(&a, &cfg, &pos, &ru, 0, 1);

    T_CASE("nas surface: an arrival and a departure on crossing runways; past the crossing it is over");
    ground(&t[1], &ap, 1, 1, 300.0, 50.0, ap.rwy[1].dir[1], "RYR3");
    n = run(&ap, &ru, &st, 1000u, t, 2, al);
    x = find(al, n, NAS_SLA_ARR_DEP);
    T_ASSERT(x != NULL && strcmp(x->lines[0], "RWY 28 34") == 0);
    ground(&t[1], &ap, 1, 1, 1500.0, 50.0, ap.rwy[1].dir[1], "RYR3"); /* beyond 10 - 28 */
    T_EQ_INT(run(&ap, &ru, &st, 1000u, t, 2, al), 0);

    T_CASE("nas surface: an arrival lined up with an alert taxiway");
    arrival(&t[0], &ap, 0, 1, 1.0, "EIN1");
    {
        /* 200 m south: the taxiway's centreline */
        double lat, lon;
        at(&ap, &ap.twy[0], 1, -NM, 0.0, &lat, &lon);
        t[0].lat = lat;
        t[0].lon = lon;
    }
    n = run(&ap, &ru, &st, 1000u, t, 1, al);
    x = find(al, n, NAS_SLA_TWY_ARR);
    T_ASSERT(x != NULL && strcmp(x->lines[0], "TWY M") == 0 && x->nrwys == 0);
    T_ASSERT(x != NULL && x->naural == 3 && x->aural[1] == 23 && x->aural[2] == 24 + ('M' - 'A'));
    memcpy(st.config, "limited", 8);
    T_EQ_INT(run(&ap, NULL, &st, 1000u, t, 1, al), 0);

    T_CASE("nas surface: hold bars light at intersections of a runway in use");
    {
        nas_sl_class c[2];
        uint8_t use[NAS_SL_MAX_RWY];
        arrival(&t[0], &ap, 0, 1, 1.5, "EIN1");
        nas_sl_classify(&ap, &t[0], &c[0]);
        nas_sl_in_use(&ap, c, 1, use);
        T_ASSERT(use[0] && !use[1]);
        geo_rules(&a, &cfg, &pos, &ru, 0, 0); /* 34 not active */
        T_ASSERT(nas_sl_bar_active(&ap, &ru, use, 0));  /* taxiway bar on 10 - 28 */
        T_ASSERT(nas_sl_bar_active(&ap, &ru, use, 1));  /* on 16 - 34 holding short of 10 - 28 */
        T_ASSERT(!nas_sl_bar_active(&ap, &ru, use, 2)); /* taxiway LAHSO: never shown */
        T_ASSERT(!nas_sl_bar_active(&ap, &ru, use, 3)); /* 16 - 34 is not in use */
        geo_rules(&a, &cfg, &pos, &ru, 0, 1); /* 34 active too: none at that intersection */
        T_ASSERT(!nas_sl_bar_active(&ap, &ru, use, 1));
        geo_rules(&a, &cfg, &pos, &ru, 1, 1); /* unless 34 lands and holds short */
        T_ASSERT(nas_sl_bar_active(&ap, &ru, use, 1));
        nas_sl_in_use(&ap, c, 0, use);
        T_ASSERT(!nas_sl_bar_active(&ap, &ru, use, 0));
        /* the record of active bars */
        {
            uint8_t on[4] = {1, 0, 0, 1}, back[4];
            buf b;
            buf_init(&b, 256);
            nas_put_sl_holds_rec(&b, &ap, on);
            T_EQ_INT(nas_read_sl_holds_rec(slice_make(b.p, b.len), &ap, back), 0);
            T_ASSERT(memcmp(on, back, 4) == 0);
            buf_reset(&b);
            nas_put_sl_bar_dto(&b, &ap.bar[1], 1);
            {
                mp_reader r;
                uint32_t k;
                char s[32];
                mp_reader_init(&r, b.p, b.len);
                T_EQ_INT(mp_read_array(&r, &k), 0);
                T_EQ_INT(k, 3);
                T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
                T_EQ_STR(s, "hb2");
                T_EQ_INT(mp_skip(&r), 0);
                T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
                T_EQ_STR(s, "Active");
            }
            buf_free(&b);
        }
    }
    nas_sl_free(&ap);
}

/* ---- records ---------------------------------------------------------------------------------- */

static int known(void *ud, const char *id)
{
    (void)ud;
    return strcmp(id, "west") == 0;
}

/* The client's configuration DTO. */
static void dto(buf *b, const char *closed_id, const char *config, const char *inhib1, const char *inhib2)
{
    mp_array(b, 3);
    mp_array(b, 2);
    mp_array(b, 3);
    mp_str(b, "10R - 28L");
    mp_array(b, 1);
    mp_array(b, 0);
    mp_bool(b, closed_id != NULL && strcmp(closed_id, "10R - 28L") == 0);
    mp_array(b, 3);
    mp_str(b, "16 - 34");
    mp_array(b, 1);
    mp_array(b, 0);
    mp_bool(b, closed_id != NULL && strcmp(closed_id, "16 - 34") == 0);
    mp_str(b, config);
    mp_array(b, (uint32_t)((inhib1 != NULL) + (inhib2 != NULL)));
    if (inhib1)
        mp_str(b, inhib1);
    if (inhib2)
        mp_str(b, inhib2);
}

static void test_records(void)
{
    nas_sl_state st, back;
    buf b;
    nas_navdata nav;
    static nas_sl_airport ap;
    buf_init(&b, 4096);
    navdata_eidw(&nav, &ap);

    T_CASE("nas surface: the client's changes: close a runway, inhibit a position (it keeps its start)");
    nas_sl_state_init(&st);
    dto(&b, "16 - 34", "limited", "lc", NULL);
    T_EQ_INT(nas_sl_apply_dto(&st, slice_make(b.p, b.len), 5000u, known, NULL), 0);
    T_EQ_INT(st.nclosed, 1);
    T_EQ_STR(st.closed[0], "16-34");
    T_EQ_INT(st.ninhib, 1);
    T_EQ_INT(st.inhib_ms[0], 5000);
    buf_reset(&b);
    dto(&b, "16 - 34", "limited", "lc", "gc");
    T_EQ_INT(nas_sl_apply_dto(&st, slice_make(b.p, b.len), 9000u, known, NULL), 0);
    T_EQ_INT(st.ninhib, 2);
    T_EQ_INT(st.inhib_ms[0], 5000);
    T_EQ_INT(st.inhib_ms[1], 9000);
    T_CASE("nas surface: a new runway configuration ends every inhibit; an unknown one is ignored");
    buf_reset(&b);
    dto(&b, NULL, "nope", "lc", "gc");
    T_EQ_INT(nas_sl_apply_dto(&st, slice_make(b.p, b.len), 9500u, known, NULL), 0);
    T_EQ_STR(st.config, "limited");
    T_EQ_INT(st.ninhib, 2);
    T_EQ_INT(st.nclosed, 0);
    buf_reset(&b);
    dto(&b, NULL, "west", "lc", "gc");
    T_EQ_INT(nas_sl_apply_dto(&st, slice_make(b.p, b.len), 10000u, known, NULL), 0);
    T_EQ_STR(st.config, "west");
    T_EQ_INT(st.ninhib, 0);
    T_ASSERT(nas_sl_apply_dto(&st, slice_make("\x91\x01", 2), 1u, known, NULL) != 0);

    T_CASE("nas surface: the shared record round-trips; the older stored DTO still reads");
    memcpy(st.inhib[0], "lc", 3);
    st.inhib_ms[0] = 123u;
    st.ninhib = 1;
    memcpy(st.closed[0], "10R-28L", 8);
    st.nclosed = 1;
    buf_reset(&b);
    nas_put_sl_state(&b, &st);
    T_EQ_INT(nas_read_sl_state(slice_make(b.p, b.len), 0u, &back), 0);
    T_EQ_STR(back.config, "west");
    T_ASSERT(back.nclosed == 1 && nas_sl_closed(&back, "10R - 28L"));
    T_ASSERT(back.ninhib == 1 && back.inhib_ms[0] == 123u);
    buf_reset(&b);
    dto(&b, "10R - 28L", "west", "lc", NULL);
    T_EQ_INT(nas_read_sl_state(slice_make(b.p, b.len), 777u, &back), 0);
    T_ASSERT(back.nclosed == 1 && back.ninhib == 1 && back.inhib_ms[0] == 777u);

    T_CASE("nas surface: the configuration as the client gets it: runways from geometry, live inhibits");
    buf_reset(&b);
    nas_put_sl_dto(&b, &ap, &st, 123u + INHIBIT - 1u, INHIBIT);
    {
        mp_reader r;
        uint32_t k, m, p;
        char s[32];
        int closed;
        mp_reader_init(&r, b.p, b.len);
        T_EQ_INT(mp_read_array(&r, &k), 0);
        T_EQ_INT(k, 3);
        T_EQ_INT(mp_read_array(&r, &k), 0);
        T_EQ_INT(k, 2);
        T_EQ_INT(mp_read_array(&r, &m), 0);
        T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
        T_EQ_STR(s, "10R - 28L");
        T_EQ_INT(mp_read_array(&r, &m), 0);
        T_EQ_INT(m, 1);
        T_EQ_INT(mp_read_array(&r, &p), 0);
        T_EQ_INT(p, 4);
        for (m = 0; m < 4; m++)
            T_EQ_INT(mp_skip(&r), 0);
        T_EQ_INT(mp_read_bool(&r, &closed), 0);
        T_ASSERT(closed);
        T_EQ_INT(mp_skip(&r), 0);
        T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
        T_EQ_STR(s, "west");
        T_EQ_INT(mp_read_array(&r, &k), 0);
        T_EQ_INT(k, 1);
    }
    buf_reset(&b);
    nas_put_sl_dto(&b, &ap, &st, 123u + INHIBIT, INHIBIT);
    T_ASSERT(b.len > 0 && (unsigned char)b.p[b.len - 1u] == 0x90); /* expired: an empty list */

    T_CASE("nas surface: alert records and the client's alert");
    {
        nas_sl_alert a, a2;
        uint32_t since = 0;
        memset(&a, 0, sizeof a);
        a.type = NAS_SLA_ARR_OCCUPIED;
        memcpy(a.id, "AO/EIN1/RYR2", 13);
        memcpy(a.lines[0], "RWY 28L", 8);
        memcpy(a.lines[1], "EIN1 RYR2", 10);
        memcpy(a.lines[2], "LANDING OCCUPIED RWY", 21);
        memcpy(a.aid[0], "EIN1", 5);
        memcpy(a.aid[1], "RYR2", 5);
        memcpy(a.rwys[0], "28L", 4);
        a.nrwys = 1;
        nas_sl_aural_words(&a, "28L", 0);
        nas_sl_aural_words(&a, "M1", 1);
        T_EQ_INT(a.naural, 5);
        T_ASSERT(a.aural[0] == 4 && a.aural[1] == 10 && a.aural[2] == 12 && a.aural[3] == 36 && a.aural[4] == 3);
        buf_reset(&b);
        nas_put_sl_alert_rec(&b, &a, 4242u);
        T_EQ_INT(nas_read_sl_alert_rec(slice_make(b.p, b.len), &a2, &since), 0);
        T_EQ_INT(since, 4242);
        T_EQ_STR(a2.id, "AO/EIN1/RYR2");
        T_EQ_STR(a2.lines[2], "LANDING OCCUPIED RWY");
        T_EQ_STR(a2.aid[1], "RYR2");
        T_ASSERT(a2.naural == 5 && memcmp(a2.aural, a.aural, 5) == 0);
        buf_reset(&b);
        nas_put_sl_alert_dto(&b, &a, 1);
        {
            mp_reader r;
            uint32_t k;
            char s[32];
            int play;
            mp_reader_init(&r, b.p, b.len);
            T_EQ_INT(mp_read_array(&r, &k), 0);
            T_EQ_INT(k, 6);
            T_EQ_INT(mp_skip(&r), 0);
            T_EQ_INT(mp_skip(&r), 0);
            T_EQ_INT(mp_skip(&r), 0);
            T_EQ_INT(mp_skip(&r), 0);
            T_EQ_INT(mp_read_array(&r, &k), 0);
            T_EQ_INT(k, 5);
            T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
            T_EQ_STR(s, "Two");
            T_EQ_INT(mp_skip(&r), 0);
            T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
            T_EQ_STR(s, "Left");
            T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
            T_EQ_STR(s, "Mike");
            T_EQ_INT(mp_skip(&r), 0);
            T_EQ_INT(mp_read_bool(&r, &play), 0);
            T_ASSERT(play);
        }
    }
    buf_free(&b);
    nas_sl_free(&ap);
    nas_navdata_free(&nav);
}

/* ---- coasted and suspended ids ------------------------------------------------------------------ */

typedef struct {
    const char *taken[4];
} used_set;

static int used(void *ud, const char *id)
{
    used_set *u = ud;
    int i;
    for (i = 0; i < 4; i++)
        if (u->taken[i] != NULL && strcmp(u->taken[i], id) == 0)
            return 1;
    return 0;
}

static int all_used(void *ud, const char *id)
{
    (void)ud, (void)id;
    return 1;
}

static void test_coast(void)
{
    used_set u;
    char id[4];
    nas_sl_coast c, back;
    buf b;
    T_CASE("nas surface: coasted ids are the lowest free three digits; suspended ones the first free letter");
    memset(&u, 0, sizeof u);
    nas_sl_coast_id(used, &u, id);
    T_EQ_STR(id, "001");
    u.taken[0] = "001";
    u.taken[1] = "002";
    nas_sl_coast_id(used, &u, id);
    T_EQ_STR(id, "003");
    nas_sl_coast_id(all_used, NULL, id);
    T_EQ_STR(id, "");
    u.taken[0] = "A";
    u.taken[1] = "B";
    nas_sl_suspend_id(used, &u, id);
    T_EQ_STR(id, "C");
    nas_sl_suspend_id(all_used, NULL, id);
    T_EQ_STR(id, ""); /* 26 suspended: no more */

    T_CASE("nas surface: suspended tracks end after exactly an hour; a letter given twice is told apart");
    {
        nas_sl_susp t[3];
        memset(t, 0, sizeof t);
        memcpy(t[0].letter, "A", 2);
        t[0].since_ms = 1000u;
        memcpy(t[1].letter, "A", 2);
        t[1].since_ms = 2000u;
        memcpy(t[2].letter, "B", 2);
        t[2].since_ms = 500u;
        T_EQ_INT((int)nas_sl_suspend_pass(t, 3, 500u + 3600000u - 1u, 3600000u), 1);
        T_ASSERT(!t[0].expired && !t[0].changed && !t[1].expired && t[1].changed && !t[2].expired);
        T_EQ_STR(t[1].letter, "C");
        T_EQ_INT((int)nas_sl_suspend_pass(t, 3, 500u + 3600000u, 3600000u), 1);
        T_ASSERT(t[2].expired && !t[1].changed);
        T_EQ_INT((int)nas_sl_suspend_pass(t, 3, 2000u + 3600000u, 3600000u), 3);
    }

    T_CASE("nas surface: a coast record round-trips");
    memset(&c, 0, sizeof c);
    c.dropped = 1;
    memcpy(c.coast_id, "007", 4);
    c.until_ms = 45000u;
    c.target = 0x1234u;
    memcpy(c.aircraft_id, "EIN1", 5);
    memcpy(c.callsign, "EIN1", 5);
    memcpy(c.cat, "T", 2);
    memcpy(c.type, "A320", 5);
    c.has_beacon = 1;
    c.beacon = 4601;
    c.lat = 53.42;
    c.lon = -6.27;
    c.hdg = 275.0;
    buf_init(&b, 512);
    nas_put_sl_coast(&b, &c);
    T_EQ_INT(nas_read_sl_coast(slice_make(b.p, b.len), &back), 0);
    T_ASSERT(back.dropped && back.until_ms == 45000u && back.target == 0x1234u && back.beacon == 4601);
    T_EQ_STR(back.coast_id, "007");
    T_EQ_STR(back.type, "A320");
    T_ASSERT(fabs(back.lon + 6.27) < 1e-9);
    T_ASSERT(nas_read_sl_coast(slice_make(b.p, b.len - 1u), &back) != 0);
    buf_free(&b);

    T_CASE("nas surface: a suspended track's start is kept with its annotation");
    {
        nas_tower_annot an, an2;
        nas_tower_annot_init(&an);
        an.suspended = 1;
        memcpy(an.coast_id, "C", 2);
        an.suspended_ms = 99000u;
        buf_init(&b, 256);
        nas_put_tower_annot(&b, &an);
        T_EQ_INT(nas_read_tower_annot(slice_make(b.p, b.len), &an2), 0);
        T_ASSERT(an2.suspended && an2.suspended_ms == 99000u);
        T_EQ_STR(an2.coast_id, "C");
        buf_free(&b);
    }
}

/* ---- data blocks --------------------------------------------------------------------------------- */

static void test_categories(void)
{
    nas_acdata d;
    char cat[2];
    memset(&d, 0, sizeof d);
    T_EQ_INT(nas_acdata_builtin(&d), 0);
    T_CASE("nas surface: categories without CWT (every non-piston aircraft has TCAS)");
    nas_asdex_category(0, nas_acdata_find(&d, "A388"), "J", "A388", 0, cat);
    T_EQ_STR(cat, "J");
    nas_asdex_category(0, nas_acdata_find(&d, "B744"), "H", "B744", 0, cat);
    T_EQ_STR(cat, "B");
    nas_asdex_category(0, nas_acdata_find(&d, "B752"), "M", "B752", 0, cat);
    T_EQ_STR(cat, "L");
    nas_asdex_category(0, nas_acdata_find(&d, "A320"), "M", "A320", 0, cat);
    T_EQ_STR(cat, "T");
    nas_asdex_category(0, nas_acdata_find(&d, "BE20"), "L", "BE20", 0, cat);
    T_EQ_STR(cat, "T");
    nas_asdex_category(0, nas_acdata_find(&d, "C172"), "L", "C172", 0, cat);
    T_EQ_STR(cat, "");
    nas_asdex_category(0, nas_acdata_find(&d, "C172"), "L", "C172", 1, cat);
    T_EQ_STR(cat, "V");
    nas_asdex_category(0, nas_acdata_find(&d, "B744"), "H", "B744", 1, cat);
    T_EQ_STR(cat, "W");
    nas_asdex_category(0, NULL, "M", "ZZZZ", 0, cat);
    T_EQ_STR(cat, "T");
    T_CASE("nas surface: categories with CWT");
    nas_asdex_category(1, nas_acdata_find(&d, "A388"), "J", "A388", 0, cat);
    T_EQ_STR(cat, "A");
    nas_asdex_category(1, nas_acdata_find(&d, "B744"), "H", "B744", 0, cat);
    T_EQ_STR(cat, "B");
    nas_asdex_category(1, nas_acdata_find(&d, "B752"), "M", "B752", 0, cat);
    T_EQ_STR(cat, "E");
    nas_asdex_category(1, nas_acdata_find(&d, "C172"), "L", "C172", 1, cat);
    T_EQ_STR(cat, "I");
    nas_asdex_category(1, NULL, "H", "ZZZZ", 0, cat);
    T_EQ_STR(cat, "D");
    T_EQ_INT(nas_engine_type("Turboprop/Turboshaft"), 'T');
    T_EQ_INT(nas_engine_type("jet"), 'J');
    T_EQ_INT(nas_engine_type("Steam"), 0);
    nas_acdata_free(&d);

    T_CASE("nas surface: fix rules: '#' is any digit, whole route elements");
    {
        static nas_fix_rule rules[2];
        nas_artcc a;
        char fix[4];
        memset(&a, 0, sizeof a);
        memset(rules, 0, sizeof rules);
        memcpy(rules[0].pattern, "LOGAN#", 7);
        memcpy(rules[0].fix, "LGN", 4);
        memcpy(rules[1].pattern, "BOS J75", 8);
        memcpy(rules[1].fix, "J75", 4);
        a.fixr = rules;
        a.nfixr = 2;
        nas_asdex_fix(&a, 0, 0, "LOGAN3 BOS", "", 1, fix);
        T_EQ_STR(fix, "LGN");
        nas_asdex_fix(&a, 0, 0, "LOGANX BOS", "", 1, fix);
        T_EQ_STR(fix, "");
        nas_asdex_fix(&a, 0, 0, "DCT BOS J75 CAM", "ALB", 1, fix);
        T_EQ_STR(fix, "J75");
        nas_asdex_fix(&a, 0, 0, "DCT BOS J7 CAM", "ALB", 1, fix);
        T_EQ_STR(fix, "ALB");
        nas_asdex_fix(&a, 0, 1, "LOGAN3", "ALB", 0, fix);
        T_EQ_STR(fix, ""); /* a SAID rule is not an ASDE-X one */
    }
}

/* ---- tower cab images and data dates --------------------------------------------------------- */

static void le16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void le32(uint8_t *p, uint32_t v)
{
    le16(p, v & 0xFFFFu);
    le16(p + 2, v >> 16);
}

/* A JPEG whose EXIF GPS tags give the corners (degrees, minutes, seconds
 * x100); skip leaves one tag out (0: none). At most 512 bytes. */
size_t t_cab_jpeg(uint8_t *out, unsigned skip)
{
    static const unsigned tags[8] = {1, 2, 3, 4, 0x13, 0x14, 0x15, 0x16};
    static const char refs[4] = {'N', 'W', 'N', 'W'};
    static const uint32_t dms[4][3] = {{53, 24, 3000}, {6, 17, 1200}, {53, 26, 0}, {6, 14, 2400}};
    uint8_t *t = out + 12; /* the TIFF header */
    size_t gps = 26, data = gps + 2 + 8 * 12 + 4, len;
    unsigned i, k = 0;
    memset(out, 0, 512);
    out[0] = 0xFF, out[1] = 0xD8, out[2] = 0xFF, out[3] = 0xE1;
    memcpy(out + 6, "Exif\0\0", 6);
    memcpy(t, "II*\0", 4);
    le32(t + 4, 8);
    le16(t + 8, 1);
    le16(t + 10, 0x8825);
    le16(t + 12, 4);
    le32(t + 14, 1);
    le32(t + 18, (uint32_t)gps);
    for (i = 0; i < 8; i++) {
        uint8_t *e;
        if (tags[i] == skip)
            continue;
        e = t + gps + 2 + 12 * k++;
        le16(e, tags[i]);
        if (i % 2 == 0) {
            le16(e + 2, 2);
            le32(e + 4, 2);
            e[8] = (uint8_t)refs[i / 2];
        } else {
            unsigned j;
            le16(e + 2, 5);
            le32(e + 4, 3);
            le32(e + 8, (uint32_t)data);
            for (j = 0; j < 3; j++) {
                le32(t + data + 8 * j, dms[i / 2][j]);
                le32(t + data + 8 * j + 4, j == 2 ? 100u : 1u);
            }
            data += 24;
        }
    }
    le16(t + gps, k);
    len = 2 + 6 + data; /* the segment: its length field, Exif, the TIFF data */
    out[4] = (uint8_t)(len >> 8);
    out[5] = (uint8_t)len;
    out[4 + len] = 0xFF;
    out[5 + len] = 0xD9;
    return 6 + len;
}

static void test_files(void)
{
    uint8_t jpg[512];
    nas_geo bl, tr;
    size_t n;
    long long t;
    char s[30];
    buf b;

    T_CASE("nas files: a tower cab image's corners from its EXIF GPS tags");
    n = t_cab_jpeg(jpg, 0);
    T_EQ_INT(nas_cab_corners(jpg, n, &bl, &tr), 0);
    T_ASSERT(fabs(bl.lat - (53.0 + 24.0 / 60 + 30.0 / 3600)) < 1e-9 && fabs(bl.lon + (6.0 + 17.0 / 60 + 12.0 / 3600)) < 1e-9);
    T_ASSERT(fabs(tr.lat - (53.0 + 26.0 / 60)) < 1e-9 && fabs(tr.lon + (6.0 + 14.0 / 60 + 24.0 / 3600)) < 1e-9);
    T_CASE("nas files: an image without any one of the eight tags cannot be placed");
    {
        static const unsigned tags[8] = {1, 2, 3, 4, 0x13, 0x14, 0x15, 0x16};
        unsigned i;
        for (i = 0; i < 8; i++) {
            n = t_cab_jpeg(jpg, tags[i]);
            T_ASSERT(nas_cab_corners(jpg, n, &bl, &tr) != 0);
        }
        n = t_cab_jpeg(jpg, 0);
        for (i = 1; i < n; i++)
            (void)nas_cab_corners(jpg, i, &bl, &tr); /* cut anywhere: never read past the end */
        T_ASSERT(nas_cab_corners((const uint8_t *)"\xFF\xD8\xFF\xD9", 4, &bl, &tr) != 0);
    }

    T_CASE("nas files: HTTP dates both ways, the three forms");
    T_EQ_INT(nas_http_date_parse("Sun, 06 Nov 1994 08:49:37 GMT", 29, &t), 0);
    T_ASSERT(t == 784111777LL);
    T_EQ_INT(nas_http_date_parse("Sunday, 06-Nov-94 08:49:37 GMT", 30, &t), 0);
    T_ASSERT(t == 784111777LL);
    T_EQ_INT(nas_http_date_parse("Sun Nov  6 08:49:37 1994", 24, &t), 0);
    T_ASSERT(t == 784111777LL);
    T_ASSERT(nas_http_date_parse("Sun, 06 Nox 1994 08:49:37 GMT", 29, &t) != 0);
    nas_http_date_put(784111777LL, s);
    T_EQ_STR(s, "Sun, 06 Nov 1994 08:49:37 GMT");
    nas_http_date_put(1797465600LL, s);
    T_EQ_STR(s, "Thu, 17 Dec 2026 00:00:00 GMT");

    T_CASE("nas files: ISO 8601 times as documents write them");
    T_EQ_INT(nas_iso_parse("2026-12-16T00:00:00Z", 20, &t), 0);
    T_ASSERT(t == 1797379200LL);
    T_EQ_INT(nas_iso_parse("2026-12-16T01:00:00.1234567+01:00", 33, &t), 0);
    T_ASSERT(t == 1797379200LL);
    T_EQ_INT(nas_iso_parse("2026-12-16T00:00:00", 19, &t), 0);
    T_ASSERT(nas_iso_parse("2026-13-16T00:00:00Z", 20, &t) != 0);
    nas_iso_put(1797379200LL, s);
    T_EQ_STR(s, "2026-12-16T00:00:00Z");

    T_CASE("nas files: a newer file raises the document's dates; nothing newer keeps its text");
    {
        static const char doc[] = "{\"id\":\"EISN\",\"lastUpdatedAt\":\"2026-12-16T00:00:00.000Z\","
                                  "\"aliasesLastUpdatedAt\":null,\"videoMaps\":[{\"id\":\"a\","
                                  "\"lastUpdatedAt\":\"2026-12-16T00:00:00Z\"},{\"id\":\"b\",\"lastUpdatedAt\":"
                                  "\"2026-12-16T00:00:00Z\"}]}";
        static const char *const maps[2] = {"a", "b"};
        long long ts[2] = {1797379200LL - 10, 1797379200LL + 3600}, upd;
        nas_doc_times tm;
        memset(&tm, 0, sizeof tm);
        buf_init(&b, 1024);
        T_EQ_INT(nas_doc_stamp(doc, sizeof doc - 1u, &tm, &b, &upd), 0);
        T_ASSERT(b.len == sizeof doc - 1u && memcmp(b.p, doc, b.len) == 0 && upd == 1797379200LL);
        tm.maps = maps;
        tm.maps_s = ts;
        tm.nmaps = 2;
        tm.aliases_s = 1797379200LL + 60;
        tm.doc_s = 1797379200LL - 86400;
        buf_reset(&b);
        T_EQ_INT(nas_doc_stamp(doc, sizeof doc - 1u, &tm, &b, &upd), 0);
        buf_putc(&b, '\0');
        T_ASSERT(upd == 1797379200LL + 3600);
        T_ASSERT(strstr(b.p, "\"lastUpdatedAt\":\"2026-12-16T01:00:00Z\",\"aliasesLastUpdatedAt\":\"2026-12-16T00:01:00Z\"") !=
                 NULL);
        T_ASSERT(strstr(b.p, "{\"id\":\"a\",\"lastUpdatedAt\":\"2026-12-16T00:00:00Z\"}") != NULL);
        T_ASSERT(strstr(b.p, "{\"id\":\"b\",\"lastUpdatedAt\":\"2026-12-16T01:00:00Z\"}") != NULL);
        {
            json_tok tk[32];
            T_ASSERT(json_parse(slice_make(b.p, b.len - 1u), tk, 32) > 0);
        }
        /* an aliases date the document lacks goes in */
        buf_reset(&b);
        T_EQ_INT(nas_doc_stamp("{\"lastUpdatedAt\":\"2026-12-16T00:00:00Z\"}", 40, &tm, &b, &upd), 0);
        buf_putc(&b, '\0');
        T_EQ_STR(b.p, "{\"aliasesLastUpdatedAt\":\"2026-12-16T00:01:00Z\",\"lastUpdatedAt\":\"2026-12-16T00:01:00Z\"}");
        buf_reset(&b);
        T_ASSERT(nas_doc_stamp("[1]", 3, &tm, &b, &upd) != 0 && b.len == 3);
        buf_free(&b);
    }
}

/* ---- strips and TDLS ------------------------------------------------------------------------ */

static void test_strip_rules(void)
{
    nas_strip_flight f;
    static const nas_tdls_trans T[] = {
        {"SUROX2A", "sid1", "t1", "SUROX"},
        {"SUROX2A", "sid1", "t2", "LAPEN"},
        {"BAMLI1A", "sid2", "t3", ""},
    };
    T_CASE("nas strips: a departure strip on first filing and on each amendment, never once airborne");
    memset(&f, 0, sizeof f);
    f.atct = 1;
    f.departs_here = 1;
    f.dep_rev = -1;
    f.plan_rev = 3;
    f.eta_min = -1.0;
    T_EQ_INT(nas_strip_print_due(&f), NAS_STRIP_PRINT_DEP);
    f.dep_rev = 3;
    T_EQ_INT(nas_strip_print_due(&f), NAS_STRIP_PRINT_NONE);
    f.plan_rev = 4;
    T_EQ_INT(nas_strip_print_due(&f), NAS_STRIP_PRINT_DEP);
    f.airborne = 1;
    T_EQ_INT(nas_strip_print_due(&f), NAS_STRIP_PRINT_NONE);
    f.airborne = 0;
    f.atct = 0; /* a TRACON only gets pushed strips */
    T_EQ_INT(nas_strip_print_due(&f), NAS_STRIP_PRINT_NONE);
    T_CASE("nas strips: an arrival strip under 20 minutes out, once, when the facility prints them");
    memset(&f, 0, sizeof f);
    f.atct = f.arrivals = f.arrives_here = f.airborne = 1;
    f.dep_rev = -1;
    f.eta_min = 20.0;
    T_EQ_INT(nas_strip_print_due(&f), NAS_STRIP_PRINT_NONE);
    f.eta_min = 19.9;
    T_EQ_INT(nas_strip_print_due(&f), NAS_STRIP_PRINT_ARR);
    f.arr_printed = 1;
    T_EQ_INT(nas_strip_print_due(&f), NAS_STRIP_PRINT_NONE);
    f.arr_printed = 0;
    f.arrivals = 0;
    T_EQ_INT(nas_strip_print_due(&f), NAS_STRIP_PRINT_NONE);
    T_CASE("nas strips: a facility closes 5 minutes after its last controller");
    T_ASSERT(!nas_strip_closed(1000u, 1000u + 299999u));
    T_ASSERT(nas_strip_closed(1000u, 1000u + 300000u));
    T_CASE("nas tdls: the transition from the route's first waypoint, else the default");
    T_EQ_INT(nas_tdls_pick(T, 3, "SUROX UL975 LAPEN", "t3"), 0);
    T_EQ_INT(nas_tdls_pick(T, 3, "SUROX2A SUROX UL975", "t3"), 0); /* the SID named first */
    T_EQ_INT(nas_tdls_pick(T, 3, "DCT LAPEN/N0450F350 UL975", NULL), 1);
    T_EQ_INT(nas_tdls_pick(T, 3, "BAMLI UL18", "t3"), 2);           /* no match: the default */
    T_EQ_INT(nas_tdls_pick(T, 3, "BAMLI LAPEN", NULL), -1);         /* only the first waypoint selects */
    T_EQ_INT(nas_tdls_pick(T, 3, "", NULL), -1);
    T_CASE("nas tdls: a facility's TDLS lists select by first route point, each operational configuration its own");
    {
        static const char tdls[] =
            "\"tdlsConfiguration\":{\"mandatorySid\":true,\"defaultTransitionId\":\"b2\","
            "\"sids\":[{\"name\":\"SUROX2A\",\"id\":\"s1\",\"transitions\":["
            "{\"name\":\"SUROX\",\"id\":\"b1\",\"firstRoutePoint\":\"SUROX\"},"
            "{\"name\":\"LAPEN\",\"id\":\"b2\",\"firstRoutePoint\":\"LAPEN\"}]}],"
            "\"opConfigs\":[{\"id\":\"west\",\"name\":\"West\",\"sids\":[{\"name\":\"SUROX1A\",\"id\":\"s2\","
            "\"transitions\":[{\"name\":\"SUROX\",\"id\":\"w1\",\"firstRoutePoint\":\"SUROX\"}]}]}]},";
        buf d, o;
        nas_artcc a;
        char err[200];
        const char *at;
        const nas_tdls_tr *t;
        int fi = -1;
        size_t i;
        buf_init(&d, 1u << 16);
        buf_init(&o, 1u << 16);
        nas_demo_artcc(&d);
        buf_putc(&d, '\0');
        at = strstr(d.p, "\"flightStripsConfiguration\":{\"stripBays\":[{\"id\":\"eidw-cd\"");
        T_ASSERT(at != NULL);
        if (at != NULL) {
            buf_put(&o, d.p, (size_t)(at - d.p));
            buf_puts(&o, tdls);
            buf_puts(&o, at);
            memset(&a, 0, sizeof a);
            T_EQ_INT(nas_artcc_parse(&a, o.p, o.len, err, sizeof err), 0);
            for (i = 0; i < a.nfac; i++)
                if (strcmp(a.fac[i].id, "EIDW") == 0)
                    fi = (int)i;
            T_ASSERT(fi >= 0 && a.fac[fi].has_tdls && a.fac[fi].ntdls == 3 && a.fac[fi].tdls_nopc == 1);
            t = nas_tdls_select(&a, fi, -1, "SUROX2A SUROX UL975 LAPEN");
            T_ASSERT(t != NULL && strcmp(t->sid, "SUROX2A") == 0 && strcmp(t->trans, "SUROX") == 0);
            t = nas_tdls_select(&a, fi, -1, "BAMLI UL18"); /* the facility's default */
            T_ASSERT(t != NULL && strcmp(t->trans_id, "b2") == 0);
            t = nas_tdls_select(&a, fi, 0, "SUROX UL975");
            T_ASSERT(t != NULL && strcmp(t->sid, "SUROX1A") == 0 && strcmp(t->opc_id, "west") == 0);
            T_ASSERT(nas_tdls_select(&a, fi, 0, "LAPEN UL975") == NULL); /* not in that configuration */
            nas_artcc_free(&a);
        }
        buf_free(&d);
        buf_free(&o);
    }
    T_CASE("nas facility: an ASDE-X tower location of 0,0 is unset: the tower cab's is used");
    {
        static const char was[] = "\"defaultPositionId\":\"eidw-asdex-lc\",\"towerLocation\":{\"lat\":53.4275,\"lon\":-6.256}";
        buf d, o;
        nas_artcc a;
        char err[200];
        const char *at;
        int fi;
        buf_init(&d, 1u << 16);
        buf_init(&o, 1u << 16);
        nas_demo_artcc(&d);
        buf_putc(&d, '\0');
        at = strstr(d.p, was);
        T_ASSERT(at != NULL);
        if (at != NULL) {
            buf_put(&o, d.p, (size_t)(at - d.p));
            buf_puts(&o, "\"defaultPositionId\":\"eidw-asdex-lc\",\"towerLocation\":{\"lat\":0,\"lon\":0}");
            buf_puts(&o, at + strlen(was));
            memset(&a, 0, sizeof a);
            T_EQ_INT(nas_artcc_parse(&a, o.p, o.len, err, sizeof err), 0);
            fi = nas_artcc_facility(&a, "EIDW");
            T_ASSERT(fi >= 0 && a.fac[fi].has_asdex && a.fac[fi].has_tower);
            T_ASSERT(fi >= 0 && fabs(a.fac[fi].tower.lat - 53.4275) < 1e-9 && fabs(a.fac[fi].tower.lon + 6.256) < 1e-9);
            nas_artcc_free(&a);
        }
        buf_free(&d);
        buf_free(&o);
    }
    T_CASE("nas tdls: the record keeps the route's picks, and reads one written before them");
    {
        nas_tdlsrec r, back;
        buf b;
        memset(&r, 0, sizeof r);
        r.state = NAS_TDLS_DCL;
        r.since_ms = 5;
        buf_init(&b, 4096);
        nas_put_tdlsrec(&b, &r); /* no picks: nil, as an older server wrote it */
        T_EQ_INT(nas_read_tdlsrec(slice_make(b.p, b.len), &back), 0);
        T_EQ_INT(back.npick, 0);
        b.len = 0;
        r.npick = 2;
        snprintf(r.pick[0].sid, sizeof r.pick[0].sid, "SUROX2A");
        snprintf(r.pick[0].trans, sizeof r.pick[0].trans, "SUROX");
        snprintf(r.pick[1].opc_id, sizeof r.pick[1].opc_id, "west");
        snprintf(r.pick[1].sid, sizeof r.pick[1].sid, "SUROX1A");
        nas_put_tdlsrec(&b, &r);
        T_EQ_INT(nas_read_tdlsrec(slice_make(b.p, b.len), &back), 0);
        T_EQ_INT(back.npick, 2);
        T_EQ_STR(back.pick[1].opc_id, "west");
        T_EQ_STR(back.pick[0].trans, "SUROX");
        buf_free(&b);
    }
}

void suite_nas_surface(void)
{
    test_strip_rules();
    test_files();
    test_navdata_geometry();
    test_geojson_geometry();
    test_classify();
    test_alerts_eidw();
    test_alerts_crossing();
    test_records();
    test_coast();
    test_categories();
}

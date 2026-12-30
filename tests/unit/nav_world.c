/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The invented world of nav_world.h. Everything is placed by magnetic bearing
 * and miles from something else, as one would draw it on a chart. */
#include "nav_world.h"

#include <stdio.h>
#include <string.h>

#define N(a) (sizeof(a) / sizeof((a)[0]))
#define APT "XXDB"

/* ---- places ------------------------------------------------------------------- */

/* What is made now: the airport with everything around it can be somewhere else too, under another name. */
static const char *country = "XX"; /* what the region XX is this time */
static const char *home = APT;     /* and the airport */
static sbx_pt home_at = {NAV_WORLD_LAT, NAV_WORLD_LON};
static double variation = NAV_WORLD_VAR;

static double true_of(double mag) { return sbx_norm360(mag + variation); }
static sbx_pt go(sbx_pt from, double mag, double nm) { return sbx_offset(from, true_of(mag), nm); }

static const char *in_country(const char *region) { return strcmp(region, "XX") == 0 ? country : region; }
static const char *of_airport(const char *apt) { return strcmp(apt, APT) == 0 ? home : apt; }

static void put(char *dst, size_t cap, const char *s) { snprintf(dst, cap, "%s", s); }

static sbx_pt arp(void) { return home_at; }

/* Runways: the middle of each from the reference point, and half its length. */
typedef struct {
    const char *id;
    double course;          /* magnetic */
    double mid_mag, mid_nm; /* its middle */
    double half_nm;
    const char *loc, *what; /* the localizer and its name */
    unsigned khz;
    double gs;              /* 0: a localizer alone */
} rwy;

static const rwy runways[] = {
    {"10L", 98, 8, 0.45, 0.80, "IXA", "10L ILS CAT I", 108300, 3.0},
    {"28R", 278, 8, 0.45, 0.80, "IXR", "28R ILS CAT III", 111500, 3.0},
    {"10R", 98, 188, 0.45, 0.70, "IXC", "10R ILS CAT I", 109350, 3.0},
    {"28L", 278, 188, 0.45, 0.70, "IXL", "28L ILS CAT III", 108900, 3.0},
    {"16", 158, 158, 0.30, 0.55, "IXS", "16 ILS CAT I", 110100, 3.0},
    {"34", 338, 158, 0.30, 0.55, "IXN", "34 LOC", 109100, 0},
};

static const rwy *runway(const char *id)
{
    size_t i;
    for (i = 0; i < N(runways); i++)
        if (strcmp(runways[i].id, id) == 0)
            return &runways[i];
    return &runways[0];
}

static sbx_pt threshold(const rwy *r) { return go(go(arp(), r->mid_mag, r->mid_nm), r->course + 180, r->half_nm); }

/* On the final of a runway, so far before the threshold. */
static sbx_pt final_at(const char *rw, double nm) { return go(threshold(runway(rw)), runway(rw)->course + 180, nm); }

/* ---- points --------------------------------------------------------------------- */

/* The VOR/DME beside the field: on the centre line of 16/34, 0.2 miles before the threshold of 16. */
static sbx_pt xdb(void) { return go(arp(), 338, 0.45); }

/* By bearing and distance from XDB (from ""), from another one of this list above it, or on the
 * final of a runway ("28L": the bearing is not used). */
typedef struct {
    const char *id, *apt;
    unsigned char kind;
    const char *from;
    double mag, nm;
    unsigned khz;
    const char *name;
} place;

static const place places[] = {
    /* navaids */
    {"XDB", "", SBX_NV_VOR, "", 0, 0, 113300, "XANDUB"},
    {"BRV", "", SBX_NV_VOR, "", 225, 45, 114700, "BRAVEN"},
    {"CAV", "", SBX_NV_VOR, "", 5, 40, 112100, "CAVELL"},
    {"XB", "", SBX_NV_NDB, "28L", 0, 4.0, 339, "XAMBER"},          /* the locator on the final of 28L */
    /* en route */
    {"LUMIX", "", SBX_NV_FIX, "", 290, 60, 0, ""},
    {"TEVKA", "", SBX_NV_FIX, "", 265, 62, 0, ""},
    {"BANOR", "", SBX_NV_FIX, "", 60, 38, 0, ""},
    {"PELIX", "", SBX_NV_FIX, "", 60, 95, 0, ""},
    {"ROSDI", "", SBX_NV_FIX, "", 215, 35, 0, ""},
    {"KUGAN", "", SBX_NV_FIX, "", 5, 70, 0, ""},
    {"OSTIM", "", SBX_NV_FIX, "", 130, 40, 0, ""},
    {"VELBO", "", SBX_NV_FIX, "", 225, 75, 0, ""},
    {"SOKRA", "", SBX_NV_FIX, "", 292, 110, 0, ""},
    /* departures */
    {"DB116", APT, SBX_NV_FIX, "16", 0, -1.1, 0, ""},              /* the end of runway 16 */
    {"DB401", APT, SBX_NV_FIX, "", 278, 7, 0, ""},
    {"DB402", APT, SBX_NV_FIX, "", 283, 15, 0, ""},
    {"DB403", APT, SBX_NV_FIX, "", 288, 26, 0, ""},
    {"DB411", APT, SBX_NV_FIX, "", 60, 12, 0, ""},
    {"DB441", APT, SBX_NV_FIX, "", 278, 5, 0, ""},
    {"DB442", APT, SBX_NV_FIX, "BRV", 34, 33.5, 0, ""},
    /* arrivals */
    {"DB501", APT, SBX_NV_FIX, "", 280, 35, 0, ""},
    {"DB502", APT, SBX_NV_FIX, "", 300, 18, 0, ""},
    {"DB503", APT, SBX_NV_FIX, "", 8, 8, 0, ""},
    {"DB521", APT, SBX_NV_FIX, "", 60, 20, 0, ""},
    {"DB531", APT, SBX_NV_FIX, "", 170, 15, 0, ""},
    /* where the approaches begin: 5 miles beside the final, and the holds of the missed approaches */
    {"CI28L", APT, SBX_NV_FIX, "28L", 0, 10, 0, ""},
    {"CI28R", APT, SBX_NV_FIX, "28R", 0, 10, 0, ""},
    {"CI10L", APT, SBX_NV_FIX, "10L", 0, 10, 0, ""},
    {"CI10R", APT, SBX_NV_FIX, "10R", 0, 10, 0, ""},
    {"CI16", APT, SBX_NV_FIX, "16", 0, 10, 0, ""},
    {"FF28L", APT, SBX_NV_FIX, "28L", 0, 6, 0, ""},
    {"FF28R", APT, SBX_NV_FIX, "28R", 0, 6, 0, ""},
    {"FF10L", APT, SBX_NV_FIX, "10L", 0, 6, 0, ""},
    {"FF10R", APT, SBX_NV_FIX, "10R", 0, 6, 0, ""},
    {"FF16", APT, SBX_NV_FIX, "16", 0, 6, 0, ""},
    {"GERPA", APT, SBX_NV_FIX, "CI28R", 8, 5, 0, ""},
    {"NOLDA", APT, SBX_NV_FIX, "CI28L", 188, 5, 0, ""},
    {"DORUN", APT, SBX_NV_FIX, "CI10L", 8, 5, 0, ""},
    {"FERGU", APT, SBX_NV_FIX, "CI10R", 188, 5, 0, ""},
    {"KETUM", APT, SBX_NV_FIX, "CI16", 68, 5, 0, ""},
    {"ROMAG", APT, SBX_NV_FIX, "", 188, 14, 0, ""},
    /* runway 34: on radial 158 of XDB; the threshold is 1.3 miles from it */
    {"CI34", APT, SBX_NV_FIX, "", 158, 12, 0, ""},
    {"FF34", APT, SBX_NV_FIX, "", 158, 7, 0, ""},
    {"SD34", APT, SBX_NV_FIX, "", 158, 4, 0, ""},
    {"DB701", APT, SBX_NV_FIX, "", 98, 12, 0, ""},                 /* where the arcs begin */
    {"DB702", APT, SBX_NV_FIX, "", 218, 12, 0, ""},
    /* RNP AR to 16: a quarter circle of 2.5 miles around DB60C from DB602 to DB603, 4 miles before the threshold */
    {"DB603", APT, SBX_NV_FIX, "16", 0, 4, 0, ""},
    {"DB60C", APT, SBX_NV_FIX, "DB603", 248, 2.5, 0, ""},
    {"DB602", APT, SBX_NV_FIX, "DB60C", 338, 2.5, 0, ""},
    {"DB601", APT, SBX_NV_FIX, "DB602", 248, 5, 0, ""},
    {"LODNI", APT, SBX_NV_FIX, "DB601", 248, 6, 0, ""},
};

static int find_place(const char *id, sbx_pt *at);

static int place_at(const place *p, sbx_pt *at)
{
    sbx_pt from = xdb();
    if (p->from[0] >= '0' && p->from[0] <= '9') {
        *at = final_at(p->from, p->nm);
        return 0;
    }
    if (p->from[0] != '\0' && find_place(p->from, &from) != 0)
        return -1;
    *at = go(from, p->mag, p->nm);
    return 0;
}

static int find_place(const char *id, sbx_pt *at)
{
    size_t i;
    for (i = 0; i < N(places); i++)
        if (strcmp(places[i].id, id) == 0)
            return place_at(&places[i], at);
    return -1;
}

static void point(sbx_nav_pt *p, const char *id, const char *region, const char *apt, int kind, sbx_pt at)
{
    memset(p, 0, sizeof *p);
    put(p->id, sizeof p->id, id);
    put(p->region, sizeof p->region, in_country(region));
    put(p->apt, sizeof p->apt, of_airport(apt));
    p->kind = (unsigned char)kind;
    p->pos = at;
    p->var = (float)variation;
}

static int fill_points(sbx_navb *b)
{
    sbx_nav_pt p;
    sbx_pt at;
    size_t i;
    int bad = 0;
    point(&p, home, "XX", "", SBX_NV_AIRPORT, arp());
    put(p.name, sizeof p.name, "XANDUB INTL");
    p.elev_ft = NAV_WORLD_ELEV;
    p.trans_alt = 5000;
    p.trans_level = 6000;
    bad |= sbx_navb_point(b, &p);
    for (i = 0; i < N(places); i++) {
        bad |= place_at(&places[i], &at);
        point(&p, places[i].id, "XX", places[i].apt, places[i].kind, at);
        put(p.name, sizeof p.name, places[i].name);
        p.khz = places[i].khz;
        p.has_dme = p.kind == SBX_NV_VOR && strcmp(p.id, "CAV") != 0; /* CAV is a VOR alone */
        bad |= sbx_navb_point(b, &p);
    }
    for (i = 0; i < N(runways); i++) {
        const rwy *r = &runways[i];
        point(&p, r->id, "", APT, SBX_NV_RUNWAY, threshold(r));
        p.course = (float)r->course;
        p.elev_ft = NAV_WORLD_ELEV;
        p.length_ft = (float)(2 * r->half_nm * 6076.1155);
        p.tch_ft = 50;
        bad |= sbx_navb_point(b, &p);
        point(&p, r->loc, "XX", APT, SBX_NV_LOC, go(threshold(r), r->course, 2 * r->half_nm + 0.16)); /* 1000 ft behind the end */
        put(p.name, sizeof p.name, r->what);
        p.course = (float)r->course;
        p.khz = r->khz;
        p.has_gs = r->gs > 0;
        p.has_dme = 1;
        p.gs = (float)r->gs;
        bad |= sbx_navb_point(b, &p);
    }
    /* the DME of 28L's ILS is beside the threshold, a point of its own with the localizer's name */
    point(&p, "IXL", "XX", APT, SBX_NV_DME, go(final_at("28L", -0.16), 188, 0.06));
    p.khz = 108900;
    p.has_dme = 1;
    bad |= sbx_navb_point(b, &p);
    return bad;
}

/* What is around: a small airport 35 miles to the north-west, one far away, and
 * names that are in the world more than once. */
static int fill_others(sbx_navb *b)
{
    static const struct {
        const char *id, *region, *apt;
        unsigned char kind;
        double mag, nm;       /* from XDB */
        unsigned khz;
    } v[] = {
        {"XXDK", "XX", "", SBX_NV_AIRPORT, 320, 35, 0},
        {"XXFA", "XX", "", SBX_NV_AIRPORT, 150, 320, 0},
        {"YYLO", "YY", "", SBX_NV_AIRPORT, 100, 900, 0},
        {"DK301", "XX", "XXDK", SBX_NV_FIX, 335, 28, 0},
        {"DK302", "XX", "XXDK", SBX_NV_FIX, 320, 26, 0},
        {"27", "", "XXDK", SBX_NV_RUNWAY, 320, 34.6, 0},
        {"FA101", "XX", "XXFA", SBX_NV_FIX, 150, 310, 0},
        {"28L", "", "XXFA", SBX_NV_RUNWAY, 150, 320, 0},
        {"XDB", "YY", "", SBX_NV_VOR, 100, 890, 115900},  /* the same names, elsewhere */
        {"ROSDI", "YY", "", SBX_NV_FIX, 160, 250, 0},
        {"DB401", "XX", "XXDK", SBX_NV_FIX, 320, 30, 0},
        {"BRV", "YY", "", SBX_NV_NDB, 230, 180, 412},
        {"ZEBAL", "YY", "", SBX_NV_FIX, 150, 500, 0},     /* UX14 again, a long way off */
        {"ZORIN", "YY", "", SBX_NV_FIX, 150, 560, 0},
        {"ZUMEK", "YY", "", SBX_NV_FIX, 150, 640, 0},
        {"TACXX", "XX", "", SBX_NV_DME, 200, 90, 117100}, /* a TACAN alone */
    };
    sbx_nav_pt p;
    size_t i;
    int bad = 0;
    for (i = 0; i < N(v); i++) {
        point(&p, v[i].id, v[i].region, v[i].apt, v[i].kind, go(xdb(), v[i].mag, v[i].nm));
        p.khz = v[i].khz;
        p.has_dme = v[i].kind == SBX_NV_VOR || v[i].kind == SBX_NV_DME;
        p.course = v[i].kind == SBX_NV_RUNWAY ? 268.0f : 0.0f;
        p.length_ft = v[i].kind == SBX_NV_RUNWAY ? 5000.0f : 0.0f;
        bad |= sbx_navb_point(b, &p);
    }
    return bad;
}

/* ---- airways ----------------------------------------------------------------------- */

static void ref(sbx_navb_ref *r, const char *id, const char *region, const char *apt, int kind)
{
    memset(r, 0, sizeof *r);
    put(r->id, sizeof r->id, id);
    put(r->region, sizeof r->region, in_country(region));
    put(r->apt, sizeof r->apt, of_airport(apt));
    r->kind = (unsigned char)kind;
}

static int fill_airways(sbx_navb *b)
{
    static const struct {
        const char *id, *a, *z, *region;
        int min, max, dir;
    } v[] = {
        /* in no order, as sources have them */
        {"UX14", "CAV", "BANOR", "XX", 24500, 46000, 0},
        {"UX14", "SOKRA", "LUMIX", "XX", 24500, 46000, 1},
        {"UX14", "PELIX", "BANOR", "XX", 24500, 46000, 0},
        {"UX14", "CAV", "LUMIX", "XX", 28500, 46000, 2},   /* one way, eastbound: LUMIX to CAV */
        {"UX14", "ZORIN", "ZEBAL", "YY", 24500, 46000, 0}, /* the same name in another part of the world */
        {"UX14", "ZORIN", "ZUMEK", "YY", 24500, 46000, 0},
        {"X7", "XDB", "CAV", "XX", 5000, 24500, 0},
        {"X7", "BRV", "XDB", "XX", 4000, 24500, 0},
        {"X7", "BRV", "VELBO", "XX", 6000, 24500, 0},
        {"X7", "KUGAN", "CAV", "XX", 7000, 24500, 0},
        {"X7", "XDB", "CAV", "XX", 24500, 66000, 0},       /* the upper airspace: one piece with the lower */
        {"X21", "OSTIM", "XDB", "XX", 5000, 19500, 0},     /* forks at XDB */
        {"X21", "XDB", "TEVKA", "XX", 6000, 19500, 0},
        {"X21", "XDB", "ROSDI", "XX", 5000, 19500, 0},
    };
    size_t i;
    int bad = 0;
    for (i = 0; i < N(v); i++) {
        sbx_navb_ref a, z;
        ref(&a, v[i].a, v[i].region, "", 0);
        ref(&z, v[i].z, v[i].region, "", 0);
        bad |= sbx_navb_airway(b, v[i].id, &a, &z, v[i].min, v[i].max, v[i].dir);
    }
    return bad;
}

/* ---- procedures ------------------------------------------------------------------------ */

/* A route as it is put together: each leg is written down with what it needs. */
typedef struct {
    sbx_navb_leg v[16];
    size_t n;
} legs;

/* What a name stands for, as an importer knows it from its source. */
static void ref_of(sbx_navb_ref *r, const char *id)
{
    size_t i;
    if (id == NULL)
        return;
    ref(r, id, "XX", APT, SBX_NV_FIX);
    if (id[0] >= '0' && id[0] <= '9') {
        ref(r, id, "", APT, SBX_NV_RUNWAY);
        return;
    }
    for (i = 0; i < N(places); i++)
        if (strcmp(places[i].id, id) == 0)
            ref(r, id, "XX", places[i].kind == SBX_NV_VOR ? APT : places[i].apt, places[i].kind); /* a VHF navaid: no more is said */
    for (i = 0; i < N(runways); i++)
        if (strcmp(runways[i].loc, id) == 0)
            ref(r, id, "XX", APT, SBX_NV_LOC);
}

static sbx_nav_leg *leg(legs *l, int term, const char *fix)
{
    sbx_navb_leg *g = &l->v[l->n++];
    memset(g, 0, sizeof *g);
    g->leg.term = (unsigned char)term;
    g->leg.theta = g->leg.rho = g->leg.course = g->leg.dist = -1;
    ref_of(&g->fix, fix);
    return &g->leg;
}

/* The last leg written down is changed with these. */
static sbx_nav_leg *last(legs *l) { return &l->v[l->n - 1].leg; }
static void alt(legs *l, int kind, int ft) { last(l)->alt = (unsigned char)kind; last(l)->alt1 = ft; }
static void between(legs *l, int high, int low) { alt(l, SBX_ALT_BETWEEN, high); last(l)->alt2 = low; }
static void most(legs *l, int kt) { last(l)->spd = SBX_SPD_MOST; last(l)->kt = kt; }
static void flag(legs *l, int f) { last(l)->flags = (uint16_t)(last(l)->flags | f); }
static void turn(legs *l, char c) { last(l)->turn = (unsigned char)c; }
static void rec(legs *l, const char *id, double theta, double rho)
{
    ref_of(&l->v[l->n - 1].rec, id);
    last(l)->theta = (float)theta;
    last(l)->rho = (float)rho;
}
static void course(legs *l, int term, const char *fix, double mag) { leg(l, term, fix)->course = (float)mag; }
static void hold(legs *l, int term, const char *fix, double inbound, char way, int ft)
{
    course(l, term, fix, inbound);
    last(l)->dist = 1;
    flag(l, SBX_NL_MINUTES);
    turn(l, way);
    alt(l, SBX_ALT_ABOVE, ft);
}

static int route(sbx_navb *b, int kind, const char *id, int part, const char *trans, const char *way, char type, legs *l)
{
    int rc = sbx_navb_route(b, home, kind, id, part, trans, way, type, l->v, l->n);
    l->n = 0;
    return rc;
}

static int fill_sids(sbx_navb *b)
{
    legs l;
    int bad = 0, i;
    l.n = 0;

    course(&l, SBX_PT_CA, NULL, 278);
    alt(&l, SBX_ALT_ABOVE, 800);
    leg(&l, SBX_PT_DF, "DB401");
    bad |= route(b, SBX_NP_SID, "LUMI1A", SBX_NR_RUNWAY, "28B", "", '\0', &l);
    leg(&l, SBX_PT_IF, "DB401");
    leg(&l, SBX_PT_TF, "DB402");
    alt(&l, SBX_ALT_BELOW, 5000);
    most(&l, 230);
    leg(&l, SBX_PT_TF, "DB403");
    alt(&l, SBX_ALT_ABOVE, 6000);
    bad |= route(b, SBX_NP_SID, "LUMI1A", SBX_NR_COMMON, "", "", '\0', &l);
    leg(&l, SBX_PT_IF, "DB403");
    leg(&l, SBX_PT_TF, "LUMIX");
    alt(&l, SBX_ALT_ABOVE, 12000);
    bad |= route(b, SBX_NP_SID, "LUMI1A", SBX_NR_ENROUTE, "LUMIX", "", '\0', &l);
    leg(&l, SBX_PT_IF, "DB403");
    leg(&l, SBX_PT_TF, "TEVKA");
    alt(&l, SBX_ALT_ABOVE, 12000);
    bad |= route(b, SBX_NP_SID, "LUMI1A", SBX_NR_ENROUTE, "TEVKA", "", '\0', &l);

    /* its path ends at 7000 or below, and at 14000 with the one transition; with the other one nothing is said */
    course(&l, SBX_PT_CA, NULL, 278);
    alt(&l, SBX_ALT_ABOVE, 750);
    leg(&l, SBX_PT_DF, "DB402");
    leg(&l, SBX_PT_TF, "DB403");
    alt(&l, SBX_ALT_BELOW, 7000);
    bad |= route(b, SBX_NP_SID, "TOPA2T", SBX_NR_RUNWAY, "28B", "", '\0', &l);
    leg(&l, SBX_PT_IF, "DB403");
    leg(&l, SBX_PT_TF, "LUMIX");
    alt(&l, SBX_ALT_AT, 14000);
    bad |= route(b, SBX_NP_SID, "TOPA2T", SBX_NR_ENROUTE, "LUMIX", "", '\0', &l);
    leg(&l, SBX_PT_IF, "DB403");
    leg(&l, SBX_PT_TF, "TEVKA");
    bad |= route(b, SBX_NP_SID, "TOPA2T", SBX_NR_ENROUTE, "TEVKA", "", '\0', &l);

    /* to radial 060 of XDB from the south of it, and out along it */
    for (i = 0; i < 2; i++) {
        course(&l, i ? SBX_PT_CA : SBX_PT_VA, NULL, 98);
        alt(&l, SBX_ALT_ABOVE, 900);
        course(&l, SBX_PT_VI, NULL, 20);
        turn(&l, 'L');
        course(&l, SBX_PT_CF, "DB411", 60);
        rec(&l, "XDB", 60, 12);
        alt(&l, SBX_ALT_ABOVE, 3000);
        bad |= route(b, SBX_NP_SID, "BANO1B", SBX_NR_RUNWAY, i ? "10R" : "10L", "", '\0', &l);
    }
    leg(&l, SBX_PT_IF, "DB411");
    leg(&l, SBX_PT_TF, "BANOR");
    alt(&l, SBX_ALT_ABOVE, 9000);
    bad |= route(b, SBX_NP_SID, "BANO1B", SBX_NR_COMMON, "", "", '\0', &l);

    /* straight out to 4 miles, then west to radial 215 */
    course(&l, SBX_PT_FA, "DB116", 158);
    alt(&l, SBX_ALT_ABOVE, 750);
    course(&l, SBX_PT_CD, NULL, 158);
    last(&l)->dist = 4;
    rec(&l, "XDB", -1, -1);
    alt(&l, SBX_ALT_ABOVE, 2000);
    course(&l, SBX_PT_VI, NULL, 260);
    turn(&l, 'R');
    course(&l, SBX_PT_CF, "ROSDI", 215);
    rec(&l, "XDB", 215, 35);
    alt(&l, SBX_ALT_ABOVE, 8000);
    bad |= route(b, SBX_NP_SID, "ROSD2C", SBX_NR_COMMON, "16", "", '\0', &l);

    /* straight out until the course of 020 to CAV, which passes 10 miles west of the airport */
    course(&l, SBX_PT_CA, NULL, 338);
    alt(&l, SBX_ALT_ABOVE, 740);
    course(&l, SBX_PT_CI, NULL, 338);
    course(&l, SBX_PT_CF, "CAV", 20);
    turn(&l, 'R');
    rec(&l, "CAV", 200, 0);
    alt(&l, SBX_ALT_ABOVE, 7000);
    leg(&l, SBX_PT_TF, "KUGAN");
    bad |= route(b, SBX_NP_SID, "KUGA1D", SBX_NR_COMMON, "34", "", '\0', &l);

    /* 10 miles east it crosses radial 171 of CAV; south-east from there radial 120 of XDB */
    course(&l, SBX_PT_CA, NULL, 98);
    alt(&l, SBX_ALT_ABOVE, 740);
    course(&l, SBX_PT_CR, NULL, 98);
    rec(&l, "CAV", 171, -1);
    alt(&l, SBX_ALT_ABOVE, 3000);
    course(&l, SBX_PT_VR, NULL, 150);
    turn(&l, 'R');
    rec(&l, "XDB", 120, -1);
    leg(&l, SBX_PT_DF, "OSTIM");
    alt(&l, SBX_ALT_ABOVE, 9000);
    bad |= route(b, SBX_NP_SID, "OSTI1G", SBX_NR_RUNWAY, "10R", "", '\0', &l);

    /* vectors after 4 miles */
    course(&l, SBX_PT_VA, NULL, 278);
    alt(&l, SBX_ALT_ABOVE, 740);
    course(&l, SBX_PT_VD, NULL, 278);
    last(&l)->dist = 4;
    rec(&l, "XDB", -1, -1);
    course(&l, SBX_PT_VM, NULL, 230);
    turn(&l, 'L');
    alt(&l, SBX_ALT_AT, 5000);
    bad |= route(b, SBX_NP_SID, "VELB1V", SBX_NR_RUNWAY, "28B", "", '\0', &l);
    leg(&l, SBX_PT_IF, "VELBO");
    leg(&l, SBX_PT_TF, "ROSDI");
    bad |= route(b, SBX_NP_SID, "VELB1V", SBX_NR_ENROUTE, "ROSDI", "", '\0', &l);

    /* out on the runway's course, left to the course to BRV, along it */
    course(&l, SBX_PT_CF, "DB441", 278);
    rec(&l, "XDB", 278, 5);
    alt(&l, SBX_ALT_ABOVE, 1500);
    course(&l, SBX_PT_FC, "DB441", 278);
    last(&l)->dist = 3;
    alt(&l, SBX_ALT_ABOVE, 3000);
    course(&l, SBX_PT_CF, "DB442", 214);
    rec(&l, "BRV", 34, 33.5);
    turn(&l, 'L');
    course(&l, SBX_PT_FD, "DB442", 214);
    last(&l)->dist = 20;
    rec(&l, "BRV", -1, -1);
    alt(&l, SBX_ALT_ABOVE, 7000);
    course(&l, SBX_PT_CF, "BRV", 214);
    rec(&l, "BRV", 34, 0);
    bad |= route(b, SBX_NP_SID, "NIDE1F", SBX_NR_RUNWAY, "28B", "", '\0', &l);
    return bad;
}

static int fill_stars(sbx_navb *b)
{
    static const char *const from[] = {"LUMIX", "TEVKA"};
    legs l;
    int bad = 0, i;
    l.n = 0;
    for (i = 0; i < 2; i++) {
        leg(&l, SBX_PT_IF, from[i]);
        leg(&l, SBX_PT_TF, "DB501");
        between(&l, 13000, 10000);
        most(&l, 280);
        bad |= route(b, SBX_NP_STAR, "LUMI2R", SBX_NR_ENROUTE, from[i], "", '\0', &l);
    }
    leg(&l, SBX_PT_IF, "DB501");
    leg(&l, SBX_PT_TF, "DB502");
    alt(&l, SBX_ALT_ABOVE, 7000);
    most(&l, 250);
    bad |= route(b, SBX_NP_STAR, "LUMI2R", SBX_NR_COMMON, "", "", '\0', &l);
    leg(&l, SBX_PT_IF, "DB502"); /* north of the airport to the other side */
    leg(&l, SBX_PT_TF, "DB503");
    between(&l, 7000, 5000);
    most(&l, 220);
    leg(&l, SBX_PT_TF, "GERPA");
    alt(&l, SBX_ALT_AT, 4000);
    most(&l, 210);
    bad |= route(b, SBX_NP_STAR, "LUMI2R", SBX_NR_RUNWAY, "28B", "", '\0', &l);
    leg(&l, SBX_PT_IF, "DB502");
    leg(&l, SBX_PT_TF, "DORUN");
    alt(&l, SBX_ALT_AT, 4000);
    most(&l, 210);
    bad |= route(b, SBX_NP_STAR, "LUMI2R", SBX_NR_RUNWAY, "10B", "", '\0', &l);

    leg(&l, SBX_PT_IF, "BANOR");
    alt(&l, SBX_ALT_ABOVE, 10000);
    leg(&l, SBX_PT_TF, "DB521");
    alt(&l, SBX_ALT_AT, 6000);
    most(&l, 250);
    course(&l, SBX_PT_FM, "DB521", 240);
    bad |= route(b, SBX_NP_STAR, "BANO2K", SBX_NR_COMMON, "", "", '\0', &l);

    leg(&l, SBX_PT_IF, "ROSDI");
    leg(&l, SBX_PT_TF, "DB531");
    alt(&l, SBX_ALT_ABOVE, 5000);
    most(&l, 220);
    leg(&l, SBX_PT_TF, "NOLDA");
    alt(&l, SBX_ALT_AT, 4000);
    bad |= route(b, SBX_NP_STAR, "ROSD1N", SBX_NR_COMMON, "28L", "", '\0', &l);
    return bad;
}

/* A slope of 3 degrees over the threshold at 50 ft: 318.4 ft in a mile. */
static int slope(double nm) { return (int)(NAV_WORLD_ELEV + 50 + 318.4 * nm + 0.5); }

/* From an initial fix to the intermediate one. */
static int transition(sbx_navb *b, const char *id, const char *way, char type, const char *iaf, const char *fix)
{
    legs l;
    l.n = 0;
    leg(&l, SBX_PT_IF, iaf);
    flag(&l, SBX_NL_IAF);
    alt(&l, SBX_ALT_ABOVE, 4000);
    most(&l, 210);
    leg(&l, SBX_PT_TF, fix);
    alt(&l, SBX_ALT_ABOVE, 3000);
    return route(b, SBX_NP_APPROACH, id, SBX_NR_TRANSITION, iaf, way, type, &l);
}

/* Up on the runway's course, then a turn to a fix, and a hold there. */
static void missed(legs *l, double crs, int up, const char *fix, char way, double inbound, int ft)
{
    if (crs >= 0) {
        course(l, SBX_PT_CA, NULL, crs);
        alt(l, SBX_ALT_ABOVE, up);
        flag(l, SBX_NL_MISSED);
    }
    leg(l, SBX_PT_DF, fix);
    turn(l, way);
    alt(l, SBX_ALT_ABOVE, ft);
    if (crs < 0)
        flag(l, SBX_NL_MISSED);
    hold(l, SBX_PT_HM, fix, inbound, 'R', ft);
}

static int fill_ils(sbx_navb *b)
{
    static const struct {
        const char *id, *rwy, *ci, *ff, *iaf[2], *fix; /* fix: of the missed approach */
        char way;
        double inbound;
    } v[] = {
        {"I28L", "28L", "CI28L", "FF28L", {"GERPA", "NOLDA"}, "ROMAG", 'L', 8},
        {"I28R", "28R", "CI28R", "FF28R", {"GERPA", "NOLDA"}, "DB503", 'R', 188},
        {"I10L", "10L", "CI10L", "FF10L", {"DORUN", "FERGU"}, "DB503", 'L', 188},
        {"I10R", "10R", "CI10R", "FF10R", {"DORUN", "FERGU"}, "ROMAG", 'R', 8},
        {"I16", "16", "CI16", "FF16", {"KETUM", "LODNI"}, "ROMAG", 'R', 8},
    };
    legs l;
    size_t i;
    int bad = 0;
    l.n = 0;
    for (i = 0; i < N(v); i++) {
        const rwy *r = runway(v[i].rwy);
        bad |= transition(b, v[i].id, v[i].rwy, 'I', v[i].iaf[0], v[i].ci);
        bad |= transition(b, v[i].id, v[i].rwy, 'I', v[i].iaf[1], v[i].ci);
        leg(&l, SBX_PT_IF, v[i].ci);
        flag(&l, SBX_NL_IF);
        alt(&l, SBX_ALT_ABOVE, 3000);
        course(&l, SBX_PT_CF, v[i].ff, r->course);
        rec(&l, r->loc, sbx_norm360(r->course + 180), 6 + 2 * r->half_nm + 0.16);
        flag(&l, SBX_NL_FAF);
        alt(&l, SBX_ALT_GLIDE, 2200);
        last(&l)->alt2 = slope(6);
        course(&l, SBX_PT_CF, v[i].rwy, r->course);
        rec(&l, r->loc, sbx_norm360(r->course + 180), 2 * r->half_nm + 0.16);
        flag(&l, SBX_NL_MAP | SBX_NL_OVERFLY);
        alt(&l, SBX_ALT_AT, slope(0));
        last(&l)->vangle = -3;
        missed(&l, r->course, 1000, v[i].fix, v[i].way, v[i].inbound, 4000);
        bad |= route(b, SBX_NP_APPROACH, v[i].id, SBX_NR_FINAL, "", v[i].rwy, 'I', &l);
    }
    /* I28L from overhead: out to CI28L, once round the hold there, and in */
    leg(&l, SBX_PT_IF, "XDB");
    flag(&l, SBX_NL_IAF);
    alt(&l, SBX_ALT_ABOVE, 4000);
    leg(&l, SBX_PT_TF, "CI28L");
    alt(&l, SBX_ALT_ABOVE, 3000);
    flag(&l, SBX_NL_OVERFLY);
    hold(&l, SBX_PT_HF, "CI28L", 278, 'L', 3000);
    bad |= route(b, SBX_NP_APPROACH, "I28L", SBX_NR_TRANSITION, "XDB", "28L", 'I', &l);
    return bad;
}

static int fill_rnav(sbx_navb *b)
{
    legs l;
    int bad = 0;
    l.n = 0;
    bad |= transition(b, "R28LZ", "28L", 'R', "GERPA", "CI28L");
    bad |= transition(b, "R28LZ", "28L", 'R', "NOLDA", "CI28L");
    leg(&l, SBX_PT_IF, "CI28L");
    flag(&l, SBX_NL_IF);
    alt(&l, SBX_ALT_ABOVE, 3000);
    leg(&l, SBX_PT_TF, "FF28L");
    flag(&l, SBX_NL_FAF);
    alt(&l, SBX_ALT_ABOVE, slope(6));
    leg(&l, SBX_PT_TF, "28L");
    flag(&l, SBX_NL_MAP | SBX_NL_OVERFLY);
    alt(&l, SBX_ALT_AT, slope(0));
    last(&l)->vangle = -3;
    last(&l)->rnp = 0.3f;
    missed(&l, -1, 0, "ROMAG", 'L', 8, 4000);
    bad |= route(b, SBX_NP_APPROACH, "R28LZ", SBX_NR_FINAL, "", "28L", 'R', &l);

    /* RNP AR: 3.9 miles of arc from DB602 to DB603 */
    leg(&l, SBX_PT_IF, "LODNI");
    flag(&l, SBX_NL_IAF);
    alt(&l, SBX_ALT_ABOVE, 5000);
    most(&l, 210);
    leg(&l, SBX_PT_TF, "DB601");
    alt(&l, SBX_ALT_ABOVE, 4000);
    leg(&l, SBX_PT_TF, "DB602");
    alt(&l, SBX_ALT_ABOVE, 2800);
    most(&l, 180);
    bad |= route(b, SBX_NP_APPROACH, "H16", SBX_NR_TRANSITION, "LODNI", "16", 'H', &l);
    leg(&l, SBX_PT_IF, "DB602");
    flag(&l, SBX_NL_IF);
    alt(&l, SBX_ALT_ABOVE, 2800);
    leg(&l, SBX_PT_RF, "DB603");
    ref_of(&l.v[l.n - 1].center, "DB60C");
    turn(&l, 'R');
    flag(&l, SBX_NL_FAF);
    alt(&l, SBX_ALT_ABOVE, slope(4));
    last(&l)->radius = 2.5f;
    last(&l)->dist = 3.93f;
    last(&l)->vangle = -3;
    last(&l)->rnp = 0.15f;
    leg(&l, SBX_PT_TF, "16");
    flag(&l, SBX_NL_MAP | SBX_NL_OVERFLY);
    alt(&l, SBX_ALT_AT, slope(0));
    last(&l)->vangle = -3;
    last(&l)->rnp = 0.15f;
    missed(&l, -1, 0, "ROMAG", 'R', 8, 4000);
    bad |= route(b, SBX_NP_APPROACH, "H16", SBX_NR_FINAL, "", "16", 'H', &l);
    return bad;
}

/* The final of runway 34, by its localizer or by radial 158 of XDB: 5.7 miles from FF34, 2.7 from SD34. */
static void final_34(legs *l, const char *by)
{
    int vor = strcmp(by, "XDB") == 0;
    leg(l, SBX_PT_IF, "CI34");
    flag(l, SBX_NL_IF);
    alt(l, SBX_ALT_ABOVE, 3000);
    course(l, SBX_PT_CF, "FF34", 338);
    rec(l, by, 158, vor ? 7 : 6.96);
    flag(l, SBX_NL_FAF);
    alt(l, SBX_ALT_ABOVE, 2100);
    course(l, SBX_PT_CF, "SD34", 338);
    rec(l, by, 158, vor ? 4 : 3.96);
    flag(l, SBX_NL_STEP);
    alt(l, SBX_ALT_ABOVE, 1150);
    last(l)->vangle = -3;
    course(l, SBX_PT_CF, "34", 338);
    rec(l, by, 158, vor ? 1.3 : 1.26);
    flag(l, SBX_NL_MAP | SBX_NL_OVERFLY);
    alt(l, SBX_ALT_AT, slope(0));
    last(l)->vangle = -3;
}

static int fill_others_app(sbx_navb *b)
{
    legs l;
    int bad = 0, i;
    l.n = 0;
    final_34(&l, "IXN");
    missed(&l, 338, 1000, "DB503", 'R', 188, 4000);
    bad |= route(b, SBX_NP_APPROACH, "L34", SBX_NR_FINAL, "", "34", 'L', &l);

    /* the 12 mile arc, clockwise from radial 098 and the other way round from 218 */
    for (i = 0; i < 2; i++) {
        const char *iaf = i ? "DB702" : "DB701";
        leg(&l, SBX_PT_IF, iaf);
        flag(&l, SBX_NL_IAF);
        rec(&l, "XDB", i ? 218 : 98, 12);
        alt(&l, SBX_ALT_ABOVE, 4000);
        course(&l, SBX_PT_AF, "CI34", i ? 218 : 98); /* its course: the radial where it begins */
        rec(&l, "XDB", 158, 12);
        turn(&l, i ? 'L' : 'R');
        alt(&l, SBX_ALT_ABOVE, 3000);
        bad |= route(b, SBX_NP_APPROACH, "D34", SBX_NR_TRANSITION, iaf, "34", 'D', &l);
    }
    final_34(&l, "XDB");
    course(&l, SBX_PT_CA, NULL, 338); /* back to XDB, up to 4000 ft in the hold, to CAV */
    alt(&l, SBX_ALT_ABOVE, 1000);
    flag(&l, SBX_NL_MISSED);
    leg(&l, SBX_PT_DF, "XDB");
    turn(&l, 'R');
    hold(&l, SBX_PT_HA, "XDB", 338, 'R', 4000);
    leg(&l, SBX_PT_TF, "CAV");
    alt(&l, SBX_ALT_AT, 5000);
    bad |= route(b, SBX_NP_APPROACH, "D34", SBX_NR_FINAL, "", "34", 'D', &l);

    /* outbound 098 from the beacon, 45 degrees to the right, and back to the left within 10 miles */
    leg(&l, SBX_PT_IF, "XB");
    flag(&l, SBX_NL_IAF);
    alt(&l, SBX_ALT_ABOVE, 3000);
    course(&l, SBX_PT_PI, "XB", 143);
    last(&l)->dist = 10;
    turn(&l, 'L');
    rec(&l, "XB", 98, -1);
    alt(&l, SBX_ALT_ABOVE, 2200);
    bad |= route(b, SBX_NP_APPROACH, "N28L", SBX_NR_TRANSITION, "XB", "28L", 'N', &l);
    course(&l, SBX_PT_CF, "XB", 278);
    rec(&l, "XB", -1, -1);
    flag(&l, SBX_NL_FAF);
    alt(&l, SBX_ALT_ABOVE, slope(4));
    course(&l, SBX_PT_CF, "28L", 278);
    rec(&l, "XB", -1, -1);
    flag(&l, SBX_NL_MAP | SBX_NL_OVERFLY);
    alt(&l, SBX_ALT_AT, slope(0));
    last(&l)->vangle = -3;
    missed(&l, 278, 1000, "XB", 'L', 278, 3000);
    bad |= route(b, SBX_NP_APPROACH, "N28L", SBX_NR_FINAL, "", "28L", 'N', &l);
    return bad;
}

/* Procedures of the other airports: a departure each. */
static int fill_neighbours(sbx_navb *b)
{
    legs l;
    int bad = 0;
    l.n = 0;
    course(&l, SBX_PT_CA, NULL, 268);
    alt(&l, SBX_ALT_ABOVE, 1000);
    leg(&l, SBX_PT_DF, "DK302");
    ref(&l.v[1].fix, "DK302", "XX", "XXDK", SBX_NV_FIX);
    leg(&l, SBX_PT_TF, "LUMIX");
    bad |= sbx_navb_route(b, "XXDK", SBX_NP_SID, "LUMI1A", SBX_NR_COMMON, "27", "", '\0', l.v, l.n);
    ref(&l.v[1].fix, "FA101", "XX", "XXFA", SBX_NV_FIX);
    bad |= sbx_navb_route(b, "XXFA", SBX_NP_SID, "FAFA1A", SBX_NR_COMMON, "28L", "", '\0', l.v, 2);
    return bad;
}

/* ---- holds, minimum altitudes --------------------------------------------------------------- */

static int fill_holds(sbx_navb *b)
{
    static const struct {
        const char *fix;
        char way;
        float inbound, minutes, miles;
        int min, max, kt;
    } v[] = {
        {"KUGAN", 'R', 185, 1, 0, 7000, 14000, 230},
        {"BANOR", 'L', 240, 0, 5, 8000, 14000, 0},
        {"ROMAG", 'R', 8, 1, 0, 4000, 10000, 210},
        {"NOLDA", 'R', 8, 1, 0, 4000, 8000, 210},
        {"XDB", 'R', 338, 1, 0, 4000, 14000, 0},
        {"XDB", 'L', 98, 1, 0, 14000, 24000, 0},
    };
    size_t i;
    int bad = 0, la, lo;
    for (i = 0; i < N(v); i++) {
        sbx_nav_hold h;
        sbx_navb_ref r;
        memset(&h, 0, sizeof h);
        memset(&r, 0, sizeof r);
        ref_of(&r, v[i].fix);
        h.turn = v[i].way;
        h.inbound = v[i].inbound;
        h.minutes = v[i].minutes;
        h.miles = v[i].miles;
        h.min_ft = v[i].min;
        h.max_ft = v[i].max;
        h.kt = v[i].kt;
        bad |= sbx_navb_hold(b, &r, &h);
    }
    for (la = 40; la < 66; la++) /* mountains to the south */
        for (lo = -30; lo < 20; lo++)
            bad |= sbx_navb_mora(b, la, lo, la < 53 ? 4400 : la == 53 ? 3200 : 2100);
    return bad;
}

/* ---- all of it ---------------------------------------------------------------------------------- */

int nav_world_fill(sbx_navb *b)
{
    sbx_navb_cycle(b, "2613", "2026-12-24", "2027-01-20", "made up");
    return fill_points(b) != 0 || fill_others(b) != 0 || fill_airways(b) != 0 || fill_sids(b) != 0 || fill_stars(b) != 0 ||
                   fill_ils(b) != 0 || fill_rnav(b) != 0 || fill_others_app(b) != 0 || fill_neighbours(b) != 0 || fill_holds(b) != 0
               ? -1 : 0;
}

int nav_world_fill_in(sbx_navb *b, const char *region)
{
    int rc;
    country = region;
    rc = nav_world_fill(b);
    country = "XX";
    return rc;
}

static void at_home(void)
{
    country = "XX";
    home = APT;
    home_at.lat = NAV_WORLD_LAT;
    home_at.lon = NAV_WORLD_LON;
    variation = NAV_WORLD_VAR;
}

static void away(void)
{
    home_at = sbx_offset(home_at, NAV_TWIN_BRG, NAV_TWIN_NM);
    country = "XY";
    home = NAV_TWIN;
    variation = NAV_TWIN_VAR;
}

static int fill_twin(sbx_navb *b)
{
    int rc;
    away();
    rc = fill_points(b) != 0 || fill_sids(b) != 0 || fill_stars(b) != 0 || fill_ils(b) != 0 || fill_rnav(b) != 0 || fill_others_app(b) != 0 ? -1 : 0;
    at_home();
    return rc;
}

static const sbx_nav *made(int twin)
{
    sbx_navb *b = sbx_navb_new();
    const sbx_nav *n = NULL;
    sbx_navb_cut cut;
    char err[300];
    memset(&cut, 0, sizeof cut);
    cut.icao = APT;
    if (b != NULL && nav_world_fill(b) == 0 && (!twin || fill_twin(b) == 0) && sbx_navb_make(b, &cut, &n, NULL, TEXT_ENGLISH, err, sizeof err) != 0)
        fprintf(stderr, "nav_world: %s\n", err);
    sbx_navb_free(b);
    return n;
}

const sbx_nav *nav_world(void) { return made(0); }
const sbx_nav *nav_world_twin(void) { return made(1); }

/* ---- on the ground --------------------------------------------------------------------------------- */

static int line(sbx_apt *a, sbx_kind kind, const char *name, const char *name2, const sbx_pt *p, size_t n)
{
    sbx_surface *s = sbx_apt_add(a, kind, name, name2);
    size_t i;
    if (s == NULL)
        return -1;
    s->width_ft = kind == SBX_RUNWAY ? 150 : kind == SBX_TAXIWAY ? 75 : 0;
    for (i = 0; i < n; i++)
        if (sbx_surface_insert(s, i, p[i]) != 0)
            return -1;
    return 0;
}

int nav_world_apt(sbx_apt *a)
{
    static const struct {
        const char *end, *other, *taxiway;
        double side;        /* of the taxiway: magnetic */
    } v[] = {{"10L", "28R", "A", 188}, {"10R", "28L", "B", 8}, {"16", "34", "C", 68}};
    sbx_pt p[2], q[2], t[2];
    size_t i, k;
    char name[8];
    int bad = 0;
    sbx_apt_init(a);
    put(a->icao, sizeof a->icao, home);
    put(a->name, sizeof a->name, "Xandub");
    a->magvar = -variation; /* west positive there */
    a->field_ft = NAV_WORLD_ELEV;
    a->pattern_ft = NAV_WORLD_ELEV + 1500;
    a->unsaid = 0;
    for (i = 0; i < N(v); i++) { /* a taxiway 0.1 miles beside each runway, and one across to it at both ends */
        const rwy *r = runway(v[i].end);
        p[0] = threshold(r);
        p[1] = threshold(runway(v[i].other));
        bad |= line(a, SBX_RUNWAY, v[i].end, v[i].other, p, 2);
        q[0] = go(p[0], v[i].side, 0.1);
        q[1] = go(p[1], v[i].side, 0.1);
        bad |= line(a, SBX_TAXIWAY, v[i].taxiway, "", q, 2);
        for (k = 0; k < 2; k++) {
            t[0] = p[k];
            t[1] = q[k];
            snprintf(name, sizeof name, "%s%u", v[i].taxiway, (unsigned)k + 1u);
            bad |= line(a, SBX_TAXIWAY, name, "", t, 2);
        }
    }
    /* the apron between the parallel runways, and the way there from both */
    t[0] = go(go(arp(), 8, 0.35), 278, 0.5);
    t[1] = go(go(arp(), 188, 0.35), 278, 0.5);
    bad |= line(a, SBX_TAXIWAY, "D", "", t, 2);
    for (i = 0; i < 6; i++) {
        t[0] = go(go(t[1], 8, 0.1 + 0.08 * (double)i), 278, 0.04);
        snprintf(name, sizeof name, "S%u", (unsigned)i + 1u);
        bad |= line(a, SBX_PARKING, name, "", t, 1);
    }
    bad |= sbx_apt_join(a, -1) < 0;
    if (bad)
        sbx_apt_free(a);
    return bad ? -1 : 0;
}

int nav_world_twin_apt(sbx_apt *a)
{
    int rc;
    away();
    rc = nav_world_apt(a);
    at_home();
    return rc;
}

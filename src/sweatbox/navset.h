/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Inside src/sweatbox/nav*.c only: how a set of navigation data (navdata.h) is
 * kept, and what must be true of it, however it was made (navrule.c). PURE.
 *
 * True of every set, from the builder and from a file:
 *   - points are sorted by nav_pt_cmp and all different: names are found by
 *     halving, and each index in the set is one of a point;
 *   - every number is one the file can hold (nav_round...), so that a set that
 *     was written and read again is the same set, on every machine;
 *   - a leg has what its path terminator cannot do without (nav_leg_ok);
 *   - airways are sorted by name, routes by nav_route_cmp, holds by point.
 */
#ifndef OPENFSD_SWEATBOX_NAVSET_H
#define OPENFSD_SWEATBOX_NAVSET_H

#include "sweatbox/navdata.h"

/* The most a set can have, whatever the bytes of a file say: twice the whole world, or more. */
#define NAV_POINTS_MAX 700000u
#define NAV_WAYPTS_MAX 250000u  /* of all airways together */
#define NAV_ROUTES_MAX 400000u
#define NAV_LEGS_MAX 1600000u
#define NAV_HOLDS_MAX 60000u
#define NAV_ROUTE_LEGS_MAX 250u /* of one route */
/* What a command looks through from one end to the other, for each of its words. */
#define NAV_NAMED_MAX 5000u     /* points of one name: a runway's, such as "18", is there for every airport that has one */
#define NAV_AIRWAY_MAX 2000u    /* points of one airway; some 220 pieces */
#define NAV_APT_ROUTES_MAX 4000u /* routes of one airport; some 700 */
#define NAV_PROC_ROUTES_MAX 150u /* of one procedure; some 20 */
#define NAV_PROC_LEGS_MAX 1500u /* legs of all of these; some 150 */
#define NAV_SPACES_MAX 12000u   /* airspaces; the whole world has 10400 */
#define NAV_CORNERS_MAX 400000u /* of all of them; some 280000 */
#define NAV_SPACE_CORNERS_MAX 1000u /* of one; some 650 */

struct sbx_nav {
    int refs;
    sbx_nav_about about;
    sbx_nav_pt *pt;
    size_t npt;
    sbx_nav_awpt *wp;           /* of all airways, one after the other */
    size_t nwp;
    sbx_nav_airway *aw;
    size_t naw;
    sbx_nav_leg *leg;           /* of all routes */
    size_t nleg;
    sbx_nav_route *rt;
    size_t nrt;
    sbx_nav_hold *hold;
    size_t nhold;
    /* minimum altitudes: a window of the globe in square degrees, rows from the
     * south; hundreds of feet */
    int mora_lat, mora_lon, mora_nlat, mora_nlon;
    uint16_t *mora;
    sbx_nav_space *space;
    size_t nspace;
    sbx_pt *corner;             /* of all of them */
    size_t ncorner;
    /* points by square degree (nav_index) */
    uint32_t *cell;             /* npt points, those of one square together */
    uint32_t *key, *first;      /* nkey squares in order (nav_square), and where each begins; nkey + 1 */
    size_t nkey;
};

/* An empty set with one reference, or NULL. sbx_nav_drop frees whatever is in it. */
sbx_nav *nav_new(void);
/* Once pt is there: the squares. 0 or -1 (no memory). */
int nav_index(sbx_nav *n);
void nav_count(sbx_nav *n);     /* once everything is there: the numbers in `about` */
int nav_put(const sbx_nav *n, buf *out); /* sbx_nav_write without its limit: 0, SBX_TOO_LARGE (more than out's) or -1 */
uint32_t nav_square(sbx_pt p);  /* 0 .. 180 * 360 - 1 */

/* ---- order ------------------------------------------------------------------ */

int nav_pt_cmp(const sbx_nav_pt *a, const sbx_nav_pt *b); /* name, kind, region, airport, place */
int nav_route_cmp(const sbx_nav_route *a, const sbx_nav_route *b); /* airport, kind, name, part, transition */
int nav_space_cmp(const sbx_nav_space *a, const sbx_nav_space *b); /* kind, altitudes, corners */
/* The first point with that name (as it is stored), or npt; and the first behind them. */
size_t nav_first(const sbx_nav *n, const char *id);
size_t nav_behind(const sbx_nav *n, const char *id);
uint32_t nav_airport(const sbx_nav *n, const char *icao);  /* SBX_NAV_NONE */
double nav_var(const sbx_nav *n, sbx_pt at); /* the magnetic model's variation, east positive, when the data began */

/* ---- numbers and names -------------------------------------------------------- */

/* Fixed point: how many to one, and back. The builder rounds with these, too. */
#define NAV_PER_DEG 1e7         /* a coordinate: about a centimetre */
#define NAV_PER_CORNER 1e4      /* a coordinate of an airspace's corner: about 11 metres */
#define NAV_PER_ANGLE 100.0     /* courses, bearings, slopes, variation */
#define NAV_PER_FINE 10000.0    /* course and variation of localizers and runways: their sum is the exact true course */
#define NAV_PER_NM 100.0
#define NAV_PER_RADIUS 1000.0
#define NAV_PER_RNP 1000.0
int64_t nav_fixed(double v, double per);    /* the nearest; 0 for a NaN */
static inline double nav_per_angle(int kind) /* of a point's course and variation */
{
    return kind == SBX_NV_LOC || kind == SBX_NV_GLS || kind == SBX_NV_RUNWAY ? NAV_PER_FINE : NAV_PER_ANGLE;
}

/* Capital letters, digits and '-', with the NUL at its end. empty: may it be ""? */
int nav_name_ok(const char *s, int empty);
int nav_text_ok(const char *s);             /* printable ASCII */
/* A runway's name as sets have it: "4L", "RW04L" give "04L". 0, or -1: it is none. */
int nav_runway(const char *s, char out[4]);

int nav_pt_ok(const sbx_nav_pt *p);         /* names, kind, and every number within what is possible */
int nav_leg_ok(const sbx_nav_leg *l);       /* numbers, and what its path terminator needs */
int nav_airway_ok(const sbx_nav_awpt *p, size_t n);
int nav_route_ok(const sbx_nav_route *r);   /* names and kinds, not its legs */
int nav_hold_ok(const sbx_nav_hold *h);
int nav_space_ok(const sbx_nav *n, const sbx_nav_space *a); /* its numbers, corners and airport */
void nav_space_box(sbx_nav_space *a);       /* works out the box around its corners */
/* No more of anything than what is said above. */
int nav_points_ok(const sbx_nav *n);
int nav_airways_ok(const sbx_nav *n);
int nav_routes_ok(const sbx_nav *n);

/* ---- airspaces: navspace.c ------------------------------------------------------ */

/* As they came, the outlines thinned out. */
typedef struct {
    unsigned char kind;
    sbx_navb_level low, high;
    size_t from, n;             /* corners */
} nav_raw_space;
typedef struct {
    nav_raw_space *v;
    size_t n, cap;
    sbx_pt *p;
    size_t np, capp;
    int have;                   /* the source has some, if perhaps none here */
} nav_raw_spaces;
void nav_spaces_free(nav_raw_spaces *v);
/* 0 (one that cannot be is left out), or -1: no memory, or more than any source has. */
int nav_spaces_add(nav_raw_spaces *v, int kind, sbx_navb_level low, sbx_navb_level high, const sbx_pt *p, size_t n);
/* Those near there that a speed limit needs, into a set that has its points and squares: 0, SBX_TOO_LARGE or -1. */
int nav_spaces_cut(const nav_raw_spaces *v, sbx_pt centre, double radius_nm, sbx_nav *n);

/* What a leg of that kind must have. */
enum { NAV_NEED_FIX = 1, NAV_NEED_REC = 2, NAV_NEED_CENTER = 4, NAV_NEED_COURSE = 8, NAV_NEED_DIST = 16,
       NAV_NEED_ALT = 32, NAV_NEED_THETA = 64, NAV_NEED_RHO = 128, NAV_NEED_TURN = 256 };
unsigned nav_leg_needs(int term);
unsigned nav_leg_lacks(const sbx_nav_leg *l);

#endif

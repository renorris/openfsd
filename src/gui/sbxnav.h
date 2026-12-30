/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Navigation data (sweatbox/navdata.h) as the sweatbox's map and panels show
 * it, without anything that draws: which of 20,000 points are worth a symbol at
 * a scale, the airways between them, the procedures of an airport by the names
 * people use, and flight plans in words. PURE: no I/O, no clock. What an
 * aircraft would fly after a command is sbxtry.h.
 *
 * Tests: tests/unit/test_gui_sbxnav.c.
 */
#ifndef OPENFSD_GUI_SBXNAV_H
#define OPENFSD_GUI_SBXNAV_H

#include "client/sweatbox.h"
#include "gui/sbxctl.h"
#include "gui/sbxview.h"
#include "sweatbox/navdata.h"

/* ---- on the map ----------------------------------------------------------------------- */

enum { SBN_FIXES = 1, SBN_NAVAIDS = 2, SBN_AIRWAYS = 4, SBN_PROCS = 8 }; /* the layers */

typedef struct {
    float x, y;              /* on the map's plane, feet */
    uint32_t pt;             /* sbx_nav_point */
    unsigned char kind;      /* SBX_NV_FIX, _VOR, _DME, _NDB */
    unsigned char rank;      /* how much it matters: 0 a navaid or a fix of the airport's procedures, 1 on an airway, 2 en route,
                              * 3 another airport's */
    signed char step;        /* internal: from which scale on it is shown */
} sbn_pt;
typedef struct {
    float x0, y0, x1, y1;
    uint32_t a, b;           /* points */
    uint32_t awy;            /* sbx_nav_airway_at */
    int32_t same;            /* internal: another airway along the same line */
    unsigned char dir;       /* 0 both ways, 1 from a to b only, 2 back only */
} sbn_seg;

typedef struct sbn sbn;
/* What is within SBN_NM of the map's reference is put on its plane, once: the data can be that of the whole world. icao: the
 * session's airport. Keeps a reference to n. NULL: no memory. */
#define SBN_NM 2000.0
sbn *sbn_new(const sbx_nav *n, const char *icao, const sbv_plane *on);
void sbn_free(sbn *s);
/* That plane, by its reference. When the map has another one by now, ask with a view of this one, and put what comes of it on the map
 * by where it is (sbx_nav_point). */
const sbv_plane *sbn_plane(const sbn *s);
const sbx_nav *sbn_data(const sbn *s);

/* The points to draw in a view: never closer to each other than SBN_APART units, the ones that matter more first, and always
 * the same ones at the same scale, however the map is moved. Coming closer only adds some. The list is good until the next call. */
#define SBN_APART 30.0
size_t sbn_points(sbn *s, const sbv_view *v, unsigned layers, const sbn_pt *const **out);
/* The one of those nearest to a place in the window, within so many units; NULL: none. */
const sbn_pt *sbn_at(const sbn *s, const sbv_view *v, double x, double y, double within);
/* The pieces of airways in a view, one for each line whatever the number of airways on it. */
size_t sbn_airways(sbn *s, const sbv_view *v, const sbn_seg *const **out);
void sbn_seg_name(const sbn *s, const sbn_seg *g, char *out, size_t cap); /* "L975 UL975" */

/* ---- an airport's procedures ------------------------------------------------------------ */

typedef struct {
    char id[8];              /* "LUMI2R", "I28L": what a command takes */
    char name[24];           /* "LUMI2R", "ILS 28L", "RNAV Z 28L" */
    char rwy[4];             /* an approach's runway, "": to the airport */
    char type;               /* an approach's */
} sbn_proc;
/* All of a kind (SBX_NP_*), each once, by name; the approaches with the most exact ones first. rwy: only those that serve this
 * runway; "": all. */
size_t sbn_procs(const sbx_nav *n, const char *apt, int kind, const char *rwy, sbn_proc *out, size_t cap);
/* Where one can be begun (a STAR, an approach) or left (a SID): names of its transitions. */
size_t sbn_transitions(const sbx_nav *n, const char *apt, int kind, const char *id, char out[][8], size_t cap);
/* The runway ends that have an approach, "28L" ..., and "" last if there are some to the airport only. */
size_t sbn_app_runways(const sbx_nav *n, const char *apt, char out[][4], size_t cap);
/* A part of a procedure as a line through its fixes, arcs round: to look at, not as an aircraft flies it. missed: of a FINAL
 * the missed approach, else what is before it. */
size_t sbn_trace(const sbx_nav *n, const sbx_nav_route *r, int missed, sbx_pt *out, size_t cap);
/* The final approach courses: from each threshold of the airport with an approach, `nm` out. */
typedef struct {
    char rwy[4];
    sbx_pt from, to;         /* the threshold, and out there */
} sbn_final;
size_t sbn_finals(const sbx_nav *n, const char *apt, double nm, sbn_final *out, size_t cap);

/* ---- flight plans ------------------------------------------------------------------------ */

/* The symbols of a chart (sbxsign.h draws them). */
enum { SBN_SIGN_NONE = 0, SBN_SIGN_WAYPOINT, SBN_SIGN_FLYOVER, SBN_SIGN_FIX, SBN_SIGN_VOR, SBN_SIGN_VORDME, SBN_SIGN_DME, SBN_SIGN_NDB, SBN_SIGN_FAF,
       SBN_SIGN_RUNWAY, SBN_SIGN_HOLD_RIGHT, SBN_SIGN_HOLD_LEFT, SBN_SIGN_ARROW /* the way a line goes */, SBN_SIGN_DOT, SBN_SIGN_END /* of a way */ };
int sbn_sign_of(const sbx_nav_pt *p);        /* a point of the layers */
int sbn_leg_sign(const sbx_nav *n, const v2_sbx_leg *l); /* where a leg ends; n: NULL, then a navaid is not known to be one */
int sbn_hold_sign(const sbx_nav *n, const v2_sbx_leg *l); /* the racetrack of a hold: to the right, unless the data has it to the left */

/* The limits of a leg as charts write them: a line under a number is "at or above", over it "at or below", both "exactly";
 * "between" is two numbers. Flight levels above the transition altitude. */
enum { SBN_OVER = 1, SBN_UNDER = 2 };
typedef struct {
    int n;                   /* altitudes: 0, 1 or 2, the upper one first */
    char alt[2][8];          /* "7000", "FL130" */
    unsigned char bar[2];    /* SBN_OVER | SBN_UNDER */
    char spd[12];            /* "250K", "" none */
} sbn_chart;
/* Does nothing lead on from this leg? Behind a gap, or on a heading until something else is said. */
int sbn_vectors(const v2_sbx_leg *l);
void sbn_chart_of(const v2_sbx_leg *l, int trans_ft, sbn_chart *out);
int sbn_trans_ft(const sbx_nav *n, const char *apt); /* an airport's transition altitude; 18000 where nothing says it */

/* Where each leg of a plan ends on the line that is flown: the number of the piece of the line, and how far along that. < 0: the
 * line does not lead there. The legs come in their order along it. off: feet from the line that are too many; three times that at a corner
 * that is cut, where the line goes on to a later leg. */
void sbn_ends(const sbv_xy *line, size_t n, const sbv_xy *fix, size_t nfix, double off, double *end);
/* A hold ends where the line comes to its fix for the last time, before the leg behind it ends at `to`. It is over the fix at
 * `from`, and does not come back: from. */
double sbn_round(const sbv_xy *line, size_t n, double from, double to, sbv_xy fix, double off);
sbv_xy sbn_on(const sbv_xy *line, size_t n, double at);  /* the place there */
/* Does the line go on along the missed approach? Then that is flown, though the next leg may still be the runway: when it lands, the
 * line ends there. fix: where each leg of the plan is, on the line's plane. */
int sbn_goes_around(const v2_sbx_fms *f, const sbv_xy *line, size_t n, const sbv_xy *fix);
/* It has a flight plan, but not one that leads it now: it is on a heading, or direct to somewhere. An aircraft that lands at the
 * airport of its plan (icao: the session's) follows it still. */
int sbn_off(const v2_sbx_aircraft *a, const v2_sbx_fms *f, const char *icao);
int sbn_lands(const v2_sbx_aircraft *a, const v2_sbx_fms *f, const char *icao);
/* The first leg that is not to come: it was told to fly to a fix and no further, and what the plan had after that is only kept for
 * "on course". The number of legs: there is none. */
size_t sbn_over(const v2_sbx_fms *f);
/* The hold that is ahead in its plan at that fix ("": at any), or that it is in: its leg, < 0 none. around: it flies the missed approach,
 * else the holds of that do not count. *first: no other one comes before it, so `xhold` alone means it. */
int sbn_hold(const v2_sbx_fms *f, int around, const char *fix, int *first);
/* The part of a line between two such places: at most cap points. */
size_t sbn_cut(const sbv_xy *line, size_t n, double from, double to, sbv_xy *out, size_t cap);
double sbn_ahead(const sbv_xy *line, size_t n, double from, double feet); /* the place so much farther along it */
/* The top of descent of an aircraft on the line that it flies. end: where each leg of its plan ends on that (sbn_ends), from: where it
 * is itself. < 0: it has none ahead, or the line does not lead there. */
double sbn_top(const v2_sbx_aircraft *a, const v2_sbx_fms *f, const sbv_xy *line, size_t n, const double *end, double from);
/* The stretches of line a where line b goes too, the same way and not farther than `off` from it: places on a, in their order; at
 * most cap of them. Short ones are left out: two lines that only cross have none. */
typedef struct {
    double from, to;
} sbn_span;
size_t sbn_same(const sbv_xy *a, size_t na, const sbv_xy *b, size_t nb, double off, sbn_span *out, size_t cap);
int sbn_in(const sbn_span *s, size_t n, double at); /* is this place in one of them? */
/* The way to the end of a leg of an approach that the line does not lead to yet, from the end of the leg before it: straight,
 * or the arc that the data has. The points behind `from`. */
size_t sbn_leg_path(const sbx_nav *n, const char *apt, const char *app, sbx_pt from, const v2_sbx_leg *l, sbx_pt *out, size_t cap);

/* Is the end of a leg a point that a command can name? */
int sbn_named(const v2_sbx_leg *l);
/* The words of a filed route that are neither in the data nor in the plan f (NULL: it has none): fixes, airways and
 * procedures that the aircraft cannot fly to. Speeds, levels, coordinates and airports are none of them. */
size_t sbn_unknown(const sbx_nav *n, const char *route, const char *dep, const char *arr, const v2_sbx_fms *f, char out[][12], size_t cap);

/* ---- the command line ---------------------------------------------------------------------- */

enum { SBN_NO = 0, SBN_FIX /* a fix comes next in the line */, SBN_ROUTE /* or one more of several */ };
int sbn_wants(const sct_hint *h);
/* Is it a command that takes a fix next, as a button writes it ("dct ", "hfix ")? */
int sbn_begins(const char *line);
/* Is this a command about the way an aircraft flies, so that the map can show what comes of it? */
int sbn_shows(const sct_hint *h);
/* The line with that name in place of the word at the cursor, a blank behind it. 0, or -1: it does not fit. */
int sbn_fill(const char *line, const sct_hint *h, const char *name, char *out, size_t cap);
/* The name in small letters, as commands are written. */
void sbn_low(const char *z, char *out, size_t cap);

#endif

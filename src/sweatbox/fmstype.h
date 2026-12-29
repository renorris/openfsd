/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Inside src/sweatbox/ only: flight plans and what an aircraft keeps while it flies
 * one, as data. What is done with them is in fms.h. */
#ifndef OPENFSD_SWEATBOX_FMSTYPE_H
#define OPENFSD_SWEATBOX_FMSTYPE_H

#include "sweatbox/navdata.h"

/* Things that never change once they are made are shared by the state and the
 * past ones: counted. */
typedef struct {
    int refs;
    int past;                /* how many of them are states put away */
} shared;

/* ---- a plan ------------------------------------------------------------------- */

#define FMS_LEGS_MAX 250u

enum { FSEC_ENROUTE = 0, FSEC_SID, FSEC_STAR, FSEC_APPROACH, FSEC_MISSED, FSEC_COUNT }; /* what a leg is part of */

enum { FPUT_HERE = 1,        /* fleg.put: a hold, a heading, an arc or a place instead of the plan. "On course" takes it out again */
       FPUT_OVER = 2,        /* and the fix before it was one to fly by */
       FPUT_PLACE = 4,       /* a place in front of the plan */
       FPUT_ALL = 7 };

enum { FGAP_NONE = 0,
       FGAP_UNKNOWN,         /* no: nobody has said how it goes on. It holds there, or flies on, and says so */
       FGAP_TOLD };          /* no: the operator wants nothing behind it. On its heading */

typedef struct {
    sbx_nav_leg d;           /* as published, or made up; its indexes are not used: */
    sbx_nav_pt fix, rec, center; /* copies of the points (id "" and kind 0: none), so that a plan needs no data to be flown */
    unsigned char sec;       /* FSEC_* */
    unsigned char gap;       /* FGAP_*: does anything lead from its end to the next one? */
    char via[8];             /* the procedure or airway it came with, "UL975" */
    float crs_true;          /* its course, true, worked out with the variation that belongs to it; < 0 none */
    unsigned char put;       /* FPUT_* */
    unsigned char told_alt, told_spd; /* its limits are the operator's, not the published ones */
    /* worked out by fplan_finish: */
    unsigned char on_line;   /* its line leads through the end of the leg before it: the turn there can be flown by */
    float nm;                /* how long it is; about, for one that does not end at a place */
    float bend;              /* degrees of the turn from the leg before it */
    float begins, ends;      /* its true course where it begins and at its fix; < 0: it has no line */
    float fit;               /* miles: the largest turn that both its ends have room for, 0 any */
} fleg;

typedef struct {
    shared by;
    uint32_t no;             /* another one for each */
    fleg *v;
    size_t n;
    char dep[5], arr[5];
    char sid[8], sid_trans[6], star[8], star_trans[6];
    char app[8], app_trans[6]; /* the approach in it, "" none */
    char rwy_dep[4], rwy_arr[4];
    char app_type;           /* sbx_nav_route.type */
    sbx_nav_pt rwy;          /* the runway the approach leads to; id "" not known */
    sbx_nav_pt there;        /* the airport arr, kind 0: the data does not have it */
    float var;               /* the variation for courses that have none of their own, east positive */
    size_t app_at, missed_at; /* the first leg of the approach and of the missed approach; n: none */
    /* worked out by fplan_finish: */
    size_t faf, map;         /* where the final begins and ends, legs; n: none */
    float to_rwy;            /* miles from the end of leg map to the threshold */
} fplan;

/* sbx_ac.lnav and .vnav. All zero: it flies as it is told, without a plan. */
enum { LNAV_OFF = 0,         /* heading, or what the older NAV_* say */
       LNAV_ON,              /* along the plan */
       LNAV_JOIN,            /* on a heading, until it meets a course or the localizer: then ON */
       LNAV_HOLD };          /* along the plan, in a hold */
enum { VNAV_OFF = 0,         /* the altitude it was told */
       VNAV_VIA,             /* climbs or descends via the procedure, with its altitudes */
       VNAV_CROSS,           /* the altitude it was told, but in time for what the operator said about fixes */
       VNAV_GLIDE };         /* down an approach: its altitudes, then its glide slope */

/* ---- a path (fmspath.c) --------------------------------------------------------- */

typedef struct {             /* a piece of it: a part of a great circle, or a turn round a centre */
    sbx_pt p;                /* where it begins; of a turn: its centre */
    double h;                /* the true course there; of a turn: from the centre to where it begins */
    double len;              /* feet */
    double r;                /* feet; 0: straight */
    int dir;                 /* 1 right, -1 left, 0 straight */
} fseg;

#define FSEG_MAX 10
enum { FEND_PATH = 0,        /* at the end of its last piece */
       FEND_ALT,             /* when it is at `alt` */
       FEND_NEVER };         /* the operator ends it */
typedef struct {
    fseg v[FSEG_MAX];
    int n;
    int end;                 /* FEND_*. Not FEND_PATH: it flies on along the last piece, however long that is */
    int skip;                /* it cannot be flown from there: on to the next one */
    int before;              /* of a hold: only the way to its fix, the hold itself comes then */
    double alt;
} fway;

typedef struct {
    sbx_pt p;
    double h;                /* true */
} gpose;

/* ---- what changes while it is flown: in struct ac -------------------------------- */

enum { FHOW_PLAN = 0,        /* as published */
       FHOW_DIRECT,          /* from here straight to its fix */
       FHOW_COURSE,          /* onto a course to its fix */
       FHOW_LEFT, FHOW_RIGHT, /* straight to its fix with a turn that way round */
       FHOW_COUNT };
enum { FALT_NORMAL = 0, FALT_FAST, FALT_SLOW };
enum { FFILED_NO = 0, FFILED_UP, FFILED_DOWN };
enum { FSPD_EXACT = 0, FSPD_LEAST /* or greater */, FSPD_MOST /* or less */, FSPD_SLOWEST, FSPD_FASTEST, FSPD_FINAL, FSPD_COUNT };
enum { FTOLD_ESTABLISHED = 1, FTOLD_WAITS = 2, FTOLD_JOIN = 4, FTOLD_MISSED = 8, FTOLD_NO_RUNWAY = 16,
       FTOLD_MISSING = 32 /* what the data does not have */, FTOLD_HOLDS = 64 /* why it holds: not again that it does */, FTOLD_ALL = 127 };

typedef struct {
    int leg;                 /* the leg it flies, or would go on with; plan->n: the plan is over */
    int how;                 /* FHOW_* */
    double crs;              /* FHOW_COURSE: true, at the fix */
    fway way;                /* the path of that leg from where it began to fly it */
    int seg;                 /* the piece it is on */
    double s;                /* feet along that */
    double off_s;            /* seconds since it is far from its path */
    int put;                 /* the leg somebody put in last (its index + 1): the next word goes on from there. 0 none */
    int put_n;               /* so many legs were put in, up to that one, and nobody has said where the plan goes on behind them: */
    int chosen;              /* it was chosen among the legs from this one on (its index + 1). 0: it was said */
    int join;                /* keeps its heading until it meets the line of leg `leg` */
    double wait_s;           /* seconds it has waited for vectors */
    int loose;               /* its plan has ended by itself, and it flies on, or circles there */
    /* holds */
    int hold_n;              /* times round since it came to the hold */
    int hold_out;            /* leave it at the next chance: 1, and 2 when it is on its way to that */
    uint32_t efc_ms;         /* leave it by itself then, 0: no */
    double over_ft;          /* still to fly in the turn past the last fix before it is beside it: its limits hold until then */
    double offset_ft;        /* beside the route, right positive */
    double off_now;          /* so far beside it already */
    /* altitude */
    int vnav;                /* VNAV_* */
    double level;            /* on the way down: what it keeps until it has to go lower */
    double goal;             /* the altitude it goes to now */
    double top;              /* the top altitude of its departure, when it climbs to that by itself (fmstop.c); 0: it was told one */
    int given;               /* ac.hold_alt was told just now: it has not flown since. Not saved */
    int filed;               /* FFILED_*: altitudes and speeds are its own, up to the filed level and down in time */
    int alt_how;             /* FALT_* */
    double rate;             /* feet a minute told, 0: its usual one */
    int unable;              /* up to this leg (its index + 1) it has said what it cannot do */
    /* speed; ac.hold_kt is the number */
    int spd_kind;            /* FSPD_* */
    int spd_leg;             /* until that leg is flown (index + 1), 0: until told */
    double spd_nm;           /* until that many miles from the runway, 0 */
    double mach;             /* 0: none */
    double limit;            /* the published limit behind it that still holds, knots, 0 none */
    int no_limits;           /* published speeds do not count */
    /* the approach */
    int cleared;             /* 0 only expected, 1 for the approach, 2 for the localizer alone */
    int told;                /* bits FTOLD_* */
    double tan_gp;           /* the slope of its final, 0: the usual 3 degrees. Also while pattern.c flies it */
    int circle;              /* lands on another runway than the approach leads to: surface + 1, 0 no */
    int circle_end;
    int around;              /* it flies the missed approach */
} fmsstate;

#endif

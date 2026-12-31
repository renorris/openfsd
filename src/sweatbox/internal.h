/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Inside the simulation (sim.h). Not for other modules.
 *
 *   dubins.c   turns of a given radius on the flat map of the airport
 *   net.c      where surfaces meet, and the way a taxi instruction means
 *   route.c    from the words of a taxi instruction to corners: which taxiways
 *   way.c      the line an aircraft drives along: turns, speeds, holds, pushback
 *   ground.c   driving: taxi, spacing, takeoff roll, landing roll, exits
 *   airspeed.c the wind an aircraft is in: airspeed, ground speed, heading and track
 *   fly.c      flying: headings, altitudes, speeds, helicopters
 *   pattern.c  legs, entries, final, landing, going around
 *   law.c      keeps everybody in the air to the legal speeds: speedlaw.h
 *   fms*.c     flying by a flight plan and navigation data: fms.h
 *   obey.c     the commands; obeynav.c those of navigation and approaches; prefix.c the airport in front of a place: obey.h
 *   simclear.c the IFR clearance: the command `clr`, and what it means for the climb
 *   gen.c      new aircraft: add, arrivals, departures, scenarios
 *   save.c     a session as text
 *   field.c    an airport, made ready; those that a simulation has, and which one an aircraft belongs to: `s->f`
 *   sim.c      the step, the rewind ring, what others read
 *
 * State is plain data: struct ac and struct state are copied whole for the
 * rewind ring. The only pointers in them are to things that never change
 * once made (ways, scenario entries); those are counted.
 *
 * Units inside: feet, seconds, degrees true (0 north, clockwise), knots for
 * speeds that a pilot would read off, feet above sea level for altitudes.
 */
#ifndef OPENFSD_SWEATBOX_INTERNAL_H
#define OPENFSD_SWEATBOX_INTERNAL_H

#include "sweatbox/cmd.h"
#include "sweatbox/fmstype.h"
#include "sweatbox/geom.h"
#include "sweatbox/native.h"
#include "sweatbox/sim.h"
#include "sweatbox/speedlaw.h"
#include "sweatbox/text.h"
#include "sweatbox/wind.h"

#define DT ((double)SBX_STEP_MS / 1000.0)
#define PI 3.14159265358979323846
#define RAD (PI / 180.0)
#define NM_FT 6076.1155
#define KT 1.6878099      /* ft/s in a knot */
#define G_FT 32.174

/* ---- dubins.c ------------------------------------------------------------- */

typedef sbx_xy xy;        /* feet east and north of the middle of the airport: geom.h */

typedef struct {
    xy p;
    double h;             /* true heading */
} pose;

xy xy_dir(double h);                      /* one foot in that direction */
xy xy_go(xy p, double h, double ft);
double xy_bearing(xy a, xy b);
double clampd(double v, double lo, double hi);
/* Nearest place on a-b: distance, and how far along it (0..1). */
double seg_dist(xy p, xy a, xy b, double *t);
int seg_cross(xy a, xy b, xy c, xy d, double *t); /* a-b meets c-d at a + t (b - a) */

/* Arc, straight, arc: the shortest way between two poses for something that
 * cannot turn tighter than r. There always is one. */
typedef struct {
    pose from;
    double r;
    int d1, d2;           /* 1 right, -1 left */
    double a1, len, a2;   /* degrees, feet, degrees */
    double total;         /* feet */
} dubins;
void dubins_plan(pose a, pose b, double r, dubins *out);
pose dubins_at(const dubins *d, double s);

/* ---- net.c ---------------------------------------------------------------- */

typedef struct {
    uint32_t to;          /* a point of another surface */
    double ft;
} net_link;

/* A way off the runway: where it leaves, how fast it can. */
#define EXITS_MAX 64
typedef struct {
    uint32_t point;
    int step, surf;
    int side;             /* SBX_TURNOFF_* */
    double u;             /* where the taxiway meets the runway */
    double v;             /* ft/s in the turn */
    double lead;          /* feet before `u` where the turn begins */
    double turn;          /* degrees */
    double over;          /* the taxiway leads onto another runway so many feet from the middle of this one, or 1e9: it does not soon */
} rw_exit;

typedef struct {          /* a runway as it is driven and flown */
    int surf;
    xy a, b;
    double course;        /* from a to b */
    double len, half;     /* half its width */
    double disp[2];
    rw_exit *exit[2];     /* by direction, in order along it */
    size_t nexit[2];
} net_rwy;

typedef struct {
    double x0, y0, x1, y1;
    unsigned kinds;       /* bit: sbx_kind */
} net_box;

typedef struct {
    const sbx_apt *apt;   /* not owned */
    sbx_plane pl;         /* the flat map */
    size_t np;
    xy *p;                /* the points of all surfaces, one after the other */
    int *surf;            /* whose each is */
    float *dir;           /* the direction from each to the next one of its surface */
    size_t *first;        /* ns + 1: where each surface's begin */
    int *head;            /* the first part of the same taxiway */
    uint32_t *hpos;       /* each point's number among those of the whole taxiway */
    uint32_t *hcount;     /* by first part: how many points it has in all */
    size_t *lat;          /* np + 1: where each point's links begin */
    net_link *link;
    int *hold_rw;         /* a hold line for a runway: which one, else -1 */
    size_t nhold;         /* how many of those */
    uint32_t *piece;      /* the pieces of the surfaces by their first point, neighbours together */
    uint32_t npiece;
    net_box *pbox;        /* the box around each */
    net_box *box;         /* a tree of boxes over them */
    net_box *hbox;        /* by first part: around the whole taxiway */
    net_rwy *rw;
    size_t nrw;
} net;

/* More than any airport has. What aircraft do costs time that grows with these. */
#define NET_POINTS_MAX 20000u
#define NET_LINKS_MAX 20000u
enum { NET_NO_MEMORY = -1, NET_TOO_MUCH = -2 };
int net_make(net *g, const sbx_apt *a);   /* 0 or NET_*; the airport must outlive it */
const char *net_error(int rc, text_lang lang);
void net_free(net *g);
const net_rwy *net_runway(const net *g, int surf); /* NULL: not a runway */

/* The pieces of surfaces (each by its first point p; a surface with one point is
 * a piece too) whose box comes within reach of the box around a and b:
 *     net_look(&it, a, b, reach, NET_WAYS, &work);
 *     while (net_next(g, &it, &p)) ...
 * net_closer narrows it down to what is within reach of p while it runs. work is
 * counted down by one for everything looked at, and the end comes when it is
 * used up (< 0 then). NULL: no limit. */
typedef struct {
    uint32_t k, lo, hi;
} net_node;
typedef struct {
    double x0, y0, x1, y1;
    unsigned kinds;
    int head;             /* only those of this taxiway or runway, or -1 */
    long *work;
    int n;
    uint32_t at, end;
    net_node todo[34];
} net_iter;
#define NET_WAYS ((1u << SBX_RUNWAY) | (1u << SBX_TAXIWAY))
void net_look(net_iter *it, xy a, xy b, double reach, unsigned kinds, long *work);
void net_look_at(const net *g, net_iter *it, int head, xy a, xy b, double reach, long *work); /* of one runway or taxiway */
void net_closer(net_iter *it, xy p, double reach);
int net_next(const net *g, net_iter *it, uint32_t *p);

/* One direction of a runway. */
typedef struct {
    int surf, end;
    xy o;                 /* where the pavement begins */
    double course, len, thr, half;
} rwview;
int rw_view(const net *g, int surf, int end, rwview *v); /* 0 or -1 */
int rw_find(const net *g, const char *name, rwview *v);  /* by the end's name: 0 or -1 */
double rw_u(const rwview *v, xy p);       /* feet along it from the beginning of the pavement */
double rw_w(const rwview *v, xy p);       /* feet to the right of the centreline */
xy rw_at(const rwview *v, double u, double w);
const char *rw_name(const net *g, int surf, int end);

/* ---- way.c ---------------------------------------------------------------- */

typedef struct {
    xy p;
    double h;             /* where the nose points */
    double s;             /* feet from the start */
    double v;             /* fastest from here to the next point, ft/s */
    double e;             /* fastest at this point, slowing down for what comes in it */
    int surf;             /* from here on, or -1 */
} waypt;

enum { H_ASKED = 1, H_DEPARTURE = 2, H_CLEAR = 4, H_LET = 8 /* it may cross there, as the instruction itself says */,
       H_ENDS = 16 /* the way off a runway ends on that one: only a route leads over it */,
       H_NAMED = 32 /* the operator said which end: that is its name. Else a runway has that of its end in use, inuse.c */ };
typedef struct {
    double s;             /* stop here... */
    double at;            /* ...because of what is there */
    int surf;             /* first part, or -1 for H_CLEAR */
    unsigned char flags;
    char name[SBX_NAME_MAX + 1]; /* as the operator said it */
} wayhold;

/* What a way was made from. Making it again gives the same way, so that a
 * saved session has only this. */
enum { W_TAXI = 1, W_EXIT = 2, W_PUSH = 3 };
typedef struct {
    int kind;
    pose from;            /* route.c, W_PUSH: turned round, so that it goes tail first as others taxi */
    double v;             /* ft/s now */
    int surf;             /* on, or -1 */
    int parked;           /* may be pushed back */
    int any_heading;      /* a route by itself: it has no aircraft */
    int strict;           /* every name has to meet the next one: nothing is found between them */
    int rw_surf, rw_end;  /* the runway it has landed on and is leaving, or -1 */
    uint32_t point;       /* W_EXIT: the taxiway's point where it leaves the runway */
    int step;             /* ...and which way along the taxiway from there: 1 or -1 */
    uint64_t ends;        /* the end of each runway that is in use: rw_used. Only for what is said about it; not saved */
    char type[8];
    char path[SBX_LINE_MAX + 1]; /* W_TAXI: "A B 27 CROSS 16 HS 33L"; W_PUSH: "F 270", "A B FACING EAST", "" */
} wayreq;

typedef struct {
    shared by;
    uint32_t no;          /* another one for each that somebody drives along */
    wayreq req;
    waypt *p;
    size_t n, room;
    double len;
    double back;          /* the first part of it, tail first */
    wayhold hold[SBX_MAX_HOLDS + 1];
    unsigned nhold;
    int dep_surf, dep_end; /* the departure runway, or -1 */
    int park;             /* the parking space it ends on, or -1 */
    double s_off;         /* W_EXIT: where it begins to leave the runway */
    int loose;            /* W_TAXI: it was not told how to get from where it is to the first name */
    char todo[96];        /* what it was told, for people: worked out again after loading, like note */
    char place[SBX_NAME_MAX + 2], via[200]; /* W_TAXI: where to and which way, as todo says it */
    char note[300];       /* something the operator should know, "" */
    long *work;           /* while it is made: how much more may be looked at */
} way;

/* ---- route.c -------------------------------------------------------------- */

/* A step: one of sbx_kind or STEP_POINT. */
#define STEP_POINT 100
typedef struct {
    int kind, surf, end;  /* surf: the first part; -1 for a point */
    char name[SBX_NAME_MAX + 1];
    xy at;                /* STEP_POINT */
} rstep;

typedef struct {
    rstep st[SBX_TAXI_MAX_STEPS + 2];
    unsigned n;
    rstep hs[SBX_MAX_HOLDS]; /* what to hold short of, besides every runway on the way */
    unsigned nhs;
    int cross[SBX_MAX_HOLDS]; /* the runways that it may cross, in that order: surfaces */
    unsigned ncross;
    double nose;          /* W_PUSH: which way it faces in the end, true, or -1: as it likes */
} rwords;
int route_words(const net *g, const char *path, rwords *out, text_lang lang, char *err, size_t cap);
int route_holds(const net *g, const char *names, rwords *out, text_lang lang, char *err, size_t cap); /* only what is behind HS */

/* What `push` was told: tail first over these taxiways and points, and then forward over those. The last step of either
 * may be a stand: beside it, on the taxiway. */
typedef struct {
    rwords back, fwd;
} pushwords;
int push_words(const net *g, const char *path, pushwords *out, text_lang lang, char *err, size_t cap);

/* Errors of a list that grows. */
enum { LIST_NO_MEMORY = 1, LIST_TOO_LONG };

typedef struct {
    xy p;
    int surf;             /* from here on, or -1 */
} rcorner;

typedef struct {
    rcorner *v;
    size_t n, cap;
    int err;              /* LIST_* */
} corners;
void corner_add(corners *c, xy p, int surf);
/* Where two surfaces meet that were not drawn to the same point: the corner their lines make, when there is one. */
xy surfaces_meet(const xy *before, xy i, xy j, const xy *after);

#define ROUTE_VIA_MAX 40u
#define VIA_RUNWAY '\1'
typedef struct {
    corners c;
    int straight;         /* from one stand to the next: no pavement between */
    int led;              /* it ends where the line begins that leads into the stand, or a little before that: */
    xy lead;              /* there */
    int by_points;        /* it begins with a point, and this is the first one */
    xy first;
    unsigned npoint;
    int loose;            /* the first name is not where it is: it found how to get there */
    char via[ROUTE_VIA_MAX][SBX_NAME_MAX + 1]; /* what it takes, as people read it; "" points; VIA_RUNWAY and a runway's first name */
    unsigned nvia;
    char gap[2][SBX_NAME_MAX + 1]; /* two names that do not meet, although one was said after the other; "" none */
} taxiroute;
/* The corners of the way that the words mean, from where the aircraft is. 0, or -1 with the reason in err. With work used up (< 0): 0, and
 * nothing is found. c.err says that there was no memory, or too many corners. */
int route_find(const net *g, const wayreq *r, rwords *w, taxiroute *o, long *work, text_lang lang, char *err, size_t cap);
void route_free(taxiroute *o);
int route_meet(const net *g, int a, int b, long *work); /* do these two meet? First parts */
/* From p on along the taxiway whose first part is head, more or less in direction h, for ft feet, and straight on where it
 * ends on another one: adds the corners after p. It keeps away from runways. How many feet it came. */
double route_on(const net *g, int head, xy p, double h, double ft, corners *c, long *work);
int route_out_of(const net *g, xy p, double h, long *work); /* the taxiway that the line behind that stand leads to, or -1 */
#define PUSH_TURN 1.3         /* a pushback turns in circles so much wider than a taxiing aircraft */
double push_past(const sbx_type *t, double turn); /* feet beyond a junction, to stand straight again after a turn of so many degrees */

#define SAME_STAND_FT 65.0    /* two stands that are closer together are one place with two names */
#define OVER_STAND_FT 50.0    /* so near to the middle of a stand is over it */

#define WAY_WORK_MAX 300000L /* most things looked at for one way, about 2 ms: at the largest airports it needs a third */
way *way_plan(const net *g, const wayreq *r, long *work, text_lang lang, char *err, size_t cap); /* counts *work down */
/* What `taxi` was told, in the words that people use, as the path of a wayreq (W_TAXI), for an aircraft that is where r says: "28l via b"
 * and "28l b" become "B 28L", unless it is on that runway or right at it. 0; or -1: it can mean both, and err asks. */
int way_read(const net *g, const wayreq *r, const char *said, char out[SBX_LINE_MAX + 1], long *work, text_lang lang, char *err, size_t cap);
int way_on(const net *g, int head, xy p); /* is that place on that runway or taxiway? */
size_t way_bytes(const way *w);
int way_in_time(const way *w);
/* That part of a, and then b (NULL: nothing). Only to be looked at. NULL: no memory. */
way *way_join(const way *a, double from, double to, const way *b);
way *way_keep(way *w);
void way_drop(way *w);
void way_todo(const net *g, uint64_t ends, const way *w, unsigned held, text_lang l, char *out, size_t cap); /* held: the holds that still stop it, a bit each */
/* Where it is at s. *i: remembers the place, start with 0. */
xy way_xy(const way *w, double s, size_t *i);          /* where: the same as way_at, and quicker */
void way_at(const way *w, double s, size_t *i, waypt *out);

/* How far noses stay from the middle of a runway or taxiway. */
#define HOLD_RUNWAY_FT 200.0
double hold_taxiway_ft(const sbx_type *t);
double turn_radius_ft(const sbx_type *t); /* tightest on the ground */
#define TAXI_SLOW_FT 2.2  /* ft/s2: how taxiing aircraft slow down */
#define TAXI_SIDE_FT 3.0  /* ft/s2 sideways in turns */
#define TURN_MOST 25.0    /* degrees a second: the fastest the nose of any aircraft comes round on the ground */
double corner_radius(double turn_deg, double cut_ft);

/* The ways off a runway in that direction, in order; how many. */
size_t net_exits(const net *g, const rwview *rv, const rw_exit **out);

/* ---- aircraft ------------------------------------------------------------- */

enum { NAV_HEADING = 0, NAV_LEG, NAV_PATH, NAV_DIRECT, NAV_SPOT, NAV_LIFT, NAV_FMS /* along its plan */ };
enum { MAN_NONE = 0, MAN_360, MAN_ORBIT, MAN_S };

#define PASS_MAX 4

typedef struct {
    uint32_t line, ms;    /* sbx_sim.lines + 1, and when; 0: never. Not saved */
} said_at;

/* What the law says where an aircraft is, and on its way: law.c. */
typedef struct {
    uint32_t next_ms;     /* it looks again then */
    int lifted;           /* "no speed restrictions": what a controller may lift does not hold */
    double kt;            /* the highest speed here, 0: any */
    double then, then_ft; /* and that one after so many feet; 0: no lower one is near */
    double stay;          /* it is still too fast to go below that altitude, 0: it is not */
} lawful;

typedef struct {
    sbx_ac pub;           /* also the state of the motion: pos, alt_ft, hdg, bank, pitch, gs_kt, vs_fpm */
    const sbx_type *t;
    uint8_t slot;         /* the airport that it belongs to: sbx_sim.slot. Numbers of surfaces and places on the flat map are of that one */
    char from[8];         /* the airport that it took off from last, "" */
    char yours[8];        /* an instructor has cleared it at this airport: there it does as at one that somebody works. "" none */
    xy p;                 /* pub.pos on the flat map */
    /* on the ground */
    way *way;             /* counted; or NULL */
    double s;             /* along it */
    size_t wi;
    xy off;               /* from the way, going to nothing */
    unsigned held;        /* bit i: way->hold[i] still holds */
    int stop;             /* told to hold position */
    int surf;             /* on, or -1 */
    int at_park;          /* the parking space it stands on, or -1 */
    int line_up;          /* told to go into position */
    int no_stop;          /* go on when clear of the runway */
    int taxi_kt;          /* `tspd`: fastest when taxiing, 0: the session's */
    uint32_t pilot;       /* drawn once: how it differs from others of its type (pilot_habit, pilot_drift), 0: not at all */
    double off_kt;        /* in the air: so much faster than it wants to fly, as nobody keeps a speed exactly (fly.c) */
    /* in the wind (airspeed.c). All 0 on the ground, and in the air while it feels none */
    sbx_uv felt;          /* the wind that it feels */
    double tas_kt;        /* its true airspeed */
    double slip;          /* degrees that its nose is to the right of where it flies through the air */
    int winds;            /* it has gone around once because of too much wind */
    double warm_c;        /* the air is so much warmer than the standard atmosphere */
    struct { double tas, alt, warm, ias; } known; /* its indicated airspeed when it was worked out last, and of what: air_ias */
    uint32_t pass[PASS_MAX]; /* goes past those aircraft, the last one first */
    uint32_t behind;      /* stopped for that aircraft */
    double gap_s;         /* spacing: stop at this place of the way, < 0 none */
    double wait_s;        /* seconds it has been waiting for `behind` */
    double pause_s;       /* seconds until it goes on by itself (after pushback, stop and go) */
    /* giveway.c: lets another aircraft go first */
    uint32_t gives_to;    /* that one, or 0 */
    int follows;          /* and stays behind it then, as long as they go the same way */
    int giving;           /* it is for that one that gap_s is set */
    double gives_still;   /* giving: so many seconds that one stands already */
    double gives_s;       /* on its way: waits here, < 0: nowhere now */
    double gives_end;     /* behind it already, up to here; < 0: not */
    double gives_from, gives_upto; /* there the other one's way is in its own, along that one's */
    int gives_same;       /* ...and goes on in the same direction */
    int gives_later;      /* it is the way after the one that the other drives along now */
    uint32_t gives_of[4]; /* the ways that all this is about: when one is another one, it is worked out again */
    int pushed;           /* the pushback of this way is over */
    int told_stuck;
    /* runway, both ways */
    int rw_surf, rw_end;  /* departing from or landing on, or -1 */
    double roll_acc;      /* takeoff: ft/s2 */
    double dep_hdg;       /* true, < 0: runway heading */
    int dep_turn;         /* to that heading: -1 left, 1 right, 0 the shorter way */
    int from_rw;          /* it took off from there: 1 + 2 * surface + end, 0: it has not */
    int land_rw;          /* cleared to land there, the same way; 0: not */
    char expects[12];     /* the approach it was told to expect by vectors: "I28L"; "V28L" the visual one to that runway; "" none */
    char chose[8], chose_to[5], chose_from[8]; /* the approach that it was told on the ground to expect, of that airport, and the fix where it
                                                * begins ("": where it fits). It stays when the plan is made again: fms_chosen */
    double dep_alt;       /* told before it was airborne, < 0: the airport's */
    int exit_side;        /* SBX_TURNOFF_*, 0: the runway's */
    int exit_to;          /* `exit`: leaves the runway at that taxiway (its first part), or -1 */
    int lahso;            /* hold short of this runway's surface after landing, or -1 */
    int waiting_go;       /* stop and go without a time */
    double sg_s;          /* seconds of a stop and go, < 0: until told */
    int abort;            /* takeoff given up */
    char pend[SBX_LINE_MAX + 1]; /* taxi instruction for after the landing, or after the pushback */
    way *then;            /* counted; or NULL. The way that `pend` leads along, as it looks now: ground_ahead */
    uint32_t then_of[4];  /* what it was looked for from: when that is another one, it is looked for again */
    /* in the air */
    int nav;
    double want;          /* NAV_HEADING: true */
    int want_dir;         /* 1 right, -1 left, 0 the shorter way */
    int told_hdg;         /* the operator gave that heading: only `rejoin` and the like take it back onto its flight plan */
    double hold_alt;      /* the altitude it keeps when nothing says otherwise */
    double hold_kt;       /* assigned speed, 0 none */
    uint32_t kt_line, kt_ms; /* the transmission that it came with: sbx_sim.lines, and when. Not saved: then it is an old one */
    said_at way_said, cross_said; /* the same for the way it was given last, `dct` and the like, and for `cfix` */
    said_at let_said;     /* ...and for `cross 16` on the ground */
    xy aim;               /* NAV_DIRECT, NAV_SPOT */
    int spot;             /* parking space to land on, or -1 */
    dubins path;          /* NAV_PATH */
    double path_s;
    int man;
    int man_dir;
    double man_left;      /* degrees of the turn to go */
    double man_hdg, man_alt; /* a 360: heading to resume, altitude meanwhile */
    int man_n;            /* 360s, S-turns: how many still */
    double man_x, man_len; /* S-turns: where along the runway they began, feet for each */
    /* pattern */
    int leg;              /* the leg it is on or entering: SBX_ST_UPWIND.. */
    int turning;          /* 1: in the turn to `leg` */
    int turn_270;         /* the other way round */
    double turn_left;     /* degrees to go of a 270 */
    double ps_nm;         /* assigned pattern size, 0 the airport's */
    double u_cross, w_down, u_base; /* where the legs are, in the runway's frame */
    int extend, turn_now, want_270, short_app;
    int midfield;         /* reported */
    int going_around;
    double enter_s;       /* seconds since the way into the pattern was worked out */
    /* numbertwo.c: lands behind another aircraft */
    uint32_t after;       /* that one, or 0 */
    int after_far;        /* it has said that it is far out on downwind */
    int after_turns;      /* it can turn base: that one has, and there is room behind it. Worked out before every step */
    double after_ft;      /* so far that one had to fly at the last step */
    double after_room;    /* feet more than it needs behind that one, < 0: too few. Worked out before every step */
    /* flying by a flight plan: fms.h */
    fplan *plan;          /* counted; or NULL */
    fmsstate fms;         /* all zero without one, and then nothing here is different from flying without */
    lawful law;
    /* transponder */
    double ident_s;
    int counted;          /* bit 0: its landing is counted, bit 1: its takeoff */
    int dead;             /* leaves at the end of the step */
} ac;

typedef struct {          /* a scenario aircraft still to come: never changes */
    shared by;
    sbx_acdef d;          /* d.resolved 0: its place is still to be worked out */
    int stand;            /* the parking space it comes to, or -1 */
} waitdef;

typedef struct {
    uint32_t at_ms;
    int told;             /* that its place is taken */
    waitdef *def;         /* counted */
    uint8_t slot;         /* the airport that it comes to; SLOT_NONE: it is not loaded, def->d.at_airport is its code */
} waiting;
#define SLOT_NONE SBX_SIM_FIELDS /* a number that no airport has */

typedef struct {
    shared by;
    char text[];
} oneline;

/* What `at` waits for: obeynav.c. */
enum { WAIT_TIME = 0,     /* at_ms */
       WAIT_FIX, WAIT_ALT, WAIT_MILES, WAIT_ESTABLISHED, WAIT_ROOM /* behind another aircraft */, WAIT_COUNT };
typedef struct {
    int kind;             /* WAIT_* */
    int report;           /* the pilot says then that it is there; no command */
    double value;         /* feet; miles */
    char name[12];        /* of the fix or runway; of the other aircraft */
    sbx_pt pos;           /* where that is */
    int side;             /* where it was: -1 below or inside, 1 above or outside; of a fix 1: ahead in its flight plan */
    double near_nm;       /* the nearest it has been to it */
} waitfor;

typedef struct {          /* a command that waits */
    uint32_t at_ms;       /* UINT32_MAX: not known yet, it waits for `on` */
    uint32_t id;          /* 0: no aircraft */
    int first;            /* one of the first commands of a scenario's aircraft */
    uint8_t slot;         /* the airport that it is about */
    waitfor on;
    oneline *line;        /* counted */
} later;

#define SBX_CRUISE_MAX 100000 /* feet */
#define SIM_MAX_LATER 1000u /* without the first ones: those are at most SBX_AIR_MAX_DO for each aircraft */

typedef struct {          /* the top altitude of a departure: fmstop.c */
    char apt[8], sid[SBX_SID_STEM + 1]; /* without its number: all versions have it */
    int ft;
} sidtop;

typedef struct {          /* the wind (simwind.c). States share one until it is changed */
    shared by;
    int blows;            /* 0: calm everywhere */
    sbx_wind w;           /* it has a reference to each grid */
} windbox;

typedef struct {          /* the active runway of an airport (inuse.c) */
    char hand[SBX_NAME_MAX + 1]; /* set by the instructor, "": it follows the wind */
    int surf, end;
    uint8_t from;         /* SBX_ACTIVE_*; 0: there is none, and the rest says nothing */
    uint64_t ends;        /* a bit for each of net.rw: 1 when its second end is in use with that */
} inuse;

/* All that changes with time. */
typedef struct {
    ac *a;
    size_t n, cap;
    waiting *w;
    size_t nw, capw;
    later *l;
    size_t nl, capl;
    uint64_t rng;
    uint32_t ms;
    int open;             /* the step to `ms` has begun, but nothing has moved yet */
    int paused;
    int delete_parked, spacing, reports;
    int taxi_kt;          /* `taxispeed`: 0: the type's */
    char airline[4];      /* `setairline`: airliners added get it, "" the airport's lists */
    sidtop top[SBX_TOPS_MAX]; /* `topalt`, in the order of the names */
    size_t ntop;
    unsigned arrivals, departures;
    unsigned ops[SBX_SIM_FIELDS][2]; /* the same at each airport */
    inuse use[SBX_SIM_FIELDS]; /* and its active runway */
    windbox *wind;        /* counted; NULL: there is none */
} state;

/* A state put away: the same, without the unused room in the texts. */
#define SNAP_MS 10000u
#define SNAPS (SBX_REWIND_S * 1000u / SNAP_MS + 1u + 90u) /* every SNAP_MS, and when something was told: so often in that time */
typedef struct {
    state st;             /* a, w and l are in mem */
    unsigned char *mem;
    size_t bytes;
    unsigned fields;      /* the airports that anything in it belongs to: a bit for each slot */
    unsigned worked;      /* and those that were worked then */
    int told;             /* somebody had just told something */
} snap;

/* An airport, its file and its taxi graph. Never changes once it is made; counted. */
struct sbx_field {
    int refs;
    sbx_apt apt;
    buf text;             /* its file, "" when it was not given */
    net g;
};
extern const sbx_field sim_no_field; /* no airport */

typedef struct {          /* an airport of a simulation */
    sbx_field *f;         /* counted; NULL: this place is free */
    int worked;           /* somebody works there: arrivals wait to be cleared. Else they land and leave by themselves */
    uint32_t used;        /* sbx_sim.looked when anything had to do with it last */
} fieldslot;

struct sbx_sim {
    sbx_sim_config cfg;
    const sbx_field *f;   /* the airport of the aircraft that is moved, told something or looked at (sim_about); never NULL.
                           * Between two calls: the primary one */
    unsigned at;          /* its number in slot */
    fieldslot slot[SBX_SIM_FIELDS]; /* an airport keeps its number while anything belongs to it */
    unsigned nfield;      /* how many there are */
    unsigned primary;     /* the number of the first one */
    unsigned here;        /* and of the one that a command is about which names neither an aircraft nor an airport */
    uint32_t names;       /* +1 each time that other ends of runways are in use: what is called after them has another name */
    uint32_t looked;      /* +1 each time that it is seen to who belongs where */
    state st;
    uint32_t next_id;
    uint32_t ways;        /* how many were given a number (way.no) */
    uint32_t plans;       /* and of the flight plans (fplan.no) */
    const sbx_nav *nav;   /* the navigation data, counted; or NULL */
    char nav_name[64];    /* of its file, also when the data is not there; "" none */
    snap ring[SNAPS];
    size_t nsnap, snap0;  /* snap0 is the oldest */
    size_t past;          /* bytes of all of them, with what they share */
    int told;             /* something was told or changed since the last one: that moment is kept too */
    int depth;            /* commands inside commands */
    int queued;           /* the command is one that has waited */
    uint32_t lines;       /* transmissions so far (sbx_sim_next_line) */
    int named;            /* the command names an airport in front of what it is about: it means that one and no other */
    const char *about;    /* that command, or the callsign of who comes now: a notice may begin with it. NULL */
    long work;            /* things that may still be looked at for the command or the step */
    long ahead;           /* the same for ground_ahead */
    long looks;           /* the same in the navigation data; < 0: it was too much, and nobody was told yet (nav_spend) */
    struct {
        char icao[5];
        int country;
    } law_of[SBX_SIM_FIELDS]; /* law.c: in which country each airport is, by its name. Not part of the state */
    struct law_square *law; /* law.c: what is near a place, only so that it is not looked for again and again. Not part of the state */
    int has_weather;      /* sbx_sim_wind_source */
    int no_forecast;      /* there is none, and it was said */
    int64_t late;         /* it has been put away for long and goes on with the weather of now: that time, 0: no. For that: */
    const sbx_windgrid *next[2]; /* the forecasts before and after then, a reference each */
    int utc_s;            /* the time of day while a command is given, seconds; -1: not known. Not part of the state */
};
#define FIRST_WORK (WAY_WORK_MAX * 2 / 3) /* for the first commands an operator's command finds waiting */
#define STEP_WORK (WAY_WORK_MAX * 2)      /* ways off the runway for all who land */
/* For one command: 2 to 4 ms. Real data takes up to a sixth of it; a file that somebody made for it could take hours. */
#define NAV_WORK_MAX 1000000L
#define WAYS_BYTES (32u * 1024u * 1024u) /* all ways of a session */


/* ---- field.c -------------------------------------------------------------- */

sbx_field *field_take(sbx_apt *a, buf *text, int *rc); /* both taken over, also when it fails: then NULL, and rc is NET_* */
int sim_have(const sbx_sim *s);          /* there is an airport */
const sbx_field *sim_field_of(const sbx_sim *s, unsigned slot); /* never NULL */
int sim_slot(const sbx_sim *s, const char *icao); /* its number, or -1: it is not loaded */
void sim_about(sbx_sim *s, const ac *c); /* s->f is from now on the airport that c belongs to; NULL: the one `here` */
void sim_about_slot(sbx_sim *s, unsigned slot);
void sim_rest(sbx_sim *s);               /* at the end of whatever others call */
double sim_miles_to_any(const sbx_sim *s, sbx_pt p); /* to the nearest airport that is loaded */
int sim_same_field(const ac *a, const ac *b); /* only then their surfaces and places on the flat map can be compared */
/* It belongs to that airport from now on. It is where it was, and flies the heading with the same number. 0, or -1: not now. */
int sim_rebind(sbx_sim *s, ac *c, unsigned slot);
int sim_can_rebind(const sbx_sim *s, const ac *c, unsigned slot);
void sim_belongs(sbx_sim *s, ac *c);     /* every step: to another one, when that is nearer */
int sim_worked(const sbx_sim *s, const ac *c, const char *icao); /* c, or NULL, is an instructor's business at that airport */
void sim_yours(sbx_sim *s, ac *c, const char *icao); /* it was cleared there */
void sim_find_airports(sbx_sim *s);      /* scenario aircraft to come whose airport was not loaded: is it now? */
void sim_take_fields(sbx_sim *s, sbx_sim *from); /* all airports, for a session that was loaded there. While s has no aircraft */
void sim_took_off(const sbx_sim *s, ac *c); /* from its airport, and not from its last one any more */
int field_from_rw(const sbx_field *f, const ac *c); /* the same for that airport */
int sim_from_rw(const sbx_sim *s, const ac *c); /* the runway there that it took off from, as in ac.from_rw; 0: none of this airport */
void sim_counts(sbx_sim *s, int departure); /* one more arrival or departure there (at) */
void sim_look(sbx_sim *s);               /* every step: which airports are in use */
unsigned sim_worked_fields(const sbx_sim *s); /* those that are worked */
void sim_work_here(sbx_sim *s); /* somebody puts aircraft at that airport (at): it is worked from now on */
void sim_work_since(sbx_sim *s, unsigned then); /* the state is one in which those were worked: what the others mean for whoever flies there */
unsigned sim_fields_of(const state *st); /* those that something in it belongs to: a bit for each slot */
unsigned sim_fields_used(const sbx_sim *s); /* and those that are worked or flown to, and the primary one */

/* ---- sim.c ---------------------------------------------------------------- */

ac *sim_get(sbx_sim *s, uint32_t id);
const char *lands_at(const sbx_sim *s, const ac *c);       /* obey.c: the runway that it lines up on, takes off from or comes in to; "": none */
double room_nm(const ac *front, const ac *c);              /* obeynav.c: so far it has to stay behind that one on final */
int obey_cleared_to_land(const sbx_sim *s, const ac *c); /* obey.c: and still on its way down to that runway */
int obey_wants_landing(const sbx_sim *s, const ac *c);   /* it is on final, and nobody has cleared it to land */
const char *obey_lands_at(const sbx_sim *s, const ac *c); /* the runway that it lines up on, takes off from or comes in to; "": none */
int sim_same_line(const sbx_sim *s, const said_at *w);    /* that came with the transmission which is carried out now */
ac *sim_find(sbx_sim *s, const char *callsign);
ac *sim_new_ac(sbx_sim *s);              /* zeroed, with an id; NULL: full. Moves the others in memory */
void sim_remove_dead(sbx_sim *s);
void sim_waits(sbx_sim *s); /* waits.c: who waits for the instructor now, after anything has changed */
/* What it says to people, in cfg.lang: fmt is TL(s->cfg.lang, key). At most SAY_MAX bytes with the NUL. */
#define SAY_MAX 1000
#if defined(__GNUC__)
__attribute__((format(printf, 4, 5)))
#endif
void sim_say(sbx_sim *s, int kind, const ac *c, const char *fmt, ...); /* c may be NULL */
void sim_report(sbx_sim *s, const ac *c, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;                                    /* a pilot's, when they report */
uint32_t sim_random(sbx_sim *s, uint32_t n);  /* 0 .. n - 1 */
int sim_emit(sbx_sim *s, int kind, uint32_t id, uint32_t khz, const char *text);
int sim_surface_at(const sbx_sim *s, xy p, double within, int kind); /* the nearest one, kind 0: any but holds; or -1 */
int sim_later(sbx_sim *s, uint32_t id, uint32_t at_ms, const char *line, int first); /* 0, or -1: too many */
void sim_forget_later(sbx_sim *s, size_t i); /* one that waits: the others move up */
int sim_first_lines(sbx_sim *s, uint32_t id); /* those of that aircraft that are due: 0, or -1 when they take too long */
int sim_wait_for(sbx_sim *s, waitdef *d, uint32_t at_ms); /* takes the reference; 0 or -1 */
#define MS_MAX 3000000000u /* the longest a session runs: 34 days */
int sim_advance(sbx_sim *s, sbx_more_fn more, void *ctx, int paused_too); /* sbx_sim_step_some */
void state_clear(state *st);
void ac_set_type(ac *c, const char *type, char engine, char weight);
void ac_init(sbx_sim *s, ac *c);         /* nothing told, nowhere */
void ac_place(sbx_sim *s, ac *c, sbx_pt pos, double alt_ft, double course, double ias); /* true, over the ground */
void ac_refresh(sbx_sim *s, ac *c);      /* what others read, from what it does */
double sim_field(const sbx_sim *s);
double to_mag(const sbx_sim *s, double true_deg); /* 1..360 */
double field_mag(const sbx_field *f, double true_deg); /* the same at that airport */
double to_true(const sbx_sim *s, double mag_deg);
void snaps_clear(sbx_sim *s);
unsigned snaps_fields(sbx_sim *s);       /* the airports that anything of the past belongs to: a bit for each slot */
void snaps_new(sbx_sim *s, unsigned slot); /* another airport comes there: it was not in the past */
void snaps_without(sbx_sim *s, unsigned slot); /* the oldest go, until nothing belongs to that one */
void sim_use_field(sbx_sim *s, sbx_field *f); /* the only airport from now on; NULL: none. Takes the reference. While there are no aircraft */
#define FAR_FT (600.0 * NM_FT)           /* nobody comes back from there */
void copy_str(char *dst, size_t cap, const char *src);   /* cut at a whole character */
void copy_text(char *dst, size_t cap, const char *src);  /* from outside: without control characters, and UTF-8 */
int callsign_form(const char *cs);       /* could be one: the rule every login has */
void copy_upper(char *dst, size_t cap, const char *src);
char upper(char c);

/* ---- law.c ---------------------------------------------------------------- */

/* The speed it may fly of kt now, in time for lower limits on its way. It does not go down faster than vs lets it be slow enough. */
double law_fly(sbx_sim *s, ac *c, double kt, double *vs);
speedlaw_limit law_at(sbx_sim *s, const ac *c, sbx_pt at, double alt, int lifted); /* what holds for it there */
double law_most(sbx_sim *s, const ac *c);             /* the same as knots; without a limit, and on the ground, more than any flies */
void law_forget(sbx_sim *s);                          /* the navigation data is another one */

/* ---- simclear.c ----------------------------------------------------------- */

void clr_refresh(const sbx_sim *s, ac *c); /* pub.clearance; and it is forgotten when the flight is over */
void clr_airborne(sbx_sim *s, ac *c);    /* it has just left the ground along its flight plan: which altitudes and speeds hold */
enum { CLR_DEP_ANY = 0, CLR_DEP_RUNWAY_HEADING, CLR_DEP_NO_SID };
int clr_departs(const sbx_sim *s, ac *c); /* `cto` that says nothing else: how it leaves the runway. Sets dep_hdg when that is a heading */
int clr_frequency(const ac *c);          /* the departure frequency in kHz, 0 */
void clr_loaded(ac *c);                  /* the text comes from a file */
void clr_filed_again(sbx_sim *s, ac *c); /* on the ground: its flight plan is another one, and its clearance holds for that too */

/* ---- simwind.c ------------------------------------------------------------ */

void wind_drop(windbox *b);              /* NULL is fine */
sbx_wind *wind_edit(sbx_sim *s);         /* to change it: this state's own. NULL: no memory */
void wind_edited(sbx_sim *s);            /* after that */
int wind_here(const sbx_sim *s, sbx_pt p, double alt_ft, sbx_air_now *out); /* 0: calm, and out says so */
#define WIND_TILES_MAX 16u               /* of each forecast, in a saved session: some 200 KB */
unsigned wind_tiles(const sbx_sim *s, unsigned tile[WIND_TILES_MAX]); /* those with an airport or an aircraft in or near them */

/* ---- ground.c ------------------------------------------------------------- */

void ground_step(sbx_sim *s, ac *c);
/* Where `pend` will lead: only so that people see it, but behind a pushback it is the way that it then drives along. */
void ground_ahead(sbx_sim *s, ac *c);
void ground_told(sbx_sim *s, ac *c);     /* after a command: pub.st already says what it does now */
void ground_spacing(sbx_sim *s);         /* who has to stop behind whom */
void ground_drive(sbx_sim *s, ac *c, way *w); /* takes the reference; goes on from where it is */
void ground_no_way(ac *c);
double ac_fps(const ac *c);
/* Feet it needs to stop from now, at a rate of ft/s2. */
double stop_ft(double fps, double rate);
double pilot_habit(const ac *c);                  /* -1 .. 1: its own, most are near 0. 0 for one without */
double pilot_drift(const sbx_sim *s, const ac *c, double slow); /* -1 .. 1 and back, once in 70 to 130 seconds, or `slow` times that */
double ground_pace(const ac *c);                  /* its taxi speed is so many times the usual one of its type: 0.93 .. 1.06 */
double ground_taxi_kt(const sbx_sim *s, const ac *c); /* now, where nothing else is slower */
/* The next hold that still holds, or -1. */
int next_hold(const ac *c);
int at_hold(const ac *c);                /* standing at it: its index, or -1 */
void ground_touchdown(sbx_sim *s, ac *c);
void ground_make_req(const sbx_sim *s, const ac *c, wayreq *r);
int ground_read(sbx_sim *s, const ac *c, const char *said, char path[SBX_LINE_MAX + 1], char *err, size_t cap); /* way_read, for it */
int ground_taxi(sbx_sim *s, ac *c, const char *path, char *err, size_t cap, char *note, size_t ncap);
int ground_taxi_then(sbx_sim *s, ac *c, const char *path, char *err, size_t cap, char *note, size_t ncap); /* on final: once it has landed */
/* It does not land on that runway after all, not to a full stop: 1 when it was told where to taxi then. */
int ground_forgets_taxi(ac *c, int surf, int end);
void ground_taxi_later(ac *c, const char *path); /* once it is clear of the runway */
int ground_push(sbx_sim *s, ac *c, const char *where, char *err, size_t cap); /* "F 270", "": 0 or -1 */
/* It keeps its way, and stops before those runways, taxiways and holding points on it. While it is pushed back, or lands: on the way
 * that it was told for after that. 0, or -1 and nothing has changed. */
const char *ground_next_runway(const net *g, uint64_t ends, const way *w, double from); /* the next one on that way, NULL: none */
int ground_cross_later(sbx_sim *s, ac *c, int surf, int *dep);
int ground_hold_short(sbx_sim *s, ac *c, const char *names, char *err, size_t cap);
int ground_exit(sbx_sim *s, ac *c, int surf, int side, char *err, size_t cap); /* off the runway there: 0 or -1 */
void ground_any_exit(ac *c);             /* takes back `el`, `er` and `exit` */
int ground_pushing(const ac *c);         /* tail first, or the tug is still there */
void ground_begin_roll(sbx_sim *s, ac *c);
void ground_parked(sbx_sim *s, ac *c, int park); /* arrived there */
int ground_rolling_view(const sbx_sim *s, const ac *c, rwview *v); /* its runway: 0 or -1 */

double ground_wide(const ac *me, const ac *o); /* so near to its way another one is in the way */

/* ---- giveway.c ------------------------------------------------------------ */

enum { GIVES_WAY = 0, GIVES_WAY_AHEAD /* there is nothing to wait for: err says why */, GIVES_WAY_NOT, GIVES_WAY_APART /* err: they never meet */ };
int give_way(sbx_sim *s, ac *c, ac *o, int follow, char *err, size_t cap);
void give_way_no_more(ac *c);
void give_way_loaded(sbx_sim *s);        /* a saved session: it is about the ways that there are now */
double give_way_at(sbx_sim *s, ac *c);   /* the place on its way where it waits for that, or -1. Asked every step or two */

/* ---- numbertwo.c ---------------------------------------------------------- */

int follow_leg(const ac *o);             /* which part of the circuit it is on or comes to: SBX_ST_UPWIND.. SBX_ST_FINAL. lands_at says that it lands */
int follow_can(sbx_sim *s, const ac *c, const ac *o, char *err, size_t cap); /* may c land behind o? 0, or -1: err says why not */
const ac *follow_whom(sbx_sim *s, const ac *c);    /* the one that it lands behind, or NULL */
void follow_begin(sbx_sim *s, ac *c, const ac *o); /* after follow_can */
void follow_no_more(ac *c);
void follow_step(sbx_sim *s, ac *c);     /* before each step of one that has `after` */
double follow_kt(const ac *c, double kt, double slow); /* its speed, down to `slow` when it comes too close */

/* ---- inuse.c -------------------------------------------------------------- */

void use_now(sbx_sim *s, unsigned slot); /* which runway is the active one there now */
void use_all(sbx_sim *s);
void use_loaded(sbx_sim *s, unsigned read); /* read: a bit for each slot whose active runway was saved */
void use_look(sbx_sim *s);               /* the same every 5 s */
uint64_t use_ends(const sbx_sim *s, unsigned slot);
uint64_t rw_ends(const net *g, const char *active);                  /* from "28L 34"; NULL: from nothing */
int rw_used(const net *g, uint64_t ends, int surf);                  /* the end of that runway that is in use: 0 or 1 */
const char *use_name(const sbx_sim *s, unsigned slot, int surf);     /* and what it is called */
const char *use_hold(const net *g, uint64_t ends, const wayhold *h); /* what it holds short of there */
const char *use_hold_of(const sbx_sim *s, const ac *c, const wayhold *h);
int use_view(const sbx_sim *s, unsigned slot, rwview *out);          /* the active runway. 0 or -1 */

/* ---- airspeed.c ----------------------------------------------------------- */

int air_blows(const ac *c);              /* it feels a wind. If not, its nose, its way and its speeds through the air and over the ground are one */
double air_tas(const ac *c);             /* its true airspeed */
double air_ias(const ac *c);             /* its indicated airspeed: the one that everybody talks about */
void air_know_ias(ac *c);               /* remembers it */
double air_true(const ac *c, double ias);                    /* the true airspeed for that indicated one, here */
double air_true_at(const ac *c, double ias, double alt_ft);  /* and there */
double air_shown(const ac *c, double tas);                   /* the other way round */
double air_shown_at(const ac *c, double tas, double alt_ft);
double air_mach_kt(const ac *c, double mach);               /* what it reads at that Mach number, here */
double air_descend_fpm(const ac *c, double alt_ft);          /* the most that it goes down there; low down as its type says */
double air_dir(const ac *c);             /* where it flies through the air: its nose, but for a moment before it lands and after it has taken off */
double air_way(const ac *c);             /* the course over the ground that it flies now. pub.track is that of the middle of the last step */
double air_nose(const ac *c, double course);  /* the heading that keeps that course */
double air_drift(const ac *c, double hdg);    /* the course that this heading leads along */
double air_gs(const ac *c, double course, double tas); /* its speed over the ground on that course */
double air_tas_for(const ac *c, double course, double gs); /* its true airspeed that gives that speed over the ground */
double air_tail(const ac *c);            /* its speed over the ground less that through the air: < 0 in a headwind */
double air_lean(const ac *c);            /* so much of what its bank pulls bends its way over the ground: less than 1 when it crabs */
typedef struct {
    double head;             /* knots against whoever lands there, < 0: from behind */
    double across, gust;     /* > 0: towards the right; the gusts on top of all */
} air_rwy;
void air_runway(const sbx_sim *s, const rwview *rv, air_rwy *out); /* on the ground there */
void air_runway_at(const sbx_sim *s, sbx_pt at, double ft, double course, air_rwy *out); /* course: true */
int air_too_much(const sbx_sim *s, const ac *c, const rwview *rv); /* too much from the side or from behind to land there */
double air_costs(const air_rwy *a);      /* for whoever chooses a runway: 0, and more the less one would land there */
double air_most_tail(sbx_uv w, double h, double deg); /* the most tailwind on the way round from course h, deg to the right (< 0: left) */
/* What happens to it. */
void air_begin(sbx_sim *s, ac *c, double course, double ias); /* it is there at once, on that course and so fast: it feels all of the wind */
void air_there(sbx_sim *s, ac *c, double course); /* it has been put there, and flies as fast through the air as before */
void air_set(ac *c, double tas, double course); /* that true airspeed at once, on that course; < 0: its nose stays where it is */
void air_faces(ac *c, double hdg);       /* its nose points there at once */
void air_speed(ac *c, double ias);       /* it is that fast at once */
void air_lift(sbx_sim *s, ac *c);        /* it was on the ground until now */
void air_land(ac *c);                    /* and is there again */
void air_feel(sbx_sim *s, ac *c);        /* every step: the wind that it feels follows the one where it is */
void air_moves(ac *c, double dir, double tas, double nose); /* ...and then it flies there through the air so fast. nose: as in `want` */

/* ---- fly.c ---------------------------------------------------------------- */

void fly_step(sbx_sim *s, ac *c);
void fly_free(ac *c);                    /* nothing told: keeps heading */
/* It has just taken off: feet to the far end of its runway. Nobody turns before that, however high they are. 0: it is past it, or it was
 * no such take-off; always for helicopters. */
double fly_runway_ahead(const sbx_sim *s, const ac *c);
void fly_heading(ac *c, double true_deg, int dir);
double bank_limit(const ac *c, double rate_dps);
/* Feet over the ground, with that part of its usual bank at that true airspeed, on the way round from course h, deg to the right (< 0: left). */
double turn_radius_gs(const ac *c, double tas, double gs, double part); /* at so much over the ground at the most */
double turn_radius_air(const ac *c, double tas, double part, double h, double deg);
double fly_line(const ac *c, xy at, double course); /* bank to get onto a line and along it */
double fly_point(const ac *c, xy to);    /* bank to pass over a point ahead */
double look_ft(const ac *c);             /* how far ahead that point is */
double roll_rate(const ac *c);           /* degrees a second */
double turn_lead_ft(const ac *c, double tas, double part, double h, double deg); /* before a corner of 90 degrees the turn begins */
double fly_to_heading(const ac *c, double hdg, int dir, double bank_max);
void fly_go(sbx_sim *s, ac *c, double bank_cmd, double kt_cmd, double vs_cmd, double va_max, double nose); /* the last three as in `want` */
double vs_for_alt(const ac *c, double alt);
void fly_direct(ac *c, xy to);
void fly_spot(sbx_sim *s, ac *c, int parking, xy to);
void fly_lift(sbx_sim *s, ac *c, double hdg_true);
double initial_climb(const sbx_sim *s, const ac *c);
double first_climb(const sbx_sim *s, int jet); /* the same for a jet, or any other type */
double speed_limits(const ac *c, double kt);
double fly_own_kt(const ac *c);                  /* its speed now, without what the pilot is off by */

/* ---- pattern.c ------------------------------------------------------------ */

/* What the aircraft does about it: bank, speed, climb wanted. */
typedef struct {
    double bank, kt, vs;
    double va;            /* most vertical acceleration, ft/s2 */
    double most;          /* never faster than that, 1e9: no published limit */
    double nose;          /* true: its nose goes there while it flies on as it is, as before it touches down in a crosswind. < 0: into the wind */
} want;
void pattern_step(sbx_sim *s, ac *c, want *w);
void pattern_path(sbx_sim *s, ac *c, want *w);    /* on the way into it (NAV_PATH) */
int pattern_app(sbx_sim *s, ac *c, const rwview *rv); /* on this heading: 0; that does not lead there, so straight to it: 1; no way: -1 */
void pattern_resize(sbx_sim *s, ac *c);           /* the legs still to come, after `ps` */
double pattern_to_go(const ac *c, const rwview *rv); /* feet of flight to the threshold; an extended leg ends now */
void pattern_base_here(ac *c, const rwview *rv);  /* on downwind past its base turn: that is here now */
void pattern_leave(ac *c);                        /* no longer in it, nor landing */
int pattern_s_turns(sbx_sim *s, ac *c, int dir, int n); /* 0, or -1: not enough distance */
void fly_360(sbx_sim *s, ac *c, int dir, int n);
double glide_ft(double dtg, double aim);          /* height above the field that far from the threshold */
int pattern_enter(sbx_sim *s, ac *c, const rwview *rv, int side, int leg); /* fly there and go on from it */
void pattern_final_from(sbx_sim *s, ac *c, const rwview *rv);              /* established on final where it is */
void pattern_climb_out(sbx_sim *s, ac *c);        /* airborne from the runway, or going around */
enum { AROUND_TOLD, AROUND_NOT_LINED_UP, AROUND_TOO_HIGH, AROUND_TOO_FAST, AROUND_WIND };
void pattern_go_around(sbx_sim *s, ac *c, int why); /* AROUND_*: the pilot says so, unless told to */
void pattern_geometry(sbx_sim *s, ac *c);         /* where its legs are, from its type and pattern size */
double pattern_alt(const sbx_sim *s, const ac *c);
int in_pattern(const ac *c);
void pattern_said(const sbx_sim *s, ac *c); /* sbx_ac.circuit */
int on_final(const ac *c);
double final_speed(const ac *c, double nm);       /* what it flies that far out */
double aim_ft(const rwview *rv, const sbx_type *t); /* from the threshold to where the glide path ends */

/* ---- obey.c --------------------------------------------------------------- */

/* The next word of a line, "" at the end. Returns what follows it. */
const char *next_word(const char *p, char *out, size_t cap);
int word_num(const char *w, double min, double max, double *out); /* 0 or -1 */

/* ---- gen.c ---------------------------------------------------------------- */

int gen_add(sbx_sim *s, const char *args, char *text, size_t cap);
int gen_arrivals(sbx_sim *s, const char *args, sbx_out_fn out, void *ctx);
int gen_departures(sbx_sim *s, const char *args, sbx_out_fn out, void *ctx);
/* err: also what did not work of it, in that language */
void plan_on_ground(sbx_sim *s, ac *c);     /* a departure with a filed route: what it flies after its take-off, if it has no plan yet */
int gen_from_def(sbx_sim *s, const sbx_acdef *d, text_lang lang, char *err, size_t cap, uint32_t *id);
double needs_ft(const sbx_type *t);      /* of a runway, to land and to take off again */
const char *fleet_at(size_t i, const char **types); /* NULL: no more */
int type_private(const sbx_type *t);  /* not an airliner */
int callsign_ok(sbx_sim *s, const char *cs);      /* well formed and nobody has it */
int gen_next(sbx_sim *s);                         /* the next whose time has come: 0 if there is none */
void waitdef_drop(waitdef *d);
size_t waitdef_text(const waitdef *d);            /* bytes of its commands and the like */
#define WAIT_TEXT_MAX (2u * 1024u * 1024u)        /* of all that wait: twice the largest file */

#endif

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Inside src/sweatbox/ only: flying by navigation data. Files:
 *
 *   fmsplan.c  a flight plan as legs: making one, what follows from its legs, and
 *              the changes that need no procedure (direct to, holds, restrictions)
 *   fmsroute.c from names to legs: a filed route, airways, departures, arrivals
 *   fmsproc.c  approaches: which one a name means, how it is joined to the route
 *   fmsjoin.c  back onto a plan from beside it, always ahead; places in front of it
 *   fmsdest.c  its destination: arrival, approach and landing at another airport by
 *              itself, and how a flight that nobody leads any more ends
 *   fmspath.c  where a leg goes on the globe: turns, arcs, holds and their entries
 *   fmsfly.c   along it: which leg, the bank, joining, holds, the runway, going around
 *   fmsvert.c  altitude and speed for each step
 *   fmsalong.c an aircraft that begins somewhere on the way, as if it had flown there
 *   fmsview.c  what others read of it
 *   fmsback.c  and a plan again of what was read: to try a command with the plan of an
 *              aircraft of another simulation
 *
 * A plan never changes once it is made (like a way): a command makes a new one,
 * the rewind ring and the aircraft share it. What changes while it is flown is
 * plain data in struct ac (`plan`, `fms`: fmstype.h). It flies along its plan exactly
 * while ac.nav is NAV_FMS: whatever else gives it another ac.nav (a heading, the
 * traffic pattern, an orbit) takes it off, and the plan and the leg stay for later.
 * PURE and deterministic, like everything here.
 *
 * For whoever writes commands on top of this: the functions under "what an instructor
 * can ask for" do everything that belongs to a command and return 0, or refuse it:
 * -1, the whole sentence for people in a->err, and nothing has changed. What was done
 * but needs a word more is in a->note ("" nothing). Courses and headings are magnetic
 * there, as people say them, and < 0 is "not said"; altitudes are feet above the sea,
 * < 0 not said; names come in any case of letters, NULL or "" is "not said".
 * They want an aircraft in the air unless it says otherwise. c must be alive.
 */
#ifndef OPENFSD_SWEATBOX_FMS_H
#define OPENFSD_SWEATBOX_FMS_H

#include "sweatbox/internal.h"
#include "sweatbox/navdata.h"

typedef struct {
    char err[300];
    char note[300];
    char joins[12];          /* the fix at which it goes on along its plan, "BANOR": of what takes it onto it. "": nothing is ahead */
    char left[80];           /* of a whole route: the words of it that nobody knows, "" none (fms_route only) */
    char rwy[4];             /* the runway to land on that the route names, "" none (fms_route only) */
} fms_answer;

/* ---- what an instructor can ask for: the route ----------------------------------- */

/* A whole new plan from a route as it is filed: "XXDB LUMI1A LUMIX UX14 BANOR DCT PELIX INTO3A YYLO",
 * "SID.TRANS", "TRANS.STAR", "SID/28L", airways, places (fixes, coordinates, "DUB090020"); speed and level
 * groups count as nothing. Words nobody knows are left out and told in note. dep, arr: NULL, or the airports when the
 * route does not name them. To another airport than the session's it gets the arrival and the approach that fit, and lands there
 * by itself. Also on the ground: it waits for the take-off then. In the air it joins the route ahead of it (joins);
 * NAV_FMS from now on. */
int fms_route(sbx_sim *s, ac *c, const char *route, const char *dep, const char *arr, fms_answer *a);
/* The same for a flight plan that is filed or amended, which is no instruction. 1: it follows it now, because it followed its
 * plan before or was told nothing yet. 0: it stays on what it was told (a heading, a circuit, a hold, a final), and the plan
 * waits for fms_rejoin. -1: refused, nothing has changed; so is a route in which nothing is known. */
int fms_file(sbx_sim *s, ac *c, const char *route, const char *dep, const char *arr, fms_answer *a);
int fms_route_to(sbx_sim *s, sbx_pt near, const char *route, char arr[5]); /* 1: the airport that a route ends at, also without data */
int fms_route_from(sbx_sim *s, sbx_pt near, const char *route, char dep[5]); /* and the one that it begins at */
/* The next speed and level in a route, "N0450F350", from p on: what is behind it, NULL: there is none. fix: where it is from there
 * on, "BANOR" of "BANOR/N0440F370"; "": from the beginning. kt, ft: < 0 not said. */
const char *fms_route_level(const char *p, char fix[12], double *kt, double *ft);
int fms_route_says(const sbx_sim *s, const char *route); /* 0: only DCT and the session's airport */
void fms_destination(ac *c);                           /* its route ends at an airport: that one is its destination, also in the record */
void fms_forget(sbx_sim *s, ac *c);                   /* no plan any more; it flies on as it is */
size_t fms_route_text(const fplan *p, size_t from, char *out, size_t cap); /* "LUMI1A.LUMIX UX14 BANOR": from that leg on */
/* Straight to a fix: of the plan, and on from there; or one that is not in it, and then the plan goes on behind it with the next
 * leg that is ahead (joins). With a course: joins that course to the fix. */
int fms_direct(sbx_sim *s, ac *c, const char *fix, double course, fms_answer *a);
/* Straight to one place after the other, 1 to FDCT_MOST of them, all or none. Behind the last one the plan goes on: from there if it
 * is in it, else with the next leg ahead (FDCT_ON, joins); or nothing does (FDCT_ONLY). */
enum { FDCT_ON = 0, FDCT_ONLY };
#define FDCT_MOST 16u
int fms_direct_to(sbx_sim *s, ac *c, const char *const *fix, size_t n, int then, fms_answer *a);
/* Straight over n places (0: none) to the session's airport, which is its destination from then on: nothing of the old way is left, but
 * an approach there that it expects. Over the airport it waits, if nobody has said how it goes on. Also without navigation data. */
int fms_home_over(sbx_sim *s, ac *c, const char *const *fix, size_t n, fms_answer *a);
/* It gives up its route and comes back to the session's airport: to where that approach begins (from as in fms_approach), and there it
 * holds until it is cleared; name NULL: over the airport itself, for which no data is needed. At an altitude that suits the place, to
 * which it comes down in time. joins: where it holds. */
int fms_home(sbx_sim *s, ac *c, const char *name, const char *from, fms_answer *a);
/* Straight to it with a turn that way round: dir -1 left, 1 right, 0 the shorter way. */
int fms_direct_turn(sbx_sim *s, ac *c, const char *fix, int dir, fms_answer *a);
/* Put a piece of route ("BANOR", "UX14 BANOR PELIX") behind a fix of the plan, or behind what was put there last or it flies to now
 * (after NULL). It ends at a fix that comes later in the plan, or what followed goes on from its end. */
int fms_then(sbx_sim *s, ac *c, const char *after, const char *route, fms_answer *a);
/* Back onto the plan, from whatever it does: before that fix, or (NULL) with the next sensible leg ahead of it, never one that it has
 * passed. The altitude it was told stays. joins: where. */
int fms_rejoin(sbx_sim *s, ac *c, const char *fix, fms_answer *a);
int fms_would_join(const sbx_sim *s, const ac *c, char out[12]); /* the same choice, not done: 1, or 0: nothing is ahead */
/* All of it by itself, along the plan and up and down: the departure with its limits, up to the filed level, down in time for the
 * arrival, at its own speeds. What was told about heading, altitude and speed is over. Also on the ground, for after the take-off. */
int fms_as_filed(sbx_sim *s, ac *c, fms_answer *a);
/* Keeps its heading until it meets the course to (out: from) a fix or navaid, then along it. A radial is a course out. In: the
 * plan goes on behind the fix if it is in there. */
int fms_join(sbx_sim *s, ac *c, const char *fix, double course, int out, fms_answer *a);
int fms_offset(sbx_sim *s, ac *c, double nm, fms_answer *a);       /* beside the route, right positive; 0 back onto it */
/* An arc around a navaid, dir 1 to the right (clockwise), until a radial (< 0: until told, at most once round). */
int fms_arc(sbx_sim *s, ac *c, const char *navaid, double nm, int dir, double until, fms_answer *a);
int fms_depart(sbx_sim *s, ac *c, const char *fix, double heading, fms_answer *a); /* after that fix that heading, until told */
int fms_skip(sbx_sim *s, ac *c, const char *fix, fms_answer *a);   /* leave it out, and a hold there with it */

/* ---- procedures. Also on the ground --------------------------------------------- */

/* Another departure (arrival). name can have the transition behind a dot; runway NULL: the one it has, or any. */
int fms_sid(sbx_sim *s, ac *c, const char *name, const char *trans, const char *runway, fms_answer *a);
int fms_star(sbx_sim *s, ac *c, const char *name, const char *trans, const char *runway, fms_answer *a);
/* Another runway: for the departure while it is on the ground, else for the arrival. The procedures fit themselves to it; the
 * approach becomes the best one there is for that runway, cleared if the one before was. */
int fms_runway(sbx_sim *s, ac *c, const char *runway, fms_answer *a);
typedef void (*fms_line_fn)(void *ud, const char *line);
/* What there is at an airport (NULL: the session's), a line for each: "LUMI1A 28L: LUMIX TEVKA". kind SBX_NP_*, 0 all; runway NULL
 * all. Returns how many. */
size_t fms_procedures(sbx_sim *s, const char *airport, int kind, const char *runway, fms_line_fn out, void *ud);
/* The legs of one of them, a line for each. name as in the list, or an approach as fms_approach takes it; trans: only with that
 * transition, NULL: with all. 0, or -1: there is none of that name. */
int fms_chart(sbx_sim *s, const char *airport, const char *name, const char *trans, fms_line_fn out, void *ud, fms_answer *a);
/* Does the airport have one that is called exactly so? SBX_NP_*, 0: no. trans, if not NULL: and it has that transition. */
int froute_is(sbx_sim *s, const char *apt, const char *id, const char *trans);

/* ---- approaches ------------------------------------------------------------------- */

/* name: "I28L" as in the data, "ils28l", "ils y 28l", "rnav28l", "vor-a", or a runway "28L": the best one it has. from: a transition, any
 * fix of the approach or its transitions, "vectors" (keeps its heading until it meets the final course), NULL: the way that
 * fits its plan, else the nearest. cleared 0: only expected, it flies the way but keeps its altitude. */
int fms_approach(sbx_sim *s, ac *c, const char *name, const char *from, int cleared, fms_answer *a);
/* On the ground a plan is made anew when its route or its arrival changes. The approach that was chosen there comes into it again, if it
 * goes to that airport still; runway: the one that was said with the change, "" none: a choice for another one is over then. */
void fms_chosen(sbx_sim *s, ac *c, const char *runway);
/* The id in the data of the approach a name means, in all the ways above ("ils y 28l": "I28LY"), NULL: there is none. */
const char *fapp_find(sbx_sim *s, const char *apt, const char *name);
int fapp_leads(const ac *c); /* its heading leads to the final that it is to join */
void fapp_words(sbx_sim *s, const char *apt, const char *name, char *out, size_t cap); /* that approach for people: "ILS 28L" */
/* Can that approach (its id) be flown from there: is it one of its transitions, or a fix on the way of one or of the approach itself? */
int fapp_enters(sbx_sim *s, const char *apt, const char *id, const char *fix);
/* The airport whose approach that name means for an aircraft: its destination, or the session's, to which it can come back. In the air
 * the nearer of the two when both have one of that name. Never NULL; name NULL: only which is the nearer. */
const char *fapp_airport(sbx_sim *s, const ac *c, const char *name);
int fms_clear_approach(sbx_sim *s, ac *c, fms_answer *a);  /* for the one it expects */
/* Straight in: without the procedure turn or the hold in lieu of one that is ahead before the final fix. 0 also when there is none. */
int fms_straight_in(sbx_sim *s, ac *c, fms_answer *a);
int fms_localizer(sbx_sim *s, ac *c, const char *runway, fms_answer *a); /* joins the final course from its heading, keeps its altitude */
int fms_cancel_approach(sbx_sim *s, ac *c, fms_answer *a); /* no longer cleared: keeps altitude and way */
int fms_circle(sbx_sim *s, ac *c, const char *runway, fms_answer *a);   /* after the approach in its plan land on that runway, */
int fms_sidestep(sbx_sim *s, ac *c, const char *runway, fms_answer *a); /* or on that one beside it */
int fms_missed(sbx_sim *s, ac *c, fms_answer *a);          /* go around and fly the published missed approach */
int fms_can_miss(const ac *c);                             /* there is one to fly: what `ga` asks */

/* ---- holds -------------------------------------------------------------------------- */

typedef struct {
    double inbound;          /* < 0: the way it comes */
    int turn;                /* 1 right, -1 left, 0 right */
    double minutes, nm;      /* of a leg; both 0: a minute, one and a half above 14000 ft */
} fms_holding;
/* At a fix of the plan, or one it goes straight to for it; fix NULL: where it is now. h NULL: as published there (else the way it
 * comes, right turns). It holds until it is told to go on. */
int fms_hold(sbx_sim *s, ac *c, const char *fix, const fms_holding *h, fms_answer *a);
/* Out of the hold that it is in: it finishes the round, and on. One that is still ahead goes from its plan. fix: that of the hold,
 * NULL or "": the first one. */
int fms_leave_hold(sbx_sim *s, ac *c, const char *fix, fms_answer *a);
int fms_at_hold(const ac *c);                             /* it is in a hold, or begins it now: not on its way to one */
int fms_hold_until(sbx_sim *s, ac *c, uint32_t ms, fms_answer *a); /* leaves it by itself at that time of the session; 0: no longer */

/* ---- altitude and speed --------------------------------------------------------------- */

/* Climb or descend via the procedures: with all their altitudes. alt: except maintain. up 1, 0 */
int fms_via(sbx_sim *s, ac *c, int up, double alt, fms_answer *a);
/* Cross a fix of the plan, or a point that many miles before it, at an altitude (SBX_ALT_AT, ABOVE, BELOW; NONE: any) and a
 * speed (SBX_SPD_*; NONE: any). It starts in time. */
int fms_cross(sbx_sim *s, ac *c, const char *fix, double before_nm, int alt_kind, double alt, int spd_kind, double kt, fms_answer *a);
/* An altitude, and to be there by a fix of the plan (fix), or within so many miles (fix NULL). Changes as soon as it can. */
int fms_altitude_by(sbx_sim *s, ac *c, double alt, const char *fix, double nm, fms_answer *a);
int fms_discretion(sbx_sim *s, ac *c, double alt, fms_answer *a); /* an altitude below, when the pilot likes: late */
int fms_no_altitudes(sbx_sim *s, ac *c, const char *fix, fms_answer *a); /* takes restrictions out of the plan: of that fix, or all ahead */
int fms_no_speeds(sbx_sim *s, ac *c, const char *fix, fms_answer *a);
void fms_rate(ac *c, int how, double fpm);                 /* FALT_*; fpm > 0: that many feet a minute */
/* kind FSPD_*, kt for the first three. Until a fix of the plan, or nm miles from the runway, or told. Published limits do not hold
 * against a speed that was told, but against "or greater" they do. */
int fms_speed(sbx_sim *s, ac *c, int kind, double kt, const char *fix, double nm, fms_answer *a);
int fms_mach(sbx_sim *s, ac *c, double mach, fms_answer *a);
void fms_normal_speed(ac *c);                              /* the published ones and its own again */
/* The older commands call these: `cm` and `spd` give an altitude and a speed that count from now on. */
void fms_told_altitude(ac *c, double alt);
/* It was told to climb via its SID to that altitude, which is above where the path of the SID ends: that end is the SID's top altitude,
 * for which it has another one now, and no restriction. */
void fms_over_top(sbx_sim *s, ac *c, double alt);
void fms_top_of_descent(const sbx_sim *s, ac *c);                     /* pub.tod: where it leaves its cruising altitude, or has to */
int fms_on_glide(sbx_sim *s, const ac *c);                             /* on the way down the last part of its approach */
void fms_told_and_cross(sbx_sim *s, ac *c, double alt);                /* the same, but what `cfix` said about fixes on the way counts */

void fms_told_speed(ac *c);

/* ---- asking ------------------------------------------------------------------------------ */

int fms_lnav(const ac *c);                                 /* LNAV_* */
int fms_find(const ac *c, const char *fix);                /* the leg ahead that ends at that fix (or passed: behind it), -1 */
double fms_nm_to(const sbx_sim *s, const ac *c, int leg);  /* miles along the plan to the end of a leg ahead; < 0: not known */
/* On a fix of its plan, or where the plan begins (NULL), on the way to the next one, at the altitude published there if alt < 0:
 * for aircraft that are added on an arrival. */
int fms_put(sbx_sim *s, ac *c, const char *fix, double alt, fms_answer *a);
/* A place as people type it, near c (or the airport): 0, or -1 with the reason. */
int fms_place(sbx_sim *s, const ac *c, const char *name, sbx_nav_pt *out, fms_answer *a);

/* ==== the rest is for the files above ==================================================== */

/* ---- how much is looked at: fmsplan.c ---------------------------------------------------- */

/* Navigation data is a file from somewhere: whatever goes through a part of it, or makes legs of it, says here how much that is (one is
 * some 3 ns), before it does. Not 0: it is too much for the command or the step. Then stop: what was looked for counts as
 * not found, no plan is made any more (fdraft_plan), and sbx_sim_command puts the aircraft back as it was and says why. */
int nav_spend(sbx_sim *s, size_t n);
/* sbx_nav_find and sbx_nav_place, counted. */
uint32_t fnav_find(sbx_sim *s, const char *name, sbx_pt near, const char *apt, unsigned kinds);
int fnav_place(sbx_sim *s, const char *name, sbx_pt near, const char *apt, sbx_nav_pt *out, uint32_t *i);

/* ---- a plan: fmsplan.c ------------------------------------------------------------------ */

fplan *fplan_keep(fplan *p);                               /* NULL is fine for both */
void fplan_drop(fplan *p);
size_t fplan_bytes(const fplan *p);

typedef struct {             /* one in the making: legs that grow */
    fplan h;                 /* its names; v and n are not used */
    fleg *v;
    size_t n, cap;
    int err;                 /* 1 no memory, 2 more legs than FMS_LEGS_MAX, 3 too much was looked at for it */
} fdraft;
void fdraft_init(fdraft *d, const fplan *like);            /* with its names and legs; NULL: empty */
void fdraft_free(fdraft *d);
fleg *fdraft_add(fdraft *d, size_t at);                    /* a zeroed leg in front of the one at `at`; NULL: d->err */
void fdraft_cut(fdraft *d, size_t from, size_t to);        /* takes out [from, to) */
void fdraft_undo(fdraft *d, size_t i);                     /* takes out a leg that was put in, as if it had not been */
fplan *fdraft_plan(sbx_sim *s, fdraft *d);                 /* one reference, everything worked out; the draft is empty then. NULL: d->err */
void fplan_finish(fplan *p);                               /* works out what follows from the legs */
void fleg_name(const fleg *l, char *out, size_t cap);      /* "NEVRI", "(3000)", "28L" */
int fms_same_place(const sbx_nav_pt *a, const sbx_nav_pt *b);
void fms_rwy(char out[4], const char *name);               /* "9l", "RW09L": "09L" */
void fms_own_place(sbx_nav_pt *q, const char *typed);      /* what sbx_nav_place has found, as a plan has it */
fleg fleg_of(const sbx_nav *n, const sbx_nav_leg *d, int sec, const char *via, double var); /* a published leg with its points */
fleg fleg_to(const sbx_nav_pt *fix, int term, int sec, const char *via);
/* From now on the aircraft has that plan (takes the reference) and flies leg `leg`: how FHOW_*, or -1: as it did. on: NAV_FMS. */
void fms_no_way(fmsstate *f);                              /* it has no path now: the next step lays one out */
void fms_take(sbx_sim *s, ac *c, fplan *p, int leg, int how, double crs, int on);
double fms_course_at(const sbx_sim *s, const sbx_nav_pt *q, double mag); /* a course as somebody says it at that place, true */
/* A hold at q as it was told (h NULL: as published there, else the way it comes, right turns). */
fleg fms_hold_at(const sbx_sim *s, const sbx_nav_pt *q, const fms_holding *h, double comes);
double fms_via_end(const ac *c, int up);                   /* the lowest (highest) altitude of the procedures ahead, < 0 none */
int fms_refuse(sbx_sim *s, fms_answer *a, const char *fmt, ...) /* -1 */
#if defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;
void fms_note(fms_answer *a, const char *fmt, ...)         /* one more sentence */
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
int fms_flying(sbx_sim *s, const ac *c, fms_answer *a);    /* 0, or -1: not in the air, or it cannot do this now */
int fms_has_plan(sbx_sim *s, const ac *c, fms_answer *a);
int fms_has_data(sbx_sim *s, fms_answer *a);
double fms_var(const sbx_sim *s);                         /* variation, east positive */
double fms_var_at(const sbx_sim *s, const sbx_field *f);  /* at another airport than s->f */
double fms_sec_var(const sbx_sim *s, const fplan *h, int sec); /* that the courses of these legs are in: of the airport whose procedure they are, or the plan's */

#define FMS_HERE "PPOS"      /* the name of a place it holds at because it was there */

/* ---- fmsjoin.c -------------------------------------------------------------------------------- */

typedef struct {
    int leg, how;            /* FHOW_* */
    double crs;
} fjoin;
/* The leg from `from` on with which an aircraft that arrives at a place on course hdg goes on along p: the first one whose fix it has
 * not passed there. Or a later one, when that saves a turn of more than 110 degrees or a detour and what is left out is less than the
 * way to the first one and back. One that leads it past a part of the route twice only when all of these do. r: feet of its turn.
 * 0, or -1: nothing is ahead. */
int fms_ahead_of(const fplan *p, size_t from, sbx_pt at, double hdg, double r, int how, fjoin *j);
#define FAHEAD_AROUND 1      /* how: it is going around: along the missed approach */
#define FAHEAD_FIRST 2       /* it has only just taken off: it turns round for the first fix if it must */
/* Where an aircraft would go on along p from where it is, leg `from` being the next one: 0, or -1: nothing is ahead. begun: it flies
 * that leg. *stays: it is on its way already. */
int fms_choose(const sbx_sim *s, const ac *c, const fplan *p, size_t from, int begun, fjoin *j, int *stays);
int fms_told_leg(const ac *c);                             /* it flies a leg that was told instead of the plan: a hold, a heading, an arc */
int fms_on_course(sbx_sim *s, ac *c, char joins[12]);      /* fms_rejoin without questions: 0 or -1 */
void fms_abeam(ac *c);                                     /* every step off the plan: what it passes abeam is behind it */
double fms_settled(const ac *c);                           /* the altitude it keeps when nothing leads it down any more */
void fms_put_in(const sbx_sim *s, const ac *c, fdraft *d, size_t from, fdraft *pts, int on, double hdg, size_t *first, int *join);
int fms_direct_over(sbx_sim *s, ac *c, const char *const *fix, size_t n, double course, int then, fms_answer *a);
void fms_filed(sbx_sim *s, ac *c);                         /* its altitudes are its own from now on */

/* ---- fmshome.c -------------------------------------------------------------------------------- */

/* The airport that it goes to is worked from now on: it waits for its approach before that begins. Or nobody works it any more: it
 * gets an approach, and lands by itself. What somebody told it stays. */
void fms_waits_there(sbx_sim *s, ac *c);
void fms_by_itself(sbx_sim *s, ac *c);
void fms_uncleared(ac *c);                                 /* not cleared for an approach any more: it keeps the altitude it has */
void fdest_keep_approach(fdraft *d, const fplan *was);     /* behind a new way to the same airport: how it goes on from there is not known */

/* ---- fmsdest.c -------------------------------------------------------------------------------- */

int fms_elsewhere(const sbx_sim *s, const ac *c, const fplan *p); /* it goes to an airport where nobody controls it: not one that is worked,
                                                            * nor one where somebody has cleared it. c: whose plan that is or will be, or NULL */
int fms_not_here(const sbx_sim *s, const fplan *p);        /* it goes to another airport than s->f, whose runways these are */
double fms_ground(const sbx_sim *s, const ac *c);          /* the altitude of the ground: of the airport it is at */
double fms_field(const sbx_sim *s, const ac *c, const fplan *p); /* the altitude of the airport it goes to */
/* That airport is its destination now, without the arrival, the approach and the runway of the one before: only the names, its legs are
 * for the caller. NULL: the one it has. Where that is, is h.there then. */
void fdest_goes_to(sbx_sim *s, fdraft *d, const char *airport);
int fdest_is_airport(const fplan *h, const fleg *l);       /* the leg is for its destination itself, which is no part of a way to a runway */
void fdest_complete(sbx_sim *s, const ac *c, fdraft *d, fms_answer *a); /* to where nobody controls it: the arrival and the approach that nobody will say */
int fms_there(sbx_sim *s, ac *c, int ended);               /* it has landed where nobody works and leaves the session: 1. ended: its plan has */
void fms_adrift(sbx_sim *s, ac *c);                        /* nobody leads it, and it is far away: it leaves too */
void fms_down_in_time(sbx_sim *s, ac *c);                  /* by itself, when that is its own business */
/* Where its descent is to end, along the legs before `end`: as high as it is usual so far from the airport, but within what is published.
 * away: nobody controls it there. */
double fms_down_to(const sbx_sim *s, const ac *c, size_t end, int away);
void fms_no_vectors(sbx_sim *s, ac *c);                    /* every step on a leg that the instructor ends */
int fms_end_hold(const sbx_sim *s, const ac *c, size_t done, fleg *out); /* behind leg `done` it waits in a hold for its approach: 1, that one */

/* ---- fmsroute.c, fmsproc.c ---------------------------------------------------------------- */

/* Behind the legs of d: the legs of a route of a procedure. The first one is the last one there if that is the same place, or
 * comes straight after it, or (gap) nothing leads there. */
void froute_add(sbx_sim *s, fdraft *d, const sbx_nav_route *r, size_t from, int sec, int gap);
int froute_sid(sbx_sim *s, fdraft *d, const char *id, const char *trans, const char *runway);   /* in place of the one in it: 0, -1 */
int froute_star(sbx_sim *s, fdraft *d, const char *id, const char *trans, const char *runway);
int froute_means(const fdraft *d, size_t i, const sbx_nav_pt *q); /* leg i, the last of the route, means q: another place has its name too */
/* The arrival it has, for another runway. *leg: the one it flies, before and after; what was told there stays. 0, or -1: d is as it was. */
int froute_refit(sbx_sim *s, fdraft *d, int *leg, const char *runway);
/* The same departure for another runway: one that leads from there to where that one does. Fills in id and trans: 0, or -1. */
int froute_sid_like(sbx_sim *s, const fdraft *d, const char *was, const char *was_trans, const char *runway, char id[8], char trans[6]);
/* The one it means: "NUGRA1A", or another issue of it "NUGRA2A". NULL */
const char *froute_find(sbx_sim *s, const char *apt, int kind, const char *name);
const sbx_nav_route *fapp_best(sbx_sim *s, const char *apt, const char *name, int *rank); /* the final of the best one; rank: less is better */
int fapp_joins(sbx_sim *s, const char *apt, const sbx_nav_route *f, const fdraft *d); /* it begins at a fix of the arrival in d */
void fapp_append(sbx_sim *s, fdraft *d, const char *apt, const sbx_nav_route *f); /* behind the route, joined to it */
/* airport: the approach is one of that airport; NULL: of the one that the name means (fapp_airport). Another one than its plan's is its
 * destination from then on: in the air the old way there is gone. */
int fapp_load(sbx_sim *s, ac *c, const char *name, const char *from, int cleared, const char *airport, fms_answer *a);

/* ---- the path of a leg: fmspath.c ----------------------------------------------------------- */

typedef struct {             /* who flies it, and in which wind */
    double kt;               /* true airspeed */
    double r;                /* feet over the ground: of its usual turn at that speed; in a wind the widest, with all of that behind it */
    double hold_r;           /* ...of its turns in a hold */
    double roll;             /* feet it flies before a turn really begins */
    double alt_ft;
    sbx_uv w;                /* 0: calm */
    double pull;             /* ft/s2 across its way in such a turn; 0: all turns are to have the radius r */
} fcond;
double fcond_r(const fcond *k, double h, double deg);      /* the radius of a turn from course h on, deg to the right (< 0: left) */
double fcond_way(const fcond *k, double hdg);              /* the course over the ground that a heading leads along */
void fpath_leg(const fplan *p, size_t i, int how, double crs, const gpose *from, const fcond *k, fway *out);
/* From its fix: once round and back. again: not for the first time, which is the entry. */
void fpath_hold(const fplan *p, size_t i, const gpose *from, const fcond *k, int again, fway *out);
void fpath_hold_end(const fplan *p, size_t i, const gpose *from, const fcond *k, fway *out); /* now back to its fix */
int fpath_begins(const fplan *p, size_t i, sbx_pt at, double *crs); /* the course of leg i where it begins, if that is there: 0 or -1 */
double fpath_hold_leg(const fleg *l, const fcond *k);      /* feet of its straight part */
/* How long before the end of leg i, where it flies with the course crs, the turn to the next one begins. 0: over the fix. */
double fpath_lead(const fplan *p, size_t i, const fway *w, const fcond *k);
int fpath_line(const fplan *p, size_t i, sbx_pt *at, double *crs); /* the line it flies along, and which way there: 0, or -1: it has none */
gpose fseg_at(const fseg *g, double s);
gpose fway_end(const fway *w, const gpose *from);
double fway_len(const fway *w);
/* Where a place is beside a piece: feet along it (of a turn: near `near`), feet right of it, and its course there. */
double fseg_where(const fseg *g, sbx_pt at, double near, double *right, double *crs);
int fterm_ends_at_fix(int term);                           /* such a leg does, when it has one */
int fterm_heading(int term);                               /* a published heading, no course: it drifts there */
int fleg_ends_at_fix(const fleg *l);
int fleg_open(const fleg *l);                              /* FM, VM: the instructor ends it */
#define FMS_VECTORS_S 180.0                                /* so long a departure waits there for a heading, then it goes on along its route */
int fleg_is_hold(const fleg *l);

/* ---- flying it: fmsfly.c, fmsvert.c --------------------------------------------------------- */

void fms_step(sbx_sim *s, ac *c, want *w);                 /* NAV_FMS */
int fms_beside(const ac *c, size_t leg);                   /* an offset holds on that leg: not to a hold, not on an approach */
void fms_watch(sbx_sim *s, ac *c);                         /* another ac.nav: has it met the line it waits for? */
/* An approach that begins with a hold goes on after its entry. An entry that had no room for the course can come over the fix farther off
 * it than this: then once more round, to be on the course before the approach goes down (AIM 5-4-9: the pilot may, and says so). */
#define HOLD_OFF_DEG 30.0
#define FMS_JOIN_DEG 95.0                                  /* the widest angle at which it turns onto a final */
/* While it is to join a course (fms.join): 1, its heading leads it there, at *at (or NULL); 0, it will not join, but fly on. */
int fms_will_join(const ac *c, gpose *at);
fcond fms_cond(const ac *c, double tas);                   /* where it is */
fcond fms_cond_in(const ac *c, double tas, double alt, sbx_uv w);
gpose fms_pose(const ac *c);
double fms_ahead(const ac *c, size_t leg);                 /* feet along the plan to the end of that leg */
double fms_to_runway(const ac *c);                         /* feet to the threshold its approach leads to; < 0: not known */
double fms_glide_at(const sbx_sim *s, const ac *c, double ft); /* the altitude of its glide path so far before the threshold */
void fms_vertical(sbx_sim *s, ac *c, want *w);
double fms_mach_kt(const ac *c); /* the Mach number that it was told, 0: none */
double fms_knots(sbx_sim *s, const ac *c, double *most); /* most, or NULL: what is published there, 1e9: nothing */
double fms_climb_fpm(const ac *c, double alt);             /* as it usually climbs there */
double fms_holding_kt(const ac *c, const fleg *l, double alt); /* the most in that hold */
void fms_off_plan(sbx_sim *s, ac *c, want *w);             /* another ac.nav: the rate and the speed that were told, over what it does by itself */
void fms_speed_until(ac *c, double ft);                    /* so far from the runway (< 0: not known): is the speed that was told over? */
void fms_passed(ac *c, size_t leg);                        /* it has flown that leg: its limits hold from there, or are over */
void fms_goal(sbx_sim *s, ac *c);                          /* fms.goal after a command, before the next step */
int fms_beyond(const ac *c, const fplan *p, int i);        /* it is over the fix of leg i already, or just past it: i + 1, else i */
int fms_airborne(sbx_sim *s, ac *c);                       /* after the take-off: 1: it follows its departure */
int fms_around(sbx_sim *s, ac *c);                         /* going around: 1: along the published missed approach */
void fms_landed(ac *c);                                    /* on the ground: the plan is done with, unless it takes off again */
int fms_climbing(const fleg *l);                           /* of a departure or a missed approach */

/* ---- fmstop.c --------------------------------------------------------------------------------- */

enum { FTOP_NONE = 0,                                      /* it has no departure */
       FTOP_TOLD,                                          /* the altitude it was told itself */
       FTOP_SET,                                           /* `topalt`: the one set for that departure */
       FTOP_PATH,                                          /* its path ends at, or at or below, that altitude */
       FTOP_AIRPORT };                                     /* the airport's initial climb */
int fms_top_set(const sbx_sim *s, const char *apt, const char *sid); /* feet, -1: none is set */
int fms_set_top(sbx_sim *s, const char *apt, const char *sid, int ft); /* ft < 0: none. -1: there are too many */
int fms_sid_paths(sbx_sim *s, const char *apt, const char *sid, int *low, int *high); /* where its paths end; 0: at no altitude */
double fms_sid_top(const sbx_sim *s, const ac *c, int *by); /* of the departure in its plan, whatever it was told itself */
double fms_departs_to(const sbx_sim *s, ac *c);            /* it takes off: so high it climbs */
void fms_follow_top(sbx_sim *s, ac *c);                    /* another departure, or another altitude for it */
double fms_climbs_to(const sbx_sim *s, const ac *c, int *by); /* on its departure or before it; < 0: neither */

/* ---- on its way already: fmsalong.c ------------------------------------------------------------ */

/* A place on the way of a plan. */
enum { FSPOT_USUAL = 0,      /* where an instructor wants one, most of the time: fms_spot_at */
       FSPOT_NAME, FSPOT_SHARE };
typedef struct {
    int kind;                /* FSPOT_* */
    char name[12];           /* a fix of it, its departure or arrival (where that begins), or the airport at either end */
    double nm;               /* so many miles behind that, < 0: before it */
    double share;            /* 0..1 of the way */
} fms_spot;
#define FSPOT_BEFORE 10.0                                  /* miles before the first fix of its arrival; */
#define FSPOT_OUT 40.0                                     /* without one before its destination; and after a departure without a SID */
#define FMS_AREA_NM 120.0                                  /* so far around its airport is a session's area */
int fms_spot_read(const char *w, fms_spot *o);             /* "LUMIX", "LUMIX-20", "XXDB-60", "LUMIX+5", "40%": 0, or -1: not such a word */

/* The way of a plan: miles from where it begins. Behind its last fix there is no place. */
typedef struct fms_line fms_line;
fms_line *fms_line_of(sbx_sim *s, const ac *c);            /* NULL: no memory, too much looked at, or no fix in the plan */
void fms_line_free(fms_line *o);
double fms_line_least(const fms_line *o);                  /* the first place that there is */
int fms_line_has(const fms_line *o, const ac *c, const char *name, double *x); /* the miles to that name: 1, or 0 */
int fms_spot_at(sbx_sim *s, const ac *c, const fms_line *o, const fms_spot *w, double *x, fms_answer *a); /* 0; -1: err; 1: err, no such name on it */
/* It is there now, as if it had flown there by itself, up to its filed level and down in time: altitude, speed, heading, and what is
 * behind it is passed. alt >= 0: at that altitude, which it keeps until it is told. joins: the fix that it flies to. */
int fms_begin(sbx_sim *s, ac *c, const fms_line *o, double x, double alt, fms_answer *a);
#define FMS_ROOM_NM 3.0                                    /* nobody begins nearer to another one than that, */
#define FMS_ROOM_FT 900.0                                  /* unless one of them is so much higher; */
#define FMS_ROOM_UP_FT 4000.0                              /* on the same way, while the lower one climbs or the higher one descends, so much */
double fms_room(const sbx_sim *s, const ac *c, const fms_line *o, double x, double gap, int in_trail, const ac **who);

/* ---- fmsview.c -------------------------------------------------------------------------------- */

#define FMS_DRAW_ALT 400.0                                 /* above the field at the end of the runway */
void fms_publish(ac *c);                                   /* what sbx_ac says of it */
size_t fms_first_shown(const ac *c);                       /* the first leg in sbx_fms.leg */

#endif

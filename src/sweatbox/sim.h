/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox's simulation: some airports, their aircraft, and the commands that
 * move them (docs/sweatbox.md).
 *
 * PURE and deterministic: no I/O, clock, threads or global state. The owner
 * steps it SBX_STEP_MS at a time; randomness comes from the seed. Same seed,
 * files, commands and steps: same scenario. The server runs one per session
 * (src/v2srv/sweatbox.c); the editors use the same code to try a taxi route.
 *
 * Everything an operator can do is a command line (cmd.h, sbx_sim_command).
 */
#ifndef OPENFSD_SWEATBOX_SIM_H
#define OPENFSD_SWEATBOX_SIM_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"
#include "core/text.h"
#include "sweatbox/air.h"
#include "sweatbox/apt.h"
#include "sweatbox/clearance.h"
#include "sweatbox/types.h"

#define SBX_STEP_MS 200u
#define SBX_SIM_MAX_AIRCRAFT 500u
#define SBX_HISTORY_BYTES (32u * 1024u * 1024u)
#define SBX_TAXI_MAX_STEPS 100u
#define SBX_MAX_HOLDS 10u     /* hold short points of a taxi instruction, the departure runway included */

typedef struct sbx_sim sbx_sim;
typedef struct sbx_field sbx_field;             /* an airport, its file and its taxi graph. Never changes once made; counted */

/* What an aircraft is doing. */
typedef enum {
    SBX_ST_PARKED = 1,
    SBX_ST_TAXI,             /* moving on the ground */
    SBX_ST_HOLD,             /* told to hold position, or waiting for further taxi */
    SBX_ST_HOLD_SHORT,       /* of hold_short */
    SBX_ST_FOLLOW,           /* stopped behind someone (spacing) */
    SBX_ST_POSITION,         /* lined up on the runway, or on the way there to line up */
    SBX_ST_TAKEOFF,          /* rolling until the wheels leave the ground */
    SBX_ST_DEPARTING,        /* climbing out */
    SBX_ST_FLYING,           /* where the instructor sent it */
    SBX_ST_UPWIND, SBX_ST_CROSSWIND, SBX_ST_DOWNWIND, SBX_ST_BASE, SBX_ST_FINAL,
    SBX_ST_LANDING,          /* on the runway, slowing down */
    SBX_ST_STOPPED,          /* on the runway: stop and go, land and hold short */
    SBX_ST_CLEARING,         /* leaving the runway */
    SBX_ST_CLEAR,            /* off the runway, waiting for taxi instructions */
    SBX_ST_COUNT
} sbx_status;

enum { SBX_CIRCUIT_SHORT = 1 /* a short approach */, SBX_CIRCUIT_EXTENDS = 2 /* this leg, until it is told to turn */,
       SBX_CIRCUIT_270 = 4 /* it will turn to the next leg by a 270 */ };

enum { SBX_XPDR_STANDBY = 0, SBX_XPDR_NORMAL = 1, SBX_XPDR_IDENT = 2 };
enum { SBX_LAND_FULL_STOP = 0, SBX_LAND_TOUCH_GO = 1, SBX_LAND_STOP_GO = 2, SBX_LAND_LOW_APP = 3 };

enum { SBX_WAITS_NO = 0,
       SBX_WAITS_BEHIND,     /* it stands behind another one, and goes on when that does */
       SBX_WAITS_YOU,        /* nothing happens until the instructor gives an instruction */
       SBX_WAITS_HELD        /* it stands because it was told to hold position */ };

enum { SBX_TOD_NONE = 0,     /* it does not cruise, or nothing leads it down */
       SBX_TOD_ITSELF,       /* it goes down there by itself */
       SBX_TOD_TOLD          /* only when it is told to */ };

enum { SBX_CLR_NEEDS_NONE = 0, /* it flies VFR, or in the circuit, or has landed, or took off without one */
       SBX_CLR_WAITS,        /* it is going to leave by instruments, and has no clearance yet */
       SBX_CLR_GIVEN };

/* An aircraft as others see it. */
typedef struct {
    uint32_t id;             /* 1.., never given again in this simulation */
    char callsign[SBX_CALLSIGN_MAX + 1];
    char type[SBX_TYPE_MAX + 1];
    char engine, weight, rules;
    char dep[8], arr[8];
    int cruise_ft;
    char route[SBX_ROUTE_MAX + 1];
    char remarks[SBX_REMARKS_MAX + 1];
    uint32_t plan_rev;       /* +1 with every change of the plan's fields */
    int rerouted;            /* 1: an operator has given it another route since `route` was filed */
    int squawk, xpdr;        /* 1200; SBX_XPDR_* */
    char at[8];              /* the airport of the session that it belongs to: names of runways and stands are of that one. "" without any */
    /* where and how, now */
    sbx_pt pos;
    double alt_ft;
    double hdg, track;       /* true; in a wind they differ */
    double pitch, bank;      /* nose up, right wing down */
    double gs_kt, vs_fpm;
    double ias_kt;           /* indicated airspeed; on the ground the ground speed */
    double turn_dps;         /* change of heading, right positive */
    double track_dps;        /* and of track */
    int on_ground;
    uint32_t jumps;          /* +1 whenever it was put somewhere else at once: do not glide */
    int gear_down, lights_landing, lights_strobe, engines_on;
    int flaps;               /* percent */
    /* what it is doing, for people */
    sbx_status st;
    char status[64];         /* "Holding short of 27" */
    char todo[96];           /* the instruction: "Taxi to 27 via A B, hold short 33L" */
    char runway[SBX_NAME_MAX + 1];      /* departing from or landing on, "": also the one that its approach clearance ends at */
    char hold_short[SBX_NAME_MAX + 1];  /* waiting at it now, "" */
    /* what it was told; < 0: nothing */
    double want_hdg;         /* magnetic */
    double want_alt, want_kt; /* want_kt on the ground: the taxi speed (`tspd`) */
    int todo_told;           /* `todo` says want_alt and want_kt */
    int landing;             /* SBX_LAND_* */
    int cleared_takeoff;
    int traffic;             /* -1 left, 1 right, 0 not in the pattern */
    unsigned circuit;        /* in the pattern: SBX_CIRCUIT_* together, what it was told about this round */
    double circuit_nm;       /* and its size (`ps`), 0: it is not in one */
    char on[SBX_NAME_MAX + 1]; /* the parking space, taxiway or runway it is on, ""; a runway it uses is
                                * "28L", one it only crosses or stands on "10R/28L" */
    /* the way it drives along (sbx_sim_way): */
    uint32_t way;            /* its number, another one for each; 0: none */
    double way_ft;           /* so far along it */
    unsigned way_held;       /* bit by bit the holds that still hold it */
    uint32_t then;           /* the way that it was told for after that, or for after its landing (sbx_sim_then): its number; 0: none */
    /* flying by a flight plan (sbx_sim_fms): */
    uint32_t fms;            /* its number, another one for each plan; 0: none */
    int fms_leg;             /* the leg it flies, an index into sbx_fms.leg; -1: not along the plan now */
    int lnav, vnav;          /* LNAV_*, VNAV_* (fms.h) */
    char next[12];           /* the fix it flies to, "" */
    double next_nm, next_s;  /* how far, and seconds to go; < 0 not known */
    char approach[8];        /* the approach in its plan, "" */
    int app_cleared;         /* cleared for it: 1, for the localizer only: 2 */
    int missed;              /* 1: it flies the missed approach of its plan */
    double sid_top;          /* with a departure that it has not flown yet: feet, where its climb on it ends; 0: none */
    int sid_top_by;          /* and why there: FTOP_* (fms.h) */
    /* the top of descent, while it cruises along its plan (fmsvert.c): */
    int tod;                 /* SBX_TOD_* */
    double tod_nm;           /* so many miles ahead along the plan; < 0: it is past it, and still waits for its descent */
    int tod_due;             /* 1: near or past it, and nobody has told it to go down */
    /* where it leaves the runway after the landing, as it was told, until it has left it: */
    char exit[SBX_NAME_MAX + 1]; /* along that taxiway, "": it was told none */
    int exit_side;           /* to that side: -1 left, 1 right; 0: it was told none */
    /* does it go on by itself? (waits.c) */
    int waits;               /* SBX_WAITS_* */
    uint32_t waits_s;        /* since then: seconds of the simulation's time; 0 with SBX_WAITS_NO */
    char behind[SBX_CALLSIGN_MAX + 1]; /* it stands behind that one (SBX_ST_FOLLOW), or lands behind it; "" */
    /* what a controller has said, only to be seen: it lands without the one and flies the same with the other */
    int cleared_land;        /* 1: `cl`, and it still comes down to that runway */
    char contact[24];        /* `contact`: who the pilot talks to now, "TOWER 118.6"; "": nobody has said */
    uint32_t contact_khz;    /* the frequency in it, 0: none */
    /* its IFR clearance (clearance.h) */
    int clearance;           /* SBX_CLR_NEEDS_NONE.. */
    char clr[SBX_CLR_MAX + 1u]; /* the words of `clr`, "": none. Also in the air, until it has landed */
} sbx_ac;

/* Lines for the operators that no command asked for. */
enum { SBX_SAY_REPORT = 1, /* a pilot's: "Holding short of 27." */
       SBX_SAY_NOTICE,     /* the simulation's own: "Deleted: reached parking space A1." */
       SBX_SAY_RADIO       /* what the pilot says on the frequency given with `say` (freq_khz) */ };

typedef struct {
    uint64_t seed;
    unsigned max_aircraft;   /* 0: SBX_SIM_MAX_AIRCRAFT */
    size_t history_bytes;    /* what the past to go back to may take, the oldest goes first; 0: SBX_HISTORY_BYTES */
    int real_wind;           /* 1: it has the real wind until somebody sets another, also when it was saved before there was any */
    text_lang lang;          /* what it says is in this language */
    void *ud;
    /* May the callsign be used (nobody else on the network has it)? NULL: yes. */
    int (*callsign_free)(void *ud, const char *callsign);
    /* Where is this airport, which its navigation data does not have? 1 and the place, or 0. NULL: nobody knows more than that data. */
    int (*where)(void *ud, const char *icao, sbx_pt *pos);
    /* id 0: about no aircraft. The aircraft still exists during the call. Must not
     * call back into the simulation. */
    void (*say)(void *ud, int kind, uint32_t id, uint32_t freq_khz, const char *text);
} sbx_sim_config;

sbx_sim *sbx_sim_new(const sbx_sim_config *cfg);
void sbx_sim_free(sbx_sim *s);
/* From now on it speaks this language: the one it is for has come back with another. */
void sbx_sim_set_lang(sbx_sim *s, text_lang lang);
/* For `say`, during the call: the part of a notice that is the same when other aircraft
 * have the same problem, so that many can be told together: "No taxiway Q." of
 * "taxi q: No taxiway Q.", and of "EIN123: ..." what follows the callsign. */
const char *sbx_sim_alike(const sbx_sim *s, const char *text);

/* An airport from its file, in either format (native.h), made ready for simulations: takes long for a large one, and any thread can do
 * it. The file's bytes are kept: a session is saved with them. NULL with a reason in err. The counts belong to the thread that has
 * the simulations. */
sbx_field *sbx_field_make(slice file, text_lang lang, char *err, size_t cap);
sbx_field *sbx_field_keep(sbx_field *f);
void sbx_field_drop(sbx_field *f);              /* NULL is allowed */
const sbx_apt *sbx_field_apt(const sbx_field *f);
slice sbx_field_file(const sbx_field *f);       /* empty when it was not made from one */
size_t sbx_field_bytes(const sbx_field *f);     /* of memory that it takes, about */

/* Load (or replace, only while there are no aircraft) the airport: copied. It is the only one then.
 * 0, or -1 with a reason in err. */
int sbx_sim_set_airport(sbx_sim *s, const sbx_apt *a, char *err, size_t cap);
/* The same from the airport's file, in either format (native.h). Its bytes are
 * kept: a session is saved with them. Without them (sbx_sim_set_airport)
 * sbx_sim_save writes the airport anew, which takes long for a large one. */
int sbx_sim_set_airport_file(sbx_sim *s, slice file, char *err, size_t cap);
/* Move the airport of `from`, with its file, into s: no copying, so that another
 * thread can prepare it in a simulation of its own. Refused while s has
 * aircraft. s keeps everything else; `from` has no airport and no aircraft
 * afterwards. 0, or -1 with a reason in err, and nothing has changed. */
int sbx_sim_take_airport(sbx_sim *s, sbx_sim *from, char *err, size_t cap);
/* The same with one that is made already: a count more of it, that of the caller stays the caller's. */
int sbx_sim_only_field(sbx_sim *s, sbx_field *f, char *err, size_t cap);
const sbx_apt *sbx_sim_airport(const sbx_sim *s);   /* the first one, "primary". NULL: none yet */

/* ---- several airports ------------------------------------------------------------ */

/* The first airport stays. Others are put in while it runs, when sbx_sim_needs asks for them or somebody wants to work there, and are
 * taken out again when nothing has to do with them. Every aircraft belongs to one of them (sbx_ac.at). Those without a flight plan
 * and those that go elsewhere belong to the nearest; one that arrives, to its destination from 40 NM on.
 *
 * At an airport that somebody works everything waits for clearances. At any other one aircraft land and leave the session by themselves,
 * except those that were cleared there by a command.
 *
 * A name in a command is one of the airport that the aircraft belongs to, or that sbx_sim_here says. An airport in front of it means
 * that one: "ksfo/28r", "@ksfo/b12", "ksfo/ils28r".
 *
 * What is put in, taken out or worked is not part of the past that sbx_sim_rewind goes back to. */
typedef struct {
    const sbx_field *f;      /* valid until it is taken out */
    char icao[8];
    uint8_t primary, worked;
    uint32_t aircraft;       /* belong to it */
    uint32_t inbound;        /* in the air on their way to it, and nearer than 60 NM */
    uint32_t waiting;        /* of a scenario, still to come */
} sbx_sim_place;
size_t sbx_sim_places(const sbx_sim *s, sbx_sim_place out[SBX_SIM_FIELDS]);
/* A count more of it: that of the caller stays the caller's. When there are 16 already, the one that nothing has needed for the longest
 * time makes room. An airport that is there gets another layout, while nothing belongs to it. Without any airport it becomes the first.
 * 0, or -1 with the reason in err. */
int sbx_sim_add_field(sbx_sim *s, sbx_field *f, char *err, size_t cap);
/* The airport with this code ("": the first) was made from the very same file as f: it has f from now on, and its own goes. So that
 * several simulations have one layout in memory. 1, or 0: it is not there, or not the same. */
int sbx_sim_share_field(sbx_sim *s, const char *icao, sbx_field *f);
sbx_field *sbx_sim_field(const sbx_sim *s, const char *icao); /* of that airport, "": the first. NULL: it is not there */
int sbx_sim_drop_field(sbx_sim *s, const char *icao);   /* 0: it is not there any more. -1: something still needs it, or the past does */
int sbx_sim_work(sbx_sim *s, const char *icao, int on); /* 0, or -1: it is not loaded, or it is the last one that is worked */
/* The airport that the next commands are about when they name neither an aircraft nor an airport: where whoever gives them works. Say it
 * before a command. "", or one that is not loaded: the first one. */
void sbx_sim_here(sbx_sim *s, const char *icao);

enum { SBX_NEED_INBOUND = 1, /* one comes to it or has left it, and is nearer than 40 NM */
       SBX_NEED_LOW,         /* one without a flight plan flies low near it: nobody asked for that airport */
       SBX_NEED_WAITING      /* an aircraft of a scenario is still to come to it: the session was loaded without its layout (sbx_sim_load_with) */ };
typedef struct {
    char icao[8];
    sbx_pt pos;              /* 0 0: not known */
    uint8_t why;             /* SBX_NEED_* */
} sbx_need;
/* The airports that are not loaded and should be, the most urgent first. Ask every 5 s or so. */
size_t sbx_sim_needs(const sbx_sim *s, sbx_need *out, size_t cap);
/* Does this command name an airport in front of something, which has to be loaded first? 1 and which one, or 0. Nothing else about the
 * line is looked at. */
int sbx_sim_line_wants(const sbx_sim *s, uint32_t id, const char *line, char icao[8]);

/* Add a scenario's aircraft to those there and pause, as TWRTrainer does.
 * Those with a delay come once it has passed. Returns how many were added
 * (waiting ones included); problems go to issues (surface = the entry). What
 * takes long comes afterwards, as work for the step, also while paused: the
 * first commands of its aircraft, and at a large airport some of the aircraft.
 * What goes wrong with those is said (SBX_SAY_NOTICE).
 * A scenario that spans airports: get and add all of sbx_air_airports first (sbx_sim_add_field), those that travel in it (own_airport,
 * more[].layout) from there. Somebody works at all of them from then on, but for those that it says run by themselves. Aircraft at an
 * airport that is not loaded are left out, each with an issue. */
int sbx_sim_add_scenario(sbx_sim *s, const sbx_air *air, sbx_issues *issues);
/* The aircraft now as a scenario (TWRTrainer's "Generate Aircraft File"). Layouts are not in it: who wants one to travel along puts a copy
 * into sbx_air.own_airport or sbx_air_more(...)->layout. */
int sbx_sim_to_scenario(const sbx_sim *s, sbx_air *out);

/* SBX_STEP_MS pass. Nothing moves while paused.
 *
 * Before anything moves, what is due is done: commands that waited (`in`), the
 * first commands of a scenario's aircraft (these also while paused), aircraft
 * whose time has come. sbx_sim_step does all of it; a thousand of them can take
 * seconds. For a thread that has other things to do there is
 * sbx_sim_step_some: it asks `more` after each piece of work (a command: a few
 * milliseconds at worst), and when that returns 0 it stops there and returns 0.
 * The next call goes on with it. Meanwhile no time passes in the simulation,
 * so that what comes out is the same, however often it was stopped. Returns 1
 * when the step is over, or, paused, when nothing is left to do. */
void sbx_sim_step(sbx_sim *s);
typedef int (*sbx_more_fn)(void *ctx);
int sbx_sim_step_some(sbx_sim *s, sbx_more_fn more, void *ctx);
size_t sbx_sim_due(const sbx_sim *s);    /* how many pieces of work there are now */

/* Obey one command (no callsign in front, no ';'). id: the aircraft it is for,
 * 0 none. Text for whoever asked goes to out, a line at a time, also when it
 * was done without a word (then none). 0, or -1: refused, and the one line
 * says why. A command that is not the simulation's (SBX_C_DESK, unknown) is
 * refused like any other. First commands of a scenario that are still due for
 * this aircraft are carried out before it; when those take too long, it is
 * refused ("Its first commands are still being carried out..."). */
typedef void (*sbx_out_fn)(void *ctx, const char *line);
int sbx_sim_command(sbx_sim *s, uint32_t id, const char *line, sbx_out_fn out, void *ctx);
/* What comes now is another transmission: an approach clearance ends a speed that was given before it, not one that is given with it.
 * Without this call it is another one when time has passed. */
void sbx_sim_next_line(sbx_sim *s);
/* The time of day, UTC, seconds since midnight, for commands with a time in them (`efc 1435z`); -1: not known, and then
 * they are refused. Say it before a command. */
void sbx_sim_set_utc(sbx_sim *s, int seconds);
/* The commands that wait for an aircraft (`in`, `at`), a line for each: "At DUB: fh 120". How many; out can be NULL. */
size_t sbx_sim_told_later(const sbx_sim *s, uint32_t id, sbx_out_fn out, void *ctx);

size_t sbx_sim_count(const sbx_sim *s);
const sbx_ac *sbx_sim_at(const sbx_sim *s, size_t i);  /* in order of coming; valid until the next call */
const sbx_ac *sbx_sim_get(const sbx_sim *s, uint32_t id);
const sbx_ac *sbx_sim_find(const sbx_sim *s, const char *callsign);
int sbx_sim_delete(sbx_sim *s, uint32_t id);           /* 0 or -1 */
void sbx_sim_delete_all(sbx_sim *s);                   /* waiting ones too */
size_t sbx_sim_waiting(const sbx_sim *s, int *next_s); /* scenario aircraft still to come; seconds to the next */

/* What controllers do to an aircraft on the network, not in the language. */
int sbx_sim_amend(sbx_sim *s, uint32_t id, const char *type, const char *dep, const char *arr, int cruise_ft,
                  char rules, const char *route, const char *remarks); /* NULL, -1, 0: as it is */

typedef struct {
    int paused;
    uint32_t elapsed_ms;     /* unpaused time */
    unsigned arrivals, departures; /* TWRTrainer's `ops` */
    int delete_parked;       /* arrivals leave when they reach their parking space (0) */
    int spacing;             /* taxiing aircraft stop behind others (1) */
    int reports;             /* pilots report on the command frequency (1) */
    int taxi_kt;             /* `taxispeed`: how fast aircraft taxi at most, 0: each type its own (0) */
} sbx_sim_state;
#define SBX_TAXI_KT_MIN 5    /* `taxispeed`, `tspd` */
#define SBX_TAXI_KT_MAX 40
void sbx_sim_get_state(const sbx_sim *s, sbx_sim_state *out);
void sbx_sim_set_paused(sbx_sim *s, int paused);

/* Go back about that many seconds: everything is as it was, and paused. A moment is kept every 10 s and after each command, for
 * SBX_REWIND_S, or for less when that is more than history_bytes or 90 commands. It goes to the nearest one with all that was told until
 * the time asked for, and nothing that was told later. Returns the seconds gone back, -1 if there is nothing to go back to. (The
 * command `back`.) */
#define SBX_REWIND_S 900
int sbx_sim_rewind(sbx_sim *s, int seconds);

/* The whole session as text, airport included, and back: it goes on exactly
 * where it was, paused, without a past to rewind to. (With an airport that was
 * not given as a file, taxi routes may be some centimetres off.) Loading checks
 * everything first: -1 (err: why) and nothing has changed. Aircraft get new ids
 * when s has given some already; those whose callsign is no longer free are
 * left out, with a notice. Flight plans are in it, the navigation data is not, only
 * its name: when s has data of another name it has none afterwards, and
 * sbx_sim_nav_name says which it wants (sbx_sim_set_nav).
 * While only the first airport is in use the text is what it always was, and an openfsd that knows one airport reads it. With several it
 * is a later version, which that one refuses.
 * out->limit is the most it may have. With several airports that decides how their layouts are saved: in full when all of it fits. Else
 * those of further airports only by a name, when `name` gives one; then without pavement at airports that nobody works, then at all; and
 * then airports that nothing needs are left out. -1: it does not fit even so (out->err), or there is no airport or no memory. */
#define SBX_LAYOUT_NAME_MAX 79
/* How whoever loads the session finds exactly this file again (sbx_field_file): one line of text, such as its name and digest in a library.
 * 1, or 0: it is nowhere else, an edited layout or one that somebody only lent. Asked only when not all of them fit. */
typedef int (*sbx_layout_name_fn)(void *ctx, const sbx_field *f, char name[SBX_LAYOUT_NAME_MAX + 1]);
int sbx_sim_save_with(const sbx_sim *s, buf *out, sbx_layout_name_fn name, void *ctx);
int sbx_sim_save(const sbx_sim *s, buf *out); /* name: NULL */
/* The layout with that name, made from exactly the same file (compare the digest: surfaces are saved by their numbers). A count of it is
 * the simulation's then. NULL: it is gone, or another one now.
 * The session is loaded all the same, with a notice: aircraft on the ground there are left out, those in the air fly on, and those of a
 * scenario still to come wait until the airport is there (sbx_sim_needs asks for it, sbx_sim_add_field). Called by the thread that
 * loads; may be called for up to 15 airports. */
typedef sbx_field *(*sbx_layout_fn)(void *ctx, const char *icao, const char *name);
int sbx_sim_load_with(sbx_sim *s, slice text, sbx_layout_fn layout, void *ctx, char *err, size_t cap);
int sbx_sim_load(sbx_sim *s, slice text, char *err, size_t cap); /* layout: NULL */

/* ---- the wind (wind.h) ---------------------------------------------------------- */

/* A simulation asks nobody for the weather: whoever has it is told what is wanted, and gives it. What comes when decides how things
 * fly, and nothing else does. Real is all that nobody has set by hand (sbx_sim_config.real_wind, the command `wind`); as long as
 * there is no real weather that is calm. */
struct sbx_windgrid;
struct sbx_air_now;
void sbx_sim_wind_source(sbx_sim *s, int there); /* 1: somebody gives real weather. 0 at first, and who asks for the wind is told so */
void sbx_sim_wind_real(sbx_sim *s);              /* as the command `wind real` */
void sbx_sim_wind_everywhere(sbx_sim *s, double dir_true, double kt); /* by hand, the same at every place and altitude */
#define SBX_WIND_BEHIND_S 3600                   /* a session that was paused or put away for so long goes on with the weather of now */
#define SBX_WIND_AHEAD_S (8 * 3600)              /* no forecast is asked for that is for so much later than now: `skip` can go there, */
                                                 /* but nobody has it yet. The last one goes on */
typedef struct {
    int64_t at[2];           /* of these times (Unix seconds) it has no forecast; 0: none is missing */
    char station[32][5];     /* airports whose weather reports it wants, now and then */
    size_t nstation;
} sbx_wind_need;
/* now: Unix seconds. 1, or 0: nothing, because it has no real weather, or was paused long ago. */
int sbx_sim_wind_need(sbx_sim *s, int64_t now, sbx_wind_need *out);
void sbx_sim_wind_grid(sbx_sim *s, const struct sbx_windgrid *g); /* what it needed. It takes a reference of its own */
void sbx_sim_wind_report(sbx_sim *s, const char *icao, slice metar, int64_t now);
void sbx_sim_wind_missing(sbx_sim *s);           /* a forecast it needs cannot be had: said to the operators, once */
/* What the air does there now: of a sbx_air_now. 1, or 0: nothing blows anywhere. */
int sbx_sim_wind_at(const sbx_sim *s, sbx_pt p, double alt_ft, struct sbx_air_now *out);
/* On the ground at that airport of the session, "" or one that is not loaded: the first one. Magnetic, as `wind` says it: "270/15G25".
 * "": calm, or no airport. */
void sbx_sim_wind_text(const sbx_sim *s, const char *icao, char *out, size_t cap);
/* The same for any place and altitude: how many knots it blows there. */
double sbx_sim_wind_words(const sbx_sim *s, sbx_pt p, double alt_ft, char *out, size_t cap);
/* All of it at one airport of the session, for who shows it. */
typedef struct {
    int ft;                  /* the altitude */
    int dir, kt;             /* magnetic, 1 .. 360, or 0: calm; real winds to ten degrees */
    int hand;                /* 1: set by hand for this altitude */
} sbx_wind_row;
#define SBX_WIND_ROWS 21u    /* the standard altitudes and those set by hand, wind.h */
enum { SBX_WIND_THERE = 0,   /* there is real weather, or none is wanted */
       SBX_WIND_NO_SOURCE,   /* nobody gives it here */
       SBX_WIND_COMING, SBX_WIND_LOST /* there is no forecast: yet, or at the moment */ };
typedef struct {
    int real;                /* 0: `wind none` */
    int ground;              /* why it blows as it does on the ground, which sbx_sim_wind_text says: SBX_BLOW_* (wind.h), 0 nothing is known */
    int lack;                /* SBX_WIND_*: why something real is missing */
    int64_t made, report;    /* when the forecast and the airport's report were made, Unix seconds; 0: there is none */
    sbx_wind_row row[SBX_WIND_ROWS]; /* aloft, from low to high */
    size_t nrow;
} sbx_wind_view;
void sbx_sim_wind_view(const sbx_sim *s, const char *icao, sbx_wind_view *out); /* icao: as sbx_sim_wind_text */

/* ---- the active runway (inuse.c) ------------------------------------------------ */

/* Which runway is the active one at an airport, and why. */
enum { SBX_ACTIVE_HAND = 1,  /* the command `active` */
       SBX_ACTIVE_WIND, SBX_ACTIVE_TRAFFIC /* in a light wind */, SBX_ACTIVE_CALM /* without any: as before, or the longest */ };
/* "28L 28R 34": the active runway, and of every other one the end that is in use with it: what does not fit into cap is left out.
 * icao: "" the first airport. Returns why, 0: there is none. */
int sbx_sim_active(const sbx_sim *s, const char *icao, char *ends, size_t cap);
uint32_t sbx_sim_names(const sbx_sim *s); /* another number: what a way holds short of (sbx_sim_way) can have another name now */

/* ---- the way that an aircraft drives along ---------------------------------- */

#define SBX_WAY_POINTS 240
typedef struct {
    uint32_t no;             /* sbx_ac.way */
    int push;                /* 1: a pushback, all of it: what comes after `back` too it is pulled, by the tug */
    sbx_pt pt[SBX_WAY_POINTS]; /* within some feet of it, from its start to its end */
    size_t npt;
    size_t back;             /* up to this point it is pushed, tail first; 0: not at all */
    struct { size_t at; char name[SBX_NAME_MAX + 1]; } hold[SBX_MAX_HOLDS + 1]; /* index into pt; the bits of sbx_ac.way_held.
                                * Name "": clear of the runway that it leaves */
    size_t nhold;
    double length_ft;
} sbx_way;
int sbx_sim_way(const sbx_sim *s, uint32_t id, sbx_way *out); /* 1, or 0: it drives along none */
/* The one that comes after it: behind a pushback, or once it has landed and left the runway (then it begins on the runway, where the
 * aircraft will leave it as it looks now, and may become another one). Its number is sbx_ac.then. 1, or 0: it was told none. */
int sbx_sim_then(const sbx_sim *s, uint32_t id, sbx_way *out);

/* ---- navigation data and flight plans (navdata.h) ----------------------------- */

/* From now on its aircraft fly by this data: a reference more. NULL: none. Those who fly along a plan already go on:
 * a plan has all it needs in itself. */
struct sbx_nav;
void sbx_sim_set_nav(sbx_sim *s, const struct sbx_nav *n, const char *name); /* name: of its file, "" */
const struct sbx_nav *sbx_sim_nav(const sbx_sim *s);   /* NULL: none */
const char *sbx_sim_nav_name(const sbx_sim *s);        /* also of a session loaded whose data is not there: "" none */
#define SBX_FMS_LEGS 120
#define SBX_FMS_POINTS 400
enum { SBX_FL_DONE = 1, SBX_FL_ACTIVE = 2, SBX_FL_OVERFLY = 4, SBX_FL_HOLD = 8, SBX_FL_GAP = 16, SBX_FL_TOLD = 32 /* a limit is the operator's */,
       SBX_FL_IAF = 64, SBX_FL_FAF = 128, SBX_FL_MAP = 256, SBX_FL_OPEN = 512 /* a heading or course without an end: "(VECT)" */,
       /* what was done to the plan. Told instead of it: "on course" takes it out again. A place told in front of it */
       SBX_FL_HERE = 1024, SBX_FL_PLACE = 2048,
       SBX_FL_END = 4096 /* a GAP, and nothing is to follow */, SBX_FL_LEFT = 8192 /* DONE: passed over for the places told last. Else: flown once more after them */,
       SBX_FL_LAST = 16384 /* one of the places told last: another "direct to" takes their place */ };
typedef struct {
    char name[12];           /* "NEVRI", "(3000)" for a leg that ends at an altitude, "28L" */
    char via[8];             /* the procedure or airway, "" direct */
    unsigned char sec;       /* 0 en route, 1 SID, 2 STAR, 3 approach, 4 missed approach */
    unsigned flags;          /* SBX_FL_* */
    sbx_pt pos;              /* where it ends, as far as that is known */
    unsigned char alt;       /* SBX_ALT_* (navdata.h) */
    int alt1, alt2;
    unsigned char spd;       /* SBX_SPD_* */
    int kt;
    double crs;              /* magnetic, < 0 none */
    double nm;               /* of the leg */
    char turn;               /* 'L', 'R': the turns of a hold, or the turn onto the leg when that is published; else 0 */
} sbx_fms_leg;
typedef struct {             /* the flight plan of an aircraft, as others read it */
    uint32_t no;             /* another one for each plan; 0: none */
    char dep[5], arr[5], rwy_dep[4], rwy_arr[4];
    char sid[8], sid_trans[6], star[8], star_trans[6], app[8], app_trans[6];
    sbx_fms_leg leg[SBX_FMS_LEGS]; /* from the one it flies on, and a few before it */
    size_t nleg;
    sbx_pt pt[SBX_FMS_POINTS];     /* the line it will fly, turns, arcs and holds included */
    size_t npt;
} sbx_fms;
int sbx_sim_fms(const sbx_sim *s, uint32_t id, sbx_fms *out); /* 1, or 0: it has no plan */
/* The whole way of its plan, also what is behind it, in the miles that `add` counts with ("LUMIX-20"): the fixes, in their order. */
#define SBX_ALONG_MAX 240
typedef struct {
    char name[12];           /* what `add` calls it; "": only a bend of the way */
    unsigned char sec;       /* as in sbx_fms_leg */
    sbx_pt pos;
    double nm;               /* miles from where the way begins; < 0: before its first fix, where it comes in from outside */
} sbx_along_pt;
typedef struct {
    sbx_along_pt p[SBX_ALONG_MAX];
    size_t n;
    double least, most;      /* the first and the last place where one can begin */
    double all;              /* miles to the destination */
    double at;               /* the aircraft is there */
} sbx_along;
int sbx_sim_along(sbx_sim *s, uint32_t id, sbx_along *out); /* 1, or 0: it has no plan, or none with a fix in it */
/* One that was put in from what somebody else knows of it climbs or descends at the moment: others that begin near it keep away. */
void sbx_sim_climbs(sbx_sim *s, uint32_t id, double fpm);
/* The other way round: an aircraft of this simulation gets the plan that one of another has, as sbx_sim_fms said it there, whatever
 * had been done to it, and is on it in the same way: so that a command can be tried. NULL: it has none. How procedures lead to
 * their fixes is from the navigation data here; without it they are straight lines. 0 or -1. */
typedef struct {
    int lnav, vnav, app_cleared, missed; /* as in sbx_ac */
    double want_hdg, want_alt; /* the same; < 0 not known */
} sbx_fms_now;
int sbx_sim_take_fms(sbx_sim *s, uint32_t id, const sbx_fms *f, const sbx_fms_now *now);
/* What a command left in its plan although it is behind the aircraft already goes now, not in the next step. */
void sbx_sim_look(sbx_sim *s, uint32_t id);
/* 1: it has a flight plan, but was told something else, a heading or a circuit; fix: where it goes on along the plan when it is told
 * "own navigation" (rejoin). 0: it flies along it, has none, or nothing of it is ahead. */
int sbx_sim_off_route(const sbx_sim *s, uint32_t id, char fix[12]);

/* ---- a taxi route by itself, before anyone drives along it ------------------ */

typedef struct {
    sbx_pt *pt;              /* the way, from the start */
    size_t npt;
    size_t back;             /* as in sbx_way */
    struct { size_t at; char name[SBX_NAME_MAX + 1]; } hold[SBX_MAX_HOLDS + 1]; /* index into pt */
    size_t nhold;
    double length_ft;
    double nose;             /* where the nose points at its end, true */
    char todo[96];           /* "Taxi to 28L via F B4" */
    char note[300];          /* something that whoever asked should know, "" */
} sbx_route;

typedef struct {             /* who would taxi there */
    sbx_pt from;
    double hdg_true, gs_kt;  /* hdg_true < 0: not known, any would do */
    const char *type;        /* "A320" */
    const char *on;          /* the taxiway or runway it is on, "" */
    int parked;              /* it stands on a stand, or somewhere beside the pavement */
    int landing;             /* 1: it has landed and rolls along the runway `on`, or is on its way off it, on the taxiway `on` */
    const char *active;      /* the ends of the runways that are in use, as sbx_sim_active says them; NULL or "": not known */
} sbx_route_ac;
/* Where "taxi PATH" (or, push: "push PATH") would lead: 0, or -1 with the reason in err. ac NULL is for the airport
 * editor: from `from`, on or near a surface, by nothing but the names: each has to meet the next one ("A and C do not
 * meet."). */
int sbx_route_plan(const sbx_apt *a, sbx_pt from, const sbx_route_ac *ac, int push, const char *path, sbx_route *out,
                   text_lang lang, char *err, size_t cap);
void sbx_route_free(sbx_route *r);

#endif

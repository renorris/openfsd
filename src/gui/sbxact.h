/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What can be said to an aircraft of the sweatbox now: the few buttons of the
 * Control tab's panel, the menu with everything else, and what is said together
 * in one breath, "Heading 250, 3000 ft, cleared ILS 28L". PURE: no I/O, no
 * clock, no window.
 *
 * It begins with the situation (sca_state): what the aircraft does, by which
 * rules, along which plan, how far it is. Each has its list of instructions, the
 * likeliest first. None is ever offered that the simulation would refuse now:
 * sca_can knows for every command of sweatbox/cmd.h what the simulation asks of
 * the aircraft, as far as the server's records say it. Where they do not say it
 * (it circles already), what was told last does (sca_seen.told), and if in doubt
 * the button is left out. A command that this program does not know (an older
 * table) is not offered either: the lists may name commands that are still to come.
 *
 * Tests: tests/unit/test_gui_sbxact.c, and tests/gui/sbxui_panel.c, which brings
 * aircraft into every situation in the real simulation and says all of it.
 */
#ifndef OPENFSD_GUI_SBXACT_H
#define OPENFSD_GUI_SBXACT_H

#include "client/sweatbox.h"
#include "gui/sbxctl.h"
#include "sweatbox/apt.h"
#include "sweatbox/navdata.h"

/* An aircraft, and what is known around it. */
typedef struct {
    const v2_sbx_aircraft *a;
    const v2_sbx_fms *f;     /* its flight plan, NULL: none, or not known (yet) */
    const v2_sbx_route *r;   /* the way it taxies along, NULL: the same */
    const sbx_apt *apt;      /* the session's airport, NULL */
    const sbx_nav *nav;      /* the navigation data, NULL: it is not here */
    int data;                /* the session flies by navigation data, whoever has it */
    const char *runway;      /* the one for arrivals when the aircraft itself does not say: that somebody was told last, or sca_in_use; "" */
    int others;              /* there are other aircraft to give way to, or to follow */
    const v2_sbx_aircraft *ac; /* all of the session, itself too: whom it can land behind. NULL: nobody */
    size_t nac;
    const char *told;        /* the last instruction that it took, "fh 250; cm 7000"; "" */
    double told_s;           /* so many seconds ago */
} sca_seen;

enum { SCA_NONE = 0,
       /* on the ground */
       SCA_PARKED, SCA_PUSHED, SCA_STANDS /* on a taxiway, without a way */, SCA_TAXIES, SCA_HELD /* told to hold */, SCA_BEHIND /* another */,
       SCA_CROSSES /* holds short of what is in its way */, SCA_READY /* holds short of the runway it takes off from */, SCA_LINED_UP,
       SCA_TAKES_OFF /* cleared, up to lift-off */, SCA_LANDED /* rolls, or leaves the runway */, SCA_CLEAR /* of the runway */, SCA_STOPPED /* on it */,
       /* in the air, by a plan or by heading */
       SCA_CLIMBS, SCA_ENROUTE, SCA_ARRIVES, SCA_VECTORS /* arrives, and follows no plan; far out no approach is likely yet */, SCA_APPROACH /* cleared for it, not on final yet */,
       SCA_HOLDS, SCA_MISSED, SCA_FINAL,
       /* by sight */
       SCA_V_CLIMBS, SCA_V_FLIES, SCA_CROSSWIND, SCA_DOWNWIND, SCA_BASE, SCA_V_FINAL,
       SCA_SPOT /* a helicopter comes down to a place */,
       SCA_STATES };
int sca_state(const sca_seen *s);
int sca_wants_down(const v2_sbx_aircraft *a); /* it cruises, is near its top of descent or past it, and waits to be told to descend */

/* Would the simulation do this now? A line of one command. One that is still to be completed ("dct ") counts as its command. What
 * the server has not said yet counts as no. */
int sca_can(const sca_seen *s, const char *line);

/* In the air: can it be told to land behind that one now, "follow EIN123"? sca_can(s, "follow EIN123") says the same, "follow " whether
 * there is anybody. */
int sca_may_land_behind(const sca_seen *s, const v2_sbx_aircraft *o);

/* The numbers that can be said together with an instruction. */
enum { SCA_HDG = 1, SCA_ALT = 2, SCA_SPD = 4 };
/* The groups of the menu. */
enum { SCA_G_TURN = 0 /* and route */, SCA_G_LEVEL /* altitude, speed */, SCA_G_LAND /* approach, landing */, SCA_G_PATTERN, SCA_G_GROUND, SCA_G_RADIO,
       SCA_G_SELF /* flight plan, callsign, delete */, SCA_GROUPS };
/* Instructions that numbers change the words of, or that are no line. */
enum { SCA_SAYS = 0, SCA_CLEARS /* for an approach */, SCA_TAKEOFF, SCA_AROUND, SCA_VIA, SCA_ENTERS /* the circuit: a small form asks how */, SCA_PLAN /* its flight plan is a text to change */,
       SCA_CLEARANCE /* the form for its IFR clearance */ };

typedef struct {
    char label[96];          /* what a controller says, "Cleared ILS 28L" */
    char line[96];           /* what is sent, "app i28l"; with a blank at its end: something is still missing. "" for SCA_ENTERS, SCA_PLAN, SCA_CLEARANCE */
    int kind;                /* SCT_FIRST: the likeliest; SCT_ON: it is so already; else SCT_PLAIN */
    int group;               /* SCA_G_* */
    int takes;               /* numbers that go along with it, SCA_HDG | ... */
    int what;                /* SCA_SAYS ... */
    char arg[12];            /* the approach or runway of it */
} sca_action;

/* The buttons of the panel, the likeliest first; only the first can be SCT_FIRST. "Go around" and the ways to land are not among them. */
#define SCA_BUTTONS 8u
size_t sca_actions(const sca_seen *s, sca_action out[SCA_BUTTONS]);
int sca_go_around(const sca_seen *s, sca_action *out);        /* 1: it can */
/* The four ways to end an approach, one of them SCT_ON; 0: they do not matter now (they are said to who flies by sight). */
size_t sca_landings(const sca_seen *s, sca_action out[4]);
/* In the circuit, or on its way into it, everything about that is a choice in one of these rows, and what holds is SCT_ON: whose runway, the ends
 * that it can change to now; the side; the approach, unless it is too late for that; the size. 0: not in one, or an older server. */
enum { SCA_ROW_RUNWAY = 0, SCA_ROW_SIDE, SCA_ROW_APPROACH, SCA_ROW_SIZE, SCA_ROWS };
#define SCA_CHOICES 40u
size_t sca_circuit(const sca_seen *s, int row, sca_action out[SCA_CHOICES]);
/* Into the circuit at this runway: on which side (-1 left, 1 right), and where it begins. 0: not now. */
enum { SCA_CROSSWIND_LEG = 0, SCA_DOWNWIND_LEG, SCA_BASE_LEG, SCA_STRAIGHT_IN, SCA_PARTS };
int sca_join(const sca_seen *s, const char *runway, int side, int part, sca_action *out);
int sca_joins(const sca_seen *s, int *side);                  /* the part that is the nearest from where it is, and the side */
/* Everything that can be said now, by group; the buttons and "go around" are in it, too. */
#define SCA_ALL 128u
size_t sca_all(const sca_seen *s, sca_action *out, size_t cap);
const char *sca_group_name(int group);
/* Is it one that somebody means who writes this? Words of its label, or a command that begins so. "": yes. */
int sca_match(const sca_action *a, const char *typed);
/* How likely it is the one that is meant, of those: 3 it is this command, 2 its words begin so ("left c" is the left circuit, not to circle
 * left), 1 its command begins so, 0. */
int sca_meant(const sca_action *a, const char *typed);

/* ---- numbers ------------------------------------------------------------------------------ */

typedef struct {
    char hdg[8], alt[8], spd[8]; /* as typed: "250", "3000" or "fl120", "180"; "" none */
} sca_numbers;
int sca_number_ok(int which, const char *z);                   /* SCA_HDG, SCA_ALT or SCA_SPD */
int sca_filled(const sca_numbers *n);                          /* those that are there and make sense, SCA_HDG | ... */
/* An instruction with those numbers that go along with it. Returns them (0: *out is *a). */
int sca_with(const sca_seen *s, const sca_action *a, const sca_numbers *n, sca_action *out);
/* A procedure with a way into it, "" none, and those numbers that go along: cmd "app", "expect", "star", "sid", "return"; id "i28l"; way "nolda" or
 * "vectors"; rest: what comes after it, the runway of an arrival. said: "ILS 28L via NOLDA". Returns the numbers (0: *out is that line, and said). */
int sca_procedure(const sca_seen *s, const char *cmd, const char *id, const char *way, const char *rest, const char *said, const sca_numbers *n, sca_action *out);
/* The numbers alone; turn: -1 left, 1 right, 0 the shorter way. 0: there is none, or it takes none now. */
int sca_say_numbers(const sca_seen *s, const sca_numbers *n, int turn, sca_action *out);
/* The next number up (by > 0) or down from v, as controllers say them: 10 degrees, 1000 ft (500 below 5000), 10 kt. */
int sca_step(int which, int v, int by);
/* Which of the three cells are worth showing? In the air all; at the runway the heading, which goes along with the take-off. */
int sca_cells(const sca_seen *s);
/* What it was assigned, -1 nothing; and what takes that back, "" nothing does. */
int sca_assigned(const sca_seen *s, int which, char back[24]);

/* ---- what is likely ------------------------------------------------------------------------ */

/* The runway that it will land on, by its plan, its approach or its circuit; else the one in use; else the longest, from where it is. "" there is none. */
void sca_runway(const sca_seen *s, char out[SBX_NAME_MAX + 1]);
/* Miles from the airport's runways; 0 it has none. */
double sca_miles(const sca_seen *s);
/* The runway that most others land on, are cleared for or expect; when there are none, that the plans of most lead to, and then that most take
 * off from. fms: gives the plan of one of them, NULL; box: what it is asked with. apt: the airport. but: not this aircraft. small: for a small
 * aircraft; for larger ones it says nothing where small ones go. "" nobody. */
typedef const v2_sbx_fms *sca_fms_of(const sbxc *box, uint64_t session);
void sca_in_use(const v2_sbx_aircraft *ac, size_t n, const sbxc *box, sca_fms_of *fms, const char *apt, uint64_t but, int small, char out[SBX_NAME_MAX + 1]);
/* The runway of this airport that a line, one command, gives an aircraft in the air for its landing: "app i28l", "star xxab1a 28l", "cl 28r"; "app"
 * alone is for the one that it expects. 0: the line says nothing about that. */
int sca_lands_on(const char *line, const v2_sbx_aircraft *a, const sbx_apt *apt, const char *icao, char out[SBX_NAME_MAX + 1]);

#endif

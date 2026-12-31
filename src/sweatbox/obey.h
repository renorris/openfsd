/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Inside src/sweatbox/ only: what obey.c, which carries out the commands, and
 * obeynav.c, which has those for navigation and approaches, share. */
#ifndef OPENFSD_SWEATBOX_OBEY_H
#define OPENFSD_SWEATBOX_OBEY_H

#include "sweatbox/fms.h"

typedef struct {
    sbx_sim *s;
    uint32_t id;
    ac *c;                /* NULL for commands that need none */
    const sbx_cmd *cmd;
    const char *args;     /* without blanks around it */
    sbx_out_fn out;
    void *ctx;
    char err[400];
    char short_args[SBX_LINE_MAX + 1];
    int home;             /* names of approaches are those of the session's airport, wherever it goes to */
    int other_way;        /* it was told to climb (1) or to descend (-1), and does the other to get there: said then too */
    int took;             /* "120" was taken as FL120 (120), or as feet (-120): said when the command is done */
    int undo;             /* it is refused, but a part of it was done: the aircraft is as it was before */
    int at;               /* the airport that it names in front of a place: sbx_sim.slot, -1 none */
    char icao[8];         /* and its code */
} call;

/* ---- obey.c ------------------------------------------------------------------------ */

void obey_say(call *k, const char *text);     /* a line of the answer */
int obey_no(call *k, text_ref why);           /* refused: -1 */
int obey_no_now(call *k, text_ref why);       /* the same, with what the aircraft is doing now in front */
int obey_turn(call *k, double hdg, int dir);  /* to a true heading, dir as in ac.want_dir; on its take-off roll: for then */
int obey_altitude(call *k, double alt);       /* what `cm` does with a number */
int obey_in_circuit(const ac *c);                                /* also on its way into one */
int obey_circuit(call *k, const rwview *rv, int side);           /* into the circuit of another runway, side 0: as it fits */
int obey_downwind(call *k, const rwview *rv, int side); /* into the pattern of that runway; side -1 left, 1 right */
int obey_final(call *k, const rwview *rv);    /* `app` without navigation data: to the final by its own way */
#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
int obey_refuse(call *k, const char *fmt, ...); /* the same as obey_no with something put in */
void obey_break_off(call *k);                 /* leaves the pattern or a final, and does not sink any further */
/* A command that will be asked later has to make sense now: `in 30 LINE`, `at DUB LINE`. *cmd: which one it is in the end.
 * 0, or -1 and it is refused. */
int obey_for_later(call *k, const char *line, const sbx_cmd **cmd);

/* ---- prefix.c ------------------------------------------------------------------------ */

/* Cuts the airport off the places in args, "ksfo/28r" or "@ksfo/b12". own: the one that the command is about without. 1: there was one, icao */
int prefix_cut(const sbx_sim *s, const sbx_field *own, const sbx_cmd *cmd, char *args, char icao[8]);
int prefix_read(call *k, char *args);         /* the same for a command, into k->at and k->icao. 0, or -1 and it is refused: not loaded */
int prefix_obey(call *k);                     /* the command is about that airport, and its aircraft belongs to it. 0, or -1: refused */


/* ---- simclear.c --------------------------------------------------------------------- */

int clr_obey(call *k);                        /* the command `clr` */
void clr_in_step(const call *k, ac *c);       /* another command was obeyed that says a part of its clearance anew */

/* ---- simwind.c ---------------------------------------------------------------------- */

int wind_obey(call *k);                       /* the command `wind` */

/* ---- inuse.c ------------------------------------------------------------------------ */

int use_obey(call *k);                        /* the command `active` */
int use_word(const call *k, char rw[SBX_NAME_MAX + 1]); /* the active runway, where an aircraft was told none. -1: it does not go here, or there is none */

/* ---- obeynav.c ----------------------------------------------------------------------- */

int nav_reads_place(const char *z);           /* "28l", "@b12", "-090", "ils28l", "ils": what can be behind an airport. In small letters */
int nav_obey(call *k, int *rc);               /* 1: one of its commands, and *rc is the result */
/* What older commands can do more. NAV_NOT: this is for the command as it always was; else the result, 0 or -1. */
#define NAV_NOT 1
int nav_dct(call *k);
int nav_app(call *k);
void obey_said(const call *k, said_at *w);    /* it was given that with this transmission */
void obey_speed_now(call *k);                 /* it was just given a speed */
void obey_speed_law(call *k);                 /* and that is more than the law allows where it is: says so */
void obey_speed_over(call *k);                /* an approach or an arrival ends the one that it was given before this transmission */
int nav_ga(call *k);
int nav_cm(call *k);
int nav_spd(call *k);
int nav_turn(call *k, int dir);               /* tl DUB, tr DUB */
int nav_hold(call *k);                        /* hold DUB: in the air */
int nav_cross(call *k);                       /* cross DUB 5000: in the air */
void nav_return_waits(call *k);               /* what an order to return that waits makes of the command that was carried out */
void nav_took(call *k);                       /* how a number was understood */
/* cto: runway heading 1: that was said, and no departure. The flight plan it has filed is one it can fly from now on. */
void nav_departs(call *k, int runway_heading);
void nav_filed(call *k);                      /* after fp */
void nav_fit_departure(call *k, const char *runway, sbx_out_fn out, void *ctx); /* none is in its route: one from there to where that begins, if there is one */
void nav_watch(sbx_sim *s);                   /* every step: what `at` waits for */
void nav_says(sbx_sim *s, const ac *c, const waitfor *on); /* what was asked for with `report` */

#endif

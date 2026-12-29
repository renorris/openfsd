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
    int took;             /* "120" was taken as FL120 (120), or as feet (-120): said when the command is done */
} call;

/* ---- obey.c ------------------------------------------------------------------------ */

void obey_say(call *k, const char *text);     /* a line of the answer */
int obey_no(call *k, text_ref why);           /* refused: -1 */
int obey_no_now(call *k, text_ref why);       /* the same, with what the aircraft is doing now in front */
int obey_turn(call *k, double hdg, int dir);  /* to a true heading, dir as in ac.want_dir; on its take-off roll: for then */
int obey_altitude(call *k, double alt);       /* what `cm` does with a number */
int obey_final(call *k, const rwview *rv);    /* `app` without navigation data: to the final by its own way */
void obey_break_off(call *k);                 /* leaves the pattern or a final, and does not sink any further */
/* A command that will be asked later has to make sense now: `in 30 LINE`, `at DUB LINE`. *cmd: which one it is in the end.
 * 0, or -1 and it is refused. */
int obey_for_later(call *k, const char *line, const sbx_cmd **cmd);

/* ---- obeynav.c ----------------------------------------------------------------------- */

int nav_obey(call *k, int *rc);               /* 1: one of its commands, and *rc is the result */
/* What older commands can do more. NAV_NOT: this is for the command as it always was; else the result, 0 or -1. */
#define NAV_NOT 1
int nav_dct(call *k);
int nav_app(call *k);
int nav_ga(call *k);
int nav_cm(call *k);
int nav_spd(call *k);
int nav_turn(call *k, int dir);               /* tl DUB, tr DUB */
int nav_hold(call *k);                        /* hold DUB: in the air */
int nav_cross(call *k);                       /* cross DUB 5000: in the air */
void nav_took(call *k);                       /* how a number was understood */
/* cto: runway heading 1: that was said, and no departure. The flight plan it has filed is one it can fly from now on. */
void nav_departs(call *k, int runway_heading);
void nav_filed(call *k);                      /* after fp */
void nav_watch(sbx_sim *s);                   /* every step: what `at` waits for */
void nav_says(sbx_sim *s, const ac *c, const waitfor *on); /* what was asked for with `report` */

#endif

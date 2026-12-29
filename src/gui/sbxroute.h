/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A taxi instruction drawn on the map. The way begins at the aircraft and goes on from place to place: a click
 * leads to a place on a taxiway, a runway, a stand, a holding point or any point, and with the button held it is drawn
 * along the taxiways that the mouse follows. In between it goes as a pilot would taxi: no turning round, over runways only
 * when there is no other way, and rather straight on than through many turns.
 *
 * It becomes a command as short as it can be, "taxi f1 e1 28l": names, and a point where a way ends on a taxiway.
 * What is sent is what is drawn: each command is planned as the server will plan it (sbx_route_plan), and where that goes
 * another way than the one drawn, it gets more names or points, until it does not.
 *
 * A push back is put together in the same way: it goes over the places tail first, "push b f 53.42134/-6.27011", and at its end
 * the nose points as it came there, or to the other side: "... facing 095". Then the tug pulls it forward at the end.
 *
 * PURE: no I/O, no clocks. */
#ifndef OPENFSD_GUI_SBXROUTE_H
#define OPENFSD_GUI_SBXROUTE_H

#include "sweatbox/air.h"
#include "sweatbox/apt.h"
#include "sweatbox/sim.h"

typedef struct sbr sbr;
sbr *sbr_new(const sbx_apt *a); /* the ways of an airport, which stays as it is while this is used. NULL: no memory */
void sbr_free(sbr *g);

/* Who taxies, and where the way begins: sct_who_taxies (gui/sbxctl.h) */
typedef struct {
    sbx_route_ac ac;
    char runway[SBX_NAME_MAX + 1]; /* the runway that it has landed on or lands on, "": none */
    char exit[SBX_NAME_MAX + 1]; /* it leaves that along this taxiway, and the way begins where it will be clear of it. "": not so */
    int say_exit;               /* 1: its command always begins with that taxiway: it has a route from there already */
    int told;                   /* 1: it goes there without being told again: the command names that taxiway only when it was clicked, or
                                 * in front of another one that leads off the runway */
    int rolls;                  /* 1: it has not chosen yet where to leave the runway. The command says only what was clicked, so that it
                                 * is right wherever it leaves the runway */
    sbx_pt ahead;               /* rolls: the drawn way begins here, where it is slow enough to turn off */
    sbx_route_ac then;          /* rolls: too fast for the command, it leaves the runway by itself, and taxies from here. No type: it
                                 * does not */
    int push;                   /* 1: a tug pushes it back. Only taxiways can be clicked then, and it holds short of nothing */
    sbx_route_ac latest;        /* a way off that it was not told already has to do from here too: on the runway, on final as far along
                                 * it as it can be then. No type: from ac */
} sbr_who;
/* What of a command is planned from where the way begins: all but the exit, when the way begins beyond that taxiway. */
const char *sbr_path(const sbr_who *who, const char *path);
/* The way of a command ("taxi" or "push" is not in path), as the simulation takes it. 0 (free it with sbx_route_free), or as sbx_route_plan. */
int sbr_plan(const sbr *g, const sbr_who *who, const char *path, sbx_route *out, char *err, size_t cap);

#define SBR_STEPS 24
#define SBR_HOLDS 9
#define SBR_POINT (-1)          /* in place of a surface: the point itself, on a taxiway or not */
typedef struct {
    int surface;                /* what was clicked: a taxiway, runway, stand or holding point; or SBR_POINT */
    sbx_pt at;                  /* and where. A runway: the end that is nearer to it */
} sbr_place;

typedef struct {
    int n;                      /* the places it goes to, one after the other: clicks, and ends of what was drawn */
    char line[SBX_LINE_MAX + 1]; /* "taxi ..." as it is now */
    int exact;                  /* the command leads along the way that was drawn. 0: near it, as well as it can be said */
    struct sbr_way *x;          /* everything else */
} sbr_route;                    /* all 0: none */

/* Begin: who taxies (copied), and what is in the command line already ("taxi k "): the way goes on from there. */
void sbr_begin(sbr_route *r, const sbr_who *who, const char *line);
void sbr_end(sbr_route *r);
/* The aircraft is somewhere else by now. The line stays as it is until the next change; but when the way begins somewhere else,
 * because the aircraft leaves the runway there, it goes to the same places from there on, and the line can be another one. */
void sbr_moved(const sbr *g, sbr_route *r, const sbr_who *who);

/* A way, or what is new in one, to be drawn. Its points are good until the next call for that route. */
typedef struct {
    const sbx_pt *pt;           /* all of it, from the aircraft */
    size_t npt, from;           /* what is new begins at pt[from] */
    size_t back;                /* it is pushed back to pt[back] first (sbr_settle; a push back: always) */
    double nose;                /* a push back: where the nose points at its end, true */
    double ft;                  /* the length of that */
    double less_ft;             /* or it ends earlier than before: by so much */
    char names[96];             /* the taxiways of what is new that have a name, "F1 E1" */
    char to[SBX_NAME_MAX + 1];  /* the runway's end, stand or holding point it goes to, "" */
} sbr_piece;
/* The way there is; and the one it would be with a click on that place. 0, or -1: there is none. */
int sbr_shown(const sbr *g, sbr_route *r, sbr_piece *out);
int sbr_try(const sbr *g, sbr_route *r, const sbr_place *to, sbr_piece *out);
/* The same exactly as the aircraft would go, with its turns, and from its stand; or why a click there changes nothing: SBR_*.
 * It takes longer: for a mouse that rests. */
int sbr_settle(const sbr *g, sbr_route *r, const sbr_place *to, sbr_piece *out);

/* These change the way and its line: 0; or nothing changed, and (sbr_settle says so before) why: */
enum { SBR_NO_WAY = -1,         /* there is no way there */
       SBR_TOO_LONG = -2,       /* the command would be too long */
       SBR_LEFT_OUT = -3,       /* no command leads there and past every place that was clicked before */
       SBR_HOLDS_FULL = -4,     /* sbr_hold: it holds short of too many places already */
       SBR_NOTHING = -5 };      /* sbr_pen_up: nothing was drawn */
/* The next place. One after a runway or stand takes its place. Where the way ends already nothing changes, and it is 0. */
int sbr_click(const sbr *g, sbr_route *r, const sbr_place *to);
int sbr_undo(const sbr *g, sbr_route *r);                              /* takes back the last thing done. -1: there is none */
int sbr_can_undo(const sbr_route *r);
int sbr_hold(const sbr *g, sbr_route *r, const char *name);            /* hold short of it, or not after all */

/* A push back: which way it faces at the end. Is a click there about that? It is near the end of the way: before a place was
 * clicked beside it on the taxiway, and later within reach_ft, on the aircraft as it is drawn there. SBR_POINT, a place that is on no
 * taxiway: near the end, and clearly ahead of the nose or behind the tail. */
int sbr_by_nose(const sbr *g, sbr_route *r, const sbr_place *to, double reach_ft);
/* The nose points to the side where that place is. surface: the taxiway that was clicked, -1: none. 0, or as for a click.
 * _try: the way it would be, all of it, and its heading at the end. */
int sbr_nose_try(const sbr *g, sbr_route *r, sbx_pt toward, int surface, sbr_piece *out, int *heading);
int sbr_nose(const sbr *g, sbr_route *r, sbx_pt toward, int surface);
/* What the simulation says about the last way that could not be: in the user's language. "": nothing. */
const char *sbr_why(const sbr_route *r);

/* The places that were clicked: 1 and where, or 0: the way does not pass it any more. They can be moved. */
int sbr_mark(const sbr *g, const sbr_route *r, int i, sbx_pt *at);
int sbr_move_try(const sbr *g, sbr_route *r, int i, const sbr_place *to, sbr_piece *out); /* while the mouse holds it */
int sbr_move(const sbr *g, sbr_route *r, int i, const sbr_place *to);

/* Drawing with the button held: the way follows the mouse along the taxiways; back along itself it gets shorter.
 * from: the taxiway where it was pressed, NULL: at the way's end. anew: at the aircraft, instead of the way there is.
 * reach: how near to a taxiway the mouse has to be, in feet. */
int sbr_pen_down(const sbr *g, sbr_route *r, const sbr_place *from, int anew);
void sbr_pen_to(const sbr *g, sbr_route *r, sbx_pt at, double reach_ft);
int sbr_pen_shown(const sbr *g, sbr_route *r, sbr_piece *out);
int sbr_pen_up(const sbr *g, sbr_route *r, const sbr_place *to);       /* to: the runway or stand it was let go on, NULL: none */
void sbr_pen_cancel(sbr_route *r);

/* "53.42134/-6.27011", as a word of `taxi`: 1 and the place, or 0. */
int sbr_is_point(const char *word, size_t n, sbx_pt *at);

/* Where a way crosses runways, in its order, but not `not` (the one it goes to). */
typedef struct {
    char name[SBX_NAME_MAX + 1];
    sbx_pt at;
} sbr_cross;
size_t sbr_crossings(const sbx_apt *a, const sbx_pt *pt, size_t n, const char *not, sbr_cross *out, size_t cap);

#endif

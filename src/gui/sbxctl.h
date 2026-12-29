/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the sweatbox's Control tab knows, without a window: the list of the
 * aircraft and its order, which of them wait for the instructor, what can be
 * done with one in its state, and how a command line is completed and
 * explained. PURE. The commands and their words are those of
 * sweatbox/cmd.h; there is no second list here. The terminal (sbxcli.c)
 * completes with the same code.
 */
#ifndef OPENFSD_GUI_SBXCTL_H
#define OPENFSD_GUI_SBXCTL_H

#include "client/sweatbox.h"
#include "gui/sbxroute.h"
#include "sweatbox/apt.h"
#include "sweatbox/cmd.h"
#include "sweatbox/navdata.h"

/* ---- the window's title ------------------------------------------------------------------ */

/* what: what is shown in it (a session, a file), changed: with changes that are not saved; network: its name. "": none. */
void sct_title(char *out, size_t cap, const char *what, int changed, const char *network);
/* A session, for that: its name and its airport ("": none is loaded yet). */
void sct_session_title(char *out, size_t cap, const char *name, const char *icao);

/* ---- the list ------------------------------------------------------------------------- */

/* Does it wait for the instructor? 2: it does nothing until told (holding
 * short, clear of the runway, lined up, stopped until `go`); 1: it was told to
 * hold, or stands behind another; 0: it is on its way. */
int sct_waits(const v2_sbx_aircraft *a);

enum { SCT_BY_CALLSIGN = 0, SCT_BY_TYPE, SCT_BY_RULES, SCT_BY_STATUS, SCT_BY_TODO, SCT_BY_ALT, SCT_BY_SPEED, SCT_BY_HEADING,
       SCT_BY_SQUAWK, SCT_BY_WAITS, SCT_BY_COUNT };

typedef struct {
    v2_sbx_aircraft ac;  /* as it was last */
    int gone;            /* not there any more; still shown because the list is held */
    int out;             /* does not match the filter any more; the same */
} sct_row;

typedef struct {
    sct_row *row;
    size_t n, cap;
    int by, down;        /* SCT_BY_*; from the largest */
    char filter[64];
    /* internal */
    int was_by, was_down;
    char was_filter[64];
} sct_list;

/* Take over the aircraft. held (the mouse is over the list): nothing moves;
 * new ones come at the end, those that go stay as `gone`. Otherwise, or when the
 * order or the filter was changed: sorted anew. 0, or -1 (no memory). */
int sct_list_update(sct_list *l, const v2_sbx_aircraft *ac, size_t n, int held);
void sct_list_free(sct_list *l);
int sct_list_find(const sct_list *l, uint64_t session); /* its row, or -1 */
/* All words of the filter are in what the list says about it; "waiting",
 * "ground" and "air" are words too. */
int sct_match(const v2_sbx_aircraft *a, const char *filter);

/* ---- what can be done with an aircraft now ------------------------------------------------ */

enum { SCT_PLAIN = 0,
       SCT_FIRST,   /* what it most likely waits for */
       SCT_ASK,     /* the line needs more: into the command line, the cursor at its end */
       SCT_ON       /* it is doing that already */ };
typedef struct {
    char label[64];  /* "Line up" */
    char line[40];   /* "pos" */
    int kind;
} sct_action;
#define SCT_ACTIONS 16
/* rw: the runway chosen for joining a pattern, "" none. Never more than cap. */
size_t sct_actions(const v2_sbx_aircraft *a, const char *rw, sct_action *out, size_t cap);
/* How it flies by navigation data, of what the server says about the aircraft. All 0 and "": it does not. */
typedef struct {
    int data;            /* the session has navigation data */
    int plan;            /* it has a flight plan to fly by */
    int along;           /* it follows that now: 0 it flies a heading */
    int holding;         /* it is in a hold */
    int via;             /* it climbs or descends with the altitudes of its procedure */
    int cleared;         /* for its approach */
    char next[12];       /* the fix it flies to */
    char sid[8], star[8], app[8]; /* parts of its plan that are still ahead: "LUMI2R", "I28L" */
} sct_flight;
/* What there is to tell it about that, the likeliest first; beside sct_actions. rw: the runway chosen, "" none. */
size_t sct_nav_actions(const v2_sbx_aircraft *a, const sct_flight *f, const char *rw, sct_action *out, size_t cap);
/* The four ways to end an approach, while it makes sense to say (0: it does not). */
size_t sct_landings(const v2_sbx_aircraft *a, sct_action out[4]);
/* Is it flying, with headings, altitudes and speeds to be told? */
int sct_flies(const v2_sbx_aircraft *a);

/* Does this surface of the airport meet the runway of that name (either end; "" any runway)? For the taxiways that `exit`
 * can name. Which of them an aircraft can take is for the server to say. */
int sct_meets(const sbx_apt *apt, size_t surface, const char *rw);

/* Who taxies, and where a way for it begins that is told now, as the simulation takes a `taxi`: where it is; where it will be
 * once it has been pushed back; and after a landing where it will be clear of the runway, once it has chosen its way off that or
 * was told one. Before that the way is drawn from the place on the runway where it is slow enough to turn off (ahead), and
 * planned from where it is or will touch down. r: the way it taxies along, NULL: none is known; push: for `push`; line: the
 * command as it is so far ("taxi n4 "), which can say another way off the runway. */
void sct_who_taxies(const sbx_apt *apt, const v2_sbx_aircraft *a, const v2_sbx_route *r, int push, const char *line, sbr_who *out);

/* ---- a command line ------------------------------------------------------------------------ */

/* What a line can name. Any of these may be NULL. */
typedef struct {
    const sbx_apt *apt;
    const sbxc_view *v;
    const char *mine;    /* callsign of the aircraft it is for, "" none */
    const sbx_nav *nav;  /* navigation data of the session, for fixes, airways and procedures */
    const v2_sbx_fms *fms; /* the flight plan of the aircraft that it is for: its fixes come first */
} sct_names;

typedef struct {
    char text[64];       /* what is put in place of from..to, a blank or ", " behind it */
    char note[2 * SBX_HELP_MAX + 96]; /* "PATH [hs POINTS]  Taxi via ..." */
} sct_offer;
#define SCT_OFFERS 12

typedef struct {
    size_t from, to;     /* the word at the cursor, bytes of the line */
    size_t n;
    sct_offer v[SCT_OFFERS];
    size_t more;         /* how many there were beyond those */
    const sbx_cmd *cmd;  /* the command it is in, NULL: none yet, or there is no such command */
    size_t word;         /* where that command's word begins in the line */
    size_t p0, p1;       /* the part of cmd->params that is written next, 0 0: none */
    int unknown;         /* a command was written that does not exist */
} sct_hint;

void sct_complete(const char *line, size_t cursor, const sct_names *names, sct_hint *out);
/* Put an offer in: the new cursor, or 0 when it does not fit. */
size_t sct_take(char *line, size_t cap, const sct_hint *h, size_t i);

/* One command out of a line, ready to be sent: 1, 0 at the end, -1 with a reason
 * in err. *at begins as the line; `to` as the aircraft selected ("" none) and is
 * changed by a callsign in the line, for what follows too. */
int sct_next(const char **at, char to[16], char *cmd, size_t cap, char *err, size_t ecap);
/* Does a command go to the server with the aircraft? (`in 30 cto` does.) */
int sct_for_aircraft(const char *cmd);

/* ---- names -------------------------------------------------------------------------------- */

/* "/x/KMIA (new).apt" as a name that the server takes: "KMIA (new)". */
void sct_file_name(const char *path, char *out, size_t cap);
#define SCT_RATING 16
void sct_rating(uint32_t rating, char out[SCT_RATING]); /* "I1 (8)" */

#endif

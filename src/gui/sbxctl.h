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

/* Does it wait? V2_SBX_WAITS_*, as the simulation says it: 2: for the
 * instructor, it does nothing until told; 1: behind another (its `behind`); 3:
 * it was told to hold; 0: it is on its way, or parked. Of an older server,
 * which does not say it, what can be seen from its state. */
int sct_waits(const v2_sbx_aircraft *a);
/* For how long, in seconds, when the session's clock (v2_sbx_session) is at elapsed_s; -1: it does not wait, or the
 * server does not say since when. */
int sct_waited(const v2_sbx_aircraft *a, uint32_t elapsed_s);

/* Its situation: the groups of the list. NEW: rows that came while the list was held, under everything else. */
enum { SCT_WAITING = 0, SCT_MOVING, SCT_PARKED, SCT_NEW, SCT_GROUPS };
int sct_group(const v2_sbx_aircraft *a);

/* SITUATION: by group; who waits by how long, the longest first; the others by callsign. */
enum { SCT_BY_CALLSIGN = 0, SCT_BY_SITUATION, SCT_BY_ALT, SCT_BY_SPEED, SCT_BY_TYPE, SCT_BY_AIRPORT, SCT_BY_COUNT };

typedef struct {
    v2_sbx_aircraft ac;  /* as it was last */
    int group;           /* where it stands: SCT_WAITING.. as it was when the list was sorted */
    int gone;            /* not there any more; still shown because the list is held */
    int out;             /* does not match the filter any more; the same */
    float h;             /* for who draws it: 0 in a list sorted anew */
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

/* ---- what can be done with an aircraft now: sbxact.h -------------------------------------- */

/* How a button looks. */
enum { SCT_PLAIN = 0,
       SCT_FIRST,   /* what it most likely waits for */
       SCT_ASK,     /* the line needs more: into the command line, the cursor at its end */
       SCT_ON       /* it is doing that already */ };
/* Is it flying, with headings, altitudes and speeds to be told? */
int sct_flies(const v2_sbx_aircraft *a);

/* Does this surface of the airport meet the runway of that name (either end; "" any runway)? For the taxiways that `exit`
 * can name. Which of them an aircraft can take is for the server to say. */
int sct_meets(const sbx_apt *apt, size_t surface, const char *rw);
/* The ways off its runway that an aircraft can still take which lands, or rolls along it: `exit` takes all of these. One that it can
 * only just take may be missing. In no order. wind: the session's record of it, NULL or "" none. */
typedef struct {
    size_t surface;      /* the taxiway, */
    int side;            /* to the left (-1) or right of the runway, */
    int both;            /* and there is one of the same name on the other side: `exit` has to say which */
    sbx_pt at;           /* just off the runway */
} sct_exit;
size_t sct_exits(const sbx_apt *apt, const char *wind, const v2_sbx_aircraft *a, sct_exit *out, size_t cap);

/* The runways in use at an airport, as its record says them: "28L 28R 34", the active one first (v2_sbx_airport.runways; "" is not
 * known). Is that end one of them? The end of that runway which is, NULL: not known. And the one that a click near `at` means: the end in use,
 * unless it is close to the other end; not known, the nearer one. */
int sct_in_use(const char *runways, const char *end);
const char *sct_end_in_use(const char *runways, const sbx_surface *rw);
int sct_runway_at(const sbx_apt *apt, sbx_pt at);         /* the surface of the runway that has its pavement there, -1: none */
int sct_end_meant(const char *runways, const sbx_surface *rw, sbx_pt at); /* 0 name, 1 name2 */
/* Who taxies, and where a way for it begins that is told now, as the simulation takes a `taxi`: where it is; where it will be
 * once it has been pushed back; and after a landing where it will be clear of the runway, once it has chosen its way off that or
 * was told one. Before that the way is drawn from the place on the runway where it is slow enough to turn off (ahead), and
 * planned from where it is or will touch down. runways: those in use there, as above. r: the way it taxies along, NULL: none is known; push: for `push`; line: the
 * command as it is so far ("taxi n4 "), which can say another way off the runway. */
void sct_who_taxies(const sbx_apt *apt, const char *wind, const char *runways, const v2_sbx_aircraft *a, const v2_sbx_route *r, int push, const char *line,
                    sbr_who *out);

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

/* Where a line names another aircraft, or ends where its callsign belongs: "giveway EIN123", "follow EIN123",
 * "visual 28l behind EIN123". */
enum { SCT_NO_OTHER = 0, SCT_GIVES_WAY, SCT_FOLLOWS, SCT_BEHIND };
typedef struct {
    int what;            /* SCT_* */
    size_t at, n;        /* the callsign, bytes of the line; n == 0: not there yet */
    size_t way;          /* where `taxi` or `push` begins behind it ("giveway ein123 taxi b"), 0: there is none */
} sct_other;
void sct_names_other(const char *line, sct_other *out);
/* The aircraft that is meant by it, as the simulation takes it: a part of a callsign too that only one has, but for `visual`. NULL: none. */
const v2_sbx_aircraft *sct_other_of(const sbxc_view *v, const char *line, const sct_other *o);
/* Where the taxi route or push back of a line begins: 0, or behind the aircraft that goes first. */
size_t sct_way_at(const char *line);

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

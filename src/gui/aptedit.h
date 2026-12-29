/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The airport builder (docs/sweatbox-editors.md) without its screen: the
 * airport being edited, what is selected, what the pointer does with each
 * tool, every change, undo and redo, and what is wrong with it.
 *
 * Pure: no I/O, no clock, no threads, no drawing. ui_sbxapt.c shows it and
 * turns pixels into places (sbx_pt) and into tolerances in feet;
 * tests/unit/test_gui_aptedit.c drives it without a window.
 *
 * The rules the rest relies on:
 *   - The document changes only through these functions, and each change is one
 *     step to undo. Changes with the same key that follow each other are one
 *     step (typing in a field, a drag, arrow keys) until ape_seal. A step that
 *     changed nothing in the end is none.
 *   - A name is always valid and nobody else's: what is not, is refused with a
 *     reason, and the document stays as it was. Only taxiways share one: a
 *     taxiway that forks or has gaps is several surfaces, its parts.
 *   - `rev` names a state of the document: what is computed from it (issues,
 *     joins, a route) is computed again when it differs.
 */
#ifndef OPENFSD_GUI_APTEDIT_H
#define OPENFSD_GUI_APTEDIT_H

#include <stddef.h>

#include "core/buf.h"
#include "core/slice.h"
#include "sweatbox/apt.h"
#include "sweatbox/sim.h"

#define APE_UNDO_MAX 1000u              /* steps kept ... */
#define APE_UNDO_BYTES (128u << 20)     /* ... and their memory */
#define APE_HANDLE 6.0                  /* a stand's heading handle is this many tolerances away */
#define APE_LABEL 160u                  /* what a step did, or what a button does: a few words, in any language */
#define APE_WHY 400u                    /* a reason: one sentence for the user, in any language */
#define APE_LINKED_FT 25.0              /* points of others this close move along when one is dragged */

#define APE_MODEL_YEAR 2025.0 /* of the magnetic model, as the checks and a file without a variation have it */

typedef struct {
    int s; /* surface */
    int p; /* point, or -1: the whole surface */
} ape_ref;

/* Pavement is large and seldom changes: the states share it. */
typedef struct ape_pave ape_pave;

typedef struct {
    sbx_apt d;       /* its rings are pave's */
    ape_pave *pave;
    ape_ref *sel; /* by surface and point; a whole surface is one entry */
    size_t nsel;
    ape_ref prime; /* the one last chosen: its form is shown. s < 0: none */
    unsigned long rev;
    char label[APE_LABEL]; /* of the step that led away from this state */
} ape_state;

typedef enum { APE_T_SELECT = 0, APE_T_TAXIWAY, APE_T_RUNWAY, APE_T_PARKING, APE_T_HOLD, APE_T_ROUTE, APE_TOOLS } ape_tool;
enum { APE_M_ADD = 1, /* Shift: add to the selection; draw in steps of 15 degrees */
       APE_M_FREE = 2 /* Control (Command): do not snap, move this point alone */ };

/* What is under the pointer. */
enum { APE_H_NONE = 0, APE_H_POINT, APE_H_MID /* the middle of a selected line: drag it to add a point */, APE_H_LINE,
       APE_H_HEADING /* the handle that turns a selected stand */, APE_H_RING /* pavement, while it is not locked */ };
typedef struct {
    int kind;
    int s, p;   /* the surface (the ring); the point, or the segment's first */
    sbx_pt at;  /* the nearest place on it */
    double ft;  /* how far off */
} ape_hit;

/* Where a point lands. */
enum { APE_S_NONE = 0, APE_S_POINT, /* on a point of another surface */
       APE_S_LINE, /* on another's line: it gets a point there */
       APE_S_ANGLE /* turned to a multiple of 15 degrees */ };
typedef struct {
    int kind;
    int s, p; /* as in ape_hit */
    sbx_pt at;
} ape_snap;

/* A surface with a point within SBX_JOIN_FT of a place: aircraft can turn there. */
typedef struct {
    int s, p;
    double ft;
} ape_near;

/* Two points that make an intersection. */
typedef struct {
    ape_ref a, b;
    double ft;
} ape_cross;

/* A route being tried (APE_T_ROUTE). */
typedef struct {
    int have_start;
    sbx_pt start;
    char from[SBX_NAME_MAX + 1]; /* the parking space it starts at, "" */
    char path[256];              /* "A B 27" */
    int ok;                      /* 1: r is the way. 0: err says why not ("" nothing to try yet) */
    sbx_route r;
    char err[APE_WHY];
    unsigned long rev;           /* of the document it was planned on; 0: plan again */
    size_t end;                  /* the path from here on is the place that was clicked last; it goes when the route goes on. 0: none */
    /* what a click where the mouse is would make of it */
    char next[256];
    int next_ok;
    sbx_route next_r;
    unsigned long next_rev;
} ape_route;

/* What can be done about an issue: nothing here, a click does it, a click leads
 * to where the user does it. */
enum { APE_FIX_NONE = 0, APE_FIX_DO, APE_FIX_USER };


typedef struct {
    ape_state now;
    /* undo */
    ape_state *past;
    size_t npast, cappast;
    ape_state *future;
    size_t nfuture, capfuture;
    unsigned open_key;   /* the group that still grows, 0: none */
    int open;            /* past's last state is of a step not sealed yet */
    int nest;            /* changes now are parts of the step that is open */
    unsigned long clock; /* the last rev given out */
    unsigned long saved; /* the rev on disk; 0: none is */
    char last[APE_LABEL]; /* what the last undo or redo was about, for the status line */
    char refused[APE_WHY]; /* why a step was not taken, for the screen to say; it empties this. "" */
    /* tools */
    ape_tool tool;
    int linked;          /* points on one spot move together (1) */
    int connect;         /* what is drawn gets the intersections it crosses (1) */
    int numbers_auto;    /* a new runway is numbered by its course (1) */
    int pave_open;       /* pavement can be chosen, to remove it (0) */
    int ring;            /* the ring chosen, -1 */
    double stand_heading; /* of the stand last put or turned: the next one stands the same way; < 0: not said */
    char next[APE_TOOLS][2 * SBX_NAME_MAX + 2]; /* what the next one drawn is called; "": the model finds one */
    ape_snap snap;       /* where a click would land (ape_hover, ape_drag) */
    ape_hit over;        /* what is under the pointer */
    /* a drag */
    int drag;            /* APE_D_* */
    ape_hit grab;
    sbx_pt from, to;     /* the box's corners; the grabbed point's first place */
    ape_ref *held;       /* the points that move, and where they were */
    sbx_pt *was;
    size_t nheld, capheld;
    int moved;
    int click_only;      /* the press chose something already chosen: a click without a drag chooses it alone */
    /* a line being drawn */
    ape_snap *draft;
    size_t ndraft, capdraft;
    int draft_s;         /* the surface it goes on with, -1: a new one */
    int draft_end;       /* 0: before its first point, 1: after its last */
    ape_route route;
    /* the checks */
    sbx_issues issues;
    unsigned long checked; /* the rev they are of */
    ape_cross *cross;
    size_t ncross, capcross;
    unsigned long crossed;
} ape;

void ape_init(ape *e);
void ape_free(ape *e);

/* ---- the document as a whole ------------------------------------------------------------ */

/* Another document takes its place, nothing to undo. ape_reset moves *d into
 * the editor (d is empty then); saved: it is on disk as it is. */
void ape_reset(ape *e, sbx_apt *d, int saved);
/* The same, as a step that can be undone ("Convert again"). */
int ape_replace(ape *e, sbx_apt *d, const char *label);
int ape_dirty(const ape *e);
void ape_mark_saved(ape *e);
/* How many steps it is away from what is saved; -1: nothing is, or it is too long ago. */
int ape_changes(const ape *e);
/* Nothing at all in it, and never was. */
int ape_blank(const ape *e);

/* Undo: 0, or -1 when there is nothing. A line being drawn loses its last
 * point first. */
int ape_undo(ape *e);
int ape_redo(ape *e);
const char *ape_undo_label(const ape *e); /* NULL: nothing to undo */
const char *ape_redo_label(const ape *e);
/* The group of changes with one key ends: the next one is a step of its own. */
void ape_seal(ape *e);
/* 1: it can be written and read again. A step after which it could not is not
 * taken (refused); a group of steps that goes on is looked at when it ends. */
int ape_fits(const ape *e);


/* ---- selection -------------------------------------------------------------------------- */

int ape_selected(const ape *e, int s, int p);  /* p < 0: is the whole of it? */
int ape_touched(const ape *e, int s);          /* 2 the whole, 1 some points, 0 */
void ape_select(ape *e, int s, int p, int add); /* add: choose it too, or no longer */
void ape_select_none(ape *e);
void ape_select_all(ape *e);
void ape_select_range(ape *e, int from, int to); /* surfaces, in file order */
void ape_select_parts(ape *e, int s);          /* a taxiway with all its parts */
void ape_select_box(ape *e, sbx_pt a, sbx_pt b, int add);
size_t ape_selected_whole(const ape *e);       /* how many surfaces are chosen whole */
/* The rectangle around the selection (all: of everything). 0, or -1: empty. */
int ape_bounds(const ape *e, int all, sbx_pt *lo, sbx_pt *hi);
int ape_bounds_of(const ape *e, int s, sbx_pt *lo, sbx_pt *hi);

/* ---- the pointer ------------------------------------------------------------------------ */

/* tol_ft: how far off still counts, the feet of a few pixels. */
ape_hit ape_hit_test(const ape *e, sbx_pt at, double tol_ft);
/* Where a point put there would land; moving: the selection is what moves, so
 * it does not snap to itself. */
ape_snap ape_snap_at(const ape *e, sbx_pt at, double tol_ft, int mods, int moving);
/* Runways and taxiways aircraft could turn to at a place, nearest first, one
 * entry each. skip: a surface to leave out, or -1. */
size_t ape_near_at(const ape *e, sbx_pt at, int skip, ape_near *out, size_t cap);

enum { APE_D_NONE = 0, APE_D_WAIT, /* pressed, not moved yet */
       APE_D_MOVE, APE_D_BOX, APE_D_PAN /* not the editor's: move the map */ };
void ape_hover(ape *e, sbx_pt at, double tol_ft, int mods);
int ape_press(ape *e, sbx_pt at, double tol_ft, int mods);   /* APE_D_* */
int ape_drag(ape *e, sbx_pt at, double tol_ft, int mods);    /* APE_D_* */
void ape_release(ape *e, sbx_pt at, double tol_ft, int mods);
void ape_double(ape *e, sbx_pt at, double tol_ft, int mods); /* the second press of a double click */
/* Enter: a line being drawn is done. 1 if something was. */
int ape_finish(ape *e);
/* Escape: the drag or the line is given up; then the tool; then the selection.
 * 1 if there was any of them. */
int ape_cancel(ape *e);
void ape_set_tool(ape *e, ape_tool t);
/* Go on with a line at its end (0 the first point, 1 the last). */
int ape_extend(ape *e, int s, int end);
/* Draw another part of taxiway s, from its point p. */
int ape_branch(ape *e, int s, int p);
/* Length and true course of the line being drawn, up to where the next point
 * would be. 0, or -1: none is. */
int ape_draft_measure(const ape *e, double *total_ft, double *leg_ft, double *course);

/* ---- changes ---------------------------------------------------------------------------- */

/* Each returns 0, or -1 and nothing has changed (why, where there is one). */

typedef enum {
    APE_F_ICAO = 0, APE_F_NAME, APE_F_MAGVAR, /* "2.4W", "6.5 E" */
    APE_F_FIELD, APE_F_PATTERN, APE_F_PATTERN_NM, APE_F_PROPS, APE_F_JETS, APE_F_AIR_JETS, APE_F_AIR_PROPS,
    APE_F_REGISTRATION, APE_FIELDS
} ape_field;
void ape_get(const ape *e, ape_field f, char *out, size_t cap);
int ape_set(ape *e, ape_field f, const char *text, char *why, size_t cap); /* typing: one step for each field */
int ape_set_magvar(ape *e, double west);

/* A surface with these points, chosen. Its name must be free (runways: "9L/27R"
 * or one end), or a taxiway's: it becomes another part of it. Returns its
 * index, -1. */
int ape_add(ape *e, sbx_kind kind, const char *name, const sbx_pt *pt, size_t n, char *why, size_t cap);
int ape_delete(ape *e);                                    /* the selection */
int ape_move(ape *e, double north_ft, double east_ft);     /* the selection: arrow keys, one step */
int ape_set_point(ape *e, int s, int p, sbx_pt at);        /* typing its coordinates */
int ape_insert(ape *e, int s, int before, sbx_pt at);      /* and choose it */
/* A taxiway becomes two that meet at point p: parts of the same name, or the
 * second gets a name of its own (rename: a free one like it). */
int ape_split(ape *e, int s, int p, int rename);
int ape_join_lines(ape *e, char *why, size_t cap);         /* the two taxiways chosen become one line */
int ape_reverse(ape *e);                                   /* the surfaces chosen */
int ape_straighten(ape *e);                                /* the points chosen, between the outer two */
int ape_simplify(ape *e, double ft);                       /* points of the lines chosen that change little */
int ape_duplicate(ape *e);
int ape_reorder(ape *e, int from, int to);                 /* in the file */
/* Runways: "9L/27R", or one end and the other follows; hold points of that
 * runway follow too. parts: a taxiway with all its parts, else s alone. */
int ape_rename(ape *e, int s, const char *name, int parts, char *why, size_t cap);
int ape_set_displaced(ape *e, int s, int end, int ft, char *why, size_t cap);
int ape_set_turnoff(ape *e, int s, int turnoff);
int ape_set_width(ape *e, int s, double ft);               /* 0: not said */
int ape_set_notes(ape *e, int s, const char *text);        /* s < 0: the airport's */
/* The stands chosen, all alike. heading: true degrees, < 0: not said. */
int ape_set_heading(ape *e, double heading);
int ape_face_away(ape *e);                                 /* nose away from the nearest taxiway */
int ape_set_size(ape *e, char size);                       /* 'A'..'F', 0 */
int ape_set_use(ape *e, int use);                          /* SBX_USE_*, 0 */
int ape_set_airlines(ape *e, const char *text, char *why, size_t cap);
/* The hold points chosen: SBX_HOLD_* and the runway it is for, either end ("": none). */
int ape_set_hold(ape *e, int kind, const char *runway, char *why, size_t cap);
/* Frequencies. mhz: "118.6"; name or mhz NULL: as it is. i == nfreq: a new one, which needs its number. */
int ape_set_freq(ape *e, int i, const char *name, const char *mhz, char *why, size_t cap);
int ape_drop_freq(ape *e, int i);
/* Pavement: remove a ring (an outline goes with its holes), or all (-1). */
int ape_drop_pavement(ape *e, int ring);
/* Name the parking spaces chosen PREFIX and a number, along their row. */
int ape_renumber(ape *e, const char *prefix, int first, char *why, size_t cap);
/* Add the points that are missing where surface s (-1: any) crosses or nearly
 * meets another. How many, or -1. */
int ape_connect(ape *e, int s);

/* ---- names ------------------------------------------------------------------------------ */

/* Could a surface (except: not counted) be called that? 0; 1: it would be a
 * part of the taxiway of that name; -1 and why not. */
int ape_name_check(const ape *e, sbx_kind kind, const char *name, int except, char *why, size_t cap);
/* A free name like `like` ("A3": A3, A4 ..; "" the first of its kind). */
void ape_next_name(const ape *e, sbx_kind kind, const char *like, char out[SBX_NAME_MAX + 1]);
/* A runway from a to b: "9L/27R" by its course and the variation, with the
 * letter that tells it from its parallel. */
void ape_runway_name(const ape *e, sbx_pt a, sbx_pt b, int except, char *out, size_t cap);
/* The other end of "9L" is "27R". 0, or -1: not a runway end. */
int ape_other_end(const char *name, char out[SBX_NAME_MAX + 1]);
void ape_title(const ape *e, int s, char *out, size_t cap); /* "Taxiway A", "Runway 10/28" */
void ape_title_of(sbx_kind k, const char *name, char *out, size_t cap);
/* How many parts a taxiway has, and which one s is (*nth, 1..). */
int ape_parts(const ape *e, int s, int *nth);

/* ---- a route ---------------------------------------------------------------------------- */

int ape_route_from(ape *e, const char *parking);  /* 0, -1: no such space */
void ape_route_at(ape *e, sbx_pt at);
void ape_route_path(ape *e, const char *path);
/* The surface clicked goes to the end of the path; on a taxiway the route ends where it was clicked, until it goes on. */
void ape_route_add(ape *e, int s, sbx_pt near);
/* The same, only to look at: into route.next and next_r. 1, or 0: nothing would be added, or there is no such way. */
int ape_route_try(ape *e, int s, sbx_pt near);
void ape_route_update(ape *e);                    /* plan it, if anything changed */
void ape_route_clear(ape *e);

/* ---- what is wrong ---------------------------------------------------------------------- */

/* The checks and the intersections of the document as it is now (nothing to
 * do when they are of this rev). ape_check takes a moment at a large airport:
 * not in the middle of a drag. */
void ape_check(ape *e);
void ape_find_crossings(ape *e);
/* What a click on the issue's button would do (APE_FIX_*), and in words for it.
 * For an issue of the document as it is now. */
int ape_fix_label(const ape *e, const sbx_issue *i, char *label, size_t cap);
/* Do it: 0; 1: it is chosen now and the user goes on; -1: not done. The
 * document may have changed since the check: then it is checked again first,
 * and an issue that is gone is left alone. */
int ape_fix(ape *e, const sbx_issue *i);
/* Everything a click can do, as one step (not what may be meant that way:
 * places far away): how many, or -1. */
int ape_fix_all(ape *e);
int ape_fix_kind(ape *e, int code); /* those of one kind (SBX_I_*), also places far away */
/* The magnetic model's variation at the airport, west positive. 0, or -1: no
 * places in it yet. */
int ape_model_variation(const ape *e, double *west);

/* ---- places as text --------------------------------------------------------------------- */

/* "53.4213 -6.2701", with a comma, hemispheres ("N53.42 W6.27") or as sector
 * files have it (N053.25.17.000 W006.16.12.000). 0 or -1. */
int ape_parse_pt(const char *text, sbx_pt *out);
void ape_put_pt(sbx_pt p, char *out, size_t cap); /* six decimals */

#endif

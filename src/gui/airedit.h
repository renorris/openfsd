/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The scenario editor (docs/sweatbox-editors.md) without its screen: the
 * aircraft being edited as a table, the cursor and what is selected, every
 * change, undo and redo, aircraft made by the dozen, and what is wrong.
 *
 * Pure: no I/O, no clock, no threads, no drawing. ui_sbxair.c shows it;
 * tests/unit/test_gui_airedit.c drives it without a window.
 *
 * The rules the rest relies on:
 *   - A row is an entry of the document: an aircraft, or a heading between
 *     groups of them (an entry that is only text). It keeps its id for as long
 *     as it lives, also through undo.
 *   - A cell is text. Setting one says why it cannot be that, and changes
 *     nothing then. A change is one step to undo, whatever it touches; with
 *     the same key as the one before it (a drag, a slider) they are one.
 *   - Sorting changes only the view. Rows do not jump while they are edited:
 *     the view is sorted when it is asked for.
 *   - Places are kept by name (a stand, a final, a radial) and worked out with
 *     the airport the editor was given: aed_update.
 */
#ifndef OPENFSD_GUI_AIREDIT_H
#define OPENFSD_GUI_AIREDIT_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"
#include "sweatbox/air.h"
#include "sweatbox/apt.h"

#define AED_UNDO_MAX 1000u
#define AED_UNDO_BYTES (128u << 20)
#define AED_LABEL 160u  /* what an undo step or a fix is called */
#define AED_WHY 400u
#define AED_CELL 768u   /* the longest cell text */

typedef enum {
    AED_C_CALLSIGN = 0, AED_C_TYPE, AED_C_PLACE, AED_C_RULES, AED_C_DEP, AED_C_ARR, AED_C_CRUISE, AED_C_ROUTE,
    AED_C_SQUAWK, AED_C_AFTER, AED_C_DO, AED_C_REMARKS, AED_C_XPDR, AED_C_ENGINE, AED_C_NOTE, AED_COLS
} aed_col;

/* What is said once for the whole file. */
typedef struct {
    char title[SBX_TITLE_MAX + 1];
    char airport[SBX_NAME_MAX + 1];
    char *briefing;
    int embed;           /* the airport goes into the file */
} aed_head;

typedef struct {
    char label[AED_LABEL];
    size_t at;           /* the entries from here on ... */
    sbx_air_entry *was, *is; /* ... were these and are those */
    unsigned *was_id, *is_id;
    size_t nwas, nis;
    aed_head *was_head, *is_head; /* NULL: not changed */
    unsigned *was_sel, *is_sel;   /* ids */
    size_t nwas_sel, nis_sel;
    unsigned was_cur, is_cur;
    unsigned long was_rev, is_rev;
    size_t bytes;
} aed_step;

/* A place an aircraft on the map would get. */
typedef struct {
    int at;              /* SBX_AT_* */
    char name[SBX_NAME_MAX + 1];
    double nm, bearing;
    sbx_pt pos;
} aed_spot;

typedef struct {
    sbx_air d;           /* title, airport and briefing are in head */
    unsigned *id;        /* of each entry */
    size_t capid;
    aed_head head;
    sbx_apt *apt;        /* the airport the places are for, or NULL */
    unsigned long apt_gen;
    unsigned next_id;
    unsigned fresh;      /* the id of a new aircraft whose rules nobody has said: they go with its type */
    unsigned long rev, clock, saved;
    unsigned long saved_gen; /* the airport that was in the file saved */
    /* the view: which entries show, in which order */
    size_t *view;        /* indices of entries */
    size_t nview, capview;
    int sort;            /* the column it is sorted by, -1: as in the file */
    int sort_down;
    /* cursor and selection */
    size_t cur;          /* the row in the view the cursor is in (nview: none) */
    int col;
    unsigned anchor;     /* the id a range starts at */
    unsigned char *mark; /* of each entry: chosen */
    size_t nmark;
    /* undo */
    aed_step *past, *future;
    size_t npast, cappast, nfuture, capfuture;
    int open;            /* a step is not sealed yet: before is where it began */
    unsigned open_key;
    char open_label[AED_LABEL];
    sbx_air before;
    unsigned *before_id;
    aed_head before_head;
    unsigned *before_sel;
    size_t nbefore_sel;
    unsigned before_cur;
    unsigned long before_rev;
    char last[AED_LABEL]; /* what the last undo or redo was about */
    /* derived */
    unsigned long resolved, checked;       /* the rev they are of */
    unsigned long resolved_gen, checked_gen; /* and of which airport */
    sbx_issues issues;
    /* the rows copied last, whole: pasted again, they lose nothing */
    sbx_air clip;
    char *clip_text;
    /* the pointer on the map */
    int drag;            /* AED_D_* */
    unsigned grab;       /* the id */
    int grab_turn;       /* the heading is turned */
    aed_spot spot;       /* where it would go */
} aed;

void aed_init(aed *e);
void aed_free(aed *e);

/* ---- the document as a whole ------------------------------------------------------------- */

/* Another document (moved: *d is empty then), nothing to undo. An airport that
 * came in the file becomes the editor's. */
void aed_reset(aed *e, sbx_air *d, int saved);
/* The airport the places are for: copied, NULL: none. The document's own name
 * for it changes only when it has none. */
int aed_set_airport(aed *e, const sbx_apt *a);
/* A document to write: a copy with head, and the airport if it goes along. */
int aed_document(const aed *e, sbx_air *out);
int aed_dirty(const aed *e);                 /* also when the airport in the file is another one than saved */
/* How many steps it is away from what is saved; -1: nothing is, or it is too long ago. */
int aed_changes(const aed *e);
void aed_mark_saved(aed *e);
int aed_blank(const aed *e);
size_t aed_count(const aed *e);              /* aircraft */

int aed_undo(aed *e);                        /* 0, -1: nothing to undo */
int aed_redo(aed *e);
const char *aed_undo_label(const aed *e);    /* NULL: nothing */
const char *aed_redo_label(const aed *e);
void aed_seal(aed *e);

typedef enum { AED_F_TITLE = 0, AED_F_AIRPORT, AED_F_BRIEFING } aed_field;
int aed_set_head(aed *e, aed_field f, const char *text, char *why, size_t cap); /* typing: one step */
int aed_set_embed(aed *e, int on);

/* ---- the view, the cursor, the selection -------------------------------------------------- */

const sbx_air_entry *aed_row(const aed *e, size_t row);       /* of the view, NULL */
const sbx_acdef *aed_aircraft(const aed *e, size_t row);      /* NULL: none, or a heading */
const sbx_acdef *aed_current(const aed *e);
size_t aed_find_id(const aed *e, unsigned id);                /* the row in the view, nview: not shown */
size_t aed_row_of(const aed *e, size_t entry);
void aed_sort(aed *e, int col, int down);                     /* -1: as in the file */
int aed_sort_apply(aed *e);                                   /* the file gets the order of the view */

/* Move the cursor. extend: choose everything from the anchor to it. */
void aed_go(aed *e, size_t row, int col, int extend);
void aed_step_by(aed *e, long rows, int cols, int extend);    /* stops at the edges */
void aed_mark(aed *e, size_t row, int on);
int aed_marked(const aed *e, size_t row);
void aed_mark_all(aed *e);
void aed_mark_none(aed *e);
/* The next row that has the text anywhere, from the cursor on: 1, or 0. */
int aed_search(aed *e, const char *text, int back);

/* ---- cells -------------------------------------------------------------------------------- */

const char *aed_col_name(aed_col c);
/* What a cell says; a heading has only its text (any column). */
void aed_get(const aed *e, size_t row, aed_col c, char *out, size_t cap);
int aed_fits(const aed *e, size_t row, aed_col c);           /* 0: only the beginning of it, the list is longer */
/* Could it be that? 0, or -1 and why not. */
int aed_test(const aed *e, size_t row, aed_col c, const char *text, char *why, size_t cap);
int aed_set(aed *e, size_t row, aed_col c, const char *text, char *why, size_t cap);
/* All rows chosen (or the current one) get it: how many, or -1 and why. */
int aed_set_marked(aed *e, aed_col c, const char *text, char *why, size_t cap);
int aed_clear(aed *e, aed_col c);                             /* what may be empty, is */
/* The rows chosen get what the first of them has. Callsigns and stands go on
 * to the next free one, times in the steps of the first two. */
int aed_fill_down(aed *e, aed_col c, char *why, size_t cap);

/* ---- rows --------------------------------------------------------------------------------- */

/* Below the cursor; the new row is current. 0 or -1. */
int aed_new(aed *e, char *why, size_t cap);
/* One more at the end, like the last, with a cell as it was typed: one step.
 * commit 0: could it be that? */
int aed_add(aed *e, aed_col c, const char *text, int commit, char *why, size_t cap);
int aed_new_heading(aed *e, const char *text, char *why, size_t cap);
int aed_insert(aed *e, const sbx_acdef *d, const char *label);
int aed_duplicate(aed *e, char *why, size_t cap);             /* on the next free stand; on a final behind the last one */
int aed_delete(aed *e);
int aed_move(aed *e, int down);                               /* in the file: rows chosen, by one */
int aed_move_to(aed *e, size_t row, size_t before);           /* a row dragged by its number */
/* The rows chosen, or the cell under the cursor when none is. .air lines,
 * which other programs and TWRTrainer read. */
int aed_copy(aed *e, buf *out);
/* Rows from a clipboard: what was copied here, .air lines, columns with tabs
 * between, a scenario. Any other text goes into the cells chosen. How many
 * rows or cells, or -1 and why. Callsigns that are there already get a number. */
int aed_paste(aed *e, slice text, char *why, size_t cap);
int aed_set_command(aed *e, size_t row, size_t i, const char *line, char *why, size_t cap); /* i == ncmd: add; "": remove */
int aed_move_command(aed *e, size_t row, size_t i, int down);

/* ---- places ------------------------------------------------------------------------------- */

/* The rows chosen (or the current one). Stands: the first gets that one, the
 * others the next free ones. */
int aed_place_stand(aed *e, const char *stand, char *why, size_t cap);
/* The first of them so far out, each other one `every` nm behind. Typing: one step. */
int aed_place_final(aed *e, const char *runway, double nm, double every, char *why, size_t cap);
int aed_place_radial(aed *e, double bearing, double nm, double alt_ft, char *why, size_t cap);
/* On the route in its plan, in the words of `add`: "LUMIX-20", "LUMIX", "40%"; the others each `every` nm behind, before a fix. */
int aed_place_way(aed *e, const char *place, double every, char *why, size_t cap);
int aed_place_at(aed *e, sbx_pt at);                          /* one */
int aed_place_free(aed *e, char *why, size_t cap);            /* each stays where it is now, as coordinates */
/* Altitude, speed, heading of a free place; altitude and speed of the others,
 * where AED_AUTO leaves them to be worked out. */
#define AED_AUTO (-1e6)
int aed_set_alt(aed *e, double ft);
int aed_set_speed(aed *e, double kt);
int aed_set_heading(aed *e, double magnetic);
int aed_parse_alt(const aed *e, const char *text, double *ft, char *why, size_t cap); /* 3000, 3,000, FL90 */
/* Who is on a stand: a row in the view, or -1. except: a row that does not count. */
long aed_on_stand(const aed *e, const char *stand, long except);
/* Name the places of an imported file (sbx_scenario_name_places): how many. */
int aed_name_places(aed *e);
int aed_unnamed(const aed *e);                                /* how many have only coordinates and are on the ground */

/* What a place on the map is near to: a stand, the final of a runway, or
 * neither (freely: whatever it is). A new aircraft there, below the cursor. */
aed_spot aed_spot_at(const aed *e, sbx_pt at, double tol_ft, int freely);
int aed_new_at(aed *e, const aed_spot *s, char *why, size_t cap);

/* When they join. The one in the row gets that time and all others chosen move
 * by as much, from where they were when it began: one step until aed_seal. */
int aed_shift_time(aed *e, size_t row, int seconds);
int aed_spread(aed *e, int first_s, int every_s);              /* those chosen, one after another; typing: one step */

/* On the map. */
enum { AED_D_NONE = 0, AED_D_WAIT, AED_D_MOVE, AED_D_TURN, AED_D_PAN };
long aed_hit(const aed *e, sbx_pt at, double tol_ft);          /* a row, -1 */
int aed_press(aed *e, sbx_pt at, double tol_ft, int add);      /* AED_D_* */
int aed_drag(aed *e, sbx_pt at, double tol_ft, int freely);    /* freely: no stand or final catches it */
void aed_release(aed *e);
int aed_cancel(aed *e);
int aed_handle(const aed *e, double tol_ft, sbx_pt *at);       /* the heading handle of the current one: 1 there is one */
#define AED_HANDLE 6.0

/* ---- aircraft by the dozen ----------------------------------------------------------------- */

typedef enum { AED_G_DEPARTURES = 0, AED_G_ARRIVALS, AED_G_PATTERN } aed_gen_kind;
typedef struct {
    aed_gen_kind kind;
    int count;               /* 1..100 */
    char runway[SBX_NAME_MAX + 1]; /* arrivals, pattern */
    char airlines[128];      /* "EIN RYR"; "": the airport's */
    char types[128];         /* "A320 B738"; "": usual ones */
    char places[256];        /* where they go to or come from; "": usual ones in reach */
    int jets, turboprops, props; /* parts of the mix: 6 3 1 */
    int first_s, every_s;    /* departures, pattern: when they come; every_s 0: all at once */
    double first_nm, every_nm; /* arrivals: how far out, and how far apart */
    int all_there;           /* arrivals: 1 in a line on final now; 0 each at first_nm, one after another */
    int squawk;              /* the first code, counted up in octal. 0: all get the code for VFR */
    int land;                /* pattern: 0 touch and go, 1 full stop */
    int right;               /* pattern: right traffic */
    uint32_t seed;
} aed_gen;
void aed_gen_defaults(const aed *e, aed_gen_kind kind, aed_gen *g);
/* What it would make: entries into *out (uninitialised). Perhaps fewer than
 * asked for, when there are no more free stands; none is an error. 0, or -1 and why. */
int aed_generate(const aed *e, const aed_gen *g, sbx_air *out, char *why, size_t cap);
/* Put them at the end under a heading, chosen, as one step. */
int aed_take(aed *e, const sbx_air *made, const char *heading);

/* ---- worked out ---------------------------------------------------------------------------- */

/* Places and problems of the document as it is, with the airport there is. */
void aed_update(aed *e);
void aed_check(aed *e);
int aed_fix_label(const aed *e, const sbx_issue *i, char *label, size_t cap); /* 0 nothing, 1 does it, 2 leads there */
int aed_fix(aed *e, const sbx_issue *i);
int aed_fix_all(aed *e);
int aed_fix_kind(aed *e, int code); /* those of one kind, SBX_I_* */
int aed_issue_col(int code);        /* the cell a problem is about: AED_C_* */

/* ---- names and numbers ----------------------------------------------------------------------- */

/* A free callsign like it: "EIN123" -> "EIN124". */
void aed_next_callsign(const aed *e, const char *like, char out[SBX_CALLSIGN_MAX + 1]);
/* The next stand that is free after `after` ("": from the first) that fits
 * the use and size a type wants; "" when there is none. */
void aed_next_stand(const aed *e, const char *after, const char *type, char out[SBX_NAME_MAX + 1]);
/* What a stand is for: SBX_USE_*, as it says or as its name does ("GA 3", "Cargo 12"). */
int aed_stand_use(const sbx_surface *s);
/* A place in words, and back: "101", "final 28R 8 NM", "radial 200 6 NM 1500 ft",
 * "53.4211 -6.2700 1500 ft 90 kt 270". */
void aed_put_place(const sbx_acdef *d, char *out, size_t cap);
int aed_parse_place(const aed *e, const char *text, sbx_acdef *d, char *why, size_t cap);
/* What VFR traffic squawks there: 1200 in North America, else 2000 for want of a better one. */
int aed_vfr_code(const aed *e);
int aed_parse_time(const char *text, int *seconds);           /* "90", "1:30", "2 min" */
void aed_put_time(int seconds, char *out, size_t cap);        /* "1:30", "" for 0 */

/* Names as people sort them: 9 before 10, whatever the case. */
int aed_natural(const char *a, const char *b);

#endif

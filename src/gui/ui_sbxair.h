/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Inside the Scenario tab of the sweatbox window (sbxwin.h): what its parts
 * share. ui_sbxair.c has the document, the bar and the panel at the right,
 * ui_sbxairmap.c the map with the airport, ui_sbxairtab.c the table and the
 * time line below it. What they do to the scenario is in airedit.h. */
#ifndef OPENFSD_GUI_UI_SBXAIR_H
#define OPENFSD_GUI_UI_SBXAIR_H

#include "gui/airedit.h"
#include "gui/eddoc.h"
#include "gui/sbxcanvas.h"

enum { AIR_ONE = 0, AIR_MANY, AIR_FILE, AIR_PROBLEMS, AIR_PANELS }; /* the panel at the right */
enum { AIR_TABLE = 0, AIR_TIMES };                                  /* what is below the map */

/* Fields. Those of an aircraft in the panel: AF_ONE + AED_C_*. */
enum { AF_CELL = 1, AF_FIND, AF_TITLE, AF_AIRPORT, AF_BRIEF, AF_SERVER, AF_HEADING_TEXT, AF_NEW_CODE, AF_ONE = 20, AF_NM = 40, AF_EVERY_NM, AF_BEARING,
       AF_ALT, AF_SPEED, AF_HDG, AF_POS, AF_FIRST_S, AF_EVERY_S, AF_WAY, AF_CMD = 60, AF_CMD_END = AF_CMD + 16,
       AF_GEN = 90, AG_COUNT = AF_GEN, AG_AIRLINES, AG_TYPES, AG_PLACES, AG_JETS, AG_TURBOPROPS, AG_PROPS, AG_FIRST_S, AG_EVERY_S,
       AG_FIRST_NM, AG_EVERY_NM, AG_SQUAWK, AG_HEADING };
/* Who asks for a menu, or holds the mouse. */
enum { AO_MORE = 1, AO_CONTEXT, AO_HEAD, AO_STAND, AO_RUNWAY, AO_SOURCE, AO_SHOW, AO_GEN_RWY, AO_ISSUES, AO_SPLIT, AO_VBAR, AO_HBAR,
       AO_LVBAR, AO_COL, AO_MAP, AO_ROWS, AO_CELLS, AO_CHIP, AO_LIBRARY };
/* What the buttons and menus do (air_do). */
enum { AM_NEW = 1, AM_HEADING, AM_DUPLICATE, AM_DELETE, AM_FILL, AM_UP, AM_DOWN, AM_COPY, AM_CUT, AM_PASTE, AM_ALL, AM_SORT_FILE,
       AM_SORT_KEEP, AM_SORT_UP, AM_SORT_DOWN, AM_NEW_HERE, AM_CENTRE, AM_EDIT, AM_CLEAR, AM_HIDE, AM_FIX = 100, AM_FIX_END = 110,
       AM_SHOW = 200 /* + AED_C_* */ };

/* Where the airport the places are for comes from. */
enum { AIR_NOWHERE = 0, AIR_OWN /* it is in the file */, AIR_FROM_FILE, AIR_FROM_EDITOR, AIR_FROM_SESSION, AIR_FROM_SERVER };

typedef struct {
    sbw *w;
    sbc *c;
    edk k;
    edd d;
    aed e;
    int panel;
    float height[AIR_PANELS];
    edk_problems problems;
    unsigned long can_of; /* the check that `can` counts the fixes of */
    int can;
    unsigned long seen;   /* the checks wait until nothing changes any more */
    double changed_at;
    int offer;            /* an .air was opened: offer to name its places */
    char new_code[8];     /* the airport of a new one, and whether the user said it */
    int code_touched;
    int started;          /* a new scenario was begun: the editor and not the page with the ways to begin */

    /* below the map */
    int low;              /* AIR_TABLE, AIR_TIMES */
    float split;          /* how high it is */
    float wide[AED_COLS]; /* the columns, as they were set */
    unsigned hidden;      /* bits: those that are not shown */
    float now[AED_COLS];  /* how wide they are on the screen: 0 a hidden one, and the last one has what is left */
    float tx, ty, ly;     /* scrolled away: the table, the time line */
    struct nk_rect cells; /* where the rows are, of the last frame */
    struct nk_rect cursor; /* ... and the cursor's cell, the part that is seen: what is refused is said there */
    int reveal;           /* bring the cursor's cell into view: 1 what is needed, 2 also its row on the map */
    int at_new;           /* the cursor is in the empty row at the end */
    int back_col;         /* the column Enter returns to after Tab, -1 */
    int size_col;         /* its width is being dragged */
    unsigned grab;        /* the row pressed, by id */
    int going;            /* ... and it is being moved */
    size_t drop;          /* to before this row */
    float grab_x, grab_y;
    unsigned press_id;    /* the last cell pressed, for a double click */
    int press_col;
    double press_at;
    char find[40];
    sbx_pt menu_at;       /* where on the map a menu was opened */
    struct nk_rect menu_xy;
    int menu_col;
    sbx_issue menu_issue[4];
    int menu_issues;
    /* the time line while something on it is dragged */
    unsigned chip;
    int chip_moved, chip_from;
    long chip_span;
    int *lane;            /* by entry */
    size_t lane_cap;

    /* the airport */
    int src;              /* AIR_* */
    char src_path[FL_PATH], src_name[64];
    uint32_t src_gen;
    char src_code[SBX_NAME_MAX + 1]; /* what the scenario said its airport was then */
    unsigned long looked_for; /* the document whose airport was looked for */
    uint32_t want;        /* a download from the library */
    int want_it;          /* the user asked for it: what goes wrong is said */
    unsigned long shown;  /* the generation on the map */
    unsigned long marked; /* the rev whose stands are marked, and of which airport */
    unsigned long marked_gen;
    int fit, fitted;      /* show all of it: 1 the airport, 2 the aircraft too */
    sbv_view fit_view;
    struct nk_rect map;
    struct nk_rect arrow[2]; /* those at its edge, of the last frame: a press there is not the map's */
    int arrows;
    unsigned show;
    int over;             /* the row under the mouse on the map, -1 */
    int wide_view;        /* the map went out to show a preview, from here: */
    int back_fit;         /* what it showed all of then */
    sbx_pt back_at;
    double back_nm;
    sbv_view out_view;

    /* many at once */
    aed_gen g;
    int g_ready;
    char g_heading[80];
    sbx_air made;         /* the preview */
    int have_made, made_ready;
    double every_nm;      /* several on final: how far behind another */
    int every_s;          /* several that join: how much later */
    unsigned long made_rev, made_gen;
    aed_gen made_g;
    char made_why[AED_WHY];
} airtab;

/* ---- ui_sbxair.c ---- */
void air_words(char *out, size_t cap, const char *a, const char *b, const char *c);
unsigned air_id(const airtab *t, size_t row);         /* 0: there is none */
size_t air_chosen(const airtab *t);                   /* how many aircraft a change is for */
void air_do(airtab *t, int what, struct nk_rect at);
void air_refuse(airtab *t, struct nk_rect at, const char *why);
void air_go(airtab *t, size_t row, int col, int extend); /* the cursor, and it is seen */
void air_suggest(airtab *t, aed_col c, const char *now); /* for the field drawn next */
int air_shift(const airtab *t);
/* "A320", "Airbus A320": what kind of aircraft a type is, in a few words. */
void air_type_words(const char *type, char *out, size_t cap);

/* ---- ui_sbxairmap.c ---- */
void air_map(airtab *t, struct nk_rect r);
void air_name_places(airtab *t);                      /* and says how many */
void air_source(airtab *t);                           /* in every frame: the airport the places are for */
void air_source_menu(airtab *t, struct nk_rect at);
void air_source_picked(airtab *t);
void air_source_words(const airtab *t, char *out, size_t cap);
void air_see(airtab *t, size_t row, int close);       /* bring an aircraft into view */

/* ---- ui_sbxairtab.c ---- */
void air_low(airtab *t, struct nk_rect r);            /* the strip and the table or the time line */
void air_keys(airtab *t);
void air_table_left(airtab *t);                       /* what comes after a cell was left with a key */
int air_cell_apply(airtab *t, unsigned long about, const char *text, int commit, char *why, size_t cap);
void air_columns_load(airtab *t);
void air_column(airtab *t, int col, int on);          /* shown or not */

#endif

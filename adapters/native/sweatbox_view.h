/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox's window (sweatbox.h) without the window: where things are,
 * what is written in them, what can be pressed, and what changed in the list
 * of aircraft since it was last looked at. PURE. Text is UTF-8. */
#ifndef OPENFSD_ADAPTERS_NATIVE_SWEATBOX_VIEW_H
#define OPENFSD_ADAPTERS_NATIVE_SWEATBOX_VIEW_H

#include <stddef.h>
#include <stdint.h>

#include "adapter/adapter.h"
#include "core/text.h"

/* ---- the parts of the window --------------------------------------------- */

#define OSW_ID 100             /* the id of part i is OSW_ID + i */
#define OSW_ACTIONS 12
enum {
    OSW_STATUS = 0, OSW_ON_TOP, OSW_SWITCH,
    OSW_SESSION_LABEL, OSW_SESSION, OSW_JOIN, OSW_NEW, OSW_LEAVE, OSW_CLOSE,
    OSW_PAUSE, OSW_BACK, OSW_SKIP, OSW_CLOCK,
    OSW_AIRPORT_LABEL, OSW_AIRPORT, OSW_AIRPORT_LOAD, OSW_AIRPORT_UPLOAD, OSW_AIRPORT_MORE,
    OSW_SCENARIO_LABEL, OSW_SCENARIO, OSW_SCENARIO_LOAD, OSW_SCENARIO_UPLOAD, OSW_SCENARIO_MORE,
    OSW_SAVED_LABEL, OSW_SAVED, OSW_SAVED_LOAD, OSW_SAVED_SAVE, OSW_SAVED_MORE,
    OSW_FILE_TEXT, OSW_FILE_BAR, OSW_FILE_CANCEL,
    OSW_LIST, OSW_CHOSEN,
    OSW_ACTION, OSW_ACTION_LAST = OSW_ACTION + OSW_ACTIONS - 1,
    OSW_LOG, OSW_LINE_LABEL, OSW_LINE, OSW_SEND, OSW_HINT,
    OSW_PARTS
};

typedef struct {
    int x, y, w, h;
    int shown;
} osw_box;

typedef struct {
    int w, h;                  /* of the client area, in pixels */
    int dpi;                   /* 96: 100 % */
    int text_h;                /* of a line of the font, in pixels */
    int file;                  /* 1: a file is on its way, 2: its end is still to be seen, 0: none */
    int nactions;
    int action_w[OSW_ACTIONS]; /* the widths of the buttons' texts, in pixels */
} osw_size;

/* Nothing overlaps and nothing is outside from the smallest size on. */
void osw_layout(const osw_size *s, osw_box out[OSW_PARTS]);
void osw_smallest(int dpi, int text_h, int *w, int *h); /* of the client area */

/* ---- what can be done ---------------------------------------------------- */

typedef struct {
    char status[400];          /* a sentence */
    char button[80];           /* the switch: "Turn on", "Turn off"; "": not for this account */
    char clock[300];
    int steer;                 /* the session joined is this account's to steer */
    int joined;
    int paused;
    int can[OSW_PARTS];
} osw_state;

/* cur: the session joined, or NULL. chosen: the id of the session chosen in the list of sessions, 0. */
void osw_state_of(const oa_sbx_status *st, const oa_sbx_session *cur, uint32_t chosen, osw_state *out);
void osw_clock(uint32_t seconds, char *out, size_t cap); /* "1:02:03", "2:03" */
/* "2  Evening class, EIDW, EIDW_I, 5 aircraft": a session in the list of them. */
void osw_session_text(const oa_sbx_session *s, char *out, size_t cap);

/* ---- the list of aircraft ------------------------------------------------ */

enum { OSW_C_CALLSIGN = 0, OSW_C_TYPE, OSW_C_STATUS, OSW_C_TODO, OSW_C_ALT, OSW_C_SPEED, OSW_C_PLAN, OSW_COLS };
#define OSW_CELL 96u
extern const text_ref osw_col_name[OSW_COLS];
extern const int osw_col_width[OSW_COLS]; /* at 96 dpi */

typedef struct {
    uint64_t id;               /* oa_sbx_aircraft.session */
    int st;
    char cell[OSW_COLS][OSW_CELL];
} osw_row;

typedef struct {
    oa_sbx_aircraft *raw;      /* as the server lists them */
    size_t *order;             /* row i is of raw[order[i]] */
    osw_row *row;
    unsigned char *changed;    /* by row: not what was there before the last osw_table_set */
    size_t n, cap;
    int col, down;             /* sorted by it, the other way round */
    uint64_t chosen;           /* the aircraft that is selected, 0 */
} osw_table;

/* Takes the new list and sorts it. 0, or -1 (no memory: nothing changed). An
 * aircraft that is chosen stays so as long as it is there. */
int osw_table_set(osw_table *t, const oa_sbx_aircraft *ac, size_t n);
int osw_table_sort(osw_table *t, int col); /* the same column again: the other way round */
const oa_sbx_aircraft *osw_table_at(const osw_table *t, size_t row);
size_t osw_table_find(const osw_table *t, uint64_t id); /* n: it is not there */
/* The next row from `from` on, around the end, whose callsign begins with that; n: none. */
size_t osw_table_type(const osw_table *t, size_t from, const char *begins);
void osw_table_free(osw_table *t);

/* ---- files --------------------------------------------------------------- */

/* What a file on this computer is called in the server's library, by its path
 * (UTF-8): its name without the folder and the extension, with nothing in it
 * that a name there cannot have. *kind is OA_SBX_AIRPORT, OA_SBX_SCENARIO or
 * 0, as the extension says. 0, or -1: nothing is left. */
int osw_library_name(const char *path, char out[OA_SBX_NAME_MAX + 1u], int *kind);
/* That name, or one with a number after it when the library has the name and
 * the file there belongs to someone else. 1: it is there and will be replaced. */
int osw_free_name(char name[OA_SBX_NAME_MAX + 1u], int kind, const oa_sbx_file *f, size_t n);
/* The name on disk of a file that was fetched: with openfsd's extension, unless it has it. */
void osw_disk_name(const char *name, int kind, char *out, size_t cap);
const char *osw_kind_word(int kind); /* "airport", as in `rm airport NAME` */
/* "Sending EIDW, 320 of 1024 KB" */
void osw_file_text(int up, const char *name, const oa_sbx_progress *p, char *out, size_t cap);

/* ---- the conversation ---------------------------------------------------- */

/* One line of it, "" when there is nothing to show. at: seconds since
 * midnight on the user's clock. */
void osw_line_text(const oa_sbx_line *l, int at, char *out, size_t cap);

#define OSW_HISTORY 50u
typedef struct {
    char *line[OSW_HISTORY];   /* oldest first */
    size_t n;
    size_t at;                 /* n: the line being written */
    char *draft;               /* what was there before the first step back */
} osw_history;
void osw_history_add(osw_history *h, const char *line);
/* step -1: older, 1: newer. now: what is in the field. NULL: nothing there. */
const char *osw_history_step(osw_history *h, int step, const char *now);
void osw_history_free(osw_history *h);

/* Is this line for an aircraft, so that the one that is chosen has to go with
 * it? Not when it names one, or says nothing that is. */
int osw_for_aircraft(const oa_sbx_command *c, size_t n, const char *line);
/* A completion put into the line: 0 and the new cursor, or -1 (too long). */
int osw_complete(const char *line, size_t cursor, const oa_sbx_completion *c, char *out, size_t cap, size_t *at);

/* ---- its place ----------------------------------------------------------- */

typedef struct {
    int x, y, w, h;            /* of the whole window when it is not maximized */
    int dpi;                   /* that this was at */
    int maximized, on_top;
    int col, down;
    int width[OSW_COLS];       /* of the columns, at 96 dpi */
} osw_place;
void osw_place_default(osw_place *p); /* w 0: wherever Windows puts it */
/* The file's text. 0, or -1 and *p is the default: what is written there is not one. */
int osw_place_read(const char *text, size_t n, osw_place *p);
int osw_place_write(const osw_place *p, char *out, size_t cap); /* its length */
/* Into the work area of a monitor: moved, and made smaller if it has to be. */
void osw_place_fit(osw_place *p, int left, int top, int right, int bottom);

#endif

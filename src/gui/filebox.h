/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A dialog for opening and saving files, drawn like everything else: the
 * window toolkit has none of the system's. Places on the left (recent files,
 * home, documents, drives on Windows), what the directory holds on the right,
 * and one field that always has the keyboard:
 *
 *   opening: what is typed narrows the list; saving: it is the file's name;
 *   a path in it (typed or pasted) goes there. Tab completes a directory.
 *   Up, Down, Page Up, Page Down choose, Enter opens or saves, Esc cancels.
 *
 * Saving over a file asks first. There is one dialog, of the window's thread.
 * The window (ui_sbx.c) draws it above everything and gives it all input.
 */
#ifndef OPENFSD_GUI_FILEBOX_H
#define OPENFSD_GUI_FILEBOX_H

#include "gui/filelist.h"
#include "gui/widgets.h"

typedef struct filebox filebox;

typedef struct {
    int save;            /* or open */
    const char *title;   /* "Open an airport" */
    const char *what;    /* what the filter calls its files: "Airports" */
    const char *exts;    /* ".airport.json .apt" */
    const char *name;    /* saving: the name suggested, "" or NULL */
    const char *ext;     /* saving: what the name ends in */
    void (*done)(void *ud, const char *path); /* the file; NULL: cancelled */
    void *ud;
} filebox_ask;

filebox *filebox_new(void); /* NULL: no memory */
void filebox_free(filebox *b);
void filebox_open(filebox *b, const filebox_ask *ask); /* strings are copied */
int filebox_is_open(const filebox *b);
void filebox_cancel(filebox *b);
/* Draw it in the middle of `in`, inside the current window's layout space
 * (nk_layout_space_begin). chord: input.h; now: seconds. */
void filebox_draw(filebox *b, struct nk_context *ctx, struct nk_rect in, const gui_fonts *f, int chord, double now);

/* Recent files, the newest first, and the directory it opens in: the window
 * keeps both in its settings. */
#define FILEBOX_RECENT 12
void filebox_recent_add(filebox *b, const char *path);
void filebox_recent_drop(filebox *b, const char *path);
const char *filebox_recent(const filebox *b, int i); /* NULL: no more */
void filebox_dir_set(filebox *b, const char *dir);
const char *filebox_dir(const filebox *b);

#endif

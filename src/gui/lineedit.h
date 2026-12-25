/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A line typed in a terminal: keys as the terminal sends them go in, what to
 * write to it comes out. The line is one row, however long it is; it can be
 * taken off the screen, so that something else is printed, and put back. PURE:
 * platform.h's plat_term_* reads the keys. Used by sbxcli.c.
 */
#ifndef OPENFSD_GUI_LINEEDIT_H
#define OPENFSD_GUI_LINEEDIT_H

#include <stddef.h>

#include "core/buf.h"

#define LE_CAP 512u
#define LE_HISTORY 200

typedef struct {
    char line[LE_CAP];      /* UTF-8 */
    size_t n, cur;
    int secret;             /* a password: nothing is shown, nothing kept */
    /* internal */
    char *hist[LE_HISTORY];
    int nhist, at;          /* at == nhist: the line being written */
    char written[LE_CAP];   /* that line, while an older one is looked at */
    char esc[16];
    size_t nesc;
} le;

enum { LE_NONE = 0,
       LE_CHANGED,          /* draw it again */
       LE_DONE,             /* Enter: `line` is to be obeyed; then le_next */
       LE_TAB,
       LE_BREAK,            /* Ctrl+C */
       LE_END,              /* Ctrl+D on an empty line */
       LE_CLEAR             /* Ctrl+L: clear the screen, draw it again */ };

void le_init(le *e);
void le_free(le *e);
/* The next byte from the terminal. */
int le_key(le *e, unsigned char c);
/* The line was obeyed: into the history, and an empty one. */
void le_next(le *e);
/* Another line instead, the cursor at byte cur. */
void le_set(le *e, const char *line, size_t cur);
/* Write prompt and line over the row the cursor is in; width: the terminal's. */
void le_draw(const le *e, const char *prompt, int width, buf *out);
/* Take the row off the screen. */
void le_hide(buf *out);

#endif

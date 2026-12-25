/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* So that a crash or a power cut loses nothing: what an editor of the
 * sweatbox window has not saved is written beside the window's settings a
 * moment after each change (KIND-N.autosave), and offered again at the next
 * start. Saving, or closing the window after its question, takes it away.
 *
 * Several windows may be open on one settings directory: each has a number N
 * of its own, held with a lock (editors-N.lock) that ends with the process, so
 * the file of a window that still runs is never taken for one left behind. What
 * was left is renamed (KIND-N.left1 ..) and stays until the user takes it or
 * throws it away.
 *
 * The file: one line of JSON (where the document is from), then the document
 * in openfsd's format.
 */
#ifndef OPENFSD_GUI_EDSAVE_H
#define OPENFSD_GUI_EDSAVE_H

#include "core/buf.h"
#include "gui/filelist.h"

#define EDS_LEFT 9

typedef struct {
    const char *kind;        /* "airport" */
    char dir[FL_PATH];       /* "" nothing is kept */
    char base[FL_PATH];      /* DIR/KIND-N, "" not needed yet */
    unsigned long rev;       /* the state written last */
    int there;               /* a file is there */
    int failed;              /* it could not be written: said once */
    double since, wrote;     /* the first change not written yet; the last time */
    unsigned long seen;
    int left[EDS_LEFT + 1], nleft; /* what was left, the newest first */
} eds;

/* dir: sbw_dir. Finds what was left. Writes nothing when there is nothing. */
void eds_open(eds *s, const char *dir, const char *kind);
/* Every frame. rev: names the state of the document; dirty: it is not saved;
 * busy: not now if it can wait (a drag). write: the document into the buffer, 0
 * or -1. 1: it could not be written (once). */
int eds_poll(eds *s, double now, unsigned long rev, int dirty, int busy, int (*write)(void *ud, buf *out), void *ud,
             const char *path, const char *name);
double eds_next(const eds *s);     /* when eds_poll has something to do, < 0 never */
void eds_clear(eds *s);            /* nothing is unsaved: the file goes */

/* The newest thing left: 1 with what it was called and how long ago it was, or 0. */
int eds_offer(const eds *s, char *name, size_t ncap, char *age, size_t acap);
/* Read it: 0 with the document in out, and where it was from ("": nowhere). -1: it cannot be read. */
int eds_take(const eds *s, buf *out, char *path, size_t pcap, char *name, size_t ncap);
void eds_drop(eds *s);             /* it is taken care of, or not wanted: delete it */

void eds_age(double seconds, char *out, size_t cap); /* "3 minutes ago" */

#endif

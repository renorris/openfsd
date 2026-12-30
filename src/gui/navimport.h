/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Navigation data for the sweatbox from what the user has: X-Plane's files, of
 * version 11 or 12, in a folder or in the zip they were downloaded in, or
 * ARINC 424 text such as the FAA's CIFP (sweatbox/navxp.h, nav424.h). The files
 * have up to 200 MB: all of it is done by a thread of its own, beside the
 * window, which asks what there is with nvi_poll. openfsd ships none of this
 * data and gets none from anywhere.
 *
 *   x = nvi_new();
 *   nvi_find(...) or a dialog      a path
 *   nvi_open(x, path)              NVI_READING; nvi_percent
 *   nvi_poll(x) ...                NVI_READY: nvi_get_about, or NVI_FAILED: nvi_why
 *   nvi_make(x, airport)
 *   nvi_poll(x) ... !nvi_busy(x)   nvi_made: a set and its file, or why not
 *   nvi_take(x, ...)               they are the caller's
 *
 * The set has everything of the source: the whole world, for whatever airport.
 * All calls are for the window's thread. What was read takes some 200 MB. It goes
 * when the set is made, when another path is opened, and with nvi_free.
 */
#ifndef OPENFSD_GUI_NAVIMPORT_H
#define OPENFSD_GUI_NAVIMPORT_H

#include "core/buf.h"
#include "gui/filelist.h"
#include "sweatbox/apt.h"
#include "sweatbox/navdata.h"

#define NVI_WHY 400u /* a reason, in any language */

/* Every folder with such data in an X-Plane that is found on this computer. Of each X-Plane first what the
 * user has put there (Custom Data), then what it came with. fn gets each folder once. own: it is the user's. */
void nvi_find(void (*fn)(void *ud, const char *path, int own), void *ud);

/* Which file of a folder is the one to use, by its name alone: 0 it is none of them, else the more the better.
 * earth_fix.dat, or the zip file that Navigraph has for X-Plane 12 or 11 ("xplane12-native-2613-r1.zip",
 * "xplane12_native_2412.zip"): of these the newest cycle, and X-Plane 12's first. dir: it is a folder, as
 * such a zip becomes when it is unpacked. */
int nvi_rank(const char *name, int dir);
/* The best of Navigraph's zips in this folder: 1 and its path, or 0. */
int nvi_zip_in(const char *dir, char out[FL_PATH]);
/* What Navigraph calls its zip for X-Plane 12 at this time (seconds since 1970): "xplane12-native-2613-r1.zip". */
#define NVI_NAME 64u
void nvi_zip_name(char out[NVI_NAME], int64_t utc);

typedef struct nvi nvi;
nvi *nvi_new(void);            /* NULL: no memory */
void nvi_free(nvi *x);         /* stops what is going on */

/* What to use: a folder with earth_fix.dat, or one that has it in Custom Data, in Resources/default data, in a
 * folder of its own or beside it; one of those files; a zip with them, or a folder with such a zip among
 * others (nvi_rank); a file with ARINC 424 records, also in a folder or zip. */
enum { NVI_NONE = 0, NVI_READING, NVI_READY, NVI_FAILED };
void nvi_open(nvi *x, const char *path);
void nvi_stop(nvi *x);         /* gives the reading up: NVI_NONE */
void nvi_hold(nvi *x, int on); /* for tests: it stands still at its next piece, reading or making a set, until this is off or it is given up */
int nvi_state(const nvi *x);
int nvi_percent(const nvi *x); /* while it is reading, or making a set */
const char *nvi_path(const nvi *x);            /* what was opened */
const char *nvi_why(const nvi *x);             /* NVI_FAILED: in words */
const char *nvi_beside(const nvi *x);          /* NVI_FAILED: the right file, which is in the same folder as the wrong one; or "" */

enum { NVI_XPLANE = 1, NVI_ARINC };
typedef struct {
    int kind;                  /* NVI_XPLANE, NVI_ARINC */
    int zip;                   /* it is in a zip */
    char source[48];           /* "Navigraph (X-Plane 12)", "ARINC 424": as sbx_nav_about has it */
    char cycle[8];             /* "2601", "" not known */
    char from[12], to[12];     /* its first and last day, "2026-01-22", or "" */
    char at[FL_PATH];          /* the folder, zip or file it was found in */
    size_t points, airways;    /* how many were read */
} nvi_about;
const nvi_about *nvi_get_about(const nvi *x);  /* NVI_READY, else NULL */

/* Make the set (NVI_READY). own: an airport that the window has (NULL: none), for runways that the data does not place.
 * Nothing happens while it is being made already. Once it is made, what was read is gone: NVI_NONE. */
void nvi_make(nvi *x, const sbx_apt *own);
int nvi_busy(const nvi *x);    /* the last nvi_make is not done yet */

typedef struct {
    const sbx_nav *nav;        /* one reference; NULL: why */
    sbx_nav_about about;
    buf file;                  /* the same as a file */
    sbx_issues notes;          /* what was left out */
    char why[NVI_WHY];
    unsigned gen;              /* another one for every result */
} nvi_result;
/* The last one that is done, NULL: none; it stays when another path is opened. The pointer: until the next nvi_poll. */
const nvi_result *nvi_made(const nvi *x);
/* Move it out: the set (its reference) and the file, either may be NULL (not wanted). 0, or -1: there is none. */
int nvi_take(nvi *x, const sbx_nav **nav, buf *file);

/* What the thread has done since: 1 if something is different now. While
 * nvi_state is NVI_READING or nvi_busy, call it a few times a second. */
int nvi_poll(nvi *x);

#endif

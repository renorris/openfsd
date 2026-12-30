/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* X-Plane's airport data for the sweatbox window: where an installed X-Plane
 * has its apt.dat, the list of its airports, and one of them read and made
 * into an airport (sweatbox/aptdat.h). The file is 400 MB: all of that is done
 * by a thread of its own, beside the window, which asks what there is with
 * xpd_poll. openfsd ships none of this data and gets none from anywhere: the
 * file is the user's own.
 *
 * All calls are for the window's thread. The list of a file is kept in the
 * window's directory, with the file's size and time, so that it is there at
 * once the next time.
 */
#ifndef OPENFSD_GUI_XPDATA_H
#define OPENFSD_GUI_XPDATA_H

#include "gui/filelist.h"
#include "sweatbox/aptdat.h"

#define XPD_WHY 400u /* a reason, in any language */

/* Every apt.dat of an X-Plane that is found on this computer, the newest
 * version first: from the lists X-Plane's installer keeps, and in the usual
 * places. fn gets each file once. */
void xpd_find(void (*fn)(void *ud, const char *path), void *ud);
/* The directories where that looks for an X-Plane, 12 first. One can come twice, and there may be nothing there. */
void xpd_places(void (*fn)(void *ud, const char *root), void *ud);
/* A file's size and when it was last changed. 0, or -1: it is not there. */
int xpd_look_at(const char *path, uint64_t *size, int64_t *time);

typedef struct xpd xpd;
xpd *xpd_new(const char *dir); /* where the list is kept, "": nowhere. NULL: no memory */
void xpd_free(xpd *x);         /* stops what is going on */

/* The file to use: its airports are listed. */
enum { XPD_NONE = 0, XPD_LISTING, XPD_READY, XPD_FAILED };
void xpd_open(xpd *x, const char *path);
void xpd_stop(xpd *x);         /* gives the listing up: XPD_NONE */
int xpd_state(const xpd *x);
int xpd_percent(const xpd *x); /* while it is listing */
const char *xpd_path(const xpd *x);
const char *xpd_why(const xpd *x);             /* XPD_FAILED: in words */
const aptdat_index *xpd_index(const xpd *x);   /* XPD_READY, else NULL */
unsigned xpd_list(const xpd *x);               /* another number for another list: the entries of the one before are gone */

/* Read one of its airports and convert it. A later call takes the place of an
 * earlier one that is not done. */
void xpd_pick(xpd *x, const aptdat_entry *e, const aptdat_options *o);
int xpd_busy(const xpd *x);    /* the last xpd_pick is not done yet */

typedef struct {
    aptdat_airport raw;        /* as it is in the file */
    sbx_apt apt;               /* and as an airport */
    sbx_issues notes;          /* what was left out, renamed or guessed */
    aptdat_options how;
    int ok;                    /* else why */
    int have_raw;              /* there is something of it to look at */
    char why[XPD_WHY];
    unsigned gen;              /* another one for every result */
} xpd_result;
/* The last one that is done, NULL: none. Until the next xpd_poll. */
const xpd_result *xpd_made(const xpd *x);
/* Move it out: the airport and the data it is from (NULL: not wanted). 0, or -1:
 * there is none. The data alone is there also if no airport could be made of it. */
int xpd_take(xpd *x, sbx_apt *apt, aptdat_airport *raw);

/* What the thread has done since: 1 if something is different now. While
 * xpd_state is XPD_LISTING, or xpd_busy, call it a few times a second. */
int xpd_poll(xpd *x);

/* What is written on a sign's front, without its colours and arrows: "A1 27-9". */
void xpd_sign_text(const char *raw, char *out, size_t cap);

#endif

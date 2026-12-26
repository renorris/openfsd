/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The adapters on this computer, and those of this client's release
 * (docs/client.md "Adapters"; update.h has the signed list's format).
 *
 *   ROOT/ID/VERSION/   an adapter, unpacked
 *   ROOT/ID/current    the version in use
 *   ROOT/ID/old        versions to remove once nothing runs them, one a line
 *
 * ROOT is the adapters folder beside the client on Windows, and in the
 * settings directory elsewhere (an update replaces the whole app there);
 * OPENFSD_CLIENT_ADAPTERS names another.
 *
 * The release this client is from has a list of its adapters, fetched shortly
 * after the start and every hour. When it has another version of an installed
 * adapter (the client was updated), that is downloaded, checked and unpacked
 * beside the one in use, and the next start of the client takes it: a program
 * that runs keeps its files. The last list that checked out is kept, so the
 * launcher knows what there is before it has reached GitHub. A list of another
 * release is refused. A client built from source has no release, and only the
 * adapters that are here.
 *
 * No threads: like updater.h, a step never blocks and curl does the work.
 */
#ifndef OPENFSD_GUI_ADCHAN_H
#define OPENFSD_GUI_ADCHAN_H

#include <stddef.h>

#include "gui/adapters.h"
#include "gui/update.h"

typedef struct gadc gadc;

/* dir: the settings directory. version: this client's. online 0: only what
 * is on disk, no downloads. NULL when out of memory or without a directory. */
gadc *gadc_new(const char *dir, const char *version, int online);
/* This client's version, as gadc_new got it. */
const char *gadc_version(const gadc *c);
void gadc_free(gadc *c);
/* Advance; now: seconds, any monotonic clock. */
void gadc_step(gadc *c, double now);
int gadc_busy(const gadc *c); /* a child process runs */
unsigned gadc_serial(const gadc *c); /* changes when anything in a view may have */

enum { GADC_IDLE = 0, GADC_WORKING, GADC_FAILED };

typedef struct {
    char installed[GUP_VERSION_MAX]; /* "" when it is not */
    int state;     /* GADC_*: FAILED: the install the user asked for did not work out */
    int percent;   /* WORKING: 0..100, -1 unknown */
    text_ref why;  /* FAILED; else NULL */
    int listed;    /* the release has one for this computer: 1, 0, or -1 while no list is known */
    char offered[GUP_VERSION_MAX];
    char supports[GUP_SUPPORTS_MAX];
    char builds[GUP_BUILDS_MAX];
} gadc_view;

/* i: the client's index in adapters.h. */
void gadc_view_get(const gadc *c, int i, gadc_view *v);
/* Install the listed version of adapter i, or bring it up to that, in the
 * background. */
void gadc_install(gadc *c, int i);
/* 0, or -1 with why[] set (it runs). */
int gadc_remove(gadc *c, int i, char *why, size_t cap);
/* The program of the installed adapter i: 0, or -1 with why[] set to a whole
 * message: its client cannot be started. */
int gadc_program(const gadc *c, int i, char *out, size_t out_cap, char *why, size_t cap);
/* Fetch the list now. gadc_checks counts the checks that ended, one way or
 * the other. */
void gadc_check_now(gadc *c);
unsigned gadc_checks(const gadc *c);

/* The platform whose adapters run here: this one's, or Windows' when
 * OPENFSD_CLIENT_WINE names the command that runs them (gadc_runner). NULL:
 * none do. */
const char *gadc_platform(void);
const char *gadc_runner(void);

#endif

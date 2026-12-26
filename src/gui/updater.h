/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's updates (docs/client.md, "Updates"): look for a newer
 * release on GitHub, download this platform's build in the background,
 * check it against the release's signed manifest (update.h), and swap it
 * in when the user restarts or quits.
 *
 * No threads: downloads are curl child processes (platform.h) that main.c's
 * loop checks on with gupd_step, which never blocks. Checks run 20 s after
 * start and then every 6 hours (an hour after a failed one); a failed check
 * only goes to the log. Only release builds update (a checkout's version
 * is not a version), and only where the platform has builds. The adapters
 * update apart from this (adchan.h).
 */
#ifndef OPENFSD_GUI_UPDATER_H
#define OPENFSD_GUI_UPDATER_H

#include <stddef.h>
#include <stdint.h>

#include "core/text.h"
#include "gui/update.h"

typedef struct gupd gupd;

typedef struct {
    const char *version;   /* this build's (OPENFSD_VERSION) */
    int channel;           /* GUP_*; -1: this build's own (a dev build follows dev, an rc beta) */
    const char *skip;      /* a release the user skipped (may be NULL) */
    const char *work_dir;  /* for downloads: the settings directory */
} gupd_config;

enum {
    GUPD_OFF = 0,     /* not a release build, no builds for this platform, or turned off */
    GUPD_IDLE,        /* up to date, or waiting for the next check */
    GUPD_CHECKING,
    GUPD_DOWNLOADING, /* `version`, `percent` */
    GUPD_READY,       /* `version` is downloaded and checked: installs on restart or quit */
    GUPD_FAILED       /* `version` could not be downloaded or installed: `why` */
};

typedef struct {
    int state;
    char version[GUP_VERSION_MAX];
    int percent; /* downloading: 0..100, -1 unknown */
    text_ref why;    /* GUPD_FAILED; else NULL */
    char note[400];  /* the last check's outcome, for the Programs window */
    unsigned serial; /* changes whenever anything here does */
} gupd_view;

/* NULL when updates are off for this build (logged once). */
gupd *gupd_new(const gupd_config *c);
void gupd_free(gupd *u);
/* Advance: start the check when it is due, see whether curl finished, check
 * a download. now: seconds (any monotonic clock). Never blocks. */
void gupd_step(gupd *u, double now);
/* 1 while a child process runs (main.c polls more often then). */
int gupd_busy(const gupd *u);
void gupd_view_get(const gupd *u, gupd_view *v);
/* The user does not want the offered (or failed) release: drop it; the
 * caller remembers the version (settings update-skip). */
void gupd_skip(gupd *u);
/* Put the downloaded release in place of the running one. 0, or -1 with
 * *why set (the running build stays as it was). */
int gupd_install(gupd *u, text_ref *why);
/* After gupd_install: start the new build. 0 or -1. */
int gupd_relaunch(gupd *u);
/* The release's page on GitHub (for a failed update: download it by hand). */
void gupd_page_url(const gupd *u, char *out, size_t cap);
/* The platform name builds are published for (NULL: none). */
const char *gupd_platform(void);
/* Look for a release now (the Programs window's button); also retries a
 * failed update. */
void gupd_check_now(gupd *u);

#endif

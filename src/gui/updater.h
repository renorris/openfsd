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
 * is not a version), and only where the platform has builds.
 */
#ifndef OPENFSD_GUI_UPDATER_H
#define OPENFSD_GUI_UPDATER_H

#include <stddef.h>
#include <stdint.h>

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
    char why[200];
    char note[160];  /* the last check's outcome, for the Programs window */
    unsigned serial; /* changes whenever anything here or in an adapter's view does */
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
 * why[] set (the running build stays as it was). */
int gupd_install(gupd *u, char *why, size_t cap);
/* After gupd_install: start the new build. 0 or -1. */
int gupd_relaunch(gupd *u);
/* The release's page on GitHub (for a failed update: download it by hand). */
void gupd_page_url(const gupd *u, char *out, size_t cap);
/* The platform name builds are published for (NULL: none). */
const char *gupd_platform(void);
/* Look for a release now (the Programs window's button); also retries a
 * failed update. */
void gupd_check_now(gupd *u);

/* ---- adapters (adapters.h) ----
 *
 * A client update brings the installed adapters of its release along: they
 * are downloaded, checked and unpacked beside the old ones before the
 * banner offers the restart, and take over when the client is replaced. An
 * install the user asks for takes the adapter of the running client's own
 * release. Adapters are only for release builds, like updates. */

enum { GUPD_AD_NONE = 0, GUPD_AD_INSTALLED, GUPD_AD_WORKING, GUPD_AD_FAILED };

typedef struct {
    const char *id, *title, *about;
    char installed[GUP_VERSION_MAX]; /* "" when it is not installed */
    int state;                       /* GUPD_AD_*: FAILED says why (it may still be installed) */
    int percent;                     /* WORKING: 0..100, -1 unknown */
    char why[160];
} gupd_adapter_view;

/* This platform's adapters, at most cap: their count. u may be NULL (a
 * build without updates: installed versions only). */
size_t gupd_adapter_views(const gupd *u, gupd_adapter_view *out, size_t cap);
/* Install (or bring up to the client's own release) an adapter: a download
 * in the background. 0, or -1 with why[] set (busy, not now). */
int gupd_adapter_install(gupd *u, const char *id, char *why, size_t cap);
/* Remove an installed adapter (what a running copy holds goes at the
 * client's next start). 0 or -1. */
int gupd_adapter_remove(gupd *u, const char *id, char *why, size_t cap);
/* Start an installed adapter's program (also `openfsd-client --launch ID`,
 * without a gupd). 0, or -1 with why[] set. */
int gupd_adapter_launch(const char *id, char *why, size_t cap);
/* The program of an installed adapter, for a start with arguments: 0, or
 * -1 with why[] set (not for this computer, not installed, incomplete). */
int gupd_adapter_program(const char *id, char *out, size_t out_cap, char *why, size_t cap);
/* Outside Windows: the command that runs a Windows adapter (Wine, or a
 * CrossOver bottle), from OPENFSD_CLIENT_WINE; NULL when not set. With it,
 * Windows adapters count as this computer's; they start as RUNNER PROGRAM
 * ARGS. OPENFSD_CLIENT_ADAPTERS, when set, is where installed adapters are
 * (in place of the adapters folder beside the client). */
const char *gupd_adapter_runner(void);

#endif

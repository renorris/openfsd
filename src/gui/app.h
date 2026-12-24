/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* openfsd-client's two kinds of process (docs/client.md): the launcher
 * (launcher.c) and a map window (mapwin.c). main.c reads the command line
 * into gopts and runs one of them. The launcher starts each map window as
 * a process of its own: this binary with --map, its password on stdin.
 */
#ifndef OPENFSD_GUI_APP_H
#define OPENFSD_GUI_APP_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/log.h"

typedef struct {
    /* both */
    char dir[1024];      /* the settings directory */
    int have_dir;
    int quiet;           /* no log on stderr */
    double scale;        /* > 0: the interface scale */
    int win_w, win_h;    /* > 0: the window's size */
    const char *shot;    /* --screenshot FILE */
    double exit_after;   /* > 0: seconds */
    /* the account and network (the launcher's form, or the map's session) */
    const char *link, *label, *name, *group, *title;
    uint64_t cid;
    int p2p;             /* V2_P2P_*, or -1: not given */
    const char *pw_env;  /* the password from this environment variable */
    int pw_stdin;        /* ... or from the first line of stdin */
    /* the launcher */
    int programs;        /* open on updates and adapters */
    const char *launch;  /* --launch ADAPTER: start it, no window */
    /* a map window */
    int map;
    int have_center, have_range;
    double lat, lon, range;
    const char *select, *tune;
} gopts;

int launcher_run(const gopts *o);
int mapwin_run(const gopts *o);

/* Shared by both. */
void app_copy(char *dst, size_t cap, const char *src);
int app_write_file(const char *path, const buf *b);
/* The log on stderr unless quiet, keeping the time of day and dropping the
 * date: the line into `out` (for a log pane), or NULL. */
const char *app_log_line(int quiet, const char *line);

#endif

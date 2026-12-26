/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* openfsd-client's kinds of process (docs/client.md): the launcher
 * (launcher.c), a map window (mapwin.c), the sweatbox window (sbxwin.c), the
 * sweatbox terminal (sbxcli.c) and the sign-in check (signin.c).
 * main.c reads the command line into gopts and runs one of them. The
 * launcher starts the others as processes of their own: this binary with
 * --map, --sweatbox or --sign-in, the password on stdin.
 */
#ifndef OPENFSD_GUI_APP_H
#define OPENFSD_GUI_APP_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/log.h"
#include "core/text.h"
#include "gui/request.h"

typedef struct {
    /* both */
    char dir[1024];      /* the settings directory */
    int have_dir;
    int quiet;           /* no log on stderr */
    double scale;        /* > 0: the interface scale */
    int win_w, win_h;    /* > 0: the window's size */
    const char *shot;    /* --screenshot FILE */
    double exit_after;   /* > 0: seconds */
    const char *press;   /* --press TEXT: click on it half way to exit_after (gb_press) */
    /* the account and network (the launcher's form, or the map's session) */
    const char *link, *label, *name, *group, *title;
    uint64_t cid;
    int p2p;             /* V2_P2P_*, or -1: not given */
    const char *pw_env;  /* the password from this environment variable */
    int pw_stdin;        /* ... or from the first line of stdin */
    /* the launcher */
    int programs;        /* open on updates and adapters */
    int voice;           /* open on the voice page */
    int show_all;        /* --all-clients: also those that are not here */
    greq req;            /* --url LINK, --launch ID: what this start is for */
    /* the sign-in check */
    int sign_in;
    int look;            /* no login: what the server calls itself */
    /* a map window */
    int map;
    int have_center, have_range;
    double lat, lon, range;
    const char *select, *tune;
    /* the sweatbox window (sbxwin.h) */
    int sweatbox;
    int tab;                 /* SBW_*, or -1: the one it had */
    const char *file[8];     /* to open */
    int nfile;
} gopts;

int launcher_run(const gopts *o);
int mapwin_run(const gopts *o);
int sbxwin_run(const gopts *o);
enum { SIGNIN_REFUSED = 1, SIGNIN_UNREACHABLE = 4 }; /* its exit codes, besides 0 and 2 (usage) */
int signin_run(const gopts *o);
int look_run(const gopts *o); /* 0, or SIGNIN_UNREACHABLE */
/* The sweatbox terminal (sbxcli.c): what follows --sweatbox-cli, which it reads itself. */
int sbxcli_run(int n, char **arg);
/* Leave a request for the launcher that runs on dir. 0 or -1. */
int app_forward(const char *dir, const greq *r);

/* Shared by both. */
/* This program's language (lang.h) from the computer and, unless dir is NULL, the settings there. */
void app_language(const char *dir);
int app_default_dir(char *out, size_t cap); /* the settings directory without --config: 0 or -1 */
void app_copy(char *dst, size_t cap, const char *src);
/* "openfsd-client: ..." and a new line on stderr: what is wrong, before there is a window or a log. */
void app_complain(const char *fmt, ...) TEXT_PRINTF(1, 2);
int app_write_file(const char *path, const buf *b);
/* The log on stderr unless quiet, keeping the time of day and dropping the
 * date: the line into `out` (for a log pane), or NULL. */
const char *app_log_line(int quiet, const char *line);

#endif

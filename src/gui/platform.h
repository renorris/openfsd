/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's operating-system helpers for its updates (updater.c):
 * child processes (curl, ditto, rm), the running binary's path, replacing
 * files, opening a web page. With backend_glfw.c, the client's only
 * platform code (POSIX and Win32). Paths are UTF-8.
 */
#ifndef OPENFSD_GUI_PLATFORM_H
#define OPENFSD_GUI_PLATFORM_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef struct plat_proc plat_proc;

/* Start argv[0] (a full path; on POSIX a bare name is looked up in PATH)
 * with argv, no window, stdout and stderr into the files out_path and
 * err_path (NULL: discarded). NULL if it could not start. */
plat_proc *plat_spawn(const char *const *argv, const char *out_path, const char *err_path);
/* 0 while it runs; 1 once it ended: *code is its exit status (-1 if it was
 * killed) and p is freed. */
int plat_poll(plat_proc *p, int *code);
/* Stop it and free p. */
void plat_kill(plat_proc *p);
/* Start argv and leave it running on its own (the relaunch). 0 or -1. */
int plat_detach(const char *const *argv);

/* This running binary's full path. 0 or -1. */
int plat_self_path(char *out, size_t cap);
/* curl's path: the system's (macOS /usr/bin/curl, Windows System32\curl.exe),
 * else "curl" from PATH. */
const char *plat_curl(void);

/* rename(2), replacing `to`; on Windows also a running executable (it may
 * be renamed, never deleted). 0 or -1. */
int plat_rename(const char *from, const char *to);
int plat_remove(const char *path);
/* A directory and everything in it. Windows: here and now, as far as it
 * goes (a file a running program holds stays); POSIX: `rm -rf` started on
 * its own. 0, or -1 if anything stayed or it could not start. */
int plat_remove_tree(const char *path);
/* 1 if path exists (*size set when it is a file and size not NULL). */
int plat_exists(const char *path, uint64_t *size);
/* A directory that may be created (and its parents' existence assumed). */
int plat_mkdir(const char *path);
/* Mark a file executable (POSIX 0755; nothing on Windows). */
int plat_make_exec(const char *path);
FILE *plat_fopen(const char *path, const char *mode);
/* Open a web page in the user's browser. 0 or -1. */
int plat_open_url(const char *url);

#endif

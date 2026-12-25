/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* File names, for the file dialog (filebox.h): paths as text, extensions of
 * more than one part (".airport.json"), what a directory holds in the order
 * people expect. Pure: the caller reads directories (platform.h).
 * tests/unit/test_gui_filelist.c.
 */
#ifndef OPENFSD_GUI_FILELIST_H
#define OPENFSD_GUI_FILELIST_H

#include <stddef.h>
#include <stdint.h>

#define FL_PATH 1024
#define FL_NAME 256

typedef struct {
    char name[FL_NAME];
    int dir;
    uint64_t size;
    int64_t mtime; /* seconds since 1970 */
} fl_entry;
typedef struct {
    fl_entry *v;
    size_t n, cap;
} fl_list;
#define FL_MAX 20000u /* entries of a directory that are shown */

void fl_free(fl_list *l);
int fl_add(fl_list *l, const char *name, int dir, uint64_t size, int64_t mtime); /* 0, or -1 (full, too long) */
enum { FL_BY_NAME = 0, FL_BY_TIME = 1 };
/* Directories first, then by name (numbers in it as numbers, any case) or the newest first. */
void fl_sort(fl_list *l, int by);

/* ---- extensions: a list like ".airport.json .apt" ---- */

/* The one of the list the name ends in (any case), its length, or 0. */
size_t fl_ext(const char *name, const char *exts);
/* The name with ext at its end; one of the list that is there already is
 * replaced. 0, or -1 (does not fit). */
int fl_with_ext(const char *name, const char *exts, const char *ext, char *out, size_t cap);

/* ---- paths ---- */

int fl_is_sep(char c, int windows);
int fl_absolute(const char *path, int windows);
/* The directory with a name in it. An absolute name is taken as it is; "."
 * and ".." in it are resolved. 0, or -1 (does not fit). */
int fl_join(const char *dir, const char *name, int windows, char *out, size_t cap);
/* The directory it is in: 0, or -1 (a root). */
int fl_parent(const char *path, int windows, char *out, size_t cap);
const char *fl_leaf(const char *path, int windows);
/* Can a file be called that, on every system? */
int fl_name_ok(const char *name);
/* The part of text that names a directory ("sub/di" -> 4), 0: none. */
size_t fl_dir_part(const char *text, int windows);
/* Does the name contain what was typed (any case)? */
int fl_has(const char *name, const char *typed);
/* How well: 3 it is the name, 2 it is the name without its ending, 1 the name begins with it, 0 none of them. */
int fl_fit(const char *name, const char *typed, const char *exts);

#endif

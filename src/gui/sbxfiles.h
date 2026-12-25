/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox terminal's work on files alone, without a server: check,
 * convert, route, airport. sbxcli.c calls it. */
#ifndef OPENFSD_GUI_SBXFILES_H
#define OPENFSD_GUI_SBXFILES_H

#include "core/buf.h"
#include "sweatbox/apt.h"

typedef struct {
    void (*say)(void *ud, int wrong, const char *line); /* a line, without its end; wrong: to the errors */
    void *ud;
    int json;
    const char *aptdat, *out; /* --aptdat, -o; or NULL */
} sbf;

int sbf_is(const char *word); /* one of the words below */
/* arg[0] is the word. 0; 1: there is something wrong in the files, or it cannot
 * be done; 2: not called like this. */
int sbf_run(const sbf *f, char *const *arg, int n);

/* The whole file into out (its limit counts). 0, or -1 with a reason. */
int sbf_read(const char *path, buf *out, char *err, size_t cap);
int sbf_write(const char *path, const buf *b, char *err, size_t cap);
/* The file text `in` in the format that `path` ends in: .airport.json, .apt,
 * .scenario.json, .air. apt may be NULL: an .air needs it when the scenario
 * names places. What was lost goes to lost. 0, or -1 with a reason. */
int sbf_as(slice in, const char *path, const sbx_apt *apt, buf *out, sbx_issues *lost, char *err, size_t cap);

#endif

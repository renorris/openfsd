/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the launcher is asked from outside its window (docs/client.md "Join
 * links"): the operating system hands it an openfsd:// link the user
 * clicked, or a second start of the program leaves a request for the one
 * that runs already, in the settings directory:
 *
 *   DIR/run/launcher.lock   held by the running launcher
 *   DIR/run/launcher.cmd    one line: "show", "join LINK" or "launch ID"
 *
 * A link comes from anywhere (a web page, a chat), so it is not trusted: it
 * must be exactly a join link (crypto/keytext.h), only its host, port and key
 * are kept, written out again from the parsed values, and the user confirms
 * a network that is not saved yet. On a command line it is the last argument,
 * with nothing after it: a link that breaks out of its quotes cannot add
 * options. Pure: no I/O.
 */
#ifndef OPENFSD_GUI_REQUEST_H
#define OPENFSD_GUI_REQUEST_H

#include <stddef.h>

#include "crypto/keytext.h"
#include "gui/settings.h"

enum { GREQ_NONE = 0, GREQ_SHOW, GREQ_JOIN, GREQ_LAUNCH };
#define GREQ_MAX (JOINLINK_MAX + 16)

typedef struct {
    int kind;                      /* GREQ_* */
    char link[JOINLINK_MAX + 1];   /* JOIN; "" for one that was not a join link */
    char id[16];                   /* LAUNCH: an adapter's id, "map" or "sweatbox" */
} greq;

/* The window of ours (GUI_WIN_*, mapstat.h) that a LAUNCH names, -1: none. */
int greq_window(const char *id);

/* A link from outside into its canonical text. 0, or -1 and "". */
int greq_link(const char *text, char out[JOINLINK_MAX + 1]);

/* The link on a command line: "--url LINK" at its end, or a link as the
 * only argument. GREQ_ARGS_NONE: there is none; OK: out holds it; BAD: what
 * is there is not a join link (out is ""); REFUSED: arguments follow it. */
enum { GREQ_ARGS_NONE = 0, GREQ_ARGS_OK = 1, GREQ_ARGS_BAD = -1, GREQ_ARGS_REFUSED = -2 };
int greq_args(int argc, char *const *argv, char out[JOINLINK_MAX + 1]);

/* The request file's text: its length, or -1. */
int greq_format(const greq *r, char *out, size_t cap);
/* 0, or -1 (r->kind is GREQ_NONE). */
int greq_parse(greq *r, const char *text, size_t n);

/* One more argument (UTF-8) at the end of a Windows command line, out[*at],
 * quoted so that CommandLineToArgvW and the C runtime split it into the same
 * argument again. 0, or -1 when it does not fit. */
int greq_quote(char *out, size_t cap, size_t *at, const char *arg);

/* How a link stands to the saved networks: SAVED (*index has the same server
 * and key), MOVED (*index has the same key at another address), or NEW. */
enum { GREQ_NET_NEW = 0, GREQ_NET_SAVED, GREQ_NET_MOVED };
int greq_match(const gset *s, const char *link, int *index);

#endif

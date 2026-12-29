/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Inside src/sweatbox/ only: instructions as controllers say them ("turn left heading 250, descend and maintain 4000"), as commands
 * of cmd.h ("tl 250", "cm 4000"). cmd.c is what others call. PURE. */
#ifndef OPENFSD_SWEATBOX_PHRASE_H
#define OPENFSD_SWEATBOX_PHRASE_H

#include <stddef.h>

enum {
    SAID_NOT,    /* nothing of it is said like that */
    SAID_ONE,    /* the first instruction is in out, and all the others are understood too */
    SAID_NEWS,   /* understood, and there is nothing to do: "radar contact" */
    SAID_ASK,    /* it can mean two things: ask, and what it is about in out */
    SAID_PART    /* it begins with an instruction (in out), but what is at *next is not understood */
};
enum { ASK_TURN = 1, ASK_CIRCLE, ASK_MAINTAIN, ASK_OPTION, ASK_SIDE, ASK_LATER, ASK_TWO }; /* what to ask: sbx_cmd_why has the texts */
#define PHRASE_MAX 1100u /* room for out */

/* The first instruction of a piece of a line, p up to end. *next: what is behind it, NULL: nothing. */
int phrase_first(const char *p, const char *end, char *out, size_t cap, const char **next, int *ask);
/* Can this word be a callsign, or the end of one? */
int phrase_is_callsign(const char *p, size_t n);

#endif

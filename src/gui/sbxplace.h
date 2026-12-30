/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Airports by code or name, for the sweatbox window: those of the session
 * joined, of the server's library, and those that the server found (find in
 * client/sweatbox.h); which one somebody looks at, and how the commands name
 * one. PURE.
 */
#ifndef OPENFSD_GUI_SBXPLACE_H
#define OPENFSD_GUI_SBXPLACE_H

#include "client/sweatbox.h"
#include "sweatbox/native.h"

typedef struct {
    char icao[8];            /* its code */
    char name[64];           /* "" not known */
    char file[V2_SBX_FILENAME_MAX + 1]; /* its name in the library, where that is not its code; "" */
    uint8_t here;            /* it is in the session, */
    uint8_t worked;          /* 1: its arrivals wait for a clearance, 0: it runs by itself */
    uint8_t primary;
    uint8_t library;         /* the server has a file of it */
    uint8_t guess;           /* the server has not said that it knows it: these four letters may be one all the same */
    uint32_t aircraft, waiting;
} spl_row;

/* The airports that a text means, those in the session first; then the one with exactly this code, then those of the library, then the
 * rest as the server found them. Without a text: those in the session, and those of the library. x, of: the server's newest answer and
 * what it answers, which may be the text before this one; NULL none. Returns how many are in out. */
size_t spl_find(const char *text, const sbxc_view *v, const v2_sbx_found *x, const char *of, spl_row *out, size_t cap);
/* The one that Enter means: that code exactly, wherever it stands, else the first. n 0: 0. */
size_t spl_best(const char *text, const spl_row *r, size_t n);
/* The command that goes there: "airport KSFO", or with look only "center KSFO". 1, or 0: it is too long. */
int spl_line(const spl_row *r, int look, char *out, size_t cap);

/* Is more than one airport in use, so that a code has to say which one is meant? */
int spl_several(const sbxc_view *v);
/* A runway, "@stand" or approach as a command names it: "ksfo/28r" and "@ksfo/b12" once the session has more than one airport,
 * else as it is. icao "": the session's first. */
void spl_name(const sbxc_view *v, const char *icao, const char *what, char *out, size_t cap);
/* The next worked airport after this one in the list, and after the last the first. NULL: there is no other. */
const sbxc_airport *spl_next(const sbxc_view *v, const char *icao);

/* The airport that somebody looks at, of those that the server found around there: the first one near the middle. NULL: none. */
const v2_sbx_hit *spl_looks_at(const v2_sbx_found *x, sbx_pt mid, double across_nm);

#endif

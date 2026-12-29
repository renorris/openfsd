/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the form for new aircraft (ui_sbxadd.c) knows without a window: the
 * kinds of aircraft in the words that people use, the runway the traffic uses,
 * the next stand that suits, the way behind those on final, and the commands
 * that add one aircraft or several. PURE.
 */
#ifndef OPENFSD_GUI_SBXADD_H
#define OPENFSD_GUI_SBXADD_H

#include "sweatbox/air.h"
#include "sweatbox/apt.h"
#include "v2/sweatbox.h"

enum { SBA_STAND = 0, SBA_FINAL, SBA_INBOUND };

/* In the order of the list. Each but SBA_MIXED is one weight and engine of `add`. */
enum { SBA_AIRLINER = 0, SBA_HEAVY, SBA_REGIONAL, SBA_BUSINESS, SBA_LIGHT, SBA_HELICOPTER, SBA_MIXED, SBA_LIGHT_JET, SBA_TURBOPROP,
       SBA_COMMUTER, SBA_KINDS };

#define SBA_MOST 50          /* aircraft at a time, as in sweatbox/gen.c */
#define SBA_LINES 4096       /* room for the commands of so many */

typedef struct {
    int how;                 /* SBA_STAND.. */
    int kind;                /* SBA_* */
    char type[SBX_TYPE_MAX + 1]; /* "C172": this one; "": any of the kind */
    char rules;              /* 'I', 'V'; 0: as it is usual for the kind */
    int count;               /* 1..SBA_MOST */
    double gap;              /* miles between two of them in the air */
    char stand[SBX_NAME_MAX + 1];  /* "": the next one that suits */
    char runway[SBX_NAME_MAX + 1]; /* its end, "28R" */
    double miles;            /* to go to the runway or the airport; on final 0: behind the last one there */
    int bearing;             /* it comes from there, magnetic, 1..360 */
    int alt;                 /* inbound, feet */
} sba_form;

const char *sba_kind_name(int kind);                     /* "Light", in this program's language */
void sba_kind_like(int kind, char *out, size_t cap);     /* two that are often seen, "C172, P28A"; "" for SBA_MIXED */
int sba_kind_of(const char *type);                       /* the kind of a type, or -1: not known, or one of none of these */
char sba_rules(const sba_form *f);                       /* 'I' or 'V': what it will fly by */
/* What an airport of that size mostly has, and where one that is inbound comes in, as a first proposal. */
int sba_usual_kind(const sbx_apt *a);
void sba_usual_inbound(const sbx_apt *a, char rules, double *miles, int *alt);

/* The runway end that the traffic lands on (landing) or leaves from, first of all the traffic that flies by the same rules
 * ('I' 'V'): 2 when that is what decided, 1 when it was other traffic. Without any traffic on a runway 0 and the longest
 * one's first end, "" when there is none. */
int sba_runway(const sbx_apt *a, const v2_sbx_aircraft *ac, size_t n, int landing, char rules, char out[SBX_NAME_MAX + 1]);
/* The runway on whose final a scenario puts most of those who fly by these rules, also those that come later: how many
 * they are. 0 and "": there are none. */
int sba_air_runway(const sbx_air *a, char rules, char out[SBX_NAME_MAX + 1]);
/* May one be put on this stand (a surface of the airport)? */
int sba_stand_free(const sbx_apt *a, const v2_sbx_aircraft *ac, size_t n, size_t surface);

/* The stand that the next one gets, "" when none is free; how far the first one begins, when the form does not say it: behind
 * the last one on that final. */
const char *sba_next_stand(const sba_form *f, const sbx_apt *a, const v2_sbx_aircraft *ac, size_t n);
double sba_first(const sba_form *f, const sbx_apt *a, const v2_sbx_aircraft *ac, size_t n);

/* "add i l j ", the place, and its type: one at this place, "@101" or "28R 8". */
void sba_one(const sba_form *f, const char *where, char *out, size_t cap);
/* The commands for all of them, ';' between two: how many commands. 0: there is no runway or no stand for that. */
int sba_lines(const sba_form *f, const sbx_apt *a, const v2_sbx_aircraft *ac, size_t n, char *out, size_t cap);

/* Is this callsign named in a text of the server? Where (0..), or -1. */
long sba_named(const char *text, const char *callsign);

#endif

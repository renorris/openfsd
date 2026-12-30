/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the form for new aircraft (ui_sbxadd.c) knows without a window: the
 * kinds of aircraft in the words that people use, the runway the traffic uses,
 * the next stand that suits, the way behind those on final, a route as somebody
 * pastes it and a place on it, and the commands that add one aircraft or
 * several. PURE.
 */
#ifndef OPENFSD_GUI_SBXADD_H
#define OPENFSD_GUI_SBXADD_H

#include "sweatbox/air.h"
#include "sweatbox/apt.h"
#include "sweatbox/sim.h"
#include "v2/sweatbox.h"

enum { SBA_STAND = 0, SBA_FINAL, SBA_INBOUND, SBA_ROUTE };

/* In the order of the list. Each but SBA_MIXED is one weight and engine of `add`. */
enum { SBA_AIRLINER = 0, SBA_HEAVY, SBA_REGIONAL, SBA_BUSINESS, SBA_LIGHT, SBA_HELICOPTER, SBA_MIXED, SBA_LIGHT_JET, SBA_TURBOPROP,
       SBA_COMMUTER, SBA_KINDS };

#define SBA_MOST 50          /* aircraft at a time, as in sweatbox/gen.c */
#define SBA_LINES 4096       /* room for the commands of so many */
#define SBA_WAY 512          /* room for a route: a command is no longer than SBX_LINE_MAX */
#define SBA_PLACE 20         /* for a place on it, "LUMIX-20" */

typedef struct {
    char airport[8];         /* the commands name this one, "KSFO": the session has several. "": none has to be named */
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
    int alt;                 /* inbound, feet; on a route < 0: what it has there by its plan */
    /* on a route */
    char route[SBA_WAY];     /* as somebody wrote or pasted it */
    char place[SBA_PLACE];   /* "": where one mostly wants it; the simulation knows */
    int fits;                /* any type that fits the route, whatever `kind` and `type` say */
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

/* ---- on a route ---- */

/* A route as `add` takes it, of one that was pasted from anywhere: capital letters, one blank between two words, no dots between
 * names ("SOKRA..LUMIX.LUMI2R"), no times behind the airports. */
void sba_route_clean(const char *typed, char *out, size_t cap);
/* Its first and last word, "EGLL - EIDW", and what is between them. */
void sba_route_name(const char *route, char *name, size_t cap, char *middle, size_t cap2);
/* A place on it in the words of `add`: "lumix-20", "LUMIX", "40%": 1 and in capital letters, or 0: it is none. */
int sba_place_read(const char *typed, char out[SBA_PLACE]);
/* In two parts: the name, "" for a share of the way; miles behind it, < 0 before it; or the percent. */
int sba_place_parts(const char *place, char name[12], double *nm);
/* The place so many miles along the way, by the next fix: "LUMIX-12". 0, or -1: there is none there. */
int sba_place_at(const sbx_along *w, double nm, char out[SBA_PLACE]);
/* The command, all in small letters. as: "EIN123/A320,RYR45P/B738", "": the server chooses. 1, or 0: it is too long. */
int sba_route_line(const sba_form *f, const char *as, char *out, size_t cap);
/* The routes used before, one after another with a '|' between them, the newest first: this one is put in front. */
#define SBA_USED 6
void sba_used_put(char *list, size_t cap, const char *route);
int sba_used_at(const char *list, int i, char *out, size_t cap); /* 1, or 0: there are no more */

/* Is this callsign named in a text of the server? Where (0..), or -1. */
long sba_named(const char *text, const char *callsign);

#endif

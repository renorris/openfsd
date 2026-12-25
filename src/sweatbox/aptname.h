/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Inside src/sweatbox/ only: names for what an apt.dat has, for aptconv.c. The
 * data has names as people wrote them ("Gate 14B", "TWY A 1", "Ramp Start"); an
 * airport of ours needs one word, once, that a command can say. PURE. */
#ifndef OPENFSD_SWEATBOX_APTNAME_H
#define OPENFSD_SWEATBOX_APTNAME_H

#include "core/slice.h"
#include "sweatbox/aptdat.h"

/* "A 1", "TWY A1", "Alpha 1": "A1". "" when nothing of it is a name. */
void aptname_taxiway(const char *raw, char out[SBX_NAME_MAX + 1]);
/* "Gate 14B": "14B", "GA Ramp 3": "GA3". By what the stand is for when its name
 * says nothing: "GA", "HGR", "CARGO". */
void aptname_stand(const aptdat_ramp *r, char out[SBX_NAME_MAX + 1]);

/* The next letter of a text (UTF-8), which moves on: what has an accent comes
 * without it, in small letters. */
char aptname_letter(const char **s);

/* The names in use, and the way to a new one. */
typedef struct {
    struct aptname_slot *v;
    size_t n, cap;           /* cap: a power of two */
} aptname_set;
void aptname_free(aptname_set *s);
int aptname_has(const aptname_set *s, const char *name);
int aptname_add(aptname_set *s, const char *name);  /* 0 or -1 */
/* A number of the caller's for a name in the set, -1 to begin with; NULL: the
 * name is not in it. Good until the next name is added. */
int *aptname_id(const aptname_set *s, const char *name);
/* base itself, or with a number after it ("HGR2", "51R_2") when it is taken or
 * `number` (then from 1 on); added to the set. 0 or -1. */
int aptname_new(aptname_set *s, const char *base, int number, char out[SBX_NAME_MAX + 1]);
/* As people sort them: A2 before A10. */
int aptname_cmp(const char *a, const char *b);

/* The letters registrations begin with where an airport with that ICAO code is. */
const char *aptname_registration(const char *icao);
/* Does the airline (ICAO's code) fly mostly turboprops? */
int aptname_flies_props(const char *airline);

#endif

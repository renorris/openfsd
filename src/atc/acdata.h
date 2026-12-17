/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Aircraft types: the wake classes the STARS automation separates by (the
 * consolidated wake turbulence category A-I, the FAA weight class, the ICAO
 * wake category), read from the two documents the client downloads
 * (AircraftCwt.json, AircraftSpecs.json), or a built-in table of common
 * types when the facility data brings none; and those built-in documents.
 *
 * Pure: no I/O, no globals.
 */
#ifndef OPENFSD_ATC_ACDATA_H
#define OPENFSD_ATC_ACDATA_H

#include <stddef.h>

#include "core/buf.h"

typedef struct {
    char type[8];      /* ICAO type designator */
    char cwt;          /* 'A'..'I', 0 unknown */
    char weight;       /* FAA weight class: 'J' super, 'H' heavy, 'L' large, 'S' small; 0 unknown */
    char wtc;          /* ICAO wake turbulence category: 'J', 'H', 'M', 'L'; 0 unknown */
    char engine;       /* engine type: 'P' piston, 'T' turboprop/turboshaft, 'J' jet, 'E' electric,
                        * 'R' rocket; 0 unknown */
} nas_actype;

typedef struct {
    nas_actype *t;     /* sorted by type */
    size_t n, cap;
} nas_acdata;

/* Merge a document in (entries of either document; a type in both keeps
 * what each says). 0, or -1 if it is not a JSON array of objects. */
int nas_acdata_load_cwt(nas_acdata *d, const char *json, size_t n);
int nas_acdata_load_specs(nas_acdata *d, const char *json, size_t n);
/* The built-in table. */
int nas_acdata_builtin(nas_acdata *d);
void nas_acdata_free(nas_acdata *d);
/* A type by designator (a flight plan's aircraft field: "H/B744/L" and
 * "B744/L" name B744). NULL if unknown. */
const nas_actype *nas_acdata_find(const nas_acdata *d, const char *aircraft);
/* An AircraftSpecs EngineType ("Jet", "Turboprop/Turboshaft", ...) as its
 * code (nas_actype.engine); 0 unknown. */
char nas_engine_type(const char *s);
/* The designator in a flight plan's aircraft field ("" none). */
void nas_actype_of(const char *aircraft, char out[8]);

/* The built-in table as the two documents the client downloads. */
void nas_acdata_builtin_cwt_json(buf *b);
void nas_acdata_builtin_specs_json(buf *b);

#endif

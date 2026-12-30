/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* openfsd's own airport and scenario files (docs/sweatbox-files.md), and the
 * one way in for every file: these functions tell the formats apart by what is
 * in the file, never by its name. PURE.
 *
 * NAME.airport.json, NAME.scenario.json: JSON (RFC 8259), UTF-8, described by
 * the schemas in docs/schemas/. Principles:
 *   - It says what it means: "3.1W" and not a number with a sign to guess,
 *     {"stand": "101"} and not coordinates to look up, names instead of codes.
 *   - What can be worked out is not written: where surfaces meet, the engine of
 *     a known type, the altitude on a final. What is written wins. What says
 *     nothing is not written either: a displacement of 0, squawk 1200.
 *   - Made for version control: one canonical layout, a stand or a hold on one
 *     line, order kept, so that a small change is a small diff, and reading and
 *     writing a file gives the same bytes. Notes of several lines are a list.
 *   - Room to grow: "version" goes up only when an older reader would get it
 *     wrong. Members a reader does not know are kept and written back.
 */
#ifndef OPENFSD_SWEATBOX_NATIVE_H
#define OPENFSD_SWEATBOX_NATIVE_H

#include "sweatbox/air.h"
#include "sweatbox/apt.h"

#define SBX_NATIVE_VERSION 1   /* of an airport, and of a scenario at one airport */
#define SBX_SCENARIO_VERSION 2 /* of a scenario that spans airports. Written only then: an older openfsd refuses it, and
                                * would else put aircraft at the wrong airport */
#define SBX_AIRPORT_EXT ".airport.json"
#define SBX_SCENARIO_EXT ".scenario.json"
/* What the functions here read of openfsd's formats. More than a file can have
 * (SBX_FILE_MAX, which whoever opens or receives one checks), so that a copy of
 * unsaved work comes back whatever its size. */
#define SBX_COPY_MAX (8u * SBX_FILE_MAX)

typedef enum {
    SBX_FMT_UNKNOWN = 0,
    SBX_FMT_AIRPORT,        /* openfsd's */
    SBX_FMT_SCENARIO,
    SBX_FMT_APT,            /* TWRTrainer's */
    SBX_FMT_AIR
} sbx_format;
sbx_format sbx_format_of(slice text);

/* An airport from either format. As sbx_apt_read; -1 also for a newer version
 * than this reader's (the issue says so). *fmt may be NULL. */
int sbx_airport_read(slice text, sbx_apt *a, sbx_issues *issues, sbx_format *fmt);
/* openfsd's format, canonical. 0, SBX_TOO_LARGE when it is more than `out` can
 * take (its limit: SBX_FILE_MAX for a file, SBX_COPY_MAX for a copy) or the
 * airport more than sbx_apt_join, or -1: no memory, nothing else. When not 0, out is as long as it was and has its error
 * set. What would be larger than SBX_FILE_MAX in the usual layout is written with
 * one aircraft, stand or taxiway to a line and without blanks between the values.
 * A runway or taxiway with fewer than two points, or a stand without a place, is
 * not written: it is not there yet. */
int sbx_airport_write(const sbx_apt *a, buf *out);
/* An airport's file in openfsd's format without its pavement, which is only drawn, and without blanks between the values. All else is
 * as it was, also the order of runways, taxiways and stands. 1; 0: it has no pavement (nothing is written), or -1: out has no room. The
 * file must be one that can be read. */
int sbx_airport_lean(slice file, buf *out);

/* A scenario from either format, not resolved yet (sbx_air_resolve) as far as
 * places are given by name. */
int sbx_scenario_read(slice text, sbx_air *a, sbx_issues *issues, sbx_format *fmt);
int sbx_scenario_write(const sbx_air *a, buf *out);
/* A scenario read from an .air has coordinates: name the places that are a
 * parking space, or on a final, of this airport. Nothing moves by more than a
 * few feet. The scenario's airport is set too when it has none. Returns how many
 * were named. Aircraft at another airport of the scenario stay as they are. */
int sbx_scenario_name_places(sbx_air *a, const sbx_apt *apt);

#endif

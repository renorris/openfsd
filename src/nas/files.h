/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the data endpoints need of their files, without I/O: the corners a
 * tower cab image carries in its EXIF GPS tags, HTTP and ISO 8601 times,
 * and the dates that tell a client its copy of an ARTCC is old. */
#ifndef OPENFSD_NAS_FILES_H
#define OPENFSD_NAS_FILES_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "nas/navdata.h"

/* A tower cab image's corners: GPSLatitude/GPSLongitude (with their refs)
 * the bottom left, GPSDestLatitude/GPSDestLongitude the top right. 0, or
 * -1 when the JPEG lacks any of the eight tags (the client cannot place
 * it). */
int nas_cab_corners(const uint8_t *p, size_t n, nas_geo *bottom_left, nas_geo *top_right);

/* Seconds since 1970 (UTC) of an HTTP date ("Sun, 06 Nov 1994 08:49:37
 * GMT"; the RFC 850 and asctime forms too): 0, or -1. */
int nas_http_date_parse(const char *s, size_t n, long long *out);
/* The HTTP date of t: 29 characters and a NUL. */
void nas_http_date_put(long long t, char out[30]);

/* An ISO 8601 date and time as ARTCC documents write it
 * ("2026-12-16T00:00:00Z", fractions and an offset allowed): 0, or -1. */
int nas_iso_parse(const char *s, size_t n, long long *out);
/* t as "2026-12-16T00:00:00Z" (20 characters and a NUL). */
void nas_iso_put(long long t, char out[21]);

/* Newer files than an ARTCC document says it has. */
typedef struct {
    long long doc_s;           /* the document file's (0: none) */
    long long aliases_s;       /* the aliases file's (0: none) */
    const char *const *maps;   /* video map ids with a file, */
    const long long *maps_s;   /* and its time */
    size_t nmaps;
} nas_doc_times;

/* The document as clients get it: lastUpdatedAt the latest of its own and
 * of every file it names, aliasesLastUpdatedAt the aliases file's when
 * newer, each video map's lastUpdatedAt its file's when newer. Unchanged
 * dates keep their text. *updated (may be NULL): the lastUpdatedAt given,
 * which the summary repeats. 0, or -1 (not an ARTCC document: out has it
 * as it was). */
int nas_doc_stamp(const char *doc, size_t n, const nas_doc_times *t, buf *out, long long *updated);

#endif

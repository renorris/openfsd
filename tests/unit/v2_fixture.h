/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Reader for the v2 golden fixtures (tests/fixtures/v2/, see gen.py there). */
#ifndef OPENFSD_TEST_V2_FIXTURE_H
#define OPENFSD_TEST_V2_FIXTURE_H

#include <stddef.h>
#include <stdint.h>

#include "core/slice.h"

#define V2FX_DIR "tests/fixtures/v2/"
#define V2FX_MAX 9000

typedef struct {
    char file[96];
    uint32_t file_type; /* message type the file is for */
    char name[64], desc[256], self[16], di[64], dir[16];
    int has_fsd, has_fsd_out;
    char fsd[V2FX_MAX];         /* unescaped line, no CRLF */
    size_t fsd_n;
    char fsd_out[V2FX_MAX];
    size_t fsd_out_n;
    unsigned char hex[V2FX_MAX];
    size_t hex_n;
} v2_fixture;

/* Call fn for every record of every catalog type's fixture file. Returns
 * the number of records, or -1 if a file is missing or unreadable. */
int v2fx_each(void (*fn)(const v2_fixture *fx, void *user), void *user);

/* Session table (sessions.txt). */
uint64_t v2fx_session(const char *callsign); /* 0 if unknown */
int v2fx_to_session(void *user, slice callsign, uint64_t *out);
int v2fx_to_callsign(void *user, uint64_t session, char *out, size_t cap);

#endif

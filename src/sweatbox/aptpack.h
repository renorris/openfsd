/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A pack of airports: an apt.dat of X-Plane's in a quarter of the space, from which one airport can be read without the
 * rest (tools/airports.py makes it and says how it is laid out). An airport's rows are in it word for word.
 *
 * PURE: bytes in, structures out. The caller reads the file, piece by piece: its first APTPACK_HEAD bytes, then what
 * lies at the places it is told here. Nothing in it is trusted: a length counts only if it fits into the file and is no
 * more than an airport or a list can have, every piece has a checksum, and a damaged file gives nothing.
 */
#ifndef OPENFSD_SWEATBOX_APTPACK_H
#define OPENFSD_SWEATBOX_APTPACK_H

#include "sweatbox/aptdat.h"

#define APTPACK_HEAD 128u
#define APTPACK_MAX (1024u * 1024u * 1024u) /* bytes of such a file */
#define APTPACK_TITLE_MAX 95u
#define APTPACK_DATE_MAX 10u

typedef struct {
    uint64_t off;            /* in the pack */
    uint32_t packed, len;    /* its bytes there, and unpacked */
    uint32_t crc;            /* of what is unpacked (CRC-32) */
} aptpack_piece;

typedef struct {
    uint64_t size;           /* of the pack */
    uint64_t source_size;    /* of the apt.dat */
    uint8_t source_sha256[32];
    uint32_t airports;
    uint32_t info, head, tail; /* lengths of the texts that follow the first APTPACK_HEAD bytes, in this order */
    uint32_t text_crc;       /* of the three */
    aptpack_piece licence, index;
    uint64_t first;          /* where the first airport is */
} aptpack;

/* From the file's first APTPACK_HEAD bytes and its size. 0, or -1: it is no such file, or not all of it. */
int aptpack_open(slice first, uint64_t file_size, aptpack *p);

/* How many bytes follow the first APTPACK_HEAD, before the pieces: for the next two. */
size_t aptpack_texts_len(const aptpack *p);
typedef struct {
    char title[APTPACK_TITLE_MAX + 1u]; /* "Global Airports of X-Plane 12.4.4-r2" */
    char date[APTPACK_DATE_MAX + 1u];   /* "2026-09-02": the data's */
    slice head;              /* the apt.dat's rows before its first airport */
} aptpack_about;
/* 0, or -1: damaged. out->head points into texts. */
int aptpack_texts(const aptpack *p, slice texts, aptpack_about *out);

/* The list of all airports, as aptdat_index_feed makes it from the apt.dat: off and len are those of the apt.dat.
 * packed: the bytes at p->index. NULL: damaged, or no memory (*damaged says which). */
aptdat_index *aptpack_index(const aptpack *p, slice packed, int *damaged);
/* Where an airport is, by the identifier of its row (aptdat_entry.id); when none has that, by its ICAO code, then by its
 * FAA code. 1; 0: there is no such airport; -1: damaged, or no memory (*damaged). */
int aptpack_find(const aptpack *p, slice packed, const char *id, aptpack_piece *out, int *damaged);
/* A piece unpacked and checked, with `before` put in front of it (n 0: nothing). malloc'd, NUL-terminated; *len without
 * the NUL. NULL: damaged, or no memory. */
char *aptpack_unpack(const aptpack_piece *w, slice packed, slice before, size_t *len, int *damaged);

/* CRC-32 (the one of zip and PNG), from the crc of what was before, 0 at the start. */
uint32_t aptpack_crc(uint32_t crc, const void *p, size_t n);

#endif

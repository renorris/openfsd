/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Zip files. Pure: no I/O, no allocation.
 *
 * guz_next: the client's adapters come as zip files whose entries are stored,
 * not compressed (tools/client-dist.sh writes them so): this reads one in
 * memory, entry by entry. The zip has already been checked against the
 * release's signed manifest; this checks each entry's CRC-32 too, and
 * refuses any name that could land outside the directory it is unpacked into.
 *
 * guz_end ... guz_take: a zip that the user has, of any size, by the list at its
 * end: the caller reads the parts it asks for, and only the files it wants. They
 * are read in memory and never unpacked: a name is only compared, never used as
 * a path.
 */
#ifndef OPENFSD_GUI_UNZIP_H
#define OPENFSD_GUI_UNZIP_H

#include <stddef.h>
#include <stdint.h>

#include "core/text.h"

#define GUZ_NAME_MAX 200u

typedef struct {
    char name[GUZ_NAME_MAX]; /* relative, '/'-separated; a directory ends in '/' */
    const uint8_t *data;     /* into the zip */
    size_t size;
    int dir;
} guz_entry;

/* The entry at *off (start at 0): 1 and *off moved past it, 0 at the end
 * of the entries, -1 (why set) for anything not a stored, unencrypted zip
 * entry with a safe name and a matching CRC-32. */
int guz_next(const uint8_t *zip, size_t n, size_t *off, guz_entry *e, text_ref *why);

/* ---- a zip by its list ---- */

#define GUZ_TAIL 65557u      /* read this much of the end of the file, or all of it */
#define GUZ_HEAD 30u         /* and this much at the `off` of a file in it */

/* Where the list is: 0, or -1: this is no zip (or one of more than 4 GB, or in
 * several parts). size: of the file whose end `tail` is. */
int guz_end(const uint8_t *tail, size_t n, uint64_t size, uint32_t *off, uint32_t *len);
typedef struct {
    const char *name;        /* in the list, not ended by a NUL */
    size_t nname;
    uint32_t off, csize, usize, crc;
    unsigned method;         /* 0 stored, 8 deflate */
    int encrypted;
} guz_file;
/* The next file of the list (*at 0 at the start). 1, 0: the end, -1: it is damaged. */
int guz_list(const uint8_t *list, size_t n, size_t *at, guz_file *f);
/* Where its data begins, from the GUZ_HEAD bytes at its `off`. 0 or -1. */
int guz_data(const uint8_t *head, const guz_file *f, uint64_t size, uint32_t *off);
/* 1: it can be that large. A file that says it grows by more than deflate can is not worth making room for. */
int guz_possible(const guz_file *f);
/* Its data (csize bytes) made into the file (room for usize bytes), its CRC-32 checked. 0 or -1. */
int guz_take(const guz_file *f, const uint8_t *data, uint8_t *out);
/* The same for its beginning: at most cap bytes, from the first n of its data. Returns how many. */
size_t guz_peek(const guz_file *f, const uint8_t *data, size_t n, uint8_t *out, size_t cap);

/* CRC-32 (IEEE, as zip and PNG use). */
uint32_t guz_crc32(const uint8_t *p, size_t n);

#endif

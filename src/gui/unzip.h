/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The client's adapters come as zip files whose entries are stored, not
 * compressed (tools/client-dist.sh writes them so): this reads one in
 * memory, entry by entry. Pure: no I/O, no allocation. The zip has already
 * been checked against the release's signed manifest; this checks each
 * entry's CRC-32 too, and refuses any name that could land outside the
 * directory it is unpacked into.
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

/* CRC-32 (IEEE, as zip and PNG use). */
uint32_t guz_crc32(const uint8_t *p, size_t n);

#endif

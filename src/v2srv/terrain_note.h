/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A note, in a small file of the server's own, that it has read and checked
 * all of the terrain file and found it good, so that the next start need not:
 * that is 100 MB from the disk and 0.4 s of a processor's time. It holds what
 * the file was (net/fs.h, fs_id), when that was checked, and the file's header
 * with the SHA-256 of all the rest.
 *
 * It counts for a file that is in every way what it was, and had been so for a
 * while when it was checked: the system's times go by steps, and a change
 * within the same one would not show. Anything else, and a note that is not
 * exactly as this server writes it, is no note. The number of the disk is not
 * looked at: some systems give out another one at every start. Should a file have changed all
 * the same, heights are wrong, and nothing is read outside of it (terrain.h).
 *
 * The file may be shared by many servers and be read-only: each has its own
 * note, in its data directory. When what terrain_check looks at changes, the
 * note gets another version. */
#ifndef OPENFSD_V2SRV_TERRAIN_NOTE_H
#define OPENFSD_V2SRV_TERRAIN_NOTE_H

#include <stdint.h>

#include "core/slice.h"
#include "net/fs.h"
#include "radio/terrain.h"

typedef struct {
    fs_id file;             /* as it was before the check */
    int64_t at_ms;          /* Unix time when the check began */
    uint8_t id[TERRAIN_HDR];
} terrain_note;

#define TERRAIN_NOTE_MAX 320u
#define TERRAIN_NOTE_SETTLED_MS 3000 /* the times of some file systems go by 2 s */

/* The note as the text of its file; returns the length. */
size_t terrain_note_format(char out[TERRAIN_NOTE_MAX], const terrain_note *n);
/* 0, or -1 when it is anything but such a text. */
int terrain_note_parse(slice text, terrain_note *n);
/* Whether it is about this file, and to be relied on. */
int terrain_note_holds(const terrain_note *n, const fs_id *file, int64_t now_ms);

/* The note in the file at path, if it holds: 0 and the header that the terrain
 * file has to have; else -1. */
int terrain_note_read(const char *path, const fs_id *file, int64_t now_ms, uint8_t id[TERRAIN_HDR]);
/* 0, or -1: it could not be written, or would not hold. */
int terrain_note_write(const char *path, const terrain_note *n);

#endif

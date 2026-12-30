/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sets of navigation data that the user has imported, kept on this computer
 * so that the map and the command line have them at once: a folder "navdata"
 * beside the window's settings, for the user alone, with one file for every
 * cycle (sweatbox/navdata.h): the whole world, or what is around one airport,
 * which is what openfsd made of the data before. They are the user's own data with
 * whatever licence it has. Nothing here sends them anywhere.
 *
 * Not more than NVK_MAX of them and NVK_BYTES in all: the one that was used
 * longest ago goes first. What a file says is not believed until all of it was
 * read (sbx_nav_read).
 */
#ifndef OPENFSD_GUI_NAVKEEP_H
#define OPENFSD_GUI_NAVKEEP_H

#include "core/slice.h"
#include "sweatbox/navdata.h"

#define NVK_MAX 24
#define NVK_BYTES (64u * 1024u * 1024u)

typedef struct {
    char name[24];          /* "AIRAC 2601", or "EIDW 2601": of its file, and in a server's library */
    sbx_nav_about about;
    size_t bytes;
} nvk_set;

typedef struct nvk nvk;
/* dir: where the window's settings are; "": nothing is written, and what is put in is there until nvk_free. */
nvk *nvk_new(const char *dir);
void nvk_free(nvk *k);
size_t nvk_count(const nvk *k);
const nvk_set *nvk_at(const nvk *k, size_t i);  /* the world's, then by airport, the newest cycle first */
unsigned nvk_gen(const nvk *k);                 /* +1 when anything changes */

/* The set for an airport, one of the whole world before one of its own: of this cycle, else (any) the newest one. -1: there is
 * none. cycle "" or NULL: any. */
int nvk_find(const nvk *k, const char *icao, const char *cycle, int any);
/* Keep a set, as sbx_nav_write made it, in place of one of the same airport and cycle. Its number, or -1 (it is no set, the
 * disk is full, ...). */
int nvk_put(nvk *k, slice file);
/* All of it from the disk: 0 and *out (one reference) and, unless NULL, the file appended to *file; or -1. */
int nvk_load(nvk *k, size_t i, const sbx_nav **out, buf *file);
int nvk_remove(nvk *k, size_t i);               /* 0 or -1 */

/* The name of a set: capital letters and digits only, whatever the file says. */
void nvk_name(const sbx_nav_about *a, char out[24]);

#endif

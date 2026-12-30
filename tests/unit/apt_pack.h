/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Packs of airports for tests, from an apt.dat about invented ones: written by code that has nothing of tools/airports.py
 * or of the reader (src/sweatbox/aptpack.c), and without compressing anything (deflate's stored blocks), so that a test can
 * change a byte anywhere and put the checksums right. */
#ifndef OPENFSD_TEST_APT_PACK_H
#define OPENFSD_TEST_APT_PACK_H

#include "core/buf.h"

#define APT_PACK_LICENCE "The licence of airports that do not exist: do with them what you like.\n"

/* A pack at the end of out. title: "" leaves it out. 0, or -1. */
int apt_pack_make(slice aptdat, const char *title, buf *out);
/* The checksums that go with the bytes: of the first texts, the licence, the list and the header. Airports have theirs in
 * the list. Nothing is done with what is too short, or has lengths that are not there. */
void apt_pack_seal(char *p, size_t n);
/* Where the list's own bytes are in a pack (its first block's), or 0. */
size_t apt_pack_list(const char *p, size_t n);

void apt_pack_u32(char *p, uint32_t v);
uint32_t apt_pack_get(const char *p);

#endif

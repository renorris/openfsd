/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Deflate (RFC 1951), as files in a zip and the airports of a pack are compressed: all of one in memory at
 * once, into room that the caller has made. Pure: no I/O, no allocation, and
 * never a byte outside of either, whatever the input says. */
#ifndef OPENFSD_CORE_INFLATE_H
#define OPENFSD_CORE_INFLATE_H

#include <stddef.h>
#include <stdint.h>

/* One byte of input never gives more than this many (258 bytes from two bits). */
#define INF_MOST 1032u

enum { INF_DAMAGED = -1, INF_MORE = -2 /* there is more than cap */ };
/* 0: all of it, *len bytes. Else INF_*, and the first *len bytes are there, as
 * far as they go: the beginning of a file can be looked at with little room, or
 * from only the beginning of the input. */
int inf_raw(const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *len);

#endif

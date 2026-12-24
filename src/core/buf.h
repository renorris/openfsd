/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Growable byte buffer with a hard capacity limit.
 *
 * Every buffer has a `limit`: appends that would grow it past the limit fail
 * and set `err`, and later appends are no-ops. This lets builders append
 * freely and check once at the end, and it bounds memory per client.
 */
#ifndef OPENFSD_CORE_BUF_H
#define OPENFSD_CORE_BUF_H

#include <stddef.h>
#include <stdint.h>

#include "core/slice.h"

typedef struct {
    char *p;
    size_t len;
    size_t cap;
    size_t limit;
    int err; /* sticky: set when an append fails (limit or out of memory) */
} buf;

void buf_init(buf *b, size_t limit);
void buf_free(buf *b);
void buf_reset(buf *b);                 /* len = 0, err = 0; keeps memory */
int buf_reserve(buf *b, size_t extra);  /* 0 ok, -1 on limit/oom (sets err) */

void buf_put(buf *b, const void *p, size_t n);
void buf_putc(buf *b, char c);
void buf_puts(buf *b, const char *s);
void buf_put_slice(buf *b, slice s);
void buf_put_i64(buf *b, int64_t v);
void buf_put_u64(buf *b, uint64_t v);
/* Fixed-point decimal with exactly `decimals` digits after the point
 * (0..9), rounded half away from zero. No locale, no exponent. */
void buf_put_fixed(buf *b, double v, int decimals);

/* Remove the first n bytes (clamped), shifting the rest down. */
void buf_consume(buf *b, size_t n);

slice buf_slice(const buf *b);

#endif

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Non-owning byte slices and strict number parsing.
 *
 * A slice points into memory owned by someone else (usually a received line).
 * Nothing here allocates. Parsers never read past p[n-1] and never depend on
 * NUL termination or the C locale.
 */
#ifndef OPENFSD_CORE_SLICE_H
#define OPENFSD_CORE_SLICE_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *p;
    size_t n;
} slice;

/* Slice over a NUL-terminated string literal or C string. */
slice slice_cstr(const char *s);
slice slice_make(const char *p, size_t n);

int slice_eq(slice a, slice b);          /* byte-exact equality */
int slice_eq_cstr(slice a, const char *s);
int slice_has_prefix(slice a, const char *prefix);
slice slice_drop(slice a, size_t k);     /* drop k leading bytes (clamped) */

/* The next line of `rest` that is not blank (spaces and tabs only), without its
 * LF or CRLF; `rest` moves past it. Returns 0 when there is none left. */
int slice_next_line(slice *rest, slice *line);

/* Strict decimal integer: optional leading '-' (and '+'), digits only, no
 * whitespace, must fit. Returns 0 on success, -1 otherwise. */
int slice_to_i64(slice s, int64_t *out);
int slice_to_int(slice s, int min, int max, int *out);
/* Unsigned decimal or hexadecimal (base 16, no 0x prefix). */
int slice_to_u64(slice s, unsigned base, uint64_t *out);

/* Decimal floating point as FSD clients write it: [-+]digits[.digits].
 * Exponents, "inf", "nan" and values too large for a double are rejected,
 * so a success is always finite. Locale-independent. */
int slice_to_double(slice s, double *out);

#endif

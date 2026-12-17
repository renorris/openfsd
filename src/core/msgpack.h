/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* MessagePack (https://msgpack.org/): a writer that appends to a buf and a
 * bounded reader over a byte range.
 *
 * The writer always picks the smallest encoding, as the reference
 * implementations do. The reader never reads past its range, never
 * allocates, and limits nesting (MP_MAX_DEPTH) when it skips values; every
 * failure sets the sticky `err`, after which every read returns -1, so a
 * decoder may read a whole structure and check once.
 */
#ifndef OPENFSD_CORE_MSGPACK_H
#define OPENFSD_CORE_MSGPACK_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"

#define MP_MAX_DEPTH 32

/* ---- writing ---- */

void mp_nil(buf *b);
void mp_bool(buf *b, int v);
void mp_int(buf *b, int64_t v);
void mp_uint(buf *b, uint64_t v);
void mp_f64(buf *b, double v);
void mp_f32(buf *b, float v);
void mp_str(buf *b, const char *s);          /* NULL: nil */
void mp_str_n(buf *b, const char *s, size_t n);
void mp_bin(buf *b, const void *p, size_t n);
void mp_array(buf *b, uint32_t n);
void mp_map(buf *b, uint32_t n);
void mp_ext(buf *b, int8_t type, const void *p, size_t n);
/* The timestamp extension (type -1) MessagePack-CSharp writes for DateTime:
 * seconds and nanoseconds since the Unix epoch. */
void mp_timestamp(buf *b, int64_t sec, uint32_t nsec);

/* ---- reading ---- */

typedef enum {
    MP_T_NIL,
    MP_T_BOOL,
    MP_T_INT,    /* any integer */
    MP_T_FLOAT,  /* float 32 or 64 */
    MP_T_STR,
    MP_T_BIN,
    MP_T_ARRAY,
    MP_T_MAP,
    MP_T_EXT,
    MP_T_BAD     /* at the end, or a reserved byte (0xc1) */
} mp_type;

typedef struct {
    const uint8_t *p;
    size_t n, off;
    int err;
} mp_reader;

void mp_reader_init(mp_reader *r, const void *p, size_t n);
mp_type mp_peek(const mp_reader *r);
int mp_at_end(const mp_reader *r);
/* Each returns 0 and advances, or -1 (wrong type, truncated, out of range)
 * and sets err. */
int mp_read_nil(mp_reader *r);
int mp_read_bool(mp_reader *r, int *out);
int mp_read_i64(mp_reader *r, int64_t *out);
int mp_read_u64(mp_reader *r, uint64_t *out);
int mp_read_int(mp_reader *r, int64_t min, int64_t max, int64_t *out);
int mp_read_f64(mp_reader *r, double *out);   /* a float, or an integer */
int mp_read_str(mp_reader *r, slice *out);    /* points into the input */
int mp_read_bin(mp_reader *r, slice *out);
int mp_read_array(mp_reader *r, uint32_t *n);
int mp_read_map(mp_reader *r, uint32_t *n);
int mp_read_ext(mp_reader *r, int8_t *type, slice *out);
/* Nil is accepted wherever a value is optional: 1 (nil, consumed), 0 (a
 * value follows), -1 (error). */
int mp_read_nil_opt(mp_reader *r);
/* Skip one value of any type (nested up to MP_MAX_DEPTH). */
int mp_skip(mp_reader *r);
/* Copy a string into out (NUL-terminated); -1 if it is not a string, has a
 * NUL, or does not fit. Nil gives "". */
int mp_read_cstr(mp_reader *r, char *out, size_t cap);

#endif

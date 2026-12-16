/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Minimal JSON: a bounded tokenizer for reading request bodies and JWT
 * claims, and helpers for writing escaped output into a buf.
 *
 * Parsing produces a flat token array (like jsmn). Strings are returned as
 * slices into the input with escapes intact; use json_string() to decode.
 */
#ifndef OPENFSD_CORE_JSON_H
#define OPENFSD_CORE_JSON_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"

typedef enum { JSON_OBJECT, JSON_ARRAY, JSON_STRING, JSON_NUMBER, JSON_TRUE, JSON_FALSE, JSON_NULL } json_kind;

typedef struct {
    json_kind kind;
    slice raw;     /* string: contents without quotes; others: literal text */
    int size;      /* object: number of keys; array: number of elements */
    int end;       /* index one past this token's last descendant */
} json_tok;

#define JSON_MAX_DEPTH 32

/* Parse `in` into at most `cap` tokens. Returns the token count, or -1 on
 * malformed input, too many tokens or too deep nesting. */
int json_parse(slice in, json_tok *toks, int cap);

/* Index of the value for `key` in the object at toks[obj], or -1. */
int json_get(const json_tok *toks, int obj, const char *key);
/* Index of the i-th element of the array at toks[arr], or -1. */
int json_at(const json_tok *toks, int arr, int i);

/* Decode a JSON_STRING token into out (NUL-terminated, UTF-8). Returns 0, or
 * -1 if it is not a string, has a bad escape or does not fit. */
int json_string(const json_tok *t, char *out, size_t cap);
/* JSON_NUMBER token as an integer in [min, max]. */
int json_int(const json_tok *t, int64_t min, int64_t max, int64_t *out);
/* JSON_TRUE/JSON_FALSE. */
int json_bool(const json_tok *t, int *out);

/* Writing. */
void json_put_string(buf *b, const char *s);      /* quoted and escaped */
void json_put_string_n(buf *b, const char *s, size_t n);

#endif

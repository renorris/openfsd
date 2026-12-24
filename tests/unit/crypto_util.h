/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Helpers for the crypto test suites: hex and line-based fixture files. */
#ifndef OPENFSD_TEST_CRYPTO_UTIL_H
#define OPENFSD_TEST_CRYPTO_UTIL_H

#include <stddef.h>
#include <stdint.h>

/* Decode lowercase/uppercase hex ("-" = empty). Returns the byte count, or
 * (size_t)-1 if malformed or longer than cap. */
size_t t_unhex(const char *hex, uint8_t *out, size_t cap);
/* Lowercase hex of n bytes into out (2n+1 bytes). */
void t_hex(const uint8_t *in, size_t n, char *out);
/* Whole file, NUL-terminated, malloc'd; NULL on error. */
char *t_read_file(const char *path, size_t *n);
/* Next line of a fixture file, skipping blanks and '#' comments; the line is
 * split in place into at most max space-separated fields. Returns the field
 * count, or -1 at the end. *cursor starts at the file text. */
int t_next_record(char **cursor, char **f, int max);

#endif

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Tests that look for a line in the log take its format from the locale (TE):
 * whether a line is one made with it, and what its arguments were. */
#ifndef OPENFSD_TEST_LOG_ARGS_H
#define OPENFSD_TEST_LOG_ARGS_H

#include <string.h>

#define LOG_ARGS 8
typedef struct {
    int n;
    char a[LOG_ARGS][160];
} log_args;

/* The next piece of fmt at p without conversions: its length; *next is after
 * it and after the conversion that ends it, NULL when fmt ends with it. */
static inline size_t log_args_piece(const char *p, char *out, size_t cap, const char **next)
{
    size_t n = 0;
    while (*p != '\0' && !(*p == '%' && p[1] != '%')) {
        p += *p == '%';
        if (n + 1u < cap)
            out[n++] = *p;
        p++;
    }
    out[n] = '\0';
    *next = NULL;
    if (*p == '%') {
        p++;
        p += strspn(p, "-+ #0123456789.*lhz");
        *next = p + 1;
    }
    return n;
}

/* line (with whatever stands before it) was made with fmt: 1, and its arguments in out (or NULL). */
static inline int log_args_get(const char *line, const char *fmt, log_args *out)
{
    char piece[256];
    const char *next, *at;
    size_t n = log_args_piece(fmt, piece, sizeof piece, &next);
    int k = 0;
    at = strstr(line, piece);
    if (at == NULL)
        return 0;
    at += n;
    while (next != NULL) {
        const char *end;
        size_t len;
        n = log_args_piece(next, piece, sizeof piece, &next);
        end = n > 0 ? strstr(at, piece) : at + strlen(at);
        if (end == NULL)
            return 0;
        if (out != NULL && k < LOG_ARGS) {
            len = (size_t)(end - at) < sizeof out->a[k] - 1u ? (size_t)(end - at) : sizeof out->a[k] - 1u;
            memcpy(out->a[k], at, len);
            out->a[k][len] = '\0';
        }
        k++;
        at = end + n;
    }
    if (out != NULL)
        out->n = k;
    return 1;
}

static inline int log_line_is(const char *line, const char *fmt) { return log_args_get(line, fmt, NULL); }

#endif

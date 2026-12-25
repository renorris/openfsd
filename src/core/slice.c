/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "core/slice.h"

#include <float.h>
#include <string.h>

slice slice_cstr(const char *s)
{
    slice r;
    r.p = s;
    r.n = strlen(s);
    return r;
}

slice slice_make(const char *p, size_t n)
{
    slice r;
    r.p = p;
    r.n = n;
    return r;
}

int slice_eq(slice a, slice b)
{
    return a.n == b.n && (a.n == 0 || memcmp(a.p, b.p, a.n) == 0);
}

int slice_eq_cstr(slice a, const char *s)
{
    return slice_eq(a, slice_cstr(s));
}

int slice_has_prefix(slice a, const char *prefix)
{
    size_t k = strlen(prefix);
    return a.n >= k && memcmp(a.p, prefix, k) == 0;
}

slice slice_drop(slice a, size_t k)
{
    if (k > a.n)
        k = a.n;
    a.p += k;
    a.n -= k;
    return a;
}

int slice_next_line(slice *rest, slice *line)
{
    while (rest->n > 0) {
        const char *nl = memchr(rest->p, '\n', rest->n);
        size_t i, n = nl ? (size_t)(nl - rest->p) : rest->n;
        *line = slice_make(rest->p, n);
        *rest = slice_drop(*rest, n + (nl ? 1u : 0u));
        if (line->n > 0 && line->p[line->n - 1u] == '\r')
            line->n--;
        for (i = 0; i < line->n; i++)
            if (line->p[i] != ' ' && line->p[i] != '\t')
                return 1;
    }
    return 0;
}

static int digit_value(char c, unsigned base)
{
    unsigned v;
    if (c >= '0' && c <= '9')
        v = (unsigned)(c - '0');
    else if (c >= 'a' && c <= 'f')
        v = (unsigned)(c - 'a') + 10u;
    else if (c >= 'A' && c <= 'F')
        v = (unsigned)(c - 'A') + 10u;
    else
        return -1;
    return v < base ? (int)v : -1;
}

int slice_to_u64(slice s, unsigned base, uint64_t *out)
{
    uint64_t v = 0;
    size_t i;
    if (s.n == 0 || (base != 10 && base != 16))
        return -1;
    for (i = 0; i < s.n; i++) {
        int d = digit_value(s.p[i], base);
        if (d < 0)
            return -1;
        if (v > (UINT64_MAX - (uint64_t)d) / base)
            return -1;
        v = v * base + (uint64_t)d;
    }
    *out = v;
    return 0;
}

int slice_to_i64(slice s, int64_t *out)
{
    int neg = 0;
    uint64_t mag;
    if (s.n > 0 && (s.p[0] == '-' || s.p[0] == '+')) {
        neg = s.p[0] == '-';
        s = slice_drop(s, 1);
    }
    if (slice_to_u64(s, 10, &mag) != 0)
        return -1;
    if (neg) {
        if (mag > (uint64_t)INT64_MAX + 1u)
            return -1;
        *out = mag == (uint64_t)INT64_MAX + 1u ? INT64_MIN : -(int64_t)mag;
    } else {
        if (mag > (uint64_t)INT64_MAX)
            return -1;
        *out = (int64_t)mag;
    }
    return 0;
}

int slice_to_int(slice s, int min, int max, int *out)
{
    int64_t v;
    if (slice_to_i64(s, &v) != 0 || v < min || v > max)
        return -1;
    *out = (int)v;
    return 0;
}

int slice_to_double(slice s, double *out)
{
    /* Accumulate integer and fraction digits as integers to stay exact for
     * the precision FSD uses (<= 15 significant digits), then scale once. */
    int neg = 0, any = 0;
    size_t i = 0;
    double ip = 0.0, fp = 0.0, scale = 1.0;
    if (s.n > 0 && (s.p[0] == '-' || s.p[0] == '+')) {
        neg = s.p[0] == '-';
        i = 1;
    }
    for (; i < s.n && s.p[i] >= '0' && s.p[i] <= '9'; i++) {
        ip = ip * 10.0 + (double)(s.p[i] - '0');
        any = 1;
    }
    if (i < s.n && s.p[i] == '.') {
        for (i++; i < s.n && s.p[i] >= '0' && s.p[i] <= '9'; i++) {
            if (scale < 1e18) {
                fp = fp * 10.0 + (double)(s.p[i] - '0');
                scale *= 10.0;
            }
            any = 1;
        }
    }
    /* Enough integer digits overflow to infinity; callers range-check, but
     * a non-finite value must never escape (it would poison comparisons). */
    if (!any || i != s.n || ip > DBL_MAX)
        return -1;
    ip += fp / scale;
    *out = neg ? -ip : ip;
    return 0;
}

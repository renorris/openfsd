/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "core/buf.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

void buf_init(buf *b, size_t limit)
{
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
    b->limit = limit;
    b->err = 0;
}

void buf_free(buf *b)
{
    free(b->p);
    buf_init(b, b->limit);
}

void buf_reset(buf *b)
{
    b->len = 0;
    b->err = 0;
}

int buf_reserve(buf *b, size_t extra)
{
    size_t need, cap;
    char *np;
    if (b->err)
        return -1;
    if (extra > b->limit - b->len) {
        b->err = 1;
        return -1;
    }
    need = b->len + extra;
    if (need <= b->cap)
        return 0;
    cap = b->cap ? b->cap : 64;
    while (cap < need)
        cap = cap > b->limit / 2 ? b->limit : cap * 2;
    np = realloc(b->p, cap);
    if (np == NULL) {
        b->err = 1;
        return -1;
    }
    b->p = np;
    b->cap = cap;
    return 0;
}

void buf_put(buf *b, const void *p, size_t n)
{
    if (n == 0 || buf_reserve(b, n) != 0)
        return;
    memcpy(b->p + b->len, p, n);
    b->len += n;
}

void buf_putc(buf *b, char c)
{
    buf_put(b, &c, 1);
}

void buf_puts(buf *b, const char *s)
{
    buf_put(b, s, strlen(s));
}

void buf_put_slice(buf *b, slice s)
{
    buf_put(b, s.p, s.n);
}

void buf_put_u64(buf *b, uint64_t v)
{
    char tmp[20];
    size_t i = sizeof tmp;
    do {
        tmp[--i] = (char)('0' + (int)(v % 10u));
        v /= 10u;
    } while (v != 0);
    buf_put(b, tmp + i, sizeof tmp - i);
}

void buf_put_i64(buf *b, int64_t v)
{
    if (v < 0) {
        buf_putc(b, '-');
        /* -(v+1)+1 avoids overflow on INT64_MIN */
        buf_put_u64(b, (uint64_t)(-(v + 1)) + 1u);
    } else {
        buf_put_u64(b, (uint64_t)v);
    }
}

void buf_put_fixed(buf *b, double v, int decimals)
{
    static const double pow10[] = {1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9};
    double ip, scaled;
    uint64_t whole, frac;
    char digits[9];
    int i, neg;
    if (decimals < 0)
        decimals = 0;
    if (decimals > 9)
        decimals = 9;
    if (!(v == v) || v > 9e15 || v < -9e15) { /* NaN or out of range */
        buf_putc(b, '0');
        return;
    }
    neg = v < 0;
    if (neg)
        v = -v;
    /* Split first: v - floor(v) is exact, and the scaled fraction stays in
     * [0, 1e9], so neither part can go negative or overflow uint64. Scaling
     * the whole value instead loses the fraction (and can wrap) near 9e15. */
    ip = floor(v);
    whole = (uint64_t)ip;
    scaled = floor((v - ip) * pow10[decimals] + 0.5);
    frac = (uint64_t)scaled;
    if (frac >= (uint64_t)pow10[decimals]) { /* rounded up into the next unit */
        frac -= (uint64_t)pow10[decimals];
        whole++;
    }
    if (neg && (whole != 0 || frac != 0))
        buf_putc(b, '-');
    buf_put_u64(b, whole);
    if (decimals == 0)
        return;
    buf_putc(b, '.');
    for (i = decimals - 1; i >= 0; i--) {
        digits[i] = (char)('0' + (int)(frac % 10u));
        frac /= 10u;
    }
    buf_put(b, digits, (size_t)decimals);
}

void buf_consume(buf *b, size_t n)
{
    if (n >= b->len) {
        b->len = 0;
        return;
    }
    memmove(b->p, b->p + n, b->len - n);
    b->len -= n;
}

slice buf_slice(const buf *b)
{
    return slice_make(b->p, b->len);
}

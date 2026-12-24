/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "layout.h"

#include <string.h>

/* ---- gaps ---------------------------------------------------------------- */

typedef struct {
    int top, bottom;
} span;

typedef struct {
    int at, by; /* what begins at `at` or below it moves up by `by` */
} cut;

static int moved_up(const cut *c, size_t n, int y)
{
    int by = 0;
    size_t i;
    for (i = 0; i < n; i++)
        if (y >= c[i].at)
            by += c[i].by;
    return by;
}

static void add_span(span *s, size_t *n, int top, int bottom)
{
    size_t i = *n;
    for (; i > 0 && s[i - 1u].top > top; i--) /* sorted by top */
        s[i] = s[i - 1u];
    s[i].top = top;
    s[i].bottom = bottom;
    (*n)++;
}

int oan_close_gaps(oan_box *b, size_t n, int height)
{
    span s[2u * OAN_BOXES + 2u]; /* what stays, from the top down */
    cut c[2u * OAN_BOXES + 2u];
    size_t ns = 0, nc = 0, i, k;
    int end;
    if (n > OAN_BOXES)
        return 0;
    add_span(s, &ns, 0, 0);
    add_span(s, &ns, height, height);
    for (i = 0; i < n; i++) {
        if (b[i].hidden)
            continue;
        if (b[i].frame) { /* only its edges */
            add_span(s, &ns, b[i].y, b[i].y);
            add_span(s, &ns, b[i].y + b[i].h, b[i].y + b[i].h);
        } else {
            add_span(s, &ns, b[i].y, b[i].y + b[i].h);
        }
    }
    end = s[0].bottom;
    for (i = 1; i < ns; i++) {
        int from = end, to = s[i].top, first = to, last = from, above, below, keep;
        if (s[i].bottom > end)
            end = s[i].bottom;
        if (to <= from)
            continue;
        for (k = 0; k < n; k++) {
            int top = b[k].y, bottom = b[k].y + b[k].h;
            if (!b[k].hidden || bottom <= from || top >= to)
                continue;
            if (top < first)
                first = top;
            if (bottom > last)
                last = bottom;
        }
        if (last <= from) /* a gap that was always there */
            continue;
        above = first > from ? first - from : 0;
        below = last < to ? to - last : 0;
        keep = above > below ? above : below;
        if (to - from > keep) {
            c[nc].at = to;
            c[nc++].by = to - from - keep;
        }
    }
    for (i = 0; i < n; i++) {
        int top = moved_up(c, nc, b[i].y), bottom = moved_up(c, nc, b[i].y + b[i].h);
        if (b[i].frame && !b[i].hidden)
            b[i].h -= bottom - top;
        b[i].y -= top;
    }
    return moved_up(c, nc, height);
}

void oan_make_room(oan_box *b, size_t n, int y, int h)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (b[i].y >= y)
            b[i].y += h;
        else if (b[i].frame && b[i].y + b[i].h > y)
            b[i].h += h;
    }
}

/* ---- titles -------------------------------------------------------------- */

static size_t len16(const uint16_t *s)
{
    size_t n = 0;
    while (s[n] != 0)
        n++;
    return n;
}

size_t oan_title_text(const uint16_t *title, const uint16_t *add, uint16_t *out, size_t cap)
{
    static const uint16_t sep[] = {' ', '-', ' '};
    size_t nt = len16(title), na = len16(add), tail = na + 3u, n;
    if (cap == 0)
        return 0;
    while (na > 0 && nt >= tail && memcmp(title + nt - na, add, na * sizeof *add) == 0 &&
           memcmp(title + nt - tail, sep, sizeof sep) == 0)
        nt -= tail;
    if (na == 0 || tail > cap - 1u)
        tail = 0; /* nothing to add, or no room for it */
    n = nt < cap - 1u - tail ? nt : cap - 1u - tail;
    if (n < nt && n > 0 && (title[n - 1u] & 0xfc00u) == 0xd800u)
        n--; /* not half a character */
    memmove(out, title, n * sizeof *out);
    if (tail > 0) {
        memcpy(out + n, sep, sizeof sep);
        memcpy(out + n + 3u, add, na * sizeof *add);
        n += tail;
    }
    out[n] = 0;
    return n;
}

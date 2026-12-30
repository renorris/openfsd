/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Deflate (inflate.h). Codes of up to FAST bits are looked up in a table, the
 * few that are longer bit by bit. */
#include "core/inflate.h"

#include <string.h>

#define FAST 10u
#define LONGEST 15u
#define LITERALS 288u
#define DISTANCES 32u

typedef struct {
    uint16_t fast[1u << FAST]; /* symbol * 16 + length, by the next bits; 0: longer, or none */
    uint16_t count[LONGEST + 1u], symbol[LITERALS]; /* the symbols in the order of their codes */
} codes;

typedef struct {
    const uint8_t *p, *end;
    uint64_t bits;
    unsigned n;              /* how many are in `bits` */
    unsigned beyond;         /* bytes of 0 put in after the end */
} input;

/* At least 56 bits: enough for a length and a distance with all that belongs to them (48). */
static void fill(input *s)
{
    while (s->n <= 56u) {
        if (s->p < s->end)
            s->bits |= (uint64_t)*s->p++ << s->n;
        else
            s->beyond++;
        s->n += 8u;
    }
}

/* Were bits used that are not there? */
static int past_end(const input *s) { return s->beyond * 8u > s->n; }

static unsigned take(input *s, unsigned count) /* after fill; at most 16 */
{
    unsigned v = (unsigned)(s->bits & ((1u << count) - 1u));
    s->bits >>= count;
    s->n -= count;
    return v;
}

/* From the length of each symbol's code. 0, or -1: there are no such codes. `lone`: one code alone may leave the
 * rest unused, or there may be none (of a block without distances, or with nothing in it). */
static int make_codes(codes *c, const uint8_t *length, unsigned n, int lone)
{
    uint16_t next[LONGEST + 2u];
    unsigned i, l, used = 0;
    int left = 1;
    uint32_t code = 0;
    memset(c, 0, sizeof *c);
    for (i = 0; i < n; i++)
        c->count[length[i]]++;
    used = n - c->count[0];
    c->count[0] = 0;
    for (l = 1; l <= LONGEST; l++) {
        left = 2 * left - (int)c->count[l];
        if (left < 0)
            return -1;
    }
    if (left > 0 && !(lone && (used == 0 || (used == 1 && c->count[1] == 1))))
        return -1;
    next[1] = 0;
    for (l = 1; l <= LONGEST; l++)
        next[l + 1u] = (uint16_t)(next[l] + c->count[l]);
    for (i = 0; i < n; i++)
        if (length[i] != 0)
            c->symbol[next[length[i]]++] = (uint16_t)i;
    for (l = 1, i = 0; l <= FAST; l++, code <<= 1) {
        unsigned k;
        for (k = 0; k < c->count[l]; k++, i++, code++) {
            uint32_t turned = 0, b;
            for (b = 0; b < l; b++)
                turned |= (code >> b & 1u) << (l - 1u - b);
            for (; turned < 1u << FAST; turned += 1u << l)
                c->fast[turned] = (uint16_t)((unsigned)c->symbol[i] << 4 | l);
        }
    }
    return 0;
}

/* The next symbol, or -1. After fill. */
static int symbol(input *s, const codes *c)
{
    unsigned e = c->fast[s->bits & ((1u << FAST) - 1u)], l;
    uint32_t code = 0, first = 0, index = 0;
    if (e != 0) {
        s->bits >>= e & 15u;
        s->n -= e & 15u;
        return (int)(e >> 4);
    }
    for (l = 1; l <= LONGEST; l++) {
        code |= (uint32_t)(s->bits >> (l - 1u) & 1u);
        if (code < first + c->count[l]) {
            s->bits >>= l;
            s->n -= l;
            return c->symbol[index + (code - first)];
        }
        index += c->count[l];
        first = (first + c->count[l]) << 1;
        code <<= 1;
    }
    return -1;
}

static int stored(input *s, uint8_t *out, size_t cap, size_t *len)
{
    unsigned n, not_n;
    size_t room = cap - *len, k;
    (void)take(s, s->n & 7u);
    fill(s);
    n = take(s, 16);
    not_n = take(s, 16);
    if (past_end(s) || n != (not_n ^ 0xFFFFu))
        return INF_DAMAGED;
    s->p -= s->n / 8u - s->beyond; /* back to where the bytes are */
    s->bits = 0;
    s->n = s->beyond = 0;
    k = (size_t)(s->end - s->p);
    k = k < n ? k : n;
    k = k < room ? k : room;
    if (k > 0)
        memcpy(out + *len, s->p, k);
    *len += k;
    s->p += k;
    return k == n ? 0 : k == room ? INF_MORE : INF_DAMAGED;
}

/* The codes of a block that brings its own. */
static int read_codes(input *s, codes *lit, codes *dist)
{
    static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    uint8_t length[LITERALS + DISTANCES];
    unsigned nlit, ndist, n, i;
    fill(s);
    nlit = take(s, 5) + 257u;
    ndist = take(s, 5) + 1u;
    n = take(s, 4) + 4u;
    if (nlit > 286u || ndist > 30u)
        return -1;
    memset(length, 0, 19);
    for (i = 0; i < n; i++) {
        fill(s);
        length[order[i]] = (uint8_t)take(s, 3);
    }
    if (make_codes(lit, length, 19, 0) != 0)
        return -1;
    for (i = 0; i < nlit + ndist;) {
        int v;
        unsigned again;
        uint8_t what = 0;
        fill(s);
        v = symbol(s, lit);
        if (v < 0 || past_end(s))
            return -1;
        if (v < 16) {
            length[i++] = (uint8_t)v;
            continue;
        }
        if (v == 16) {
            if (i == 0)
                return -1;
            what = length[i - 1u];
            again = 3u + take(s, 2);
        } else {
            again = v == 17 ? 3u + take(s, 3) : 11u + take(s, 7);
        }
        if (again > nlit + ndist - i)
            return -1;
        while (again-- > 0)
            length[i++] = what;
    }
    if (length[256] == 0) /* it could not end */
        return -1;
    return make_codes(dist, length + nlit, ndist, 1) != 0 || make_codes(lit, length, nlit, 1) != 0 ? -1 : 0;
}

static void fixed_codes(codes *lit, codes *dist)
{
    uint8_t length[LITERALS];
    unsigned i;
    for (i = 0; i < LITERALS; i++)
        length[i] = i < 144u ? 8 : i < 256u ? 9 : i < 280u ? 7 : 8;
    (void)make_codes(lit, length, LITERALS, 0);
    memset(length, 5, DISTANCES);
    (void)make_codes(dist, length, DISTANCES, 0);
}

static int block(input *s, const codes *lit, const codes *dist, uint8_t *out, size_t cap, size_t *len)
{
    static const uint16_t len_from[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                          31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t len_bits[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint16_t dist_from[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                           193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const uint8_t dist_bits[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                          6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    size_t n = *len;
    int rc = INF_DAMAGED;
    for (;;) {
        size_t count, back;
        int v;
        fill(s);
        v = symbol(s, lit);
        if (v < 0 || past_end(s))
            break;
        if (v < 256) {
            if (n >= cap) {
                rc = INF_MORE;
                break;
            }
            out[n++] = (uint8_t)v;
            continue;
        }
        if (v == 256) {
            rc = 0;
            break;
        }
        v -= 257;
        if (v >= 29)
            break;
        count = len_from[v] + (size_t)take(s, len_bits[v]);
        v = symbol(s, dist);
        if (v < 0 || v >= 30)
            break;
        back = dist_from[v] + (size_t)take(s, dist_bits[v]);
        if (past_end(s) || back > n)
            break;
        rc = count > cap - n ? INF_MORE : INF_DAMAGED;
        count = count > cap - n ? cap - n : count;
        if (back >= count) {
            memcpy(out + n, out + n - back, count);
            n += count;
        } else {
            for (; count > 0; count--, n++) /* it repeats what it writes */
                out[n] = out[n - back];
        }
        if (rc == INF_MORE)
            break;
    }
    *len = n;
    return rc;
}

int inf_raw(const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *len)
{
    codes lit, dist;
    input s;
    int last = 0, rc = 0;
    memset(&s, 0, sizeof s);
    s.p = in;
    s.end = in + n;
    *len = 0;
    while (!last && rc == 0) {
        unsigned kind;
        fill(&s);
        last = (int)take(&s, 1);
        kind = take(&s, 2);
        if (past_end(&s) || kind == 3u)
            return INF_DAMAGED;
        if (kind == 0u) {
            rc = stored(&s, out, cap, len);
            continue;
        }
        if (kind == 1u)
            fixed_codes(&lit, &dist);
        else if (read_codes(&s, &lit, &dist) != 0)
            return INF_DAMAGED;
        rc = block(&s, &lit, &dist, out, cap, len);
    }
    return rc;
}

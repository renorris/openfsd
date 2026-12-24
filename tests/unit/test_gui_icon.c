/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The client's icon as tools/icon.c writes it: the .ico and .icns files are
 * taken apart again, every size is there, and the ring is where it belongs. */
#include "harness.h"
#include "suites.h"

#define ICON_TEST
#include "../../tools/icon.c"

static uint32_t rd_le(const uint8_t *p, int n)
{
    uint32_t v = 0;
    while (n-- > 0)
        v = v << 8 | p[n];
    return v;
}
static uint32_t rd_be(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* Inflate one block with the fixed code: the size, or 0. *used: bytes read. */
typedef struct {
    const uint8_t *p;
    size_t n, at; /* bits */
} rbits;
static unsigned bit(rbits *r)
{
    unsigned v = r->at < r->n * 8u ? (unsigned)r->p[r->at / 8u] >> (r->at % 8u) & 1u : 0u;
    r->at++;
    return v;
}
static size_t inflate_fixed(const uint8_t *p, size_t n, uint8_t *out, size_t cap, size_t *used)
{
    rbits r = {0, 0, 0};
    size_t at = 0;
    r.p = p;
    r.n = n;
    if (bit(&r) != 1 || bit(&r) != 1 || bit(&r) != 0)
        return 0;
    while (r.at < n * 8u) {
        unsigned c = 0, s, k, len;
        for (k = 0; k < 7; k++)
            c = c << 1 | bit(&r);
        if (c < 0x18) {
            s = 256 + c;
        } else {
            c = c << 1 | bit(&r);
            if (c < 0xC0)
                s = c - 0x30;
            else if (c < 0xC8)
                s = 280 + c - 0xC0;
            else
                s = 144 + (c << 1 | bit(&r)) - 0x190;
        }
        if (s == 256) {
            *used = (r.at + 7u) / 8u;
            return at;
        }
        len = s < 256 ? 1 : s == 285 ? 258 : s <= 264 ? s - 254 : 0;
        if (len == 0 || at + len > cap)
            return 0;
        if (s > 256) { /* only ever the last byte again */
            for (k = 0; k < 5; k++)
                if (bit(&r) != 0)
                    return 0;
            if (at == 0)
                return 0;
        }
        for (k = 0; k < len; k++, at++)
            out[at] = s < 256 ? (uint8_t)s : out[at - 1];
    }
    return 0;
}

/* A PNG as RGBA; NULL if anything is wrong with it. free() it. */
static uint8_t *unpng(const uint8_t *p, size_t n, uint32_t *size)
{
    size_t at = 8, used = 0, got = 0, row, i;
    uint8_t *raw = NULL, *px = NULL;
    uint32_t a1 = 1, a2 = 0;
    int end = 0, bad = n < 8 || memcmp(p, "\x89PNG\r\n\x1a\n", 8) != 0;
    *size = 0;
    while (!bad && !end && at + 12u <= n) {
        size_t len = rd_be(p + at);
        const uint8_t *d = p + at + 8;
        if (len > n - at - 12u || crc32_of(d - 4, len + 4u) != rd_be(d + len)) {
            bad = 1;
        } else if (memcmp(d - 4, "IHDR", 4) == 0) {
            *size = rd_be(d);
            bad = len != 13 || rd_be(d + 4) != *size || *size > 1024u || memcmp(d + 8, "\x08\x06\0\0\0", 5) != 0;
        } else if (memcmp(d - 4, "IDAT", 4) == 0) {
            row = *size * 4u;
            raw = malloc((row + 1u) * *size + 1u);
            px = malloc(row * *size + 1u);
            bad = raw == NULL || px == NULL || len < 6 || rd_be(d) >> 16 != 0x7801u;
            if (!bad)
                got = inflate_fixed(d + 2, len - 6u, raw, (row + 1u) * *size, &used);
            bad |= got != (row + 1u) * *size || used != len - 6u;
            for (i = 0; !bad && i < got; i++) {
                a1 = (a1 + raw[i]) % 65521u;
                a2 = (a2 + a1) % 65521u;
                if (i % (row + 1u) == 0) {
                    bad = raw[i] != 2;
                } else {
                    size_t o = i - 1u - i / (row + 1u);
                    px[o] = (uint8_t)(raw[i] + (o >= row ? px[o - row] : 0));
                }
            }
            bad |= rd_be(d + len - 4) != (a2 << 16 | a1);
        } else {
            end = memcmp(d - 4, "IEND", 4) == 0 && len == 0;
        }
        at += len + 12u;
    }
    free(raw);
    if (bad || !end || at != n) {
        free(px);
        return NULL;
    }
    return px;
}

/* The colour at (x, y) in thousandths of the width: 1 the ground, 2 the
 * ring, 0 nothing, -1 anything else. */
static int what(const uint8_t *px, uint32_t size, uint32_t x, uint32_t y)
{
    const uint8_t *p = px + (y * size / 1000u * size + x * size / 1000u) * 4u;
    return p[3] == 0                                  ? 0
           : p[3] == 255 && memcmp(p, ground, 3) == 0 ? 1
           : p[3] == 255 && memcmp(p, blue, 3) == 0   ? 2
                                                      : -1;
}

static void look(const uint8_t *px, uint32_t size, uint32_t margin)
{
    uint32_t i, k, odd = 0, side = 1000u - 2u * margin, half = size / 2u;
    T_EQ_INT(what(px, size, 500, 500), 1);                        /* the hole */
    T_EQ_INT(what(px, size, 500, margin + side * 24u / 100u), 2); /* the ring, above it */
    T_EQ_INT(what(px, size, margin + side * 24u / 100u, 500), 2);
    T_EQ_INT(what(px, size, 500, margin + side * 5u / 100u), 1); /* the ground's edge */
    if (margin > 0)
        T_EQ_INT(what(px, size, 500, margin / 2u), 0);
    if (size >= 20)
        T_EQ_INT(what(px, size, margin, margin), 0); /* its corner is round */
    T_ASSERT(px[3] < 128);
    for (i = 0; i < size * size; i++) /* the same from every side */
        for (k = 0; k < 4; k++) {
            uint32_t x = i % size, y = i / size;
            odd += px[i * 4u + k] != px[(y * size + size - 1u - x) * 4u + k];
            odd += px[i * 4u + k] != px[(x * size + y) * 4u + k];
        }
    T_EQ_INT(odd, 0);
    if (size == 16) { /* still a ring, 12 pixels wide with a hole of 5: across its middle */
        const uint8_t *row = px + half * size * 4u;
        T_ASSERT(row[1 * 4 + 2] < 60 && row[2 * 4 + 2] > 200 && row[3 * 4 + 2] == 255 && row[4 * 4 + 2] == 255);
        T_ASSERT(row[6 * 4 + 2] < 60 && row[7 * 4 + 2] == ground[2]);
    }
}

static void test_ico(void)
{
    static const uint32_t want[] = {16, 20, 24, 32, 40, 48, 64, 256};
    bytes b = {0}, again = {0};
    size_t i, at = 6u + 16u * 8u;
    T_CASE("gui icon: the .ico has every size, as pictures that decode");
    ico(&b);
    ico(&again);
    T_ASSERT(b.n == again.n && memcmp(b.p, again.p, b.n) == 0);
    free(again.p);
    T_ASSERT(b.n > at && memcmp(b.p, "\0\0\1\0\10\0", 6) == 0);
    for (i = 0; i < 8; i++) {
        const uint8_t *e = b.p + 6u + 16u * i, *p = b.p + at;
        uint32_t size = want[i], n = rd_le(e + 8, 4), x, y, w = (size + 31u) / 32u * 4u, got = 0, masks = 0;
        uint8_t *px;
        T_EQ_INT(e[0], size & 255u);
        T_EQ_INT(e[1], size & 255u);
        T_EQ_INT(rd_le(e + 6, 2), 32);
        T_EQ_INT(rd_le(e + 12, 4), at); /* one after the other */
        T_ASSERT(at + n <= b.n);
        if (size == 256) {
            px = unpng(p, n, &got);
            T_EQ_INT(got, size);
        } else {
            T_EQ_INT(rd_le(p, 4), 40);
            T_EQ_INT(rd_le(p + 4, 4), size);
            T_EQ_INT(rd_le(p + 8, 4), 2u * size);
            T_EQ_INT(rd_le(p + 14, 2), 32);
            T_EQ_INT(n, 40u + size * size * 4u + size * w);
            px = malloc(size * size * 4u);
            for (y = 0; px != NULL && y < size; y++)
                for (x = 0; x < size; x++) {
                    const uint8_t *q = p + 40u + ((size - 1u - y) * size + x) * 4u;
                    const uint8_t *m = p + 40u + size * size * 4u + (size - 1u - y) * w;
                    uint8_t *o = px + (y * size + x) * 4u;
                    o[0] = q[2];
                    o[1] = q[1];
                    o[2] = q[0];
                    o[3] = q[3];
                    masks += ((m[x / 8u] >> (7u - x % 8u) & 1) != 0) != (o[3] < 128) ? 1u : 0u;
                }
            T_EQ_INT(masks, 0);
        }
        T_ASSERT(px != NULL);
        if (px != NULL)
            look(px, size, 0);
        free(px);
        at += n;
    }
    T_EQ_INT(at, b.n);
    free(b.p);
}

static void test_icns(void)
{
    static const char types[] = "ic11ic12ic07ic13ic08ic14ic09ic10";
    static const uint32_t want[] = {32, 64, 128, 256, 256, 512, 512, 1024};
    bytes b = {0};
    size_t i, at = 8;
    T_CASE("gui icon: the .icns has every size");
    icns(&b);
    T_ASSERT(b.n > 8 && memcmp(b.p, "icns", 4) == 0);
    T_EQ_INT(rd_be(b.p + 4), b.n);
    for (i = 0; i < 8 && at + 8u < b.n; i++) {
        uint32_t n = rd_be(b.p + at + 4), got = 0;
        uint8_t *px;
        T_ASSERT(memcmp(b.p + at, types + 4u * i, 4) == 0);
        T_ASSERT(n > 8 && at + n <= b.n);
        px = unpng(b.p + at + 8, n - 8u, &got);
        T_ASSERT(px != NULL);
        T_EQ_INT(got, want[i]);
        if (px != NULL)
            look(px, got, MARGIN);
        free(px);
        at += n;
    }
    T_EQ_INT(i, 8);
    T_EQ_INT(at, b.n);
    free(b.p);
}

void suite_gui_icon(void)
{
    test_ico();
    test_icns();
}

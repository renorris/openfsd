/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Draws the openfsd client's icon and writes it as an icon file, at build time:
 *   icon ico OUT.ico       Windows: 16 to 64 pixels as bitmaps, 256 as a PNG
 *   icon icns OUT.icns     macOS: 32 to 1024 pixels, all PNG
 * It is the mark the client draws beside its name (src/gui/ui_launcher.c,
 * draw_nav): a blue ring on the dark ground. Whole numbers only, so every
 * computer writes the same bytes. Built with HOST_CC; libc only. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The shapes, in thousandths of the icon's width. At 16 pixels the ring is
 * the client's own: 12 pixels wide, with a hole of 5. */
#define RING 375  /* its radius */
#define HOLE 156
#define CORNER 200
#define MARGIN 100 /* macOS leaves this much free around an icon's ground */

static const uint8_t ground[3] = {20, 26, 34}, blue[3] = {64, 140, 255}; /* GW_PANEL, GW_ACCENT */

/* ---- bytes ---- */

typedef struct {
    uint8_t *p;
    size_t n, cap;
} bytes;

static void put(bytes *b, const void *p, size_t n)
{
    if (b->cap - b->n < n) {
        size_t cap = (b->cap + n) * 2u;
        uint8_t *q = realloc(b->p, cap);
        if (q == NULL) {
            fprintf(stderr, "icon: out of memory\n");
            exit(1);
        }
        b->p = q;
        b->cap = cap;
    }
    memcpy(b->p + b->n, p, n);
    b->n += n;
}
static void put8(bytes *b, unsigned v)
{
    uint8_t c = (uint8_t)v;
    put(b, &c, 1);
}
static void le16(bytes *b, unsigned v)
{
    put8(b, v & 255u);
    put8(b, v >> 8 & 255u);
}
static void le32(bytes *b, uint32_t v)
{
    le16(b, v & 65535u);
    le16(b, v >> 16);
}
static void be32(bytes *b, uint32_t v)
{
    int i;
    for (i = 24; i >= 0; i -= 8)
        put8(b, v >> i & 255u);
}

/* ---- the picture ---- */

#define SUB 16             /* samples a pixel, in each direction */
#define UNIT (2 * SUB)     /* a pixel in units: samples are at the odd ones */
#define FULL (SUB * SUB)

/* How much of the pixel (x, y) lies within r of the square that reaches half
 * from the middle c in each direction (half 0: a circle), in samples. */
static int cover(int x, int y, int64_t c, int64_t half, int64_t r)
{
    int i, j, n = 0;
    int64_t dx = llabs(x * (int64_t)UNIT + SUB - c) - half, dy = llabs(y * (int64_t)UNIT + SUB - c) - half, d;
    dx = dx > 0 ? dx : 0;
    dy = dy > 0 ? dy : 0;
    d = dx * dx + dy * dy;
    if (r > UNIT && d <= (r - UNIT) * (r - UNIT))
        return FULL;
    if (d >= (r + UNIT) * (r + UNIT))
        return 0;
    for (j = 0; j < SUB; j++) {
        for (i = 0; i < SUB; i++) {
            dx = llabs(x * (int64_t)UNIT + 2 * i + 1 - c) - half;
            dy = llabs(y * (int64_t)UNIT + 2 * j + 1 - c) - half;
            dx = dx > 0 ? dx : 0;
            dy = dy > 0 ? dy : 0;
            n += dx * dx + dy * dy <= r * r;
        }
    }
    return n;
}

/* size x size pixels, RGBA, rows from the top. free() it. */
static uint8_t *draw(int size, int margin)
{
    uint8_t *px = malloc((size_t)size * (size_t)size * 4u), *p = px;
    int64_t all = size * (int64_t)UNIT, c = all / 2, side = all * (1000 - 2 * margin) / 1000;
    int64_t corner = side * CORNER / 1000, ring = side * RING / 1000, hole = side * HOLE / 1000;
    int x, y, k;
    if (px == NULL) {
        fprintf(stderr, "icon: out of memory\n");
        exit(1);
    }
    for (y = 0; y < size; y++) {
        for (x = 0; x < size; x++, p += 4) {
            int b = cover(x, y, c, 0, ring) - cover(x, y, c, 0, hole);
            for (k = 0; k < 3; k++)
                p[k] = (uint8_t)((ground[k] * (FULL - b) + blue[k] * b + FULL / 2) / FULL);
            p[3] = (uint8_t)((cover(x, y, c, side / 2 - corner, corner) * 255 + FULL / 2) / FULL);
        }
    }
    return px;
}

/* ---- PNG ---- */

static uint32_t crc32_of(const uint8_t *p, size_t n)
{
    uint32_t crc = 0xffffffffu;
    int k;
    while (n-- > 0) {
        crc ^= *p++;
        for (k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

typedef struct {
    bytes *b;
    uint32_t acc;
    unsigned n;
} bits;

static void bits_put(bits *z, unsigned v, unsigned n) /* the lowest bit first */
{
    z->acc |= (uint32_t)v << z->n;
    for (z->n += n; z->n >= 8; z->n -= 8, z->acc >>= 8)
        put8(z->b, z->acc & 255u);
}
static void code_put(bits *z, unsigned v, unsigned n) /* a Huffman code: the highest first */
{
    while (n-- > 0)
        bits_put(z, v >> n & 1u, 1);
}
static void symbol(bits *z, unsigned s) /* deflate's fixed code (RFC 1951, 3.2.6) */
{
    if (s < 144)
        code_put(z, 0x30u + s, 8);
    else if (s < 256)
        code_put(z, 0x190u + s - 144, 9);
    else if (s < 280)
        code_put(z, s - 256, 7);
    else
        code_put(z, 0xC0u + s - 280, 8);
}

/* zlib data of p. The only repeat it looks for is that of the last byte: a
 * filtered picture of plain areas is nearly all zeros. */
static void deflate(bytes *out, const uint8_t *p, size_t n)
{
    bits z = {0, 0, 0};
    uint32_t a1 = 1, a2 = 0;
    size_t i = 0, k;
    z.b = out;
    put8(out, 0x78);
    put8(out, 0x01);
    bits_put(&z, 1, 1); /* one block, the last */
    bits_put(&z, 1, 2); /* with the fixed code */
    while (i < n) {
        for (k = 0; i > 0 && k < 258 && i + k < n && p[i + k] == p[i - 1]; k++)
            ;
        if (k == 258) {
            symbol(&z, 285);
        } else if (k >= 3) {
            k = k < 10 ? k : 10; /* the lengths 3 to 10 have a symbol each */
            symbol(&z, (unsigned)(254 + k));
        } else {
            k = 0;
        }
        if (k > 0)
            code_put(&z, 0, 5); /* the distance: one byte back */
        else
            symbol(&z, p[i]);
        i += k > 0 ? k : 1;
    }
    symbol(&z, 256);
    bits_put(&z, 0, 7); /* to a whole byte */
    for (i = 0; i < n; i++) {
        a1 = (a1 + p[i]) % 65521u;
        a2 = (a2 + a1) % 65521u;
    }
    be32(out, a2 << 16 | a1);
}

static void chunk(bytes *out, const char *type, const bytes *data)
{
    size_t at;
    be32(out, (uint32_t)data->n);
    at = out->n;
    put(out, type, 4);
    if (data->n > 0)
        put(out, data->p, data->n);
    be32(out, crc32_of(out->p + at, out->n - at));
}

static void png(bytes *out, const uint8_t *px, int size)
{
    size_t row = (size_t)size * 4u, x;
    bytes d = {0}, raw = {0};
    int y;
    put(out, "\x89PNG\r\n\x1a\n", 8);
    be32(&d, (uint32_t)size);
    be32(&d, (uint32_t)size);
    put(&d, "\x08\x06\0\0\0", 5); /* 8 bits, RGBA */
    chunk(out, "IHDR", &d);
    for (y = 0; y < size; y++) { /* each row as its difference from the one above */
        const uint8_t *p = px + (size_t)y * row, *up = y > 0 ? p - row : NULL;
        put8(&raw, 2);
        for (x = 0; x < row; x++)
            put8(&raw, (unsigned)(p[x] - (up != NULL ? up[x] : 0)) & 255u);
    }
    d.n = 0;
    deflate(&d, raw.p, raw.n);
    chunk(out, "IDAT", &d);
    d.n = 0;
    chunk(out, "IEND", &d);
    free(d.p);
    free(raw.p);
}

/* ---- the icon files ---- */

/* A bitmap as in an .ico: twice as high as it is, for the mask after it. */
static void dib(bytes *out, const uint8_t *px, int size)
{
    int x, y, w = (size + 31) / 32 * 4;
    le32(out, 40);
    le32(out, (uint32_t)size);
    le32(out, (uint32_t)size * 2u);
    le16(out, 1);
    le16(out, 32);
    le32(out, 0);
    le32(out, (uint32_t)(size * (size * 4 + w)));
    for (x = 0; x < 4; x++)
        le32(out, 0);
    for (y = size - 1; y >= 0; y--) {
        for (x = 0; x < size; x++) {
            const uint8_t *p = px + (y * size + x) * 4;
            put8(out, p[2]);
            put8(out, p[1]);
            put8(out, p[0]);
            put8(out, p[3]);
        }
    }
    for (y = size - 1; y >= 0; y--) { /* 1: nothing there, for programs that know no alpha */
        for (x = 0; x < w * 8; x += 8) {
            unsigned m = 0;
            int k;
            for (k = 0; k < 8; k++)
                m = m << 1 | (x + k < size && px[(y * size + x + k) * 4 + 3] < 128);
            put8(out, m);
        }
    }
}

static void ico(bytes *out)
{
    static const int size[] = {16, 20, 24, 32, 40, 48, 64, 256};
    size_t n = sizeof size / sizeof size[0], i;
    bytes img = {0};
    le16(out, 0);
    le16(out, 1);
    le16(out, (unsigned)n);
    for (i = 0; i < n; i++) {
        uint8_t *px = draw(size[i], 0);
        size_t at = img.n;
        if (size[i] < 256)
            dib(&img, px, size[i]);
        else
            png(&img, px, size[i]);
        free(px);
        put8(out, (unsigned)size[i] & 255u); /* 0 is 256 */
        put8(out, (unsigned)size[i] & 255u);
        le16(out, 0);
        le16(out, 1);
        le16(out, 32);
        le32(out, (uint32_t)(img.n - at));
        le32(out, (uint32_t)(6u + 16u * n + at));
    }
    put(out, img.p, img.n);
    free(img.p);
}

static void icns(bytes *out)
{
    /* 16@2x, 32@2x, 128, 128@2x, 256, 256@2x, 512, 512@2x */
    static const struct {
        char type[5];
        int size;
    } e[] = {{"ic11", 32},  {"ic12", 64},  {"ic07", 128}, {"ic13", 256},
             {"ic08", 256}, {"ic14", 512}, {"ic09", 512}, {"ic10", 1024}};
    bytes all = {0};
    size_t i;
    for (i = 0; i < sizeof e / sizeof e[0]; i++) {
        uint8_t *px = draw(e[i].size, MARGIN);
        bytes img = {0};
        png(&img, px, e[i].size);
        put(&all, e[i].type, 4);
        be32(&all, (uint32_t)img.n + 8u);
        put(&all, img.p, img.n);
        free(img.p);
        free(px);
    }
    put(out, "icns", 4);
    be32(out, (uint32_t)all.n + 8u);
    put(out, all.p, all.n);
    free(all.p);
}

#ifndef ICON_TEST /* tests/unit/test_gui_icon.c includes this file */
int main(int argc, char **argv)
{
    bytes b = {0};
    FILE *f;
    int bad;
    if (argc == 3 && strcmp(argv[1], "ico") == 0) {
        ico(&b);
    } else if (argc == 3 && strcmp(argv[1], "icns") == 0) {
        icns(&b);
    } else {
        fprintf(stderr, "usage: icon ico|icns OUT\n");
        return 2;
    }
    f = fopen(argv[2], "wb");
    bad = f == NULL || fwrite(b.p, 1, b.n, f) != b.n;
    bad |= f != NULL && fclose(f) != 0;
    free(b.p);
    if (bad) {
        fprintf(stderr, "icon: cannot write %s\n", argv[2]);
        remove(argv[2]);
    }
    return bad;
}
#endif

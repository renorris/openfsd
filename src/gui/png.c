/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Minimal PNG writer (see png.h). */
#include "gui/png.h"

#include <string.h>

uint32_t gpng_crc32(uint32_t crc, const uint8_t *p, size_t n)
{
    size_t i;
    int k;
    crc = ~crc;
    for (i = 0; i < n; i++) {
        crc ^= p[i];
        for (k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static void put32(buf *b, uint32_t v)
{
    uint8_t t[4];
    t[0] = (uint8_t)(v >> 24);
    t[1] = (uint8_t)(v >> 16);
    t[2] = (uint8_t)(v >> 8);
    t[3] = (uint8_t)v;
    buf_put(b, t, 4);
}

/* A chunk: length, type, data, CRC of type and data. */
static void chunk(buf *b, const char *type, const uint8_t *data, size_t n)
{
    uint32_t crc;
    put32(b, (uint32_t)n);
    buf_put(b, type, 4);
    if (n > 0)
        buf_put(b, data, n);
    crc = gpng_crc32(0, (const uint8_t *)type, 4);
    crc = gpng_crc32(crc, data, n);
    put32(b, crc);
}

int gpng_encode(buf *out, const uint8_t *rgba, uint32_t w, uint32_t h, int flip)
{
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    uint8_t ihdr[13];
    size_t row = (size_t)w * 4u, raw, nblocks, zlen, at, start = out->len;
    uint32_t a1 = 1, a2 = 0, y;
    buf z;
    if (w == 0 || h == 0 || w > 16384u || h > 16384u)
        return -1;
    raw = (row + 1u) * h;
    nblocks = (raw + 65534u) / 65535u;
    zlen = 2u + raw + 5u * nblocks + 4u;
    if (zlen > 0x7fffffffu)
        return -1;
    buf_put(out, sig, sizeof sig);
    ihdr[0] = (uint8_t)(w >> 24);
    ihdr[1] = (uint8_t)(w >> 16);
    ihdr[2] = (uint8_t)(w >> 8);
    ihdr[3] = (uint8_t)w;
    ihdr[4] = (uint8_t)(h >> 24);
    ihdr[5] = (uint8_t)(h >> 16);
    ihdr[6] = (uint8_t)(h >> 8);
    ihdr[7] = (uint8_t)h;
    ihdr[8] = 8; /* bit depth */
    ihdr[9] = 6; /* RGBA */
    ihdr[10] = ihdr[11] = ihdr[12] = 0;
    chunk(out, "IHDR", ihdr, sizeof ihdr);
    /* the zlib stream: header, stored blocks of the filtered rows, Adler-32 */
    buf_init(&z, zlen + 16u);
    if (buf_reserve(&z, zlen) != 0) {
        buf_free(&z);
        out->len = start;
        return -1;
    }
    buf_putc(&z, 0x78);
    buf_putc(&z, 0x01);
    at = 0; /* bytes of the raw stream written */
    for (y = 0; y < h; y++) {
        const uint8_t *src = rgba + (size_t)(flip ? h - 1u - y : y) * row;
        size_t k = 0;
        while (k < row + 1u) {
            size_t in_block = at % 65535u, take;
            if (in_block == 0) {
                size_t left = raw - at, blen = left < 65535u ? left : 65535u;
                buf_putc(&z, (char)(left <= 65535u ? 1 : 0));
                buf_putc(&z, (char)(blen & 0xffu));
                buf_putc(&z, (char)(blen >> 8));
                buf_putc(&z, (char)(~blen & 0xffu));
                buf_putc(&z, (char)((~blen >> 8) & 0xffu));
            }
            take = 65535u - in_block;
            if (take > row + 1u - k)
                take = row + 1u - k;
            if (k == 0) {
                /* filter type 0 (none) before each row */
                buf_putc(&z, 0);
                a1 = (a1 + 0u) % 65521u;
                a2 = (a2 + a1) % 65521u;
                k++;
                at++;
                continue;
            }
            {
                const uint8_t *p = src + (k - 1u);
                size_t i;
                buf_put(&z, p, take);
                for (i = 0; i < take; i++) {
                    a1 = (a1 + p[i]) % 65521u;
                    a2 = (a2 + a1) % 65521u;
                }
            }
            k += take;
            at += take;
        }
    }
    put32(&z, (a2 << 16) | a1);
    if (z.err) {
        buf_free(&z);
        out->len = start;
        return -1;
    }
    chunk(out, "IDAT", (const uint8_t *)z.p, z.len);
    buf_free(&z);
    chunk(out, "IEND", NULL, 0);
    if (out->err) {
        out->len = start;
        return -1;
    }
    return 0;
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Stored zip entries, in memory (unzip.h). */
#include "gui/unzip.h"

#include <string.h>

#define SIG_LOCAL 0x04034b50u
#define SIG_CENTRAL 0x02014b50u
#define SIG_END 0x06054b50u

static uint32_t le16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

uint32_t guz_crc32(const uint8_t *p, size_t n)
{
    uint32_t c = 0xffffffffu;
    size_t i;
    int k;
    for (i = 0; i < n; i++) {
        c ^= p[i];
        for (k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
    }
    return c ^ 0xffffffffu;
}

/* A relative path whose parts are plain names: no "", ".", "..", drive
 * letters, backslashes or control characters. */
static int name_safe(const char *s, size_t n)
{
    size_t i, part = 0;
    if (n == 0 || s[0] == '/')
        return 0;
    for (i = 0; i <= n; i++) {
        unsigned char c = i < n ? (unsigned char)s[i] : '/';
        if (c == '/') {
            size_t len = i - part;
            if (len == 0 && i != n) /* "a//b"; a trailing '/' is a directory */
                return 0;
            if ((len == 1 && s[part] == '.') || (len == 2 && s[part] == '.' && s[part + 1] == '.'))
                return 0;
            part = i + 1;
        } else if (c < 0x20 || c == 0x7f || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' ||
                   c == '<' || c == '>' || c == '|') {
            return 0;
        }
    }
    return 1;
}

int guz_next(const uint8_t *zip, size_t n, size_t *off, guz_entry *e, const char **why)
{
    const uint8_t *h;
    uint32_t sig, flags, method, crc, csize, usize, nlen, xlen;
    size_t at = *off, data;
    memset(e, 0, sizeof *e);
    if (at + 4u > n) {
        *why = "the zip ends early";
        return -1;
    }
    sig = le32(zip + at);
    if (sig == SIG_CENTRAL || sig == SIG_END)
        return 0;
    if (sig != SIG_LOCAL || at + 30u > n) {
        *why = "not a zip entry";
        return -1;
    }
    h = zip + at;
    flags = le16(h + 6);
    method = le16(h + 8);
    crc = le32(h + 14);
    csize = le32(h + 18);
    usize = le32(h + 22);
    nlen = le16(h + 26);
    xlen = le16(h + 28);
    if (flags & 0x0009u) { /* encrypted, or sizes in a data descriptor after the data */
        *why = "an encrypted or streamed zip entry";
        return -1;
    }
    if (method != 0u || csize != usize) {
        *why = "a compressed zip entry (adapters are stored)";
        return -1;
    }
    data = at + 30u + nlen + xlen;
    if (nlen == 0 || nlen >= GUZ_NAME_MAX || data > n || usize > n - data) {
        *why = "a zip entry runs past the end";
        return -1;
    }
    if (!name_safe((const char *)h + 30, nlen)) {
        *why = "a zip entry's name is not a plain relative path";
        return -1;
    }
    memcpy(e->name, h + 30, nlen);
    e->name[nlen] = '\0';
    e->dir = e->name[nlen - 1u] == '/';
    e->data = zip + data;
    e->size = usize;
    if (e->dir ? usize != 0u : guz_crc32(e->data, e->size) != crc) {
        *why = "a zip entry does not match its CRC-32";
        return -1;
    }
    *off = data + usize;
    return 1;
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Zip files (unzip.h). */
#include "gui/unzip.h"

#include <string.h>

#include "core/inflate.h"
#include "text/gui.h"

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
    static const uint32_t half[16] = { /* four bits at a time */
        0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu, 0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
        0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu, 0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu};
    uint32_t c = 0xffffffffu;
    size_t i;
    for (i = 0; i < n; i++) {
        c ^= p[i];
        c = half[c & 15u] ^ (c >> 4);
        c = half[c & 15u] ^ (c >> 4);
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

int guz_next(const uint8_t *zip, size_t n, size_t *off, guz_entry *e, text_ref *why)
{
    const uint8_t *h;
    uint32_t sig, flags, method, crc, csize, usize, nlen, xlen;
    size_t at = *off, data;
    memset(e, 0, sizeof *e);
    if (at + 4u > n) {
        *why = TR(gui_adapters_zip_ends_early);
        return -1;
    }
    sig = le32(zip + at);
    if (sig == SIG_CENTRAL || sig == SIG_END)
        return 0;
    if (sig != SIG_LOCAL || at + 30u > n) {
        *why = TR(gui_adapters_zip_no_entry);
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
        *why = TR(gui_adapters_zip_encrypted);
        return -1;
    }
    if (method != 0u || csize != usize) {
        *why = TR(gui_adapters_zip_compressed);
        return -1;
    }
    data = at + 30u + nlen + xlen;
    if (nlen == 0 || nlen >= GUZ_NAME_MAX || data > n || usize > n - data) {
        *why = TR(gui_adapters_zip_past_end);
        return -1;
    }
    if (!name_safe((const char *)h + 30, nlen)) {
        *why = TR(gui_adapters_zip_name);
        return -1;
    }
    memcpy(e->name, h + 30, nlen);
    e->name[nlen] = '\0';
    e->dir = e->name[nlen - 1u] == '/';
    e->data = zip + data;
    e->size = usize;
    if (e->dir ? usize != 0u : guz_crc32(e->data, e->size) != crc) {
        *why = TR(gui_adapters_zip_crc);
        return -1;
    }
    *off = data + usize;
    return 1;
}

/* ---- a zip by its list ------------------------------------------------------------------- */

int guz_end(const uint8_t *tail, size_t n, uint64_t size, uint32_t *off, uint32_t *len)
{
    size_t i;
    if (n < 22u || size < n || size > 0xffffffffu)
        return -1;
    for (i = n - 22u + 1u; i-- > 0;) { /* behind it is only a comment, whose length it has */
        const uint8_t *e = tail + i;
        if (le32(e) != SIG_END || le16(e + 20) != n - i - 22u)
            continue;
        *len = le32(e + 12);
        *off = le32(e + 16);
        if (le16(e + 4) != 0 || le16(e + 6) != 0 || *off > size || *len > size - *off)
            return -1;
        return 0;
    }
    return -1;
}

int guz_list(const uint8_t *list, size_t n, size_t *at, guz_file *f)
{
    const uint8_t *h = list + *at;
    size_t left = n - *at, whole;
    memset(f, 0, sizeof *f);
    if (left == 0)
        return 0;
    if (left < 46u || le32(h) != SIG_CENTRAL)
        return left >= 4u && le32(h) == SIG_END ? 0 : -1;
    f->nname = le16(h + 28);
    whole = 46u + f->nname + le16(h + 30) + le16(h + 32);
    if (whole > left)
        return -1;
    f->name = (const char *)h + 46;
    f->encrypted = (le16(h + 8) & 1u) != 0;
    f->method = le16(h + 10);
    f->crc = le32(h + 16);
    f->csize = le32(h + 20);
    f->usize = le32(h + 24);
    f->off = le32(h + 42);
    *at += whole;
    return 1;
}

int guz_data(const uint8_t *head, const guz_file *f, uint64_t size, uint32_t *off)
{
    uint64_t at = (uint64_t)f->off + GUZ_HEAD;
    if (le32(head) != SIG_LOCAL)
        return -1;
    at += le16(head + 26);
    at += le16(head + 28);
    if (at > size || f->csize > size - at || at > 0xffffffffu)
        return -1;
    *off = (uint32_t)at;
    return 0;
}

int guz_possible(const guz_file *f)
{
    if (f->encrypted)
        return 0;
    return f->method == 0u ? f->usize == f->csize : f->method == 8u && f->usize <= (uint64_t)f->csize * INF_MOST;
}

int guz_take(const guz_file *f, const uint8_t *data, uint8_t *out)
{
    size_t len = 0;
    if (!guz_possible(f))
        return -1;
    if (f->method == 0u) {
        len = f->usize;
        if (len > 0)
            memcpy(out, data, len);
    } else if (inf_raw(data, f->csize, out, f->usize, &len) != 0) {
        return -1;
    }
    return len == f->usize && guz_crc32(out, len) == f->crc ? 0 : -1;
}

size_t guz_peek(const guz_file *f, const uint8_t *data, size_t n, uint8_t *out, size_t cap)
{
    size_t len = 0;
    if (f->encrypted)
        return 0;
    n = n < f->csize ? n : f->csize;
    if (f->method == 0u) {
        len = n < cap ? n : cap;
        if (len > 0)
            memcpy(out, data, len);
    } else if (f->method == 8u) {
        (void)inf_raw(data, n, out, cap, &len);
    }
    return len;
}

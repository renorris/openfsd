/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Packs of airports for tests: see apt_pack.h. */
#include "apt_pack.h"

#include <stdlib.h>
#include <string.h>

#include "crypto/crypto.h"
#include "sweatbox/aptdat.h"

void apt_pack_u32(char *p, uint32_t v)
{
    int i;
    for (i = 0; i < 4; i++)
        p[i] = (char)(unsigned char)(v >> (8 * i));
}

uint32_t apt_pack_get(const char *p)
{
    const unsigned char *u = (const unsigned char *)p;
    return u[0] | (uint32_t)u[1] << 8 | (uint32_t)u[2] << 16 | (uint32_t)u[3] << 24;
}

/* Bit by bit, as the standard says it. */
static uint32_t crc(const char *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    int i;
    while (n-- > 0) {
        c ^= (unsigned char)*p++;
        for (i = 0; i < 8; i++)
            c = (c >> 1) ^ (c & 1u ? 0xEDB88320u : 0u);
    }
    return c ^ 0xFFFFFFFFu;
}

static void u32(buf *b, uint32_t v)
{
    char t[4];
    apt_pack_u32(t, v);
    buf_put(b, t, 4);
}
static void u16(buf *b, unsigned v)
{
    buf_putc(b, (char)(unsigned char)v);
    buf_putc(b, (char)(unsigned char)(v >> 8));
}
static void f32(buf *b, float f)
{
    uint32_t v;
    memcpy(&v, &f, 4);
    u32(b, v);
}
static void name(buf *b, const char *s)
{
    buf_putc(b, (char)(unsigned char)strlen(s));
    buf_puts(b, s);
}

#define BLOCK 65535u

/* Stored blocks (RFC 1951, 3.2.4). Returns how many bytes that made. */
static uint32_t store(buf *b, const char *p, size_t n)
{
    size_t from = b->len;
    do {
        size_t k = n < BLOCK ? n : BLOCK;
        buf_putc(b, n == k);
        u16(b, (unsigned)k);
        u16(b, (unsigned)k ^ 0xFFFFu);
        buf_put(b, p, k);
        p += k;
        n -= k;
    } while (n > 0);
    return (uint32_t)(b->len - from);
}

static int by_place(const void *a, const void *b)
{
    const aptdat_entry *const *x = a, *const *y = b;
    return ((*x)->off > (*y)->off) - ((*x)->off < (*y)->off);
}

int apt_pack_make(slice dat, const char *title, buf *out)
{
    aptdat_index *x = aptdat_index_new();
    const aptdat_entry **e = NULL;
    size_t n = 0, i, at = out->len, end;
    const char *info = "date=2026-12-29\nsource=nowhere\n";
    char head[128];
    buf list, body, pre;
    int rc = -1;
    buf_init(&list, 1u << 26);
    buf_init(&body, 1u << 28);
    buf_init(&pre, 1u << 20);
    if (x == NULL || aptdat_index_feed(x, dat.p, dat.n) != 0 || aptdat_index_done(x) != 0 ||
        (n = aptdat_index_count(x), e = malloc(n * sizeof *e)) == NULL)
        goto done;
    for (i = 0; i < n; i++)
        e[i] = aptdat_index_at(x, i);
    qsort(e, n, sizeof *e, by_place);
    for (i = 0; i < n; i++) {
        const char *t = dat.p + e[i]->off;
        u32(&list, store(&body, t, (size_t)e[i]->len));
        u32(&list, (uint32_t)e[i]->len);
        u32(&list, crc(t, (size_t)e[i]->len));
        f32(&list, e[i]->lat);
        f32(&list, e[i]->lon);
        f32(&list, e[i]->elev_ft);
        u16(&list, e[i]->runways);
        u16(&list, e[i]->taxi_edges);
        u16(&list, e[i]->ramps);
        buf_putc(&list, (char)e[i]->kind);
        buf_putc(&list, (char)e[i]->towered);
        name(&list, e[i]->id);
        name(&list, e[i]->icao);
        name(&list, e[i]->faa);
        name(&list, e[i]->name);
    }
    memset(head, 0, sizeof head);
    memcpy(head, "OFSDAPTS", 8);
    apt_pack_u32(head + 8, 1);
    apt_pack_u32(head + 12, (uint32_t)n);
    apt_pack_u32(head + 24, (uint32_t)dat.n);
    sha256(dat.p, dat.n, (uint8_t *)head + 32);
    end = (size_t)(e[n - 1u]->off + e[n - 1u]->len);
    if (title[0] != '\0') {
        buf_puts(&pre, "title=");
        buf_puts(&pre, title);
        buf_putc(&pre, '\n');
    }
    buf_puts(&pre, info);
    apt_pack_u32(head + 64, (uint32_t)pre.len);
    apt_pack_u32(head + 68, (uint32_t)e[0]->off);
    apt_pack_u32(head + 72, (uint32_t)(dat.n - end));
    buf_put(&pre, dat.p, (size_t)e[0]->off);
    buf_put(&pre, dat.p + end, dat.n - end);
    apt_pack_u32(head + 80, store(&pre, APT_PACK_LICENCE, strlen(APT_PACK_LICENCE)));
    apt_pack_u32(head + 84, (uint32_t)strlen(APT_PACK_LICENCE));
    apt_pack_u32(head + 92, store(&pre, list.p, list.len));
    apt_pack_u32(head + 96, (uint32_t)list.len);
    apt_pack_u32(head + 16, (uint32_t)(sizeof head + pre.len + body.len));
    buf_put(out, head, sizeof head);
    buf_put(out, pre.p, pre.len);
    buf_put(out, body.p, body.len);
    if (list.err || body.err || pre.err || out->err)
        goto done;
    apt_pack_seal(out->p + at, out->len - at);
    rc = 0;
done:
    aptdat_index_free(x);
    free(e);
    buf_free(&list);
    buf_free(&body);
    buf_free(&pre);
    return rc;
}

/* What is in stored blocks, checked only as far as it is needed. */
static int sum(const char *p, size_t n, uint32_t *len, uint32_t *c)
{
    char *t = malloc(n + 1u);
    size_t at = 0, got = 0;
    int last = 0;
    while (t != NULL && !last && n - at >= 5u) {
        size_t k = (unsigned char)p[at + 1u] | (size_t)(unsigned char)p[at + 2u] << 8;
        last = p[at] & 1;
        if ((p[at] & 6) != 0 || k > n - at - 5u)
            break;
        memcpy(t + got, p + at + 5u, k);
        got += k;
        at += 5u + k;
    }
    *len = (uint32_t)got;
    *c = t != NULL ? crc(t, got) : 0;
    free(t);
    return last && at == n ? 0 : -1;
}

void apt_pack_seal(char *p, size_t n)
{
    uint64_t texts, at, licence, list;
    uint32_t len, c;
    if (n < 128)
        return;
    texts = (uint64_t)apt_pack_get(p + 64) + apt_pack_get(p + 68) + apt_pack_get(p + 72);
    licence = apt_pack_get(p + 80);
    list = apt_pack_get(p + 92);
    at = 128 + texts;
    if (at + licence + list <= n) {
        apt_pack_u32(p + 76, crc(p + 128, (size_t)texts));
        if (sum(p + at, (size_t)licence, &len, &c) == 0)
            apt_pack_u32(p + 88, c);
        if (sum(p + at + licence, (size_t)list, &len, &c) == 0)
            apt_pack_u32(p + 100, c);
    }
    apt_pack_u32(p + 124, crc(p, 124));
}

size_t apt_pack_list(const char *p, size_t n)
{
    uint64_t at = 128u + (uint64_t)apt_pack_get(p + 64) + apt_pack_get(p + 68) + apt_pack_get(p + 72) + apt_pack_get(p + 80);
    return at + 5u < n ? (size_t)at + 5u : 0;
}

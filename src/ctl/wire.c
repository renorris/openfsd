/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Control-plane wire format: see wire.h. */
#include "ctl/wire.h"

#include <string.h>

size_t ctl_hello_encode(const ctl_hello *h, uint8_t *out, size_t cap)
{
    int i;
    if (cap < CTL_HELLO_LEN)
        return 0;
    memcpy(out, "OFCT", 4);
    out[4] = CTL_VERSION;
    out[5] = h->role;
    out[6] = h->link;
    out[7] = (uint8_t)(h->id >> 8);
    out[8] = (uint8_t)h->id;
    for (i = 0; i < 8; i++)
        out[9 + i] = (uint8_t)(h->inc >> (56 - 8 * i));
    ctl_caps_encode(h->caps, out + CTL_HELLO_MIN);
    return CTL_HELLO_LEN;
}

int ctl_hello_decode(const uint8_t *p, size_t n, ctl_hello *h)
{
    int i;
    if (n < CTL_HELLO_MIN || memcmp(p, "OFCT", 4) != 0 || p[4] != CTL_VERSION)
        return -1;
    h->role = p[5];
    h->link = p[6];
    h->id = (uint16_t)(p[7] << 8 | p[8]);
    h->inc = 0;
    for (i = 0; i < 8; i++)
        h->inc = h->inc << 8 | p[9 + i];
    h->caps = ctl_caps_decode(p + CTL_HELLO_MIN, n - CTL_HELLO_MIN);
    if (h->role < CTL_ROLE_EDGE || h->role > CTL_ROLE_CANARY || h->link < CTL_LINK_CORE || h->link > CTL_LINK_RELAY)
        return -1;
    return 0;
}

void ctl_caps_encode(uint32_t caps, uint8_t out[CTL_CAPS_LEN])
{
    int i;
    for (i = 0; i < 4; i++)
        out[i] = (uint8_t)(caps >> (24 - 8 * i));
}

uint32_t ctl_caps_decode(const uint8_t *p, size_t n)
{
    if (p == NULL || n < CTL_CAPS_LEN)
        return 0;
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* ---- writing ------------------------------------------------------------------------- */

void cw_u8(buf *b, unsigned v)
{
    uint8_t c = (uint8_t)v;
    buf_put(b, &c, 1);
}

void cw_u16(buf *b, unsigned v)
{
    uint8_t c[2];
    c[0] = (uint8_t)(v >> 8);
    c[1] = (uint8_t)v;
    buf_put(b, c, 2);
}

void cw_u32(buf *b, uint32_t v)
{
    uint8_t c[4];
    int i;
    for (i = 0; i < 4; i++)
        c[i] = (uint8_t)(v >> (24 - 8 * i));
    buf_put(b, c, 4);
}

void cw_u64(buf *b, uint64_t v)
{
    uint8_t c[8];
    int i;
    for (i = 0; i < 8; i++)
        c[i] = (uint8_t)(v >> (56 - 8 * i));
    buf_put(b, c, 8);
}

void cw_i64(buf *b, long long v) { cw_u64(b, (uint64_t)v); }

void cw_bytes(buf *b, const void *p, size_t n)
{
    if (n > 0xffffu) {
        b->err = 1;
        return;
    }
    cw_u16(b, (unsigned)n);
    if (n)
        buf_put(b, p, n);
}

void cw_str(buf *b, const char *s) { cw_bytes(b, s ? s : "", s ? strlen(s) : 0); }

void cw_fix(buf *b, const void *p, size_t n) { buf_put(b, p, n); }

/* ---- reading ------------------------------------------------------------------------- */

void cr_init(cr *r, const uint8_t *p, size_t n)
{
    r->p = p;
    r->n = n;
    r->pos = 0;
    r->err = 0;
}

static const uint8_t *take(cr *r, size_t k)
{
    const uint8_t *q;
    if (r->err || r->n - r->pos < k) {
        r->err = 1;
        return NULL;
    }
    q = r->p + r->pos;
    r->pos += k;
    return q;
}

unsigned cr_u8(cr *r)
{
    const uint8_t *q = take(r, 1);
    return q ? q[0] : 0u;
}

unsigned cr_u16(cr *r)
{
    const uint8_t *q = take(r, 2);
    return q ? (unsigned)(q[0] << 8 | q[1]) : 0u;
}

uint32_t cr_u32(cr *r)
{
    const uint8_t *q = take(r, 4);
    return q ? (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3] : 0u;
}

uint64_t cr_u64(cr *r)
{
    const uint8_t *q = take(r, 8);
    uint64_t v = 0;
    int i;
    if (q == NULL)
        return 0;
    for (i = 0; i < 8; i++)
        v = v << 8 | q[i];
    return v;
}

long long cr_i64(cr *r) { return (long long)cr_u64(r); }

const uint8_t *cr_bytes(cr *r, size_t max, size_t *n)
{
    size_t k = cr_u16(r);
    const uint8_t *q;
    *n = 0;
    if (r->err || k > max) {
        r->err = 1;
        return NULL;
    }
    q = take(r, k);
    if (q)
        *n = k;
    return q;
}

void cr_str(cr *r, char *out, size_t cap)
{
    size_t k;
    const uint8_t *q = cr_bytes(r, cap ? cap - 1u : 0u, &k);
    if (cap == 0)
        return;
    if (q == NULL) {
        out[0] = '\0';
        return;
    }
    memcpy(out, q, k);
    out[k] = '\0';
    if (memchr(out, '\0', k) != NULL)
        r->err = 1; /* no NULs inside strings */
}

void cr_fix(cr *r, void *out, size_t n)
{
    const uint8_t *q = take(r, n);
    if (q)
        memcpy(out, q, n);
    else
        memset(out, 0, n);
}

const uint8_t *cr_rest(cr *r, size_t *n)
{
    *n = r->err ? 0 : r->n - r->pos;
    if (r->err)
        return NULL;
    r->pos = r->n;
    return r->p + r->pos - *n;
}

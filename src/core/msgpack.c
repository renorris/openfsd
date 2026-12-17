/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "core/msgpack.h"

#include <string.h>

/* ---- writing ---- */

static void put1(buf *b, unsigned v)
{
    char c = (char)(v & 0xffu);
    buf_put(b, &c, 1);
}

static void put_be(buf *b, unsigned tag, uint64_t v, unsigned bytes)
{
    char t[9];
    unsigned i;
    t[0] = (char)tag;
    for (i = 0; i < bytes; i++)
        t[1 + i] = (char)(v >> (8 * (bytes - 1 - i)));
    buf_put(b, t, 1 + bytes);
}

void mp_nil(buf *b) { put1(b, 0xc0); }
void mp_bool(buf *b, int v) { put1(b, v ? 0xc3 : 0xc2); }

void mp_uint(buf *b, uint64_t v)
{
    if (v < 0x80)
        put1(b, (unsigned)v);
    else if (v <= 0xffu)
        put_be(b, 0xcc, v, 1);
    else if (v <= 0xffffu)
        put_be(b, 0xcd, v, 2);
    else if (v <= 0xffffffffu)
        put_be(b, 0xce, v, 4);
    else
        put_be(b, 0xcf, v, 8);
}

void mp_int(buf *b, int64_t v)
{
    if (v >= 0)
        mp_uint(b, (uint64_t)v);
    else if (v >= -32)
        put1(b, (unsigned)(0xe0 | (unsigned)(v + 32)));
    else if (v >= -128)
        put_be(b, 0xd0, (uint64_t)v & 0xffu, 1);
    else if (v >= -32768)
        put_be(b, 0xd1, (uint64_t)v & 0xffffu, 2);
    else if (v >= -2147483647 - 1)
        put_be(b, 0xd2, (uint64_t)v & 0xffffffffu, 4);
    else
        put_be(b, 0xd3, (uint64_t)v, 8);
}

void mp_f64(buf *b, double v)
{
    uint64_t u;
    memcpy(&u, &v, 8);
    put_be(b, 0xcb, u, 8);
}

void mp_f32(buf *b, float v)
{
    uint32_t u;
    memcpy(&u, &v, 4);
    put_be(b, 0xca, u, 4);
}

void mp_str_n(buf *b, const char *s, size_t n)
{
    if (n < 32)
        put1(b, (unsigned)(0xa0 | n));
    else if (n <= 0xffu)
        put_be(b, 0xd9, n, 1);
    else if (n <= 0xffffu)
        put_be(b, 0xda, n, 2);
    else
        put_be(b, 0xdb, (uint64_t)n, 4);
    buf_put(b, s, n);
}

void mp_str(buf *b, const char *s)
{
    if (s == NULL)
        mp_nil(b);
    else
        mp_str_n(b, s, strlen(s));
}

void mp_bin(buf *b, const void *p, size_t n)
{
    if (n <= 0xffu)
        put_be(b, 0xc4, n, 1);
    else if (n <= 0xffffu)
        put_be(b, 0xc5, n, 2);
    else
        put_be(b, 0xc6, (uint64_t)n, 4);
    buf_put(b, p, n);
}

void mp_array(buf *b, uint32_t n)
{
    if (n < 16)
        put1(b, 0x90 | n);
    else if (n <= 0xffffu)
        put_be(b, 0xdc, n, 2);
    else
        put_be(b, 0xdd, n, 4);
}

void mp_map(buf *b, uint32_t n)
{
    if (n < 16)
        put1(b, 0x80 | n);
    else if (n <= 0xffffu)
        put_be(b, 0xde, n, 2);
    else
        put_be(b, 0xdf, n, 4);
}

void mp_ext(buf *b, int8_t type, const void *p, size_t n)
{
    unsigned t = (unsigned)(uint8_t)type;
    switch (n) {
    case 1: put_be(b, 0xd4, t, 1); break;
    case 2: put_be(b, 0xd5, t, 1); break;
    case 4: put_be(b, 0xd6, t, 1); break;
    case 8: put_be(b, 0xd7, t, 1); break;
    case 16: put_be(b, 0xd8, t, 1); break;
    default:
        if (n <= 0xffu)
            put_be(b, 0xc7, n, 1);
        else if (n <= 0xffffu)
            put_be(b, 0xc8, n, 2);
        else
            put_be(b, 0xc9, (uint64_t)n, 4);
        put1(b, t);
    }
    buf_put(b, p, n);
}

void mp_timestamp(buf *b, int64_t sec, uint32_t nsec)
{
    unsigned char t[12];
    unsigned i;
    if (sec >= 0 && sec <= 0xffffffffll && nsec == 0) {
        for (i = 0; i < 4; i++)
            t[i] = (unsigned char)((uint64_t)sec >> (8 * (3 - i)));
        mp_ext(b, -1, t, 4);
    } else if (sec >= 0 && sec < (1ll << 34)) {
        uint64_t v = (uint64_t)nsec << 34 | (uint64_t)sec;
        for (i = 0; i < 8; i++)
            t[i] = (unsigned char)(v >> (8 * (7 - i)));
        mp_ext(b, -1, t, 8);
    } else {
        for (i = 0; i < 4; i++)
            t[i] = (unsigned char)(nsec >> (8 * (3 - i)));
        for (i = 0; i < 8; i++)
            t[4 + i] = (unsigned char)((uint64_t)sec >> (8 * (7 - i)));
        mp_ext(b, -1, t, 12);
    }
}

/* ---- reading ---- */

void mp_reader_init(mp_reader *r, const void *p, size_t n)
{
    r->p = p;
    r->n = n;
    r->off = 0;
    r->err = 0;
}

int mp_at_end(const mp_reader *r) { return r->off >= r->n; }

static int fail(mp_reader *r)
{
    r->err = 1;
    return -1;
}

static int need(mp_reader *r, size_t k) { return !r->err && r->n - r->off >= k; }

static uint64_t be(const uint8_t *p, unsigned k)
{
    uint64_t v = 0;
    unsigned i;
    for (i = 0; i < k; i++)
        v = v << 8 | p[i];
    return v;
}

mp_type mp_peek(const mp_reader *r)
{
    uint8_t c;
    if (r->err || r->off >= r->n)
        return MP_T_BAD;
    c = r->p[r->off];
    if (c <= 0x7f || c >= 0xe0)
        return MP_T_INT;
    if (c <= 0x8f)
        return MP_T_MAP;
    if (c <= 0x9f)
        return MP_T_ARRAY;
    if (c <= 0xbf)
        return MP_T_STR;
    switch (c) {
    case 0xc0: return MP_T_NIL;
    case 0xc2:
    case 0xc3: return MP_T_BOOL;
    case 0xc4:
    case 0xc5:
    case 0xc6: return MP_T_BIN;
    case 0xc7:
    case 0xc8:
    case 0xc9:
    case 0xd4:
    case 0xd5:
    case 0xd6:
    case 0xd7:
    case 0xd8: return MP_T_EXT;
    case 0xca:
    case 0xcb: return MP_T_FLOAT;
    case 0xd9:
    case 0xda:
    case 0xdb: return MP_T_STR;
    case 0xdc:
    case 0xdd: return MP_T_ARRAY;
    case 0xde:
    case 0xdf: return MP_T_MAP;
    case 0xc1: return MP_T_BAD;
    default: return MP_T_INT; /* 0xcc..0xd3 */
    }
}

int mp_read_nil(mp_reader *r)
{
    if (!need(r, 1) || r->p[r->off] != 0xc0)
        return fail(r);
    r->off++;
    return 0;
}

int mp_read_nil_opt(mp_reader *r)
{
    if (r->err)
        return -1;
    if (r->off < r->n && r->p[r->off] == 0xc0) {
        r->off++;
        return 1;
    }
    return r->off < r->n ? 0 : fail(r);
}

int mp_read_bool(mp_reader *r, int *out)
{
    if (!need(r, 1) || (r->p[r->off] != 0xc2 && r->p[r->off] != 0xc3))
        return fail(r);
    *out = r->p[r->off++] == 0xc3;
    return 0;
}

/* Integers as (negative?, magnitude bits). */
static int read_intrep(mp_reader *r, int *neg, uint64_t *mag)
{
    uint8_t c;
    unsigned k = 0;
    int sgn = 0;
    if (!need(r, 1))
        return fail(r);
    c = r->p[r->off];
    if (c <= 0x7f) {
        r->off++;
        *neg = 0;
        *mag = c;
        return 0;
    }
    if (c >= 0xe0) {
        r->off++;
        *neg = 1;
        *mag = (uint64_t)(int64_t)(int8_t)c;
        return 0;
    }
    switch (c) {
    case 0xcc: k = 1; break;
    case 0xcd: k = 2; break;
    case 0xce: k = 4; break;
    case 0xcf: k = 8; break;
    case 0xd0: k = 1; sgn = 1; break;
    case 0xd1: k = 2; sgn = 1; break;
    case 0xd2: k = 4; sgn = 1; break;
    case 0xd3: k = 8; sgn = 1; break;
    default: return fail(r);
    }
    if (!need(r, 1 + k))
        return fail(r);
    {
        uint64_t v = be(r->p + r->off + 1, k);
        r->off += 1 + k;
        if (sgn) {
            /* sign-extend */
            if (k < 8 && (v >> (8 * k - 1)) & 1u)
                v |= ~(uint64_t)0 << (8 * k);
            *neg = (int64_t)v < 0;
        } else {
            *neg = 0;
        }
        *mag = v;
    }
    return 0;
}

int mp_read_i64(mp_reader *r, int64_t *out)
{
    int neg;
    uint64_t v;
    if (read_intrep(r, &neg, &v) != 0)
        return -1;
    if (!neg && v > (uint64_t)INT64_MAX)
        return fail(r);
    *out = (int64_t)v;
    return 0;
}

int mp_read_u64(mp_reader *r, uint64_t *out)
{
    int neg;
    uint64_t v;
    if (read_intrep(r, &neg, &v) != 0)
        return -1;
    if (neg)
        return fail(r);
    *out = v;
    return 0;
}

int mp_read_int(mp_reader *r, int64_t min, int64_t max, int64_t *out)
{
    int64_t v;
    if (mp_read_i64(r, &v) != 0)
        return -1;
    if (v < min || v > max)
        return fail(r);
    *out = v;
    return 0;
}

int mp_read_f64(mp_reader *r, double *out)
{
    uint8_t c;
    if (!need(r, 1))
        return fail(r);
    c = r->p[r->off];
    if (c == 0xcb) {
        uint64_t u;
        if (!need(r, 9))
            return fail(r);
        u = be(r->p + r->off + 1, 8);
        memcpy(out, &u, 8);
        r->off += 9;
        return 0;
    }
    if (c == 0xca) {
        uint32_t u;
        float f;
        if (!need(r, 5))
            return fail(r);
        u = (uint32_t)be(r->p + r->off + 1, 4);
        memcpy(&f, &u, 4);
        *out = f;
        r->off += 5;
        return 0;
    }
    {
        int64_t v;
        if (mp_read_i64(r, &v) != 0)
            return -1;
        *out = (double)v;
    }
    return 0;
}

static int read_len(mp_reader *r, unsigned k, uint64_t *len)
{
    if (!need(r, 1 + k))
        return fail(r);
    *len = be(r->p + r->off + 1, k);
    r->off += 1 + k;
    return 0;
}

static int take(mp_reader *r, uint64_t len, slice *out)
{
    if (r->err || len > r->n - r->off)
        return fail(r);
    *out = slice_make((const char *)r->p + r->off, (size_t)len);
    r->off += (size_t)len;
    return 0;
}

int mp_read_str(mp_reader *r, slice *out)
{
    uint8_t c;
    uint64_t len;
    if (!need(r, 1))
        return fail(r);
    c = r->p[r->off];
    if (c >= 0xa0 && c <= 0xbf) {
        r->off++;
        len = c & 0x1fu;
    } else if (c == 0xd9) {
        if (read_len(r, 1, &len))
            return -1;
    } else if (c == 0xda) {
        if (read_len(r, 2, &len))
            return -1;
    } else if (c == 0xdb) {
        if (read_len(r, 4, &len))
            return -1;
    } else {
        return fail(r);
    }
    return take(r, len, out);
}

int mp_read_bin(mp_reader *r, slice *out)
{
    uint8_t c;
    uint64_t len;
    if (!need(r, 1))
        return fail(r);
    c = r->p[r->off];
    if (c < 0xc4 || c > 0xc6)
        return fail(r);
    if (read_len(r, c == 0xc4 ? 1u : c == 0xc5 ? 2u : 4u, &len))
        return -1;
    return take(r, len, out);
}

static int read_container(mp_reader *r, uint8_t fix_lo, uint8_t c16, uint32_t *n)
{
    uint8_t c;
    uint64_t len;
    if (!need(r, 1))
        return fail(r);
    c = r->p[r->off];
    if (c >= fix_lo && c <= fix_lo + 15) {
        r->off++;
        *n = c & 0x0fu;
        return 0;
    }
    if (c == c16) {
        if (read_len(r, 2, &len))
            return -1;
    } else if (c == c16 + 1) {
        if (read_len(r, 4, &len))
            return -1;
    } else {
        return fail(r);
    }
    /* Each element is at least one byte: a count beyond the input is bogus. */
    if (len > r->n - r->off)
        return fail(r);
    *n = (uint32_t)len;
    return 0;
}

int mp_read_array(mp_reader *r, uint32_t *n) { return read_container(r, 0x90, 0xdc, n); }

int mp_read_map(mp_reader *r, uint32_t *n)
{
    if (read_container(r, 0x80, 0xde, n) != 0)
        return -1;
    if ((uint64_t)*n * 2 > r->n - r->off + (uint64_t)0)
        return fail(r);
    return 0;
}

int mp_read_ext(mp_reader *r, int8_t *type, slice *out)
{
    uint8_t c;
    uint64_t len;
    if (!need(r, 1))
        return fail(r);
    c = r->p[r->off];
    switch (c) {
    case 0xd4: len = 1; r->off++; break;
    case 0xd5: len = 2; r->off++; break;
    case 0xd6: len = 4; r->off++; break;
    case 0xd7: len = 8; r->off++; break;
    case 0xd8: len = 16; r->off++; break;
    case 0xc7:
        if (read_len(r, 1, &len))
            return -1;
        break;
    case 0xc8:
        if (read_len(r, 2, &len))
            return -1;
        break;
    case 0xc9:
        if (read_len(r, 4, &len))
            return -1;
        break;
    default: return fail(r);
    }
    if (!need(r, 1))
        return fail(r);
    *type = (int8_t)r->p[r->off++];
    return take(r, len, out);
}

static int skip_depth(mp_reader *r, int depth)
{
    slice s;
    uint32_t n, i;
    int8_t t;
    if (depth > MP_MAX_DEPTH)
        return fail(r);
    switch (mp_peek(r)) {
    case MP_T_NIL: return mp_read_nil(r);
    case MP_T_BOOL: {
        int b;
        return mp_read_bool(r, &b);
    }
    case MP_T_INT: {
        int neg;
        uint64_t v;
        return read_intrep(r, &neg, &v);
    }
    case MP_T_FLOAT: {
        double d;
        return mp_read_f64(r, &d);
    }
    case MP_T_STR: return mp_read_str(r, &s);
    case MP_T_BIN: return mp_read_bin(r, &s);
    case MP_T_EXT: return mp_read_ext(r, &t, &s);
    case MP_T_ARRAY:
        if (mp_read_array(r, &n))
            return -1;
        for (i = 0; i < n; i++)
            if (skip_depth(r, depth + 1))
                return -1;
        return 0;
    case MP_T_MAP:
        if (mp_read_map(r, &n))
            return -1;
        for (i = 0; i < n; i++)
            if (skip_depth(r, depth + 1) || skip_depth(r, depth + 1))
                return -1;
        return 0;
    default: return fail(r);
    }
}

int mp_skip(mp_reader *r) { return skip_depth(r, 0); }

int mp_read_cstr(mp_reader *r, char *out, size_t cap)
{
    slice s;
    int nil = mp_read_nil_opt(r);
    if (nil < 0)
        return -1;
    if (nil) {
        if (cap)
            out[0] = '\0';
        return 0;
    }
    if (mp_read_str(r, &s) != 0)
        return -1;
    if (s.n >= cap || memchr(s.p, 0, s.n) != NULL)
        return fail(r);
    memcpy(out, s.p, s.n);
    out[s.n] = '\0';
    return 0;
}

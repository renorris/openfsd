/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "crypto/keytext.h"

#include <string.h>

#include "crypto/aead.h"

/* Base64url for exactly 32 bytes (43 characters), constant time: the same
 * code serves private keys in key files, so no table lookups indexed by key
 * bits and no branches on them. */

/* All ones if v >= k, else 0 (v, k small non-negative). */
static unsigned ge_mask(unsigned v, unsigned k)
{
    return 0u - (((k - 1u) - v) >> 31);
}

/* All ones if lo <= c <= hi, else 0 (c, lo, hi in 0..255). */
static unsigned range_mask(unsigned c, unsigned lo, unsigned hi)
{
    return ((((c - lo) | (hi - c)) >> 8) & 1u) - 1u;
}

static char enc6(unsigned v)
{
    unsigned c = v + 'A';
    c += ge_mask(v, 26) & 6u;          /* 26..51 -> 'a'..'z' */
    c += ge_mask(v, 52) & (0u - 75u);  /* 52..61 -> '0'..'9' */
    c += ge_mask(v, 62) & (0u - 13u);  /* 62 -> '-' */
    c += ge_mask(v, 63) & 49u;         /* 63 -> '_' */
    return (char)(c & 0xffu);
}

/* 0..63, or 0xffffffff for a character outside the url alphabet. */
static unsigned dec6(unsigned char ch)
{
    unsigned c = ch, v = 0;
    v |= range_mask(c, 'A', 'Z') & (c - 'A' + 1u);
    v |= range_mask(c, 'a', 'z') & (c - 'a' + 27u);
    v |= range_mask(c, '0', '9') & (c - '0' + 53u);
    v |= range_mask(c, '-', '-') & 63u;
    v |= range_mask(c, '_', '_') & 64u;
    return v - 1u;
}

void key_text_format(char out[KEY_TEXT_LEN + 1], const uint8_t key[32])
{
    size_t i, o = 0;
    unsigned acc = 0, bits = 0;
    for (i = 0; i < 32; i++) {
        acc = (acc << 8) | key[i];
        bits += 8;
        while (bits >= 6) { /* bit counts are public */
            bits -= 6;
            out[o++] = enc6((acc >> bits) & 63u);
        }
        acc &= (1u << bits) - 1u;
    }
    out[o++] = enc6((acc << (6 - bits)) & 63u); /* 256 = 42*6 + 4 */
    out[o] = '\0';
    acc = 0;
}

int key_text_parse(slice text, uint8_t key[32])
{
    uint8_t tmp[32];
    size_t i, o = 0;
    unsigned acc = 0, bits = 0, bad = 0, v;
    if (text.n != KEY_TEXT_LEN)
        return -1;
    for (i = 0; i < KEY_TEXT_LEN; i++) {
        v = dec6((unsigned char)text.p[i]);
        bad |= v >> 8; /* nonzero only for 0xffffffff */
        acc = (acc << 6) | (v & 63u);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            tmp[o++] = (uint8_t)(acc >> bits);
            acc &= (1u << bits) - 1u;
        }
    }
    bad |= acc; /* the last character's 2 spare bits must be zero */
    acc = 0;
    if (bad != 0) {
        crypto_wipe_mem(tmp, sizeof tmp);
        return -1;
    }
    memcpy(key, tmp, 32);
    crypto_wipe_mem(tmp, sizeof tmp);
    return 0;
}

/* ---- hosts ----------------------------------------------------------------- */

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }

/* DNS name or IPv4: letters, digits, '-', '.'; labels 1-63 bytes, not
 * starting or ending with '-'; one trailing '.' is not allowed. */
static int host_name_valid(slice h)
{
    size_t i, label = 0;
    if (h.n == 0 || h.n > JOINLINK_HOST_MAX)
        return 0;
    for (i = 0; i < h.n; i++) {
        char c = h.p[i];
        if (c == '.') {
            if (label == 0 || h.p[i - 1] == '-')
                return 0;
            label = 0;
            continue;
        }
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
            return 0;
        if (c == '-' && label == 0)
            return 0;
        if (++label > 63)
            return 0;
    }
    return label > 0 && h.p[h.n - 1] != '-';
}

/* IPv6 text (without brackets): hex digits, ':' and '.' (embedded IPv4), at
 * least two colons. Full validation is left to the resolver; this keeps
 * delimiters and control bytes out. */
static int host_v6_valid(slice h)
{
    size_t i, colons = 0;
    if (h.n < 2 || h.n > 45)
        return 0;
    for (i = 0; i < h.n; i++) {
        char c = h.p[i];
        if (c == ':')
            colons++;
        else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || c == '.'))
            return 0;
    }
    return colons >= 2;
}

static int port_parse(slice s, uint16_t *port)
{
    unsigned v = 0;
    size_t i;
    if (s.n == 0 || s.n > 5 || s.p[0] == '0')
        return -1;
    for (i = 0; i < s.n; i++) {
        if (s.p[i] < '0' || s.p[i] > '9')
            return -1;
        v = v * 10u + (unsigned)(s.p[i] - '0');
    }
    if (v < 1 || v > 65535)
        return -1;
    *port = (uint16_t)v;
    return 0;
}

/* ---- join links -------------------------------------------------------------- */

int joinlink_format(char *out, size_t cap, const char *host, uint16_t port, const uint8_t pub[32])
{
    slice h;
    int v6;
    char portbuf[6], key[KEY_TEXT_LEN + 1];
    size_t need, o = 0, pn = 0, i;
    unsigned p = port;

    if (out == NULL || host == NULL)
        return -1;
    h = slice_cstr(host);
    v6 = memchr(h.p, ':', h.n) != NULL;
    if (v6 ? !host_v6_valid(h) : !host_name_valid(h))
        return -1;
    for (; p > 0; p /= 10u)
        portbuf[pn++] = (char)('0' + p % 10u);
    key_text_format(key, pub);

    need = strlen(JOINLINK_SCHEME) + (v6 ? 2u : 0u) + h.n + (pn > 0 ? 1u + pn : 0u) + 1u + KEY_TEXT_LEN;
    if (cap <= need)
        return -1;
    memcpy(out + o, JOINLINK_SCHEME, strlen(JOINLINK_SCHEME));
    o += strlen(JOINLINK_SCHEME);
    if (v6)
        out[o++] = '[';
    memcpy(out + o, h.p, h.n);
    o += h.n;
    if (v6)
        out[o++] = ']';
    if (pn > 0)
        out[o++] = ':';
    for (i = 0; i < pn; i++)
        out[o++] = portbuf[pn - 1u - i];
    out[o++] = '#';
    memcpy(out + o, key, KEY_TEXT_LEN);
    o += KEY_TEXT_LEN;
    out[o] = '\0';
    return (int)o;
}

int joinlink_parse(slice link, joinlink *out)
{
    const char *scheme = JOINLINK_SCHEME;
    size_t sn = strlen(scheme), i;
    slice rest, host, port, key;
    const char *hash, *colon;

    memset(out, 0, sizeof *out);
    if (link.n < sn || link.n > JOINLINK_MAX)
        return -1;
    for (i = 0; i < sn; i++)
        if (lower((unsigned char)link.p[i]) != scheme[i])
            return -1;
    rest = slice_drop(link, sn);

    hash = memchr(rest.p, '#', rest.n);
    if (hash == NULL)
        return -1;
    key = slice_make(hash + 1, (size_t)(rest.p + rest.n - (hash + 1)));
    rest.n = (size_t)(hash - rest.p);
    if (rest.n > 0 && rest.p[rest.n - 1] == '/')
        rest.n--;

    if (rest.n > 0 && rest.p[0] == '[') {
        const char *close = memchr(rest.p, ']', rest.n);
        if (close == NULL)
            return -1;
        host = slice_make(rest.p + 1, (size_t)(close - rest.p - 1));
        if (!host_v6_valid(host))
            return -1;
        port = slice_drop(rest, (size_t)(close - rest.p) + 1u);
    } else {
        colon = memchr(rest.p, ':', rest.n);
        host = slice_make(rest.p, colon != NULL ? (size_t)(colon - rest.p) : rest.n);
        if (!host_name_valid(host))
            return -1;
        port = slice_drop(rest, host.n);
    }
    if (port.n > 0 && (port.p[0] != ':' || port_parse(slice_drop(port, 1), &out->port) != 0)) {
        memset(out, 0, sizeof *out);
        return -1;
    }
    if (key_text_parse(key, out->pub) != 0) {
        memset(out, 0, sizeof *out);
        return -1;
    }
    memcpy(out->host, host.p, host.n);
    out->host[host.n] = '\0';
    return 0;
}

int joinlink_same(const joinlink *a, const joinlink *b)
{
    size_t i;
    unsigned pa = a->port != 0 ? a->port : JOINLINK_PORT, pb = b->port != 0 ? b->port : JOINLINK_PORT;
    if (pa != pb || memcmp(a->pub, b->pub, 32) != 0)
        return 0;
    for (i = 0; a->host[i] != '\0' && lower((unsigned char)a->host[i]) == lower((unsigned char)b->host[i]); i++)
        ;
    return a->host[i] == b->host[i];
}

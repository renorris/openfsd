/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Cluster message framing, hello and peer lists. See cnet.h. */
#include "cluster/cnet.h"

#include <stdio.h>
#include <string.h>

#include "core/text.h"
#include "crypto/keytext.h"
#include "net/udp.h"
#include "text/server.h"
#include "transport/driver.h"

#define HELLO_MAGIC "OFCL"
#define HELLO_VERSION 1u
#define MORE 0x80u

size_t cnet_hello_encode(const cnet_hello *h, uint8_t *out, size_t cap)
{
    size_t cl = strlen(h->cluster), vl = strlen(h->version), i, o;
    int levels = h->compat > 0 || vl > 0;
    size_t need = 4 + 1 + 1 + 8 + 1 + cl + (levels ? 2 + 2 + 1 + vl : 0);
    if (cl > CNET_CLUSTER_ID_MAX || vl > CNET_VERSION_MAX || cap < need || h->compat < 0 || h->compat > 0xffff ||
        h->compat_min < 0 || h->compat_min > 0xffff)
        return 0;
    memcpy(out, HELLO_MAGIC, 4);
    out[4] = HELLO_VERSION;
    out[5] = (uint8_t)h->kind;
    for (i = 0; i < 8; i++)
        out[6 + i] = (uint8_t)((h->node_id >> (8 * i)) & 0xffu);
    out[14] = (uint8_t)cl;
    memcpy(out + 15, h->cluster, cl);
    if (!levels)
        return need; /* the form releases before levels read */
    o = 15 + cl;
    out[o++] = (uint8_t)(h->compat & 0xff);
    out[o++] = (uint8_t)(h->compat >> 8);
    out[o++] = (uint8_t)(h->compat_min & 0xff);
    out[o++] = (uint8_t)(h->compat_min >> 8);
    out[o++] = (uint8_t)vl;
    memcpy(out + o, h->version, vl);
    return need;
}

int cnet_hello_decode(const uint8_t *p, size_t n, cnet_hello *h)
{
    size_t cl, i;
    memset(h, 0, sizeof *h);
    if (n < 15 || memcmp(p, HELLO_MAGIC, 4) != 0 || p[4] != HELLO_VERSION)
        return -1;
    if (p[5] != CNET_HELLO_PEER && p[5] != CNET_HELLO_ADMIN)
        return -1;
    h->kind = p[5];
    for (i = 0; i < 8; i++)
        h->node_id |= (uint64_t)p[6 + i] << (8 * i);
    cl = p[14];
    if (cl > CNET_CLUSTER_ID_MAX || n < 15 + cl)
        return -1;
    memcpy(h->cluster, p + 15, cl);
    h->cluster[cl] = '\0';
    /* levels and version (absent from releases before them) */
    if (n >= 15 + cl + 5) {
        size_t o = 15 + cl, vl;
        h->compat = p[o] | p[o + 1] << 8;
        h->compat_min = p[o + 2] | p[o + 3] << 8;
        vl = p[o + 4];
        if (vl > CNET_VERSION_MAX || n < o + 5 + vl)
            return -1;
        for (i = 0; i < vl; i++)
            if (p[o + 5 + i] < 0x21 || p[o + 5 + i] > 0x7e)
                return -1; /* printable, no spaces */
        memcpy(h->version, p + o + 5, vl);
        h->version[vl] = '\0';
    } else if (n != 15 + cl) {
        return -1;
    }
    if (h->kind == CNET_HELLO_PEER && h->node_id == 0)
        return -1;
    return 0;
}

int cnet_send(tp_conn *c, int kind, const void *p, size_t n, size_t room)
{
    const uint8_t *q = p;
    uint8_t frag[TP_MAX_MESSAGE];
    size_t nfrag = n / CNET_FRAG + 1, off = 0;
    if (c == NULL || !tp_conn_established(c) || kind <= 0 || kind > CNET_KIND_MAX || n > CNET_MAX_MSG)
        return -1;
    /* All or nothing: a message cut short would merge with the next. */
    if (n + nfrag * 64 + 1024 > room)
        return -1;
    do {
        size_t k = n - off < CNET_FRAG ? n - off : CNET_FRAG;
        frag[0] = (uint8_t)((unsigned)kind | (off + k < n ? MORE : 0u));
        if (k)
            memcpy(frag + 1, q + off, k);
        if (tp_conn_send_message(c, frag, k + 1) != 0)
            return -1; /* cannot happen after the room check */
        off += k;
    } while (off < n);
    return 0;
}

void cnet_rx_init(cnet_rx *r)
{
    buf_init(&r->b, CNET_MAX_MSG);
    r->kind = 0;
    r->done = 0;
}

void cnet_rx_free(cnet_rx *r) { buf_free(&r->b); }

int cnet_rx_feed(cnet_rx *r, const uint8_t *p, size_t n)
{
    int kind;
    if (r->done) {
        buf_reset(&r->b);
        r->kind = 0;
        r->done = 0;
    }
    if (n == 0)
        return -1;
    kind = p[0] & 0x7f;
    if (kind <= 0 || kind > CNET_KIND_MAX || (r->kind && r->kind != kind))
        return -1;
    r->kind = kind;
    buf_put(&r->b, p + 1, n - 1);
    if (r->b.err)
        return -1;
    if (p[0] & MORE)
        return 0;
    r->done = 1;
    return 1;
}

/* ---- peer lists ---- */

const char *cnet_role_name(int role)
{
    switch (role) {
    case CNET_ROLE_VOTER: return "voter";
    case CNET_ROLE_WITNESS: return "witness";
    case CNET_ROLE_SPARE: return "spare";
    default: return "?";
    }
}

int cnet_role_parse(const char *s, size_t n)
{
    slice x = slice_make(s, n);
    if (slice_eq_cstr(x, "voter"))
        return CNET_ROLE_VOTER;
    if (slice_eq_cstr(x, "witness"))
        return CNET_ROLE_WITNESS;
    if (slice_eq_cstr(x, "spare"))
        return CNET_ROLE_SPARE;
    return -1;
}

int cnet_parse_hostport(const char *s, size_t len, char *host, size_t host_cap, uint16_t *port)
{
    const char *colon;
    size_t hl;
    int pv;
    tp_addr a;
    if (len == 0)
        return -1;
    if (s[0] == '[') {
        const char *close = memchr(s, ']', len);
        if (close == NULL || (size_t)(close - s) + 2 > len || close[1] != ':')
            return -1;
        hl = (size_t)(close - s) - 1;
        if (hl == 0 || hl >= host_cap)
            return -1;
        memcpy(host, s + 1, hl);
        host[hl] = '\0';
        colon = close + 1;
    } else {
        colon = NULL;
        {
            size_t i;
            for (i = len; i > 0; i--)
                if (s[i - 1] == ':') {
                    colon = s + i - 1;
                    break;
                }
        }
        if (colon == NULL)
            return -1;
        hl = (size_t)(colon - s);
        if (hl == 0 || hl >= host_cap || memchr(s, ':', hl) != NULL)
            return -1;
        memcpy(host, s, hl);
        host[hl] = '\0';
    }
    if (slice_to_int(slice_make(colon + 1, len - (size_t)(colon + 1 - s)), 1, 65535, &pv) != 0)
        return -1;
    *port = (uint16_t)pv;
    return cnet_addr(host, *port, &a);
}

int cnet_addr(const char *host, uint16_t port, tp_addr *out)
{
    udp_addr u;
    if (udp_addr_parse(&u, host, port) != 0)
        return -1;
    tp_addr_from_udp(out, &u);
    return 0;
}

void cnet_format_hostport(const char *host, uint16_t port, char *out, size_t cap)
{
    if (strchr(host, ':'))
        snprintf(out, cap, "[%s]:%u", host, (unsigned)port);
    else
        snprintf(out, cap, "%s:%u", host, (unsigned)port);
}

int cnet_parse_peer(const char *s, size_t len, cnet_peer *out)
{
    const char *at = memchr(s, '@', len), *hash, *slash = NULL;
    size_t keylen;
    memset(out, 0, sizeof *out);
    out->role = CNET_ROLE_VOTER;
    if (at == NULL || at == s)
        return -1;
    if (slice_to_u64(slice_make(s, (size_t)(at - s)), 10, &out->id) != 0 || out->id == 0)
        return -1;
    hash = memchr(at, '#', len - (size_t)(at - s));
    if (hash == NULL)
        return -1;
    if (cnet_parse_hostport(at + 1, (size_t)(hash - at - 1), out->host, sizeof out->host, &out->port) != 0)
        return -1;
    keylen = len - (size_t)(hash + 1 - s);
    {
        const char *q = memchr(hash + 1, '/', keylen);
        if (q) {
            slash = q;
            keylen = (size_t)(q - hash - 1);
        }
    }
    if (key_text_parse(slice_make(hash + 1, keylen), out->pub) != 0)
        return -1;
    if (slash) {
        int r = cnet_role_parse(slash + 1, len - (size_t)(slash + 1 - s));
        if (r < 0)
            return -1;
        out->role = r;
    }
    return 0;
}

int cnet_parse_peers(const char *spec, cnet_peer *out, size_t cap, size_t *n, char *err, size_t err_cap)
{
    const char *p = spec;
    size_t i;
    *n = 0;
    if (spec == NULL || spec[0] == '\0') {
        snprintf(err, err_cap, TE(server_cluster_log_peers_none));
        return -1;
    }
    while (*p) {
        const char *e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (*n == cap) {
            snprintf(err, err_cap, TE(server_cluster_log_peers_too_many), (unsigned)cap);
            return -1;
        }
        if (cnet_parse_peer(p, len, &out[*n]) != 0) {
            snprintf(err, err_cap, TE(server_cluster_log_peers_bad), (int)(len > 200 ? 200 : len), p);
            return -1;
        }
        for (i = 0; i < *n; i++)
            if (out[i].id == out[*n].id) {
                snprintf(err, err_cap, TE(server_cluster_log_peers_twice), (unsigned long long)out[i].id);
                return -1;
            }
        (*n)++;
        if (e == NULL)
            break;
        p = e + 1;
    }
    return 0;
}

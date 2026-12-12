/* Cluster message framing, hello and peer lists. See cnet.h. */
#include "cluster/cnet.h"

#include <stdio.h>
#include <string.h>

#include "crypto/keytext.h"
#include "net/udp.h"
#include "transport/driver.h"

#define HELLO_MAGIC "OFCL"
#define HELLO_VERSION 1u
#define MORE 0x80u

size_t cnet_hello_encode(const cnet_hello *h, uint8_t *out, size_t cap)
{
    size_t cl = strlen(h->cluster), need = 4 + 1 + 1 + 8 + 1 + cl, i;
    if (cl > CNET_CLUSTER_ID_MAX || cap < need)
        return 0;
    memcpy(out, HELLO_MAGIC, 4);
    out[4] = HELLO_VERSION;
    out[5] = (uint8_t)h->kind;
    for (i = 0; i < 8; i++)
        out[6 + i] = (uint8_t)((h->node_id >> (8 * i)) & 0xffu);
    out[14] = (uint8_t)cl;
    memcpy(out + 15, h->cluster, cl);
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
    if (cl > CNET_CLUSTER_ID_MAX || n != 15 + cl)
        return -1;
    memcpy(h->cluster, p + 15, cl);
    h->cluster[cl] = '\0';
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
        snprintf(err, err_cap, "no peers");
        return -1;
    }
    while (*p) {
        const char *e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (*n == cap) {
            snprintf(err, err_cap, "more than %u peers", (unsigned)cap);
            return -1;
        }
        if (cnet_parse_peer(p, len, &out[*n]) != 0) {
            snprintf(err, err_cap, "bad peer \"%.*s\" (want id@ip:port#key[/voter|/witness|/spare])",
                     (int)(len > 200 ? 200 : len), p);
            return -1;
        }
        for (i = 0; i < *n; i++)
            if (out[i].id == out[*n].id) {
                snprintf(err, err_cap, "node id %llu listed twice", (unsigned long long)out[i].id);
                return -1;
            }
        (*n)++;
        if (e == NULL)
            break;
        p = e + 1;
    }
    return 0;
}

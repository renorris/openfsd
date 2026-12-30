/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#include <windns.h>
#elif defined(__APPLE__)
#include <poll.h>
#else
#include <sys/types.h>
#include <netinet/in.h>
#include <arpa/nameser.h>
#include <resolv.h>
#endif

#include "net/srv.h"

#include <stdlib.h>
#include <string.h>

#include "net/loop.h"

#define TYPE_SRV 33u
#define CLASS_IN 1u

static unsigned be16(const uint8_t *p) { return (unsigned)p[0] << 8 | p[1]; }

/* ---- a DNS message ------------------------------------------------------------------- */

/* The name at *at, as text ("" for the root), and *at behind it. Names may
 * end in a pointer to an earlier part of the message; m[0..n) is all there is.
 * out NULL: only get past it. 0, or -1. */
static int take_name(const uint8_t *m, size_t n, size_t *at, int pointers, char out[SRV_HOST_MAX + 1])
{
    size_t p = *at, o = 0, limit = *at;
    int jumped = 0;
    for (;;) {
        unsigned len;
        size_t i;
        if (p >= n)
            return -1;
        len = m[p];
        if (len == 0) {
            if (!jumped)
                *at = p + 1u;
            if (out != NULL)
                out[o] = '\0';
            return 0;
        }
        if ((len & 0xc0u) == 0xc0u) {
            size_t to;
            if (!pointers || p + 1u >= n)
                return -1;
            to = (size_t)(len & 0x3fu) << 8 | m[p + 1u];
            if (!jumped)
                *at = p + 2u;
            jumped = 1;
            if (out == NULL)
                return 0;
            if (to >= limit) /* always further back, so there is an end */
                return -1;
            p = limit = to;
            continue;
        }
        if (len > 63u || p + 1u + len > n)
            return -1;
        if (out != NULL) {
            if (o + (o > 0) + len > SRV_HOST_MAX)
                return -1;
            if (o > 0)
                out[o++] = '.';
            for (i = 0; i < len; i++) { /* only what a host's name may have */
                char c = (char)m[p + 1u + i];
                if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
                    return -1;
                out[o++] = c;
            }
        }
        p += 1u + len;
    }
}

/* The record's data at [at, at + len) of a message. */
static int take_data(const uint8_t *m, size_t n, size_t at, size_t len, int pointers, srv_rec *out)
{
    size_t end = at + len;
    memset(out, 0, sizeof *out);
    if (len < 7u || end > n)
        return -1;
    out->priority = (uint16_t)be16(m + at);
    out->weight = (uint16_t)be16(m + at + 2u);
    out->port = (uint16_t)be16(m + at + 4u);
    at += 6u;
    if (take_name(m, end, &at, pointers, out->host) != 0 || at != end)
        return -1;
    return out->host[0] == '\0' || out->port != 0 ? 0 : -1;
}

int srv_parse_data(const uint8_t *p, size_t n, srv_rec *out) { return take_data(p, n, 0, n, 0, out); }

int srv_parse(const uint8_t *m, size_t n, srv_rec *out, int max)
{
    size_t at = 12;
    unsigned rcode, questions, answers;
    int got = 0;
    if (n < 12u || (m[2] & 0x80u) == 0)
        return -1;
    rcode = m[3] & 15u;
    if (rcode == 3u) /* no such name */
        return 0;
    if (rcode != 0)
        return -1;
    questions = be16(m + 4);
    answers = be16(m + 6);
    while (questions-- > 0) {
        if (take_name(m, n, &at, 1, NULL) != 0 || n - at < 4u)
            return -1;
        at += 4u;
    }
    while (answers-- > 0) {
        unsigned type, cls;
        size_t len;
        if (take_name(m, n, &at, 1, NULL) != 0 || n - at < 10u)
            return got > 0 ? got : -1; /* cut off: those before it count */
        type = be16(m + at);
        cls = be16(m + at + 2u);
        len = be16(m + at + 8u);
        at += 10u;
        if (len > n - at)
            return got > 0 ? got : -1;
        if (type == TYPE_SRV && cls == CLASS_IN && got < max && take_data(m, n, at, len, 1, &out[got]) == 0)
            got++;
        at += len;
    }
    return got;
}

void srv_order(srv_rec *r, int n, uint32_t (*rnd)(void *ud), void *ud)
{
    int i, j;
    for (i = 0; i < n; i++) {
        uint32_t sum = 0, at;
        unsigned best = 65536u;
        srv_rec x;
        for (j = i; j < n; j++)
            if (r[j].priority < best)
                best = r[j].priority;
        for (j = i; j < n; j++)
            if (r[j].priority == best)
                sum += (uint32_t)r[j].weight + 1u; /* so that a weight of 0 has a small chance, not none */
        at = rnd(ud) % sum;
        for (j = i; j < n; j++) {
            if (r[j].priority != best)
                continue;
            if (at <= r[j].weight)
                break;
            at -= (uint32_t)r[j].weight + 1u;
        }
        x = r[j];
        memmove(&r[i + 1], &r[i], (size_t)(j - i) * sizeof *r);
        r[i] = x;
    }
}

/* ---- asking --------------------------------------------------------------------------- */

#ifdef _WIN32

int srv_lookup(srv_rec *out, int max, const char *name)
{
    PDNS_RECORD all = NULL, p;
    DNS_STATUS st = DnsQuery_UTF8(name, DNS_TYPE_SRV, DNS_QUERY_STANDARD | DNS_QUERY_TREAT_AS_FQDN, NULL, &all, NULL);
    int n = 0;
    if (st == DNS_ERROR_RCODE_NAME_ERROR || st == DNS_INFO_NO_RECORDS)
        return 0;
    if (st != 0)
        return -1;
    for (p = all; p != NULL && n < max; p = p->pNext) {
        /* DnsQuery_UTF8 gives UTF-8 in these, whatever their type says. */
        const char *host = (const char *)(const void *)p->Data.SRV.pNameTarget;
        size_t len, i;
        if (p->wType != DNS_TYPE_SRV || p->Flags.S.Section != DnsSectionAnswer || host == NULL)
            continue;
        len = strlen(host);
        if (len > 0 && host[len - 1u] == '.')
            len--;
        for (i = 0; i < len; i++)
            if ((unsigned char)host[i] <= ' ' || (unsigned char)host[i] > '~')
                break;
        if (i < len || len > SRV_HOST_MAX || (len > 0 && p->Data.SRV.wPort == 0))
            continue;
        out[n].priority = p->Data.SRV.wPriority;
        out[n].weight = p->Data.SRV.wWeight;
        out[n].port = p->Data.SRV.wPort;
        memcpy(out[n].host, host, len);
        out[n].host[len] = '\0';
        n++;
    }
    DnsRecordListFree(all, DnsFreeRecordList);
    return n;
}

#elif defined(__APPLE__)

/* dns_sd.h, as far as it is in use. It is part of the C library here, answers
 * for every network and VPN there is, and may be used by any thread; res_query
 * is and does neither. */
typedef struct _DNSServiceRef_t *DNSServiceRef;
typedef void (*DNSServiceQueryRecordReply)(DNSServiceRef ref, uint32_t flags, uint32_t ifindex, int32_t error,
                                           const char *name, uint16_t type, uint16_t cls, uint16_t len,
                                           const void *data, uint32_t ttl, void *ud);
int32_t DNSServiceQueryRecord(DNSServiceRef *ref, uint32_t flags, uint32_t ifindex, const char *name, uint16_t type,
                              uint16_t cls, DNSServiceQueryRecordReply fn, void *ud);
int DNSServiceRefSockFD(DNSServiceRef ref);
int32_t DNSServiceProcessResult(DNSServiceRef ref);
void DNSServiceRefDeallocate(DNSServiceRef ref);

#define DNSSD_MORE_COMING 0x1u
#define DNSSD_ADD 0x2u
#define DNSSD_INTERMEDIATES 0x1000u /* say so when there is no such record, instead of waiting for one */
#define DNSSD_NO_SUCH_NAME (-65538)
#define DNSSD_NO_SUCH_RECORD (-65554)
#define LOOKUP_MS 8000

typedef struct {
    srv_rec *out;
    int n, max, done, failed;
} asked;

static void on_record(DNSServiceRef ref, uint32_t flags, uint32_t ifindex, int32_t error, const char *name, uint16_t type,
                      uint16_t cls, uint16_t len, const void *data, uint32_t ttl, void *ud)
{
    asked *q = ud;
    (void)ref;
    (void)ifindex;
    (void)name;
    (void)cls;
    (void)ttl;
    if (error != 0) {
        q->failed = error != DNSSD_NO_SUCH_RECORD && error != DNSSD_NO_SUCH_NAME;
        q->done = 1;
        return;
    }
    if ((flags & DNSSD_ADD) && type == TYPE_SRV && q->n < q->max && srv_parse_data(data, len, &q->out[q->n]) == 0)
        q->n++;
    if (type == TYPE_SRV && !(flags & DNSSD_MORE_COMING)) /* not what a CNAME says on the way */
        q->done = 1;
}

int srv_lookup(srv_rec *out, int max, const char *name)
{
    DNSServiceRef ref = NULL;
    asked q;
    long long until = loop_now_ms() + LOOKUP_MS, left;
    memset(&q, 0, sizeof q);
    q.out = out;
    q.max = max;
    if (DNSServiceQueryRecord(&ref, DNSSD_INTERMEDIATES, 0, name, TYPE_SRV, CLASS_IN, on_record, &q) != 0)
        return -1;
    while (!q.done && (left = until - loop_now_ms()) > 0) {
        struct pollfd p;
        p.fd = DNSServiceRefSockFD(ref);
        p.events = POLLIN;
        p.revents = 0;
        if (poll(&p, 1, (int)left) > 0 && DNSServiceProcessResult(ref) != 0)
            break;
    }
    DNSServiceRefDeallocate(ref);
    return q.n > 0 ? q.n : q.done && !q.failed ? 0 : -1;
}

#else

int srv_lookup(srv_rec *out, int max, const char *name)
{
    enum { ROOM = 8192 };
    uint8_t *m = calloc(1, ROOM);
    int n, got = -1;
    if (m == NULL)
        return -1;
    n = res_query(name, (int)CLASS_IN, (int)TYPE_SRV, m, ROOM);
    /* -1 as well when there is no such record; the reply is there then, and
     * says it. Without a reply it is all zeros, which is none. */
    got = srv_parse(m, n > 0 && n < ROOM ? (size_t)n : ROOM, out, max);
    free(m);
    return got;
}

#endif

/* ---- a server ---------------------------------------------------------------------------- */

/* Many clients ask at about the same time, never at the same microsecond:
 * enough to spread them, and nobody gains by guessing it. */
static uint32_t lot(void *ud)
{
    uint64_t *x = ud, z = (*x += 0x9e3779b97f4a7c15u);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9u;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebu;
    return (uint32_t)(z >> 32);
}

/* Whether a name may have SRV records: not those of the local network, where
 * nobody would say that there are none ("box", "box.local"). */
static int may_have_records(const char *host)
{
    size_t n = strlen(host), i;
    static const char local[] = ".local";
    if (strchr(host, '.') == NULL)
        return 0;
    for (i = 0; n >= sizeof local - 1u && i < sizeof local - 1u; i++) {
        char c = host[n - (sizeof local - 1u) + i];
        if ((c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c) != local[i])
            return 1;
    }
    return n < sizeof local - 1u;
}

static int add_all(const srv_source *src, udp_addr *a, int n, int max, const char *host, uint16_t port)
{
    udp_addr got[UDP_RESOLVE_MAX];
    int k = src->addresses(src->ud, got, UDP_RESOLVE_MAX, host, port), i, j;
    for (i = 0; i < k && n < max; i++) {
        for (j = 0; j < n; j++)
            if (a[j].family == got[i].family && a[j].port == got[i].port && memcmp(a[j].ip, got[i].ip, 16) == 0)
                break;
        if (j == n)
            a[n++] = got[i];
    }
    return n;
}

int srv_resolve_from(const srv_source *src, udp_addr *a, int max, const char *host, uint16_t port, uint16_t usual_port,
                     int *guess)
{
    char name[sizeof SRV_SERVICE + 1u + SRV_HOST_MAX];
    srv_rec r[SRV_MAX];
    udp_addr literal;
    uint64_t seed = (uint64_t)loop_now_us();
    size_t hn = strlen(host), sn = sizeof SRV_SERVICE - 1u;
    int may_guess = *guess, k = 0, i, n = 0;
    *guess = 0;
    if (port == 0 && (udp_addr_parse(&literal, host, 0) == 0 || !may_have_records(host)))
        port = usual_port;
    if (port != 0)
        return add_all(src, a, 0, max, host, port);
    if (hn + sn + 1u <= SRV_HOST_MAX) {
        memcpy(name, SRV_SERVICE ".", sn + 1u);
        memcpy(name + sn + 1u, host, hn + 1u);
        k = src->records(src->ud, r, SRV_MAX, name);
    }
    if (k < 0) {
        if (!may_guess)
            return 0;
        *guess = 1;
    }
    if (k <= 0)
        return add_all(src, a, 0, max, host, usual_port);
    srv_order(r, k, lot, &seed);
    for (i = 0; i < k && n < max; i++)
        if (r[i].host[0] != '\0')
            n = add_all(src, a, n, max, r[i].host, r[i].port);
    return n;
}

static int real_records(void *ud, srv_rec *out, int max, const char *name)
{
    (void)ud;
    return srv_lookup(out, max, name);
}

static int real_addresses(void *ud, udp_addr *a, int max, const char *host, uint16_t port)
{
    (void)ud;
    return udp_resolve_all(a, max, host, port);
}

int srv_resolve(udp_addr *a, int max, const char *host, uint16_t port, uint16_t usual_port, int *guess)
{
    static const srv_source real = {real_records, real_addresses, NULL};
    return srv_resolve_from(&real, a, max, host, port, usual_port, guess);
}

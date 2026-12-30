/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* SRV records: DNS replies, good and damaged, the order to try servers in,
 * and what a join link's host stands for. */
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "net/srv.h"

/* ---- replies ------------------------------------------------------------------ */

typedef struct {
    uint8_t p[2048];
    size_t n;
} msg;

static void u8(msg *m, unsigned v) { m->p[m->n++] = (uint8_t)v; }
static void u16(msg *m, unsigned v)
{
    u8(m, v >> 8);
    u8(m, v & 0xffu);
}

/* "a.b.c"; end: what follows, 0 or a pointer (0xc000 | where). */
static void name(msg *m, const char *z, unsigned end)
{
    while (*z) {
        size_t n = strcspn(z, ".");
        u8(m, (unsigned)n);
        memcpy(m->p + m->n, z, n);
        m->n += n;
        z += n + (z[n] == '.');
    }
    if (end)
        u16(m, end);
    else
        u8(m, 0);
}

static void head(msg *m, unsigned rcode, unsigned answers)
{
    memset(m, 0, sizeof *m);
    u16(m, 0x1234);
    u16(m, 0x8180u | rcode);
    u16(m, 1);
    u16(m, answers);
    u16(m, 0);
    u16(m, 0);
    name(m, "_openfsd._udp.example.org", 0); /* at 12; "example.org" at 12 + 14 = 26 */
    u16(m, 33);
    u16(m, 1);
}

static void srv(msg *m, unsigned prio, unsigned weight, unsigned port, const char *host, unsigned end)
{
    size_t len;
    u16(m, 0xc00c);
    u16(m, 33);
    u16(m, 1);
    u16(m, 0);
    u16(m, 300);
    len = m->n;
    u16(m, 0);
    u16(m, prio);
    u16(m, weight);
    u16(m, port);
    name(m, host, end);
    m->p[len] = (uint8_t)((m->n - len - 2u) >> 8);
    m->p[len + 1u] = (uint8_t)(m->n - len - 2u);
}

static void test_replies(void)
{
    msg m;
    srv_rec r[SRV_MAX];
    size_t cut, i;
    char longest[300];
    T_CASE("srv: a reply with records");
    head(&m, 0, 4);
    srv(&m, 10, 5, 7000, "fsd1.example.net", 0);
    /* a CNAME on the way counts for nothing */
    u16(&m, 0xc00c);
    u16(&m, 5);
    u16(&m, 1);
    u16(&m, 0);
    u16(&m, 300);
    u16(&m, 2);
    u16(&m, 0xc01a);
    srv(&m, 20, 0, 6810, "fsd2", 0xc01a);
    srv(&m, 0, 0, 1, "", 0);
    T_EQ_INT(srv_parse(m.p, m.n, r, SRV_MAX), 3);
    T_ASSERT(r[0].priority == 10 && r[0].weight == 5 && r[0].port == 7000);
    T_EQ_STR(r[0].host, "fsd1.example.net");
    T_ASSERT(r[1].priority == 20 && r[1].weight == 0 && r[1].port == 6810);
    T_EQ_STR(r[1].host, "fsd2.example.org");
    T_EQ_STR(r[2].host, "");
    T_EQ_INT(srv_parse(m.p, m.n, r, 1), 1);

    T_CASE("srv: one cut off anywhere is not read past its end");
    for (cut = 0; cut < m.n; cut++) {
        uint8_t *p = malloc(cut + 1u); /* the sanitizer sees a byte too many */
        T_ASSERT(p != NULL);
        memcpy(p, m.p, cut);
        T_ASSERT(srv_parse(p, cut, r, SRV_MAX) <= 3);
        free(p);
    }
    for (i = 0; i < 20000; i++) { /* and neither is a damaged one */
        msg d = m;
        size_t k, hits = 1u + (size_t)(rand() % 4);
        for (k = 0; k < hits; k++)
            d.p[2u + (size_t)rand() % (d.n - 2u)] = (uint8_t)rand();
        T_ASSERT(srv_parse(d.p, d.n, r, SRV_MAX) <= SRV_MAX);
    }

    T_CASE("srv: no records, and no answer");
    head(&m, 0, 0);
    T_EQ_INT(srv_parse(m.p, m.n, r, SRV_MAX), 0);
    head(&m, 3, 0); /* no such name */
    T_EQ_INT(srv_parse(m.p, m.n, r, SRV_MAX), 0);
    head(&m, 2, 0); /* the name server could not say */
    T_EQ_INT(srv_parse(m.p, m.n, r, SRV_MAX), -1);
    memset(&m, 0, sizeof m); /* nothing came */
    T_EQ_INT(srv_parse(m.p, sizeof m.p, r, SRV_MAX), -1);
    head(&m, 0, 0);
    m.p[2] = 0x01; /* a question */
    T_EQ_INT(srv_parse(m.p, m.n, r, SRV_MAX), -1);

    T_CASE("srv: names that go in circles, on, or have odd characters are left out");
    head(&m, 0, 1);
    srv(&m, 1, 1, 1, "a", 0xc000u | (unsigned)(m.n + 18u)); /* to itself */
    T_EQ_INT(srv_parse(m.p, m.n, r, SRV_MAX), 0);
    head(&m, 0, 2);
    srv(&m, 1, 1, 1, "a b.example.org", 0);
    srv(&m, 1, 1, 0, "x.example.org", 0); /* port 0 */
    T_EQ_INT(srv_parse(m.p, m.n, r, SRV_MAX), 0);
    for (i = 0; i < 4u * 64u; i++)
        longest[i] = i % 64u == 63u ? '.' : 'x';
    longest[253] = '\0';
    head(&m, 0, 1);
    srv(&m, 1, 1, 1, longest, 0);
    T_EQ_INT(srv_parse(m.p, m.n, r, SRV_MAX), 1);
    T_EQ_STR(r[0].host, longest);
    longest[253] = 'x';
    longest[254] = '\0';
    head(&m, 0, 1);
    srv(&m, 1, 1, 1, longest, 0);
    T_EQ_INT(srv_parse(m.p, m.n, r, SRV_MAX), 0);

    T_CASE("srv: the data alone");
    memset(&m, 0, sizeof m);
    u16(&m, 1);
    u16(&m, 2);
    u16(&m, 3);
    name(&m, "a.b", 0);
    T_EQ_INT(srv_parse_data(m.p, m.n, &r[0]), 0);
    T_ASSERT(r[0].priority == 1 && r[0].weight == 2 && r[0].port == 3 && strcmp(r[0].host, "a.b") == 0);
    T_EQ_INT(srv_parse_data(m.p, m.n - 1u, &r[0]), -1);
    T_EQ_INT(srv_parse_data(m.p, m.n + 1u, &r[0]), -1); /* something after it */
    T_EQ_INT(srv_parse_data(m.p, 6, &r[0]), -1);
    m.n = 6;
    u16(&m, 0xc000);
    T_EQ_INT(srv_parse_data(m.p, m.n, &r[0]), -1); /* a pointer, to nowhere */
}

/* ---- the order ------------------------------------------------------------------ */

static uint32_t next_rnd(void *ud)
{
    uint32_t *x = ud;
    *x = *x * 1664525u + 1013904223u;
    return *x >> 8;
}

static void test_order(void)
{
    static const srv_rec all[4] = {{20, 9, 4, "d"}, {10, 1, 1, "a"}, {10, 7, 2, "b"}, {10, 0, 3, "c"}};
    int first[5] = {0}, i;
    uint32_t seed = 1;
    T_CASE("srv: the lowest priority first, among equals by weight");
    for (i = 0; i < 11000; i++) {
        srv_rec r[4];
        memcpy(r, all, sizeof r);
        srv_order(r, 4, next_rnd, &seed);
        T_ASSERT(r[3].port == 4 && r[0].port + r[1].port + r[2].port == 6);
        first[r[0].port]++;
    }
    /* 2 : 8 : 1 */
    T_ASSERT(first[1] > 1700 && first[1] < 2300);
    T_ASSERT(first[2] > 7600 && first[2] < 8400);
    T_ASSERT(first[3] > 750 && first[3] < 1250);
}

/* ---- a server's addresses -------------------------------------------------------- */

typedef struct {
    int nrec; /* -1: no answer */
    srv_rec rec[4];
    int asked_records, asked_addresses;
    char asked[300];
} world;

static int w_records(void *ud, srv_rec *out, int max, const char *n)
{
    world *w = ud;
    int i;
    w->asked_records++;
    memcpy(w->asked, n, strlen(n) + 1u);
    for (i = 0; i < w->nrec && i < max; i++)
        out[i] = w->rec[i];
    return w->nrec;
}

/* "v4-7" is 10.0.0.7, "v6-7" 2001:db8::7, "both-7" both, "none" nothing. */
static int w_addresses(void *ud, udp_addr *a, int max, const char *host, uint16_t port)
{
    world *w = ud;
    const char *d = strchr(host, '-');
    char z[32];
    int n = 0;
    w->asked_addresses++;
    if (udp_addr_parse(a, host, port) == 0)
        return 1;
    if (d == NULL)
        return 0;
    if (host[0] == 'b' || host[1] == '4') {
        memcpy(z, "10.0.0.", 7);
        z[7] = d[1];
        z[8] = '\0';
        n += udp_addr_parse(&a[n], z, port) == 0;
    }
    if ((host[0] == 'b' || host[1] == '6') && n < max) {
        memcpy(z, "2001:db8::", 10);
        z[10] = d[1];
        z[11] = '\0';
        n += udp_addr_parse(&a[n], z, port) == 0;
    }
    return n;
}

static const char *say(world *w, const char *host, uint16_t port, int *guess)
{
    static char out[400];
    srv_source src;
    udp_addr a[4];
    int n, i;
    src.records = w_records;
    src.addresses = w_addresses;
    src.ud = w;
    w->asked_records = w->asked_addresses = 0;
    n = srv_resolve_from(&src, a, 4, host, port, 6810, guess);
    out[0] = '\0';
    for (i = 0; i < n; i++) {
        size_t at = strlen(out);
        if (i > 0)
            out[at++] = ' ';
        udp_addr_format(&a[i], out + at, sizeof out - at);
    }
    return out;
}

static void rec(world *w, uint16_t prio, uint16_t port, const char *host)
{
    srv_rec *r = &w->rec[w->nrec++];
    r->priority = prio;
    r->weight = 0;
    r->port = port;
    memcpy(r->host, host, strlen(host) + 1u);
}

static void test_resolve(void)
{
    world w;
    int g = 1, i;
    char big[300];
    memset(&w, 0, sizeof w);
    T_CASE("srv: a port in the link: the host, and nothing else is asked");
    T_EQ_STR(say(&w, "both-1.example", 7000, &g), "10.0.0.1:7000 [2001:db8::1]:7000");
    T_ASSERT(w.asked_records == 0 && g == 0);
    T_CASE("srv: an address, and a name of the local network, have no records");
    T_EQ_STR(say(&w, "10.1.2.3", 0, &g), "10.1.2.3:6810");
    T_EQ_STR(say(&w, "2001:db8::9", 0, &g), "[2001:db8::9]:6810");
    T_EQ_STR(say(&w, "v4-1", 0, &g), "10.0.0.1:6810");
    T_EQ_STR(say(&w, "v4-1.LOCAL", 0, &g), "10.0.0.1:6810");
    T_ASSERT(w.asked_records == 0);
    (void)say(&w, "v4-1.vocal", 0, &g);
    T_EQ_INT(w.asked_records, 1);
    T_CASE("srv: no records: the host at the usual port");
    T_EQ_STR(say(&w, "v4-1.example", 0, &g), "10.0.0.1:6810");
    T_EQ_STR(w.asked, "_openfsd._udp.v4-1.example");
    T_EQ_INT(g, 0);
    T_CASE("srv: hosts and ports of the records, in their order, each once");
    rec(&w, 20, 7002, "v4-2.example");
    rec(&w, 10, 7001, "both-1.example");
    rec(&w, 30, 7001, "v4-1.example");
    T_EQ_STR(say(&w, "v4-9.example", 0, &g), "10.0.0.1:7001 [2001:db8::1]:7001 10.0.0.2:7002");
    rec(&w, 15, 7003, "both-3.example");
    T_EQ_STR(say(&w, "v4-9.example", 0, &g), "10.0.0.1:7001 [2001:db8::1]:7001 10.0.0.3:7003 [2001:db8::3]:7003");
    T_CASE("srv: a host of theirs without an address is passed over");
    w.nrec = 0;
    rec(&w, 1, 7000, "none");
    rec(&w, 2, 7000, "v6-2.example");
    T_EQ_STR(say(&w, "v4-9.example", 0, &g), "[2001:db8::2]:7000");
    T_CASE("srv: a name that says there is no such service has no server");
    w.nrec = 0;
    rec(&w, 0, 0, "");
    T_EQ_STR(say(&w, "v4-9.example", 0, &g), "");
    T_EQ_INT(w.asked_addresses, 0);
    T_CASE("srv: nobody can say: a guess, if that will do");
    w.nrec = -1;
    g = 1;
    T_EQ_STR(say(&w, "v4-9.example", 0, &g), "10.0.0.9:6810");
    T_EQ_INT(g, 1);
    g = 0;
    T_EQ_STR(say(&w, "v4-9.example", 0, &g), "");
    T_EQ_INT(g, 0);
    T_CASE("srv: a host too long to ask for");
    w.nrec = 0;
    for (i = 0; i < 253; i++)
        big[i] = i % 50 == 49 ? '.' : 'x';
    big[253] = '\0';
    T_EQ_STR(say(&w, big, 0, &g), "");
    T_EQ_INT(w.asked_records, 0);
}

void suite_srv(void)
{
    test_replies();
    test_order();
    test_resolve();
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What an address may ask for (net/ipbudget.h). */
#include <stdio.h>

#include "harness.h"
#include "suites.h"

#include "net/ipbudget.h"
#include "net/ipcount.h"
#include "net/sock.h"

static uint64_t net_of(const char *ip)
{
    uint64_t n;
    (void)sock_ip_net(ip, &n);
    return n;
}

static int take(ipbudget *b, uint64_t net, unsigned cost, long long now)
{
    if (ipbudget_wait_ms(b, net, cost, now) != 0)
        return 0;
    ipbudget_take(b, net, cost, now);
    return 1;
}

static void test_addresses(void)
{
    uint64_t n = 1;
    T_CASE("ipbudget: an address as a number: IPv4 itself, IPv6 its /64, and the /48 of that");
    T_EQ_INT(sock_ip_net("203.0.113.9", &n), 0);
    T_ASSERT(n != 0 && n == net_of("::ffff:203.0.113.9"));
    T_ASSERT(n != net_of("203.0.113.10"));
    T_EQ_INT(sock_ip_net("2001:db8:1:2::9", &n), 1);
    T_ASSERT(n == net_of("2001:db8:1:2:ffff::1"));
    T_ASSERT(n != net_of("2001:db8:1:3::9"));
    T_ASSERT(SOCK_NET_48(n) == SOCK_NET_48(net_of("2001:db8:1:ffff::1")));
    T_ASSERT(SOCK_NET_48(n) != SOCK_NET_48(net_of("2001:db8:2:2::9")));
    T_EQ_INT(sock_ip_net("unknown", &n), -1);
    T_ASSERT(n == 0);
    T_EQ_INT(sock_ip_net("", &n), -1);
}

static void test_bucket(void)
{
    ipbudget b;
    uint64_t a = net_of("192.0.2.1"), other = net_of("192.0.2.2");
    int i;
    T_CASE("ipbudget: a burst, then as much as comes back, and everybody has their own");
    ipbudget_init(&b, 10, 100, 1024, 1);
    for (i = 0; i < 100; i++)
        T_ASSERT(take(&b, a, 1, 1000));
    T_EQ_INT(ipbudget_wait_ms(&b, a, 1, 1000), 100);
    T_EQ_INT(ipbudget_wait_ms(&b, a, 5, 1000), 500);
    T_EQ_INT(ipbudget_wait_ms(&b, other, 100, 1000), 0);
    T_ASSERT(!take(&b, a, 1, 1099)); /* and asking costs nothing */
    T_ASSERT(take(&b, a, 1, 1100));
    T_ASSERT(!take(&b, a, 1, 1100));
    T_ASSERT(take(&b, a, 100, 1100 + 10000));

    T_CASE("ipbudget: more than fits in the bucket needs a full one, and is paid back");
    T_EQ_INT(ipbudget_wait_ms(&b, a, 500, 11100), 10000);
    T_ASSERT(take(&b, a, 500, 21100));
    T_EQ_INT(ipbudget_wait_ms(&b, a, 1, 21100), 40100);

    T_CASE("ipbudget: the table goes when all buckets are full again");
    ipbudget_trim(&b, 71099);
    T_ASSERT(b.slots != NULL);
    ipbudget_trim(&b, 71100);
    T_ASSERT(b.slots == NULL && b.cap == 0);
    T_ASSERT(take(&b, a, 100, 71100));
    ipbudget_free(&b);
}

static void test_many(void)
{
    enum { MAX = 1024 };
    ipbudget b;
    uint64_t victim = net_of("192.0.2.1");
    long long i;
    size_t most = 0;
    int refused = 0, spent;
    T_CASE("ipbudget: more addresses than fit: bounded, newcomers have a full bucket, who asked for most is remembered");
    ipbudget_init(&b, 1, 100, MAX, 0x1234567);
    for (spent = 0; take(&b, victim, 10, 5); spent += 10)
        ;
    T_EQ_INT(spent, 100);
    for (i = 0; i < 20 * MAX; i++) {
        refused += !take(&b, 0x20010db800000000u + (uint64_t)i, 5, 5);
        if (b.cap > most)
            most = b.cap;
        if (b.n > MAX)
            refused = 1000000;
    }
    T_EQ_INT(refused, 0);
    T_EQ_INT(most, 2 * MAX);
    T_ASSERT(!take(&b, victim, 1, 5));

    T_CASE("ipbudget: afterwards the table is small again");
    T_ASSERT(take(&b, victim, 1, 200000));
    for (i = 0; i < MAX; i++)
        T_ASSERT(take(&b, 0x20020db800000000u + (uint64_t)i, 1, 300000 + i * 2000));
    T_ASSERT(b.cap <= 256 || b.n < MAX);
    ipbudget_trim(&b, 100000000);
    T_ASSERT(b.slots == NULL);
}

static ipcount_who *join(ipcount *t, const char *ip)
{
    uint64_t n;
    int v6 = sock_ip_net(ip, &n) == 1;
    return ipcount_join(t, n, v6);
}

static void test_count(void)
{
    enum { N = 1000 };
    static ipcount t;
    static ipcount_who *all[N];
    ipcount_who *a, *b, *c, *d;
    char ip[64];
    size_t i, left = 0;
    T_CASE("ipcount: IPv4 for itself, IPv6 for its /64 and once more for the /48");
    a = join(&t, "192.0.2.1");
    b = join(&t, "::ffff:192.0.2.1");
    T_ASSERT(a != NULL && a == b && a->site == a);
    T_EQ_INT(a->n, 2);
    c = join(&t, "2001:db8:5:0::1"); /* its number is that of its /48 too */
    d = join(&t, "2001:db8:5:0::2");
    b = join(&t, "2001:db8:5:1::1");
    T_ASSERT(c == d && b != c && b->site == c->site && c->site != c);
    T_EQ_INT(c->n, 2);
    T_EQ_INT(b->n, 1);
    T_EQ_INT(c->site->n, 3);

    T_CASE("ipcount: who has more: the /48s first, then the addresses");
    T_ASSERT(ipcount_cmp(c, a, 0) > 0 && ipcount_cmp(a, c, 0) < 0);
    T_ASSERT(ipcount_cmp(b, a, 0) > 0); /* 1 of the 3 */
    T_ASSERT(ipcount_cmp(b, c, 0) < 0);
    T_EQ_INT(ipcount_cmp(c, d, 0), 0);
    a->sum = 10;
    T_ASSERT(ipcount_cmp(a, c, 1) > 0);

    T_CASE("ipcount: an entry goes with the last one in it");
    ipcount_leave(&t, c);
    T_EQ_INT(b->site->n, 2);
    ipcount_leave(&t, d);
    ipcount_leave(&t, b);
    ipcount_leave(&t, a);
    T_EQ_INT(a->n, 1);
    ipcount_leave(&t, a);
    ipcount_leave(&t, NULL);
    for (i = 0; i < N; i++) {
        snprintf(ip, sizeof ip, "2001:db8:%u:%u::1", (unsigned)(i % 7), (unsigned)i);
        all[i] = join(&t, ip);
        T_ASSERT(all[i] != NULL && all[i]->n == 1);
    }
    for (i = 0; i < N; i++)
        ipcount_leave(&t, all[i]);
    for (i = 0; i < IPCOUNT_BUCKETS; i++)
        left += t.b[i] != NULL;
    T_EQ_INT(left, 0);
}

void suite_ipbudget(void)
{
    test_count();
    test_addresses();
    test_bucket();
    test_many();
}

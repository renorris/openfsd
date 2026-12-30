/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* How many of something each address has now (connections, live streams), for
 * limits and for the question who gives one up when there are no more. IPv6
 * counts twice: for the /64 (sock_ip_net), which is one address, and for the
 * /48 it is in, because one customer of a provider may have all 65,536 /64s of
 * a /48.
 *
 * An entry lives as long as somebody is in it. One thread at a time. */
#ifndef OPENFSD_NET_IPCOUNT_H
#define OPENFSD_NET_IPCOUNT_H

#include <stddef.h>
#include <stdint.h>

#define IPCOUNT_BUCKETS 256u

typedef struct ipcount_who ipcount_who;
struct ipcount_who {
    uint64_t net;
    ipcount_who *site; /* its /48; itself for IPv4, and for a /48 */
    size_t n;
    size_t sum;        /* for the caller: what the ones in it add up to */
    int is_site;
    ipcount_who *next;
};

typedef struct {
    ipcount_who *b[IPCOUNT_BUCKETS];
} ipcount; /* all zero: nobody */

/* One more of net (v6: sock_ip_net said 1). NULL: no memory, and none more. */
ipcount_who *ipcount_join(ipcount *t, uint64_t net, int v6);
/* One fewer. who may be gone afterwards. NULL is allowed. */
void ipcount_leave(ipcount *t, ipcount_who *who);
/* Who has more, a or b? Two of one /48 are compared by themselves, all others by
 * their /48s. > 0: a. by_sum: by what they add up to, and not by how many they
 * are. The one with the most of all is found by going over everybody once and
 * changing to whoever has more. */
int ipcount_cmp(const ipcount_who *a, const ipcount_who *b, int by_sum);

#endif

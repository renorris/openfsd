/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "net/ipcount.h"

#include <stdlib.h>

#include "net/sock.h"

static ipcount_who **bucket(ipcount *t, uint64_t net)
{
    return &t->b[(net * 0x9e3779b97f4a7c15u) >> 56 & (IPCOUNT_BUCKETS - 1u)];
}

static ipcount_who *find(ipcount *t, uint64_t net, int is_site)
{
    ipcount_who *w;
    for (w = *bucket(t, net); w != NULL; w = w->next)
        if (w->net == net && w->is_site == is_site)
            return w;
    return NULL;
}

static ipcount_who *add(ipcount *t, uint64_t net, int is_site)
{
    ipcount_who *w = calloc(1, sizeof *w), **b = bucket(t, net);
    if (w == NULL)
        return NULL;
    w->net = net;
    w->is_site = is_site;
    w->site = w;
    w->next = *b;
    *b = w;
    return w;
}

static void drop_empty(ipcount *t, ipcount_who *w)
{
    ipcount_who **pp = bucket(t, w->net);
    if (w->n > 0)
        return;
    while (*pp != w)
        pp = &(*pp)->next;
    *pp = w->next;
    free(w);
}

ipcount_who *ipcount_join(ipcount *t, uint64_t net, int v6)
{
    ipcount_who *w = find(t, net, 0), *site;
    if (w == NULL) {
        w = add(t, net, 0);
        if (w == NULL)
            return NULL;
        if (v6) {
            site = find(t, SOCK_NET_48(net), 1);
            if (site == NULL)
                site = add(t, SOCK_NET_48(net), 1);
            if (site == NULL) {
                drop_empty(t, w);
                return NULL;
            }
            w->site = site;
        }
    }
    w->n++;
    if (w->site != w)
        w->site->n++;
    return w;
}

void ipcount_leave(ipcount *t, ipcount_who *who)
{
    ipcount_who *site;
    if (who == NULL)
        return;
    site = who->site;
    who->n--;
    if (site != who) {
        site->n--;
        drop_empty(t, site);
    }
    drop_empty(t, who);
}

static int cmp(const ipcount_who *a, const ipcount_who *b, int by_sum)
{
    size_t x = by_sum ? a->sum : a->n, y = by_sum ? b->sum : b->n;
    return (x > y) - (x < y);
}

int ipcount_cmp(const ipcount_who *a, const ipcount_who *b, int by_sum)
{
    return a->site == b->site ? cmp(a, b, by_sum) : cmp(a->site, b->site, by_sum);
}

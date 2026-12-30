/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* How much each address may ask for: a token bucket for each network
 * (sock_ip_net). Nothing runs by itself: what an address has left follows from
 * the time that has passed when it asks.
 *
 * A bucket that is full again is the same as none, so only those that asked
 * lately take room. The table starts empty and holds at most max of them. When
 * so many addresses ask at the same time that it is full, those that have the
 * most left are forgotten first (they gain the least by it), and a newcomer
 * always gets a full bucket: many attackers never cost anybody else theirs.
 *
 * One thread at a time. */
#ifndef OPENFSD_NET_IPBUDGET_H
#define OPENFSD_NET_IPBUDGET_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint64_t net;
    long long full_us; /* the bucket is full again then; 0: never used */
} ipbudget_slot;

typedef struct {
    long long unit_us, burst_us; /* the time one unit takes to come back, and a whole bucket */
    size_t max;
    uint64_t seed;
    ipbudget_slot *slots;        /* NULL: all are full */
    size_t cap, n;               /* n: used at any time since the last clean-up */
    long long all_full_us;
} ipbudget;

/* per_s units come back in a second (1 to 1000000), at most burst are saved.
 * seed: random, so that nobody can choose addresses that share a place. */
void ipbudget_init(ipbudget *b, unsigned per_s, unsigned burst, size_t max, uint64_t seed);
void ipbudget_free(ipbudget *b);
/* 0 if net may have cost units now, or in how many ms it may (1 or more). A
 * cost above the whole burst is possible with a full bucket. Takes nothing. */
long long ipbudget_wait_ms(const ipbudget *b, uint64_t net, unsigned cost, long long now_ms);
/* Take them, also if there are too few: the next one waits for longer. */
void ipbudget_take(ipbudget *b, uint64_t net, unsigned cost, long long now_ms);
/* Gives the table back once all buckets are full. Cheap; call it now and then. */
void ipbudget_trim(ipbudget *b, long long now_ms);

#endif

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "net/ipbudget.h"

#include <stdlib.h>
#include <string.h>

#define MIN_CAP 64u
#define STEPS 64 /* how exactly rebuild() looks at what is left in a bucket */

void ipbudget_init(ipbudget *b, unsigned per_s, unsigned burst, size_t max, uint64_t seed)
{
    memset(b, 0, sizeof *b);
    b->unit_us = 1000000 / (long long)per_s;
    b->burst_us = b->unit_us * (long long)burst;
    b->max = max;
    b->seed = seed;
}

void ipbudget_free(ipbudget *b)
{
    free(b->slots);
    b->slots = NULL;
    b->cap = b->n = 0;
}

static size_t place(const ipbudget *b, uint64_t net)
{
    uint64_t x = net ^ b->seed;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9u;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebu;
    return (size_t)(x ^ (x >> 31)) & (b->cap - 1u);
}

static const ipbudget_slot *find(const ipbudget *b, uint64_t net)
{
    size_t i;
    if (b->slots == NULL)
        return NULL;
    /* At most half of the places are ever used, so there is an end. */
    for (i = place(b, net); b->slots[i].full_us != 0; i = (i + 1u) & (b->cap - 1u))
        if (b->slots[i].net == net)
            return &b->slots[i];
    return NULL;
}

long long ipbudget_wait_ms(const ipbudget *b, uint64_t net, unsigned cost, long long now_ms)
{
    const ipbudget_slot *s = find(b, net);
    long long owed = s != NULL ? s->full_us - now_ms * 1000 : 0, over;
    if (owed <= 0)
        return 0;
    over = owed + (long long)cost * b->unit_us - b->burst_us;
    if (over > owed)
        over = owed; /* more than fits: when it is full */
    return over <= 0 ? 0 : (over + 999) / 1000;
}

/* Which of STEPS parts of the bucket is gone; -1: it is full. */
static int gone(const ipbudget *b, const ipbudget_slot *s, long long now_us)
{
    long long owed = s->full_us - now_us, step;
    if (s->full_us == 0 || owed <= 0)
        return -1;
    step = owed * STEPS / (b->burst_us + 1);
    return step >= STEPS ? STEPS - 1 : (int)step;
}

/* Leaves out the full ones, and near the bound at least a quarter of the bound
 * besides. The new table is at most a quarter used, or as large as it may get
 * with room for a quarter of the bound: the next time is far away. 0, or -1:
 * no memory, and nothing changed. */
static int rebuild(ipbudget *b, long long now_us)
{
    size_t left[STEPS] = {0}, live = 0, out = 0, cap = MIN_CAP, old_cap = b->cap, i;
    ipbudget_slot *old = b->slots, *slots;
    int from = 0;
    for (i = 0; i < old_cap; i++) {
        int g = gone(b, &old[i], now_us);
        if (g >= 0) {
            left[g]++;
            live++;
        }
    }
    if (live > b->max - b->max / 4u)
        while (from < STEPS && out < b->max / 4u)
            out += left[from++];
    live -= out;
    while (cap < 2u * b->max && cap < 4u * (live + 1u))
        cap *= 2u;
    slots = calloc(cap, sizeof *slots);
    if (slots == NULL)
        return -1;
    b->slots = slots;
    b->cap = cap;
    b->n = 0;
    for (i = 0; i < old_cap; i++) {
        size_t at;
        if (gone(b, &old[i], now_us) < from)
            continue;
        for (at = place(b, old[i].net); slots[at].full_us != 0; at = (at + 1u) & (cap - 1u))
            ;
        slots[at] = old[i];
        b->n++;
    }
    free(old);
    return 0;
}

void ipbudget_take(ipbudget *b, uint64_t net, unsigned cost, long long now_ms)
{
    long long now_us = now_ms * 1000, more = (long long)cost * b->unit_us;
    ipbudget_slot *s = NULL;
    size_t i;
    if (more == 0)
        return;
    if (b->slots != NULL) {
        /* Its own place, or the first of a bucket that is full again. */
        for (i = place(b, net); b->slots[i].full_us != 0; i = (i + 1u) & (b->cap - 1u)) {
            if (b->slots[i].net == net) {
                s = &b->slots[i];
                break;
            }
            if (s == NULL && b->slots[i].full_us <= now_us)
                s = &b->slots[i];
        }
    }
    if (s == NULL) {
        if ((b->slots == NULL || 2u * (b->n + 1u) > b->cap) && rebuild(b, now_us) != 0)
            return; /* no memory: nobody is refused for that */
        for (i = place(b, net); b->slots[i].full_us != 0; i = (i + 1u) & (b->cap - 1u))
            ;
        s = &b->slots[i];
        b->n++;
    }
    if (s->net != net || s->full_us < now_us)
        s->full_us = now_us;
    s->net = net;
    s->full_us += more;
    if (s->full_us > b->all_full_us)
        b->all_full_us = s->full_us;
}

void ipbudget_trim(ipbudget *b, long long now_ms)
{
    if (b->slots != NULL && b->all_full_us <= now_ms * 1000)
        ipbudget_free(b);
}

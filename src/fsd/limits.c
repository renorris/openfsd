/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Per-address connection counts. Loop thread only.
 *
 * Entries live while the address has connections; addr_sweep frees the rest.
 * The table is bounded: when it is full, an idle entry is recycled. (How often
 * an address may try a password is net/pwguard.h's.)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fsd/internal.h"
#include "net/sock.h"

#define ADDR_BUCKETS 1024u

struct addr_table {
    addr_ent *b[ADDR_BUCKETS];
    size_t n, max;
};

addr_table *addr_table_new(size_t max_entries)
{
    addr_table *t = calloc(1, sizeof *t);
    if (t)
        t->max = max_entries ? max_entries : 1;
    return t;
}

void addr_table_free(addr_table *t)
{
    size_t i;
    if (t == NULL)
        return;
    for (i = 0; i < ADDR_BUCKETS; i++) {
        addr_ent *e = t->b[i], *next;
        for (; e; e = next) {
            next = e->next;
            free(e);
        }
    }
    free(t);
}

void addr_key(const char *ip, char out[ADDR_KEY_MAX])
{
    /* One rule for FSD and HTTP: IPv4 as is (IPv4-mapped IPv6 unwrapped),
     * IPv6 grouped by /64. */
    sock_ip_group(ip, out, ADDR_KEY_MAX);
}

int addr_site(const char *ip, char out[ADDR_KEY_MAX])
{
    uint64_t net;
    if (sock_ip_net(ip, &net) != 1)
        return -1;
    /* Not an address, so addr_key leaves it as it is. */
    snprintf(out, ADDR_KEY_MAX, "%x:%x:%x::/48", (unsigned)(net >> 48), (unsigned)(net >> 32 & 0xffffu),
             (unsigned)(net >> 16 & 0xffffu));
    return 0;
}

static unsigned key_hash(const char *k)
{
    uint32_t h = 2166136261u;
    for (; *k; k++)
        h = (h ^ (unsigned char)*k) * 16777619u;
    return (unsigned)(h % ADDR_BUCKETS);
}

static int idle(const addr_ent *e) { return e->conns == 0; }

static void unlink_ent(addr_table *t, addr_ent **pp)
{
    addr_ent *e = *pp;
    *pp = e->next;
    free(e);
    t->n--;
}

/* Recycle one idle entry to make room. 0 if one was freed. */
static int evict_one(addr_table *t)
{
    size_t i;
    for (i = 0; i < ADDR_BUCKETS; i++) {
        addr_ent **pp;
        for (pp = &t->b[i]; *pp; pp = &(*pp)->next) {
            if (idle(*pp)) {
                unlink_ent(t, pp);
                return 0;
            }
        }
    }
    return -1;
}

addr_ent *addr_lookup(addr_table *t, const char *ip)
{
    char key[ADDR_KEY_MAX];
    unsigned h;
    addr_ent *e;
    addr_key(ip, key);
    h = key_hash(key);
    for (e = t->b[h]; e; e = e->next)
        if (strcmp(e->key, key) == 0)
            return e;
    if (t->n >= t->max && evict_one(t) != 0)
        return NULL;
    e = calloc(1, sizeof *e);
    if (e == NULL)
        return NULL;
    memcpy(e->key, key, sizeof key);
    e->next = t->b[h];
    t->b[h] = e;
    t->n++;
    return e;
}

void addr_sweep(addr_table *t)
{
    size_t i;
    for (i = 0; i < ADDR_BUCKETS; i++) {
        addr_ent **pp = &t->b[i];
        while (*pp) {
            if (idle(*pp))
                unlink_ent(t, pp);
            else
                pp = &(*pp)->next;
        }
    }
}

/* ---- lines that go to many people ------------------------------------------- */

/* Text: as v2 has it (src/v2srv/route.c); nobody types 20 lines a second. The
 * other kind is about twenty times what a client sends, and the burst is what
 * a client that hung for three minutes sends at once. over: a client is cut
 * off when so many lines more were dropped than the time since forgives (at
 * per_s). */
static const struct {
    double per_s, burst, over;
} fan_limits[FAN_KINDS] = {{20.0, 100.0, 600.0}, {100.0, 1000.0, 1000.0}};

void fan_init(fan_bucket b[FAN_KINDS], long long now_ms)
{
    int k;
    for (k = 0; k < FAN_KINDS; k++) {
        b[k].tokens = fan_limits[k].burst;
        b[k].over = 0;
        b[k].ms = now_ms;
    }
}

/* The bucket a line takes from; -1: it goes to one person, or to nobody. */
static int fan_kind(const fsd_packet *p)
{
    slice to = fsd_field(p, 1);
    int many = to.n > 0 && (to.p[0] == '@' || to.p[0] == '*'); /* no callsign begins like that */
    switch (p->type) {
    case FSD_TEXT_MESSAGE: return FAN_TEXT;
    case FSD_CLIENT_QUERY:
    case FSD_CLIENT_RESPONSE:
    case FSD_PRO_CONTROLLER: return many ? FAN_OTHER : -1;
    case FSD_PILOT_POSITION:
    case FSD_FAST_POSITION:
    case FSD_SLOW_POSITION:
    case FSD_STOPPED_POSITION:
    case FSD_ATC_POSITION:
    case FSD_SECONDARY_VIS:
    case FSD_FLIGHT_PLAN:
    case FSD_FP_AMENDMENT: return FAN_OTHER;
    default: return -1;
    }
}

fan_verdict fan_take(fan_bucket b[FAN_KINDS], const fsd_packet *p, long long now_ms, int *kind)
{
    int k = fan_kind(p);
    double back;
    *kind = k;
    if (k < 0)
        return FAN_OK;
    b += k;
    if (now_ms > b->ms) {
        back = (double)(now_ms - b->ms) * fan_limits[k].per_s / 1000.0;
        b->tokens = b->tokens + back < fan_limits[k].burst ? b->tokens + back : fan_limits[k].burst;
        b->over = b->over > back ? b->over - back : 0;
        b->ms = now_ms;
    }
    if (b->tokens >= 1.0) {
        b->tokens -= 1.0;
        return FAN_OK;
    }
    b->over += 1.0;
    return b->over > fan_limits[k].over ? FAN_CUT : FAN_DROP;
}

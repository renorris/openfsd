/* Per-address connection counts and login token buckets. Loop thread only.
 *
 * Entries live while the address has connections or a partly drained login
 * bucket; addr_sweep frees the rest. The table is bounded: when it is full,
 * an idle entry is recycled, so an attacker needs more addresses than the
 * table holds before any bucket can be reset that way.
 */
#include <stdlib.h>
#include <string.h>

#include "fsd/internal.h"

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

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static size_t put_hex16(char *o, unsigned v)
{
    static const char digits[] = "0123456789abcdef";
    char t[4];
    size_t n = 0, i;
    do {
        t[n++] = digits[v & 15u];
        v >>= 4;
    } while (v != 0 && n < 4);
    for (i = 0; i < n; i++)
        o[i] = t[n - 1 - i];
    return n;
}

void addr_key(const char *ip, char out[ADDR_KEY_MAX])
{
    unsigned head[8], tail[8], g[8];
    size_t nh = 0, nt = 0, i, o = 0;
    int in_tail = 0;
    const char *p = ip;

    if (strchr(ip, ':') == NULL || strchr(ip, '.') != NULL) {
        /* IPv4, or IPv4-mapped IPv6 ("::ffff:192.0.2.1"): the IPv4 part. */
        const char *last = strrchr(ip, ':');
        if (last)
            p = last + 1;
        for (i = 0; p[i] && p[i] != '%' && i < ADDR_KEY_MAX - 1u; i++)
            out[i] = p[i];
        out[i] = '\0';
        return;
    }
    while (*p && *p != '%') {
        unsigned v = 0;
        size_t digits = 0;
        if (p[0] == ':' && p[1] == ':') {
            in_tail = 1;
            p += 2;
            continue;
        }
        if (*p == ':') {
            p++;
            continue;
        }
        while (hexval(*p) >= 0) {
            v = (v << 4 | (unsigned)hexval(*p)) & 0xffffu;
            digits++;
            p++;
        }
        if (digits == 0)
            break; /* not an address inet_ntop would write; key on what we have */
        if (in_tail) {
            if (nt < 8)
                tail[nt++] = v;
        } else if (nh < 8) {
            head[nh++] = v;
        }
    }
    memset(g, 0, sizeof g);
    for (i = 0; i < nh; i++)
        g[i] = head[i];
    for (i = 0; i < nt; i++)
        if (8u - nt + i >= nh)
            g[8u - nt + i] = tail[i];
    for (i = 0; i < 4; i++) {
        o += put_hex16(out + o, g[i]);
        out[o++] = ':';
    }
    memcpy(out + o, ":/64", 5);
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

addr_ent *addr_lookup(addr_table *t, const char *ip, double login_burst)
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
    e->login_tokens = login_burst;
    e->next = t->b[h];
    t->b[h] = e;
    t->n++;
    return e;
}

static void refill(addr_ent *e, long long now_ms, double burst, double per_minute)
{
    if (now_ms > e->login_ms) {
        e->login_tokens += (double)(now_ms - e->login_ms) * per_minute / 60000.0;
        if (e->login_tokens > burst)
            e->login_tokens = burst;
    }
    e->login_ms = now_ms;
}

int addr_login_take(addr_ent *e, long long now_ms, double burst, double per_minute)
{
    refill(e, now_ms, burst, per_minute);
    if (e->login_tokens < 1.0)
        return 0;
    e->login_tokens -= 1.0;
    return 1;
}

void addr_login_refund(addr_ent *e, double burst)
{
    e->login_tokens += 1.0;
    if (e->login_tokens > burst)
        e->login_tokens = burst;
}

void addr_sweep(addr_table *t, long long now_ms, double burst, double per_minute)
{
    size_t i;
    for (i = 0; i < ADDR_BUCKETS; i++) {
        addr_ent **pp = &t->b[i];
        while (*pp) {
            addr_ent *e = *pp;
            if (idle(e)) {
                refill(e, now_ms, burst, per_minute);
                if (e->login_tokens >= burst) {
                    unlink_ent(t, pp);
                    continue;
                }
            }
            pp = &e->next;
        }
    }
}

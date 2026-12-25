/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* See natsim.h. */
#include "natsim.h"

#include <stdlib.h>
#include <string.h>

#include "client/stun.h"

#define TAB 65536u

typedef struct {
    uint64_t key; /* 0: free */
    uint32_t val;
} cell;

struct nat {
    natsim *ns;
    nat_type t;
    tp_addr wan;
    nat *up;
    cell map[TAB]; /* inner address, inner port, what of the remote counts -> public port */
    cell let[TAB]; /* public port and remote sent to */
    cell flow[TAB]; /* inner address and remote that came in through a forwarded port -> that port */
    unsigned nlet;
    struct {
        uint32_t ip;
        uint16_t port;
        uint8_t used, open; /* open: forwarded, for everyone */
        uint16_t gen;       /* counts its owners: what one had sent to does not count for the next */
        uint64_t key, last; /* the mapping's, and when it last sent */
    } ext[TAB];
    uint16_t next, block;
    unsigned long long made;
};

static uint32_t ip4(const tp_addr *a)
{
    return (uint32_t)a->ip[0] << 24 | (uint32_t)a->ip[1] << 16 | (uint32_t)a->ip[2] << 8 | a->ip[3];
}

static uint64_t mix(uint64_t x)
{
    x ^= x >> 31;
    x *= 0x9E3779B97F4A7C15ull;
    x ^= x >> 29;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 32;
    return x ? x : 1;
}

/* The cell of key, or the free one where it goes; NULL: full. */
static cell *at(cell *t, uint64_t key)
{
    uint32_t i = (uint32_t)(key & (TAB - 1u)), k;
    for (k = 0; k < TAB; k++, i = (i + 1u) & (TAB - 1u))
        if (t[i].key == key || t[i].key == 0)
            return &t[i];
    return NULL;
}

static int live(const nat *t, uint32_t p)
{
    return t->ext[p].used && (t->ext[p].open || t->ns->s->now - t->ext[p].last < NS_IDLE_US);
}

static uint64_t let_key(const nat *t, uint16_t ext, const tp_addr *to, int with_port)
{
    uint64_t k = (uint64_t)t->ext[ext].gen << 16 | ext, i;
    memcpy(&i, to->ip, 8);
    k = mix(k * 131071u + i);
    memcpy(&i, to->ip + 8, 8);
    return mix(k + i + (with_port ? (uint64_t)to->port + 1u : 0u) * 0x100000001ull);
}

static void remember(nat *t, uint16_t ext, const tp_addr *to)
{
    int k;
    for (k = 0; k < 2; k++) {
        uint64_t key = let_key(t, ext, to, k);
        cell *c = t->nlet < TAB / 2u ? at(t->let, key) : NULL; /* a full table: like a cheap router's */
        if (c != NULL && c->key == 0) {
            c->key = key;
            t->nlet++;
        }
    }
}

static int let_in(nat *t, uint16_t ext, const tp_addr *from)
{
    uint64_t key;
    cell *c;
    if (t->t.let == LET_ANY || t->ext[ext].open)
        return 1;
    key = let_key(t, ext, from, t->t.let == LET_PORT);
    c = at(t->let, key);
    return c != NULL && c->key == key;
}

static uint16_t new_port(nat *t, uint16_t inner)
{
    unsigned k;
    uint32_t p = inner;
    for (k = 0; k < 200000u; k++) {
        if (t->t.port == PORT_SEQ)
            p = t->next = (uint16_t)(t->next == 65535u ? 1024u : t->next + 1u);
        else if (t->t.port == PORT_BLOCK)
            p = t->block + (uint32_t)(sim_rand(t->ns->s) % NS_BLOCK);
        else if (t->t.port == PORT_RANDOM || k > 0)
            p = 1024u + (uint32_t)(sim_rand(t->ns->s) % 64512u);
        if (!live(t, p))
            return (uint16_t)p;
    }
    return 0;
}

static uint64_t flow_key(uint32_t ip, uint16_t port, const tp_addr *remote)
{
    return mix(mix((uint64_t)ip << 16 | port) + ((uint64_t)ip4(remote) << 16 | remote->port));
}

/* src (inside) sends to dst: src becomes the public address. */
static int out(nat *t, tp_addr *src, const tp_addr *dst)
{
    uint64_t key = mix((uint64_t)ip4(src) << 16 | src->port);
    cell *c;
    uint16_t p;
    c = at(t->flow, flow_key(ip4(src), src->port, dst));
    if (c != NULL && c->key != 0) { /* an answer goes back the way the question came */
        *src = t->wan;
        src->port = (uint16_t)c->val;
        return 1;
    }
    if (t->t.map != MAP_ANY)
        key = mix(key + ip4(dst));
    if (t->t.map == MAP_PORT)
        key = mix(key + dst->port);
    c = at(t->map, key);
    if (c == NULL)
        return 0;
    if (c->key == 0 || t->ext[c->val].key != key || !live(t, c->val)) {
        p = new_port(t, src->port);
        if (p == 0)
            return 0; /* its ports are used up */
        c->key = key;
        c->val = p;
        t->ext[p].used = 1;
        t->ext[p].gen++;
        t->ext[p].key = key;
        t->ext[p].ip = ip4(src);
        t->ext[p].port = src->port;
        t->made++;
    }
    p = (uint16_t)c->val;
    t->ext[p].last = t->ns->s->now;
    remember(t, p, dst);
    *src = t->wan;
    src->port = p;
    return 1;
}

static int private4(const tp_addr *a)
{
    return a->ip[0] == 192 && a->ip[1] == 168;
}

static ns_host *host_of(natsim *ns, const sim_node *n)
{
    unsigned i;
    for (i = 0; i < ns->nhosts; i++)
        if (ns->hosts[i].n == n)
            return &ns->hosts[i];
    return NULL;
}

static int nat_out(void *ud, sim_node *n, const tp_addr *dst, tp_addr *src)
{
    natsim *ns = ud;
    ns_host *h = host_of(ns, n);
    nat *t;
    if (h == NULL)
        return 1; /* the server */
    if (dst->family == 6) {
        if (h->v6.family == 0 || dst->via != h->v6_via)
            return 0;
        *src = h->v6;
        remember(h->fw, src->port, dst);
        return 1;
    }
    *src = h->v4;
    if (dst->via != 0)
        src->port = (uint16_t)(50000u + dst->via);
    if (private4(dst))
        return memcmp(dst->ip, src->ip, 3) == 0; /* only its own network */
    for (t = h->at; t != NULL; t = t->up) {
        if (dst->ip[0] == t->wan.ip[0] && ip4(dst) == ip4(&t->wan) && !t->t.hairpin)
            return 0;
        if (!out(t, src, dst))
            return 0;
        if (ip4(dst) == ip4(&t->wan))
            return 1; /* turns round here */
    }
    return 1;
}

static sim_node *nat_in(void *ud, const tp_addr *src, const tp_addr *dst, const uint8_t *p, size_t n, uint16_t *via)
{
    natsim *ns = ud;
    tp_addr to = *dst;
    unsigned i, hop;
    if (tp_addr_eq(dst, &ns->server))
        return ns->srv;
    if (dst->family == ns->watch.family && memcmp(dst->ip, ns->watch.ip, sizeof dst->ip) == 0 && n <= 64)
        ns->watched++;
    if (dst->family == 6 && ns->v6_server_only && !tp_addr_eq(src, &ns->server))
        return NULL;
    if (dst->family == 4 && dst->ip[0] == 203 && dst->port == 3478) {
        uint8_t r[32];
        ns->stun_asked++;
        if (ns->stun_off || n != STUN_REQUEST_LEN || p[0] != 0 || p[1] != 1)
            return NULL;
        memcpy(r, p, 20);
        r[0] = 1;
        r[3] = 12;
        memcpy(r + 20, "\x00\x20\x00\x08\x00\x01", 6);
        r[26] = (uint8_t)(src->port >> 8 ^ 0x21);
        r[27] = (uint8_t)((src->port & 0xff) ^ 0x12);
        for (i = 0; i < 4; i++)
            r[28 + i] = (uint8_t)(src->ip[i] ^ p[4 + i]);
        sim_inject(ns->s, dst, src, r, sizeof r, 15000);
        return NULL;
    }
    for (hop = 0; hop < 4; hop++) {
        nat *t = NULL;
        for (i = 0; i < ns->nhosts; i++) {
            ns_host *h = &ns->hosts[i];
            if (to.family == 6) {
                if (h->v6.family == 6 && tp_addr_eq(&h->v6, &to) && let_in(h->fw, to.port, src)) {
                    *via = h->v6_via;
                    return h->n;
                }
            } else if (ip4(&h->v4) == ip4(&to)) {
                if (private4(&to) && hop == 0 && memcmp(src->ip, to.ip, 3) != 0)
                    return NULL;
                *via = (uint16_t)(to.port == h->v4.port ? 0 : to.port - 50000u);
                return h->n;
            }
        }
        for (i = 0; to.family == 4 && i < ns->nnats; i++)
            if (ip4(&ns->nats[i]->wan) == ip4(&to))
                t = ns->nats[i];
        if (t == NULL || !live(t, to.port) || !let_in(t, to.port, src))
            return NULL;
        i = to.port;
        if (t->ext[i].open) {
            uint64_t key = flow_key(t->ext[i].ip, t->ext[i].port, src);
            cell *c = at(t->flow, key);
            if (c != NULL) {
                c->key = key;
                c->val = i;
            }
        }
        to.ip[0] = (uint8_t)(t->ext[i].ip >> 24);
        to.ip[1] = (uint8_t)(t->ext[i].ip >> 16);
        to.ip[2] = (uint8_t)(t->ext[i].ip >> 8);
        to.ip[3] = (uint8_t)t->ext[i].ip;
        to.port = t->ext[i].port;
    }
    return NULL;
}

void ns_init(natsim *ns, sim *s, sim_node *server)
{
    memset(ns, 0, sizeof *ns);
    ns->s = s;
    ns->srv = server;
    ns->server = server->addr;
    s->nat_out = nat_out;
    s->nat_in = nat_in;
    s->nat_ud = ns;
}

void ns_free(natsim *ns)
{
    unsigned i;
    for (i = 0; i < ns->nnats; i++)
        free(ns->nats[i]);
    for (i = 0; i < ns->nhosts; i++)
        free(ns->hosts[i].fw);
}

nat *ns_nat(natsim *ns, nat_type type, const tp_addr *wan, nat *up)
{
    nat *t = calloc(1, sizeof *t);
    if (t == NULL)
        abort();
    t->ns = ns;
    t->t = type;
    t->wan = *wan;
    t->up = up;
    t->next = (uint16_t)(1024u + sim_rand(ns->s) % 64512u);
    t->block = (uint16_t)(1024u + NS_BLOCK * (sim_rand(ns->s) % (64512u / NS_BLOCK)));
    ns->nats[ns->nnats++] = t;
    return t;
}

ns_host *ns_add(natsim *ns, sim_node *n, const tp_addr *v4, nat *router)
{
    ns_host *h = &ns->hosts[ns->nhosts++];
    memset(h, 0, sizeof *h);
    h->n = n;
    h->v4 = *v4;
    h->at = router;
    return h;
}

void ns_v6(natsim *ns, ns_host *h, const tp_addr *v6, uint16_t via)
{
    h->v6 = *v6;
    h->v6_via = via;
    h->fw = calloc(1, sizeof *h->fw);
    if (h->fw == NULL)
        abort();
    h->fw->ns = ns;
    h->fw->t.let = LET_PORT;
}

tp_addr ns_forward(natsim *ns, ns_host *h, uint16_t port)
{
    tp_addr a = h->at->wan;
    (void)ns;
    a.port = port;
    h->at->ext[port].used = h->at->ext[port].open = 1;
    h->at->ext[port].ip = ip4(&h->v4);
    h->at->ext[port].port = h->v4.port;
    return a;
}

tp_addr ns_stun(unsigned i) { return sim_addr4(203, 0, 113, (uint8_t)(i + 1u), 3478); }

unsigned long long ns_mappings(const nat *t) { return t->made; }

unsigned ns_live(const nat *t)
{
    unsigned p, n = 0;
    for (p = 0; p < TAB; p++)
        n += live(t, p) != 0;
    return n;
}

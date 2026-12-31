/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The endpoint: demultiplexes datagrams by connection ID, runs the
 * handshake (knock, stateless cookie, then Noise IK), enforces connection limits,
 * schedules timers and hands out packets to send. */
#include <stdlib.h>
#include <string.h>

#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "text/common.h"
#include "transport/internal.h"

#define PROLOGUE_LABEL "openfsd-v2"
#define PROLOGUE_MAX (15u + V2_MAX_TOKEN)
#define COOKIE_MAC_END 21u /* key id, time, a MAC over them and the address */
#define COOKIE_LEN 29u     /* and our mark on all that */
#define CID_RANDOM 3u      /* bytes of a server's connection ID; the other five are our mark on them */
#define MAX_RETRIES 8u

/* ---- helpers ------------------------------------------------------------------ */

static uint64_t load_be64(const uint8_t *p)
{
    uint64_t v = 0;
    int i;
    for (i = 0; i < 8; i++)
        v = (v << 8) | p[i];
    return v;
}

static void store_be64(uint8_t *p, uint64_t v)
{
    int i;
    for (i = 7; i >= 0; i--) {
        p[i] = (uint8_t)v;
        v >>= 8;
    }
}

static uint64_t mix64(uint64_t x)
{
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ull;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebull;
    x ^= x >> 31;
    return x;
}

/* Noise prologue: label, version, and the cookie the INITIAL carries. A
 * message 1 therefore authenticates only with the cookie it was written
 * for, which names the client's address and expires: a captured message 1
 * cannot be replayed from elsewhere or later. Returns the length. */
static size_t prologue(uint8_t out[PROLOGUE_MAX], uint32_t version, const uint8_t *token, size_t token_len)
{
    memcpy(out, PROLOGUE_LABEL, 10);
    out[10] = (uint8_t)(version >> 24);
    out[11] = (uint8_t)(version >> 16);
    out[12] = (uint8_t)(version >> 8);
    out[13] = (uint8_t)version;
    out[14] = (uint8_t)token_len;
    if (token_len)
        memcpy(out + 15, token, token_len);
    return 15u + token_len;
}

int tp_addr_eq(const tp_addr *a, const tp_addr *b)
{
    return a->family == b->family && a->port == b->port && a->via == b->via && memcmp(a->ip, b->ip, 16) == 0;
}

void tp_config_default(tp_config *c)
{
    memset(c, 0, sizeof *c);
    c->version = V2_VERSION;
    c->hidden = 1;
    c->max_conns = 4096;
    c->max_half_open = 1024;
    c->handshake_rate = 10.0;
    c->unknown_per_s = 20000.0;
    c->handshake_burst = 20.0;
    c->idle_timeout_us = 10u * TP_US;
    c->handshake_timeout_us = 5u * TP_US;
    c->keepalive_us = TP_US;
    c->failover_us = 3u * TP_US;
    c->max_ack_delay_us = 25000u;
    c->max_ack_threshold = 16u;
    c->budget_bytes_per_s = 512u * 1024u;
    c->dgram_max_age_us = 100000u;
    c->dgram_queue_bytes = 8192u;
    c->stream_send_max = 256u * 1024u;
    c->time_sync_interval_us = 4u * TP_US;
    c->cookie_rotate_us = 60u * TP_US;
}

void ep_random(tp_endpoint *ep, void *out, size_t n)
{
    if (ep->cfg.random != NULL) {
        ep->cfg.random(ep->cfg.random_ud, out, n);
        return;
    }
    if (crypto_random(out, n) != 0)
        abort(); /* no entropy: nothing safe to do */
}

void ep_emit(tp_conn *c, tp_event *ev)
{
    ev->conn = c;
    ev->user = c->user;
    if (c->ep->cfg.on_event != NULL)
        c->ep->cfg.on_event(c->ep->cfg.ud, ev);
}

/* ---- connection tables (linear probing, backward-shift deletion) -------------- */

typedef uint64_t (*key_fn)(const tp_conn *c);
static uint64_t key_cid(const tp_conn *c) { return c->local_cid; }
static uint64_t key_eph(const tp_conn *c) { return load_be64(c->eph); }

/* A message 1 can be replayed by anyone who saw it, from a spoofed address
 * with the cookie it carried. While its connection lives, the ephemeral
 * table catches that; afterwards this ring does, for as long as the cookie
 * could still be valid (unless more than TP_RETIRED connections end in that
 * time). */
static uint64_t retired_key(const tp_endpoint *ep, const uint8_t eph[32])
{
    uint64_t k = mix64(load_be64(eph) ^ ep->hash_key[1]) ^ load_be64(eph + 8);
    return k ? k : 1;
}

static int retired_seen(const tp_endpoint *ep, const uint8_t eph[32])
{
    uint64_t k;
    size_t i;
    if (ep->retired == NULL)
        return 0;
    k = retired_key(ep, eph);
    for (i = 0; i < TP_RETIRED; i++)
        if (ep->retired[i] == k)
            return 1;
    return 0;
}

static size_t home(const tp_endpoint *ep, uint64_t k) { return (size_t)(mix64(k ^ ep->hash_key[0]) & (ep->tab_cap - 1u)); }

static void tab_insert(tp_endpoint *ep, tp_conn **tab, key_fn kf, tp_conn *c)
{
    size_t i = home(ep, kf(c));
    while (tab[i] != NULL)
        i = (i + 1u) & (ep->tab_cap - 1u);
    tab[i] = c;
}

static void tab_remove(tp_endpoint *ep, tp_conn **tab, key_fn kf, tp_conn *c)
{
    size_t mask = ep->tab_cap - 1u, i = home(ep, kf(c)), j;
    while (tab[i] != c) {
        if (tab[i] == NULL)
            return;
        i = (i + 1u) & mask;
    }
    j = i;
    for (;;) {
        size_t k;
        j = (j + 1u) & mask;
        if (tab[j] == NULL)
            break;
        k = home(ep, kf(tab[j]));
        /* move tab[j] into the hole at i unless its home lies in (i, j] */
        if ((j > i && (k <= i || k > j)) || (j < i && k <= i && k > j)) {
            tab[i] = tab[j];
            i = j;
        }
    }
    tab[i] = NULL;
}

/* Keep the tables at most half full: double both (rehashing) before a new
 * connection would pass that. They start small, so a server sized for a
 * million connections does not touch (with transparent huge pages,
 * dirty) tens of megabytes for its first few. 0 ok, -1 out of memory. */
static int tab_fit(tp_endpoint *ep)
{
    tp_conn **oc = ep->cid_tab, **oe = ep->eph_tab, **nc, **ne;
    size_t ocap = ep->tab_cap, ncap = ocap * 2u, i;
    if ((ep->nconns + 1u) * 2u <= ocap)
        return 0;
    nc = calloc(ncap, sizeof *nc);
    ne = calloc(ncap, sizeof *ne);
    if (nc == NULL || ne == NULL) {
        free(nc);
        free(ne);
        return -1;
    }
    ep->cid_tab = nc;
    ep->eph_tab = ne;
    ep->tab_cap = ncap;
    for (i = 0; i < ocap; i++) {
        if (oc[i] != NULL)
            tab_insert(ep, nc, key_cid, oc[i]);
        if (oe[i] != NULL)
            tab_insert(ep, ne, key_eph, oe[i]);
    }
    free(oc);
    free(oe);
    return 0;
}

static tp_conn *find_cid(const tp_endpoint *ep, uint64_t cid)
{
    size_t i = home(ep, cid);
    while (ep->cid_tab[i] != NULL) {
        if (ep->cid_tab[i]->local_cid == cid)
            return ep->cid_tab[i];
        i = (i + 1u) & (ep->tab_cap - 1u);
    }
    return NULL;
}

static tp_conn *find_eph(const tp_endpoint *ep, const uint8_t eph[32])
{
    size_t i = home(ep, load_be64(eph));
    while (ep->eph_tab[i] != NULL) {
        if (memcmp(ep->eph_tab[i]->eph, eph, 32) == 0)
            return ep->eph_tab[i];
        i = (i + 1u) & (ep->tab_cap - 1u);
    }
    return NULL;
}

uint64_t ep_new_cid(tp_endpoint *ep)
{
    for (;;) {
        uint8_t b[8];
        uint64_t cid;
        ep_random(ep, b, sizeof b);
        cid = load_be64(b);
        if (cid != 0 && find_cid(ep, cid) == NULL)
            return cid;
    }
}

/* A connection ID that this server knows again after a restart: then it can tell
 * the client at once (UNKNOWN), and need not answer everybody who sends it a
 * packet. A guess is right once in 2^40. */
static uint64_t new_marked_cid(tp_endpoint *ep)
{
    unsigned i;
    for (i = 0; i < 64u; i++) {
        uint8_t b[8];
        uint64_t cid;
        ep_random(ep, b, CID_RANDOM);
        mark_make(b + CID_RANDOM, sizeof b - CID_RANDOM, ep->marks, TP_MARK_CID, b, CID_RANDOM);
        cid = load_be64(b);
        if (cid != 0 && find_cid(ep, cid) == NULL)
            return cid;
    }
    return ep_new_cid(ep); /* many millions of connections: this one waits longer after a restart */
}

static int cid_ours(const tp_endpoint *ep, uint64_t cid)
{
    uint8_t b[8];
    store_be64(b, cid);
    return mark_ok(b + CID_RANDOM, sizeof b - CID_RANDOM, ep->marks, TP_MARK_CID, b, CID_RANDOM);
}

/* ---- timer wheel and ready list -------------------------------------------------- */

static size_t tw_slot_of(uint64_t ms) { return (size_t)(ms & (TP_WHEEL_SLOTS - 1u)); }

/* Take c out of slot k, the slot it is in. */
static void tw_unlink_at(tp_endpoint *ep, tp_conn *c, size_t k)
{
    if (c->tw_prev != NULL)
        c->tw_prev->tw_next = c->tw_next;
    else
        ep->tw_slot[k] = c->tw_next;
    if (c->tw_next != NULL)
        c->tw_next->tw_prev = c->tw_prev;
    if (ep->tw_slot[k] == NULL)
        ep->tw_bits[k / 64u] &= ~((uint64_t)1 << (k % 64u));
    c->tw_next = c->tw_prev = NULL;
    c->in_wheel = 0;
    ep->ntimers--;
}

static void tw_unlink(tp_endpoint *ep, tp_conn *c)
{
    if (!c->in_wheel)
        return;
    tw_unlink_at(ep, c, tw_slot_of(c->deadline / TP_WHEEL_US < ep->tw_cursor ? ep->tw_cursor
                                                                             : c->deadline / TP_WHEEL_US));
}

/* The slot a deadline goes in. One already past goes in the cursor's slot,
 * which the next tp_endpoint_on_timeout visits first; tw_unlink finds it
 * there again because the cursor only moves on past a slot it has emptied
 * of everything due. */
static void tw_link(tp_endpoint *ep, tp_conn *c, uint64_t d)
{
    uint64_t ms = d / TP_WHEEL_US;
    size_t k = tw_slot_of(ms < ep->tw_cursor ? ep->tw_cursor : ms);
    c->deadline = d;
    c->tw_prev = NULL;
    c->tw_next = ep->tw_slot[k];
    if (c->tw_next != NULL)
        c->tw_next->tw_prev = c;
    ep->tw_slot[k] = c;
    ep->tw_bits[k / 64u] |= (uint64_t)1 << (k % 64u);
    c->in_wheel = 1;
    ep->ntimers++;
}

static void timer_set(tp_endpoint *ep, tp_conn *c, uint64_t d)
{
    if (c->in_wheel) {
        uint64_t om = c->deadline / TP_WHEEL_US, nm = d / TP_WHEEL_US;
        if (om < ep->tw_cursor)
            om = ep->tw_cursor;
        if (nm < ep->tw_cursor)
            nm = ep->tw_cursor;
        if (d != UINT64_MAX && tw_slot_of(om) == tw_slot_of(nm)) {
            c->deadline = d; /* same slot: nothing moves */
            return;
        }
        tw_unlink(ep, c);
    }
    c->deadline = d;
    if (d != UINT64_MAX && ep->tw_slot != NULL)
        tw_link(ep, c, d);
}

/* The next non-empty slot at or after `from` (circular), or -1. */
static long tw_next_slot(const tp_endpoint *ep, size_t from)
{
    size_t w = from / 64u, i;
    uint64_t bits = ep->tw_bits[w] & (~(uint64_t)0 << (from % 64u));
    for (i = 0; i <= TP_WHEEL_SLOTS / 64u; i++) {
        if (bits != 0) {
            size_t b = 0;
            while (!(bits & ((uint64_t)1 << b)))
                b++;
            return (long)(w * 64u + b);
        }
        w = (w + 1u) % (TP_WHEEL_SLOTS / 64u);
        bits = ep->tw_bits[w];
    }
    return -1;
}

void ep_ready(tp_conn *c)
{
    tp_endpoint *ep = c->ep;
    if (c->in_ready || c->state == CS_DEAD)
        return;
    c->in_ready = 1;
    c->rnext = NULL;
    c->rprev = ep->ready_tail;
    if (ep->ready_tail != NULL)
        ep->ready_tail->rnext = c;
    else
        ep->ready_head = c;
    ep->ready_tail = c;
}

static void ready_remove(tp_conn *c)
{
    tp_endpoint *ep = c->ep;
    if (!c->in_ready)
        return;
    if (c->rprev != NULL)
        c->rprev->rnext = c->rnext;
    else
        ep->ready_head = c->rnext;
    if (c->rnext != NULL)
        c->rnext->rprev = c->rprev;
    else
        ep->ready_tail = c->rprev;
    c->rnext = c->rprev = NULL;
    c->in_ready = 0;
}

static void update_timer(tp_conn *c)
{
    if (c->state == CS_DEAD)
        return;
    timer_set(c->ep, c, conn_deadline(c, c->ep->now));
}

void ep_update(tp_conn *c)
{
    if (c->state == CS_DEAD)
        return;
    update_timer(c);
    if (conn_wants_send(c, c->ep->now))
        ep_ready(c);
}

static void half_open_add(tp_endpoint *ep, tp_conn *c)
{
    c->half_open = 1;
    c->hnext = NULL;
    c->hprev = ep->half_tail;
    if (ep->half_tail != NULL)
        ep->half_tail->hnext = c;
    else
        ep->half_head = c;
    ep->half_tail = c;
    ep->nhalf++;
}

void ep_not_half_open(tp_conn *c)
{
    tp_endpoint *ep = c->ep;
    if (!c->half_open)
        return;
    c->half_open = 0;
    if (c->hprev != NULL)
        c->hprev->hnext = c->hnext;
    else
        ep->half_head = c->hnext;
    if (c->hnext != NULL)
        c->hnext->hprev = c->hprev;
    else
        ep->half_tail = c->hprev;
    c->hnext = c->hprev = NULL;
    ep->nhalf--;
}

/* Room for one more half-open connection. A person's is half open for one
 * round trip; those that never answer would fill the table and keep everybody
 * else out for handshake_timeout_us, so the oldest goes. -1: its key work is
 * still out, and so is that of all others. */
static int half_open_room(tp_endpoint *ep, uint64_t now)
{
    if (ep->nhalf < ep->cfg.max_half_open)
        return 0;
    if (ep->half_head == NULL || ep->half_head->state != CS_SERVER_HANDSHAKE)
        return -1;
    ep->st.half_open_ended++;
    conn_close_why(ep->half_head, now, TP_CLOSE_HANDSHAKE_TIMEOUT, TR(common_transport_handshake_timeout));
    return 0;
}

void ep_kill(tp_conn *c)
{
    tp_endpoint *ep = c->ep;
    if (c->gnext != NULL || ep->graveyard == c)
        return; /* already queued */
    c->state = CS_DEAD;
    tw_unlink(ep, c);
    c->deadline = UINT64_MAX;
    ready_remove(c);
    if (c->initiator) {
        *(c->iprev != NULL ? &c->iprev->inext : &ep->begun) = c->inext;
        if (c->inext != NULL)
            c->inext->iprev = c->iprev;
        c->inext = c->iprev = NULL;
    }
    tab_remove(ep, ep->cid_tab, key_cid, c);
    if (c->in_eph_tab) {
        tab_remove(ep, ep->eph_tab, key_eph, c);
        c->in_eph_tab = 0;
        if (ep->retired != NULL) {
            ep->retired[ep->retired_pos] = retired_key(ep, c->eph);
            ep->retired_pos = (ep->retired_pos + 1u) % TP_RETIRED;
        }
    }
    ep_not_half_open(c);
    ep->nconns--;
    c->gnext = ep->graveyard;
    if (c->gnext == NULL)
        c->gnext = c; /* sentinel: marks "queued" for the last element */
    ep->graveyard = c;
}

static void ep_gc(tp_endpoint *ep)
{
    while (ep->graveyard != NULL) {
        tp_conn *c = ep->graveyard;
        ep->graveyard = c->gnext == c ? NULL : c->gnext;
        conn_free(c);
    }
}

/* ---- stateless replies ------------------------------------------------------------ */

static void stateless_push(tp_endpoint *ep, const tp_addr *to, const uint8_t *b, size_t n)
{
    tp_stateless *s;
    if (ep->stl_n >= TP_STATELESS_Q || n > TP_STATELESS_MAX) {
        ep->st.stateless_dropped++;
        return;
    }
    s = &ep->stl[(ep->stl_head + ep->stl_n) % TP_STATELESS_Q];
    s->to = *to;
    s->len = (uint16_t)n;
    memcpy(s->b, b, n);
    ep->stl_n++;
}

int tp_endpoint_send_raw(tp_endpoint *ep, const tp_addr *to, const void *data, size_t len)
{
    if (len == 0 || len > TP_MAX_RAW || ep->stl_n >= TP_RAW_QUEUE)
        return -1;
    stateless_push(ep, to, data, len);
    return 0;
}

size_t tp_endpoint_raw_room(const tp_endpoint *ep) { return TP_RAW_QUEUE - ep->stl_n; }

/* ---- cookies -------------------------------------------------------------------------- */

static void cookie_rotate(tp_endpoint *ep, uint64_t now)
{
    if (now - ep->ck_rotated < ep->cfg.cookie_rotate_us)
        return;
    memcpy(ep->ck_secret[1], ep->ck_secret[0], 32);
    ep->ck_kid[1] = ep->ck_kid[0];
    ep_random(ep, ep->ck_secret[0], 32);
    ep->ck_kid[0] = (uint8_t)(ep->ck_kid[1] + 1u);
    ep->ck_rotated = now;
}

static void cookie_input(uint8_t d[24], const tp_addr *a, uint8_t kid, uint32_t ts)
{
    d[0] = a->family;
    memcpy(d + 1, a->ip, 16);
    d[17] = (uint8_t)(a->port >> 8);
    d[18] = (uint8_t)a->port;
    d[19] = kid;
    d[20] = (uint8_t)(ts >> 24);
    d[21] = (uint8_t)(ts >> 16);
    d[22] = (uint8_t)(ts >> 8);
    d[23] = (uint8_t)ts;
}

static uint32_t cookie_now(const tp_endpoint *ep, uint64_t now) { return (uint32_t)((now - ep->start) / TP_US); }

static void cookie_make(tp_endpoint *ep, uint64_t now, const tp_addr *a, uint8_t out[COOKIE_LEN])
{
    uint8_t d[24];
    uint32_t ts = cookie_now(ep, now);
    cookie_input(d, a, ep->ck_kid[0], ts);
    memcpy(out, d + 19, 5); /* kid, ts */
    cookie_mac(out + 5, ep->ck_secret[0], d, sizeof d);
    mark_make(out + COOKIE_MAC_END, COOKIE_LEN - COOKIE_MAC_END, ep->marks, TP_MARK_COOKIE, out, COOKIE_MAC_END);
}

/* A cookie that is not valid now, but that we made: it is too old, its bearer
 * has another address now, or this server was restarted. */
static int cookie_ours(const tp_endpoint *ep, const uint8_t *tok, size_t len)
{
    return len == COOKIE_LEN &&
           mark_ok(tok + COOKIE_MAC_END, COOKIE_LEN - COOKIE_MAC_END, ep->marks, TP_MARK_COOKIE, tok, COOKIE_MAC_END);
}

static int cookie_valid(const tp_endpoint *ep, uint64_t now, const tp_addr *a, const uint8_t *tok, size_t len)
{
    uint8_t d[24], mac[16];
    int which;
    uint32_t ts, nows = cookie_now(ep, now);
    uint64_t life = 2u * ep->cfg.cookie_rotate_us / TP_US;
    if (len != COOKIE_LEN)
        return 0;
    which = tok[0] == ep->ck_kid[0] ? 0 : tok[0] == ep->ck_kid[1] ? 1 : -1;
    if (which < 0)
        return 0;
    ts = (uint32_t)tok[1] << 24 | (uint32_t)tok[2] << 16 | (uint32_t)tok[3] << 8 | tok[4];
    if (ts > nows || nows - ts > life)
        return 0;
    cookie_input(d, a, tok[0], ts);
    cookie_mac(mac, ep->ck_secret[which], d, sizeof d);
    return crypto_ct_equal(mac, tok + 5, 16);
}

/* ---- how many handshakes, and whose ---------------------------------------------------- */

static void slot_fill(const tp_endpoint *ep, uint64_t now, tp_ipslot *s)
{
    float burst = (float)ep->cfg.handshake_burst, dt = now > s->stamp ? (float)(now - s->stamp) / (float)TP_US : 0.0f;
    s->tokens += dt * (float)ep->cfg.handshake_rate;
    if (s->tokens > burst)
        s->tokens = burst;
    s->first += dt * (float)TP_FIRST_HS / 60.0f;
    if (s->first > (float)TP_FIRST_HS)
        s->first = (float)TP_FIRST_HS;
    s->stamp = now;
}

/* Who did less goes first when a set is full. */
static int slot_less(const tp_ipslot *a, const tp_ipslot *b)
{
    return a->first > b->first || (a->first >= b->first && a->tokens > b->tokens);
}

/* It owes nothing: as good as none. */
static int slot_idle(const tp_endpoint *ep, const tp_ipslot *s)
{
    return s->key == 0 || (s->first >= (float)TP_FIRST_HS && s->tokens >= (float)ep->cfg.handshake_burst);
}

/* The table with n slots; it stays as it is without memory for that. */
static void slots_resize(tp_endpoint *ep, uint64_t now, size_t n)
{
    tp_ipslot *t = calloc(n, sizeof *t);
    size_t i, k;
    ep->ip_grown = now;
    if (t == NULL)
        return;
    for (i = 0; i < ep->ipslots; i++) {
        tp_ipslot *o = &ep->iptab[i], *set = &t[(o->key & (n / TP_IPSET - 1u)) * TP_IPSET], *s = &set[0];
        slot_fill(ep, now, o);
        if (slot_idle(ep, o))
            continue;
        for (k = 0; k < TP_IPSET && s->key != 0; k++)
            if (set[k].key == 0 || slot_less(&set[k], s))
                s = &set[k];
        if (s->key == 0 || slot_less(s, o))
            *s = *o;
    }
    free(ep->iptab);
    ep->iptab = t;
    ep->ipslots = n;
}

/* Give back what a flood made the table grow to. */
static void slots_trim(tp_endpoint *ep, uint64_t now)
{
    size_t i, used = 0, n = ep->ipslots;
    if (n == TP_IPSLOTS || now - ep->ip_grown <= TP_IPSLOTS_KEEP_US)
        return;
    ep->ip_grown = now;
    for (i = 0; i < ep->ipslots; i++) {
        slot_fill(ep, now, &ep->iptab[i]);
        used += !slot_idle(ep, &ep->iptab[i]);
    }
    while (n > TP_IPSLOTS && used * 8u <= n)
        n /= 2u;
    if (n != ep->ipslots)
        slots_resize(ep, now, n);
}

/* The slot of the first n bytes of an address, filled up to now. A new one takes
 * the place of whoever did the least: otherwise a crowd of people who come
 * back would make the server forget who floods it. NULL without a limit. */
static tp_ipslot *rate_slot(tp_endpoint *ep, uint64_t now, const tp_addr *a, size_t n)
{
    uint64_t k = ep->hash_key[1] ^ a->family ^ ((uint64_t)n << 8);
    size_t i;
    tp_ipslot *set, *s = NULL;
    if (ep->cfg.handshake_rate <= 0.0 || ep->iptab == NULL)
        return NULL;
    for (i = 0; i < n; i++)
        k = mix64(k ^ a->ip[i]);
    if (k == 0)
        k = 1;
    set = &ep->iptab[(k & (ep->ipslots / TP_IPSET - 1u)) * TP_IPSET];
    for (i = 0; i < TP_IPSET; i++) {
        if (set[i].key == 0) {
            if (s == NULL || s->key != 0)
                s = &set[i];
            continue;
        }
        slot_fill(ep, now, &set[i]);
        if (set[i].key == k)
            return &set[i];
        if (s == NULL || (s->key != 0 && slot_less(&set[i], s)))
            s = &set[i];
    }
    if (s->key != 0 && s->first < (float)TP_FIRST_HS && ep->ipslots < TP_IPSLOTS_MAX && now != ep->ip_grown) {
        slots_resize(ep, now, ep->ipslots * 2u);
        return rate_slot(ep, now, a, n);
    }
    s->key = k;
    s->tokens = (float)ep->cfg.handshake_burst;
    s->first = (float)TP_FIRST_HS;
    s->stamp = now;
    s->port = s->votes = 0;
    return s;
}

static void slot_take(tp_ipslot *s, float n)
{
    if (s == NULL)
        return;
    s->tokens = s->tokens > n ? s->tokens - n : 0.0f;
    s->first = s->first > n ? s->first - n : 0.0f;
}

/* Whose handshake it is, the last to be served first. */
enum {
    RANK_LAST,   /* its address has more than handshake_rate allows */
    RANK_ANYONE,
    RANK_NEW,    /* its address has not had one lately */
    RANK_OFTEN,  /* people log in from there, but it had some just now */
    RANK_KNOWN   /* people log in from there */
};

/* What a part of the handshakes cannot hold goes to another. */
static void hs_spill(double *part, double most, double *to)
{
    if (*part > most) {
        *to += *part - most;
        *part = most;
    }
}

/* The handshakes there are for everybody (handshakes_per_s), filled up to now: a
 * quarter only for addresses that people log in from, a quarter only for new
 * ones, and half for both. Whoever floods from one kind leaves the other kind's.
 * All others have what these do not need. */
static void hs_fill(tp_endpoint *ep, uint64_t now, double burst)
{
    double part = burst < 8.0 ? 0.0 : burst / 4.0, add = burst, none = 0.0;
    if (ep->hs_refill != 0)
        add = now > ep->hs_refill ? (double)(now - ep->hs_refill) / 1e6 * ep->cfg.handshakes_per_s : 0.0;
    ep->hs_refill = now;
    ep->hs_known += add / 4.0;
    ep->hs_new += add / 4.0;
    ep->hs_any += add / 2.0;
    hs_spill(&ep->hs_known, part, &ep->hs_any);
    hs_spill(&ep->hs_new, part, &ep->hs_any);
    hs_spill(&ep->hs_any, burst - 2.0 * part, &ep->hs_known);
    hs_spill(&ep->hs_known, part, &ep->hs_new);
    hs_spill(&ep->hs_new, part, &none);
}

/* The part that has one for somebody of this rank; NULL: none now. */
static double *hs_part(tp_endpoint *ep, uint64_t now, int rank)
{
    double burst = ep->cfg.handshakes_burst > 1.0 ? ep->cfg.handshakes_burst : 1.0, all;
    hs_fill(ep, now, burst);
    if (burst < 8.0)
        return ep->hs_any >= 1.0 ? &ep->hs_any : NULL;
    if (rank >= RANK_OFTEN && ep->hs_known >= 1.0 + (rank == RANK_OFTEN ? burst / 16.0 : 0.0))
        return &ep->hs_known;
    if (rank == RANK_NEW && ep->hs_new >= 1.0)
        return &ep->hs_new;
    all = ep->hs_known + ep->hs_new + ep->hs_any;
    if (rank <= RANK_ANYONE && all < 1.0 + burst * (rank == RANK_LAST ? 0.75 : 0.5))
        return NULL;
    return ep->hs_any >= 1.0 + (rank == RANK_NEW || rank == RANK_OFTEN ? burst / 8.0 : 0.0) ? &ep->hs_any : NULL;
}

static int people_come_from(const tp_endpoint *ep, const tp_addr *from)
{
    return ep->cfg.known != NULL && ep->cfg.known(ep->cfg.ud, from);
}

/* An address has more handshakes than it may. Is it whoever has this port? If
 * most come from one, all others behind the address are somebody else. */
static int port_is_it(tp_ipslot *s, uint16_t port)
{
    if (s->votes == 0)
        s->port = port;
    if (s->port != port)
        s->votes--;
    else if (s->votes < 64u)
        s->votes++;
    return s->port == port || s->votes < 8u;
}

/* One more handshake from this address, or none now: the client tries again,
 * and what was refused costs its address nothing. Without handshakes_per_s
 * nobody can be put last: then an address simply has a limit. */
static int handshake_ok(tp_endpoint *ep, uint64_t now, const tp_addr *from)
{
    int v6 = from->family == 6, fresh, rank, much;
    int all = ep->cfg.handshakes_per_s > 0.0;
    float share = 1.0f / (float)TP_NET_TIMES; /* of a /48's, for one of its addresses */
    tp_ipslot *net, *a;
    double *part = NULL;
    size_t jobs = ep->max_hs_jobs;
    slots_trim(ep, now);
    a = rate_slot(ep, now, from, v6 ? 8u : 4u);
    net = v6 ? rate_slot(ep, now, from, 6u) : NULL;
    if (v6)
        a = rate_slot(ep, now, from, 8u); /* the table may have grown for the other */
    if (net == a)
        net = NULL; /* the address took its slot, in a full set */
    much = (a != NULL && a->tokens < 1.0f) || (net != NULL && net->tokens < share);
    if (much && (!all || ep->cfg.handshakes_burst < 8.0)) {
        ep->st.rx_rate_limited++;
        return 0;
    }
    fresh = (a == NULL || a->first >= 1.0f) && (net == NULL || net->first >= share);
    if (much)
        rank = net == NULL && !port_is_it(a, from->port) ? RANK_ANYONE : RANK_LAST;
    else if (people_come_from(ep, from))
        rank = fresh ? RANK_KNOWN : RANK_OFTEN;
    else
        rank = fresh ? RANK_NEW : RANK_ANYONE;
    if (rank < RANK_OFTEN)
        jobs -= jobs / (rank == RANK_LAST ? 2u : 4u);
    if ((all && (part = hs_part(ep, now, rank)) == NULL) ||
        (ep->offload != NULL && ep->hs_jobs >= jobs)) { /* the handshake threads are behind */
        if (much)
            ep->st.rx_rate_limited++;
        else
            ep->st.rx_shed++;
        return 0;
    }
    if (half_open_room(ep, now) != 0) {
        ep->st.rx_refused++;
        return 0;
    }
    if (part != NULL)
        *part -= 1.0;
    slot_take(a, 1.0f);
    slot_take(net, share);
    return 1;
}

/* ---- endpoint lifecycle ---------------------------------------------------------------- */

tp_endpoint *tp_endpoint_new(const tp_config *cfg, uint64_t now)
{
    tp_endpoint *ep;
    size_t cap = 16;
    if (cfg == NULL || cfg->max_conns == 0 || cfg->max_conns > ((size_t)1 << 26))
        return NULL;
    ep = calloc(1, sizeof *ep);
    if (ep == NULL)
        return NULL;
    ep->cfg = *cfg;
    if (ep->cfg.max_ack_threshold > V2_MAX_ACK_THRESHOLD)
        ep->cfg.max_ack_threshold = V2_MAX_ACK_THRESHOLD;
    while (cap < 2u * cfg->max_conns + 2u && cap < 1024u)
        cap *= 2u; /* tab_fit grows them */
    ep->tab_cap = cap;
    ep->cid_tab = calloc(cap, sizeof *ep->cid_tab);
    ep->eph_tab = calloc(cap, sizeof *ep->eph_tab);
    ep->ipslots = TP_IPSLOTS;
    ep->iptab = cfg->accept_incoming ? calloc(ep->ipslots, sizeof *ep->iptab) : NULL;
    ep->retired = cfg->accept_incoming ? calloc(TP_RETIRED, sizeof *ep->retired) : NULL;
    ep->tw_slot = calloc(TP_WHEEL_SLOTS, sizeof *ep->tw_slot);
    if (ep->cid_tab == NULL || ep->eph_tab == NULL || ep->tw_slot == NULL ||
        (cfg->accept_incoming && (ep->iptab == NULL || ep->retired == NULL))) {
        tp_endpoint_free(ep);
        return NULL;
    }
    knock_key(ep->knock, cfg->static_key.pub);
    mark_key(ep->marks, cfg->static_key.priv);
    ep->start = now;
    ep->now = now;
    ep->tw_cursor = now / TP_WHEEL_US;
    ep_random(ep, ep->hash_key, sizeof ep->hash_key);
    ep_random(ep, ep->ck_secret, sizeof ep->ck_secret);
    ep_random(ep, ep->ck_kid, 1);
    ep->ck_kid[1] = (uint8_t)(ep->ck_kid[0] - 1u);
    ep->ck_rotated = now;
    return ep;
}

void tp_endpoint_free(tp_endpoint *ep)
{
    size_t i;
    if (ep == NULL)
        return;
    ep_gc(ep);
    if (ep->cid_tab != NULL)
        for (i = 0; i < ep->tab_cap; i++)
            if (ep->cid_tab[i] != NULL)
                conn_free(ep->cid_tab[i]);
    free(ep->cid_tab);
    free(ep->eph_tab);
    free(ep->tw_slot);
    free(ep->iptab);
    free(ep->retired);
    crypto_wipe_mem(ep->ck_secret, sizeof ep->ck_secret);
    crypto_wipe_mem(ep->marks, sizeof ep->marks);
    crypto_wipe_mem(&ep->cfg.static_key, sizeof ep->cfg.static_key);
    free(ep);
}

void tp_endpoint_get_stats(const tp_endpoint *ep, tp_endpoint_stats *st)
{
    *st = ep->st;
    st->conns = ep->nconns;
    st->half_open = ep->nhalf;
    st->hs_pending = ep->hs_jobs;
}

int tp_endpoint_any(const tp_endpoint *ep, int (*is)(const void *user))
{
    size_t i, left = ep->nconns;
    for (i = 0; left > 0 && i < ep->tab_cap; i++) {
        if (ep->cid_tab[i] == NULL)
            continue;
        if (ep->cid_tab[i]->user != NULL && is(ep->cid_tab[i]->user))
            return 1;
        left--;
    }
    return 0;
}

/* ---- client handshake ---------------------------------------------------------------- */

/* Start (or restart, on failover) the handshake with the current server:
 * INITIALs with a knock and without message 1 until a RETRY brings a cookie. */
static int client_begin_handshake(tp_conn *c, uint64_t now)
{
    const tp_peer *srv = &c->servers[c->server_idx];
    c->addr = srv->addr;
    if (knock_make(c->token, srv->pub, c->ep->cfg.version, c->local_cid) != 0)
        return -1;
    c->token_len = TP_KNOCK_LEN;
    c->retries = 0;
    c->hs_blob_len = 0;
    if (c->hs != NULL)
        crypto_wipe_mem(c->hs, sizeof *c->hs);
    c->state = CS_CLIENT_INITIAL;
    c->hs_send_now = 1;
    c->hs_next_send = now;
    c->last_rx = now;
    return 0;
}

/* Message 1 for the cookie in c->token (a fresh ephemeral each time). */
static int client_write_msg1(tp_conn *c)
{
    tp_endpoint *ep = c->ep;
    const tp_peer *srv = &c->servers[c->server_idx];
    uint8_t pro[PROLOGUE_MAX], epriv[32], pl[9 + TP_MAX_RESUME + TP_MAX_HELLO];
    noise_keypair e;
    size_t pll, n, prl;
    if (c->hs == NULL) {
        c->hs = malloc(sizeof *c->hs);
        if (c->hs == NULL)
            return -1;
    }
    if (c->hs_blob == NULL) {
        c->hs_blob = malloc(sizeof pl + NOISE_IK_MSG1_OVERHEAD);
        if (c->hs_blob == NULL)
            return -1;
    }
    c->hs_blob_len = 0;
    prl = prologue(pro, ep->cfg.version, c->token, c->token_len);
    if (noise_ik_init(c->hs, NOISE_INITIATOR, &ep->cfg.static_key, srv->pub, pro, prl) != 0)
        return -1;
    ep_random(ep, epriv, sizeof epriv);
    noise_keypair_from_private(&e, epriv);
    noise_ik_set_ephemeral(c->hs, &e);
    store_be64(pl, c->local_cid);
    pl[8] = (uint8_t)c->resume_len;
    memcpy(pl + 9, c->resume, c->resume_len);
    if (c->hello_len)
        memcpy(pl + 9 + c->resume_len, c->hello, c->hello_len);
    pll = 9u + c->resume_len + c->hello_len;
    n = 0;
    if (noise_ik_write_message(c->hs, pl, pll, c->hs_blob, sizeof pl + NOISE_IK_MSG1_OVERHEAD, &n) != 0)
        n = 0;
    crypto_wipe_mem(epriv, sizeof epriv);
    crypto_wipe_mem(&e, sizeof e);
    if (n == 0)
        return -1;
    c->hs_blob_len = n;
    return 0;
}

size_t ep_client_initial(tp_conn *c, uint64_t now, uint8_t *out, size_t cap)
{
    size_t n;
    (void)now;
    n = v2_write_initial(out, cap, c->ep->cfg.version, 0, c->local_cid, c->token, c->token_len, c->hs_blob,
                         c->hs_blob_len);
    if (n) {
        c->ep->st.tx_packets++;
        c->ep->st.tx_bytes += n;
    }
    return n;
}

/* The connection starts over, with servers[idx]. */
static void client_move(tp_conn *c, uint64_t now, size_t idx)
{
    tp_endpoint *ep = c->ep;
    tp_event ev;
    if (c->state == CS_ESTABLISHED)
        conn_drop_datagrams(c);
    if (c->state != CS_ESTABLISHED && c->state != CS_CLIENT_INITIAL)
        return; /* closed by a callback */
    tab_remove(ep, ep->cid_tab, key_cid, c);
    conn_reset_transport(c, now);
    c->server_idx = idx < c->nservers ? idx : 0;
    c->local_cid = ep_new_cid(ep);
    tab_insert(ep, ep->cid_tab, key_cid, c);
    if (client_begin_handshake(c, now) != 0) {
        conn_close_why(c, now, TP_CLOSE_INTERNAL, TR(common_transport_handshake_failed));
        return;
    }
    memset(&ev, 0, sizeof ev);
    ev.type = TP_EV_FAILOVER;
    ev.server_index = c->server_idx;
    ev.addr = c->addr;
    ep_emit(c, &ev);
    ep_update(c);
}

void ep_client_failover(tp_conn *c, uint64_t now) { client_move(c, now, (c->server_idx + 1u) % c->nservers); }

/* Another list may have come meanwhile without this server in it: then its
 * place is the one before the first, and that one is next. */
void ep_client_again(tp_conn *c, uint64_t now)
{
    c->ep->st.unknown_moves++;
    client_move(c, now, tp_addr_eq(&c->addr, &c->servers[c->server_idx].addr) ? c->server_idx : c->server_idx + 1u);
}

int tp_conn_set_servers(tp_conn *c, const tp_peer *servers, size_t nservers)
{
    tp_peer *ns;
    size_t i, cur = SIZE_MAX;
    if (c == NULL || !c->initiator || servers == NULL || nservers == 0 || nservers > 64)
        return -1;
    ns = malloc(nservers * sizeof *ns);
    if (ns == NULL)
        return -1;
    memcpy(ns, servers, nservers * sizeof *ns);
    for (i = 0; i < nservers && cur == SIZE_MAX; i++)
        if (tp_addr_eq(&ns[i].addr, &c->servers[c->server_idx].addr) &&
            memcmp(ns[i].pub, c->servers[c->server_idx].pub, sizeof ns[i].pub) == 0)
            cur = i;
    free(c->servers);
    c->servers = ns;
    c->nservers = nservers;
    /* Not in the list: the next failover goes to entry 0. */
    c->server_idx = cur != SIZE_MAX ? cur : nservers - 1u;
    return 0;
}

void tp_conn_migrate(tp_conn *c, uint64_t now)
{
    if (c == NULL || !c->initiator)
        return;
    ep_client_failover(c, now);
}

void tp_conn_kick(tp_conn *c, uint64_t now)
{
    if (c == NULL || c->state != CS_CLIENT_INITIAL)
        return;
    if (now > c->ep->now)
        c->ep->now = now;
    c->hs_rto = 0;
    c->hs_send_now = 1;
    ep_update(c);
}

tp_conn *tp_endpoint_connect(tp_endpoint *ep, uint64_t now, const tp_peer *servers, size_t nservers,
                             const void *hello, size_t hello_len, const void *resume, size_t resume_len,
                             void *user)
{
    tp_conn *c;
    if (ep == NULL || servers == NULL || nservers == 0 || nservers > 64 || hello_len > TP_MAX_HELLO ||
        resume_len > TP_MAX_RESUME || ep->nconns >= ep->cfg.max_conns || tab_fit(ep) != 0)
        return NULL;
    ep_clock(ep, now);
    c = conn_new(ep, 1, now);
    if (c == NULL)
        return NULL;
    c->servers = malloc(nservers * sizeof *c->servers);
    c->hello = malloc(hello_len ? hello_len : 1u);
    if (c->servers == NULL || c->hello == NULL) {
        conn_free(c);
        return NULL;
    }
    memcpy(c->servers, servers, nservers * sizeof *servers);
    c->nservers = nservers;
    if (hello_len)
        memcpy(c->hello, hello, hello_len);
    c->hello_len = hello_len;
    if (resume_len)
        memcpy(c->resume, resume, resume_len);
    c->resume_len = resume_len;
    c->user = user;
    c->app_knows = 1;
    c->local_cid = ep_new_cid(ep);
    if (client_begin_handshake(c, now) != 0) {
        conn_free(c);
        return NULL;
    }
    tab_insert(ep, ep->cid_tab, key_cid, c);
    c->inext = ep->begun;
    if (c->inext != NULL)
        c->inext->iprev = c;
    ep->begun = c;
    ep->nconns++;
    ep->st.handshakes_started++;
    ep_update(c);
    return c;
}

/* Report the connection's packet keys to the key log, if one is configured. */
static void conn_keylog(tp_conn *c)
{
    tp_endpoint *ep = c->ep;
    if (ep->cfg.keylog == NULL)
        return;
    ep->cfg.keylog(ep->cfg.ud, c->local_cid, c->rx_key);
    ep->cfg.keylog(ep->cfg.ud, c->remote_cid, c->tx_key);
}

static void client_handshake(tp_conn *c, uint64_t now, const v2_header *h)
{
    tp_endpoint *ep = c->ep;
    noise_handshake tmp;
    uint8_t pl[V2_MAX_PACKET];
    size_t pll = 0;
    tp_event ev;
    tmp = *c->hs; /* a forged message must not disturb the real handshake */
    if (noise_ik_read_message(&tmp, h->body, h->body_len, pl, sizeof pl, &pll) != 0 || pll < 8 ||
        (noise_ik_handshake_hash(&tmp, c->hs_hash), noise_ik_split(&tmp, c->tx_key, c->rx_key)) != 0) {
        crypto_wipe_mem(&tmp, sizeof tmp);
        ep->st.rx_auth_failed++;
        return;
    }
    crypto_wipe_mem(&tmp, sizeof tmp);
    crypto_wipe_mem(c->hs, sizeof *c->hs);
    free(c->hs);
    c->hs = NULL;
    free(c->hs_blob);
    c->hs_blob = NULL;
    c->hs_blob_len = 0;
    c->remote_cid = load_be64(pl);
    memcpy(c->remote_static, c->servers[c->server_idx].pub, 32);
    conn_keylog(c);
    c->state = CS_ESTABLISHED;
    c->hs_rto = 0; /* a later failover starts its handshake at the fast rate */
    c->last_rx = now;
    c->ping_pending = 1;
    c->time_next_req = now;
    c->time_reqs = 0;
    ep->st.handshakes_completed++;
    memset(&ev, 0, sizeof ev);
    ev.type = TP_EV_ESTABLISHED;
    ev.data = pl + 8;
    ev.len = pll - 8u;
    ev.remote_static = c->remote_static;
    ev.addr = c->addr;
    ev.server_index = c->server_idx;
    ep_emit(c, &ev);
    ep_update(c);
}

/* ---- server handshake ------------------------------------------------------------------- */

static void send_retry(tp_endpoint *ep, uint64_t now, const tp_addr *from, const v2_header *h)
{
    uint8_t tok[COOKIE_LEN], pkt[TP_STATELESS_MAX];
    size_t n;
    cookie_make(ep, now, from, tok);
    n = v2_write_retry(pkt, sizeof pkt, ep->cfg.version, h->scid, 0, tok, sizeof tok);
    if (n) {
        stateless_push(ep, from, pkt, n);
        ep->st.retries_sent++;
    }
}

/* A packet of a connection that is not here: the server was restarted, or gave
 * the client up. Say so, shorter than what was asked, and never more than
 * unknown_per_s and part of the queue, which RETRY needs too. A stranger, who
 * made the connection ID up, hears nothing. */
static void send_unknown(tp_endpoint *ep, uint64_t now, const tp_addr *from, uint64_t cid)
{
    uint8_t pkt[V2_UNKNOWN_LEN];
    double rate = ep->cfg.unknown_per_s, burst = rate / 4.0 > 1.0 ? rate / 4.0 : 1.0;
    size_t n;
    if (!ep->cfg.accept_incoming || rate <= 0.0 || now < ep->busy_until || ep->stl_n >= TP_STATELESS_Q / 2u)
        return;
    if (ep->unk_refill == 0)
        ep->unk_tokens = burst;
    else if (now > ep->unk_refill)
        ep->unk_tokens += (double)(now - ep->unk_refill) / 1e6 * rate;
    if (ep->unk_tokens > burst)
        ep->unk_tokens = burst;
    ep->unk_refill = now;
    if (ep->unk_tokens < 1.0)
        return;
    if (ep->cfg.hidden && !cid_ours(ep, cid))
        return;
    ep->unk_tokens -= 1.0;
    n = v2_write_unknown(pkt, sizeof pkt, cid);
    stateless_push(ep, from, pkt, n);
    ep->st.unknown_sent++;
}

/* The answer to it. The ID in it is the server's, so only the few
 * connections that this side began are looked through. */
static void on_unknown(tp_endpoint *ep, uint64_t now, const tp_addr *from, uint64_t cid)
{
    tp_conn *c;
    for (c = ep->begun; c != NULL; c = c->inext)
        if (c->state == CS_ESTABLISHED && c->remote_cid == cid && tp_addr_eq(&c->addr, from)) {
            conn_unknown(c, now);
            ep_update(c);
            return;
        }
}

/* ---- the key work, on any thread ---------------------------------------------------------- */

void tp_hs_job_run(tp_hs_job *j)
{
    uint8_t pro[PROLOGUE_MAX];
    noise_keypair e;
    size_t pll = 0;
    j->status = TPJ_AUTH;
    if (noise_ik_init(&j->hs, NOISE_RESPONDER, &j->static_key, NULL, pro,
                      prologue(pro, j->version, j->token, j->token_len)) != 0 ||
        noise_ik_read_message(&j->hs, j->msg, j->msg_len, j->pl, sizeof j->pl, &pll) != 0)
        goto out;
    j->pll = pll;
    if (pll < 9 || load_be64(j->pl) != j->scid || j->pl[8] > TP_MAX_RESUME || 9u + j->pl[8] > pll ||
        pll - 9u - j->pl[8] > TP_MAX_HELLO) {
        j->status = TPJ_MALFORMED;
        goto out;
    }
    noise_keypair_from_private(&e, j->epriv);
    noise_ik_set_ephemeral(&j->hs, &e);
    crypto_wipe_mem(&e, sizeof e);
    if (noise_ik_write_prepare(&j->hs) != 0)
        goto out;
    j->status = TPJ_OK;
out:
    crypto_wipe_mem(&j->static_key, sizeof j->static_key);
    crypto_wipe_mem(j->epriv, sizeof j->epriv);
    if (j->status != TPJ_OK) {
        crypto_wipe_mem(&j->hs, sizeof j->hs);
        crypto_wipe_mem(j->pl, sizeof j->pl);
    }
}

static void job_free(tp_hs_job *j)
{
    crypto_wipe_mem(j, sizeof *j);
    free(j);
}

void tp_hs_job_discard(tp_hs_job *j)
{
    if (j != NULL)
        job_free(j);
}

void tp_endpoint_set_offload(tp_endpoint *ep, tp_offload_fn fn, void *ud, size_t max_pending)
{
    ep->offload = fn;
    ep->offload_ud = ud;
    ep->max_hs_jobs = max_pending ? max_pending : 1u;
}

void tp_endpoint_set_busy(tp_endpoint *ep, uint64_t until) { ep->busy_until = until; }

/* ---- server handshake: finishing, on the endpoint's thread ------------------------------------ */

/* The key work is done (or failed): ask the application, write message 2,
 * and the connection waits for the client's first short packet. */
static void server_finish(tp_endpoint *ep, uint64_t now, tp_conn *c, tp_hs_job *j)
{
    uint8_t reply[TP_MAX_REPLY], m2pl[8 + TP_MAX_REPLY], m2[8 + TP_MAX_REPLY + NOISE_IK_MSG2_OVERHEAD];
    size_t rl, hello_len, reply_len = 0, m2len = 0, n;
    const uint8_t *resume, *hello;
    void *user = NULL;
    uint8_t *pkt;
    (void)now;
    if (j->status != TPJ_OK) {
        if (j->status == TPJ_MALFORMED)
            ep->st.rx_malformed++;
        else
            ep->st.rx_auth_failed++;
        ep_kill(c);
        return;
    }
    rl = j->pl[8];
    resume = j->pl + 9;
    hello = j->pl + 9 + rl;
    hello_len = j->pll - 9u - rl;
    if (ep->cfg.on_accept != NULL) {
        tp_accept_info info;
        info.remote_static = noise_ik_remote_static(&j->hs);
        info.addr = &c->addr;
        info.payload = hello;
        info.len = hello_len;
        info.resume = resume;
        info.resume_len = rl;
        if (ep->cfg.on_accept(ep->cfg.ud, &info, reply, sizeof reply, &reply_len, &user) != 0 ||
            reply_len > sizeof reply) {
            ep->st.rx_refused++;
            ep_kill(c);
            return;
        }
    }
    c->user = user;
    c->app_knows = ep->cfg.on_accept != NULL;
    memcpy(c->remote_static, noise_ik_remote_static(&j->hs), 32);
    store_be64(m2pl, c->local_cid);
    if (reply_len)
        memcpy(m2pl + 8, reply, reply_len);
    pkt = malloc(V2_LONG_HEADER_LEN + 2u + sizeof m2);
    c->est_payload = malloc(hello_len ? hello_len : 1u);
    c->est_resume = malloc(rl ? rl : 1u);
    if (pkt == NULL || c->est_payload == NULL || c->est_resume == NULL ||
        noise_ik_write_message(&j->hs, m2pl, 8u + reply_len, m2, sizeof m2, &m2len) != 0 ||
        (noise_ik_handshake_hash(&j->hs, c->hs_hash), noise_ik_split(&j->hs, c->tx_key, c->rx_key)) != 0 ||
        (n = v2_write_handshake(pkt, V2_LONG_HEADER_LEN + 2u + sizeof m2, ep->cfg.version, c->remote_cid,
                                c->local_cid, m2, m2len)) == 0) {
        free(pkt);
        /* The application accepted it: it hears of the end (CLOSED). */
        conn_close_why(c, now, TP_CLOSE_INTERNAL, TR(common_transport_handshake_failed));
        return;
    }
    if (hello_len)
        memcpy(c->est_payload, hello, hello_len);
    c->est_payload_len = hello_len;
    if (rl)
        memcpy(c->est_resume, resume, rl);
    c->est_resume_len = rl;
    c->hs_blob = pkt;
    c->hs_blob_len = n;
    c->hs_send_now = 1;
    c->state = CS_SERVER_HANDSHAKE;
    conn_keylog(c);
    ep_update(c);
}

void tp_endpoint_handshake_done(tp_endpoint *ep, uint64_t now, tp_hs_job *j)
{
    tp_conn *c = j->conn;
    ep_clock(ep, now);
    if (ep->hs_jobs > 0)
        ep->hs_jobs--;
    if (c != NULL && c->state == CS_SERVER_PENDING)
        server_finish(ep, ep->now, c, j);
    job_free(j);
    ep_gc(ep);
}

/* ---- server handshake: the INITIAL ------------------------------------------------------------- */

/* No valid cookie: may its sender have one? Whoever has our public key may, and
 * whoever had a cookie from us before. */
static void server_no_cookie(tp_endpoint *ep, uint64_t now, const tp_addr *from, const v2_header *h,
                             const uint8_t *data, size_t len)
{
    if (!knock_ok(ep->knock, data, len)) {
        if (ep->cfg.hidden && !cookie_ours(ep, h->token, h->token_len)) {
            ep->st.rx_no_key++; /* not a word */
            return;
        }
        if (h->token_len)
            ep->st.rx_bad_cookie++;
    }
    send_retry(ep, now, from, h);
}

static void server_initial(tp_endpoint *ep, uint64_t now, const tp_addr *from, const v2_header *h, const uint8_t *data,
                           size_t len)
{
    tp_conn *c, *old;
    tp_hs_job *j;

    if (!ep->cfg.accept_incoming)
        return;
    if (now < ep->busy_until && !people_come_from(ep, from)) {
        /* Overloaded: not even a RETRY. The client backs off and retries. */
        ep->st.rx_shed++;
        return;
    }
    /* The cookie comes first: nothing in message 1 is even looked at, and
     * no state exists, until the client has shown it receives at its address. */
    if (h->token_len == 0 || !cookie_valid(ep, now, from, h->token, h->token_len)) {
        server_no_cookie(ep, now, from, h, data, len);
        return;
    }
    if (h->body_len < NOISE_IK_MSG1_OVERHEAD + 9u || h->body_len > sizeof j->msg) {
        ep->st.rx_malformed++;
        return;
    }
    old = find_eph(ep, h->body);
    if (old != NULL) {
        /* A retransmitted INITIAL (our HANDSHAKE was lost): send it again,
         * or (key work still out) let the HANDSHAKE on its way answer it.
         * Anything else with a known ephemeral is a replay. */
        if (old->state == CS_SERVER_HANDSHAKE && tp_addr_eq(&old->addr, from)) {
            old->hs_send_now = 1;
            ep_update(old);
        } else if (!(old->state == CS_SERVER_PENDING && tp_addr_eq(&old->addr, from))) {
            ep->st.rx_replayed++;
        }
        return;
    }
    if (retired_seen(ep, h->body)) {
        ep->st.rx_replayed++;
        return;
    }
    if (ep->nconns >= ep->cfg.max_conns || tab_fit(ep) != 0) {
        ep->st.rx_refused++;
        return;
    }
    if (ep->cfg.admit != NULL && ep->cfg.admit(ep->cfg.ud, from) != 0) {
        ep->st.rx_admit_refused++;
        return;
    }
    if (!handshake_ok(ep, now, from))
        return;
    j = malloc(sizeof *j);
    c = j != NULL ? conn_new(ep, 0, now) : NULL;
    if (c == NULL) {
        free(j);
        return;
    }
    ep->st.handshakes_started++;
    /* The connection waits (half-open, in the tables, so retransmits and
     * replays of this INITIAL are recognized) while the key work runs. */
    c->local_cid = new_marked_cid(ep);
    c->remote_cid = h->scid;
    c->addr = *from;
    memcpy(c->eph, h->body, 32);
    c->state = CS_SERVER_PENDING;
    half_open_add(ep, c);
    tab_insert(ep, ep->cid_tab, key_cid, c);
    tab_insert(ep, ep->eph_tab, key_eph, c);
    c->in_eph_tab = 1;
    ep->nconns++;

    j->conn = c;
    j->static_key = ep->cfg.static_key;
    ep_random(ep, j->epriv, sizeof j->epriv);
    j->version = ep->cfg.version;
    j->scid = h->scid;
    j->token_len = h->token_len;
    memcpy(j->token, h->token, h->token_len);
    j->msg_len = h->body_len;
    memcpy(j->msg, h->body, h->body_len);
    j->status = TPJ_AUTH;
    j->pll = 0;
    ep->hs_jobs++;
    if (ep->offload != NULL && ep->offload(ep->offload_ud, j) == 0)
        return;
    tp_hs_job_run(j);
    tp_endpoint_handshake_done(ep, now, j);
}

/* ---- datagram in ---------------------------------------------------------------------- */

static int version_listed(const v2_header *h, uint32_t v)
{
    size_t i;
    for (i = 0; i < h->nversions; i++)
        if (h->versions[i] == v)
            return 1;
    return 0;
}

void tp_endpoint_receive(tp_endpoint *ep, uint64_t now, const tp_addr *from, const uint8_t *data, size_t len)
{
    v2_header h;
    tp_conn *c;
    ep_clock(ep, now);
    ep->st.rx_packets++;
    ep->st.rx_bytes += len;
    cookie_rotate(ep, now);
    if (len == 0 || len > V2_MAX_PACKET) {
        ep->st.rx_malformed++;
        return;
    }
    if ((data[0] & 0xC0u) == V2_FORM_SHORT) {
        uint64_t dcid;
        if (v2_peek_dcid(data, len, &dcid) != 0) {
            ep->st.rx_malformed++;
            return;
        }
        c = find_cid(ep, dcid); /* before any parsing or crypto */
        if (c == NULL) {
            ep->st.rx_unknown_cid++;
            send_unknown(ep, now, from, dcid);
            return;
        }
        if (v2_parse_header(data, len, &h) != 0) {
            ep->st.rx_malformed++;
            return;
        }
        conn_receive_short(c, now, from, data, len, &h);
        ep_gc(ep);
        return;
    }
    if (v2_parse_header(data, len, &h) != 0) {
        ep->st.rx_malformed++;
        return;
    }
    if (h.type == V2_PKT_UNKNOWN) {
        on_unknown(ep, now, from, h.dcid);
        ep_gc(ep);
        return;
    }
    if (h.type == V2_PKT_VERSION) {
        c = find_cid(ep, h.dcid);
        if (c != NULL && c->initiator && c->state == CS_CLIENT_INITIAL && !version_listed(&h, ep->cfg.version))
            conn_close_why(c, now, TP_CLOSE_VERSION, TR(common_transport_no_common_version));
        ep_gc(ep);
        return;
    }
    if (h.version != ep->cfg.version) {
        ep->st.rx_bad_version++;
        /* Answer only full-size INITIALs, with fewer bytes, and only with a
         * knock: that is the same in every version. */
        if (!ep->cfg.accept_incoming || h.type != V2_PKT_INITIAL || len < V2_INITIAL_SIZE)
            return;
        if (ep->cfg.hidden && !knock_ok(ep->knock, data, len)) {
            ep->st.rx_no_key++;
        } else {
            uint8_t pkt[TP_STATELESS_MAX];
            uint32_t v = ep->cfg.version;
            size_t n = v2_write_version(pkt, sizeof pkt, h.scid, h.dcid, &v, 1);
            if (n) {
                stateless_push(ep, from, pkt, n);
                ep->st.versions_sent++;
            }
        }
        return;
    }
    switch (h.type) {
    case V2_PKT_INITIAL:
        server_initial(ep, now, from, &h, data, len);
        break;
    case V2_PKT_RETRY:
        c = find_cid(ep, h.dcid);
        if (c != NULL && c->initiator && c->state == CS_CLIENT_INITIAL && c->retries < MAX_RETRIES &&
            h.token_len > 0) {
            memcpy(c->token, h.token, h.token_len);
            c->token_len = h.token_len;
            c->retries++;
            if (client_write_msg1(c) != 0) {
                conn_close_why(c, now, TP_CLOSE_INTERNAL, TR(common_transport_handshake_failed));
            } else {
                c->hs_send_now = 1;
                ep_update(c);
            }
        }
        break;
    case V2_PKT_HANDSHAKE:
        c = find_cid(ep, h.dcid);
        if (c != NULL && c->initiator && c->state == CS_CLIENT_INITIAL && c->hs != NULL && c->hs_blob_len)
            client_handshake(c, now, &h);
        break;
    default:
        break;
    }
    ep_gc(ep);
}

/* ---- datagrams out and timers --------------------------------------------------------- */

size_t tp_endpoint_send(tp_endpoint *ep, uint64_t now, uint8_t *out, size_t cap, tp_addr *to)
{
    ep_clock(ep, now);
    if (cap < V2_MAX_PACKET)
        return 0;
    if (ep->stl_n) {
        tp_stateless *s = &ep->stl[ep->stl_head];
        size_t n = s->len;
        memcpy(out, s->b, n);
        *to = s->to;
        ep->stl_head = (ep->stl_head + 1u) % TP_STATELESS_Q;
        ep->stl_n--;
        ep->st.tx_packets++;
        ep->st.tx_bytes += n;
        return n;
    }
    while (ep->ready_head != NULL) {
        tp_conn *c = ep->ready_head;
        int hs = c->state == CS_SERVER_HANDSHAKE;
        size_t n = conn_produce(c, now, out, cap, to);
        if (n) {
            if (hs) {
                ep->st.tx_packets++;
                ep->st.tx_bytes += n;
            }
            /* round robin: let others go before this one sends again */
            if (c->in_ready) {
                ready_remove(c);
                ep_ready(c);
            }
            update_timer(c);
            ep_gc(ep);
            return n;
        }
        ready_remove(c);
        update_timer(c);
    }
    ep_gc(ep);
    return 0;
}

uint64_t tp_endpoint_next_timeout(const tp_endpoint *ep)
{
    if (ep->stl_n || ep->ready_head != NULL)
        return ep->now;
    if (ep->ntimers == 0)
        return UINT64_MAX;
    /* Non-empty slots from the cursor on, in order; in the first with a
     * deadline of this round of the wheel, the earliest (deadlines of later
     * rounds wait in the same slots). */
    {
        size_t base = tw_slot_of(ep->tw_cursor), off = 0;
        long k = tw_next_slot(ep, base);
        while (k >= 0) {
            size_t o = ((size_t)k - base) & (TP_WHEEL_SLOTS - 1u);
            uint64_t slot_ms = ep->tw_cursor + o, best = UINT64_MAX;
            const tp_conn *c;
            if (o < off)
                break; /* came round */
            for (c = ep->tw_slot[k]; c != NULL; c = c->tw_next)
                if (c->deadline / TP_WHEEL_US <= slot_ms && c->deadline < best)
                    best = c->deadline;
            if (best != UINT64_MAX)
                return best;
            off = o + 1u;
            if (off >= TP_WHEEL_SLOTS)
                break;
            k = tw_next_slot(ep, tw_slot_of(ep->tw_cursor + off));
        }
    }
    /* Only later rounds: wake when the wheel has come round once. */
    return (ep->tw_cursor + TP_WHEEL_SLOTS - 1u) * TP_WHEEL_US;
}

void tp_endpoint_on_timeout(tp_endpoint *ep, uint64_t now)
{
    tp_conn *batch = NULL, *c;
    ep_clock(ep, now);
    cookie_rotate(ep, now);
    if (ep->tw_slot != NULL) {
        uint64_t now_ms = now / TP_WHEEL_US, ms, from = ep->tw_cursor;
        /* Visit each passed slot once (a whole round at most), taking out
         * what is due; deadlines of later rounds stay where they are. After
         * a jump of more than a round (a stopped process), entries due long
         * ago are not in the slot tw_unlink would compute from the cursor,
         * so they are taken out of the slot being visited. */
        if (now_ms >= from + TP_WHEEL_SLOTS)
            from = now_ms + 1u - TP_WHEEL_SLOTS;
        for (ms = from; ms <= now_ms; ms++) {
            size_t k = tw_slot_of(ms);
            tp_conn *x, *nx;
            if (!(ep->tw_bits[k / 64u] & ((uint64_t)1 << (k % 64u)))) {
                long nk = tw_next_slot(ep, k);
                uint64_t skip;
                if (nk < 0)
                    break;
                skip = ((size_t)nk - k) & (TP_WHEEL_SLOTS - 1u);
                if (skip == 0 || ms + skip > now_ms)
                    break;
                ms += skip - 1u;
                continue;
            }
            for (x = ep->tw_slot[k]; x != NULL; x = nx) {
                nx = x->tw_next;
                if (x->deadline <= now) {
                    tw_unlink_at(ep, x, k);
                    x->deadline = UINT64_MAX;
                    x->tnext = batch;
                    batch = x;
                }
            }
        }
        /* Entries left in passed slots belong to later rounds and stay in
         * their own slots; past deadlines set from now on go in now_ms's. */
        ep->tw_cursor = now_ms;
    }
    while (batch != NULL) {
        c = batch;
        batch = c->tnext;
        c->tnext = NULL;
        if (c->state == CS_DEAD)
            continue;
        conn_on_timer(c, now);
        ep_update(c);
    }
    ep_gc(ep);
}

uint64_t tp_endpoint_now(const tp_endpoint *ep) { return ep->now; }

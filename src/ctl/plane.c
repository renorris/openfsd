/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* ctl data plane: positions and reliable messages between edges, directly
 * or through relays (see ctl.h).
 *
 * Per peer edge, one path at a time carries everything we send it (so
 * ordering holds): direct, or through a relay. Every path we might use is
 * probed every 250 ms; the current one is abandoned when it has been
 * silent for 750 ms, for the first path in preference order that answers.
 *
 * Reliable messages (BIND, UNBIND, WANT, ROUTE) carry a sequence number
 * and are kept until the peer acknowledges them; after a path switch, or a
 * second without progress, all of them go again (the receiver takes only
 * the next one in sequence). Positions are datagrams with latest-state
 * reliability: each publication's newest state is sent again if it is not
 * acknowledged within 250 ms; the receiver keeps only newer states.
 *
 * Every message carries both ends' incarnations: a restarted peer is seen
 * at once, and everything toward it starts over. */
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/text.h"
#include "ctl/edge.h"
#include "net/udp.h"
#include "text/server.h"
#include "transport/driver.h"
#include "v2/msg.h"

#define PATH_DEAD_US CTL_PATH_DEAD_US
#define PATH_BACK_US 1500000u     /* a preferred path answers this long before we go back to it */
#define RTO_US 1000000u
#define LSR_MS 250u
#define BODY_MAX 1100u
#define SAME_LIFE 4096u           /* incarnations this close are one process that started over (my_inc) */

/* Our incarnation toward one peer: bumped when we drop what we knew of it,
 * so it starts both streams over with us too. */
static uint32_t my_inc(ctl_edge *e, const ctl_peer *p) { return ((uint32_t)e->c->inc + (p->gen << 1)) | 1u; }

/* ---- peers and the directory --------------------------------------------------------------------- */

static ctl_peer *peer_by_id(ctl_edge *e, uint16_t id)
{
    size_t i;
    for (i = 0; i < e->npeers; i++)
        if (e->peers[i]->used && e->peers[i]->id == id)
            return e->peers[i];
    return NULL;
}

static int peer_index(ctl_edge *e, const ctl_peer *p)
{
    size_t i;
    for (i = 0; i < e->npeers; i++)
        if (e->peers[i] == p)
            return (int)i;
    return -1;
}

int plane_dir_key_ok(ctl_edge *e, uint16_t id, const uint8_t key[32])
{
    ctl_peer *p = peer_by_id(e, id);
    return p != NULL && (p->flags & CTL_DF_ALIVE) && memcmp(p->addr.pub, key, 32) == 0;
}

static int alive(const ctl_peer *p) { return p->used && ((p->flags & CTL_DF_ALIVE) || p->dp_keep); }
int plane_alive(const ctl_peer *p) { return alive(p); }
uint32_t plane_my_inc(ctl_edge *e, const ctl_peer *p) { return my_inc(e, p); }

#define DP_KEEP_US 1500000u     /* a peer the core lost stays while it answered within this */
#define CELLS_OLD_US 10000000u  /* after a full subscription push, old subscriptions count this long */

/* It answered on some path lately. */
static int dp_alive(const ctl_peer *p, uint64_t now)
{
    size_t i;
    for (i = 0; i <= CTL_MAX_PEERS; i++)
        if (p->pong_us[i] != 0 && now - p->pong_us[i] < DP_KEEP_US)
            return 1;
    return 0;
}

static void rent_gone(ctl_edge *e, ctl_rent *r, uint32_t now);
static void tx_reset(ctl_edge *e, ctl_peer *p);
static void rx_reset(ctl_edge *e, ctl_peer *p);

static void peer_close_links(ctl_peer *p)
{
    if (p->out) {
        ctl_link *l = p->out;
        p->out = NULL;
        l->user = NULL;
        link_close(l, TE(server_ctl_log_closed_peer_gone));
    }
}

/* A peer that is gone (or restarted): its aircraft wait for adoption. */
static void peer_lost(ctl_edge *e, ctl_peer *p)
{
    uint32_t i, now = ctl_now_ms(e->c);
    for (i = 0; i < e->nrents; i++) {
        ctl_rent *x = &e->rents[i];
        if (x->used && x->alt_owner == p->id)
            x->alt_owner = 0;
    }
    for (i = 0; i < e->nrents; i++)
        if (e->rents[i].used && !e->rents[i].gone && e->rents[i].owner == p->id)
            rent_gone(e, &e->rents[i], now);
    ctl_map_free(&p->rent_by_handle);
}

/* The core says the peer is gone (or changed): drop its aircraft and start
 * both streams over, under a new incarnation so the peer does too. */
static void peer_forget(ctl_edge *e, ctl_peer *p)
{
    tx_reset(e, p);
    rx_reset(e, p);
    p->gen++;
}

/* The core says p is gone (lease expired, or a new core does not know it
 * yet). The data plane outlives the control plane: while p still answers
 * us, we keep exchanging with it; otherwise both sides start over. */
static void lost_by_core(ctl_edge *e, ctl_peer *p, uint64_t now)
{
    if (p->role == CTL_ROLE_EDGE && dp_alive(p, now)) {
        if (!p->dp_keep)
            log_info(TE(server_ctl_log_peer_kept), (unsigned)e->c->cfg.id, (unsigned)p->id);
        p->dp_keep = 1;
        return;
    }
    p->dp_keep = 0;
    peer_close_links(p);
    peer_forget(e, p);
}

void plane_on_dir(ctl_edge *e, cr *r)
{
    uint64_t now = ctl_now_us(e->c);
    uint32_t serial = cr_u32(r);
    unsigned n = cr_u8(r), i;
    size_t k;
    uint8_t seen[CTL_MAX_PEERS];
    memset(seen, 0, sizeof seen);
    for (i = 0; i < n && !r->err; i++) {
        uint16_t id = (uint16_t)cr_u16(r);
        unsigned role = cr_u8(r), flags = cr_u8(r);
        char region[CTL_REGION_MAX + 1], host[128];
        uint16_t port;
        uint8_t key[32];
        ctl_peer *p;
        udp_addr ua;
        int was;
        cr_str(r, region, sizeof region);
        cr_str(r, host, sizeof host);
        port = (uint16_t)cr_u16(r);
        cr_fix(r, key, 32);
        if (r->err)
            return;
        if (id == e->c->cfg.id && role == (e->c->relay ? CTL_ROLE_RELAY : CTL_ROLE_EDGE))
            continue;
        p = peer_by_id(e, id);
        if (p != NULL && p->role != role)
            continue; /* edge and relay numbers are separate spaces: first come */
        if (p == NULL) {
            if (e->npeers == CTL_MAX_PEERS)
                continue;
            p = calloc(1, sizeof *p);
            if (p == NULL)
                continue;
            p->used = 1;
            p->voice_path = -1;
            p->id = id;
            p->role = (uint8_t)role;
            buf_init(&p->unacked, CTL_UNACKED_MAX + 64u);
            p->ring = calloc(CTL_RING, sizeof *p->ring);
            if (role == CTL_ROLE_EDGE)
                p->cells = calloc(CTL_CELLS / 8u, 1);
            e->peers[e->npeers++] = p;
        }
        seen[peer_index(e, p)] = 1;
        was = alive(p);
        if (memcmp(p->addr.pub, key, 32) != 0 && was) {
            p->dp_keep = 0;
            peer_close_links(p);
            peer_forget(e, p);
            was = 0;
        }
        p->flags = (uint8_t)flags;
        memcpy(p->region, region, sizeof region);
        if (udp_addr_parse(&ua, host, port) == 0)
            tp_addr_from_udp(&p->addr.addr, &ua);
        memcpy(p->addr.pub, key, 32);
        if (flags & CTL_DF_ALIVE)
            p->dp_keep = 0;
        else if (was)
            lost_by_core(e, p, now);
    }
    for (k = 0; k < e->npeers; k++) {
        ctl_peer *p = e->peers[k];
        if (!seen[k] && alive(p)) {
            p->flags = 0;
            lost_by_core(e, p, now);
        }
    }
    e->dir_serial = serial;
}

void plane_on_subs(ctl_edge *e, cr *r)
{
    unsigned reset = cr_u8(r), n = cr_u16(r), i;
    size_t k;
    if (reset) {
        /* A full map (a new core, or after a reconnect): edges that have not
         * subscribed there yet keep what they had for a while. */
        uint64_t now = ctl_now_us(e->c);
        for (k = 0; k < e->npeers; k++) {
            ctl_peer *p = e->peers[k];
            if (p->cells == NULL)
                continue;
            if (p->cells_old == NULL)
                p->cells_old = malloc(CTL_CELLS / 8u);
            if (p->cells_old != NULL) {
                memcpy(p->cells_old, p->cells, CTL_CELLS / 8u);
                p->cells_old_until_us = now + CELLS_OLD_US;
            }
            memset(p->cells, 0, CTL_CELLS / 8u);
        }
    }
    for (i = 0; i < n && !r->err; i++) {
        unsigned cell = cr_u16(r), edge = cr_u16(r), on = cr_u8(r);
        ctl_peer *p;
        if (r->err || edge == e->c->cfg.id || (p = peer_by_id(e, (uint16_t)edge)) == NULL || p->cells == NULL)
            continue;
        if (on)
            p->cells[cell >> 3] = (uint8_t)(p->cells[cell >> 3] | (1u << (cell & 7u)));
        else
            p->cells[cell >> 3] = (uint8_t)(p->cells[cell >> 3] & ~(1u << (cell & 7u)));
    }
}

/* ---- paths ------------------------------------------------------------------------------------- */

/* Paths in preference order: 0 direct, 1 + i relay peers[i]. */
static size_t path_options(ctl_edge *e, const ctl_peer *p, int *opt)
{
    size_t n = 0, i;
    int pol = e->c->cfg.relay_policy;
    int relays_first = pol == CTL_RELAY_ALWAYS ||
                       (pol == CTL_RELAY_AUTO && p->region[0] && e->c->region[0] && strcmp(p->region, e->c->region) != 0);
    int pass;
    if (!relays_first)
        opt[n++] = 0;
    if (pol != CTL_RELAY_NEVER) {
        /* our region's relays, then the others */
        for (pass = 0; pass < 2; pass++) {
            for (i = 0; i < e->npeers && n < CTL_MAX_PATHS - 1u; i++) {
                ctl_peer *q = e->peers[i];
                int same = strcmp(q->region, e->c->region) == 0;
                if (q->role != CTL_ROLE_RELAY || !alive(q) || (pass == 0) != same)
                    continue;
                opt[n++] = 1 + (int)i;
            }
        }
    }
    if (relays_first)
        opt[n++] = 0;
    return n;
}

static ctl_link *path_link(ctl_edge *e, const ctl_peer *p, int path)
{
    ctl_link *l;
    if (path == 0)
        l = p->out;
    else if ((size_t)(path - 1) < e->npeers)
        l = e->peers[path - 1]->out;
    else
        l = NULL;
    return l != NULL && l->up && !l->dead ? l : NULL;
}

static int path_alive(const ctl_peer *p, int path, uint64_t now)
{
    return p->pong_us[path] != 0 && now - p->pong_us[path] < PATH_DEAD_US;
}

/* The path everything else takes, so that loss and round trip are those of
 * one path. Another one only while that cannot carry voice: its server is of
 * an older release, or its link is gone and nothing else is chosen yet. */
ctl_link *plane_voice_link(ctl_edge *e, const ctl_peer *p)
{
    ctl_link *l = path_link(e, p, p->path);
    if ((l == NULL || !l->voice) && p->voice_path >= 0)
        l = path_link(e, p, p->voice_path);
    return l != NULL && l->voice ? l : NULL;
}

int plane_voice_deaf(const ctl_peer *p) { return p->out != NULL && p->out->up && !p->out->voice; }

int plane_peer_up(ctl_edge *e, const ctl_peer *p)
{
    uint64_t now = ctl_now_us(e->c);
    if (p->role == CTL_ROLE_RELAY)
        return p->out != NULL && p->out->up;
    return alive(p) && path_alive(p, p->path, now);
}

static int send_dgram_on(ctl_edge *e, ctl_link *l, uint16_t via_dst, uint8_t type, const uint8_t *body, size_t n)
{
    if (l == NULL)
        return -1;
    if (l->role == LR_RELAY_OUT) {
        buf *b = &e->dg;
        buf_reset(b);
        cw_u16(b, via_dst);
        cw_u8(b, type);
        cw_fix(b, body, n);
        if (b->err)
            return -1;
        return link_dgram(l, CTD_RELAY, b->p, b->len);
    }
    return link_dgram(l, type, body, n);
}

static int path_dgram(ctl_edge *e, ctl_peer *p, int path, uint8_t type, const uint8_t *body, size_t n)
{
    return send_dgram_on(e, path_link(e, p, path), p->id, type, body, n);
}

static int path_msg(ctl_edge *e, ctl_peer *p, const uint8_t *msg, size_t n)
{
    ctl_link *l = path_link(e, p, p->path);
    if (l == NULL)
        return -1;
    if (l->role == LR_RELAY_OUT) {
        buf *b = &e->c->mb2;
        buf_reset(b);
        cw_u8(b, CT_RELAY);
        cw_u16(b, p->id);
        cw_fix(b, msg, n);
        return link_send_buf(l, b);
    }
    return link_send(l, msg, n);
}

/* ---- reliable messages --------------------------------------------------------------------------- */

static void e2e_transmit(ctl_edge *e, ctl_peer *p, uint32_t seq, const uint8_t *inner, size_t n)
{
    buf *b = &e->c->mb;
    buf_reset(b);
    cw_u8(b, CT_E2E);
    cw_u32(b, my_inc(e, p));
    cw_u32(b, p->their_inc32);
    cw_u32(b, seq);
    cw_u32(b, p->rx_seq);
    cw_fix(b, inner, n);
    if (!b->err) {
        uint8_t *copy = malloc(b->len);
        size_t len = b->len;
        if (copy == NULL)
            return;
        memcpy(copy, b->p, len);
        (void)path_msg(e, p, copy, len);
        free(copy);
    }
}

static void e2e_send(ctl_edge *e, ctl_peer *p, const buf *inner)
{
    uint8_t h[6];
    uint32_t seq;
    if (!p->have_inc || p->broken || inner->err || inner->len > CTL_MSG_MAX - 64u)
        return;
    seq = ++p->tx_seq;
    h[0] = (uint8_t)(seq >> 24);
    h[1] = (uint8_t)(seq >> 16);
    h[2] = (uint8_t)(seq >> 8);
    h[3] = (uint8_t)seq;
    h[4] = (uint8_t)(inner->len >> 8);
    h[5] = (uint8_t)inner->len;
    if (p->unacked.len == 0)
        p->unacked_sent_us = ctl_now_us(e->c);
    buf_put(&p->unacked, h, 6);
    buf_put(&p->unacked, inner->p, inner->len);
    if (p->unacked.err) {
        /* The peer is not taking anything: start over with it, both ways, and
         * from the tick (the v2 server may be in the middle of something). */
        log_warn(TE(server_ctl_log_peer_backlog), (unsigned)e->c->cfg.id, (unsigned)p->id);
        tx_reset(e, p);
        p->broken = 1;
        return;
    }
    e2e_transmit(e, p, seq, (const uint8_t *)inner->p, inner->len);
}

void plane_send(ctl_edge *e, ctl_peer *p, const buf *inner) { e2e_send(e, p, inner); }

static void e2e_resend(ctl_edge *e, ctl_peer *p)
{
    size_t off = 0;
    uint8_t *copy;
    size_t len = p->unacked.len;
    if (len == 0)
        return;
    copy = malloc(len);
    if (copy == NULL)
        return;
    memcpy(copy, p->unacked.p, len);
    while (off + 6u <= len) {
        uint32_t seq = (uint32_t)copy[off] << 24 | (uint32_t)copy[off + 1u] << 16 | (uint32_t)copy[off + 2u] << 8 |
                       copy[off + 3u];
        size_t n = (size_t)copy[off + 4u] << 8 | copy[off + 5u];
        if (off + 6u + n > len)
            break;
        e2e_transmit(e, p, seq, copy + off + 6u, n);
        off += 6u + n;
    }
    free(copy);
    p->unacked_sent_us = ctl_now_us(e->c);
}

static void e2e_acked(ctl_edge *e, ctl_peer *p, uint32_t ack)
{
    size_t off = 0;
    const uint8_t *q = (const uint8_t *)p->unacked.p;
    int progress = 0;
    while (off + 6u <= p->unacked.len) {
        uint32_t seq = (uint32_t)q[off] << 24 | (uint32_t)q[off + 1u] << 16 | (uint32_t)q[off + 2u] << 8 | q[off + 3u];
        size_t n = (size_t)q[off + 4u] << 8 | q[off + 5u];
        if ((int32_t)(ack - seq) < 0)
            break;
        off += 6u + n;
        progress = 1;
    }
    if (off > 0) {
        memmove(p->unacked.p, p->unacked.p + off, p->unacked.len - off);
        p->unacked.len -= off;
    }
    if (progress)
        p->unacked_sent_us = ctl_now_us(e->c);
}

/* ---- publications (our aircraft at a peer) ----------------------------------------------------- */

static void ext_demand_update(ctl_edge *e, uint32_t slot)
{
    size_t i;
    uint8_t tier = V2_TIER_NOBODY;
    v2_demand atc;
    int have_atc = 0, some_far = 0;
    for (i = 0; i < e->npeers; i++) {
        ctl_peer *p = e->peers[i];
        uint32_t h;
        ctl_pub *u;
        if (!alive(p) || p->role != CTL_ROLE_EDGE || !ctl_map_get(&p->pub_by_slot, slot, &h))
            continue;
        u = &p->pubs[h - 1u];
        if (u->want_tier < tier)
            tier = u->want_tier;
        if (u->want_atc) {
            if (!have_atc)
                atc = u->want_atc_d;
            else
                world_scope_merge(&atc, &u->want_atc_d);
            have_atc = 1;
            some_far |= world_demand_far(&u->want_atc_d);
        }
    }
    world_set_ext_demand(e->w, slot, tier, have_atc ? &atc : NULL, some_far);
}

static uint32_t atc_sig(ctl_edge *e, uint64_t session)
{
    uint8_t fac = 0, nf = 0;
    uint32_t range = 0, fq[V2_MAX_FREQS], h = 2166136261u;
    unsigned i;
    if (e->v == NULL || !v2srv_atc_of(e->v, session, &fac, &range, &nf, fq))
        return 0;
    h = (h ^ fac) * 16777619u;
    h = (h ^ range) * 16777619u;
    for (i = 0; i < nf && i < V2_MAX_FREQS; i++)
        h = (h ^ fq[i]) * 16777619u;
    return h | 1u;
}

static void put_slow(buf *b, const world_slow *s)
{
    cw_u32(b, (uint32_t)s->pdelta_ft);
    cw_u8(b, s->ground_known);
    cw_u32(b, (uint32_t)s->ground_ft);
}

static void send_bind(ctl_edge *e, ctl_peer *p, uint32_t handle, ctl_pub *u, const world_ent *x)
{
    buf *b = &e->c->mb2;
    uint8_t fac = 0, nf = 0;
    uint32_t range = 0, fq[V2_MAX_FREQS];
    unsigned i;
    if (e->v == NULL || !v2srv_atc_of(e->v, u->session, &fac, &range, &nf, fq)) {
        fac = x->scope.facility;
        range = x->scope.range_cm / V2_NM_CM;
        nf = 0;
    }
    buf_reset(b);
    cw_u8(b, PB_BIND);
    cw_u32(b, handle);
    cw_u64(b, u->session);
    cw_u8(b, x->info.kind);
    cw_u8(b, x->info.flags);
    cw_str(b, x->info.label);
    cw_u32(b, x->info.cid);
    cw_u8(b, x->info.rating);
    cw_u32(b, x->info.sim_type);
    cw_str(b, x->info.aircraft);
    cw_str(b, x->info.real_name);
    cw_u8(b, fac);
    cw_u32(b, range);
    cw_u8(b, nf);
    for (i = 0; i < nf && i < V2_MAX_FREQS; i++)
        cw_u32(b, fq[i]);
    put_slow(b, &x->slow); /* added later: older edges stop reading before it */
    u->slow = x->slow;
    {
        /* e2e_send copies through mb: use a private copy of the inner bytes */
        buf inner;
        buf_init(&inner, CTL_MSG_MAX);
        buf_put(&inner, b->p, b->len);
        e2e_send(e, p, &inner);
        buf_free(&inner);
    }
}

static void send_small(ctl_edge *e, ctl_peer *p, const buf *b)
{
    buf inner;
    buf_init(&inner, CTL_MSG_MAX);
    buf_put(&inner, b->p, b->len);
    e2e_send(e, p, &inner);
    buf_free(&inner);
}

static void mark_dirty(ctl_peer *p, uint32_t handle)
{
    ctl_pub *u = &p->pubs[handle - 1u];
    if (u->dirty)
        return;
    if (p->ndirty == p->capdirty) {
        uint32_t nc = p->capdirty ? p->capdirty * 2u : 64u;
        uint32_t *nd = realloc(p->dirty, nc * sizeof *nd);
        if (nd == NULL)
            return;
        p->dirty = nd;
        p->capdirty = nc;
    }
    p->dirty[p->ndirty++] = handle;
    u->dirty = 1;
}

static uint32_t pub_new(ctl_peer *p, uint32_t now)
{
    uint32_t h;
    if (p->nhfree > p->hfree_head && now - p->pubs[p->hfree[p->hfree_head] - 1u].freed_ms >= CTL_HANDLE_QUARANTINE_MS) {
        h = p->hfree[p->hfree_head++];
        if (p->hfree_head == p->nhfree)
            p->hfree_head = p->nhfree = 0;
        return h;
    }
    if (p->npubs == p->cappubs) {
        uint32_t nc = p->cappubs ? p->cappubs * 2u : 64u;
        ctl_pub *np = realloc(p->pubs, nc * sizeof *np);
        if (np == NULL)
            return 0;
        p->pubs = np;
        p->cappubs = nc;
    }
    return ++p->npubs;
}

static void pub_free(ctl_edge *e, ctl_peer *p, uint32_t h, uint8_t reason, int tell)
{
    ctl_pub *u = &p->pubs[h - 1u];
    uint32_t slot = u->slot;
    if (!u->used)
        return;
    if (tell) {
        buf *b = &e->c->mb2;
        buf_reset(b);
        cw_u8(b, PB_UNBIND);
        cw_u32(b, h);
        cw_u8(b, reason);
        send_small(e, p, b);
    }
    ctl_map_del(&p->pub_by_slot, slot);
    u->used = 0;
    u->dirty = 0;
    u->freed_ms = ctl_now_ms(e->c);
    if (p->nhfree == p->caphfree) {
        uint32_t nc = p->caphfree ? p->caphfree * 2u : 64u;
        uint32_t *nf = realloc(p->hfree, nc * sizeof *nf);
        if (nf != NULL) {
            p->hfree = nf;
            p->caphfree = nc;
        }
    }
    if (p->nhfree < p->caphfree)
        p->hfree[p->nhfree++] = h;
    if (e->w)
        ext_demand_update(e, slot);
}

/* Everything toward this peer starts over (it restarted, or we gave up). */
static void tx_reset(ctl_edge *e, ctl_peer *p)
{
    uint32_t h;
    for (h = 1; h <= p->npubs; h++)
        if (p->pubs[h - 1u].used)
            pub_free(e, p, h, 0, 0);
    p->npubs = 0;
    p->nhfree = p->hfree_head = 0;
    ctl_map_free(&p->pub_by_slot);
    p->ndirty = 0;
    p->tx_seq = 0;
    buf_reset(&p->unacked);
    p->unacked.err = 0;
    p->ring_head = p->ring_len = 0;
    edge_voice_tx_reset(e, p);
}

static void rx_reset(ctl_edge *e, ctl_peer *p)
{
    peer_lost(e, p);
    p->rx_seq = 0;
    p->rx_any = 0;
    p->rx_highest = 0;
    p->rx_mask = 0;
    edge_voice_rx_reset(e, p);
}

static void learn_inc(ctl_edge *e, ctl_peer *p, uint32_t inc)
{
    if (p->have_inc && p->their_inc32 == inc)
        return;
    if (p->have_inc)
        log_info(TE(server_ctl_log_peer_restarted), (unsigned)e->c->cfg.id, (unsigned)p->id);
    if (p->have_inc && inc - p->their_inc32 > SAME_LIFE && p->out != NULL && p->out != e->rx_link) {
        /* The process that our link goes to is gone. Waiting until the link is
         * silent for long enough would take seconds. */
        link_close(p->out, TE(server_ctl_log_closed_peer_restarted));
        p->out_retry_us = 0;
    }
    tx_reset(e, p);
    rx_reset(e, p);
    p->their_inc32 = inc;
    p->have_inc = 1;
}

/* ---- remote aircraft ---------------------------------------------------------------------------- */

/* A refused binding (see on_bind) is forgotten. */
static void rent_drop_alt(ctl_edge *e, ctl_rent *r)
{
    ctl_peer *a;
    if (r->alt_owner == 0)
        return;
    a = peer_by_id(e, r->alt_owner);
    if (a != NULL)
        ctl_map_del(&a->rent_by_handle, r->alt_handle);
    r->alt_owner = 0;
}

static void rent_slow(ctl_edge *e, ctl_rent *r, const world_slow *s)
{
    r->slow = *s;
    if (e->w != NULL && r->slot != WORLD_NONE)
        world_set_slow(e->w, r->slot, s);
}

/* The owner let go (unbound, or was lost): the edge whose binding we refused
 * meanwhile becomes the owner, instead of the aircraft leaving the world. */
static int rent_adopt_alt(ctl_edge *e, ctl_rent *r)
{
    ctl_peer *a;
    if (r->alt_owner == 0)
        return 0;
    a = peer_by_id(e, r->alt_owner);
    r->alt_owner = 0;
    if (a == NULL || !alive(a))
        return 0;
    r->owner = a->id;
    r->handle = r->alt_handle;
    r->have_seq = 0;
    r->have_sent = 0;
    r->gone = 0; /* its mapping in a->rent_by_handle is already there */
    rent_slow(e, r, &r->alt_slow);
    return 1;
}

static ctl_rent *rent_by_session(ctl_edge *e, uint64_t id)
{
    uint32_t i;
    if (!ctl_map_get(&e->rent_by_session, id, &i))
        return NULL;
    return &e->rents[i];
}

static void rent_remove(ctl_edge *e, ctl_rent *r, uint8_t reason)
{
    uint32_t i = (uint32_t)(r - e->rents);
    ctl_peer *p = peer_by_id(e, r->owner);
    if (p != NULL && !r->gone)
        ctl_map_del(&p->rent_by_handle, r->handle);
    rent_drop_alt(e, r);
    if (e->w && r->slot != WORLD_NONE)
        world_remove(e->w, r->slot, reason);
    ctl_map_del(&e->rent_by_session, r->session);
    r->used = 0;
    if (e->rfree != NULL)
        e->rfree[e->nrfree++] = i;
}

static void rent_gone(ctl_edge *e, ctl_rent *r, uint32_t now)
{
    ctl_peer *p = peer_by_id(e, r->owner);
    if (r->gone)
        return;
    if (p != NULL)
        ctl_map_del(&p->rent_by_handle, r->handle);
    if (rent_adopt_alt(e, r))
        return;
    r->gone = 1;
    r->gone_ms = now;
}

static ctl_rent *rent_new(ctl_edge *e)
{
    uint32_t i;
    if (e->nrfree > 0) {
        i = e->rfree[--e->nrfree];
    } else {
        if (e->nrents == e->caprents) {
            uint32_t nc = e->caprents ? e->caprents * 2u : 256u;
            ctl_rent *nr = realloc(e->rents, nc * sizeof *nr);
            uint32_t *nf;
            if (nr == NULL)
                return NULL;
            e->rents = nr;
            nf = realloc(e->rfree, nc * sizeof *nf);
            if (nf == NULL)
                return NULL;
            e->rfree = nf;
            e->caprents = nc;
        }
        i = e->nrents++;
    }
    memset(&e->rents[i], 0, sizeof e->rents[i]);
    e->rents[i].used = 1;
    e->rents[i].slot = WORLD_NONE;
    return &e->rents[i];
}

static int within(int32_t x, int32_t max) { return x >= -max && x <= max; }

/* The slow values at the end of a message. An older edge ends it before
 * them, or before the terrain; an impossible value is none. */
static void get_slow(cr *r, world_slow *s)
{
    memset(s, 0, sizeof *s);
    if (r->n - r->pos >= 4u) {
        int32_t ft = (int32_t)cr_u32(r);
        s->pdelta_ft = within(ft, V2_PDELTA_MAX_FT) ? ft : 0;
    }
    if (r->n - r->pos >= 5u) {
        int known = cr_u8(r) == 1;
        int32_t ft = (int32_t)cr_u32(r);
        if (known && within(ft, V2_GROUND_MAX_FT)) {
            s->ground_known = 1;
            s->ground_ft = ft;
        }
    }
}

static void on_bind(ctl_edge *e, ctl_peer *p, cr *r)
{
    uint32_t handle = cr_u32(r);
    uint64_t session = cr_u64(r);
    world_info info;
    unsigned fac, nf, i;
    uint32_t range, fq[V2_MAX_FREQS];
    ctl_rent *x;
    world_slow slow;
    memset(&info, 0, sizeof info);
    info.kind = (uint8_t)cr_u8(r);
    info.flags = (uint8_t)cr_u8(r);
    cr_str(r, info.label, sizeof info.label);
    info.cid = cr_u32(r);
    info.rating = (uint8_t)cr_u8(r);
    info.sim_type = cr_u32(r);
    cr_str(r, info.aircraft, sizeof info.aircraft);
    cr_str(r, info.real_name, sizeof info.real_name);
    fac = cr_u8(r);
    range = cr_u32(r);
    nf = cr_u8(r);
    for (i = 0; i < nf && i < V2_MAX_FREQS; i++)
        fq[i] = cr_u32(r);
    get_slow(r, &slow);
    if (r->err || handle == 0 || session == 0 || e->w == NULL || info.kind < V2_ROLE_PILOT ||
        info.kind > V2_ROLE_OBSERVER)
        return;
    x = rent_by_session(e, session);
    if (x != NULL && !x->gone && x->owner != p->id) {
        /* Two edges claim it: the session moved, and the old edge has not
         * noticed yet (its connection there lingers, or it is cut off from
         * the core). Where the core last placed it wins; failing that, the
         * newer binding. */
        uint32_t at = V2_SESSION_EDGE(session);
        ctl_peer *o = peer_by_id(e, x->owner);
        (void)ctl_map_get(&e->loc, session, &at);
        if (at == x->owner && o != NULL && alive(o)) {
            /* Kept for when the owner lets go: it will not bind again. */
            if (x->alt_owner != p->id || x->alt_handle != handle) {
                rent_drop_alt(e, x);
                x->alt_owner = p->id;
                x->alt_handle = handle;
                (void)ctl_map_put(&p->rent_by_handle, handle, (uint32_t)(x - e->rents) + 1u);
            }
            x->alt_slow = slow;
            return;
        }
        rent_drop_alt(e, x);
        if (o != NULL && alive(o)) {
            /* The old owner's binding is kept in turn: it may be the one
             * that stays (the location we had was older than its resume
             * there), and it would not bind again. */
            x->alt_owner = o->id;
            x->alt_handle = x->handle;
            x->alt_slow = x->slow;
        } else if (o != NULL) {
            ctl_map_del(&o->rent_by_handle, x->handle);
        }
    } else if (x != NULL && x->alt_owner != 0) {
        rent_drop_alt(e, x);
    }
    if (x == NULL) {
        x = rent_new(e);
        if (x == NULL)
            return;
        x->session = session;
        if (e->v && v2srv_has_session(e->v, session)) {
            /* It moved away from here and our connection has not timed
             * out yet: it enters the world when the local one leaves. */
            x->shadowed = 1;
        } else {
            x->slot = world_add(e->w, session, WE_REMOTE, &info, NULL);
            if (x->slot == WORLD_NONE) {
                x->used = 0;
                e->rfree[e->nrfree++] = (uint32_t)(x - e->rents);
                return;
            }
        }
        (void)ctl_map_put(&e->rent_by_session, session, (uint32_t)(x - e->rents));
    } else {
        if (x->owner == p->id && x->handle != handle && !x->gone)
            ctl_map_del(&p->rent_by_handle, x->handle);
        if (x->slot != WORLD_NONE)
            world_set_info(e->w, x->slot, &info);
        if (x->owner != p->id || x->gone)
            x->have_seq = 0; /* adopted: the new owner's sequence */
    }
    x->owner = p->id;
    x->handle = handle;
    x->gone = 0;
    x->have_sent = 0;
    x->facility = (uint8_t)fac;
    x->range_nm = range;
    x->nfreq = (uint8_t)(nf < V2_MAX_FREQS ? nf : V2_MAX_FREQS);
    memcpy(x->freq, fq, x->nfreq * sizeof fq[0]);
    x->info = info;
    rent_slow(e, x, &slow);
    if (info.kind != V2_ROLE_PILOT && range > 0 && x->slot != WORLD_NONE) {
        world_scope sc;
        world_scope_default(&sc, (uint8_t)fac, range * V2_NM_CM);
        world_set_scope(e->w, x->slot, &sc);
    }
    (void)ctl_map_put(&p->rent_by_handle, handle, (uint32_t)(x - e->rents) + 1u);
}

static void on_slow(ctl_edge *e, ctl_peer *p, cr *r)
{
    uint32_t handle = cr_u32(r), i;
    world_slow slow;
    ctl_rent *x;
    get_slow(r, &slow);
    if (r->err || !ctl_map_get(&p->rent_by_handle, handle, &i))
        return;
    x = &e->rents[i - 1u];
    if (x->owner == p->id && !x->gone)
        rent_slow(e, x, &slow);
    else if (x->alt_owner == p->id && x->alt_handle == handle)
        x->alt_slow = slow;
}

static void on_unbind(ctl_edge *e, ctl_peer *p, cr *r)
{
    uint32_t handle = cr_u32(r), i;
    unsigned reason = cr_u8(r);
    ctl_rent *x;
    if (r->err || !ctl_map_get(&p->rent_by_handle, handle, &i))
        return;
    x = &e->rents[i - 1u];
    if (x->owner != p->id || x->gone) {
        /* a binding we had refused */
        if (x->alt_owner == p->id && x->alt_handle == handle)
            rent_drop_alt(e, x);
        return;
    }
    ctl_map_del(&p->rent_by_handle, handle);
    if (rent_adopt_alt(e, x))
        return;
    x->gone = 1; /* rent_remove: its mapping is gone already */
    rent_remove(e, x, (uint8_t)(reason ? reason : V2_UNBIND_OUT_OF_VIEW));
}

static void on_want(ctl_edge *e, ctl_peer *p, cr *r)
{
    uint32_t handle = cr_u32(r);
    unsigned tier = cr_u8(r), atc = cr_u8(r);
    v2_demand d;
    ctl_pub *u;
    memset(&d, 0, sizeof d);
    d.tier = (uint8_t)cr_u8(r);
    d.flags = (uint8_t)cr_u8(r);
    d.ceiling_mhz = cr_u32(r);
    d.pos_cm = cr_u32(r);
    d.att = cr_u32(r);
    d.onset_rate = cr_u32(r);
    d.onset_acc = cr_u32(r);
    d.refresh_ms = cr_u32(r);
    if (r->err || handle == 0 || handle > p->npubs || !(u = &p->pubs[handle - 1u])->used)
        return;
    if (tier > V2_TIER_NOBODY)
        tier = V2_TIER_NOBODY;
    u->want_tier = (uint8_t)tier;
    u->want_atc = atc ? 1u : 0u;
    if (atc && v2_demand_valid(&d))
        u->want_atc_d = d;
    else
        u->want_atc = 0;
    ext_demand_update(e, u->slot);
    mark_dirty(p, handle);
}

static void on_route(ctl_edge *e, cr *r)
{
    uint64_t to = cr_u64(r);
    unsigned who = cr_u8(r);
    size_t n;
    const uint8_t *msg = cr_rest(r, &n);
    if (r->err || msg == NULL || n == 0 || e->v == NULL)
        return;
    e->routed_in++;
    (void)v2srv_route_in(e->v, to, (int)who, msg, n);
}

static void on_name(ctl_edge *e, cr *r)
{
    uint64_t session = cr_u64(r);
    unsigned kind = cr_u8(r);
    char label[V2_LABEL_MAX + 1];
    cr_str(r, label, sizeof label);
    if (!r->err && e->v != NULL)
        v2srv_name_in(e->v, session, (uint8_t)kind, label);
}

static void on_e2e(ctl_edge *e, ctl_peer *p, cr *r)
{
    uint32_t from = cr_u32(r), to = cr_u32(r), seq = cr_u32(r), ack = cr_u32(r);
    unsigned type;
    if (r->err || to != my_inc(e, p)) {
        return; /* meant for our previous life: the peer resets when it hears from us */
    }
    learn_inc(e, p, from);
    e2e_acked(e, p, ack);
    if (seq == 0)
        return;
    if (seq != p->rx_seq + 1u) {
        p->ack_due = 1; /* a duplicate, or a gap: say where we are */
        return;
    }
    p->rx_seq = seq;
    p->ack_due = 1;
    type = cr_u8(r);
    switch (type) {
    case PB_BIND: on_bind(e, p, r); break;
    case PB_UNBIND: on_unbind(e, p, r); break;
    case PB_WANT: on_want(e, p, r); break;
    case PB_ROUTE: on_route(e, r); break;
    case PB_NAME: on_name(e, r); break;
    case PB_SLOW: on_slow(e, p, r); break;
    case PB_VOICE_SUBS:
    case PB_VOICE_COUPLE:
    case PB_VOICE_MUTE:
    case PB_VOICE_TX: edge_voice_on_msg(e, p, type, r); break;
    default: break;
    }
}

/* ---- datagrams --------------------------------------------------------------------------------------- */

static void on_state(ctl_edge *e, ctl_peer *p, cr *r)
{
    uint32_t from = cr_u32(r), to = cr_u32(r), pkt = cr_u32(r);
    size_t n;
    const uint8_t *body = cr_rest(r, &n);
    v2_state_reader rd;
    v2_state_rec rec;
    int k;
    if (r->err || to != my_inc(e, p) || !p->have_inc || from != p->their_inc32 || body == NULL)
        return;
    if (!p->rx_any) {
        p->rx_any = 1;
        p->rx_highest = pkt;
        p->rx_mask = 1;
    } else {
        int32_t d = (int32_t)(pkt - p->rx_highest);
        if (d > 0) {
            p->rx_mask = d >= 64 ? 1u : (p->rx_mask << d) | 1u;
            p->rx_highest = pkt;
        } else if (d > -64) {
            p->rx_mask |= (uint64_t)1u << (unsigned)(-d);
        }
    }
    p->ack_due = 1;
    if (v2_state_open(&rd, body, n) != 0 || e->w == NULL)
        return;
    while ((k = v2_state_next(&rd, &rec)) == 1) {
        uint32_t i;
        ctl_rent *x;
        v2_motion m;
        if (rec.delta || !ctl_map_get(&p->rent_by_handle, rec.handle, &i))
            continue;
        x = &e->rents[i - 1u];
        if (x->gone || x->owner != p->id || x->slot == WORLD_NONE)
            continue;
        if (v2_state_resolve(&rec, NULL, NULL, &m) != 0)
            continue;
        if (x->have_seq && v2_seq_diff(m.seq, x->last_seq) <= 0)
            continue;
        x->have_seq = 1;
        x->last_seq = m.seq;
        /* their network time -> ours */
        m.t0 = (uint32_t)((int64_t)m.t0 - (p->have_offset ? p->offset_us / 1000 : 0));
        world_update(e->w, x->slot, &m);
        e->states_in++;
    }
}

static void ring_ack(ctl_peer *p, uint32_t highest, uint64_t mask)
{
    uint32_t i;
    for (i = 0; i < p->ring_len; i++) {
        ctl_ring *g = &p->ring[(p->ring_head + i) % CTL_RING];
        int32_t d = (int32_t)(highest - g->pkt);
        if (g->handle == 0 || d < 0 || d >= 64 || !((mask >> (unsigned)d) & 1u))
            continue;
        if (g->handle <= p->npubs) {
            ctl_pub *u = &p->pubs[g->handle - 1u];
            if (u->used && (!u->have_acked || v2_seq_diff(g->seq, u->acked) > 0)) {
                u->acked = g->seq;
                u->have_acked = 1;
            }
        }
        g->handle = 0;
    }
    /* Drop what is done or beyond the window (lost: LSR sends again). */
    while (p->ring_len > 0) {
        ctl_ring *g = &p->ring[p->ring_head];
        if (g->handle != 0 && (int32_t)(highest - g->pkt) < 64)
            break;
        p->ring_head = (p->ring_head + 1u) % CTL_RING;
        p->ring_len--;
    }
}

static void on_ack(ctl_edge *e, ctl_peer *p, cr *r)
{
    uint32_t from = cr_u32(r), to = cr_u32(r);
    unsigned has = cr_u8(r);
    uint32_t highest = cr_u32(r);
    uint64_t mask = cr_u64(r);
    uint32_t ack = cr_u32(r);
    if (r->err || to != my_inc(e, p))
        return;
    learn_inc(e, p, from);
    if (has)
        ring_ack(p, highest, mask);
    e2e_acked(e, p, ack);
    if (r->n - r->pos >= 8u) {
        uint32_t got = cr_u32(r), lost = cr_u32(r);
        edge_voice_on_ack(p, got, lost);
    }
}

static void reply_dgram(ctl_edge *e, ctl_link *l, uint16_t src, uint8_t type, const buf *b)
{
    uint8_t tmp[64];
    if (b->len > sizeof tmp)
        return;
    memcpy(tmp, b->p, b->len);
    (void)send_dgram_on(e, l, src, type, tmp, b->len);
}

/* Our network time minus the ctl clock (the v2 server's net_epoch). */
static int64_t net_off(ctl_edge *e)
{
    return e->v != NULL ? v2srv_net_offset_us(e->v) : 0;
}

static void on_ping(ctl_edge *e, ctl_peer *p, ctl_link *l, cr *r)
{
    uint32_t from = cr_u32(r);
    (void)cr_u32(r);
    uint32_t id = cr_u32(r);
    uint64_t t = cr_u64(r);
    buf b;
    if (r->err)
        return;
    learn_inc(e, p, from);
    buf_init(&b, 64);
    cw_u32(&b, my_inc(e, p));
    cw_u32(&b, from);
    cw_u32(&b, id);
    cw_u64(&b, t);
    cw_u64(&b, (uint64_t)((int64_t)ctl_now_us(e->c) + net_off(e))); /* our network time */
    if (!b.err)
        reply_dgram(e, l, p->id, CTD_PONG, &b);
    buf_free(&b);
}

static void on_pong(ctl_edge *e, ctl_peer *p, cr *r)
{
    uint32_t from = cr_u32(r), to = cr_u32(r), id = cr_u32(r);
    uint64_t t = cr_u64(r), tr = cr_u64(r), now = ctl_now_us(e->c), rtt;
    unsigned path = id & 0xffu;
    if (r->err || to != my_inc(e, p) || path > CTL_MAX_PEERS || t > now)
        return;
    learn_inc(e, p, from);
    rtt = now - t;
    if (p->pong_us[path] == 0 || now - p->pong_us[path] >= PATH_DEAD_US)
        p->alive_since_us[path] = now;
    p->pong_us[path] = now;
    if (path == (unsigned)p->path)
        p->rtt_us = rtt;
    /* Clock offset from the fastest recent answer. */
    if (!p->have_offset || rtt <= p->min_rtt_us + p->min_rtt_us / 4u || now - p->offset_at_us > 10000000u) {
        p->offset_us = (int64_t)tr - ((int64_t)(t + rtt / 2u) + net_off(e)); /* network times */
        if (!p->have_offset || rtt < p->min_rtt_us || now - p->offset_at_us > 10000000u)
            p->min_rtt_us = rtt;
        p->offset_at_us = now;
        p->have_offset = 1;
    }
}

/* Which peer a datagram or message on this link comes from. */
ctl_peer *plane_from(ctl_edge *e, ctl_link *l, uint16_t relayed_src)
{
    if (l->role == LR_RELAY_OUT)
        return peer_by_id(e, relayed_src);
    if (l->role == LR_PEER_IN || l->role == LR_PEER_OUT)
        return l->role == LR_PEER_OUT ? (ctl_peer *)l->user : peer_by_id(e, l->hello.id);
    return NULL;
}

static void dgram_in(ctl_edge *e, ctl_link *l, ctl_peer *p, uint8_t type, const uint8_t *data, size_t n)
{
    cr r;
    if (p == NULL || !alive(p) || p->role != CTL_ROLE_EDGE)
        return;
    e->rx_link = l;
    cr_init(&r, data, n);
    switch (type) {
    case CTD_STATE: on_state(e, p, &r); break;
    case CTD_ACK: on_ack(e, p, &r); break;
    case CTD_PING: on_ping(e, p, l, &r); break;
    case CTD_PONG: on_pong(e, p, &r); break;
    default: break;
    }
}

void edge_on_dgram(ctl_edge *e, ctl_link *l, uint8_t type, const uint8_t *data, size_t n)
{
    if (type == CTD_RELAY) {
        cr r;
        uint16_t src;
        unsigned inner;
        size_t m;
        const uint8_t *body;
        if (l->role != LR_RELAY_OUT)
            return;
        cr_init(&r, data, n);
        src = (uint16_t)cr_u16(&r);
        inner = cr_u8(&r);
        body = cr_rest(&r, &m);
        if (r.err || body == NULL)
            return;
        dgram_in(e, l, plane_from(e, l, src), (uint8_t)inner, body, m);
        return;
    }
    dgram_in(e, l, plane_from(e, l, 0), type, data, n);
}

void plane_on_msg(ctl_edge *e, ctl_link *l, unsigned type, cr *r)
{
    ctl_peer *p;
    if (type == CT_RELAY && l->role == LR_RELAY_OUT) {
        uint16_t src = (uint16_t)cr_u16(r);
        p = plane_from(e, l, src);
        type = cr_u8(r);
    } else {
        p = plane_from(e, l, 0);
    }
    if (p == NULL || !alive(p) || p->role != CTL_ROLE_EDGE || r->err)
        return;
    e->rx_link = l;
    if (type == CT_E2E)
        on_e2e(e, p, r);
}

/* ---- links ----------------------------------------------------------------------------------------- */

int edge_accept(ctl_edge *e, ctl_link *l, const ctl_hello *h)
{
    /* Another edge's data link: its key must be the one the core lists. */
    if (h->role != CTL_ROLE_EDGE || !plane_dir_key_ok(e, h->id, l->remote_key))
        return -1;
    return 0;
}

void plane_on_up(ctl_edge *e, ctl_link *l)
{
    ctl_peer *p = l->user;
    size_t i;
    if (p == NULL)
        return;
    if (l->role == LR_PEER_OUT) {
        if (p->path == 0)
            e2e_resend(e, p);
    } else if (l->role == LR_RELAY_OUT) {
        int idx = peer_index(e, p);
        for (i = 0; i < e->npeers; i++)
            if (e->peers[i]->role == CTL_ROLE_EDGE && e->peers[i]->path == 1 + idx)
                e2e_resend(e, e->peers[i]);
    }
}

void plane_on_down(ctl_edge *e, ctl_link *l)
{
    ctl_peer *p = l->user;
    if (p == NULL || p->out != l)
        return;
    p->out = NULL;
    p->out_retry_us = ctl_now_us(e->c) + 500000u;
}

/* ---- sending positions --------------------------------------------------------------------------------- */

/* The view that the peer's scopes read (u->want_atc). */
static unsigned atc_view(const ctl_pub *u)
{
    return world_demand_far(&u->want_atc_d) ? (unsigned)WORLD_TIER_FAR : (unsigned)V2_TIER_ATC;
}

static const v2_motion *pub_state(ctl_edge *e, const ctl_pub *u)
{
    const v2_motion *a = NULL, *b = NULL;
    if (u->want_tier < V2_TIER_NOBODY)
        a = world_tier_state(e->w, u->slot, u->want_tier);
    if (u->want_atc)
        b = world_tier_state(e->w, u->slot, atc_view(u));
    if (a == NULL)
        return b;
    if (b == NULL)
        return a;
    return v2_seq_diff(b->seq, a->seq) > 0 ? b : a;
}

static void flush_states(ctl_edge *e, ctl_peer *p)
{
    uint8_t pkt[1200];
    v2_state_writer w;
    uint32_t now = ctl_now_ms(e->c), i;
    int open = 0;
    size_t hdr = 12;
    if (p->ndirty == 0)
        return;
    for (i = 0; i <= p->ndirty; i++) {
        ctl_pub *u = NULL;
        const v2_motion *m = NULL;
        uint32_t h = 0;
        if (i < p->ndirty) {
            h = p->dirty[i];
            u = &p->pubs[h - 1u];
            u->dirty = 0;
            if (!u->used || world_get(e->w, u->slot) == NULL)
                continue;
            m = pub_state(e, u);
            if (m == NULL)
                continue;
        }
        if (open && (u == NULL || v2_state_put_full(&w, h, m, 1) != 0)) {
            size_t n = v2_state_end(&w);
            if (n > 0) {
                (void)path_dgram(e, p, p->path, CTD_STATE, pkt, hdr + n);
                e->states_out++;
            }
            open = 0;
        }
        if (u == NULL)
            break;
        if (!open) {
            uint32_t k = ++p->pkt;
            pkt[0] = (uint8_t)(my_inc(e, p) >> 24);
            pkt[1] = (uint8_t)(my_inc(e, p) >> 16);
            pkt[2] = (uint8_t)(my_inc(e, p) >> 8);
            pkt[3] = (uint8_t)my_inc(e, p);
            pkt[4] = (uint8_t)(p->their_inc32 >> 24);
            pkt[5] = (uint8_t)(p->their_inc32 >> 16);
            pkt[6] = (uint8_t)(p->their_inc32 >> 8);
            pkt[7] = (uint8_t)p->their_inc32;
            pkt[8] = (uint8_t)(k >> 24);
            pkt[9] = (uint8_t)(k >> 16);
            pkt[10] = (uint8_t)(k >> 8);
            pkt[11] = (uint8_t)k;
            v2_state_begin(&w, pkt + hdr, BODY_MAX, now + (uint32_t)0);
            open = 1;
            if (v2_state_put_full(&w, h, m, 1) != 0) {
                open = 0;
                continue;
            }
        }
        if (u->have_newest && u->newest == m->seq && u->sent_ms != 0)
            e->states_resent++;
        u->newest = m->seq;
        u->have_newest = 1;
        u->sent_ms = now ? now : 1u;
        {
            ctl_ring *g;
            if (p->ring_len == CTL_RING) {
                p->ring_head = (p->ring_head + 1u) % CTL_RING;
                p->ring_len--;
            }
            g = &p->ring[(p->ring_head + p->ring_len) % CTL_RING];
            g->pkt = p->pkt;
            g->handle = h;
            g->seq = m->seq;
            p->ring_len++;
        }
    }
    p->ndirty = 0;
}

void plane_forward_hook(void *ud, uint32_t slot, unsigned tiers)
{
    ctl_edge *e = ud;
    size_t i;
    for (i = 0; i < e->npeers; i++) {
        ctl_peer *p = e->peers[i];
        uint32_t h;
        ctl_pub *u;
        if (p->role != CTL_ROLE_EDGE || p->npubs == 0 || !ctl_map_get(&p->pub_by_slot, slot, &h))
            continue;
        u = &p->pubs[h - 1u];
        if ((u->want_tier < V2_TIER_NOBODY && (tiers & (1u << u->want_tier))) ||
            (u->want_atc && (tiers & (1u << atc_view(u)))))
            mark_dirty(p, h);
    }
}

/* ---- routing --------------------------------------------------------------------------------------------- */

static ctl_peer *where(ctl_edge *e, uint64_t to)
{
    uint32_t edge;
    ctl_peer *p;
    if (!ctl_map_get(&e->loc, to, &edge))
        edge = V2_SESSION_EDGE(to);
    if (edge == e->c->cfg.id)
        return NULL;
    p = peer_by_id(e, (uint16_t)edge);
    if (p == NULL || !alive(p) || p->role != CTL_ROLE_EDGE || !p->have_inc)
        return NULL;
    return p;
}

static void send_route(ctl_edge *e, ctl_peer *p, uint64_t to, int who, const uint8_t *msg, size_t n)
{
    buf inner;
    buf_init(&inner, CTL_MSG_MAX);
    cw_u8(&inner, PB_ROUTE);
    cw_u64(&inner, to);
    cw_u8(&inner, (unsigned)who);
    cw_fix(&inner, msg, n);
    e2e_send(e, p, &inner);
    buf_free(&inner);
    e->routed_out++;
}

int plane_route(ctl_edge *e, uint64_t to, int who, const uint8_t *msg, size_t n)
{
    ctl_peer *p = where(e, to);
    if (p == NULL)
        return -1;
    send_route(e, p, to, who, msg, n);
    return 0;
}

void plane_broadcast(ctl_edge *e, int who, const uint8_t *msg, size_t n)
{
    size_t i;
    for (i = 0; i < e->npeers; i++) {
        ctl_peer *p = e->peers[i];
        if (alive(p) && p->role == CTL_ROLE_EDGE && p->have_inc)
            send_route(e, p, 0, who, msg, n);
    }
}

/* The peer has the session's current identity from PB_BIND. */
static int published(ctl_edge *e, const ctl_peer *p, uint32_t slot)
{
    const world_ent *x = slot != WORLD_NONE && e->w != NULL ? world_get(e->w, slot) : NULL;
    uint32_t h;
    return x != NULL && ctl_map_get(&p->pub_by_slot, slot, &h) && p->pubs[h - 1u].gen == x->gen &&
           p->pubs[h - 1u].info_gen == x->info_gen;
}

static void send_name(ctl_edge *e, ctl_peer *p, uint64_t session, uint8_t kind, const char *label, uint32_t slot)
{
    buf inner;
    if (published(e, p, slot) || where(e, session) == p)
        return;
    buf_init(&inner, CTL_MSG_MAX);
    cw_u8(&inner, PB_NAME);
    cw_u64(&inner, session);
    cw_u8(&inner, kind);
    cw_str(&inner, label);
    e2e_send(e, p, &inner);
    buf_free(&inner);
}

void plane_name(ctl_edge *e, uint64_t to, uint64_t session, uint8_t kind, const char *label, uint32_t slot)
{
    size_t i;
    if (to != 0) {
        ctl_peer *p = where(e, to);
        if (p != NULL)
            send_name(e, p, session, kind, label, slot);
        return;
    }
    for (i = 0; i < e->npeers; i++) {
        ctl_peer *p = e->peers[i];
        if (alive(p) && p->role == CTL_ROLE_EDGE && p->have_inc)
            send_name(e, p, session, kind, label, slot);
    }
}

int plane_remote_atc(ctl_edge *e, uint64_t id, uint8_t *facility, uint32_t *range_nm, uint8_t *nfreq,
                     uint32_t *freq_khz)
{
    ctl_rent *x = rent_by_session(e, id);
    if (x == NULL || (x->facility == 0 && x->range_nm == 0 && x->nfreq == 0))
        return 0;
    *facility = x->facility;
    *range_nm = x->range_nm;
    *nfreq = x->nfreq;
    memcpy(freq_khz, x->freq, x->nfreq * sizeof x->freq[0]);
    return 1;
}

int plane_remote_info(ctl_edge *e, uint64_t id, uint8_t *role, uint8_t *rating)
{
    ctl_rent *x = rent_by_session(e, id);
    if (x == NULL || x->gone)
        return 0;
    *role = x->info.kind;
    *rating = x->info.rating;
    return 1;
}

uint32_t plane_remote_slot(ctl_edge *e, uint64_t id)
{
    ctl_rent *x = rent_by_session(e, id);
    return x == NULL || x->gone ? WORLD_NONE : x->slot;
}

void plane_session_gone(ctl_edge *e, uint64_t id)
{
    ctl_rent *x = rent_by_session(e, id);
    if (x == NULL || !x->shadowed || e->w == NULL)
        return;
    /* The local one left: the copy from its new edge takes its place. */
    x->shadowed = 0;
    x->have_seq = 0;
    x->slot = world_add(e->w, id, WE_REMOTE, &x->info, NULL);
    rent_slow(e, x, &x->slow);
    if (x->slot != WORLD_NONE && x->info.kind != V2_ROLE_PILOT && x->range_nm > 0) {
        world_scope sc;
        world_scope_default(&sc, x->facility, x->range_nm * V2_NM_CM);
        world_set_scope(e->w, x->slot, &sc);
    }
}

void plane_session_local(ctl_edge *e, uint64_t id)
{
    ctl_rent *x = rent_by_session(e, id);
    /* It resumed here: the copy from its old edge goes (quietly: the
     * session's own entity replaces it). */
    if (x != NULL)
        rent_remove(e, x, V2_UNBIND_OUT_OF_VIEW);
    ctl_map_del(&e->loc, id);
}

/* ---- timers ------------------------------------------------------------------------------------------------- */

static void ensure_out(ctl_edge *e, ctl_peer *p, uint64_t now)
{
    if (p->out != NULL) {
        if (!p->out->up && now - p->out->opened_us > CTL_LINK_UP_TIMEOUT_US)
            link_close(p->out, TE(server_ctl_log_closed_no_answer));
        return;
    }
    if (now < p->out_retry_us || e->c->ep == NULL)
        return;
    p->out = link_open(e->c, &p->addr, p->role == CTL_ROLE_RELAY ? CTL_LINK_RELAY : CTL_LINK_PEER,
                       p->role == CTL_ROLE_RELAY ? LR_RELAY_OUT : LR_PEER_OUT, p);
    if (p->out == NULL)
        p->out_retry_us = now + 1000000u;
}

static void ping(ctl_edge *e, ctl_peer *p, int path, uint64_t now)
{
    uint8_t b[20];
    uint32_t id = (++p->ping_seq << 8) | (uint32_t)path, inc = my_inc(e, p);
    int i;
    for (i = 0; i < 4; i++) {
        b[i] = (uint8_t)(inc >> (24 - 8 * i));
        b[4 + i] = (uint8_t)(p->their_inc32 >> (24 - 8 * i));
        b[8 + i] = (uint8_t)(id >> (24 - 8 * i));
    }
    for (i = 0; i < 8; i++)
        b[12 + i] = (uint8_t)(now >> (56 - 8 * i));
    (void)path_dgram(e, p, path, CTD_PING, b, sizeof b);
}

static void send_ack(ctl_edge *e, ctl_peer *p)
{
    uint8_t b[33];
    uint32_t got, lost;
    buf w;
    buf_init(&w, sizeof b);
    cw_u32(&w, my_inc(e, p));
    cw_u32(&w, p->their_inc32);
    cw_u8(&w, p->rx_any ? 1u : 0u);
    cw_u32(&w, p->rx_highest);
    cw_u64(&w, p->rx_mask);
    cw_u32(&w, p->rx_seq);
    if (edge_voice_ack(p, &got, &lost)) {
        cw_u32(&w, got);
        cw_u32(&w, lost);
    }
    if (!w.err) {
        memcpy(b, w.p, w.len);
        (void)path_dgram(e, p, p->path, CTD_ACK, b, w.len);
    }
    buf_free(&w);
    p->ack_due = 0;
}

static void choose_path(ctl_edge *e, ctl_peer *p, const int *opt, size_t nopt, uint64_t now)
{
    size_t i;
    int cur = p->path, best = -1, cur_in = 0;
    for (i = 0; i < nopt; i++)
        cur_in |= opt[i] == cur;
    if (cur_in && path_alive(p, cur, now)) {
        /* Go back to a better path once it has answered for a while. */
        for (i = 0; i < nopt && opt[i] != cur; i++) {
            if (path_alive(p, opt[i], now) && now - p->alive_since_us[opt[i]] >= PATH_BACK_US) {
                best = opt[i];
                break;
            }
        }
    } else if (!cur_in || now - p->path_since_us >= PATH_DEAD_US) {
        for (i = 0; i < nopt; i++) {
            if (path_alive(p, opt[i], now)) {
                best = opt[i];
                break;
            }
        }
        if (best < 0 && !cur_in && nopt > 0)
            best = opt[0];
    }
    if (best >= 0 && best != cur) {
        p->path = best;
        p->path_since_us = now;
        e->path_switches++;
        if (best == 0)
            log_info(TE(server_ctl_log_path_direct), (unsigned)e->c->cfg.id, (unsigned)p->id);
        else
            log_info(TE(server_ctl_log_path_relay), (unsigned)e->c->cfg.id, (unsigned)p->id);
        e2e_resend(e, p);
    }
}

void plane_tick(ctl_edge *e, uint64_t now)
{
    size_t i;
    uint32_t now_ms = (uint32_t)(now / 1000u);
    int ping_now = 0;
    for (i = 0; i < e->npeers; i++) {
        ctl_peer *p = e->peers[i];
        if (alive(p) && p->role == CTL_ROLE_RELAY)
            ensure_out(e, p, now);
    }
    for (i = 0; i < e->npeers; i++) {
        ctl_peer *p = e->peers[i];
        int opt[CTL_MAX_PATHS];
        size_t nopt, k;
        if (p->cells_old != NULL && now >= p->cells_old_until_us) {
            free(p->cells_old);
            p->cells_old = NULL;
        }
        if (p->dp_keep && !dp_alive(p, now)) {
            log_info(TE(server_ctl_log_peer_gone), (unsigned)e->c->cfg.id, (unsigned)p->id);
            p->dp_keep = 0;
            peer_close_links(p);
            peer_forget(e, p);
        }
        if (p->broken) {
            p->broken = 0;
            peer_forget(e, p);
        }
        if (!alive(p) || p->role != CTL_ROLE_EDGE)
            continue;
        nopt = path_options(e, p, opt);
        for (k = 0; k < nopt; k++)
            if (opt[k] == 0)
                ensure_out(e, p, now);
        if (now >= p->next_ping_us) {
            p->next_ping_us = now + CTL_PING_US;
            ping_now = 1;
            for (k = 0; k < nopt; k++)
                ping(e, p, opt[k], now);
        }
        choose_path(e, p, opt, nopt, now);
        p->voice_path = -1;
        for (k = 0; k < nopt && p->voice_path < 0; k++) {
            const ctl_link *l = opt[k] != p->path && path_alive(p, opt[k], now) ? path_link(e, p, opt[k]) : NULL;
            if (l != NULL && l->voice)
                p->voice_path = opt[k];
        }
        if (plane_peer_up(e, p))
            p->down_since_us = 0;
        else if (p->down_since_us == 0)
            p->down_since_us = now;
        if (!p->have_inc)
            continue;
        /* Reliable messages: no progress for a while, send them all again. */
        if (p->unacked.len > 0 && now - p->unacked_sent_us >= RTO_US)
            e2e_resend(e, p);
        /* Latest-state reliability. */
        if (p->npubs > 0) {
            uint32_t h;
            for (h = 1; h <= p->npubs; h++) {
                ctl_pub *u = &p->pubs[h - 1u];
                if (u->used && u->have_newest && !(u->have_acked && u->acked == u->newest) &&
                    now_ms - u->sent_ms >= LSR_MS)
                    mark_dirty(p, h);
            }
        }
        flush_states(e, p);
        if (p->ack_due || (ping_now && (p->rx_seq > 0 || edge_voice_ack_due(p))))
            send_ack(e, p);
    }
    /* Aircraft of lost edges that nobody adopted. */
    for (i = 0; i < e->nrents; i++) {
        ctl_rent *x = &e->rents[i];
        if (x->used && x->gone && now_ms - x->gone_ms > 10000u)
            rent_remove(e, x, V2_UNBIND_TIMEOUT);
    }
}

/* ---- the pass ------------------------------------------------------------------------------------------------- */

static void publish(ctl_edge *e, ctl_peer *p, uint32_t slot, const world_ent *x, uint32_t now)
{
    uint32_t h;
    ctl_pub *u;
    if (ctl_map_get(&p->pub_by_slot, slot, &h)) {
        u = &p->pubs[h - 1u];
        if (u->gen == x->gen) {
            uint32_t sig = atc_sig(e, x->session);
            u->last_sub_ms = now;
            if (u->info_gen != x->info_gen || u->atc_sig != sig) {
                u->info_gen = x->info_gen;
                u->atc_sig = sig;
                send_bind(e, p, h, u, x);
            } else if (!world_slow_eq(&u->slow, &x->slow)) {
                buf *b = &e->c->mb2;
                u->slow = x->slow;
                buf_reset(b);
                cw_u8(b, PB_SLOW);
                cw_u32(b, h);
                put_slow(b, &x->slow);
                send_small(e, p, b);
            }
            return;
        }
        pub_free(e, p, h, V2_UNBIND_LOGOFF, 1);
    }
    h = pub_new(p, now);
    if (h == 0)
        return;
    u = &p->pubs[h - 1u];
    memset(u, 0, sizeof *u);
    u->used = 1;
    u->slot = slot;
    u->gen = x->gen;
    u->session = x->session;
    u->info_gen = x->info_gen;
    u->atc_sig = atc_sig(e, x->session);
    u->last_sub_ms = now;
    u->want_tier = V2_TIER_E; /* until the peer says what it needs */
    (void)ctl_map_put(&p->pub_by_slot, slot, h);
    send_bind(e, p, h, u, x);
    mark_dirty(p, h);
    ext_demand_update(e, slot);
}

static void send_wants(ctl_edge *e)
{
    uint32_t i;
    for (i = 0; i < e->nrents; i++) {
        ctl_rent *x = &e->rents[i];
        const world_ent *we;
        ctl_peer *p;
        uint8_t tier, atc;
        buf *b;
        if (!x->used || x->gone || (we = world_get(e->w, x->slot)) == NULL)
            continue;
        /* Without a state yet (bound but its states lost, or it entered the
         * world only now: a copy that was shadowed here) nobody can be near
         * it, so its demand says nobody, and the owner would never send the
         * state that changes that. Until one arrives, ask for the owner's
         * default (it sends its latest state when the want changes). */
        if (!(we->flags & WE_HAS_STATE))
            tier = V2_TIER_E;
        else
            tier = we->demand_tier > V2_TIER_NOBODY ? V2_TIER_NOBODY : we->demand_tier;
        atc = (we->flags & WE_ATC_SEEN) ? 1u : 0u;
        if (x->have_sent && x->sent_tier == tier && x->sent_atc == atc &&
            (!atc || !v2_demand_changed(&x->sent_atc_d, &we->atc)))
            continue;
        p = peer_by_id(e, x->owner);
        if (p == NULL || !p->have_inc)
            continue;
        b = &e->c->mb2;
        buf_reset(b);
        cw_u8(b, PB_WANT);
        cw_u32(b, x->handle);
        cw_u8(b, tier);
        cw_u8(b, atc);
        cw_u8(b, we->atc.tier);
        cw_u8(b, we->atc.flags);
        cw_u32(b, we->atc.ceiling_mhz);
        cw_u32(b, we->atc.pos_cm);
        cw_u32(b, we->atc.att);
        cw_u32(b, we->atc.onset_rate);
        cw_u32(b, we->atc.onset_acc);
        cw_u32(b, we->atc.refresh_ms);
        send_small(e, p, b);
        x->have_sent = 1;
        x->sent_tier = tier;
        x->sent_atc = atc;
        x->sent_atc_d = we->atc;
    }
}

void plane_pass(ctl_edge *e)
{
    world *w = e->w;
    uint32_t s, cap = world_cap(w), now = ctl_now_ms(e->c);
    size_t i;
    /* Publish our aircraft to the edges subscribed to their cells. */
    for (s = 0; s < cap; s++) {
        const world_ent *x = world_get(w, s);
        uint32_t lat, lon;
        int32_t alt;
        unsigned cell;
        if (x == NULL || (x->flags & WE_REMOTE) || !world_pass_pos(w, s, &lat, &lon, &alt))
            continue;
        cell = ctl_cell(lat, lon);
        for (i = 0; i < e->npeers; i++) {
            ctl_peer *p = e->peers[i];
            if (alive(p) && p->role == CTL_ROLE_EDGE && p->have_inc && p->cells &&
                ((((unsigned)p->cells[cell >> 3] >> (cell & 7u)) & 1u) ||
                 (p->cells_old != NULL && (((unsigned)p->cells_old[cell >> 3] >> (cell & 7u)) & 1u))))
                publish(e, p, s, x, now);
        }
    }
    /* Withdraw what left their cells (after a while) or left the world. */
    for (i = 0; i < e->npeers; i++) {
        ctl_peer *p = e->peers[i];
        uint32_t h;
        if (p->role != CTL_ROLE_EDGE || !p->have_inc)
            continue;
        for (h = 1; h <= p->npubs; h++) {
            ctl_pub *u = &p->pubs[h - 1u];
            const world_ent *x;
            if (!u->used)
                continue;
            x = world_get(w, u->slot);
            if (x == NULL || x->gen != u->gen)
                pub_free(e, p, h, V2_UNBIND_LOGOFF, 1);
            else if (now - u->last_sub_ms > CTL_UNBIND_AFTER_MS)
                pub_free(e, p, h, V2_UNBIND_OUT_OF_VIEW, 1);
        }
    }
    send_wants(e);
}

/* ---- status and cleanup ------------------------------------------------------------------------------------ */

void plane_stats(ctl_edge *e, ctl_stats *st)
{
    size_t i;
    uint32_t h;
    for (i = 0; i < e->npeers; i++)
        for (h = 0; h < e->peers[i]->npubs; h++)
            st->pubs += e->peers[i]->pubs[h].used;
    for (h = 0; h < e->nrents; h++)
        st->remote += e->rents[h].used && !e->rents[h].gone;
    st->states_out = e->states_out;
    st->states_in = e->states_in;
    st->states_resent = e->states_resent;
    st->routed_out = e->routed_out;
    st->routed_in = e->routed_in;
    st->path_switches = e->path_switches;
}

void plane_free(ctl_edge *e)
{
    size_t i;
    for (i = 0; i < e->npeers; i++) {
        ctl_peer *p = e->peers[i];
        free(p->pubs);
        free(p->hfree);
        free(p->dirty);
        free(p->ring);
        free(p->cells);
        free(p->cells_old);
        ctl_map_free(&p->pub_by_slot);
        ctl_map_free(&p->rent_by_handle);
        buf_free(&p->unacked);
        free(p);
    }
    e->npeers = 0;
    free(e->rents);
    free(e->rfree);
    ctl_map_free(&e->rent_by_session);
}

void plane_dump(ctl_edge *e)
{
    size_t i;
    uint64_t now = ctl_now_us(e->c);
    for (i = 0; i < e->npeers; i++) {
        ctl_peer *p = e->peers[i];
        uint32_t h, np = 0;
        for (h = 0; h < p->npubs; h++)
            np += p->pubs[h].used;
        log_info("dump edge %u -> %s %u: alive %d inc %d path %d up %d out %s pubs %u unacked %lu tx %u rx %u "
                 "cells %d pong %lld ms ago",
                 (unsigned)e->c->cfg.id, p->role == CTL_ROLE_RELAY ? "relay" : "edge", (unsigned)p->id, alive(p),
                 p->have_inc, p->path, plane_peer_up(e, p), p->out == NULL ? "none" : p->out->up ? "up" : "opening", np,
                 (unsigned long)p->unacked.len, p->tx_seq, p->rx_seq, p->cells != NULL,
                 p->pong_us[p->path] ? (long long)(now - p->pong_us[p->path]) / 1000 : -1LL);
    }
    for (i = 0; i < e->nrents; i++) {
        ctl_rent *x = &e->rents[i];
        if (x->used)
            log_info("dump edge %u rent %016llx owner %u handle %u slot %u gone %u shadowed %u", (unsigned)e->c->cfg.id,
                     (unsigned long long)x->session, (unsigned)x->owner, (unsigned)x->handle, (unsigned)x->slot,
                     (unsigned)x->gone, (unsigned)x->shadowed);
    }
}

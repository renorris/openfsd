/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* ctl core: edge registry with leases, the session registry and label
 * index (soft state, rebuilt from the edges), subscriptions, the
 * directory and the client edge list, and the store-backed requests
 * edges forward (logins, sectors, flight plans). See ctl.h. */
#include <stdlib.h>
#include <string.h>

#include "core/compat.h"
#include "core/log.h"
#include "core/text.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "crypto/keytext.h"
#include "ctl/internal.h"
#include "text/server.h"
#include "v2/msg.h"
#include "v2/p2p.h"

#define CORE_MAX_EDGES 256u
#define CORE_MAX_CANARY 32u
#define CORE_PUSH_MAX 1500u /* subscription changes per message */
#define NETWORK_LOOK_MS 1000 /* how often the settings are asked for the network's name */
#define P2P_WANT_MS 5000    /* both sides' wants must be this fresh */
#define P2P_TICKET_S 300u   /* lifetime of tickets across edges */
#define P2P_SKEW_S 5u
#define P2P_MAX_PEERS 16u

/* A pair of sessions on different edges that asked for a ticket. */
typedef struct {
    uint64_t sess;
    int cid;
    uint8_t tpub[32];
    uint8_t mode, nt;
    char group[33];
    long long at;                /* ms; 0: not asked */
    uint64_t ticket;             /* what it holds (0: none) */
} core_want;

typedef struct {
    uint64_t lo, hi;
    uint64_t ticket;             /* 0: none yet */
    uint32_t not_after;
    core_want w[2];              /* [0]: lo, [1]: hi */
} core_pair;

typedef struct {
    char path[24];
    int ok;
    unsigned latency_ms;
    long long at_ms;
    unsigned long long runs, fails;
} core_canary_path;

struct ctl_core {
    ctl *c;
    core_edge e[CORE_MAX_EDGES];
    size_t ne;
    core_sess *s;
    size_t ns, caps;
    uint32_t *sfree;
    size_t nsfree;
    ctl_map by_id;
    uint32_t dir_serial, el_serial;
    int dir_dirty, el_dirty;
    char network[V2_NETWORK_MAX + 1]; /* its name as the edges have it */
    long long network_ms;             /* when to look at the settings and the token keys again */
    uint8_t tkeys[CTL_MAX_KEYS][32];  /* the token keys as the edges have them */
    size_t ntkeys;
    buf subs_push;               /* pending (cell, edge, on) triples */
    unsigned npush;
    buf moved;                   /* pending (session, edge) pairs */
    unsigned nmoved;
    uint64_t term;
    int leader;
    uint8_t ed_secret[64], ed_pub[32];
    char **core_links;
    size_t n_core_links;
    unsigned jobs;
    core_canary_path canary[CORE_MAX_CANARY];
    size_t ncanary;
    unsigned long long expired, auth_requests, claims, moved_total, auth_busy;
    jobgate *gate;               /* password checks (cfg.auth_gate or own_gate) */
    jobgate *own_gate;
    core_pair *pairs;
    size_t npairs, cappairs;
    ctl_map pair_by_key;
    unsigned long long p2p_issued, p2p_renewed, p2p_ended;
    log_limit key_log; /* servers with a key it does not know: anybody can be one */
    struct { uint64_t id; long long until; } *killed; /* sessions whose resume tokens no edge may take */
    size_t nkilled, capkilled;
};

static long long now_ms(ctl_core *k) { return (long long)(ctl_now_us(k->c) / 1000u); }

/* ---- edges --------------------------------------------------------------------------- */

static core_edge *edge_by_id(ctl_core *k, uint16_t id)
{
    size_t i;
    for (i = 0; i < k->ne; i++)
        if (k->e[i].used && k->e[i].id == id)
            return &k->e[i];
    return NULL;
}

static core_edge *edge_of_link(ctl_core *k, ctl_link *l)
{
    core_edge *e = l->user;
    (void)k;
    if (e == NULL || e->link != l)
        return NULL;
    return e;
}

static int key_allowed(ctl_core *k, const uint8_t key[32])
{
    size_t i;
    if (k->c->cfg.allow_any_edge || memcmp(key, k->c->cfg.key.pub, 32) == 0)
        return 1;
    for (i = 0; i < k->c->cfg.n_edge_keys; i++)
        if (memcmp(k->c->cfg.edge_keys[i], key, 32) == 0)
            return 1;
    return 0;
}

int core_is_leader(ctl_core *k) { return k->leader; }

/* A group that has no token key yet can give its edges none. One of our own
 * would be good only until the group's exists: edges that registered before
 * and after would not take each other's tokens. */
static int has_token_key(ctl *c)
{
    uint8_t keys[CTL_MAX_KEYS][32];
    size_t n;
    if (c->cfg.token_keys == NULL)
        return 1;
    n = c->cfg.token_keys(c->cfg.token_keys_ud, keys, CTL_MAX_KEYS);
    crypto_wipe_mem(keys, sizeof keys);
    return n > 0;
}

static void check_leader(ctl_core *k)
{
    uint64_t term = 1;
    int lead = k->c->cfg.is_leader ? k->c->cfg.is_leader(k->c->cfg.leader_ud, &term) : 1;
    if (lead && !k->leader && !has_token_key(k->c))
        lead = 0; /* a group that is founding itself: its first key comes in a moment */
    if (lead && !k->leader)
        log_info(TE(server_ctl_log_core_leading), (unsigned long long)term);
    if (!lead && k->leader) {
        size_t i;
        log_info(TE(server_ctl_log_core_lost_leadership));
        for (i = 0; i < k->ne; i++) {
            if (k->e[i].used && k->e[i].link != NULL && !k->e[i].local) {
                ctl_link *l = k->e[i].link;
                k->e[i].link = NULL;
                l->user = NULL;
                link_close(l, TE(server_ctl_log_closed_not_leader));
            }
        }
    }
    k->leader = lead;
    k->term = term;
}

/* ---- sessions -------------------------------------------------------------------------- */

static core_sess *sess_get(ctl_core *k, uint64_t id)
{
    uint32_t i;
    if (!ctl_map_get(&k->by_id, id, &i))
        return NULL;
    return &k->s[i];
}

static core_sess *sess_add(ctl_core *k, uint64_t id)
{
    uint32_t i;
    if (k->nsfree > 0) {
        i = k->sfree[--k->nsfree];
    } else {
        if (k->ns == k->caps) {
            size_t nc = k->caps ? k->caps * 2u : 256u;
            core_sess *ns = realloc(k->s, nc * sizeof *ns);
            uint32_t *nf;
            if (ns == NULL)
                return NULL;
            k->s = ns;
            nf = realloc(k->sfree, nc * sizeof *nf);
            if (nf == NULL)
                return NULL;
            k->sfree = nf;
            k->caps = nc;
        }
        i = (uint32_t)k->ns++;
    }
    memset(&k->s[i], 0, sizeof k->s[i]);
    k->s[i].id = id;
    k->s[i].used = 1;
    if (ctl_map_put(&k->by_id, id, i) != 0) {
        k->s[i].used = 0;
        k->sfree[k->nsfree++] = i;
        return NULL;
    }
    return &k->s[i];
}

static void sess_del(ctl_core *k, core_sess *s)
{
    uint32_t i = (uint32_t)(s - k->s);
    ctl_map_del(&k->by_id, s->id);
    s->used = 0;
    k->sfree[k->nsfree++] = i;
}

static void push_moved(ctl_core *k, uint64_t id, uint16_t edge)
{
    cw_u64(&k->moved, id);
    cw_u16(&k->moved, edge);
    k->nmoved++;
    k->moved_total++;
}

/* ---- subscriptions ------------------------------------------------------------------------ */

static void push_sub(ctl_core *k, unsigned cell, uint16_t edge, int on)
{
    cw_u16(&k->subs_push, cell);
    cw_u16(&k->subs_push, edge);
    cw_u8(&k->subs_push, on ? 1u : 0u);
    k->npush++;
}

static void clear_cells(ctl_core *k, core_edge *e)
{
    unsigned i;
    if (e->cells == NULL)
        return;
    for (i = 0; i < CTL_CELLS; i++)
        if (e->cells[i >> 3] & (1u << (i & 7u)))
            push_sub(k, i, e->id, 0);
    memset(e->cells, 0, CTL_CELLS / 8u);
}

/* ---- sending ----------------------------------------------------------------------------------- */

static void send_all(ctl_core *k, const buf *b)
{
    size_t i;
    for (i = 0; i < k->ne; i++)
        if (k->e[i].used && k->e[i].alive && k->e[i].link != NULL)
            (void)link_send_buf(k->e[i].link, b);
}

static void put_dir_entry(buf *b, const core_edge *e)
{
    cw_u16(b, e->id);
    cw_u8(b, e->role);
    cw_u8(b, (e->alive ? CTL_DF_ALIVE : 0u) | ((e->flags & CTL_EF_DRAINING) ? CTL_DF_DRAINING : 0u));
    cw_str(b, e->region);
    cw_str(b, e->host);
    cw_u16(b, e->port);
    cw_fix(b, e->key, 32);
}

static void build_dir(ctl_core *k, buf *b)
{
    size_t i, n = 0;
    for (i = 0; i < k->ne; i++)
        n += k->e[i].used ? 1u : 0u;
    buf_reset(b);
    cw_u8(b, CT_DIR);
    cw_u32(b, k->dir_serial);
    cw_u8(b, (unsigned)n);
    for (i = 0; i < k->ne; i++)
        if (k->e[i].used)
            put_dir_entry(b, &k->e[i]);
}

/* The clients' EDGE_LIST: alive edges with a public address, least loaded
 * first (new connections are steered there), signed. Empty unless at
 * least two edges can take clients. */
static size_t build_edge_list(ctl_core *k, uint8_t *out, size_t cap)
{
    v2_msg m;
    buf b;
    size_t i, j, n = 0, len;
    core_edge *order[CORE_MAX_EDGES];
    char host[V2_MAX_EDGES][sizeof order[0]->host + 2u];
    for (i = 0; i < k->ne; i++) {
        core_edge *e = &k->e[i];
        if (!e->used || !e->alive || e->role != CTL_ROLE_EDGE || e->host[0] == '\0' || e->port == 0 ||
            strcmp(e->host, "0.0.0.0") == 0 || strcmp(e->host, "::") == 0)
            continue;
        order[n++] = e;
    }
    if (n < 2)
        return 0;
    /* insertion sort by load (sessions / max), draining last */
    for (i = 1; i < n; i++) {
        core_edge *x = order[i];
        double lx = (x->flags & CTL_EF_DRAINING) ? 2.0
                                                 : (double)x->sessions / (double)(x->max_sessions ? x->max_sessions : 100000u);
        for (j = i; j > 0; j--) {
            core_edge *y = order[j - 1u];
            double ly = (y->flags & CTL_EF_DRAINING)
                            ? 2.0
                            : (double)y->sessions / (double)(y->max_sessions ? y->max_sessions : 100000u);
            if (ly <= lx)
                break;
            order[j] = y;
        }
        order[j] = x;
    }
    v2_msg_init(&m, V2_MSG_EDGE_LIST);
    m.u.edge_list.serial = k->el_serial;
    for (i = 0; i < n && i < V2_MAX_EDGES; i++) {
        v2_edge *d = &m.u.edge_list.e[i];
        d->edge = order[i]->id;
        d->flags = (order[i]->flags & CTL_EF_DRAINING) ? V2_EDGE_DRAINING : 0u;
        (void)v2_edge_host_put(host[i], sizeof host[i], order[i]->host); /* not empty, and there is room */
        d->host = slice_cstr(host[i]);
        d->port = order[i]->port;
        d->key = slice_make((const char *)order[i]->key, 32);
    }
    m.u.edge_list.count = (uint8_t)i;
    m.u.edge_list.sig = slice_make("", 0);
    buf_init(&b, V2_MSG_MAX);
    if (v2_msg_encode(&b, &m) != V2_MSG_OK || b.err || b.len + 64u > cap) {
        buf_free(&b);
        return 0;
    }
    {
        uint8_t sig[64];
        /* The signature covers the bytes before the sig field (its length
         * byte is the last byte of the unsigned encoding). */
        ed25519_sign(sig, k->ed_secret, (const uint8_t *)b.p, b.len - 1u);
        m.u.edge_list.sig = slice_make((const char *)sig, 64);
        buf_reset(&b);
        if (v2_msg_encode(&b, &m) != V2_MSG_OK || b.err) {
            buf_free(&b);
            return 0;
        }
    }
    len = b.len;
    memcpy(out, b.p, len);
    buf_free(&b);
    return len;
}

static void send_edge_list(ctl_core *k, ctl_link *only)
{
    uint8_t el[V2_MSG_MAX];
    size_t n = build_edge_list(k, el, sizeof el);
    buf *b = &k->c->mb2;
    buf_reset(b);
    cw_u8(b, CT_EDGELIST);
    cw_bytes(b, el, n);
    if (only)
        (void)link_send_buf(only, b);
    else
        send_all(k, b);
}

static void send_subs_full(ctl_core *k, ctl_link *l)
{
    buf *b = &k->c->mb2;
    size_t i;
    unsigned n = 0;
    unsigned c;
    size_t count_at;
    buf_reset(b);
    cw_u8(b, CT_SUBS_PUSH);
    cw_u8(b, 1);
    count_at = b->len;
    cw_u16(b, 0);
    for (i = 0; i < k->ne; i++) {
        core_edge *e = &k->e[i];
        if (!e->used || !e->alive || e->cells == NULL)
            continue;
        for (c = 0; c < CTL_CELLS; c++) {
            if (!(e->cells[c >> 3] & (1u << (c & 7u))))
                continue;
            if (n == CORE_PUSH_MAX) {
                b->p[count_at] = (char)(n >> 8);
                b->p[count_at + 1u] = (char)n;
                (void)link_send_buf(l, b);
                buf_reset(b);
                cw_u8(b, CT_SUBS_PUSH);
                cw_u8(b, 0);
                count_at = b->len;
                cw_u16(b, 0);
                n = 0;
            }
            cw_u16(b, c);
            cw_u16(b, e->id);
            cw_u8(b, 1);
            n++;
        }
    }
    b->p[count_at] = (char)(n >> 8);
    b->p[count_at + 1u] = (char)n;
    (void)link_send_buf(l, b);
}

static void send_moved_full(ctl_core *k, ctl_link *l)
{
    buf *b = &k->c->mb2;
    size_t i;
    unsigned n = 0;
    size_t count_at;
    buf_reset(b);
    cw_u8(b, CT_MOVED_ALL);
    count_at = b->len;
    cw_u16(b, 0);
    for (i = 0; i < k->ns; i++) {
        core_sess *s = &k->s[i];
        if (!s->used || s->edge == V2_SESSION_EDGE(s->id))
            continue;
        if (n == 1000u) {
            b->p[count_at] = (char)(n >> 8);
            b->p[count_at + 1u] = (char)n;
            (void)link_send_buf(l, b);
            buf_reset(b);
            cw_u8(b, CT_MOVED_ALL);
            count_at = b->len;
            cw_u16(b, 0);
            n = 0;
        }
        cw_u64(b, s->id);
        cw_u16(b, s->edge);
        n++;
    }
    b->p[count_at] = (char)(n >> 8);
    b->p[count_at + 1u] = (char)n;
    (void)link_send_buf(l, b);
}

size_t core_token_keys(void *ud, uint8_t (*out)[32], size_t cap)
{
    ctl *c = ud;
    size_t n = 0;
    if (cap == 0)
        return 0;
    if (c->cfg.token_keys)
        n = c->cfg.token_keys(c->cfg.token_keys_ud, out, cap);
    if (n == 0) {
        /* A key derived from the core's static key: every edge signs with it. */
        hmac_sha256(c->cfg.key.priv, 32, "openfsd ctl token key", 21, out[0]);
        n = 1;
    }
    return n;
}

/* The token keys to l, in its welcome or, when they changed, on their own.
 * The first one signs. */
static void send_keys(ctl_core *k, ctl_link *l, int welcome, uint16_t id)
{
    buf *b = &k->c->mb;
    uint8_t keys[CTL_MAX_KEYS][32];
    size_t n = core_token_keys(k->c, keys, CTL_MAX_KEYS), i;
    buf_reset(b);
    if (welcome) {
        cw_u8(b, CT_WELCOME);
        cw_u64(b, k->term);
        cw_u32(b, k->c->cfg.lease_ms);
        cw_u16(b, id);
    } else {
        cw_u8(b, CT_KEYS);
    }
    cw_u8(b, (unsigned)n);
    for (i = 0; i < n; i++)
        cw_fix(b, keys[i], 32);
    if (welcome)
        cw_u8(b, 1);
    crypto_wipe_mem(keys, sizeof keys);
    (void)link_send_buf(l, b);
    if (b->len > 0)
        crypto_wipe_mem(b->p, b->len);
}

/* The token keys into k->tkeys. 1 if others were there. */
static int keys_look(ctl_core *k)
{
    uint8_t now[CTL_MAX_KEYS][32];
    size_t n;
    int changed;
    memset(now, 0, sizeof now);
    n = core_token_keys(k->c, now, CTL_MAX_KEYS);
    changed = n != k->ntkeys || !crypto_ct_equal(now, k->tkeys, sizeof now);
    if (changed) {
        memcpy(k->tkeys, now, sizeof now);
        k->ntkeys = n;
    }
    crypto_wipe_mem(now, sizeof now);
    return changed;
}

/* Every registered edge gets the keys as they are now. One that is away gets
 * them when it registers. Relays neither sign nor check anything. */
static void push_keys(ctl_core *k)
{
    size_t i;
    unsigned n = 0;
    for (i = 0; i < k->ne; i++) {
        core_edge *e = &k->e[i];
        if (e->used && e->alive && e->link != NULL && e->role == CTL_ROLE_EDGE) {
            send_keys(k, e->link, 0, e->id);
            n++;
        }
    }
    if (n > 0)
        log_info("ctl: the token keys changed: %u edges told", n);
}

/* The network's name into k->network. 1 if it changed. */
static int network_look(ctl_core *k)
{
    const char *z = k->c->cfg.network != NULL ? k->c->cfg.network(k->c->cfg.network_ctx) : NULL;
    char now[sizeof k->network];
    size_t n = z != NULL ? strlen(z) : 0;
    if (n > V2_NETWORK_MAX) { /* whole characters */
        n = V2_NETWORK_MAX;
        while (n > 0 && ((unsigned char)z[n] & 0xc0u) == 0x80u)
            n--;
    }
    memset(now, 0, sizeof now);
    if (n > 0)
        memcpy(now, z, n);
    if (memcmp(now, k->network, sizeof now) == 0)
        return 0;
    memcpy(k->network, now, sizeof now);
    return 1;
}

static void put_network(const ctl_core *k, buf *b)
{
    buf_reset(b);
    cw_u8(b, CT_NETWORK);
    cw_str(b, k->network);
}

/* ---- registration ------------------------------------------------------------------------------ */

int core_accept(ctl_core *k, ctl_link *l, const ctl_hello *h)
{
    if (h->role != CTL_ROLE_EDGE && h->role != CTL_ROLE_RELAY)
        return -1;
    if (!key_allowed(k, l->remote_key)) {
        log_limited(&k->key_log, LOG_WARN, now_ms(k), TE(server_ctl_log_refused_key), (unsigned)h->id);
        return -1;
    }
    return 0;
}

static void send_not_leader(ctl_core *k, ctl_link *l)
{
    const char *lead = k->c->cfg.leader_link ? k->c->cfg.leader_link(k->c->cfg.leader_ud) : NULL;
    buf *b = &k->c->mb;
    buf_reset(b);
    cw_u8(b, CT_NOT_LEADER);
    cw_str(b, lead ? lead : "");
    (void)link_send_buf(l, b);
}

static void edge_died(ctl_core *k, core_edge *e, const char *why)
{
    size_t i;
    long long until = now_ms(k) + (long long)k->c->cfg.orphan_ms;
    if (!e->alive)
        return;
    log_info(TE(server_ctl_log_lost), e->role == CTL_ROLE_RELAY ? "relay" : "edge", (unsigned)e->id, why);
    e->alive = 0;
    k->expired++;
    if (e->link != NULL) {
        ctl_link *l = e->link;
        e->link = NULL;
        l->user = NULL;
        link_close(l, why);
    }
    for (i = 0; i < k->ns; i++) {
        core_sess *s = &k->s[i];
        if (s->used && s->edge == e->id && !s->orphan) {
            s->orphan = 1;
            s->orphan_until = until;
        }
    }
    /* Its subscriptions stay while its sessions may still be there: edges
     * that still reach it keep sending (the data plane outlives us). */
    e->cells_until = until;
    k->dir_serial++;
    k->dir_dirty = 1;
    k->el_serial++;
    k->el_dirty = 1;
}

/* ---- killed sessions: their resume tokens count nowhere ------------------------------------ */

#define KILLED_KEEP_MS 600000 /* longer than a token lasts */

static void put_killed(buf *b, const uint64_t *id, unsigned n)
{
    unsigned i;
    buf_reset(b);
    cw_u8(b, CT_VOID);
    cw_u16(b, n);
    for (i = 0; i < n; i++)
        cw_u64(b, id[i]);
}

static void on_killed(ctl_core *k, core_edge *from, cr *r)
{
    unsigned n = cr_u16(r), i;
    size_t j, m;
    for (i = 0; i < n; i++) {
        uint64_t id = cr_u64(r);
        if (r->err || id == 0)
            break;
        for (j = 0, m = 0; j < k->nkilled; j++)
            if (k->killed[j].until > now_ms(k))
                k->killed[m++] = k->killed[j];
        k->nkilled = m;
        for (j = 0; j < k->nkilled && k->killed[j].id != id; j++) {
        }
        if (j < k->nkilled)
            continue; /* everybody was told */
        if (k->nkilled == k->capkilled) {
            size_t cap = k->capkilled ? k->capkilled * 2u : 16u;
            void *p = realloc(k->killed, cap * sizeof *k->killed);
            if (p != NULL) {
                k->killed = p;
                k->capkilled = cap;
            }
        }
        if (k->nkilled < k->capkilled) { /* else: told now, but not to an edge that comes later */
            k->killed[k->nkilled].id = id;
            k->killed[k->nkilled++].until = now_ms(k) + KILLED_KEEP_MS;
        }
        put_killed(&k->c->mb2, &id, 1);
        for (j = 0; j < k->ne; j++)
            if (k->e[j].used && &k->e[j] != from && k->e[j].link != NULL && k->e[j].role == CTL_ROLE_EDGE)
                (void)link_send_buf(k->e[j].link, &k->c->mb2);
    }
}

static void send_killed(ctl_core *k, ctl_link *l)
{
    uint64_t id[500];
    unsigned n = 0;
    size_t i;
    for (i = 0; i < k->nkilled; i++) {
        if (k->killed[i].until <= now_ms(k))
            continue;
        id[n++] = k->killed[i].id;
        if (n == sizeof id / sizeof id[0]) {
            put_killed(&k->c->mb2, id, n);
            (void)link_send_buf(l, &k->c->mb2);
            n = 0;
        }
    }
    if (n > 0) {
        put_killed(&k->c->mb2, id, n);
        (void)link_send_buf(l, &k->c->mb2);
    }
}

/* ---- accounts that were changed: the v2 server here remembers them (v2srv/killed.c) ----------- */

static void put_account(buf *b, const v2srv_account *a)
{
    cw_u32(b, (uint32_t)a->cid);
    cw_u32(b, a->epoch);
    cw_u8(b, a->why);
    cw_i64(b, a->until);
}

static int kill_at(ctl_core *k, uint64_t id, uint16_t edge, const char *reason)
{
    core_edge *t = edge_by_id(k, edge);
    buf *b = &k->c->mb2;
    if (t == NULL || t->link == NULL)
        return -1;
    buf_reset(b);
    cw_u8(b, CT_KILL);
    cw_u64(b, id);
    cw_str(b, reason ? reason : "");
    return link_send_buf(t->link, b);
}

int core_kick(ctl_core *k, uint64_t id, const char *reason)
{
    const core_sess *s = sess_get(k, id);
    return s != NULL ? kill_at(k, id, s->edge, reason) : -1;
}

void core_account(ctl_core *k, const v2srv_account *a)
{
    buf *b = &k->c->mb2;
    size_t i, j;
    for (i = 0; i < k->ne; i++) {
        const core_edge *e = &k->e[i];
        if (!e->used || e->local || e->link == NULL || e->role != CTL_ROLE_EDGE)
            continue; /* the local one has told us */
        if (e->link->hello.caps & CTL_CAP_ACCOUNT) {
            buf_reset(b);
            cw_u8(b, CT_ACCOUNT);
            cw_u16(b, 1);
            put_account(b, a);
            (void)link_send_buf(e->link, b);
            continue;
        }
        for (j = 0; j < k->ns; j++) /* it does not say in which language its people read */
            if (k->s[j].used && !k->s[j].orphan && k->s[j].edge == e->id && k->s[j].cid == a->cid)
                (void)kill_at(k, k->s[j].id, e->id, text_get(TEXT_ENGLISH, v2srv_account_text(a->why)));
    }
}

static void send_accounts(ctl_core *k, ctl_link *l)
{
    buf *b = &k->c->mb2;
    v2srv_account a;
    size_t i = 0, at;
    unsigned n;
    if (k->c->v2 == NULL || !(l->hello.caps & CTL_CAP_ACCOUNT))
        return;
    do {
        buf_reset(b);
        cw_u8(b, CT_ACCOUNT);
        at = b->len;
        cw_u16(b, 0);
        for (n = 0; n < 500u && v2srv_account_at(k->c->v2, i, &a); n++, i++)
            put_account(b, &a);
        b->p[at] = (char)(n >> 8);
        b->p[at + 1u] = (char)n;
        if (n > 0)
            (void)link_send_buf(l, b);
    } while (n == 500u);
}

static void on_register(ctl_core *k, ctl_link *l, cr *r)
{
    uint16_t id = (uint16_t)cr_u16(r);
    uint64_t inc = cr_u64(r);
    unsigned flags = cr_u8(r);
    char region[CTL_REGION_MAX + 1], host[128], version[48];
    const char *role, *release;
    uint16_t port;
    uint32_t maxs;
    int compat;
    core_edge *e;
    buf *b = &k->c->mb;
    size_t i;
    cr_str(r, region, sizeof region);
    cr_str(r, host, sizeof host);
    port = (uint16_t)cr_u16(r);
    maxs = cr_u32(r);
    if (r->err || id == 0 || id != l->hello.id) {
        link_close(l, TE(server_ctl_log_closed_bad_registration));
        return;
    }
    /* Its release, if it says (an edge before levels does not: level 1). */
    compat = 1;
    version[0] = '\0';
    if (r->pos < r->n) {
        compat = (int)cr_u16(r);
        (void)cr_u16(r); /* compat_min */
        cr_str(r, version, sizeof version);
        if (r->err) {
            link_close(l, TE(server_ctl_log_closed_bad_registration));
            return;
        }
        for (i = 0; version[i]; i++)
            if (version[i] < 0x21 || version[i] > 0x7e)
                version[i] = '?'; /* it goes into the log */
    }
    if (!k->leader && l->kind != LK_LOCAL) {
        /* Remote edges register with the group's leader. This node's own
         * edge stays with its local core (its store is the group's). */
        send_not_leader(k, l);
        link_close(l, TE(server_ctl_log_closed_not_leader));
        return;
    }
    e = edge_by_id(k, id);
    if (e != NULL && e->alive && e->link != NULL && e->link != l && memcmp(e->key, l->remote_key, 32) != 0) {
        log_warn(TE(server_ctl_log_refused_second), (unsigned)id);
        link_close(l, TE(server_ctl_log_closed_number_in_use));
        return;
    }
    if (e == NULL) {
        for (i = 0; i < k->ne; i++)
            if (!k->e[i].used)
                break;
        if (i == k->ne) {
            if (k->ne == CORE_MAX_EDGES) {
                link_close(l, TE(server_ctl_log_closed_too_many));
                return;
            }
            k->ne++;
        }
        e = &k->e[i];
        memset(e, 0, sizeof *e);
        e->used = 1;
        e->id = id;
    }
    if (e->link != NULL && e->link != l) {
        ctl_link *old = e->link;
        e->link = NULL;
        old->user = NULL;
        link_close(old, TE(server_ctl_log_closed_replaced));
    }
    if (e->inc != inc) {
        /* A new process: what the old one registered is gone (sessions
         * that survive are announced again by whoever holds them). */
        for (i = 0; i < k->ns; i++) {
            core_sess *s = &k->s[i];
            if (s->used && s->edge == id && !s->orphan) {
                s->orphan = 1;
                s->orphan_until = now_ms(k) + (long long)k->c->cfg.orphan_ms;
            }
        }
        clear_cells(k, e);
    }
    e->role = (uint8_t)l->hello.role;
    e->inc = inc;
    e->flags = (uint8_t)flags;
    e->link = l;
    e->cells_until = 0;
    e->local = l->kind == LK_LOCAL;
    memcpy(e->key, l->remote_key, 32);
    memcpy(e->region, region, sizeof region);
    memcpy(e->host, host, sizeof host);
    e->port = port;
    e->max_sessions = maxs;
    e->alive = 1;
    e->lease_until = now_ms(k) + (long long)k->c->cfg.lease_ms;
    if (e->role == CTL_ROLE_EDGE && e->cells == NULL)
        e->cells = calloc(CTL_CELLS / 8u, 1);
    l->user = e;
    role = e->role == CTL_ROLE_RELAY ? "relay" : "edge";
    release = version[0] ? version : TE(server_ctl_log_release_unknown);
    if (region[0])
        log_info(TE(server_ctl_log_registered_region), role, (unsigned)id, region, host, (unsigned)port, release, compat);
    else
        log_info(TE(server_ctl_log_registered), role, (unsigned)id, host, (unsigned)port, release, compat);
    if (compat < OPENFSD_COMPAT_MIN)
        log_warn(TE(server_ctl_log_level_unsupported), role, (unsigned)id, compat, OPENFSD_COMPAT_MIN,
                 OPENFSD_COMPAT);
    k->dir_serial++;
    k->dir_dirty = 1;
    k->el_serial++;
    k->el_dirty = 1;
    if (e->role == CTL_ROLE_EDGE && !e->local)
        send_accounts(k, l); /* before the keys, without which it takes no token */
    send_keys(k, l, 1, id);
    if (k->n_core_links > 0) {
        buf_reset(b);
        cw_u8(b, CT_CORES);
        cw_u8(b, (unsigned)k->n_core_links);
        for (i = 0; i < k->n_core_links; i++)
            cw_str(b, k->core_links[i]);
        (void)link_send_buf(l, b);
    }
    build_dir(k, b);
    (void)link_send_buf(l, b);
    if (e->role == CTL_ROLE_EDGE) {
        put_network(k, b);
        (void)link_send_buf(l, b);
        send_edge_list(k, l);
        send_subs_full(k, l);
        send_moved_full(k, l);
        send_killed(k, l);
    }
}

/* ---- store jobs ------------------------------------------------------------------------------------ */

enum { JOB_AUTH = 1, JOB_CLAIM, JOB_RELEASE, JOB_HELD, JOB_FP_PUT, JOB_FP_TOUCH, JOB_FP_GET, JOB_DEVKEY, JOB_BLOCKS,
       JOB_BLOCK };

typedef struct {
    gate_job base;               /* the first member; password checks go through the gate */
    pwg_try guard;               /* AUTH */
    int asked;                   /* AUTH: what pwg_ask said */
    uint32_t since_ms;           /* AUTH: when the edge asked (ctl_now_ms) */
    ctl_core *k;
    int kind;
    uint16_t edge;
    uint64_t inc;
    uint32_t req;
    store *db;
    fsd_auth_fn auth;
    void *auth_ctx;
    int cid;
    char secret[2048];
    size_t secret_len;
    char ip[64];
    int device;                  /* AUTH with a device key: secret = key || signature over hash */
    uint8_t hash[64];
    uint8_t pub[32];             /* DEVKEY */
    char name[33];
    int has_epoch;
    uint32_t epoch;
    long long now, takeover, session;
    int rc, banned;
    int blocked, on;             /* BLOCK */
    int *cids;                   /* BLOCKS */
    int ncids;
    fsd_auth_result ares;
    store_sector want, row;
    store_sector *rows;
    int nrows;
    store_flightplan fp;
} core_job;

static void job_run(job *j)
{
    core_job *a = (core_job *)j;
    switch (a->kind) {
    case JOB_AUTH:
        if (a->device)
            (void)v2srv_devkey_check(a->db, a->cid, (const uint8_t *)a->secret, a->hash,
                                     (const uint8_t *)a->secret + 32, &a->ares);
        else if (a->auth)
            a->auth(a->auth_ctx, a->cid, a->secret, a->secret_len, &a->ares);
        a->base.then = a->ares.then;
        if (a->ares.ok && a->db != NULL && (a->banned = v2srv_banned(a->db, a->cid, a->ip, a->now / 1000)) < 0) {
            a->banned = a->ares.ok = 0;
            a->ares.unavailable = 1;
        }
        break;
    case JOB_CLAIM:
        if (a->db == NULL) {
            a->rc = -1;
            break;
        }
        /* The store keeps sector times in unix seconds, edges work in ms
         * (as the v2 server's own store authority). */
        a->want.claimed_at /= 1000;
        a->want.lease_until = (a->want.lease_until + 999) / 1000;
        a->rc = store_sector_claim(a->db, &a->want, a->now / 1000, &a->row);
        if (a->rc == STORE_CONFLICT && a->takeover != 0 && a->row.owner_session == a->takeover &&
            a->row.owner_cid == a->want.owner_cid) {
            if (store_sector_release(a->db, a->want.name, a->takeover) == 0)
                a->rc = store_sector_claim(a->db, &a->want, a->now / 1000, &a->row);
        }
        if (a->rc == 0 || a->rc == STORE_CONFLICT) {
            a->row.claimed_at *= 1000;
            a->row.lease_until *= 1000;
        }
        break;
    case JOB_RELEASE:
        if (a->db)
            (void)store_sector_release(a->db, a->want.name, a->session);
        break;
    case JOB_HELD: {
        int n = 0, i, m = 0;
        a->rows = calloc(256, sizeof *a->rows);
        if (a->db == NULL || a->rows == NULL || store_sector_list(a->db, a->rows, 256, &n) != 0)
            n = 0;
        for (i = 0; i < n; i++) {
            if (a->rows[i].owner_session == a->session && a->rows[i].lease_until * 1000 > a->now) {
                a->rows[m] = a->rows[i];
                a->rows[m].claimed_at *= 1000;
                a->rows[m].lease_until *= 1000;
                m++;
            }
        }
        a->nrows = m;
        break;
    }
    case JOB_FP_PUT:
        a->rc = a->db ? store_fp_put(a->db, &a->fp, a->now / 1000) : -1;
        break;
    case JOB_FP_TOUCH:
        a->rc = a->db ? store_fp_touch(a->db, a->fp.cid, a->fp.callsign, a->session, a->now / 1000) : -1;
        break;
    case JOB_FP_GET:
        a->rc = a->db ? store_fp_get(a->db, a->fp.cid, a->fp.callsign, &a->fp) : -1;
        break;
    case JOB_DEVKEY:
        a->rc = v2srv_devkey_store_of(a->db, a->cid, a->has_epoch ? &a->epoch : NULL, a->pub, a->name, a->now / 1000);
        break;
    case JOB_BLOCKS:
        a->cids = calloc(256, sizeof *a->cids);
        a->rc = a->db && a->cids ? store_block_list(a->db, a->cid, a->cids, 256, &a->ncids) : -1;
        break;
    case JOB_BLOCK:
        a->rc = a->db ? store_block_set(a->db, a->cid, a->blocked, a->on, a->now / 1000) : -1;
        break;
    default:
        break;
    }
}

static void put_sector(buf *b, const store_sector *s)
{
    cw_str(b, s->name);
    cw_u32(b, (uint32_t)s->owner_cid);
    cw_i64(b, s->owner_session);
    cw_str(b, s->callsign);
    cw_i64(b, s->claimed_at);
    cw_i64(b, s->lease_until);
    cw_i64(b, s->term);
}

static void put_fp(buf *b, const store_flightplan *fp)
{
    cw_i64(b, fp->id);
    cw_u32(b, (uint32_t)fp->cid);
    cw_i64(b, fp->session_id);
    cw_str(b, fp->callsign);
    cw_u32(b, (uint32_t)fp->revision);
    cw_str(b, fp->plan);
    cw_i64(b, fp->filed_at);
    cw_i64(b, fp->updated_at);
    cw_i64(b, fp->active_at);
    cw_i64(b, fp->changed_ms);
}

/* The limit on attempts at the account, and what came of the check. The edge
 * has seen to the address's. */
static int auth_ask(ctl_core *k, core_job *a)
{
    a->guard.cid = a->cid;
    a->guard.lane = PWG_LANE_NONE;
    a->guard.password = !a->device && !pwg_is_token(k->c->cfg.guard, a->secret, a->secret_len);
    a->asked = pwg_ask(k->c->cfg.guard, &a->guard, a->ip, now_ms(k));
    a->base.first = a->guard.known;
    jobgate_from(&a->base, a->ip);
    return a->asked == PWG_CHECK;
}

/* The edge that asked, if it is still there to hear the answer. */
static core_edge *job_edge(const core_job *a)
{
    core_edge *e = edge_by_id(a->k, a->edge);
    return e != NULL && e->alive && e->link != NULL && e->inc == a->inc ? e : NULL;
}

/* A login that nobody waits for any more: its edge has gone, or has given up. */
static int auth_stale(gate_job *g)
{
    const core_job *a = (const core_job *)g;
    return job_edge(a) == NULL || ctl_now_ms(a->k->c) - a->since_ms >= CTL_AUTH_TIMEOUT_MS;
}

static void auth_settle(ctl_core *k, core_job *a)
{
    int known = a->base.ran && (a->ares.ok || !a->ares.unavailable);
    if (a->kind == JOB_AUTH && a->asked == PWG_CHECK)
        pwg_done(k->c->cfg.guard, &a->guard, !known ? PWG_UNCHECKED : a->ares.ok ? PWG_RIGHT : PWG_WRONG, now_ms(k));
}

static void job_done(job *j)
{
    core_job *a = (core_job *)j;
    ctl_core *k = a->k;
    core_edge *e = job_edge(a);
    buf *b = &k->c->mb;
    int i;
    k->jobs--;
    auth_settle(k, a);
    if (e == NULL || a->req == 0) {
        free(a->rows);
        free(a->cids);
        crypto_wipe_mem(a, sizeof *a);
        free(a);
        return;
    }
    buf_reset(b);
    switch (a->kind) {
    case JOB_AUTH: {
        int res = V2SRV_LOGIN_OK;
        k->auth_busy += a->base.busy != 0;
        if (!a->base.ran) /* refused or cancelled by the gate */
            res = V2SRV_LOGIN_BUSY;
        else if (!a->ares.ok)
            res = a->ares.unavailable ? V2SRV_LOGIN_UNAVAILABLE : V2SRV_LOGIN_BAD;
        else if (a->banned)
            res = V2SRV_LOGIN_BANNED;
        else if (k->c->v2 != NULL && v2srv_login_old(k->c->v2, a->cid, a->ares.epoch))
            res = V2SRV_LOGIN_UNAVAILABLE; /* changed meanwhile: it asks again (a newer edge would see it too) */
        cw_u8(b, CT_AUTH_R);
        cw_u32(b, a->req);
        cw_u8(b, (unsigned)res);
        cw_u32(b, (uint32_t)a->ares.max_rating);
        cw_str(b, a->base.ran && a->ares.ok ? a->ares.language : "");
        cw_u8(b, a->asked == PWG_ACCOUNT ? 1u : 0u);
        cw_u32(b, a->ares.epoch);
        break;
    }
    case JOB_RELEASE:
        memset(&a->row, 0, sizeof a->row);
        a->rc = 0;
        /* fall through */
    case JOB_CLAIM: {
        core_sess *o = a->rc == STORE_CONFLICT ? sess_get(k, (uint64_t)a->row.owner_session) : NULL;
        cw_u8(b, CT_CLAIM_R);
        cw_u32(b, a->req);
        cw_u32(b, (uint32_t)a->rc);
        put_sector(b, &a->row);
        cw_u8(b, o != NULL && !o->orphan ? 1u : 0u);
        break;
    }
    case JOB_HELD:
        cw_u8(b, CT_HELD_R);
        cw_u32(b, a->req);
        cw_u8(b, (unsigned)a->nrows);
        for (i = 0; i < a->nrows; i++)
            put_sector(b, &a->rows[i]);
        break;
    case JOB_FP_PUT:
    case JOB_FP_TOUCH:
    case JOB_FP_GET:
        cw_u8(b, CT_FP_R);
        cw_u32(b, a->req);
        cw_u32(b, (uint32_t)a->rc);
        put_fp(b, &a->fp);
        break;
    case JOB_DEVKEY:
        cw_u8(b, CT_DEVKEY_R);
        cw_u32(b, a->req);
        cw_u32(b, (uint32_t)a->rc);
        break;
    case JOB_BLOCKS:
    case JOB_BLOCK:
        cw_u8(b, CT_P2P_BLOCKS_R);
        cw_u32(b, a->req);
        cw_u32(b, (uint32_t)a->rc);
        if (a->rc != 0)
            a->ncids = 0;
        cw_u16(b, (unsigned)a->ncids);
        for (i = 0; i < a->ncids; i++)
            cw_u32(b, (uint32_t)a->cids[i]);
        break;
    default:
        break;
    }
    if (b->len > 0)
        (void)link_send_buf(e->link, b);
    free(a->rows);
    free(a->cids);
    crypto_wipe_mem(a, sizeof *a);
    free(a);
}

static core_job *job_new(ctl_core *k, core_edge *e, int kind, uint32_t req)
{
    core_job *a = calloc(1, sizeof *a);
    if (a == NULL)
        return NULL;
    a->base.base.run = job_run;
    a->base.base.done = job_done;
    a->base.owner = k;
    a->k = k;
    a->kind = kind;
    a->edge = e->id;
    a->inc = e->inc;
    a->req = req;
    a->db = k->c->cfg.db;
    a->now = ctl_unix_ms(k->c);
    return a;
}

static void job_go(ctl_core *k, core_job *a)
{
    k->jobs++;
    if (k->c->cfg.w != NULL) {
        workers_submit(k->c->cfg.w, &a->base.base);
    } else {
        job_run(&a->base.base);
        job_done(&a->base.base);
    }
}

static void get_sector(cr *r, store_sector *s)
{
    memset(s, 0, sizeof *s);
    cr_str(r, s->name, sizeof s->name);
    s->owner_cid = (int)cr_u32(r);
    s->owner_session = cr_i64(r);
    cr_str(r, s->callsign, sizeof s->callsign);
    s->claimed_at = cr_i64(r);
    s->lease_until = cr_i64(r);
    s->term = cr_i64(r);
}

static void get_fp(cr *r, store_flightplan *fp)
{
    memset(fp, 0, sizeof *fp);
    fp->id = cr_i64(r);
    fp->cid = (int)cr_u32(r);
    fp->session_id = cr_i64(r);
    cr_str(r, fp->callsign, sizeof fp->callsign);
    fp->revision = (int)cr_u32(r);
    cr_str(r, fp->plan, sizeof fp->plan);
    fp->filed_at = cr_i64(r);
    fp->updated_at = cr_i64(r);
    fp->active_at = cr_i64(r);
    fp->changed_ms = cr_i64(r);
}

/* Shared with edge.c through these two wrappers. */
void ctl_put_sector(buf *b, const store_sector *s);
void ctl_get_sector(cr *r, store_sector *s);
void ctl_put_fp(buf *b, const store_flightplan *fp);
void ctl_get_fp(cr *r, store_flightplan *fp);
void ctl_put_sector(buf *b, const store_sector *s) { put_sector(b, s); }
void ctl_get_sector(cr *r, store_sector *s) { get_sector(r, s); }
void ctl_put_fp(buf *b, const store_flightplan *fp) { put_fp(b, fp); }
void ctl_get_fp(cr *r, store_flightplan *fp) { get_fp(r, fp); }

/* ---- messages ----------------------------------------------------------------------------------------- */

static int ieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'a' && x <= 'z')
            x = (char)(x - 32);
        if (y >= 'a' && y <= 'z')
            y = (char)(y - 32);
        if (x != y)
            return 0;
    }
    return *a == *b;
}

static void on_session(ctl_core *k, core_edge *e, cr *r)
{
    unsigned op = cr_u8(r);
    uint64_t id = cr_u64(r);
    int cid = (int)cr_u32(r);
    unsigned role = cr_u8(r), rating = cr_u8(r);
    char label[11];
    unsigned fac;
    core_sess *s;
    uint32_t up;
    char ip[64];
    cr_str(r, label, sizeof label);
    fac = cr_u8(r);
    up = ctl_now_ms(k->c) - cr_u32(r); /* its age here, in our clock */
    if (r->err || id == 0)
        return;
    if (op == CTL_SES_UP && r->pos < r->n) {
        cr_str(r, ip, sizeof ip);
        if (!r->err)
            pwg_known(k->c->cfg.guard, cid, ip, now_ms(k));
    }
    s = sess_get(k, id);
    if (op == CTL_SES_DOWN || op == CTL_SES_HELD) {
        if (s == NULL || s->edge != e->id)
            return; /* it lives elsewhere now */
        if (op == CTL_SES_HELD) {
            s->orphan = 1;
            s->orphan_until = now_ms(k) + (long long)k->c->cfg.orphan_ms;
            return;
        }
        if (s->edge != V2_SESSION_EDGE(id))
            push_moved(k, id, 0);
        sess_del(k, s);
        return;
    }
    if (s == NULL) {
        s = sess_add(k, id);
        if (s == NULL)
            return;
        s->edge = e->id;
        s->up_ms = up;
        if (e->id != V2_SESSION_EDGE(id))
            push_moved(k, id, e->id);
    } else if (s->edge != e->id) {
        core_edge *cur = edge_by_id(k, s->edge);
        if (!s->orphan && cur != NULL && cur->alive && (int32_t)(up - s->up_ms) < 0) {
            /* A stale copy (its connection there has not timed out yet):
             * the newer one stays; tell this edge where it is. */
            buf *b = &k->c->mb2;
            buf_reset(b);
            cw_u8(b, CT_MOVED);
            cw_u16(b, 1);
            cw_u64(b, id);
            cw_u16(b, s->edge);
            (void)link_send_buf(e->link, b);
            return;
        }
        /* Resumed on another edge: everyone routes there now. */
        s->edge = e->id;
        push_moved(k, id, e->id);
    }
    if (op == CTL_SES_UP)
        s->up_ms = up;
    s->orphan = 0;
    s->cid = cid;
    s->role = (uint8_t)role;
    s->rating = (uint8_t)rating;
    s->facility = (uint8_t)fac;
    memcpy(s->label, label, sizeof label);
}

static void on_pos(ctl_core *k, core_edge *e, cr *r)
{
    unsigned n = cr_u16(r), i;
    for (i = 0; i < n && !r->err; i++) {
        uint64_t id = cr_u64(r);
        uint32_t lat = cr_u32(r), lon = cr_u32(r);
        int32_t alt = (int32_t)cr_u32(r);
        unsigned gs = cr_u16(r), hdg = cr_u16(r);
        core_sess *s = sess_get(k, id);
        if (r->err || s == NULL || s->edge != e->id)
            continue;
        s->has_pos = 1;
        s->lat = lat;
        s->lon = lon;
        s->alt_ft = alt;
        s->gs = (uint16_t)gs;
        s->hdg = (uint16_t)hdg;
    }
}

static void on_subs(ctl_core *k, core_edge *e, cr *r)
{
    unsigned reset = cr_u8(r), n = cr_u16(r), i;
    if (e->cells == NULL)
        return;
    if (reset)
        clear_cells(k, e);
    for (i = 0; i < n && !r->err; i++) {
        unsigned cell = cr_u16(r), on = cr_u8(r);
        unsigned has = ((unsigned)e->cells[cell >> 3] >> (cell & 7u)) & 1u;
        if (r->err || (on != 0) == (has != 0))
            continue;
        if (on)
            e->cells[cell >> 3] = (uint8_t)(e->cells[cell >> 3] | (1u << (cell & 7u)));
        else
            e->cells[cell >> 3] = (uint8_t)(e->cells[cell >> 3] & ~(1u << (cell & 7u)));
        push_sub(k, cell, e->id, on != 0);
    }
}

static void on_search(ctl_core *k, core_edge *e, cr *r)
{
    uint32_t req = cr_u32(r);
    char label[11];
    unsigned max, n = 0;
    size_t i, count_at;
    buf *b = &k->c->mb;
    cr_str(r, label, sizeof label);
    max = cr_u8(r);
    if (r->err)
        return;
    if (max > 32u)
        max = 32u;
    buf_reset(b);
    cw_u8(b, CT_SEARCH_R);
    cw_u32(b, req);
    count_at = b->len;
    cw_u8(b, 0);
    for (i = 0; i < k->ns && n < max * 2u && n < 64u; i++) {
        core_sess *s = &k->s[i];
        if (!s->used || s->orphan || s->edge == e->id || !ieq(s->label, label))
            continue;
        cw_u64(b, s->id);
        cw_u8(b, s->role);
        cw_str(b, s->label);
        cw_u16(b, s->edge);
        cw_u8(b, s->has_pos);
        cw_u32(b, s->lat);
        cw_u32(b, s->lon);
        n++;
    }
    b->p[count_at] = (char)n;
    (void)link_send_buf(e->link, b);
}

static void on_kill_req(ctl_core *k, cr *r)
{
    uint64_t target = cr_u64(r);
    char reason[257];
    cr_str(r, reason, sizeof reason);
    if (!r->err)
        (void)core_kick(k, target, reason);
}

/* ---- peer to peer across edges -------------------------------------------------------------- */

static uint64_t pair_key(uint64_t lo, uint64_t hi) { return ((lo * 0x9E3779B97F4A7C15ull) ^ hi) >> 2; }

static core_pair *pair_find(ctl_core *k, uint64_t lo, uint64_t hi)
{
    uint32_t i;
    if (!ctl_map_get(&k->pair_by_key, pair_key(lo, hi), &i) || i >= k->npairs)
        return NULL;
    return k->pairs[i].lo == lo && k->pairs[i].hi == hi ? &k->pairs[i] : NULL;
}

static core_pair *pair_add(ctl_core *k, uint64_t lo, uint64_t hi)
{
    core_pair *p;
    uint32_t i;
    if (ctl_map_get(&k->pair_by_key, pair_key(lo, hi), &i))
        return NULL; /* a different pair with the same key: no ticket for this one */
    if (k->npairs == k->cappairs) {
        size_t nc = k->cappairs ? k->cappairs * 2u : 64u;
        core_pair *np = realloc(k->pairs, nc * sizeof *np);
        if (np == NULL)
            return NULL;
        k->pairs = np;
        k->cappairs = nc;
    }
    p = &k->pairs[k->npairs];
    memset(p, 0, sizeof *p);
    p->lo = lo;
    p->hi = hi;
    if (ctl_map_put(&k->pair_by_key, pair_key(lo, hi), (uint32_t)k->npairs) != 0)
        return NULL;
    k->npairs++;
    return p;
}

static void pair_del(ctl_core *k, core_pair *p)
{
    size_t i = (size_t)(p - k->pairs);
    ctl_map_del(&k->pair_by_key, pair_key(p->lo, p->hi));
    if (i + 1u < k->npairs) {
        k->pairs[i] = k->pairs[k->npairs - 1u];
        (void)ctl_map_put(&k->pair_by_key, pair_key(k->pairs[i].lo, k->pairs[i].hi), (uint32_t)i);
    }
    k->npairs--;
}

static ctl_link *link_of_session(ctl_core *k, uint64_t id)
{
    core_sess *s = sess_get(k, id);
    core_edge *t = s != NULL && !s->orphan ? edge_by_id(k, s->edge) : NULL;
    return t != NULL && t->alive ? t->link : NULL;
}

static void p2p_forget(ctl_core *k, uint64_t ticket, uint64_t tell, uint8_t reason);

static void p2p_issue(ctl_core *k, core_pair *p)
{
    uint8_t keys[CTL_MAX_KEYS][32];
    uint32_t now = (uint32_t)(ctl_unix_ms(k->c) / 1000);
    buf tb;
    v2_msg m;
    size_t nk = core_token_keys(k->c, keys, CTL_MAX_KEYS);
    unsigned side;
    int fresh = 0;
    if (nk == 0)
        return;
    if (p->ticket == 0) {
        do
            if (crypto_random(&p->ticket, sizeof p->ticket) != 0)
                p->ticket = 0;
        while (p->ticket <= 1u);
        fresh = 1;
    }
    p->not_after = now + P2P_TICKET_S;
    v2_msg_init(&m, V2_MSG_PEER_TICKET);
    m.u.ticket.ticket_id = p->ticket;
    m.u.ticket.not_before = now > P2P_SKEW_S ? now - P2P_SKEW_S : 0u;
    m.u.ticket.not_after = p->not_after;
    m.u.ticket.session_a = p->lo;
    m.u.ticket.key_a = slice_make((const char *)p->w[0].tpub, 32);
    m.u.ticket.session_b = p->hi;
    m.u.ticket.key_b = slice_make((const char *)p->w[1].tpub, 32);
    m.u.ticket.allowed = V2_P2P_ALLOWED_STATE;
    buf_init(&tb, V2_MSG_MAX);
    if (v2srv_ticket_sign(keys[0], &m, &tb) == 0 && !tb.err) {
        for (side = 0; side < 2u; side++) {
            ctl_link *l = link_of_session(k, p->w[side].sess);
            buf *b = &k->c->mb;
            if (l == NULL)
                continue;
            buf_reset(b);
            cw_u8(b, CT_P2P_TICKET);
            cw_u64(b, p->ticket);
            cw_u64(b, p->w[side].sess);
            cw_u64(b, p->w[side ^ 1u].sess);
            cw_bytes(b, tb.p, tb.len);
            (void)link_send_buf(l, b);
        }
        if (fresh)
            k->p2p_issued++;
        else
            k->p2p_renewed++;
    }
    buf_free(&tb);
    crypto_wipe_mem(keys, sizeof keys);
    p->w[0].at = p->w[1].at = 0;
}

/* An edge's session would peer with one elsewhere: when both sides asked,
 * every rule the two edges cannot check alone holds (both choices, the cap,
 * both on live edges), and nothing changed, the core signs the ticket. Each
 * edge checks its own party's standing, blocks and range first. */
static void on_p2p_want(ctl_core *k, core_edge *e, cr *r)
{
    core_want w;
    uint64_t other;
    core_sess *s, *o;
    core_pair *p;
    unsigned side;
    long long now = now_ms(k);
    memset(&w, 0, sizeof w);
    w.sess = cr_u64(r);
    other = cr_u64(r);
    w.ticket = cr_u64(r);
    w.cid = (int)cr_u32(r);
    cr_fix(r, w.tpub, 32);
    w.mode = (uint8_t)cr_u8(r);
    cr_str(r, w.group, sizeof w.group);
    w.nt = (uint8_t)cr_u8(r);
    w.at = now;
    if (r->err || !k->leader || w.sess == other || (s = sess_get(k, w.sess)) == NULL || s->orphan ||
        s->edge != e->id || (o = sess_get(k, other)) == NULL || o->orphan || o->edge == e->id)
        return;
    p = w.sess < other ? pair_find(k, w.sess, other) : pair_find(k, other, w.sess);
    if (p == NULL) {
        if (w.ticket != 0)
            return; /* renewing a ticket the core no longer knows (it restarted): ask again */
        p = w.sess < other ? pair_add(k, w.sess, other) : pair_add(k, other, w.sess);
        if (p == NULL)
            return;
    }
    if (w.ticket != p->ticket) {
        if (w.ticket != 0)
            return; /* an old ticket's renewal */
        /* It holds none any more (its edge ended it, or it resumed with a new
         * transport key): the old one ends for the other side too. */
        p2p_forget(k, p->ticket, w.sess == p->lo ? p->hi : p->lo, V2_REVOKE_ENDED);
        p = w.sess < other ? pair_add(k, w.sess, other) : pair_add(k, other, w.sess);
        if (p == NULL)
            return;
    }
    side = w.sess == p->lo ? 0u : 1u;
    p->w[side] = w;
    if (!p->w[side ^ 1u].at || now - p->w[side ^ 1u].at > P2P_WANT_MS || p->w[0].ticket != p->w[1].ticket)
        return;
    if (!v2_p2p_pair_allowed(p->w[0].mode, slice_cstr(p->w[0].group), p->w[1].mode, slice_cstr(p->w[1].group)) ||
        (p->ticket == 0 && (p->w[0].nt >= P2P_MAX_PEERS || p->w[1].nt >= P2P_MAX_PEERS)))
        return;
    p2p_issue(k, p);
}

static void p2p_forget(ctl_core *k, uint64_t ticket, uint64_t tell, uint8_t reason)
{
    size_t i;
    for (i = 0; i < k->npairs; i++)
        if (k->pairs[i].ticket == ticket && ticket != 0) {
            ctl_link *l = (k->pairs[i].lo == tell || k->pairs[i].hi == tell) ? link_of_session(k, tell) : NULL;
            if (l != NULL) {
                buf *b = &k->c->mb;
                buf_reset(b);
                cw_u8(b, CT_P2P_REVOKE);
                cw_u64(b, ticket);
                cw_u8(b, reason);
                (void)link_send_buf(l, b);
            }
            pair_del(k, &k->pairs[i]);
            k->p2p_ended++;
            return;
        }
}

static void p2p_expire(ctl_core *k)
{
    uint32_t now = (uint32_t)(ctl_unix_ms(k->c) / 1000);
    long long nms = now_ms(k);
    size_t i = 0;
    while (i < k->npairs) {
        core_pair *p = &k->pairs[i];
        int asked = (p->w[0].at && nms - p->w[0].at <= P2P_WANT_MS) || (p->w[1].at && nms - p->w[1].at <= P2P_WANT_MS);
        if ((p->ticket != 0 && now >= p->not_after) || (p->ticket == 0 && !asked))
            pair_del(k, p);
        else
            i++;
    }
}

void core_canary(ctl_core *k, const char *path, int ok, unsigned latency_ms)
{
    size_t i, n = strlen(path);
    core_canary_path *p = NULL;
    if (n >= sizeof k->canary[0].path)
        n = sizeof k->canary[0].path - 1u;
    for (i = 0; i < k->ncanary; i++)
        if (strncmp(k->canary[i].path, path, n) == 0 && k->canary[i].path[n] == '\0')
            p = &k->canary[i];
    if (p == NULL) {
        if (k->ncanary == CORE_MAX_CANARY)
            return;
        p = &k->canary[k->ncanary++];
        memset(p, 0, sizeof *p);
        memcpy(p->path, path, n);
        p->path[n] = '\0';
    }
    if (p->ok && !ok)
        log_warn(TE(server_ctl_log_canary_degraded), p->path);
    p->ok = ok;
    p->latency_ms = latency_ms;
    p->at_ms = now_ms(k);
    p->runs++;
    p->fails += !ok;
}

void core_on_msg(ctl_core *k, ctl_link *l, const uint8_t *p, size_t n)
{
    cr r;
    unsigned type;
    core_edge *e;
    core_job *a;
    cr_init(&r, p, n);
    type = cr_u8(&r);
    if (type == CT_REGISTER) {
        on_register(k, l, &r);
        return;
    }
    e = edge_of_link(k, l);
    if (e == NULL || !e->alive)
        return;
    switch (type) {
    case CT_SESSION: on_session(k, e, &r); break;
    case CT_KILLED: on_killed(k, e, &r); break;
    case CT_POS: on_pos(k, e, &r); break;
    case CT_SUBS: on_subs(k, e, &r); break;
    case CT_LOAD:
        e->sessions = cr_u32(&r);
        e->max_sessions = cr_u32(&r);
        e->rx_pps = cr_u32(&r);
        {
            unsigned fl = cr_u8(&r);
            if (!r.err && fl != e->flags) {
                e->flags = (uint8_t)fl;
                k->dir_serial++;
                k->dir_dirty = 1;
                k->el_serial++;
                k->el_dirty = 1;
            }
        }
        e->lease_until = now_ms(k) + (long long)k->c->cfg.lease_ms;
        break;
    case CT_SEARCH: on_search(k, e, &r); break;
    case CT_KILL_REQ: on_kill_req(k, &r); break;
    case CT_P2P_WANT: on_p2p_want(k, e, &r); break;
    case CT_P2P_END: {
        uint64_t t = cr_u64(&r), other = cr_u64(&r);
        unsigned why = cr_u8(&r);
        if (!r.err)
            p2p_forget(k, t, other, (uint8_t)why);
        break;
    }
    case CT_P2P_BLOCKS:
    case CT_P2P_BLOCK:
        a = job_new(k, e, type == CT_P2P_BLOCKS ? JOB_BLOCKS : JOB_BLOCK, cr_u32(&r));
        if (a == NULL)
            break;
        a->cid = (int)cr_u32(&r);
        if (type == CT_P2P_BLOCK) {
            a->blocked = (int)cr_u32(&r);
            a->on = cr_u8(&r) != 0;
        }
        if (r.err || a->cid <= 0) {
            free(a);
            break;
        }
        job_go(k, a);
        break;
    case CT_CANARY: {
        char path[24];
        unsigned ok, lat;
        cr_str(&r, path, sizeof path);
        ok = cr_u8(&r);
        lat = cr_u32(&r);
        if (!r.err)
            core_canary(k, path, ok != 0, lat);
        break;
    }
    case CT_AUTH: {
        size_t sn;
        const uint8_t *sec;
        a = job_new(k, e, JOB_AUTH, cr_u32(&r));
        if (a == NULL)
            break;
        a->cid = (int)cr_u32(&r);
        sec = cr_bytes(&r, sizeof a->secret - 1u, &sn);
        cr_str(&r, a->ip, sizeof a->ip);
        a->device = cr_u8(&r) != 0;
        if (a->device)
            cr_fix(&r, a->hash, 64);
        if (r.err || sec == NULL || (a->device && sn != 96)) {
            crypto_wipe_mem(a, sizeof *a);
            free(a);
            break;
        }
        memcpy(a->secret, sec, sn);
        a->secret_len = sn;
        a->auth = k->c->cfg.auth;
        a->auth_ctx = k->c->cfg.auth_ctx;
        a->base.then = JOBGATE_PLAIN;
        a->base.stale = auth_stale;
        a->since_ms = ctl_now_ms(k->c);
        k->auth_requests++;
        /* Through the gate the FSD and local v2 logins share: past its
         * limit, or while overloaded, answered busy at once. */
        k->jobs++;
        if (!auth_ask(k, a) || jobgate_submit(k->gate, &a->base) != JOBGATE_OK) {
            k->auth_busy += a->asked == PWG_CHECK;
            job_done(&a->base.base); /* ran == 0: answers busy and frees */
        }
        break;
    }
    case CT_DEVKEY:
        a = job_new(k, e, JOB_DEVKEY, cr_u32(&r));
        if (a == NULL)
            break;
        a->cid = (int)cr_u32(&r);
        cr_fix(&r, a->pub, 32);
        cr_str(&r, a->name, sizeof a->name);
        a->has_epoch = !r.err && r.pos < r.n;
        a->epoch = a->has_epoch ? cr_u32(&r) : 0;
        if (r.err) {
            free(a);
            break;
        }
        job_go(k, a);
        break;
    case CT_CLAIM:
        a = job_new(k, e, JOB_CLAIM, cr_u32(&r));
        if (a == NULL)
            break;
        get_sector(&r, &a->want);
        (void)cr_i64(&r); /* the edge's clock: the core's own decides */
        a->takeover = cr_i64(&r);
        if (r.err) {
            free(a);
            break;
        }
        k->claims++;
        job_go(k, a);
        break;
    case CT_RELEASE:
        a = job_new(k, e, JOB_RELEASE, cr_u32(&r));
        if (a == NULL)
            break;
        cr_str(&r, a->want.name, sizeof a->want.name);
        a->session = cr_i64(&r);
        if (r.err) {
            free(a);
            break;
        }
        job_go(k, a);
        break;
    case CT_HELD:
        a = job_new(k, e, JOB_HELD, cr_u32(&r));
        if (a == NULL)
            break;
        a->session = cr_i64(&r);
        if (r.err) {
            free(a);
            break;
        }
        job_go(k, a);
        break;
    case CT_FP_PUT:
        a = job_new(k, e, JOB_FP_PUT, cr_u32(&r));
        if (a == NULL)
            break;
        get_fp(&r, &a->fp);
        if (r.err) {
            free(a);
            break;
        }
        /* A late write of an older change (queued on an edge that was cut
         * off, or by a copy of the session it has left) is refused by the
         * store: writes are ordered by fp.changed_ms (store_fp_put). */
        a->session = a->fp.session_id;
        job_go(k, a);
        break;
    case CT_FP_TOUCH:
    case CT_FP_GET:
        a = job_new(k, e, type == CT_FP_TOUCH ? JOB_FP_TOUCH : JOB_FP_GET, cr_u32(&r));
        if (a == NULL)
            break;
        a->fp.cid = (int)cr_u32(&r);
        cr_str(&r, a->fp.callsign, sizeof a->fp.callsign);
        if (type == CT_FP_TOUCH)
            a->session = cr_i64(&r);
        if (r.err) {
            free(a);
            break;
        }
        job_go(k, a);
        break;
    default:
        break;
    }
}

void core_on_down(ctl_core *k, ctl_link *l)
{
    core_edge *e = edge_of_link(k, l);
    if (e == NULL)
        return;
    /* The lease decides: a link may come back before it runs out. */
    e->link = NULL;
    l->user = NULL;
}

/* ---- tick --------------------------------------------------------------------------------------------- */

static void flush_push(ctl_core *k)
{
    buf *b = &k->c->mb2;
    if (k->npush > 0) {
        const uint8_t *q = (const uint8_t *)k->subs_push.p;
        unsigned left = k->npush;
        while (left > 0) {
            unsigned m = left < CORE_PUSH_MAX ? left : CORE_PUSH_MAX;
            buf_reset(b);
            cw_u8(b, CT_SUBS_PUSH);
            cw_u8(b, 0);
            cw_u16(b, m);
            cw_fix(b, q, (size_t)m * 5u);
            send_all(k, b);
            q += (size_t)m * 5u;
            left -= m;
        }
        buf_reset(&k->subs_push);
        k->npush = 0;
    }
    if (k->nmoved > 0) {
        const uint8_t *q = (const uint8_t *)k->moved.p;
        unsigned left = k->nmoved;
        while (left > 0) {
            unsigned m = left < 1000u ? left : 1000u;
            buf_reset(b);
            cw_u8(b, CT_MOVED);
            cw_u16(b, m);
            cw_fix(b, q, (size_t)m * 10u);
            send_all(k, b);
            q += (size_t)m * 10u;
            left -= m;
        }
        buf_reset(&k->moved);
        k->nmoved = 0;
    }
}

void core_tick(ctl_core *k, uint64_t now_us)
{
    long long now = (long long)(now_us / 1000u);
    size_t i;
    check_leader(k);
    for (i = 0; i < k->ne; i++) {
        core_edge *e = &k->e[i];
        if (e->used && e->alive && !e->local && now > e->lease_until)
            edge_died(k, e, TE(server_ctl_log_closed_lease_expired));
        if (e->used && !e->alive && e->cells_until != 0 && now > e->cells_until) {
            clear_cells(k, e);
            e->cells_until = 0;
        }
    }
    for (i = 0; i < k->ns; i++) {
        core_sess *s = &k->s[i];
        if (s->used && s->orphan && now > s->orphan_until) {
            if (s->edge != V2_SESSION_EDGE(s->id))
                push_moved(k, s->id, 0);
            sess_del(k, s);
        }
    }
    if (now >= k->network_ms) {
        k->network_ms = now + NETWORK_LOOK_MS;
        if (network_look(k)) {
            put_network(k, &k->c->mb2);
            send_all(k, &k->c->mb2);
        }
        if (keys_look(k))
            push_keys(k);
        jobgate_cancel(k->gate, k, 0); /* logins that nobody waits for any more */
    }
    if (k->dir_dirty) {
        build_dir(k, &k->c->mb2);
        send_all(k, &k->c->mb2);
        k->dir_dirty = 0;
    }
    if (k->el_dirty) {
        send_edge_list(k, NULL);
        k->el_dirty = 0;
    }
    flush_push(k);
    p2p_expire(k);
}

int core_busy(const ctl_core *k)
{
    size_t i;
    if (k->jobs > 0 || k->npush > 0 || k->nmoved > 0 || k->dir_dirty || k->el_dirty)
        return 1;
    for (i = 0; i < k->ne; i++) /* another edge: its lease, then its cells */
        if (k->e[i].used && !k->e[i].local && (k->e[i].alive || k->e[i].cells_until != 0))
            return 1;
    for (i = 0; i < k->ns; i++)
        if (k->s[i].used && k->s[i].orphan)
            return 1;
    return 0;
}

/* ---- lifecycle and status ---------------------------------------------------------------------------- */

ctl_core *core_new(ctl *c)
{
    ctl_core *k = calloc(1, sizeof *k);
    uint8_t seed[32];
    size_t i;
    if (k == NULL)
        return NULL;
    k->c = c;
    k->gate = c->cfg.auth_gate;
    if (k->gate == NULL && (k->gate = k->own_gate = jobgate_new(c->cfg.w, 8u, FSD_AUTH_QUEUE_DEFAULT)) == NULL) {
        free(k);
        return NULL;
    }
    buf_init(&k->subs_push, 64u << 20);
    buf_init(&k->moved, 64u << 20);
    hmac_sha256(c->cfg.key.priv, 32, "openfsd edge list key", 21, seed);
    ed25519_keypair(k->ed_pub, k->ed_secret, seed);
    crypto_wipe_mem(seed, sizeof seed);
    k->dir_serial = 1;
    k->el_serial = (uint32_t)(ctl_unix_ms(c) / 1000);
    if (c->cfg.core_links && c->cfg.n_core_links) {
        k->core_links = calloc(c->cfg.n_core_links, sizeof *k->core_links);
        for (i = 0; k->core_links && i < c->cfg.n_core_links; i++) {
            size_t n = strlen(c->cfg.core_links[i]);
            k->core_links[i] = malloc(n + 1u);
            if (k->core_links[i] == NULL)
                break;
            memcpy(k->core_links[i], c->cfg.core_links[i], n + 1u);
            k->n_core_links++;
        }
    }
    check_leader(k);
    (void)network_look(k);
    (void)keys_look(k);
    return k;
}

void core_free(ctl_core *k)
{
    size_t i;
    if (k == NULL)
        return;
    jobgate_cancel(k->gate, k, 1); /* checks still waiting: answered busy (or dropped) and freed */
    jobgate_free(k->own_gate);
    for (i = 0; i < k->ne; i++)
        free(k->e[i].cells);
    for (i = 0; i < k->n_core_links; i++)
        free(k->core_links[i]);
    free(k->core_links);
    free(k->s);
    free(k->sfree);
    ctl_map_free(&k->by_id);
    ctl_map_free(&k->pair_by_key);
    free(k->pairs);
    free(k->killed);
    buf_free(&k->subs_push);
    buf_free(&k->moved);
    crypto_wipe_mem(k->ed_secret, sizeof k->ed_secret);
    crypto_wipe_mem(k->tkeys, sizeof k->tkeys);
    free(k);
}

void core_each_remote(ctl_core *k, uint16_t except_edge, v2srv_each_fn fn, void *ctx)
{
    size_t i;
    for (i = 0; i < k->ns; i++) {
        core_sess *s = &k->s[i];
        v2srv_session_view v;
        if (!s->used || s->orphan || s->edge == except_edge)
            continue;
        memset(&v, 0, sizeof v);
        v.id = s->id;
        v.label = s->label;
        v.cid = s->cid;
        v.rating = s->rating;
        v.role = s->role;
        v.has_pos = s->has_pos;
        v.lat = (double)s->lat * (360.0 / 4294967296.0) - 90.0;
        v.lon = (double)(int32_t)s->lon * (360.0 / 4294967296.0);
        v.altitude_ft = s->alt_ft;
        v.groundspeed_kt = s->gs;
        v.heading = s->hdg;
        v.edge = s->edge;
        fn(ctx, &v);
    }
}

void core_stats(ctl_core *k, ctl_stats *st)
{
    size_t i;
    for (i = 0; i < k->ne; i++) {
        st->edges += k->e[i].used ? 1u : 0u;
        st->edges_alive += k->e[i].used && k->e[i].alive ? 1u : 0u;
    }
    for (i = 0; i < k->ns; i++) {
        st->sessions += k->s[i].used && !k->s[i].orphan ? 1u : 0u;
        st->orphans += k->s[i].used && k->s[i].orphan ? 1u : 0u;
    }
    st->edges_expired = k->expired;
    st->auth_requests = k->auth_requests;
    st->auth_busy = k->auth_busy;
    st->claims = k->claims;
    st->moved = k->moved_total;
    st->p2p_pairs = (unsigned)k->npairs;
    st->p2p_issued = k->p2p_issued;
    st->p2p_renewed = k->p2p_renewed;
    st->p2p_ended = k->p2p_ended;
}

static void put_u(buf *b, unsigned long long v)
{
    char t[24];
    size_t n = 0;
    do {
        t[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v);
    while (n)
        buf_putc(b, t[--n]);
}

void core_metrics(ctl_core *k, buf *out)
{
    ctl_stats st;
    size_t i;
    long long now = now_ms(k);
    memset(&st, 0, sizeof st);
    core_stats(k, &st);
    buf_puts(out, "# TYPE openfsd_core_leader gauge\nopenfsd_core_leader ");
    put_u(out, (unsigned)k->leader);
    buf_puts(out, "\n# TYPE openfsd_core_edges gauge\nopenfsd_core_edges{state=\"alive\"} ");
    put_u(out, st.edges_alive);
    buf_puts(out, "\nopenfsd_core_edges{state=\"known\"} ");
    put_u(out, st.edges);
    buf_puts(out, "\n# TYPE openfsd_core_sessions gauge\nopenfsd_core_sessions{state=\"online\"} ");
    put_u(out, st.sessions);
    buf_puts(out, "\nopenfsd_core_sessions{state=\"orphan\"} ");
    put_u(out, st.orphans);
    buf_puts(out, "\n# TYPE openfsd_core_edges_expired_total counter\nopenfsd_core_edges_expired_total ");
    put_u(out, st.edges_expired);
    buf_puts(out, "\n# TYPE openfsd_core_logins_total counter\nopenfsd_core_logins_total{result=\"checked\"} ");
    put_u(out, st.auth_requests - st.auth_busy);
    buf_puts(out, "\nopenfsd_core_logins_total{result=\"busy\"} ");
    put_u(out, st.auth_busy);
    buf_puts(out, "\n# TYPE openfsd_core_p2p_tickets_total counter\nopenfsd_core_p2p_tickets_total{op=\"issued\"} ");
    put_u(out, st.p2p_issued);
    buf_puts(out, "\nopenfsd_core_p2p_tickets_total{op=\"renewed\"} ");
    put_u(out, st.p2p_renewed);
    buf_puts(out, "\nopenfsd_core_p2p_tickets_total{op=\"ended\"} ");
    put_u(out, st.p2p_ended);
    buf_puts(out, "\n# TYPE openfsd_core_edge_sessions gauge\n");
    for (i = 0; i < k->ne; i++) {
        if (!k->e[i].used || !k->e[i].alive || k->e[i].role != CTL_ROLE_EDGE)
            continue;
        buf_puts(out, "openfsd_core_edge_sessions{edge=\"");
        put_u(out, k->e[i].id);
        buf_puts(out, "\"} ");
        put_u(out, k->e[i].sessions);
        buf_putc(out, '\n');
    }
    if (k->ncanary > 0) {
        buf_puts(out, "# TYPE openfsd_canary_ok gauge\n");
        for (i = 0; i < k->ncanary; i++) {
            int fresh = now - k->canary[i].at_ms < 90000;
            buf_puts(out, "openfsd_canary_ok{path=\"");
            buf_puts(out, k->canary[i].path);
            buf_puts(out, "\"} ");
            put_u(out, (unsigned)(k->canary[i].ok && fresh));
            buf_putc(out, '\n');
        }
        buf_puts(out, "# TYPE openfsd_canary_latency_ms gauge\n");
        for (i = 0; i < k->ncanary; i++) {
            buf_puts(out, "openfsd_canary_latency_ms{path=\"");
            buf_puts(out, k->canary[i].path);
            buf_puts(out, "\"} ");
            put_u(out, k->canary[i].latency_ms);
            buf_putc(out, '\n');
        }
        buf_puts(out, "# TYPE openfsd_canary_failures_total counter\n");
        for (i = 0; i < k->ncanary; i++) {
            buf_puts(out, "openfsd_canary_failures_total{path=\"");
            buf_puts(out, k->canary[i].path);
            buf_puts(out, "\"} ");
            put_u(out, k->canary[i].fails);
            buf_putc(out, '\n');
        }
    }
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Getting a direct connection between two clients (docs/p2p.md).
 *
 * What it works with: each side reports its addresses to the server (its own
 * ones, the port a router forwards, what STUN servers see), and the server
 * gives them, with the address it sees itself, to the other party of a ticket.
 * Both then try everything at once:
 *
 *  1. A handshake to every address of the other, and small datagrams to the
 *     same addresses in between. What a side sends opens its own NAT or
 *     firewall for the other's packets, so the two only need to overlap. This
 *     is enough unless a NAT gives every destination a port of its own ("hard").
 *  2. The hunt, from HUNT_US on, for a hard NAT on one side: that side opens
 *     hundreds of sockets towards the other's one public port, and the other
 *     sends to one port after another of that NAT. A hit takes about as many
 *     datagrams as there are ports per socket (64512 / 256): 1500 miss with
 *     a chance of 1 in 400. Hard on both sides: both aim at the ports the
 *     other's NAT is likely to give next, if they follow a pattern.
 *  3. A datagram from a peer's address and an unknown port tells which port
 *     its NAT really used: a handshake goes there.
 *
 * Both sides must try at the same time. The server's address list starts
 * them; a client that tries again reports its addresses again, which makes the
 * server send its peers the list again.
 *
 * Several ways may work. The ticket's initiator picks the best after a moment
 * and closes the rest; the other side follows. */
#include <string.h>

#include "client/p2p.h"
#include "core/log.h"
#include "crypto/crypto.h"
#include "text/client.h"

#define MS 1000ull
#define TIMEOUT_US (5000u * MS)     /* no way yet: the server path carries it meanwhile */
#define RETRY_US (30000u * MS)
#define AGAIN_US (15000u * MS)      /* a peer's call starts no attempt sooner than this after the last */
#define SETTLE_US (1000u * MS)      /* after the first connection: which one is best */
#define SILENT_US (1500u * MS)     /* a direct connection the peer called about: no longer than this */
#define HUNT_US (1200u * MS)
#define HUNT_END_US (13000u * MS)   /* attempts with a hunt last this long */
#define HUNT_TICK_US (20u * MS)
#define HUNT_PER_TICK 3u            /* 150 datagrams a second */
#define HUNT_MAX 1536u              /* each may cost our own router an entry in its table */
#define HUNT_BOTH_SOCKS 64u
#define HUNT_RATE 300.0             /* datagrams a second of all hunts together: routers keep each for 30 s or more */
#define HUNT_BURST 256.0
#define CLAIM_RATE 10.0             /* the same for addresses that only the peer vouches for: it may name anyone's */
#define CLAIM_BURST 1536.0
#define MAPPING_US (300000u * MS)   /* NATs forget a mapping nobody uses after about this long, or sooner */
#define HUNT_BLOCK_SOCKS 64u        /* enough where the other side knows which block of ports to search */
#define OPEN_PER_TICK 16u           /* sockets opened, each with a first datagram */
#define KICK_US (150u * MS)
#define MAX_KICKS 8u
#define LINGER_US (1000u * MS)      /* a socket stays open for its connection's CLOSE */
#define REPORT_REFILL_US 5500000.0
#define NAT_AGAIN_US (600u * 1000u * MS)
#define NAT_NONE_US (30000u * MS)   /* no STUN server's name could be looked up, again and again */
#define NAT_STALE_US (60000u * MS)  /* no way through, and the verdict older than this: ask again */
#define NAT_OLD_US (600u * 1000u * MS) /* the same for a new peer, while the server's connection keeps our mapping */
#define PUNCH_LEN 32u

/* When the small datagrams go out, from the start of the attempt. */
static const uint16_t punch_ms[] = {40, 90, 150, 250, 400, 600, 900, 1300, 1800, 2400, 3200, 4200};
#define NPUNCH (sizeof punch_ms / sizeof punch_ms[0])

/* ---- helpers ------------------------------------------------------------------------ */

static void rnd(void *ud, void *out, size_t n)
{
    v2c *c = ud;
    if (c->cfg.random != NULL)
        c->cfg.random(c->cfg.random_ud, out, n);
    else
        (void)crypto_random(out, n);
}

static uint32_t rnd32(v2c *c)
{
    uint32_t r = 0;
    rnd(c, &r, sizeof r);
    return r;
}

static int same_ip(const tp_addr *a, const tp_addr *b)
{
    return a->family == b->family && memcmp(a->ip, b->ip, sizeof a->ip) == 0;
}

/* An address the whole internet can send to. */
static int is_public(const tp_addr *a)
{
    const uint8_t *p = a->ip;
    if (a->family == 6)
        return (p[0] & 0xE0u) == 0x20u;
    if (a->family != 4)
        return 0;
    return !(p[0] == 0 || p[0] == 10 || p[0] == 127 || p[0] >= 224 || (p[0] == 100 && (p[1] & 0xC0u) == 64) ||
             (p[0] == 169 && p[1] == 254) || (p[0] == 172 && (p[1] & 0xF0u) == 16) || (p[0] == 192 && p[1] == 168) ||
             (p[0] == 192 && p[1] == 0 && p[2] == 0));
}

/* The socket for addresses of this family, -1: none. */
static int via_for(const v2c *c, uint8_t family)
{
    const struct v2c_p2p *pp = c->p2p;
    unsigned i;
    for (i = 0; i < pp->nlocal; i++)
        if (pp->local[i].family == family)
            return pp->local[i].via;
    if (v2c_net_family(c) != 0)
        return v2c_net_family(c) == family ? 0 : -1;
    return c->cfg.nservers > 0 && c->cfg.servers[0].addr.family == family ? 0 : -1;
}

/* Turn an address the server named into one we can send to: through the
 * socket of its family, or IPv4 through the network's NAT64 where there is
 * no other way (our server's address says so). 0, or -1: out of reach. */
static int reach(const v2c *c, tp_addr *a)
{
    static const uint8_t nat64[12] = {0x00, 0x64, 0xff, 0x9b};
    int via = via_for(c, a->family);
    if (via < 0 && a->family == 4 && v2c_net_family(c) != 4 && c->cfg.nservers > 0 && c->cfg.servers[0].addr.family == 6 &&
        memcmp(c->cfg.servers[0].addr.ip, nat64, sizeof nat64) == 0) {
        memmove(a->ip + 12, a->ip, 4);
        memcpy(a->ip, nat64, sizeof nat64);
        a->family = 6;
        via = 0;
    }
    a->via = (uint16_t)(via > 0 ? via : 0);
    return via < 0 ? -1 : 0;
}

/* A datagram that only opens our NAT for the peer, and tells it where we come
 * from: to its transport a packet of an unknown connection. */
static int punch(v2c *c, const tp_addr *to)
{
    uint8_t b[PUNCH_LEN];
    rnd(c, b, sizeof b);
    b[0] = V2_FORM_SHORT;
    return tp_endpoint_send_raw(c->ep, to, b, sizeof b);
}

/* ---- our own addresses ------------------------------------------------------------------- */

/* The home router forwards a port to us that the internet can reach. Not so
 * behind a carrier's NAT: the router's own address is then a private one, or
 * another than the one STUN servers see. */
static int forwarded(const struct v2c_p2p *pp)
{
    return is_public(&pp->mapped) && (pp->nat_seen.family == 0 || same_ip(&pp->mapped, &pp->nat_seen));
}

/* A forwarded port makes up for a hard NAT. */
static int nat_hard(const struct v2c_p2p *pp) { return pp->nat_kind == NAT_HARD && !forwarded(pp); }

/* The server sees our public IPv4 address, and tells peers: not one on our
 * side of the NAT, nor one we reach over IPv6. */
static int server_sees4(const v2c *c)
{
    tp_addr a;
    memset(&a, 0, sizeof a);
    if (c->conn != NULL) {
        tp_conn_stats st;
        tp_conn_get_stats(c->conn, &st);
        a = st.addr;
    } else if (c->cfg.nservers > 0) {
        a = c->cfg.servers[0].addr;
    }
    return a.family == 4 && is_public(&a);
}

static void add_addr(tp_addr *l, unsigned *n, const tp_addr *a)
{
    unsigned i;
    if (a->family == 0)
        return;
    for (i = 0; i < *n; i++)
        if (same_ip(&l[i], a) && l[i].port == a->port)
            return;
    l[(*n)++] = *a;
}

/* What to report: the server keeps P2P_REPORT addresses. The public one it
 * cannot know comes first, then ours in order. When there are more, each round
 * offers others: peers keep what they were told before. */
static unsigned compose(const v2c *c, tp_addr out[P2P_REPORT])
{
    const struct v2c_p2p *pp = c->p2p;
    tp_addr l[P2P_MAX_LOCAL + P2P_REPORT + 2u];
    unsigned n = 0, first, i, k;
    if (is_public(&pp->mapped))
        add_addr(l, &n, &pp->mapped);
    if (nat_hard(pp)) {
        /* Two ports of one address tell a peer what kind of NAT this is. The
         * server adds the one it sees, in front; where it sees none, an older
         * one of ours takes that place. */
        tp_addr a = pp->nat_seen;
        int sees = server_sees4(c);
        unsigned m = pp->tell_ports ? P2P_REPORT : sees ? 1u : 2u;
        if (m > pp->nports)
            m = pp->nports;
        for (i = 0; i < m && n < P2P_REPORT; i++) {
            a.port = pp->ports[sees ? i : (i + m - 1u) % m];
            add_addr(l, &n, &a);
        }
    } else if (n == 0 && pp->nat_seen.family != 0 && !server_sees4(c)) {
        add_addr(l, &n, &pp->nat_seen);
    }
    first = n > 0 ? n : 1u; /* these are in every report */
    for (i = 0; i < pp->nlocal; i++)
        add_addr(l, &n, &pp->local[i]);
    add_addr(l, &n, &pp->mapped); /* a carrier's NAT beyond ours: for its other customers */
    if (n <= P2P_REPORT) {
        memcpy(out, l, n * sizeof l[0]);
        return n;
    }
    for (k = 0; k < first; k++)
        out[k] = l[k];
    for (i = 0; k < P2P_REPORT; i++)
        out[k++] = l[first + (pp->report_round * (P2P_REPORT - first) + i) % (n - first)];
    return k;
}

static void send_report(v2c *c, uint64_t now)
{
    struct v2c_p2p *pp = c->p2p;
    tp_addr a[P2P_REPORT];
    v2_msg m;
    unsigned i, n;
    int urgent = pp->force_report || pp->nsent == 0;
    pp->report_tok += (double)(now - pp->report_tok_at) / REPORT_REFILL_US;
    if (pp->report_tok > 3.0)
        pp->report_tok = 3.0;
    pp->report_tok_at = now;
    /* The last one is for calling a peer, or for the news of a port that a
     * router forwards to us: that gets through where nothing else does, and
     * every report calls the peers, as the server passes it on. */
    if (is_public(&pp->mapped)) {
        for (i = 0; i < pp->nsent && !tp_addr_eq(&pp->mapped, &pp->sent[i]); i++)
            ;
        urgent |= i == pp->nsent;
    }
    if (pp->report_tok < (urgent ? 1.0 : 2.0))
        return;
    n = compose(c, a);
    pp->want_report = 0;
    if (!pp->force_report) {
        for (i = 0; i < n && i < pp->nsent && tp_addr_eq(&a[i], &pp->sent[i]); i++)
            ;
        if (i == n && n == pp->nsent)
            return; /* it has these */
    }
    v2_msg_init(&m, V2_MSG_RENDEZVOUS);
    m.u.rendezvous.ticket_id = 0;
    m.u.rendezvous.count = (uint8_t)n;
    for (i = 0; i < n; i++) {
        m.u.rendezvous.a[i].family = a[i].family;
        m.u.rendezvous.a[i].addr = slice_make((const char *)a[i].ip, a[i].family == 4 ? 4u : 16u);
        m.u.rendezvous.a[i].port = a[i].port;
    }
    if (v2c_send_msg(c, &m) != 0)
        return;
    pp->force_report = 0;
    pp->report_tok -= 1.0;
    memcpy(pp->sent, a, sizeof a);
    pp->nsent = (uint8_t)n;
}

static uint64_t min_time(uint64_t a, uint64_t b) { return a < b ? a : b; }

/* Something about our own addresses changed: tell the server, and let
 * relayed peers have another go now. */
static void own_changed(v2c *c)
{
    struct v2c_p2p *pp = c->p2p;
    unsigned i;
    pp->want_report = 1;
    pp->report_round = 0;
    pp->tell_ports = 0;
    for (i = 0; i < pp->npeers; i++) {
        v2c_peer *p = pp->peers[i];
        p->attempt = 0;
        if (!p->active && p->retry_at != 0 && p->retry_at != UINT64_MAX)
            p->retry_at = 1; /* due */
    }
}

/* ---- our own NAT ------------------------------------------------------------------------- */

/* No verdict: again soon, a few times, and then every `most`. */
static void nat_later(struct v2c_p2p *pp, uint64_t now, uint64_t most)
{
    pp->nat_at = now + (++pp->nat_tries < 4u ? 2000u * MS * pp->nat_tries : most);
}

/* The verdict may be about a NAT that is not there any more, or a port that
 * it has given to someone else: a router that restarts has another public
 * address, and nothing here tells us. Ask again if it is older than `age`. */
static void nat_recheck(struct v2c_p2p *pp, uint64_t now, uint64_t age)
{
    if (pp->nat_kind != NAT_UNKNOWN && !pp->nat.running && pp->nat_at == 0 && now - pp->nat_ok_at >= age)
        pp->nat_at = now;
}

static void nat_begin(v2c *c, uint64_t now)
{
    struct v2c_p2p *pp = c->p2p;
    int via = via_for(c, 4);
    unsigned i;
    if (via < 0 || pp->nstun == 0 || pp->mode == V2_P2P_OFF)
        return;
    for (i = 0; i < pp->nstun; i++)
        pp->stun[i].via = (uint16_t)via;
    nat_start(&pp->nat, pp->stun, pp->nstun, now, rnd, c);
    pp->nat_open = 1;
}

static void fresh_close(struct v2c_p2p *pp)
{
    if (pp->fresh_via > 0)
        pp->so.close(pp->so.ud, pp->fresh_via);
    pp->fresh_via = 0;
    pp->fresh.running = 0;
}

/* Hard NAT: many hand out ports in order or from a small block. The newest
 * port tells a peer behind another hard NAT where to aim. */
static void fresh_begin(v2c *c, uint64_t now)
{
    struct v2c_p2p *pp = c->p2p;
    unsigned i;
    if (!nat_hard(pp) || pp->fresh_via > 0 || pp->so.open == NULL)
        return;
    for (i = 0; i < pp->nat.n; i++)
        if (pp->nat.pr[i].answered) {
            tp_addr to = pp->nat.pr[i].to;
            int via = pp->so.open(pp->so.ud, 4);
            if (via <= 0)
                return;
            to.via = (uint16_t)via;
            pp->fresh_via = via;
            nat_start(&pp->fresh, &to, 1, now, rnd, c);
            return;
        }
}

static uint64_t nat_run(v2c *c, uint64_t now)
{
    struct v2c_p2p *pp = c->p2p;
    uint64_t next = nat_poll(&pp->nat, c->ep, now);
    if (pp->nat_open && !pp->nat.running) {
        unsigned answers = 0, i;
        /* A hard NAT shows other ports each time; that is no news. */
        int news = pp->nat.kind != pp->nat_kind || !same_ip(&pp->nat.mapped, &pp->nat_seen) ||
                   (pp->nat.kind != NAT_HARD && pp->nat.mapped.port != pp->nat_seen.port);
        pp->nat_open = 0;
        for (i = 0; i < pp->nat.n; i++)
            answers += pp->nat.pr[i].answered != 0;
        log_debug(pp->nat.kind == NAT_EASY   ? TE(client_log_stun_easy)
                  : pp->nat.kind == NAT_HARD ? TE(client_log_stun_hard)
                                             : TE(client_log_stun_unknown),
                  answers, pp->nat.n);
        if (pp->nat.kind != NAT_UNKNOWN) {
            pp->nat_kind = pp->nat.kind;
            pp->nat_tries = 0;
            pp->nat_ok_at = now;
        } else {
            /* Other servers may do better, but not for ever: UDP may be
             * closed to them all. */
            nat_later(pp, now, NAT_AGAIN_US);
        }
        /* Without news the ports stay as they were too: peers would take others
         * for new addresses, and each attempt finds a current one (fresh). */
        if (news && pp->nat.mapped.family != 0) {
            pp->nat_seen = pp->nat.mapped;
            pp->nports = 0;
            for (i = pp->nat.n; i > 0; i--) /* asked in this order, so given out in it */
                if (pp->nat.pr[i - 1u].answered && same_ip(&pp->nat.pr[i - 1u].seen, &pp->nat_seen))
                    pp->ports[pp->nports++] = pp->nat.pr[i - 1u].seen.port;
            own_changed(c);
        }
    }
    if (pp->nat_at != 0 && now >= pp->nat_at) {
        pp->nat_at = 0;
        if (pp->so.stun != NULL && pp->mode != V2_P2P_OFF)
            pp->so.stun(pp->so.ud);
    }
    if (pp->nat_at != 0 && pp->nat_at < next)
        next = pp->nat_at;
    if (pp->fresh_via > 0) {
        uint64_t t = nat_poll(&pp->fresh, c->ep, now);
        if (!pp->fresh.running) {
            if (same_ip(&pp->fresh.mapped, &pp->nat_seen)) {
                memmove(pp->ports + 1, pp->ports, sizeof pp->ports - sizeof pp->ports[0]);
                pp->ports[0] = pp->fresh.mapped.port;
                if (pp->nports < NAT_TARGETS)
                    pp->nports++;
                pp->want_report = 1;
            } else if (pp->fresh.mapped.family != 0 && pp->nat_at == 0) {
                pp->nat_at = now; /* another public address: what we know is about the old one */
            }
            fresh_close(pp);
        } else if (t < next) {
            next = t;
        }
    }
    return next;
}

/* ---- sockets for hard NATs --------------------------------------------------------------- */

static int sock_used(const struct v2c_p2p *pp, int via)
{
    unsigned i, j;
    for (i = 0; i < pp->npeers; i++)
        for (j = 0; j < pp->peers[i]->ntries; j++)
            if (pp->peers[i]->tries[j].addr.via == via)
                return 1;
    return 0;
}

/* Close those that no connection uses, a moment later. */
static uint64_t socks_reap(struct v2c_p2p *pp, uint64_t now)
{
    uint64_t next = UINT64_MAX;
    unsigned i = 0;
    if (pp->hunter != 0)
        return next;
    while (i < pp->nsocks) {
        p2p_sock *s = &pp->socks[i];
        if (sock_used(pp, s->via)) {
            s->drop_at = 0;
        } else if (s->drop_at == 0) {
            s->drop_at = now + LINGER_US;
        } else if (now >= s->drop_at) {
            pp->so.close(pp->so.ud, s->via);
            *s = pp->socks[--pp->nsocks];
            continue;
        }
        if (s->drop_at != 0 && s->drop_at < next)
            next = s->drop_at;
        i++;
    }
    return next;
}

/* ---- connections of an attempt --------------------------------------------------------------- */

static p2p_try *try_to(v2c_peer *p, const tp_addr *a)
{
    unsigned i;
    for (i = 0; i < p->ntries; i++)
        if (p->tries[i].outgoing && tp_addr_eq(&p->tries[i].addr, a))
            return &p->tries[i];
    return NULL;
}

static void open_try(v2c *c, v2c_peer *p, const tp_addr *a, uint64_t now)
{
    uint8_t hello[8];
    tp_peer tgt;
    p2p_try *t;
    tp_conn *conn;
    int i;
    if (p->ntries >= P2P_MAX_TRIES || try_to(p, a) != NULL)
        return;
    for (i = 0; i < 8; i++)
        hello[i] = (uint8_t)(p->ticket_id >> (56 - 8 * i));
    memset(&tgt, 0, sizeof tgt);
    tgt.addr = *a;
    memcpy(tgt.pub, p->key, 32);
    conn = tp_endpoint_connect(c->ep, now, &tgt, 1, hello, sizeof hello, NULL, 0, p);
    if (conn == NULL)
        return;
    t = &p->tries[p->ntries++];
    memset(t, 0, sizeof *t);
    t->conn = conn;
    t->addr = *a;
    t->outgoing = 1;
    p->attempts++;
}

static void close_pending(v2c_peer *p, const char *why)
{
    unsigned i = 0;
    while (i < p->ntries)
        if (!p->tries[i].established)
            p2p_close_try(p, i, why);
        else
            i++;
}

static void stop_hunt(v2c *c, v2c_peer *p)
{
    p->hunt = HUNT_NONE;
    p->hunt_at = 0;
    if (c->p2p->hunter == p->ticket_id)
        c->p2p->hunter = 0;
}

static void begin(v2c *c, v2c_peer *p, uint64_t now)
{
    unsigned i = 0;
    if (p->retry_at == UINT64_MAX)
        return;
    close_pending(p, "retry");
    stop_hunt(c, p);
    /* Ports a peer sent from belong to the attempt they were heard in. */
    while (i < p->ncand)
        if (p->cand[i].heard)
            p->cand[i] = p->cand[--p->ncand];
        else
            i++;
    p->active = 1;
    p->attempt++;
    p->start_us = now;
    p->deadline = now + (c->cfg.p2p_direct_timeout_us ? c->cfg.p2p_direct_timeout_us : TIMEOUT_US);
    p->retry_at = 0;
    p->call_at = 0;
    p->punch_i = 0;
    p->punch_at = now + punch_ms[0] * MS;
    p->hunt_at = now + HUNT_US;
    p->hunt_n = 0;
    p->hunt_a = rnd32(c);
    p->hunt_b = rnd32(c);
    if (p->path == V2_PATH_RELAYED)
        p2p_set_path(c, p, V2_PATH_CONNECTING, now);
    for (i = 0; i < p->ncand; i++)
        open_try(c, p, &p->cand[i].a, now);
    fresh_begin(c, now);
    if (nat_hard(c->p2p) && p->nports > 1u && !c->p2p->tell_ports) {
        c->p2p->tell_ports = 1;
        c->p2p->want_report = 1;
    }
}

/* No way this time. */
static void give_up(v2c *c, v2c_peer *p, uint64_t now)
{
    static const uint8_t times[] = {1, 2, 4, 10};
    uint64_t wait = c->cfg.p2p_retry_us ? c->cfg.p2p_retry_us : RETRY_US;
    unsigned k = p->attempt > 0 ? p->attempt - 1u : 0;
    wait *= times[k < sizeof times ? k : sizeof times - 1u];
    close_pending(p, "no direct path");
    stop_hunt(c, p);
    p->active = 0;
    p->retry_at = now + wait + wait / 1000u * (rnd32(c) % 100u); /* both sides: whoever is first calls the other */
    nat_recheck(c->p2p, now, NAT_STALE_US);
    p2p_set_path(c, p, V2_PATH_RELAYED, now);
}

/* ---- the hunt ------------------------------------------------------------------------------- */

/* How a hard NAT chooses its ports, judging by some it gave (the newest
 * first). Carriers often give each customer a block of ports, and picks from
 * that; when it is used up, nothing of the customer's gets out any more. */
enum { PORTS_ANY, PORTS_COUNT, PORTS_BLOCK };
typedef struct {
    int how;
    unsigned base, size; /* PORTS_BLOCK: a power of two, aligned */
} port_style;

static port_style style_of(const uint16_t *ports, unsigned n)
{
    port_style s;
    unsigned i, lo = 65535u, hi = 0;
    int counts = n >= 3u;
    memset(&s, 0, sizeof s);
    for (i = 0; i < n; i++) {
        int d = i > 0 ? (int)ports[i - 1u] - (int)ports[i] : 0;
        lo = ports[i] < lo ? ports[i] : lo;
        hi = ports[i] > hi ? ports[i] : hi;
        if (i > 0 && i < 3u && (d <= 0 || d > 64)) /* others use the NAT too: gaps */
            counts = 0;
    }
    if (counts) {
        s.how = PORTS_COUNT;
    } else if (n >= 2u) {
        for (s.size = 256u; lo / s.size != hi / s.size; s.size *= 2u)
            ;
        s.base = lo / s.size * s.size;
        s.how = s.size <= 4096u ? PORTS_BLOCK : PORTS_ANY;
    }
    return s;
}

/* How many mappings our own NAT may hold for hunts: of a block no more than
 * half, the rest is for whatever else this network does. 0: no such limit. */
static unsigned block_room(const struct v2c_p2p *pp)
{
    port_style s = style_of(pp->ports, pp->nports);
    return nat_hard(pp) && s.how == PORTS_BLOCK ? s.size / 2u : 0;
}

/* May the hunt for p send one more? All peers and attempts together have one
 * budget. mapping: our NAT needs another port for it. */
static int hunt_take(struct v2c_p2p *pp, const v2c_peer *p, int mapping, uint64_t now)
{
    unsigned room = mapping ? block_room(pp) : 0;
    pp->hunt_tok += (double)(now - pp->hunt_tok_at) * HUNT_RATE / 1e6;
    if (pp->hunt_tok > HUNT_BURST)
        pp->hunt_tok = HUNT_BURST;
    pp->hunt_tok_at = now;
    if (now - pp->block_at >= MAPPING_US)
        pp->block_used = 0;
    pp->claim_tok += (double)(now - pp->claim_tok_at) * CLAIM_RATE / 1e6;
    if (pp->claim_tok > CLAIM_BURST)
        pp->claim_tok = CLAIM_BURST;
    pp->claim_tok_at = now;
    if (pp->hunt_tok < 1.0 || (room != 0 && pp->block_used >= room) || (p->claimed && pp->claim_tok < 1.0))
        return 0;
    pp->hunt_tok -= 1.0;
    if (p->claimed)
        pp->claim_tok -= 1.0;
    if (room != 0) {
        pp->block_used++;
        pp->block_at = now;
    }
    return 1;
}

static int hunt_kind(const v2c *c, const v2c_peer *p, uint64_t now)
{
    const struct v2c_p2p *pp = c->p2p;
    int easy = pp->nat_kind == NAT_EASY || forwarded(pp);
    if (p->pub.family == 0 || via_for(c, 4) < 0)
        return HUNT_NONE;
    if (nat_hard(pp)) {
        if (p->nports < 2u)
            return HUNT_SOCKETS;
        /* Both hard: each has to guess the other's port at the same time,
         * which takes ports that can be guessed, on both sides. */
        return style_of(p->ports, p->nports).how != PORTS_ANY && style_of(pp->ports, pp->nports).how != PORTS_ANY
                   ? HUNT_BOTH
                   : HUNT_NONE;
    }
    if (p->nports > 1u)
        return HUNT_PORTS;
    /* Neither is known to be hard, and yet there is no way: one of the two
     * may not know (no STUN server answered). Not every time: it may just
     * as well be a firewall that lets nothing through. */
    if (p->attempt > 2u)
        return HUNT_NONE;
    if (easy)
        return HUNT_PORTS;
    /* Nobody knows: each role for half of the time, the two sides opposite. */
    return (now - p->start_us < (HUNT_US + HUNT_END_US) / 2u) == (p->initiator != 0) ? HUNT_SOCKETS : HUNT_PORTS;
}

/* base + off, among the ports a NAT gives out (1024..65535), wrapping. */
static uint16_t port_at(unsigned base, int off)
{
    int v = ((int)base - 1024 + off) % 64512;
    return (uint16_t)(1024 + (v < 0 ? v + 64512 : v));
}

/* The port the k-th datagram to a hard NAT goes to: first around the newest
 * one we know of, mostly above it (many NATs count up), taking turns with the
 * block they are all from, if they are; then all of them in a random order,
 * each once: 64512 is 2^10 * 3^2 * 7, and the step has none of these
 * factors. */
static uint16_t next_port(const v2c_peer *p, unsigned k)
{
    uint32_t step = (p->hunt_a % 1535u + 1u) * 42u + 1u;
    if (p->nports > 1u) {
        port_style s = style_of(p->ports, p->nports);
        unsigned first = 256u;
        if (s.how == PORTS_BLOCK) {
            first = 512u;
            if (k < first && k % 2u != 0)
                return port_at(s.base + (p->hunt_b + k / 2u * (p->hunt_a | 1u)) % s.size, 0);
            if (k < first)
                k /= 2u;
        }
        if (k < 256u)
            return port_at(p->ports[0], k % 4u == 3u ? -(int)(k / 4u + 1u) : (int)(k - k / 4u + 1u));
        k -= first;
    }
    return (uint16_t)(1024u + (uint32_t)(((uint64_t)step * k + p->hunt_b % 64512u) % 64512u));
}

/* Both hard: where the peer's NAT is likely to have mapped its k-th
 * datagram, which it sends at about the same time as we ours. */
static uint16_t guess_port(v2c *c, const v2c_peer *p, unsigned k)
{
    port_style s = style_of(p->ports, p->nports);
    uint32_t r = rnd32(c);
    if (s.how == PORTS_BLOCK)
        return port_at(s.base + r % s.size, 0);
    return port_at(p->ports[0], (int)k + (int)(r % 129u) - 64);
}

static uint64_t hunt(v2c *c, v2c_peer *p, uint64_t now)
{
    struct v2c_p2p *pp = c->p2p;
    tp_addr to = p->pub;
    int kind = hunt_kind(c, p, now);
    unsigned i;
    if (kind != p->hunt) {
        /* One peer at a time has the sockets. */
        if (kind != HUNT_PORTS && kind != HUNT_NONE &&
            (pp->so.open == NULL || (pp->hunter != 0 && pp->hunter != p->ticket_id)))
            kind = HUNT_NONE;
        if (pp->hunter == p->ticket_id)
            pp->hunter = 0;
        if (kind == HUNT_SOCKETS || kind == HUNT_BOTH)
            pp->hunter = p->ticket_id;
        p->hunt = kind;
        p->hunt_n = 0;
    }
    if (kind == HUNT_NONE)
        return now + HUNT_TICK_US * 10u;
    if (kind != HUNT_PORTS) {
        unsigned want = kind == HUNT_BOTH ? HUNT_BOTH_SOCKS : block_room(pp) ? HUNT_BLOCK_SOCKS : P2P_MAX_SOCKS;
        for (i = 0; i < OPEN_PER_TICK && pp->nsocks < want; i++) {
            int via = pp->so.open(pp->so.ud, 4);
            if (via <= 0)
                break; /* the system's limit: fewer do too */
            pp->socks[pp->nsocks].via = via;
            pp->socks[pp->nsocks++].drop_at = 0;
        }
        if (pp->nsocks == 0)
            return now + HUNT_TICK_US * 10u;
    }
    switch (kind) {
    case HUNT_SOCKETS:
        /* Every socket to the one address, then again, slower: datagrams
         * get lost, and NATs forget. */
        for (i = p->hunt_n < pp->nsocks ? OPEN_PER_TICK : 2u; i > 0 && tp_endpoint_raw_room(c->ep) > 0; i--) {
            if (!hunt_take(pp, p, p->hunt_n < pp->nsocks, now))
                break;
            to.via = (uint16_t)pp->socks[p->hunt_n++ % pp->nsocks].via;
            (void)punch(c, &to);
        }
        break;
    case HUNT_PORTS:
    case HUNT_BOTH:
        for (i = 0; i < HUNT_PER_TICK && p->hunt_n < HUNT_MAX && tp_endpoint_raw_room(c->ep) > 0; i++) {
            unsigned k = p->hunt_n;
            if (!hunt_take(pp, p, 1, now))
                break;
            p->hunt_n++;
            to.via = (uint16_t)(kind == HUNT_BOTH ? pp->socks[k % pp->nsocks].via : via_for(c, 4));
            to.port = kind == HUNT_BOTH ? guess_port(c, p, k) : next_port(p, k);
            (void)punch(c, &to);
        }
        break;
    default: break;
    }
    return now + HUNT_TICK_US;
}

/* ---- the attempt over time ------------------------------------------------------------------- */

/* Lower is better: the round trip, a tenth off for IPv6 (no NAT to forget
 * us) and more for a local network. */
static uint64_t score(const v2c_peer *p, const p2p_try *t)
{
    tp_conn_stats st;
    uint64_t rtt;
    tp_conn_get_stats(t->conn, &st);
    rtt = st.min_rtt_us != 0 ? st.min_rtt_us : 1000u * MS;
    if (!is_public(&t->addr))
        rtt = rtt * 7u / 10u;
    else if (t->addr.family == 6)
        rtt = rtt * 9u / 10u;
    /* Of equals the one the initiator opened: what older clients keep. */
    return rtt * 100u + (t->outgoing == (uint8_t)p->initiator ? 0u : rtt * 3u);
}

static tp_conn *best_conn(const v2c_peer *p)
{
    const p2p_try *best = NULL;
    unsigned i;
    for (i = 0; i < p->ntries; i++)
        if (p->tries[i].established && (best == NULL || score(p, &p->tries[i]) < score(p, best)))
            best = &p->tries[i];
    return best ? best->conn : NULL;
}

static void settle(v2c_peer *p)
{
    tp_conn *keep;
    unsigned i = 0;
    p->settle_at = 0;
    close_pending(p, "not needed");
    keep = best_conn(p);
    /* Only one side closes connections that work, or each might close the
     * one that the other keeps. */
    while (p->initiator && i < p->ntries)
        if (p->tries[i].conn != keep)
            p2p_close_try(p, i, "duplicate");
        else
            i++;
    p->conn = keep;
}

void direct_found(v2c *c, v2c_peer *p, unsigned ti, uint64_t now)
{
    if (p->conn == NULL) {
        p->conn = p->tries[ti].conn;
        p->active = 0;
        p->attempt = 0;
        p->call_at = 0;
        stop_hunt(c, p);
        p->settle_at = now + SETTLE_US; /* the others get that long to do better */
    } else if (p->settle_at == 0 && p->initiator) {
        p2p_close_try(p, ti, "duplicate");
        return;
    }
    p2p_set_path(c, p, V2_PATH_DIRECT, now);
}

void direct_lost(v2c *c, v2c_peer *p, uint64_t now)
{
    p->conn = best_conn(p);
    if (p->conn != NULL || p->path != V2_PATH_DIRECT)
        return;
    p->settle_at = 0;
    p2p_set_path(c, p, V2_PATH_CONNECTING, now);
    begin(c, p, now);
    p->call_at = now + 300u * MS; /* unless the ticket ended, which we hear next */
}

/* Our IPv4 address is another one: peers' NATs do not know it, and no answer
 * finds the old one. Waiting for silence to tell would take seconds, and
 * different ones on both sides. */
static void moved(v2c *c, v2c_peer *p, uint64_t now)
{
    unsigned i = 0;
    p->moved = 0;
    while (i < p->ntries) {
        tp_conn_stats st;
        tp_conn_get_stats(p->tries[i].conn, &st);
        if (st.addr.family == 4)
            p2p_close_try(p, i, "network changed");
        else
            i++;
    }
    if (p->path == V2_PATH_DIRECT) {
        if (p->conn == NULL)
            direct_lost(c, p, now);
    } else if (p->active) {
        begin(c, p, now);
        p->call_at = now + 300u * MS;
    }
}

/* The peer called, through the server, while we have a direct connection: it
 * may have lost it. Something arrives at least every 1.25 s from one that
 * works. Returns when to look again, UINT64_MAX: not any more. */
static uint64_t doubt(v2c *c, v2c_peer *p, uint64_t now)
{
    tp_conn_stats st;
    tp_conn_get_stats(p->conn, &st);
    if (now >= st.last_rx_us + SILENT_US) {
        unsigned i = 0;
        p->doubt_us = 0;
        while (i < p->ntries && p->tries[i].conn != p->conn)
            i++;
        if (i < p->ntries)
            p2p_close_try(p, i, "silent");
        direct_lost(c, p, now);
        return UINT64_MAX;
    }
    if (now >= p->doubt_us) {
        p->doubt_us = 0;
        return UINT64_MAX;
    }
    return min_time(p->doubt_us, st.last_rx_us + SILENT_US);
}

void direct_end(v2c *c, v2c_peer *p)
{
    close_pending(p, "peer link closed");
    stop_hunt(c, p);
    p->active = 0;
    p->settle_at = 0;
    p->retry_at = UINT64_MAX;
}

static uint64_t peer_poll(v2c *c, v2c_peer *p, uint64_t now)
{
    uint64_t next = UINT64_MAX;
    unsigned i;
    if (p->moved)
        moved(c, p, now);
    if (p->settle_at != 0) {
        if (now < p->settle_at)
            return p->settle_at;
        settle(p);
    }
    if (p->path == V2_PATH_DIRECT && p->conn != NULL && p->doubt_us != 0)
        next = doubt(c, p, now);
    if (p->path == V2_PATH_DIRECT || p->nrdv == 0)
        return next;
    if (!p->active) {
        if (p->retry_at == 0 || p->retry_at == UINT64_MAX)
            return next;
        if (now < p->retry_at)
            return p->retry_at;
        begin(c, p, now);
        p->call_at = now;
        c->p2p->report_round++;
    }
    if (p->call_at != 0) {
        if (now >= p->call_at) {
            p->call_at = 0;
            c->p2p->force_report = 1;
        } else {
            next = p->call_at;
        }
    }
    if (now < p->deadline) {
        next = min_time(next, p->deadline);
    } else if (p->hunt == HUNT_NONE || now >= p->start_us + HUNT_END_US) {
        give_up(c, p, now);
        return p->retry_at;
    } else {
        p2p_set_path(c, p, V2_PATH_RELAYED, now); /* and go on */
    }
    if (p->punch_i < NPUNCH && now >= p->punch_at) {
        for (i = 0; i < p->ncand; i++)
            (void)punch(c, &p->cand[i].a);
        while (p->punch_i < NPUNCH && now >= p->start_us + punch_ms[p->punch_i] * MS)
            p->punch_i++;
        if (p->punch_i < NPUNCH)
            p->punch_at = p->start_us + punch_ms[p->punch_i] * MS;
    }
    if (p->punch_i < NPUNCH)
        next = min_time(next, p->punch_at);
    if (now >= p->hunt_at)
        p->hunt_at = hunt(c, p, now);
    return min_time(next, p->hunt_at);
}

uint64_t direct_poll(v2c *c, uint64_t now)
{
    struct v2c_p2p *pp = c->p2p;
    uint64_t next = nat_run(c, now);
    unsigned i;
    for (i = 0; i < pp->npeers; i++)
        next = min_time(next, peer_poll(c, pp->peers[i], now));
    next = min_time(next, socks_reap(pp, now));
    if ((pp->want_report || pp->force_report) && pp->mode != V2_P2P_OFF && v2c_online(c)) {
        send_report(c, now);
        if (pp->want_report || pp->force_report)
            next = min_time(next, now + 250u * MS);
    }
    return next;
}

/* ---- what the server and the network say ------------------------------------------------------ */

/* 1 if the address is new. */
static int add_cand(v2c_peer *p, const tp_addr *a, int by_peer)
{
    unsigned i, old = 0;
    for (i = 0; i < p->ncand; i++)
        if (tp_addr_eq(&p->cand[i].a, a)) {
            if (!by_peer) {
                p->cand[i].seen = p->nrdv;
                p->cand[i].heard = 0;
            }
            return 0;
        }
    if (p->ncand < P2P_MAX_CANDS) {
        i = p->ncand++;
    } else {
        /* The one the server has not named for the longest time. */
        for (i = 1; i < p->ncand; i++)
            if (p->cand[i].seen < p->cand[old].seen)
                old = i;
        i = old;
    }
    p->cand[i].a = *a;
    p->cand[i].seen = p->nrdv;
    p->cand[i].heard = (uint8_t)by_peer;
    return 1;
}

void direct_rendezvous(v2c *c, v2c_peer *p, const v2_rendezvous *r, uint64_t now)
{
    unsigned i;
    int fresh = 0, v6 = 0;
    p->nrdv++;
    if (p->rdv_us == 0)
        p->rdv_us = now;
    memset(&p->pub, 0, sizeof p->pub);
    p->nports = 0;
    p->claimed = 0;
    for (i = 0; i < r->count; i++) {
        tp_addr a;
        memset(&a, 0, sizeof a);
        a.family = r->a[i].family;
        memcpy(a.ip, r->a[i].addr.p, r->a[i].addr.n);
        a.port = r->a[i].port;
        v6 |= a.family == 6;
        if (a.family == 4 && is_public(&a)) {
            /* The first is what the server sees, unless it sees an IPv6
             * address (those come before): then the peer reported it. A second
             * port there: the peer found that its NAT gives every destination
             * another one. */
            if (p->pub.family == 0) {
                p->pub = a;
                p->claimed = (uint8_t)v6;
            } else if (same_ip(&p->pub, &a) && a.port != p->pub.port && p->nports < P2P_REPORT)
                p->ports[p->nports++] = a.port;
        }
        if (reach(c, &a) != 0)
            continue;
        if (add_cand(p, &a, 0)) {
            fresh = 1;
            if (p->active)
                open_try(c, p, &a, now);
        }
    }
    p->ports[p->nports++] = p->pub.port;
    if (p->path == V2_PATH_DIRECT)
        p->doubt_us = now + 2u * SILENT_US;
    if (p->path == V2_PATH_DIRECT || p->active)
        return;
    if (fresh)
        p->attempt = 0;
    /* First addresses, new ones, or the peer is trying again: so do we. */
    if (p->nrdv == 1 || fresh || now >= p->start_us + AGAIN_US)
        begin(c, p, now);
}

/* A datagram from one of p's addresses during an attempt: that way is open
 * towards us, and p has just opened its side. */
static void heard(v2c *c, v2c_peer *p, const tp_addr *from, uint64_t now)
{
    p2p_try *t = try_to(p, from);
    unsigned i, n = 0;
    if (t != NULL) {
        if (!t->established && t->kicks < MAX_KICKS && now >= t->kick_at) {
            t->kicks++;
            t->kick_at = now + KICK_US;
            tp_conn_kick(t->conn, now);
        }
        return;
    }
    for (i = 0; i < p->ncand; i++)
        n += p->cand[i].heard;
    if (n >= P2P_MAX_HEARD)
        return; /* whoever sends from many ports gets no more than this */
    if (same_ip(from, &p->pub) && from->port != p->pub.port && p->nports == 1u) {
        p->ports[1] = p->ports[0];
        p->ports[0] = from->port;
        p->nports = 2;
    }
    (void)add_cand(p, from, 1);
    open_try(c, p, from, now);
}

int v2c_filter(void *ud, uint64_t now, const tp_addr *from, const uint8_t *data, size_t len)
{
    v2c *c = ud;
    struct v2c_p2p *pp = c->p2p;
    unsigned i, j;
    int ok = 0;
    if (len == 0)
        return 0;
    if ((data[0] & 0xC0u) == 0) {
        if (pp != NULL && !nat_answer(&pp->nat, from, data, len))
            (void)nat_answer(&pp->fresh, from, data, len);
        return 0;
    }
    for (i = 0; i < c->cfg.nservers; i++)
        if (tp_addr_eq(&c->cfg.servers[i].addr, from))
            return 1;
    for (i = 0; pp != NULL && i < pp->npeers; i++) {
        v2c_peer *p = pp->peers[i];
        for (j = 0; j < p->ncand; j++)
            if (same_ip(&p->cand[j].a, from)) {
                ok = 1; /* any port: a peer behind a NAT that maps per destination */
                if (p->active)
                    heard(c, p, from, now);
                break;
            }
    }
    return ok;
}

void direct_new_peer(v2c *c, uint64_t now)
{
    struct v2c_p2p *pp = c->p2p;
    /* Nothing uses the IPv4 socket between peers when the server is reached
     * over IPv6: NATs forget its port in minutes. */
    nat_recheck(pp, now, server_sees4(c) ? NAT_OLD_US : NAT_STALE_US);
    if (pp->report_round != 0 || pp->tell_ports) {
        pp->report_round = 0;
        pp->tell_ports = 0;
        pp->want_report = 1;
    }
}

void direct_online(v2c *c, uint64_t now)
{
    struct v2c_p2p *pp = c->p2p;
    if (pp->report_session != c->session) { /* else the server still counts what we sent before */
        pp->report_session = c->session;
        pp->report_tok = 3.0;
        pp->report_tok_at = now;
    }
    pp->report_round = 0;
    pp->tell_ports = 0;
    pp->nsent = 0;
    pp->force_report = 0;
    pp->want_report = 1;
    if (pp->nat_kind == NAT_UNKNOWN && !pp->nat.running) {
        pp->nat_tries = 0; /* silence before may have been the network's */
        pp->nat_at = now;
    }
    nat_recheck(pp, now, NAT_STALE_US);
}

void direct_refused(v2c *c, uint64_t now)
{
    struct v2c_p2p *pp = c->p2p;
    pp->report_tok = 0;
    pp->report_tok_at = now;
    pp->nsent = 0; /* it does not have what we sent */
    pp->want_report = 1;
}

/* ---- the owner's side ------------------------------------------------------------------------- */

void v2c_p2p_set_sockets(v2c *c, const v2c_sockets *s)
{
    if (c->p2p != NULL)
        c->p2p->so = *s;
}

int v2c_p2p_set_local(v2c *c, const tp_addr *addrs, size_t n)
{
    struct v2c_p2p *pp = c->p2p;
    tp_addr l[P2P_MAX_LOCAL];
    unsigned k = 0;
    size_t i;
    if (pp == NULL)
        return -1;
    memset(l, 0, sizeof l);
    for (i = 0; i < n && k < P2P_MAX_LOCAL; i++)
        if (addrs[i].family == 4 || addrs[i].family == 6)
            l[k++] = addrs[i];
    for (i = 0; i < k && i < pp->nlocal && tp_addr_eq(&l[i], &pp->local[i]); i++)
        ;
    if (i == k && k == pp->nlocal)
        return 0;
    memcpy(pp->local, l, sizeof l);
    pp->nlocal = (uint8_t)k;
    own_changed(c);
    return 0;
}

int v2c_p2p_set_mapped(v2c *c, const tp_addr *ext)
{
    struct v2c_p2p *pp = c->p2p;
    tp_addr a;
    if (pp == NULL || (ext != NULL && ext->family != 4))
        return -1;
    memset(&a, 0, sizeof a);
    if (ext != NULL)
        a = *ext;
    a.via = 0;
    if (tp_addr_eq(&a, &pp->mapped))
        return 0;
    pp->mapped = a;
    own_changed(c);
    return 0;
}

int v2c_p2p_set_stun(v2c *c, const tp_addr *addrs, size_t n)
{
    struct v2c_p2p *pp = c->p2p;
    size_t i;
    if (pp == NULL)
        return -1;
    pp->nstun = 0;
    for (i = 0; i < n && pp->nstun < NAT_TARGETS; i++)
        if (addrs[i].family == 4)
            pp->stun[pp->nstun++] = addrs[i];
    if (pp->nstun == 0 && pp->mode != V2_P2P_OFF)
        nat_later(pp, tp_endpoint_now(c->ep), NAT_NONE_US);
    nat_begin(c, tp_endpoint_now(c->ep));
    return 0;
}

void v2c_p2p_network_changed(v2c *c)
{
    struct v2c_p2p *pp = c->p2p;
    unsigned i;
    if (pp == NULL)
        return;
    pp->nat.running = 0;
    pp->nat_open = 0;
    pp->nat_kind = NAT_UNKNOWN;
    memset(&pp->nat_seen, 0, sizeof pp->nat_seen);
    memset(&pp->mapped, 0, sizeof pp->mapped); /* the old network's router; the owner asks the new one */
    pp->nports = 0;
    pp->nat_tries = 0;
    pp->nat_at = 1; /* at once */
    own_changed(c);
    for (i = 0; i < pp->npeers; i++)
        pp->peers[i]->moved = 1;
}

void direct_free(v2c *c)
{
    struct v2c_p2p *pp = c->p2p;
    fresh_close(pp);
    while (pp->nsocks > 0)
        pp->so.close(pp->so.ud, pp->socks[--pp->nsocks].via);
}

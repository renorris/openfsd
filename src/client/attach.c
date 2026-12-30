/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The client core on real sockets: the one it talks to its server with, and
 * what peer to peer takes besides (direct.c), from when the user takes part
 * on a network that offers it: a socket of the other address family, this
 * host's addresses, a port the router forwards, the addresses of a few public
 * STUN servers, and sockets for hard NATs.
 *
 * All on the client's thread, except that threads of their own look up the
 * STUN servers' names, and those of the client's servers when none answers
 * (the system's resolver blocks, for many seconds when there is no DNS). Such a
 * thread shares nothing but the lookup it was started for, and nobody waits
 * for it: a client that goes away leaves it to end by itself. */
#include <stdlib.h>
#include <string.h>

#include "client/internal.h"
#include "client/nat.h"
#include "client/stun.h"
#include "core/log.h"
#include "core/thread.h"
#include "crypto/crypto.h"
#include "net/netif.h"
#include "net/portmap.h"
#include "text/client.h"

#define LOOK_US 10000000u    /* how often to see whether this host's addresses changed */
#define LOOKUP_POLL_US 50000u
#define LOOKUP_NAMES 12u     /* picked at random from stun_servers, looked up until STUN_ASK are found */
#define STUN_ASK 6u
#define HUNT_SOCK_BUF 65536  /* a hunt's sockets get a datagram or two each */
#define SPARE_FDS 64u        /* descriptors a hunt leaves to the rest of the program */

typedef struct {
    mutex_t mu;
    int refs, done, cancel;
    const char *name[LOOKUP_NAMES];
    unsigned nnames, n;
    tp_addr a[STUN_ASK];
} lookup;

struct v2c_net {
    loop *l;
    int on;                /* peer to peer has what it takes */
    int alt;               /* via of the socket for the other address family, 0: none */
    int alt_stays;         /* a server is reached through it */
    uint8_t family;        /* of the main socket */
    uint16_t port[2];      /* IPv4's and IPv6's, 0: no socket */
    udp_addr v4;           /* the address towards the internet, family 0: none */
    uint64_t look_at, next;
    portmap *pm;
    int pm_stopping;
    int looked;       /* v4 is what look_around saw last (family 0: none) */
    int want_stun;
    lookup *look;
    struct home_lookup *home; /* the servers' names are being looked up */
};

/* ---- STUN servers' addresses ------------------------------------------------------------- */

static void lookup_unref(lookup *k)
{
    int left;
    mutex_lock(&k->mu);
    left = --k->refs;
    mutex_unlock(&k->mu);
    if (left == 0) {
        mutex_destroy(&k->mu);
        free(k);
    }
}

static int resolve(const char *name, tp_addr *out)
{
    const char *colon = strrchr(name, ':');
    char host[256];
    udp_addr ua;
    size_t n;
    int port;
    if (colon == NULL || (n = (size_t)(colon - name)) >= sizeof host ||
        slice_to_int(slice_cstr(colon + 1), 1, 65535, &port) != 0)
        return -1;
    memcpy(host, name, n);
    host[n] = '\0';
    if (udp_resolve(&ua, host, (uint16_t)port) != 0 || ua.family != 4 || netif_kind(&ua) != NETIF_GLOBAL)
        return -1; /* some resolvers answer everything with an address of their own */
    tp_addr_from_udp(out, &ua);
    return 0;
}

static void lookup_run(void *arg)
{
    lookup *k = arg;
    unsigned i, j;
    int stop = 0;
    for (i = 0; i < k->nnames && !stop; i++) {
        tp_addr a;
        int ok = resolve(k->name[i], &a) == 0;
        mutex_lock(&k->mu);
        /* Two names of one server would only see the same twice. */
        for (j = 0; ok && j < k->n; j++)
            if (memcmp(k->a[j].ip, a.ip, sizeof a.ip) == 0)
                ok = 0;
        if (ok)
            k->a[k->n++] = a;
        stop = k->cancel || k->n == STUN_ASK;
        mutex_unlock(&k->mu);
    }
    mutex_lock(&k->mu);
    k->done = 1;
    mutex_unlock(&k->mu);
    lookup_unref(k);
}

static void lookup_start(struct v2c_net *n)
{
    lookup *k = calloc(1, sizeof *k);
    thread_t t;
    if (k == NULL)
        return;
    while (k->nnames < LOOKUP_NAMES && k->nnames < stun_nservers) {
        uint32_t r = 0;
        const char *z;
        unsigned i;
        if (crypto_random(&r, sizeof r) != 0)
            break;
        z = stun_servers[r % stun_nservers];
        for (i = 0; i < k->nnames && k->name[i] != z; i++)
            ;
        if (i == k->nnames)
            k->name[k->nnames++] = z;
    }
    mutex_init(&k->mu);
    k->refs = 2;
    if (thread_start(&t, lookup_run, k) != 0) {
        mutex_destroy(&k->mu);
        free(k);
        return;
    }
    thread_detach(t);
    n->look = k;
}

static void lookup_drop(struct v2c_net *n)
{
    if (n->look == NULL)
        return;
    mutex_lock(&n->look->mu);
    n->look->cancel = 1;
    mutex_unlock(&n->look->mu);
    lookup_unref(n->look);
    n->look = NULL;
}

static void lookup_check(v2c *c)
{
    struct v2c_net *n = c->net;
    tp_addr a[STUN_ASK];
    unsigned k;
    int done;
    mutex_lock(&n->look->mu);
    done = n->look->done;
    k = n->look->n;
    memcpy(a, n->look->a, sizeof a);
    mutex_unlock(&n->look->mu);
    if (!done)
        return;
    lookup_drop(n);
    log_debug(TE(client_log_stun_ask), k);
    (void)v2c_p2p_set_stun(c, a, k);
}

/* ---- the servers' names ------------------------------------------------------------------------- */

struct home_lookup {
    mutex_t mu;
    int refs, done;
    size_t n;
    v2c_home h[V2C_MAX_SERVERS]; /* with the answers, when it is done */
};

static void home_unref(struct home_lookup *k)
{
    int left;
    mutex_lock(&k->mu);
    left = --k->refs;
    mutex_unlock(&k->mu);
    if (left == 0) {
        mutex_destroy(&k->mu);
        free(k);
    }
}

static void home_run(void *arg)
{
    struct home_lookup *k = arg;
    size_t i;
    for (i = 0; i < k->n; i++) /* read by the owner only when done is set */
        v2c_home_look(&k->h[i]);
    mutex_lock(&k->mu);
    k->done = 1;
    mutex_unlock(&k->mu);
    home_unref(k);
}

static void home_start(v2c *c)
{
    struct home_lookup *k = calloc(1, sizeof *k);
    thread_t t;
    if (k == NULL)
        return;
    k->n = c->cfg.nhomes;
    memcpy(k->h, c->cfg.homes, sizeof k->h);
    mutex_init(&k->mu);
    k->refs = 2;
    if (thread_start(&t, home_run, k) != 0) {
        mutex_destroy(&k->mu);
        free(k);
        return;
    }
    thread_detach(t);
    c->net->home = k;
}

/* Returns when to come back. */
static uint64_t home_poll(v2c *c, uint64_t now)
{
    struct v2c_net *n = c->net;
    if (n->home != NULL) {
        int done;
        size_t i;
        mutex_lock(&n->home->mu);
        done = n->home->done;
        mutex_unlock(&n->home->mu);
        if (!done)
            return now + LOOKUP_POLL_US;
        for (i = 0; i < n->home->n; i++) {
            if (n->home->h[i].n > 0)
                c->cfg.homes[i].guess = n->home->h[i].guess;
            v2c_home_found(c, i, n->home->h[i].addr, n->home->h[i].n, now);
        }
        home_unref(n->home);
        n->home = NULL;
    }
    if (v2c_home_due(c, now)) {
        v2c_home_asked(c, now);
        home_start(c);
        return now + LOOKUP_POLL_US;
    }
    return v2c_home_next(c);
}

/* ---- sockets ----------------------------------------------------------------------------------- */

static void alt_open(v2c *c)
{
    struct v2c_net *n = c->net;
    udp_sock s;
    int six = n->family == 4, via;
    uint16_t port;
    if (udp_open(&s, six ? "::" : "0.0.0.0", 0, six ? UDP_V6ONLY : 0) != 0)
        return;
    port = udp_local_port(&s);
    via = tp_driver_sock_add(c->drv, s);
    n->alt = via > 0 ? via : 0;
    n->port[six] = via > 0 ? port : 0;
}

uint8_t v2c_net_family(const v2c *c) { return c->net != NULL && c->drv != NULL ? c->net->family : 0; }

int v2c_net_via(v2c *c, uint8_t family)
{
    struct v2c_net *n = c->net;
    if (n == NULL || c->drv == NULL || family == n->family || n->family == 6)
        return 0; /* before v2c_attach, which calls again, or on somebody else's sockets */
    if (n->alt == 0)
        alt_open(c);
    if (n->alt == 0)
        return -1;
    n->alt_stays = 1;
    return n->alt;
}

static int more_open(void *ud, uint8_t family)
{
    v2c *c = ud;
    udp_sock s;
    size_t limit = sock_fd_limit();
    if (udp_open(&s, family == 6 ? "::" : "0.0.0.0", 0, family == 6 ? UDP_V6ONLY : 0) != 0)
        return -1;
    if (limit != 0 && (size_t)s.fd + SPARE_FDS >= limit) {
        udp_close(&s);
        return -1;
    }
    (void)udp_set_buffers(&s, HUNT_SOCK_BUF, HUNT_SOCK_BUF, NULL, NULL);
    return tp_driver_sock_add(c->drv, s);
}

static void more_close(void *ud, int via)
{
    v2c *c = ud;
    tp_driver_sock_drop(c->drv, via);
}

static void want_stun(void *ud)
{
    v2c *c = ud;
    c->net->want_stun = 1;
}

/* ---- the port a router forwards ----------------------------------------------------------------- */

static void on_mapped(void *ud, const udp_addr *ext, const char *how)
{
    v2c *c = ud;
    tp_addr a;
    if (ext != NULL) {
        tp_addr_from_udp(&a, ext);
        log_info(TE(client_log_port_forwarded), how);
    }
    if (c->net->on)
        (void)v2c_p2p_set_mapped(c, ext != NULL ? &a : NULL);
}

static void pm_random(void *ud, void *out, size_t n)
{
    (void)ud;
    (void)crypto_random(out, n);
}

static int may_map(const v2c *c)
{
    const char *no = getenv("OPENFSD_NO_PORTMAP");
    return !c->cfg.p2p_no_portmap && (no == NULL || no[0] == '\0');
}

/* ---- this host's addresses ----------------------------------------------------------------------- */

static void look_around(v2c *c, uint64_t now)
{
    struct v2c_net *n = c->net;
    netif_addr ifs[32];
    tp_addr l[32];
    int k = netif_addrs(ifs, 32), i, pass, nl = 0;
    udp_addr v4;
    unsigned v4kind = 0;
    uint8_t other = n->family == 4 ? 6 : 4;
    memset(&v4, 0, sizeof v4);
    for (i = 0; i < k; i++) {
        if (ifs[i].addr.family == 4 && v4.family == 0) {
            v4 = ifs[i].addr;
            v4kind = ifs[i].flags;
        }
        if (ifs[i].addr.family == other && n->alt == 0)
            alt_open(c);
    }
    /* The best first: the IPv6 address our packets leave with (no NAT, only
     * firewalls), the local network's IPv4 address, then the others (more
     * networks, VPNs). */
    for (pass = 0; pass < 3; pass++) {
        int first = 1;
        for (i = 0; i < k && nl < 32; i++) {
            const netif_addr *a = &ifs[i];
            int v6 = a->addr.family == 6, which;
            if (n->port[v6] == 0 || (a->flags & NETIF_DEPRECATED))
                continue;
            which = v6 && (a->flags & NETIF_GLOBAL) ? 0 : !v6 ? 1 : 2;
            if (pass < 2 ? which != pass || !first : 0)
                continue;
            if (which == pass)
                first = 0;
            tp_addr_from_udp(&l[nl], &a->addr);
            l[nl].port = n->port[v6];
            l[nl].via = (uint16_t)(a->addr.family == n->family ? 0 : n->alt);
            if (pass == 2) { /* not again */
                int j;
                for (j = 0; j < nl && !tp_addr_eq(&l[j], &l[nl]); j++)
                    ;
                if (j < nl)
                    continue;
            }
            nl++;
        }
    }
    if (n->looked && memcmp(&n->v4, &v4, sizeof v4) != 0) { /* also: none before, or none now */
        log_info(TE(client_log_address_changed));
        v2c_p2p_network_changed(c);
        if (n->pm != NULL && !n->pm_stopping)
            portmap_renew(n->pm, now);
    }
    n->v4 = v4;
    n->looked = 1;
    (void)v2c_p2p_set_local(c, l, (size_t)nl);
    if (n->pm == NULL && n->port[0] != 0 && v4.family == 4 && !(v4kind & NETIF_GLOBAL) && may_map(c)) {
        portmap_config pc;
        memset(&pc, 0, sizeof pc);
        pc.local_port = n->port[0];
        pc.fn = on_mapped;
        pc.random = pm_random;
        pc.ud = c;
        n->pm = portmap_new(n->l, &pc, now);
    }
}

/* ---- life ------------------------------------------------------------------------------------------ */

static void net_off(v2c *c, uint64_t now)
{
    struct v2c_net *n = c->net;
    n->on = 0;
    n->want_stun = 0;
    lookup_drop(n);
    if (n->pm != NULL && !n->pm_stopping) {
        n->pm_stopping = 1;
        portmap_stop(n->pm, now);
    }
    (void)v2c_p2p_set_mapped(c, NULL);
    (void)v2c_p2p_set_local(c, NULL, 0);
    if (!n->alt_stays) {
        if (n->alt != 0)
            tp_driver_sock_drop(c->drv, n->alt);
        n->port[n->family == 4] = 0;
        n->alt = 0;
    }
    memset(&n->v4, 0, sizeof n->v4);
    n->looked = 0;
}

static void net_poll(v2c *c, uint64_t now)
{
    struct v2c_net *n = c->net;
    int may = v2c_p2p_mode(c) != V2_P2P_OFF && c->have_dev && c->state != C_STOPPED;
    n->next = UINT64_MAX;
    if (n->pm_stopping && portmap_poll(n->pm, now) == UINT64_MAX) {
        portmap_free(n->pm);
        n->pm = NULL;
        n->pm_stopping = 0;
    }
    if (n->on && !may)
        net_off(c, now);
    /* Nothing before the user takes part, on a network that offers it. */
    if (!n->on && may && c->p2p_offered == 1 && v2c_online(c)) {
        n->on = 1;
        n->look_at = now;
    }
    if (n->on) {
        if (now >= n->look_at) {
            look_around(c, now);
            n->look_at = now + LOOK_US;
        }
        n->next = n->look_at;
        if (n->look != NULL)
            lookup_check(c);
        if (n->want_stun && n->look == NULL) {
            n->want_stun = 0;
            lookup_start(n);
            if (n->look == NULL)
                (void)v2c_p2p_set_stun(c, NULL, 0); /* it will ask again */
        }
        if (n->look != NULL && now + LOOKUP_POLL_US < n->next)
            n->next = now + LOOKUP_POLL_US;
    }
    if (n->pm != NULL) {
        uint64_t t = portmap_poll(n->pm, now);
        if (n->pm_stopping && t == UINT64_MAX)
            t = now; /* free it in the next pass */
        if (t < n->next)
            n->next = t;
    }
    if (c->cfg.nhomes > 0) {
        uint64_t t = home_poll(c, now);
        if (t < n->next)
            n->next = t;
    }
}

int v2c_attach(v2c *c, loop *l)
{
    v2c_sockets so;
    udp_sock s;
    size_t i, k = 0;
    if (!c->own_ep || c->drv != NULL || c->cfg.nservers == 0)
        return -1;
    c->net = calloc(1, sizeof *c->net);
    if (c->net == NULL)
        return -1;
    c->net->l = l;
    c->net->next = UINT64_MAX;
    for (i = 0; i < c->cfg.nservers; i++) { /* of the first server's kind, if this host has that */
        c->net->family = c->cfg.servers[i].addr.family;
        if (udp_open(&s, c->net->family == 6 ? "::" : "0.0.0.0", 0, 0) != 0)
            continue;
        if (c->net->family != 6 || s.v6)
            break;
        udp_close(&s); /* no IPv6 here */
    }
    if (i == c->cfg.nservers) {
        v2c_net_free(c);
        return -1;
    }
    c->drv = tp_driver_new(l, s, c->ep);
    if (c->drv == NULL) {
        udp_close(&s);
        v2c_net_free(c);
        return -1;
    }
    c->net->port[c->net->family == 6] = udp_local_port(tp_driver_socket(c->drv));
    for (i = 0; i < c->cfg.nservers; i++) { /* one stays for sure: the socket is of its kind */
        tp_peer p = c->cfg.servers[i];
        int via = v2c_net_via(c, p.addr.family);
        p.addr.via = (uint16_t)(via > 0 ? via : 0);
        if (via >= 0)
            c->cfg.servers[k++] = p;
    }
    c->cfg.nservers = k;
    /* Strangers get no answer: only servers and ticketed peers get through. */
    tp_driver_set_filter(c->drv, v2c_filter, c);
    so.open = more_open;
    so.close = more_close;
    so.stun = want_stun;
    so.ud = c;
    v2c_p2p_set_sockets(c, &so);
    return 0;
}

void v2c_net_free(v2c *c)
{
    if (c->net == NULL)
        return;
    lookup_drop(c->net);
    if (c->net->home != NULL)
        home_unref(c->net->home);
    if (c->net->pm != NULL)
        portmap_free(c->net->pm);
    free(c->net);
    c->net = NULL;
}

void v2c_service(v2c *c)
{
    uint64_t now = tp_driver_now();
    if (c->drv == NULL)
        return;
    tp_driver_service(c->drv);
    net_poll(c, now);
    (void)v2c_poll(c, now);
    tp_driver_flush(c->drv);
}

int v2c_finishing(const v2c *c) { return c->net != NULL && c->net->pm != NULL && c->state == C_STOPPED; }

static int wait_ms(uint64_t at, uint64_t now, int max_ms)
{
    uint64_t w = at <= now ? 0u : (at - now + 999u) / 1000u;
    return w < (uint64_t)max_ms ? (int)w : max_ms;
}

int v2c_timeout_ms(v2c *c, int max_ms)
{
    int t = c->drv ? tp_driver_timeout_ms(c->drv) : max_ms;
    uint64_t now = tp_driver_now();
    if (t > max_ms)
        t = max_ms;
    if (c->state == C_WAIT)
        t = wait_ms(c->retry_at, now, t);
    if (c->next_poll != 0) /* reconnect retries, peer to peer */
        t = wait_ms(c->next_poll, now, t);
    if (c->net != NULL)
        t = wait_ms(c->net->next, now, t);
    return t;
}

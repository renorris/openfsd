/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The state machine and its sockets; the formats are in portmap_wire.c.
 *
 * Work is done in rounds: the search asks by all three methods, a renewal
 * only by the one that made the mapping. In a round each method is asked,
 * asked again while it is silent, and drops out when it refuses or runs out
 * of time; the round ends with the first mapping, or when none is left. */

#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* SO_NOSIGPIPE */
#endif
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* struct ip_mreq and IP_MULTICAST_IF on every libc */
#endif

#include "net/portmap.h"

#include <stdlib.h>
#include <string.h>

#include "core/buf.h"
#include "core/log.h"
#include "net/netif.h"
#include "net/portmap_wire.h"
#include "text/common.h"

#ifdef _WIN32
#include <ws2tcpip.h>
#define CONNECTING(e) ((e) == WSAEWOULDBLOCK || (e) == WSAEINPROGRESS)
#define sock_errno() WSAGetLastError()
typedef int sa_len_t;
#else
#include <errno.h>
#include <netinet/in.h>
#include <sys/socket.h>
#define CONNECTING(e) ((e) == EINPROGRESS || (e) == EINTR)
#define sock_errno() errno
typedef socklen_t sa_len_t;
#endif

#define SECOND 1000000u
#define PXP_PORT 5351
#define SSDP_PORT 1900

#define LEASE_S 7200u
#define LEASE_MIN_S 20u    /* a router that grants less is asked again in time all the same */
#define LEASE_MAX_S 86400u /* ... and one that grants more is not believed for longer */
#define RENEW_MIN_US (10u * SECOND)
#define CHECK_US (600u * SECOND)  /* how often a PCP or NAT-PMP router is asked for its epoch */
#define AGAIN_US (120u * SECOND)  /* after a mapping was lost and the search found no other */
#define ANSWER_US (2750u * 1000u) /* a second after the last request, no answer will come */
#define UPNP_AFTER_US (500u * 1000u)
#define UPNP_TOTAL_US (20u * SECOND) /* for all of a round's descriptions and calls */
#define HTTP_US (5u * SECOND)        /* one request; some routers take seconds for their description */
#define STOP_US (2u * SECOND)

#define LOCATIONS 4
#define SERVICES 4
#define PORT_TRIES 6 /* other external ports, when one is taken */

/* When a round asks, after its start. The router is on the local network: what
 * is not answered at once was lost, or never will be. */
static const uint32_t ask_at_us[] = {0, 250000, 750000, 1750000};
#define ASKS ((int)(sizeof ask_at_us / sizeof ask_at_us[0]))

enum { PCP = 1, PMP = 2, UPNP = 4 };

enum step {
    UP_OFF,
    UP_SEARCH,   /* no description to read (yet) */
    UP_DESCRIBE, /* reading one */
    UP_ADDRESS,  /* asking a service for the external address */
    UP_HOLD,     /* ready to map, but PCP and NAT-PMP go first */
    UP_MAP,
    UP_UNMAP
};

enum { SAID_NOTHING, SAID_ADDRESS, SAID_NONE };

typedef struct {
    uint32_t value;
    uint64_t at;
    int known;
} epoch;

struct portmap {
    loop *l;
    portmap_config cfg;
    char description[48];
    uint64_t now;
    udp_addr gw, self; /* gw.family 0: no router */
    udp_sock pxp, ssdp;
    uint8_t nonce[PMW_NONCE];
    int stopping;
    uint64_t stop_by;

    /* the mapping */
    unsigned how; /* PCP, PMP or UPNP; 0: none */
    udp_addr ext;
    uint64_t expires, renew_at, check_at;
    int ever;          /* this network has given us one */
    uint64_t again_at; /* how == 0: when to search again */
    unsigned made;     /* methods by which there may be one at the router, for deleting it */
    uint16_t want;     /* the external port to ask for */
    int said;
    udp_addr said_ext;

    /* the round */
    unsigned mask;   /* its methods; 0: no round */
    unsigned trying; /* those that have not dropped out */
    uint64_t t0;
    int asks;
    udp_addr pmp_ext; /* NAT-PMP answers in two parts */
    int pmp_address, pmp_port;
    uint32_t pmp_lifetime;
    epoch epochs[2]; /* PCP's, NAT-PMP's */

    /* UPnP */
    enum step step;
    pmw_url locations[LOCATIONS];
    int nlocations, next_location;
    pmw_service services[SERVICES];
    int nservices, service; /* service: the current one */
    udp_addr up_ext;
    int plain;     /* AddAnyPortMapping did not work: AddPortMapping */
    int permanent; /* only mappings without an end */
    int port_tries;
    pmw_service made_by; /* made & UPNP: the service and external port */
    uint16_t made_port;

    /* its HTTP request */
    sock_t fd;
    uint64_t http_by;
    buf out;
    size_t sent;
    pmw_http in;
};

static void refuse(portmap *pm, unsigned method, const char *why);
static void up_next(portmap *pm);
static void up_map(portmap *pm);
static void http_done(portmap *pm, int ok);

static const char *method_name(unsigned m)
{
    return m == PCP ? "pcp" : m == PMP ? "nat-pmp" : m == UPNP ? "upnp" : "none";
}

static int same_ip(const udp_addr *a, const udp_addr *b)
{
    return a->family == b->family && memcmp(a->ip, b->ip, sizeof a->ip) == 0;
}

/* Tell the owner, if it is news. */
static void say(portmap *pm)
{
    char t[64];
    if (pm->how != 0) {
        if (pm->said == SAID_ADDRESS && same_ip(&pm->said_ext, &pm->ext) && pm->said_ext.port == pm->ext.port)
            return;
        pm->said = SAID_ADDRESS;
        pm->said_ext = pm->ext;
        udp_addr_format(&pm->ext, t, sizeof t);
        log_debug(TE(common_portmap_log_forwarded), method_name(pm->how), t, (unsigned)pm->cfg.local_port);
        pm->cfg.fn(pm->cfg.ud, &pm->said_ext, method_name(pm->how));
    } else if (pm->said != SAID_NONE) {
        pm->said = SAID_NONE;
        log_debug(TE(common_portmap_log_none));
        pm->cfg.fn(pm->cfg.ud, NULL, method_name(0));
    }
}

/* An external port nobody is likely to have, never one below 1024. */
static uint16_t random_port(portmap *pm)
{
    uint8_t r[4] = {0, 0, 0, 0};
    uint32_t v;
    pm->cfg.random(pm->cfg.ud, r, sizeof r);
    v = (uint32_t)r[0] << 24 | (uint32_t)r[1] << 16 | (uint32_t)r[2] << 8 | r[3];
    return (uint16_t)(1024u + v % (65536u - 1024u));
}

/* ---- sockets -------------------------------------------------------------- */

static void udp_drop(portmap *pm, udp_sock *u)
{
    if (u->fd == SOCK_INVALID)
        return;
    loop_remove(pm->l, u->fd);
    udp_close(u);
}

static int udp_start(portmap *pm, udp_sock *u, loop_cb cb)
{
    char ip[16];
    if (u->fd != SOCK_INVALID)
        return 0;
    pmw_ip4_text(ip, pm->self.ip);
    if (udp_open(u, ip, 0, 0) != 0) {
        u->fd = SOCK_INVALID;
        return -1;
    }
    if (loop_add(pm->l, u->fd, LOOP_READ, cb, pm) != 0) {
        udp_close(u);
        return -1;
    }
    return 0;
}

static void udp_send(udp_sock *u, const udp_addr *to, uint16_t port, uint8_t *p, size_t n)
{
    udp_msg m;
    if (u->fd == SOCK_INVALID)
        return;
    memset(&m, 0, sizeof m);
    m.buf = p;
    m.len = n;
    m.addr = *to;
    m.addr.port = port;
    (void)udp_send_batch(u, &m, 1); /* one that is lost is sent again */
}

static void http_drop(portmap *pm)
{
    if (pm->fd != SOCK_INVALID) {
        loop_remove(pm->l, pm->fd);
        sock_close(pm->fd);
        pm->fd = SOCK_INVALID;
    }
    buf_free(&pm->out);
    buf_init(&pm->out, 8192);
    pmw_http_free(&pm->in);
    pm->sent = 0;
}

static void on_http(loop *l, sock_t s, unsigned events, void *ud)
{
    portmap *pm = ud;
    int i;
    if (pm->sent < pm->out.len) {
        long n;
        int err = 0;
        sa_len_t el = (sa_len_t)sizeof err;
        if (!(events & (LOOP_WRITE | LOOP_ERROR)))
            return;
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&err, &el) != 0 || err != 0) {
            http_done(pm, 0);
            return;
        }
        n = sock_send(s, pm->out.p + pm->sent, pm->out.len - pm->sent);
        if (n == -1)
            return;
        if (n < 0) {
            http_done(pm, 0);
            return;
        }
        pm->sent += (size_t)n;
        if (pm->sent == pm->out.len)
            loop_set_events(l, s, LOOP_READ);
        return;
    }
    for (i = 0; i < 16; i++) { /* the rest, if any, in the next pass */
        char t[4096];
        long n = sock_recv(s, t, sizeof t);
        int r;
        if (n == -1)
            return;
        if (n > 0)
            buf_put(&pm->in.in, t, (size_t)n);
        /* A reset after the whole answer is as good as a close: some routers do that. */
        r = pmw_http_step(&pm->in, n <= 0);
        if (r != 0) {
            http_done(pm, r > 0);
            return;
        }
    }
}

/* Send the request in pm->out to the router. -1: it cannot be reached. */
static int http_start(portmap *pm, uint16_t port, enum step step)
{
    struct sockaddr_in sa;
    sock_t s;
    if (pm->out.err)
        return -1;
    s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == SOCK_INVALID)
        return -1;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    memcpy(&sa.sin_addr, pm->gw.ip, 4);
#ifdef SO_NOSIGPIPE
    {
        int on = 1;
        setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, (const char *)&on, sizeof on);
    }
#endif
    if (sock_set_nonblocking(s) != 0 ||
        (connect(s, (struct sockaddr *)&sa, (sa_len_t)sizeof sa) != 0 && !CONNECTING(sock_errno())) ||
        loop_add(pm->l, s, LOOP_WRITE, on_http, pm) != 0) {
        sock_close(s);
        return -1;
    }
    pm->fd = s;
    pm->step = step;
    pm->http_by = pm->now + HTTP_US;
    return 0;
}

/* ---- rounds --------------------------------------------------------------- */

static void ask_pcp(portmap *pm, uint32_t lifetime)
{
    uint8_t p[PMW_REQUEST_MAX];
    udp_addr want;
    memset(&want, 0, sizeof want);
    if (pm->how == PCP)
        want = pm->ext;
    want.port = pm->want;
    udp_send(&pm->pxp, &pm->gw, pm->cfg.pxp_port, p,
             pmw_pcp_map(p, &pm->self, pm->nonce, pm->cfg.local_port, lifetime ? &want : NULL, lifetime));
}

static void ask_pmp_map(portmap *pm, uint32_t lifetime)
{
    uint8_t p[PMW_REQUEST_MAX];
    udp_send(&pm->pxp, &pm->gw, pm->cfg.pxp_port, p,
             pmw_pmp_map(p, pm->cfg.local_port, lifetime ? pm->want : 0, lifetime));
}

static void ask_pmp_address(portmap *pm)
{
    uint8_t p[PMW_REQUEST_MAX];
    udp_send(&pm->pxp, &pm->gw, pm->cfg.pxp_port, p, pmw_pmp_address(p));
}

static void search_one(portmap *pm, const udp_addr *to, const char *target)
{
    buf b;
    buf_init(&b, 1024);
    pmw_search(&b, to->ip, pm->cfg.ssdp_port, target);
    if (!b.err)
        udp_send(&pm->ssdp, to, pm->cfg.ssdp_port, (uint8_t *)b.p, b.len);
    buf_free(&b);
}

/* Routers should answer to the first two targets. Some only do to the
 * others, which bring in more devices than routers, so those come later. */
static void search(portmap *pm)
{
    static const struct {
        int from; /* the first ask it is part of */
        const char *target;
    } targets[] = {{1, "urn:schemas-upnp-org:device:InternetGatewayDevice:1"},
                   {1, "urn:schemas-upnp-org:device:InternetGatewayDevice:2"},
                   {2, "ssdp:rootdevice"},
                   {3, "ssdp:all"}};
    udp_addr group;
    size_t i;
    memset(&group, 0, sizeof group);
    group.family = 4;
    group.ip[0] = 239;
    group.ip[1] = group.ip[2] = 255;
    group.ip[3] = 250;
    for (i = 0; i < sizeof targets / sizeof targets[0]; i++) {
        if (pm->asks < targets[i].from)
            continue;
        if (pm->self.ip[0] != 127)
            search_one(pm, &group, targets[i].target);
        search_one(pm, &pm->gw, targets[i].target);
    }
}

static void ask(portmap *pm)
{
    if (pm->trying & PCP)
        ask_pcp(pm, LEASE_S);
    if (pm->trying & PMP) {
        if (!pm->pmp_address)
            ask_pmp_address(pm);
        if (!pm->pmp_port)
            ask_pmp_map(pm, LEASE_S);
    }
    if ((pm->trying & UPNP) && pm->step == UP_SEARCH)
        search(pm);
}

static void on_pxp(loop *l, sock_t s, unsigned events, void *ud);
static void on_ssdp(loop *l, sock_t s, unsigned events, void *ud);

static void end_round(portmap *pm)
{
    pm->mask = pm->trying = 0;
    udp_drop(pm, &pm->ssdp);
    /* A mapping being made is waited for, or nobody would know to delete it. */
    if (pm->step == UP_MAP)
        return;
    http_drop(pm);
    pm->step = UP_OFF;
}

static void start_round(portmap *pm, unsigned mask)
{
    http_drop(pm);
    pm->step = UP_OFF;
    pm->mask = mask;
    pm->trying = pm->gw.family == 4 ? mask : 0;
    pm->t0 = pm->now;
    pm->asks = 1;
    pm->pmp_address = pm->pmp_port = 0;
    if ((pm->trying & (PCP | PMP)) && udp_start(pm, &pm->pxp, on_pxp) != 0)
        pm->trying &= ~(unsigned)(PCP | PMP);
    if (pm->trying & UPNP) {
        pm->nlocations = pm->next_location = 0;
        pm->nservices = pm->service = 0;
        pm->port_tries = 0;
        if (udp_start(pm, &pm->ssdp, on_ssdp) == 0) {
            pm->step = UP_SEARCH;
#ifdef IP_MULTICAST_IF
            if (pm->self.ip[0] != 127) {
                struct in_addr from; /* not some VPN or virtual machine's interface */
                memcpy(&from, pm->self.ip, 4);
                setsockopt(pm->ssdp.fd, IPPROTO_IP, IP_MULTICAST_IF, (const char *)&from, (sa_len_t)sizeof from);
            }
#endif
        } else {
            pm->trying &= ~(unsigned)UPNP;
        }
    }
    ask(pm);
}

/* No method is left. */
static void round_failed(portmap *pm)
{
    end_round(pm);
    if (pm->how != 0) { /* the mapping still stands: again at half of what is left */
        uint64_t left = pm->expires > pm->now ? (pm->expires - pm->now) / 2 : 0;
        pm->renew_at = pm->now + (left > RENEW_MIN_US ? left : RENEW_MIN_US);
        return;
    }
    pm->again_at = pm->ever ? pm->now + AGAIN_US : UINT64_MAX;
    say(pm);
}

static void refuse(portmap *pm, unsigned method, const char *why)
{
    if (!(pm->trying & method))
        return;
    log_debug(TE(common_portmap_log_refused), method_name(method), why);
    pm->trying &= ~method;
    if (method == UPNP) {
        http_drop(pm);
        udp_drop(pm, &pm->ssdp);
        pm->step = UP_OFF;
    }
    if (pm->trying == 0)
        round_failed(pm);
    else if (pm->step == UP_HOLD && !(pm->trying & (PCP | PMP)))
        up_map(pm);
}

static void mapped(portmap *pm, unsigned method, const udp_addr *ext, uint32_t lifetime)
{
    uint64_t us;
    if (lifetime < LEASE_MIN_S)
        lifetime = LEASE_MIN_S;
    if (lifetime > LEASE_MAX_S)
        lifetime = LEASE_MAX_S;
    us = (uint64_t)lifetime * SECOND;
    pm->how = method;
    pm->ext = *ext;
    pm->want = ext->port;
    pm->ever = 1;
    pm->expires = pm->now + us;
    pm->renew_at = pm->now + (us / 2 > RENEW_MIN_US ? us / 2 : RENEW_MIN_US);
    pm->check_at = method == UPNP ? UINT64_MAX : pm->now + CHECK_US;
    end_round(pm);
    say(pm);
}

/* ---- PCP and NAT-PMP ------------------------------------------------------ */

/* The router counts the seconds since it lost its mappings. 1: fewer than
 * there should be since the last time, so it has lost them again. The eighth
 * is for clocks that do not run alike (RFC 6886, 3.6). */
static int epoch_reset(portmap *pm, epoch *e, uint32_t value)
{
    uint64_t due = (uint64_t)e->value + (pm->now - e->at) / SECOND * 7 / 8;
    int reset = e->known && (uint64_t)value + 2 < due;
    e->value = value;
    e->at = pm->now;
    e->known = 1;
    return reset;
}

/* The router has forgotten the mapping, or moved to another address. */
static void remap(portmap *pm, unsigned method)
{
    if (pm->how != method || pm->mask != 0)
        return;
    log_debug(TE(common_portmap_log_router_restarted));
    /* If it does not give us another one now, there is none. */
    if (pm->expires > pm->now + RENEW_MIN_US)
        pm->expires = pm->now + RENEW_MIN_US;
    start_round(pm, method);
}

static void pmp_part(portmap *pm)
{
    udp_addr ext = pm->pmp_ext;
    if (!pm->pmp_address || !pm->pmp_port)
        return;
    ext.port = (uint16_t)pm->pmp_port;
    pm->pmp_address = pm->pmp_port = 0;
    mapped(pm, PMP, &ext, pm->pmp_lifetime);
}

static void pxp_reply(portmap *pm, const uint8_t *p, size_t n)
{
    pmw_reply r;
    int wanted;
    switch (pmw_reply_parse(&r, p, n)) {
    case PMW_PCP_NOT_SPOKEN:
        refuse(pm, PCP, TE(common_portmap_log_why_not_spoken));
        break;
    case PMW_PMP_NOT_SPOKEN:
        refuse(pm, PMP, TE(common_portmap_log_why_not_spoken));
        break;
    case PMW_PCP_ANNOUNCE:
        if (epoch_reset(pm, &pm->epochs[0], r.epoch))
            remap(pm, PCP);
        break;
    case PMW_PCP_MAP:
        if (memcmp(r.nonce, pm->nonce, sizeof r.nonce) != 0 || r.internal_port != pm->cfg.local_port)
            break;
        (void)epoch_reset(pm, &pm->epochs[0], r.epoch); /* made just now, whatever was before */
        /* Late is as good, if there is nothing better by then. */
        wanted = (pm->mask & PCP) || pm->how == 0;
        if (r.result != 0) {
            refuse(pm, PCP, TE(common_portmap_log_why_refused));
        } else if (r.lifetime == 0 || r.ext.family == 0 || r.ext.port == 0) {
            refuse(pm, PCP, TE(common_portmap_log_why_no_address));
        } else {
            pm->made |= PCP;
            if (wanted)
                mapped(pm, PCP, &r.ext, r.lifetime);
        }
        break;
    case PMW_PMP_ADDRESS: {
        int reset = epoch_reset(pm, &pm->epochs[1], r.epoch);
        wanted = (pm->mask & PMP) || pm->how == 0;
        if (!wanted) { /* the answer to a check */
            if (reset || (r.result == 0 && !same_ip(&r.ext, &pm->ext)))
                remap(pm, PMP);
        } else if (r.result != 0 || r.ext.family == 0) {
            refuse(pm, PMP, TE(common_portmap_log_why_has_no_address));
        } else {
            pm->pmp_ext = r.ext;
            pm->pmp_address = 1;
            pmp_part(pm);
        }
        break;
    }
    case PMW_PMP_MAP:
        if (r.internal_port != pm->cfg.local_port && !(r.result != 0 && r.internal_port == 0))
            break;
        (void)epoch_reset(pm, &pm->epochs[1], r.epoch);
        wanted = (pm->mask & PMP) || pm->how == 0;
        if (r.result != 0) {
            refuse(pm, PMP, TE(common_portmap_log_why_refused));
        } else if (r.lifetime == 0 || r.ext.port == 0) {
            refuse(pm, PMP, TE(common_portmap_log_why_no_port));
        } else {
            pm->made |= PMP;
            if (wanted) {
                pm->pmp_port = r.ext.port;
                pm->pmp_lifetime = r.lifetime;
                pmp_part(pm);
            }
        }
        break;
    default:
        break;
    }
}

/* One datagram from the router, 0 when there is none. */
static size_t receive(portmap *pm, udp_sock *u, uint16_t port, uint8_t *p, size_t cap)
{
    udp_msg m;
    int i;
    for (i = 0; i < 64; i++) { /* the rest, if any, in the next pass */
        memset(&m, 0, sizeof m);
        m.buf = p;
        m.cap = cap;
        switch (udp_recv_batch(u, &m, 1)) {
        case 0:
            return 0;
        case 1:
            if (same_ip(&m.addr, &pm->gw) && (port == 0 || m.addr.port == port) && m.len > 0 && !pm->stopping)
                return m.len;
            break;
        default: /* it would stay readable for good */
            udp_drop(pm, u);
            return 0;
        }
    }
    return 0;
}

static void on_pxp(loop *l, sock_t s, unsigned events, void *ud)
{
    portmap *pm = ud;
    uint8_t p[1200]; /* PCP's longest is 1100 */
    size_t n;
    int i;
    (void)l;
    (void)events;
    for (i = 0; i < 32 && pm->pxp.fd == s && (n = receive(pm, &pm->pxp, pm->cfg.pxp_port, p, sizeof p)) > 0; i++)
        pxp_reply(pm, p, n);
}

/* Nothing but the epoch is asked for: a router that started again has
 * forgotten the mapping, and would only be noticed at the renewal. */
static void check(portmap *pm)
{
    uint8_t p[PMW_REQUEST_MAX];
    pm->check_at = pm->now + CHECK_US;
    if (pm->how == PCP)
        udp_send(&pm->pxp, &pm->gw, pm->cfg.pxp_port, p, pmw_pcp_announce(p, &pm->self));
    else
        ask_pmp_address(pm);
}

/* ---- UPnP ----------------------------------------------------------------- */

static void on_ssdp(loop *l, sock_t s, unsigned events, void *ud)
{
    portmap *pm = ud;
    uint8_t p[2048];
    size_t n;
    int i, k;
    (void)l;
    (void)events;
    for (i = 0; i < 32 && pm->ssdp.fd == s && (n = receive(pm, &pm->ssdp, 0, p, sizeof p)) > 0; i++) {
        slice where;
        pmw_url *u = &pm->locations[pm->nlocations < LOCATIONS ? pm->nlocations : 0];
        if (pm->nlocations >= LOCATIONS || pmw_search_location(slice_make((const char *)p, n), &where) != 0 ||
            pmw_url_parse(u, where) != 0)
            continue;
        for (k = 0; k < pm->nlocations; k++)
            if (pm->locations[k].port == u->port && strcmp(pm->locations[k].path, u->path) == 0)
                break;
        if (k < pm->nlocations)
            continue; /* it answers once for each of its devices */
        pm->nlocations++;
        if (pm->step == UP_SEARCH)
            up_next(pm);
    }
}

static int up_call(portmap *pm, const pmw_service *s, const char *action, const pmw_arg *args, int nargs,
                   enum step step)
{
    http_drop(pm);
    pmw_call(&pm->out, pm->gw.ip, s, action, args, nargs);
    return http_start(pm, s->control.port, step);
}

/* On to the next service of this description, or the next description. */
static void up_next(portmap *pm)
{
    http_drop(pm);
    while (pm->service < pm->nservices) {
        if (up_call(pm, &pm->services[pm->service], "GetExternalIPAddress", NULL, 0, UP_ADDRESS) == 0)
            return;
        pm->service++;
    }
    while (pm->next_location < pm->nlocations) {
        const pmw_url *u = &pm->locations[pm->next_location++];
        http_drop(pm);
        pmw_get(&pm->out, pm->gw.ip, u);
        if (http_start(pm, u->port, UP_DESCRIBE) == 0)
            return;
    }
    pm->step = UP_SEARCH; /* until ANSWER_US there may be another reply */
}

static const char *map_action(const portmap *pm)
{
    return pm->services[pm->service].type == PMW_WANIP2 && !pm->plain ? "AddAnyPortMapping" : "AddPortMapping";
}

static void port_text(char out[8], uint16_t port)
{
    char t[8];
    size_t n = 0, i;
    do
        t[n++] = (char)('0' + port % 10);
    while ((port = (uint16_t)(port / 10)) != 0);
    for (i = 0; i < n; i++)
        out[i] = t[n - 1 - i];
    out[n] = '\0';
}

static void up_map(portmap *pm)
{
    char ext[8], in[8], self[16];
    pmw_arg a[8] = {{"NewRemoteHost", ""},
                    {"NewExternalPort", NULL},
                    {"NewProtocol", "UDP"},
                    {"NewInternalPort", NULL},
                    {"NewInternalClient", NULL},
                    {"NewEnabled", "1"},
                    {"NewPortMappingDescription", NULL},
                    {"NewLeaseDuration", "7200"}}; /* LEASE_S */
    port_text(ext, pm->want);
    port_text(in, pm->cfg.local_port);
    pmw_ip4_text(self, pm->self.ip);
    a[1].text = ext;
    a[3].text = in;
    a[4].text = self;
    a[6].text = pm->description;
    if (pm->permanent)
        a[7].text = "0";
    if (up_call(pm, &pm->services[pm->service], map_action(pm), a, 8, UP_MAP) != 0) {
        pm->service++;
        up_next(pm);
    }
}

static int up_unmap(portmap *pm, uint16_t port)
{
    char ext[8];
    pmw_arg a[3] = {{"NewRemoteHost", ""}, {"NewExternalPort", NULL}, {"NewProtocol", "UDP"}};
    port_text(ext, port);
    a[1].text = ext;
    return up_call(pm, &pm->made_by, "DeletePortMapping", a, 3, UP_UNMAP);
}

/* The answer to up_map. `wanted`: the round has not ended meanwhile. */
static void up_mapped(portmap *pm, int ok, int wanted)
{
    const pmw_service *s = &pm->services[pm->service];
    const char *action = map_action(pm);
    int code = ok ? pmw_call_result(pm->in.status, pm->in.body, action) : -1;
    udp_addr ext = pm->up_ext;
    slice text;
    int port = pm->want;
    if (code == 0 && s->type == PMW_WANIP2 && !pm->plain &&
        (pmw_xml_text(pm->in.body, "NewReservedPort", &text) != 0 || slice_to_int(text, 1, 65535, &port) != 0))
        code = -1;
    if (code == 0 || !wanted) {
        http_drop(pm);
        pm->step = UP_OFF;
    }
    if (code == 0) {
        uint16_t old = (pm->made & UPNP) ? pm->made_port : 0;
        pm->made |= UPNP;
        pm->made_by = *s;
        pm->made_port = ext.port = (uint16_t)port;
        if (wanted) {
            mapped(pm, UPNP, &ext, LEASE_S);
            if (old != 0 && old != ext.port)
                (void)up_unmap(pm, old); /* if that fails, it runs out by itself */
        }
        return;
    }
    if (!wanted)
        return;
    log_debug(TE(common_portmap_log_upnp_error), action, code);
    if (code == 725 && !pm->permanent) { /* OnlyPermanentLeasesSupported */
        pm->permanent = 1;
        up_map(pm);
    } else if (code == 718 && pm->port_tries < PORT_TRIES) { /* ConflictInMappingEntry: someone else has it */
        pm->port_tries++;
        pm->want = random_port(pm);
        up_map(pm);
    } else if (code > 0 && s->type == PMW_WANIP2 && !pm->plain) {
        pm->plain = 1;
        up_map(pm);
    } else {
        pm->service++;
        up_next(pm);
    }
}

/* The request is over; ok: with an answer. */
static void http_done(portmap *pm, int ok)
{
    enum step step = pm->step;
    slice text;
    switch (step) {
    case UP_DESCRIBE:
        pm->nservices = pm->service = 0;
        if (ok && pm->in.status == 200)
            pm->nservices =
                pmw_services(pm->in.body, &pm->locations[pm->next_location - 1], pm->services, SERVICES);
        up_next(pm);
        break;
    case UP_ADDRESS:
        if (ok && pmw_call_result(pm->in.status, pm->in.body, "GetExternalIPAddress") == 0 &&
            pmw_xml_text(pm->in.body, "NewExternalIPAddress", &text) == 0 && pmw_ip4_parse(&pm->up_ext, text) == 0) {
            http_drop(pm);
            pm->step = UP_HOLD;
            if (!(pm->trying & (PCP | PMP)) || pm->now >= pm->t0 + UPNP_AFTER_US)
                up_map(pm);
        } else { /* a connection that is down has none, or 0.0.0.0 */
            pm->service++;
            up_next(pm);
        }
        break;
    case UP_MAP:
        up_mapped(pm, ok, (pm->mask & UPNP) != 0);
        break;
    default:
        http_drop(pm);
        pm->step = UP_OFF;
        break;
    }
}

/* ---- the clock ------------------------------------------------------------ */

/* Do one thing that is due. 0: there is none. */
static int due(portmap *pm)
{
    if (pm->how != 0 && pm->now >= pm->expires) {
        end_round(pm);
        pm->how = 0;
        say(pm);
        start_round(pm, PCP | PMP | UPNP);
        return 1;
    }
    if (pm->fd != SOCK_INVALID && pm->now >= pm->http_by) {
        http_done(pm, 0);
        return 1;
    }
    if (pm->mask != 0) {
        uint64_t spent = pm->now - pm->t0;
        if (pm->trying == 0) { /* there was nobody to ask */
            round_failed(pm);
        } else if (pm->asks < ASKS && spent >= ask_at_us[pm->asks]) {
            while (pm->asks < ASKS && spent >= ask_at_us[pm->asks])
                pm->asks++;
            ask(pm);
        } else if (pm->step == UP_HOLD && spent >= UPNP_AFTER_US) {
            up_map(pm);
        } else if ((pm->trying & PCP) && spent >= ANSWER_US) {
            refuse(pm, PCP, TE(common_portmap_log_why_no_answer));
        } else if ((pm->trying & PMP) && spent >= ANSWER_US) {
            refuse(pm, PMP, TE(common_portmap_log_why_no_answer));
        } else if ((pm->trying & UPNP) && ((pm->step == UP_SEARCH && spent >= ANSWER_US) || spent >= UPNP_TOTAL_US)) {
            refuse(pm, UPNP, TE(common_portmap_log_why_no_useful_answer));
        } else {
            return 0;
        }
        return 1;
    }
    if (pm->how == 0) {
        if (pm->now < pm->again_at)
            return 0;
        start_round(pm, PCP | PMP | UPNP);
        return 1;
    }
    if (pm->now >= pm->renew_at) {
        start_round(pm, pm->how);
        return 1;
    }
    if (pm->now >= pm->check_at) {
        check(pm);
        return 1;
    }
    return 0;
}

static uint64_t sooner(uint64_t a, uint64_t b)
{
    return a < b ? a : b;
}

static uint64_t next_due(const portmap *pm)
{
    uint64_t t = UINT64_MAX;
    if (pm->how != 0)
        t = pm->expires;
    if (pm->fd != SOCK_INVALID)
        t = sooner(t, pm->http_by);
    if (pm->mask != 0) {
        if (pm->trying == 0)
            return pm->now;
        if (pm->asks < ASKS)
            t = sooner(t, pm->t0 + ask_at_us[pm->asks]);
        if (pm->step == UP_HOLD)
            t = sooner(t, pm->t0 + UPNP_AFTER_US);
        if ((pm->trying & (PCP | PMP)) || pm->step == UP_SEARCH)
            t = sooner(t, pm->t0 + ANSWER_US);
        if (pm->trying & UPNP)
            t = sooner(t, pm->t0 + UPNP_TOTAL_US);
        return t;
    }
    if (pm->how == 0)
        return sooner(t, pm->again_at);
    return sooner(t, sooner(pm->renew_at, pm->check_at));
}

static void set_now(portmap *pm, uint64_t now)
{
    if (now > pm->now)
        pm->now = now;
}

uint64_t portmap_poll(portmap *pm, uint64_t now_us)
{
    int i;
    set_now(pm, now_us);
    if (pm->stopping) {
        if (pm->fd != SOCK_INVALID && pm->now < pm->stop_by)
            return pm->stop_by;
        http_drop(pm);
        return UINT64_MAX;
    }
    for (i = 0; i < 64 && due(pm); i++)
        ;
    return next_due(pm);
}

/* ---- life ----------------------------------------------------------------- */

static void find_router(portmap *pm)
{
    pm->gw = pm->cfg.gateway;
    pm->self = pm->cfg.self;
    if (pm->gw.family == 0 && netif_gateway4(&pm->gw, &pm->self) != 0)
        memset(&pm->gw, 0, sizeof pm->gw);
}

static int plain_char(char c)
{
    return c >= ' ' && c <= '~' && c != '<' && c != '>' && c != '&' && c != '"' && c != '\'';
}

/* Nothing is known of this network yet. */
static void forget(portmap *pm)
{
    pm->cfg.random(pm->cfg.ud, pm->nonce, sizeof pm->nonce);
    pm->want = pm->cfg.local_port >= 1024 ? pm->cfg.local_port : random_port(pm);
    memset(pm->epochs, 0, sizeof pm->epochs);
    pm->made = 0;
    pm->ever = pm->plain = pm->permanent = 0;
}

portmap *portmap_new(loop *l, const portmap_config *cfg, uint64_t now_us)
{
    portmap *pm;
    const char *d = cfg->description != NULL ? cfg->description : "openfsd";
    size_t i;
    if (cfg->local_port == 0 || cfg->fn == NULL || cfg->random == NULL)
        return NULL;
    pm = calloc(1, sizeof *pm);
    if (pm == NULL)
        return NULL;
    pm->l = l;
    pm->cfg = *cfg;
    pm->cfg.description = NULL;
    if (pm->cfg.pxp_port == 0)
        pm->cfg.pxp_port = PXP_PORT;
    if (pm->cfg.ssdp_port == 0)
        pm->cfg.ssdp_port = SSDP_PORT;
    /* It goes into XML, and into the lists of routers that show it as it is. */
    for (i = 0; i + 1 < sizeof pm->description && d[i] != '\0'; i++)
        pm->description[i] = plain_char(d[i]) ? d[i] : ' ';
    pm->pxp.fd = pm->ssdp.fd = pm->fd = SOCK_INVALID;
    pm->now = now_us;
    buf_init(&pm->out, 8192);
    pmw_http_init(&pm->in);
    find_router(pm);
    forget(pm);
    start_round(pm, PCP | PMP | UPNP);
    return pm;
}

void portmap_renew(portmap *pm, uint64_t now_us)
{
    udp_addr gw = pm->gw, self = pm->self;
    set_now(pm, now_us);
    if (pm->stopping)
        return;
    find_router(pm);
    if (!same_ip(&gw, &pm->gw) || !same_ip(&self, &pm->self))
        forget(pm);
    udp_drop(pm, &pm->pxp);
    udp_drop(pm, &pm->ssdp);
    pm->how = 0;
    pm->said = SAID_NOTHING;
    start_round(pm, PCP | PMP | UPNP);
}

/* Datagrams that delete what those two protocols made. */
static void delete_pxp(portmap *pm)
{
    if (pm->made & PCP)
        ask_pcp(pm, 0);
    if (pm->made & PMP)
        ask_pmp_map(pm, 0);
    pm->made &= ~(unsigned)(PCP | PMP);
}

void portmap_stop(portmap *pm, uint64_t now_us)
{
    set_now(pm, now_us);
    if (pm->stopping)
        return;
    pm->stopping = 1;
    pm->stop_by = pm->now + STOP_US;
    delete_pxp(pm);
    pm->mask = pm->trying = 0;
    udp_drop(pm, &pm->ssdp);
    http_drop(pm);
    pm->step = UP_OFF;
    if (pm->made & UPNP)
        (void)up_unmap(pm, pm->made_port);
}

void portmap_free(portmap *pm)
{
    if (pm == NULL)
        return;
    delete_pxp(pm);
    udp_drop(pm, &pm->pxp);
    udp_drop(pm, &pm->ssdp);
    http_drop(pm);
    buf_free(&pm->out);
    pmw_http_free(&pm->in);
    free(pm);
}

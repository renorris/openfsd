/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* IFF_* in net/if.h */
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* sysctl, the routing table's types */
#endif
#if defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
#undef _POSIX_C_SOURCE /* with it their headers hide the routing table's types */
#ifdef __NetBSD__
#define _NETBSD_SOURCE
#endif
#endif

#include "net/netif.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/slice.h"

#ifdef _WIN32
#include <ws2tcpip.h>
#include <iphlpapi.h>
typedef int sa_len_t;
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
typedef socklen_t sa_len_t;
#ifndef __linux__
#include <net/route.h>
#include <sys/sysctl.h>
#endif
#ifdef __APPLE__
#include <sys/ioctl.h>
#endif
#endif

#define ADDRS_MAX 64 /* more than this of a host's addresses are not looked at */

typedef struct {
    netif_addr a[ADDRS_MAX];
    int n;
} addr_list;

unsigned netif_kind(const udp_addr *a)
{
    const uint8_t *b = a->ip;
    if (a->family == 4) {
        if (b[0] == 0 || b[0] == 127 || b[0] >= 224 || (b[0] == 169 && b[1] == 254))
            return 0;
        if (b[0] == 100 && (b[1] & 0xc0) == 64)
            return NETIF_CGNAT;
        /* 192.0.0/24 is what a carrier's IPv4-over-IPv6 gives a host or router */
        if (b[0] == 10 || (b[0] == 172 && (b[1] & 0xf0) == 16) || (b[0] == 192 && b[1] == 168) ||
            (b[0] == 192 && b[1] == 0 && b[2] == 0))
            return NETIF_PRIVATE;
        return NETIF_GLOBAL;
    }
    if (a->family == 6) {
        if ((b[0] & 0xfe) == 0xfc)
            return NETIF_PRIVATE;
        /* All global unicast addresses given out so far are in 2000::/3. The
         * rest is ::, ::1, IPv4-mapped, fe80::/10, multicast and reserved. */
        return (b[0] & 0xe0) == 0x20 ? NETIF_GLOBAL : 0;
    }
    return 0;
}

static int same_ip(const udp_addr *a, const udp_addr *b)
{
    return a->family == b->family && memcmp(a->ip, b->ip, sizeof a->ip) == 0;
}

/* An AF_INET or AF_INET6 address without its port. -1 for another family. */
static int from_sa(udp_addr *a, const struct sockaddr *sa)
{
    memset(a, 0, sizeof *a);
    if (sa == NULL)
        return -1;
    if (sa->sa_family == AF_INET) {
        struct sockaddr_in s4;
        memcpy(&s4, sa, sizeof s4);
        a->family = 4;
        memcpy(a->ip, &s4.sin_addr, 4);
        return 0;
    }
    if (sa->sa_family == AF_INET6) {
        struct sockaddr_in6 s6;
        memcpy(&s6, sa, sizeof s6);
        a->family = 6;
        memcpy(a->ip, &s6.sin6_addr, 16);
        return 0;
    }
    return -1;
}

/* Our address on the way to `to`. Connecting a UDP socket sends nothing: it
 * only picks the route, and with it the source address. */
static int source_towards(const udp_addr *to, udp_addr *out)
{
    struct sockaddr_storage ss;
    sa_len_t sl;
    sock_t fd = socket(to->family == 6 ? AF_INET6 : AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    int rc = -1;
    if (fd == SOCK_INVALID)
        return -1;
    memset(&ss, 0, sizeof ss);
    if (to->family == 6) {
        struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)&ss;
        s6->sin6_family = AF_INET6;
        s6->sin6_port = htons(9);
        memcpy(&s6->sin6_addr, to->ip, 16);
        sl = (sa_len_t)sizeof *s6;
    } else {
        struct sockaddr_in *s4 = (struct sockaddr_in *)&ss;
        s4->sin_family = AF_INET;
        s4->sin_port = htons(9);
        memcpy(&s4->sin_addr, to->ip, 4);
        sl = (sa_len_t)sizeof *s4;
    }
    if (connect(fd, (struct sockaddr *)&ss, sl) == 0) {
        sl = (sa_len_t)sizeof ss;
        if (getsockname(fd, (struct sockaddr *)&ss, &sl) == 0)
            rc = from_sa(out, (struct sockaddr *)&ss);
    }
    sock_close(fd);
    return rc;
}

int netif_source(int family, udp_addr *out)
{
    udp_addr to;
    /* Documentation addresses (RFC 5737, RFC 3849): they take the default
     * route, and nobody has them. */
    if (udp_addr_parse(&to, family == 6 ? "2001:db8::1" : "192.0.2.1", 0) != 0)
        return -1;
    if (source_towards(&to, out) != 0 || netif_kind(out) == 0)
        return -1;
    return 0;
}

static void add(addr_list *l, const udp_addr *a, unsigned more)
{
    unsigned kind = netif_kind(a);
    int i;
    if (kind == 0 || l->n >= ADDRS_MAX)
        return;
    for (i = 0; i < l->n; i++)
        if (same_ip(&l->a[i].addr, a))
            return;
    l->a[l->n].addr = *a;
    l->a[l->n].flags = kind | more;
    l->n++;
}

#ifdef __linux__

static int next_word(slice *rest, slice *word)
{
    size_t i = 0, k;
    while (i < rest->n && (rest->p[i] == ' ' || rest->p[i] == '\t' || rest->p[i] == '\n'))
        i++;
    for (k = i; k < rest->n && rest->p[k] != ' ' && rest->p[k] != '\t' && rest->p[k] != '\n'; k++)
        ;
    *word = slice_make(rest->p + i, k - i);
    *rest = slice_drop(*rest, k);
    return word->n > 0;
}

/* NETIF_* of an IPv6 address, from a line of /proc/net/if_inet6 (address,
 * interface index, prefix length, scope, flags, name; all but the name in
 * hexadecimal). -1: not usable yet, or a duplicate of another host's. */
static int v6_state(const udp_addr *a)
{
    static const char hex[] = "0123456789abcdef";
    char want[32], text[256];
    FILE *f = fopen("/proc/net/if_inet6", "r");
    int i, more = 0;
    if (f == NULL)
        return 0;
    for (i = 0; i < 16; i++) {
        want[2 * i] = hex[a->ip[i] >> 4];
        want[2 * i + 1] = hex[a->ip[i] & 15];
    }
    while (fgets(text, sizeof text, f) != NULL) {
        slice rest = slice_cstr(text), w[5];
        uint64_t fl;
        for (i = 0; i < 5 && next_word(&rest, &w[i]); i++)
            ;
        if (i < 5 || w[0].n != sizeof want || memcmp(w[0].p, want, sizeof want) != 0 ||
            slice_to_u64(w[4], 16, &fl) != 0)
            continue;
        /* linux/if_addr.h: IFA_F_TEMPORARY 0x01, DADFAILED 0x08, DEPRECATED 0x20, TENTATIVE 0x40 */
        if (fl & 0x48u)
            more = -1;
        else
            more = (int)(((fl & 0x01u) ? NETIF_TEMPORARY : 0u) | ((fl & 0x20u) ? NETIF_DEPRECATED : 0u));
        break;
    }
    fclose(f);
    return more;
}

#elif defined(__APPLE__)

/* The request that asks for an IPv6 address's flags. netinet6/in6_var.h has
 * it, but not the build without Apple's SDK (tools/macos/), so it is declared
 * here: an interface name, then the address going in and the flags coming
 * out. Its size is part of the request's number. */
typedef struct {
    char ifname[16];
    union {
        struct sockaddr_in6 addr;
        int flags;
        uint64_t room[34];
    } u;
} v6_flags_req;
#define V6_FLAGS_GET _IOWR('i', 73, v6_flags_req)
#define V6_UNUSABLE 0x000e /* tentative 2, duplicated 4, detached 8 */
#define V6_DEPRECATED 0x0010
#define V6_TEMPORARY 0x0080

static int v6_state(const udp_addr *a, const char *ifname)
{
    v6_flags_req r;
    size_t n = strlen(ifname);
    int fd, rc;
    memset(&r, 0, sizeof r);
    if (n >= sizeof r.ifname)
        return 0;
    memcpy(r.ifname, ifname, n);
    r.u.addr.sin6_len = sizeof r.u.addr;
    r.u.addr.sin6_family = AF_INET6;
    memcpy(&r.u.addr.sin6_addr, a->ip, 16);
    fd = socket(AF_INET6, SOCK_DGRAM, 0);
    if (fd < 0)
        return 0;
    rc = ioctl(fd, V6_FLAGS_GET, &r);
    sock_close(fd);
    if (rc != 0)
        return 0;
    if (r.u.flags & V6_UNUSABLE)
        return -1;
    return (int)(((r.u.flags & V6_TEMPORARY) ? NETIF_TEMPORARY : 0u) |
                 ((r.u.flags & V6_DEPRECATED) ? NETIF_DEPRECATED : 0u));
}

#endif

#ifdef _WIN32

static void list_addrs(addr_list *l)
{
    const ULONG skip = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER |
                       GAA_FLAG_SKIP_FRIENDLY_NAME;
    ULONG size = 16384, rc = ERROR_BUFFER_OVERFLOW;
    IP_ADAPTER_ADDRESSES *all = NULL, *ad;
    int tries;
    /* The size it asks for can be too small again when an adapter appears meanwhile. */
    for (tries = 0; tries < 4 && rc == ERROR_BUFFER_OVERFLOW && size <= 1024u * 1024u; tries++) {
        free(all);
        all = malloc(size);
        if (all == NULL)
            return;
        rc = GetAdaptersAddresses(AF_UNSPEC, skip, NULL, all, &size);
    }
    for (ad = rc == NO_ERROR ? all : NULL; ad != NULL; ad = ad->Next) {
        const IP_ADAPTER_UNICAST_ADDRESS *u;
        if (ad->OperStatus != IfOperStatusUp || ad->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
            continue;
        for (u = ad->FirstUnicastAddress; u != NULL; u = u->Next) {
            udp_addr a;
            unsigned more = 0;
            if (from_sa(&a, u->Address.lpSockaddr) != 0)
                continue;
            if (u->DadState != IpDadStatePreferred && u->DadState != IpDadStateDeprecated)
                continue;
            /* Windows says "random" only of temporary addresses: the lasting
             * one is random too, but reported as made from the link layer's. */
            if (a.family == 6 && u->SuffixOrigin == IpSuffixOriginRandom)
                more |= NETIF_TEMPORARY;
            if (a.family == 6 && u->DadState == IpDadStateDeprecated)
                more |= NETIF_DEPRECATED;
            add(l, &a, more);
        }
    }
    free(all);
}

#else

static void list_addrs(addr_list *l)
{
    struct ifaddrs *all = NULL, *i;
    if (getifaddrs(&all) != 0)
        return;
    for (i = all; i != NULL; i = i->ifa_next) {
        udp_addr a;
        int more = 0;
        if (!(i->ifa_flags & IFF_UP) || !(i->ifa_flags & IFF_RUNNING) || (i->ifa_flags & IFF_LOOPBACK))
            continue;
        if (from_sa(&a, i->ifa_addr) != 0 || netif_kind(&a) == 0)
            continue;
#if defined(__linux__)
        if (a.family == 6)
            more = v6_state(&a);
#elif defined(__APPLE__)
        if (a.family == 6)
            more = v6_state(&a, i->ifa_name);
#endif
        if (more >= 0)
            add(l, &a, (unsigned)more);
    }
    freeifaddrs(all);
}

#endif

int netif_addrs(netif_addr *out, int cap)
{
    addr_list l;
    udp_addr def[2];
    int have[2], i, k, n = 0;
    l.n = 0;
    list_addrs(&l);
    have[0] = netif_source(4, &def[0]) == 0;
    have[1] = netif_source(6, &def[1]) == 0;
    for (k = 0; k < 2; k++)
        for (i = 0; have[k] && i < l.n && n < cap; i++)
            if (same_ip(&l.a[i].addr, &def[k]))
                out[n++] = l.a[i];
    for (i = 0; i < l.n && n < cap; i++)
        if (!(have[0] && same_ip(&l.a[i].addr, &def[0])) && !(have[1] && same_ip(&l.a[i].addr, &def[1])))
            out[n++] = l.a[i];
    return n;
}

/* The router of the default IPv4 route: 0 ok, -1 unknown. */
#if defined(_WIN32)

static int default_router(udp_addr *gw)
{
    MIB_IPFORWARDROW row;
    udp_addr to;
    DWORD dest;
    memset(&row, 0, sizeof row);
    if (udp_addr_parse(&to, "192.0.2.1", 0) != 0) /* as in netif_source */
        return -1;
    memcpy(&dest, to.ip, 4);
    if (GetBestRoute(dest, 0, &row) != NO_ERROR || row.dwForwardMask != 0)
        return -1;
    gw->family = 4;
    memcpy(gw->ip, &row.dwForwardNextHop, 4);
    return 0;
}

#elif defined(__linux__)

/* /proc/net/route: name, destination, gateway, flags, two counters, metric,
 * mask, ... The addresses are hexadecimal numbers whose bytes in memory are
 * the address. */
static int default_router(udp_addr *gw)
{
    FILE *f = fopen("/proc/net/route", "r");
    char text[512];
    uint64_t best = UINT64_MAX;
    if (f == NULL)
        return -1;
    while (fgets(text, sizeof text, f) != NULL) {
        slice rest = slice_cstr(text), w[8];
        uint64_t dest, via, fl, metric, mask;
        uint32_t raw;
        int i;
        for (i = 0; i < 8 && next_word(&rest, &w[i]); i++)
            ;
        if (i < 8 || slice_to_u64(w[1], 16, &dest) != 0 || slice_to_u64(w[2], 16, &via) != 0 ||
            slice_to_u64(w[3], 16, &fl) != 0 || slice_to_u64(w[6], 10, &metric) != 0 ||
            slice_to_u64(w[7], 16, &mask) != 0)
            continue; /* the heading */
        /* linux/route.h: RTF_UP 1, RTF_GATEWAY 2 */
        if (dest != 0 || mask != 0 || (fl & 3u) != 3u || via == 0 || via > UINT32_MAX || metric >= best)
            continue;
        best = metric;
        raw = (uint32_t)via;
        gw->family = 4;
        memcpy(gw->ip, &raw, 4);
    }
    fclose(f);
    return best == UINT64_MAX ? -1 : 0;
}

#else

#if defined(__APPLE__)
#define SA_ALIGN sizeof(uint32_t)
#else
#define SA_ALIGN sizeof(long)
#endif

/* One message of the routing table: is it the default route, and to which router? */
static int default_route_msg(const uint8_t *p, size_t n, udp_addr *gw)
{
    struct rt_msghdr h;
    size_t off = sizeof h;
    int i, any_dest = 0, any_mask = 1, have_gw = 0;
    if (n < sizeof h)
        return 0;
    memcpy(&h, p, sizeof h);
    if (!(h.rtm_flags & RTF_UP) || !(h.rtm_flags & RTF_GATEWAY))
        return 0;
#ifdef RTF_IFSCOPE
    /* Only for sockets bound to that interface: not where our traffic goes. */
    if (h.rtm_flags & RTF_IFSCOPE)
        return 0;
#endif
    for (i = 0; i < RTAX_MAX && off < n; i++) {
        uint8_t sa[sizeof(struct sockaddr_in)];
        size_t len, k;
        if (!(h.rtm_addrs & (1 << i)))
            continue;
        len = p[off]; /* sa_len; a mask leaves out its trailing zero bytes */
        if (len > n - off)
            return 0;
        memset(sa, 0, sizeof sa);
        memcpy(sa, p + off, len < sizeof sa ? len : sizeof sa);
        if (i == RTAX_DST) {
            any_dest = sa[1] == AF_INET && sa[4] == 0 && sa[5] == 0 && sa[6] == 0 && sa[7] == 0;
        } else if (i == RTAX_GATEWAY && sa[1] == AF_INET && len >= 8) {
            memset(gw, 0, sizeof *gw);
            gw->family = 4;
            memcpy(gw->ip, sa + 4, 4);
            have_gw = 1;
        } else if (i == RTAX_NETMASK) {
            for (k = 4; k < 8; k++)
                any_mask = any_mask && sa[k] == 0;
        }
        off += len == 0 ? SA_ALIGN : (len + SA_ALIGN - 1u) / SA_ALIGN * SA_ALIGN;
    }
    return any_dest && any_mask && have_gw;
}

static int default_router(udp_addr *gw)
{
    int mib[6] = {CTL_NET, PF_ROUTE, 0, AF_INET, NET_RT_FLAGS, RTF_GATEWAY};
    size_t n = 0, off, len;
    uint8_t *t;
    int found = 0;
    if (sysctl(mib, 6, NULL, &n, NULL, 0) != 0 || n == 0 || n > 16u * 1024u * 1024u)
        return -1;
    n += n / 8u + 1024u; /* routes added meanwhile */
    t = malloc(n);
    if (t == NULL)
        return -1;
    if (sysctl(mib, 6, t, &n, NULL, 0) != 0)
        n = 0;
    for (off = 0; !found && n - off >= sizeof(struct rt_msghdr); off += len) {
        struct rt_msghdr h;
        memcpy(&h, t + off, sizeof h);
        len = h.rtm_msglen;
        if (len < sizeof h || len > n - off)
            break;
        found = default_route_msg(t + off, len, gw);
    }
    free(t);
    return found ? 0 : -1;
}

#endif

int netif_gateway4(udp_addr *gw, udp_addr *self)
{
    udp_addr g, s;
    memset(&g, 0, sizeof g);
    if (default_router(&g) != 0 || netif_kind(&g) == 0 || source_towards(&g, &s) != 0 || netif_kind(&s) == 0 ||
        same_ip(&g, &s))
        return -1;
    *gw = g;
    *self = s;
    return 0;
}

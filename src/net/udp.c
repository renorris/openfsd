/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* recvmmsg, sendmmsg */
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* SO_REUSEPORT */
#endif
#ifdef __APPLE__
#define __APPLE_USE_RFC_3542 1 /* IPV6_RECVPKTINFO */
#endif

#include "net/udp.h"

#include <stdio.h>
#include <string.h>

#include "core/atomic.h"
#include "core/log.h"
#include "net/udp_xdp.h"
#include "text/common.h"

#ifdef _WIN32
#include <ws2tcpip.h>
#include <ws2ipdef.h>
#include <mswsock.h>
#define sock_errno() WSAGetLastError()
#define WOULD_BLOCK(e) ((e) == WSAEWOULDBLOCK)
#define INTERRUPTED(e) ((e) == WSAEINTR)
typedef int sa_len_t;
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#else
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#ifdef __linux__
#include <netinet/udp.h>
#endif
#include <sys/types.h>
#include <unistd.h>
#define sock_errno() errno
#define WOULD_BLOCK(e) ((e) == EAGAIN || (e) == EWOULDBLOCK)
#define INTERRUPTED(e) ((e) == EINTR)
typedef socklen_t sa_len_t;
#endif

/* glibc 2.43+ makes these C23 const-preserving _Generic macros once
 * _GNU_SOURCE is defined, which clang refuses under -std=c99 -Wpedantic:
 * call the functions. */
#ifdef __GLIBC__
#undef memchr
#undef strchr
#undef strrchr
#undef strpbrk
#undef strstr
#endif

#define UDP_SOCKBUF (4 * 1024 * 1024)

#ifdef __linux__
#ifndef SOL_UDP
#define SOL_UDP 17
#endif
#ifndef UDP_SEGMENT
#define UDP_SEGMENT 103
#endif
#define UDP_GRO_OPT 104 /* UDP_GRO, the kernel ABI value (older libc headers lack it) */
#ifndef SO_BUSY_POLL
#define SO_BUSY_POLL 46
#endif
#ifndef SO_PREFER_BUSY_POLL
#define SO_PREFER_BUSY_POLL 69
#endif
#endif

static const uint8_t v4mapped_prefix[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};

/* sockaddr -> udp_addr; IPv4-mapped IPv6 becomes IPv4. -1 for other families. */
static int from_sockaddr(udp_addr *a, const struct sockaddr_storage *ss)
{
    memset(a, 0, sizeof *a);
    if (ss->ss_family == AF_INET) {
        const struct sockaddr_in *s4 = (const struct sockaddr_in *)ss;
        a->family = 4;
        memcpy(a->ip, &s4->sin_addr, 4);
        a->port = ntohs(s4->sin_port);
        return 0;
    }
    if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)ss;
        const uint8_t *b = (const uint8_t *)&s6->sin6_addr;
        a->port = ntohs(s6->sin6_port);
        if (memcmp(b, v4mapped_prefix, 12) == 0) {
            a->family = 4;
            memcpy(a->ip, b + 12, 4);
        } else {
            a->family = 6;
            memcpy(a->ip, b, 16);
        }
        return 0;
    }
    return -1;
}

/* ---- the address they wrote to (UDP_ANSWER_FROM) ---- */

/* Our own IPv6 addresses that somebody has written to. One table for all
 * sockets, since another one may send the answer. It only grows: threads read
 * it freely, and one at a time adds to it. When it is full, the system picks. */
#define LOCALS 64u /* fewer than 256: udp_addr.local */
static uint8_t locals[LOCALS][16];
static a32 nlocals, locals_busy;

static uint8_t find_local(const uint8_t ip[16], uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        if (memcmp(locals[i], ip, 16) == 0)
            return (uint8_t)(i + 1u);
    return 0;
}

static uint8_t note_local(const uint8_t ip[16])
{
    static const uint8_t none[16];
    uint32_t n = a32_load(&nlocals);
    uint8_t at = find_local(ip, n);
    if (at != 0 || n == LOCALS)
        return at;
    /* IPv4 (mapped) is left to the system; so are fe80::/10, which needs an interface too, and multicast. */
    if (memcmp(ip, v4mapped_prefix, 12) == 0 || memcmp(ip, none, 16) == 0 || ip[0] == 0xff ||
        (ip[0] == 0xfe && (ip[1] & 0xc0) == 0x80))
        return 0;
    if (a32_swap(&locals_busy, 1) != 0)
        return 0; /* another thread adds one: the next datagram will do */
    n = a32_load(&nlocals);
    at = find_local(ip, n);
    if (at == 0 && n < LOCALS) {
        memcpy(locals[n], ip, 16);
        a32_store(&nlocals, n + 1u);
        at = (uint8_t)(n + 1u);
    }
    a32_store(&locals_busy, 0);
    return at;
}

/* Its address as in6_pktinfo wants it. 0: send as the system likes. */
static int local_info(const udp_sock *u, const udp_addr *to, struct in6_pktinfo *pi)
{
    if (to->local == 0 || to->family != 6 || (u->feat & UDP_FEAT_LOCAL) == 0 || to->local > a32_load(&nlocals))
        return 0;
    memset(pi, 0, sizeof *pi);
    memcpy(&pi->ipi6_addr, locals[to->local - 1u], 16);
    return 1;
}

typedef union {
    struct sockaddr_in v4;
    struct sockaddr_in6 v6;
} sa_any;

/* udp_addr -> sockaddr for this socket. Returns the length, 0 if the
 * socket cannot reach that family. */
static sa_len_t put_sockaddr(const udp_sock *u, const udp_addr *a, sa_any *to)
{
    memset(to, 0, sizeof *to);
    if (!u->v6) {
        struct sockaddr_in *s4 = &to->v4;
        if (a->family != 4)
            return 0;
        s4->sin_family = AF_INET;
        memcpy(&s4->sin_addr, a->ip, 4);
        s4->sin_port = htons(a->port);
        return (sa_len_t)sizeof *s4;
    } else {
        struct sockaddr_in6 *s6 = &to->v6;
        uint8_t *b = (uint8_t *)&s6->sin6_addr;
        s6->sin6_family = AF_INET6;
        s6->sin6_port = htons(a->port);
        if (a->family == 4) {
            memcpy(b, v4mapped_prefix, 12);
            memcpy(b + 12, a->ip, 4);
        } else if (a->family == 6) {
            memcpy(b, a->ip, 16);
        } else {
            return 0;
        }
        return (sa_len_t)sizeof *s6;
    }
}

static sa_len_t to_sockaddr(const udp_sock *u, const udp_addr *a, struct sockaddr_storage *ss)
{
    sa_any any;
    sa_len_t n = put_sockaddr(u, a, &any);
    memset(ss, 0, sizeof *ss);
    memcpy(ss, &any, sizeof any);
    return n;
}

int udp_addr_parse(udp_addr *a, const char *ip, uint16_t port)
{
    memset(a, 0, sizeof *a);
    a->port = port;
    if (ip == NULL)
        return -1;
    if (strchr(ip, ':') != NULL) {
        if (inet_pton(AF_INET6, ip, a->ip) != 1)
            return -1;
        if (memcmp(a->ip, v4mapped_prefix, 12) == 0) {
            memmove(a->ip, a->ip + 12, 4);
            memset(a->ip + 4, 0, 12);
            a->family = 4;
        } else {
            a->family = 6;
        }
        return 0;
    }
    if (inet_pton(AF_INET, ip, a->ip) != 1)
        return -1;
    a->family = 4;
    return 0;
}

/* The address our packets would have. 0, or -1. */
static int way_out(int family, struct sockaddr_storage *me)
{
    /* Connecting a UDP socket sends nothing; it only picks the route. Neither
     * address is ever answered: TEST-NET-1, and IPv6's for documentation. */
    struct sockaddr_in6 to6;
    struct sockaddr_in to4;
    sa_len_t ml = (sa_len_t)sizeof *me;
    sock_t fd = socket(family == 6 ? AF_INET6 : AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    int ok;
    if (fd == SOCK_INVALID)
        return -1;
    memset(me, 0, sizeof *me);
    memset(&to4, 0, sizeof to4);
    memset(&to6, 0, sizeof to6);
    to4.sin_family = AF_INET;
    to4.sin_port = htons(9);
    to6.sin6_family = AF_INET6;
    to6.sin6_port = htons(9);
    (void)inet_pton(AF_INET, "192.0.2.1", &to4.sin_addr);
    (void)inet_pton(AF_INET6, "2001:db8::1", &to6.sin6_addr);
    ok = (family == 6 ? connect(fd, (struct sockaddr *)&to6, (sa_len_t)sizeof to6)
                      : connect(fd, (struct sockaddr *)&to4, (sa_len_t)sizeof to4)) == 0 &&
         getsockname(fd, (struct sockaddr *)me, &ml) == 0;
    sock_close(fd);
    return ok ? 0 : -1;
}

int udp_has_route(int family)
{
    static const uint8_t none[16];
    struct sockaddr_storage ss;
    udp_addr me;
    return way_out(family, &ss) == 0 && from_sockaddr(&me, &ss) == 0 && memcmp(me.ip, none, 16) != 0;
}

int udp_resolve_all(udp_addr *a, int max, const char *host, uint16_t port)
{
    struct addrinfo hints, *res = NULL, *ai;
    udp_addr got[UDP_RESOLVE_MAX];
    int n = 0, i;
    if (max <= 0 || host == NULL || host[0] == '\0')
        return 0;
    if (udp_addr_parse(a, host, port) == 0)
        return 1;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, NULL, &hints, &res) != 0)
        return 0;
    for (ai = res; ai != NULL && n < UDP_RESOLVE_MAX; ai = ai->ai_next) {
        struct sockaddr_storage ss;
        memset(&ss, 0, sizeof ss);
        if (ai->ai_addr == NULL || (size_t)ai->ai_addrlen > sizeof ss)
            continue;
        memcpy(&ss, ai->ai_addr, (size_t)ai->ai_addrlen);
        if (from_sockaddr(&got[n], &ss) != 0 || (n == 1 && got[1].family == got[0].family))
            continue;
        got[n++].port = port;
    }
    freeaddrinfo(res);
    if (n == 2) {
        int first6 = !udp_has_route(4) && udp_has_route(6);
        if ((got[0].family == 6) != first6) {
            udp_addr x = got[0];
            got[0] = got[1];
            got[1] = x;
        }
    }
    for (i = 0; i < n && i < max; i++)
        a[i] = got[i];
    return i;
}

int udp_resolve(udp_addr *a, const char *host, uint16_t port)
{
    return udp_resolve_all(a, 1, host, port) == 1 ? 0 : -1;
}

void udp_addr_format(const udp_addr *a, char *out, size_t cap)
{
    char ip[64];
    uint8_t raw[16];
    if (cap == 0)
        return;
    memcpy(raw, a->ip, sizeof raw);
    if (a->family == 4 && inet_ntop(AF_INET, raw, ip, (sa_len_t)sizeof ip) != NULL)
        snprintf(out, cap, "%s:%u", ip, (unsigned)a->port);
    else if (a->family == 6 && inet_ntop(AF_INET6, raw, ip, (sa_len_t)sizeof ip) != NULL)
        snprintf(out, cap, "[%s]:%u", ip, (unsigned)a->port);
    else
        snprintf(out, cap, "?");
}

static void set_int_opt(sock_t fd, int level, int name, int v)
{
    (void)setsockopt(fd, level, name, (const char *)&v, (sa_len_t)sizeof v);
}

#ifdef _WIN32
static LPFN_WSARECVMSG recv_msg; /* one for the whole process, by way of any socket */
#endif

/* Datagrams on this socket come with the address they were sent to. */
static void ask_local(udp_sock *u)
{
#ifdef _WIN32
    GUID id = WSAID_WSARECVMSG;
    LPFN_WSARECVMSG fn = NULL;
    DWORD one = 1, got = 0;
    if (WSAIoctl(u->fd, SIO_GET_EXTENSION_FUNCTION_POINTER, &id, sizeof id, &fn, sizeof fn, &got, NULL, NULL) != 0 ||
        fn == NULL || setsockopt(u->fd, IPPROTO_IPV6, IPV6_PKTINFO, (const char *)&one, (sa_len_t)sizeof one) != 0)
        return;
    recv_msg = fn;
#else
    int one = 1;
    if (setsockopt(u->fd, IPPROTO_IPV6, IPV6_RECVPKTINFO, &one, (sa_len_t)sizeof one) != 0)
        return;
#endif
    u->feat |= UDP_FEAT_LOCAL;
}

/* A socket on "::" can be had: not without IPv6 in the kernel, nor in a
 * container that has only IPv4. */
static int have_any6(void)
{
    struct sockaddr_in6 s6;
    sock_t fd = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
    int ok;
    if (fd == SOCK_INVALID)
        return 0;
    memset(&s6, 0, sizeof s6);
    s6.sin6_family = AF_INET6;
    ok = bind(fd, (struct sockaddr *)&s6, (sa_len_t)sizeof s6) == 0;
    sock_close(fd);
    return ok;
}

#ifndef __linux__
/* Whether IPv4's half of a port is free. macOS gives out "::" for both
 * families while another program has 0.0.0.0, which then gets all of IPv4. */
static int v4_free(uint16_t port)
{
    struct sockaddr_in s4;
    sock_t fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    int ok;
    if (fd == SOCK_INVALID)
        return 1; /* no IPv4 here */
    memset(&s4, 0, sizeof s4);
    s4.sin_family = AF_INET;
    s4.sin_port = htons(port);
    ok = bind(fd, (struct sockaddr *)&s4, (sa_len_t)sizeof s4) == 0;
    sock_close(fd);
    return ok;
}
#endif

int udp_open(udp_sock *u, const char *host, uint16_t port, unsigned flags)
{
    udp_addr a;
    struct sockaddr_storage ss;
    sa_len_t sl;
    int any;
    if (host == NULL)
        host = "::";
    any = strcmp(host, "::") == 0;
    if (any && !(flags & UDP_V6ONLY) && !have_any6()) {
        host = "0.0.0.0";
        any = 0;
    }
    u->fd = SOCK_INVALID;
    u->v6 = 0;
    u->feat = 0;
    u->xdp = NULL;
    if (udp_addr_parse(&a, host, port) != 0) {
        log_error(TE(common_net_log_bad_bind_address), host);
        return -1;
    }
    /* "::ffff:a.b.c.d" parses as IPv4; anything with a colon binds IPv6. */
    u->v6 = strchr(host, ':') != NULL;
    u->fd = socket(u->v6 ? AF_INET6 : AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (u->fd == SOCK_INVALID) {
        log_error(TE(common_net_log_socket_failed), (int)sock_errno());
        return -1;
    }
    if (u->v6)
        set_int_opt(u->fd, IPPROTO_IPV6, IPV6_V6ONLY, (flags & UDP_V6ONLY) ? 1 : 0);
    if (flags & UDP_REUSEPORT) {
#ifdef SO_REUSEPORT
        set_int_opt(u->fd, SOL_SOCKET, SO_REUSEPORT, 1);
#else
        log_warn(TE(common_net_log_no_reuseport));
#endif
    }
    set_int_opt(u->fd, SOL_SOCKET, SO_RCVBUF, UDP_SOCKBUF);
    set_int_opt(u->fd, SOL_SOCKET, SO_SNDBUF, UDP_SOCKBUF);
    u->feat = 0;
#ifdef __linux__
    {
        /* Probe: setting a 0 segment size succeeds where UDP_SEGMENT exists
         * and changes nothing (each send gives its own size). */
        int zero = 0, one = 1;
        if (!(flags & UDP_NO_GSO) &&
            setsockopt(u->fd, SOL_UDP, UDP_SEGMENT, &zero, (sa_len_t)sizeof zero) == 0)
            u->feat |= UDP_FEAT_GSO;
        if ((flags & UDP_RECV_GRO) && setsockopt(u->fd, SOL_UDP, UDP_GRO_OPT, &one, (sa_len_t)sizeof one) == 0)
            u->feat |= UDP_FEAT_GRO;
    }
#endif
#ifdef _WIN32
    {
        /* Without this an ICMP port-unreachable for an earlier send makes the
         * next recvfrom fail with WSAECONNRESET. */
        BOOL off = FALSE;
        DWORD ret = 0;
        (void)WSAIoctl(u->fd, SIO_UDP_CONNRESET, &off, sizeof off, NULL, 0, &ret, NULL, NULL);
    }
#endif
    if (u->v6) {
        /* Bind the literal IPv6 text, mapped or not. */
        struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)&ss;
        memset(&ss, 0, sizeof ss);
        s6->sin6_family = AF_INET6;
        s6->sin6_port = htons(port);
        if (inet_pton(AF_INET6, host, &s6->sin6_addr) != 1) {
            udp_close(u);
            return -1;
        }
        sl = (sa_len_t)sizeof *s6;
    } else {
        sl = to_sockaddr(u, &a, &ss);
    }
#ifndef __linux__
    if (any && port != 0 && !(flags & (UDP_V6ONLY | UDP_REUSEPORT)) && !v4_free(port)) {
        log_error(TE(common_net_log_bind_failed), host, (unsigned)port, (int)sock_errno());
        udp_close(u);
        return -1;
    }
#endif
    if (any && (flags & UDP_ANSWER_FROM))
        ask_local(u);
    if (bind(u->fd, (struct sockaddr *)&ss, sl) != 0) {
        log_error(TE(common_net_log_bind_failed), host, (unsigned)port, (int)sock_errno());
        udp_close(u);
        return -1;
    }
    if (sock_set_nonblocking(u->fd) != 0) {
        udp_close(u);
        return -1;
    }
    return 0;
}

void udp_close(udp_sock *u)
{
    udp_xdp_detach(u);
    if (u->fd != SOCK_INVALID)
        sock_close(u->fd);
    u->fd = SOCK_INVALID;
}

uint16_t udp_local_port(const udp_sock *u)
{
    struct sockaddr_storage ss;
    sa_len_t sl = (sa_len_t)sizeof ss;
    udp_addr a;
    if (getsockname(u->fd, (struct sockaddr *)&ss, &sl) != 0 || from_sockaddr(&a, &ss) != 0)
        return 0;
    return a.port;
}

static int get_int_opt(sock_t fd, int level, int name)
{
    int v = 0;
    sa_len_t l = (sa_len_t)sizeof v;
    if (getsockopt(fd, level, name, (char *)&v, &l) != 0)
        return -1;
    return v;
}

/* One buffer: the normal option, then (Linux, privileged) the one that
 * ignores the system maximum. 1 if the kernel granted at least `want`. */
static int set_buf(sock_t fd, int name, int force_name, int want, int *got)
{
    int v;
    (void)force_name;
    set_int_opt(fd, SOL_SOCKET, name, want);
    v = get_int_opt(fd, SOL_SOCKET, name);
#ifdef __linux__
    /* Linux doubles the request for bookkeeping and caps it at [rw]mem_max. */
    if (v >= 0 && v < want) {
        set_int_opt(fd, SOL_SOCKET, force_name, want);
        v = get_int_opt(fd, SOL_SOCKET, name);
    }
#endif
    if (got != NULL)
        *got = v;
    return v >= want;
}

int udp_send_buffer(const udp_sock *u)
{
    int v = get_int_opt(u->fd, SOL_SOCKET, SO_SNDBUF);
#ifdef __linux__
    v = v > 0 ? v / 2 : v;
#endif
    return v;
}

int udp_set_buffers(udp_sock *u, int rcv, int snd, int *rcv_out, int *snd_out)
{
    int ok = 1;
#if defined(__linux__) && defined(SO_RCVBUFFORCE)
    const int rforce = SO_RCVBUFFORCE, sforce = SO_SNDBUFFORCE;
#else
    const int rforce = SO_RCVBUF, sforce = SO_SNDBUF;
#endif
    if (rcv > 0)
        ok &= set_buf(u->fd, SO_RCVBUF, rforce, rcv, rcv_out);
    else if (rcv_out != NULL)
        *rcv_out = get_int_opt(u->fd, SOL_SOCKET, SO_RCVBUF);
    if (snd > 0)
        ok &= set_buf(u->fd, SO_SNDBUF, sforce, snd, snd_out);
    else if (snd_out != NULL)
        *snd_out = get_int_opt(u->fd, SOL_SOCKET, SO_SNDBUF);
    return ok ? 0 : -1;
}

int udp_reuseport_balances(void)
{
#if defined(__linux__) && defined(SO_REUSEPORT)
    return 1;
#else
    return 0;
#endif
}

int udp_rx_queue(const udp_sock *u, size_t *queued, size_t *cap, uint64_t *drops)
{
#ifdef __linux__
    /* SO_MEMINFO (linux/sock_diag.h): [0] rmem_alloc, [1] rcvbuf, ...,
     * [8] drops (kernels from 4.15 on fill all nine). */
    uint32_t m[16];
    socklen_t len = (socklen_t)sizeof m;
    memset(m, 0, sizeof m);
    if (getsockopt(u->fd, SOL_SOCKET, 55 /* SO_MEMINFO */, m, &len) != 0 || len < 2u * sizeof m[0])
        return -1;
    *queued = m[0];
    *cap = m[1];
    *drops = len >= 9u * sizeof m[0] ? m[8] : 0;
    return 0;
#else
    (void)u;
    (void)queued;
    (void)cap;
    (void)drops;
    return -1;
#endif
}

int udp_set_busy_poll(udp_sock *u, unsigned usec)
{
#ifdef __linux__
    int v = (int)usec, one = 1;
    if (setsockopt(u->fd, SOL_SOCKET, SO_BUSY_POLL, &v, (sa_len_t)sizeof v) != 0)
        return -1;
    (void)setsockopt(u->fd, SOL_SOCKET, SO_PREFER_BUSY_POLL, &one, (sa_len_t)sizeof one);
    return 0;
#else
    (void)u;
    (void)usec;
    return -1;
#endif
}

/* Errors a datagram socket reports for an earlier datagram (ICMP) or for
 * one destination: drop that datagram and carry on. */
static int transient_error(int e)
{
#ifdef _WIN32
    return e == WSAECONNRESET || e == WSAENETRESET || e == WSAEMSGSIZE || e == WSAEHOSTUNREACH ||
           e == WSAENETUNREACH || e == WSAEADDRNOTAVAIL || e == WSAEACCES || e == WSAENOBUFS;
#else
    return e == ECONNREFUSED || e == ECONNRESET || e == EHOSTUNREACH || e == ENETUNREACH ||
           e == EMSGSIZE || e == EADDRNOTAVAIL || e == EACCES || e == EPERM || e == ENOBUFS ||
           e == ENETDOWN || e == EAFNOSUPPORT || e == EINVAL;
#endif
}

#ifndef _WIN32

/* Room for the control messages in use: an int's (offloads) and our address.
 * Aligned for cmsghdr, whose fields are at most size_t. */
typedef union {
    size_t align;
    char b[CMSG_SPACE(sizeof(int)) + CMSG_SPACE(sizeof(struct in6_pktinfo))];
} udp_cbuf;

/* What a received message's control data says: the GRO segment size, and
 * which of our addresses it was sent to; 0 if it does not. The headers are
 * walked by hand: musl's CMSG_NXTHDR converts a negative long to size_t,
 * which -Wsign-conversion refuses. */
static void read_ctl(const struct msghdr *h, size_t *seg, uint8_t *local)
{
    size_t off = 0, len = (size_t)h->msg_controllen;
    const char *base = (const char *)h->msg_control;
    *seg = 0;
    *local = 0;
    while (base != NULL && off < len && len - off >= sizeof(struct cmsghdr)) {
        struct cmsghdr c;
        size_t clen;
        memcpy(&c, base + off, sizeof c);
        clen = (size_t)c.cmsg_len;
        if (clen < CMSG_LEN(0) || clen > len - off)
            return;
#ifdef __linux__
        if (c.cmsg_level == SOL_UDP && c.cmsg_type == UDP_GRO_OPT && clen >= CMSG_LEN(sizeof(int))) {
            int v;
            memcpy(&v, base + off + CMSG_LEN(0), sizeof v);
            *seg = v > 0 ? (size_t)v : 0;
        }
#endif
        if (c.cmsg_level == IPPROTO_IPV6 && c.cmsg_type == IPV6_PKTINFO && clen >= CMSG_LEN(sizeof(struct in6_pktinfo))) {
            struct in6_pktinfo pi;
            memcpy(&pi, base + off + CMSG_LEN(0), sizeof pi);
            *local = note_local((const uint8_t *)&pi.ipi6_addr);
        }
        if (CMSG_SPACE(clen - CMSG_LEN(0)) > len - off)
            return;
        off += CMSG_SPACE(clen - CMSG_LEN(0));
    }
}

/* One more control message to send. */
static void add_ctl(struct msghdr *h, udp_cbuf *cb, int level, int type, const void *p, size_t n)
{
    size_t at = h->msg_control != NULL ? (size_t)h->msg_controllen : 0;
    struct cmsghdr c;
    if (at == 0)
        memset(cb, 0, sizeof *cb);
    memset(&c, 0, sizeof c);
    c.cmsg_level = level;
    c.cmsg_type = type;
    c.cmsg_len = (socklen_t)CMSG_LEN(n);
    memcpy(cb->b + at, &c, sizeof c);
    memcpy(cb->b + at + CMSG_LEN(0), p, n);
    h->msg_control = cb->b;
    h->msg_controllen = (socklen_t)(at + CMSG_SPACE(n));
}

static void add_local(const udp_sock *u, const udp_addr *to, struct msghdr *h, udp_cbuf *cb)
{
    struct in6_pktinfo pi;
    if (local_info(u, to, &pi))
        add_ctl(h, cb, IPPROTO_IPV6, IPV6_PKTINFO, &pi, sizeof pi);
}

#endif

#if defined(__linux__)

static int kernel_recv_batch(udp_sock *u, udp_msg *m, int n);

int udp_recv_batch(udp_sock *u, udp_msg *m, int n)
{
    int got = 0, k;
    if (n > UDP_BATCH)
        n = UDP_BATCH;
    if (n <= 0)
        return 0;
    if (u->xdp != NULL) {
        int kernel_too = 1;
        got = xdp_recv(u, m, n, &kernel_too);
        if (got >= n || !kernel_too)
            return got;
    }
    k = kernel_recv_batch(u, m + got, n - got);
    if (k < 0)
        return got > 0 ? got : -1;
    return got + k;
}

static int kernel_recv_batch(udp_sock *u, udp_msg *m, int n)
{
    struct mmsghdr mh[UDP_BATCH];
    struct iovec iov[UDP_BATCH];
    struct sockaddr_storage ss[UDP_BATCH];
    udp_cbuf cb[UDP_BATCH];
    int i, got, out = 0, ctl = (u->feat & (UDP_FEAT_GRO | UDP_FEAT_LOCAL)) != 0;
    if (n > UDP_BATCH)
        n = UDP_BATCH;
    if (n <= 0)
        return 0;
    memset(mh, 0, sizeof mh[0] * (size_t)n);
    for (i = 0; i < n; i++) {
        iov[i].iov_base = m[i].buf;
        iov[i].iov_len = m[i].cap;
        mh[i].msg_hdr.msg_name = &ss[i];
        mh[i].msg_hdr.msg_namelen = sizeof ss[i];
        mh[i].msg_hdr.msg_iov = &iov[i];
        mh[i].msg_hdr.msg_iovlen = 1;
        if (ctl) {
            mh[i].msg_hdr.msg_control = cb[i].b;
            mh[i].msg_hdr.msg_controllen = sizeof cb[i].b;
        }
    }
    for (;;) {
        got = recvmmsg(u->fd, mh, (unsigned)n, MSG_DONTWAIT, NULL);
        if (got >= 0)
            break;
        if (INTERRUPTED(errno))
            continue;
        if (WOULD_BLOCK(errno))
            return 0;
        if (transient_error(errno))
            return 0;
        return -1;
    }
    for (i = 0; i < got; i++) {
        uint8_t local = 0;
        size_t seg = 0;
        if (mh[i].msg_hdr.msg_flags & MSG_TRUNC)
            continue;
        if (from_sockaddr(&m[out].addr, &ss[i]) != 0)
            continue;
        if (out != i) {
            /* An earlier one was dropped: move the bytes down into the
             * next free slot (whose buffer may be smaller). */
            if (mh[i].msg_len > m[out].cap)
                continue;
            memmove(m[out].buf, m[i].buf, mh[i].msg_len);
        }
        m[out].len = mh[i].msg_len;
        if (ctl)
            read_ctl(&mh[i].msg_hdr, &seg, &local);
        m[out].seg = seg < m[out].len ? seg : 0;
        m[out].addr.local = local;
        out++;
    }
    return out;
}

/* Datagrams from m[i] on that can go as one GSO send: same address, the
 * same length except a shorter last one, at most UDP_GSO_MAX_SEGS and
 * 64 KiB, and no more than `left`. */
static int gso_run(const udp_msg *m, int i, int n, int left)
{
    int k = 1;
    size_t seg = m[i].len, total = m[i].len;
    while (i + k < n && k < left && k < UDP_GSO_MAX_SEGS && m[i + k - 1].len == seg && m[i + k].len <= seg &&
           m[i + k].len > 0 && total + m[i + k].len <= 65000u && m[i + k].addr.port == m[i].addr.port &&
           m[i + k].addr.family == m[i].addr.family && m[i + k].addr.local == m[i].addr.local &&
           memcmp(m[i + k].addr.ip, m[i].addr.ip, 16) == 0) {
        total += m[i + k].len;
        k++;
    }
    return k;
}

static int kernel_send_batch(udp_sock *u, const udp_msg *m, int n);

int udp_send_batch(udp_sock *u, const udp_msg *m, int n)
{
    int done = 0;
    if (u->xdp == NULL)
        return kernel_send_batch(u, m, n);
    while (done < n) {
        int blocked = 0, k = xdp_send(u, m + done, n - done, &blocked);
        done += k;
        if (blocked)
            return done;
        if (done < n) {
            /* m[done] needs the kernel path; send just that one, in order. */
            k = kernel_send_batch(u, m + done, 1);
            if (k <= 0)
                return done;
            done += k;
        }
    }
    return done;
}

static long send_plain(udp_sock *u, const udp_msg *m)
{
    struct sockaddr_storage ss;
    struct msghdr h;
    struct iovec iov;
    udp_cbuf cb;
    memset(&h, 0, sizeof h);
    iov.iov_base = m->buf;
    iov.iov_len = m->len;
    h.msg_name = &ss;
    h.msg_namelen = to_sockaddr(u, &m->addr, &ss);
    h.msg_iov = &iov;
    h.msg_iovlen = 1;
    add_local(u, &m->addr, &h, &cb);
    return (long)sendmsg(u->fd, &h, MSG_DONTWAIT | MSG_NOSIGNAL);
}

static int kernel_send_batch(udp_sock *u, const udp_msg *m, int n)
{
    struct mmsghdr mh[UDP_BATCH];
    struct iovec iov[UDP_BATCH];
    struct sockaddr_storage ss[UDP_BATCH];
    udp_cbuf cb[UDP_BATCH];
    int runs[UDP_BATCH];
    int done = 0;
    while (done < n) {
        int k = 0, i, used = 0, sent, gso = (u->feat & UDP_FEAT_GSO) != 0;
        /* Skip destinations this socket cannot reach. */
        while (done < n && to_sockaddr(u, &m[done].addr, &ss[0]) == 0)
            done++;
        /* Up to UDP_BATCH datagrams per call; with GSO a run of them
         * shares one message header. */
        for (i = done; i < n && used < UDP_BATCH;) {
            sa_len_t sl = to_sockaddr(u, &m[i].addr, &ss[k]);
            int r = 1, j;
            if (sl == 0)
                break;
            if (gso)
                r = gso_run(m, i, n, UDP_BATCH - used);
            memset(&mh[k], 0, sizeof mh[k]);
            for (j = 0; j < r; j++) {
                iov[used + j].iov_base = m[i + j].buf;
                iov[used + j].iov_len = m[i + j].len;
            }
            mh[k].msg_hdr.msg_name = &ss[k];
            mh[k].msg_hdr.msg_namelen = sl;
            mh[k].msg_hdr.msg_iov = &iov[used];
            mh[k].msg_hdr.msg_iovlen = (size_t)r;
            if (r > 1) {
                uint16_t segsz = (uint16_t)m[i].len;
                add_ctl(&mh[k].msg_hdr, &cb[k], SOL_UDP, UDP_SEGMENT, &segsz, sizeof segsz);
            }
            add_local(u, &m[i].addr, &mh[k].msg_hdr, &cb[k]);
            runs[k] = r;
            used += r;
            i += r;
            k++;
        }
        if (k == 0)
            continue;
        sent = sendmmsg(u->fd, mh, (unsigned)k, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (sent > 0) {
            for (i = 0; i < sent; i++)
                done += runs[i];
            continue;
        }
        if (sent < 0 && INTERRUPTED(errno))
            continue;
        if (sent < 0 && WOULD_BLOCK(errno))
            return done;
        if (sent < 0 && runs[0] > 1 && errno == EINVAL && m[done].addr.local != 0) {
            /* Either the kernel refuses the offload, or this host does not
             * have the address any more from which the peer expects the answer.
             * One datagram without the offload tells. */
            if (send_plain(u, &m[done]) < 0) {
                if (WOULD_BLOCK(errno))
                    return done;
                done += runs[0];
                continue;
            }
            done++;
            log_debug(TE(common_net_log_no_segmentation), EINVAL);
            u->feat &= ~UDP_FEAT_GSO;
            continue;
        }
        if (sent < 0 && runs[0] > 1 && (errno == EIO || errno == EINVAL || errno == ENOPROTOOPT ||
                                        errno == EOPNOTSUPP || errno == ENOTSUP)) {
            /* The kernel or device refuses segmentation offload (EIO: no
             * checksum offload on the route): send plainly from now on. */
            log_debug(TE(common_net_log_no_segmentation), errno);
            u->feat &= ~UDP_FEAT_GSO;
            continue;
        }
        /* sendmmsg failed on the first message: drop it and go on (a
         * datagram socket error belongs to one destination). */
        if (sent < 0 && !transient_error(errno))
            log_debug(TE(common_net_log_sendmmsg_failed), errno);
        done += runs[0];
    }
    return done;
}

int udp_send_many(udp_sock *u, const udp_msg *m, int n)
{
    struct mmsghdr mh[UDP_SEND_MANY];
    struct iovec iov[UDP_SEND_MANY];
    sa_any sa[UDP_SEND_MANY];
    udp_cbuf cb[UDP_SEND_MANY];
    int done = 0;
    if (u->xdp != NULL)
        return udp_send_batch(u, m, n);
    while (done < n) {
        int k, sent;
        for (k = 0; k < UDP_SEND_MANY && done + k < n; k++) {
            const udp_msg *x = &m[done + k];
            struct msghdr *h = &mh[k].msg_hdr;
            sa_len_t sl = put_sockaddr(u, &x->addr, &sa[k]);
            if (sl == 0)
                break; /* unreachable from this socket: skipped below */
            iov[k].iov_base = x->buf;
            iov[k].iov_len = x->len;
            memset(h, 0, sizeof *h);
            h->msg_name = &sa[k];
            h->msg_namelen = sl;
            h->msg_iov = &iov[k];
            h->msg_iovlen = 1;
            add_local(u, &x->addr, h, &cb[k]);
        }
        if (k == 0) {
            done++;
            continue;
        }
        sent = sendmmsg(u->fd, mh, (unsigned)k, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (sent > 0) {
            done += sent;
            continue;
        }
        if (sent < 0 && INTERRUPTED(errno))
            continue;
        if (sent < 0 && WOULD_BLOCK(errno))
            return done;
        /* The first one failed: drop it and go on. */
        if (sent < 0 && !transient_error(errno))
            log_debug(TE(common_net_log_sendmmsg_failed), errno);
        done++;
    }
    return done;
}

#else /* one system call per datagram */

#ifdef _WIN32
/* A control message is a WSACMSGHDR and its data, each filled up to a whole
 * number of pointers. (Windows' macros for it do not pass -Wsign-conversion.) */
#define CTL_UP(n) (((n) + sizeof(size_t) - 1u) & ~(sizeof(size_t) - 1u))
#define CTL_HEAD CTL_UP(sizeof(WSACMSGHDR))
typedef union {
    size_t align;
    char b[CTL_HEAD + CTL_UP(sizeof(struct in6_pktinfo)) + 64u];
} ctl_buf;

/* recvfrom, and which of our addresses it was sent to. */
static long recv_one(const udp_sock *u, udp_msg *m, struct sockaddr_storage *ss, sa_len_t *sl, uint8_t *local)
{
    ctl_buf cb;
    size_t at;
    WSABUF data;
    WSAMSG h;
    WSACMSGHDR c;
    DWORD got = 0;
    *local = 0;
    if ((u->feat & UDP_FEAT_LOCAL) == 0) /* too long fails with WSAEMSGSIZE, here as below */
        return recvfrom(u->fd, (char *)m->buf, (int)m->cap, 0, (struct sockaddr *)ss, sl);
    memset(&h, 0, sizeof h);
    data.buf = (char *)m->buf;
    data.len = (ULONG)m->cap;
    h.name = (struct sockaddr *)ss;
    h.namelen = *sl;
    h.lpBuffers = &data;
    h.dwBufferCount = 1;
    h.Control.buf = cb.b;
    h.Control.len = (ULONG)sizeof cb.b;
    if (recv_msg(u->fd, &h, &got, NULL, NULL) != 0)
        return -1;
    for (at = 0; at + CTL_HEAD <= h.Control.len; at += CTL_UP(c.cmsg_len)) {
        struct in6_pktinfo pi;
        memcpy(&c, cb.b + at, sizeof c);
        if (c.cmsg_len < CTL_HEAD || c.cmsg_len > h.Control.len - at)
            break;
        if (c.cmsg_level != IPPROTO_IPV6 || c.cmsg_type != IPV6_PKTINFO || c.cmsg_len < CTL_HEAD + sizeof pi)
            continue;
        memcpy(&pi, cb.b + at + CTL_HEAD, sizeof pi);
        *local = note_local((const uint8_t *)&pi.ipi6_addr);
    }
    return (long)got;
}

static long send_one(const udp_sock *u, const udp_msg *m, struct sockaddr_storage *ss, sa_len_t sl)
{
    ctl_buf cb;
    struct in6_pktinfo pi;
    WSABUF data;
    WSAMSG h;
    WSACMSGHDR c;
    DWORD sent = 0;
    if (!local_info(u, &m->addr, &pi))
        return sendto(u->fd, (const char *)m->buf, (int)m->len, 0, (struct sockaddr *)ss, sl);
    memset(&h, 0, sizeof h);
    memset(&cb, 0, sizeof cb);
    data.buf = (char *)m->buf;
    data.len = (ULONG)m->len;
    h.name = (struct sockaddr *)ss;
    h.namelen = sl;
    h.lpBuffers = &data;
    h.dwBufferCount = 1;
    h.Control.buf = cb.b;
    h.Control.len = (ULONG)(CTL_HEAD + CTL_UP(sizeof pi));
    memset(&c, 0, sizeof c);
    c.cmsg_level = IPPROTO_IPV6;
    c.cmsg_type = IPV6_PKTINFO;
    c.cmsg_len = CTL_HEAD + sizeof pi;
    memcpy(cb.b, &c, sizeof c);
    memcpy(cb.b + CTL_HEAD, &pi, sizeof pi);
    return WSASendMsg(u->fd, &h, 0, &sent, NULL, NULL) == 0 ? (long)sent : -1;
}
#else
/* recvfrom silently cuts a datagram longer than the buffer; recvmsg says so
 * (MSG_TRUNC): then the length is more than the buffer has room for. */
static long recv_one(const udp_sock *u, udp_msg *m, struct sockaddr_storage *ss, sa_len_t *sl, uint8_t *local)
{
    struct msghdr mh;
    struct iovec iov;
    udp_cbuf cb;
    size_t seg;
    long got;
    memset(&mh, 0, sizeof mh);
    iov.iov_base = m->buf;
    iov.iov_len = m->cap;
    mh.msg_name = ss;
    mh.msg_namelen = *sl;
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;
    if (u->feat & UDP_FEAT_LOCAL) {
        mh.msg_control = cb.b;
        mh.msg_controllen = sizeof cb.b;
    }
    got = (long)recvmsg(u->fd, &mh, 0);
    *local = 0;
    if (got >= 0 && (mh.msg_flags & MSG_TRUNC))
        return (long)m->cap + 1;
    if (got >= 0 && mh.msg_control != NULL)
        read_ctl(&mh, &seg, local);
    return got;
}

static long send_one(const udp_sock *u, const udp_msg *m, struct sockaddr_storage *ss, sa_len_t sl)
{
    struct msghdr mh;
    struct iovec iov;
    udp_cbuf cb;
    if (m->addr.local == 0)
        return (long)sendto(u->fd, m->buf, m->len, 0, (struct sockaddr *)ss, sl);
    memset(&mh, 0, sizeof mh);
    iov.iov_base = m->buf;
    iov.iov_len = m->len;
    mh.msg_name = ss;
    mh.msg_namelen = sl;
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;
    add_local(u, &m->addr, &mh, &cb);
    return (long)sendmsg(u->fd, &mh, 0);
}
#endif

int udp_recv_batch(udp_sock *u, udp_msg *m, int n)
{
    int out = 0, attempts = 0;
    if (n > UDP_BATCH)
        n = UDP_BATCH;
    while (out < n && attempts < 2 * UDP_BATCH) {
        struct sockaddr_storage ss;
        sa_len_t sl = (sa_len_t)sizeof ss;
        long got;
        uint8_t local;
        int e;
        attempts++;
        got = recv_one(u, &m[out], &ss, &sl, &local);
        if (got < 0) {
            e = (int)sock_errno();
            if (INTERRUPTED(e))
                continue;
            if (WOULD_BLOCK(e))
                break;
#ifdef _WIN32
            if (e == WSAEMSGSIZE) /* too long: truncated and dropped */
                continue;
#endif
            if (transient_error(e))
                continue;
            return out > 0 ? out : -1;
        }
        if ((size_t)got > m[out].cap || from_sockaddr(&m[out].addr, &ss) != 0)
            continue; /* the first: too long */
        m[out].addr.local = local;
        m[out].len = (size_t)got;
        m[out].seg = 0;
        out++;
    }
    return out;
}

int udp_send_batch(udp_sock *u, const udp_msg *m, int n)
{
    int done = 0;
    while (done < n) {
        struct sockaddr_storage ss;
        sa_len_t sl = to_sockaddr(u, &m[done].addr, &ss);
        long r;
        int e;
        if (sl == 0) {
            done++;
            continue;
        }
        r = send_one(u, &m[done], &ss, sl);
        if (r >= 0) {
            done++;
            continue;
        }
        e = (int)sock_errno();
        if (INTERRUPTED(e))
            continue;
        if (WOULD_BLOCK(e))
            return done;
        if (transient_error(e)) {
            done++;
            continue;
        }
        log_debug(TE(common_net_log_sendto_failed), e);
        done++;
    }
    return done;
}

int udp_send_many(udp_sock *u, const udp_msg *m, int n) { return udp_send_batch(u, m, n); }

#endif

#ifdef _WIN32
#define NTOP_LEN(n) (n)
#else
#define NTOP_LEN(n) ((socklen_t)(n))
#endif

int udp_guess_local_ip(char *out, size_t cap)
{
    static const uint8_t none[16];
    struct sockaddr_storage ss;
    udp_addr me;
    int f;
    for (f = 4; f <= 6; f += 2)
        if (way_out(f, &ss) == 0 && from_sockaddr(&me, &ss) == 0 && memcmp(me.ip, none, 16) != 0 &&
            inet_ntop(me.family == 6 ? AF_INET6 : AF_INET, me.ip, out, NTOP_LEN(cap)) != NULL)
            return 0;
    return -1;
}

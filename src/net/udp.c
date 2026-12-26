/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* recvmmsg, sendmmsg */
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* SO_REUSEPORT */
#endif

#include "net/udp.h"

#include <stdio.h>
#include <string.h>

#include "core/log.h"
#include "net/udp_xdp.h"
#include "text/common.h"

#ifdef _WIN32
#include <ws2tcpip.h>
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

int udp_resolve(udp_addr *a, const char *host, uint16_t port)
{
    struct addrinfo hints, *res = NULL, *ai;
    int rc = -1;
    if (udp_addr_parse(a, host, port) == 0)
        return 0;
    if (host == NULL || host[0] == '\0')
        return -1;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, NULL, &hints, &res) != 0)
        return -1;
    for (int pass = 0; pass < 2 && rc != 0; pass++) {
        for (ai = res; ai != NULL && rc != 0; ai = ai->ai_next) {
            memset(a, 0, sizeof *a);
            a->port = port;
            if (pass == 0 && ai->ai_family == AF_INET) {
                const struct sockaddr_in *sin = (const struct sockaddr_in *)(const void *)ai->ai_addr;
                memcpy(a->ip, &sin->sin_addr, 4);
                a->family = 4;
                rc = 0;
            } else if (pass == 1 && ai->ai_family == AF_INET6) {
                const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)(const void *)ai->ai_addr;
                memcpy(a->ip, &s6->sin6_addr, 16);
                a->family = 6;
                rc = 0;
            }
        }
    }
    freeaddrinfo(res);
    return rc;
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

int udp_open(udp_sock *u, const char *host, uint16_t port, unsigned flags)
{
    udp_addr a;
    struct sockaddr_storage ss;
    sa_len_t sl;
    if (host == NULL)
        host = "::";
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

#if defined(__linux__)

/* Room for one int-sized control message, aligned for cmsghdr (whose
 * fields are at most size_t). */
typedef union {
    size_t align;
    char b[CMSG_SPACE(sizeof(int))];
} udp_cbuf;

/* The GRO segment size in a received message's control data, 0 if none.
 * The headers are walked by hand: musl's CMSG_NXTHDR converts a negative
 * long to size_t, which -Wsign-conversion refuses. */
static size_t gro_seg(struct msghdr *h)
{
    size_t off = 0, len = (size_t)h->msg_controllen;
    const char *base = (const char *)h->msg_control;
    while (base != NULL && off < len && len - off >= sizeof(struct cmsghdr)) {
        struct cmsghdr c;
        size_t clen;
        memcpy(&c, base + off, sizeof c);
        clen = (size_t)c.cmsg_len;
        if (clen < CMSG_LEN(0) || clen > len - off)
            return 0;
        if (c.cmsg_level == SOL_UDP && c.cmsg_type == UDP_GRO_OPT && clen >= CMSG_LEN(sizeof(int))) {
            int v;
            memcpy(&v, base + off + CMSG_LEN(0), sizeof v);
            return v > 0 ? (size_t)v : 0;
        }
        if (CMSG_SPACE(clen - CMSG_LEN(0)) > len - off)
            return 0;
        off += CMSG_SPACE(clen - CMSG_LEN(0));
    }
    return 0;
}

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
    int i, got, out = 0, gro = (u->feat & UDP_FEAT_GRO) != 0;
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
        if (gro) {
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
        m[out].seg = gro ? gro_seg(&mh[i].msg_hdr) : 0;
        if (m[out].seg >= m[out].len)
            m[out].seg = 0;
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
           m[i + k].addr.family == m[i].addr.family && memcmp(m[i + k].addr.ip, m[i].addr.ip, 16) == 0) {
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
                struct cmsghdr *c;
                uint16_t segsz = (uint16_t)m[i].len;
                memset(cb[k].b, 0, sizeof cb[k].b);
                mh[k].msg_hdr.msg_control = cb[k].b;
                mh[k].msg_hdr.msg_controllen = CMSG_SPACE(sizeof segsz);
                c = CMSG_FIRSTHDR(&mh[k].msg_hdr);
                c->cmsg_level = SOL_UDP;
                c->cmsg_type = UDP_SEGMENT;
                c->cmsg_len = CMSG_LEN(sizeof segsz);
                memcpy(CMSG_DATA(c), &segsz, sizeof segsz);
            }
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

int udp_recv_batch(udp_sock *u, udp_msg *m, int n)
{
    int out = 0, attempts = 0;
    if (n > UDP_BATCH)
        n = UDP_BATCH;
    while (out < n && attempts < 2 * UDP_BATCH) {
        struct sockaddr_storage ss;
        sa_len_t sl = (sa_len_t)sizeof ss;
        long got;
        int e;
        attempts++;
#ifdef _WIN32
        /* too long fails with WSAEMSGSIZE (below) */
        got = recvfrom(u->fd, (char *)m[out].buf, (int)m[out].cap, 0, (struct sockaddr *)&ss, &sl);
#else
        {
            /* recvfrom silently cuts a datagram longer than the buffer;
             * recvmsg says so (MSG_TRUNC), and it is dropped. */
            struct msghdr mh;
            struct iovec iov;
            memset(&mh, 0, sizeof mh);
            iov.iov_base = m[out].buf;
            iov.iov_len = m[out].cap;
            mh.msg_name = &ss;
            mh.msg_namelen = sl;
            mh.msg_iov = &iov;
            mh.msg_iovlen = 1;
            got = (long)recvmsg(u->fd, &mh, 0);
            if (got >= 0 && (mh.msg_flags & MSG_TRUNC))
                continue;
        }
#endif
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
            continue;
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
#ifdef _WIN32
        r = sendto(u->fd, (const char *)m[done].buf, (int)m[done].len, 0, (struct sockaddr *)&ss, sl);
#else
        r = (long)sendto(u->fd, m[done].buf, m[done].len, 0, (struct sockaddr *)&ss, sl);
#endif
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
    /* Connecting a UDP socket sends nothing; it only picks the route, and
     * with it the address this host would use to reach the internet. */
    struct sockaddr_in to, me;
    sa_len_t ml = (sa_len_t)sizeof me;
    sock_t fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    int ok = -1;
    if (fd == SOCK_INVALID)
        return -1;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons(9);
    (void)inet_pton(AF_INET, "192.0.2.1", &to.sin_addr); /* TEST-NET-1: never answered */
    if (connect(fd, (struct sockaddr *)&to, (sa_len_t)sizeof to) == 0 &&
        getsockname(fd, (struct sockaddr *)&me, &ml) == 0 && me.sin_addr.s_addr != 0 &&
        inet_ntop(AF_INET, &me.sin_addr, out, NTOP_LEN(cap)) != NULL)
        ok = 0;
    sock_close(fd);
    return ok;
}

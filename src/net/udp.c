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
#include <sys/types.h>
#include <unistd.h>
#define sock_errno() errno
#define WOULD_BLOCK(e) ((e) == EAGAIN || (e) == EWOULDBLOCK)
#define INTERRUPTED(e) ((e) == EINTR)
typedef socklen_t sa_len_t;
#endif

#define UDP_SOCKBUF (4 * 1024 * 1024)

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

/* udp_addr -> sockaddr for this socket. Returns the length, 0 if the
 * socket cannot reach that family. */
static sa_len_t to_sockaddr(const udp_sock *u, const udp_addr *a, struct sockaddr_storage *ss)
{
    memset(ss, 0, sizeof *ss);
    if (!u->v6) {
        struct sockaddr_in *s4 = (struct sockaddr_in *)ss;
        if (a->family != 4)
            return 0;
        s4->sin_family = AF_INET;
        memcpy(&s4->sin_addr, a->ip, 4);
        s4->sin_port = htons(a->port);
        return (sa_len_t)sizeof *s4;
    } else {
        struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)ss;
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
    if (udp_addr_parse(&a, host, port) != 0) {
        log_error("udp: bad bind address %s", host);
        return -1;
    }
    /* "::ffff:a.b.c.d" parses as IPv4; anything with a colon binds IPv6. */
    u->v6 = strchr(host, ':') != NULL;
    u->fd = socket(u->v6 ? AF_INET6 : AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (u->fd == SOCK_INVALID) {
        log_error("udp: socket: error %d", (int)sock_errno());
        return -1;
    }
    if (u->v6)
        set_int_opt(u->fd, IPPROTO_IPV6, IPV6_V6ONLY, (flags & UDP_V6ONLY) ? 1 : 0);
    if (flags & UDP_REUSEPORT) {
#ifdef SO_REUSEPORT
        set_int_opt(u->fd, SOL_SOCKET, SO_REUSEPORT, 1);
#else
        log_warn("udp: SO_REUSEPORT is not available on this platform");
#endif
    }
    set_int_opt(u->fd, SOL_SOCKET, SO_RCVBUF, UDP_SOCKBUF);
    set_int_opt(u->fd, SOL_SOCKET, SO_SNDBUF, UDP_SOCKBUF);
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
        log_error("udp: bind %s port %u: error %d", host, (unsigned)port, (int)sock_errno());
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

int udp_recv_batch(udp_sock *u, udp_msg *m, int n)
{
    struct mmsghdr mh[UDP_BATCH];
    struct iovec iov[UDP_BATCH];
    struct sockaddr_storage ss[UDP_BATCH];
    int i, got, out = 0;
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
        out++;
    }
    return out;
}

int udp_send_batch(udp_sock *u, const udp_msg *m, int n)
{
    struct mmsghdr mh[UDP_BATCH];
    struct iovec iov[UDP_BATCH];
    struct sockaddr_storage ss[UDP_BATCH];
    int done = 0;
    while (done < n) {
        int k = 0, i, sent;
        /* Skip destinations this socket cannot reach. */
        while (done < n && to_sockaddr(u, &m[done].addr, &ss[0]) == 0)
            done++;
        for (i = done; i < n && k < UDP_BATCH; i++) {
            sa_len_t sl = to_sockaddr(u, &m[i].addr, &ss[k]);
            if (sl == 0)
                break;
            memset(&mh[k], 0, sizeof mh[k]);
            iov[k].iov_base = m[i].buf;
            iov[k].iov_len = m[i].len;
            mh[k].msg_hdr.msg_name = &ss[k];
            mh[k].msg_hdr.msg_namelen = sl;
            mh[k].msg_hdr.msg_iov = &iov[k];
            mh[k].msg_hdr.msg_iovlen = 1;
            k++;
        }
        if (k == 0)
            continue;
        sent = sendmmsg(u->fd, mh, (unsigned)k, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (sent > 0) {
            done += sent;
            continue;
        }
        if (sent < 0 && INTERRUPTED(errno))
            continue;
        if (sent < 0 && WOULD_BLOCK(errno))
            return done;
        /* sendmmsg failed on the first datagram: drop it and go on (a
         * datagram socket error belongs to one destination). */
        if (sent < 0 && !transient_error(errno))
            log_debug("udp: sendmmsg: error %d", errno);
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
        log_debug("udp: sendto: error %d", e);
        done++;
    }
    return done;
}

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

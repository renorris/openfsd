/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "net/loop_impl.h"

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* accept4 */
#endif

#include "net/sock.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/slice.h"
#include "text/common.h"

#ifdef _WIN32
#include <ws2tcpip.h>
#define sock_errno() WSAGetLastError()
#define WOULD_BLOCK(e) ((e) == WSAEWOULDBLOCK)
#define INTERRUPTED(e) ((e) == WSAEINTR)
#define ADDRLEN(n) ((int)(n))
#define NTOPLEN(n) ((size_t)(n))
#define FIONBIO_L ((long)FIONBIO)
#else
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#define sock_errno() errno
#define WOULD_BLOCK(e) ((e) == EAGAIN || (e) == EWOULDBLOCK)
#define INTERRUPTED(e) ((e) == EINTR)
#define ADDRLEN(n) ((socklen_t)(n))
#define NTOPLEN(n) ((socklen_t)(n))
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

/* Linux: never raise SIGPIPE from send(), even if the process-wide SIG_IGN
 * set by sock_global_init was undone. BSD/macOS use SO_NOSIGPIPE instead. */
#ifdef MSG_NOSIGNAL
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0
#endif

static void no_sigpipe(sock_t s)
{
#ifdef SO_NOSIGPIPE
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, (const char *)&on, sizeof on);
#else
    (void)s;
#endif
}

#ifndef _WIN32
/* A descriptor held in reserve. When accept() fails for lack of descriptors
 * the pending connection stays queued and the listener stays readable, so a
 * level-triggered loop would spin at 100% CPU (and starve the other
 * listener). Releasing the spare lets us accept and drop that connection.
 * Only the loop thread calls sock_accept. */
static int spare_fd = -1;

static void spare_open(void)
{
    if (spare_fd < 0)
        spare_fd = open("/dev/null", O_RDONLY);
}

/* Raise the soft descriptor limit to the hard one (as Go does at startup).
 * macOS poll() refuses more than OPEN_MAX descriptors, so the poll loop
 * stops there; kqueue has no such limit, but macOS may still refuse a
 * soft limit above OPEN_MAX, in which case that is what we get. */
static void raise_fd_limit(void)
{
    struct rlimit rl;
    rlim_t want, had;
    if (getrlimit(RLIMIT_NOFILE, &rl) != 0)
        return;
    had = rl.rlim_cur;
    want = rl.rlim_max;
#if defined(__APPLE__) && defined(OPEN_MAX) && defined(LOOP_POLL)
    if (want == RLIM_INFINITY || want > (rlim_t)OPEN_MAX)
        want = (rlim_t)OPEN_MAX;
#endif
    if (want == RLIM_INFINITY || want > (rlim_t)1048576)
        want = (rlim_t)1048576;
    if (want <= had)
        return;
    rl.rlim_cur = want;
    if (setrlimit(RLIMIT_NOFILE, &rl) == 0)
        return;
#if defined(__APPLE__) && defined(OPEN_MAX)
    if (had < (rlim_t)OPEN_MAX && want > (rlim_t)OPEN_MAX) {
        rl.rlim_cur = (rlim_t)OPEN_MAX;
        if (setrlimit(RLIMIT_NOFILE, &rl) == 0)
            return;
    }
#endif
    log_debug(TE(common_net_log_descriptor_limit));
}
#endif

int sock_global_init(void)
{
#ifdef _WIN32
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0 ? 0 : -1;
#else
    signal(SIGPIPE, SIG_IGN);
    raise_fd_limit();
    spare_open();
    return 0;
#endif
}

void sock_global_cleanup(void)
{
#ifdef _WIN32
    WSACleanup();
#else
    if (spare_fd >= 0) {
        close(spare_fd);
        spare_fd = -1;
    }
#endif
}

size_t sock_fd_limit(void)
{
#ifdef _WIN32
    return 0;
#else
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) != 0 || rl.rlim_cur == RLIM_INFINITY)
        return 0;
    return rl.rlim_cur > (rlim_t)((size_t)-1) ? 0 : (size_t)rl.rlim_cur;
#endif
}

int sock_set_nonblocking(sock_t s)
{
#ifdef _WIN32
    u_long on = 1;
    return ioctlsocket(s, FIONBIO_L, &on) == 0 ? 0 : -1;
#else
    int fl = fcntl(s, F_GETFL, 0);
    return fl >= 0 && fcntl(s, F_SETFL, fl | O_NONBLOCK) == 0 ? 0 : -1;
#endif
}

void sock_close(sock_t s)
{
    if (s == SOCK_INVALID)
        return;
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}

/* Split "host:port" / ":port" / "[v6]:port". host is "" for wildcard. The
 * port must be decimal 0..65535: no service names, signs or spaces. A bare
 * IPv6 host must be bracketed ("fe80::1:80" is ambiguous). */
static int split_addr(const char *addr, char *host, size_t hostlen, char *port, size_t portlen)
{
    const char *colon;
    size_t hl, i;
    int pn;
    if (addr == NULL)
        return -1;
    if (addr[0] == '[') {
        const char *rb = strchr(addr, ']');
        if (rb == NULL || rb[1] != ':')
            return -1;
        hl = (size_t)(rb - addr - 1);
        if (hl == 0 || hl >= hostlen)
            return -1;
        memcpy(host, addr + 1, hl);
        host[hl] = '\0';
        colon = rb + 1;
    } else {
        colon = strrchr(addr, ':');
        if (colon == NULL)
            return -1;
        hl = (size_t)(colon - addr);
        if (hl >= hostlen || memchr(addr, ':', hl) != NULL)
            return -1;
        memcpy(host, addr, hl);
        host[hl] = '\0';
    }
    hl = strlen(colon + 1);
    if (hl == 0 || hl >= portlen)
        return -1;
    for (i = 0; i < hl; i++)
        if (colon[1 + i] < '0' || colon[1 + i] > '9')
            return -1;
    if (slice_to_int(slice_make(colon + 1, hl), 0, 65535, &pn) != 0)
        return -1;
    memcpy(port, colon + 1, hl + 1u);
    return 0;
}

#ifndef __linux__
/* Whether IPv4's half of a port is free. macOS gives out "[::]" for both
 * families while another program has 0.0.0.0, which then gets all of IPv4. */
static int v4_free(const char *port)
{
    struct sockaddr_in sa;
    sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int p, on = 1, ok;
    if (s == SOCK_INVALID || slice_to_int(slice_cstr(port), 0, 65535, &p) != 0)
        p = 0;
#ifndef _WIN32
    if (s != SOCK_INVALID)
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&on, sizeof on);
#else
    (void)on;
#endif
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)p);
    ok = s == SOCK_INVALID || p == 0 || bind(s, (struct sockaddr *)&sa, sizeof sa) == 0;
    if (s != SOCK_INVALID)
        sock_close(s);
    return ok;
}
#endif

/* host: not empty. */
static sock_t listen_on(const char *host, const char *port, int backlog)
{
    struct addrinfo hints, *res = NULL, *ai;
    sock_t s = SOCK_INVALID;
#ifndef __linux__
    if (strcmp(host, "::") == 0 && !v4_free(port))
        return SOCK_INVALID;
#endif
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
#ifdef AI_NUMERICSERV
    hints.ai_flags |= AI_NUMERICSERV;
#endif
    if (getaddrinfo(host, port, &hints, &res) != 0)
        return SOCK_INVALID;
    for (ai = res; ai != NULL; ai = ai->ai_next) {
        int on = 1;
        s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == SOCK_INVALID)
            continue;
#ifdef _WIN32
        /* No SO_REUSEADDR on Windows: there it lets another socket bind the
         * very port we listen on and steal connections. Windows rebinds over
         * TIME_WAIT by default, and its default socket security already keeps
         * other accounts off the port (SO_EXCLUSIVEADDRUSE would also block
         * restarts while old connections linger). Same choice as Go. */
        (void)on;
#else
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&on, sizeof on);
#endif
        if (ai->ai_family == AF_INET6 && strcmp(host, "::") == 0) {
            /* "[::]" means both families on every OS (Windows defaults to
             * IPv6 only, Linux follows a sysctl). */
            int off = 0;
            setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&off, sizeof off);
        }
        if (bind(s, ai->ai_addr, ADDRLEN(ai->ai_addrlen)) == 0 && listen(s, backlog) == 0 &&
            sock_set_nonblocking(s) == 0)
            break;
        sock_close(s);
        s = SOCK_INVALID;
    }
    freeaddrinfo(res);
    return s;
}

sock_t sock_listen(const char *addr, int backlog, int *bound_port)
{
    char host[256], port[16];
    sock_t s;
    if (split_addr(addr, host, sizeof host, port, sizeof port) != 0)
        return SOCK_INVALID;
    if (host[0]) {
        s = listen_on(host, port, backlog);
    } else { /* ":8000": every address there is, and only IPv4's on a host without IPv6 */
        s = listen_on("::", port, backlog);
        if (s == SOCK_INVALID)
            s = listen_on("0.0.0.0", port, backlog);
    }
    if (s != SOCK_INVALID && bound_port != NULL) {
        struct sockaddr_storage ss;
        socklen_t sl = sizeof ss;
        *bound_port = 0;
        if (getsockname(s, (struct sockaddr *)&ss, &sl) == 0) {
            if (ss.ss_family == AF_INET)
                *bound_port = ntohs(((struct sockaddr_in *)&ss)->sin_port);
            else if (ss.ss_family == AF_INET6)
                *bound_port = ntohs(((struct sockaddr_in6 *)&ss)->sin6_port);
        }
    }
    return s;
}

static int is_v4_mapped(const unsigned char *a)
{
    static const unsigned char prefix[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    return memcmp(a, prefix, sizeof prefix) == 0;
}

#ifndef _WIN32
/* Out of descriptors: accept the head of the queue on the spare descriptor
 * and drop it, so the listener is not readable forever. */
static void drop_one(sock_t listener)
{
    static unsigned long dropped;
    int c;
    if (spare_fd < 0)
        return;
    close(spare_fd);
    spare_fd = -1;
    c = accept(listener, NULL, NULL);
    if (c >= 0)
        close(c);
    spare_open();
    if (dropped++ % 1000u == 0)
        log_warn(TE(common_net_log_out_of_descriptors), dropped);
}
#endif

static void (*test_peers)(char *, size_t);

void sock_test_peers(void (*as)(char *, size_t)) { test_peers = as; }

sock_t sock_accept(sock_t listener, char *peer_ip, size_t peer_ip_len)
{
    struct sockaddr_storage ss;
    socklen_t sl;
    sock_t c;
    int on = 1;
    for (;;) {
        sl = sizeof ss;
#if defined(__linux__)
        /* Non-blocking from birth: no fcntl round trips per connection. */
        c = accept4(listener, (struct sockaddr *)&ss, &sl, SOCK_NONBLOCK | SOCK_CLOEXEC);
#else
        c = accept(listener, (struct sockaddr *)&ss, &sl);
#endif
        if (c != SOCK_INVALID || !INTERRUPTED(sock_errno()))
            break;
    }
    if (c == SOCK_INVALID) {
#ifndef _WIN32
        if (errno == EMFILE || errno == ENFILE)
            drop_one(listener);
#endif
        return SOCK_INVALID;
    }
#if !defined(__linux__)
    if (sock_set_nonblocking(c) != 0) {
        sock_close(c);
        return SOCK_INVALID;
    }
#endif
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof on);
    no_sigpipe(c);
    if (peer_ip != NULL && peer_ip_len > 0) {
        peer_ip[0] = '\0';
        if (ss.ss_family == AF_INET) {
            inet_ntop(AF_INET, &((struct sockaddr_in *)&ss)->sin_addr, peer_ip, NTOPLEN(peer_ip_len));
        } else if (ss.ss_family == AF_INET6) {
            const unsigned char *a = (const unsigned char *)&((struct sockaddr_in6 *)&ss)->sin6_addr;
            /* A dual-stack listener sees IPv4 clients as ::ffff:a.b.c.d. Report
             * them as IPv4 so per-address limits and proxy matching agree. */
            if (is_v4_mapped(a))
                inet_ntop(AF_INET, a + 12, peer_ip, NTOPLEN(peer_ip_len));
            else
                inet_ntop(AF_INET6, a, peer_ip, NTOPLEN(peer_ip_len));
        }
        if (test_peers != NULL)
            test_peers(peer_ip, peer_ip_len);
    }
    return c;
}

static int to_itself(const char *ip) { return strncmp(ip, "127.", 4) == 0 || strcmp(ip, "::1") == 0; }

int sock_ip_same(const char *a, const char *b)
{
    unsigned char x[16], y[16];
    if (strcmp(a, b) == 0 || (to_itself(a) && to_itself(b)))
        return 1;
    return inet_pton(AF_INET6, a, x) == 1 && inet_pton(AF_INET6, b, y) == 1 && memcmp(x, y, sizeof x) == 0;
}

int sock_ip_bytes(const char *ip, unsigned char out[16])
{
    static const unsigned char mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    if (strchr(ip, ':') == NULL)
        return inet_pton(AF_INET, ip, out) == 1 ? 4 : 0;
    if (inet_pton(AF_INET6, ip, out) != 1)
        return 0;
    if (memcmp(out, mapped, sizeof mapped) != 0)
        return 6;
    memmove(out, out + 12, 4);
    return 4;
}

int sock_ip_net(const char *ip, uint64_t *net)
{
    unsigned char a[16];
    int i, family = sock_ip_bytes(ip, a);
    *net = 0;
    if (family == 0)
        return -1;
    if (family == 6) {
        for (i = 0; i < 8; i++)
            *net = *net << 8 | a[i];
        return 1;
    }
    *net = 0xffff; /* no network of IPv6 is 0:ffff:: */
    for (i = 0; i < 4; i++)
        *net = *net << 8 | a[i];
    return 0;
}

void sock_ip_group(const char *ip, char *out, size_t out_len)
{
    unsigned char a[16];
    size_t n;
    if (out_len == 0)
        return;
    if (strchr(ip, ':') != NULL && inet_pton(AF_INET6, ip, a) == 1) {
        static const unsigned char mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        char tmp[64];
        if (memcmp(a, mapped, sizeof mapped) == 0) {
            /* IPv4-mapped: the IPv4 address itself, not a shared /64. */
            if (inet_ntop(AF_INET, a + 12, tmp, NTOPLEN(sizeof tmp)) != NULL && strlen(tmp) < out_len) {
                memcpy(out, tmp, strlen(tmp) + 1);
                return;
            }
        }
        memset(a + 8, 0, 8);
        if (inet_ntop(AF_INET6, a, tmp, NTOPLEN(sizeof tmp)) != NULL) {
            n = strlen(tmp);
            if (n + 4 < out_len) {
                memcpy(out, tmp, n);
                memcpy(out + n, "/64", 4);
                return;
            }
        }
    }
    n = strlen(ip);
    if (n >= out_len)
        n = out_len - 1;
    memcpy(out, ip, n);
    out[n] = '\0';
}

sock_t sock_connect_loopback(int port)
{
    struct sockaddr_in sa;
    sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == SOCK_INVALID)
        return SOCK_INVALID;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    sa.sin_addr.s_addr = htonl(0x7f000001u); /* 127.0.0.1 */
    if (connect(s, (struct sockaddr *)&sa, sizeof sa) != 0) {
        sock_close(s);
        return SOCK_INVALID;
    }
    {
        /* Small writes must not wait for delayed ACKs (wakeups, tests). */
        int on = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof on);
    }
    no_sigpipe(s);
    return s;
}

long sock_recv(sock_t s, void *buf, size_t n)
{
    for (;;) {
#ifdef _WIN32
        int r = recv(s, buf, n > 0x7fffffff ? 0x7fffffff : (int)n, 0);
#else
        ssize_t r = recv(s, buf, n, 0);
#endif
        if (r > 0)
            return (long)r;
        if (r == 0)
            return 0;
        if (INTERRUPTED(sock_errno()))
            continue;
        return WOULD_BLOCK(sock_errno()) ? -1 : -2;
    }
}

long sock_send(sock_t s, const void *buf, size_t n)
{
    for (;;) {
#ifdef _WIN32
        int r = send(s, buf, n > 0x7fffffff ? 0x7fffffff : (int)n, 0);
#else
        ssize_t r = send(s, buf, n, SEND_FLAGS);
#endif
        if (r >= 0)
            return (long)r;
        if (INTERRUPTED(sock_errno()))
            continue;
        return WOULD_BLOCK(sock_errno()) ? -1 : -2;
    }
}

int sock_pair(sock_t out[2])
{
#ifdef _WIN32
    /* Winsock has no socketpair: connect through a loopback listener. Another
     * local process can connect to that port before we do, so accept only
     * the connection whose peer is our own client socket; anything else is
     * closed. */
    int port = 0, tries;
    sock_t l = sock_listen("127.0.0.1:0", 8, &port), a, b = SOCK_INVALID;
    struct sockaddr_in want;
    int wl = (int)sizeof want;
    u_long off = 0;
    if (l == SOCK_INVALID)
        return -1;
    ioctlsocket(l, FIONBIO_L, &off);
    a = sock_connect_loopback(port);
    if (a != SOCK_INVALID && getsockname(a, (struct sockaddr *)&want, &wl) == 0) {
        for (tries = 0; tries < 16; tries++) {
            struct sockaddr_in got;
            int gl = (int)sizeof got;
            b = accept(l, (struct sockaddr *)&got, &gl);
            if (b == SOCK_INVALID)
                break;
            if (gl == (int)sizeof got && got.sin_family == AF_INET && got.sin_port == want.sin_port &&
                got.sin_addr.s_addr == want.sin_addr.s_addr)
                break;
            closesocket(b);
            b = SOCK_INVALID;
        }
    }
    sock_close(l);
    if (a == SOCK_INVALID || b == SOCK_INVALID) {
        sock_close(a);
        sock_close(b);
        return -1;
    }
    sock_set_nonblocking(a);
    sock_set_nonblocking(b);
    out[0] = a;
    out[1] = b;
    return 0;
#else
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0)
        return -1;
    sock_set_nonblocking(fds[0]);
    sock_set_nonblocking(fds[1]);
    no_sigpipe(fds[0]);
    no_sigpipe(fds[1]);
    out[0] = fds[0];
    out[1] = fds[1];
    return 0;
#endif
}

void sock_abort(sock_t s)
{
    struct linger lg;
    memset(&lg, 0, sizeof lg);
    lg.l_onoff = 1;
    lg.l_linger = 0;
    setsockopt(s, SOL_SOCKET, SO_LINGER, (const char *)&lg, sizeof lg);
    sock_close(s);
}

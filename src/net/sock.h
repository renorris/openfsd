/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Portable non-blocking TCP sockets (POSIX sockets or Winsock 2). */
#ifndef OPENFSD_NET_SOCK_H
#define OPENFSD_NET_SOCK_H

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#include <winsock2.h>
typedef SOCKET sock_t;
#define SOCK_INVALID INVALID_SOCKET
#else
typedef int sock_t;
#define SOCK_INVALID (-1)
#endif

/* Process-wide setup (WSAStartup; ignore SIGPIPE; raise the soft fd limit to
 * the hard one; keep a spare fd for EMFILE). Call once before use. */
int sock_global_init(void);
void sock_global_cleanup(void);
/* Soft limit on open descriptors, or 0 if there is none (Windows). */
size_t sock_fd_limit(void);

/* Listen on "host:port", ":port" or "[v6]:port" (port: decimal 0..65535).
 * ":port" is IPv4 only; "[::]:port" is dual-stack. Non-blocking; SO_REUSEADDR
 * on POSIX only (on Windows it would let another socket share the port).
 * Writes the bound port to *bound_port if non-NULL (useful with port 0). */
sock_t sock_listen(const char *addr, int backlog, int *bound_port);
/* Accept one connection (non-blocking). SOCK_INVALID when none is pending.
 * IPv4-mapped IPv6 peers are reported in dotted IPv4 form. When the process
 * is out of descriptors, the pending connection is accepted and dropped so
 * the listener does not stay readable forever. */
sock_t sock_accept(sock_t listener, char *peer_ip, size_t peer_ip_len);
/* For tests, which can only connect from this computer: changes the address that
 * sock_accept tells. NULL: nothing does. */
void sock_test_peers(void (*as)(char *peer_ip, size_t peer_ip_len));
/* Key for per-address accounting: an IPv4 address as is, an IPv6 address
 * truncated to its /64 (one subscriber usually holds a whole /64). */
void sock_ip_group(const char *ip, char *out, size_t out_len);
/* Whether two addresses, as text, are the same one, however they are spelled.
 * All addresses of this computer to itself (127.x, ::1) are: a program that
 * connects to "localhost" may come from either. */
int sock_ip_same(const char *a, const char *b);
/* The bytes of an address given as text: 4 (IPv4, also when mapped into IPv6; 4
 * bytes) or 6 (IPv6; 16 bytes); 0 if it is neither. */
int sock_ip_bytes(const char *ip, unsigned char out[16]);
/* The same as a number: 0 for IPv4, 1 for IPv6. -1 if ip is no address; then
 * *net is 0. */
int sock_ip_net(const char *ip, uint64_t *net);
#define SOCK_NET_48(net) ((net) & ~(uint64_t)0xffff) /* of an IPv6 one: the /48 that it is in */
/* Connect to 127.0.0.1:port (blocking). Used by tests and the Windows wakeup pair. */
sock_t sock_connect_loopback(int port);

/* >0 bytes; 0 = peer closed; -1 = would block; -2 = error. */
long sock_recv(sock_t s, void *buf, size_t n);
/* >=0 bytes written (may be partial); -1 = would block; -2 = error. */
long sock_send(sock_t s, const void *buf, size_t n);

int sock_set_nonblocking(sock_t s);
void sock_close(sock_t s);
/* Close with an RST instead of a FIN (SO_LINGER 0). For tests. */
void sock_abort(sock_t s);

/* A connected pair for waking the loop from other threads. */
int sock_pair(sock_t out[2]);

#endif

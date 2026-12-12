/* Non-blocking UDP sockets for the v2 transport: IPv4 and IPv6 (dual-stack
 * when bound to "::"), batched receive and send (recvmmsg/sendmmsg on Linux,
 * one recvfrom/sendto per datagram elsewhere), optional SO_REUSEPORT.
 *
 * Addresses are plain values (udp_addr). IPv4-mapped IPv6 sources are
 * reported as IPv4, and IPv4 destinations are mapped when the socket is
 * IPv6, so callers never see the difference.
 *
 * Register the socket with the loop like any other (loop_add with
 * LOOP_READ). Only the loop thread uses a udp_sock, except that v2 snapshot
 * builders call udp_send_batch on it inside a fork-join (AGENTS.md), while
 * the loop thread waits for them.
 */
#ifndef OPENFSD_NET_UDP_H
#define OPENFSD_NET_UDP_H

#include <stddef.h>
#include <stdint.h>

#include "net/sock.h"

typedef struct {
    uint8_t family; /* 4 or 6 */
    uint8_t ip[16]; /* IPv4 in the first 4 bytes, rest zero */
    uint16_t port;
} udp_addr;

typedef struct {
    sock_t fd;
    int v6; /* bound to an IPv6 address (dual-stack for "::") */
} udp_sock;

#define UDP_REUSEPORT 1u /* SO_REUSEPORT (Linux/BSD): several sockets share the port */
#define UDP_V6ONLY 2u    /* IPv6 socket without IPv4-mapped traffic */

#define UDP_BATCH 32 /* most datagrams one call moves */

/* One datagram for a batch call. For receive, buf/cap are the caller's
 * buffer and len/addr are filled in; for send, buf/len/addr are read. */
typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t len;
    udp_addr addr;
} udp_msg;

/* Bind host ("0.0.0.0", "::", "127.0.0.1", NULL = "::") and port (0 = any).
 * Sets large socket buffers (best effort). 0 ok, -1 error (logged). */
int udp_open(udp_sock *u, const char *host, uint16_t port, unsigned flags);
void udp_close(udp_sock *u);
/* Bound port, 0 on error. */
uint16_t udp_local_port(const udp_sock *u);

/* Receive up to n (<= UDP_BATCH) datagrams. Returns how many (0 if none is
 * waiting), or -1 on a socket error. Datagrams longer than cap are dropped. */
int udp_recv_batch(udp_sock *u, udp_msg *m, int n);
/* Send m[0..n). Returns how many were consumed: sent, or dropped because
 * the destination is unusable (wrong family, ICMP errors). Stops early only
 * when the socket buffer is full; send the rest when the socket is writable. */
int udp_send_batch(udp_sock *u, const udp_msg *m, int n);

/* "1.2.3.4" or "::1" plus a port into an address. 0 ok, -1 bad text. */
int udp_addr_parse(udp_addr *a, const char *ip, uint16_t port);
/* The IPv4 address this host would use to reach the internet (no packet is
 * sent), as text. 0 ok, -1 none (no route). */
int udp_guess_local_ip(char *out, size_t cap);
/* An address literal, or a host name looked up with the system resolver
 * (blocking: at startup or on a worker thread). IPv4 first. 0 ok, -1 none. */
int udp_resolve(udp_addr *a, const char *host, uint16_t port);
/* "1.2.3.4:5" or "[::1]:5" for logs. */
void udp_addr_format(const udp_addr *a, char *out, size_t cap);

#endif

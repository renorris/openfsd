/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Non-blocking UDP sockets for the v2 transport: IPv4 and IPv6 (dual-stack
 * when bound to "::"), batched receive and send (recvmmsg/sendmmsg on Linux,
 * one recvfrom/sendto per datagram elsewhere), optional SO_REUSEPORT.
 *
 * Linux offloads, each used only when the kernel accepts it (otherwise the
 * socket quietly works without):
 *  - GSO (UDP_SEGMENT), on by default: udp_send_batch sends a run of
 *    consecutive datagrams to one address, all the same length except a
 *    shorter last one, as one super-datagram the kernel (or the NIC)
 *    splits. Callers need do nothing but keep such runs together.
 *  - GRO (UDP_GRO), only with the UDP_RECV_GRO flag: the kernel may hand over
 *    several datagrams of one flow as one buffer (udp_msg.seg says how to
 *    split it), so the caller must pass buffers of UDP_GRO_BUF bytes.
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
    uint8_t local;  /* which of our own addresses they wrote to, and so have to get answers from: a
                       number that udp.c gave it, 0 unknown (UDP_ANSWER_FROM). No part of who they are */
    uint16_t port;
} udp_addr;

typedef struct {
    sock_t fd;
    int v6; /* bound to an IPv6 address (dual-stack for "::") */
    unsigned feat; /* UDP_FEAT_*: offloads in use (Linux); cleared if the kernel later refuses */
    void *xdp;     /* AF_XDP path (udp_xdp_attach), NULL without */
} udp_sock;

#define UDP_REUSEPORT 1u /* SO_REUSEPORT (Linux/BSD): several sockets share the port */
#define UDP_V6ONLY 2u    /* IPv6 socket without IPv4-mapped traffic */
#define UDP_RECV_GRO 4u  /* ask for receive coalescing (Linux); see above */
#define UDP_NO_GSO 8u    /* never send segmentation offload (benchmarks, debugging) */
#define UDP_ANSWER_FROM 16u /* a server on "::": note which IPv6 address each datagram was sent to
                               (udp_addr.local). A computer usually has several, and left alone the system
                               answers from the one it likes best: the client, and every firewall on the way,
                               waits for the one it wrote to */

#define UDP_FEAT_GSO 1u
#define UDP_FEAT_GRO 2u
#define UDP_FEAT_XDP 4u          /* an AF_XDP path is attached */
#define UDP_FEAT_XDP_NATIVE 8u   /* ... with the XDP program in the driver (else generic/SKB mode) */
#define UDP_FEAT_XDP_ZEROCOPY 16u /* ... and zero-copy frames (else copy mode) */
#define UDP_FEAT_LOCAL 32u       /* UDP_ANSWER_FROM works on this socket */

#define UDP_GRO_BUF 65536u /* receive buffer a UDP_RECV_GRO socket needs per message */
#define UDP_GSO_MAX_SEGS 64 /* most datagrams in one segmentation-offload send */

#define UDP_BATCH 32 /* most datagrams one call moves */

/* One datagram for a batch call. For receive, buf/cap are the caller's
 * buffer and len/addr are filled in; for send, buf/len/addr are read. */
typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t len;
    udp_addr addr;
    size_t seg; /* receive: 0, or with GRO the datagram size of a coalesced buffer
                   (every datagram is seg bytes except a shorter last one) */
} udp_msg;

/* Bind host ("0.0.0.0", "::", "127.0.0.1", NULL = "::") and port (0 = any).
 * "::" is every address of this host, IPv4 and IPv6 (but with UDP_V6ONLY);
 * without IPv6 on this host, IPv4's. Sets large socket buffers (best
 * effort). 0 ok, -1 error (logged). */
int udp_open(udp_sock *u, const char *host, uint16_t port, unsigned flags);
void udp_close(udp_sock *u);
/* Bound port, 0 on error. */
uint16_t udp_local_port(const udp_sock *u);

/* Receive up to n (<= UDP_BATCH) datagrams. Returns how many (0 if none is
 * waiting), or -1 on a socket error. Datagrams longer than cap are dropped.
 * With UDP_FEAT_GRO one message may hold several datagrams (m.seg). */
int udp_recv_batch(udp_sock *u, udp_msg *m, int n);
/* Send m[0..n). Returns how many were consumed: sent, or dropped because
 * the destination is unusable (wrong family, ICMP errors). Stops early only
 * when the socket buffer is full; send the rest when the socket is writable. */
int udp_send_batch(udp_sock *u, const udp_msg *m, int n);
/* The same for datagrams that all go to different addresses, up to
 * UDP_SEND_MANY in one system call (Linux): voice for many listeners. It
 * looks for no runs to segment and changes nothing in *u, so threads may
 * send on one socket at once, unless it has an AF_XDP path. */
#define UDP_SEND_MANY 128
int udp_send_many(udp_sock *u, const udp_msg *m, int n);

/* Socket buffer sizes in bytes (0 leaves one alone). Tries the normal
 * option, then the privileged one that ignores net.core.[rw]mem_max.
 * Writes what the kernel granted (Linux reports twice the request) to
 * *rcv_out / *snd_out when not NULL. 0 if both reached the request. */
int udp_set_buffers(udp_sock *u, int rcv, int snd, int *rcv_out, int *snd_out);
/* The send buffer there is, in the bytes one asks for (Linux reports twice
 * that); -1 if the kernel does not say. */
int udp_send_buffer(const udp_sock *u);

/* 1 where sockets sharing a port with UDP_REUSEPORT split incoming
 * datagrams between them by address (Linux); elsewhere 0 (on BSD and macOS
 * one of them gets all unicast datagrams). */
int udp_reuseport_balances(void);

/* Receive queue of the socket now: bytes queued (kernel accounting, about
 * a page per small datagram), the buffer they count against, and datagrams
 * the kernel has dropped because it was full, since the socket opened. 0, or
 * -1 where the platform cannot tell (only Linux can: SO_MEMINFO). */
int udp_rx_queue(const udp_sock *u, size_t *queued, size_t *cap, uint64_t *drops);

/* Linux busy polling for this socket (SO_BUSY_POLL, microseconds, and
 * SO_PREFER_BUSY_POLL where known). Usually needs CAP_NET_ADMIN; -1 if the
 * kernel refuses or the platform has none. */
int udp_set_busy_poll(udp_sock *u, unsigned usec);

/* ---- AF_XDP (Linux, built with `make XDP=1`) ------------------------------
 *
 * udp_xdp_attach adds a kernel-bypass path to a socket bound to an IPv4
 * address and port: an XDP program on `ifname` hands IPv4 UDP datagrams for
 * that port arriving on receive queue `queue` to an AF_XDP socket, which
 * udp_recv_batch reads before the kernel socket. udp_send_batch sends
 * through it to IPv4 addresses it has received from (it learns the next
 * hop's MAC address and the local address from their frames) and through
 * the kernel socket otherwise. Everything else on the interface (other
 * ports, other queues, IPv6, ARP) takes the normal path. The program is
 * attached with a BPF link, so it is removed when the process exits.
 *
 * Native (driver) mode is tried first unless UDP_XDP_GENERIC; on some
 * drivers (virtio_net among them) attaching in native mode resets the
 * device's queues and turns off receive offloads while the program stays.
 *
 * Needs CAP_NET_ADMIN and CAP_BPF (or root). Returns -1 when unavailable
 * (not built in, no permission, the driver refuses); the socket then simply
 * stays on the kernel path. Call before handing the socket to a driver, and
 * watch udp_xdp_fd as well as the socket (both readable means "call
 * udp_recv_batch"). udp_close detaches. */
int udp_xdp_attach(udp_sock *u, const char *ifname, unsigned queue, unsigned flags);

#define UDP_XDP_GENERIC 1u /* attach in generic (SKB) mode only: never reconfigures the driver */
#define UDP_XDP_COPY 2u    /* copy mode only (no zero-copy attempt) */
/* The AF_XDP socket to watch for reading, SOCK_INVALID without one. */
sock_t udp_xdp_fd(const udp_sock *u);
/* Datagrams received and sent through the AF_XDP path so far (0 without). */
void udp_xdp_counts(const udp_sock *u, uint64_t *rx, uint64_t *tx);

/* "1.2.3.4" or "::1" plus a port into an address. 0 ok, -1 bad text. */
int udp_addr_parse(udp_addr *a, const char *ip, uint16_t port);
/* The address this host would use to reach the internet (no packet is
 * sent), as text: IPv4's, or IPv6's where there is no way out with IPv4.
 * 0 ok, -1 none (no route). */
int udp_guess_local_ip(char *out, size_t cap);
/* Whether this host can send to the internet with this family (a route: no
 * packet is sent). */
int udp_has_route(int family);
/* An address literal, or a host name looked up with the system resolver
 * (blocking: at startup or on a worker thread): at most one address of each
 * family, first the one to try first. That is IPv4's, unless this host has
 * no way out with IPv4, and one with IPv6. How many (0 to max). */
#define UDP_RESOLVE_MAX 2
int udp_resolve_all(udp_addr *a, int max, const char *host, uint16_t port);
/* The first of them. 0 ok, -1 none. */
int udp_resolve(udp_addr *a, const char *host, uint16_t port);
/* "1.2.3.4:5" or "[::1]:5" for logs. */
void udp_addr_format(const udp_addr *a, char *out, size_t cap);

#endif

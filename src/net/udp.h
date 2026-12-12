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
 * LOOP_READ). Only the loop thread uses a udp_sock.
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
    unsigned feat; /* UDP_FEAT_*: offloads in use (Linux); cleared if the kernel later refuses */
} udp_sock;

#define UDP_REUSEPORT 1u /* SO_REUSEPORT (Linux/BSD): several sockets share the port */
#define UDP_V6ONLY 2u    /* IPv6 socket without IPv4-mapped traffic */
#define UDP_RECV_GRO 4u  /* ask for receive coalescing (Linux); see above */
#define UDP_NO_GSO 8u    /* never send segmentation offload (benchmarks, debugging) */

#define UDP_FEAT_GSO 1u
#define UDP_FEAT_GRO 2u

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
 * Sets large socket buffers (best effort). 0 ok, -1 error (logged). */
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

/* Socket buffer sizes in bytes (0 leaves one alone). Tries the normal
 * option, then the privileged one that ignores net.core.[rw]mem_max.
 * Writes what the kernel granted (Linux reports twice the request) to
 * *rcv_out / *snd_out when not NULL. 0 if both reached the request. */
int udp_set_buffers(udp_sock *u, int rcv, int snd, int *rcv_out, int *snd_out);

/* Linux busy polling for this socket (SO_BUSY_POLL, microseconds, and
 * SO_PREFER_BUSY_POLL where known). Usually needs CAP_NET_ADMIN; -1 if the
 * kernel refuses or the platform has none. */
int udp_set_busy_poll(udp_sock *u, unsigned usec);

/* "1.2.3.4" or "::1" plus a port into an address. 0 ok, -1 bad text. */
int udp_addr_parse(udp_addr *a, const char *ip, uint16_t port);
/* "1.2.3.4:5" or "[::1]:5" for logs. */
void udp_addr_format(const udp_addr *a, char *out, size_t cap);

#endif

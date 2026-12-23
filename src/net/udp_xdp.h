/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* AF_XDP fast path behind a udp_sock (src/net/xdp.c), used by udp.c only.
 * Built for real with `make XDP=1` on Linux (libxdp + libbpf); otherwise
 * these are stubs and a socket never has an XDP path. */
#ifndef OPENFSD_NET_UDP_XDP_H
#define OPENFSD_NET_UDP_XDP_H

#include "net/udp.h"

/* Datagrams waiting on the XDP path, copied into m (like udp_recv_batch).
 * *kernel_too says whether to also read the kernel socket now: always when
 * the XDP path had nothing, and every few calls otherwise so that traffic
 * the program passes on (other queues, IPv6) is not starved. Skipping it
 * saves a recvmmsg that would usually find nothing. */
int xdp_recv(udp_sock *u, udp_msg *m, int n, int *kernel_too);
/* Send from the front of m while the XDP path can: returns how many went.
 * *blocked is set when it stopped because the TX ring is full (rather than
 * because m[ret] needs the kernel path: unknown next hop, IPv6). */
int xdp_send(udp_sock *u, const udp_msg *m, int n, int *blocked);
/* Remove the XDP path (udp_close); harmless without one. */
void udp_xdp_detach(udp_sock *u);

#endif

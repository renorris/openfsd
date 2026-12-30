/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Where a server is, by its name: the addresses of a host name, and SRV
 * records (RFC 2782), with which a name alone is enough. They say which hosts
 * and ports there are for a service, and in which order to try them:
 *
 *   _openfsd._udp.example.org.  SRV  10 0 6810 fsd1.example.org.
 *
 * The questions go to the operating system's resolver, like those for
 * addresses. Nothing here has to be believed: whoever connects knows the
 * server's key already (crypto/keytext.h).
 */
#ifndef OPENFSD_NET_SRV_H
#define OPENFSD_NET_SRV_H

#include <stddef.h>
#include <stdint.h>

#include "net/udp.h"

#define SRV_SERVICE "_openfsd._udp"
#define SRV_MAX 8 /* records of a name that count */
#define SRV_HOST_MAX 253

typedef struct {
    uint16_t priority, weight, port;
    char host[SRV_HOST_MAX + 1]; /* no dot at the end; "": the name says that there is no such service */
} srv_rec;

/* ---- pure ---- */

/* The SRV records of a DNS reply, in its order. Returns how many (0: the
 * name has none, or does not exist), or -1: not a reply that says so. */
int srv_parse(const uint8_t *msg, size_t n, srv_rec *out, int max);
/* What one record says. The name in it is not compressed. 0, or -1. */
int srv_parse_data(const uint8_t *p, size_t n, srv_rec *out);
/* Puts them in the order to try them: the lowest priority first, and those of
 * the same one by lot, weighted. rnd: any 32 bits. */
void srv_order(srv_rec *r, int n, uint32_t (*rnd)(void *ud), void *ud);

/* ---- asking (blocks, for seconds when nobody answers: not on a loop's thread) ---- */

/* The SRV records of a name, in no order. As srv_parse; -1: nobody could say. */
int srv_lookup(srv_rec *out, int max, const char *name);

/* The addresses of a server, the best first: for a port those of the host, and
 * for port 0 those that its SRV records say; without any it is the host itself
 * with usual_port. Names of a local network (no dot, or ".local") are not asked
 * for records. Returns how many, at most max; 0 when there are none.
 *
 * guess: whether the SRV records could not be asked for, and the host itself
 * is only a guess. In: 1 if a guess will do; with 0 there is no answer then,
 * for somebody who knows better addresses already. */
int srv_resolve(udp_addr *a, int max, const char *host, uint16_t port, uint16_t usual_port, int *guess);

/* The same with other resolvers, for tests. */
typedef struct {
    int (*records)(void *ud, srv_rec *out, int max, const char *name);                      /* srv_lookup */
    int (*addresses)(void *ud, udp_addr *a, int max, const char *host, uint16_t port); /* udp_resolve_all */
    void *ud;
} srv_source;
int srv_resolve_from(const srv_source *src, udp_addr *a, int max, const char *host, uint16_t port, uint16_t usual_port,
                     int *guess);

#endif

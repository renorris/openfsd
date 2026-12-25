/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What net/portmap.c and a router say to each other, for portmap.c and its
 * tests only: PCP (RFC 6887) and NAT-PMP (RFC 6886) datagrams, and for UPnP
 * (Internet Gateway Device 1 and 2) the search, URLs, HTTP responses, device
 * descriptions and SOAP calls. Pure: no sockets, no clock, no globals.
 *
 * Everything parsed here comes from the network. No length in it is trusted,
 * and nothing is read or kept past what arrived.
 */
#ifndef OPENFSD_NET_PORTMAP_WIRE_H
#define OPENFSD_NET_PORTMAP_WIRE_H

#include "core/buf.h"
#include "core/slice.h"
#include "net/udp.h"

/* ---- PCP and NAT-PMP ------------------------------------------------------ */

#define PMW_NONCE 12
#define PMW_REQUEST_MAX 60

/* Requests: each writes to out (PMW_REQUEST_MAX bytes) and returns the
 * length. `want` is the external address to ask for (NULL or port 0: none).
 * A lifetime of 0 deletes the mapping. All are for UDP. */
size_t pmw_pcp_map(uint8_t *out, const udp_addr *self, const uint8_t nonce[PMW_NONCE], uint16_t local_port,
                   const udp_addr *want, uint32_t lifetime);
size_t pmw_pcp_announce(uint8_t *out, const udp_addr *self); /* does nothing, but the reply has the epoch */
size_t pmw_pmp_map(uint8_t *out, uint16_t local_port, uint16_t want, uint32_t lifetime);
size_t pmw_pmp_address(uint8_t *out);

enum {
    PMW_NOTHING,      /* not a reply to any of these */
    PMW_PCP_MAP,      /* result; nonce, internal_port, ext, lifetime, epoch */
    PMW_PCP_ANNOUNCE, /* epoch */
    PMW_PCP_NOT_SPOKEN, /* the router answered PCP with "unsupported version": NAT-PMP or nothing */
    PMW_PMP_NOT_SPOKEN, /* ... and NAT-PMP: it speaks only PCP */
    PMW_PMP_MAP,      /* result; internal_port, ext.port, lifetime, epoch */
    PMW_PMP_ADDRESS   /* result; ext.ip, epoch */
};

typedef struct {
    int kind;
    int result; /* 0: success; the other fields count only then, but for epoch, nonce and internal_port */
    uint8_t nonce[PMW_NONCE];
    uint16_t internal_port;
    udp_addr ext; /* family 0: none or 0.0.0.0 */
    uint32_t lifetime;
    uint32_t epoch;
} pmw_reply;

/* Returns r->kind. */
int pmw_reply_parse(pmw_reply *r, const uint8_t *p, size_t n);

/* ---- UPnP: search and URLs ------------------------------------------------ */

/* An SSDP search for `target`, addressed to host:port. */
void pmw_search(buf *b, const uint8_t host[4], uint16_t port, const char *target);
/* The LOCATION of a reply to one. 0 ok, -1: not a reply, or without. */
int pmw_search_location(slice datagram, slice *location);

#define PMW_PATH_MAX 512

/* Where a URL leads. The host it names is left out on purpose: whatever it
 * is, only the router itself is ever connected to. */
typedef struct {
    uint16_t port;
    char path[PMW_PATH_MAX]; /* with the query; printable, no blanks */
} pmw_url;

/* An absolute http URL. 0 ok, -1: another scheme, or nothing to use. */
int pmw_url_parse(pmw_url *out, slice url);
/* A URL found in a document that came from base: absolute, or relative to it. */
int pmw_url_resolve(pmw_url *out, const pmw_url *base, slice url);

/* ---- HTTP ----------------------------------------------------------------- */

#define PMW_HTTP_MAX 65536u /* a response, header and all */

/* A response as it arrives: append to `in` (whose limit bounds it), then
 * call pmw_http_step. The body is decoded in place. */
typedef struct {
    buf in;
    size_t scanned; /* no end of the header before this */
    size_t head;    /* the header's length, 0 while it is incomplete */
    int status;
    int chunked;
    int sized;      /* there was a Content-Length: */
    size_t left;    /* it, or what is still to come of the current chunk */
    size_t rd, wr;  /* chunked: decoded up to rd, the body so far ends at wr */
    slice body;     /* once complete; points into `in` */
} pmw_http;

void pmw_http_init(pmw_http *h);
void pmw_http_free(pmw_http *h);
/* 1 complete (status and body are set), 0 more to come, -1 unusable. `eof`:
 * the router closed the connection. */
int pmw_http_step(pmw_http *h, int eof);

/* "GET path" from the router at host. */
void pmw_get(buf *b, const uint8_t host[4], const pmw_url *u);

/* ---- UPnP: descriptions and calls ----------------------------------------- */

/* The services that forward ports, the best first. */
enum { PMW_WANIP2, PMW_WANIP1, PMW_WANPPP1, PMW_SERVICE_TYPES };

typedef struct {
    int type; /* PMW_WANIP2 ... */
    pmw_url control;
} pmw_service;

/* The services of those types in a device description that came from `from`,
 * the best first. Returns how many, at most cap. */
int pmw_services(slice xml, const pmw_url *from, pmw_service *out, int cap);

/* The text of the first element of that name, whatever its namespace
 * prefix. 0 ok (text may be empty), -1: there is none. */
int pmw_xml_text(slice xml, const char *name, slice *text);

typedef struct {
    const char *name;
    const char *text;
} pmw_arg;

/* The HTTP request that calls `action` of a service. The arguments are
 * written as they are: they must need no escaping. */
void pmw_call(buf *b, const uint8_t host[4], const pmw_service *s, const char *action, const pmw_arg *args,
              int nargs);
/* What it came to: 0 success, else UPnP's error code, -1: no telling. */
int pmw_call_result(int http_status, slice body, const char *action);

/* An IPv4 address in text, NUL-terminated, and back. pmw_ip4_parse: 0 ok,
 * -1 bad or 0.0.0.0 (what routers say while they have no address). */
void pmw_ip4_text(char out[16], const uint8_t ip[4]);
int pmw_ip4_parse(udp_addr *a, slice text);

#endif

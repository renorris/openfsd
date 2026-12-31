/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The name in the join link follows the server (--dns; docs/v2-server.md, "A name that follows the server").
 *
 * The server knows nothing of any DNS provider. A program does, the one shipped with openfsd (deploy/dns/route53) or the
 * operator's own:
 *
 *   PROGRAM addresses                       prints this machine's public addresses, one on each line
 *   PROGRAM point NAME PORT TTL ADDRESS...  makes NAME lead there, and ends with 0 when it does; harmless to repeat
 *
 * When it fails, the last line it printed is the reason in the server's log.
 *
 * It is asked when the server has started, or has taken over from another one, and when clients fell silent, because then the
 * machine may have another address. Never at intervals: a server with nobody on it sleeps.
 *
 * Everything here is the loop thread's, except dnsname_ask; the program runs on a thread of its own.
 */
#ifndef OPENFSD_APP_DNSNAME_H
#define OPENFSD_APP_DNSNAME_H

#include <stddef.h>
#include <stdint.h>

#include "core/slice.h"
#include "net/loop.h"
#include "net/udp.h"

#define DNSNAME_TTL_S 30              /* --dns-ttl, if it is not given */
#define DNSNAME_TTL_MAX_S 86400
#define DNSNAME_LOOK_MS 30000         /* clients fell silent: not more often than this */
#define DNSNAME_PAUSE_MS 5000         /* after a failure; doubles up to */
#define DNSNAME_PAUSE_MAX_MS 300000
#define DNSNAME_OUT_MAX 4096u         /* what the program may print */
#define DNSNAME_WHY_MAX 256u
#define DNSNAME_NAME_MAX 253u
#define DNSNAME_TEXT_MAX 136u         /* both addresses, for people or for --take-over-as */

typedef struct {
    unsigned n;    /* 0 to 2 */
    udp_addr a[2]; /* one of each kind, IPv4 first; without a port */
} dnsname_addrs;

/* ---- pure ---- */

/* Can s stand in the DNS (and is no IP address)? 1 or 0. */
int dnsname_is_name(const char *s);
/* The program that --dns means: "route53" is the shipped one, which is looked for where exe_dir (the directory of the running
 * program, or NULL) says; else the whole path of one. 0, or -1: neither. */
int dnsname_program(const char *setting, const char *exe_dir, char *out, size_t cap);
/* What `addresses` printed: an IP address on each line and nothing else. The first of each kind counts. 0; -1: a line is
 * something else, or an address that nobody else could use. */
int dnsname_parse(slice printed, dnsname_addrs *out);
int dnsname_same(const dnsname_addrs *a, const dnsname_addrs *b);
/* Which kind of address clients can reach a server at that listens on this host ("", "0.0.0.0", "::", ...): 4, 6, or 0 for
 * both. And: only that kind is left. */
int dnsname_kind(const char *listen_host);
void dnsname_keep(dnsname_addrs *a, int kind);
/* "203.0.113.7, 2001:db8::7"; with a port as --take-over-as has them: "203.0.113.7:6810,[2001:db8::7]:6810". */
void dnsname_text(const dnsname_addrs *a, char out[DNSNAME_TEXT_MAX]);
void dnsname_places(const dnsname_addrs *a, uint16_t port, char out[DNSNAME_TEXT_MAX]);

/* ---- for a server that takes over: it has to know its addresses before there is a loop ---- */

/* Runs `PROGRAM addresses` and waits for it: not on a loop's thread. kind: dnsname_kind. stop: as in child_spec. 0 with at
 * least one address; -1 with the reason. */
int dnsname_ask(const char *program, int kind, int (*stop)(void *ud), void *ud, dnsname_addrs *out, char why[DNSNAME_WHY_MAX]);

/* ---- the server that keeps its name ---- */

typedef struct {
    const char *program; /* dnsname_program */
    const char *name;    /* dnsname_is_name */
    int kind;            /* dnsname_kind */
    uint16_t port;       /* of the v2 server */
    int ttl_s;
    long long (*now_ms)(void); /* for tests; NULL: loop_now_ms */
} dnsname_config;

typedef struct dnsname dnsname;

/* Starts nothing yet: the first dnsname_tick does. NULL: out of memory. */
dnsname *dnsname_new(loop *l, const dnsname_config *c);
/* Loop thread, every pass. may: this is the server, and no other one is about to be. silent: how many clients fell silent so far
 * (v2srv_fell_silent). d may be NULL, here and below. */
void dnsname_tick(dnsname *d, long long now_ms, int may, uint32_t silent);
/* As workers_wait_ms: how long the loop may wait before dnsname_tick has something to do. */
int dnsname_wait_ms(dnsname *d, long long now_ms, int max_ms);
void dnsname_threads_rest(dnsname *d);
int dnsname_running(const dnsname *d); /* the program is; for tests */
/* Another machine is the server now: the program is killed if it runs, and never runs again. Does not wait. */
void dnsname_give_up(dnsname *d);
void dnsname_stop(dnsname *d); /* kills what runs, and waits for that */
void dnsname_free(dnsname *d);

#endif

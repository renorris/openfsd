/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the two servers of a handoff say to each other, and the files they
 * keep. No I/O on sockets; wire.c and pages.c are pure but for the FILEs
 * they are given.
 *
 * The new server connects to the old one's v2 port as a client of the v2
 * transport, with the static key both have. The Noise handshake proves the
 * key to either side; the payload of its first message says that this is no
 * client. Then, as reliable messages (new server: >, old server: <):
 *
 *   > ASK begin        its address for clients, which schema it knows
 *   < NO code          not from this server, or not now
 *   < BASE, DATA...    a copy of the database, while everything goes on
 *   > HAVE             it is all there
 *                      (the old server's store is frozen now)
 *   < LAST, PAGES..., SUM   what changed since, and the hash of it all
 *   > READY            started on it, only its doors are closed
 *                      (the old server decides, and writes that down)
 *   < ONLINE, SESSIONS the people online, who have been told and send nothing more
 *   < COMMIT           yours; with the sessions killed lately
 *   > OPEN             clients can come: the old server sends them
 *   < WAIT             still at it
 *   < BACK             it came to nothing: throw the copy away
 *
 * After a lost connection the new server, if it has a whole copy, asks what
 * became of it (ASK resume, with the id it had): COMMIT or BACK.
 *
 * A message is its type (u8) and the fields below, integers big-endian. Later
 * versions append fields; whoever reads takes what it knows. */
#ifndef OPENFSD_HANDOFF_WIRE_H
#define OPENFSD_HANDOFF_WIRE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "core/buf.h"
#include "core/slice.h"
#include "transport/transport.h"

#define HO_HELLO_LEN 16u
#define HO_VERSION 1u
/* The payload of the handshake. is: 0 no, else the version in it. */
void ho_hello(uint8_t out[HO_HELLO_LEN]);
unsigned ho_is_hello(const uint8_t *p, size_t n);

enum {
    HO_ASK = 1, /* u8 want, id, u32 schema, u32 serial, u8 n + address for clients, u8 n + address asked at */
    HO_HAVE,
    HO_READY,
    HO_OPEN,
    HO_NO = 16, /* u8 code, u8 n + address (MOVED: where to) */
    HO_WAIT,
    HO_BASE,    /* u64 size: a copy begins, and what came of another one is void */
    HO_DATA,    /* bytes, in order */
    HO_LAST,    /* u64 size */
    HO_PAGES,   /* u32 block, bytes: whole blocks of HO_BLOCK, but for the end of the file */
    HO_SUM,     /* hash (32) */
    HO_COMMIT,  /* the killed sessions, as text (v2srv_killed_list) */
    HO_BACK,
    HO_ONLINE,  /* u64 size: of what v2srv_sessions_put wrote. A server that does not know it leaves it out */
    HO_SESSIONS /* bytes of that, in order */
};
enum { HO_BEGIN = 1, HO_RESUME };                          /* ASK want */
enum { HO_NO_OFF = 1, HO_NO_STORE, HO_NO_OLDER, HO_NO_MOVED, HO_NO_BUSY, HO_NO_VERSION }; /* NO code */

#define HO_ID_LEN 16u
#define HO_ADDR_MAX 64u    /* "[v6]:port" and its end */
#define HO_PLACES_MAX 128u /* two of them */
#define HO_BLOCK 4096u
#define HO_RUN 3u          /* blocks in one PAGES */
#define HO_CHUNK 16000u    /* bytes in one DATA */
#define HO_KILLED_MAX 16000u
#define HO_ONLINE_MAX (64u << 20)

typedef struct {
    uint8_t type, want, code;
    uint8_t id[HO_ID_LEN];
    uint32_t schema, serial, block;
    uint64_t size;
    slice as, at; /* places, an address; NO: as */
    slice data;   /* into the message: DATA, PAGES, SUM, COMMIT */
} ho_msg;

/* 0, or -1 (b full, a field too long). */
int ho_encode(buf *b, const ho_msg *m);
/* 0, or -1: not one of these, or cut short. */
int ho_decode(const uint8_t *p, size_t n, ho_msg *m);

/* "203.0.113.7:6810", "[2001:db8::1]:6810": numeric. 0 or -1. */
int ho_addr_parse(slice s, tp_addr *a);
void ho_addr_text(const tp_addr *a, char out[HO_ADDR_MAX]);

/* Where clients reach a server: an IPv4 address, an IPv6 address, or one of
 * each, with a comma between them. */
typedef struct {
    tp_addr a[2];
    unsigned n;
} ho_places;
/* 0, or -1: also for two of a kind, and for "any address" (0.0.0.0, ::). */
int ho_places_parse(slice s, ho_places *p);
void ho_places_text(const ho_places *p, char out[HO_PLACES_MAX]);

/* The EDGE_LIST that sends clients on: "the server with this key is leaving
 * its place at `here`; it is at `there`". 0 or -1. */
int ho_edge_list(buf *b, uint32_t serial, unsigned edge, const uint8_t pub[32], const tp_addr *here,
                 const ho_places *there);

/* ---- pages.c: two versions of a file ---- */

/* Calls fn for every run of blocks (at most HO_RUN) in which `now` differs
 * from `before`, and says how long `now` is and its hash. 0, or -1: a file
 * cannot be read, or fn did not return 0. */
typedef int (*ho_pages_fn)(void *ctx, uint32_t block, const uint8_t *p, size_t n);
int ho_pages_diff(FILE *before, FILE *now, ho_pages_fn fn, void *ctx, uint64_t *size, uint8_t hash[32]);
/* The hash of a whole file, and its size. 0 or -1. */
int ho_file_hash(FILE *f, uint64_t *size, uint8_t hash[32]);

/* ---- state.c: what a server remembers about a handoff, beside its database ---- */

/* <database>.handoff. MOVED: this server handed over, clients go to peer.
 * PENDING: this one has the copy, but nobody has said yet that it is the
 * server now, and nobody was served from it: it may be thrown away. TAKEN: it
 * is the server. killed: the sessions thrown out before that, for its store.
 *
 * before: what was so before that, "" if nothing. In MOVED, what --take-over
 * said when this server took over itself: with the same option it is not to do
 * that again. In PENDING, where its clients went when it had handed over: so it
 * is again if the copy comes to nothing. */
enum { HO_ST_NONE = 0, HO_ST_MOVED, HO_ST_PENDING, HO_ST_TAKEN };
typedef struct {
    int state;
    uint8_t id[HO_ID_LEN];
    char peer[HO_PLACES_MAX + 256]; /* MOVED: its places; else what --take-over said */
    char before[HO_PLACES_MAX + 256];
    uint32_t serial;
    char killed[HO_KILLED_MAX + 1];
} ho_state;
/* 0 (NONE if there is no file), or -1: there is one that says nothing
 * clear. Then nobody should serve from this database (logged). */
int ho_state_read(const char *db, ho_state *st);
/* On the disk when it returns. 0, or -1 (logged). */
int ho_state_write(const char *db, const ho_state *st);
int ho_state_remove(const char *db); /* the same */
/* db and what comes after it, e.g. "-wal". 0, or -1: too long. */
int ho_path(char *out, size_t cap, const char *db, const char *suffix);
/* Says in the log what a PENDING copy needs. */
void handoff_undecided(const char *db, const ho_state *st);
/* Text form, for tests. parse: 0 or -1. */
int ho_state_format(buf *b, const ho_state *st);
int ho_state_parse(slice text, ho_state *st);

#endif

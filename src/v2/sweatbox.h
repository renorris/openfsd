/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The records inside SWEATBOX_STATE (msg.h, docs/protocol-v2.md): what an
 * operator's client is told about the sweatbox. PURE, like the rest of v2/.
 *
 * A body is records one after another, each
 *   u8 kind || vu length || fields
 * in the primitives of msg.h. A reader skips kinds it does not know and bytes
 * after the last field it knows; a field that is missing at the end reads as
 * zero. So both sides can grow without a new version. Strings that are too
 * long are cut at a character by the writer; of a list that is longer than the
 * reader knows, the rest is passed over.
 */
#ifndef OPENFSD_V2_SWEATBOX_H
#define OPENFSD_V2_SWEATBOX_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"

#define V2_SBX_BODY_MAX 7168u    /* of one SWEATBOX_STATE, and the data of one SWEATBOX_FILE */
#define V2_SBX_LINE_MAX 1024u    /* a command or reply line */
#define V2_SBX_FILENAME_MAX 48u  /* letters, digits, space and . _ - ( ), not first or last a space or '.' */
#define V2_SBX_FILE_MAX (1024u * 1024u)

/* SWEATBOX_FILE.kind, v2_sbx_file.kind */
enum { V2_SBX_F_AIRPORT = 1, V2_SBX_F_SCENARIO = 2, V2_SBX_F_SAVED = 3 };
/* SWEATBOX_FILE.op */
enum { V2_SBX_OP_PUT = 1 /* C>S: store it */, V2_SBX_OP_GET = 2 /* C>S: send it (no data) */,
       V2_SBX_OP_DATA = 3 /* S>C: here it is */, V2_SBX_OP_LIVE = 4 /* S>C: the airport of the session joined */ };
/* SWEATBOX_REPLY.kind */
enum { V2_SBX_R_LINE = 1 /* more follows */, V2_SBX_R_OK = 2 /* done; the last line, may be empty */,
       V2_SBX_R_ERROR = 3 /* refused, why */, V2_SBX_R_REPORT = 4 /* id 0: a pilot's report */,
       V2_SBX_R_NOTICE = 5 /* id 0: from the session */, V2_SBX_R_COMMAND = 6 /* id 0: what another operator did */ };

enum { V2_SBX_K_SERVER = 1, V2_SBX_K_SESSION = 2, V2_SBX_K_CURRENT = 3, V2_SBX_K_SESSION_GONE = 4,
       V2_SBX_K_AIRCRAFT = 5, V2_SBX_K_GONE = 6, V2_SBX_K_FILE = 7, V2_SBX_K_FILE_GONE = 8, V2_SBX_K_RESET = 9,
       V2_SBX_K_ROUTE = 10 };

typedef struct {                 /* SERVER: what this operator may do here */
    uint8_t enabled;             /* the sweatbox is on */
    uint8_t forced;              /* set by the server's options: nobody can switch it */
    uint8_t may_operate, may_admin;
    uint8_t min_rating;          /* to operate */
    uint32_t max_sessions, max_aircraft;
} v2_sbx_server;

typedef struct {                 /* SESSION: one of those running */
    uint32_t id;                 /* 1.. */
    char name[33];
    char icao[8];                /* "" before an airport is loaded */
    char airport[V2_SBX_FILENAME_MAX + 1];
    char owner[11];              /* callsign */
    uint32_t owner_cid;
    uint8_t paused, mine;        /* mine: this operator may steer it */
    uint8_t delete_parked, spacing, reports;
    uint32_t elapsed_s;
    uint32_t arrivals, departures, aircraft, waiting, next_s;
    uint32_t freq_khz;           /* the command frequency */
    uint32_t rewind_s;           /* how far back it can go */
    char operators[160];         /* callsigns, blank between */
} v2_sbx_session;

typedef struct {                 /* AIRCRAFT of the session joined */
    uint64_t session;            /* its session id on the network: the same as in HANDLE_BIND */
    char callsign[11];
    char type[16];
    uint8_t engine, weight, rules; /* 'J' 'L' 'I' */
    char dep[8], arr[8];
    uint32_t cruise_ft;
    char route[256], remarks[128];
    uint32_t squawk;             /* digits as a decimal number */
    uint8_t xpdr;                /* SBX_XPDR_* */
    int32_t lat_e7, lon_e7;
    int32_t alt_ft, vs_fpm;
    uint32_t gs_kt, hdg, track;  /* hdg magnetic, track true, whole degrees */
    uint8_t on_ground;
    uint8_t st;                  /* sbx_status */
    char status[64], todo[96];
    char runway[16], hold_short[16], on[16];
    int32_t want_hdg, want_alt, want_kt; /* -1: nothing */
    uint8_t landing, cleared_takeoff;
    int32_t traffic;
    uint8_t helo;
    uint32_t way;                /* the ROUTE it taxies along: its number, 0 none */
    uint32_t way_ft;             /* so far along it */
    uint32_t way_held;           /* bit by bit the holds of the ROUTE that still hold it */
} v2_sbx_aircraft;

#define V2_SBX_ROUTE_POINTS 240u
#define V2_SBX_ROUTE_HOLDS 11u
typedef struct {
    int32_t lat_e7, lon_e7;
} v2_sbx_point;
typedef struct {
    uint32_t at;                 /* the number of its point, 0.. */
    char name[16];               /* "": clear of the runway that it leaves */
} v2_sbx_hold;
typedef struct {                 /* ROUTE: the way an aircraft taxies along */
    uint64_t session;            /* the aircraft */
    uint32_t way;                /* v2_sbx_aircraft.way: with another number there, this one is over */
    uint32_t length_ft;
    uint32_t back;               /* up to this point it is pushed, tail first; 0: not at all */
    uint32_t npoint;
    v2_sbx_point point[V2_SBX_ROUTE_POINTS];
    uint32_t nhold;
    v2_sbx_hold hold[V2_SBX_ROUTE_HOLDS];
} v2_sbx_route;

typedef struct {                 /* FILE of the server's library */
    uint8_t kind;                /* V2_SBX_F_* */
    char name[V2_SBX_FILENAME_MAX + 1];
    char icao[8];
    char owner[33];
    uint32_t owner_cid;
    uint8_t mine;                /* may be replaced or deleted by this operator */
    uint32_t size;
    uint32_t aircraft;           /* scenario: how many */
    uint64_t changed;            /* Unix time, seconds */
} v2_sbx_file;

typedef struct {
    uint8_t kind;                /* V2_SBX_K_* */
    union {
        v2_sbx_server server;
        v2_sbx_session session;
        uint32_t id;             /* CURRENT (0: none), SESSION_GONE */
        v2_sbx_aircraft ac;
        uint64_t gone;           /* GONE: the aircraft's session */
        v2_sbx_route route;
        v2_sbx_file file;        /* FILE, FILE_GONE (kind and name) */
        /* RESET: forget the aircraft; all of them follow (joined another session, or went back in time) */
    } u;
} v2_sbx_record;

/* Append one record. 0, or -1 (it does not fit in V2_SBX_BODY_MAX: b is as
 * before; send what is there and start a new body). */
int v2_sbx_put(buf *b, const v2_sbx_record *r);
/* The next record: 1 and *out, 0 at the end, -1 malformed. A kind not known
 * is skipped. *at starts at 0. */
int v2_sbx_next(slice body, size_t *at, v2_sbx_record *out);
int v2_sbx_filename_ok(slice name);

#endif

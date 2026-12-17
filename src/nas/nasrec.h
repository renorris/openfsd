/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Display state controllers share, as shared facility records (v2
 * FACILITY_DATA values), and the flight plan rules every engine applies the
 * same way.
 *
 * Records (the engine's kinds; every value is a MessagePack array whose
 * first element is its version):
 *   NAS_TRACK   per target, in each ARTCC's channel (key: its callsign):
 *               controller-entered, local interim and procedure altitudes,
 *               the ERAM fourth line (and the scratchpad it put on the
 *               wire), the scratchpad-cleared mark, the last accepted
 *               handoff, the plan's activation. Engines of several
 *               ARTCCs may each keep a copy; the newest (network time) wins.
 *   STARS_TCP   one STARS TCP's state on a track (key: TCP text "/" track).
 *   STARS_CONSOL a TCP consolidated into another by hand (key: TCP text).
 *   AUTOTRACK   a position's auto-track airports (key: position id).
 *   ERAM_SECTOR an ERAM sector's configuration (key: sector).
 *   ERAM_BLOCK  an ERAM sector's state on a data block (key: sector "/"
 *               callsign).
 *   CID         ERAM computer ids of one decade (key: "CID" and a digit):
 *               id and callsign pairs.
 * Fields a reader does not know (a later version's, appended) are kept as
 * they came and written back with the record.
 *
 * Pure: no I/O, no globals, no clocks.
 */
#ifndef OPENFSD_NAS_NASREC_H
#define OPENFSD_NAS_NASREC_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"
#include "nas/stars.h"

#define NAS_REC_TAIL_MAX 512        /* unknown trailing fields kept per record */

typedef struct {
    uint32_t n;                     /* elements */
    size_t len;                     /* bytes */
    uint8_t p[NAS_REC_TAIL_MAX];
} nas_rec_tail;

/* ---- NAS_TRACK ---------------------------------------------------------------------- */

typedef struct {
    uint32_t at_ms;                 /* network time of the write */
    int16_t cera, local, proc;      /* hundreds of feet, -1 none */
    char heading[8], speed[8];      /* ERAM fourth line, display forms ("H270", "S250+") */
    char text[65];
    uint8_t sp1_cleared;            /* a controller cleared scratchpad 1 */
    uint64_t ho_from, ho_to;        /* the last accepted handoff: from, to (0 none) */
    uint32_t ho_at_ms;              /* when (network time) */
    char act_dep[9];                /* the plan was activated for a flight from this airport ("" not) */
    char pad[65];                   /* the scratchpad the fourth line put on the wire (for other */
    char pad_under[65];             /*   controllers' clients), and the one it replaced */
    nas_rec_tail tail;
} nas_trackrec;

void nas_trackrec_init(nas_trackrec *r);
void nas_put_trackrec(buf *b, const nas_trackrec *r);
int nas_read_trackrec(slice v, nas_trackrec *r);
/* Same content (the write time aside)? */
int nas_trackrec_same(const nas_trackrec *a, const nas_trackrec *b);
/* Scratchpad 1 as STARS shows it: the shared scratchpad, unless the ERAM
 * fourth line put its item there (then the one it replaced). */
const char *nas_sp1_visible(const char *wire, const nas_trackrec *r);
/* Is network time a newer than b (they wrap)? */
int nas_ms_after(uint32_t a, uint32_t b);

/* ---- STARS_TCP ----------------------------------------------------------------------- */

void nas_put_tcprec(buf *b, const nas_stars_shared *s, const nas_rec_tail *tail);
int nas_read_tcprec(slice v, nas_stars_shared *s, nas_rec_tail *tail);
int nas_tcprec_same(const nas_stars_shared *a, const nas_stars_shared *b);

/* ---- STARS_CONSOL ---------------------------------------------------------------------- */

typedef struct {
    char to[24];                    /* the receiving TCP's text ("1A") */
    uint8_t basic;                  /* basic (future tracks only), else full */
    nas_rec_tail tail;
} nas_consolrec;

void nas_put_consolrec(buf *b, const nas_consolrec *r);
int nas_read_consolrec(slice v, nas_consolrec *r);

/* ---- AUTOTRACK ------------------------------------------------------------------------- */

#define NAS_AUTOTRACK_MAX 32

typedef struct {
    uint8_t n;
    char apt[NAS_AUTOTRACK_MAX][8];
    nas_rec_tail tail;
} nas_autorec;

void nas_put_autorec(buf *b, const nas_autorec *r);
int nas_read_autorec(slice v, nas_autorec *r);
/* Apply a .autotrack request: "NONE" clears, "-ID" removes, "ID" adds
 * (upper case; same is the airport test, NULL: equal ids). An empty
 * request changes nothing. -1 if an id is malformed (nothing changed). */
int nas_autorec_apply(nas_autorec *r, const char *const *ids, size_t n,
                      int (*same)(void *ctx, const char *a, const char *b), void *ctx);

/* ---- ERAM_SECTOR ----------------------------------------------------------------------- */

typedef struct {
    int vector_minutes;             /* 0, 1, 2, 4, 8 */
    int crr_color;                  /* NAS_CRR_* */
    nas_rec_tail tail;
} nas_sectorrec;

void nas_put_sectorrec(buf *b, const nas_sectorrec *r);
int nas_read_sectorrec(slice v, nas_sectorrec *r);

/* ---- ERAM_BLOCK ------------------------------------------------------------------------- */

#define NAS_BLOCK_CLEARED 8

typedef struct {
    uint8_t dwell;
    uint64_t fdb_owner;             /* the FDB is forced while this session owns the track (0 not) */
    uint8_t hsf_off;                /* the fourth line is suppressed */
    uint8_t on_freq;                /* VCI: on the sector's frequency */
    int8_t leader, length;          /* -1: the defaults */
    uint8_t ncleared;               /* point-outs to the sector it cleared (from, to) */
    uint64_t cleared[NAS_BLOCK_CLEARED][2];
    nas_rec_tail tail;
} nas_blockrec;

void nas_blockrec_init(nas_blockrec *r);
void nas_put_blockrec(buf *b, const nas_blockrec *r);
int nas_read_blockrec(slice v, nas_blockrec *r);
int nas_blockrec_same(const nas_blockrec *a, const nas_blockrec *b);

/* ---- CID ------------------------------------------------------------------------------- */

#define NAS_CID_DECADE 360          /* ids per record: a first digit's */

typedef struct {
    char cid[4];
    char callsign[16];
} nas_cid_ent;

typedef struct {
    size_t n;
    nas_cid_ent e[NAS_CID_DECADE];
    nas_rec_tail tail;
} nas_cidrec;

void nas_put_cidrec(buf *b, const nas_cidrec *r);
int nas_read_cidrec(slice v, nas_cidrec *r);
/* The k-th computer id (0 .. 3599): two digits and a digit or letter. */
void nas_cid_text(unsigned k, char out[4]);
/* Where a callsign's search for a free id starts (every engine the same). */
unsigned nas_cid_start(const char *callsign);

/* ---- flight plans -------------------------------------------------------------------- */

/* A route as displays show it: without DCT, and speed and level groups
 * (N0450F350, M082F370, alone or after a fix). */
void nas_route_clean(slice in, char *out, size_t cap);
/* Remarks without the ICAO item 18 indicators other than RMK/ (PBN/,
 * DOF/, REG/, EET/...): what follows RMK/ and the voice mark stay. Remarks
 * without indicators stay as they are. */
void nas_remarks_clean(slice in, char *out, size_t cap);
/* SATCOM capable: the ICAO equipment says CPDLC or voice over SATCOM
 * (J5, J6, J7, M1, M2, M3). */
int nas_satcom(const char *icao_equipment);

#endif

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Translation between FSD lines and v2 messages, in both directions.
 *
 * PURE module: no I/O, no mutable globals, no allocation. Used by the link
 * core (an FSD client on one side, v2 on the other) and by the server's
 * plaintext FSD listener. The mapping table, with evidence, is in
 * docs/protocol-v2.md ("FSD mapping").
 *
 * FSD names peers by callsign; v2 by session id. The caller supplies a
 * resolver (its alias table): callsign -> session id when reading a line,
 * session id -> callsign when writing one. "SERVER" is never resolved; it is
 * session 0.
 *
 * Reading (v2_fsd_to_v2), every line ends up as one of:
 *   - a v2 message. For the types marked "verified" in the docs the message
 *     is rendered back and compared with the line; if the bytes differ the
 *     line goes to the legacy tunnel instead, so a modelled line always
 *     reaches the other side byte for byte;
 *   - a position (@ ^ #SL #ST %) for the motion layer (v2_fsd_position);
 *   - adapter-local ($ZC $ZR $SF $XX $DI, $PI/$PO to SERVER): the caller
 *     handles it itself and nothing goes on the wire;
 *   - the legacy tunnel (TUNNEL), for everything not modelled;
 *   - an error: MALFORMED (the caller answers $ER 004 as the server does
 *     today) or UNRESOLVED (answer $ER 007 <callsign>).
 *
 * Writing (v2_fsd_from_v2) renders a message as at most one FSD line.
 */
#ifndef OPENFSD_V2_FSDMAP_H
#define OPENFSD_V2_FSDMAP_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"
#include "proto/fsd.h"
#include "v2/msg.h"

/* Room the resolver gets for one callsign (FSD callsigns are at most 10). */
#define V2_FSD_CALLSIGN_MAX 16u

typedef struct {
    void *user;
    /* Callsign (or alias) -> session id. 0 and *session set on success, -1 if
     * nobody in this client's view has that callsign. */
    int (*to_session)(void *user, slice callsign, uint64_t *session);
    /* Session id -> the callsign this client knows it by, written to out
     * (at most cap bytes, no NUL needed). Returns the length, or -1. */
    int (*to_callsign)(void *user, uint64_t session, char *out, size_t cap);
    /* This client's own session id (0 before login). */
    uint64_t self;
} v2_resolver;

/* ---- positions: the seam to the motion layer ------------------------------------ */

/* Which FSD position packet a v2_fsd_position came from / renders as. */
enum {
    V2_POS_PILOT = 1,    /* @   (slow, every 5 s) */
    V2_POS_FAST = 2,     /* ^   (5 Hz after $SF 1) */
    V2_POS_SLOW = 3,     /* #SL (velocity position, every 5 s while moving) */
    V2_POS_STOPPED = 4,  /* #ST (stopped) */
    V2_POS_ATC = 5       /* %   */
};

/* v2_fsd_position.flags */
#define V2_POS_HAS_PDELTA 0x01u    /* @ had field 9 (pressure - true altitude) */
#define V2_POS_HAS_NOSE_GEAR 0x02u /* ^ #SL #ST had the nose-gear field */
#define V2_POS_HAS_ELEVATION 0x04u /* % had field 7 */

/* An FSD position as fixed-point integers, unquantized. The motion layer
 * (docs/protocol-v2-motion.md) turns this into canonical motion state; this
 * struct is only the neutral seam between the two and never goes on the wire.
 * Every value is exactly the decimal the client sent, rounded half away from
 * zero at the stated scale. */
typedef struct {
    uint8_t kind;  /* V2_POS_* */
    uint8_t flags; /* V2_POS_HAS_* */
    int32_t lat_e7, lon_e7;     /* degrees x 1e7 (all kinds) */
    int32_t alt_ft_e2;          /* true altitude, feet x 100 (@ ^ #SL #ST) */
    int32_t agl_ft_e2;          /* height above ground, feet x 100 (^ #SL #ST) */
    int32_t pdelta_ft;          /* @: pressure altitude - true altitude, feet */
    int32_t groundspeed_kt;     /* @ */
    uint32_t pbh;               /* packed pitch/bank/heading as FSD sends it (@ ^ #SL #ST) */
    uint16_t squawk;            /* @: transponder code as an octal value, 0..07777 */
    char xpdr_mode;             /* @: 'S' standby, 'N' mode C, 'Y' ident */
    int32_t rating;             /* @ and % */
    int32_t vel_e4[3];          /* ^ #SL: m/s x 1e4, FSD order: x (east), y (up), z (north) */
    int32_t rot_e4[3];          /* ^ #SL: body rates, rad/s x 1e4, FSD order: about the
                                  * lateral (+ nose down), vertical (+ right) and longitudinal (+ left) axis */
    int32_t nose_gear_e2;       /* ^ #SL #ST: degrees x 100 */
    /* % only */
    uint8_t facility;           /* 0..6 */
    uint16_t vis_range_nm;      /* clamped to 65535 */
    uint8_t nfreq;
    uint32_t freq_khz[V2_MAX_FREQS]; /* 122.800 MHz = 122800; FSD 99998 (none) = 199998 */
    int32_t elevation;          /* field 7, always 0 from known clients */
} v2_fsd_position;

/* Append the FSD line (with CRLF) for a position. 0, or V2_FSD_NOSPACE /
 * V2_FSD_MALFORMED (unknown kind or a value FSD cannot carry). */
int v2_fsd_put_position(buf *out, slice callsign, const v2_fsd_position *p);

/* The ATC_CONFIG message an ATC position (%) implies. */
void v2_fsd_atc_config(const v2_fsd_position *p, uint64_t from, v2_msg *out);

/* ---- the translator ------------------------------------------------------------- */

/* Strings that need Latin-1 -> UTF-8 conversion are written here; a line
 * at most doubles. */
#define V2_FSD_ARENA (2u * FSD_MAX_LINE + 64u)

typedef struct {
    v2_resolver r;
    /* Verification buffer (limit at least FSD_MAX_LINE + 2). NULL turns
     * byte verification off: lines are then mapped without the
     * tunnel-on-mismatch guarantee. */
    buf *scratch;
    /* Challenge the adapter puts in the $DI it renders from SERVER_INFO. */
    slice di_challenge;
    size_t arena_used;
    char arena[V2_FSD_ARENA];
} v2_fsdmap;

void v2_fsdmap_init(v2_fsdmap *m, const v2_resolver *r, buf *scratch);

/* Results of v2_fsd_to_v2 (>0) and errors of both directions (<0). */
enum {
    V2_FSD_MSG = 1,      /* out->msg is a v2 message (TUNNEL included) */
    V2_FSD_POSITION = 2, /* out->pos is a position, out->callsign its sender */
    V2_FSD_LOCAL = 3,    /* handled by the adapter; nothing to send */
    V2_FSD_MALFORMED = -1,
    V2_FSD_UNRESOLVED = -2, /* out->callsign has no session (reading), or a session has no callsign (writing) */
    V2_FSD_NOSPACE = -3
};

typedef struct {
    fsd_type fsd;        /* type of the line */
    v2_msg msg;          /* V2_FSD_MSG */
    v2_fsd_position pos; /* V2_FSD_POSITION */
    slice callsign;      /* POSITION: the sender; UNRESOLVED: the callsign nobody has */
    fsd_packet pkt;      /* the tokenized line */
} v2_fsd_result;

/* Translate one FSD line (without CRLF; one trailing NUL is tolerated and
 * dropped). Slices in *out borrow from `line` and from m->arena, which stay
 * valid until the next call with the same m. */
int v2_fsd_to_v2(v2_fsdmap *m, slice line, v2_fsd_result *out);

/* Render a message as one FSD line with CRLF, appended to out. Returns 1 if
 * a line was written, 0 if the message has no FSD form (nothing appended),
 * or a negative V2_FSD_* error (nothing appended). */
int v2_fsd_from_v2(v2_fsdmap *m, const v2_msg *msg, buf *out);

const char *v2_fsd_result_name(int r);

#endif

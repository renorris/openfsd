/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 STATE and DEMAND datagram bodies, delta baselines and latest-state
 * reliability bookkeeping.
 *
 * PURE module: no I/O, no allocation, no mutable globals. Encoders write into
 * caller memory and never exceed its capacity; decoders never read past the
 * given length and validate every value. The byte layouts are specified in
 * docs/protocol-v2-motion.md ("STATE body", "DEMAND body") with examples
 * from tests/fixtures/v2/state/.
 *
 * The datagram type bytes that select these bodies belong to the v2 message
 * catalog; this module sees only the body.
 */
#ifndef OPENFSD_V2_STATE_H
#define OPENFSD_V2_STATE_H

#include <stddef.h>
#include <stdint.h>

#include "v2/filter.h"
#include "v2/motion.h"

#define V2_HANDLE_MAX 0x1fffffu   /* handles are varints of at most 3 bytes */
#define V2_STATE_MAX_RECORDS 255u
#define V2_STATE_RECORD_MAX 96u   /* no record encodes longer (the longest possible is 90) */
#define V2_STATE_HEADER 5u        /* tref (4) + count (1) */

/* Record header byte. */
#define V2_REC_KIND_MASK 0x03u
#define V2_REC_DELTA 0x04u
#define V2_REC_DISCRETE 0x08u
#define V2_REC_ON_GROUND 0x10u
#define V2_REC_PAUSED 0x20u
#define V2_REC_TELEPORT 0x40u

/* Delta field mask: which residuals follow, in this order. */
enum {
    V2_D_LAT = 0, V2_D_LON, V2_D_ALT, V2_D_HDG, V2_D_PITCH, V2_D_BANK,
    V2_D_VN, V2_D_VE, V2_D_VU, V2_D_YAW, V2_D_ACC_ALONG, V2_D_ACC_VERT, V2_D_ROLL, V2_D_PITCH_RATE,
    V2_D_COUNT
};

/* ---- STATE body ----------------------------------------------------------------- */

typedef struct {
    uint8_t *p;
    size_t cap, len;
    unsigned count;
    int err; /* sticky: the body could not be started (cap < 5) */
} v2_state_writer;

/* Start a body at p[0..cap) with reference time tref (records carry t0 as an
 * offset from it; the sender's current network time is a good choice). */
void v2_state_begin(v2_state_writer *w, uint8_t *p, size_t cap, uint32_t tref);
/* Append a full record of m (which must be valid). with_discrete includes the
 * discrete block; leave it out only for a receiver known to hold this
 * aircraft's discrete state already. Returns 0, or -1 when it does not fit
 * or m/handle is invalid; nothing is appended then. */
int v2_state_put_full(v2_state_writer *w, uint32_t handle, const v2_motion *m, int with_discrete);
/* Append m as a delta against `base`, a state the receiver acknowledged
 * (1 <= m->seq - base->seq <= 255). The discrete block is included when it
 * differs from base's, or when force_discrete. Returns 0; -1 when it does not
 * fit or is invalid; -2 when a delta cannot express m (send it full). */
int v2_state_put_delta(v2_state_writer *w, uint32_t handle, const v2_motion *m, const v2_motion *base,
                       int force_discrete);
/* Finish: the body length (0 if nothing was appended). */
size_t v2_state_end(v2_state_writer *w);

/* One decoded record. A full record carries the whole state in m; a delta
 * carries kind, flags, seq, t0 (and the discrete block if has_disc) in m and
 * the residuals in res[]/mask, to be resolved against its baseline. */
typedef struct {
    uint32_t handle;
    uint8_t delta, has_disc;
    uint16_t base_seq; /* delta: the acknowledged baseline it refers to */
    uint16_t mask;     /* delta: bit i set = res[i] present */
    int32_t res[V2_D_COUNT];
    v2_motion m;
} v2_state_rec;

typedef struct {
    const uint8_t *p;
    size_t n, pos;
    uint32_t tref;
    unsigned left;
} v2_state_reader;

/* Open a body: 0, or -1 if malformed (shorter than its header, no records). */
int v2_state_open(v2_state_reader *r, const uint8_t *p, size_t n);
/* Next record: 1 (rec filled), 0 at the end, -1 malformed (stop: the rest of
 * the body is not trusted). A full record's state is validated here. */
int v2_state_next(v2_state_reader *r, v2_state_rec *rec);
/* The complete state of a record. Full: rec->m, with prev_disc (the
 * receiver's last discrete state of this aircraft, or NULL for none) when it
 * has no discrete block. Delta: needs base with base->seq == rec->base_seq.
 * Returns 0, or -1 (missing baseline, or the result is invalid). */
int v2_state_resolve(const v2_state_rec *rec, const v2_motion *base, const v2_discrete *prev_disc, v2_motion *out);

/* ---- DEMAND body ---------------------------------------------------------------- */

#define V2_DEMAND_RECORD_MAX 32u

typedef v2_state_writer v2_demand_writer;

void v2_demand_begin(v2_demand_writer *w, uint8_t *p, size_t cap);
/* Append the demand for the sender's aircraft `handle`. 0 or -1 (no room or
 * invalid demand). */
int v2_demand_put(v2_demand_writer *w, uint32_t handle, const v2_demand *d);
size_t v2_demand_end(v2_demand_writer *w);

typedef struct {
    const uint8_t *p;
    size_t n, pos;
    unsigned left;
} v2_demand_reader;

int v2_demand_open(v2_demand_reader *r, const uint8_t *p, size_t n);
/* 1 (filled), 0 at the end, -1 malformed. Every demand returned is valid. */
int v2_demand_next(v2_demand_reader *r, uint32_t *handle, v2_demand *d);

/* ---- delta baselines -------------------------------------------------------------- */

/* The last 8 states of one aircraft. A sender may delta-code against an
 * acknowledged state only while it is in its own history; a receiver that
 * keeps the last 8 states it received then always holds that baseline. */
#define V2_HIST_N 8u

typedef struct {
    v2_motion s[V2_HIST_N];
    uint8_t n, head; /* head: index of the newest */
} v2_hist;

void v2_hist_init(v2_hist *h);
/* Add a state; one with a seq already held replaces it. */
void v2_hist_put(v2_hist *h, const v2_motion *m);
const v2_motion *v2_hist_find(const v2_hist *h, uint16_t seq);
const v2_motion *v2_hist_newest(const v2_hist *h);

/* ---- latest-state reliability --------------------------------------------------- */

/* Per (destination, aircraft) slot. The newest state of each aircraft is
 * resent until acknowledged; older states are never resent. */
#define V2_LSR_HAVE_NEWEST 0x01u
#define V2_LSR_HAVE_ACKED 0x02u
#define V2_LSR_IN_FLIGHT 0x04u  /* newest sent, outcome unknown */
#define V2_LSR_NEEDS_SEND 0x08u /* newest not sent, or its packet was lost */

typedef struct {
    uint64_t pkt;   /* packet that last carried the newest state */
    uint16_t newest, acked;
    uint8_t flags;
} v2_lsr_entry;

typedef struct {
    uint64_t pkt;
    uint32_t slot;
    uint16_t seq;
} v2_lsr_rec;

/* Caller-provided storage: one entry per aircraft slot and a ring of the
 * (packet, slot, seq) records sent and not yet resolved. "Packet" is any
 * identifier that rises with every datagram sent and that the transport's
 * acked/lost report names again: the transport's datagram cookie, assigned
 * in increasing order, serves. When the ring is
 * full the oldest record is forgotten as if its packet were lost. */
typedef struct {
    v2_lsr_entry *ent;
    size_t nent;
    v2_lsr_rec *ring;
    size_t cap, head, len; /* ring[head] is the oldest */
} v2_lsr;

void v2_lsr_init(v2_lsr *l, v2_lsr_entry *ent, size_t nent, v2_lsr_rec *ring, size_t cap);
/* Forget a slot (the aircraft left or was rebound). */
void v2_lsr_clear(v2_lsr *l, size_t slot);
/* A new state `seq` of slot's aircraft exists: it is now the one to deliver.
 * Returns 0, -1 for a bad slot or a seq not newer than the current newest. */
int v2_lsr_new_state(v2_lsr *l, size_t slot, uint16_t seq);
/* The newest state of slot was put into packet pkt (packet numbers rise).
 * Returns 0 or -1 (bad slot, nothing to send, or pkt not newer). */
int v2_lsr_sent(v2_lsr *l, size_t slot, uint64_t pkt);
/* The transport learned that pkt arrived / was lost. */
void v2_lsr_acked(v2_lsr *l, uint64_t pkt);
void v2_lsr_lost(v2_lsr *l, uint64_t pkt);
/* 1 if slot's newest state must go into the next packet. */
int v2_lsr_needs_send(const v2_lsr *l, size_t slot);
/* The newest acknowledged state of slot: 1 and *seq, or 0 if none. */
int v2_lsr_acked_seq(const v2_lsr *l, size_t slot, uint16_t *seq);

#endif

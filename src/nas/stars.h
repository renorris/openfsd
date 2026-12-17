/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The STARS display's records in their MessagePack form (arrays in key
 * order), what the client sends with its commands, and the entry grammar of
 * the command line, for the nas engine's STARS module (stars.c).
 *
 * Pure: no I/O, no globals. Enumerations travel by member name on the hub
 * and by number on the UDP side channel: writers take NAS_ENC_HUB or
 * NAS_ENC_UDP.
 */
#ifndef OPENFSD_NAS_STARS_H
#define OPENFSD_NAS_STARS_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/msgpack.h"
#include "nas/facility.h"

enum { NAS_ENC_HUB, NAS_ENC_UDP };

/* Topic categories and entity kinds by number (the UDP side channel's form). */
#define NAS_TOPIC_STARS_TRACKS 22
#define NAS_ENTITY_STARS_TRACK 22

/* Track owner kinds. */
enum { NAS_OWNER_OTHER = 0, NAS_OWNER_ERAM = 1, NAS_OWNER_STARS = 2 };

/* Transponder flags. */
#define NAS_XPDR_STANDBY 0x1u
#define NAS_XPDR_A 0x2u
#define NAS_XPDR_C 0x4u
#define NAS_XPDR_IDENT 0x8u

/* Special purpose codes (flags). */
#define NAS_SPC_HJ 0x1u
#define NAS_SPC_RF 0x2u
#define NAS_SPC_EM 0x4u
#define NAS_SPC_LL 0x8u
#define NAS_SPC_MI 0x10u

/* Voice types. */
enum { NAS_VOICE_UNKNOWN, NAS_VOICE_FULL, NAS_VOICE_RECEIVE, NAS_VOICE_TEXT };

/* Point-out status. */
enum { NAS_PO_PENDING, NAS_PO_ACCEPTED, NAS_PO_REJECTED };

#define NAS_STARS_HIST 10    /* history positions kept and sent per track */
#define NAS_STARS_SHARED 16  /* per-TCP display states sent per track */

/* A TCP (terminal control position) as the client knows it. */
typedef struct {
    int subset;
    const char *sector;
    const char *id;
    const char *parent;    /* NULL: nil */
    const char *terminal;  /* NULL: nil */
} nas_stars_tcp;

/* Who owns a track, or is offered it. */
typedef struct {
    const char *callsign;
    const char *facility;  /* NULL: nil */
    int has_subset, subset;
    const char *sector;    /* NULL: nil */
    int type;              /* NAS_OWNER_* */
} nas_track_owner;

/* The display state one TCP keeps on a track (highlight, forced full data
 * block, leader, query, ...): kept as the client sent it and echoed. */
typedef struct {
    char tcp_id[NAS_ID_MAX + 1];  /* "" unused */
    uint8_t force_fdb, highlighted, prev_owned, recent_po;
    uint8_t leader;               /* 1..9 as on a keypad, 5 the default */
    uint8_t tpa_type;             /* 0 none .. 5 */
    double tpa_size;
    int has_query;
    int64_t query_s;
    uint32_t query_ns;
} nas_stars_shared;

typedef struct {
    int64_t s;  /* unix seconds */
    double lat, lon;
} nas_stars_hist;

/* A STARS track. Strings NULL are nil; history newest first. */
typedef struct {
    const char *id;
    const char *aircraft_id;
    const nas_stars_hist *hist;
    size_t nhist;
    double lat, lon;
    int has_alt, alt;            /* hundreds of feet */
    int has_temp, temp;          /* hundreds of feet */
    int has_beacon, beacon;      /* the four octal digits read as decimal */
    int dup_beacon;
    unsigned spcs;               /* NAS_SPC_* forced on */
    unsigned xpdr;               /* NAS_XPDR_* */
    int has_gs, gs;              /* knots */
    int has_trk;
    double trk;                  /* degrees true */
    int voice;                   /* NAS_VOICE_* */
    const char *sp1;
    int sp1_cleared;
    const char *sp2;
    const nas_track_owner *owner, *peer;
    int has_po;
    nas_stars_tcp po_to, po_from;
    int po_status;               /* NAS_PO_* */
    const nas_stars_shared *shared;
    size_t nshared;
} nas_stars_track;

void nas_put_stars_tcp(buf *b, const nas_stars_tcp *t);
void nas_put_track_owner(buf *b, const nas_track_owner *o, int enc);
void nas_put_stars_track(buf *b, const nas_stars_track *t, int enc);
/* One TCP's consolidation: owner NULL when it is not consolidated into
 * another; children consolidated into it; basic: consolidated, but it still
 * owns its tracks; defaults: the TCPs whose default consolidation leads to
 * it. */
void nas_put_stars_consolidation(buf *b, const nas_stars_tcp *tcp, const nas_stars_tcp *owner,
                                 const nas_stars_tcp *children, size_t nchildren, int basic,
                                 const nas_stars_tcp *defaults, size_t ndefaults);
void nas_put_stars_readout(buf *b, const nas_stars_tcp *tcp, const char *const *lines, size_t n);
/* A command's result: no display error is success. */
void nas_put_stars_result(buf *b, const char *display_error, const char *log_error);
/* A UDP entity update up to the entity's record, which the caller appends:
 * [3, [topic, [entity, <record>]]]. */
void nas_put_udp_entity_head(buf *b, int category, const char *facility, int has_subset, int64_t subset,
                             const char *sector, int entity);

/* ---- from the client --------------------------------------------------------------- */

/* Command types, by number. */
enum {
    NAS_SC_IMPLIED = 0,
    NAS_SC_MULTIFUNC = 2,
    NAS_SC_HANDOFF = 10,
    NAS_SC_INITIATE = 11,
    NAS_SC_TERMINATE = 12,
    NAS_SC_FLIGHT_DATA = 13,
    NAS_SC_VFR_PLAN = 14,
    NAS_SC_CONFLICT_ALERT = 15,
    NAS_SC_REPOSITION = 16,
    NAS_SC_COORDINATION = 18,
    NAS_SC_COUNT = 19
};

typedef struct {
    int has_track;
    char track[NAS_ID_MAX + 1];
    int has_loc;
    double lat, lon;
} nas_stars_click;

typedef struct {
    char facility[NAS_ID_MAX + 1];
    int has_subset, subset;
    char sector[16];
    int type;                   /* NAS_SC_* */
    char text[256];             /* as typed ("" none) */
    nas_stars_click click[2];
    int invert;
} nas_stars_cmd;

int nas_read_stars_cmd(mp_reader *r, nas_stars_cmd *out);

typedef struct {
    char facility[NAS_ID_MAX + 1];
    char track_id[NAS_ID_MAX + 1];
    char aircraft_id[16];
    nas_stars_shared st;        /* st.tcp_id: the TCP it belongs to */
} nas_stars_shared_update;

int nas_read_stars_shared(mp_reader *r, nas_stars_shared_update *out);

/* ---- the entry grammar ------------------------------------------------------------ */

enum {
    NAS_SE_EMPTY,   /* nothing typed */
    NAS_SE_TCP,     /* a TCP: "1D", or "D" in the display's own subset (subset -1) */
    NAS_SE_ALT,     /* three digits: an altitude in hundreds of feet */
    NAS_SE_SP2,     /* '+' and text: the second scratchpad ("+" alone clears it) */
    NAS_SE_CLEAR,   /* '.': clear the scratchpad */
    NAS_SE_UNABLE,  /* "UN": reject a point-out */
    NAS_SE_WORD,    /* any other token: a scratchpad, a callsign */
    NAS_SE_BAD
};

typedef struct {
    int kind;       /* NAS_SE_* */
    int subset;     /* NAS_SE_TCP; -1: the display's own */
    char sector[8];
    int pointout;   /* NAS_SE_TCP, NAS_SE_WORD: followed by '*' */
    int alt;        /* NAS_SE_ALT */
    char text[16];  /* the token as typed (without '*' and '+') */
    char acid[16];  /* a second token naming the aircraft, "" none */
} nas_stars_entry;

/* Classify an entry: one token, optionally followed by an aircraft id.
 * Returns the kind (also in out->kind). */
int nas_stars_parse(const char *text, nas_stars_entry *out);

#endif

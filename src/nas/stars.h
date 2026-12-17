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

/* A line number and a conflict alert pair. */
void nas_put_stars_line(buf *b, const char *aircraft_id, int number);
void nas_put_stars_conflict(buf *b, const char *id, const char *track_a, const char *track_b, int acknowledged);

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
    int unsupported;             /* a block with no target */
    int has_alt, alt;            /* hundreds of feet */
    int has_rep, rep;            /* pilot-reported, hundreds of feet */
    int has_temp, temp;          /* hundreds of feet */
    int req_shown;               /* show the requested altitude */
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
    const nas_track_owner *owner, *peer, *redirected_by;
    int has_po;
    nas_stars_tcp po_to, po_from;
    int po_status;               /* NAS_PO_* */
    int modec_off, msaw_off, ca_off, dup_off;
    int gleader;                 /* 1..9, 0 none */
    const nas_stars_tcp *forced; /* forced quick look at these TCPs */
    size_t nforced;
    const nas_stars_shared *shared;
    size_t nshared;
    /* automation */
    int adsb;                    /* the target broadcasts its aircraft id */
    int coast;                   /* NAS_COAST_* */
    int atpa;                    /* NAS_ATPA_* cone (starsgeo.h), 0 none */
    const char *atpa_target;     /* the track it follows */
    double atpa_sep;             /* the in-trail minimum, nm */
    const char *const *atpa_alert; /* TCPs ("1A") shown its alert and warning cones */
    size_t natpa_alert;
    const char *const *atpa_monitor; /* and its monitor cone */
    size_t natpa_monitor;
} nas_stars_track;

/* Coast phases. */
enum { NAS_COAST_NONE, NAS_COAST_1, NAS_COAST_2 };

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
typedef struct {
    nas_stars_tcp tcp;
    int auto_ack;
} nas_stars_coord_recv;

typedef struct {
    const char *id;
    const char *aircraft_id;
    int status;                  /* NAS_CO_* order: Unsent .. VoidUnacknowledged */
    const char *message;
    int64_t expire_s;            /* unix seconds, 0 none */
    nas_stars_tcp origin;
    const char *exit_fix;
    int auto_release;
} nas_stars_coord_item;

void nas_put_stars_coord_list(buf *b, const char *id, const nas_stars_coord_recv *recv, size_t nrecv,
                              const nas_stars_coord_item *items, size_t nitems, int enc);
void nas_put_stars_config_item(buf *b, const char *plan, const char *terminal_sector);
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

/* ---- the command grammar ---------------------------------------------------------- */

/* Display errors (the client shows them upper case). */
#define NAS_E_FORMAT "FORMAT"
#define NAS_E_NO_FLIGHT "NO FLIGHT"
#define NAS_E_ILL_TRK "ILL TRK"
#define NAS_E_ILL_POS "ILL POS"
#define NAS_E_ILL_FNCT "ILL FNCT"
#define NAS_E_ILL_CODE "ILL CODE"
#define NAS_E_DUP_ID "DUP NEW ID"
#define NAS_E_NOT_ACTIVE "NOT ACTIVE"

enum {
    NAS_SX_NONE,
    NAS_SX_CLICK,        /* a click with nothing typed */
    NAS_SX_HANDOFF,      /* id (ho_kind ...), flid or the clicked track; also_sp */
    NAS_SX_POINTOUT,     /* id* */
    NAS_SX_UNABLE,       /* UN: reject a point-out */
    NAS_SX_STARSTAR,     /* ** alone: a point-out taken as a handoff, or quick look at our TCP */
    NAS_SX_FQL,          /* **TCP..., **ALL (all), or **FLID TCP... (flid) */
    NAS_SX_SP1,          /* val ("" clears) */
    NAS_SX_SP2,
    NAS_SX_REPALT,       /* alt: pilot-reported altitude (0 clears) */
    NAS_SX_TEMPALT,      /* alt: assigned (temporary) altitude (0 removes) */
    NAS_SX_REQALT,       /* alt: requested altitude (the plan's) */
    NAS_SX_CODE,         /* code: the assigned code */
    NAS_SX_TYPE,         /* type, equip */
    NAS_SX_SPC,          /* spc: force or un-force */
    NAS_SX_MODEC,        /* Mode C display on or off */
    NAS_SX_ASSOC,        /* aid [code]: force association; also_sp */
    NAS_SX_UNSUP,        /* aid at a location: an unsupported data block */
    NAS_SX_INIT,         /* start track [flid] */
    NAS_SX_TERM,         /* drop track [flid | all] */
    NAS_SX_HO_ANSWER,    /* accept a handoff offered, or recall ours [flid] */
    NAS_SX_HO_NEAREST,   /* accept the pending handoff nearest the centre */
    NAS_SX_FDATA,        /* abbreviated plan: aid, has_code, has_sp1 (val), has_sp2 (val2), type, has_alt, rules */
    NAS_SX_VFR,          /* VFR plan: aid, dep, dest, type, equip, has_alt */
    NAS_SX_VOICE,        /* voice: V R T */
    NAS_SX_CA,           /* conflict alerts on or off [flid] */
    NAS_SX_RPOS_FLID,    /* move flid's block onto the clicked track */
    NAS_SX_RPOS_LOC,     /* move the clicked track's block to the second click's location */
    NAS_SX_RPOS_TRACK,   /* move the clicked unsupported block onto the second clicked track */
    NAS_SX_GLEADER,      /* leader: the track's global leader direction [flid] */
    NAS_SX_CONSOL_SELF,  /* take our TCP back */
    NAS_SX_CONSOL,       /* tcps[0] receives tcps[1]; all: full */
    NAS_SX_COORD,        /* [list] flid [/ [line] [text]] | line | text; nothing: acknowledge the only one */
    NAS_SX_COORD_AUTO,   /* list A* (all) / M* */
    NAS_SX_CLEAR_PREVIEW /* <MF>I* */
};

/* How a handoff id names its receiver. */
enum { NAS_HO_NONE, NAS_HO_TCP, NAS_HO_ARTCC, NAS_HO_STARS };

#define NAS_SX_TOKENS 16
#define NAS_SX_TCPS 10

/* Special purpose codes forced by hand (also NAS_SPC_HJ .. NAS_SPC_MI). */
#define NAS_SPC_CA 0x20u
#define NAS_SPC_LA 0x40u
#define NAS_SPC_OD 0x80u
#define NAS_SPC_ME 0x100u
#define NAS_SPC_MF 0x200u
#define NAS_SPC_LN 0x400u

typedef struct {
    int type;               /* NAS_SC_* */
    const char *text;       /* upper case, delta as '`' */
    int click_track, click_loc;   /* the first click: on a track, on the scope */
    int click2_track, click2_loc; /* the second */
    int allow4;             /* four-character scratchpads */
    int (*is_list)(void *ctx, const char *id); /* an adapted list id */
    void *ctx;
} nas_sx_in;

typedef struct {
    int act;                /* NAS_SX_* */
    int also_sp;            /* or scratchpad 1 (val), if the first reading names nothing */
    char flid[16];          /* the flight named ("" the clicked one) */
    char aid[16];
    char id[40];            /* a handoff or point-out id as typed */
    int ho_kind;            /* NAS_HO_* */
    int subset;             /* NAS_HO_TCP, NAS_HO_STARS: -1 the display's own */
    char sector[8];         /* NAS_HO_TCP, NAS_HO_STARS; NAS_HO_ARTCC: two digits */
    char ho_letter;         /* NAS_HO_ARTCC, or a lone letter that may be one */
    int ho_number;          /* NAS_HO_STARS */
    char val[40], val2[8];  /* scratchpads, message text */
    int has_sp1, has_sp2, has_text;
    int alt, has_alt;       /* hundreds of feet */
    int code, has_code;     /* octal */
    char type[8], equip[2];
    char dep[8], dest[8];
    char rules;             /* abbreviated plan: 'V', 'P', 'E', 0 none */
    unsigned spc;
    int voice;              /* 'V' 'R' 'T' */
    int leader;             /* 1..9 */
    int all;
    char tcps[NAS_SX_TCPS][8];
    int ntcp;
    char list[8];
    int hold, reorder, line;
} nas_sx;

/* Parse a command: NULL, or the display error. */
const char *nas_sx_parse(const nas_sx_in *in, nas_sx *out);
int nas_sx_scratchpad_ok(const char *s, int allow4);
int nas_sx_aid_ok(const char *s);
/* A TCP as typed: subset (-1 none) and sector. */
int nas_sx_tcp(const char *s, int *subset, char *sector, size_t cap);
/* A special purpose code's flag by its id ("HJ"), 0 none. */
unsigned nas_sx_spc(const char *s);
int nas_vfr_type(const char *s, nas_sx *o);

#endif

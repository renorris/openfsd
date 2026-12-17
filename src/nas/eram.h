/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The ERAM display's records in their MessagePack form (arrays in key
 * order), the messages the client sends, and their grammar, for the nas
 * engine's ERAM module (eram.c).
 *
 * Pure: no I/O, no globals. Enumerations travel by member name on the hub
 * and by number on the UDP side channel (NAS_ENC_HUB / NAS_ENC_UDP, as for
 * STARS). Altitudes are in hundreds of feet; beacon codes are the four
 * octal digits read as a decimal number.
 */
#ifndef OPENFSD_NAS_ERAM_H
#define OPENFSD_NAS_ERAM_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/msgpack.h"
#include "nas/stars.h"

/* Topic categories and entity kinds by number (the UDP side channel's form). */
#define NAS_TOPIC_ERAM_TARGETS 14
#define NAS_TOPIC_ERAM_HISTORIES 15
#define NAS_TOPIC_ERAM_TRACKS 16
#define NAS_ENTITY_ERAM_TARGET 12
#define NAS_ENTITY_ERAM_HISTORY 13
#define NAS_ENTITY_ERAM_TRACK 14

/* Target symbols. */
enum {
    NAS_ESYM_PRIMARY = 0,       /* uncorrelated primary (strong) */
    NAS_ESYM_PRIMARY_WEAK = 1,
    NAS_ESYM_CORR_PRIMARY = 2,
    NAS_ESYM_BEACON = 3,        /* uncorrelated beacon (below the conflict alert floor) */
    NAS_ESYM_CORR_BEACON = 4,
    NAS_ESYM_REDUCED = 5,       /* correlated, in reduced separation airspace */
    NAS_ESYM_IDENT = 6,
    NAS_ESYM_MCI = 7,           /* Mode C intruder: uncorrelated, above the floor */
    NAS_ESYM_VFR = 8            /* code 1200 below the floor */
};

/* Data block formats. */
enum { NAS_EDB_UNPAIRED_LDB, NAS_EDB_PAIRED_LDB, NAS_EDB_FDB, NAS_EDB_CDB };

/* Continuous range readout colours. */
enum { NAS_CRR_GREEN, NAS_CRR_CORAL, NAS_CRR_WHITE, NAS_CRR_YELLOW };

/* Distance reference indicators (halos). */
enum { NAS_HALO_NONE, NAS_HALO_STANDARD, NAS_HALO_REDUCED };

#define NAS_ERAM_LEADER_DEFAULT 5   /* direction: as on a keypad, 5 the default */
#define NAS_ERAM_LENGTH_DEFAULT 5   /* length 0..3, 5 the display's default */

/* A radar target. */
typedef struct {
    const char *aircraft_id;
    const char *adsb_id;         /* the broadcast flight id (NULL none) */
    int has_beacon, beacon;
    int has_alt, alt;
    int has_vs, vs;              /* only its sign matters */
    double lat, lon;
    int has_gs, gs;              /* knots */
    int has_trk;
    double trk;                  /* degrees true */
    int symbol;                  /* NAS_ESYM_* */
    int blink_spc;
} nas_eram_target;

/* A sector: facility, optional subset (STARS), sector id. */
typedef struct nas_sector_spec {
    const char *facility;
    int has_subset, subset;
    const char *sector;
} nas_sector_spec;

typedef struct {
    const char *id;
    nas_sector_spec from, to;
    int acknowledged;
} nas_eram_pointout;

/* A system track. Strings NULL are nil. */
typedef struct {
    const char *aircraft_id;
    int correlated;              /* paired with a flight plan */
    int status;                  /* NAS_ETS_* */
    const nas_track_owner *owner; /* never NULL */
    double lat, lon;
    int has_alt, alt;
    int reached;                 /* reached its assigned altitude */
    int has_gs, gs;
    int has_trk;
    double trk;
    int voice;                   /* NAS_VOICE_* */
    const nas_track_owner *handoff_peer, *recent_peer;
    int recent_forced;           /* the recent handoff was a /OK take */
    const nas_eram_pointout *po;
    size_t npo;
    int has_cera, cera;          /* controller-entered reported altitude */
    int has_local, local;        /* local interim */
    int has_interim, interim;
    int has_proc, proc;          /* procedure altitude */
    const char *scratchpad, *heading, *speed;
    const char *const *on_freq;  /* sector ids */
    size_t non_freq;
} nas_eram_track;

/* A data block, for one sector. */
typedef struct {
    const char *id;
    const char *aircraft_id;
    int format;                  /* NAS_EDB_* */
    int leader;                  /* 1..9 */
    int length;                  /* 0..3, or 5 */
    int suppress_4th;
    int dwell;
    int conflict;                /* NAS_ECS_* */
    int halo;                    /* NAS_HALO_* */
    const char *crr;             /* the CRR group (NULL none) */
} nas_eram_block;

/* Track status, conflict status. */
enum { NAS_ETS_NORMAL, NAS_ETS_COASTING, NAS_ETS_FROZEN };
enum { NAS_ECS_NONE, NAS_ECS_CONTROLLED, NAS_ECS_UNCONTROLLED };

/* A target history entry. */
typedef struct {
    const char *id;
    const char *aircraft_id;
    int64_t at_s;                /* unix seconds */
    int has_beacon, beacon;
    double lat, lon;
    int has_alt, alt;
    int symbol;
} nas_eram_hist;

void nas_put_sector_spec(buf *b, const nas_sector_spec *s);
void nas_put_eram_target(buf *b, const nas_eram_target *t, int enc);
void nas_put_eram_track(buf *b, const nas_eram_track *t, int enc);
void nas_put_eram_block(buf *b, const nas_eram_block *d, int enc);
void nas_put_eram_hist(buf *b, const nas_eram_hist *h, int enc);
void nas_put_eram_sector_config(buf *b, int vector_minutes, int crr_color, int enc);
/* Route lines, CRR groups, conflicts (per sector, per sector, per ARTCC),
 * and the NEXRAD picture (data: a PNG, empty when there is no weather). */
void nas_put_eram_route_line(buf *b, const char *aid, const double (*pt)[2], size_t n, int to_term);
void nas_put_eram_crr_group(buf *b, const char *label, int color, double lat, double lon, int enc);
void nas_put_eram_conflict(buf *b, const char *id, const char *a, const char *c);
void nas_put_nexrad(buf *b, const uint8_t *data, size_t len, double top, double left, int width, int height);
/* A message's result: feedback lines, and text for the response area
 * (NULL: leave it). */
void nas_put_eram_result(buf *b, int ok, const char *const *feedback, size_t n, const char *response);

/* ---- from the client --------------------------------------------------------------- */

#define NAS_ERAM_MAX_ELEMENTS 16
#define NAS_ERAM_TOKEN_MAX 64

/* One element of a message: a typed token or a pick. */
typedef struct {
    int is_pick;
    char text[NAS_ERAM_TOKEN_MAX];   /* the token, or the picked aircraft ("" a place only) */
    int has_loc;
    double lat, lon;
} nas_eram_element;

typedef struct {
    int dside;
    nas_eram_element el[NAS_ERAM_MAX_ELEMENTS];
    size_t n;
    int too_long;                    /* more elements, or a longer token, than kept */
    int invert;                      /* swap the keypad's top and bottom rows */
} nas_eram_msg;

int nas_read_eram_msg(mp_reader *r, nas_eram_msg *out);
int nas_read_eram_sector_config(mp_reader *r, int *vector_minutes, int *crr_color);
/* A CRR colour (by name or number). */
int nas_read_crr_color(mp_reader *r, int64_t *color);

/* ---- the message grammar ------------------------------------------------------------ */

enum {
    NAS_EM_BAD,          /* err says why */
    NAS_EM_UNSUPPORTED,  /* (unused: undocumented message types are FORMAT) */
    NAS_EM_PICK,         /* [/OK] <flid>: accept or recall a handoff (/OK: take the track), else toggle its block */
    NAS_EM_HANDOFF,      /* <sector> <flid> */
    NAS_EM_ASSIGNED,     /* QZ, or an altitude alone: the assigned altitude */
    NAS_EM_INTERIM,      /* QQ: interim (R: and reported), local interim (L), procedure (P) */
    NAS_EM_REPORTED,     /* QR: controller-entered reported altitude */
    NAS_EM_LEADER,       /* n, /n, n/n */
    NAS_EM_HSF,          /* QS with data: heading, speed, free text */
    NAS_EM_HSF_TOGGLE,   /* QS <flid>: show or hide the fourth line */
    NAS_EM_POINTOUT,     /* QP <sector> <flid> */
    NAS_EM_PO_ACK,       /* QP A [<sector>] <flid> */
    NAS_EM_TRACK_START,  /* QT [<location>] <acid> */
    NAS_EM_TRACK_DROP,   /* QX [/OK] <flid> */
    NAS_EM_READOUT,      /* QF <flid>, AM <flid> */
    NAS_EM_BEACON,       /* QB [<code>] <flid> */
    NAS_EM_ON_FREQ,      /* [QN] // <flid>, //<flid> */
    NAS_EM_DM,           /* DM <acid>: the departure message (activates the plan) */
    NAS_EM_PO_LDB,       /* QP <flid>: the block back to limited after a point-out */
    NAS_EM_HALO,         /* QP J|T <flid> */
    NAS_EM_FREEZE,       /* QH F <location> <flid> */
    NAS_EM_ROUTE_SHOW,   /* QU [<minutes>|/M] <flid>[/<flid>...] */
    NAS_EM_ROUTE_CLEAR,  /* QU <flid>[/<flid>...], QU */
    NAS_EM_DIRECT,       /* QU [/OK] <fix|location>... <flid> */
    NAS_EM_QUICKLOOK,    /* QL [<sector>...] */
    NAS_EM_CRR,          /* LF <location> [<label>] [<aircraft>...] */
    NAS_EM_CRR_TOGGLE,   /* LF <label> <aircraft>... */
    NAS_EM_RANGE,        /* LA <location|track> <location> [/<speed>|T/<speed>|T] */
    NAS_EM_RANGE_FIX,    /* LB <fix>[/<speed>] <location|track> */
    NAS_EM_SPEED_ADJ,    /* LC <fix>/<hhmm> <track> */
    NAS_EM_AMEND,        /* AM <flid> <field> <value> [...] */
    NAS_EM_VFR_PLAN,     /* VP <type> <route> <flid> */
    NAS_EM_TRANSFER,     /* RF <flid> <facility> */
    NAS_EM_EQUIP,        /* QB <equipment suffix> <flid> */
    NAS_EM_VOICE         /* QB /V|/R|/T <flid> */
};

/* Altitude kinds. */
enum { NAS_EA_PLAIN, NAS_EA_LOCAL, NAS_EA_PROC, NAS_EA_VFR, NAS_EA_OTP, NAS_EA_BLOCK };

/* A location in a message. */
enum { NAS_EW_NONE, NAS_EW_POINT, NAS_EW_TOKEN, NAS_EW_TRACK };
typedef struct {
    int kind;                        /* NAS_EW_* */
    double lat, lon;                 /* POINT, TRACK: where it was picked */
    char text[NAS_ERAM_TOKEN_MAX];   /* TOKEN: a fix, FRD or latitude/longitude ("//" gone); TRACK: the aircraft */
} nas_eram_where;

/* AM fields by number. */
enum { NAS_AM_TYP = 3, NAS_AM_BCN = 4, NAS_AM_SPD = 5, NAS_AM_ALT = 8, NAS_AM_RTE = 10, NAS_AM_RMK = 11 };
#define NAS_ERAM_AM_MAX 6
#define NAS_ERAM_CRR_ACS 4           /* aircraft one LF message may name */

/* Fourth-line items in a QS message: 0 untouched, 1 set, -1 delete. */
typedef struct {
    int kind;                        /* NAS_EM_* */
    const char *err;                 /* NAS_EM_BAD: the feedback */
    char code[3];                    /* the message type typed ("" implied) */
    int ok;                          /* a logic check override (/OK; /TT or /// for QQ) */
    char flid[NAS_ERAM_TOKEN_MAX];   /* the flight: typed or picked ("/" between several) */
    int flid_pick;
    char sector[16];                 /* handoff and point-out target, as typed */
    int alt_kind;                    /* NAS_EA_* */
    int has_alt, alt;                /* has_alt 0: delete (VFR, OTP: no altitude) */
    int low;                         /* NAS_EA_BLOCK: the floor (alt the ceiling) */
    int with_cera;                   /* QQ R: the reported altitude too */
    int leader, length;              /* -1 unchanged */
    int set_heading, set_speed, set_text;
    char heading[8], speed[8], text[16];
    char po_id[NAS_ERAM_TOKEN_MAX];  /* "" none */
    int has_beacon, beacon;          /* QB, AM BCN: a code typed (decimal form) */
    int halo;                        /* QP J 1, QP T 2 */
    char equip;                      /* QB: the equipment suffix letter */
    char voice;                      /* QB: 'V', 'R' or 'T' */
    int minutes;                     /* QU: -1 the default, 0 the whole route */
    nas_eram_where where[NAS_ERAM_MAX_ELEMENTS]; /* locations, in order */
    size_t nwhere;
    char sectors[NAS_ERAM_MAX_ELEMENTS][16]; /* QL */
    size_t nsectors;
    char label[8];                   /* LF: the group ("" the fix's name) */
    char acs[NAS_ERAM_CRR_ACS][NAS_ERAM_TOKEN_MAX]; /* LF: aircraft (ids, CIDs or codes) */
    int ac_pick[NAS_ERAM_CRR_ACS];
    size_t nacs;
    int has_speed, speed_kt, bearing_true; /* LA, LB */
    int hhmm;                        /* LC: the time (-1 none) */
    char fix[NAS_ERAM_TOKEN_MAX];    /* LB, LC */
    struct {
        int field;                   /* NAS_AM_* */
        char value[400];             /* as typed (RMK: without the ++) */
    } am[NAS_ERAM_AM_MAX];
    size_t nam;
    char type[24];                   /* VP */
    char route[600];                 /* VP: the route, elements separated by spaces */
    char facility[16];               /* RF */
} nas_eram_cmd;

/* Classify a message (keypad inversion applied to leader directions). */
int nas_eram_parse(const nas_eram_msg *m, nas_eram_cmd *out);

/* ---- the fourth line on a shared scratchpad ---------------------------------------- */

/* Every controller client keeps one scratchpad per aircraft; headings and
 * speeds travel in it in the common forms ("H270", "S250", "0.79"). The
 * ERAM fourth line keeps the latest of each kind. */
enum { NAS_HSF_TEXT, NAS_HSF_HEADING, NAS_HSF_SPEED };

typedef struct {
    char heading[8], speed[8], text[65];
} nas_eram_hsf;

/* What a scratchpad text holds; for headings and speeds, the display form
 * in out ("H270", "20L", "PH", "S250+", "M79"). */
int nas_eram_hsf_class(const char *s, char *out, size_t cap);
/* The fourth line after the scratchpad went from before to after (an
 * empty one clears the item the scratchpad held). */
void nas_eram_hsf_apply(nas_eram_hsf *h, const char *before, const char *after);
/* The scratchpad text for a display-form speed ("M79" -> "0.79"). */
void nas_eram_speed_wire(const char *display, char *out, size_t cap);

#endif

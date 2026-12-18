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
 *   STARS_LINE  a flight's line number (STARS facility; key: aircraft id).
 *   STARS_COAST a coasting track (STARS facility; key: its track id).
 *   STARS_CA    a conflict alert pair (STARS facility; key: the two track
 *               ids, "a/b" in order).
 *   STARS_ATPA  a trailing track's ATPA state (STARS facility; key: its
 *               track id).
 * Fields a reader does not know (a later version's, appended) are kept as
 * they came and written back with the record.
 *
 * Pure: no I/O, no globals, no clocks.
 */
#ifndef OPENFSD_ATC_NASREC_H
#define OPENFSD_ATC_NASREC_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"
#include "atc/facility.h"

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

#define NAS_REC_TAIL_MAX 512        /* unknown trailing fields kept per record */
#define NAS_REC_VALUE_MAX 6144u     /* a record value (v2 FACILITY_DATA) at most */
#define NAS_FQL_MAX 16              /* TCPs a track's forced quick look may name */
#define NAS_FQL_ID 48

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
    /* STARS data block state (appended in 6d) */
    int16_t rep_alt;                /* pilot-reported altitude, hundreds of feet, -1 none */
    uint8_t modec_off;              /* the Mode C altitude is not displayed */
    uint8_t ca_off;                 /* conflict alerts inhibited */
    int32_t dup_ok;                 /* duplicate code inhibited while it squawks this code (octal), -1 none */
    uint16_t spcs;                  /* special purpose codes forced on (NAS_SPC_*) */
    uint8_t gleader;                /* global leader direction 1..9, 0 none */
    uint8_t nfql;                   /* forced quick look at these TCPs (ids) */
    char fql[NAS_FQL_MAX][NAS_FQL_ID];
    uint64_t rd_by, rd_to;          /* a redirected handoff: who redirected it, to whom */
    uint8_t sp_has[2];              /* scratchpad undo, scratchpads 1 and 2: the last entry */
    char sp_last[2][8];             /*   made ("" a clear) and the value before it */
    char sp_before[2][8];
    uint8_t req_shown;              /* the requested altitude is shown in the data block */
    /* STARS automation (appended in 6e) */
    uint8_t sprules;                /* scratchpad rules applied: 1 primary, 2 secondary */
    /* ERAM (appended in 6f) */
    uint8_t ho_forced;              /* the last handoff (ho_from -> ho_to) was a /OK take */
    uint32_t hsf_ms;                /* network time the fourth line (heading, speed, text, pad,
                                       pad_under) last changed: readers take those fields from the
                                       copy that changed them last, not the newest write (0 never;
                                       an older writer's copy: its at_ms) */
    nas_rec_tail tail;
} nas_trackrec;

void nas_trackrec_init(nas_trackrec *r);
void nas_put_trackrec(buf *b, const nas_trackrec *r);
int nas_read_trackrec(slice v, nas_trackrec *r);
/* Same content (the write time aside)? */
int nas_trackrec_same(const nas_trackrec *a, const nas_trackrec *b);

/* The copies of one callsign's NAS_TRACK (one per ARTCC that wrote it) as
 * one record: the newest by at_ms (ties: the higher writer), with the
 * fourth line (heading, speed, text, pad) from the copy that changed it
 * last (newest hsf_ms), so a write of other fields from a view that had
 * not seen that change yet does not undo it; `local` from the reader's own
 * ARTCC's copy (-1 none). */
typedef struct {
    nas_trackrec out, hsf;
    uint64_t best_writer, hsf_writer;
    int found, local_found;
    int16_t local;
} nas_trk_fold;
void nas_trk_fold_init(nas_trk_fold *f);
void nas_trk_fold_add(nas_trk_fold *f, const nas_trackrec *t, uint64_t writer, int own_artcc);
int nas_trk_fold_end(nas_trk_fold *f, nas_trackrec *out); /* 1 found (*out), else 0 (*out empty) */
/* A write of r over cur (NULL: none yet): its fourth-line stamp (now when
 * the fourth line changes, else cur's). */
void nas_trk_stamp_hsf(const nas_trackrec *cur, nas_trackrec *r, uint32_t now_ms);
/* Scratchpad 1 as STARS shows it: the shared scratchpad, unless the ERAM
 * fourth line put its item there (then the one it replaced). */
const char *nas_sp1_visible(const char *wire, const nas_trackrec *r);
/* A scratchpad entry with undo: entering the value last entered restores
 * the one before it ("" is a clear). which 0 or 1; cur the scratchpad now.
 * The value to set goes to out. */
void nas_sp_undo(nas_trackrec *r, int which, const char *cur, const char *entry, char *out, size_t cap);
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

/* ---- STARS_UNSUP: an unsupported data block ---------------------------------------------- */

typedef struct {
    char aid[16];                   /* the aircraft id */
    double lat, lon;
    uint64_t owner;                 /* session (the record's subject) */
    char owner_label[16];
    uint64_t handoff_to;            /* 0 none */
    char sp1[8], sp2[8];
    int16_t temp_alt;               /* hundreds of feet, -1 none */
    uint32_t at_ms;                 /* created (network time) */
    nas_rec_tail tail;
} nas_unsuprec;

void nas_put_unsuprec(buf *b, const nas_unsuprec *r);
int nas_read_unsuprec(slice v, nas_unsuprec *r);

/* ---- STARS_COORD: a coordination list entry (key: list "/" aircraft id), or a
 * receiver's auto-acknowledge (key: list "/#" TCP id) -------------------------------------- */

enum { NAS_CO_UNSENT, NAS_CO_UNACK, NAS_CO_ACK, NAS_CO_RECALLED, NAS_CO_WARNING, NAS_CO_VOID };

typedef struct {
    uint8_t status;                 /* as stored: NAS_CO_UNSENT .. NAS_CO_RECALLED */
    char text[33];
    char origin[NAS_ID_MAX + 1];    /* the sending TCP's id */
    char exit_fix[8];
    int64_t seq;                    /* the list's order, ascending */
    uint32_t ack_ms;                /* acknowledged at (network time; 0 never) */
    uint32_t recall_ms;             /* recalled at */
    uint8_t auto_ack;               /* acknowledged automatically */
    nas_rec_tail tail;
} nas_coordrec;

void nas_put_coordrec(buf *b, const nas_coordrec *r);
int nas_read_coordrec(slice v, nas_coordrec *r);

/* The status an entry shows at network time now: an acknowledgement
 * expires ack_life_ms after it was given (warning warn_ms before, while
 * the flight has not departed), then needs acknowledging again; a recall
 * shows for recall_ms, then the entry is unsent again. *expire_ms gets
 * when the release expires (network time), 0 none. */
int nas_coord_status(const nas_coordrec *r, uint32_t now, int departed, uint32_t ack_life_ms, uint32_t warn_ms,
                     uint32_t recall_ms, uint32_t *expire_ms);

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
    /* appended in 6f */
    uint8_t halo;                   /* NAS_HALO_*: the distance reference indicator */
    uint8_t po_held;                /* a point-out made it a full block: QP <flid> returns it */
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
/* The k of a computer id (0 .. 3599), -1 not one. */
int nas_cid_index(const char *cid);

/* An ARTCC's computer ids, its ten CID records read in. */
typedef struct {
    nas_cidrec d[10];
    uint8_t dirty[10];             /* changed since read: to be written */
    unsigned char used[3600];
} nas_cid_table;

/* The record key of first digit d ("CID0" .. "CID9"). */
void nas_cid_key(int d, char key[5]);
/* Record d as read (a bad or missing one: empty). */
void nas_cid_table_load(nas_cid_table *t, int d, const slice *val);
/* The lowest id a callsign holds ("" none). */
const char *nas_cid_table_find(const nas_cid_table *t, const char *callsign);
/* A free id for callsign, from where its search starts: 0, or -1 none left. */
int nas_cid_table_take(nas_cid_table *t, const char *callsign);
/* Entry i of record d goes. */
void nas_cid_table_drop(nas_cid_table *t, int d, size_t i);

/* ---- TDLS: a flight's departure clearance list state (ARTCC; key: callsign) ------------- */

enum { NAS_TDLS_DCL, NAS_TDLS_PDC, NAS_TDLS_DONE };
#define NAS_TDLS_CLR_MAX 1600       /* a clearance kept, bytes */
#define NAS_TDLS_TEXT_MAX 1024      /* the PDC as the pilot read it */
#define NAS_TDLS_LIST_MS 7200000u   /* a flight leaves the DCL and PDC lists after two hours */

/* The SID and transition a flight's filed route selects in one of the
 * facility's TDLS lists (opc_id "": the base list): the clearance's
 * pre-selection. */
#define NAS_TDLS_PICKS 8
typedef struct {
    char opc_id[48];
    char sid[33], trans[33];
} nas_tdls_pickrec;

typedef struct {
    uint8_t state;                  /* NAS_TDLS_*: DONE once dumped, departed or two hours on a list */
    uint32_t since_ms;              /* on its list since (network time): filed (DCL), sent (PDC) */
    uint64_t subject;               /* the plan's subject when last seen (its CLEARANCE record's key) */
    uint64_t sent_by;               /* PDC: the controller who sent it */
    char sent_by_label[16];
    uint8_t dumped;
    size_t nclr;                    /* PDC: the clearance as sent */
    uint8_t clr[NAS_TDLS_CLR_MAX];
    char text[NAS_TDLS_TEXT_MAX];   /* PDC: its text as sent */
    uint8_t npick;                  /* DCL: the route's SID and transition in each list */
    nas_tdls_pickrec pick[NAS_TDLS_PICKS];
    nas_rec_tail tail;
} nas_tdlsrec;

void nas_put_tdlsrec(buf *b, const nas_tdlsrec *r);
int nas_read_tdlsrec(slice v, nas_tdlsrec *r);

/* ---- PLAN_CODE: the code a plan was assigned (ARTCC; key: callsign) --------------------- */

typedef struct {
    uint16_t code;                  /* octal value */
    uint64_t by;                    /* who assigned it (0: the server, from the ARTCC's banks) */
    char by_label[16];
    uint32_t at_ms;                 /* network time of the assignment */
    nas_rec_tail tail;
} nas_plancoderec;

void nas_put_plancoderec(buf *b, const nas_plancoderec *r);
int nas_read_plancoderec(slice v, nas_plancoderec *r);

/* ---- STRIP_PLAN: what a strips facility printed of a plan (key: callsign) ---------------- */

typedef struct {
    uint8_t digest[16];             /* the plan's printed fields at its last departure strip */
    uint16_t rev;                   /* departure strips printed after the first (its revision) */
    uint8_t dep_printed, arr_printed;
    uint32_t at_ms;                 /* network time of the last print */
    nas_rec_tail tail;
} nas_stripplanrec;

void nas_put_stripplanrec(buf *b, const nas_stripplanrec *r);
int nas_read_stripplanrec(slice v, nas_stripplanrec *r);

/* ---- STARS_LINE: a line number (key: aircraft id) ----------------------------------------- */

typedef struct {
    uint8_t number;                 /* 1 .. 99 */
    uint32_t at_ms;                 /* given at (network time; the older of two holders keeps it) */
    uint32_t free_ms;               /* left every list at (0: still in one) */
    nas_rec_tail tail;
} nas_linerec;

void nas_put_linerec(buf *b, const nas_linerec *r);
int nas_read_linerec(slice v, nas_linerec *r);

/* ---- STARS_COAST: a coasting track (key: its track id) -------------------------------------- */

typedef struct {
    char aid[16];                   /* the aircraft id */
    double lat, lon;                /* where its target was last */
    uint8_t has_alt;
    int32_t alt_ft;                 /* its Mode C then */
    uint16_t gs_kt;                 /* ground speed and track it coasts on */
    double trk_deg;
    uint32_t start_ms;              /* the target was lost at (network time) */
    uint64_t owner;                 /* session (the record's subject) */
    char owner_label[16];
    uint16_t code;                  /* the assigned code (octal), 0xffff none */
    char sp1[16], sp2[16];
    int16_t temp_alt;               /* hundreds of feet, -1 none */
    char voice[9];
    /* appended in 6h: the timing of the server that writes it (0: the
     * defaults, NAS_COAST_LIST_MS and NAS_COAST_KEEP_MS) */
    uint32_t list_ms, keep_ms;
    nas_rec_tail tail;
} nas_coastrec;

void nas_put_coastrec(buf *b, const nas_coastrec *r);
int nas_read_coastrec(slice v, nas_coastrec *r);

/* ---- STARS_CA: a conflict alert pair (key: "a/b") ----------------------------------------- */

typedef struct {
    char a[17], b[17];              /* the track ids */
    uint32_t since_ms;              /* in conflict since (network time) */
    nas_rec_tail tail;
} nas_carec;

void nas_put_carec(buf *b, const nas_carec *r);
int nas_read_carec(slice v, nas_carec *r);

/* ---- STARS_ATPA: a trailing track (key: its track id) --------------------------------------- */

typedef struct {
    char lead[17];                  /* the track it follows */
    uint16_t sep10;                 /* the in-trail minimum, tenths of a nm */
    uint8_t status;                 /* NAS_ATPA_MONITOR, _WARNING, _ALERT */
    char volume[24];                /* the approach volume's id */
    nas_rec_tail tail;
} nas_atparec;

void nas_put_atparec(buf *b, const nas_atparec *r);
int nas_read_atparec(slice v, nas_atparec *r);

/* ---- ERAM_ROUTE: a route display line (ARTCC; key: sector "/" callsign) ------------------- */

#define NAS_EROUTE_PTS 250

typedef struct {
    char aid[16];                   /* the aircraft id shown */
    uint32_t added_ms;              /* network time it was added */
    uint8_t to_term;                /* the line reaches the destination */
    uint16_t n;
    double pt[NAS_EROUTE_PTS][2];   /* lat, lon */
    nas_rec_tail tail;
} nas_erouterec;

void nas_put_erouterec(buf *b, const nas_erouterec *r);
int nas_read_erouterec(slice v, nas_erouterec *r);

/* ---- ERAM_QL: a sector's quick look (ARTCC; key: the sector) --------------------------------- */

#define NAS_EQL_MAX 15

typedef struct {
    uint8_t n;
    char sector[NAS_EQL_MAX][16];   /* ERAM sectors as typed (this ARTCC's bare, others with their NAS id) */
    nas_rec_tail tail;
} nas_eqlrec;

void nas_put_eqlrec(buf *b, const nas_eqlrec *r);
int nas_read_eqlrec(slice v, nas_eqlrec *r);

/* ---- ERAM_CRR: a continuous range readout group (ARTCC; key: sector "/" label) ---------------- */

#define NAS_ECRR_MEMBERS 16

typedef struct {
    uint8_t color;                  /* NAS_CRR_* */
    double lat, lon;
    uint8_t n;
    char member[NAS_ECRR_MEMBERS][16]; /* callsigns */
    nas_rec_tail tail;
} nas_ecrrrec;

void nas_put_ecrrrec(buf *b, const nas_ecrrrec *r);
int nas_read_ecrrrec(slice v, nas_ecrrrec *r);

/* ---- ERAM_TRK: a track apart from its target (ARTCC; key: the callsign) ----------------------- */

enum {
    NAS_ETRK_COAST,                 /* its target left: dead reckoned, dropped after NAS_ERAM_COAST_MS */
    NAS_ETRK_FROZEN,                /* frozen at a place: never moves or coasts */
    NAS_ETRK_UNASSOC                /* started where no target could be associated: until dropped */
};

typedef struct {
    uint8_t mode;                   /* NAS_ETRK_* */
    char aid[16];
    double lat, lon;                /* where (coast: at start_ms) */
    uint8_t has_alt;
    int32_t alt_ft;
    uint16_t gs_kt;
    double trk_deg;
    uint32_t start_ms;              /* network time */
    uint64_t owner;
    char owner_label[16];
    uint16_t code;                  /* assigned code (> 07777: none) */
    uint64_t ho_to;                 /* a handoff offered (0 none) */
    int16_t temp_alt;               /* hundreds of feet, -1 none */
    char voice[4];
    nas_rec_tail tail;
} nas_etrkrec;

void nas_put_etrkrec(buf *b, const nas_etrkrec *r);
int nas_read_etrkrec(slice v, nas_etrkrec *r);

/* ---- NEXRAD: a facility's weather picture (written by the server) -------------------------- */

/* "head": the picture; "c0", "c1", ...: its PNG bytes in order. The
 * checksum (FNV-1a over the PNG) ties the chunks to their head. */
typedef struct {
    double top, left;               /* the top-left corner */
    uint32_t width, height;         /* pixels: one per nautical mile */
    uint32_t len;                   /* PNG bytes */
    uint32_t sig;
    uint32_t nchunks;
} nas_nexrad_head;

int nas_read_nexrad_head(slice v, nas_nexrad_head *h);
int nas_read_nexrad_chunk(slice v, uint32_t *sig, slice *data);
uint32_t nas_nexrad_sig(const uint8_t *p, size_t n);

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

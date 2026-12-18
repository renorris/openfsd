/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Flight strips and departure clearances in their MessagePack forms: strip
 * items as the client sees them and as the engine keeps them in facility
 * records, the commands that move them, the boxes of a printed flight
 * strip, clearances and the text a pilot gets for one, hold annotations,
 * and the rules of what prints and when, for the nas engine (strips.c,
 * tdls.c) and the server's strip and TDLS service (src/v2srv/stripsvc.c).
 *
 * Pure: no I/O, no globals. Enumerations travel by member name on the hub
 * (the client may send either form).
 */
#ifndef OPENFSD_ATC_STRIPS_H
#define OPENFSD_ATC_STRIPS_H

#include <stddef.h>
#include <stdint.h>

#include "atc/facility.h"
#include "atc/navdata.h"
#include "core/buf.h"
#include "core/msgpack.h"
#include "core/slice.h"

/* Strip item types. */
enum {
    NAS_STRIP_DEPARTURE,
    NAS_STRIP_ARRIVAL,
    NAS_STRIP_HANDWRITTEN_SEP,
    NAS_STRIP_WHITE_SEP,
    NAS_STRIP_RED_SEP,
    NAS_STRIP_GREEN_SEP,
    NAS_STRIP_HALF_LEFT,
    NAS_STRIP_HALF_RIGHT,
    NAS_STRIP_BLANK,
    NAS_STRIP_TYPES
};

#define NAS_STRIP_ID_MAX 47
#define NAS_STRIP_FIELDS 32        /* boxes kept per item */
#define NAS_STRIP_FIELD_MAX 160    /* bytes per box */
#define NAS_STRIP_BOXES 18         /* boxes of a printed flight strip */

typedef struct {
    char id[NAS_STRIP_ID_MAX + 1];
    char aircraft_id[16];          /* "" none */
    int disconnected;              /* the pilot is gone (computed when sent) */
    int type;                      /* NAS_STRIP_* */
    int offset;                    /* shifted sideways */
    uint32_t nfields;
    char field[NAS_STRIP_FIELDS][NAS_STRIP_FIELD_MAX + 1];
} nas_strip_item;

/* Where an item is, as the engine keeps it. */
enum { NAS_STRIP_IN_PRINTER, NAS_STRIP_IN_BAY };
/* How the item got there (the change that wrote the record). */
enum { NAS_STRIP_KEPT, NAS_STRIP_PRINTED, NAS_STRIP_PLACED };

typedef struct {
    int where;                     /* NAS_STRIP_IN_* */
    char bay[48];
    int rack;
    double order;                  /* items of a printer or rack, ascending */
    int how;                       /* NAS_STRIP_KEPT, _PRINTED, _PLACED */
} nas_strip_loc;

/* StripItemDto. */
void nas_put_strip_item(buf *b, const nas_strip_item *it);
/* The record value: the item (without its id) and where it is. */
void nas_put_strip_rec(buf *b, const nas_strip_item *it, const nas_strip_loc *l);
/* 0, or -1. id is the record's key. */
int nas_read_strip_rec(slice v, const char *id, nas_strip_item *it, nas_strip_loc *l);

/* ---- from the client --------------------------------------------------------------- */

/* StripItemPositionDto. */
typedef struct {
    char facility[48];
    char bay[48];                  /* "" or nil: the printer */
    int rack, index;
} nas_strip_pos;

int nas_read_strip_item(mp_reader *r, nas_strip_item *out);
int nas_read_strip_pos(mp_reader *r, nas_strip_pos *out);
/* CreateStripItemDto: item, position. */
int nas_read_strip_create(mp_reader *r, nas_strip_item *it, nas_strip_pos *pos);
/* UpdateStripItemDto: facility, item. */
int nas_read_strip_update(mp_reader *r, char *facility, size_t cap, nas_strip_item *it);
/* DeleteStripItemDto: facility, item id. */
int nas_read_strip_delete(mp_reader *r, char *facility, size_t cap, char *id, size_t idcap);
/* MoveStripItemDto: facility, item id, position. */
int nas_read_strip_move(mp_reader *r, char *facility, size_t cap, char *id, size_t idcap, nas_strip_pos *pos);

/* ---- printed strips ---------------------------------------------------------------- */

/* What a printed flight strip shows. */
typedef struct {
    const char *callsign;
    const char *cid;               /* computer id */
    const char *equipment;         /* as filed */
    int has_beacon;
    uint16_t beacon;               /* octal value */
    int etd;                       /* HHMM, filed */
    const char *altitude;
    const char *dep, *dest;
    const char *route;
    const char *remarks;
} nas_strip_plan;

/* The boxes of a departure or arrival strip (type), NAS_STRIP_BOXES of
 * them, in the terminal strip's order: aircraft id, revision, type and
 * equipment suffix, computer id, code, proposed time (departures) or
 * coordination fix (arrivals), altitude, departure airport (arrivals: the
 * estimate), route and destination; the rest are for the controller. */
void nas_strip_fields(int type, const nas_strip_plan *p, nas_strip_item *out);

/* ---- clearances --------------------------------------------------------------------- */

/* ClearanceDto: nine optional strings. raw is the whole value. */
#define NAS_CLR_FIELDS 9
enum { NAS_CLR_EXPECT, NAS_CLR_SID, NAS_CLR_TRANSITION, NAS_CLR_CLIMBOUT, NAS_CLR_CLIMBVIA, NAS_CLR_INITIAL_ALT,
       NAS_CLR_CONTACT, NAS_CLR_LOCAL, NAS_CLR_DEP_FREQ };
typedef struct {
    int has[NAS_CLR_FIELDS];
    char f[NAS_CLR_FIELDS][128];
} nas_clearance;

int nas_read_clearance(mp_reader *r, nas_clearance *out, slice *raw);
/* The departure clearance a pilot reads (PDC): callsign, departure and
 * destination airports, route and code with the clearance's fields. */
void nas_pdc_text(char *out, size_t cap, const char *callsign, const char *dep, const char *dest, const char *route,
                  int has_beacon, uint16_t beacon, const nas_clearance *c);

/* HoldAnnotationsDto (six values), raw. */
#define NAS_HOLD_MAX 512
int nas_read_hold(mp_reader *r, slice *raw);

/* GeoPoint: [lat, lon]. */
int nas_read_geo(mp_reader *r, double *lat, double *lon);

/* ---- what prints, and when (vStrips, vTDLS) ------------------------------------------ */

#define NAS_STRIP_ARR_MIN 20          /* an arrival strip prints under 20 minutes out */
#define NAS_STRIP_CLOSE_MS 300000u    /* a facility closes 5 minutes after its last controller */

/* One flight as one facility's printer sees it. */
typedef struct {
    int atct;           /* the facility is an ATCT: only those print new strips */
    int arrivals;       /* it prints arrival strips */
    int departs_here;   /* the plan departs its airport or an underlying facility's */
    int arrives_here;   /* the plan's destination is its airport */
    int airborne;
    double eta_min;     /* minutes to the destination (airborne; < 0 unknown) */
    long plan_rev;      /* the plan's revision */
    long dep_rev;       /* the plan revision of its last departure strip here (-1 none) */
    int arr_printed;    /* an arrival strip was printed here */
} nas_strip_flight;

enum { NAS_STRIP_PRINT_NONE, NAS_STRIP_PRINT_DEP, NAS_STRIP_PRINT_ARR };

/* What the printer gets now: a departure strip when a plan departing here
 * is first filed or amended (not once airborne), an arrival strip when an
 * airborne flight to here is under NAS_STRIP_ARR_MIN minutes out, once. */
int nas_strip_print_due(const nas_strip_flight *f);
/* A facility left without controllers at left_ms is closed at now_ms (its
 * bays cleared, separators kept): 1, or 0 still open. */
int nas_strip_closed(uint32_t left_ms, uint32_t now_ms);

/* A SID transition of a TDLS adaptation. */
typedef struct {
    const char *sid, *sid_id;
    const char *id;
    const char *first_point;    /* NULL or "" none */
} nas_tdls_trans;

/* The transition a filed route selects: the first whose first route point
 * is the route's first waypoint (DCT, SID names and "/..." suffixes
 * skipped), else the one with def_id (the facility's default transition),
 * else -1. */
int nas_tdls_pick(const nas_tdls_trans *t, size_t n, const char *route, const char *def_id);

/* The transition a filed route selects in facility fac's TDLS list opc
 * (-1: the base list; else an operational configuration), with the
 * facility's default: an entry of a->tdls, or NULL. */
const nas_tdls_tr *nas_tdls_select(const nas_artcc *a, int fac, int opc, const char *route);

#endif

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Kinds of the shared facility records (v2 FACILITY_DATA) that NAS-family
 * clients and the server's facility automation keep. Layouts: nasrec.h,
 * posrec.h. */
#ifndef OPENFSD_ATC_KINDS_H
#define OPENFSD_ATC_KINDS_H

/* Record kinds. */
enum {
    NAS_FK_ASDEX_ANNOT = 1,        /* a surface track's shared state (key: the target) */
    NAS_FK_ASDEX_TEMP = 2,         /* temporary data (key: its id) */
    NAS_FK_ASDEX_SET = 3,          /* a temporary data set (key: its number) */
    NAS_FK_ASDEX_SAFETY = 4,       /* the safety logic configuration (key: "") */
    NAS_FK_SAID_ANNOT = 5,         /* the same for Saab SAID */
    NAS_FK_SAID_TEMP = 6,
    NAS_FK_SAID_SET = 7,
    NAS_FK_ASDEX_HOLD = 8,         /* the active hold bars (key: ""; the server's) */
    NAS_FK_ASDEX_ALERT = 9,        /* a safety logic alert (key: its id; the server's) */
    NAS_FK_STRIP = 10,             /* a flight strip item (key: its id) */
    NAS_FK_ASDEX_COAST = 11,       /* a coasted or dropped track (key: its track id; the server's) */
    NAS_FK_CLEARANCE = 12,         /* a departure clearance and TDLS dump (ARTCC; key: the target) */
    NAS_FK_HOLD = 13,              /* hold annotations (ARTCC; key: the target) */
    NAS_FK_SAID_COAST = 14,        /* the same for Saab SAID */
    NAS_FK_TDLS = 15,              /* a flight's TDLS state (ARTCC; key: its callsign; the server's) */
    NAS_FK_PLAN_CODE = 16,         /* the code a plan was assigned (ARTCC; key: its callsign; the server's) */
    NAS_FK_STRIP_PLAN = 17,        /* what a strips facility printed of a plan (key: its callsign; the server's) */
    NAS_FK_TDLS_CONFIG = 18,       /* operating configuration and frequency override (ARTCC, key: facility) */
    NAS_FK_ERAM_LEVEL = 19,        /* reached altitude, feet (ARTCC, key: target id, server only) */
    NAS_FK_POSITION = 20,          /* a session's open positions (ARTCC; key: the session) */
    NAS_FK_PLAN_TRANSFER = 21,     /* include this flight in an ARTCC (key: callsign, subject: aircraft) */
    NAS_FK_NAS_TRACK = 22,         /* a target's shared NAS data (ARTCC; key: its callsign) */
    NAS_FK_STARS_TCP = 23,         /* a TCP's state on a track (STARS facility; key: TCP "/" track) */
    NAS_FK_STARS_CONSOL = 24,      /* a TCP consolidated by hand (STARS facility; key: the TCP) */
    NAS_FK_AUTOTRACK = 25,         /* a position's auto-track airports (ARTCC; key: the position) */
    NAS_FK_ERAM_SECTOR = 26,       /* an ERAM sector's configuration (ARTCC; key: the sector) */
    NAS_FK_ERAM_BLOCK = 27,        /* a sector's state on a data block (ARTCC; key: sector "/" callsign) */
    NAS_FK_CID = 28,               /* computer ids (ARTCC; key: "CID" and their first digit) */
    NAS_FK_STARS_UNSUP = 29,       /* an unsupported data block (STARS facility; key: its track id) */
    NAS_FK_STARS_COORD = 30,       /* a coordination list entry (STARS facility; key: list "/" aircraft id) */
    NAS_FK_STARS_LINE = 31,        /* a line number (STARS facility; key: aircraft id) */
    NAS_FK_STARS_COAST = 32,       /* a coasting track (STARS facility; key: its track id) */
    NAS_FK_STARS_CA = 33,          /* a conflict alert pair (STARS facility; key: "a/b") */
    NAS_FK_STARS_ATPA = 34,        /* a trailing track's ATPA state (STARS facility; key: its track id) */
    NAS_FK_ERAM_ROUTE = 35,        /* a route display line (ARTCC; key: sector "/" callsign) */
    NAS_FK_ERAM_QL = 36,           /* a sector's quick look (ARTCC; key: the sector) */
    NAS_FK_ERAM_CRR = 37,          /* a CRR group (ARTCC; key: sector "/" label) */
    NAS_FK_ERAM_CA = 38,           /* a conflict alert pair (ARTCC; key: "a/b" callsigns) */
    NAS_FK_ERAM_TRK = 39,          /* a track apart from its target (ARTCC; key: callsign) */
    NAS_FK_NEXRAD = 40             /* the weather picture (ARTCC; written by the server) */
};

#endif

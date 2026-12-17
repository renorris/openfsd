/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Open positions shared between engines. Each engine keeps one facility
 * record of kind POSITION in its ARTCC (key: its session in hex, subject:
 * its session, so the record ends with the session): who it is, whether it
 * is active, its primary position and any secondary ones, and the tracks
 * it owns on a secondary position. Every engine of the ARTCC and its
 * neighbours reads every record, so they all list the same controllers,
 * agree on who works a position (several controllers may share one), and
 * pick the same leader for a facility's automation.
 *
 * Pure: no I/O, no globals, no clocks (times are passed in).
 */
#ifndef OPENFSD_ATC_POSREC_H
#define OPENFSD_ATC_POSREC_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"
#include "atc/facility.h"

#define NAS_PR_MAX_POS 9            /* the primary and up to eight secondary positions */
#define NAS_PR_MAX_TRK 48           /* tracks remembered per secondary position */
#define NAS_PR_ALIVE_MS 10000u      /* an engine writes its record again this often */
#define NAS_PR_STALE_MS 30000u      /* a record not written for this long is gone quiet */
#define NAS_PR_MAX_SHOWS 8          /* surface displays (facilities) a record says it shows */

enum { NAS_ROLE_CONTROLLER, NAS_ROLE_OBSERVER, NAS_ROLE_STUDENT, NAS_ROLE_INSTRUCTOR };

/* A position as others show it (everything needed without the facility
 * data: another ARTCC's engines may not have it). */
typedef struct {
    uint8_t primary, active;
    uint8_t has_subset;
    int subset;
    char facility[NAS_ID_MAX + 1], position[NAS_ID_MAX + 1];
    char name[NAS_NAME_MAX + 1], facility_name[NAS_NAME_MAX + 1];
    char type[8];                   /* "Artcc", "Tracon", "Atct" */
    char radar_facility[NAS_ID_MAX + 1];
    char sector[16];                /* ERAM sector or STARS sector letter */
    char radio_name[NAS_NAME_MAX + 1];
    char handoff[24];               /* primary handoff string ("" none) */
    char nas_id[8];                 /* ERAM: the ARTCC's NAS id letter */
    char callsign[NAS_CS_MAX + 1];  /* the position's own callsign */
    uint32_t freq_hz;
    uint8_t ntrk;
    uint64_t trk[NAS_PR_MAX_TRK];   /* secondary: targets owned on it */
} nas_pr_pos;

typedef struct {
    uint8_t active, role, rating;
    uint32_t alive_ms;              /* network time of the last write */
    char callsign[NAS_CS_MAX + 1];
    char real_name[65];
    uint8_t npos;
    nas_pr_pos pos[NAS_PR_MAX_POS]; /* pos[0] is the primary */
    uint8_t nshows;                 /* facilities whose ASDE-X or SAID the client shows */
    char shows[NAS_PR_MAX_SHOWS][NAS_ID_MAX + 1];
} nas_posrec;

void nas_put_posrec(buf *b, const nas_posrec *r);
/* 0, or -1 (not a record this version can read). */
int nas_read_posrec(slice v, nas_posrec *r);

const char *nas_role_name(int role);
int nas_role_of(const char *name);

/* Has a record gone quiet (not written for NAS_PR_STALE_MS)? now and
 * alive are network milliseconds (they wrap). */
int nas_posrec_stale(const nas_posrec *r, uint32_t now_ms);
/* Does r show the surface displays of facility id? */
int nas_posrec_shows(const nas_posrec *r, const char *facility);
/* Does r work position id (as its primary, or an active secondary)? */
int nas_posrec_works(const nas_posrec *r, const char *position);
/* Which of r's positions owns target: the secondary whose list has it,
 * else the primary. */
const nas_pr_pos *nas_posrec_owner_pos(const nas_posrec *r, uint64_t target);

/* ---- handoff strings ------------------------------------------------------------- */

/* An open position as handoff strings see it. */
typedef struct {
    int stars, eram;                /* a STARS TCP, or an ERAM sector */
    const char *facility;           /* STARS: its STARS facility; ERAM: the ARTCC */
    const char *nas_id;             /* ERAM: the ARTCC's NAS id */
    int subset;
    const char *sector;
    int active;                     /* active, primary or active secondary */
} nas_hs_pos;

/* How the viewer's facility data names other STARS facilities. */
typedef struct {
    const char *facility;
    const char *stars_id;           /* "BOA" ("" none) */
    char single;                    /* 'B' (0 none) */
    int number;                     /* this viewer's STARS handoff number for it (-1 none) */
} nas_hs_stars;

#define NAS_HS_MAX 12

/* The strings that hand off to all[i], from any controller (the client
 * drops the ones that do not apply to it): a STARS TCP ("1A"), its sector
 * alone ("A"), its facility's ids with it ("B1A", "BOA1A", "`11A"), the
 * ids alone when the facility has one open position; an ERAM sector with
 * its NAS id ("C37"), alone ("37"), the NAS id alone when the ARTCC has one
 * open position. The first is the primary handoff string. Returns the
 * count (<= NAS_HS_MAX). */
size_t nas_handoff_strings(const nas_hs_pos *all, size_t n, size_t i, const nas_hs_stars *ids, size_t nids,
                           char out[NAS_HS_MAX][24]);

/* ---- the leader ------------------------------------------------------------------- */

typedef struct {
    uint64_t session;
    int works;                      /* works or shows the facility */
    int controls;                   /* active and not an observer */
    int alive;                      /* written within NAS_PR_STALE_MS */
} nas_leader_cand;

/* The facility's leader: the lowest session among live candidates that
 * work it and control; failing that, among live ones that work it; 0 none.
 * Every engine runs this on the same records and gets the same answer. */
uint64_t nas_leader_pick(const nas_leader_cand *c, size_t n);

/* ---- callsigns ---------------------------------------------------------------------- */

/* The k-th alternative to a callsign in use: "BOS_CTR" -> "BOS_1_CTR"
 * (k = 1), "BOS_2_CTR"... (before its last part). -1 if it does not fit. */
int nas_callsign_alt(const char *cs, int k, char *out, size_t cap);

#endif

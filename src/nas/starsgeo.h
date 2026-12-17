/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The STARS automation's rules, as pure functions the facility's leader
 * engine (starsauto.c) runs on what it sees, and table tests pin:
 *
 *   - short term conflict alert: tracks predicted 5 s ahead, a conflict
 *     below 3 nm and 1,000 ft (now or predicted) while the distance does not
 *     grow; suppressed near final approach courses (4 nm wide, 30 nm out,
 *     up to 1,500 ft above a 3 degree glideslope);
 *   - automatic terminal proximity alert: approach volumes, the in-trail
 *     minimum of a pair (consolidated wake categories, or the older weight
 *     classes, or radar separation, 2.5 nm close in where enabled), and the
 *     alert (now, or predicted within 24 s), warning (within 45 s) and
 *     monitor states;
 *   - coasting tracks: where they are, and their phase (coasting for 30 s,
 *     then suspended on the coast list for 5 min);
 *   - association (the code assigned is squawked, the callsign is the
 *     plan's), who acquires a departure, line numbers, scratchpad rules,
 *     the altitude a display shows (the system altimeter).
 *
 * Geometry is on a local flat projection in nautical miles, in double
 * precision; only the leader engine runs it and publishes the results
 * (facility records), so every display shows the same alerts whatever
 * floating point does elsewhere.
 *
 * No I/O, no globals, no clocks: times come in as network milliseconds.
 */
#ifndef OPENFSD_NAS_STARSGEO_H
#define OPENFSD_NAS_STARSGEO_H

#include <stddef.h>
#include <stdint.h>

#include "nas/facility.h"

/* ---- documented parameters ---------------------------------------------------------- */

#define NAS_STCA_LOOKAHEAD_S 5.0
#define NAS_STCA_NM 3.0
#define NAS_STCA_FT 1000
#define NAS_STCA_ZONE_WIDTH_NM 4.0
#define NAS_STCA_ZONE_LENGTH_NM 30.0
#define NAS_STCA_ZONE_ABOVE_GS_FT 1500
#define NAS_GLIDESLOPE_DEG 3.0

#define NAS_ATPA_WARNING_S 45.0
#define NAS_ATPA_ALERT_S 24.0
#define NAS_ATPA_RADAR_NM 3.0
#define NAS_ATPA_REDUCED_NM 2.5

#define NAS_COAST_LIST_MS 30000u      /* coasting this long: suspended, on the coast list */
#define NAS_COAST_KEEP_MS 300000u     /* then kept this long */
#define NAS_LINE_HOLD_MS 300000u      /* a line number is free again this long after its flight left */
#define NAS_LINE_MAX 99

#define NAS_TRANSITION_FT 18000       /* the altimeter corrects Mode C below this */

/* ---- tracks and geometry ------------------------------------------------------------ */

/* A track as the automation sees it. */
typedef struct {
    double lat, lon;
    int has_alt;
    int alt_ft;          /* Mode C (feet) */
    double gs_kt;        /* ground speed */
    double trk_deg;      /* ground track, degrees true */
    int vs_fpm;          /* vertical speed */
} nas_auto_trk;

/* Great-circle distance (nm). */
double nas_geo_nm(double lat1, double lon1, double lat2, double lon2);
/* p in nm east (x) and north (y) of ref, on a flat projection. */
void nas_geo_xy(double ref_lat, double ref_lon, double lat, double lon, double *x, double *y);
/* Where a track is t seconds on along its ground track and speed. */
void nas_auto_ahead(const nas_auto_trk *t, double s, double *lat, double *lon, int *alt_ft);

/* ---- short term conflict alert ------------------------------------------------------- */

/* Are a and b in conflict? Both need an altitude. */
int nas_stca_conflict(const nas_auto_trk *a, const nas_auto_trk *b);

/* A final approach suppression zone: the runway's threshold, the course
 * flown towards it (degrees true) and the field's elevation. */
typedef struct {
    double lat, lon;
    double course_deg;
    int elev_ft;
} nas_stca_zone;

int nas_stca_in_zone(const nas_stca_zone *z, const nas_auto_trk *t);

/* ---- ATPA ---------------------------------------------------------------------------- */

/* An approach volume: threshold, the final approach course (degrees true,
 * flown towards the threshold), how far out, how wide on each side (left
 * and right as seen on final), floor, ceiling, heading tolerance. */
typedef struct {
    double lat, lon;
    double course_deg;
    double length_nm;
    double left_nm, right_nm;
    int floor_ft, ceiling_ft;
    int max_dev;
} nas_atpa_geom;

/* The distance from the threshold along the course (nm) of a track inside
 * the volume, or -1 when it is outside it (or heading elsewhere). */
double nas_atpa_inside(const nas_atpa_geom *v, const nas_auto_trk *t);

/* A track's wake class: the consolidated category ('A'..'I', 0 unknown),
 * the weight class ('J' super, 'H' heavy, 'L' large, 'S' small, 0
 * unknown), and whether it is a B757. */
typedef struct {
    char cwt;
    char weight;
    int b757;
} nas_wake;

/* The in-trail minimum (nm) behind leader l for follower f: by the
 * consolidated categories (recat) or the weight classes, never below
 * radar separation (3 nm, or 2.5 nm where reduced is allowed). */
double nas_atpa_required(int recat, const nas_wake *l, const nas_wake *f, int reduced);

/* ATPA states, as the client's cone types. */
enum { NAS_ATPA_NONE = 0, NAS_ATPA_MONITOR = 3, NAS_ATPA_WARNING = 4, NAS_ATPA_ALERT = 5 };

/* The least distance (nm) between follower f and leader l over the next s
 * seconds (both moving straight on). */
double nas_atpa_least(const nas_auto_trk *f, const nas_auto_trk *l, double s);
/* The state of a pair: alert (below the minimum now or within 24 s),
 * warning (within 45 s), else monitor. */
int nas_atpa_status(const nas_auto_trk *f, const nas_auto_trk *l, double required_nm);

/* ---- coasting tracks -------------------------------------------------------------- */

/* 1 coasting, 2 suspended (on the coast list), 0 gone (dropped). list_ms
 * and keep_ms 0: the documented 30 s and 5 min. */
int nas_coast_phase(uint32_t start_ms, uint32_t now_ms, uint32_t list_ms, uint32_t keep_ms);

/* ---- association and acquisition -------------------------------------------------- */

/* A track is associated with its flight plan when it squawks the code the
 * plan was assigned (octal; above 07777: none) and its callsign is the
 * plan's aircraft id. */
int nas_auto_associated(int squawking, uint16_t squawk, uint16_t assigned, const char *callsign, const char *aid);

/* Who takes a departure that lifted off from a facility airport: 1 an
 * auto-tracker for the airport, 2 the controller who assigned its code
 * (the track is associated), 0 nobody: the display shows WHO. */
int nas_departure_acquirer(int has_autotracker, int code_by_controller, int associated);

/* ---- line numbers --------------------------------------------------------------------- */

/* The lowest number 1..99 not in use (used[n] set), 0 if none. */
int nas_line_alloc(const unsigned char used[NAS_LINE_MAX + 1]);

/* ---- scratchpad rules -------------------------------------------------------------- */

/* A plan's cruise altitude in hundreds of feet ("FL350", "F350", "35000",
 * "350", "A065"), -1 when it has none (VFR, OTP, blocks). */
int nas_cruise_100ft(const char *alt);
/* Does a rule apply: the route begins with pattern ('#' any digit; ""
 * any), the cruise altitude is above min and below max (in hundreds, when
 * given)? */
int nas_sprule_match(const nas_sp_rule *r, const char *route, int cruise_100ft);
/* The rule's scratchpad: its template with "###" the cruise altitude in
 * hundreds. */
void nas_sprule_text(const nas_sp_rule *r, int cruise_100ft, char *out, size_t cap);

/* ---- altitudes ------------------------------------------------------------------------- */

/* A METAR's altimeter setting in hundredths of an inch (A2992, or Q1013
 * converted), -1 if it has none. */
int nas_metar_altimeter(const char *metar);
/* The Mode C altitude a display shows (hundreds of feet) for a true
 * altitude, with the system altimeter (hundredths of an inch; -1 unknown):
 * corrected below the transition altitude, pressure altitude above. */
int nas_display_alt(int true_ft, int altim);

#endif

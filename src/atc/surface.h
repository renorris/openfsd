/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* ASDE-X safety logic: an airport's surface geometry (runway and taxiway
 * polygons, hold bars), what each target is doing on it (arriving to a
 * runway end, departing from one, occupying a runway, crossing it), the
 * alerts that follow and the hold bars that light, and the shared records
 * the server's facility automation keeps them in (src/v2srv/towauto.c).
 *
 * Geometry comes from the facility's safety logic GeoJSON when the
 * operator supplies one (runway polygons with ids "lower - higher", taxiway
 * polygons for arrival prediction, hold short lines), else from the
 * NavData runways: a polygon per runway from its thresholds and width, and
 * runway/runway hold bars on each crossing runway, NAS_SL_HOLD_FT from the
 * protected runway's centreline.
 *
 * The alerts (a target's runway end is NAS_SL_ALERT_S or less from it):
 *   ARR_CLOSED   an arrival to a closed runway
 *   ARR_OCCUPIED an arrival to a runway another target is on
 *   CONV_ARR     two arrivals to runways that cross, both short of the crossing
 *   ARR_DEP      an arrival and a departure on runways that cross
 *   DEP_CLOSED   a departure rolling on a closed runway
 *   DEP_OCCUPIED a departure rolling with another target on the runway ahead
 *   TAXI_ONTO    a target taxiing onto a runway with an arrival or a departure
 *   TWY_ARR      an arrival lined up with an alert taxiway
 * Two targets with MIL in a scratchpad never alert with each other; a
 * target with alerts inhibited alerts with nobody. Under the LIMITED runway
 * configuration only ARR_CLOSED and DEP_CLOSED are generated. Land and hold
 * short pairs of the active configuration exempt the crossing they name.
 * Arrival alerts on the runways of a position whose arrival alerts are
 * inhibited are not generated.
 *
 * Pure: no I/O, no globals, no clocks (times are passed in, in network
 * milliseconds that wrap). No allocation outside the nas_sl_airport.
 */
#ifndef OPENFSD_ATC_SURFACE_H
#define OPENFSD_ATC_SURFACE_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"
#include "atc/facility.h"
#include "atc/navdata.h"

/* A point on the surface (degrees). */
typedef struct {
    double lat, lon;
} nas_point;

/* Parameters (feet, knots, seconds, degrees, nautical miles). */
#define NAS_SL_ALERT_S 30.0          /* an arrival alerts this long before its threshold */
#define NAS_SL_ARR_NM 2.0            /* arrivals are tracked from this far out */
#define NAS_SL_ARR_AGL_FT 1000.0     /* and this low above the field */
#define NAS_SL_ARR_OFFSET_NM 0.3     /* within this of the extended centreline */
#define NAS_SL_ALIGN_DEG 20.0        /* a track within this of a runway's direction is on it */
#define NAS_SL_ROLL_KT 30.0          /* on a runway, aligned, at least this fast: rolling */
#define NAS_SL_ROTATE_KT 60.0        /* a departure this fast in the arrival's direction is leaving */
#define NAS_SL_TAXI_KT 3.0           /* crossing: moving at least this fast */
#define NAS_ASDEX_COAST_MS 45000u    /* coasted and dropped tracks stay this long */
#define NAS_ASDEX_SUSPEND_MS 3600000u /* suspended tracks */
#define NAS_ASDEX_INHIBIT_MS 180000u /* a position's arrival alerts stay inhibited */
#define NAS_SAID_RANGE_NM 100.0      /* SAID: its display's greatest range */
#define NAS_SL_LANDED_S 90           /* on the ground this soon after being airborne: a landing */
#define NAS_SL_HOLD_FT 250.0         /* NavData hold bars: from the protected runway's centreline */
#define NAS_SL_WIDTH_FT 150.0        /* a runway whose width NavData does not give */
#define NAS_SL_CLEAR_PASSES 2        /* an alert goes after this many passes without it */
#define NAS_SL_AURAL_MS 5000u        /* an alert this new plays its aural alert */

#define NAS_SL_ID_MAX 23             /* runway ids "10R - 28L", taxiway ids, bar ids */
#define NAS_SL_BAR_PTS 8             /* hold bar polyline points */
#define NAS_SL_TWY_PTS 16            /* taxiway polygon corners */
#define NAS_SL_MAX_RWY 64
#define NAS_SL_MAX_TWY 64
#define NAS_SL_MAX_BAR 512

typedef struct {
    double x, y;                     /* metres east and north of the airport's reference */
} nas_sl_xy;

typedef struct {
    char id[NAS_SL_ID_MAX + 1];      /* as the client shows it: "10R - 28L" */
    char key[NAS_SL_ID_MAX + 1];     /* without spaces: "10R-28L" */
    char end[2][8];                  /* "10R", "28L" (end[1] "" for a one-way surface) */
    nas_point c[4];                  /* corners: lower end left, right; higher end left, right */
    nas_sl_xy p[4];
    nas_sl_xy thr[2];                /* the end midpoints */
    double dir[2];                   /* true course landing on end i, degrees */
    double ux[2], uy[2];             /* unit vector of that course */
    double len_m, width_m;
} nas_sl_surface;

/* Hold bar kinds. */
enum { NAS_HB_STANDARD, NAS_HB_RUNWAY, NAS_HB_TAXIWAY_LAHSO };

typedef struct {
    char id[NAS_SL_ID_MAX + 1];
    int kind;
    int rwy, cross;                  /* surface indexes: protected runway, crossing runway (-1) */
    char taxiway[NAS_SL_ID_MAX + 1]; /* LAHSO: the taxiway held short of */
    nas_point pts[NAS_SL_BAR_PTS];
    size_t npts;
} nas_sl_bar;

typedef struct {
    char airport[8];                 /* the airport's id as found */
    double elev_ft;
    nas_point ref;
    double kx;                       /* metres per degree of longitude at ref */
    nas_sl_surface rwy[NAS_SL_MAX_RWY];
    size_t nrwy;
    nas_sl_surface twy[NAS_SL_MAX_TWY]; /* alert taxiways (end[] are "" ) */
    size_t ntwy;
    nas_sl_bar *bar;
    size_t nbar;
    uint8_t cross[NAS_SL_MAX_RWY][NAS_SL_MAX_RWY]; /* runways that intersect */
    nas_sl_xy xpt[NAS_SL_MAX_RWY][NAS_SL_MAX_RWY]; /* and where */
} nas_sl_airport;

/* Build from a safety logic GeoJSON document (the airport's elevation and
 * reference come from the caller): 0, or -1 with a reason in err. */
int nas_sl_from_geojson(nas_sl_airport *ap, const char *doc, size_t n, double elev_ft, char *err, size_t cap);
/* Build from an airport's NavData runways: 0, or -1 (no runway with both
 * ends located). */
int nas_sl_from_navdata(nas_sl_airport *ap, const nas_navdata *nav, const nas_airport *apt);
void nas_sl_free(nas_sl_airport *ap);

/* A runway by id or key ("10R - 28L", "10R-28L"), or by one of its ends
 * ("10R"); -1 none. end gets the end's index (or -1 for a whole runway). */
int nas_sl_runway(const nas_sl_airport *ap, const char *id, int *end);
/* The local plane. */
nas_sl_xy nas_sl_xy_of(const nas_sl_airport *ap, double lat, double lon);
nas_point nas_sl_point_of(const nas_sl_airport *ap, nas_sl_xy p);
/* Is p inside surface s? */
int nas_sl_inside(const nas_sl_surface *s, nas_sl_xy p);

/* ---- what the targets are doing ---------------------------------------------------- */

typedef struct {
    const char *aid;                 /* the aircraft id the display knows (alerts list it) */
    const char *label;               /* the alert's line 2 text: callsign, code or "UNKN" */
    double lat, lon, alt_ft;         /* altitude MSL */
    int on_ground;
    double gs_kt, trk_deg;           /* trk_deg: the course (heading when not moving) */
    double vs_fpm;
    int landed;                      /* on the ground within NAS_SL_LANDED_S of being airborne */
    int mil;                         /* MIL in a scratchpad */
    int inhibited;                   /* alerts inhibited */
} nas_sl_target;

/* Phases. */
enum { NAS_SL_NONE, NAS_SL_ARRIVAL, NAS_SL_DEPARTURE, NAS_SL_TWY_ARRIVAL };

typedef struct {
    int phase;
    int rwy, end;                    /* the surface (runway, or taxiway for TWY_ARRIVAL) and end */
    double to_thr_s;                 /* arrival: seconds to its threshold (0 over the runway) */
    double along_m;                  /* along the course from the threshold (negative short of it) */
    int on_rwy[NAS_SL_MAX_RWY];      /* on the ground (or rolling) inside the runway */
    int crossing;                    /* on a runway, moving, not aligned with it */
    int rolling;                     /* on the ground, aligned, rolling (landing or departing) */
} nas_sl_class;

void nas_sl_classify(const nas_sl_airport *ap, const nas_sl_target *t, nas_sl_class *out);

/* ---- the active configuration ------------------------------------------------------ */

#define NAS_SL_MAX_CLOSED 64
#define NAS_SL_MAX_INHIB 32

/* The shared safety logic state of a facility (record ASDEX_SAFETY). */
typedef struct {
    char config[NAS_ID_MAX + 1];      /* runway configuration id, "limited" */
    char closed[NAS_SL_MAX_CLOSED][NAS_SL_ID_MAX + 1]; /* closed runways (keys) */
    size_t nclosed;
    char inhib[NAS_SL_MAX_INHIB][NAS_ID_MAX + 1];      /* positions with arrival alerts inhibited */
    uint32_t inhib_ms[NAS_SL_MAX_INHIB];               /* since (network ms) */
    size_t ninhib;
} nas_sl_state;

void nas_sl_state_init(nas_sl_state *s);
void nas_put_sl_state(buf *b, const nas_sl_state *s);
/* Reads this form, or the client's configuration as an older engine
 * stored it (then inhibits are taken as starting at now_ms). 0, or -1. */
int nas_read_sl_state(slice v, uint32_t now_ms, nas_sl_state *s);
int nas_sl_closed(const nas_sl_state *s, const char *key);
/* Drop the inhibits older than inhibit_ms: the number dropped. */
size_t nas_sl_expire(nas_sl_state *s, uint32_t now_ms, uint32_t inhibit_ms);

/* The client's AsdexSafetyLogicConfigurationDto applied to the state: the
 * closed runways (by the ids it sends), the configuration (a change clears
 * every inhibit), the inhibited positions (new ones start at now_ms).
 * known_config says whether an id is a configuration of the facility
 * ("limited" always is). 0, or -1 (malformed). */
int nas_sl_apply_dto(nas_sl_state *s, slice dto, uint32_t now_ms, int (*known_config)(void *ud, const char *id),
                     void *ud);

/* The configuration as the client gets it: every runway of the airport
 * with its polygon and whether it is closed, the configuration, the
 * inhibited positions that have not expired. */
void nas_put_sl_dto(buf *b, const nas_sl_airport *ap, const nas_sl_state *s, uint32_t now_ms, uint32_t inhibit_ms);

/* What a runway configuration says (NULL cfg: LIMITED). */
typedef struct {
    const nas_artcc *a;
    const nas_rwy_cfg *cfg;          /* NULL: LIMITED */
    const nas_sl_pos *pos;           /* the facility's safety logic positions */
    size_t npos;
} nas_sl_rules;

/* Is runway end (or any end of runway r when end < 0) active (an arrival
 * or departure runway of the configuration)? */
int nas_sl_active(const nas_sl_airport *ap, const nas_sl_rules *r, int rwy);
/* Does the configuration have arrivals on runway end (rwy, end) hold short
 * of runway hold_rwy (or of taxiway twy when hold_rwy < 0)? */
int nas_sl_lahso(const nas_sl_airport *ap, const nas_sl_rules *r, int rwy, int end, int hold_rwy, const char *twy);

/* ---- alerts and hold bars ----------------------------------------------------------- */

enum {
    NAS_SLA_ARR_CLOSED,
    NAS_SLA_ARR_OCCUPIED,
    NAS_SLA_CONV_ARR,
    NAS_SLA_ARR_DEP,
    NAS_SLA_DEP_CLOSED,
    NAS_SLA_DEP_OCCUPIED,
    NAS_SLA_TAXI_ONTO,
    NAS_SLA_TWY_ARR,
    NAS_SLA_N
};

#define NAS_SL_MAX_LINES 3
#define NAS_SL_LINE_MAX 40
#define NAS_SL_MAX_AURAL 16
#define NAS_SL_MAX_RWYIDS 8

typedef struct {
    int type;                        /* NAS_SLA_* */
    char id[NAS_SL_ID_MAX * 2 + 8];  /* stable for the pair: type and aircraft ids */
    char lines[NAS_SL_MAX_LINES][NAS_SL_LINE_MAX + 1];
    char aid[2][24];                 /* aircraft ids (aid[1] "" for one) */
    char rwys[NAS_SL_MAX_RWYIDS][16]; /* runway ends as positions write them */
    size_t nrwys;
    uint8_t aural[NAS_SL_MAX_AURAL]; /* AsdexAuralAlert values */
    size_t naural;
} nas_sl_alert;

/* The alerts among n targets (cls[i] from nas_sl_classify): up to cap into
 * out; the number found. state and rules: the active configuration;
 * now_ms and inhibit_ms: for the arrival alert inhibits. */
size_t nas_sl_alerts(const nas_sl_airport *ap, const nas_sl_rules *rules, const nas_sl_state *st, uint32_t now_ms,
                     uint32_t inhibit_ms, const nas_sl_target *t, const nas_sl_class *cls, size_t n,
                     nas_sl_alert *out, size_t cap);

/* Runways in use (an arrival to them or a departure, landing or
 * departing): in_use[r] set. */
void nas_sl_in_use(const nas_sl_airport *ap, const nas_sl_class *cls, size_t n, uint8_t in_use[NAS_SL_MAX_RWY]);
/* Is bar i active given the runways in use? */
int nas_sl_bar_active(const nas_sl_airport *ap, const nas_sl_rules *rules, const uint8_t in_use[NAS_SL_MAX_RWY],
                      size_t i);

/* Records: an alert (ASDEX_ALERT, key its id), the active hold bars
 * (ASDEX_HOLD, key ""). */
void nas_put_sl_alert_rec(buf *b, const nas_sl_alert *a, uint32_t since_ms);
int nas_read_sl_alert_rec(slice v, nas_sl_alert *a, uint32_t *since_ms);
void nas_put_sl_alert_dto(buf *b, const nas_sl_alert *a, int play);
void nas_put_sl_holds_rec(buf *b, const nas_sl_airport *ap, const uint8_t *active);
/* active[i] for each bar of ap (by id): 0, or -1. */
int nas_read_sl_holds_rec(slice v, const nas_sl_airport *ap, uint8_t *active);
void nas_put_sl_bar_dto(buf *b, const nas_sl_bar *bar, int active);

/* ---- coasting, dropped and suspended tracks ---------------------------------------- */

/* A coasted or dropped track (records ASDEX_COAST, SAID_COAST; key: the
 * track id): its last data block, the list id, until when. */
typedef struct {
    uint8_t dropped;
    char coast_id[4];                /* three digits */
    uint32_t until_ms;               /* network ms */
    uint64_t target;                 /* the session it was */
    char aircraft_id[24], callsign[24], cat[2], type[5], fix[4], sp1[8], sp2[8];
    int voice, has_beacon, beacon, has_alt, has_fp;
    double lat, lon, hdg, alt_ft;
} nas_sl_coast;

void nas_put_sl_coast(buf *b, const nas_sl_coast *c);
int nas_read_sl_coast(slice v, nas_sl_coast *c);

/* The lowest three-digit id ("001".."999") used(ud, id) says is free;
 * "" none. */
void nas_sl_coast_id(int (*used)(void *ud, const char *id), void *ud, char out[4]);
/* The first letter A..Z used(ud, id) says is free; "" none. */
void nas_sl_suspend_id(int (*used)(void *ud, const char *id), void *ud, char out[4]);

/* Suspended tracks of one display, in a fixed order (every engine lists
 * them alike): letter (in/out) and since_ms. After the pass, expired[i]
 * says track i ended (suspended span_ms or longer: terminated), and a
 * letter given twice (two controllers at once) is kept by the first, the
 * later ones taking the first free letter ("" none free). The number of
 * tracks expired or relettered. */
typedef struct {
    char letter[4];
    uint32_t since_ms;
    uint8_t expired, changed;
} nas_sl_susp;
size_t nas_sl_suspend_pass(nas_sl_susp *t, size_t n, uint32_t now_ms, uint32_t span_ms);

/* Words of an aural alert for a runway end ("28L": Two, Eight, Left) or a
 * taxiway ("M1": Mike, One): appended to a, up to the cap. */
void nas_sl_aural_words(nas_sl_alert *a, const char *id, int phonetic);

#endif

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The tower displays' records in their MessagePack form (arrays in key
 * order): ASDE-X and Saab SAID targets and tracks, temporary data and its
 * presets, the safety logic configuration, tower cab aircraft and ground
 * targets; what the client sends with its surface display commands; the
 * shared state of a surface track as the engine keeps it in a facility
 * record; and the values derived for a data block (category, fix), for the
 * nas engine's tower module (tower.c).
 *
 * Pure: no I/O, no globals. Enumerations travel by member name on the hub
 * and by number on the UDP side channel (NAS_ENC_HUB / NAS_ENC_UDP).
 * Beacon codes are the four octal digits read as a decimal number;
 * altitudes are in feet.
 */
#ifndef OPENFSD_NAS_TOWER_H
#define OPENFSD_NAS_TOWER_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/msgpack.h"
#include "core/slice.h"
#include "nas/acdata.h"
#include "nas/facility.h"
#include "nas/stars.h"

/* Topic categories and entity kinds by number (the UDP side channel's form). */
#define NAS_TOPIC_ASDEX_TARGETS 2
#define NAS_TOPIC_ASDEX_TRACKS 3
#define NAS_TOPIC_TOWER_CAB 10
#define NAS_TOPIC_GROUND_TARGETS 12
#define NAS_TOPIC_SAID_TARGETS 9
#define NAS_TOPIC_SAID_TRACKS 28
#define NAS_ENTITY_ASDEX_TARGET 3
#define NAS_ENTITY_ASDEX_TRACK 6
#define NAS_ENTITY_GROUND_TARGET 17
#define NAS_ENTITY_TOWER_CAB 24
#define NAS_ENTITY_SAID_TARGET 27
#define NAS_ENTITY_SAID_TRACK 30

/* ASDE-X and SAID track status. */
enum {
    NAS_AT_UNASSOCIATED,   /* no flight data: the code shows instead of a callsign */
    NAS_AT_ASSOCIATED,
    NAS_AT_TAGGED,         /* tagged by hand */
    NAS_AT_COASTING,       /* the target is gone: in the coast list */
    NAS_AT_COASTING_VISIBLE,
    NAS_AT_DROPPED,
    NAS_AT_SUSPENDED
};

#define NAS_ASDEX_HIST 5          /* history positions kept and sent per target */
#define NAS_ASDEX_TEXT_MAX 7      /* scratchpads */
#define NAS_ASDEX_PRESETS 88      /* temporary data sets 1..88 */

typedef struct {
    double lat, lon;
} nas_point;

/* A surface target. */
typedef struct {
    const char *aircraft_id;
    double lat, lon;
    const nas_point *hist;       /* newest first */
    size_t nhist;
    double hdg;                  /* degrees true */
    int has_trk;
    double trk;
    int gs;                      /* knots */
    int inhibited;               /* alerts inhibited */
} nas_asdex_target;

/* A surface track. Strings NULL are "" (callsign, category, type, fix,
 * scratchpads) or nil (coast id). */
typedef struct {
    const char *id;
    const char *aircraft_id;
    int voice;                   /* NAS_VOICE_* */
    int status;                  /* NAS_AT_* */
    int has_loc;
    double lat, lon;
    double hdg;
    int has_alt;
    double alt_ft;
    int gs;
    int has_beacon, beacon;
    int dup_beacon;
    const char *callsign, *category, *type, *fix, *sp1, *sp2;
    const char *coast_id;
    int has_timeout;
    int64_t timeout_s;           /* unix seconds */
} nas_asdex_track;

/* An aircraft in the tower cab view. */
typedef struct {
    const char *aircraft_id;
    int voice;
    const char *type;
    int heavy;
    double lat, lon, hdg;
    int has_trk;
    double trk;
    double alt_ft, agl_ft;
} nas_cab_aircraft;

/* An aircraft on the ground, for the radar displays. */
typedef struct {
    const char *aircraft_id;
    int voice;
    const char *type;
    int heavy;
    double lat, lon, hdg;
    int has_trk;
    double trk;
    int has_reported, reported;  /* the code squawked */
    int has_assigned, assigned;  /* the code assigned */
    const char *dest;            /* NULL: nil */
} nas_ground_target;

void nas_put_asdex_target(buf *b, const nas_asdex_target *t);
void nas_put_asdex_track(buf *b, const nas_asdex_track *t, int enc);
/* The SAID forms: a target without the alerts flag, a track with whether
 * it has flight plan data. */
void nas_put_said_target(buf *b, const nas_asdex_target *t);
void nas_put_said_track(buf *b, const nas_asdex_track *t, int has_fp, int enc);
void nas_put_cab_aircraft(buf *b, const nas_cab_aircraft *c, int enc);
void nas_put_ground_target(buf *b, const nas_ground_target *g, int enc);
/* The safety logic configuration before anyone set one: no runways, the
 * limited runway configuration, no inhibited positions. */
void nas_put_asdex_safety_default(buf *b);
void nas_put_asdex_preset(buf *b, int id, const char *data_id, const char *name, int active);
/* A piece of temporary data: its id and set, then the rest of the record
 * (type, location, lines, area) as the client sent it. */
void nas_put_asdex_temp(buf *b, const char *id, int has_preset, int preset, const void *rest, size_t n);

/* ---- from the client --------------------------------------------------------------- */

#define NAS_ASDEX_ID_MAX 47
#define NAS_ASDEX_TEMP_MAX 4096   /* the bytes kept of one piece of temporary data */
#define NAS_ASDEX_SAFETY_MAX 16384

/* A data block edit: every field, the unchanged ones copied from the track. */
typedef struct {
    char facility[NAS_ID_MAX + 1];
    char track_id[NAS_ASDEX_ID_MAX + 1];
    char callsign[16];
    char beacon[8];
    char category[4];
    char type[8];
    char fix[8];
    char sp1[16], sp2[16];
} nas_asdex_edit;

int nas_read_asdex_edit(mp_reader *r, nas_asdex_edit *out);
/* The fields as the display checks them (one to four octal digits, one
 * letter, up to four letters and digits, three, up to seven): 0, or -1. */
int nas_asdex_edit_valid(const nas_asdex_edit *e);

/* Temporary data: rest points into the input (keys 2..6, checked to be
 * five values and at most NAS_ASDEX_TEMP_MAX bytes). */
typedef struct {
    char id[NAS_ASDEX_ID_MAX + 1];
    int has_preset, preset;
    slice rest;
} nas_asdex_temp_in;

int nas_read_asdex_temp(mp_reader *r, nas_asdex_temp_in *out);

typedef struct {
    int id;                      /* the set: 1..88 */
    char data_id[NAS_ASDEX_ID_MAX + 1];
    char name[8];
    int active;
} nas_asdex_preset;

int nas_read_asdex_preset(mp_reader *r, nas_asdex_preset *out);
/* A safety logic configuration: raw is the whole value (an array of at
 * least three: runways, runway configuration id, inhibited positions). */
int nas_read_asdex_safety(mp_reader *r, slice *raw);

/* ---- shared state ------------------------------------------------------------------ */

/* What the controllers of a facility did to one surface track: kept in a
 * facility record, so every surface display of the facility shows it. */
typedef struct {
    uint8_t tagged, terminated, suspended, blanked, inhibited;
    char coast_id[4];              /* suspended: its coast list id */
    uint8_t ov_beacon, ov_cat, ov_type, ov_fix; /* data block fields set by hand */
    int beacon;                    /* decimal form, -1 none */
    char cat[2], type[5], fix[4];
    uint32_t suspended_ms;         /* suspended: since (network ms) */
} nas_tower_annot;

void nas_tower_annot_init(nas_tower_annot *a);
void nas_put_tower_annot(buf *b, const nas_tower_annot *a);
/* 0, or -1 (then a is the initial state). */
int nas_read_tower_annot(slice v, nas_tower_annot *a);
/* Nothing set: the record can go. */
int nas_tower_annot_empty(const nas_tower_annot *a);

/* ---- derived values ----------------------------------------------------------------- */

/* The one-letter aircraft category of a surface data block. A facility
 * with CWT: the type's CWT category (A super .. I lower small; by wake
 * class when the type is unknown). Without: J super, B heavy, L B757, T
 * any other aircraft with TCAS (every non-piston one), V VFR, W heavy and
 * VFR; "" a piston aircraft flying IFR. t: the type's data (NULL unknown);
 * wake: the wake class filed ("" none). */
void nas_asdex_category(int cwt, const nas_actype *t, const char *wake, const char *type, int vfr, char out[2]);
/* Heavy or super. */
int nas_wake_heavy(const char *wake);
/* A data block's fix: the first fix rule of facility fac (of its SAID
 * adaptation, else ASDE-X) whose pattern the route contains ('#' any
 * digit, whole route elements), else (dest_fix) the destination's FAA id
 * (dest_faa, "" none); "" none. */
void nas_asdex_fix(const nas_artcc *a, int fac, int said, const char *route, const char *dest_faa, int dest_fix,
                   char out[4]);
/* Distance in nautical miles (flat earth: good near an airport). */
double nas_dist_nm(double lat1, double lon1, double lat2, double lon2);

#endif

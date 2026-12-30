/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Making airport files from X-Plane's airport data (apt.dat, versions 1000 to
 * 1200): an index of the file, one airport's layout, and its conversion to an
 * sbx_apt that aircraft can taxi on. openfsd ships none of that data: the user
 * points at their X-Plane, or at a file of theirs (src/gui/xpdata.h).
 *
 * PURE: text in, structures out. The index is fed the file in pieces, so that
 * 400 MB never have to be in memory.
 */
#ifndef OPENFSD_SWEATBOX_APTDAT_H
#define OPENFSD_SWEATBOX_APTDAT_H

#include "sweatbox/apt.h"

/* The format: https://developer.x-plane.com/article/airport-data-apt-dat-12-00-file-format-specification/
 * Written from that text alone. */

/* ---- the index ------------------------------------------------------------ */

typedef struct {
    char id[8];              /* the identifier of the row (Gateway id) */
    char icao[8];            /* icao_code, "" */
    char faa[8];             /* faa_code or local_code, "" */
    char name[64];
    uint64_t off, len;       /* its text in the file */
    float lat, lon;          /* datum, or its first runway */
    float elev_ft;
    uint8_t kind;            /* 1 land, 16 sea, 17 heli */
    uint8_t towered;         /* has a tower frequency (many fields without one have a viewpoint) */
    uint16_t runways, taxi_edges, ramps; /* land and water runways; 65535 is that or more */
} aptdat_entry;

typedef struct aptdat_index aptdat_index;
aptdat_index *aptdat_index_new(void);
void aptdat_index_free(aptdat_index *x);
int aptdat_index_feed(aptdat_index *x, const char *p, size_t n);  /* in file order. 0, or -1 (no memory) */
int aptdat_index_done(aptdat_index *x);                           /* the end: sorted. 0, or -1 not an apt.dat */
/* Instead of feeding it: an airport whose entry somebody has already, in any order; then aptdat_index_done. 0, or -1 (no
 * memory, or more airports than there are). */
int aptdat_index_add(aptdat_index *x, const aptdat_entry *e);
/* How far it is through the file, for a progress bar: bytes fed. */
uint64_t aptdat_index_fed(const aptdat_index *x);
size_t aptdat_index_count(const aptdat_index *x);
const aptdat_entry *aptdat_index_at(const aptdat_index *x, size_t i);
/* By identifier (ICAO code, id or FAA code, in this order), in any case. NULL if there is none. */
const aptdat_entry *aptdat_index_find(const aptdat_index *x, const char *id);
/* Identifiers that begin with it, then names that contain it; best first. In
 * any case, accents do not count. Returns how many are in out. */
size_t aptdat_index_search(const aptdat_index *x, const char *text, const aptdat_entry **out, size_t cap);
/* Land airports with a four-letter code within so many miles of a place, first the one that somebody means who looks there: near, and
 * with a tower before one without. x NULL: none. Returns how many are in out. */
size_t aptdat_index_around(const aptdat_index *x, sbx_pt at, double nm, const aptdat_entry **out, size_t cap);
/* To keep it on disk beside the settings, with the file's size and time. */
int aptdat_index_save(const aptdat_index *x, uint64_t file_size, int64_t file_time, buf *out);
aptdat_index *aptdat_index_load(slice in, uint64_t file_size, int64_t file_time); /* NULL: make it again */

/* ---- one airport's layout -------------------------------------------------- */

typedef struct {
    char name[2][4];         /* "09L" "27R" */
    sbx_pt pt[2];
    float width_m, displaced_m[2];
    int water;
} aptdat_runway;
typedef struct { uint32_t id; sbx_pt pt; } aptdat_node;
typedef struct {
    uint32_t a, b;           /* indices into node */
    char name[12];           /* "A1", "" */
    uint8_t runway;          /* the edge is on a runway: name is "09L/27R" */
    uint8_t oneway;
    uint8_t width;           /* 'A'..'F', 0 */
    char active[24];         /* runways whose hold line it is inside of: "09L,27R" */
} aptdat_edge;
typedef struct {
    sbx_pt pt;
    double heading;          /* true */
    char name[64];
    uint8_t kind;            /* 1 gate 2 tie-down 3 hangar 4 misc */
    char operation[12];      /* "airline", "general_aviation", "cargo", "military" */
    char airlines[128];      /* "AAL,UAL" */
    char width;              /* 'A'..'F' */
    char types[48];          /* "jets|turboprops" */
} aptdat_ramp;
typedef struct {             /* pavement, for drawing: rings of points, curves already flattened */
    sbx_pt *pt;
    size_t npt;
    int hole;                /* a hole in the ring before it */
} aptdat_ring;
typedef struct { sbx_pt pt; double heading; char text[64]; } aptdat_sign;
enum { APTDAT_HOLD_RUNWAY = 1, APTDAT_HOLD_OTHER = 2, APTDAT_HOLD_ILS = 3 };
typedef struct { sbx_pt a, b; int kind; } aptdat_holdline; /* a piece of a painted hold line */
typedef struct { char kind[8]; uint32_t khz; char name[32]; } aptdat_freq;

typedef struct {
    aptdat_entry info;
    aptdat_runway *rw; size_t nrw;
    aptdat_node *node; size_t nnode;
    aptdat_edge *edge; size_t nedge;
    aptdat_ramp *ramp; size_t nramp;
    aptdat_ring *ring; size_t nring;
    aptdat_sign *sign; size_t nsign;
    aptdat_freq *freq; size_t nfreq;
    aptdat_holdline *hold; size_t nhold;
    float transition_alt_ft;
    char credits[128];       /* who made it: gw_credits, "" */
} aptdat_airport;
/* From the airport's text (header row to the next). Rows that make no sense are
 * passed over. 0, or -1: no airport in it, more of it than any airport has, or
 * no memory; then out is empty. */
int aptdat_parse(slice text, aptdat_airport *out);
void aptdat_free(aptdat_airport *a);

/* ---- conversion ------------------------------------------------------------ */

#define APTDAT_MAGVAR_MODEL 999.0
typedef struct {
    double magvar_west;      /* to write; APTDAT_MAGVAR_MODEL, what the magnetic model has at its runways (that) */
    int name_unnamed;        /* taxi routes without a name that lead somewhere get one (1) */
    int hold_points;         /* holds where the hold lines are, with their runway (1) */
    int ga_parking, gates, hangars; /* which ramp starts become stands (1 1 1) */
    int pavement;            /* outlines for the map (1) */
    double simplify_ft;      /* leave out points that change the line by less (3) */
    const char *source, *license; /* for the airport's credits (NULL: not said) */
} aptdat_options;
void aptdat_options_init(aptdat_options *o);
/* An airport that passes sbx_apt_check without errors, and fits in a file.
 * Runways get a point at every taxiway they meet, and taxiways the same points,
 * so that every exit works. What was left out, renamed or guessed goes to
 * notes. 0, or -1: no memory, or no runway and no taxiway in the data. */
int aptdat_convert(const aptdat_airport *a, const aptdat_options *o, sbx_apt *out, sbx_issues *notes);

/* ---- magnetic variation ---------------------------------------------------- */

/* World Magnetic Model: degrees, WEST positive, at a place and time (year:
 * 2026.98). The model's coefficients are compiled in. */
double sbx_magvar_west(double lat, double lon, double alt_ft, double year);

#endif

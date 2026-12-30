/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The wind: what the air does at a place, an altitude and a time, anywhere in
 * the world (docs/sweatbox.md, "Wind"). PURE: data comes in, nothing is
 * fetched here.
 *
 * What was not set by hand is real, or calm after `wind none`:
 *   aloft      the forecast (two grids of the world, before and after now). An
 *              altitude set by hand is that one alone: from there the wind
 *              changes evenly to the forecast at the next standard altitudes
 *   surface    set by hand for the airport; set by hand for all; the airport's
 *              weather report; an estimate from the forecast above it; calm
 * Between the two is the layer in which the ground slows the wind down.
 *
 * It knows no session and no airport of one: places are latitude and longitude,
 * airports are stations by their ICAO code. Winds are vectors here (u, v),
 * never a direction and a speed that would have to be interpolated through
 * north. Directions are true; whoever talks to people makes them magnetic.
 */
#ifndef OPENFSD_SWEATBOX_WIND_H
#define OPENFSD_SWEATBOX_WIND_H

#include <stddef.h>
#include <stdint.h>

#include "core/slice.h"
#include "sweatbox/apt.h"

typedef struct {
    double u, v;             /* knots, towards the east and the north: where the air goes, not where it comes from */
} sbx_uv;
sbx_uv sbx_uv_from(double dir_true, double kt);             /* a wind from that direction */
void sbx_uv_say(sbx_uv w, double *dir_true, double *kt);    /* and back: 0 < dir <= 360 */

/* ---- the forecast: one time, the whole world ------------------------------------ */

#define SBX_WG_DEG 2         /* degrees between its points: enough for a jet stream, and 1 MB for the world */
#define SBX_WG_LONS 180u     /* 0, 2 .. 358 east */
#define SBX_WG_LATS 91u      /* -90 .. 90 */
#define SBX_WG_LEVELS 10u
enum { SBX_WG_U, SBX_WG_V, SBX_WG_T, SBX_WG_WHAT };
extern const int sbx_wg_hpa[SBX_WG_LEVELS];    /* 1000 .. 150 */
extern const float sbx_wg_ft[SBX_WG_LEVELS];   /* the altitude with that pressure, standard atmosphere */
#define SBX_WG_MOST 2047     /* values are tenths of a metre a second and of a degree Celsius, +- this */

/* Never changes once it is in use; counted, from any thread. */
typedef struct sbx_windgrid sbx_windgrid;
sbx_windgrid *sbx_windgrid_new(int64_t valid);  /* one reference; no value is there yet. NULL: no memory */
const sbx_windgrid *sbx_windgrid_keep(const sbx_windgrid *g);
void sbx_windgrid_drop(const sbx_windgrid *g);  /* NULL is fine */
int64_t sbx_windgrid_valid(const sbx_windgrid *g); /* the time it is for, Unix seconds */
int64_t sbx_windgrid_made(const sbx_windgrid *g);  /* when the forecast was made, 0: not known */
void sbx_windgrid_set_made(sbx_windgrid *g, int64_t made);
/* A new one with what the two say for `at`, one of which can be NULL. NULL: no memory. */
sbx_windgrid *sbx_windgrid_between(const sbx_windgrid *a, const sbx_windgrid *b, int64_t at);
/* While it is made: metres a second, degrees Celsius. */
void sbx_windgrid_set(sbx_windgrid *g, unsigned level, int what, unsigned lat, unsigned lon, double value);
/* All of a level is there (have: bit by level, for SBX_WG_U .. T). Levels that are missing get what is between those that are
 * there, temperatures without any the standard ones. -1: fewer than two levels have wind. */
int sbx_windgrid_finish(sbx_windgrid *g, const unsigned have[SBX_WG_WHAT]);

/* A part of it as text, for a saved session: tiles of 20 by 20 degrees. The numbers in it are exact, so what flies in it after
 * loading flies as before. Outside the tiles that were saved it is as at the nearest one. */
#define SBX_WG_TILE 10u      /* points */
#define SBX_WG_TILES (18u * 10u)
#define SBX_WG_TILE_TEXT (SBX_WG_TILE * SBX_WG_TILE * SBX_WG_LEVELS * SBX_WG_WHAT * 2u)
unsigned sbx_windgrid_tile(sbx_pt p);          /* the one with that place */
void sbx_windgrid_tile_write(const sbx_windgrid *g, unsigned tile, char out[SBX_WG_TILE_TEXT + 1u]);
int sbx_windgrid_tile_read(sbx_windgrid *g, unsigned tile, slice text); /* 0 or -1 */
void sbx_windgrid_tiles_finish(sbx_windgrid *g, const unsigned char have[SBX_WG_TILES]);
int sbx_windgrid_part(const sbx_windgrid *g);  /* 1: made of such tiles, and there is more to know */

/* ---- a weather report ------------------------------------------------------------ */

typedef struct {
    int known;               /* 0: the report has no wind ("/////KT") */
    double dir;              /* true; 0 with vrb or calm */
    double kt, gust_kt;      /* gust_kt: the gusts themselves (25 of 15G25), 0 none */
    int vrb;                 /* from no direction in particular */
} sbx_wind_report;
/* The wind of a METAR: "EIDW 291730Z 27015G25KT ...". KT, MPS, KMH. 0, or -1: there is no wind group in it. */
int sbx_wind_metar(slice report, sbx_wind_report *out);
int64_t sbx_wind_metar_time(slice report, int64_t now); /* its "291730Z", as the time nearest to now; now: there is none */
/* One group, "27015G25KT", in any case: 0 or -1. */
int sbx_wind_group(slice word, sbx_wind_report *out);

/* ---- the wind of a session ---------------------------------------------------------- */

#define SBX_WIND_STATIONS 48u    /* three times the airports that a session can have (their neighbours) */
#define SBX_WIND_BY_HAND 12u
typedef struct {
    sbx_uv w;
    double gust;             /* knots above the wind, 0 none */
    int vrb;                 /* from no direction in particular: w is 0 and gust is all of it */
} sbx_blow;
enum { SBX_BLOW_HAND = 1, SBX_BLOW_REPORT = 2, SBX_BLOW_ESTIMATE = 4 /* never in a station: sbx_wind_ground */,
       SBX_BLOW_FREE = 8 /* what is set for all airports does not count here */, SBX_BLOW_WAS = 16 /* the report before is `was` */ };
sbx_blow sbx_blow_of(const sbx_wind_report *r);
typedef struct {
    char icao[8];
    sbx_pt pos;
    double ft;               /* the ground there, above the sea */
    unsigned char have;      /* SBX_BLOW_* */
    sbx_blow hand, report;
    int64_t at;              /* Unix seconds: when the report was made */
    sbx_blow was;            /* what counted when it came, and when that was: the wind turns from there within SBX_WIND_TURNS_S */
    uint32_t was_ms;
} sbx_wind_station;
typedef struct {
    double ft;
    sbx_uv w;
} sbx_wind_level;

/* Plain data, but for the grids: whoever has it has a reference of each. All zero is no wind at all. */
typedef struct {
    int real;                /* the forecast and the reports count; 0: where nothing is set by hand it is calm */
    int64_t t0;              /* Unix seconds when the simulation's time was 0: it has the weather of its own time. 0: not known yet */
    const sbx_windgrid *g[2];/* before and after now; one or both can be NULL */
    int have_all;            /* set by hand for the ground everywhere: */
    sbx_blow all;
    double all_ft;           /* the ground there where no station is near, above the sea */
    sbx_wind_level level[SBX_WIND_BY_HAND]; /* and for altitudes, from low to high */
    unsigned nlevel;
    sbx_wind_station st[SBX_WIND_STATIONS];
    unsigned nst;
} sbx_wind;

/* The standard altitudes, those of the FAA's winds aloft forecast. The first SBX_WIND_SHOWN are what people are told. */
#define SBX_WIND_STANDARD 11u
#define SBX_WIND_SHOWN 9u
extern const double sbx_wind_standard_ft[SBX_WIND_STANDARD];
#define SBX_WIND_APART_FT 1000.0  /* a standard altitude nearer than that to one set by hand is not the next one */
#define SBX_WIND_TURNS_S 300      /* other weather comes in within that time */

#define SBX_WIND_LAYER_FT 2000.0  /* above the ground: from there on it blows as if there were none */
#define SBX_WIND_CIRCUIT_FT 1000.0/* above the ground: so high reaches a wind on the ground when nothing is known of that aloft, which is calm */
#define SBX_WIND_NEAR_NM 10.0     /* a station's wind is that of everything so near, */
#define SBX_WIND_FAR_NM 30.0      /* less and less up to here */

typedef struct sbx_air_now {
    sbx_uv w;
    double temp_c;           /* of the forecast, or the standard atmosphere's */
    double gust;             /* knots above the wind in gusts: what is left of those on the ground at this height */
} sbx_air_now;
/* What the air does there. ms: the simulation's time. Cheap: some hundred nanoseconds at worst. */
void sbx_wind_at(const sbx_wind *w, sbx_pt p, double alt_ft, uint32_t ms, sbx_air_now *out);
/* The wind on the ground of a station: by hand, reported, or estimated from the wind above. Returns which, SBX_BLOW_*; 0: calm, because
 * nothing is known. */
int sbx_wind_ground(const sbx_wind *w, const sbx_wind_station *t, uint32_t ms, sbx_blow *out);

sbx_wind_station *sbx_wind_find(sbx_wind *w, const char *icao);   /* NULL: none */
/* That station, new if it was not there. When there is no room, one goes that nobody set by hand: the farthest from here. NULL: all are. */
sbx_wind_station *sbx_wind_station_at(sbx_wind *w, const char *icao, sbx_pt pos, double ft);
void sbx_wind_forget(sbx_wind *w, const char *icao);
void sbx_wind_reported(sbx_wind_station *t, const sbx_blow *b, int64_t at, uint32_t ms); /* a report of that station has come */
void sbx_wind_everywhere(sbx_wind *w, sbx_uv v, double ft);       /* the same at every place and altitude, by hand; ft: the ground */
int sbx_wind_level_set(sbx_wind *w, double ft, sbx_uv v);         /* by hand, for an altitude: 0, or -1: there are too many */
int sbx_wind_level_off(sbx_wind *w, double ft);                   /* 0, or -1: there is none */
/* Another forecast: with the two there are, those stay that are the nearest before and after the simulation's time. */
void sbx_wind_grid(sbx_wind *w, const sbx_windgrid *g, uint32_t ms);
/* From now (Unix seconds) on it has the weather of now, by the forecasts a and b, one of which can be NULL. What it had goes over into that within
 * SBX_WIND_TURNS_S. 0, or -1: no memory, it is as before. */
int sbx_wind_catch_up(sbx_wind *w, const sbx_windgrid *a, const sbx_windgrid *b, int64_t now, uint32_t ms);
#define SBX_WIND_STEP_S 21600                           /* every so often there is one */
int64_t sbx_wind_time(const sbx_wind *w, uint32_t ms);  /* Unix seconds, 0: not known */
int64_t sbx_wind_step(int64_t t);                       /* the last such time at or before t */

/* ---- speeds in it ---------------------------------------------------------------------- */

/* The heading that keeps a track in that wind, and the speed over the ground then. 1, or 0: the wind across is too strong, or
 * it would go backwards: then the best there is, straight into it. */
int sbx_wind_crab(sbx_uv w, double track, double tas_kt, double *hdg, double *gs_kt);
/* Track and speed over the ground of who flies that heading. */
void sbx_wind_drift(sbx_uv w, double hdg, double tas_kt, double *track, double *gs_kt);
double sbx_isa_c(double alt_ft);                        /* the standard atmosphere's temperature */
double sbx_tas_kt(double ias_kt, double alt_ft, double temp_c); /* from an indicated speed (calibrated, no errors) */
double sbx_ias_kt(double tas_kt, double alt_ft, double temp_c);
double sbx_mach_kt(double temp_c);                      /* true airspeed at Mach 1 */

#endif

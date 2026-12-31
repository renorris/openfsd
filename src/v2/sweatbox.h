/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The records inside SWEATBOX_STATE (msg.h, docs/protocol-v2.md): what an
 * operator's client is told about the sweatbox. PURE, like the rest of v2/.
 *
 * A body is records one after another, each
 *   u8 kind || vu length || fields
 * in the primitives of msg.h. A reader skips kinds it does not know and bytes
 * after the last field it knows; a field that is missing at the end reads as
 * zero. So both sides can grow without a new version. Strings that are too
 * long are cut at a character by the writer; of a list that is longer than the
 * reader knows, the rest is passed over.
 *
 * A session can have several airports. All of that is said to a client whose
 * `watch` has the word `airports`; another one hears of the primary airport
 * only, as before there were more. While a session has that one alone, its
 * records are byte for byte what they were: max_airports, airports and at are
 * left out at the end of theirs when they say nothing.
 */
#ifndef OPENFSD_V2_SWEATBOX_H
#define OPENFSD_V2_SWEATBOX_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"
#include "v2/motion.h"

#define V2_SBX_BODY_MAX 7168u    /* of one SWEATBOX_STATE, and the data of one SWEATBOX_FILE */
#define V2_SBX_LINE_MAX 1024u    /* a command or reply line */
#define V2_SBX_FILENAME_MAX 48u  /* letters, digits, space and . _ - ( ), not first or last a space or '.' */
#define V2_SBX_FILE_MAX (1024u * 1024u)
#define V2_SBX_NAVDATA_MAX (32u * 1024u * 1024u) /* of a file with navigation data */
#define V2_SBX_PLACES_MAX (1024u * 1024u) /* of the list of airports */
#define V2_SBX_NAVDATA_SMALL (4u * 1024u * 1024u) /* and of one for a client that does not say "watch navdata world" */

/* SWEATBOX_FILE.kind, v2_sbx_file.kind. A server that does not know navigation data says 0 in v2_sbx_server.max_navdata;
 * a client that does says so with the command "watch navdata". PLACES is no file of the library: where the airports of SOURCE are
 * (v2_sbx_places_read), only for GET, and only from a server that says so in v2_sbx_source.places. */
enum { V2_SBX_F_AIRPORT = 1, V2_SBX_F_SCENARIO = 2, V2_SBX_F_SAVED = 3, V2_SBX_F_NAVDATA = 4, V2_SBX_F_PLACES = 5 };
uint32_t v2_sbx_file_max(int kind); /* bytes a file of this kind may have; 0: there is no such kind */
/* SWEATBOX_FILE.op */
enum { V2_SBX_OP_PUT = 1 /* C>S: store it */, V2_SBX_OP_GET = 2 /* C>S: send it (no data) */,
       V2_SBX_OP_DATA = 3 /* S>C: here it is */,
       V2_SBX_OP_LIVE = 4 /* S>C: the airport, or the navigation data, of the session joined. To a client that says `airports`:
                           * each airport, name is its ICAO, and all pieces of one come before those of the next */ };
/* SWEATBOX_REPLY.kind */
enum { V2_SBX_R_LINE = 1 /* more follows */, V2_SBX_R_OK = 2 /* done; the last line, may be empty */,
       V2_SBX_R_ERROR = 3 /* refused, why */, V2_SBX_R_REPORT = 4 /* id 0: a pilot's report */,
       V2_SBX_R_NOTICE = 5 /* id 0: from the session */, V2_SBX_R_COMMAND = 6 /* id 0: what another operator did */ };

enum { V2_SBX_K_SERVER = 1, V2_SBX_K_SESSION = 2, V2_SBX_K_CURRENT = 3, V2_SBX_K_SESSION_GONE = 4,
       V2_SBX_K_AIRCRAFT = 5, V2_SBX_K_GONE = 6, V2_SBX_K_FILE = 7, V2_SBX_K_FILE_GONE = 8, V2_SBX_K_RESET = 9,
       V2_SBX_K_ROUTE = 10, V2_SBX_K_FMS = 11, V2_SBX_K_FMS_LINE = 12,
       V2_SBX_K_AIRPORT = 13, V2_SBX_K_AIRPORT_GONE = 14, V2_SBX_K_SOURCE = 15, V2_SBX_K_FOUND = 16 };

typedef struct {                 /* SERVER: what this operator may do here */
    uint8_t enabled;             /* the sweatbox is on */
    uint8_t forced;              /* set by the server's options: nobody can switch it */
    uint8_t may_operate, may_admin;
    uint8_t min_rating;          /* to operate */
    uint32_t max_sessions, max_aircraft;
    uint32_t max_navdata;        /* bytes a file with navigation data may have; 0: this server knows none */
    uint32_t max_airports;       /* airports in one session, and AIRPORT records come; 0: an older server, or this client did not
                                  * say `airports`: the session has one, and only SESSION tells of it */
} v2_sbx_server;

#define V2_SBX_AIRPORTS_MAX 128u /* 16 codes of 7 characters, a blank between */
#define V2_SBX_WINDS 24u
typedef struct {                 /* the wind at an altitude */
    uint32_t ft;
    uint32_t dir, kt;            /* magnetic, 1 .. 360; both 0: calm */
    uint8_t hand;                /* 1: set by hand for this altitude */
} v2_sbx_wind;
enum { V2_SBX_WIND_REAL = 1, V2_SBX_WIND_NONE = 2 };                               /* v2_sbx_session.wind_base */
enum { V2_SBX_WIND_BY_HAND = 1, V2_SBX_WIND_REPORT = 2, V2_SBX_WIND_ESTIMATE = 3 }; /* .wind_from */
enum { V2_SBX_WIND_NO_SOURCE = 1, V2_SBX_WIND_COMING = 2, V2_SBX_WIND_LOST = 3 };  /* .wind_lack */
typedef struct {                 /* SESSION: one of those running */
    uint32_t id;                 /* 1.. */
    char name[33];
    char icao[8];                /* its primary airport, "" before one is loaded */
    char airport[V2_SBX_FILENAME_MAX + 1];
    char owner[11];              /* callsign */
    uint32_t owner_cid;
    uint8_t paused, mine;        /* mine: this operator may steer it */
    uint8_t delete_parked, spacing, reports;
    uint32_t elapsed_s;
    uint32_t arrivals, departures, aircraft, waiting, next_s;
    uint32_t freq_khz;           /* the command frequency */
    uint32_t rewind_s;           /* how far back it can go */
    char operators[160];         /* callsigns, blank between */
    uint32_t taxi_kt;            /* taxispeed, 0: each type its own */
    char navdata[V2_SBX_FILENAME_MAX + 1]; /* its navigation data in the library, "" none */
    char nav_cycle[8];           /* "2601", "" not known */
    char nav_to[12];             /* the last day of that, "2026-02-18", "" not known */
    uint8_t nav_private;         /* 1: only from an older server: that file is another account's, so this client does not get it */
    char wind[24];               /* on the ground at its airport, magnetic: "270/15G25"; "": calm, or an older server */
    uint8_t wind_base;           /* what is not set by hand: real, or none; 0: an older server, the rest says nothing */
    uint8_t wind_from;           /* where `wind` is from: V2_SBX_WIND_*; 0: nothing is known, or none is wanted */
    uint8_t wind_lack;           /* why there is no real weather: V2_SBX_WIND_*; 0: there is, or none is wanted */
    int32_t forecast_min, report_min; /* minutes since the forecast and the airport's report were made; -1: there is none */
    uint32_t nwind;
    v2_sbx_wind aloft[V2_SBX_WINDS]; /* above its airport, from low to high */
    char airports[V2_SBX_AIRPORTS_MAX]; /* the ICAOs of the airports that are worked, the primary first, a blank between.
                                  * "": icao alone (or an older server) */
} v2_sbx_session;

typedef struct {                 /* AIRCRAFT of the session joined */
    uint64_t session;            /* its session id on the network: the same as in HANDLE_BIND */
    char callsign[11];
    char type[16];
    uint8_t engine, weight, rules; /* 'J' 'L' 'I' */
    char dep[8], arr[8];
    uint32_t cruise_ft;
    char route[256], remarks[128];
    uint32_t squawk;             /* digits as a decimal number */
    uint8_t xpdr;                /* SBX_XPDR_* */
    int32_t lat_e7, lon_e7;
    int32_t alt_ft, vs_fpm;
    uint32_t gs_kt, hdg, track;  /* hdg magnetic, track true, whole degrees */
    uint8_t on_ground;
    uint8_t st;                  /* sbx_status */
    char status[64], todo[96];
    char runway[16], hold_short[16], on[16];
    int32_t want_hdg, want_alt, want_kt; /* -1: nothing */
    uint8_t landing, cleared_takeoff;
    int32_t traffic;
    uint8_t helo;
    uint32_t way;                /* the ROUTE it taxies along: its number, 0 none */
    uint32_t way_ft;             /* so far along it */
    uint32_t way_held;           /* bit by bit the holds of the ROUTE that still hold it */
    /* flying by a plan; without one (fms 0) the rest of them says nothing */
    uint32_t fms;                /* the FMS it has: its number, 0 none */
    int32_t fms_leg;             /* the leg it flies, 0..; -1: not along the plan now */
    uint8_t lnav, vnav;          /* LNAV_*, VNAV_* (sweatbox/fms.h) */
    char next[12];               /* the fix it flies to, "" */
    int32_t next_nm10, next_s;   /* tenths of a mile, and seconds to go; -1 not known */
    char approach[8];            /* in its plan, "" */
    uint8_t app_cleared;         /* cleared for it: 1, for the localizer only: 2 */
    uint8_t missed;              /* 1: it flies the missed approach of its plan */
    /* its motion as in a FULL state (v2/motion.h, and its units): v2_sbx_motion makes one of it, with lat_e7 and lon_e7 */
    uint8_t motion;              /* 1: it is there; 0: an older server, the rest of them says nothing */
    uint8_t mflags;              /* V2_MF_* */
    uint32_t t0;                 /* network time it was there */
    int32_t alt_cm;
    uint32_t hdg16;              /* true */
    int32_t pitch16, bank16;
    int32_t vn, ve, vu;
    int32_t yaw_rate, roll_rate, pitch_rate;
    int32_t acc_along, acc_vert;
    /* where it was told to leave the runway after the landing, until it has left it ("" and 0 from an older server too): */
    char exit[16];               /* along that taxiway */
    int32_t exit_side;           /* to that side: -1 left, 1 right */
    /* whether it goes on by itself: */
    uint8_t waits;               /* V2_SBX_WAITS_* */
    int32_t waits_s;             /* since then, seconds as in v2_sbx_session.elapsed_s; -1: it does not wait. waits and waits_s
                                  * both 0: an older server, which does not say */
    char behind[11];             /* the callsign of the aircraft that it stands behind, or is to land behind, "" */
    /* what an operator noted about it; it flies the same with and without (0 and "" from an older server too): */
    uint8_t cleared_land;        /* 1: cleared to land, until it has landed, goes around or gets another approach */
    char contact[24];            /* who its pilot talks to, as the operator wrote it: "TOWER 118.6" */
    char route_rest[257];        /* what goes on behind route where that is full, without a blank between ("" from an older server too) */
    uint8_t rerouted;            /* 1: an operator has given it another route since this one was filed (0 from an older server too) */
    uint32_t sid_top;            /* feet: where its climb on the departure in its plan ends, until it has flown that; 0: none ahead */
    uint8_t sid_top_by;          /* V2_SBX_TOP_* */
    uint32_t ias_kt;             /* indicated airspeed; 0: on the ground, or an older server */
    uint8_t clearance;           /* V2_SBX_CLR_*: its IFR clearance */
    char clr[320];               /* what it is cleared for, as the command `clr` takes it: "sid LUMI1A cvia 10000 sq 4321" */
    /* what a controller entered about it last, in their own client: suggestions for the clearance; 0: nothing */
    uint32_t atc_squawk;         /* digits as a decimal number */
    uint32_t atc_temp_ft, atc_cruise_ft; /* temporary and final altitude */
    char at[8];                  /* the ICAO of the airport it belongs to. "": the primary one, v2_sbx_session.icao (or an older server) */
    int32_t tod_nm10;            /* while it cruises along its plan: tenths of a mile to its top of descent, where it has to begin to go
                                  * down, or does so by itself. < 0: it is past it and waits to be told. 0: none, or an older server */
    uint32_t circuit;            /* in the traffic circuit: V2_SBX_CIRCUIT_* together, what it was told about this round */
    uint32_t circuit_nm10;       /* and the size of that, tenths of a mile. 0: it is in none, or an older server */
} v2_sbx_aircraft;
enum { V2_SBX_CIRCUIT_SHORT = 1 /* a short approach */, V2_SBX_CIRCUIT_EXTENDS = 2 /* this leg, until it is told to turn */,
       V2_SBX_CIRCUIT_270 = 4 /* it will turn to the next leg by a 270 */ };

enum { V2_SBX_CLR_OLD = 0,       /* an older server, which has no IFR clearances */
       V2_SBX_CLR_NONE = 1,      /* it needs none, or none any more */
       V2_SBX_CLR_WAITS = 2,     /* under IFR, before its departure, without one */
       V2_SBX_CLR_GIVEN = 3      /* clr says which */ };

enum { V2_SBX_TOP_NONE = 0,      /* no departure ahead, or an older server */
       V2_SBX_TOP_TOLD = 1,      /* the altitude that it was given itself */
       V2_SBX_TOP_SET = 2,       /* set for that departure: `topalt`, or the scenario */
       V2_SBX_TOP_PATH = 3,      /* the path of the departure ends there */
       V2_SBX_TOP_AIRPORT = 4    /* the airport's initial climb */ };

enum { V2_SBX_WAITS_NO = 0,
       V2_SBX_WAITS_BEHIND = 1,  /* it stands behind another aircraft */
       V2_SBX_WAITS_YOU = 2,     /* for an instruction: nothing happens before that */
       V2_SBX_WAITS_HELD = 3     /* it was told to hold position */ };

/* The motion of an aircraft into its record, whose lat_e7 and lon_e7 the caller sets, and out of it again: 1, or 0 when it has
 * none (an older server). What came over the network is put within the model's limits. */
void v2_sbx_motion_put(v2_sbx_aircraft *a, const v2_motion *m);
int v2_sbx_motion(const v2_sbx_aircraft *a, v2_motion *m);

#define V2_SBX_ROUTE_POINTS 240u
#define V2_SBX_ROUTE_HOLDS 11u
typedef struct {
    int32_t lat_e7, lon_e7;
} v2_sbx_point;
typedef struct {
    uint32_t at;                 /* the number of its point, 0.. */
    char name[16];               /* "": clear of the runway that it leaves */
} v2_sbx_hold;
typedef struct {                 /* ROUTE: the way an aircraft taxies along, and the one that comes after it */
    uint64_t session;            /* the aircraft */
    uint32_t way;                /* v2_sbx_aircraft.way: with another number there, this one is over. 0: it taxies along none, npoint
                                  * is 0, and there is only the one for later */
    uint32_t length_ft;
    uint32_t back;               /* up to this point it is pushed, tail first; 0: not at all */
    uint32_t npoint;
    v2_sbx_point point[V2_SBX_ROUTE_POINTS];
    uint32_t nhold;
    v2_sbx_hold hold[V2_SBX_ROUTE_HOLDS];
    uint8_t push;                /* 1: a pushback, all of it: what comes after `back` too, it is pulled forward there. 0 from an older
                                  * server too */
    /* the way it was told for after that one, or for after its landing; nthen 0: none, or an older server */
    uint32_t then_back;          /* up to this point of it it is pushed; 0: not at all */
    uint32_t nthen;
    v2_sbx_point then[V2_SBX_ROUTE_POINTS];
    uint32_t nthen_hold;
    v2_sbx_hold then_hold[V2_SBX_ROUTE_HOLDS];
} v2_sbx_route;

#define V2_SBX_FMS_LEGS 120u
#define V2_SBX_FMS_POINTS 400u
typedef struct {
    char name[12];               /* "NEVRI", "(3000)" where it ends at an altitude, "28L" */
    char via[8];                 /* the procedure or airway, "" direct */
    uint8_t sec;                 /* 0 en route, 1 SID, 2 STAR, 3 approach, 4 missed approach */
    uint32_t flags;              /* V2_SBX_L_* */
    v2_sbx_point pos;            /* where it ends; on the wire in 1e-5 degrees, from the leg before */
    uint8_t alt;                 /* SBX_ALT_* (sweatbox/navdata.h) */
    int32_t alt1, alt2;
    uint8_t spd;                 /* SBX_SPD_* */
    uint32_t kt;
    int32_t crs;                 /* magnetic, -1 none */
    uint32_t nm10;               /* its length, tenths of a mile */
    uint8_t turn;                /* 'L', 'R': of a hold, or the turn onto the leg when that is published; else 0 */
} v2_sbx_leg;
/* v2_sbx_leg.flags, the same as SBX_FL_* (sweatbox/sim.h) */
enum { V2_SBX_L_DONE = 1, V2_SBX_L_ACTIVE = 2, V2_SBX_L_OVERFLY = 4, V2_SBX_L_HOLD = 8, V2_SBX_L_GAP = 16,
       V2_SBX_L_TOLD = 32, V2_SBX_L_IAF = 64, V2_SBX_L_FAF = 128, V2_SBX_L_MAP = 256, V2_SBX_L_OPEN = 512,
       V2_SBX_L_HERE = 1024, V2_SBX_L_PLACE = 2048, V2_SBX_L_END = 4096, V2_SBX_L_LEFT = 8192, V2_SBX_L_LAST = 16384 };
typedef struct {                 /* FMS: the flight plan an aircraft flies by, as it is now */
    uint64_t session;            /* the aircraft */
    uint32_t fms;                /* v2_sbx_aircraft.fms: with another number there, this one is over */
    char dep[8], arr[8], rwy_dep[8], rwy_arr[8];
    char sid[8], sid_trans[8], star[8], star_trans[8], app[8], app_trans[8];
    uint32_t nleg;
    v2_sbx_leg leg[V2_SBX_FMS_LEGS]; /* from a few before the one it flies */
} v2_sbx_fms;
typedef struct {                 /* FMS_LINE: the line it will fly along that, from about where it was then */
    uint64_t session;
    uint32_t fms;
    uint32_t npoint;             /* 0: none is known */
    v2_sbx_point point[V2_SBX_FMS_POINTS]; /* on the wire in 1e-5 degrees (a metre), from the point before */
} v2_sbx_fms_line;

typedef struct {                 /* FILE of the server's library */
    uint8_t kind;                /* V2_SBX_F_* */
    char name[V2_SBX_FILENAME_MAX + 1];
    char icao[8];
    char owner[33];
    uint32_t owner_cid;
    uint8_t mine;                /* may be replaced or deleted by this operator */
    uint32_t size;
    uint32_t aircraft;           /* scenario: how many */
    uint64_t changed;            /* Unix time, seconds */
    char cycle[8];               /* navigation data: "2601", "" not known, */
    char from[12], to[12];       /* and its first and last day, "2026-01-22", or "" */
    uint8_t shared;              /* navigation data: 0, only its owner may have it; 1: whoever may use the sweatbox */
    uint8_t closed;              /* 1: another account's, not shared, which an administrator can only delete. Not to be fetched
                                  * or used, and there is nothing more here than its name, size and owner */
    char source[48];             /* navigation data: where it is from, as the file says */
} v2_sbx_file;

enum { V2_SBX_APT_COMING = 1, V2_SBX_APT_HERE = 2, V2_SBX_APT_NOBODY = 3 /* nobody has it */ };
enum { V2_SBX_FROM_LIBRARY = 1, V2_SBX_FROM_SERVER = 2 /* its airport data: SOURCE */,
       V2_SBX_FROM_FILE = 3 /* a scenario or a saved session brought it along */ };
#define V2_SBX_RUNWAYS_MAX 96
enum { V2_SBX_RUNWAY_HAND = 1 /* the command `active` */, V2_SBX_RUNWAY_WIND, V2_SBX_RUNWAY_TRAFFIC /* in a light wind */,
       V2_SBX_RUNWAY_CALM /* and without any: as before, or the longest */ };
typedef struct {                 /* AIRPORT of the session joined, only to a client that says `airports`. AIRPORT_GONE: only icao */
    char icao[8];
    char name[48];               /* "" not known */
    int32_t lat_e7, lon_e7;      /* 0, 0: not known */
    int32_t field_ft;
    int32_t var10;               /* variation, tenths of a degree, east positive */
    uint8_t state;               /* V2_SBX_APT_* */
    uint8_t primary;             /* 1: v2_sbx_session.icao */
    uint8_t worked;              /* 1: its arrivals wait for a clearance; 0: it runs by itself */
    uint8_t source;              /* V2_SBX_FROM_*, 0 not known */
    char file[V2_SBX_FILENAME_MAX + 1]; /* its name in the library, "" */
    uint32_t gen;                /* another number: another layout, which follows as LIVE. 0: it has none yet */
    uint32_t aircraft;           /* that belong to it */
    uint32_t inbound;            /* filed to it, and near */
    uint32_t waiting;            /* of its aircraft, those that wait for an instruction */
    /* The wind there, each as in v2_sbx_session, which has what is the same everywhere: wind_base, wind_lack, forecast_min. While
     * there is no layout: "", 0, -1, none. */
    char wind[24];
    uint8_t wind_from;
    int32_t report_min;
    uint32_t nwind;
    v2_sbx_wind aloft[V2_SBX_WINDS];
    /* The ends of its runways that are in use, the active runway first: "28L 28R 34". "": no layout yet, or an older server */
    char runways[V2_SBX_RUNWAYS_MAX];
    uint8_t runway_from;         /* why that one is active: V2_SBX_RUNWAY_*, 0 there is none */
} v2_sbx_airport;

enum { V2_SBX_SOURCE_NONE = 0 /* this server cannot have them */, V2_SBX_SOURCE_OFF = 1 /* no administrator has added them */,
       V2_SBX_SOURCE_COMING = 2, V2_SBX_SOURCE_READY = 3, V2_SBX_SOURCE_FAILED = 4 /* it tries again by itself */ };
typedef struct {                 /* SOURCE: the airports the server has beside its library's; only to a client that says `airports` */
    uint8_t state;               /* V2_SBX_SOURCE_* */
    uint8_t percent;             /* of them that is there, while they are COMING */
    uint8_t places;              /* 1: a GET of V2_SBX_F_PLACES gives the list of where they are. 0 from an older server */
} v2_sbx_source;

/* The list of V2_SBX_F_PLACES: a byte 1, then the airports, those that matter most first. */
enum { V2_SBX_PLACE_STRIP = 0, V2_SBX_PLACE_TAXIWAYS = 1, V2_SBX_PLACE_TOWER = 2, V2_SBX_PLACE_LARGE = 3 /* a tower, and much to taxi on */ };
typedef struct {
    char code[8];                /* what `center` and `airport` take: 1 to 7 capital letters and digits */
    uint8_t size;                /* V2_SBX_PLACE_* */
    int32_t lat_e7, lon_e7;
} v2_sbx_place;
int v2_sbx_places_begin(buf *b);                      /* these two: 0, or -1: the buffer is full, or that is no such place */
int v2_sbx_places_put(buf *b, const v2_sbx_place *p);
int v2_sbx_places_open(slice file, slice *rest);      /* 0, or -1: it is no such list */
int v2_sbx_places_next(slice *rest, v2_sbx_place *p); /* 1; 0: that was all; -1: damaged */

#define V2_SBX_FOUND_MAX 20u
typedef struct {
    char icao[8];                /* or the code it is known by, where it has none */
    char name[48];
    int32_t lat_e7, lon_e7;      /* 0, 0: not known */
    uint8_t library;             /* 1: it is in the library */
} v2_sbx_hit;
typedef struct {                 /* FOUND: the answer to the command `find`, before the reply that ends it */
    uint32_t id;                 /* the command's */
    uint8_t coming;              /* 1: the list of SOURCE is not there yet: the same command finds more later */
    uint32_t nhit;
    v2_sbx_hit hit[V2_SBX_FOUND_MAX]; /* the best first */
} v2_sbx_found;

typedef struct {                 /* CURRENT */
    uint32_t id;                 /* the session this operator is in, 0: none */
    char at[8];                  /* the airport of it where they work: commands that name none are about this one. "": the primary one.
                                  * Only to a client that says `airports` */
} v2_sbx_current;

typedef struct {
    uint8_t kind;                /* V2_SBX_K_* */
    union {
        v2_sbx_server server;
        v2_sbx_session session;
        v2_sbx_current current;
        uint32_t id;             /* SESSION_GONE */
        v2_sbx_aircraft ac;
        uint64_t gone;           /* GONE: the aircraft's session */
        v2_sbx_route route;
        v2_sbx_fms fms;
        v2_sbx_fms_line line;
        v2_sbx_file file;        /* FILE, FILE_GONE (kind, name and owner_cid: each account has navigation data by its own names) */
        v2_sbx_airport airport;  /* AIRPORT, AIRPORT_GONE */
        v2_sbx_source source;
        v2_sbx_found found;
        /* RESET: forget the aircraft; all of them follow (joined another session, or went back in time) */
    } u;
} v2_sbx_record;

/* Append one record. 0, or -1 (it does not fit in V2_SBX_BODY_MAX: b is as
 * before; send what is there and start a new body). */
int v2_sbx_put(buf *b, const v2_sbx_record *r);
/* The next record: 1 and *out, 0 at the end, -1 malformed. A kind not known
 * is skipped. *at starts at 0. */
int v2_sbx_next(slice body, size_t *at, v2_sbx_record *out);
int v2_sbx_filename_ok(slice name);

#endif

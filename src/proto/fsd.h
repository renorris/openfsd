/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* FSD wire format: framing, tokenizing, packet types, validation.
 *
 * PURE module: no I/O, no allocation, no globals. A parsed packet borrows
 * the bytes of the line it was parsed from.
 *
 * Line grammar (see docs/protocol/overview.md):
 *   line   = prefix field *( ":" field ) CRLF
 *   prefix = 1 char ("@", "^", "%", "'") or 3 chars ("#AP", "$CQ", ...)
 *   The prefix is glued to the first field: "#APN123:SERVER:..."
 */
#ifndef OPENFSD_PROTO_FSD_H
#define OPENFSD_PROTO_FSD_H

#include <stddef.h>
#include <stdint.h>

#include "core/slice.h"

/* Maximum line length the server accepts, excluding CRLF. */
#define FSD_MAX_LINE 4096u
/* Fields stored per packet; more are counted in nf and reachable via fsd_rest. */
#define FSD_MAX_FIELDS 48u

typedef enum {
    FSD_UNKNOWN = 0,
    FSD_ADD_ATC,           /* #AA */
    FSD_ADD_PILOT,         /* #AP */
    FSD_DELETE_ATC,        /* #DA */
    FSD_DELETE_PILOT,      /* #DP */
    FSD_TEXT_MESSAGE,      /* #TM */
    FSD_PILOT_POSITION,    /* @   */
    FSD_FAST_POSITION,     /* ^   */
    FSD_SLOW_POSITION,     /* #SL */
    FSD_STOPPED_POSITION,  /* #ST */
    FSD_ATC_POSITION,      /* %   */
    FSD_SECONDARY_VIS,     /* '   */
    FSD_CLIENT_QUERY,      /* $CQ */
    FSD_CLIENT_RESPONSE,   /* $CR */
    FSD_PRO_CONTROLLER,    /* #PC */
    FSD_SQUAWKBOX,         /* #SB */
    FSD_METAR_REQUEST,     /* $AX */
    FSD_METAR_RESPONSE,    /* $AR */
    FSD_WEATHER_REQUEST,   /* #WX */
    FSD_WIND_DATA,         /* #WD */
    FSD_CLOUD_DATA,        /* #CD */
    FSD_TEMP_DATA,         /* #TD */
    FSD_KILL,              /* $!! */
    FSD_AUTH_CHALLENGE,    /* $ZC */
    FSD_AUTH_RESPONSE,     /* $ZR */
    FSD_HANDOFF_REQUEST,   /* $HO */
    FSD_HANDOFF_ACCEPT,    /* $HA */
    FSD_FLIGHT_PLAN,       /* $FP */
    FSD_FP_AMENDMENT,      /* $AM */
    FSD_PING,              /* $PI */
    FSD_PONG,              /* $PO */
    FSD_CLIENT_IDENT,      /* $ID */
    FSD_SERVER_IDENT,      /* $DI */
    FSD_ERROR,             /* $ER */
    FSD_SEND_FAST,         /* $SF */
    FSD_CHANGE_SERVER,     /* $XX */
    FSD_TYPE_COUNT
} fsd_type;

typedef struct {
    fsd_type type;
    slice line;                  /* whole line, CR/LF stripped */
    size_t nf;                   /* number of fields (colons + 1), may exceed FSD_MAX_FIELDS */
    slice f[FSD_MAX_FIELDS];     /* f[0] has the prefix removed */
} fsd_packet;

/* Framing: find the next complete line in `data`. On success sets *line
 * (without CR/LF) and *consumed (bytes including the terminator) and returns 1.
 * Returns 0 when no complete line is present yet, and -1 when more than
 * FSD_MAX_LINE bytes arrive without a terminator. Accepts CRLF and bare LF. */
int fsd_next_line(slice data, slice *line, size_t *consumed);

/* Identify the packet type from the first bytes of a line. */
fsd_type fsd_type_of(slice line);
const char *fsd_prefix(fsd_type t);  /* "#AP", "@", ... or "" */
const char *fsd_type_name(fsd_type t);

/* Tokenize a line. Unknown prefixes still tokenize (type FSD_UNKNOWN, f[0]
 * is the raw first field). Returns 0, or -1 for an empty line. */
int fsd_parse(slice line, fsd_packet *out);

slice fsd_field(const fsd_packet *p, size_t i);  /* empty slice if i >= nf */
/* Bytes from the start of field i to the end of the line (fields joined with
 * ':'), e.g. text-message bodies and flight-plan sections that may contain colons. */
slice fsd_rest(const fsd_packet *p, size_t i);
/* The sender callsign: field 1 for '@' pilot positions, field 0 otherwise. */
slice fsd_source(const fsd_packet *p);

/* ---- enumerations ------------------------------------------------------ */

typedef enum {
    FSD_ERR_OK = 0,
    FSD_ERR_CALLSIGN_IN_USE = 1,
    FSD_ERR_CALLSIGN_INVALID = 2,
    FSD_ERR_ALREADY_REGISTERED = 3,
    FSD_ERR_SYNTAX = 4,
    FSD_ERR_SOURCE_INVALID = 5,
    FSD_ERR_INVALID_LOGON = 6,
    FSD_ERR_NO_SUCH_CALLSIGN = 7,
    FSD_ERR_NO_FLIGHT_PLAN = 8,
    FSD_ERR_NO_WEATHER_PROFILE = 9,
    FSD_ERR_INVALID_PROTOCOL_REVISION = 10,
    FSD_ERR_REQUESTED_LEVEL_TOO_HIGH = 11,
    FSD_ERR_SERVER_FULL = 12,
    FSD_ERR_CERTIFICATE_SUSPENDED = 13,
    FSD_ERR_INVALID_CONTROL = 14,
    FSD_ERR_INVALID_POSITION_FOR_RATING = 15,
    FSD_ERR_UNAUTHORIZED_SOFTWARE = 16,
    FSD_ERR_AUTH_RESPONSE_TIMEOUT = 17
} fsd_error;

typedef enum {
    FSD_RATING_INACTIVE = -1,
    FSD_RATING_SUSPENDED = 0,
    FSD_RATING_OBSERVER = 1,
    FSD_RATING_S1 = 2,
    FSD_RATING_S2 = 3,
    FSD_RATING_S3 = 4,
    FSD_RATING_C1 = 5,
    FSD_RATING_C2 = 6,
    FSD_RATING_C3 = 7,
    FSD_RATING_I1 = 8,
    FSD_RATING_I2 = 9,
    FSD_RATING_I3 = 10,
    FSD_RATING_SUPERVISOR = 11,
    FSD_RATING_ADMINISTRATOR = 12
} fsd_rating;

typedef enum {
    FSD_FACILITY_OBS = 0,
    FSD_FACILITY_FSS = 1,
    FSD_FACILITY_DEL = 2,
    FSD_FACILITY_GND = 3,
    FSD_FACILITY_TWR = 4,
    FSD_FACILITY_APP = 5,
    FSD_FACILITY_CTR = 6
} fsd_facility;

#define FSD_PROTO_REV_CLASSIC 100
#define FSD_PROTO_REV_VATSIM2022 101

/* ---- validation -------------------------------------------------------- */

/* 2..10 chars of A-Z 0-9 - _ and not a reserved name (SERVER, CLIENT, FP). */
int fsd_callsign_valid(slice cs);
/* Whether a controller with `rating` may log in as `facility`. */
int fsd_facility_allowed(int rating, int facility);

/* ---- field codecs ------------------------------------------------------- */

typedef struct {
    double pitch;    /* degrees, (-180, 180], nose up positive */
    double bank;     /* degrees, (-180, 180], right wing down positive */
    double heading;  /* degrees, [0, 360) */
    int on_ground;   /* bit 1 */
} fsd_pbh;

/* 32-bit packed attitude: pitch(10) bank(10) heading(10) onground(1) unused(1). */
void fsd_pbh_unpack(uint32_t packed, fsd_pbh *out);
uint32_t fsd_pbh_pack(const fsd_pbh *in);

#endif

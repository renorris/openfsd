/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The records the nas engine exchanges with the ATC client over the hub,
 * in their MessagePack form (arrays in key order, enums as member names),
 * and the flight plan conversions between them and v2 plans.
 *
 * Pure: no I/O, no globals. Writers append one value to a buf; readers
 * take an mp_reader positioned at the value and copy what they keep into
 * fixed fields (too long is an error: -1).
 */
#ifndef OPENFSD_NAS_DTO_H
#define OPENFSD_NAS_DTO_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/msgpack.h"
#include "core/slice.h"
#include "atc/facility.h"
#include "v2/msg.h"

#define NAS_TOPIC_RAW 256
#define NAS_MAX_FREQS 16

/* ---- topics ---------------------------------------------------------------- */

/* A subscription topic: category, facility, subset and sector. The client
 * matches topics on all four exactly, so the bytes it sent are kept and
 * written back as they were. */
typedef struct {
    char category[40];
    char facility[NAS_ID_MAX + 1];
    int has_subset;
    int64_t subset;
    int has_sector;
    char sector[NAS_ID_MAX + 1];
    uint8_t raw[NAS_TOPIC_RAW];
    size_t raw_len;
} nas_topic;

int nas_topic_read(mp_reader *r, nas_topic *t);
void nas_topic_put(buf *b, const nas_topic *t);
int nas_topic_eq(const nas_topic *a, const nas_topic *b);

/* ---- records from the client ---------------------------------------------------- */

typedef struct {
    char artcc[NAS_ID_MAX + 1];
    char facility[NAS_ID_MAX + 1];
    char position[NAS_ID_MAX + 1];
    char role[16];            /* Observer, Controller, Student, Instructor */
    char rating[16];          /* Observer .. Administrator */
    char client_name[33];
    char client_version[33];
    char real_name[65];
    char info[1025];          /* controller info, may be "" */
    int pseudo;
} nas_start_dto;

int nas_read_start(mp_reader *r, nas_start_dto *out);

/* A flight plan as the client creates or amends it (every field, the
 * unchanged ones copied from the current plan). */
typedef struct {
    char aircraft_id[16];
    int has_beacon;
    uint16_t beacon;          /* octal value */
    char equipment[65];
    int64_t speed;
    char altitude[17];
    char dep[9], dest[9], alternate[9];
    char route[2049];
    char remarks[1025];
    int64_t etd, atd, hrs, mins, fuel_hrs, fuel_mins;
    char faa_suffix[4];
} nas_fp_edit;

int nas_read_fp_edit(mp_reader *r, nas_fp_edit *out);

/* SetFrequencies' arguments array: transmit and receive lists, Hz. */
int nas_read_freqs(mp_reader *r, uint32_t *tx, size_t *ntx, uint32_t *rx, size_t *nrx);

/* Network rating and position role names <-> numbers (FSD numbering for
 * ratings: 1 Observer .. 12 Administrator). 0 / -1 if unknown. */
int nas_rating_of(const char *name);
const char *nas_rating_name(int rating);

/* ---- records to the client --------------------------------------------------- */

typedef struct {
    const char *id;
    const char *callsign;
    uint32_t freq_hz;             /* 0: nil */
    int active, primary;
    const char *facility_id;      /* NULL: nil (not one of ours) */
    const char *radar_facility_id;
    const char *facility_name;
    const char *type;             /* Artcc, NonNas, Tracon, Atct, Other */
    const char *role;             /* Observer, Controller, Student, Instructor */
    const char *name;
    int has_subset;
    int subset;
    const char *sector_id;
    const char *radio_name;
    const char *real_name;
    const char *handoff;          /* primary handoff string, NULL: none */
    const char (*valid)[24];      /* every string that hands off to it (NULL: just handoff) */
    size_t nvalid;
    const char *position_id;
} nas_open_pos;

void nas_put_open_position(buf *b, const nas_open_pos *p);

typedef struct {
    const char *raw;
    int has_alt, has_low;
    int alt, low;                 /* hundreds of feet */
    int vfr, otp, above;
} nas_alt;

/* Altitude text as filed ("FL350", "35000", "VFR", "VFR/105", "OTP/105",
 * "170B190", "ABV 105") in hundreds of feet. */
void nas_alt_parse(const char *s, nas_alt *out);

/* What an equipment field says: "H/B772/L" (FAA), "B738/M-SDE2E3FGHIRWY/LB1"
 * (ICAO) or a bare type. */
typedef struct {
    char type[17];
    char wake[4];
    char icao_equipment[65];
    char icao_surveillance[17];
    char faa_suffix[4];
    int rvsm;
} nas_equip;

void nas_equip_parse(const char *s, nas_equip *out);

struct nas_sector_spec;

typedef struct {
    const char *aircraft_id;
    const char *cid;               /* computer id, 3 characters */
    const char *status;            /* Proposed, Tentative, Active */
    int has_beacon;
    uint16_t beacon;               /* octal value */
    const struct nas_sector_spec *assigned_by; /* who assigned the code (NULL: nil) */
    const char *equipment;
    int speed;
    const char *altitude;
    const char *dep, *dest, *alternate;
    slice route, remarks;
    int etd, atd, hrs, mins, fuel_hrs, fuel_mins;
    const char *pilot_name;        /* NULL: nil */
    const char *pilot_id;          /* NULL: nil */
    long long received_s;          /* unix seconds */
    int tdls_dumped;
    const uint8_t *clearance;      /* a ClearanceDto as MessagePack; NULL: nil */
    size_t clearance_len;
    const uint8_t *hold;           /* a HoldAnnotationsDto as MessagePack; NULL: nil */
    size_t hold_len;
} nas_fp;

void nas_put_flight_plan(buf *b, const nas_fp *f);

/* SessionInfoDto with one position. */
void nas_put_session_info(buf *b, const char *id, const char *artcc, const char *facility, const nas_pos *p,
                          const char *role, const char *callsign, int active);

void nas_put_text_message(buf *b, const char *from, const char *text);
void nas_put_radio_message(buf *b, const char *from, const uint32_t *freq_hz, size_t n, const char *text);

/* A beacon code (octal value) as the client writes it: the four digits read
 * as a decimal number (04602 -> 4602). */
int nas_code_decimal(uint16_t code);
/* And back: -1 if a digit is 8 or 9 or it is out of range. */
int nas_code_from_decimal(int64_t v, uint16_t *out);

/* A v2 plan from an edit. rules: the plan's current rules ("" for a new
 * plan); a VFR altitude makes it "V". Strings point into e and into the
 * scratch numbers (which must outlive p). 0, or -1 if a field breaks v2's
 * limits. */
typedef struct {
    char tas[9], etd[9], atd[9], hrs[5], mins[5], fuel_hrs[5], fuel_mins[5];
} nas_fp_scratch;
int nas_plan_from_edit(const nas_fp_edit *e, const char *rules, nas_fp_scratch *s, v2_plan *p);

/* "HHMM" text as an integer (0 if not a number). */
int nas_int_of(slice s);

#endif

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The records of SWEATBOX_STATE: one const field table a kind, one writer
 * and one reader, like the message catalog (msg.c). See sweatbox.h and
 * docs/protocol-v2.md, "Sweatbox records". */
#include <stddef.h>
#include <string.h>

#include "v2/msg.h"
#include "v2/sweatbox.h"

enum {
    R_U8,  /* uint8_t */
    R_VU,  /* uint32_t varint */
    R_VU64,/* uint64_t varint */
    R_U64, /* uint64_t, eight bytes */
    R_I32, /* int32_t, four bytes */
    R_SVU, /* int32_t, varint: 2n, or -2n - 1 for a negative n */
    R_STR, /* char[size]: at most size - 1 bytes */
    R_PTS, /* v2_sbx_point[size], how many in the uint32_t before it: varint, then two times four bytes each */
    R_HOLDS, /* v2_sbx_hold[size], the same: varint, then varint and text each */
    R_LINE,  /* v2_sbx_point[size], the same: varint, then for each how far from the one before it, two R_SVU in STEP */
    R_LEGS,  /* v2_sbx_leg[size], the same: varint, then each as varint length and its fields, f_leg */
    R_WINDS, /* v2_sbx_wind[size], the same with f_wind */
    R_HITS   /* v2_sbx_hit[size], the same with f_hit */
};
#define STEP 100 /* 1e-5 degrees, in units of lat_e7 */

typedef struct {
    unsigned char kind;
    unsigned short off, size;
} field;

#define F_U8(s, m) {R_U8, (unsigned short)offsetof(s, m), 1}
#define F_VU(s, m) {R_VU, (unsigned short)offsetof(s, m), 4}
#define F_VU64(s, m) {R_VU64, (unsigned short)offsetof(s, m), 8}
#define F_U64(s, m) {R_U64, (unsigned short)offsetof(s, m), 8}
#define F_I32(s, m) {R_I32, (unsigned short)offsetof(s, m), 4}
#define F_SVU(s, m) {R_SVU, (unsigned short)offsetof(s, m), 4}
#define F_STR(s, m) {R_STR, (unsigned short)offsetof(s, m), (unsigned short)sizeof(((s *)0)->m)}
#define F_LIST(k, s, m) {k, (unsigned short)offsetof(s, m), (unsigned short)NF(((s *)0)->m)}
#define NF(a) (sizeof(a) / sizeof((a)[0]))

static const field f_server[] = {
    F_U8(v2_sbx_server, enabled),       F_U8(v2_sbx_server, forced),
    F_U8(v2_sbx_server, may_operate),   F_U8(v2_sbx_server, may_admin),
    F_U8(v2_sbx_server, min_rating),    F_VU(v2_sbx_server, max_sessions),
    F_VU(v2_sbx_server, max_aircraft),  F_VU(v2_sbx_server, max_navdata),
    F_VU(v2_sbx_server, max_airports), /* lone_end */
};
static const field f_session[] = {
    F_VU(v2_sbx_session, id),           F_STR(v2_sbx_session, name),
    F_STR(v2_sbx_session, icao),        F_STR(v2_sbx_session, airport),
    F_STR(v2_sbx_session, owner),       F_VU(v2_sbx_session, owner_cid),
    F_U8(v2_sbx_session, paused),       F_U8(v2_sbx_session, mine),
    F_U8(v2_sbx_session, delete_parked), F_U8(v2_sbx_session, spacing),
    F_U8(v2_sbx_session, reports),      F_VU(v2_sbx_session, elapsed_s),
    F_VU(v2_sbx_session, arrivals),     F_VU(v2_sbx_session, departures),
    F_VU(v2_sbx_session, aircraft),     F_VU(v2_sbx_session, waiting),
    F_VU(v2_sbx_session, next_s),       F_VU(v2_sbx_session, freq_khz),
    F_VU(v2_sbx_session, rewind_s),     F_STR(v2_sbx_session, operators),
    F_VU(v2_sbx_session, taxi_kt),
    F_STR(v2_sbx_session, navdata),     F_STR(v2_sbx_session, nav_cycle),
    F_STR(v2_sbx_session, nav_to),      F_U8(v2_sbx_session, nav_private),
    F_STR(v2_sbx_session, wind),        F_U8(v2_sbx_session, wind_base),
    F_U8(v2_sbx_session, wind_from),    F_U8(v2_sbx_session, wind_lack),
    F_SVU(v2_sbx_session, forecast_min), F_SVU(v2_sbx_session, report_min),
    F_LIST(R_WINDS, v2_sbx_session, aloft),
    F_STR(v2_sbx_session, airports), /* lone_end */
};
static const field f_wind[] = {
    F_VU(v2_sbx_wind, ft),              F_VU(v2_sbx_wind, dir),
    F_VU(v2_sbx_wind, kt),              F_U8(v2_sbx_wind, hand),
};
static const field f_aircraft[] = {
    F_U64(v2_sbx_aircraft, session),    F_STR(v2_sbx_aircraft, callsign),
    F_STR(v2_sbx_aircraft, type),       F_U8(v2_sbx_aircraft, engine),
    F_U8(v2_sbx_aircraft, weight),      F_U8(v2_sbx_aircraft, rules),
    F_STR(v2_sbx_aircraft, dep),        F_STR(v2_sbx_aircraft, arr),
    F_VU(v2_sbx_aircraft, cruise_ft),   F_STR(v2_sbx_aircraft, route),
    F_STR(v2_sbx_aircraft, remarks),    F_VU(v2_sbx_aircraft, squawk),
    F_U8(v2_sbx_aircraft, xpdr),        F_I32(v2_sbx_aircraft, lat_e7),
    F_I32(v2_sbx_aircraft, lon_e7),     F_I32(v2_sbx_aircraft, alt_ft),
    F_I32(v2_sbx_aircraft, vs_fpm),     F_VU(v2_sbx_aircraft, gs_kt),
    F_VU(v2_sbx_aircraft, hdg),         F_VU(v2_sbx_aircraft, track),
    F_U8(v2_sbx_aircraft, on_ground),   F_U8(v2_sbx_aircraft, st),
    F_STR(v2_sbx_aircraft, status),     F_STR(v2_sbx_aircraft, todo),
    F_STR(v2_sbx_aircraft, runway),     F_STR(v2_sbx_aircraft, hold_short),
    F_STR(v2_sbx_aircraft, on),         F_I32(v2_sbx_aircraft, want_hdg),
    F_I32(v2_sbx_aircraft, want_alt),   F_I32(v2_sbx_aircraft, want_kt),
    F_U8(v2_sbx_aircraft, landing),     F_U8(v2_sbx_aircraft, cleared_takeoff),
    F_I32(v2_sbx_aircraft, traffic),    F_U8(v2_sbx_aircraft, helo),
    F_VU(v2_sbx_aircraft, way),         F_VU(v2_sbx_aircraft, way_ft),
    F_VU(v2_sbx_aircraft, way_held),
    F_VU(v2_sbx_aircraft, fms),         F_SVU(v2_sbx_aircraft, fms_leg),
    F_U8(v2_sbx_aircraft, lnav),        F_U8(v2_sbx_aircraft, vnav),
    F_STR(v2_sbx_aircraft, next),       F_SVU(v2_sbx_aircraft, next_nm10),
    F_SVU(v2_sbx_aircraft, next_s),     F_STR(v2_sbx_aircraft, approach),
    F_U8(v2_sbx_aircraft, app_cleared), F_U8(v2_sbx_aircraft, missed),
    F_U8(v2_sbx_aircraft, motion),      F_U8(v2_sbx_aircraft, mflags),
    F_VU(v2_sbx_aircraft, t0),          F_SVU(v2_sbx_aircraft, alt_cm),
    F_VU(v2_sbx_aircraft, hdg16),       F_SVU(v2_sbx_aircraft, pitch16),
    F_SVU(v2_sbx_aircraft, bank16),     F_SVU(v2_sbx_aircraft, vn),
    F_SVU(v2_sbx_aircraft, ve),         F_SVU(v2_sbx_aircraft, vu),
    F_SVU(v2_sbx_aircraft, yaw_rate),   F_SVU(v2_sbx_aircraft, roll_rate),
    F_SVU(v2_sbx_aircraft, pitch_rate), F_SVU(v2_sbx_aircraft, acc_along),
    F_SVU(v2_sbx_aircraft, acc_vert),
    F_STR(v2_sbx_aircraft, exit),       F_SVU(v2_sbx_aircraft, exit_side),
    F_U8(v2_sbx_aircraft, waits), F_SVU(v2_sbx_aircraft, waits_s), F_STR(v2_sbx_aircraft, behind),
    F_U8(v2_sbx_aircraft, cleared_land), F_STR(v2_sbx_aircraft, contact),
    F_STR(v2_sbx_aircraft, route_rest), F_U8(v2_sbx_aircraft, rerouted),
    F_VU(v2_sbx_aircraft, sid_top),     F_U8(v2_sbx_aircraft, sid_top_by),
    F_VU(v2_sbx_aircraft, ias_kt),      F_U8(v2_sbx_aircraft, clearance),
    F_STR(v2_sbx_aircraft, clr),        F_VU(v2_sbx_aircraft, atc_squawk),
    F_VU(v2_sbx_aircraft, atc_temp_ft), F_VU(v2_sbx_aircraft, atc_cruise_ft),
    F_STR(v2_sbx_aircraft, at),         F_SVU(v2_sbx_aircraft, tod_nm10),
    F_VU(v2_sbx_aircraft, circuit),     F_VU(v2_sbx_aircraft, circuit_nm10), /* lone_end, all four */
};
static const field f_route[] = {
    F_U64(v2_sbx_route, session),       F_VU(v2_sbx_route, way),
    F_VU(v2_sbx_route, length_ft),      F_VU(v2_sbx_route, back),
    F_LIST(R_PTS, v2_sbx_route, point), F_LIST(R_HOLDS, v2_sbx_route, hold),
    F_U8(v2_sbx_route, push),           F_VU(v2_sbx_route, then_back),
    F_LIST(R_PTS, v2_sbx_route, then),  F_LIST(R_HOLDS, v2_sbx_route, then_hold),
};
static const field f_fms[] = {
    F_U64(v2_sbx_fms, session),         F_VU(v2_sbx_fms, fms),
    F_STR(v2_sbx_fms, dep),             F_STR(v2_sbx_fms, arr),
    F_STR(v2_sbx_fms, rwy_dep),         F_STR(v2_sbx_fms, rwy_arr),
    F_STR(v2_sbx_fms, sid),             F_STR(v2_sbx_fms, sid_trans),
    F_STR(v2_sbx_fms, star),            F_STR(v2_sbx_fms, star_trans),
    F_STR(v2_sbx_fms, app),             F_STR(v2_sbx_fms, app_trans),
    F_LIST(R_LEGS, v2_sbx_fms, leg),
};
static const field f_leg[] = { /* pos: from the leg before it, in STEP */
    F_STR(v2_sbx_leg, name),            F_STR(v2_sbx_leg, via),
    F_U8(v2_sbx_leg, sec),              F_VU(v2_sbx_leg, flags),
    F_SVU(v2_sbx_leg, pos.lat_e7),      F_SVU(v2_sbx_leg, pos.lon_e7),
    F_U8(v2_sbx_leg, alt),              F_SVU(v2_sbx_leg, alt1),
    F_SVU(v2_sbx_leg, alt2),            F_U8(v2_sbx_leg, spd),
    F_VU(v2_sbx_leg, kt),               F_SVU(v2_sbx_leg, crs),
    F_VU(v2_sbx_leg, nm10),             F_U8(v2_sbx_leg, turn),
};
static const field f_line[] = {
    F_U64(v2_sbx_fms_line, session),    F_VU(v2_sbx_fms_line, fms),
    F_LIST(R_LINE, v2_sbx_fms_line, point),
};
/* The count of a list is right before it. */
typedef char winds_after_count[offsetof(v2_sbx_session, aloft) == offsetof(v2_sbx_session, nwind) + 4u ? 1 : -1];
typedef char its_winds_after_count[offsetof(v2_sbx_airport, aloft) == offsetof(v2_sbx_airport, nwind) + 4u ? 1 : -1];
typedef char legs_after_count[offsetof(v2_sbx_fms, leg) == offsetof(v2_sbx_fms, nleg) + 4u ? 1 : -1];
typedef char line_after_count[offsetof(v2_sbx_fms_line, point) == offsetof(v2_sbx_fms_line, npoint) + 4u ? 1 : -1];
typedef char points_after_count[offsetof(v2_sbx_route, point) == offsetof(v2_sbx_route, npoint) + 4u ? 1 : -1];
typedef char holds_after_count[offsetof(v2_sbx_route, hold) == offsetof(v2_sbx_route, nhold) + 4u ? 1 : -1];
typedef char then_after_count[offsetof(v2_sbx_route, then) == offsetof(v2_sbx_route, nthen) + 4u ? 1 : -1];
typedef char then_holds_after_count[offsetof(v2_sbx_route, then_hold) == offsetof(v2_sbx_route, nthen_hold) + 4u ? 1 : -1];
static const field f_file[] = {
    F_U8(v2_sbx_file, kind),            F_STR(v2_sbx_file, name),
    F_STR(v2_sbx_file, icao),           F_STR(v2_sbx_file, owner),
    F_VU(v2_sbx_file, owner_cid),       F_U8(v2_sbx_file, mine),
    F_VU(v2_sbx_file, size),            F_VU(v2_sbx_file, aircraft),
    F_VU64(v2_sbx_file, changed),       F_STR(v2_sbx_file, cycle),
    F_STR(v2_sbx_file, from),           F_STR(v2_sbx_file, to),
    F_U8(v2_sbx_file, shared),          F_U8(v2_sbx_file, closed),
    F_STR(v2_sbx_file, source),
};
static const field f_file_gone[] = {
    F_U8(v2_sbx_file, kind),            F_STR(v2_sbx_file, name),
    F_VU(v2_sbx_file, owner_cid),
};
static const field f_airport[] = {
    F_STR(v2_sbx_airport, icao),        F_STR(v2_sbx_airport, name),
    F_I32(v2_sbx_airport, lat_e7),      F_I32(v2_sbx_airport, lon_e7),
    F_SVU(v2_sbx_airport, field_ft),    F_SVU(v2_sbx_airport, var10),
    F_U8(v2_sbx_airport, state),        F_U8(v2_sbx_airport, primary),
    F_U8(v2_sbx_airport, worked),       F_U8(v2_sbx_airport, source),
    F_STR(v2_sbx_airport, file),        F_VU(v2_sbx_airport, gen),
    F_VU(v2_sbx_airport, aircraft),     F_VU(v2_sbx_airport, inbound),
    F_VU(v2_sbx_airport, waiting),
    F_STR(v2_sbx_airport, wind),        F_U8(v2_sbx_airport, wind_from),
    F_SVU(v2_sbx_airport, report_min),  F_LIST(R_WINDS, v2_sbx_airport, aloft),
    F_STR(v2_sbx_airport, runways),     F_U8(v2_sbx_airport, runway_from),
};
static const field f_airport_gone[] = {F_STR(v2_sbx_airport, icao)};
static const field f_source[] = {F_U8(v2_sbx_source, state), F_U8(v2_sbx_source, percent), F_U8(v2_sbx_source, places)};
static const field f_hit[] = {
    F_STR(v2_sbx_hit, icao),            F_STR(v2_sbx_hit, name),
    F_I32(v2_sbx_hit, lat_e7),          F_I32(v2_sbx_hit, lon_e7),
    F_U8(v2_sbx_hit, library),
};
static const field f_found[] = {
    F_VU(v2_sbx_found, id),             F_U8(v2_sbx_found, coming),
    F_LIST(R_HITS, v2_sbx_found, hit),
};
typedef char hits_after_count[offsetof(v2_sbx_found, hit) == offsetof(v2_sbx_found, nhit) + 4u ? 1 : -1];
static const field f_current[] = {
    F_VU(v2_sbx_current, id),
    F_STR(v2_sbx_current, at), /* lone_end */
};
static const field f_id[] = {{R_VU, 0, 4}};
static const field f_gone[] = {{R_U64, 0, 8}};

/* The fields of a kind (all of them from the start of the union), or NULL. */
static const field *fields_of(uint8_t kind, size_t *n)
{
    switch (kind) {
    case V2_SBX_K_SERVER: *n = NF(f_server); return f_server;
    case V2_SBX_K_SESSION: *n = NF(f_session); return f_session;
    case V2_SBX_K_CURRENT: *n = NF(f_current); return f_current;
    case V2_SBX_K_SESSION_GONE: *n = NF(f_id); return f_id;
    case V2_SBX_K_AIRCRAFT: *n = NF(f_aircraft); return f_aircraft;
    case V2_SBX_K_GONE: *n = NF(f_gone); return f_gone;
    case V2_SBX_K_FILE: *n = NF(f_file); return f_file;
    case V2_SBX_K_FILE_GONE: *n = NF(f_file_gone); return f_file_gone;
    case V2_SBX_K_RESET: *n = 0; return f_id;
    case V2_SBX_K_ROUTE: *n = NF(f_route); return f_route;
    case V2_SBX_K_FMS: *n = NF(f_fms); return f_fms;
    case V2_SBX_K_FMS_LINE: *n = NF(f_line); return f_line;
    case V2_SBX_K_AIRPORT: *n = NF(f_airport); return f_airport;
    case V2_SBX_K_AIRPORT_GONE: *n = NF(f_airport_gone); return f_airport_gone;
    case V2_SBX_K_SOURCE: *n = NF(f_source); return f_source;
    case V2_SBX_K_FOUND: *n = NF(f_found); return f_found;
    default: return NULL;
    }
}

/* ---- text ----------------------------------------------------------------- */

/* The length of the character at s.p[i], 0 if it is not one TEXT may hold. */
static size_t char_len(slice s, size_t i)
{
    size_t n;
    for (n = 1; n <= 4 && i + n <= s.n; n++)
        if (v2_text_valid(slice_make(s.p + i, n)))
            return n;
    return 0;
}

/* s as TEXT of at most max bytes, cut at a character; a byte that belongs to
 * none becomes '?'. */
static size_t clean(slice s, char *out, size_t max)
{
    size_t i = 0, n = 0;
    while (i < s.n) {
        size_t k = char_len(s, i);
        if (n + (k ? k : 1u) > max)
            break;
        if (k == 0) {
            out[n++] = '?';
            i++;
            continue;
        }
        memcpy(out + n, s.p + i, k);
        n += k;
        i += k;
    }
    return n;
}

/* ---- writing --------------------------------------------------------------- */

static void put_fixed(buf *b, uint64_t v, unsigned bytes)
{
    while (bytes-- > 0)
        buf_putc(b, (char)(unsigned char)(v >> (8u * bytes)));
}

static void put_text(buf *b, const char *z, size_t size)
{
    char t[256];
    const char *end = memchr(z, '\0', size);
    size_t k = clean(slice_make(z, end ? (size_t)(end - z) : size), t, size - 1u < sizeof t ? size - 1u : sizeof t);
    v2_msg_put_varint(b, k);
    buf_put(b, t, k);
}

static void put_svu(buf *b, int32_t v)
{
    v2_msg_put_varint(b, v >= 0 ? 2u * (uint64_t)v : (uint64_t)(-2 * (int64_t)v) - 1u);
}

static int32_t steps(int32_t e7) { return (e7 >= 0 ? e7 + STEP / 2 : e7 - STEP / 2) / STEP; }

/* p as how far it is from *was, which it becomes; both in STEP. */
static v2_sbx_point apart(v2_sbx_point p, v2_sbx_point *was)
{
    v2_sbx_point d;
    p.lat_e7 = steps(p.lat_e7);
    p.lon_e7 = steps(p.lon_e7);
    d.lat_e7 = p.lat_e7 - was->lat_e7;
    d.lon_e7 = p.lon_e7 - was->lon_e7;
    *was = p;
    return d;
}

static void put_fields(buf *b, const field *f, size_t n, const char *base);

/* One thing of a list behind its length; t: room for it. */
static void put_sized(buf *b, buf *t, const field *f, size_t n, const void *of)
{
    buf_reset(t);
    put_fields(t, f, n, of);
    v2_msg_put_varint(b, t->len);
    buf_put(b, t->p, t->len);
}

static void put_list(buf *b, const field *f, const void *at)
{
    v2_sbx_point was = {0, 0};
    uint32_t n, i;
    buf t;
    buf_init(&t, 256); /* a leg */
    memcpy(&n, (const char *)at - sizeof n, sizeof n);
    n = n > f->size ? f->size : n;
    v2_msg_put_varint(b, n);
    for (i = 0; i < n; i++)
        if (f->kind == R_PTS) {
            const v2_sbx_point *p = (const v2_sbx_point *)at + i;
            put_fixed(b, (uint32_t)p->lat_e7, 4);
            put_fixed(b, (uint32_t)p->lon_e7, 4);
        } else if (f->kind == R_LINE) {
            v2_sbx_point d = apart(((const v2_sbx_point *)at)[i], &was);
            put_svu(b, d.lat_e7);
            put_svu(b, d.lon_e7);
        } else if (f->kind == R_LEGS) {
            v2_sbx_leg l = ((const v2_sbx_leg *)at)[i];
            l.pos = apart(l.pos, &was);
            put_sized(b, &t, f_leg, NF(f_leg), &l);
        } else if (f->kind == R_WINDS) {
            put_sized(b, &t, f_wind, NF(f_wind), (const v2_sbx_wind *)at + i);
        } else if (f->kind == R_HITS) {
            put_sized(b, &t, f_hit, NF(f_hit), (const v2_sbx_hit *)at + i);
        } else {
            const v2_sbx_hold *h = (const v2_sbx_hold *)at + i;
            v2_msg_put_varint(b, h->at);
            put_text(b, h->name, sizeof h->name);
        }
    if (t.err) /* no memory */
        b->err = 1;
    buf_free(&t);
}

static void put_fields(buf *b, const field *f, size_t n, const char *base)
{
    size_t i;
    for (i = 0; i < n; i++) {
        const void *at = base + f[i].off;
        switch (f[i].kind) {
        case R_U8: buf_putc(b, (char)*(const uint8_t *)at); break;
        case R_VU: v2_msg_put_varint(b, *(const uint32_t *)at); break;
        case R_VU64: v2_msg_put_varint(b, *(const uint64_t *)at); break;
        case R_U64: put_fixed(b, *(const uint64_t *)at, 8); break;
        case R_I32: put_fixed(b, (uint32_t)*(const int32_t *)at, 4); break;
        case R_SVU: put_svu(b, *(const int32_t *)at); break;
        case R_PTS:
        case R_LINE:
        case R_LEGS:
        case R_WINDS:
        case R_HITS:
        case R_HOLDS: put_list(b, &f[i], at); break;
        default: put_text(b, at, f[i].size); break;
        }
    }
}

/* The last field of these came with sessions of several airports, and more of an aircraft with its top of descent and its circuit. At the end of
 * a record they are left out when they say nothing, and it is what it was before that. n: the fields; returns how many are written. */
static size_t lone_end(uint8_t kind, const field *f, size_t n, const char *base)
{
    size_t some = kind == V2_SBX_K_AIRCRAFT ? 4u : kind == V2_SBX_K_SERVER || kind == V2_SBX_K_SESSION || kind == V2_SBX_K_CURRENT ? 1u : 0u;
    for (; some > 0; some--, n--) {
        const field *last = &f[n - 1u];
        if (last->kind == R_STR ? base[last->off] != '\0' : *(const uint32_t *)(const void *)(base + last->off) != 0)
            break;
    }
    return n;
}

int v2_sbx_put(buf *b, const v2_sbx_record *r)
{
    size_t n, len;
    const field *f = fields_of(r->kind, &n);
    buf t;
    int rc = -1;
    if (f == NULL || b->err)
        return -1;
    n = lone_end(r->kind, f, n, (const char *)&r->u);
    buf_init(&t, V2_SBX_BODY_MAX);
    put_fields(&t, f, n, (const char *)&r->u);
    len = 1u + v2_msg_varint_len(t.len) + t.len;
    if (!t.err && b->len + len <= V2_SBX_BODY_MAX && buf_reserve(b, len) == 0) {
        buf_putc(b, (char)r->kind);
        v2_msg_put_varint(b, t.len);
        buf_put(b, t.p, t.len);
        rc = 0;
    }
    b->err = rc == 0 ? b->err : 0; /* as before: the caller sends what is there */
    buf_free(&t);
    return rc;
}

/* ---- reading ---------------------------------------------------------------- */

static int get_fixed(slice s, size_t *i, unsigned bytes, uint64_t *out)
{
    uint64_t v = 0;
    if (s.n - *i < bytes)
        return -1;
    while (bytes-- > 0)
        v = v << 8 | (unsigned char)s.p[(*i)++];
    *out = v;
    return 0;
}

static int32_t signed32(uint64_t v)
{
    return v >= 0x80000000u ? (int32_t)((int64_t)v - 0x100000000LL) : (int32_t)v;
}

/* v bytes of text at *at. 0 or -1. */
static int get_text(slice s, size_t *at, uint64_t v, char *to, size_t size)
{
    slice t;
    size_t k;
    if (v > s.n - *at)
        return -1;
    t = slice_make(s.p + *at, (size_t)v);
    *at += (size_t)v;
    if (!v2_text_valid(t))
        return -1;
    k = clean(t, to, size - 1u); /* longer than we know it: a newer writer's */
    to[k] = '\0';
    return 0;
}

static int get_svu(slice s, size_t *at, int32_t *out)
{
    uint64_t v;
    if (v2_msg_get_varint((const unsigned char *)s.p, s.n, at, &v) != V2_MSG_OK || v > 0xFFFFFFFFu)
        return -1;
    *out = v & 1u ? (int32_t)(-(int64_t)(v >> 1) - 1) : (int32_t)(v >> 1);
    return 0;
}

/* d was as far from *was as it says: where it is, in units of lat_e7. -1: nowhere on the globe. */
static int there(v2_sbx_point *d, v2_sbx_point *was)
{
    int64_t lat = (int64_t)d->lat_e7 + was->lat_e7, lon = (int64_t)d->lon_e7 + was->lon_e7;
    if (lat < -900000000 / STEP || lat > 900000000 / STEP || lon < -1800000000 / STEP || lon > 1800000000 / STEP)
        return -1;
    was->lat_e7 = (int32_t)lat;
    was->lon_e7 = (int32_t)lon;
    d->lat_e7 = was->lat_e7 * STEP;
    d->lon_e7 = was->lon_e7 * STEP;
    return 0;
}

static int get_fields(slice s, const field *f, size_t n, char *base);

/* One thing of a list, of the length that is before it: 0 or -1. */
static int get_sized(slice s, size_t *at, const field *f, size_t n, void *to)
{
    uint64_t v;
    if (v2_msg_get_varint((const unsigned char *)s.p, s.n, at, &v) != V2_MSG_OK || v > s.n - *at ||
        get_fields(slice_make(s.p + *at, (size_t)v), f, n, to) != 0)
        return -1;
    *at += (size_t)v;
    return 0;
}

/* n things of a list; those there is no room for are passed over. */
static int get_list(slice s, size_t *at, uint64_t n, const field *f, char *to)
{
    v2_sbx_point was = {0, 0};
    uint32_t have = 0;
    uint64_t v, w;
    if (n > s.n - *at) /* each takes more than a byte */
        return -1;
    for (; n > 0; n--)
        if (f->kind == R_PTS) {
            v2_sbx_point *p = (v2_sbx_point *)(void *)to + have;
            if (get_fixed(s, at, 4, &v) != 0 || get_fixed(s, at, 4, &w) != 0)
                return -1;
            if (have == f->size)
                continue;
            p->lat_e7 = signed32(v);
            p->lon_e7 = signed32(w);
            have++;
        } else if (f->kind == R_LINE) {
            v2_sbx_point p;
            if (get_svu(s, at, &p.lat_e7) != 0 || get_svu(s, at, &p.lon_e7) != 0 || there(&p, &was) != 0)
                return -1;
            if (have < f->size)
                ((v2_sbx_point *)(void *)to)[have++] = p;
        } else if (f->kind == R_LEGS) {
            v2_sbx_leg l;
            memset(&l, 0, sizeof l);
            if (get_sized(s, at, f_leg, NF(f_leg), &l) != 0 || there(&l.pos, &was) != 0)
                return -1;
            if (have < f->size)
                ((v2_sbx_leg *)(void *)to)[have++] = l;
        } else if (f->kind == R_WINDS) {
            v2_sbx_wind x;
            memset(&x, 0, sizeof x);
            if (get_sized(s, at, f_wind, NF(f_wind), &x) != 0)
                return -1;
            if (have < f->size)
                ((v2_sbx_wind *)(void *)to)[have++] = x;
        } else if (f->kind == R_HITS) {
            v2_sbx_hit x;
            memset(&x, 0, sizeof x);
            if (get_sized(s, at, f_hit, NF(f_hit), &x) != 0)
                return -1;
            if (have < f->size)
                memcpy((v2_sbx_hit *)(void *)to + have++, &x, sizeof x);
        } else {
            v2_sbx_hold h;
            memset(&h, 0, sizeof h);
            if (v2_msg_get_varint((const unsigned char *)s.p, s.n, at, &v) != V2_MSG_OK || v > 0xFFFFFFFFu ||
                v2_msg_get_varint((const unsigned char *)s.p, s.n, at, &w) != V2_MSG_OK ||
                get_text(s, at, w, h.name, sizeof h.name) != 0)
                return -1;
            if (have == f->size)
                continue;
            h.at = (uint32_t)v;
            memcpy((v2_sbx_hold *)(void *)to + have++, &h, sizeof h);
        }
    memcpy(to - sizeof have, &have, sizeof have);
    return 0;
}

/* The fields present; those missing at the end stay zero. 0 or -1. */
static int get_fields(slice s, const field *f, size_t n, char *base)
{
    size_t i, at = 0;
    for (i = 0; i < n && at < s.n; i++) {
        void *to = base + f[i].off;
        uint64_t v;
        if (f[i].kind == R_U8 || f[i].kind == R_U64 || f[i].kind == R_I32) {
            if (get_fixed(s, &at, f[i].size, &v) != 0)
                return -1;
        } else if (f[i].kind == R_SVU) {
            if (get_svu(s, &at, to) != 0)
                return -1;
            continue;
        } else if (v2_msg_get_varint((const unsigned char *)s.p, s.n, &at, &v) != V2_MSG_OK) {
            return -1;
        }
        switch (f[i].kind) {
        case R_U8: *(uint8_t *)to = (uint8_t)v; break;
        case R_U64:
        case R_VU64: *(uint64_t *)to = v; break;
        case R_I32: *(int32_t *)to = signed32(v); break;
        case R_VU:
            if (v > 0xFFFFFFFFu)
                return -1;
            *(uint32_t *)to = (uint32_t)v;
            break;
        case R_PTS:
        case R_LINE:
        case R_LEGS:
        case R_WINDS:
        case R_HITS:
        case R_HOLDS:
            if (get_list(s, &at, v, &f[i], to) != 0)
                return -1;
            break;
        default:
            if (get_text(s, &at, v, to, f[i].size) != 0)
                return -1;
            break;
        }
    }
    return 0;
}

int v2_sbx_next(slice body, size_t *at, v2_sbx_record *out)
{
    while (*at < body.n) {
        uint8_t kind = (uint8_t)body.p[*at];
        size_t i = *at + 1u, n;
        const field *f = fields_of(kind, &n);
        uint64_t len;
        slice s;
        if (v2_msg_get_varint((const unsigned char *)body.p, body.n, &i, &len) != V2_MSG_OK || len > body.n - i)
            return -1;
        s = slice_make(body.p + i, (size_t)len);
        *at = i + (size_t)len;
        if (f == NULL)
            continue;
        memset(out, 0, sizeof *out);
        out->kind = kind;
        return get_fields(s, f, n, (char *)&out->u) == 0 ? 1 : -1;
    }
    return 0;
}

uint32_t v2_sbx_file_max(int kind)
{
    return kind == V2_SBX_F_NAVDATA                                  ? V2_SBX_NAVDATA_MAX
           : kind == V2_SBX_F_PLACES                                 ? V2_SBX_PLACES_MAX
           : kind >= V2_SBX_F_AIRPORT && kind <= V2_SBX_F_SAVED ? V2_SBX_FILE_MAX
                                                                     : 0;
}

/* ---- the list of airports ------------------------------------------------------------ */

#define PLACES_VERSION 1u
#define PLACE_LEN 7u             /* bits 0-3 of an airport's first byte: how long its code is; bits 4-5: its size */

static int place_code_ok(const char *z, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (!((z[i] >= 'A' && z[i] <= 'Z') || (z[i] >= '0' && z[i] <= '9')))
            return 0;
    return n > 0 && n <= PLACE_LEN;
}

static int on_earth(int32_t lat, int32_t lon) { return lat >= -900000000 && lat <= 900000000 && lon >= -1800000000 && lon <= 1800000000; }

int v2_sbx_places_begin(buf *b)
{
    put_fixed(b, PLACES_VERSION, 1);
    return b->err ? -1 : 0;
}

int v2_sbx_places_put(buf *b, const v2_sbx_place *p)
{
    size_t n = 0;
    while (n < sizeof p->code && p->code[n] != '\0')
        n++;
    if (!place_code_ok(p->code, n) || p->size > V2_SBX_PLACE_LARGE || !on_earth(p->lat_e7, p->lon_e7))
        return -1;
    put_fixed(b, n | (uint64_t)p->size << 4, 1);
    buf_put(b, p->code, n);
    put_fixed(b, (uint32_t)p->lat_e7, 4);
    put_fixed(b, (uint32_t)p->lon_e7, 4);
    return b->err ? -1 : 0;
}

int v2_sbx_places_open(slice file, slice *rest)
{
    if (file.n < 1u || (unsigned char)file.p[0] != PLACES_VERSION)
        return -1;
    *rest = slice_make(file.p + 1, file.n - 1u);
    return 0;
}

int v2_sbx_places_next(slice *rest, v2_sbx_place *p)
{
    uint64_t head, lat, lon;
    size_t i = 0, n;
    if (rest->n == 0)
        return 0;
    if (get_fixed(*rest, &i, 1, &head) != 0)
        return -1;
    n = (size_t)(head & 15u);
    if ((head >> 4) > V2_SBX_PLACE_LARGE || n > rest->n - i || !place_code_ok(rest->p + i, n))
        return -1;
    memset(p, 0, sizeof *p);
    p->size = (uint8_t)(head >> 4);
    memcpy(p->code, rest->p + i, n);
    i += n;
    if (get_fixed(*rest, &i, 4, &lat) != 0 || get_fixed(*rest, &i, 4, &lon) != 0)
        return -1;
    p->lat_e7 = signed32(lat);
    p->lon_e7 = signed32(lon);
    if (!on_earth(p->lat_e7, p->lon_e7))
        return -1;
    *rest = slice_make(rest->p + i, rest->n - i);
    return 1;
}

int v2_sbx_filename_ok(slice name)
{
    size_t i;
    if (name.n < 1 || name.n > V2_SBX_FILENAME_MAX)
        return 0;
    for (i = 0; i < name.n; i++) {
        char c = name.p[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '.' ||
              c == '_' || c == '-' || c == '(' || c == ')'))
            return 0;
    }
    return name.p[0] != ' ' && name.p[0] != '.' && name.p[name.n - 1u] != ' ' && name.p[name.n - 1u] != '.';
}

/* ---- the motion in an AIRCRAFT record ----------------------------------------- */

void v2_sbx_motion_put(v2_sbx_aircraft *a, const v2_motion *m)
{
    a->motion = 1;
    a->mflags = m->flags;
    a->t0 = m->t0;
    a->alt_cm = m->alt;
    a->hdg16 = m->hdg;
    a->pitch16 = m->pitch;
    a->bank16 = m->bank;
    a->vn = m->vn;
    a->ve = m->ve;
    a->vu = m->vu;
    a->yaw_rate = m->yaw_rate;
    a->roll_rate = m->roll_rate;
    a->pitch_rate = m->pitch_rate;
    a->acc_along = m->acc_along;
    a->acc_vert = m->acc_vert;
}

/* Degrees in 1e-7, at most max of them, as a binary angle. */
static uint32_t bin32(int32_t e7, int32_t max)
{
    int64_t v = e7 > max ? max : e7 < -max ? -max : e7;
    return (uint32_t)(uint64_t)v2_rdiv(v * 0x100000000LL, 3600000000LL);
}

static int16_t ang16(int32_t v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

int v2_sbx_motion(const v2_sbx_aircraft *a, v2_motion *m)
{
    memset(m, 0, sizeof *m);
    if (!a->motion)
        return 0;
    m->kind = V2_MODEL_FULL;
    m->flags = a->mflags & V2_MF_ALL;
    m->t0 = a->t0;
    m->lat = V2_LAT_EQUATOR + bin32(a->lat_e7, 900000000);
    m->lon = bin32(a->lon_e7, 1800000000);
    m->alt = a->alt_cm;
    m->hdg = (uint16_t)(a->hdg16 & 0xffffu);
    m->pitch = ang16(a->pitch16);
    m->bank = ang16(a->bank16);
    m->vn = a->vn;
    m->ve = a->ve;
    m->vu = a->vu;
    m->yaw_rate = a->yaw_rate;
    m->roll_rate = a->roll_rate;
    m->pitch_rate = a->pitch_rate;
    m->acc_along = a->acc_along;
    m->acc_vert = a->acc_vert;
    v2_motion_canon(m);
    return 1;
}

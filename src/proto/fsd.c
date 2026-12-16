/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "proto/fsd.h"

#include <math.h>
#include <string.h>

/* Prefix table. Single-char prefixes are matched only when no 3-char prefix
 * matches; none of them start with '#' or '$', so there is no ambiguity. */
static const struct {
    const char *prefix;
    const char *name;
} TYPES[FSD_TYPE_COUNT] = {
    /* FSD_UNKNOWN          */ {"", "unknown"},
    /* FSD_ADD_ATC          */ {"#AA", "add-atc"},
    /* FSD_ADD_PILOT        */ {"#AP", "add-pilot"},
    /* FSD_DELETE_ATC       */ {"#DA", "delete-atc"},
    /* FSD_DELETE_PILOT     */ {"#DP", "delete-pilot"},
    /* FSD_TEXT_MESSAGE     */ {"#TM", "text-message"},
    /* FSD_PILOT_POSITION   */ {"@", "pilot-position"},
    /* FSD_FAST_POSITION    */ {"^", "fast-pilot-position"},
    /* FSD_SLOW_POSITION    */ {"#SL", "slow-pilot-position"},
    /* FSD_STOPPED_POSITION */ {"#ST", "stopped-pilot-position"},
    /* FSD_ATC_POSITION     */ {"%", "atc-position"},
    /* FSD_SECONDARY_VIS    */ {"'", "secondary-vis-center"},
    /* FSD_CLIENT_QUERY     */ {"$CQ", "client-query"},
    /* FSD_CLIENT_RESPONSE  */ {"$CR", "client-query-response"},
    /* FSD_PRO_CONTROLLER   */ {"#PC", "pro-controller"},
    /* FSD_SQUAWKBOX        */ {"#SB", "squawkbox"},
    /* FSD_METAR_REQUEST    */ {"$AX", "metar-request"},
    /* FSD_METAR_RESPONSE   */ {"$AR", "metar-response"},
    /* FSD_WEATHER_REQUEST  */ {"#WX", "weather-request"},
    /* FSD_WIND_DATA        */ {"#WD", "wind-data"},
    /* FSD_CLOUD_DATA       */ {"#CD", "cloud-data"},
    /* FSD_TEMP_DATA        */ {"#TD", "temperature-data"},
    /* FSD_KILL             */ {"$!!", "kill"},
    /* FSD_AUTH_CHALLENGE   */ {"$ZC", "auth-challenge"},
    /* FSD_AUTH_RESPONSE    */ {"$ZR", "auth-response"},
    /* FSD_HANDOFF_REQUEST  */ {"$HO", "handoff-request"},
    /* FSD_HANDOFF_ACCEPT   */ {"$HA", "handoff-accept"},
    /* FSD_FLIGHT_PLAN      */ {"$FP", "flight-plan"},
    /* FSD_FP_AMENDMENT     */ {"$AM", "flight-plan-amendment"},
    /* FSD_PING             */ {"$PI", "ping"},
    /* FSD_PONG             */ {"$PO", "pong"},
    /* FSD_CLIENT_IDENT     */ {"$ID", "client-identification"},
    /* FSD_SERVER_IDENT     */ {"$DI", "server-identification"},
    /* FSD_ERROR            */ {"$ER", "error"},
    /* FSD_SEND_FAST        */ {"$SF", "send-fast"},
    /* FSD_CHANGE_SERVER    */ {"$XX", "change-server"},
};

const char *fsd_prefix(fsd_type t)
{
    return (unsigned)t < FSD_TYPE_COUNT ? TYPES[t].prefix : "";
}

const char *fsd_type_name(fsd_type t)
{
    return (unsigned)t < FSD_TYPE_COUNT ? TYPES[t].name : "unknown";
}

int fsd_next_line(slice data, slice *line, size_t *consumed)
{
    const char *nl;
    size_t n;
    size_t scan = data.n < FSD_MAX_LINE + 2u ? data.n : FSD_MAX_LINE + 2u;
    nl = scan ? memchr(data.p, '\n', scan) : NULL;
    if (nl == NULL)
        return data.n > FSD_MAX_LINE + 1u ? -1 : 0;
    n = (size_t)(nl - data.p);
    *consumed = n + 1u;
    if (n > 0 && data.p[n - 1] == '\r')
        n--;
    if (n > FSD_MAX_LINE)
        return -1;
    *line = slice_make(data.p, n);
    return 1;
}

fsd_type fsd_type_of(slice line)
{
    unsigned t;
    if (line.n == 0)
        return FSD_UNKNOWN;
    if (line.p[0] == '#' || line.p[0] == '$') {
        if (line.n < 3)
            return FSD_UNKNOWN;
        for (t = 1; t < FSD_TYPE_COUNT; t++) {
            const char *pre = TYPES[t].prefix;
            if (pre[1] != '\0' && memcmp(line.p, pre, 3) == 0)
                return (fsd_type)t;
        }
        return FSD_UNKNOWN;
    }
    switch (line.p[0]) {
    case '@': return FSD_PILOT_POSITION;
    case '^': return FSD_FAST_POSITION;
    case '%': return FSD_ATC_POSITION;
    case '\'': return FSD_SECONDARY_VIS;
    default: return FSD_UNKNOWN;
    }
}

int fsd_parse(slice line, fsd_packet *out)
{
    size_t i, start, pre;
    if (line.n == 0)
        return -1;
    out->type = fsd_type_of(line);
    out->line = line;
    out->nf = 0;
    pre = strlen(fsd_prefix(out->type));
    start = pre;
    for (i = pre; i <= line.n; i++) {
        if (i == line.n || line.p[i] == ':') {
            if (out->nf < FSD_MAX_FIELDS)
                out->f[out->nf] = slice_make(line.p + start, i - start);
            out->nf++;
            start = i + 1u;
        }
    }
    return 0;
}

slice fsd_field(const fsd_packet *p, size_t i)
{
    if (i >= p->nf || i >= FSD_MAX_FIELDS)
        return slice_make(p->line.p + p->line.n, 0);
    return p->f[i];
}

slice fsd_rest(const fsd_packet *p, size_t i)
{
    const char *end = p->line.p + p->line.n;
    const char *s;
    size_t k;
    if (i >= p->nf)
        return slice_make(end, 0);
    if (i < FSD_MAX_FIELDS) {
        s = p->f[i].p;
    } else {
        /* Walk forward from the last stored field. */
        s = p->f[FSD_MAX_FIELDS - 1u].p;
        for (k = FSD_MAX_FIELDS - 1u; k < i; k++) {
            const char *c = memchr(s, ':', (size_t)(end - s));
            s = c + 1;
        }
    }
    return slice_make(s, (size_t)(end - s));
}

slice fsd_source(const fsd_packet *p)
{
    return fsd_field(p, p->type == FSD_PILOT_POSITION ? 1u : 0u);
}

int fsd_callsign_valid(slice cs)
{
    size_t i;
    if (cs.n < 2 || cs.n > 10)
        return 0;
    for (i = 0; i < cs.n; i++) {
        char c = cs.p[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return 0;
    }
    return !slice_eq_cstr(cs, "SERVER") && !slice_eq_cstr(cs, "CLIENT") &&
           !slice_eq_cstr(cs, "FP");
}

int fsd_facility_allowed(int rating, int facility)
{
    switch (facility) {
    case FSD_FACILITY_OBS: return 1;
    case FSD_FACILITY_DEL:
    case FSD_FACILITY_GND: return rating >= FSD_RATING_S1;
    case FSD_FACILITY_TWR: return rating >= FSD_RATING_S2;
    case FSD_FACILITY_APP: return rating >= FSD_RATING_S3;
    case FSD_FACILITY_FSS:
    case FSD_FACILITY_CTR: return rating >= FSD_RATING_C1;
    default: return 0;
    }
}

/* Pitch and bank are stored negated, as a fraction of a full turn in 10 bits.
 * Heading is a plain fraction of a full turn. Matches xPilot/vPilot. */
static double angle_from_bits(uint32_t v)
{
    double a = (double)v / 1024.0 * -360.0;
    if (a > 180.0)
        a -= 360.0;
    else if (a <= -180.0)
        a += 360.0;
    return a;
}

/* Fraction of a turn in [0, 1]. fmod folds whole turns exactly like the
 * old (long) truncation did, but is defined for every input: a cast of NaN,
 * infinity or anything beyond LONG_MAX (32-bit on Windows) is undefined. */
static double turn_fraction(double turns)
{
    double f = fmod(turns, 1.0);
    if (!(f == f)) /* NaN or infinite input */
        return 0.0;
    if (f < 0.0)
        f += 1.0;
    return f;
}

static uint32_t angle_to_bits(double deg)
{
    return (uint32_t)(turn_fraction(deg / -360.0) * 1024.0) & 0x3FFu;
}

void fsd_pbh_unpack(uint32_t packed, fsd_pbh *out)
{
    out->pitch = angle_from_bits(packed >> 22);
    out->bank = angle_from_bits((packed >> 12) & 0x3FFu);
    out->heading = (double)((packed >> 2) & 0x3FFu) / 1024.0 * 360.0;
    out->on_ground = (int)((packed >> 1) & 1u);
}

uint32_t fsd_pbh_pack(const fsd_pbh *in)
{
    uint32_t hb = (uint32_t)(turn_fraction(in->heading / 360.0) * 1024.0) & 0x3FFu;
    return (angle_to_bits(in->pitch) << 22) | (angle_to_bits(in->bank) << 12) | (hb << 2) |
           ((in->on_ground ? 1u : 0u) << 1);
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* STARS records and the entry grammar (stars.h). */
#include "nas/stars.h"

#include <string.h>

/* ---- enumerations ---------------------------------------------------------------- */

static const char *const OWNER_TYPES[] = {"Other", "Eram", "Stars", "Caats"};
static const char *const VOICES[] = {"Unknown", "Full", "ReceiveOnly", "TextOnly"};
static const char *const PO_STATUS[] = {"Pending", "Accepted", "Rejected"};
static const char *const LEADERS[] = {"", "SW", "S", "SE", "W", "Default", "E", "NW", "N", "NE"};
static const char *const COAST[] = {"None", "Phase1", "Phase2"};
static const char *const TPA_TYPES[] = {"None", "JRing", "Cone", "AtpaMonitorCone", "AtpaWarningCone",
                                        "AtpaAlertCone"};
static const char *const COMMANDS[NAS_SC_COUNT] = {
    "Implied", "CompletePendingRbl", "MultiFunc",  "Range",          "RangeRingSpacing", "Maps",
    "LeaderLength", "PrefSet",        "SavePrefSetAs", "MinimumSeparation", "Handoff",      "InitiateControl",
    "TerminateControl", "FlightData", "VfrPlan",    "ConflictAlert",  "TrackReposition",  "Weather",
    "Coordination"};

typedef struct {
    unsigned bit;
    const char *name;
} flag_name;

static const flag_name SPCS[] = {{0x1u, "HJ"},   {0x2u, "RF"},   {0x4u, "EM"},   {0x8u, "LL"},
                                 {0x10u, "MI"},  {0x20u, "CA"},  {0x40u, "LA"},  {0x80u, "OD"},
                                 {0x100u, "ME"}, {0x200u, "MF"}, {0x400u, "LN"}};
static const flag_name XPDR[] = {{NAS_XPDR_STANDBY, "Standby"}, {NAS_XPDR_A, "A"}, {NAS_XPDR_C, "C"},
                                 {NAS_XPDR_IDENT, "Identing"}};

static void put_enum(buf *b, int enc, const char *const *names, size_t n, int v)
{
    if (enc == NAS_ENC_UDP || v < 0 || (size_t)v >= n)
        mp_int(b, v);
    else
        mp_str(b, names[v]);
}

/* Flags by name: the set members joined by ", " in ascending order, or
 * the zero member's name. */
static void put_flags(buf *b, int enc, const flag_name *names, size_t n, const char *zero, unsigned v)
{
    char s[128];
    size_t len = 0, i;
    if (enc == NAS_ENC_UDP) {
        mp_int(b, (int64_t)v);
        return;
    }
    s[0] = '\0';
    for (i = 0; i < n; i++) {
        size_t k;
        if (!(v & names[i].bit))
            continue;
        k = strlen(names[i].name);
        if (len + k + 3u > sizeof s)
            break;
        if (len) {
            memcpy(s + len, ", ", 2);
            len += 2;
        }
        memcpy(s + len, names[i].name, k);
        len += k;
        s[len] = '\0';
    }
    mp_str(b, len ? s : zero);
}

/* An enumeration by member name, or by number. */
static int read_enum(mp_reader *r, const char *const *names, size_t n, int *out)
{
    if (mp_peek(r) == MP_T_INT) {
        int64_t v;
        if (mp_read_int(r, 0, 1000, &v) != 0)
            return -1;
        *out = (int)v;
        return 0;
    } else {
        slice s;
        size_t i;
        if (mp_read_str(r, &s) != 0)
            return -1;
        for (i = 0; i < n; i++)
            if (names[i][0] && slice_eq_cstr(s, names[i])) {
                *out = (int)i;
                return 0;
            }
        return -1;
    }
}

static void put_geo(buf *b, double lat, double lon)
{
    mp_array(b, 2);
    mp_f64(b, lat);
    mp_f64(b, lon);
}

static void put_opt_int(buf *b, int has, int v)
{
    if (has)
        mp_int(b, v);
    else
        mp_nil(b);
}

/* ---- records ------------------------------------------------------------------------ */

void nas_put_stars_tcp(buf *b, const nas_stars_tcp *t)
{
    mp_array(b, 5);
    mp_int(b, t->subset);
    mp_str(b, t->sector ? t->sector : "");
    mp_str(b, t->id ? t->id : "");
    mp_str(b, t->parent);
    mp_str(b, t->terminal);
}

void nas_put_track_owner(buf *b, const nas_track_owner *o, int enc)
{
    mp_array(b, 5);
    mp_str(b, o->callsign ? o->callsign : "");
    mp_str(b, o->facility);
    put_opt_int(b, o->has_subset, o->subset);
    mp_str(b, o->sector);
    put_enum(b, enc, OWNER_TYPES, 4, o->type);
}

static void put_shared(buf *b, const nas_stars_shared *s, int enc)
{
    mp_array(b, 8);
    mp_bool(b, s->force_fdb);
    mp_bool(b, s->highlighted);
    put_enum(b, enc, LEADERS, 10, s->leader >= 1 && s->leader <= 9 ? s->leader : 5);
    if (s->has_query)
        mp_timestamp(b, s->query_s, s->query_ns);
    else
        mp_nil(b);
    mp_bool(b, s->prev_owned);
    put_enum(b, enc, TPA_TYPES, 6, s->tpa_type <= 5 ? s->tpa_type : 0);
    mp_f64(b, s->tpa_size);
    mp_bool(b, s->recent_po);
}

/* A scratchpad to the client: the delta key's '`' as U+0080. */
static void put_pad(buf *b, const char *s)
{
    char out[32];
    size_t i, k = 0;
    if (s == NULL) {
        mp_nil(b);
        return;
    }
    for (i = 0; s[i] && k + 2 < sizeof out; i++) {
        if (s[i] == '`') {
            out[k++] = (char)0xC2;
            out[k++] = (char)0x80;
        } else {
            out[k++] = s[i];
        }
    }
    out[k] = '\0';
    mp_str(b, out);
}

void nas_put_stars_track(buf *b, const nas_stars_track *t, int enc)
{
    size_t i, n = 0;
    mp_array(b, 38);
    mp_str(b, t->id);
    mp_str(b, t->aircraft_id);
    mp_bool(b, t->adsb);
    mp_array(b, (uint32_t)t->nhist);
    for (i = 0; i < t->nhist; i++) {
        mp_array(b, 2);
        mp_timestamp(b, t->hist[i].s > 0 ? t->hist[i].s : 0, 0);
        put_geo(b, t->hist[i].lat, t->hist[i].lon);
    }
    mp_bool(b, t->unsupported);
    put_geo(b, t->lat, t->lon);
    put_opt_int(b, t->has_alt, t->alt);
    put_opt_int(b, t->has_rep, t->rep);
    put_opt_int(b, t->has_temp, t->temp);
    mp_bool(b, t->req_shown);
    put_opt_int(b, t->has_beacon, t->beacon);
    mp_bool(b, t->dup_beacon);
    mp_bool(b, 0);                                   /* special code acknowledged: the client's */
    put_flags(b, enc, SPCS, sizeof SPCS / sizeof SPCS[0], "None", t->spcs);
    put_flags(b, enc, XPDR, sizeof XPDR / sizeof XPDR[0], "Off", t->xpdr);
    put_opt_int(b, t->has_gs, t->gs);
    if (t->has_trk)
        mp_f64(b, t->trk);
    else
        mp_nil(b);
    put_enum(b, enc, VOICES, 4, t->voice);
    put_pad(b, t->sp1);
    mp_bool(b, t->sp1_cleared);
    put_pad(b, t->sp2);
    if (t->owner)
        nas_put_track_owner(b, t->owner, enc);
    else
        mp_nil(b);
    if (t->peer)
        nas_put_track_owner(b, t->peer, enc);
    else
        mp_nil(b);
    if (t->redirected_by)
        nas_put_track_owner(b, t->redirected_by, enc);
    else
        mp_nil(b);
    if (t->has_po) {
        mp_array(b, 3);
        nas_put_stars_tcp(b, &t->po_to);
        nas_put_stars_tcp(b, &t->po_from);
        put_enum(b, enc, PO_STATUS, 3, t->po_status);
    } else {
        mp_nil(b);
    }
    put_enum(b, enc, COAST, 3, t->coast >= 0 && t->coast <= 2 ? t->coast : 0);
    mp_bool(b, t->modec_off);
    mp_bool(b, t->msaw_off);
    mp_bool(b, t->ca_off);
    mp_bool(b, t->dup_off);
    if (t->atpa >= 3 && t->atpa <= 5 && t->atpa_target != NULL) {
        put_enum(b, enc, TPA_TYPES, 6, t->atpa);
        mp_str(b, t->atpa_target);
        mp_f64(b, t->atpa_sep);
        mp_array(b, (uint32_t)t->natpa_alert);
        for (i = 0; i < t->natpa_alert; i++)
            mp_str(b, t->atpa_alert[i]);
        mp_array(b, (uint32_t)t->natpa_monitor);
        for (i = 0; i < t->natpa_monitor; i++)
            mp_str(b, t->atpa_monitor[i]);
    } else {
        mp_nil(b);                                   /* TPA type */
        mp_nil(b);                                   /* ATPA: target, separation, TCPs */
        mp_nil(b);
        mp_nil(b);
        mp_nil(b);
    }
    if (t->gleader >= 1 && t->gleader <= 9)
        put_enum(b, enc, LEADERS, 10, t->gleader);
    else
        mp_nil(b);
    mp_array(b, (uint32_t)t->nforced);
    for (i = 0; i < t->nforced; i++)
        nas_put_stars_tcp(b, &t->forced[i]);
    for (i = 0; i < t->nshared; i++)
        n += t->shared[i].tcp_id[0] != '\0';
    mp_map(b, (uint32_t)n);
    for (i = 0; i < t->nshared; i++)
        if (t->shared[i].tcp_id[0]) {
            mp_str(b, t->shared[i].tcp_id);
            put_shared(b, &t->shared[i], enc);
        }
}

void nas_put_stars_line(buf *b, const char *aircraft_id, int number)
{
    mp_array(b, 2);
    mp_str(b, aircraft_id);
    mp_int(b, number);
}

void nas_put_stars_conflict(buf *b, const char *id, const char *track_a, const char *track_b, int acknowledged)
{
    mp_array(b, 4);
    mp_str(b, id);
    mp_str(b, track_a);
    mp_str(b, track_b);
    mp_bool(b, acknowledged);
}

void nas_put_stars_consolidation(buf *b, const nas_stars_tcp *tcp, const nas_stars_tcp *owner,
                                 const nas_stars_tcp *children, size_t nchildren, int basic,
                                 const nas_stars_tcp *defaults, size_t ndefaults)
{
    size_t i;
    mp_array(b, 5);
    nas_put_stars_tcp(b, tcp);
    if (owner)
        nas_put_stars_tcp(b, owner);
    else
        mp_nil(b);
    mp_array(b, (uint32_t)nchildren);
    for (i = 0; i < nchildren; i++)
        nas_put_stars_tcp(b, &children[i]);
    mp_bool(b, basic != 0);
    mp_array(b, (uint32_t)ndefaults);
    for (i = 0; i < ndefaults; i++)
        nas_put_stars_tcp(b, &defaults[i]);
}

void nas_put_stars_readout(buf *b, const nas_stars_tcp *tcp, const char *const *lines, size_t n)
{
    size_t i;
    mp_array(b, 2);
    nas_put_stars_tcp(b, tcp);
    mp_array(b, (uint32_t)n);
    for (i = 0; i < n; i++)
        mp_str(b, lines[i]);
}

void nas_put_stars_result(buf *b, const char *display_error, const char *log_error)
{
    mp_array(b, 2);
    mp_str(b, display_error);
    mp_str(b, log_error);
}

void nas_put_udp_entity_head(buf *b, int category, const char *facility, int has_subset, int64_t subset,
                             const char *sector, int entity)
{
    mp_array(b, 2);
    mp_int(b, 3);                                    /* EntityUpdate */
    mp_array(b, 2);
    mp_array(b, 4);
    mp_int(b, category);
    mp_str(b, facility ? facility : "");
    if (has_subset)
        mp_int(b, subset);
    else
        mp_nil(b);
    mp_str(b, sector);
    mp_array(b, 2);
    mp_int(b, entity);
}

/* ---- from the client -------------------------------------------------------------- */

static int read_cstr_nil(mp_reader *r, char *out, size_t cap)
{
    int k = mp_read_nil_opt(r);
    if (k < 0)
        return -1;
    if (k == 1) {
        out[0] = '\0';
        return 0;
    }
    return mp_read_cstr(r, out, cap);
}

static int skip_n(mp_reader *r, uint32_t n)
{
    while (n-- > 0)
        if (mp_skip(r) != 0)
            return -1;
    return 0;
}

static int read_geo(mp_reader *r, double *lat, double *lon)
{
    uint32_t n;
    if (mp_read_array(r, &n) != 0 || n < 2 || mp_read_f64(r, lat) != 0 || mp_read_f64(r, lon) != 0)
        return -1;
    return skip_n(r, n - 2u);
}

static int read_click(mp_reader *r, nas_stars_click *c)
{
    uint32_t n;
    int k = mp_read_nil_opt(r);
    memset(c, 0, sizeof *c);
    if (k != 0)
        return k < 0 ? -1 : 0;
    if (mp_read_array(r, &n) != 0)
        return -1;
    if (n >= 1) {
        if (read_cstr_nil(r, c->track, sizeof c->track) != 0)
            return -1;
        c->has_track = c->track[0] != '\0';
    }
    if (n >= 2) {
        k = mp_read_nil_opt(r);
        if (k < 0 || (k == 0 && read_geo(r, &c->lat, &c->lon) != 0))
            return -1;
        c->has_loc = k == 0;
    }
    return n > 2 ? skip_n(r, n - 2u) : 0;
}

int nas_read_stars_cmd(mp_reader *r, nas_stars_cmd *o)
{
    uint32_t n, m;
    int k, i;
    memset(o, 0, sizeof *o);
    if (mp_read_array(r, &n) != 0 || n < 3)
        return -1;
    /* the display's sector: facility, subset, sector */
    if (mp_read_array(r, &m) != 0 || m < 3 || read_cstr_nil(r, o->facility, sizeof o->facility) != 0)
        return -1;
    k = mp_read_nil_opt(r);
    if (k < 0) {
        return -1;
    } else if (k == 0) {
        int64_t v;
        if (mp_read_int(r, 0, 1000, &v) != 0)
            return -1;
        o->has_subset = 1;
        o->subset = (int)v;
    }
    if (read_cstr_nil(r, o->sector, sizeof o->sector) != 0 || skip_n(r, m - 3u) != 0)
        return -1;
    if (read_enum(r, COMMANDS, NAS_SC_COUNT, &o->type) != 0 || read_cstr_nil(r, o->text, sizeof o->text) != 0)
        return -1;
    {
        /* the delta key (U+0080) as '`' */
        size_t j, w = 0;
        for (j = 0; o->text[j]; j++) {
            if ((unsigned char)o->text[j] == 0xC2u && (unsigned char)o->text[j + 1] == 0x80u) {
                o->text[w++] = '`';
                j++;
            } else {
                o->text[w++] = o->text[j];
            }
        }
        o->text[w] = '\0';
    }
    for (i = 0; i < 2 && (uint32_t)i + 3u < n; i++)
        if (read_click(r, &o->click[i]) != 0)
            return -1;
    if (n > 5 && mp_read_bool(r, &o->invert) != 0)
        return -1;
    return n > 6 ? skip_n(r, n - 6u) : 0;
}

/* A MessagePack timestamp (extension -1). */
static int read_time(mp_reader *r, int64_t *s, uint32_t *ns)
{
    int8_t type;
    slice v;
    const unsigned char *p;
    uint64_t x = 0;
    size_t i;
    if (mp_read_ext(r, &type, &v) != 0 || type != -1)
        return -1;
    p = (const unsigned char *)v.p;
    for (i = 0; i < v.n && i < 8u; i++)
        x = x << 8 | p[i];
    switch (v.n) {
    case 4:
        *s = (int64_t)x;
        *ns = 0;
        return 0;
    case 8:
        *s = (int64_t)(x & 0x3ffffffffull);
        *ns = (uint32_t)(x >> 34);
        return 0;
    case 12: {
        uint64_t sec = 0;
        *ns = (uint32_t)(x >> 32);
        for (i = 4; i < 12; i++)
            sec = sec << 8 | p[i];
        *s = (int64_t)sec;
        return 0;
    }
    default: return -1;
    }
}

int nas_read_stars_shared(mp_reader *r, nas_stars_shared_update *o)
{
    uint32_t n;
    int v, k;
    memset(o, 0, sizeof *o);
    if (mp_read_array(r, &n) != 0 || n < 12)
        return -1;
    if (read_cstr_nil(r, o->facility, sizeof o->facility) != 0 ||
        read_cstr_nil(r, o->st.tcp_id, sizeof o->st.tcp_id) != 0 ||
        read_cstr_nil(r, o->track_id, sizeof o->track_id) != 0 ||
        read_cstr_nil(r, o->aircraft_id, sizeof o->aircraft_id) != 0)
        return -1;
    if (mp_read_bool(r, &v) != 0)
        return -1;
    o->st.force_fdb = (uint8_t)(v != 0);
    if (mp_read_bool(r, &v) != 0)
        return -1;
    o->st.highlighted = (uint8_t)(v != 0);
    if (read_enum(r, LEADERS, 10, &v) != 0 || v < 1 || v > 9)
        return -1;
    o->st.leader = (uint8_t)v;
    k = mp_read_nil_opt(r);
    if (k < 0 || (k == 0 && read_time(r, &o->st.query_s, &o->st.query_ns) != 0))
        return -1;
    o->st.has_query = k == 0;
    if (mp_read_bool(r, &v) != 0)
        return -1;
    o->st.prev_owned = (uint8_t)(v != 0);
    if (read_enum(r, TPA_TYPES, 6, &v) != 0 || v > 5)
        return -1;
    o->st.tpa_type = (uint8_t)v;
    if (mp_read_f64(r, &o->st.tpa_size) != 0)
        return -1;
    if (mp_read_bool(r, &v) != 0)
        return -1;
    o->st.recent_po = (uint8_t)(v != 0);
    return skip_n(r, n - 12u);
}

/* ---- coordination lists, configuration ------------------------------------------------- */

static const char *const COORD_STATUS[] = {"Unsent", "Unacknowledged", "Acknowledged", "Recalled",
                                           "DepartureExpirationWarning", "VoidUnacknowledged"};

void nas_put_stars_coord_list(buf *b, const char *id, const nas_stars_coord_recv *recv, size_t nrecv,
                              const nas_stars_coord_item *items, size_t nitems, int enc)
{
    size_t i;
    mp_array(b, 3);
    mp_str(b, id);
    mp_array(b, (uint32_t)nrecv);
    for (i = 0; i < nrecv; i++) {
        mp_array(b, 2);
        nas_put_stars_tcp(b, &recv[i].tcp);
        mp_bool(b, recv[i].auto_ack);
    }
    mp_array(b, (uint32_t)nitems);
    for (i = 0; i < nitems; i++) {
        const nas_stars_coord_item *it = &items[i];
        mp_array(b, 8);
        mp_str(b, it->id);
        mp_str(b, it->aircraft_id);
        put_enum(b, enc, COORD_STATUS, 6, it->status);
        mp_str(b, it->message);
        mp_timestamp(b, it->expire_s > 0 ? it->expire_s : 0, 0);
        nas_put_stars_tcp(b, &it->origin);
        mp_str(b, it->exit_fix);
        mp_bool(b, it->auto_release);
    }
}

void nas_put_stars_config_item(buf *b, const char *plan, const char *terminal_sector)
{
    mp_array(b, 2);
    mp_str(b, plan);
    mp_str(b, terminal_sector);
}

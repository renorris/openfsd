/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "atc/facility.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "core/json.h"
#include "core/slice.h"

#define MAX_DOC (64u << 20)
#define MAX_ITEMS 100000u

typedef struct {
    nas_artcc *a;
    const json_tok *t;
    char *err;
    size_t cap;
    int bad;
} rd;

void nas_cat(char *out, size_t cap, ...)
{
    va_list ap;
    const char *p;
    size_t n = 0;
    if (cap == 0)
        return;
    va_start(ap, cap);
    while ((p = va_arg(ap, const char *)) != NULL)
        while (*p && n + 1u < cap)
            out[n++] = *p++;
    va_end(ap);
    out[n] = '\0';
}

int nas_dec(char *out, size_t cap, long long v, int width)
{
    char tmp[24];
    size_t n = 0, i = 0;
    unsigned long long u = v < 0 ? 0ull - (unsigned long long)v : (unsigned long long)v;
    do {
        tmp[n++] = (char)('0' + (int)(u % 10u));
        u /= 10u;
    } while (u > 0 && n < sizeof tmp);
    while ((int)n < width && n < sizeof tmp)
        tmp[n++] = '0';
    if (cap == 0 || n + (v < 0 ? 1u : 0u) >= cap) {
        if (cap > 0)
            out[0] = '\0';
        return -1;
    }
    if (v < 0)
        out[i++] = '-';
    while (n > 0)
        out[i++] = tmp[--n];
    out[i] = '\0';
    return 0;
}

void nas_hex64(char out[17], uint64_t v)
{
    static const char D[] = "0123456789abcdef";
    int i;
    for (i = 15; i >= 0; i--) {
        out[i] = D[v & 15u];
        v >>= 4;
    }
    out[16] = '\0';
}

static void fail(rd *r, const char *what, const char *id)
{
    if (r->bad)
        return;
    r->bad = 1;
    if (r->cap > 0)
        nas_cat(r->err, r->cap, what, id && id[0] ? ": " : "", id ? id : "", (const char *)NULL);
}

/* A string member into out; "" when absent or null. */
static void get_str(rd *r, int obj, const char *key, char *out, size_t cap, const char *what)
{
    int i = json_get(r->t, obj, key);
    out[0] = '\0';
    if (i < 0 || r->t[i].kind == JSON_NULL)
        return;
    if (json_string(&r->t[i], out, cap) != 0) {
        out[0] = '\0';
        fail(r, what, key);
    }
}

static long long get_int(rd *r, int obj, const char *key, long long dflt)
{
    int i = json_get(r->t, obj, key);
    int64_t v;
    if (i < 0 || r->t[i].kind != JSON_NUMBER)
        return dflt;
    if (json_int(&r->t[i], -2147483647LL, 2147483647LL, &v) != 0)
        return dflt;
    return (long long)v;
}

static double get_double(rd *r, int obj, const char *key, double dflt)
{
    int i = json_get(r->t, obj, key);
    double v;
    if (i < 0 || r->t[i].kind != JSON_NUMBER || slice_to_double(r->t[i].raw, &v) != 0)
        return dflt;
    return v;
}

static int get_bool(rd *r, int obj, const char *key)
{
    int i = json_get(r->t, obj, key), v = 0;
    if (i < 0 || json_bool(&r->t[i], &v) != 0)
        return 0;
    return v;
}

static int get_geo(rd *r, int obj, nas_geo *g)
{
    int la, lo;
    double x, y;
    if (obj < 0 || r->t[obj].kind != JSON_OBJECT)
        return 0;
    la = json_get(r->t, obj, "lat");
    lo = json_get(r->t, obj, "lon");
    if (la < 0 || lo < 0 || r->t[la].kind != JSON_NUMBER || r->t[lo].kind != JSON_NUMBER ||
        slice_to_double(r->t[la].raw, &x) != 0 || slice_to_double(r->t[lo].raw, &y) != 0)
        return 0;
    if (x < -90.0 || x > 90.0 || y < -180.0 || y > 180.0)
        return 0;
    g->lat = x;
    g->lon = y;
    return 1;
}

/* A place on the earth: a location other than 0,0. */
static int get_place(rd *r, int obj, nas_geo *g)
{
    nas_geo x;
    if (!get_geo(r, obj, &x) || (x.lat == 0.0 && x.lon == 0.0))
        return 0;
    *g = x;
    return 1;
}

/* Elements of an array member, walked in order: the first index, then
 * next() until count. */
static int arr_of(rd *r, int obj, const char *key, int *count)
{
    int i = obj >= 0 ? json_get(r->t, obj, key) : -1;
    *count = 0;
    if (i < 0 || r->t[i].kind != JSON_ARRAY)
        return -1;
    *count = r->t[i].size;
    return i + 1;
}
static int next_el(rd *r, int i) { return r->t[i].end; }

static void *grow(void *p, size_t *cap, size_t n, size_t sz)
{
    size_t c;
    void *q;
    if (n < *cap)
        return p;
    if (n >= MAX_ITEMS)
        return NULL;
    c = *cap ? *cap * 2u : 8u;
    q = realloc(p, c * sz);
    if (q == NULL)
        return NULL;
    *cap = c;
    return q;
}

typedef struct {
    size_t fac, pos, tcp, area, bank, vis, vmap, fixr, bay, xbay, ids, aptc, asr, hoid, nbrs;
    size_t cfgp, slist, crecv, icc, rbc, rbcfix, sprule, sfix, atpa, atpasp, atpatcp;
    size_t rcfg, lahso, slpos, tdls, foreign;
} caps;

/* Append one item to an array of the document. 0, or -1 (and the document
 * fails) when there are too many. */
static int push(rd *r, void **arr, size_t *cap, size_t *n, const void *item, size_t sz, const char *what)
{
    void *p = grow(*arr, cap, *n, sz);
    if (p == NULL) {
        fail(r, what, NULL);
        return -1;
    }
    *arr = p;
    memcpy((char *)p + *n * sz, item, sz);
    (*n)++;
    return 0;
}

/* An enumeration member written by name (or by number). */
static int get_enum(rd *r, int obj, const char *key, const char *const *names, const int *values, int dflt)
{
    int i = json_get(r->t, obj, key), k;
    char s[24];
    if (i < 0 || r->t[i].kind == JSON_NULL)
        return dflt;
    if (r->t[i].kind == JSON_NUMBER) {
        int64_t v;
        if (json_int(&r->t[i], -1000000, 1000000, &v) != 0)
            return dflt;
        for (k = 0; names[k] != NULL; k++)
            if (values[k] == (int)v)
                return values[k];
        return dflt;
    }
    if (json_string(&r->t[i], s, sizeof s) != 0)
        return dflt;
    for (k = 0; names[k] != NULL; k++)
        if (strcmp(s, names[k]) == 0)
            return values[k];
    return dflt;
}

static const char *const FT_NAMES[] = {"Arrival", "Departure", "Overflight", "Any", NULL};
static const int FT_VALUES[] = {NAS_FT_ARRIVAL, NAS_FT_DEPARTURE, NAS_FT_OVERFLIGHT, NAS_FT_ANY};
static const char *const LDR_NAMES[] = {"SW", "S", "SE", "W", "Default", "E", "NW", "N", "NE", NULL};
static const int LDR_VALUES[] = {1, 2, 3, 4, 5, 6, 7, 8, 9};

/* A string array member appended to a->ids: its first index and count. */
static void read_ids(rd *r, caps *c, int obj, const char *key, size_t *first, size_t *count)
{
    nas_artcc *a = r->a;
    int n, k, e = obj >= 0 ? arr_of(r, obj, key, &n) : -1;
    *first = a->nids;
    *count = 0;
    if (e < 0)
        return;
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        char id[NAS_ID_MAX + 1];
        void *p;
        if (r->t[e].kind != JSON_STRING || json_string(&r->t[e], id, sizeof id) != 0 || id[0] == '\0')
            continue; /* not a usable id: skipped, not fatal */
        p = grow(a->ids, &c->ids, a->nids, sizeof *a->ids);
        if (p == NULL) {
            fail(r, "too many ids", NULL);
            return;
        }
        a->ids = p;
        memcpy(a->ids[a->nids++], id, sizeof id);
    }
    *count = a->nids - *first;
}

static int enum_of(const char *s, const char *const *names, int dflt)
{
    int i;
    for (i = 0; names[i] != NULL; i++)
        if (strcmp(s, names[i]) == 0)
            return i;
    return dflt;
}

static int type_of(const char *s)
{
    if (strcmp(s, "Artcc") == 0)
        return NAS_FAC_ARTCC;
    if (strcmp(s, "Tracon") == 0)
        return NAS_FAC_TRACON;
    if (strcmp(s, "AtctRapcon") == 0)
        return NAS_FAC_ATCT_RAPCON;
    if (strcmp(s, "AtctTracon") == 0)
        return NAS_FAC_ATCT_TRACON;
    if (strcmp(s, "Atct") == 0)
        return NAS_FAC_ATCT;
    return -1;
}

/* A four-digit code written as a decimal number (4601) as an octal value. */
static int code_of(long long v, uint16_t *out)
{
    unsigned d[4], i;
    if (v < 0 || v > 7777)
        return -1;
    for (i = 0; i < 4; i++) {
        d[i] = (unsigned)(v % 10);
        if (d[i] > 7)
            return -1;
        v /= 10;
    }
    *out = (uint16_t)(d[3] << 9 | d[2] << 6 | d[1] << 3 | d[0]);
    return 0;
}

static void add_banks(rd *r, caps *c, int cfg, int fac, int eram)
{
    nas_artcc *a = r->a;
    int n, k, e = arr_of(r, cfg, "beaconCodeBanks", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        nas_bank b;
        void *p;
        memset(&b, 0, sizeof b);
        b.fac = fac;
        b.eram = eram;
        if (code_of(get_int(r, e, "start", -1), &b.first) != 0 || code_of(get_int(r, e, "end", -1), &b.last) != 0 ||
            b.last < b.first)
            continue; /* not a usable bank: skipped, not fatal */
        {
            static const char *const TYPES[] = {"Any", "Ifr", "Vfr", NULL};
            static const char *const CATS[] = {"Internal", "External", "Military", "SpecialUse", NULL};
            static const char *const PRIOS[] = {"Primary", "Secondary", "Tertiary", NULL};
            char v[16];
            int si = json_get(r->t, e, "subset");
            get_str(r, e, "type", v, sizeof v, "bad bank type");
            b.type = (uint8_t)enum_of(v, TYPES, NAS_BANK_ANY);
            get_str(r, e, "category", v, sizeof v, "bad bank category");
            b.category = (uint8_t)enum_of(v, CATS, NAS_BANK_INTERNAL);
            get_str(r, e, "priority", v, sizeof v, "bad bank priority");
            b.priority = (uint8_t)enum_of(v, PRIOS, 0);
            b.subset = si < 0 || r->t[si].kind != JSON_NUMBER ? -1 : (int)get_int(r, e, "subset", -1);
            if (r->bad)
                return;
        }
        p = grow(a->bank, &c->bank, a->nbank, sizeof *a->bank);
        if (p == NULL) {
            fail(r, "too many code banks", NULL);
            return;
        }
        a->bank = p;
        a->bank[a->nbank++] = b;
    }
}

static void add_fix_rules(rd *r, caps *c, int cfg, int fac, int said)
{
    nas_artcc *a = r->a;
    int n, k, e = arr_of(r, cfg, "fixRules", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        nas_fix_rule f;
        void *p;
        memset(&f, 0, sizeof f);
        f.fac = fac;
        f.said = said;
        get_str(r, e, "searchPattern", f.pattern, sizeof f.pattern, "bad fix rule pattern");
        get_str(r, e, "fixId", f.fix, sizeof f.fix, "bad fix rule fix");
        if (r->bad || f.pattern[0] == '\0' || f.fix[0] == '\0')
            continue; /* not a usable rule: skipped, not fatal */
        p = grow(a->fixr, &c->fixr, a->nfixr, sizeof *a->fixr);
        if (p == NULL) {
            fail(r, "too many fix rules", NULL);
            return;
        }
        a->fixr = p;
        a->fixr[a->nfixr++] = f;
    }
}

/* One list of TDLS SIDs with their transitions (opc -1: the base list). */
static void read_tdls_sids(rd *r, caps *c, int list, int fac, int opc, const char *opc_id)
{
    nas_artcc *a = r->a;
    int n, k, e;
    if (list < 0 || r->t[list].kind != JSON_ARRAY)
        return;
    n = r->t[list].size;
    for (k = 0, e = list + 1; k < n && !r->bad; k++, e = next_el(r, e)) {
        char sid[NAS_TDLS_NAME_MAX + 1];
        int m, j, t, h = json_get(r->t, e, "transitions");
        if (r->t[e].kind != JSON_OBJECT)
            continue;
        get_str(r, e, "name", sid, sizeof sid, "bad TDLS SID name");
        if (h < 0 || r->t[h].kind != JSON_ARRAY)
            continue;
        m = r->t[h].size;
        for (j = 0, t = h + 1; j < m && !r->bad; j++, t = next_el(r, t)) {
            nas_tdls_tr x;
            if (r->t[t].kind != JSON_OBJECT)
                continue;
            memset(&x, 0, sizeof x);
            x.fac = fac;
            x.opc = opc;
            nas_cat(x.opc_id, sizeof x.opc_id, opc_id, (const char *)NULL);
            nas_cat(x.sid, sizeof x.sid, sid, (const char *)NULL);
            get_str(r, t, "name", x.trans, sizeof x.trans, "bad TDLS transition name");
            get_str(r, t, "id", x.trans_id, sizeof x.trans_id, "bad TDLS transition id");
            get_str(r, t, "firstRoutePoint", x.first, sizeof x.first, "bad TDLS first route point");
            if (r->bad)
                return;
            if (push(r, (void **)&a->tdls, &c->tdls, &a->ntdls, &x, sizeof x, "too many TDLS transitions") != 0)
                return;
        }
    }
}

/* The TDLS adaptation's SIDs: the base list and each operational
 * configuration's, with the facility's default transition. */
static void read_tdls(rd *r, caps *c, int cfg, nas_fac *f, int fac)
{
    nas_artcc *a = r->a;
    int n, k, e = json_get(r->t, cfg, "opConfigs");
    f->tdls0 = a->ntdls;
    get_str(r, cfg, "defaultTransitionId", f->tdls_def_trans, sizeof f->tdls_def_trans, "bad TDLS default");
    read_tdls_sids(r, c, json_get(r->t, cfg, "sids"), fac, -1, "");
    if (e >= 0 && r->t[e].kind == JSON_ARRAY) {
        n = r->t[e].size;
        for (k = 0, e = e + 1; k < n && !r->bad; k++, e = next_el(r, e)) {
            char id[NAS_ID_MAX + 1];
            if (r->t[e].kind != JSON_OBJECT)
                continue;
            get_str(r, e, "id", id, sizeof id, "bad TDLS configuration id");
            read_tdls_sids(r, c, json_get(r->t, e, "sids"), fac, f->tdls_nopc++, id);
        }
    }
    f->ntdls = a->ntdls - f->tdls0;
}

/* The ASDE-X safety logic adaptation: runway configurations (with their
 * land and hold short pairs) and positions. */
static void read_safety(rd *r, caps *c, int cfg, nas_fac *f, int fac)
{
    nas_artcc *a = r->a;
    int n, k, e = arr_of(r, cfg, "runwayConfigurations", &n);
    f->rcfg0 = a->nrcfg;
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        nas_rwy_cfg rc;
        int m, j, h;
        memset(&rc, 0, sizeof rc);
        rc.fac = fac;
        get_str(r, e, "id", rc.id, sizeof rc.id, "bad runway configuration id");
        get_str(r, e, "name", rc.name, sizeof rc.name, "bad runway configuration name");
        if (r->bad || rc.id[0] == '\0')
            continue;
        read_ids(r, c, e, "arrivalRunwayIds", &rc.arr0, &rc.narr);
        read_ids(r, c, e, "departureRunwayIds", &rc.dep0, &rc.ndep);
        rc.lahso0 = a->nlahso;
        h = arr_of(r, e, "holdShortRunwayPairs", &m);
        for (j = 0; j < m && !r->bad; j++, h = next_el(r, h)) {
            nas_lahso l;
            memset(&l, 0, sizeof l);
            get_str(r, h, "arrivalRunwayId", l.arr, sizeof l.arr, "bad hold short pair");
            get_str(r, h, "holdShortId", l.hold, sizeof l.hold, "bad hold short pair");
            if (r->bad || l.arr[0] == '\0' || l.hold[0] == '\0')
                continue;
            if (push(r, (void **)&a->lahso, &c->lahso, &a->nlahso, &l, sizeof l, "too many hold short pairs") != 0)
                return;
        }
        rc.nlahso = a->nlahso - rc.lahso0;
        if (push(r, (void **)&a->rcfg, &c->rcfg, &a->nrcfg, &rc, sizeof rc, "too many runway configurations") != 0)
            return;
    }
    f->nrcfg = a->nrcfg - f->rcfg0;
    f->slpos0 = a->nslpos;
    e = arr_of(r, cfg, "positions", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        nas_sl_pos sp;
        memset(&sp, 0, sizeof sp);
        sp.fac = fac;
        get_str(r, e, "id", sp.id, sizeof sp.id, "bad safety logic position id");
        get_str(r, e, "name", sp.name, sizeof sp.name, "bad safety logic position name");
        if (r->bad || sp.id[0] == '\0')
            continue;
        read_ids(r, c, e, "runwayIds", &sp.rw0, &sp.nrw);
        if (push(r, (void **)&a->slpos, &c->slpos, &a->nslpos, &sp, sizeof sp, "too many safety logic positions") != 0)
            return;
    }
    f->nslpos = a->nslpos - f->slpos0;
    get_str(r, cfg, "defaultPositionId", f->asdex_default_pos, sizeof f->asdex_default_pos, "bad defaultPositionId");
}

static void read_strips(rd *r, caps *c, int cfg, int fac)
{
    nas_artcc *a = r->a;
    int n, k, e = arr_of(r, cfg, "stripBays", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        nas_strip_bay b;
        int di;
        void *p;
        memset(&b, 0, sizeof b);
        b.fac = fac;
        get_str(r, e, "id", b.id, sizeof b.id, "bad strip bay id");
        get_str(r, e, "name", b.name, sizeof b.name, "bad strip bay name");
        b.racks = (int)get_int(r, e, "numberOfRacks", 3);
        if (b.racks < 1 || b.racks > 16)
            b.racks = 3;
        di = json_get(r->t, e, "defaultRack");
        b.default_rack = di < 0 || r->t[di].kind == JSON_NULL ? -1 : (int)get_int(r, e, "defaultRack", -1);
        if (b.default_rack >= b.racks)
            b.default_rack = -1;
        if (r->bad || b.id[0] == '\0' || nas_artcc_bay(a, fac, b.id) != NULL)
            continue; /* not a usable bay: skipped, not fatal */
        p = grow(a->bay, &c->bay, a->nbay, sizeof *a->bay);
        if (p == NULL) {
            fail(r, "too many strip bays", NULL);
            return;
        }
        a->bay = p;
        a->bay[a->nbay++] = b;
    }
    e = arr_of(r, cfg, "externalBays", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        nas_strip_xbay x;
        void *p;
        memset(&x, 0, sizeof x);
        x.fac = fac;
        get_str(r, e, "facilityId", x.facility, sizeof x.facility, "bad external bay facility");
        get_str(r, e, "bayId", x.bay, sizeof x.bay, "bad external bay id");
        if (r->bad || x.facility[0] == '\0' || x.bay[0] == '\0')
            continue;
        p = grow(a->xbay, &c->xbay, a->nxbay, sizeof *a->xbay);
        if (p == NULL) {
            fail(r, "too many external bays", NULL);
            return;
        }
        a->xbay = p;
        a->xbay[a->nxbay++] = x;
    }
}

/* The rest of a STARS adaptation 6d's commands use: general settings,
 * configuration plans, terminal sectors, lists and their coordination
 * channels, implied compound commands, route-based coordination, fixes'
 * entry and exit abbreviations, scratchpad rules. */
/* ATPA volumes. */
static void read_atpa(rd *r, caps *c, int cfg, int fac)
{
    static const char *const SPN[] = {"One", "Two", NULL};
    static const int SPV[] = {0, 1};
    static const char *const SPT[] = {"Exclude", "Ineligible", NULL};
    static const int SPTV[] = {0, 1};
    static const char *const CONE[] = {"Alert", "AlertAndMonitor", NULL};
    static const int CONEV[] = {0, 1};
    nas_artcc *a = r->a;
    int n, k, e = arr_of(r, cfg, "atpaVolumes", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        nas_atpa_vol v;
        int m, j, t;
        memset(&v, 0, sizeof v);
        v.fac = fac;
        get_str(r, e, "volumeId", v.id, sizeof v.id, "bad ATPA volume id");
        get_str(r, e, "airportId", v.airport, sizeof v.airport, "bad ATPA volume airport");
        if (r->bad || !get_geo(r, json_get(r->t, e, "runwayThreshold"), &v.thr))
            continue; /* no threshold: not a usable volume */
        v.mag_hdg = (int)get_int(r, e, "magneticHeading", 0);
        v.max_dev = (int)get_int(r, e, "maximumHeadingDeviation", 90);
        v.length_nm = get_double(r, e, "length", 24.0);
        v.width_l_ft = (int)get_int(r, e, "widthLeft", 1200);
        v.width_r_ft = (int)get_int(r, e, "widthRight", 1200);
        v.floor_ft = (int)get_int(r, e, "floor", 0);
        v.ceiling_ft = (int)get_int(r, e, "ceiling", 10000);
        v.rs_on = get_bool(r, e, "twoPointFiveApproachEnabled");
        v.rs_nm = get_double(r, e, "twoPointFiveApproachDistance", 0.0);
        if (v.mag_hdg < 0 || v.mag_hdg > 360 || v.max_dev < 0 || v.max_dev > 180 || !(v.length_nm > 0.0) ||
            v.length_nm > 100.0 || v.width_l_ft < 0 || v.width_r_ft < 0)
            continue;
        v.sp0 = a->natpasp;
        t = arr_of(r, e, "scratchpads", &m);
        for (j = 0; j < m && !r->bad; j++, t = next_el(r, t)) {
            nas_atpa_sp x;
            memset(&x, 0, sizeof x);
            get_str(r, t, "entry", x.entry, sizeof x.entry, "bad ATPA scratchpad entry");
            x.sp2 = get_enum(r, t, "scratchPadNumber", SPN, SPV, 0);
            x.ineligible = get_enum(r, t, "type", SPT, SPTV, 0);
            if (!r->bad && x.entry[0])
                (void)push(r, (void **)&a->atpasp, &c->atpasp, &a->natpasp, &x, sizeof x, "too many ATPA entries");
        }
        v.nsp = a->natpasp - v.sp0;
        v.td0 = a->natpatcp;
        t = arr_of(r, e, "tcps", &m);
        for (j = 0; j < m && !r->bad; j++, t = next_el(r, t)) {
            nas_atpa_tcp x;
            memset(&x, 0, sizeof x);
            get_str(r, t, "tcpId", x.tcp, sizeof x.tcp, "bad ATPA TCP");
            x.monitor = get_enum(r, t, "coneType", CONE, CONEV, 1);
            if (!r->bad && x.tcp[0])
                (void)push(r, (void **)&a->atpatcp, &c->atpatcp, &a->natpatcp, &x, sizeof x, "too many ATPA TCPs");
        }
        v.ntd = a->natpatcp - v.td0;
        read_ids(r, c, e, "excludedTcpIds", &v.ex0, &v.nex);
        if (!r->bad && v.id[0])
            (void)push(r, (void **)&a->atpa, &c->atpa, &a->natpa, &v, sizeof v, "too many ATPA volumes");
    }
}

static void read_stars_more(rd *r, caps *c, int cfg, int fac)
{
    nas_artcc *a = r->a;
    int n, k, e, ai;
    a->fac[fac].allow4 = get_bool(r, cfg, "allow4CharacterScratchpad");
    ai = json_get(r->t, cfg, "automaticConsolidation");
    a->fac[fac].autoconsol = ai < 0 || r->t[ai].kind == JSON_NULL ? 1 : get_bool(r, cfg, "automaticConsolidation");
    read_ids(r, c, cfg, "terminalSectors", &a->fac[fac].ts0, &a->fac[fac].nts);
    e = arr_of(r, cfg, "configurationPlans", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        nas_cfg_plan x;
        memset(&x, 0, sizeof x);
        x.fac = fac;
        get_str(r, e, "id", x.id, sizeof x.id, "bad configuration plan id");
        get_str(r, e, "name", x.name, sizeof x.name, "bad configuration plan name");
        if (!r->bad && x.id[0])
            (void)push(r, (void **)&a->cfgp, &c->cfgp, &a->ncfgp, &x, sizeof x, "too many configuration plans");
    }
    e = arr_of(r, cfg, "lists", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        nas_slist x;
        int ch = json_get(r->t, e, "coordinationChannel");
        memset(&x, 0, sizeof x);
        x.fac = fac;
        get_str(r, e, "id", x.id, sizeof x.id, "bad list id");
        get_str(r, e, "title", x.title, sizeof x.title, "bad list title");
        x.entries = (int)get_int(r, e, "numberOfEntries", 5);
        if (x.entries < 1 || x.entries > 100)
            x.entries = 5;
        x.persistent = get_bool(r, e, "persistentEntries");
        if (ch >= 0 && r->t[ch].kind == JSON_OBJECT) {
            int m, j, re;
            x.channel = 1;
            get_str(r, ch, "airportId", x.airport, sizeof x.airport, "bad coordination airport");
            x.ftype = (char)get_enum(r, ch, "flightType", FT_NAMES, FT_VALUES, NAS_FT_ANY);
            read_ids(r, c, ch, "sendingTcpIds", &x.send0, &x.nsend);
            x.recv0 = a->ncrecv;
            re = arr_of(r, ch, "receivers", &m);
            for (j = 0; j < m && !r->bad; j++, re = next_el(r, re)) {
                nas_coord_recv cr;
                memset(&cr, 0, sizeof cr);
                get_str(r, re, "receivingTcpId", cr.tcp, sizeof cr.tcp, "bad coordination receiver");
                cr.auto_ack = get_bool(r, re, "autoAcknowledge");
                if (!r->bad && cr.tcp[0])
                    (void)push(r, (void **)&a->crecv, &c->crecv, &a->ncrecv, &cr, sizeof cr, "too many receivers");
            }
            x.nrecv = a->ncrecv - x.recv0;
        }
        if (!r->bad && x.id[0])
            (void)push(r, (void **)&a->slist, &c->slist, &a->nslist, &x, sizeof x, "too many lists");
    }
    e = arr_of(r, cfg, "impliedCompoundCommands", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        nas_icc x;
        int si;
        memset(&x, 0, sizeof x);
        x.fac = fac;
        get_str(r, e, "commandString", x.cmd, sizeof x.cmd, "bad implied compound command");
        get_str(r, e, "configurationPlan", x.plan, sizeof x.plan, "bad implied compound command plan");
        get_str(r, e, "entryFix", x.entry, sizeof x.entry, "bad implied compound command entry fix");
        get_str(r, e, "exitFix", x.exit, sizeof x.exit, "bad implied compound command exit fix");
        x.ftype = (char)get_enum(r, e, "flightType", FT_NAMES, FT_VALUES, NAS_FT_ANY);
        si = json_get(r->t, e, "scratchPad1");
        x.has_sp1 = si >= 0 && r->t[si].kind == JSON_STRING;
        get_str(r, e, "scratchPad1", x.sp1, sizeof x.sp1, "bad implied compound command scratchpad");
        si = json_get(r->t, e, "scratchPad2");
        x.has_sp2 = si >= 0 && r->t[si].kind == JSON_STRING;
        get_str(r, e, "scratchPad2", x.sp2, sizeof x.sp2, "bad implied compound command scratchpad");
        x.local_leader = get_enum(r, e, "localLeader", LDR_NAMES, LDR_VALUES, 0);
        x.global_leader = get_enum(r, e, "globalLeader", LDR_NAMES, LDR_VALUES, 0);
        if (!r->bad && x.cmd[0])
            (void)push(r, (void **)&a->icc, &c->icc, &a->nicc, &x, sizeof x, "too many implied compound commands");
    }
    e = arr_of(r, cfg, "routeBasedCoordinations", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        static const char *const TY[] = {"Dp", "Star", NULL};
        static const int TV[] = {0, 1};
        nas_rbc x;
        int m, j, fe;
        memset(&x, 0, sizeof x);
        x.fac = fac;
        x.star = get_enum(r, e, "type", TY, TV, 0);
        get_str(r, e, "routeId", x.route, sizeof x.route, "bad route-based coordination route");
        x.fix0 = a->nrbcfix;
        fe = arr_of(r, e, "coordinationFixes", &m);
        for (j = 0; j < m && !r->bad; j++, fe = next_el(r, fe)) {
            nas_rbc_fix f;
            memset(&f, 0, sizeof f);
            get_str(r, fe, "adaptedCoordinationFix", f.fix, sizeof f.fix, "bad coordination fix");
            get_str(r, fe, "coordinationFixRef", f.ref, sizeof f.ref, "bad coordination fix reference");
            if (!r->bad && f.fix[0])
                (void)push(r, (void **)&a->rbcfix, &c->rbcfix, &a->nrbcfix, &f, sizeof f, "too many coordination fixes");
        }
        x.nfix = a->nrbcfix - x.fix0;
        if (!r->bad && x.route[0])
            (void)push(r, (void **)&a->rbc, &c->rbc, &a->nrbc, &x, sizeof x, "too many route-based coordinations");
    }
    {
        static const char *const KEYS[2] = {"primaryScratchpadRules", "secondaryScratchpadRules"};
        int w;
        for (w = 0; w < 2; w++) {
            e = arr_of(r, cfg, KEYS[w], &n);
            for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
                nas_sp_rule x;
                int mi;
                memset(&x, 0, sizeof x);
                x.fac = fac;
                x.secondary = w;
                read_ids(r, c, e, "airportIds", &x.apt0, &x.napt);
                get_str(r, e, "searchPattern", x.pattern, sizeof x.pattern, "bad scratchpad rule pattern");
                get_str(r, e, "template", x.tmpl, sizeof x.tmpl, "bad scratchpad rule template");
                mi = json_get(r->t, e, "minAltitude");
                x.has_min = mi >= 0 && r->t[mi].kind == JSON_NUMBER;
                x.min = (int)get_int(r, e, "minAltitude", 0);
                mi = json_get(r->t, e, "maxAltitude");
                x.has_max = mi >= 0 && r->t[mi].kind == JSON_NUMBER;
                x.max = (int)get_int(r, e, "maxAltitude", 0);
                if (!r->bad && x.tmpl[0])
                    (void)push(r, (void **)&a->sprule, &c->sprule, &a->nsprule, &x, sizeof x, "too many scratchpad rules");
            }
        }
    }
    a->fac[fac].recat = get_bool(r, cfg, "recatEnabled");
    read_atpa(r, c, cfg, fac);
    e = arr_of(r, cfg, "fixes", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        nas_stars_fix x;
        memset(&x, 0, sizeof x);
        x.fac = fac;
        get_str(r, e, "id", x.id, sizeof x.id, "bad STARS fix id");
        get_str(r, e, "entryFixAbbreviation", x.entry, sizeof x.entry, "bad entry fix abbreviation");
        get_str(r, e, "exitFixAbbreviation", x.exit, sizeof x.exit, "bad exit fix abbreviation");
        if (!r->bad && x.id[0] && (x.entry[0] || x.exit[0]))
            (void)push(r, (void **)&a->sfix, &c->sfix, &a->nsfix, &x, sizeof x, "too many STARS fixes");
    }
}

static void read_stars(rd *r, caps *c, int cfg, int fac)
{
    nas_artcc *a = r->a;
    int n, k, e;
    e = arr_of(r, cfg, "areas", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        nas_area ar;
        void *p;
        memset(&ar, 0, sizeof ar);
        ar.fac = fac;
        get_str(r, e, "id", ar.id, sizeof ar.id, "bad STARS area id");
        get_str(r, e, "name", ar.name, sizeof ar.name, "bad STARS area name");
        ar.has_center = get_geo(r, json_get(r->t, e, "visibilityCenter"), &ar.center);
        ar.range_nm = (int)get_int(r, e, "surveillanceRange", 50);
        if (ar.range_nm <= 0 || ar.range_nm > 1000)
            ar.range_nm = 50;
        read_ids(r, c, e, "ssaAirports", &ar.ssa0, &ar.nssa);
        {
            int m, j, t = arr_of(r, e, "towerListConfigurations", &m);
            for (j = 0; j < m && !r->bad && ar.ntwr < NAS_TOWER_LISTS; j++, t = next_el(r, t)) {
                get_str(r, t, "airportId", ar.twr_apt[ar.ntwr], sizeof ar.twr_apt[0], "bad tower list airport");
                ar.twr_range[ar.ntwr] = (int)get_int(r, t, "range", 20);
                if (ar.twr_apt[ar.ntwr][0])
                    ar.ntwr++;
            }
        }
        p = grow(a->area, &c->area, a->narea, sizeof *a->area);
        if (p == NULL) {
            fail(r, "too many areas", NULL);
            return;
        }
        a->area = p;
        a->area[a->narea++] = ar;
    }
    e = arr_of(r, cfg, "tcps", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        nas_tcp t;
        void *p;
        memset(&t, 0, sizeof t);
        t.fac = fac;
        get_str(r, e, "id", t.id, sizeof t.id, "bad TCP id");
        get_str(r, e, "sectorId", t.sector, sizeof t.sector, "bad TCP sector");
        get_str(r, e, "parentTcpId", t.parent, sizeof t.parent, "bad TCP parent");
        get_str(r, e, "terminalSector", t.terminal, sizeof t.terminal, "bad TCP terminal sector");
        t.subset = (int)get_int(r, e, "subset", 0);
        if (t.id[0] == '\0') {
            fail(r, "TCP without an id", NULL);
            return;
        }
        p = grow(a->tcp, &c->tcp, a->ntcp, sizeof *a->tcp);
        if (p == NULL) {
            fail(r, "too many TCPs", NULL);
            return;
        }
        a->tcp = p;
        a->tcp[a->ntcp++] = t;
    }
    add_banks(r, c, cfg, fac, 0);
    read_ids(r, c, cfg, "internalAirports", &a->fac[fac].iapt0, &a->fac[fac].niapt);
    e = arr_of(r, cfg, "starsHandoffIds", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        nas_handoff_id h;
        void *p;
        memset(&h, 0, sizeof h);
        h.fac = fac;
        get_str(r, e, "facilityId", h.facility, sizeof h.facility, "bad STARS handoff id");
        h.number = (int)get_int(r, e, "handoffNumber", -1);
        if (r->bad || h.facility[0] == '\0' || h.number < 0)
            continue;
        p = grow(a->hoid, &c->hoid, a->nhoid, sizeof *a->hoid);
        if (p == NULL) {
            fail(r, "too many STARS handoff ids", NULL);
            return;
        }
        a->hoid = p;
        a->hoid[a->nhoid++] = h;
    }
    read_stars_more(r, c, cfg, fac);
}

/* The ARTCC names its neighbouring centres but may lack their staffed
 * positions. An operator can supply those alongside the facility document. */
static void read_foreign(rd *r, caps *c, int root)
{
    nas_artcc *a = r->a;
    int ec = json_get(r->t, root, "eramConfiguration"), cnt, n, i, j, e, first;
    e = arr_of(r, 0, "openfsdForeignPositions", &cnt);
    first = arr_of(r, ec, "neighboringCaatsConfigurations", &n);
    if (cnt > 2048 || n > 128) {
        fail(r, "too many neighbouring positions", NULL);
        return;
    }
    for (i = 0; i < cnt && !r->bad; i++, e = next_el(r, e)) {
        nas_foreign x;
        int k;
        memset(&x, 0, sizeof x);
        get_str(r, e, "facility", x.facility, sizeof x.facility, "bad foreign facility");
        get_str(r, e, "acc", x.acc, sizeof x.acc, "bad centre");
        get_str(r, e, "prefix", x.prefix, sizeof x.prefix, "bad prefix");
        get_str(r, e, "suffix", x.suffix, sizeof x.suffix, "bad suffix");
        get_str(r, e, "sector", x.sector, sizeof x.sector, "bad sector");
        x.hz = (uint32_t)get_int(r, e, "hz", 0);
        for (j = 0, k = first; j < n && !r->bad; j++, k = next_el(r, k)) {
            char id[NAS_ID_MAX + 1];
            get_str(r, k, "accId", id, sizeof id, "bad centre");
            if (strcmp(id, x.acc) == 0)
                get_str(r, k, "handoffLetter", x.letter, sizeof x.letter, "bad handoff letter");
        }
        if (!x.facility[0] || !x.acc[0] || !x.prefix[0] || !x.suffix[0] || !x.sector[0] ||
            x.hz < 118000000 || x.hz >= 137000000 || x.letter[0] < 'A' || x.letter[0] > 'Z') {
            fail(r, "incomplete or unknown foreign position", x.facility);
            return;
        }
        if (push(r, (void **)&a->foreign, &c->foreign, &a->nforeign, &x, sizeof x, "too many foreign positions") != 0)
            return;
    }
}

const nas_foreign *nas_foreign_position(const nas_artcc *a, const char *callsign, uint32_t hz)
{
    const nas_foreign *hit = NULL;
    const char *sep = strrchr(callsign, '_');
    size_t i;
    if (a == NULL || !hz || sep == NULL)
        return NULL;
    for (i = 0; i < a->nforeign; i++) {
        const nas_foreign *x = &a->foreign[i];
        size_t n = strlen(x->prefix);
        if (x->hz != hz || strncmp(callsign, x->prefix, n) != 0 || callsign[n] != '_' ||
            strcmp(sep + 1, x->suffix) != 0)
            continue;
        if (hit != NULL)
            return NULL; /* ambiguous */
        hit = x;
    }
    return hit;
}

/* The ARTCC's ERAM adaptation beyond its banks. */
static void read_eram(rd *r, caps *c, int ec, int fac)
{
    nas_artcc *a = r->a;
    int n, k, e;
    read_ids(r, c, ec, "internalAirports", &a->fac[fac].iapt0, &a->fac[fac].niapt);
    read_ids(r, c, ec, "referenceFixes", &a->fac[fac].ref0, &a->fac[fac].nref);
    read_ids(r, c, ec, "coordinationFixes", &a->fac[fac].coord0, &a->fac[fac].ncoord);
    a->fac[fac].ca_floor_ft = (int)get_int(r, ec, "conflictAlertFloor", 0);
    if (a->fac[fac].ca_floor_ft < 0 || a->fac[fac].ca_floor_ft > 60000)
        a->fac[fac].ca_floor_ft = 0;
    e = arr_of(r, ec, "airportSingleChars", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        nas_apt_char x;
        char ch[8];
        void *p;
        memset(&x, 0, sizeof x);
        get_str(r, e, "airportId", x.airport, sizeof x.airport, "bad airport single character");
        get_str(r, e, "airportChar", ch, sizeof ch, "bad airport single character");
        if (r->bad || x.airport[0] == '\0' || ch[0] == '\0' || ch[1] != '\0')
            continue;
        x.c = ch[0];
        p = grow(a->aptc, &c->aptc, a->naptc, sizeof *a->aptc);
        if (p == NULL) {
            fail(r, "too many airport characters", NULL);
            return;
        }
        a->aptc = p;
        a->aptc[a->naptc++] = x;
    }
    e = arr_of(r, ec, "neighboringStarsConfigurations", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        nas_nbr_stars x;
        char ch[8];
        void *p;
        memset(&x, 0, sizeof x);
        get_str(r, e, "facilityId", x.facility, sizeof x.facility, "bad neighbouring STARS facility");
        get_str(r, e, "starsId", x.stars_id, sizeof x.stars_id, "bad neighbouring STARS id");
        get_str(r, e, "singleCharacterStarsId", ch, sizeof ch, "bad neighbouring STARS id");
        if (r->bad || x.facility[0] == '\0')
            continue;
        x.single = ch[0] != '\0' && ch[1] == '\0' ? ch[0] : 0;
        p = grow(a->nbrs, &c->nbrs, a->nnbrs, sizeof *a->nbrs);
        if (p == NULL) {
            fail(r, "too many neighbouring STARS facilities", NULL);
            return;
        }
        a->nbrs = p;
        a->nbrs[a->nnbrs++] = x;
    }
    e = arr_of(r, ec, "asrSites", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        nas_asr x;
        void *p;
        memset(&x, 0, sizeof x);
        get_str(r, e, "asrId", x.id, sizeof x.id, "bad ASR site");
        if (x.id[0] == '\0')
            get_str(r, e, "id", x.id, sizeof x.id, "bad ASR site");
        if (r->bad || !get_geo(r, json_get(r->t, e, "location"), &x.loc))
            continue;
        x.range_nm = (int)get_int(r, e, "range", 60);
        if (x.range_nm <= 0 || x.range_nm > 500)
            x.range_nm = 60;
        x.ceiling_ft = (int)get_int(r, e, "ceiling", 23000);
        if (x.ceiling_ft <= 0 || x.ceiling_ft > 99000)
            x.ceiling_ft = 23000;
        p = grow(a->asr, &c->asr, a->nasr, sizeof *a->asr);
        if (p == NULL) {
            fail(r, "too many ASR sites", NULL);
            return;
        }
        a->asr = p;
        a->asr[a->nasr++] = x;
    }
}

static void read_positions(rd *r, caps *c, int obj, int fac)
{
    nas_artcc *a = r->a;
    int n, k, e = arr_of(r, obj, "positions", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e)) {
        nas_pos p;
        int ec, sc;
        long long f;
        void *q;
        memset(&p, 0, sizeof p);
        p.fac = fac;
        get_str(r, e, "id", p.id, sizeof p.id, "bad position id");
        get_str(r, e, "name", p.name, sizeof p.name, "bad position name");
        get_str(r, e, "radioName", p.radio_name, sizeof p.radio_name, "bad radio name");
        get_str(r, e, "callsign", p.callsign, sizeof p.callsign, "bad callsign");
        p.starred = get_bool(r, e, "starred");
        f = get_int(r, e, "frequency", 0);
        p.freq_hz = f > 0 ? (uint32_t)f : 0u;
        ec = json_get(r->t, e, "eramConfiguration");
        if (ec >= 0 && r->t[ec].kind == JSON_OBJECT) {
            p.has_eram = 1;
            get_str(r, ec, "sectorId", p.eram_sector, sizeof p.eram_sector, "bad ERAM sector");
        }
        sc = json_get(r->t, e, "starsConfiguration");
        if (sc >= 0 && r->t[sc].kind == JSON_OBJECT) {
            p.has_stars = 1;
            get_str(r, sc, "areaId", p.area, sizeof p.area, "bad STARS area");
            get_str(r, sc, "colorSet", p.color_set, sizeof p.color_set, "bad colour set");
            get_str(r, sc, "tcpId", p.tcp, sizeof p.tcp, "bad TCP");
            if (p.color_set[0] == '\0')
                memcpy(p.color_set, "Tcw", 4);
        }
        if (p.id[0] == '\0' || p.callsign[0] == '\0') {
            fail(r, "position without an id or callsign", p.id);
            return;
        }
        q = grow(a->pos, &c->pos, a->npos, sizeof *a->pos);
        if (q == NULL) {
            fail(r, "too many positions", NULL);
            return;
        }
        a->pos = q;
        a->pos[a->npos++] = p;
    }
}

static void read_facility(rd *r, caps *c, int obj, int parent, int depth)
{
    nas_artcc *a = r->a;
    nas_fac f;
    char ty[16];
    int idx, n, k, e, sub;
    void *p;
    if (obj < 0 || r->t[obj].kind != JSON_OBJECT) {
        fail(r, "facility is not an object", NULL);
        return;
    }
    memset(&f, 0, sizeof f);
    f.parent = parent;
    get_str(r, obj, "id", f.id, sizeof f.id, "bad facility id");
    get_str(r, obj, "name", f.name, sizeof f.name, "bad facility name");
    get_str(r, obj, "type", ty, sizeof ty, "bad facility type");
    if (r->bad)
        return;
    if (f.id[0] == '\0' || type_of(ty) < 0) {
        fail(r, "facility without an id or a known type", f.id);
        return;
    }
    if (nas_artcc_facility(a, f.id) >= 0) {
        fail(r, "duplicate facility id", f.id);
        return;
    }
    f.type = (uint8_t)type_of(ty);
    sub = json_get(r->t, obj, "starsConfiguration");
    f.stars = sub >= 0 && r->t[sub].kind == JSON_OBJECT;
    {
        int ec = json_get(r->t, obj, "eramConfiguration");
        f.eram = ec >= 0 && r->t[ec].kind == JSON_OBJECT;
        if (f.eram && depth == 0) {
            get_str(r, ec, "nasId", a->nas_id, sizeof a->nas_id, "bad nasId");
            add_banks(r, c, ec, (int)a->nfac, 1);
        }
    }
    {
        int ac = json_get(r->t, obj, "asdexConfiguration"), tc = json_get(r->t, obj, "towerCabConfiguration");
        if (ac >= 0 && r->t[ac].kind != JSON_OBJECT)
            ac = -1;
        if (tc >= 0 && r->t[tc].kind != JSON_OBJECT)
            tc = -1;
        /* a location of 0,0 is one left unset (published data has them): the next one */
        f.has_tower = (ac >= 0 && get_place(r, json_get(r->t, ac, "towerLocation"), &f.tower)) ||
                      (tc >= 0 && get_place(r, json_get(r->t, tc, "towerLocation"), &f.tower));
        if (ac >= 0) {
            int ui = json_get(r->t, ac, "useDestinationIdAsFix");
            f.has_asdex = 1;
            f.asdex_range_nm = (int)get_int(r, ac, "targetVisibilityRange", 15);
            if (f.asdex_range_nm <= 0 || f.asdex_range_nm > 200)
                f.asdex_range_nm = 15;
            f.asdex_ceiling_ft = (int)get_int(r, ac, "targetVisibilityCeiling", 1500);
            if (f.asdex_ceiling_ft <= 0 || f.asdex_ceiling_ft > 60000)
                f.asdex_ceiling_ft = 1500;
            f.asdex_dest_fix = ui < 0 || r->t[ui].kind == JSON_NULL ? 1 : get_bool(r, ac, "useDestinationIdAsFix");
            add_fix_rules(r, c, ac, (int)a->nfac, 0);
            read_safety(r, c, ac, &f, (int)a->nfac);
        }
        {
            int sc = json_get(r->t, obj, "saidConfiguration"), sb;
            sb = sc >= 0 && r->t[sc].kind == JSON_OBJECT ? json_get(r->t, sc, "saabConfiguration") : -1;
            if (sb >= 0 && r->t[sb].kind == JSON_OBJECT &&
                get_place(r, json_get(r->t, sb, "towerLocation"), &f.said_tower)) {
                int ui = json_get(r->t, sb, "useDestinationIdAsFix");
                f.has_said = 1;
                f.said_dest_fix = ui < 0 || r->t[ui].kind == JSON_NULL ? 1 : get_bool(r, sb, "useDestinationIdAsFix");
                add_fix_rules(r, c, sb, (int)a->nfac, 1);
            }
        }
        {
            int fs = json_get(r->t, obj, "flightStripsConfiguration");
            if (fs >= 0 && r->t[fs].kind == JSON_OBJECT) {
                int ea = json_get(r->t, fs, "enableArrivalStrips");
                f.has_strips = 1;
                f.strips_arrivals = ea < 0 || r->t[ea].kind == JSON_NULL ? 1 : get_bool(r, fs, "enableArrivalStrips");
                f.strips_sep_printers = get_bool(r, fs, "enableSeparateArrDepPrinters");
                read_strips(r, c, fs, (int)a->nfac);
            }
        }
        {
            int td = json_get(r->t, obj, "tdlsConfiguration");
            f.has_tdls = td >= 0 && r->t[td].kind == JSON_OBJECT;
            if (f.has_tdls)
                read_tdls(r, c, td, &f, (int)a->nfac);
        }
        if (tc >= 0) {
            f.has_cab = 1;
            f.cab_ceiling_ft = (int)get_int(r, tc, "aircraftVisibilityCeiling", 6000);
            if (f.cab_ceiling_ft <= 0 || f.cab_ceiling_ft > 60000)
                f.cab_ceiling_ft = 6000;
        }
    }
    p = grow(a->fac, &c->fac, a->nfac, sizeof *a->fac);
    if (p == NULL) {
        fail(r, "too many facilities", NULL);
        return;
    }
    a->fac = p;
    idx = (int)a->nfac;
    a->fac[a->nfac++] = f;
    read_ids(r, c, obj, "neighboringFacilityIds", &a->fac[idx].nbr0, &a->fac[idx].nnbr);
    if (f.eram && depth == 0)
        read_eram(r, c, json_get(r->t, obj, "eramConfiguration"), idx);
    if (f.stars)
        read_stars(r, c, sub, idx);
    read_positions(r, c, obj, idx);
    if (depth >= 2)
        return; /* three levels: deeper facilities are not used */
    e = arr_of(r, obj, "childFacilities", &n);
    for (k = 0; k < n && !r->bad; k++, e = next_el(r, e))
        read_facility(r, c, e, idx, depth + 1);
}

int nas_artcc_parse(nas_artcc *a, const char *doc, size_t n, char *err, size_t cap)
{
    rd r;
    caps c;
    json_tok *t;
    size_t ntok = n / 2u + 64u;
    int k, root, e, cnt, i;
    memset(a, 0, sizeof *a);
    memset(&c, 0, sizeof c);
    if (cap > 0)
        err[0] = '\0';
    if (n > MAX_DOC) {
        if (cap > 0)
            nas_cat(err, cap, "document too large", (const char *)NULL);
        return -1;
    }
    t = malloc(ntok * sizeof *t);
    if (t == NULL) {
        if (cap > 0)
            nas_cat(err, cap, "out of memory", (const char *)NULL);
        return -1;
    }
    k = json_parse(slice_make(doc, n), t, (int)ntok);
    if (k <= 0 || t[0].kind != JSON_OBJECT) {
        free(t);
        if (cap > 0)
            nas_cat(err, cap, "not a JSON object", (const char *)NULL);
        return -1;
    }
    r.a = a;
    r.t = t;
    r.err = err;
    r.cap = cap;
    r.bad = 0;
    get_str(&r, 0, "id", a->id, sizeof a->id, "bad id");
    get_str(&r, 0, "lastUpdatedAt", a->updated, sizeof a->updated, "bad lastUpdatedAt");
    if (!r.bad && a->id[0] == '\0')
        fail(&r, "no id", NULL);
    root = json_get(t, 0, "facility");
    if (!r.bad)
        read_facility(&r, &c, root, -1, 0);
    if (!r.bad)
        read_foreign(&r, &c, root);
    e = arr_of(&r, 0, "visibilityCenters", &cnt);
    for (i = 0; i < cnt && !r.bad; i++, e = next_el(&r, e)) {
        nas_geo g;
        void *p;
        if (!get_geo(&r, e, &g))
            continue;
        p = grow(a->vis, &c.vis, a->nvis, sizeof *a->vis);
        if (p == NULL) {
            fail(&r, "too many visibility centres", NULL);
            break;
        }
        a->vis = p;
        a->vis[a->nvis++] = g;
    }
    e = arr_of(&r, 0, "videoMaps", &cnt);
    for (i = 0; i < cnt && !r.bad; i++, e = next_el(&r, e)) {
        char id[NAS_ID_MAX + 1];
        void *p;
        get_str(&r, e, "id", id, sizeof id, "bad video map id");
        if (id[0] == '\0')
            continue;
        p = grow(a->vmap, &c.vmap, a->nvmap, sizeof *a->vmap);
        if (p == NULL) {
            fail(&r, "too many video maps", NULL);
            break;
        }
        a->vmap = p;
        memcpy(a->vmap[a->nvmap++], id, sizeof id);
    }
    free(t);
    if (r.bad) {
        nas_artcc_free(a);
        return -1;
    }
    if (a->nas_id[0] == '\0') {
        a->nas_id[0] = a->id[0];
        a->nas_id[1] = '\0';
    }
    memcpy(a->name, a->fac[0].name, sizeof a->name);
    a->doc = malloc(n ? n : 1u);
    if (a->doc == NULL) {
        nas_artcc_free(a);
        if (cap > 0)
            nas_cat(err, cap, "out of memory", (const char *)NULL);
        return -1;
    }
    memcpy(a->doc, doc, n);
    a->doc_len = n;
    return 0;
}

void nas_artcc_free(nas_artcc *a)
{
    free(a->doc);
    free(a->fac);
    free(a->pos);
    free(a->tcp);
    free(a->area);
    free(a->bank);
    free(a->vis);
    free(a->vmap);
    free(a->fixr);
    free(a->bay);
    free(a->xbay);
    free(a->ids);
    free(a->aptc);
    free(a->asr);
    free(a->hoid);
    free(a->nbrs);
    free(a->foreign);
    free(a->cfgp);
    free(a->slist);
    free(a->crecv);
    free(a->icc);
    free(a->rbc);
    free(a->rbcfix);
    free(a->sprule);
    free(a->sfix);
    free(a->atpa);
    free(a->atpasp);
    free(a->atpatcp);
    free(a->rcfg);
    free(a->tdls);
    free(a->lahso);
    free(a->slpos);
    memset(a, 0, sizeof *a);
}

const nas_rwy_cfg *nas_artcc_rwy_cfg(const nas_artcc *a, int fac, const char *id)
{
    size_t i;
    for (i = 0; a != NULL && id != NULL && i < a->nrcfg; i++)
        if (a->rcfg[i].fac == fac && strcmp(a->rcfg[i].id, id) == 0)
            return &a->rcfg[i];
    return NULL;
}

const nas_sl_pos *nas_artcc_sl_pos(const nas_artcc *a, int fac, const char *id)
{
    size_t i;
    for (i = 0; a != NULL && id != NULL && i < a->nslpos; i++)
        if (a->slpos[i].fac == fac && strcmp(a->slpos[i].id, id) == 0)
            return &a->slpos[i];
    return NULL;
}

const nas_slist *nas_artcc_list(const nas_artcc *a, int fac, const char *id)
{
    size_t i;
    for (i = 0; a != NULL && id != NULL && i < a->nslist; i++)
        if (a->slist[i].fac == fac && strcmp(a->slist[i].id, id) == 0)
            return &a->slist[i];
    return NULL;
}

const char *nas_artcc_default_plan(const nas_artcc *a, int fac)
{
    size_t i;
    for (i = 0; a != NULL && i < a->ncfgp; i++)
        if (a->cfgp[i].fac == fac)
            return a->cfgp[i].id;
    return "";
}

int nas_route_pattern(const char *pattern, const char *element)
{
    for (; *pattern && *element; pattern++, element++)
        if (!(*pattern == '#' ? (*element >= '0' && *element <= '9') : *pattern == *element))
            return 0;
    return *pattern == '\0' && *element == '\0';
}

int nas_artcc_facility(const nas_artcc *a, const char *id)
{
    size_t i;
    for (i = 0; i < a->nfac; i++)
        if (strcmp(a->fac[i].id, id) == 0)
            return (int)i;
    return -1;
}

const nas_pos *nas_artcc_position(const nas_artcc *a, const char *id)
{
    size_t i;
    for (i = 0; i < a->npos; i++)
        if (strcmp(a->pos[i].id, id) == 0)
            return &a->pos[i];
    return NULL;
}

int nas_artcc_tcp_index(const nas_artcc *a, const char *id)
{
    size_t i;
    if (id == NULL || id[0] == '\0')
        return -1;
    for (i = 0; i < a->ntcp; i++)
        if (strcmp(a->tcp[i].id, id) == 0)
            return (int)i;
    return -1;
}

const nas_tcp *nas_artcc_tcp(const nas_artcc *a, const char *id)
{
    int i = nas_artcc_tcp_index(a, id);
    return i < 0 ? NULL : &a->tcp[i];
}

const nas_area *nas_artcc_area(const nas_artcc *a, int fac, const char *id)
{
    size_t i;
    for (i = 0; i < a->narea; i++)
        if (a->area[i].fac == fac && strcmp(a->area[i].id, id) == 0)
            return &a->area[i];
    return NULL;
}

int nas_artcc_video_map(const nas_artcc *a, const char *id)
{
    size_t i;
    for (i = 0; i < a->nvmap; i++)
        if (strcmp(a->vmap[i], id) == 0)
            return 1;
    return 0;
}

const nas_strip_bay *nas_artcc_bay(const nas_artcc *a, int fac, const char *id)
{
    size_t i;
    for (i = 0; a != NULL && id != NULL && i < a->nbay; i++)
        if (a->bay[i].fac == fac && strcmp(a->bay[i].id, id) == 0)
            return &a->bay[i];
    return NULL;
}

int nas_artcc_internal_airport(const nas_artcc *a, int fac, const char *id)
{
    size_t i;
    if (a == NULL || fac < 0 || (size_t)fac >= a->nfac || id == NULL)
        return 0;
    for (i = 0; i < a->fac[fac].niapt; i++)
        if (strcmp(a->ids[a->fac[fac].iapt0 + i], id) == 0)
            return 1;
    return 0;
}

const char *nas_artcc_primary_airport(const nas_artcc *a, int stars_fac, const nas_area *area)
{
    size_t i;
    if (area != NULL)
        return area->ntwr > 0 ? area->twr_apt[0] : "";
    for (i = 0; a != NULL && i < a->narea; i++)
        if (a->area[i].fac == stars_fac && a->area[i].ntwr > 0)
            return a->area[i].twr_apt[0];
    return "";
}

int nas_artcc_ssa_airport(const nas_artcc *a, int fac, const char *id)
{
    size_t i, k;
    for (i = 0; a != NULL && id != NULL && i < a->narea; i++)
        if (a->area[i].fac == fac)
            for (k = 0; k < a->area[i].nssa; k++)
                if (strcmp(a->ids[a->area[i].ssa0 + k], id) == 0)
                    return 1;
    return 0;
}

int nas_artcc_neighbour(const nas_artcc *a, int fac, const char *id)
{
    size_t i;
    if (a == NULL || fac < 0 || (size_t)fac >= a->nfac || id == NULL)
        return 0;
    for (i = 0; i < a->fac[fac].nnbr; i++)
        if (strcmp(a->ids[a->fac[fac].nbr0 + i], id) == 0)
            return 1;
    return 0;
}

static int ieq(const char *x, const char *y)
{
    for (; *x && *y; x++, y++) {
        char p = *x >= 'a' && *x <= 'z' ? (char)(*x - 32) : *x;
        char q = *y >= 'a' && *y <= 'z' ? (char)(*y - 32) : *y;
        if (p != q)
            return 0;
    }
    return *x == *y;
}

const nas_pos *nas_artcc_by_callsign(const nas_artcc *a, const char *callsign, uint32_t freq_hz)
{
    const nas_pos *first = NULL;
    size_t i;
    for (i = 0; i < a->npos; i++) {
        if (!ieq(a->pos[i].callsign, callsign))
            continue;
        if (freq_hz == 0 || a->pos[i].freq_hz == freq_hz)
            return &a->pos[i];
        if (first == NULL)
            first = &a->pos[i];
    }
    return first;
}

int nas_artcc_stars_facility(const nas_artcc *a, int fac)
{
    while (fac >= 0 && (size_t)fac < a->nfac) {
        if (a->fac[fac].stars)
            return fac;
        fac = a->fac[fac].parent;
    }
    return -1;
}

void nas_tcp_text(const nas_tcp *t, char out[24])
{
    char n[12];
    (void)nas_dec(n, sizeof n, t->subset, 0);
    nas_cat(out, 24, n, t->sector, (const char *)NULL);
}

void nas_consolidate(const nas_artcc *a, int stars_fac, const unsigned char *open, int *owner)
{
    size_t i;
    for (i = 0; i < a->ntcp; i++) {
        int cur = (int)i, hops = 0;
        owner[i] = -1;
        if (a->tcp[i].fac != stars_fac || open[i])
            continue;
        /* Up the parents (bounded: a cycle in the data ends the walk). */
        while (hops++ < (int)a->ntcp) {
            int p = nas_artcc_tcp_index(a, a->tcp[cur].parent);
            if (p < 0 || p == (int)i)
                break;
            if (open[p]) {
                owner[i] = p;
                break;
            }
            cur = p;
        }
    }
}

void nas_position_view(const nas_artcc *a, const nas_pos *p, nas_geo *center, int *range_nm)
{
    const nas_fac *f = &a->fac[p->fac];
    int sf = nas_artcc_stars_facility(a, p->fac);
    size_t i;
    center->lat = a->nvis ? a->vis[0].lat : 0.0;
    center->lon = a->nvis ? a->vis[0].lon : 0.0;
    *range_nm = 400;
    if (f->type == NAS_FAC_ATCT && f->has_tower) {
        *center = f->tower;
        *range_nm = 40;
        return;
    }
    if (sf >= 0) {
        const nas_area *ar = p->has_stars ? nas_artcc_area(a, sf, p->area) : NULL;
        if (ar == NULL)
            for (i = 0; i < a->narea; i++)
                if (a->area[i].fac == sf) {
                    ar = &a->area[i];
                    break;
                }
        if (ar != NULL && ar->has_center) {
            *center = ar->center;
            *range_nm = ar->range_nm < 60 ? 60 : ar->range_nm;
            if (f->type == NAS_FAC_ATCT)
                *range_nm = 40;
            return;
        }
    }
    if (f->has_tower) {
        *center = f->tower;
        *range_nm = 40;
    }
}

static int ends_with(const char *s, const char *suf)
{
    size_t n = strlen(s), k = strlen(suf);
    return n >= k && ieq(s + n - k, suf);
}

int nas_facility_code(const nas_artcc *a, const nas_pos *p, const char *callsign)
{
    if (ends_with(callsign, "_OBS"))
        return 0;
    if (ends_with(callsign, "_FSS"))
        return 1;
    if (ends_with(callsign, "_DEL") || ends_with(callsign, "_RMP"))
        return 2;
    if (ends_with(callsign, "_GND"))
        return 3;
    if (ends_with(callsign, "_TWR"))
        return 4;
    if (ends_with(callsign, "_APP") || ends_with(callsign, "_DEP"))
        return 5;
    if (ends_with(callsign, "_CTR"))
        return 6;
    if (a == NULL || p == NULL)
        return 0;
    switch (a->fac[p->fac].type) {
    case NAS_FAC_ARTCC: return 6;
    case NAS_FAC_ATCT: return 4;
    default: return 5;
    }
}

/* ---- code banks -------------------------------------------------------------------------- */

size_t nas_code_bank_ranges(nas_code_range *r, size_t n, size_t max, uint16_t first, uint16_t last, int discrete)
{
    unsigned c = first;
    while (c <= last && n < max) {
        unsigned end = discrete && (c | 077u) < last ? (c | 077u) : last;
        unsigned start = discrete && (c & 077u) == 0 ? c + 1u : c;
        if (start <= end) {
            r[n].first = (uint16_t)start;
            r[n].last = (uint16_t)end;
            n++;
        }
        c = end + 1u;
    }
    return n;
}

size_t nas_artcc_code_ranges(const nas_artcc *a, int internal, nas_code_range *r, size_t max)
{
    int cat = internal ? NAS_BANK_INTERNAL : NAS_BANK_EXTERNAL, prio;
    size_t i, n = 0;
    for (prio = 0; prio <= 2; prio++)
        for (i = 0; i < a->nbank; i++)
            if (a->bank[i].eram && a->bank[i].category == cat && a->bank[i].priority == prio)
                n = nas_code_bank_ranges(r, n, max, a->bank[i].first, a->bank[i].last, 0);
    for (prio = 0; prio <= 2 && n == 0; prio++)
        for (i = 0; i < a->nbank; i++)
            if (a->bank[i].eram && a->bank[i].category <= NAS_BANK_EXTERNAL && a->bank[i].priority == prio)
                n = nas_code_bank_ranges(r, n, max, a->bank[i].first, a->bank[i].last, 0);
    return n;
}

int nas_artcc_internal_dest(const nas_artcc *a, const char *dest, int (*same)(void *ud, const char *x, const char *y),
                            void *ud)
{
    size_t i, k;
    if (dest == NULL || dest[0] == '\0')
        return 0;
    for (i = 0; i < a->nfac; i++) {
        if (same(ud, a->fac[i].id, dest))
            return 1;
        for (k = 0; k < a->fac[i].niapt; k++)
            if (same(ud, a->ids[a->fac[i].iapt0 + k], dest))
                return 1;
    }
    return 0;
}

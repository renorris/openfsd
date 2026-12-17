/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Flight strip and clearance records (strips.h). */
#include "nas/strips.h"

#include <math.h>
#include <string.h>

static const char *const TYPES[NAS_STRIP_TYPES] = {
    "DepartureStrip", "ArrivalStrip", "HandwrittenSeparator", "WhiteSeparator", "RedSeparator",
    "GreenSeparator", "HalfStripLeft",  "HalfStripRight",       "BlankStrip"};

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = src ? strlen(src) : 0;
    if (n >= cap)
        n = cap - 1u;
    if (n)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

/* ---- items ------------------------------------------------------------------------ */

void nas_put_strip_item(buf *b, const nas_strip_item *it)
{
    uint32_t i;
    mp_array(b, 6);
    mp_str(b, it->id);
    if (it->aircraft_id[0])
        mp_str(b, it->aircraft_id);
    else
        mp_nil(b);
    mp_bool(b, it->disconnected);
    mp_str(b, it->type >= 0 && it->type < NAS_STRIP_TYPES ? TYPES[it->type] : TYPES[NAS_STRIP_BLANK]);
    mp_bool(b, it->offset);
    mp_array(b, it->nfields);
    for (i = 0; i < it->nfields; i++)
        mp_str(b, it->field[i]);
}

void nas_put_strip_rec(buf *b, const nas_strip_item *it, const nas_strip_loc *l)
{
    uint32_t i;
    mp_array(b, 9);
    mp_int(b, it->type);
    mp_str(b, it->aircraft_id);
    mp_bool(b, it->offset);
    mp_array(b, it->nfields);
    for (i = 0; i < it->nfields; i++)
        mp_str(b, it->field[i]);
    mp_int(b, l->where);
    mp_str(b, l->bay);
    mp_int(b, l->rack);
    mp_f64(b, l->order);
    mp_int(b, l->how);
}

static int read_fields(mp_reader *r, nas_strip_item *it)
{
    uint32_t n, i;
    if (mp_read_nil_opt(r) == 1) {
        it->nfields = 0;
        return 0;
    }
    if (mp_read_array(r, &n) != 0 || n > NAS_STRIP_FIELDS)
        return -1;
    for (i = 0; i < n; i++)
        if (mp_read_cstr(r, it->field[i], sizeof it->field[i]) != 0)
            return -1;
    it->nfields = n;
    return 0;
}

int nas_read_strip_rec(slice v, const char *id, nas_strip_item *it, nas_strip_loc *l)
{
    mp_reader r;
    uint32_t n;
    int64_t ty, where, rack, how;
    memset(it, 0, sizeof *it);
    memset(l, 0, sizeof *l);
    copy_str(it->id, sizeof it->id, id);
    mp_reader_init(&r, v.p, v.n);
    if (mp_read_array(&r, &n) != 0 || n < 9 || mp_read_int(&r, 0, NAS_STRIP_TYPES - 1, &ty) != 0 ||
        mp_read_cstr(&r, it->aircraft_id, sizeof it->aircraft_id) != 0 || mp_read_bool(&r, &it->offset) != 0 ||
        read_fields(&r, it) != 0 || mp_read_int(&r, 0, 1, &where) != 0 ||
        mp_read_cstr(&r, l->bay, sizeof l->bay) != 0 || mp_read_int(&r, 0, 64, &rack) != 0 ||
        mp_read_f64(&r, &l->order) != 0 || mp_read_int(&r, 0, 2, &how) != 0)
        return -1;
    it->type = (int)ty;
    l->where = (int)where;
    l->rack = (int)rack;
    l->how = (int)how;
    return 0;
}

/* ---- from the client -------------------------------------------------------------- */

static int skip_rest(mp_reader *r, uint32_t n, uint32_t used)
{
    for (; used < n; used++)
        if (mp_skip(r) != 0)
            return -1;
    return 0;
}

static int read_type(mp_reader *r, int *out)
{
    if (mp_peek(r) == MP_T_STR) {
        char s[32];
        int i;
        if (mp_read_cstr(r, s, sizeof s) != 0)
            return -1;
        for (i = 0; i < NAS_STRIP_TYPES; i++)
            if (strcmp(s, TYPES[i]) == 0) {
                *out = i;
                return 0;
            }
        return -1;
    } else {
        int64_t v;
        if (mp_read_int(r, 0, NAS_STRIP_TYPES - 1, &v) != 0)
            return -1;
        *out = (int)v;
        return 0;
    }
}

int nas_read_strip_item(mp_reader *r, nas_strip_item *out)
{
    uint32_t n;
    memset(out, 0, sizeof *out);
    if (mp_read_array(r, &n) != 0 || n < 6 || mp_read_cstr(r, out->id, sizeof out->id) != 0 ||
        mp_read_cstr(r, out->aircraft_id, sizeof out->aircraft_id) != 0 ||
        mp_read_bool(r, &out->disconnected) != 0 || read_type(r, &out->type) != 0 ||
        mp_read_bool(r, &out->offset) != 0 || read_fields(r, out) != 0)
        return -1;
    return skip_rest(r, n, 6);
}

int nas_read_strip_pos(mp_reader *r, nas_strip_pos *out)
{
    uint32_t n;
    int64_t rack, idx;
    memset(out, 0, sizeof *out);
    if (mp_read_array(r, &n) != 0 || n < 4 || mp_read_cstr(r, out->facility, sizeof out->facility) != 0 ||
        mp_read_cstr(r, out->bay, sizeof out->bay) != 0 || mp_read_int(r, -1, 64, &rack) != 0 ||
        mp_read_int(r, -1, 100000, &idx) != 0)
        return -1;
    out->rack = (int)rack;
    out->index = (int)idx;
    return skip_rest(r, n, 4);
}

int nas_read_strip_create(mp_reader *r, nas_strip_item *it, nas_strip_pos *pos)
{
    uint32_t n;
    if (mp_read_array(r, &n) != 0 || n < 2 || nas_read_strip_item(r, it) != 0 || nas_read_strip_pos(r, pos) != 0)
        return -1;
    return skip_rest(r, n, 2);
}

int nas_read_strip_update(mp_reader *r, char *facility, size_t cap, nas_strip_item *it)
{
    uint32_t n;
    if (mp_read_array(r, &n) != 0 || n < 2 || mp_read_cstr(r, facility, cap) != 0 || nas_read_strip_item(r, it) != 0)
        return -1;
    return skip_rest(r, n, 2);
}

int nas_read_strip_delete(mp_reader *r, char *facility, size_t cap, char *id, size_t idcap)
{
    uint32_t n;
    if (mp_read_array(r, &n) != 0 || n < 2 || mp_read_cstr(r, facility, cap) != 0 || mp_read_cstr(r, id, idcap) != 0)
        return -1;
    return skip_rest(r, n, 2);
}

int nas_read_strip_move(mp_reader *r, char *facility, size_t cap, char *id, size_t idcap, nas_strip_pos *pos)
{
    uint32_t n;
    if (mp_read_array(r, &n) != 0 || n < 3 || mp_read_cstr(r, facility, cap) != 0 ||
        mp_read_cstr(r, id, idcap) != 0 || nas_read_strip_pos(r, pos) != 0)
        return -1;
    return skip_rest(r, n, 3);
}

/* ---- printed strips --------------------------------------------------------------- */

static void four(char *out, size_t cap, int v)
{
    char d[5];
    int i;
    if (v < 0)
        v = 0;
    for (i = 3; i >= 0; i--) {
        d[i] = (char)('0' + v % 10);
        v /= 10;
    }
    d[4] = '\0';
    copy_str(out, cap, d);
}

static void octal4(char out[5], uint16_t code)
{
    out[0] = (char)('0' + ((code >> 9) & 7));
    out[1] = (char)('0' + ((code >> 6) & 7));
    out[2] = (char)('0' + ((code >> 3) & 7));
    out[3] = (char)('0' + (code & 7));
    out[4] = '\0';
}

/* "a b" into out (cut to fit). */
static void join2(char *out, size_t cap, const char *a, const char *b)
{
    size_t n;
    copy_str(out, cap, a);
    n = strlen(out);
    if (b != NULL && b[0] && n + 1u < cap) {
        if (n > 0)
            out[n++] = ' ';
        copy_str(out + n, cap - n, b);
    }
}

void nas_strip_fields(int type, const nas_strip_plan *p, nas_strip_item *out)
{
    uint32_t i;
    out->nfields = NAS_STRIP_BOXES;
    for (i = 0; i < NAS_STRIP_BOXES; i++)
        out->field[i][0] = '\0';
    copy_str(out->field[0], sizeof out->field[0], p->callsign);
    copy_str(out->field[2], sizeof out->field[2], p->equipment);
    copy_str(out->field[3], sizeof out->field[3], p->cid);
    if (p->has_beacon)
        octal4(out->field[4], p->beacon);
    copy_str(out->field[6], sizeof out->field[6], p->altitude);
    if (type == NAS_STRIP_ARRIVAL) {
        copy_str(out->field[5], sizeof out->field[5], p->dep);
        join2(out->field[8], sizeof out->field[8], p->dest, p->remarks);
    } else {
        out->field[5][0] = 'P';
        four(out->field[5] + 1, sizeof out->field[5] - 1u, p->etd);
        copy_str(out->field[7], sizeof out->field[7], p->dep);
        join2(out->field[8], sizeof out->field[8], p->route, p->dest);
        copy_str(out->field[9], sizeof out->field[9], p->remarks);
    }
}

/* ---- clearances -------------------------------------------------------------------- */

int nas_read_clearance(mp_reader *r, nas_clearance *out, slice *raw)
{
    size_t start = r->off;
    uint32_t n, i;
    memset(out, 0, sizeof *out);
    if (mp_read_array(r, &n) != 0 || n < NAS_CLR_FIELDS)
        return -1;
    for (i = 0; i < NAS_CLR_FIELDS; i++) {
        int nil = mp_read_nil_opt(r);
        if (nil < 0)
            return -1;
        if (nil == 1)
            continue;
        if (mp_read_cstr(r, out->f[i], sizeof out->f[i]) != 0)
            return -1;
        out->has[i] = 1;
    }
    if (skip_rest(r, n, NAS_CLR_FIELDS) != 0 || r->off - start > 2048u)
        return -1;
    *raw = slice_make((const char *)r->p + start, r->off - start);
    return 0;
}

/* Append " text" (printable ASCII only, upper case kept as typed). */
static void add(char *out, size_t cap, const char *a, const char *b)
{
    size_t n = strlen(out);
    const char *parts[2];
    int k;
    parts[0] = a;
    parts[1] = b;
    for (k = 0; k < 2; k++) {
        const char *s = parts[k];
        if (s == NULL || s[0] == '\0')
            continue;
        if (n > 0 && n + 1u < cap)
            out[n++] = ' ';
        for (; *s && n + 1u < cap; s++)
            out[n++] = (*s >= 0x20 && *s < 0x7F) ? *s : ' ';
        out[n] = '\0';
    }
}

void nas_pdc_text(char *out, size_t cap, const char *callsign, const char *dep, const char *dest, const char *route,
                  int has_beacon, uint16_t beacon, const nas_clearance *c)
{
    char via[160], code[5];
    if (cap == 0)
        return;
    out[0] = '\0';
    add(out, cap, "PDC", callsign);
    add(out, cap, "CLRD TO", dest);
    add(out, cap, "OFF", dep);
    if (c->has[NAS_CLR_SID] && c->f[NAS_CLR_SID][0]) {
        copy_str(via, sizeof via, c->f[NAS_CLR_SID]);
        if (c->has[NAS_CLR_TRANSITION] && c->f[NAS_CLR_TRANSITION][0]) {
            size_t n = strlen(via);
            if (n + 1u < sizeof via) {
                via[n] = '.';
                copy_str(via + n + 1, sizeof via - n - 1u, c->f[NAS_CLR_TRANSITION]);
            }
        }
        add(out, cap, "VIA", via);
        add(out, cap, "THEN AS FILED", NULL);
    } else {
        add(out, cap, "VIA", route && route[0] ? route : "AS FILED");
    }
    if (c->has[NAS_CLR_CLIMBOUT])
        add(out, cap, c->f[NAS_CLR_CLIMBOUT], NULL);
    if (c->has[NAS_CLR_CLIMBVIA])
        add(out, cap, c->f[NAS_CLR_CLIMBVIA], NULL);
    if (c->has[NAS_CLR_INITIAL_ALT] && c->f[NAS_CLR_INITIAL_ALT][0])
        add(out, cap, "MAINT", c->f[NAS_CLR_INITIAL_ALT]);
    if (c->has[NAS_CLR_EXPECT] && c->f[NAS_CLR_EXPECT][0])
        add(out, cap, "EXP", c->f[NAS_CLR_EXPECT]);
    if (c->has[NAS_CLR_DEP_FREQ] && c->f[NAS_CLR_DEP_FREQ][0])
        add(out, cap, "DEP FREQ", c->f[NAS_CLR_DEP_FREQ]);
    if (has_beacon) {
        octal4(code, beacon);
        add(out, cap, "SQUAWK", code);
    }
    if (c->has[NAS_CLR_CONTACT])
        add(out, cap, c->f[NAS_CLR_CONTACT], NULL);
    if (c->has[NAS_CLR_LOCAL])
        add(out, cap, c->f[NAS_CLR_LOCAL], NULL);
}

int nas_read_hold(mp_reader *r, slice *raw)
{
    size_t start = r->off;
    mp_reader c = *r;
    uint32_t n, i;
    if (mp_read_array(&c, &n) != 0 || n < 6)
        return -1;
    for (i = 0; i < n; i++)
        if (mp_skip(&c) != 0)
            return -1;
    if (c.off - start > NAS_HOLD_MAX)
        return -1;
    *r = c;
    *raw = slice_make((const char *)r->p + start, r->off - start);
    return 0;
}

int nas_read_geo(mp_reader *r, double *lat, double *lon)
{
    uint32_t n;
    if (mp_read_array(r, &n) != 0 || n < 2 || mp_read_f64(r, lat) != 0 || mp_read_f64(r, lon) != 0 ||
        skip_rest(r, n, 2) != 0)
        return -1;
    if (!(*lat >= -90.0 && *lat <= 90.0 && *lon >= -180.0 && *lon <= 180.0))
        return -1;
    return 0;
}

void nas_frd_text(char *out, size_t cap, const char *fix, double flat, double flon, double lat, double lon, double var)
{
    const double pi = 3.14159265358979323846;
    double dlat = (lat - flat) * 60.0, dlon = lon - flon, d, brg;
    int ib, id;
    char num[8];
    if (dlon > 180.0)
        dlon -= 360.0;
    else if (dlon < -180.0)
        dlon += 360.0;
    dlon *= 60.0 * cos((lat + flat) * 0.5 * (pi / 180.0));
    d = sqrt(dlat * dlat + dlon * dlon);
    brg = fmod(atan2(dlon, dlat) * (180.0 / pi) - var, 360.0);
    if (brg < 0.0)
        brg += 360.0;
    ib = (int)floor(brg + 0.5) % 360;
    if (ib == 0)
        ib = 360;
    id = (int)floor(d + 0.5);
    if (id > 999)
        id = 999;
    copy_str(out, cap, fix);
    num[0] = (char)('0' + ib / 100);
    num[1] = (char)('0' + ib / 10 % 10);
    num[2] = (char)('0' + ib % 10);
    num[3] = (char)('0' + id / 100);
    num[4] = (char)('0' + id / 10 % 10);
    num[5] = (char)('0' + id % 10);
    num[6] = '\0';
    {
        size_t n = strlen(out);
        if (n < cap)
            copy_str(out + n, cap - n, num);
    }
}

/* ---- what prints, and when ----------------------------------------------------------- */

int nas_strip_print_due(const nas_strip_flight *f)
{
    if (!f->atct)
        return NAS_STRIP_PRINT_NONE;
    if (f->departs_here && !f->airborne && f->plan_rev > f->dep_rev)
        return NAS_STRIP_PRINT_DEP;
    if (f->arrivals && f->arrives_here && f->airborne && !f->arr_printed && f->eta_min >= 0.0 &&
        f->eta_min < (double)NAS_STRIP_ARR_MIN)
        return NAS_STRIP_PRINT_ARR;
    return NAS_STRIP_PRINT_NONE;
}

int nas_strip_closed(uint32_t left_ms, uint32_t now_ms) { return now_ms - left_ms >= NAS_STRIP_CLOSE_MS; }

static int is_sid(const nas_tdls_trans *t, size_t n, const char *w, size_t len)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (t[i].sid != NULL && strlen(t[i].sid) == len && memcmp(t[i].sid, w, len) == 0)
            return 1;
    return 0;
}

int nas_tdls_pick(const nas_tdls_trans *t, size_t n, const char *route, const char *def_id)
{
    const char *p = route ? route : "";
    size_t i;
    while (*p) {
        const char *w;
        size_t len, cut;
        while (*p == ' ' || *p == '.')
            p++;
        w = p;
        while (*p && *p != ' ' && *p != '.')
            p++;
        len = (size_t)(p - w);
        for (cut = 0; cut < len && w[cut] != '/'; cut++)
            ;
        if (cut == 0 || (cut == 3 && memcmp(w, "DCT", 3) == 0) || is_sid(t, n, w, cut))
            continue;
        for (i = 0; i < n; i++)
            if (t[i].first_point != NULL && strlen(t[i].first_point) == cut &&
                memcmp(t[i].first_point, w, cut) == 0)
                return (int)i;
        break; /* only the first waypoint selects */
    }
    for (i = 0; def_id != NULL && i < n; i++)
        if (t[i].id != NULL && strcmp(t[i].id, def_id) == 0)
            return (int)i;
    return -1;
}

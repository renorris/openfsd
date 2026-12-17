/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Tower display records and the values derived for them (tower.h). */
#include "nas/tower.h"

#include <math.h>
#include <string.h>

static const char *const VOICES[] = {"Unknown", "Full", "ReceiveOnly", "TextOnly"};
static const char *const STATUS[] = {"Unassociated", "Associated", "ManuallyTagged", "Coasting",
                                     "CoastingVisible", "Dropped", "Suspended"};

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static void put_enum(buf *b, int enc, const char *const *names, size_t n, int v)
{
    if (enc == NAS_ENC_UDP || v < 0 || (size_t)v >= n)
        mp_int(b, v);
    else
        mp_str(b, names[v]);
}

static void put_geo(buf *b, double lat, double lon)
{
    mp_array(b, 2);
    mp_f64(b, lat);
    mp_f64(b, lon);
}

static void put_opt_f64(buf *b, int has, double v)
{
    if (has)
        mp_f64(b, v);
    else
        mp_nil(b);
}

static void put_opt_int(buf *b, int has, int v)
{
    if (has)
        mp_int(b, v);
    else
        mp_nil(b);
}

static const char *str_or(const char *s) { return s ? s : ""; }

/* ---- records ---------------------------------------------------------------------- */

static void put_track_tail(buf *b, const nas_asdex_track *t, int enc);

void nas_put_asdex_target(buf *b, const nas_asdex_target *t)
{
    size_t i;
    mp_array(b, 7);
    mp_str(b, t->aircraft_id);
    put_geo(b, t->lat, t->lon);
    mp_array(b, (uint32_t)t->nhist);
    for (i = 0; i < t->nhist; i++)
        put_geo(b, t->hist[i].lat, t->hist[i].lon);
    mp_f64(b, t->hdg);
    put_opt_f64(b, t->has_trk, t->trk);
    mp_int(b, t->gs);
    mp_bool(b, t->inhibited);
}

void nas_put_asdex_track(buf *b, const nas_asdex_track *t, int enc)
{
    mp_array(b, 18);
    mp_str(b, t->id);
    mp_str(b, t->aircraft_id);
    put_track_tail(b, t, enc);
}

void nas_put_said_target(buf *b, const nas_asdex_target *t)
{
    size_t i;
    mp_array(b, 6);
    mp_str(b, t->aircraft_id);
    put_geo(b, t->lat, t->lon);
    mp_array(b, (uint32_t)t->nhist);
    for (i = 0; i < t->nhist; i++)
        put_geo(b, t->hist[i].lat, t->hist[i].lon);
    mp_f64(b, t->hdg);
    put_opt_f64(b, t->has_trk, t->trk);
    mp_int(b, t->gs);
}

/* The track fields after the aircraft id, shared by both forms. */
static void put_track_tail(buf *b, const nas_asdex_track *t, int enc)
{
    put_enum(b, enc, VOICES, COUNT(VOICES), t->voice);
    put_enum(b, enc, STATUS, COUNT(STATUS), t->status);
    if (t->has_loc)
        put_geo(b, t->lat, t->lon);
    else
        mp_nil(b);
    mp_f64(b, t->hdg);
    put_opt_f64(b, t->has_alt, t->alt_ft);
    mp_int(b, t->gs);
    put_opt_int(b, t->has_beacon, t->beacon);
    mp_bool(b, t->dup_beacon);
    mp_str(b, str_or(t->callsign));
    mp_str(b, str_or(t->category));
    mp_str(b, str_or(t->type));
    mp_str(b, str_or(t->fix));
    mp_str(b, str_or(t->sp1));
    mp_str(b, str_or(t->sp2));
    mp_str(b, t->coast_id);
    if (t->has_timeout)
        mp_timestamp(b, t->timeout_s > 0 ? t->timeout_s : 0, 0);
    else
        mp_nil(b);
}

void nas_put_said_track(buf *b, const nas_asdex_track *t, int has_fp, int enc)
{
    mp_array(b, 19);
    mp_str(b, t->id);
    mp_str(b, t->aircraft_id);
    mp_bool(b, has_fp);
    put_track_tail(b, t, enc);
}

void nas_put_cab_aircraft(buf *b, const nas_cab_aircraft *c, int enc)
{
    mp_array(b, 9);
    mp_str(b, c->aircraft_id);
    put_enum(b, enc, VOICES, COUNT(VOICES), c->voice);
    mp_str(b, str_or(c->type));
    mp_bool(b, c->heavy);
    put_geo(b, c->lat, c->lon);
    mp_f64(b, c->hdg);
    put_opt_f64(b, c->has_trk, c->trk);
    mp_f64(b, c->alt_ft);
    mp_f64(b, c->agl_ft);
}

void nas_put_ground_target(buf *b, const nas_ground_target *g, int enc)
{
    mp_array(b, 10);
    mp_str(b, g->aircraft_id);
    put_enum(b, enc, VOICES, COUNT(VOICES), g->voice);
    mp_str(b, str_or(g->type));
    mp_bool(b, g->heavy);
    put_geo(b, g->lat, g->lon);
    mp_f64(b, g->hdg);
    put_opt_f64(b, g->has_trk, g->trk);
    put_opt_int(b, g->has_reported, g->reported);
    put_opt_int(b, g->has_assigned, g->assigned);
    mp_str(b, g->dest);
}

void nas_put_asdex_safety_default(buf *b)
{
    mp_array(b, 3);
    mp_array(b, 0);
    mp_str(b, "limited");
    mp_array(b, 0);
}

void nas_put_asdex_preset(buf *b, int id, const char *data_id, const char *name, int active)
{
    mp_array(b, 4);
    mp_int(b, id);
    mp_str(b, str_or(data_id));
    mp_str(b, str_or(name));
    mp_bool(b, active);
}

void nas_put_asdex_temp(buf *b, const char *id, int has_preset, int preset, const void *rest, size_t n)
{
    mp_array(b, 7);
    mp_str(b, id);
    put_opt_int(b, has_preset, preset);
    buf_put(b, rest, n);
}

/* ---- from the client -------------------------------------------------------------- */

static int read_opt_cstr(mp_reader *r, char *out, size_t cap)
{
    /* nil is "" (mp_read_cstr takes it) */
    return mp_read_cstr(r, out, cap);
}

static int skip_rest(mp_reader *r, uint32_t n, uint32_t used)
{
    for (; used < n; used++)
        if (mp_skip(r) != 0)
            return -1;
    return 0;
}

int nas_read_asdex_edit(mp_reader *r, nas_asdex_edit *out)
{
    uint32_t n;
    memset(out, 0, sizeof *out);
    if (mp_read_array(r, &n) != 0 || n < 9)
        return -1;
    if (read_opt_cstr(r, out->facility, sizeof out->facility) != 0 ||
        read_opt_cstr(r, out->track_id, sizeof out->track_id) != 0 ||
        read_opt_cstr(r, out->callsign, sizeof out->callsign) != 0 ||
        read_opt_cstr(r, out->beacon, sizeof out->beacon) != 0 ||
        read_opt_cstr(r, out->category, sizeof out->category) != 0 ||
        read_opt_cstr(r, out->type, sizeof out->type) != 0 || read_opt_cstr(r, out->fix, sizeof out->fix) != 0 ||
        read_opt_cstr(r, out->sp1, sizeof out->sp1) != 0 || read_opt_cstr(r, out->sp2, sizeof out->sp2) != 0)
        return -1;
    return skip_rest(r, n, 9);
}

static int is_upper_digit(char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }

static int all_upper_digit(const char *s, size_t min, size_t max)
{
    size_t n = strlen(s), i;
    if (n < min || n > max)
        return 0;
    for (i = 0; i < n; i++)
        if (!is_upper_digit(s[i]))
            return 0;
    return 1;
}

int nas_asdex_edit_valid(const nas_asdex_edit *e)
{
    size_t n = strlen(e->beacon), i;
    if (n > 4)
        return -1;
    for (i = 0; i < n; i++)
        if (e->beacon[i] < '0' || e->beacon[i] > '7')
            return -1;
    if (e->category[0] && !(e->category[0] >= 'A' && e->category[0] <= 'Z' && e->category[1] == '\0'))
        return -1;
    if (!all_upper_digit(e->type, 0, 4))
        return -1;
    if (e->fix[0] && !all_upper_digit(e->fix, 3, 3))
        return -1;
    if (!all_upper_digit(e->sp1, 0, NAS_ASDEX_TEXT_MAX) || !all_upper_digit(e->sp2, 0, NAS_ASDEX_TEXT_MAX))
        return -1;
    return 0;
}

int nas_read_asdex_temp(mp_reader *r, nas_asdex_temp_in *out)
{
    uint32_t n, i;
    size_t start;
    int nil;
    memset(out, 0, sizeof *out);
    if (mp_read_array(r, &n) != 0 || n < 7 || mp_read_cstr(r, out->id, sizeof out->id) != 0 || out->id[0] == '\0')
        return -1;
    nil = mp_read_nil_opt(r);
    if (nil < 0)
        return -1;
    if (nil == 0) {
        int64_t v;
        if (mp_read_int(r, -1000000, 1000000, &v) != 0)
            return -1;
        out->has_preset = 1;
        out->preset = (int)v;
    }
    start = r->off;
    for (i = 2; i < 7; i++)
        if (mp_skip(r) != 0)
            return -1;
    if (r->off - start > NAS_ASDEX_TEMP_MAX)
        return -1;
    out->rest = slice_make((const char *)r->p + start, r->off - start);
    return skip_rest(r, n, 7);
}

int nas_read_asdex_preset(mp_reader *r, nas_asdex_preset *out)
{
    uint32_t n;
    int64_t id;
    memset(out, 0, sizeof *out);
    if (mp_read_array(r, &n) != 0 || n < 4 || mp_read_int(r, -1000000, 1000000, &id) != 0 ||
        mp_read_cstr(r, out->data_id, sizeof out->data_id) != 0 || mp_read_cstr(r, out->name, sizeof out->name) != 0 ||
        mp_read_bool(r, &out->active) != 0)
        return -1;
    out->id = (int)id;
    return skip_rest(r, n, 4);
}

int nas_read_asdex_safety(mp_reader *r, slice *raw)
{
    size_t start = r->off;
    uint32_t n, i;
    mp_reader c = *r;
    if (mp_read_array(&c, &n) != 0 || n < 3 || mp_peek(&c) != MP_T_ARRAY)
        return -1;
    for (i = 0; i < n; i++)
        if (mp_skip(&c) != 0)
            return -1;
    if (c.off - start > NAS_ASDEX_SAFETY_MAX)
        return -1;
    *r = c;
    *raw = slice_make((const char *)r->p + start, r->off - start);
    return 0;
}

/* ---- shared state ---------------------------------------------------------------- */

void nas_tower_annot_init(nas_tower_annot *a)
{
    memset(a, 0, sizeof *a);
    a->beacon = -1;
}

int nas_tower_annot_empty(const nas_tower_annot *a)
{
    return !a->tagged && !a->terminated && !a->suspended && !a->blanked && !a->inhibited && !a->ov_beacon &&
           !a->ov_cat && !a->ov_type && !a->ov_fix;
}

void nas_put_tower_annot(buf *b, const nas_tower_annot *a)
{
    mp_array(b, 8);
    mp_int(b, (a->tagged ? 1 : 0) | (a->terminated ? 2 : 0) | (a->suspended ? 4 : 0) | (a->blanked ? 8 : 0) |
                  (a->inhibited ? 16 : 0));
    mp_str(b, a->coast_id);
    mp_int(b, (a->ov_beacon ? 1 : 0) | (a->ov_cat ? 2 : 0) | (a->ov_type ? 4 : 0) | (a->ov_fix ? 8 : 0));
    mp_int(b, a->beacon);
    mp_str(b, a->cat);
    mp_str(b, a->type);
    mp_str(b, a->fix);
    mp_uint(b, a->suspended_ms);
}

int nas_read_tower_annot(slice v, nas_tower_annot *a)
{
    mp_reader r;
    uint32_t n;
    int64_t fl, ov, bc;
    nas_tower_annot_init(a);
    mp_reader_init(&r, (const uint8_t *)v.p, v.n);
    if (mp_read_array(&r, &n) != 0 || n < 7 || mp_read_int(&r, 0, 255, &fl) != 0 ||
        mp_read_cstr(&r, a->coast_id, sizeof a->coast_id) != 0 || mp_read_int(&r, 0, 255, &ov) != 0 ||
        mp_read_int(&r, -1, 7777, &bc) != 0 || mp_read_cstr(&r, a->cat, sizeof a->cat) != 0 ||
        mp_read_cstr(&r, a->type, sizeof a->type) != 0 || mp_read_cstr(&r, a->fix, sizeof a->fix) != 0) {
        nas_tower_annot_init(a);
        return -1;
    }
    a->tagged = (fl & 1) != 0;
    a->terminated = (fl & 2) != 0;
    a->suspended = (fl & 4) != 0;
    a->blanked = (fl & 8) != 0;
    a->inhibited = (fl & 16) != 0;
    a->ov_beacon = (ov & 1) != 0;
    a->ov_cat = (ov & 2) != 0;
    a->ov_type = (ov & 4) != 0;
    a->ov_fix = (ov & 8) != 0;
    a->beacon = (int)bc;
    if (n >= 8) {
        uint64_t u;
        if (mp_read_u64(&r, &u) == 0 && u <= 0xffffffffu)
            a->suspended_ms = (uint32_t)u;
    }
    return 0;
}

/* ---- derived values --------------------------------------------------------------- */

void nas_asdex_category(int cwt, const nas_actype *t, const char *wake, const char *type, int vfr, char out[2])
{
    char w = wake && wake[0] ? wake[0] : '\0';
    int heavy, super, b757, tcas;
    out[0] = out[1] = '\0';
    if (t != NULL && t->wtc)
        w = t->wtc;
    if (cwt) {
        if (t != NULL && t->cwt) {
            out[0] = t->cwt;
            return;
        }
        /* the type is not in the CWT data: its wake class */
        switch (w) {
        case 'J': out[0] = 'A'; return;
        case 'H': out[0] = 'D'; return;
        case 'M': out[0] = 'F'; return;
        case 'L': out[0] = 'I'; return;
        default: return;
        }
    }
    super = w == 'J' || (t != NULL && t->weight == 'J');
    heavy = w == 'H' || (t != NULL && t->weight == 'H');
    b757 = (t != NULL && t->cwt == 'E') || (type != NULL && (strcmp(type, "B752") == 0 || strcmp(type, "B753") == 0));
    /* every non-piston aircraft has TCAS; an unknown type below medium is taken as piston */
    tcas = t != NULL && t->engine ? t->engine != 'P' : (w == 'M' || heavy || super);
    if (super)
        out[0] = 'J';
    else if (vfr)
        out[0] = heavy ? 'W' : 'V';
    else if (heavy)
        out[0] = 'B';
    else if (b757)
        out[0] = 'L';
    else if (tcas)
        out[0] = 'T';
}

int nas_wake_heavy(const char *wake) { return wake != NULL && (wake[0] == 'H' || wake[0] == 'J'); }

static int is_sep(char c) { return c == ' ' || c == '.' || c == '/' || c == '\t'; }

/* Three characters, upper case: the first three, or (tail) the last. */
static void put3(char out[4], const char *s, int tail)
{
    size_t n = strlen(s), i;
    if (n > 3) {
        if (tail)
            s += n - 3;
        n = 3;
    }
    for (i = 0; i < n; i++)
        out[i] = s[i] >= 'a' && s[i] <= 'z' ? (char)(s[i] - 32) : s[i];
    out[n] = '\0';
}

/* Does the route contain pattern at p (whole elements; '#' any digit)? */
static int pattern_at(const char *p, const char *pattern)
{
    size_t i;
    for (i = 0; pattern[i]; i++) {
        char c = p[i] >= 'a' && p[i] <= 'z' ? (char)(p[i] - 32) : p[i];
        char q = pattern[i] >= 'a' && pattern[i] <= 'z' ? (char)(pattern[i] - 32) : pattern[i];
        if (c == '\0')
            return 0;
        if (q == '#' ? !(c >= '0' && c <= '9') : (is_sep(q) ? !is_sep(c) : c != q))
            return 0;
    }
    return p[i] == '\0' || is_sep(p[i]);
}

void nas_asdex_fix(const nas_artcc *a, int fac, int said, const char *route, const char *dest_faa, int dest_fix,
                   char out[4])
{
    size_t i;
    out[0] = '\0';
    for (i = 0; a != NULL && route != NULL && i < a->nfixr; i++) {
        const nas_fix_rule *f = &a->fixr[i];
        const char *p = route;
        if (f->fac != fac || f->said != said)
            continue;
        while (*p) {
            while (*p && is_sep(*p))
                p++;
            if (*p && pattern_at(p, f->pattern)) {
                put3(out, f->fix, 0);
                return;
            }
            while (*p && !is_sep(*p))
                p++;
        }
    }
    if (dest_fix && dest_faa != NULL && strlen(dest_faa) == 3)
        put3(out, dest_faa, 0);
}

double nas_dist_nm(double lat1, double lon1, double lat2, double lon2)
{
    double dlat = (lat2 - lat1) * 60.0;
    double dlon = (lon2 - lon1);
    double c = cos((lat1 + lat2) * 0.5 * (3.14159265358979323846 / 180.0));
    if (dlon > 180.0)
        dlon -= 360.0;
    else if (dlon < -180.0)
        dlon += 360.0;
    dlon *= 60.0 * c;
    return sqrt(dlat * dlat + dlon * dlon);
}

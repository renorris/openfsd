/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "nas/dto.h"
#include "nas/nasrec.h"

#include "nas/eram.h"

#include <string.h>

/* ---- topics ---------------------------------------------------------------- */

static int read_cstr_opt(mp_reader *r, char *out, size_t cap, int *present)
{
    int k = mp_read_nil_opt(r);
    if (k < 0)
        return -1;
    if (present)
        *present = k == 0;
    if (k == 1) {
        out[0] = '\0';
        return 0;
    }
    return mp_read_cstr(r, out, cap);
}

int nas_topic_read(mp_reader *r, nas_topic *t)
{
    size_t start = r->off;
    uint32_t n, i;
    int k;
    memset(t, 0, sizeof *t);
    if (mp_read_array(r, &n) != 0 || n < 2)
        return -1;
    /* The category travels as its member name; a number is accepted too. */
    if (mp_peek(r) == MP_T_INT) {
        int64_t v;
        if (mp_read_int(r, 0, 1000, &v) != 0)
            return -1;
        (void)nas_dec(t->category, sizeof t->category, v, 0);
    } else if (mp_read_cstr(r, t->category, sizeof t->category) != 0) {
        return -1;
    }
    if (read_cstr_opt(r, t->facility, sizeof t->facility, NULL) != 0)
        return -1;
    if (n > 2) {
        k = mp_read_nil_opt(r);
        if (k < 0 || (k == 0 && mp_read_i64(r, &t->subset) != 0))
            return -1;
        t->has_subset = k == 0;
    }
    if (n > 3 && read_cstr_opt(r, t->sector, sizeof t->sector, &t->has_sector) != 0)
        return -1;
    for (i = 4; i < n; i++)
        if (mp_skip(r) != 0)
            return -1;
    if (r->err || r->off - start > sizeof t->raw)
        return -1;
    memcpy(t->raw, r->p + start, r->off - start);
    t->raw_len = r->off - start;
    return 0;
}

void nas_topic_put(buf *b, const nas_topic *t) { buf_put(b, t->raw, t->raw_len); }

int nas_topic_eq(const nas_topic *a, const nas_topic *b)
{
    return a->raw_len == b->raw_len && memcmp(a->raw, b->raw, a->raw_len) == 0;
}

/* ---- records from the client ---------------------------------------------------- */

static int skip_rest(mp_reader *r, uint32_t n, uint32_t done)
{
    for (; done < n; done++)
        if (mp_skip(r) != 0)
            return -1;
    return 0;
}

int nas_read_start(mp_reader *r, nas_start_dto *o)
{
    uint32_t n;
    char tmp[64];
    memset(o, 0, sizeof *o);
    if (mp_read_array(r, &n) != 0 || n < 5)
        return -1;
    if (read_cstr_opt(r, o->artcc, sizeof o->artcc, NULL) != 0 ||
        read_cstr_opt(r, o->facility, sizeof o->facility, NULL) != 0 ||
        read_cstr_opt(r, o->position, sizeof o->position, NULL) != 0 ||
        read_cstr_opt(r, o->role, sizeof o->role, NULL) != 0 || read_cstr_opt(r, o->rating, sizeof o->rating, NULL) != 0)
        return -1;
    if (n > 5 && read_cstr_opt(r, o->client_name, sizeof o->client_name, NULL) != 0)
        return -1;
    if (n > 6 && read_cstr_opt(r, o->client_version, sizeof o->client_version, NULL) != 0)
        return -1;
    if (n > 7 && read_cstr_opt(r, o->real_name, sizeof o->real_name, NULL) != 0)
        return -1;
    if (n > 8 && read_cstr_opt(r, o->info, sizeof o->info, NULL) != 0)
        return -1;
    if (n > 9 && read_cstr_opt(r, tmp, sizeof tmp, NULL) != 0) /* system id: not used */
        return -1;
    if (n > 10 && read_cstr_opt(r, tmp, sizeof tmp, NULL) != 0) /* ERAM position type */
        return -1;
    if (n > 11) {
        if (mp_read_nil_opt(r) == 0 && mp_read_bool(r, &o->pseudo) != 0)
            return -1;
    }
    return skip_rest(r, n, 12);
}

static int read_int_opt(mp_reader *r, int64_t *out)
{
    int k = mp_read_nil_opt(r);
    *out = 0;
    if (k < 0)
        return -1;
    return k == 1 ? 0 : mp_read_int(r, -2147483647LL, 2147483647LL, out);
}

int nas_read_fp_edit(mp_reader *r, nas_fp_edit *o)
{
    uint32_t n;
    int k;
    memset(o, 0, sizeof *o);
    if (mp_read_array(r, &n) != 0 || n < 16)
        return -1;
    if (read_cstr_opt(r, o->aircraft_id, sizeof o->aircraft_id, NULL) != 0)
        return -1;
    k = mp_read_nil_opt(r);
    if (k < 0)
        return -1;
    if (k == 0) {
        int64_t v;
        if (mp_read_i64(r, &v) != 0 || nas_code_from_decimal(v, &o->beacon) != 0)
            return -1;
        o->has_beacon = 1;
    }
    if (read_cstr_opt(r, o->equipment, sizeof o->equipment, NULL) != 0 || read_int_opt(r, &o->speed) != 0 ||
        read_cstr_opt(r, o->altitude, sizeof o->altitude, NULL) != 0 ||
        read_cstr_opt(r, o->dep, sizeof o->dep, NULL) != 0 || read_cstr_opt(r, o->dest, sizeof o->dest, NULL) != 0 ||
        read_cstr_opt(r, o->alternate, sizeof o->alternate, NULL) != 0 ||
        read_cstr_opt(r, o->route, sizeof o->route, NULL) != 0 ||
        read_cstr_opt(r, o->remarks, sizeof o->remarks, NULL) != 0 || read_int_opt(r, &o->etd) != 0 ||
        read_int_opt(r, &o->atd) != 0 || read_int_opt(r, &o->hrs) != 0 || read_int_opt(r, &o->mins) != 0 ||
        read_int_opt(r, &o->fuel_hrs) != 0 || read_int_opt(r, &o->fuel_mins) != 0)
        return -1;
    if (n > 16 && read_cstr_opt(r, o->faa_suffix, sizeof o->faa_suffix, NULL) != 0)
        return -1;
    return skip_rest(r, n, 17);
}

static int read_hz_list(mp_reader *r, uint32_t *out, size_t *nout)
{
    uint32_t n, i;
    *nout = 0;
    if (mp_read_nil_opt(r) == 1)
        return 0;
    if (mp_read_array(r, &n) != 0)
        return -1;
    for (i = 0; i < n; i++) {
        int64_t v;
        if (mp_read_int(r, 0, 4000000000LL, &v) != 0)
            return -1;
        if (*nout < NAS_MAX_FREQS && v > 0)
            out[(*nout)++] = (uint32_t)v;
    }
    return 0;
}

int nas_read_freqs(mp_reader *r, uint32_t *tx, size_t *ntx, uint32_t *rx, size_t *nrx)
{
    uint32_t n;
    if (mp_read_array(r, &n) != 0 || n < 2)
        return -1;
    if (read_hz_list(r, tx, ntx) != 0 || read_hz_list(r, rx, nrx) != 0)
        return -1;
    return skip_rest(r, n, 2);
}

static const char *const RATINGS[] = {NULL,          "Observer",    "Student1",    "Student2",    "Student3",
                                      "Controller1", "Controller2", "Controller3", "Instructor1", "Instructor2",
                                      "Instructor3", "Supervisor",  "Administrator"};

int nas_rating_of(const char *name)
{
    int i;
    for (i = 1; i <= 12; i++)
        if (strcmp(name, RATINGS[i]) == 0)
            return i;
    return 0;
}

const char *nas_rating_name(int rating) { return rating >= 1 && rating <= 12 ? RATINGS[rating] : "Observer"; }

/* ---- records to the client --------------------------------------------------- */

static void str_or_nil(buf *b, const char *s)
{
    if (s == NULL)
        mp_nil(b);
    else
        mp_str(b, s);
}

void nas_put_open_position(buf *b, const nas_open_pos *p)
{
    mp_array(b, 19);
    mp_str(b, p->id);
    mp_str(b, p->callsign);
    if (p->freq_hz)
        mp_uint(b, p->freq_hz);
    else
        mp_nil(b);
    mp_bool(b, p->active);
    mp_bool(b, p->primary);
    str_or_nil(b, p->facility_id);
    str_or_nil(b, p->radar_facility_id);
    mp_nil(b); /* CAATS ACC */
    str_or_nil(b, p->facility_name);
    mp_str(b, p->type ? p->type : "Other");
    mp_str(b, p->role ? p->role : "Controller");
    mp_str(b, p->name ? p->name : p->callsign);
    if (p->has_subset)
        mp_int(b, p->subset);
    else
        mp_nil(b);
    str_or_nil(b, p->sector_id);
    str_or_nil(b, p->radio_name);
    mp_str(b, p->real_name ? p->real_name : "");
    str_or_nil(b, p->handoff);
    /* the valid handoff strings: never nil */
    if (p->valid != NULL) {
        size_t i;
        mp_array(b, (uint32_t)p->nvalid);
        for (i = 0; i < p->nvalid; i++)
            mp_str(b, p->valid[i]);
    } else if (p->handoff) {
        mp_array(b, 1);
        mp_str(b, p->handoff);
    } else {
        mp_array(b, 0);
    }
    str_or_nil(b, p->position_id);
}

static int dig(char c) { return c >= '0' && c <= '9'; }

static int num_at(const char *s, size_t *i, int *out)
{
    int v = 0, any = 0;
    while (dig(s[*i]) && v < 100000) {
        v = v * 10 + (s[*i] - '0');
        (*i)++;
        any = 1;
    }
    *out = v;
    return any;
}

/* Feet or hundreds: 35000 -> 350, 350 -> 350. */
static int hundreds(int v) { return v >= 1000 ? (v + 50) / 100 : v; }

void nas_alt_parse(const char *s, nas_alt *o)
{
    size_t i = 0;
    int v, w, flight_level = 0;
    memset(o, 0, sizeof *o);
    o->raw = s;
    while (s[i] == ' ')
        i++;
    if (strncmp(s + i, "VFR", 3) == 0 || strncmp(s + i, "OTP", 3) == 0) {
        if (s[i] == 'V')
            o->vfr = 1;
        else
            o->otp = 1;
        i += 3;
        if (s[i] != '/')
            return;
        i++;
    } else if (strncmp(s + i, "ABV", 3) == 0) {
        o->above = 1;
        i += 3;
        while (s[i] == ' ' || s[i] == '/')
            i++;
    }
    if (s[i] == 'F' && s[i + 1] == 'L') {
        i += 2;
        flight_level = 1;
    } else if (s[i] == 'F' || s[i] == 'A') {
        i += 1;
        flight_level = 1; /* F350, A050: hundreds already */
    }
    if (!num_at(s, &i, &v))
        return;
    if (s[i] == 'B') {
        i++;
        if (!num_at(s, &i, &w))
            return;
        o->has_low = o->has_alt = 1;
        o->low = hundreds(v);
        o->alt = hundreds(w);
        return;
    }
    if (s[i] != '\0' && s[i] != ' ')
        return; /* not a number we know: the raw text only */
    o->has_alt = 1;
    o->alt = flight_level ? v : hundreds(v);
}

static void copy_n(char *dst, size_t cap, const char *src, size_t n)
{
    if (n >= cap)
        n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int has_ch(const char *s, char c) { return strchr(s, c) != NULL; }

/* The one-letter FAA suffix an ICAO equipment and surveillance pair comes
 * to (the inverse of the client's suffix table). */
static char suffix_of(const char *equip, const char *surv)
{
    int rvsm = has_ch(equip, 'W'), gnss = has_ch(equip, 'G'), dme = has_ch(equip, 'D');
    int alt = surv[0] != '\0' && strpbrk(surv, "CSEHLP") != NULL;
    int modea = !alt && surv[0] != '\0' && strpbrk(surv, "AIX") != NULL;
    if (rvsm)
        return gnss ? 'L' : 'W';
    if (gnss)
        return alt ? 'G' : modea ? 'S' : 'V';
    if (dme)
        return alt ? 'A' : modea ? 'B' : 'D';
    return alt ? 'U' : modea ? 'T' : 'X';
}

void nas_equip_parse(const char *s, nas_equip *o)
{
    const char *part[4];
    size_t len[4], np = 0, i, n = strlen(s);
    size_t start = 0;
    memset(o, 0, sizeof *o);
    for (i = 0; i <= n && np < 4; i++)
        if (s[i] == '/' || s[i] == '\0') {
            part[np] = s + start;
            len[np] = i - start;
            np++;
            start = i + 1u;
        }
    if (np == 0)
        return;
    if (np >= 2 && len[0] == 1 && len[1] >= 2) {
        /* FAA: W/TYPE[/S] */
        copy_n(o->wake, sizeof o->wake, part[0], 1);
        copy_n(o->type, sizeof o->type, part[1], len[1]);
        if (np >= 3)
            copy_n(o->faa_suffix, sizeof o->faa_suffix, part[2], len[2] > 0 ? 1 : 0);
    } else {
        copy_n(o->type, sizeof o->type, part[0], len[0]);
        if (np >= 2) {
            const char *dash = memchr(part[1], '-', len[1]);
            if (dash != NULL && dash - part[1] <= 1) {
                /* ICAO: TYPE/W-EQUIP/SURV */
                copy_n(o->wake, sizeof o->wake, part[1], (size_t)(dash - part[1]));
                copy_n(o->icao_equipment, sizeof o->icao_equipment, dash + 1, len[1] - (size_t)(dash - part[1]) - 1u);
                if (np >= 3)
                    copy_n(o->icao_surveillance, sizeof o->icao_surveillance, part[2], len[2]);
                o->faa_suffix[0] = suffix_of(o->icao_equipment, o->icao_surveillance);
                o->faa_suffix[1] = '\0';
            } else if (len[1] == 1) {
                copy_n(o->faa_suffix, sizeof o->faa_suffix, part[1], 1); /* TYPE/S */
            }
        }
    }
    o->rvsm = has_ch(o->icao_equipment, 'W') || strcmp(o->faa_suffix, "L") == 0 || strcmp(o->faa_suffix, "W") == 0 ||
              strcmp(o->faa_suffix, "Z") == 0;
}

int nas_code_decimal(uint16_t code)
{
    return (code >> 9 & 7) * 1000 + (code >> 6 & 7) * 100 + (code >> 3 & 7) * 10 + (code & 7);
}

int nas_code_from_decimal(int64_t v, uint16_t *out)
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

static void put_alt(buf *b, const nas_alt *a)
{
    mp_array(b, 6);
    str_or_nil(b, a->raw);
    if (a->has_alt)
        mp_int(b, a->alt);
    else
        mp_nil(b);
    if (a->has_low)
        mp_int(b, a->low);
    else
        mp_nil(b);
    mp_bool(b, a->vfr);
    mp_bool(b, a->otp);
    mp_bool(b, a->above);
}

void nas_put_flight_plan(buf *b, const nas_fp *f)
{
    nas_equip q;
    nas_alt a;
    nas_equip_parse(f->equipment ? f->equipment : "", &q);
    nas_alt_parse(f->altitude ? f->altitude : "", &a);
    mp_array(b, 33);
    mp_str(b, f->aircraft_id);
    mp_str(b, f->cid ? f->cid : "");
    mp_str(b, f->status ? f->status : "Proposed");
    if (f->has_beacon)
        mp_int(b, nas_code_decimal(f->beacon));
    else
        mp_nil(b);
    if (f->assigned_by != NULL) {
        mp_array(b, 3);
        mp_str(b, f->assigned_by->facility ? f->assigned_by->facility : "");
        if (f->assigned_by->has_subset)
            mp_int(b, f->assigned_by->subset);
        else
            mp_nil(b);
        mp_str(b, f->assigned_by->sector ? f->assigned_by->sector : "");
    } else {
        mp_nil(b);
    }
    mp_str(b, f->equipment ? f->equipment : "");
    mp_str(b, q.type);
    mp_str(b, q.wake);
    mp_str(b, q.icao_equipment);
    mp_str(b, q.icao_surveillance);
    mp_str(b, q.faa_suffix);
    mp_bool(b, q.rvsm);
    mp_bool(b, nas_satcom(q.icao_equipment));
    mp_int(b, f->speed);
    mp_str(b, f->altitude ? f->altitude : "");
    put_alt(b, &a);
    mp_str(b, f->dep ? f->dep : "");
    mp_str(b, f->dest ? f->dest : "");
    mp_str(b, f->alternate ? f->alternate : "");
    mp_str_n(b, f->route.p, f->route.n);
    mp_str_n(b, f->remarks.p, f->remarks.n);
    mp_int(b, f->etd);
    mp_int(b, f->atd);
    mp_int(b, f->hrs);
    mp_int(b, f->mins);
    mp_int(b, f->fuel_hrs);
    mp_int(b, f->fuel_mins);
    mp_bool(b, f->tdls_dumped);
    if (f->clearance != NULL && f->clearance_len > 0)
        buf_put(b, f->clearance, f->clearance_len);
    else
        mp_nil(b);
    if (f->hold != NULL && f->hold_len > 0)
        buf_put(b, f->hold, f->hold_len);
    else
        mp_nil(b);
    str_or_nil(b, f->pilot_name);
    str_or_nil(b, f->pilot_id);
    mp_timestamp(b, f->received_s > 0 ? f->received_s : 0, 0);
}

void nas_put_session_info(buf *b, const char *id, const char *artcc, const char *facility, const nas_pos *p,
                          const char *role, const char *callsign, int active)
{
    mp_array(b, 7);
    mp_str(b, id);
    mp_str(b, artcc);
    mp_array(b, 1);
    mp_array(b, 3);
    mp_str(b, facility);
    mp_array(b, 8);
    mp_str(b, p->id);
    mp_str(b, p->name);
    mp_bool(b, p->starred);
    mp_str(b, p->radio_name);
    mp_str(b, p->callsign);
    mp_uint(b, p->freq_hz);
    if (p->has_eram) {
        mp_array(b, 1);
        mp_str(b, p->eram_sector);
    } else {
        mp_nil(b);
    }
    if (p->has_stars) {
        mp_array(b, 3);
        mp_str(b, p->area);
        mp_str(b, p->color_set);
        mp_str(b, p->tcp);
    } else {
        mp_nil(b);
    }
    mp_bool(b, 1);
    mp_str(b, role);
    mp_str(b, callsign);
    mp_bool(b, active);
    mp_bool(b, 0);
}

void nas_put_text_message(buf *b, const char *from, const char *text)
{
    mp_array(b, 2);
    mp_str(b, from);
    mp_str(b, text);
}

void nas_put_radio_message(buf *b, const char *from, const uint32_t *freq_hz, size_t n, const char *text)
{
    size_t i;
    mp_array(b, 3);
    mp_str(b, from);
    mp_array(b, (uint32_t)n);
    for (i = 0; i < n; i++)
        mp_uint(b, freq_hz[i]);
    mp_str(b, text);
}

/* ---- plans ---------------------------------------------------------------------- */

static int put_num(char *out, size_t cap, int64_t v, int width)
{
    return nas_dec(out, cap, v < 0 ? 0 : (long long)v, width);
}

int nas_plan_from_edit(const nas_fp_edit *e, const char *rules, nas_fp_scratch *s, v2_plan *p)
{
    nas_alt a;
    memset(p, 0, sizeof *p);
    if (put_num(s->tas, sizeof s->tas, e->speed, 0) != 0 || put_num(s->etd, sizeof s->etd, e->etd, 4) != 0 ||
        put_num(s->atd, sizeof s->atd, e->atd, 4) != 0 || put_num(s->hrs, sizeof s->hrs, e->hrs, 0) != 0 ||
        put_num(s->mins, sizeof s->mins, e->mins, 0) != 0 || put_num(s->fuel_hrs, sizeof s->fuel_hrs, e->fuel_hrs, 0) != 0 ||
        put_num(s->fuel_mins, sizeof s->fuel_mins, e->fuel_mins, 0) != 0)
        return -1;
    nas_alt_parse(e->altitude, &a);
    p->rules = slice_cstr(a.vfr || a.otp ? "V" : rules && rules[0] && strcmp(rules, "V") != 0 ? rules : "I");
    p->aircraft = slice_cstr(e->equipment);
    p->tas = slice_cstr(s->tas);
    p->dep = slice_cstr(e->dep);
    p->dep_time = slice_cstr(s->etd);
    p->act_dep_time = slice_cstr(s->atd);
    p->alt = slice_cstr(e->altitude);
    p->dest = slice_cstr(e->dest);
    p->hrs_enroute = slice_cstr(s->hrs);
    p->min_enroute = slice_cstr(s->mins);
    p->hrs_fuel = slice_cstr(s->fuel_hrs);
    p->min_fuel = slice_cstr(s->fuel_mins);
    p->alternate = slice_cstr(e->alternate);
    p->remarks = slice_cstr(e->remarks);
    p->route = slice_cstr(e->route);
    return 0;
}

int nas_int_of(slice s)
{
    int v = 0;
    size_t i;
    if (s.n == 0 || s.n > 9)
        return 0;
    for (i = 0; i < s.n; i++) {
        if (!dig(s.p[i]))
            return 0;
        v = v * 10 + (s.p[i] - '0');
    }
    return v;
}

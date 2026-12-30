/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* One way in for airport and scenario files of every format, and the way out
 * in openfsd's own. nread.c and nwrite.c know the members, njson.c the layout. */
#include "sweatbox/native.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/geom.h"
#include "sweatbox/nformat.h"
#include "text/sweatbox.h"

/* ---- telling them apart --------------------------------------------------------- */

/* The value of "format" in the outermost object, also of a file that is broken
 * further on. */
static slice format_member(slice s)
{
    int depth = 0, key = 0, wanted = 0;
    size_t i, from;
    for (i = 0; i < s.n; i++) {
        switch (s.p[i]) {
        case '{':
        case '[':
            depth++;
            key = s.p[i] == '{';
            wanted = 0;
            break;
        case '}':
        case ']': depth--; break;
        case ',':
            key = 1;
            wanted = 0;
            break;
        case ':': key = 0; break;
        case '"':
            for (from = ++i; i < s.n && s.p[i] != '"'; i++)
                if (s.p[i] == '\\')
                    i++;
            if (i >= s.n)
                return slice_make(NULL, 0);
            if (depth == 1 && wanted && !key)
                return slice_make(s.p + from, i - from);
            wanted = depth == 1 && key && slice_eq_cstr(slice_make(s.p + from, i - from), "format");
            break;
        default: break;
        }
    }
    return slice_make(NULL, 0);
}

/* A line of an .apt: a section, or one of its keys. */
static int is_apt_line(slice l)
{
    static const char *const keys[] = {"icao", "magnetic variation", "field elevation", "pattern elevation", "pattern size",
        "initial climb props", "initial climb jets", "jet airlines", "turboprop airlines", "registration"};
    static const char *const sections[] = {"[parking ", "[runway ", "[taxiway ", "[hold "};
    const char *eq = memchr(l.p, '=', l.n);
    size_t i;
    for (i = 0; i < sizeof sections / sizeof sections[0]; i++)
        if (sbxt_iprefix(l, sections[i]))
            return 1;
    for (i = 0; eq != NULL && i < sizeof keys / sizeof keys[0]; i++)
        if (sbxt_ieq(sbxt_trim(slice_make(l.p, (size_t)(eq - l.p))), keys[i]))
            return 1;
    return 0;
}

sbx_format sbx_format_of(slice text)
{
    slice rest = text, l;
    if (rest.n >= 3 && memcmp(rest.p, "\xEF\xBB\xBF", 3) == 0)
        rest = slice_drop(rest, 3);
    while (rest.n > 0 && (rest.p[0] == ' ' || rest.p[0] == '\t' || rest.p[0] == '\r' || rest.p[0] == '\n'))
        rest = slice_drop(rest, 1);
    if (rest.n > 0 && rest.p[0] == '{') {
        slice f = format_member(rest);
        return slice_eq_cstr(f, NF_AIRPORT) ? SBX_FMT_AIRPORT : slice_eq_cstr(f, NF_SCENARIO) ? SBX_FMT_SCENARIO : SBX_FMT_UNKNOWN;
    }
    while (sbxt_line(&rest, &l)) {
        size_t i, colons = 0;
        l = sbxt_trim(l);
        if (l.n == 0 || l.p[0] == ';')
            continue;
        if (is_apt_line(l))
            return SBX_FMT_APT;
        for (i = 0; i < l.n; i++)
            colons += l.p[i] == ':';
        if (colons >= 15u)
            return SBX_FMT_AIR;
    }
    return SBX_FMT_UNKNOWN;
}

/* ---- reading and writing ----------------------------------------------------------- */

int nf_version_ok(nj_doc *d, int tok, int most)
{
    int64_t v = 0;
    int at = json_get(d->t, tok, "version");
    if (at < 0) {
        nj_say(d, SBX_WARN, tok, TL(d->lang, sweatbox_file_format_no_version), SBX_NATIVE_VERSION);
        return 1;
    }
    if (json_int(&d->t[at], 1, INT64_MAX, &v) != 0) {
        nj_say(d, SBX_ERROR, at, TL(d->lang, sweatbox_file_format_bad_version));
        return 0;
    }
    if (v <= most)
        return 1;
    nj_say(d, SBX_ERROR, at, TL(d->lang, sweatbox_file_format_newer), (long long)v, most);
    return 0;
}

static int wrong_format(slice text, sbx_format f, int scenario, sbx_issues *is)
{
    int json = text.n > 0 && memchr(text.p, '{', text.n < 8u ? text.n : 8u) != NULL;
    text_lang lang = sbx_issues_lang(is);
    if (f == SBX_FMT_AIRPORT || f == SBX_FMT_APT)
        sbx_issue_add(is, SBX_ERROR, 0, -1, -1, TL(lang, sweatbox_file_format_is_airport));
    else if (f == SBX_FMT_SCENARIO || f == SBX_FMT_AIR)
        sbx_issue_add(is, SBX_ERROR, 0, -1, -1, TL(lang, sweatbox_file_format_is_scenario));
    else if (json)
        sbx_issue_add(is, SBX_ERROR, 0, -1, -1,
                      scenario ? TL(lang, sweatbox_file_format_not_scenario) : TL(lang, sweatbox_file_format_not_airport),
                      scenario ? NF_SCENARIO : NF_AIRPORT);
    else
        sbx_issue_add(is, SBX_ERROR, 0, -1, -1,
                      scenario ? TL(lang, sweatbox_file_format_not_scenario_file) :
                                 TL(lang, sweatbox_file_format_not_airport_file));
    return -1;
}

int sbx_airport_read(slice text, sbx_apt *a, sbx_issues *issues, sbx_format *fmt)
{
    sbx_format f = sbx_format_of(text);
    nj_doc d;
    char *mem;
    size_t n;
    int rc = -1;
    if (fmt != NULL)
        *fmt = f;
    if (f == SBX_FMT_APT)
        return sbx_apt_read(text, a, issues);
    sbx_apt_init(a);
    if ((mem = sbxt_load(text, SBX_COPY_MAX, &n, issues)) == NULL)
        return -1;
    if (f != SBX_FMT_AIRPORT) {
        wrong_format(text, f, 0, issues);
    } else if (nj_open(&d, slice_make(mem, n), issues) == 0) {
        if (nf_version_ok(&d, 0, SBX_NATIVE_VERSION))
            rc = nf_read_airport(&d, 0, a);
        nj_close(&d);
    }
    free(mem);
    return rc;
}

static int only_blanks(slice s)
{
    while (s.n > 0 && ((unsigned char)s.p[0] <= ' ' || (unsigned char)s.p[0] >= 0x80))
        s = slice_drop(s, 1);
    return s.n == 0;
}

/* Comments and blank lines alone are an .air without aircraft. */
static int only_comments(slice s)
{
    slice l;
    while (sbxt_line(&s, &l)) {
        l = sbxt_trim(l);
        if (l.n > 0 && l.p[0] != ';' && !only_blanks(l))
            return 0;
    }
    return 1;
}

int sbx_scenario_read(slice text, sbx_air *a, sbx_issues *issues, sbx_format *fmt)
{
    sbx_format f = sbx_format_of(text);
    nj_doc d;
    char *mem;
    size_t n;
    int rc = -1;
    if (f == SBX_FMT_UNKNOWN && text.n <= SBX_COPY_MAX && only_comments(text))
        f = SBX_FMT_AIR;
    if (fmt != NULL)
        *fmt = f;
    if (f == SBX_FMT_AIR)
        return sbx_air_read(text, a, issues);
    sbx_air_init(a);
    if ((mem = sbxt_load(text, SBX_COPY_MAX, &n, issues)) == NULL)
        return -1;
    if (f != SBX_FMT_SCENARIO) {
        wrong_format(text, f, 1, issues);
    } else if (nj_open(&d, slice_make(mem, n), issues) == 0) {
        if (nf_version_ok(&d, 0, SBX_SCENARIO_VERSION))
            rc = nf_read_scenario(&d, a);
        nj_close(&d);
    }
    free(mem);
    return rc;
}

/* Why b has an error: SBX_TOO_LARGE for its limit, or -1 for the memory. */
static int why_full(buf *b)
{
    b->err = 0;
    return buf_reserve(b, b->limit - b->len) == 0 ? SBX_TOO_LARGE : -1;
}

/* rc of the plain text, which becomes the file in out. */
static int finish(int rc, buf *plain, buf *out)
{
    const size_t start = out->len, limit = out->limit;
    if (plain->err)
        rc = why_full(plain);
    if (rc == 0) {
        if (limit - start > SBX_FILE_MAX)
            out->limit = start + SBX_FILE_MAX;
        rc = nj_layout(buf_slice(plain), 0, out);
        out->limit = limit;
        if (rc != 0) { /* too large like that: the same with less around it */
            out->len = start;
            out->err = 0;
            rc = nj_layout(buf_slice(plain), 1, out);
        }
        if (rc != 0)
            rc = out->err ? why_full(out) : -1;
    }
    if (rc != 0) {
        out->len = start;
        out->err = 1;
    }
    buf_free(plain);
    return rc;
}

/* The text before its layout: never longer than after it. */
static int plain_for(buf *plain, const buf *out)
{
    buf_init(plain, out->limit - out->len);
    return out->err ? -1 : 0;
}

int sbx_airport_write(const sbx_apt *a, buf *out)
{
    buf plain;
    return plain_for(&plain, out) != 0 ? -1 : finish(nf_put_airport(a, &plain), &plain, out);
}

/* Some of a file in JSON, which begins and ends outside of its strings, without the blanks and line ends between the values. */
static void put_tight(buf *out, const char *p, size_t n)
{
    size_t i, from = 0;
    int in = 0;
    for (i = 0; i < n; i++) {
        if (in && p[i] == '\\') {
            i++;
        } else if (p[i] == '"') {
            in = !in;
        } else if (!in && (p[i] == ' ' || p[i] == '\n' || p[i] == '\r' || p[i] == '\t')) {
            buf_put(out, p + from, i - from);
            from = i + 1u;
        }
    }
    if (from < n)
        buf_put(out, p + from, n - from);
}

int sbx_airport_lean(slice file, buf *out)
{
    const char *p = file.p;
    size_t i, from, kept = 0, comma = 0;
    int depth = 0, key = 0, before = 0, skip = 0, found = 0; /* before: a member that stays comes before this one */
    if (sbx_format_of(file) != SBX_FMT_AIRPORT)
        return 0;
    for (i = 0; i < file.n; i++) {
        switch (p[i]) {
        case '{':
        case '[':
            depth++;
            key = depth == 1;
            break;
        case '}':
        case ']':
            if (--depth == 0 && skip) {
                kept = i;
                skip = 0;
            }
            break;
        case ',':
            if (depth != 1)
                break;
            key = 1;
            before |= !skip;
            if (skip)
                kept = before ? i : i + 1u;
            skip = 0;
            comma = i;
            break;
        case ':': key = 0; break;
        case '"':
            for (from = i++; i < file.n && p[i] != '"'; i++)
                if (p[i] == '\\')
                    i++;
            if (depth != 1 || !key || i >= file.n || !slice_eq_cstr(slice_make(p + from + 1u, i - from - 1u), NF_PAVEMENT))
                break;
            skip = found = 1;
            from = before ? comma : from;
            put_tight(out, p + kept, from - kept);
            break;
        default: break;
        }
    }
    if (found)
        put_tight(out, p + kept, file.n - kept);
    return out->err || skip ? -1 : found;
}

int sbx_scenario_write(const sbx_air *a, buf *out)
{
    buf plain;
    return plain_for(&plain, out) != 0 ? -1 : finish(nf_put_scenario(a, &plain), &plain, out);
}

/* ---- names for places ---------------------------------------------------------------- */

#define STAND_FT 15.0
#define FINAL_FT 50.0

static int name_stand(sbx_acdef *d, const sbx_apt *a, const sbx_plane *pl)
{
    sbx_xy at = sbx_to_xy(pl, d->pos);
    double best = STAND_FT, heading = d->heading;
    int stand = -1;
    size_t i;
    sbx_acdef t;
    if (d->speed_kt >= 5 || d->alt_ft > a->field_ft + 50)
        return 0;
    for (i = 0; i < a->ns; i++) {
        double ft;
        if (a->s[i].kind != SBX_PARKING || a->s[i].npt == 0)
            continue;
        ft = sbx_xy_dist(at, sbx_to_xy(pl, a->s[i].pt[0]));
        if (ft <= best) {
            best = ft;
            stand = (int)i;
        }
    }
    if (stand < 0 || sbx_apt_find(a, SBX_PARKING, a->s[stand].name, NULL) != stand)
        return 0;
    t = *d;
    if (sbx_place_parking(&t, a, a->s[stand].name, TEXT_ENGLISH, NULL, 0) != 0)
        return 0;
    if (heading != 360 && fabs(sbx_angle(t.heading, heading)) > 10) { /* 360 is what stands there when nobody cared */
        t.heading = heading;
        t.have_heading = 1;
    }
    *d = t;
    return 1;
}

static int name_final(sbx_acdef *d, const sbx_apt *a)
{
    size_t i;
    int e;
    if (d->alt_ft < a->field_ft + 100 || d->speed_kt < 30)
        return 0;
    for (i = 0; i < a->ns; i++) {
        if (a->s[i].kind != SBX_RUNWAY)
            continue;
        for (e = 0; e < 2; e++) {
            sbx_runway r;
            sbx_acdef t = *d;
            double nm;
            if (sbx_apt_runway(a, e ? a->s[i].name2 : a->s[i].name, &r) != 0 || r.surface != (int)i)
                continue;
            nm = sbxt_round(sbx_dist_nm(r.threshold, d->pos), SBX_DEC_NM);
            if (nm < 0.3 || nm > 40 || fabs(sbx_angle(r.course + a->magvar, d->heading)) > 5 ||
                sbx_dist_ft(d->pos, sbx_offset(r.threshold, r.course + 180.0, nm)) > FINAL_FT ||
                sbx_place_final(&t, a, e ? a->s[i].name2 : a->s[i].name, nm, TEXT_ENGLISH, NULL, 0) != 0)
                continue;
            if (fabs(t.alt_ft - d->alt_ft) > 20) {
                t.alt_ft = d->alt_ft;
                t.have_alt = 1;
            }
            if (t.speed_kt != d->speed_kt) {
                t.speed_kt = d->speed_kt;
                t.have_speed = 1;
            }
            *d = t;
            return 1;
        }
    }
    return 0;
}

int sbx_scenario_name_places(sbx_air *a, const sbx_apt *apt)
{
    sbx_plane pl;
    sbx_pt mid;
    size_t i;
    int named = 0;
    if (sbx_apt_centre(apt, &mid) != 0)
        return 0;
    sbx_plane_init(&pl, mid);
    for (i = 0; i < a->n; i++) {
        sbx_acdef *d = &a->e[i].ac;
        if (a->e[i].is_ac && d->at == SBX_AT_POSITION && d->resolved && (d->at_airport[0] == '\0' || sbxt_icmp(d->at_airport, apt->icao) == 0))
            named += name_stand(d, apt, &pl) || name_final(d, apt);
    }
    if (a->airport[0] == '\0' && named > 0)
        memcpy(a->airport, apt->icao, sizeof a->airport);
    return named;
}

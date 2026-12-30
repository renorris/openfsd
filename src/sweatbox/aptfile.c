/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Reading and writing TWRTrainer's airport files (.apt). */
#include "sweatbox/apt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/geom.h"
#include "sweatbox/njson.h"
#include "sweatbox/text.h"
#include "text/sweatbox.h"

/* ---- reading --------------------------------------------------------------- */

enum {
    K_ICAO, K_MAGVAR, K_FIELD, K_PATTERN, K_SIZE, K_PROPS, K_JETS, K_JETLIST, K_TURBOLIST, K_REG, K_TURNOFF, K_DISPLACED,
    K_COUNT
};
static const char *const KEYS[K_COUNT] = {
    "icao", "magnetic variation", "field elevation", "pattern elevation", "pattern size", "initial climb props",
    "initial climb jets", "jet airlines", "turboprop airlines", "registration", "turnoff", "displaced threshold"};

#define RENAMES_MAX 50

typedef struct {
    sbx_apt *a;
    sbx_issues *is;
    text_lang lang;
    int line;
    int cur;                /* the section being read, or -1 */
    int skip;               /* in a section that was left out: its lines too */
    unsigned seen;          /* keys */
    int renamed;
    int much;               /* more than an airport may have */
    size_t points;          /* of runways and taxiways */
    int odd, odd_line;      /* lines TWRTrainer would not have read, with nothing wrong in them */
    buf pending, lead, top; /* comments: not yet anyone's, the section's, the airport's */
} reader;

/* What comes before `;` in a line; the comment is kept. */
static slice before_comment(reader *r, slice s)
{
    const char *semi = s.n > 0 ? memchr(s.p, ';', s.n) : NULL;
    if (semi == NULL)
        return s;
    {
        size_t k = (size_t)(semi - s.p);
        slice c = sbxt_comment(slice_drop(s, k));
        if (sbxt_trim(c).n > 0) {
            buf_put_slice(&r->pending, c);
            buf_putc(&r->pending, '\n');
        }
        return sbxt_trim(slice_make(s.p, k));
    }
}

/* Append the comments in from to `to`, and empty from. */
static void take(buf *to, buf *from)
{
    while (from->len > 0 && from->p[from->len - 1u] == '\n')
        from->len--;
    if (from->len > 0) {
        if (to->len > 0)
            buf_putc(to, '\n');
        buf_put(to, from->p, from->len);
    }
    buf_reset(from);
}

static void keep_line(reader *r, slice line)
{
    buf_put_slice(&r->pending, line);
    buf_putc(&r->pending, '\n');
}

static void odd(reader *r)
{
    if (r->odd++ == 0)
        r->odd_line = r->line;
}

/* One thing the airport file got wrong for good: said, and kept as a comment. */
#define LEFT_OUT(r, what, ...)                                                   \
    do {                                                                         \
        sbx_issue_add((r)->is, SBX_ERROR, (r)->line, (r)->cur, -1, __VA_ARGS__); \
        keep_line((r), (what));                                                  \
    } while (0)


/* The section is over: keep it, or leave it out when it has too few points. */
static void end_section(reader *r)
{
    sbx_surface *s;
    size_t min;
    if (r->cur < 0)
        return;
    s = &r->a->s[r->cur];
    min = s->kind == SBX_PARKING || s->kind == SBX_HOLD ? 1u : 2u;
    if (s->npt < min) {
        char name[SBX_FULL_NAME_MAX];
        buf t;
        sbx_issue_add(r->is, SBX_ERROR, r->line, -1, -1,
                      SBX_BY_KIND(s->kind, TL(r->lang, sweatbox_apt_read_no_point_parking),
                                  TL(r->lang, sweatbox_apt_read_few_points_runway),
                                  TL(r->lang, sweatbox_apt_read_few_points_taxiway),
                                  TL(r->lang, sweatbox_apt_read_no_point_hold)),
                      sbx_full_name(s, name, sizeof name));
        /* its comments go to whatever follows */
        buf_init(&t, r->pending.limit);
        take(&t, &r->lead);
        take(&t, &r->pending);
        if (t.len > 0)
            buf_putc(&t, '\n');
        buf_free(&r->pending);
        r->pending = t;
        sbx_apt_remove(r->a, (size_t)r->cur);
    } else if (r->lead.len > 0) {
        s->lead = sbxt_dup(r->lead.p, r->lead.len);
        if (s->lead == NULL)
            r->lead.err = 1;
        r->lead.len = 0;
    }
    r->cur = -1;
}

/* One end of a runway as written ("09L"): without leading zeros. 0 or -1. */
static int runway_end(reader *r, slice s, char *out, size_t cap)
{
    s = sbxt_trim(s);
    if (s.n > 1 && s.p[0] == '0') {
        s = slice_drop(s, 1);
        odd(r);
    }
    if (s.n == 0 || s.n >= cap)
        return -1;
    sbxt_copy_up(out, cap, s);
    return sbx_name_ok(SBX_RUNWAY, out, 1) ? 0 : -1;
}

static void read_section(reader *r, slice line)
{
    static const struct {
        const char *word;
        sbx_kind kind;
    } kinds[] = {{"PARKING", SBX_PARKING}, {"RUNWAY", SBX_RUNWAY}, {"TAXIWAY", SBX_TAXIWAY}, {"HOLD", SBX_HOLD}};
    char name[SBX_NAME_MAX + 1], name2[SBX_NAME_MAX + 1], q[48];
    slice all = line, in, word;
    sbx_surface *s;
    size_t i, k;
    sbx_kind kind;
    end_section(r);
    r->skip = 1;
    line = before_comment(r, line);
    in = slice_drop(line, 1);
    for (i = 0; i < in.n && in.p[i] != ']'; i++)
        ;
    if (i + 1u != in.n)
        odd(r);
    if (i + 1u < in.n)
        keep_line(r, sbxt_trim(slice_drop(in, i + 1u)));
    in = sbxt_trim(slice_make(in.p, i));
    for (i = 0; i < in.n && in.p[i] != ' ' && in.p[i] != '\t'; i++)
        ;
    word = slice_make(in.p, i);
    in = sbxt_trim(slice_drop(in, i));
    for (k = 0; k < 4u && !sbxt_ieq(word, kinds[k].word); k++)
        ;
    if (k == 4u) {
        LEFT_OUT(r, all, TL(r->lang, sweatbox_apt_read_no_section), sbxt_quote(word, q, sizeof q));
        return;
    }
    if (!slice_eq_cstr(word, kinds[k].word))
        odd(r);
    kind = kinds[k].kind;
    name[0] = name2[0] = '\0';
    if (kind == SBX_RUNWAY) {
        const char *sl = in.n > 0 ? memchr(in.p, '/', in.n) : NULL;
        size_t a = sl ? (size_t)(sl - in.p) : 0;
        if (sl == NULL || runway_end(r, slice_make(in.p, a), name, sizeof name) != 0 ||
            runway_end(r, slice_drop(in, a + 1u), name2, sizeof name2) != 0) {
            LEFT_OUT(r, all, TL(r->lang, sweatbox_apt_read_not_a_runway), sbxt_quote(in, q, sizeof q));
            return;
        }
        if (sbx_apt_find(r->a, SBX_RUNWAY, name, NULL) >= 0 || sbx_apt_find(r->a, SBX_RUNWAY, name2, NULL) >= 0) {
            LEFT_OUT(r, all, TL(r->lang, sweatbox_apt_read_runway_twice), name, name2);
            return;
        }
    } else {
        int cut = kind == SBX_PARKING ? sbxt_copy(name, sizeof name, in) : sbxt_copy_up(name, sizeof name, in);
        if (cut)
            sbx_issue_add(r->is, SBX_WARN, r->line, (int)r->a->ns, -1, TL(r->lang, sweatbox_apt_read_name_cut),
                          sbxt_quote(in, q, sizeof q), SBX_NAME_MAX);
        if (!sbx_name_ok(kind, name, 0) ||
            (cut && kind != SBX_TAXIWAY && sbx_apt_find(r->a, (int)kind, name, NULL) >= 0)) {
            char base[SBX_NAME_MAX + 1];
            memcpy(base, name, sizeof base);
            if (r->renamed >= RENAMES_MAX || sbxt_free_name(r->a, kind, base, 0, name, sizeof name) != 0) {
                LEFT_OUT(r, all, kind == SBX_PARKING ? TL(r->lang, sweatbox_apt_read_bad_name_parking) :
                         kind == SBX_HOLD ? TL(r->lang, sweatbox_apt_read_bad_name_hold) :
                                            TL(r->lang, sweatbox_apt_read_bad_name_taxiway), sbxt_quote(in, q, sizeof q));
                return;
            }
            r->renamed++;
            sbx_issue_add(r->is, SBX_WARN, r->line, (int)r->a->ns, -1,
                          kind == SBX_PARKING ? TL(r->lang, sweatbox_apt_read_renamed_parking) :
                          kind == SBX_HOLD ? TL(r->lang, sweatbox_apt_read_renamed_hold) :
                                             TL(r->lang, sweatbox_apt_read_renamed_taxiway),
                          sbxt_quote(in, q, sizeof q), name);
        } else if (!sbx_name_ok(kind, name, 1)) {
            sbx_issue_add(r->is, SBX_WARN, r->line, (int)r->a->ns, -1, TL(r->lang, sweatbox_apt_read_name_refused), name);
        }
        if (kind == SBX_TAXIWAY && sbx_apt_find(r->a, SBX_TAXIWAY, name, NULL) >= 0) {
            sbx_issue_add(r->is, SBX_WARN, r->line, (int)r->a->ns, -1,
                          TL(r->lang, sweatbox_apt_read_taxiway_parts), name);
        } else if (kind != SBX_TAXIWAY && sbx_apt_find(r->a, (int)kind, name, NULL) >= 0) {
            char base[SBX_NAME_MAX + 1];
            memcpy(base, name, sizeof base);
            if (r->renamed >= RENAMES_MAX || sbxt_free_name(r->a, kind, base, 0, name, sizeof name) != 0) {
                LEFT_OUT(r, all, kind == SBX_PARKING ? TL(r->lang, sweatbox_apt_read_twice_parking) :
                                                       TL(r->lang, sweatbox_apt_read_twice_hold), base);
                return;
            }
            r->renamed++;
            sbx_issue_add(r->is, SBX_WARN, r->line, (int)r->a->ns, -1,
                          kind == SBX_PARKING ? TL(r->lang, sweatbox_apt_read_twice_renamed_parking) :
                                                TL(r->lang, sweatbox_apt_read_twice_renamed_hold), base, name);
        }
    }
    s = sbx_apt_add(r->a, kind, name, name2);
    if (s == NULL) {
        LEFT_OUT(r, all, TL(r->lang, sweatbox_apt_read_too_many_sections), SBX_APT_MAX_SURFACES);
        return;
    }
    r->cur = (int)r->a->ns - 1;
    r->skip = 0;
    take(&r->lead, &r->pending);
}

/* A number in lo..hi. 0 or -1 with an issue. */
static int number(reader *r, int key, slice v, double lo, double hi, double *out)
{
    char q[48], low[NJ_NUMBER_MAX], high[NJ_NUMBER_MAX];
    double d;
    if (v.n == 0)
        sbx_issue_add(r->is, SBX_ERROR, r->line, -1, -1, TL(r->lang, sweatbox_apt_read_no_value), KEYS[key]);
    else if (slice_to_double(v, &d) != 0)
        sbx_issue_add(r->is, SBX_ERROR, r->line, -1, -1, TL(r->lang, sweatbox_apt_read_not_a_number),
                      sbxt_quote(v, q, sizeof q), KEYS[key]);
    else if (!(d >= lo && d <= hi))
        sbx_issue_add(r->is, SBX_ERROR, r->line, -1, -1, TL(r->lang, sweatbox_apt_read_out_of_range), KEYS[key],
                      sbxt_quote(v, q, sizeof q), nj_plain(lo, low), nj_plain(hi, high));
    else {
        *out = d;
        return 0;
    }
    return -1;
}

static void read_airlines(reader *r, char *dst, size_t cap, slice v)
{
    int bad = sbxt_airlines(dst, cap, v);
    if (bad > 0)
        sbx_issue_add(r->is, SBX_WARN, r->line, -1, -1, TNL(r->lang, sweatbox_apt_read_airlines_left_out, bad), bad);
    if (dst[0] == '\0')
        sbx_issue_add(r->is, SBX_WARN, r->line, -1, -1, TL(r->lang, sweatbox_apt_read_airlines_none));
}

static int read_displaced(reader *r, slice v)
{
    sbx_surface *s = &r->a->s[r->cur];
    const char *sl = v.n > 0 ? memchr(v.p, '/', v.n) : NULL;
    size_t k = sl ? (size_t)(sl - v.p) : 0;
    char q[48];
    int a, b;
    if (sl == NULL || slice_to_int(sbxt_trim(slice_make(v.p, k)), 0, 30000, &a) != 0 ||
        slice_to_int(sbxt_trim(slice_drop(v, k + 1u)), 0, 30000, &b) != 0) {
        sbx_issue_add(r->is, SBX_ERROR, r->line, r->cur, -1, TL(r->lang, sweatbox_apt_read_displaced),
                      sbxt_quote(v, q, sizeof q));
        return -1;
    }
    s->have_displaced = 1;
    s->displaced_ft[0] = a;
    s->displaced_ft[1] = b;
    return 0;
}

/* 0, or -1: the value was refused. */
static int read_key(reader *r, int key, slice v)
{
    sbx_apt *a = r->a;
    char q[48];
    double d;
    if (key == K_TURNOFF || key == K_DISPLACED) {
        if (r->cur < 0 || a->s[r->cur].kind != SBX_RUNWAY) {
            if (!r->skip)
                sbx_issue_add(r->is, SBX_ERROR, r->line, r->cur, -1, TL(r->lang, sweatbox_apt_read_needs_runway),
                              KEYS[key]);
            return -1;
        }
        take(&r->lead, &r->pending);
        if (key == K_DISPLACED)
            return read_displaced(r, v);
        if (sbxt_ieq(v, "left")) {
            a->s[r->cur].turnoff = SBX_TURNOFF_LEFT;
        } else if (sbxt_ieq(v, "right")) {
            a->s[r->cur].turnoff = SBX_TURNOFF_RIGHT;
        } else {
            sbx_issue_add(r->is, SBX_ERROR, r->line, r->cur, -1, TL(r->lang, sweatbox_apt_read_turnoff),
                          sbxt_quote(v, q, sizeof q));
            return -1;
        }
        return 0;
    }
    if (r->seen & (1u << key))
        sbx_issue_add(r->is, SBX_WARN, r->line, -1, -1, TL(r->lang, sweatbox_apt_read_key_twice), KEYS[key]);
    r->seen |= 1u << key;
    take(&r->top, &r->pending);
    switch (key) {
    case K_ICAO:
        if (v.n == 0 || v.n > SBX_NAME_MAX) {
            sbx_issue_add(r->is, SBX_ERROR, r->line, -1, -1, TL(r->lang, sweatbox_apt_read_icao));
            return -1;
        }
        sbxt_copy_up(a->icao, sizeof a->icao, v);
        break;
    case K_MAGVAR: {
        /* also "6.5E", as a chart has it */
        char way = v.n > 1 ? sbxt_up(v.p[v.n - 1]) : ' ';
        if (way == 'E' || way == 'W') {
            v = sbxt_trim(slice_make(v.p, v.n - 1));
            odd(r);
        }
        if (number(r, key, v, -180, 180, &d) != 0)
            return -1;
        a->magvar = sbxt_round(way == 'E' ? -d : d, SBX_DEC_VAR);
        break;
    }
    case K_FIELD:
        if (number(r, key, v, -2000, 30000, &d) != 0)
            return -1;
        a->field_ft = sbxt_round(d, SBX_DEC_NUM);
        break;
    case K_PATTERN:
        if (number(r, key, v, -2000, 60000, &d) != 0)
            return -1;
        a->pattern_ft = sbxt_round(d, SBX_DEC_NUM);
        break;
    case K_SIZE:
        if (number(r, key, v, 0.001, 100, &d) != 0)
            return -1;
        a->pattern_nm = sbxt_round(d, SBX_DEC_NM);
        break;
    case K_PROPS:
        if (number(r, key, v, 0, 100000, &d) != 0)
            return -1;
        a->climb_props_ft = sbxt_round(d, SBX_DEC_NUM);
        break;
    case K_JETS:
        if (number(r, key, v, 0, 100000, &d) != 0)
            return -1;
        a->climb_jets_ft = sbxt_round(d, SBX_DEC_NUM);
        break;
    case K_JETLIST: read_airlines(r, a->jets, sizeof a->jets, v); break;
    case K_TURBOLIST: read_airlines(r, a->turboprops, sizeof a->turboprops, v); break;
    default: /* K_REG */
        sbxt_copy_up(q, sizeof q, v);
        if (v.n >= sizeof a->registration || !sbx_name_ok(SBX_PARKING, q, 1)) {
            sbx_issue_add(r->is, SBX_ERROR, r->line, -1, -1, TL(r->lang, sweatbox_apt_read_registration));
            return -1;
        }
        if (v.n > 1)
            odd(r);
        sbxt_copy_up(a->registration, sizeof a->registration, v);
        break;
    }
    return 0;
}

/* "53.42 -6.27". 0 or -1. */
static int read_pair(reader *r, slice s, sbx_pt *p)
{
    size_t i = 0, k;
    slice a, b;
    while (i < s.n && s.p[i] != ' ' && s.p[i] != '\t' && s.p[i] != ',')
        i++;
    a = slice_make(s.p, i);
    for (k = i; k < s.n && (s.p[k] == ' ' || s.p[k] == '\t' || s.p[k] == ','); k++)
        ;
    b = slice_drop(s, k);
    if (slice_to_double(a, &p->lat) != 0 || slice_to_double(b, &p->lon) != 0)
        return -1;
    if (k != i + 1u || s.p[i] != ' ' || memchr(a.p, '.', a.n) == NULL || memchr(b.p, '.', b.n) == NULL ||
        a.p[0] == '+' || b.p[0] == '+')
        odd(r);
    *p = sbxt_round_pt(*p);
    return 0;
}

static void read_point(reader *r, slice line)
{
    slice s = before_comment(r, line);
    sbx_surface *sf;
    sbx_pt p;
    if (r->skip) { /* of a section that was left out */
        keep_line(r, s);
        return;
    }
    if (read_pair(r, s, &p) != 0) {
        LEFT_OUT(r, s, TL(r->lang, sweatbox_apt_read_unknown_line));
        return;
    }
    if (r->cur < 0) {
        LEFT_OUT(r, s, TL(r->lang, sweatbox_apt_read_point_outside));
        return;
    }
    if (!(p.lat >= -90 && p.lat <= 90 && p.lon >= -180 && p.lon <= 180)) {
        LEFT_OUT(r, s, TL(r->lang, sweatbox_apt_read_not_a_point));
        return;
    }
    sf = &r->a->s[r->cur];
    if ((sf->kind == SBX_PARKING || sf->kind == SBX_HOLD) && sf->npt == 1) {
        LEFT_OUT(r, s, sf->kind == SBX_PARKING ? TL(r->lang, sweatbox_apt_read_one_point_parking) :
                                                 TL(r->lang, sweatbox_apt_read_one_point_hold), sf->name);
        return;
    }
    if (sf->npt >= SBX_APT_MAX_POINTS) {
        sbx_issue_add(r->is, SBX_ERROR, r->line, r->cur, -1, TL(r->lang, sweatbox_apt_read_too_many_points),
                      sf->name, SBX_APT_MAX_POINTS);
        r->skip = 1;
        return;
    }
    if ((sf->kind == SBX_RUNWAY || sf->kind == SBX_TAXIWAY) && ++r->points > SBX_APT_MAX_WAY_POINTS) {
        r->much = 1;
        return;
    }
    if (sbx_surface_insert(sf, sf->npt, p) != 0)
        r->pending.err = 1;
    take(&r->lead, &r->pending); /* comments between the points go to the top of the section */
}

static void read_line(reader *r, slice raw)
{
    slice line = sbxt_trim(raw), key;
    const char *eq;
    int k;
    if (line.n != raw.n)
        odd(r);
    if (line.n == 0 || line.p[0] == ';') {
        slice c = sbxt_comment(line);
        if (c.n > 0 || r->pending.len > 0) { /* blank lines inside a comment stay */
            buf_put_slice(&r->pending, c);
            buf_putc(&r->pending, '\n');
        }
        return;
    }
    if (line.p[0] == '[') {
        read_section(r, line);
        return;
    }
    eq = memchr(line.p, '=', line.n);
    if (eq != NULL) {
        key = sbxt_trim(slice_make(line.p, (size_t)(eq - line.p)));
        for (k = 0; k < K_COUNT; k++) {
            if (!sbxt_ieq(key, KEYS[k]))
                continue;
            if (!slice_eq_cstr(key, KEYS[k]) || key.p + key.n != eq || (eq + 1 < line.p + line.n && eq[1] == ' '))
                odd(r);
            if (read_key(r, k, before_comment(r, sbxt_trim(slice_drop(line, (size_t)(eq - line.p) + 1u)))) != 0)
                keep_line(r, line);
            return;
        }
    }
    read_point(r, line);
}

static void after_reading(reader *r)
{
    static const int wanted[] = {K_ICAO, K_MAGVAR, K_FIELD, K_PATTERN};
    char miss[128];
    size_t k;
    end_section(r);
    take(&r->top, &r->pending); /* what is left at the end; the sections have theirs */
    miss[0] = '\0';
    for (k = 0; k < sizeof wanted / sizeof wanted[0]; k++) {
        size_t n = strlen(miss);
        if (!(r->seen & (1u << wanted[k])))
            snprintf(miss + n, sizeof miss - n, "%s%s", n ? ", " : "", KEYS[wanted[k]]);
    }
    if (!(r->seen & (1u << K_PATTERN)))
        r->a->pattern_ft = r->a->field_ft + 1000;
    if (miss[0] != '\0')
        sbx_issue_add(r->is, SBX_WARN, 0, -1, -1, TL(r->lang, sweatbox_apt_read_not_said), miss);
    if (r->odd > 0)
        sbx_issue_add(r->is, SBX_WARN, r->odd_line, -1, -1, TNL(r->lang, sweatbox_file_odd_lines, r->odd), r->odd,
                      r->odd_line);
}

/* Can it be joined? What was read can be written then, and used. */
static int too_many_places(const sbx_apt *a)
{
    sbx_apt b;
    int rc = -1;
    if (sbx_apt_copy(&b, a) == 0)
        rc = sbx_apt_join(&b, -1);
    sbx_apt_free(&b);
    return rc;
}

int sbx_apt_read(slice text, sbx_apt *a, sbx_issues *issues)
{
    reader r;
    slice rest, line;
    size_t n;
    int rc = 0;
    char *mem;
    sbx_apt_init(a);
    mem = sbxt_load(text, SBX_FILE_MAX, &n, issues);
    if (mem == NULL)
        return -1;
    memset(&r, 0, sizeof r);
    r.a = a;
    r.is = issues;
    r.lang = sbx_issues_lang(issues);
    r.cur = -1;
    buf_init(&r.pending, 4u * SBX_FILE_MAX);
    buf_init(&r.lead, 4u * SBX_FILE_MAX);
    buf_init(&r.top, 4u * SBX_FILE_MAX);
    rest = slice_make(mem, n);
    while (!r.much && sbxt_line(&rest, &line)) {
        r.line++;
        read_line(&r, line);
    }
    if (r.much || too_many_places(a) == SBX_TOO_LARGE) {
        sbx_refuse_too_much(issues, r.much ? r.line : 0, r.much);
        rc = -1;
    } else if (r.seen == 0 && a->ns == 0) {
        sbx_issue_add(issues, SBX_ERROR, 0, -1, -1, TL(r.lang, sweatbox_apt_read_no_airport));
        rc = -1;
    } else {
        after_reading(&r);
        if (r.top.len > 0 && (a->lead = sbxt_dup(r.top.p, r.top.len)) == NULL)
            rc = -1;
        if (rc != 0 || r.pending.err || r.lead.err || r.top.err) {
            sbx_issue_add(issues, SBX_ERROR, 0, -1, -1, TL(r.lang, sweatbox_apt_read_no_memory));
            rc = -1;
        }
    }
    buf_free(&r.pending);
    buf_free(&r.lead);
    buf_free(&r.top);
    free(mem);
    if (rc != 0)
        sbx_apt_free(a);
    return rc;
}

/* ---- writing --------------------------------------------------------------- */

#define EOL "\r\n"

typedef char name_buf[SBX_NAME_MAX + 1];

/* Names in use, for looking up in one step: open addressing. */
typedef struct {
    name_buf *v;
    size_t mask;
} name_set;

/* 1: added. 0: it was there. */
static int set_add(name_set *t, const char *name)
{
    size_t h = 1469598103u, i;
    for (i = 0; name[i] != '\0'; i++)
        h = (h ^ (unsigned char)name[i]) * 16777619u;
    for (h &= t->mask; t->v[h][0] != '\0'; h = (h + 1u) & t->mask)
        if (strcmp(t->v[h], name) == 0)
            return 0;
    memcpy(t->v[h], name, strlen(name) + 1u);
    return 1;
}

/* A name an .apt can hold, from any name: "A-1" and "1A" become A1, "12" T12. */
static void apt_name(sbx_kind kind, const char *in, char *out, size_t cap)
{
    size_t i, n = 0;
    if (kind == SBX_PARKING) {
        for (i = 0; in[i] != '\0' && n + 1u < cap; i++)
            out[n++] = sbx_name_ok(SBX_PARKING, (char[]){in[i], '\0'}, 1) ? in[i] : '_';
    } else {
        for (i = 0; in[i] != '\0' && n + 1u < cap; i++)
            if (sbxt_up(in[i]) >= 'A' && sbxt_up(in[i]) <= 'Z')
                out[n++] = sbxt_up(in[i]);
        if (n == 0)
            out[n++] = 'T';
        for (i = 0; in[i] != '\0' && n + 1u < cap; i++)
            if (in[i] >= '0' && in[i] <= '9')
                out[n++] = in[i];
    }
    out[n] = '\0';
}

/* The names the parking spaces, taxiways and holds have in the file. First
 * those that can keep theirs, then new ones for the others. 0 or -1. */
static int apt_names(const sbx_apt *a, name_buf *out, sbx_issues *lost)
{
    text_lang lang = sbx_issues_lang(lost);
    name_set way = {NULL, 8191u}, park = {NULL, 8191u};
    size_t i;
    int rc = -1;
    name_buf last = "", kept = "";
    int num = 0;
    way.v = calloc(way.mask + 1u, sizeof *way.v);
    park.v = calloc(park.mask + 1u, sizeof *park.v);
    if (way.v == NULL || park.v == NULL)
        goto done;
    for (i = 0; i < 2u * a->ns; i++) { /* taxiways before holds: those are said more often */
        const sbx_surface *s = &a->s[i % a->ns];
        char *o = out[i % a->ns];
        if (s->kind == SBX_RUNWAY || (s->kind == SBX_HOLD) != (i >= a->ns))
            continue;
        if (sbx_name_ok(s->kind, s->name, 1)) {
            if (s->kind == SBX_PARKING)
                sbxt_copy(o, sizeof(name_buf), slice_cstr(s->name));
            else
                sbxt_copy_up(o, sizeof(name_buf), slice_cstr(s->name));
        }
        if (o[0] == '\0')
            continue;
        if (s->kind == SBX_PARKING) { /* "a1" and "A1" are one name in a command */
            name_buf up;
            sbxt_copy_up(up, sizeof up, slice_cstr(o));
            if (!set_add(&park, up))
                o[0] = '\0';
        } else if (!set_add(&way, o)) {
            o[0] = '\0';
        }
    }
    for (i = 0; i < a->ns; i++) {
        const sbx_surface *s = &a->s[i];
        name_buf base, try, up;
        size_t n;
        if (s->kind == SBX_RUNWAY || out[i][0] != '\0')
            continue;
        apt_name(s->kind, s->name, base, sizeof base);
        if (strlen(base) > 11u)
            base[11] = '\0';
        n = strlen(base);
        if (strcmp(base, last) != 0) {
            memcpy(last, base, sizeof last);
            num = 0;
        }
        do {
            const char *mid = s->kind == SBX_PARKING && base[n - 1u] >= '0' && base[n - 1u] <= '9' ? "_" : "";
            if (num == 0)
                memcpy(try, base, n + 1u);
            else if (num < 1000)
                snprintf(try, sizeof try, "%.11s%s%u", base, mid, (unsigned)num % 1000u);
            else /* 15 letters in all */
                snprintf(try, sizeof try, "%.10s%s%u", base, mid, (unsigned)num % 10000u);
            num++;
            sbxt_copy_up(up, sizeof up, slice_cstr(try));
        } while (num < 9999 && !set_add(s->kind == SBX_PARKING ? &park : &way, up));
        if (num >= 9999)
            goto done;
        memcpy(out[i], s->kind == SBX_PARKING ? try : up, sizeof(name_buf));
        if (s->kind == SBX_TAXIWAY && sbx_apt_find(a, SBX_TAXIWAY, s->name, NULL) != (int)i) {
            if (strcmp(kept, s->name) != 0 || lost == NULL || lost->n < 100u)
                sbx_issue_add(lost, SBX_WARN, 0, (int)i, -1, TL(lang, sweatbox_apt_write_taxiway_part), s->name, out[i]);
            memcpy(kept, s->name, sizeof kept);
        } else {
            sbx_issue_add(lost, SBX_WARN, 0, (int)i, -1,
                          s->kind == SBX_PARKING ? TL(lang, sweatbox_apt_write_renamed_parking) :
                          s->kind == SBX_TAXIWAY ? TL(lang, sweatbox_apt_write_renamed_taxiway) :
                                                   TL(lang, sweatbox_apt_write_renamed_hold), s->name, out[i]);
        }
    }
    rc = 0;
done:
    free(way.v);
    free(park.v);
    return rc;
}

static void put_key(buf *b, int key)
{
    buf_puts(b, KEYS[key]);
    buf_putc(b, '=');
}

static void put_key_num(buf *b, int key, double v, int dec)
{
    put_key(b, key);
    sbxt_put_num(b, v, 0, dec);
    buf_puts(b, EOL);
}

static void put_header(const sbx_apt *a, buf *b, sbx_issues *lost)
{
    text_lang lang = sbx_issues_lang(lost);
    char icao[SBX_NAME_MAX + 1];
    size_t n = 0, i;
    char reg = '\0';
    for (i = 0; a->icao[i] != '\0'; i++)
        if (sbx_name_ok(SBX_PARKING, (char[]){a->icao[i], '\0'}, 1))
            icao[n++] = sbxt_up(a->icao[i]);
    icao[n] = '\0';
    if (n != 4) { /* "5TE": as long as TWRTrainer wants it */
        while (n < 4) {
            memmove(icao + 1, icao, n + 1u);
            icao[0] = 'X';
            n++;
        }
        icao[4] = '\0';
        sbx_issue_add(lost, SBX_WARN, 0, -1, -1, TL(lang, sweatbox_apt_write_icao), icao);
    }
    put_key(b, K_ICAO);
    buf_puts(b, icao);
    buf_puts(b, EOL);
    put_key_num(b, K_MAGVAR, a->magvar, SBX_DEC_VAR);
    put_key_num(b, K_FIELD, a->field_ft, SBX_DEC_NUM);
    put_key_num(b, K_PATTERN, a->pattern_ft, SBX_DEC_NUM);
    put_key_num(b, K_SIZE, a->pattern_nm, SBX_DEC_NM);
    put_key_num(b, K_PROPS, a->climb_props_ft, SBX_DEC_NUM);
    put_key_num(b, K_JETS, a->climb_jets_ft, SBX_DEC_NUM);
    for (i = 0; i < 2; i++) {
        const char *list = i ? a->turboprops : a->jets;
        if (list[0] == '\0') { /* TWRTrainer refuses an empty list, and has one of its own */
            sbx_issue_add(lost, SBX_INFO, 0, -1, -1,
                          i ? TL(lang, sweatbox_apt_write_no_turboprops) : TL(lang, sweatbox_apt_write_no_jets));
            continue;
        }
        put_key(b, i ? K_TURBOLIST : K_JETLIST);
        buf_puts(b, list);
        buf_puts(b, EOL);
    }
    if (sbx_name_ok(SBX_TAXIWAY, a->registration, 1))
        reg = sbxt_up(a->registration[0]);
    if (reg != '\0') {
        put_key(b, K_REG);
        buf_putc(b, reg);
        buf_puts(b, EOL);
    }
    if (a->registration[0] != '\0' && (reg == '\0' || a->registration[1] != '\0'))
        sbx_issue_add(lost, SBX_WARN, 0, -1, -1, TL(lang, sweatbox_apt_write_registration), a->registration,
                      reg ? reg : '-');
}

static void put_surface(const sbx_surface *s, buf *b)
{
    size_t k;
    buf_puts(b, EOL);
    sbxt_put_comment(b, s->lead, EOL);
    buf_puts(b, s->kind == SBX_PARKING ? "[PARKING " : s->kind == SBX_RUNWAY ? "[RUNWAY " :
             s->kind == SBX_TAXIWAY ? "[TAXIWAY " : "[HOLD ");
    if (s->kind == SBX_RUNWAY) {
        buf_puts(b, s->name);
        buf_putc(b, '/');
        buf_puts(b, s->name2);
    } else {
        buf_puts(b, s->name);
    }
    buf_puts(b, "]" EOL);
    if (s->kind == SBX_RUNWAY) {
        if (s->have_displaced && (s->displaced_ft[0] >= 0 && s->displaced_ft[1] >= 0)) {
            put_key(b, K_DISPLACED);
            buf_put_i64(b, s->displaced_ft[0]);
            buf_putc(b, '/');
            buf_put_i64(b, s->displaced_ft[1]);
            buf_puts(b, EOL);
        }
        if (s->turnoff != SBX_TURNOFF_NONE) {
            put_key(b, K_TURNOFF);
            buf_puts(b, s->turnoff == SBX_TURNOFF_LEFT ? "left" : "right");
            buf_puts(b, EOL);
        }
    }
    for (k = 0; k < s->npt; k++) {
        sbxt_put_num(b, s->pt[k].lat, 5, SBX_DEC_PT);
        buf_putc(b, ' ');
        sbxt_put_num(b, s->pt[k].lon, 5, SBX_DEC_PT);
        buf_puts(b, EOL);
    }
}

/* What TWRTrainer would refuse, and cannot be put into its terms. */
static int refused(const sbx_apt *a, sbx_issues *lost)
{
    text_lang lang = sbx_issues_lang(lost);
    size_t i, k;
    int bad = 0;
    for (i = 0; i < a->ns; i++) {
        const sbx_surface *s = &a->s[i];
        int one = s->kind == SBX_PARKING || s->kind == SBX_HOLD, here = 0;
        if (one ? s->npt != 1 : s->npt < 2) {
            sbx_issue_add(lost, SBX_ERROR, 0, (int)i, -1,
                          SBX_BY_KIND(s->kind,
                                      s->npt ? TL(lang, sweatbox_apt_write_points_parking) :
                                               TL(lang, sweatbox_apt_write_no_point_parking),
                                      TL(lang, sweatbox_apt_write_few_points_runway),
                                      TL(lang, sweatbox_apt_write_few_points_taxiway),
                                      s->npt ? TL(lang, sweatbox_apt_write_points_hold) :
                                               TL(lang, sweatbox_apt_write_no_point_hold)), s->name);
            here = 1;
        }
        if (s->kind == SBX_RUNWAY && (!sbx_name_ok(SBX_RUNWAY, s->name, 1) || !sbx_name_ok(SBX_RUNWAY, s->name2, 1) ||
                                      sbx_apt_find(a, SBX_RUNWAY, s->name, NULL) != (int)i ||
                                      sbx_apt_find(a, SBX_RUNWAY, s->name2, NULL) != (int)i)) {
            sbx_issue_add(lost, SBX_ERROR, 0, (int)i, -1, TL(lang, sweatbox_apt_write_runway_name), s->name, s->name2);
            here = 1;
        }
        for (k = 0; k < s->npt && !here; k++) {
            if (!(s->pt[k].lat >= -90 && s->pt[k].lat <= 90 && s->pt[k].lon >= -180 && s->pt[k].lon <= 180)) {
                sbx_issue_add(lost, SBX_ERROR, 0, (int)i, (int)k,
                              SBX_BY_KIND(s->kind, TL(lang, sweatbox_apt_write_nowhere_parking),
                                          TL(lang, sweatbox_apt_write_nowhere_runway),
                                          TL(lang, sweatbox_apt_write_nowhere_taxiway),
                                          TL(lang, sweatbox_apt_write_nowhere_hold)), s->name, (int)k + 1);
                here = 1;
            }
        }
        bad |= here;
    }
    return bad;
}

/* What an .apt has no place for, a line for each kind of thing. */
static void say_lost(const sbx_apt *a, sbx_issues *lost)
{
    text_lang lang = sbx_issues_lang(lost);
    int wid = 0, stand = 0, hold = 0, extra = a->extra != NULL;
    size_t i;
    for (i = 0; i < a->ns; i++) {
        const sbx_surface *s = &a->s[i];
        wid += (s->kind == SBX_RUNWAY || s->kind == SBX_TAXIWAY) && s->width_ft > 0;
        stand += s->kind == SBX_PARKING && (s->have_heading || s->size || s->use || s->airlines[0]);
        hold += s->kind == SBX_HOLD && (s->hold || s->hold_runway[0]);
        extra += s->extra != NULL;
    }
    if (a->name[0] != '\0')
        sbx_issue_add(lost, SBX_INFO, 0, -1, -1, TL(lang, sweatbox_apt_write_left_name));
    if (wid)
        sbx_issue_add(lost, SBX_INFO, 0, -1, -1, TNL(lang, sweatbox_apt_write_left_width, wid), wid);
    if (stand)
        sbx_issue_add(lost, SBX_INFO, 0, -1, -1, TNL(lang, sweatbox_apt_write_left_parking, stand), stand);
    if (hold)
        sbx_issue_add(lost, SBX_INFO, 0, -1, -1, TNL(lang, sweatbox_apt_write_left_hold, hold), hold);
    if (a->nring)
        sbx_issue_add(lost, SBX_INFO, 0, -1, -1, TL(lang, sweatbox_apt_write_left_pavement));
    if (a->nfreq)
        sbx_issue_add(lost, SBX_INFO, 0, -1, -1, TNL(lang, sweatbox_apt_write_left_frequencies, a->nfreq), (int)a->nfreq);
    if (extra)
        sbx_issue_add(lost, SBX_INFO, 0, -1, -1, TNL(lang, sweatbox_file_unknown_left_out, extra), extra);
}

int sbx_apt_write(const sbx_apt *src, buf *out, sbx_issues *lost)
{
    sbx_apt a;
    name_buf *names;
    char credits[320];
    size_t i, start = out->len;
    int n, rc = -1;
    if (refused(src, lost) || sbx_apt_copy(&a, src) != 0)
        return -1;
    names = calloc(a.ns + 1u, sizeof *names);
    if (names == NULL || (a.ns > 0 && apt_names(&a, names, lost) != 0))
        goto done;
    for (i = 0; i < a.ns; i++) /* before joining: whoever reads the file joins them under these names */
        if (a.s[i].kind != SBX_RUNWAY)
            memcpy(a.s[i].name, names[i], sizeof names[i]);
    n = sbx_apt_join(&a, -1);
    if (n == SBX_TOO_LARGE)
        sbx_say_too_much(lost, 0, sbx_way_points(&a) > SBX_APT_MAX_WAY_POINTS);
    if (n < 0)
        goto done;
    if (n > 0)
        sbx_issue_add(lost, SBX_INFO, 0, -1, -1, TNL(sbx_issues_lang(lost), sweatbox_apt_write_points_added, n), n);
    if (a.lead != NULL)
        sbxt_put_comment(out, a.lead, EOL);
    sbx_credits_text(&a.credits, sbx_issues_lang(lost), credits, sizeof credits);
    if (credits[0] != '\0')
        sbxt_put_comment(out, credits, EOL);
    put_header(&a, out, lost);
    for (i = 0; i < a.ns && !out->err; i++)
        put_surface(&a.s[i], out);
    say_lost(&a, lost);
    if (!out->err && out->len - start > SBX_FILE_MAX) {
        sbx_issue_add(lost, SBX_ERROR, 0, -1, -1, TL(sbx_issues_lang(lost), sweatbox_apt_write_too_large),
                      SBX_FILE_MAX / 1024u);
        goto done;
    }
    rc = out->err ? -1 : 0;
done:
    if (rc != 0 && out->len > start)
        out->len = start;
    free(names);
    sbx_apt_free(&a);
    return rc;
}

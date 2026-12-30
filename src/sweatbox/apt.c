/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The airport document: making, copying, comparing, editing and finding.
 * Reading and writing an .apt is in aptfile.c, openfsd's format in native.c,
 * where surfaces meet in meet.c, the checks in aptcheck.c. */
#include "sweatbox/apt.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/aptdat.h"
#include "sweatbox/geom.h"
#include "sweatbox/nformat.h"
#include "text/sweatbox.h"

#define ISSUES_KEPT 500u

/* ---- issues --------------------------------------------------------------- */

void sbx_issues_init(sbx_issues *l)
{
    memset(l, 0, sizeof *l);
    l->lang = text_lang_now;
}

void sbx_issues_free(sbx_issues *l)
{
    text_lang lang = l->lang;
    free(l->v);
    sbx_issues_init(l);
    l->lang = lang;
}

/* The next issue, its text still to come. NULL: only counted, or no list. */
static sbx_issue *next_issue(sbx_issues *l, int severity)
{
    if (l == NULL)
        return NULL;
    l->errors += severity == SBX_ERROR;
    l->warnings += severity == SBX_WARN;
    if (l->n >= ISSUES_KEPT)
        return NULL;
    if (l->n == l->cap) {
        size_t cap = l->cap ? 2u * l->cap : 16u;
        sbx_issue *v = realloc(l->v, cap * sizeof *v);
        if (v == NULL)
            return NULL;
        l->v = v;
        l->cap = cap;
    }
    memset(&l->v[l->n], 0, sizeof *l->v);
    l->v[l->n].severity = severity;
    return &l->v[l->n++];
}

#if defined(__GNUC__)
__attribute__((format(printf, 7, 0)))
#endif
static void set_issue(sbx_issue *is, int code, int line, int surface, int point, int other, const char *fmt, va_list ap)
{
    is->code = code;
    is->line = line;
    is->surface = surface;
    is->point = point;
    is->other = other;
    text_vsnprintf(is->text, sizeof is->text, fmt, ap);
    sbxt_mend(is->text, sizeof is->text);
}

void sbx_issue_add(sbx_issues *l, int severity, int line, int surface, int point, const char *fmt, ...)
{
    sbx_issue *is = next_issue(l, severity);
    va_list ap;
    if (is == NULL)
        return;
    va_start(ap, fmt);
    set_issue(is, SBX_I_NONE, line, surface, point, -1, fmt, ap);
    va_end(ap);
}

void sbx_issue_add_code(sbx_issues *l, int code, int severity, int line, int surface, int point, int other,
                        const char *fmt, ...)
{
    sbx_issue *is = next_issue(l, severity);
    va_list ap;
    if (is == NULL)
        return;
    va_start(ap, fmt);
    set_issue(is, code, line, surface, point, other, fmt, ap);
    va_end(ap);
}

/* ---- the document --------------------------------------------------------- */

#define NEW_ICAO "DFLT"
#define NEW_JETS \
    "AAL,ACA,AWA,BAW,BLR,BTA,CAL,CAX,COA,CVA,DAL,DLH,EAL,EIN,FDX,FFT,JAL,JBU,KAL,KLM,ML,NEA,NWA,QFA,SAC,SAS," \
    "SWA,UAL,UPS,USA,WWA"
#define NEW_TURBOPROPS "EGF,USA,COA,CJC,JZA"
#define NEW_REGISTRATION "N"
#define NEW_PATTERN_FT 1000 /* above the field */
#define NEW_PATTERN_NM 1
#define NEW_PROPS_FT 3000
#define NEW_JETS_FT 5000

static void set_text(char *dst, size_t cap, const char *s) { sbxt_copy(dst, cap, slice_cstr(s)); }

void sbx_apt_init(sbx_apt *a)
{
    memset(a, 0, sizeof *a);
    set_text(a->icao, sizeof a->icao, NEW_ICAO);
    a->pattern_ft = NEW_PATTERN_FT;
    a->pattern_nm = NEW_PATTERN_NM;
    a->climb_props_ft = NEW_PROPS_FT;
    a->climb_jets_ft = NEW_JETS_FT;
    set_text(a->jets, sizeof a->jets, NEW_JETS);
    set_text(a->turboprops, sizeof a->turboprops, NEW_TURBOPROPS);
    set_text(a->registration, sizeof a->registration, NEW_REGISTRATION);
}

double nf_model_variation(const sbx_apt *a)
{
    sbx_pt mid;
    if (sbx_apt_centre(a, &mid) != 0)
        return 0;
    return sbxt_round(sbx_magvar_west(mid.lat, mid.lon, a->field_ft, NF_MODEL_YEAR), 1);
}

int sbx_apt_unsaid(const sbx_apt *a, int what)
{
    int not = 0;
    what &= a->unsaid;
    if (what == 0)
        return 0;
    not |= strcmp(a->icao, NEW_ICAO) != 0 ? SBX_APT_UNSAID_ICAO : 0;
    not |= a->field_ft != 0 ? SBX_APT_UNSAID_ELEVATION : 0;
    not |= a->pattern_ft != sbxt_round(a->field_ft + NEW_PATTERN_FT, SBX_DEC_NUM) ? SBX_APT_UNSAID_PATTERN_FT : 0;
    not |= a->pattern_nm != NEW_PATTERN_NM ? SBX_APT_UNSAID_PATTERN_NM : 0;
    not |= a->climb_props_ft != NEW_PROPS_FT ? SBX_APT_UNSAID_CLIMB_PROPS : 0;
    not |= a->climb_jets_ft != NEW_JETS_FT ? SBX_APT_UNSAID_CLIMB_JETS : 0;
    not |= strcmp(a->jets, NEW_JETS) != 0 ? SBX_APT_UNSAID_JETS : 0;
    not |= strcmp(a->turboprops, NEW_TURBOPROPS) != 0 ? SBX_APT_UNSAID_TURBOPROPS : 0;
    not |= strcmp(a->registration, NEW_REGISTRATION) != 0 ? SBX_APT_UNSAID_REGISTRATION : 0;
    if ((what & SBX_APT_UNSAID_VARIATION) && a->magvar != nf_model_variation(a))
        not |= SBX_APT_UNSAID_VARIATION;
    return what & ~not;
}

static void surface_free(sbx_surface *s)
{
    free(s->pt);
    free(s->lead);
    free(s->extra);
    memset(s, 0, sizeof *s);
}

void sbx_apt_free(sbx_apt *a)
{
    size_t i;
    for (i = 0; i < a->ns; i++)
        surface_free(&a->s[i]);
    for (i = 0; i < a->nring; i++) {
        free(a->ring[i].pt);
        free(a->ring[i].extra);
    }
    for (i = 0; i < a->nfreq; i++)
        free(a->freq[i].extra);
    free(a->s);
    free(a->ring);
    free(a->lead);
    free(a->extra);
    sbx_apt_init(a);
}

/* *dst = a copy of s (NULL stays NULL). 0 or -1. */
static int copy_text(char **dst, const char *s)
{
    *dst = NULL;
    return s == NULL || (*dst = sbxt_dup(s, strlen(s))) != NULL ? 0 : -1;
}

static int copy_points(sbx_pt **dst, const sbx_pt *src, size_t n)
{
    *dst = NULL;
    if (n == 0)
        return 0;
    if ((*dst = malloc(n * sizeof **dst)) == NULL)
        return -1;
    memcpy(*dst, src, n * sizeof **dst);
    return 0;
}

static int surface_copy(sbx_surface *dst, const sbx_surface *src)
{
    *dst = *src;
    dst->pt = NULL;
    dst->lead = dst->extra = NULL;
    dst->cappt = src->npt;
    if (copy_points(&dst->pt, src->pt, src->npt) != 0 || copy_text(&dst->lead, src->lead) != 0 ||
        copy_text(&dst->extra, src->extra) != 0) {
        surface_free(dst);
        return -1;
    }
    return 0;
}

int sbx_apt_copy(sbx_apt *dst, const sbx_apt *src)
{
    size_t i;
    *dst = *src;
    dst->s = NULL;
    dst->ring = NULL;
    dst->ns = dst->caps = dst->nring = 0;
    dst->lead = dst->extra = NULL;
    for (i = 0; i < src->nfreq; i++)
        dst->freq[i].extra = NULL;
    if (copy_text(&dst->lead, src->lead) != 0 || copy_text(&dst->extra, src->extra) != 0)
        goto fail;
    for (i = 0; i < src->nfreq; i++)
        if (copy_text(&dst->freq[i].extra, src->freq[i].extra) != 0)
            goto fail;
    if (src->ns > 0) {
        if ((dst->s = malloc(src->ns * sizeof *dst->s)) == NULL)
            goto fail;
        dst->caps = src->ns;
        for (i = 0; i < src->ns; i++, dst->ns++)
            if (surface_copy(&dst->s[i], &src->s[i]) != 0)
                goto fail;
    }
    if (src->nring > 0) {
        if ((dst->ring = malloc(src->nring * sizeof *dst->ring)) == NULL)
            goto fail;
        for (i = 0; i < src->nring; i++, dst->nring++) {
            dst->ring[i] = src->ring[i];
            dst->ring[i].extra = NULL;
            if (copy_points(&dst->ring[i].pt, src->ring[i].pt, src->ring[i].npt) != 0)
                goto fail;
            if (copy_text(&dst->ring[i].extra, src->ring[i].extra) != 0) {
                dst->nring++;
                goto fail;
            }
        }
    }
    return 0;
fail:
    sbx_apt_free(dst);
    return -1;
}

/* ---- the same? As far as it would be written the same. --------------------- */

static int same_num(double a, double b, int dec) { return sbxt_round(a, dec) == sbxt_round(b, dec); }

static int same_points(const sbx_pt *a, size_t na, const sbx_pt *b, size_t nb)
{
    size_t i;
    if (na != nb)
        return 0;
    for (i = 0; i < na; i++)
        if (!same_num(a[i].lat, b[i].lat, SBX_DEC_PT) || !same_num(a[i].lon, b[i].lon, SBX_DEC_PT))
            return 0;
    return 1;
}

static int same_surface(const sbx_surface *a, const sbx_surface *b)
{
    int k;
    if (a->kind != b->kind || sbxt_icmp(a->name2, b->name2) != 0 ||
        (a->kind == SBX_PARKING ? strcmp(a->name, b->name) : sbxt_icmp(a->name, b->name)) != 0 ||
        !sbxt_same(a->lead, b->lead) || !sbxt_same(a->extra, b->extra) || !same_points(a->pt, a->npt, b->pt, b->npt))
        return 0;
    switch (a->kind) {
    case SBX_RUNWAY:
        for (k = 0; k < 2; k++)
            if ((a->have_displaced ? a->displaced_ft[k] : 0) != (b->have_displaced ? b->displaced_ft[k] : 0))
                return 0;
        return a->turnoff == b->turnoff && same_num(a->width_ft, b->width_ft, SBX_DEC_NUM);
    case SBX_TAXIWAY: return same_num(a->width_ft, b->width_ft, SBX_DEC_NUM);
    case SBX_HOLD: /* naming the runway says what kind it is */
        return (a->hold ? a->hold : a->hold_runway[0] ? SBX_HOLD_RUNWAY : 0) ==
                   (b->hold ? b->hold : b->hold_runway[0] ? SBX_HOLD_RUNWAY : 0) &&
               sbxt_icmp(a->hold_runway, b->hold_runway) == 0;
    default:
        return a->have_heading == b->have_heading &&
               (!a->have_heading || same_num(a->heading, b->heading, SBX_DEC_NUM)) && a->size == b->size &&
               a->use == b->use && strcmp(a->airlines, b->airlines) == 0;
    }
}

int sbxt_order(const sbx_apt *a, int *out)
{
    static const sbx_kind kinds[] = {SBX_RUNWAY, SBX_TAXIWAY, SBX_HOLD, SBX_PARKING};
    unsigned char *done = calloc(a->ns ? a->ns : 1u, 1);
    size_t k, i, n = 0;
    if (done == NULL)
        return -1;
    for (k = 0; k < sizeof kinds / sizeof kinds[0]; k++) {
        for (i = 0; i < a->ns; i++) {
            int j = (int)i;
            if (a->s[i].kind != kinds[k] || done[i])
                continue;
            do {
                done[j] = 1;
                out[n++] = j;
            } while (kinds[k] == SBX_TAXIWAY && (j = sbx_apt_next_part(a, j)) >= 0);
        }
    }
    free(done);
    return 0;
}

static int same_surfaces(const sbx_apt *a, const sbx_apt *b)
{
    int *oa, *ob, same = 0;
    size_t i;
    if (a->ns != b->ns)
        return 0;
    oa = malloc((a->ns + 1u) * sizeof *oa);
    ob = malloc((b->ns + 1u) * sizeof *ob);
    if (oa != NULL && ob != NULL && sbxt_order(a, oa) == 0 && sbxt_order(b, ob) == 0) {
        for (i = 0; i < a->ns && same_surface(&a->s[oa[i]], &b->s[ob[i]]); i++)
            ;
        same = i == a->ns;
    }
    free(oa);
    free(ob);
    return same;
}

int sbx_apt_equal(const sbx_apt *a, const sbx_apt *b)
{
    size_t i;
    if (sbxt_icmp(a->icao, b->icao) != 0 || !same_num(a->magvar, b->magvar, SBX_DEC_VAR) ||
        !same_num(a->field_ft, b->field_ft, SBX_DEC_NUM) || !same_num(a->pattern_ft, b->pattern_ft, SBX_DEC_NUM) ||
        !same_num(a->pattern_nm, b->pattern_nm, SBX_DEC_NM) ||
        !same_num(a->climb_props_ft, b->climb_props_ft, SBX_DEC_NUM) ||
        !same_num(a->climb_jets_ft, b->climb_jets_ft, SBX_DEC_NUM) || strcmp(a->jets, b->jets) != 0 ||
        strcmp(a->turboprops, b->turboprops) != 0 || sbxt_icmp(a->registration, b->registration) != 0 ||
        !sbxt_same(a->lead, b->lead) || !sbxt_same(a->extra, b->extra) || strcmp(a->name, b->name) != 0 ||
        strcmp(a->credits.source, b->credits.source) != 0 || strcmp(a->credits.license, b->credits.license) != 0 ||
        strcmp(a->credits.authors, b->credits.authors) != 0 || a->nfreq != b->nfreq || a->nring != b->nring ||
        sbx_apt_unsaid(a, SBX_APT_UNSAID) != sbx_apt_unsaid(b, SBX_APT_UNSAID))
        return 0;
    for (i = 0; i < a->nfreq; i++)
        if (a->freq[i].khz != b->freq[i].khz || strcmp(a->freq[i].name, b->freq[i].name) != 0 ||
            !sbxt_same(a->freq[i].extra, b->freq[i].extra))
            return 0;
    for (i = 0; i < a->nring; i++)
        if (!a->ring[i].hole != !b->ring[i].hole || !sbxt_same(a->ring[i].extra, b->ring[i].extra) ||
            !same_points(a->ring[i].pt, a->ring[i].npt, b->ring[i].pt, b->ring[i].npt))
            return 0;
    return same_surfaces(a, b);
}

void sbx_credits_text(const sbx_credits *c, text_lang lang, char *out, size_t cap)
{
    if (c->source[0] == '\0' && c->authors[0] == '\0')
        sbxt_copy(out, cap, slice_cstr(""));
    else if (c->source[0] == '\0')
        text_snprintf(out, cap, TL(lang, sweatbox_apt_credits_authors), c->authors);
    else if (c->authors[0] == '\0')
        text_snprintf(out, cap, TL(lang, sweatbox_apt_credits_source), c->source, c->license);
    else
        text_snprintf(out, cap, TL(lang, sweatbox_apt_credits_both), c->source, c->license, c->authors);
}

/* ---- names ----------------------------------------------------------------- */

static int runway_end_ok(const char *s)
{
    int n = 0, k = 0;
    if (s[0] == '0')
        return 0;
    while (k < 2 && s[k] >= '0' && s[k] <= '9')
        n = 10 * n + (s[k++] - '0');
    if (n < 1 || n > 36)
        return 0;
    if (s[k] != '\0' && strchr("LRC", sbxt_up(s[k])) != NULL)
        k++;
    return s[k] == '\0';
}

const char *sbx_full_name(const sbx_surface *s, char *out, size_t cap)
{
    snprintf(out, cap, "%s%s%s", s->name, s->name2[0] != '\0' ? "/" : "", s->name2);
    return out;
}

int sbx_name_ok(sbx_kind kind, const char *name, int apt)
{
    size_t i, n = strlen(name);
    if (n == 0 || n > SBX_NAME_MAX)
        return 0;
    if (kind == SBX_RUNWAY)
        return runway_end_ok(name);
    for (i = 0; i < n; i++) {
        char c = sbxt_up(name[i]);
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || (c == '-' && !apt)))
            return 0;
    }
    if (kind == SBX_PARKING)
        return 1;
    if (apt) {
        for (i = 0; i < n && !(name[i] >= '0' && name[i] <= '9') && name[i] != '_'; i++)
            ;
        if (i == 0)
            return 0;
        for (; i < n; i++)
            if (name[i] < '0' || name[i] > '9')
                return 0;
        return 1;
    }
    /* a command could not name these: "taxi a hs 27", "taxi a 09" */
    return sbxt_icmp(name, "HS") != 0 && !runway_end_ok(name[0] == '0' ? name + 1 : name);
}

int sbxt_free_name(const sbx_apt *a, sbx_kind kind, const char *base, int apt, char *out, size_t cap)
{
    char stem[SBX_NAME_MAX + 1];
    size_t n = 0, i;
    int k, digit;
    for (i = 0; base[i] != '\0' && n + 5u < sizeof stem; i++) {
        char c = kind == SBX_PARKING ? base[i] : sbxt_up(base[i]), u = sbxt_up(c);
        if ((u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || c == '_' || (c == '-' && !apt))
            stem[n++] = c;
    }
    stem[n] = '\0';
    digit = n > 0 && stem[n - 1] >= '0' && stem[n - 1] <= '9';
    for (k = 1; k < 1000; k++) {
        if (k == 1)
            snprintf(out, cap, "%s", stem);
        else
            snprintf(out, cap, "%s%s%d", stem, digit && kind == SBX_PARKING ? "_" : "", k);
        if (sbx_name_ok(kind, out, apt) && sbx_apt_find(a, (int)kind, out, NULL) < 0 &&
            (kind == SBX_PARKING ||
             sbx_apt_find(a, kind == SBX_HOLD ? SBX_TAXIWAY : SBX_HOLD, out, NULL) < 0))
            return 0;
    }
    return -1;
}

/* ---- editing --------------------------------------------------------------- */

sbx_surface *sbx_apt_add(sbx_apt *a, sbx_kind kind, const char *name, const char *name2)
{
    sbx_surface *s, neu;
    if (a->ns >= SBX_APT_MAX_SURFACES)
        return NULL;
    memset(&neu, 0, sizeof neu); /* first: the names may be those of another surface */
    neu.kind = kind;
    if (kind == SBX_PARKING)
        set_text(neu.name, sizeof neu.name, name ? name : "");
    else
        sbxt_copy_up(neu.name, sizeof neu.name, slice_cstr(name ? name : ""));
    sbxt_copy_up(neu.name2, sizeof neu.name2, slice_cstr(name2 && kind == SBX_RUNWAY ? name2 : ""));
    if (a->ns == a->caps) {
        size_t cap = a->caps ? 2u * a->caps : 32u;
        sbx_surface *v = realloc(a->s, cap * sizeof *v);
        if (v == NULL)
            return NULL;
        a->s = v;
        a->caps = cap;
    }
    s = &a->s[a->ns++];
    *s = neu;
    return s;
}

void sbx_apt_remove(sbx_apt *a, size_t i)
{
    if (i >= a->ns)
        return;
    surface_free(&a->s[i]);
    a->ns--;
    memmove(&a->s[i], &a->s[i + 1u], (a->ns - i) * sizeof *a->s);
}

int sbx_apt_move(sbx_apt *a, size_t from, size_t to)
{
    sbx_surface t;
    if (from >= a->ns || to >= a->ns)
        return -1;
    t = a->s[from];
    if (from < to)
        memmove(&a->s[from], &a->s[from + 1u], (to - from) * sizeof t);
    else
        memmove(&a->s[to + 1u], &a->s[to], (from - to) * sizeof t);
    a->s[to] = t;
    return 0;
}

int sbx_surface_insert(sbx_surface *s, size_t at, sbx_pt p)
{
    if (at > s->npt || s->npt >= SBX_APT_MAX_POINTS)
        return -1;
    if (s->npt == s->cappt || s->pt == NULL) {
        size_t cap = s->npt ? 2u * s->npt : 4u;
        sbx_pt *v = realloc(s->pt, cap * sizeof *v);
        if (v == NULL)
            return -1;
        s->pt = v;
        s->cappt = cap;
    }
    memmove(&s->pt[at + 1u], &s->pt[at], (s->npt - at) * sizeof p);
    s->pt[at] = p;
    s->npt++;
    return 0;
}

void sbx_surface_remove(sbx_surface *s, size_t at)
{
    if (at >= s->npt)
        return;
    s->npt--;
    memmove(&s->pt[at], &s->pt[at + 1u], (s->npt - at) * sizeof *s->pt);
}

void sbx_surface_reverse(sbx_surface *s)
{
    char t[sizeof s->name];
    size_t i;
    int d;
    for (i = 0; i < s->npt / 2u; i++) {
        sbx_pt p = s->pt[i];
        s->pt[i] = s->pt[s->npt - 1u - i];
        s->pt[s->npt - 1u - i] = p;
    }
    if (s->kind != SBX_RUNWAY)
        return;
    memcpy(t, s->name, sizeof t);
    memcpy(s->name, s->name2, sizeof t);
    memcpy(s->name2, t, sizeof t);
    d = s->displaced_ft[0];
    s->displaced_ft[0] = s->displaced_ft[1];
    s->displaced_ft[1] = d;
    nj_swap_ends(&s->extra);
    /* the same side of the runway, seen from the other end */
    if (s->turnoff != SBX_TURNOFF_NONE)
        s->turnoff = s->turnoff == SBX_TURNOFF_LEFT ? SBX_TURNOFF_RIGHT : SBX_TURNOFF_LEFT;
}

/* ---- finding --------------------------------------------------------------- */

static int find_kind(const sbx_apt *a, sbx_kind kind, const char *name, int *end)
{
    size_t i;
    if (kind == SBX_RUNWAY)
        while (name[0] == '0' && name[1] != '\0') /* "09L" */
            name++;
    for (i = 0; i < a->ns; i++) {
        const sbx_surface *s = &a->s[i];
        int e;
        if (s->kind != kind)
            continue;
        if (sbxt_icmp(s->name, name) == 0)
            e = 0;
        else if (kind == SBX_RUNWAY && sbxt_icmp(s->name2, name) == 0)
            e = 1;
        else
            continue;
        if (end != NULL)
            *end = e;
        return (int)i;
    }
    return -1;
}

int sbx_apt_find(const sbx_apt *a, int kind, const char *name, int *end)
{
    static const sbx_kind order[] = {SBX_RUNWAY, SBX_TAXIWAY, SBX_HOLD, SBX_PARKING};
    size_t k;
    if (end != NULL)
        *end = 0;
    if (name == NULL || name[0] == '\0')
        return -1;
    for (k = 0; k < sizeof order / sizeof order[0]; k++) {
        int i;
        if ((kind == 0 || kind == (int)order[k]) && (i = find_kind(a, order[k], name, end)) >= 0)
            return i;
    }
    return -1;
}

int sbx_apt_next_part(const sbx_apt *a, int i)
{
    size_t k;
    if (i < 0 || (size_t)i >= a->ns || a->s[i].kind != SBX_TAXIWAY)
        return -1;
    for (k = (size_t)i + 1u; k < a->ns; k++)
        if (a->s[k].kind == SBX_TAXIWAY && sbxt_icmp(a->s[k].name, a->s[i].name) == 0)
            return (int)k;
    return -1;
}

int sbx_apt_runway(const sbx_apt *a, const char *end, sbx_runway *out)
{
    const sbx_surface *s;
    double dis;
    memset(out, 0, sizeof *out);
    out->surface = sbx_apt_find(a, SBX_RUNWAY, end, &out->end);
    if (out->surface < 0)
        return -1;
    s = &a->s[out->surface];
    if (s->npt < 2)
        return -1;
    out->start = s->pt[out->end ? s->npt - 1u : 0];
    out->stop = s->pt[out->end ? 0 : s->npt - 1u];
    out->course = sbx_bearing(out->start, out->stop);
    out->length_ft = sbx_dist_ft(out->start, out->stop);
    dis = s->have_displaced ? s->displaced_ft[out->end] : 0;
    if (dis < 0 || dis >= out->length_ft)
        dis = 0;
    out->threshold = dis > 0 ? sbx_offset(out->start, out->course, dis * sbx_dist_nm(out->start, out->stop) /
                                          out->length_ft) : out->start;
    return 0;
}

int sbx_apt_centre(const sbx_apt *a, sbx_pt *out)
{
    int kind;
    for (kind = SBX_RUNWAY; kind >= 0; kind -= SBX_RUNWAY) { /* the runways, else everything */
        double lat = 0, lon = 0;
        sbx_pt o = {0, 0};
        size_t i, k, n = 0;
        for (i = 0; i < a->ns; i++) {
            const sbx_surface *s = &a->s[i];
            if (s->npt == 0 || (kind != 0 && (int)s->kind != kind))
                continue;
            for (k = 0; k < s->npt; k += s->npt > 1u ? s->npt - 1u : 1u) { /* its ends */
                if (n++ == 0)
                    o = s->pt[k];
                lat += s->pt[k].lat - o.lat;
                lon += sbx_angle(0, s->pt[k].lon - o.lon);
            }
        }
        if (n > 0) {
            out->lat = o.lat + lat / (double)n;
            out->lon = sbx_angle(0, o.lon + lon / (double)n);
            return 0;
        }
    }
    return -1;
}

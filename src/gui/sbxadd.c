/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The form for new aircraft without a window. See sbxadd.h. */
#include "gui/sbxadd.h"

#include <math.h>
#include <string.h>

#include "gui/model.h"
#include "sweatbox/sim.h"
#include "sweatbox/types.h"
#include "text/gui.h"

#define STAND_FT 60.0        /* that near to a stand it is taken: sweatbox/gen.c */
#define FINAL_NM 60.0        /* farther out nobody is counted as on final */

static const struct {
    char rules, weight, engine;
    char mix;                /* its letter for `arrivals` and `departures`, 0: they have none for it */
    text_ref name;
} KIND[SBA_KINDS] = {
    {'I', 'L', 'J', 'j', TR(gui_sweatbox_add_airliner)},   {'I', 'H', 'J', 0, TR(gui_sweatbox_add_heavy)},
    {'I', 'L', 'T', 't', TR(gui_sweatbox_add_regional)},   {'I', 'M', 'J', 0, TR(gui_sweatbox_add_business)},
    {'V', 'S', 'P', 'p', TR(gui_sweatbox_add_light)},      {'V', 'S', 'H', 'h', TR(gui_sweatbox_add_helicopter)},
    {'I', 'L', 'J', 0, TR(gui_sweatbox_add_mixed)},        {'I', 'S', 'J', 0, TR(gui_sweatbox_add_light_jet)},
    {'I', 'S', 'T', 0, TR(gui_sweatbox_add_turboprop)},    {'I', 'M', 'T', 0, TR(gui_sweatbox_add_commuter)},
};

static void copy(char *dst, size_t cap, const char *src)
{
    gm_str s;
    gm_str_init(&s, dst, cap);
    gm_str_puts(&s, src);
}

const char *sba_kind_name(int kind) { return kind >= 0 && kind < SBA_KINDS ? text_get(text_lang_now, KIND[kind].name) : ""; }

void sba_kind_like(int kind, char *out, size_t cap)
{
    const sbx_type *a = NULL, *b = NULL;
    size_t i;
    gm_str s;
    gm_str_init(&s, out, cap);
    if (kind < 0 || kind >= SBA_KINDS || kind == SBA_MIXED)
        return;
    for (i = 0; i < sbx_type_count(); i++) {
        const sbx_type *t = sbx_type_at(i);
        if (t->weight != KIND[kind].weight || t->engine != KIND[kind].engine || t->common == 0)
            continue;
        if (a == NULL || t->common > a->common) {
            b = a;
            a = t;
        } else if (b == NULL || t->common > b->common)
            b = t;
    }
    if (a != NULL)
        gm_str_puts(&s, a->icao);
    if (b != NULL) {
        gm_str_puts(&s, ", ");
        gm_str_puts(&s, b->icao);
    }
}

int sba_kind_of(const char *type)
{
    const sbx_type *t = sbx_type_find(type);
    int k;
    for (k = 0; t != NULL && k < SBA_KINDS; k++)
        if (k != SBA_MIXED && KIND[k].weight == t->weight && KIND[k].engine == t->engine)
            return k;
    return -1;
}

/* What `add` is told: the type itself counts before the kind. */
static void what(const sba_form *f, char *rules, char *weight, char *engine)
{
    const sbx_type *t = f->type[0] != '\0' ? sbx_type_find(f->type) : NULL;
    int k = f->kind >= 0 && f->kind < SBA_KINDS ? f->kind : SBA_AIRLINER;
    *weight = t != NULL ? t->weight : KIND[k].weight;
    *engine = t != NULL ? t->engine : KIND[k].engine;
    *rules = f->rules != 0 ? f->rules : t != NULL ? (*engine == 'P' || *engine == 'H' ? 'V' : 'I') : KIND[k].rules;
}

char sba_rules(const sba_form *f)
{
    char r, w, e;
    what(f, &r, &w, &e);
    return r;
}

static double longest_ft(const sbx_apt *a)
{
    double most = 0.0;
    size_t i;
    sbx_runway r;
    for (i = 0; a != NULL && i < a->ns; i++)
        if (a->s[i].kind == SBX_RUNWAY && sbx_apt_runway(a, a->s[i].name, &r) == 0)
            most = fmax(most, r.length_ft);
    return most;
}

int sba_usual_kind(const sbx_apt *a)
{
    double ft = longest_ft(a);
    return ft <= 0.0 || ft > 6000.0 ? SBA_AIRLINER : ft > 4000.0 ? SBA_REGIONAL : SBA_LIGHT; /* as `arrivals` without a mix */
}

void sba_usual_inbound(const sbx_apt *a, char rules, double *miles, int *alt)
{
    double field = a != NULL ? a->field_ft : 0.0;
    *miles = rules == 'V' ? 8.0 : 20.0;
    *alt = rules == 'V' ? (int)(floor((field + 2499.0) / 500.0) * 500.0) : (int)(floor((field + 5999.0) / 1000.0) * 1000.0);
}

/* ---- where ------------------------------------------------------------------------------------ */

static int on_its_way_in(const v2_sbx_aircraft *a)
{
    return a->st == SBX_ST_FINAL || a->st == SBX_ST_LANDING || a->st == SBX_ST_BASE || a->st == SBX_ST_DOWNWIND || a->st == SBX_ST_CROSSWIND ||
           a->st == SBX_ST_FLYING;
}

/* Does it belong to this airport? Another one of the session can have a runway or a stand of the same name. */
static int of(const sbx_apt *a, const v2_sbx_aircraft *ac) { return ac->at[0] == '\0' || a->icao[0] == '\0' || strcmp(ac->at, a->icao) == 0; }

int sba_runway(const sbx_apt *a, const v2_sbx_aircraft *ac, size_t n, int landing, char rules, char out[SBX_NAME_MAX + 1])
{
    size_t i, k;
    int e, most = 0;
    double ft = 0.0;
    sbx_runway r;
    out[0] = '\0';
    for (i = 0; a != NULL && i < a->ns; i++)
        for (e = 0; a->s[i].kind == SBX_RUNWAY && e < 2; e++) {
            const char *name = e ? a->s[i].name2 : a->s[i].name;
            int score = 0;
            for (k = 0; k < n && name[0] != '\0'; k++)
                if (strcmp(ac[k].runway, name) == 0 && of(a, &ac[k]))
                    score += on_its_way_in(&ac[k]) != (landing != 0) ? 1 : (char)ac[k].rules == rules ? 1000 : 30; /* the rest: better than nothing */
            if (score > most) {
                most = score;
                copy(out, SBX_NAME_MAX + 1, name);
            }
        }
    if (most > 0)
        return most >= 1000 ? 2 : 1;
    for (i = 0; a != NULL && i < a->ns; i++)
        if (a->s[i].kind == SBX_RUNWAY && sbx_apt_runway(a, a->s[i].name, &r) == 0 && r.length_ft > ft + 1.0) {
            ft = r.length_ft;
            copy(out, SBX_NAME_MAX + 1, a->s[i].name);
        }
    return 0;
}

static int lands(const sbx_air_entry *e, char rules)
{
    return e->is_ac && e->ac.at == SBX_AT_FINAL && e->ac.at_name[0] != '\0' && (e->ac.rules == 'I') == (rules == 'I');
}

int sba_air_runway(const sbx_air *a, char rules, char out[SBX_NAME_MAX + 1])
{
    int most = 0, k;
    size_t i, q;
    out[0] = '\0';
    for (i = 0; i < a->n; i++) {
        for (k = 0, q = 0; q < a->n && lands(&a->e[i], rules); q++)
            k += lands(&a->e[q], rules) && strcmp(a->e[q].ac.at_name, a->e[i].ac.at_name) == 0;
        if (k > most) {
            most = k;
            copy(out, SBX_NAME_MAX + 1, a->e[i].ac.at_name);
        }
    }
    return most;
}

static sbx_pt place(const v2_sbx_aircraft *a)
{
    sbx_pt p;
    p.lat = a->lat_e7 / 1e7;
    p.lon = a->lon_e7 / 1e7;
    return p;
}

int sba_stand_free(const sbx_apt *a, const v2_sbx_aircraft *ac, size_t n, size_t surface)
{
    const sbx_surface *s = &a->s[surface];
    size_t k;
    for (k = 0; k < n; k++)
        if (ac[k].on_ground && ((of(a, &ac[k]) && strcmp(ac[k].on, s->name) == 0) || (s->npt > 0 && sbx_dist_ft(place(&ac[k]), s->pt[0]) < STAND_FT)))
            return 0;
    return s->kind == SBX_PARKING;
}

/* How well a stand suits it, < 0: not at all. The simulation knows more (its airlines, and who is on the way there). */
static int suits(const sbx_apt *a, const v2_sbx_aircraft *ac, size_t n, size_t surface, const sbx_type *t)
{
    const sbx_surface *s = &a->s[surface];
    int score = 20;
    size_t k;
    if (!sba_stand_free(a, ac, n, surface) || (s->size != 0 && sbx_type_size(t) > s->size) || (s->use == SBX_USE_HELICOPTER && t->engine != 'H'))
        return -1;
    for (k = 0; k < n && s->npt > 0; k++) { /* wing to wing with the one beside it */
        double ft = ac[k].on_ground ? sbx_dist_ft(place(&ac[k]), s->pt[0]) : 1e9;
        if (ft < 400.0 && ft < 0.5 * (t->span_ft + sbx_type_like(ac[k].type, (char)ac[k].engine, (char)ac[k].weight)->span_ft) + 5.0)
            return -1;
    }
    if (s->size != 0)
        score -= s->size - sbx_type_size(t); /* the large ones stay free for those who need them */
    switch (s->use) {
    case SBX_USE_MILITARY:
    case SBX_USE_CARGO: score -= 10; break;
    case SBX_USE_GA: score += t->weight == 'S' || t->weight == 'M' ? 6 : -15; break;
    case SBX_USE_AIRLINE: score += t->weight == 'L' || t->weight == 'H' ? 6 : -8; break;
    case SBX_USE_HELICOPTER: score += 10; break;
    default: break;
    }
    return score;
}

/* The best stand that is free and not `taken`, or -1. */
static long next_stand(const sbx_apt *a, const v2_sbx_aircraft *ac, size_t n, const sbx_type *t, const long *taken, int ntaken)
{
    long best = -1;
    int most = -1, k, q;
    size_t i;
    for (i = 0; a != NULL && i < a->ns; i++) {
        if (a->s[i].kind != SBX_PARKING || a->s[i].name[0] == '\0')
            continue;
        for (k = 0; k < ntaken && taken[k] != (long)i; k++) {}
        if (k < ntaken || (q = suits(a, ac, n, i, t)) <= most)
            continue;
        most = q;
        best = (long)i;
    }
    return best;
}

/* So far out it is behind the last one on that final, also when it is the faster one. */
static double behind(const sbx_apt *a, const v2_sbx_aircraft *ac, size_t n, const char *runway, const sbx_type *t, double gap)
{
    double nm = t->engine == 'J' || t->engine == 'T' ? 8.0 : 4.0;
    sbx_runway r;
    size_t k;
    if (sbx_apt_runway(a, runway, &r) != 0)
        return nm;
    for (k = 0; k < n; k++) {
        double d;
        if (ac[k].on_ground || ac[k].st != SBX_ST_FINAL || strcmp(ac[k].runway, runway) != 0 || !of(a, &ac[k]))
            continue;
        d = sbx_dist_nm(place(&ac[k]), r.threshold);
        if (d < FINAL_NM)
            nm = fmax(nm, fmax(d, d * t->final_kt / sbx_type_like(ac[k].type, (char)ac[k].engine, (char)ac[k].weight)->final_kt) + gap);
    }
    return ceil(nm * 2.0 - 1e-6) / 2.0;
}

double sba_first(const sba_form *f, const sbx_apt *a, const v2_sbx_aircraft *ac, size_t n)
{
    char r, w, e;
    double nm = 8.0;
    int alt;
    what(f, &r, &w, &e);
    if (f->miles > 0.0 || a == NULL)
        return f->miles > 0.0 ? f->miles : nm;
    if (f->how == SBA_FINAL)
        return behind(a, ac, n, f->runway, sbx_type_like(f->type, e, w), f->gap);
    sba_usual_inbound(a, r, &nm, &alt);
    return nm;
}

const char *sba_next_stand(const sba_form *f, const sbx_apt *a, const v2_sbx_aircraft *ac, size_t n)
{
    char r, w, e;
    long at;
    what(f, &r, &w, &e);
    at = next_stand(a, ac, n, sbx_type_like(f->type, e, w), NULL, 0);
    return at < 0 ? "" : a->s[at].name;
}

/* ---- the commands ------------------------------------------------------------------------------- */

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

static void puts_lower(gm_str *s, const char *z)
{
    for (; *z != '\0'; z++)
        gm_str_putc(s, lower(*z));
}

static void miles(gm_str *s, double nm) { gm_str_fixed(s, nm, nm == floor(nm) ? 0 : 1); }

/* "28R 8" at the airport that has to be named: "ksfo/28R 8"; "@101": "@ksfo/101". */
static void at_airport(gm_str *s, const sba_form *f, const char *where)
{
    if (f->airport[0] != '\0') {
        if (where[0] == '@')
            gm_str_putc(s, *where++);
        puts_lower(s, f->airport);
        gm_str_putc(s, '/');
    }
    puts_lower(s, where);
}

static void one(gm_str *s, const sba_form *f, const char *where)
{
    char r, w, e;
    what(f, &r, &w, &e);
    gm_str_puts(s, "add ");
    gm_str_putc(s, lower(r));
    gm_str_putc(s, ' ');
    gm_str_putc(s, lower(w));
    gm_str_putc(s, ' ');
    gm_str_putc(s, lower(e));
    gm_str_putc(s, ' ');
    at_airport(s, f, where);
    if (f->type[0] != '\0') {
        gm_str_putc(s, ' ');
        gm_str_puts(s, f->type);
    }
}

void sba_one(const sba_form *f, const char *where, char *out, size_t cap)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    one(&s, f, where);
}

/* Do `arrivals` and `departures` make what was asked for? The letter, ' ': without one; 0: they do not. */
static char stream(const sba_form *f, const sbx_apt *a)
{
    char m = KIND[f->kind].mix;
    if (f->type[0] != '\0' || (f->rules != 0 && f->rules != KIND[f->kind].rules) || (f->kind == SBA_MIXED && f->rules != 0))
        return 0;
    if (f->kind == SBA_MIXED)
        return ' ';
    if ((m == 'j' && a->jets[0] == '\0') || (m == 't' && a->turboprops[0] == '\0'))
        return 0; /* without airlines these would be private ones */
    return m;
}

int sba_lines(const sba_form *in, const sbx_apt *a, const v2_sbx_aircraft *ac, size_t n, char *out, size_t cap)
{
    sba_form f = *in;
    long taken[SBA_MOST];
    char mix, r, w, e, where[64];
    int i, k = 0, count = in->count < 1 ? 1 : in->count > SBA_MOST ? SBA_MOST : in->count;
    double nm = sba_first(in, a, ac, n);
    gm_str s, p;
    gm_str_init(&s, out, cap);
    if (a == NULL || f.kind < 0 || f.kind >= SBA_KINDS)
        return 0;
    mix = stream(&f, a);
    if (f.how == SBA_FINAL && f.runway[0] == '\0')
        return 0;
    if (f.how != SBA_INBOUND && mix != 0 && f.stand[0] == '\0' && !(f.how == SBA_FINAL && f.miles > 0.0) && (count > 1 || mix == ' ')) {
        size_t q;
        for (q = 0; f.how == SBA_STAND && q < a->ns && !sba_stand_free(a, ac, n, q); q++) {}
        if (f.how == SBA_STAND && q == a->ns)
            return 0;
        gm_str_puts(&s, f.how == SBA_STAND ? "departures " : "arrivals ");
        if (f.how == SBA_FINAL)
            at_airport(&s, &f, f.runway);
        else if (f.airport[0] != '\0')
            puts_lower(&s, f.airport);
        if (f.how == SBA_FINAL || f.airport[0] != '\0')
            gm_str_putc(&s, ' ');
        gm_str_u64(&s, (uint64_t)count);
        if (f.how == SBA_FINAL) {
            gm_str_putc(&s, ' ');
            miles(&s, f.gap);
        }
        if (mix != ' ') {
            gm_str_putc(&s, ' ');
            gm_str_putc(&s, mix);
        }
        return 1;
    }
    for (i = 0; i < count; i++) {
        if (in->kind == SBA_MIXED && in->type[0] == '\0') { /* two airliners, a regional one; or what a short runway has */
            int most = sba_usual_kind(a);
            f.kind = most == SBA_AIRLINER ? (i % 3 == 2 ? SBA_REGIONAL : SBA_AIRLINER) : most == SBA_REGIONAL && i % 3 == 2 ? SBA_LIGHT : most;
        }
        what(&f, &r, &w, &e);
        gm_str_init(&p, where, sizeof where);
        if (f.how == SBA_STAND) {
            const sbx_type *t = sbx_type_like(f.type, e, w);
            long q = -1;
            if (i == 0 && f.stand[0] != '\0')
                q = sbx_apt_find(a, SBX_PARKING, f.stand, NULL);
            else
                q = next_stand(a, ac, n, t, taken, k);
            if (q < 0)
                break;
            taken[k] = q;
            gm_str_putc(&p, '@');
            gm_str_puts(&p, a->s[q].name);
        } else if (f.how == SBA_FINAL) {
            gm_str_puts(&p, f.runway);
            gm_str_putc(&p, ' ');
            miles(&p, nm + f.gap * (double)i);
        } else {
            gm_str_putc(&p, '-');
            gm_str_zpad(&p, (uint64_t)(f.bearing > 0 ? f.bearing : 360), 3);
            gm_str_putc(&p, ' ');
            miles(&p, nm + f.gap * (double)i);
            gm_str_putc(&p, ' ');
            gm_str_u64(&p, (uint64_t)(f.alt > 0 ? f.alt : 0));
        }
        if (k++ > 0)
            gm_str_puts(&s, ";");
        one(&s, &f, where);
    }
    return k;
}

/* ---- on a route -------------------------------------------------------------------------------- */

static char upper(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c; }
static int digit(char c) { return c >= '0' && c <= '9'; }
static int letter(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

static void route_name(const char *route, char *name, size_t cap, char *middle, size_t cap2)
{
    size_t first = strcspn(route, " "), n = strlen(route), last = n;
    gm_str s, m;
    gm_str_init(&s, name, cap);
    gm_str_init(&m, middle, cap2);
    while (last > 0 && route[last - 1u] != ' ')
        last--;
    if (last <= first) {
        gm_str_puts(&s, route);
        return;
    }
    gm_str_putn(&s, route, first);
    gm_str_puts(&s, " - ");
    gm_str_puts(&s, route + last);
    if (last > first + 2u)
        gm_str_putn(&m, route + first + 1u, last - first - 2u);
}

/* "EGLL0105": an airport and a time, as a flight plan has them at both ends. */
static int timed(const char *w, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (i < 4u ? !letter(w[i]) : !digit(w[i]))
            return 0;
    return n == 8u;
}

void sba_route_clean(const char *typed, char *out, size_t cap)
{
    const char *p = typed, *q;
    size_t n;
    gm_str s;
    gm_str_init(&s, out, cap);
    for (;;) {
        while (*p != '\0' && !letter(*p) && !digit(*p)) /* blanks, line breaks, the '-' in front of a part of a flight plan */
            p++;
        if (*p == '\0')
            return;
        for (q = p; letter(*q) || digit(*q) || *q == '/' || *q == '+' || *q == '-' || *q == '*' || (*q == '.' && digit(q[1]) && q > p && digit(q[-1])); q++) {}
        n = (size_t)(q - p);
        if (timed(p, n)) {
            const char *z = q + strspn(q, " \t\r\n)");
            if (s.n == 0 || *z == '\0')
                n = 4u;
        }
        if (s.n + n + 2u > cap)
            return;
        if (s.n > 0)
            gm_str_putc(&s, ' ');
        for (; n > 0; n--, p++)
            gm_str_putc(&s, upper(*p));
        p = q;
    }
}

/* "N0450F350", "M078F370": a speed and a level, at the beginning of a route. */
static int cruises(const char *w)
{
    size_t i, n = w[0] == 'M' ? 4u : 5u;
    if (w[0] != 'N' && w[0] != 'K' && w[0] != 'M')
        return 0;
    for (i = 1; i < n; i++)
        if (!digit(w[i]))
            return 0;
    return (w[n] == 'F' || w[n] == 'A' || w[n] == 'S' || w[n] == 'M') && digit(w[n + 1u]);
}

void sba_route_name(const char *route, char *name, size_t cap, char *middle, size_t cap2)
{
    route += cruises(route) ? strcspn(route, " ") : 0u;
    route += *route == ' ';
    route_name(route, name, cap, middle, cap2);
}

int sba_place_parts(const char *place, char name[12], double *nm)
{
    size_t n = strlen(place), k = n;
    char z[8];
    name[0] = '\0';
    *nm = 0.0;
    if (n > 1u && place[n - 1u] == '%') {
        if (n > sizeof z)
            return 0;
        copy(z, n, place);
        return slice_to_double(slice_cstr(z), nm) == 0 && *nm >= 0.0 && *nm <= 100.0;
    }
    while (k > 0 && (digit(place[k - 1u]) || place[k - 1u] == '.'))
        k--;
    if (k > 1u && k < n && (place[k - 1u] == '-' || place[k - 1u] == '+')) {
        if (n - k >= sizeof z)
            return 0;
        copy(z, sizeof z, place + k);
        if (slice_to_double(slice_cstr(z), nm) != 0 || *nm > 500.0)
            return 0;
        *nm = place[k - 1u] == '-' ? -*nm : *nm;
        n = k - 1u;
    }
    if (n < 2u || n >= 12u)
        return 0;
    copy(name, n + 1u, place);
    for (k = 0; k < n; k++)
        if (!letter(name[k]) && !digit(name[k]))
            return 0;
    return 1;
}

int sba_place_read(const char *typed, char out[SBA_PLACE])
{
    char name[12];
    double nm;
    size_t i, n = 0;
    out[0] = '\0';
    for (i = 0; typed[i] != '\0'; i++) {
        if (typed[i] == ' ')
            continue; /* "LUMIX - 20" */
        if (n + 1u >= SBA_PLACE)
            return 0;
        out[n++] = upper(typed[i]);
    }
    out[n] = '\0';
    return sba_place_parts(out, name, &nm);
}

int sba_place_at(const sbx_along *w, double nm, char out[SBA_PLACE])
{
    size_t i, k;
    double left;
    gm_str s;
    out[0] = '\0';
    nm = nm < w->least ? w->least : nm > w->most ? w->most : nm;
    for (i = 0; i < w->n; i++) {
        const sbx_along_pt *p = &w->p[i];
        char name[12];
        double off;
        if (p->name[0] == '\0' || p->nm < nm - 0.5 || p->nm < w->least || sba_place_parts(p->name, name, &off) == 0 || strcmp(name, p->name) != 0)
            continue;
        for (k = 0; k < i && strcmp(w->p[k].name, p->name) != 0; k++) {} /* one that comes twice is the first of them */
        if (k == i)
            break;
    }
    if (i == w->n)
        return -1;
    left = floor(w->p[i].nm - nm + 0.5);
    gm_str_init(&s, out, SBA_PLACE);
    gm_str_puts(&s, w->p[i].name);
    if (left >= 1.0) {
        gm_str_putc(&s, '-');
        gm_str_fixed(&s, left, 0);
    }
    return 0;
}

int sba_route_line(const sba_form *f, const char *as, char *out, size_t cap)
{
    char way[SBA_WAY];
    int many = f->count > 1;
    gm_str s;
    sba_route_clean(f->route, way, sizeof way);
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, many ? "arrivals " : "add ");
    if (!f->fits && !many) { /* one that flies by a route flies IFR */
        char r, w, e;
        what(f, &r, &w, &e);
        gm_str_puts(&s, "i ");
        gm_str_putc(&s, lower(w));
        gm_str_putc(&s, ' ');
        gm_str_putc(&s, lower(e));
        gm_str_putc(&s, ' ');
    }
    if (f->place[0] != '\0') {
        puts_lower(&s, f->place);
        gm_str_putc(&s, ' ');
    }
    if (many) {
        gm_str_u64(&s, (uint64_t)(f->count > SBA_MOST ? SBA_MOST : f->count));
        gm_str_putc(&s, ' ');
        miles(&s, f->gap);
        gm_str_putc(&s, ' ');
    }
    if (f->alt >= 0) {
        if (f->alt >= 18000 && f->alt % 100 == 0) {
            gm_str_puts(&s, "fl");
            gm_str_u64(&s, (uint64_t)(f->alt / 100));
        } else
            gm_str_u64(&s, (uint64_t)f->alt);
        gm_str_putc(&s, ' ');
    }
    if (as[0] == '\0' && !f->fits) {
        char r, w, e, mix = f->type[0] == '\0' && f->kind >= 0 && f->kind < SBA_KINDS ? KIND[f->kind].mix : 0;
        what(f, &r, &w, &e);
        if (many && mix != 0)
            gm_str_putc(&s, mix);
        else if (many || f->type[0] != '\0') /* there is no letter for that kind: one that is often seen */
            puts_lower(&s, f->type[0] != '\0' ? f->type : sbx_type_like("", e, w)->icao);
        if (many || f->type[0] != '\0')
            gm_str_putc(&s, ' ');
    }
    if (as[0] != '\0') {
        gm_str_puts(&s, "as ");
        puts_lower(&s, as);
        gm_str_putc(&s, ' ');
    }
    gm_str_puts(&s, "rte ");
    puts_lower(&s, way);
    if (s.n + 1u < cap && s.n <= SBX_LINE_MAX)
        return 1;
    out[0] = '\0';
    return 0;
}

int sba_used_at(const char *list, int i, char *out, size_t cap)
{
    size_t n;
    gm_str s;
    gm_str_init(&s, out, cap);
    for (; i > 0 && *list != '\0'; i--) {
        list += strcspn(list, "|");
        list += *list == '|';
    }
    n = strcspn(list, "|");
    gm_str_putn(&s, list, n);
    return n > 0;
}

void sba_used_put(char *list, size_t cap, const char *route)
{
    char was[SBA_USED * SBA_WAY], z[SBA_WAY], clean[SBA_WAY];
    int i, k = 1;
    gm_str s;
    sba_route_clean(route, clean, sizeof clean);
    if (clean[0] == '\0')
        return;
    copy(was, sizeof was, list);
    gm_str_init(&s, list, cap);
    gm_str_puts(&s, clean);
    for (i = 0; k < SBA_USED && sba_used_at(was, i, z, sizeof z); i++) {
        if (strcmp(z, clean) == 0 || s.n + strlen(z) + 2u > cap)
            continue;
        gm_str_putc(&s, '|');
        gm_str_puts(&s, z);
        k++;
    }
}

static int in_name(char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'; }

long sba_named(const char *text, const char *callsign)
{
    size_t n = strlen(callsign);
    const char *p = text;
    while (n > 0 && (p = strstr(p, callsign)) != NULL) {
        if ((p == text || !in_name(p[-1])) && !in_name(p[n]))
            return (long)(p - text);
        p++;
    }
    return -1;
}

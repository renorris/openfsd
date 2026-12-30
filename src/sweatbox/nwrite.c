/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Writing openfsd's own airport and scenario files (native.h): what can be
 * worked out from the rest is not written. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/geom.h"
#include "sweatbox/native.h"
#include "sweatbox/nformat.h"
#include "sweatbox/types.h"

#define ROUNDS 16
#define PAIRS 100000u /* nor after that many pairs (sbx_join_pairs); the most that a real airport needs is 38000 */

/* ---- points that need not be said ---------------------------------------------- */

/* An airport with all its intersection points, and which points are left out
 * because reading puts them there again. */
typedef struct {
    sbx_apt a;
    unsigned char **drop;    /* of each surface: one for each point, or NULL */
    unsigned char **state;   /* and what is known about it: */
} lean;
enum { MISSING = 1, CROSSING = 2 }; /* it did not come back; it is where two lines cross, not a point of either */

static int is_way(const sbx_surface *s) { return (s->kind == SBX_RUNWAY || s->kind == SBX_TAXIWAY) && s->npt >= 2; }

static void lean_free(lean *l)
{
    size_t i;
    for (i = 0; l->drop != NULL && i < l->a.ns; i++)
        free(l->drop[i]);
    for (i = 0; l->state != NULL && i < l->a.ns; i++)
        free(l->state[i]);
    free(l->drop);
    free(l->state);
    sbx_apt_free(&l->a);
}

/* The points that are on the line between their neighbours. 0 or -1. */
static int first_guess(const sbx_surface *s, unsigned char *drop)
{
    sbx_plane pl;
    sbx_xy *p = malloc(s->npt * sizeof *p);
    size_t k;
    int rc;
    if (p == NULL)
        return -1;
    sbx_plane_init(&pl, s->pt[0]);
    for (k = 0; k < s->npt; k++)
        p[k] = sbx_to_xy(&pl, s->pt[k]);
    rc = sbx_simplify(p, s->npt, NULL, SBX_SAME_FT, drop);
    free(p);
    return rc;
}

/* Only the runways and taxiways, without the points left out. 0 or -1. */
static int without(const lean *l, sbx_apt *out)
{
    size_t i, k;
    sbx_apt_init(out);
    for (i = 0; i < l->a.ns; i++) {
        const sbx_surface *s = &l->a.s[i];
        sbx_surface *t;
        if (l->drop[i] == NULL)
            continue;
        t = sbx_apt_add(out, s->kind, s->name, s->name2);
        for (k = 0; t != NULL && k < s->npt; k++)
            if (!l->drop[i][k] && sbx_surface_insert(t, t->npt, s->pt[k]) != 0)
                t = NULL;
        if (t == NULL) {
            sbx_apt_free(out);
            return -1;
        }
    }
    return 0;
}

static int same_pt(sbx_pt a, sbx_pt b) { return a.lat == b.lat && a.lon == b.lon; }

typedef struct {
    sbx_pt p;
    int s, k;                /* k < 0: an end of the surface */
} spot;

static int by_place(const void *a, const void *b)
{
    const spot *x = a, *y = b;
    int c = (x->p.lat > y->p.lat) - (x->p.lat < y->p.lat);
    if (c == 0)
        c = (x->p.lon > y->p.lon) - (x->p.lon < y->p.lon);
    return c ? c : (x->s > y->s) - (x->s < y->s);
}

/* Mark the points that are inside of two surfaces, and an end of none. 0 or -1. */
static int find_crossings(lean *l)
{
    size_t i, k, n = 0, from, to;
    spot *v;
    for (i = 0; i < l->a.ns; i++)
        n += l->drop[i] != NULL ? l->a.s[i].npt : 0;
    v = malloc((n + 1u) * sizeof *v);
    if (v == NULL)
        return -1;
    for (i = n = 0; i < l->a.ns; i++) {
        for (k = 0; l->drop[i] != NULL && k < l->a.s[i].npt; k++, n++) {
            v[n].p = l->a.s[i].pt[k];
            v[n].s = (int)i;
            v[n].k = k == 0 || k + 1u == l->a.s[i].npt ? -1 : (int)k;
        }
    }
    qsort(v, n, sizeof *v, by_place);
    for (from = 0; from < n; from = to) {
        int end = 0;
        for (to = from; to < n && same_pt(v[to].p, v[from].p); to++)
            end |= v[to].k < 0;
        for (i = from; !end && v[from].s != v[to - 1u].s && i < to; i++)
            l->state[v[i].s][v[i].k] = CROSSING;
    }
    free(v);
    return 0;
}

/* Keep the first point left out next to k that is one of the line's own. */
static int keep_beside(lean *l, size_t i, size_t k, int step)
{
    const sbx_surface *s = &l->a.s[i];
    for (k += (size_t)step; k > 0 && k < s->npt && l->drop[i][k]; k += (size_t)step) {
        if (!(l->state[i][k] & CROSSING)) {
            l->drop[i][k] = 0;
            return 1;
        }
    }
    return 0;
}

/* Compare what reading would make of it, and keep what did not come back. Where
 * two lines cross depends on their points, so those are tried first; whole: a
 * line that is not the same keeps all of its points. Returns how many surfaces
 * are not the same yet. */
static int restore(lean *l, const sbx_apt *back, int whole)
{
    size_t i, k, n, at = 0;
    int differ = 0, kept = 0;
    for (i = 0; i < l->a.ns; i++) {
        const sbx_surface *s = &l->a.s[i], *b;
        int missing = 0, other = 0;
        if (l->drop[i] == NULL)
            continue;
        b = &back->s[at++];
        for (k = n = 0; k < s->npt;) {
            l->state[i][k] &= CROSSING;
            if (n < b->npt && same_pt(s->pt[k], b->pt[n])) {
                k++;
                n++;
            } else if (l->drop[i][k]) {
                l->state[i][k++] |= MISSING;
                missing = 1;
            } else if (n < b->npt) {
                n++; /* a place that is not in the airport */
                other = 1;
            } else {
                break;
            }
        }
        if (missing ? whole : other || n < b->npt || k < s->npt) {
            memset(l->drop[i], 0, s->npt);
            kept++;
            missing = 1;
        }
        differ += missing;
    }
    for (i = 0; i < l->a.ns; i++) {
        for (k = 0; l->drop[i] != NULL && k < l->a.s[i].npt; k++) {
            if (!(l->state[i][k] & MISSING) || !l->drop[i][k])
                continue;
            if (l->state[i][k] & CROSSING) {
                kept += keep_beside(l, i, k, -1) + keep_beside(l, i, k, 1);
            } else {
                l->drop[i][k] = 0;
                kept++;
            }
        }
    }
    for (i = 0; i < l->a.ns && kept == 0; i++)
        for (k = 0; l->drop[i] != NULL && k < l->a.s[i].npt; k++)
            if (l->state[i][k] & MISSING)
                l->drop[i][k] = 0;
    return differ;
}

/* 0, SBX_TOO_LARGE or -1. */
static int lean_make(lean *l, const sbx_apt *a)
{
    size_t i, k;
    int round, added, differ = 1, rc = -1;
    size_t pairs = 0;
    memset(l, 0, sizeof *l);
    if (sbx_apt_copy(&l->a, a) != 0)
        return -1;
    for (i = 0; i < l->a.ns; i++)
        for (k = 0; k < l->a.s[i].npt; k++)
            l->a.s[i].pt[k] = sbxt_round_pt(l->a.s[i].pt[k]);
    l->drop = calloc(l->a.ns + 1u, sizeof *l->drop);
    l->state = calloc(l->a.ns + 1u, sizeof *l->state);
    if (l->drop == NULL || l->state == NULL || (rc = sbx_apt_join(&l->a, -1)) < 0)
        goto fail;
    rc = -1;
    for (i = 0; i < l->a.ns; i++) {
        if (!is_way(&l->a.s[i]))
            continue;
        l->drop[i] = malloc(l->a.s[i].npt);
        l->state[i] = calloc(l->a.s[i].npt, 1);
        if (l->drop[i] == NULL || l->state[i] == NULL || first_guess(&l->a.s[i], l->drop[i]) != 0)
            goto fail;
    }
    if (find_crossings(l) != 0)
        goto fail;
    for (round = 0; round < ROUNDS && differ > 0 && pairs < PAIRS; round++) {
        sbx_apt back;
        if (without(l, &back) != 0)
            goto fail;
        added = sbx_join_pairs(&back, -1, &pairs);
        if (added >= 0)
            differ = restore(l, &back, round >= ROUNDS / 3);
        sbx_apt_free(&back);
        if (added == SBX_TOO_LARGE)
            break;
        if (added < 0)
            goto fail;
    }
    if (differ > 0) /* all of them, then */
        for (i = 0; i < l->a.ns; i++)
            if (l->drop[i] != NULL)
                memset(l->drop[i], 0, l->a.s[i].npt);
    return 0;
fail:
    lean_free(l);
    return rc;
}

/* ---- airport ------------------------------------------------------------------ */

static void put_line(const sbx_surface *s, const unsigned char *drop, size_t from, size_t to, buf *b)
{
    size_t k;
    nj_open_in(b, '[');
    for (k = from; k < to; k++)
        if (!drop[k])
            nj_put_point(b, s->pt[k]);
    buf_putc(b, ']');
}

static void put_end(const sbx_surface *s, int e, buf *b)
{
    const char *name = e ? s->name2 : s->name;
    nj_open_in(b, '{');
    nj_put_text(b, "name", name);
    nj_key(b, "at");
    nj_put_point(b, s->pt[e ? s->npt - 1u : 0]);
    if (e == 0 && s->turnoff != SBX_TURNOFF_NONE)
        nj_put_text(b, "exit", s->turnoff == SBX_TURNOFF_LEFT ? "left" : "right");
    if (s->have_displaced && s->displaced_ft[e] > 0)
        nj_put_number(b, "displaced", s->displaced_ft[e], 0);
    nj_put_extra_of(b, s->extra, "ends", e ? "1" : "0");
    buf_putc(b, '}');
}

static void put_runway(const sbx_surface *s, const unsigned char *drop, buf *b)
{
    size_t k;
    int via = 0;
    nj_open_in(b, '{');
    nj_key(b, "ends");
    buf_putc(b, '[');
    put_end(s, 0, b);
    put_end(s, 1, b);
    buf_putc(b, ']');
    for (k = 1; k + 1u < s->npt; k++)
        via |= !drop[k];
    if (via) {
        nj_key(b, "via");
        put_line(s, drop, 1, s->npt - 1u, b);
    }
    if (s->width_ft > 0)
        nj_put_number(b, "width", s->width_ft, SBX_DEC_NUM);
    if (s->lead != NULL && s->lead[0] != '\0')
        nj_put_lines(b, "notes", s->lead);
    nj_put_extra(b, s->extra, NULL, "ends");
    buf_putc(b, '}');
}

/* The surface order[i] and those after it that are more of the same. Returns how many. */
static size_t put_taxiway(const lean *l, const int *order, size_t i, size_t n, buf *b)
{
    const sbx_surface *s = &l->a.s[order[i]];
    size_t k;
    nj_open_in(b, '{');
    nj_put_text(b, "name", s->name);
    nj_key(b, "lines");
    buf_putc(b, '[');
    for (k = i; k < n; k++) {
        const sbx_surface *t = &l->a.s[order[k]];
        if (k > i && (t->kind != SBX_TAXIWAY || strcmp(t->name, s->name) != 0 || !is_way(t) || t->extra != NULL ||
                      (t->lead != NULL && t->lead[0] != '\0') ||
                      sbxt_round(t->width_ft, SBX_DEC_NUM) != sbxt_round(s->width_ft, SBX_DEC_NUM)))
            break;
        put_line(t, l->drop[order[k]], 0, t->npt, b);
    }
    buf_putc(b, ']');
    if (s->width_ft > 0)
        nj_put_number(b, "width", s->width_ft, SBX_DEC_NUM);
    if (s->lead != NULL && s->lead[0] != '\0')
        nj_put_lines(b, "notes", s->lead);
    nj_put_extra(b, s->extra, NULL, NULL);
    buf_putc(b, '}');
    return k - i;
}

static void put_spot(const sbx_surface *s, buf *b)
{
    nj_open_in(b, '{');
    nj_put_text(b, "name", s->name);
    nj_key(b, "at");
    nj_put_point(b, s->pt[0]);
    if (s->kind == SBX_HOLD) {
        if (s->hold_runway[0] != '\0')
            nj_put_text(b, "runway", s->hold_runway);
        if (s->hold >= 1 && s->hold <= NF_HOLDS && !(s->hold == SBX_HOLD_RUNWAY && s->hold_runway[0] != '\0'))
            nj_put_text(b, "kind", nf_holds[s->hold - 1]);
    } else {
        char size[2] = {s->size, '\0'};
        if (s->have_heading)
            nj_put_number(b, "heading", s->heading, SBX_DEC_NUM);
        if (s->size >= 'A' && s->size <= 'F')
            nj_put_text(b, "size", size);
        if (s->use >= 1 && s->use <= NF_USES)
            nj_put_text(b, "use", nf_uses[s->use - 1]);
        if (s->airlines[0] != '\0')
            nj_put_list(b, "airlines", s->airlines);
    }
    if (s->lead != NULL && s->lead[0] != '\0')
        nj_put_lines(b, "notes", s->lead);
    nj_put_extra(b, s->extra, NULL, NULL);
    buf_putc(b, '}');
}

static void put_pavement(const sbx_apt *a, buf *b)
{
    size_t i = 0, k;
    nj_key(b, "pavement");
    buf_putc(b, '[');
    while (i < a->nring) {
        const char *extra = a->ring[i].extra;
        int hole;
        nj_open_in(b, '{');
        for (hole = 0; i < a->nring && (hole == 0 || a->ring[i].hole); i++, hole++) {
            if (hole == 0) {
                nj_key(b, "outline");
            } else if (hole == 1) {
                nj_key(b, "holes");
                buf_putc(b, '[');
            }
            nj_open_in(b, '[');
            for (k = 0; k < a->ring[i].npt; k++)
                nj_put_point(b, a->ring[i].pt[k]);
            buf_putc(b, ']');
        }
        if (hole > 1)
            buf_putc(b, ']');
        nj_put_extra(b, extra, NULL, NULL);
        buf_putc(b, '}');
    }
    buf_putc(b, ']');
}

static void put_variation(double west, buf *b)
{
    buf v;
    double r = sbxt_round(west, SBX_DEC_VAR);
    buf_init(&v, 64);
    sbxt_put_num(&v, fabs(r), 0, SBX_DEC_VAR);
    if (r != 0)
        buf_putc(&v, r < 0 ? 'E' : 'W');
    nj_key(b, "variation");
    json_put_string_n(b, v.p, v.len);
    buf_free(&v);
}

/* An object that is only written when there is something in it. */
static size_t begin(buf *b, const char *name)
{
    size_t from = b->len;
    nj_key(b, name);
    buf_putc(b, '{');
    return from;
}

static void end(buf *b, size_t from)
{
    if (b->len > from && b->p[b->len - 1u] == '{')
        b->len = from;
    else
        buf_putc(b, '}');
}

int nf_put_airport(const sbx_apt *a, buf *b)
{
    static const char *const lists[] = {"runways", "taxiways", "holds", "stands"};
    static const sbx_kind kinds[] = {SBX_RUNWAY, SBX_TAXIWAY, SBX_HOLD, SBX_PARKING};
    const int unsaid = sbx_apt_unsaid(a, SBX_APT_UNSAID);
    lean l;
    int *order;
    size_t i, k, from;
    int rc = lean_make(&l, a);
    if (rc != 0)
        return rc;
    order = malloc((l.a.ns + 1u) * sizeof *order);
    if (order == NULL || sbxt_order(&l.a, order) != 0) {
        free(order);
        lean_free(&l);
        return -1;
    }
    nj_open_in(b, '{');
    nj_put_text(b, "format", NF_AIRPORT);
    nj_put_number(b, "version", SBX_NATIVE_VERSION, 0);
    if (!(unsaid & SBX_APT_UNSAID_ICAO))
        nj_put_text(b, "icao", a->icao);
    if (a->name[0] != '\0')
        nj_put_text(b, "name", a->name);
    if (!(unsaid & SBX_APT_UNSAID_ELEVATION))
        nj_put_number(b, "elevation", a->field_ft, SBX_DEC_NUM);
    if (!(unsaid & SBX_APT_UNSAID_VARIATION))
        put_variation(a->magvar, b);
    from = begin(b, "pattern");
    if (!(unsaid & SBX_APT_UNSAID_PATTERN_FT))
        nj_put_number(b, "altitude", a->pattern_ft, SBX_DEC_NUM);
    if (!(unsaid & SBX_APT_UNSAID_PATTERN_NM))
        nj_put_number(b, "size", a->pattern_nm, SBX_DEC_NM);
    nj_put_extra(b, a->extra, "pattern", NULL);
    end(b, from);
    from = begin(b, "climb");
    if (!(unsaid & SBX_APT_UNSAID_CLIMB_PROPS))
        nj_put_number(b, "props", a->climb_props_ft, SBX_DEC_NUM);
    if (!(unsaid & SBX_APT_UNSAID_CLIMB_JETS))
        nj_put_number(b, "jets", a->climb_jets_ft, SBX_DEC_NUM);
    nj_put_extra(b, a->extra, "climb", NULL);
    end(b, from);
    from = begin(b, "callsigns");
    if (!(unsaid & SBX_APT_UNSAID_JETS))
        nj_put_list(b, "jets", a->jets);
    if (!(unsaid & SBX_APT_UNSAID_TURBOPROPS))
        nj_put_list(b, "turboprops", a->turboprops);
    if (!(unsaid & SBX_APT_UNSAID_REGISTRATION))
        nj_put_text(b, "registration", a->registration);
    nj_put_extra(b, a->extra, "callsigns", NULL);
    end(b, from);
    if (a->nfreq > 0) {
        nj_key(b, "frequencies");
        buf_putc(b, '[');
        for (i = 0; i < a->nfreq; i++) {
            unsigned khz = a->freq[i].khz;
            nj_open_in(b, '{');
            if (a->freq[i].name[0] != '\0')
                nj_put_text(b, "name", a->freq[i].name);
            nj_key(b, "mhz");
            buf_putc(b, '"');
            buf_put_i64(b, khz / 1000u);
            buf_putc(b, '.');
            buf_putc(b, (char)('0' + khz / 100u % 10u));
            buf_putc(b, (char)('0' + khz / 10u % 10u));
            buf_putc(b, (char)('0' + khz % 10u));
            buf_putc(b, '"');
            nj_put_extra(b, a->freq[i].extra, NULL, NULL);
            buf_putc(b, '}');
        }
        buf_putc(b, ']');
    }
    for (k = i = 0; k < 4; k++) {
        int any = 0;
        while (i < l.a.ns && l.a.s[order[i]].kind == kinds[k]) {
            const sbx_surface *s = &l.a.s[order[i]];
            int way = k < 2;
            if (way ? !is_way(s) : s->npt < 1) { /* not finished yet: there is nothing to say about it */
                i++;
                continue;
            }
            if (!any++) {
                nj_key(b, lists[k]);
                buf_putc(b, '[');
            }
            if (k == 1) {
                i += put_taxiway(&l, order, i, l.a.ns, b);
                continue;
            }
            if (k == 0)
                put_runway(s, l.drop[order[i]], b);
            else
                put_spot(s, b);
            i++;
        }
        if (any)
            buf_putc(b, ']');
    }
    if (a->nring > 0)
        put_pavement(a, b);
    if (a->lead != NULL && a->lead[0] != '\0')
        nj_put_lines(b, "notes", a->lead);
    from = begin(b, "credits");
    if (a->credits.source[0] != '\0')
        nj_put_text(b, "source", a->credits.source);
    if (a->credits.license[0] != '\0')
        nj_put_text(b, "license", a->credits.license);
    if (a->credits.authors[0] != '\0')
        nj_put_text(b, "authors", a->credits.authors);
    nj_put_extra(b, a->extra, "credits", NULL);
    end(b, from);
    nj_put_extra(b, a->extra, NULL, "pattern climb callsigns credits");
    buf_putc(b, '}');
    free(order);
    lean_free(&l);
    return b->err ? -1 : 0;
}

/* ---- scenario ----------------------------------------------------------------- */

static const char *word_for(char c, const char *letters, const char *const *words)
{
    const char *p = c != '\0' ? strchr(letters, c) : NULL;
    return words[p != NULL ? p - letters : 0];
}

int nf_filed(const sbx_acdef *d)
{
    return d->dep[0] || d->arr[0] || d->cruise_ft || d->route[0] || d->remarks[0] || nj_has_extra(d->extra, "plan");
}

/* Is it at a position, and did nobody say how high? */
static int on_ground(const sbx_acdef *d)
{
    return d->at == SBX_AT_POSITION && ((!d->have_alt && !d->resolved) || sbx_acdef_unsaid(d, SBX_AC_UNSAID_ALT));
}

/* Is it at another airport than the scenario's own? */
static int elsewhere(const sbx_acdef *d, const char *own) { return d->at_airport[0] != '\0' && sbxt_icmp(d->at_airport, own) != 0; }

static void put_place(const sbx_acdef *d, const char *own, buf *b)
{
    int alt = d->have_alt, speed = d->have_speed;
    nj_key(b, "at");
    buf_putc(b, '{');
    if (elsewhere(d, own))
        nj_put_text(b, "airport", d->at_airport);
    switch (d->at) {
    case SBX_AT_PARKING:
        nj_put_text(b, "stand", d->at_name);
        alt = speed = 0;
        break;
    case SBX_AT_FINAL:
    case SBX_AT_RADIAL:
        if (d->at == SBX_AT_FINAL)
            nj_put_text(b, "final", d->at_name);
        else
            nj_put_number(b, "radial", d->at_bearing, SBX_DEC_NUM);
        nj_put_number(b, "distance", d->at_nm, SBX_DEC_NM);
        break;
    case SBX_AT_FIX:
        nj_put_text(b, "fix", d->at_name);
        if (d->at_nm > 0)
            nj_put_number(b, "distance", d->at_nm, SBX_DEC_NM);
        else if (d->at_nm < 0)
            nj_put_number(b, "beyond", -d->at_nm, SBX_DEC_NM);
        break;
    case SBX_AT_ROUTE: nj_put_number(b, "route", d->at_nm, SBX_DEC_NM); break;
    default:
        nj_key(b, "position");
        nj_put_point(b, d->pos);
        alt = !on_ground(d);
        speed = (speed || d->resolved) && !sbx_acdef_unsaid(d, SBX_AC_UNSAID_SPEED);
        break;
    }
    if (alt)
        nj_put_number(b, "altitude", d->alt_ft, SBX_DEC_NUM);
    if (speed)
        nj_put_number(b, "speed", d->speed_kt, SBX_DEC_NUM);
    if (d->at == SBX_AT_POSITION ? d->heading != 360 : d->at == SBX_AT_PARKING && d->have_heading)
        nj_put_number(b, "heading", d->heading, SBX_DEC_NUM);
    nj_put_extra(b, d->extra, "at", NULL);
    buf_putc(b, '}');
}

static void put_aircraft(const sbx_acdef *d, const char *own, buf *b)
{
    const sbx_type *type = sbx_type_find(d->type);
    const int unsaid = sbx_acdef_unsaid(d, SBX_AC_UNSAID);
    char usual = d->at == SBX_AT_PARKING || on_ground(d) ? 'S' : 'N';
    char squawk[5];
    size_t i;
    nj_open_in(b, '{');
    nj_put_text(b, "callsign", d->callsign);
    if (!(unsaid & SBX_AC_UNSAID_TYPE))
        nj_put_text(b, "type", d->type);
    if (!(unsaid & SBX_AC_UNSAID_ENGINE) && (type == NULL || type->engine != d->engine))
        nj_put_text(b, "engine", word_for(d->engine, nf_engine_letters, nf_engines));
    put_place(d, own, b);
    if (d->rules != 'V' || nf_filed(d)) {
        nj_key(b, "plan");
        buf_putc(b, '{');
        if (!(unsaid & SBX_AC_UNSAID_RULES))
            nj_put_text(b, "rules", word_for(d->rules, nf_rule_letters, nf_rules));
        if (d->dep[0])
            nj_put_text(b, "from", d->dep);
        if (d->arr[0])
            nj_put_text(b, "to", d->arr);
        if (d->cruise_ft)
            nj_put_number(b, "altitude", d->cruise_ft, 0);
        if (d->route[0])
            nj_put_text(b, "route", d->route);
        if (d->remarks[0])
            nj_put_text(b, "remarks", d->remarks);
        nj_put_extra(b, d->extra, "plan", NULL);
        buf_putc(b, '}');
    }
    if (d->squawk != 1200 && d->squawk >= 0 && d->squawk <= 9999) {
        squawk[0] = (char)('0' + d->squawk / 1000);
        squawk[1] = (char)('0' + d->squawk / 100 % 10);
        squawk[2] = (char)('0' + d->squawk / 10 % 10);
        squawk[3] = (char)('0' + d->squawk % 10);
        squawk[4] = '\0';
        nj_put_text(b, "squawk", squawk);
    }
    if (d->mode != usual)
        nj_put_text(b, "transponder", d->mode == 'S' ? "standby" : "normal");
    if (d->delay_s > 0)
        nj_put_number(b, "after", d->delay_s, 0);
    if (d->ncmd > 0) {
        nj_key(b, "do");
        buf_putc(b, '[');
        for (i = 0; i < d->ncmd; i++) {
            if (i > 0)
                buf_putc(b, ',');
            json_put_string(b, d->cmd[i]);
        }
        buf_putc(b, ']');
    }
    if (d->note[0] != '\0')
        nj_put_text(b, "notes", d->note);
    nj_put_extra(b, d->extra, NULL, "at plan");
    buf_putc(b, '}');
}

/* An aircraft, or a heading with something in it. */
static int is_said(const sbx_air_entry *e) { return e->is_ac || !sbxt_blank(e->text) || e->extra != NULL; }

static void put_tops(const sbx_air_top *top, size_t n, buf *b)
{
    size_t i;
    if (n == 0)
        return;
    nj_key(b, "top_altitudes");
    buf_putc(b, '{');
    for (i = 0; i < n; i++)
        nj_put_number(b, top[i].sid, top[i].ft, 0);
    buf_putc(b, '}');
}

/* The other airports, as far as something is said about them. 0, or as nf_put_airport. */
static int put_airports(const sbx_air *a, buf *b)
{
    size_t i;
    int rc = 0;
    if (a->nmore == 0)
        return 0;
    nj_key(b, "airports");
    buf_putc(b, '[');
    for (i = 0; i < a->nmore && rc == 0; i++) {
        const sbx_air_airport *m = &a->more[i];
        if (!m->alone && m->layout == NULL && m->ntop == 0 && m->extra == NULL) {
            if (i > 0)
                buf_putc(b, ',');
            json_put_string(b, m->icao);
            continue;
        }
        nj_open_in(b, '{');
        nj_put_text(b, "icao", m->icao);
        if (m->alone)
            nj_put_text(b, "run", NF_BY_ITSELF);
        put_tops(m->top, m->ntop, b);
        if (m->layout != NULL) {
            nj_key(b, "layout");
            rc = nf_put_airport(m->layout, b);
        }
        nj_put_extra(b, m->extra, NULL, NULL);
        buf_putc(b, '}');
    }
    buf_putc(b, ']');
    return rc;
}

/* An older openfsd would put aircraft at the wrong airport: it has to refuse the file. */
static int version_of(const sbx_air *a)
{
    size_t i;
    int more = a->nmore > 0;
    for (i = 0; i < a->n && !more; i++)
        more = a->e[i].is_ac && elsewhere(&a->e[i].ac, a->airport);
    return more ? SBX_SCENARIO_VERSION : SBX_NATIVE_VERSION;
}

int nf_put_scenario(const sbx_air *a, buf *b)
{
    size_t i, first = 0;
    int rc;
    nj_open_in(b, '{');
    nj_put_text(b, "format", NF_SCENARIO);
    nj_put_number(b, "version", version_of(a), 0);
    if (a->title[0] != '\0')
        nj_put_text(b, "title", a->title);
    if (a->own_airport != NULL) {
        nj_key(b, "airport");
        if ((rc = nf_put_airport(a->own_airport, b)) != 0)
            return rc;
    } else if (a->airport[0] != '\0') {
        nj_put_text(b, "airport", a->airport);
    }
    if ((rc = put_airports(a, b)) != 0)
        return rc;
    if (a->briefing != NULL && a->briefing[0] != '\0')
        nj_put_lines(b, "briefing", a->briefing);
    put_tops(a->top, a->ntop, b);
    while (first < a->n && !is_said(&a->e[first]))
        first++;
    if (first < a->n) {
        nj_key(b, "aircraft");
        buf_putc(b, '[');
    }
    for (i = first; i < a->n && !b->err; i++) {
        if (a->e[i].is_ac) {
            put_aircraft(&a->e[i].ac, a->airport, b);
        } else if (is_said(&a->e[i])) {
            nj_open_in(b, '{');
            nj_put_lines(b, "notes", a->e[i].text != NULL ? a->e[i].text : "");
            nj_put_extra(b, a->e[i].extra, NULL, NULL);
            buf_putc(b, '}');
        }
    }
    if (first < a->n)
        buf_putc(b, ']');
    nj_put_extra(b, a->extra, NULL, NULL);
    buf_putc(b, '}');
    return b->err ? -1 : 0;
}

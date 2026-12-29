/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The airport builder's model: see aptedit.h. */
#include "gui/aptedit.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/text.h"
#include "gui/model.h"
#include "sweatbox/aptdat.h"
#include "sweatbox/geom.h"
#include "text/gui.h"

#define PI 3.14159265358979323846
#define DEG (PI / 180.0)
#define FT_PER_DEG (60.0 * 6076.115486)
#define FT_PER_NM 6076.115486
#define SAME_FT 1.0        /* two places this close are one */
#define STRAIGHT_FT 3.0    /* a runway whose points are this close to its line is straight */
#define ON_LINE_FT 20.0    /* a point this close to where a line is met will do */

/* Groups of changes that are one step: a field, times what it belongs to. */
enum { K_FIELD = 0x100, K_NUDGE = 0x200, K_DRAG, K_HEADING, K_AIRLINES, K_NAME = 0x10000, K_DISPLACED = 0x20000,
       K_WIDTH = 0x30000, K_NOTES = 0x40000, K_FREQ = 0x50000, K_POINT = 0x1000000 };

/* ---- small things ----------------------------------------------------------------------- */

static void put(char *out, size_t cap, const char *a, const char *b, const char *c)
{
    gm_str s;
    if (out == NULL || cap == 0)
        return;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, a);
    if (b != NULL)
        gm_str_puts(&s, b);
    if (c != NULL)
        gm_str_puts(&s, c);
}

/* Why not: a whole text. -1. */
static int refuse(char *why, size_t cap, const char *text)
{
    put(why, cap, text, NULL, NULL);
    return -1;
}

static int no_memory(char *why, size_t cap) { return refuse(why, cap, T(gui_airport_no_memory)); }

/* A text of which there is one for each kind of surface; {name} is its only placeholder. */
#define KIND_TEXT(z, cap, kind, runway, taxiway, hold, stand, name)       \
    ((void)((kind) == SBX_RUNWAY    ? text_snprintf(z, cap, T(runway), name)  \
            : (kind) == SBX_TAXIWAY ? text_snprintf(z, cap, T(taxiway), name) \
            : (kind) == SBX_HOLD    ? text_snprintf(z, cap, T(hold), name)    \
                                    : text_snprintf(z, cap, T(stand), name)))

static char up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c; }
static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int is_alpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

static int same_name(const char *a, const char *b)
{
    while (*a && up(*a) == up(*b)) {
        a++;
        b++;
    }
    return up(*a) == up(*b);
}

/* Trimmed and in capitals. 0, or -1: it does not fit. */
static int tidy(const char *z, char *out, size_t cap)
{
    size_t n = 0;
    while (*z == ' ' || *z == '\t')
        z++;
    while (*z) {
        if (n + 1u >= cap)
            return -1;
        out[n++] = up(*z++);
    }
    while (n > 0 && (out[n - 1u] == ' ' || out[n - 1u] == '\t'))
        n--;
    out[n] = '\0';
    return 0;
}

/* A flat map around a place: feet east and north of it. */
typedef struct {
    double x, y;
} xy;

static xy flat(sbx_pt o, sbx_pt p)
{
    xy v;
    v.x = (p.lon - o.lon) * FT_PER_DEG * cos(o.lat * DEG);
    v.y = (p.lat - o.lat) * FT_PER_DEG;
    return v;
}

static sbx_pt unflat(sbx_pt o, double x, double y)
{
    sbx_pt p;
    p.lat = o.lat + y / FT_PER_DEG;
    p.lon = o.lon + x / (FT_PER_DEG * cos(o.lat * DEG));
    return p;
}

static double len(xy v) { return sqrt(v.x * v.x + v.y * v.y); }

/* The nearest place on a-b to the origin of the flat map; *t: how far along. */
static xy nearest(xy a, xy b, double *t)
{
    double dx = b.x - a.x, dy = b.y - a.y, l2 = dx * dx + dy * dy;
    xy r;
    *t = l2 > 0.0 ? -(a.x * dx + a.y * dy) / l2 : 0.0;
    if (*t < 0.0)
        *t = 0.0;
    if (*t > 1.0)
        *t = 1.0;
    r.x = a.x + *t * dx;
    r.y = a.y + *t * dy;
    return r;
}

static int is_line(const sbx_surface *s) { return s->kind == SBX_RUNWAY || s->kind == SBX_TAXIWAY; }

static int grow(void **v, size_t *cap, size_t need, size_t size)
{
    size_t c = *cap ? *cap : 16u;
    void *p;
    if (need <= *cap)
        return 0;
    while (c < need)
        c *= 2u;
    p = realloc(*v, c * size);
    if (p == NULL)
        return -1;
    *v = p;
    *cap = c;
    return 0;
}

/* ---- states and steps --------------------------------------------------------------------- */

struct ape_pave {
    unsigned refs;
    sbx_ring *ring;
    size_t nring;
};

static void pave_drop(ape_pave *p)
{
    sbx_apt t;
    if (p == NULL || --p->refs > 0)
        return;
    sbx_apt_init(&t);
    t.ring = p->ring;
    t.nring = p->nring;
    sbx_apt_free(&t);
    free(p);
}

/* The state owns *d now, its pavement shared from here on. */
static void adopt(ape_state *s, sbx_apt *d)
{
    s->d = *d;
    s->pave = NULL;
    sbx_apt_init(d);
    if (s->d.nring > 0) {
        s->pave = malloc(sizeof *s->pave);
        if (s->pave != NULL) {
            s->pave->refs = 1;
            s->pave->ring = s->d.ring;
            s->pave->nring = s->d.nring;
        } else { /* no memory: without it, rather than not at all */
            sbx_apt t;
            sbx_apt_init(&t);
            t.ring = s->d.ring;
            t.nring = s->d.nring;
            sbx_apt_free(&t);
            s->d.ring = NULL;
            s->d.nring = 0;
        }
    }
}

static void doc_free(ape_state *s)
{
    s->d.ring = NULL;
    s->d.nring = 0;
    sbx_apt_free(&s->d);
    pave_drop(s->pave);
    s->pave = NULL;
}

static int same_doc(const ape_state *a, const ape_state *b)
{
    sbx_apt x = a->d, y = b->d;
    if (a->pave == b->pave) {
        x.ring = y.ring = NULL;
        x.nring = y.nring = 0;
    }
    return sbx_apt_equal(&x, &y);
}

static size_t state_bytes(const ape_state *s)
{
    size_t n = sizeof *s + s->nsel * sizeof *s->sel, i;
    for (i = 0; i < s->d.ns; i++)
        n += sizeof *s->d.s + s->d.s[i].npt * sizeof(sbx_pt) + 32u;
    return n;
}

static void state_free(ape_state *s)
{
    doc_free(s);
    free(s->sel);
    memset(s, 0, sizeof *s);
}

static int state_copy(ape_state *out, const ape_state *s)
{
    sbx_apt bare = s->d;
    bare.ring = NULL;
    bare.nring = 0;
    memset(out, 0, sizeof *out);
    if (s->nsel > 0) {
        size_t cap = 1; /* as sel_add expects it */
        while (cap < s->nsel)
            cap *= 2u;
        out->sel = malloc(cap * sizeof *out->sel);
        if (out->sel == NULL)
            return -1;
        memcpy(out->sel, s->sel, s->nsel * sizeof *out->sel);
    }
    if (sbx_apt_copy(&out->d, &bare) != 0) {
        free(out->sel);
        memset(out, 0, sizeof *out);
        return -1;
    }
    out->d.ring = s->d.ring;
    out->d.nring = s->d.nring;
    out->pave = s->pave;
    if (s->pave != NULL)
        s->pave->refs++;
    out->nsel = s->nsel;
    out->prime = s->prime;
    out->rev = s->rev;
    return 0;
}

static void drop_future(ape *e)
{
    while (e->nfuture > 0)
        state_free(&e->future[--e->nfuture]);
}

static void touch(ape *e) { e->now.rev = ++e->clock; }

/* Back to the state before the step that is open, as if it had never begun. */
static void give_up(ape *e)
{
    if (!e->open || e->npast == 0 || e->nest) /* inside another step: that one gives up */
        return;
    state_free(&e->now);
    e->now = e->past[--e->npast];
    e->now.label[0] = '\0';
    e->open = 0;
    e->open_key = 0;
}

#define FEW_WAYS 280u /* no more points than this meet too often, whatever they do (sbx_meets) */

/* 1: it can be written, and read again: not too many points, with those where
 * lines meet, and not too many of these places. */
static int fits(const sbx_apt *d, int *points)
{
    size_t n = sbx_way_points(d);
    sbx_apt a;
    int rc;
    *points = n > SBX_APT_MAX_WAY_POINTS;
    if (*points || n < FEW_WAYS)
        return !*points;
    if (sbx_apt_copy(&a, d) != 0)
        return 1; /* no memory for it: whoever writes it says so */
    rc = sbx_apt_join(&a, -1);
    *points = rc == SBX_TOO_LARGE && sbx_way_points(&a) > SBX_APT_MAX_WAY_POINTS;
    sbx_apt_free(&a);
    return rc != SBX_TOO_LARGE;
}

int ape_fits(const ape *e)
{
    int points;
    return fits(&e->now.d, &points);
}

/* 1: there is room for n more things. */
static int room_for(ape *e, size_t n)
{
    if (e->now.d.ns + n <= SBX_APT_MAX_SURFACES)
        return 1;
    (void)text_snprintf(e->refused, sizeof e->refused, T(gui_airport_too_many_surfaces), (int)SBX_APT_MAX_SURFACES);
    return 0;
}

/* The step that is open is over. 0, or -1: it was too much and is taken back. */
static int seal(ape *e)
{
    size_t bytes = 0, i;
    int points, before;
    if (!e->open || e->nest)
        return 0;
    if (e->npast > 0 && same_doc(&e->past[e->npast - 1u], &e->now)) {
        /* nothing came of it: the state is the one before, the selection stays */
        ape_state *p = &e->past[--e->npast];
        e->now.rev = p->rev;
        state_free(p);
        e->open = 0;
        e->open_key = 0;
        return 0;
    }
    if (e->npast > 0 && !fits(&e->now.d, &points) && fits(&e->past[e->npast - 1u].d, &before)) {
        give_up(e);
        if (points)
            (void)text_snprintf(e->refused, sizeof e->refused, T(gui_airport_too_many_points), (int)SBX_APT_MAX_WAY_POINTS);
        else
            put(e->refused, sizeof e->refused, T(gui_airport_too_many_joins), NULL, NULL);
        return -1;
    }
    e->open = 0;
    e->open_key = 0;
    drop_future(e);
    for (i = e->npast; i > 0; i--) { /* the oldest go when it becomes too much */
        bytes += state_bytes(&e->past[i - 1u]);
        if (bytes > APE_UNDO_BYTES || e->npast - i + 1u > APE_UNDO_MAX)
            break;
    }
    if (i > 0) {
        size_t k;
        for (k = 0; k < i; k++)
            state_free(&e->past[k]);
        memmove(e->past, e->past + i, (e->npast - i) * sizeof *e->past);
        e->npast -= i;
    }
    return 0;
}

void ape_seal(ape *e) { (void)seal(e); }

/* Before a change: remember the state, unless it goes on with the group. */
static int step(ape *e, const char *label, unsigned key)
{
    if (e->nest || (e->open && key != 0 && key == e->open_key)) {
        touch(e);
        return 0;
    }
    ape_seal(e);
    if (grow((void **)&e->past, &e->cappast, e->npast + 1u, sizeof *e->past) != 0 ||
        state_copy(&e->past[e->npast], &e->now) != 0)
        return -1;
    put(e->past[e->npast].label, APE_LABEL, label, NULL, NULL);
    e->npast++;
    e->open = 1;
    e->open_key = key;
    touch(e);
    return 0;
}

/* After it: a change without a key is a whole step. */
/* The step is made. 0, or -1: it was too much and is taken back. */
static int done(ape *e)
{
    touch(e);
    return e->open_key == 0 ? seal(e) : 0;
}

/* ---- selection ---------------------------------------------------------------------------- */

static int ref_cmp(ape_ref a, int s, int p) { return a.s != s ? (a.s < s ? -1 : 1) : a.p != p ? (a.p < p ? -1 : 1) : 0; }

/* Where (s, p) is or would be. */
static size_t sel_at(const ape *e, int s, int p)
{
    size_t lo = 0, hi = e->now.nsel;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2u;
        if (ref_cmp(e->now.sel[mid], s, p) < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

static int sel_has(const ape *e, int s, int p)
{
    size_t i = sel_at(e, s, p);
    return i < e->now.nsel && e->now.sel[i].s == s && e->now.sel[i].p == p;
}

static void sel_add(ape *e, int s, int p)
{
    size_t i = sel_at(e, s, p);
    ape_ref r;
    ape_ref *v;
    if (i < e->now.nsel && ref_cmp(e->now.sel[i], s, p) == 0)
        return;
    /* the capacity is not kept: a power of two at each size */
    if ((e->now.nsel & (e->now.nsel - 1u)) == 0u) {
        v = realloc(e->now.sel, (e->now.nsel ? e->now.nsel * 2u : 1u) * sizeof *v);
        if (v == NULL)
            return;
        e->now.sel = v;
    }
    memmove(e->now.sel + i + 1u, e->now.sel + i, (e->now.nsel - i) * sizeof *e->now.sel);
    r.s = s;
    r.p = p;
    e->now.sel[i] = r;
    e->now.nsel++;
}

static void sel_drop(ape *e, int s, int p)
{
    size_t i = sel_at(e, s, p), n = e->now.nsel;
    ape_ref *v;
    if (i >= n || ref_cmp(e->now.sel[i], s, p) != 0)
        return;
    memmove(e->now.sel + i, e->now.sel + i + 1u, (n - i - 1u) * sizeof *e->now.sel);
    e->now.nsel = --n;
    if (n == 0) {
        free(e->now.sel);
        e->now.sel = NULL;
    } else if ((n & (n - 1u)) == 0u) { /* as sel_add expects it */
        v = realloc(e->now.sel, n * sizeof *v);
        if (v != NULL)
            e->now.sel = v;
    }
}

static void prime(ape *e, int s, int p)
{
    e->now.prime.s = s;
    e->now.prime.p = p;
}

void ape_select_none(ape *e)
{
    e->ring = -1;
    free(e->now.sel);
    e->now.sel = NULL;
    e->now.nsel = 0;
    prime(e, -1, -1);
}

int ape_selected(const ape *e, int s, int p) { return sel_has(e, s, -1) || (p >= 0 && sel_has(e, s, p)); }

int ape_touched(const ape *e, int s)
{
    size_t i = sel_at(e, s, -1);
    if (i >= e->now.nsel || e->now.sel[i].s != s)
        return 0;
    return e->now.sel[i].p < 0 ? 2 : 1;
}

static void sel_drop_surface(ape *e, int s)
{
    size_t i;
    while ((i = sel_at(e, s, -1)) < e->now.nsel && e->now.sel[i].s == s)
        sel_drop(e, s, e->now.sel[i].p);
}

void ape_select(ape *e, int s, int p, int add)
{
    if (s < 0 || (size_t)s >= e->now.d.ns) {
        if (!add)
            ape_select_none(e);
        return;
    }
    if (p >= 0 && (e->now.d.s[s].npt < 2 || (size_t)p >= e->now.d.s[s].npt))
        p = -1; /* a parking space is its point */
    if (!add) {
        ape_select_none(e);
        sel_add(e, s, p);
        prime(e, s, p);
        return;
    }
    if (p < 0) {
        int whole = sel_has(e, s, -1);
        sel_drop_surface(e, s);
        if (!whole)
            sel_add(e, s, -1);
    } else if (sel_has(e, s, -1)) {
        size_t k; /* the whole without this one */
        sel_drop(e, s, -1);
        for (k = 0; k < e->now.d.s[s].npt; k++)
            if ((int)k != p)
                sel_add(e, s, (int)k);
    } else if (sel_has(e, s, p)) {
        sel_drop(e, s, p);
    } else {
        sel_add(e, s, p);
    }
    if (ape_touched(e, s))
        prime(e, s, sel_has(e, s, p) ? p : e->now.sel[sel_at(e, s, -1)].p);
    else if (e->now.nsel > 0)
        prime(e, e->now.sel[e->now.nsel - 1u].s, e->now.sel[e->now.nsel - 1u].p);
    else
        prime(e, -1, -1);
}

void ape_select_all(ape *e)
{
    size_t i;
    ape_select_none(e);
    for (i = 0; i < e->now.d.ns; i++)
        sel_add(e, (int)i, -1);
    if (e->now.d.ns > 0)
        prime(e, (int)e->now.d.ns - 1, -1);
}

void ape_select_range(ape *e, int from, int to)
{
    int a = from < to ? from : to, b = from < to ? to : from, i;
    ape_select_none(e);
    for (i = a < 0 ? 0 : a; i <= b && (size_t)i < e->now.d.ns; i++)
        sel_add(e, i, -1);
    if (to >= 0 && (size_t)to < e->now.d.ns)
        prime(e, to, -1);
}

void ape_select_parts(ape *e, int s)
{
    int i;
    if (s < 0 || (size_t)s >= e->now.d.ns)
        return;
    ape_select(e, s, -1, 0);
    if (e->now.d.s[s].kind == SBX_TAXIWAY)
        for (i = 0; (size_t)i < e->now.d.ns; i++)
            if (i != s && e->now.d.s[i].kind == SBX_TAXIWAY && same_name(e->now.d.s[i].name, e->now.d.s[s].name))
                sel_add(e, i, -1);
}

void ape_select_box(ape *e, sbx_pt a, sbx_pt b, int add)
{
    double la0 = a.lat < b.lat ? a.lat : b.lat, la1 = a.lat < b.lat ? b.lat : a.lat;
    double lo0 = a.lon < b.lon ? a.lon : b.lon, lo1 = a.lon < b.lon ? b.lon : a.lon;
    size_t i, k;
    if (!add)
        ape_select_none(e);
    for (i = 0; i < e->now.d.ns; i++) {
        const sbx_surface *s = &e->now.d.s[i];
        size_t in = 0;
        for (k = 0; k < s->npt; k++)
            in += s->pt[k].lat >= la0 && s->pt[k].lat <= la1 && s->pt[k].lon >= lo0 && s->pt[k].lon <= lo1;
        if (in == 0 || sel_has(e, (int)i, -1))
            continue;
        if (in == s->npt) {
            sel_drop_surface(e, (int)i);
            sel_add(e, (int)i, -1);
            prime(e, (int)i, -1);
            continue;
        }
        for (k = 0; k < s->npt; k++)
            if (s->pt[k].lat >= la0 && s->pt[k].lat <= la1 && s->pt[k].lon >= lo0 && s->pt[k].lon <= lo1) {
                sel_add(e, (int)i, (int)k);
                prime(e, (int)i, (int)k);
            }
    }
}

size_t ape_selected_whole(const ape *e)
{
    size_t i, n = 0;
    for (i = 0; i < e->now.nsel; i++)
        n += e->now.sel[i].p < 0;
    return n;
}

static void widen(sbx_pt p, int *any, sbx_pt *lo, sbx_pt *hi)
{
    if (!*any) {
        *lo = *hi = p;
        *any = 1;
        return;
    }
    if (p.lat < lo->lat)
        lo->lat = p.lat;
    if (p.lon < lo->lon)
        lo->lon = p.lon;
    if (p.lat > hi->lat)
        hi->lat = p.lat;
    if (p.lon > hi->lon)
        hi->lon = p.lon;
}

int ape_bounds_of(const ape *e, int s, sbx_pt *lo, sbx_pt *hi)
{
    int any = 0;
    size_t k;
    if (s < 0 || (size_t)s >= e->now.d.ns)
        return -1;
    for (k = 0; k < e->now.d.s[s].npt; k++)
        widen(e->now.d.s[s].pt[k], &any, lo, hi);
    return any ? 0 : -1;
}

int ape_bounds(const ape *e, int all, sbx_pt *lo, sbx_pt *hi)
{
    int any = 0;
    size_t i, k;
    if (all) {
        for (i = 0; i < e->now.d.ns; i++)
            for (k = 0; k < e->now.d.s[i].npt; k++)
                widen(e->now.d.s[i].pt[k], &any, lo, hi);
    } else {
        for (i = 0; i < e->now.nsel; i++) {
            const sbx_surface *s = &e->now.d.s[e->now.sel[i].s];
            if (e->now.sel[i].p >= 0)
                widen(s->pt[e->now.sel[i].p], &any, lo, hi);
            else
                for (k = 0; k < s->npt; k++)
                    widen(s->pt[k], &any, lo, hi);
        }
    }
    return any ? 0 : -1;
}

/* ---- the document as a whole ---------------------------------------------------------------- */

static void forget(ape *e) /* what belongs to the document, not the tools */
{
    e->drag = APE_D_NONE;
    e->moved = 0;
    e->nheld = 0;
    e->ndraft = 0;
    e->draft_s = e->ring = -1;
    e->stand_heading = -1.0;
    e->snap.kind = APE_S_NONE;
    e->over.kind = APE_H_NONE;
    e->ncross = 0;
    e->crossed = 0;
    e->checked = 0;
    e->route.rev = e->route.next_rev = 0;
}

void ape_init(ape *e)
{
    memset(e, 0, sizeof *e);
    sbx_apt_init(&e->now.d);
    sbx_issues_init(&e->issues);
    e->now.rev = e->saved = e->clock = 1;
    prime(e, -1, -1);
    e->draft_s = e->ring = -1;
    e->linked = e->connect = e->numbers_auto = 1;
    e->stand_heading = -1.0;
}

static void drop_past(ape *e)
{
    while (e->npast > 0)
        state_free(&e->past[--e->npast]);
    e->open = 0;
    e->open_key = 0;
}

void ape_free(ape *e)
{
    drop_past(e);
    drop_future(e);
    state_free(&e->now);
    sbx_issues_free(&e->issues);
    sbx_route_free(&e->route.r);
    sbx_route_free(&e->route.next_r);
    free(e->past);
    free(e->future);
    free(e->held);
    free(e->was);
    free(e->draft);
    free(e->cross);
    memset(e, 0, sizeof *e);
}

void ape_reset(ape *e, sbx_apt *d, int saved)
{
    drop_past(e);
    drop_future(e);
    ape_select_none(e);
    doc_free(&e->now);
    adopt(&e->now, d);
    touch(e);
    e->saved = saved ? e->now.rev : 0;
    forget(e);
    ape_route_clear(e);
    memset(e->next, 0, sizeof e->next);
    e->last[0] = '\0';
}

int ape_replace(ape *e, sbx_apt *d, const char *label)
{
    if (step(e, label, 0) != 0)
        return -1;
    ape_select_none(e);
    doc_free(&e->now);
    adopt(&e->now, d);
    (void)done(e); /* what is opened fits */
    forget(e);
    return 0;
}

int ape_dirty(const ape *e)
{
    if (e->now.rev == e->saved)
        return 0;
    /* a step still open that has changed nothing yet */
    return !(e->open && e->npast > 0 && e->past[e->npast - 1u].rev == e->saved &&
             same_doc(&e->past[e->npast - 1u], &e->now));
}

void ape_mark_saved(ape *e)
{
    ape_seal(e);
    e->saved = e->now.rev;
}

int ape_changes(const ape *e)
{
    size_t i;
    if (!ape_dirty(e))
        return 0;
    for (i = e->npast; i > 0; i--)
        if (e->past[i - 1u].rev == e->saved)
            return (int)(e->npast - i + 1u);
    for (i = e->nfuture; i > 0; i--)
        if (e->future[i - 1u].rev == e->saved)
            return (int)(e->nfuture - i + 1u);
    return -1;
}

int ape_blank(const ape *e) { return e->now.d.ns == 0 && e->npast == 0 && e->nfuture == 0; }

static void after_travel(ape *e, const char *label)
{
    put(e->last, sizeof e->last, label, NULL, NULL);
    e->drag = APE_D_NONE;
    e->nheld = 0;
    e->snap.kind = APE_S_NONE;
    e->over.kind = APE_H_NONE;
    e->ring = -1;
}

int ape_undo(ape *e)
{
    ape_state s;
    if (e->drag == APE_D_MOVE || e->drag == APE_D_BOX)
        return ape_cancel(e) ? 0 : -1;
    if (e->ndraft > 0) {
        e->ndraft--;
        put(e->last, sizeof e->last, T(gui_airport_step_last_point), NULL, NULL);
        return 0;
    }
    ape_seal(e);
    if (e->npast == 0 || grow((void **)&e->future, &e->capfuture, e->nfuture + 1u, sizeof *e->future) != 0)
        return -1;
    s = e->past[--e->npast];
    memcpy(e->now.label, s.label, sizeof s.label); /* redo speaks of the same step */
    e->future[e->nfuture++] = e->now;
    e->now = s;
    after_travel(e, s.label);
    e->now.label[0] = '\0';
    return 0;
}

int ape_redo(ape *e)
{
    ape_state s;
    ape_seal(e);
    if (e->nfuture == 0 || e->ndraft > 0 ||
        grow((void **)&e->past, &e->cappast, e->npast + 1u, sizeof *e->past) != 0)
        return -1;
    s = e->future[--e->nfuture];
    memcpy(e->now.label, s.label, sizeof s.label);
    e->past[e->npast++] = e->now;
    e->now = s;
    after_travel(e, s.label);
    e->now.label[0] = '\0';
    return 0;
}

const char *ape_undo_label(const ape *e)
{
    if (e->ndraft > 0)
        return T(gui_airport_step_last_point);
    if (e->npast == 0)
        return NULL;
    if (e->open && same_doc(&e->past[e->npast - 1u], &e->now))
        return e->npast > 1u ? e->past[e->npast - 2u].label : NULL;
    return e->past[e->npast - 1u].label;
}

const char *ape_redo_label(const ape *e)
{
    if (e->nfuture == 0 || e->ndraft > 0)
        return NULL;
    if (e->open && !same_doc(&e->past[e->npast - 1u], &e->now))
        return NULL;
    return e->future[e->nfuture - 1u].label;
}

/* ---- names ------------------------------------------------------------------------------------ */

/* "A", "10L/28R". */
static void full_name(const sbx_surface *f, char *out, size_t cap)
{
    put(out, cap, f->name, f->kind == SBX_RUNWAY ? "/" : NULL, f->kind == SBX_RUNWAY ? f->name2 : NULL);
}

void ape_title_of(sbx_kind k, const char *name, char *out, size_t cap)
{
    KIND_TEXT(out, cap, k, gui_airport_name_runway, gui_airport_name_taxiway, gui_airport_name_hold, gui_airport_name_stand, name);
}

void ape_title(const ape *e, int s, char *out, size_t cap)
{
    char name[2 * SBX_NAME_MAX + 2];
    put(out, cap, "", NULL, NULL);
    if (s < 0 || (size_t)s >= e->now.d.ns)
        return;
    full_name(&e->now.d.s[s], name, sizeof name);
    ape_title_of(e->now.d.s[s].kind, name, out, cap);
}

int ape_parts(const ape *e, int s, int *nth)
{
    int i, n = 0;
    if (nth != NULL)
        *nth = 1;
    if (s < 0 || (size_t)s >= e->now.d.ns || e->now.d.s[s].kind != SBX_TAXIWAY)
        return 1;
    for (i = 0; (size_t)i < e->now.d.ns; i++)
        if (e->now.d.s[i].kind == SBX_TAXIWAY && same_name(e->now.d.s[i].name, e->now.d.s[s].name)) {
            n++;
            if (i == s && nth != NULL)
                *nth = n;
        }
    return n;
}

int ape_other_end(const char *name, char out[SBX_NAME_MAX + 1])
{
    int n = 0, i = 0;
    gm_str s;
    if (!sbx_name_ok(SBX_RUNWAY, name, 0))
        return -1;
    while (is_digit(name[i]))
        n = n * 10 + (name[i++] - '0');
    n = n > 18 ? n - 18 : n + 18;
    gm_str_init(&s, out, SBX_NAME_MAX + 1u);
    gm_str_u64(&s, (uint64_t)n);
    if (up(name[i]) == 'L')
        gm_str_putc(&s, 'R');
    else if (up(name[i]) == 'R')
        gm_str_putc(&s, 'L');
    else if (up(name[i]) == 'C')
        gm_str_putc(&s, 'C');
    return 0;
}

/* "33/15", or "33" and the other end follows. Leading zeros go. */
static int runway_ends(const char *text, char a[SBX_NAME_MAX + 1], char b[SBX_NAME_MAX + 1])
{
    char z[2 * SBX_NAME_MAX + 3];
    char *slash, *p;
    if (tidy(text, z, sizeof z) != 0)
        return -1;
    slash = strchr(z, '/');
    if (slash != NULL)
        *slash = '\0';
    p = z;
    while (*p == '0' && is_digit(p[1]))
        p++;
    if (!sbx_name_ok(SBX_RUNWAY, p, 0))
        return -1;
    put(a, SBX_NAME_MAX + 1u, p, NULL, NULL);
    if (slash == NULL)
        return ape_other_end(a, b);
    p = slash + 1;
    while (*p == '0' && is_digit(p[1]))
        p++;
    if (!sbx_name_ok(SBX_RUNWAY, p, 0) || same_name(a, p))
        return -1;
    put(b, SBX_NAME_MAX + 1u, p, NULL, NULL);
    return 0;
}

/* Who has the name: an index, or -1. Taxiways and hold points share theirs,
 * because a command names both. */
static int taken(const ape *e, sbx_kind kind, const char *name, int except)
{
    size_t i;
    int part = -1;
    for (i = 0; i < e->now.d.ns; i++) {
        const sbx_surface *s = &e->now.d.s[i];
        int same = kind == SBX_TAXIWAY || kind == SBX_HOLD ? s->kind == SBX_TAXIWAY || s->kind == SBX_HOLD : s->kind == kind;
        if (same && (int)i != except &&
            (same_name(s->name, name) || (kind == SBX_RUNWAY && same_name(s->name2, name)))) {
            if (kind != SBX_TAXIWAY || s->kind == SBX_HOLD)
                return (int)i;
            part = part < 0 ? (int)i : part;
        }
    }
    return part;
}

int ape_name_check(const ape *e, sbx_kind kind, const char *name, int except, char *why, size_t cap)
{
    char a[2 * SBX_NAME_MAX + 3], b[SBX_NAME_MAX + 1];
    int by;
    if (kind == SBX_RUNWAY) {
        char one[SBX_NAME_MAX + 1];
        if (runway_ends(name, one, b) != 0)
            return refuse(why, cap, T(gui_airport_why_runway_name));
        put(a, sizeof a, one, NULL, NULL);
        by = taken(e, kind, a, except);
        if (by < 0)
            by = taken(e, kind, b, except);
    } else {
        if (tidy(name, a, sizeof a) != 0 || strlen(a) > SBX_NAME_MAX)
            return refuse(why, cap, T(gui_airport_why_name_long));
        if (a[0] == '\0')
            return refuse(why, cap, T(gui_airport_why_name_empty));
        if (kind != SBX_PARKING && sbx_name_ok(SBX_RUNWAY, a, 0)) { /* "taxi a 27" would mean the runway */
            (void)text_snprintf(why, cap, T(gui_airport_why_name_of_runway), a);
            return -1;
        }
        if (!sbx_name_ok(kind, a, 0))
            return refuse(why, cap, kind == SBX_PARKING ? T(gui_airport_why_name_stand) : T(gui_airport_why_name_taxiway));
        by = taken(e, kind, a, except);
        if (by >= 0 && kind == SBX_TAXIWAY && e->now.d.s[by].kind == SBX_TAXIWAY)
            return 1;
    }
    if (by >= 0) {
        char t[2 * SBX_NAME_MAX + 2];
        full_name(&e->now.d.s[by], t, sizeof t);
        KIND_TEXT(why, cap, e->now.d.s[by].kind, gui_airport_why_taken_runway, gui_airport_why_taken_taxiway,
                  gui_airport_why_taken_hold, gui_airport_why_taken_stand, t);
        return -1;
    }
    return 0;
}

void ape_next_name(const ape *e, sbx_kind kind, const char *like, char out[SBX_NAME_MAX + 1])
{
    static const char letters[] = "ABCDEFGHJKLMNPQRSTUVWYZ"; /* I, O and X are not used for taxiways */
    char base[SBX_NAME_MAX + 1], z[SBX_NAME_MAX + 1];
    uint64_t n = 1;
    size_t k = 0, i;
    out[0] = '\0';
    if (like != NULL && tidy(like, base, sizeof base) == 0)
        k = strlen(base);
    else
        base[0] = '\0';
    if (k > 0 && sbx_name_ok(kind, base, 0) && taken(e, kind, base, -1) < 0) {
        put(out, SBX_NAME_MAX + 1u, base, NULL, NULL);
        return;
    }
    if (k == 0 && kind == SBX_TAXIWAY) {
        for (i = 0; i < 4u * (sizeof letters - 1u); i++) { /* A, B .. Z, AA, BB .. */
            size_t r = i / (sizeof letters - 1u) + 1u, j;
            for (j = 0; j < r; j++)
                z[j] = letters[i % (sizeof letters - 1u)];
            z[r] = '\0';
            if (taken(e, kind, z, -1) < 0) {
                put(out, SBX_NAME_MAX + 1u, z, NULL, NULL);
                return;
            }
        }
        put(base, sizeof base, "T", NULL, NULL);
        k = 1;
    } else if (k == 0) {
        put(base, sizeof base, kind == SBX_HOLD ? "HP" : "P", NULL, NULL);
        k = strlen(base);
    } else {
        size_t d = k;
        uint64_t v = 0;
        while (d > 0 && is_digit(base[d - 1u]) && k - d < 6u)
            d--;
        if (d < k && slice_to_u64(slice_make(base + d, k - d), 10, &v) == 0)
            n = v + 1u;
        base[d] = '\0';
        k = d;
    }
    for (i = 0; i < 100000u; i++, n++) {
        gm_str s;
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, base);
        gm_str_u64(&s, n);
        if (s.n >= SBX_NAME_MAX) { /* no room for the number */
            if (k == 0)
                return;
            base[--k] = '\0';
        }
        if (sbx_name_ok(kind, z, 0) && taken(e, kind, z, -1) < 0) {
            put(out, SBX_NAME_MAX + 1u, z, NULL, NULL);
            return;
        }
    }
}

static void fmt_ends(int n, char l, char *out, size_t cap)
{
    char a[SBX_NAME_MAX + 1], b[SBX_NAME_MAX + 1];
    gm_str s;
    gm_str_init(&s, a, sizeof a);
    gm_str_u64(&s, (uint64_t)n);
    if (l)
        gm_str_putc(&s, l);
    if (ape_other_end(a, b) == 0)
        put(out, cap, a, "/", b);
}

void ape_runway_name(const ape *e, sbx_pt a, sbx_pt b, int except, char *out, size_t cap)
{
    double mag = sbx_norm360(sbx_bearing(a, b) + e->now.d.magvar);
    int n = (int)floor(mag / 10.0 + 0.5), i;
    char z[SBX_NAME_MAX + 1], y[SBX_NAME_MAX + 1];
    static const char order[2][3] = {{'L', 'C', 'R'}, {'R', 'C', 'L'}};
    int side = 0;
    gm_str s;
    if (n < 1)
        n = 36;
    if (n > 36)
        n = 1;
    gm_str_init(&s, z, sizeof z);
    gm_str_u64(&s, (uint64_t)n);
    if (ape_other_end(z, y) == 0 && taken(e, SBX_RUNWAY, z, except) < 0 && taken(e, SBX_RUNWAY, y, except) < 0) {
        int other = 0;
        size_t k;
        for (k = 0; k < e->now.d.ns && !other; k++) { /* 9L is there: this is 9R, not 9 */
            const sbx_surface *f = &e->now.d.s[k];
            size_t m = strlen(z), m2 = strlen(y);
            if (f->kind != SBX_RUNWAY || (int)k == except)
                continue;
            other = (strncmp(f->name, z, m) == 0 && is_alpha(f->name[m])) ||
                    (strncmp(f->name, y, m2) == 0 && is_alpha(f->name[m2]));
        }
        if (!other) {
            fmt_ends(n, 0, out, cap);
            return;
        }
    }
    /* left or right of the first parallel? */
    for (i = 0; (size_t)i < e->now.d.ns; i++) {
        const sbx_surface *f = &e->now.d.s[i];
        xy m, d;
        if (i == except || f->kind != SBX_RUNWAY || f->npt < 2)
            continue;
        d = flat(f->pt[0], f->pt[f->npt - 1u]);
        if (fabs(sbx_angle(sbx_bearing(f->pt[0], f->pt[f->npt - 1u]), sbx_bearing(a, b))) > 90.0) {
            d.x = -d.x;
            d.y = -d.y;
        }
        if (fabs(sbx_angle(atan2(d.x, d.y) / DEG, sbx_bearing(a, b))) > 15.0)
            continue;
        m = flat(f->pt[0], a);
        side = d.x * m.y - d.y * m.x < 0.0; /* 1: right of it */
        break;
    }
    for (i = 0; i < 3; i++) {
        char l[SBX_NAME_MAX + 1], r[SBX_NAME_MAX + 1];
        gm_str_init(&s, l, sizeof l);
        gm_str_u64(&s, (uint64_t)n);
        gm_str_putc(&s, order[side][i]);
        if (ape_other_end(l, r) == 0 && taken(e, SBX_RUNWAY, l, except) < 0 && taken(e, SBX_RUNWAY, r, except) < 0) {
            put(out, cap, l, "/", r);
            return;
        }
    }
    for (i = 1; i <= 18; i++) { /* a fourth parallel gets the next number, as at large airports */
        int m = (n + i - 1) % 36 + 1;
        gm_str_init(&s, z, sizeof z);
        gm_str_u64(&s, (uint64_t)m);
        if (ape_other_end(z, y) == 0 && taken(e, SBX_RUNWAY, z, except) < 0 && taken(e, SBX_RUNWAY, y, except) < 0) {
            fmt_ends(m, 0, out, cap);
            return;
        }
    }
    put(out, cap, "", NULL, NULL);
}

/* ---- the pointer: what is there -------------------------------------------------------------- */

/* Is a place inside a ring? */
static int inside(const sbx_ring *r, sbx_pt at)
{
    size_t i, j;
    int in = 0;
    for (i = 0, j = r->npt - 1u; i < r->npt; j = i++) {
        const sbx_pt *a = &r->pt[i], *b = &r->pt[j];
        if ((a->lat > at.lat) != (b->lat > at.lat) &&
            at.lon < (b->lon - a->lon) * (at.lat - a->lat) / (b->lat - a->lat) + a->lon)
            in = !in;
    }
    return in;
}

/* The pavement at a place: the topmost outline, not in its holes. -1: none. */
static int ring_at(const ape *e, sbx_pt at)
{
    size_t i;
    int found = -1, outline = -1;
    for (i = 0; i < e->now.d.nring; i++) {
        const sbx_ring *r = &e->now.d.ring[i];
        if (!r->hole)
            outline = (int)i;
        if (r->npt < 3 || !inside(r, at))
            continue;
        if (!r->hole)
            found = (int)i;
        else if (found == outline)
            found = -1;
    }
    return found;
}

/* handle: the one that turns a chosen stand counts. */
static ape_hit hit(const ape *e, sbx_pt at, double tol, int handle)
{
    ape_hit best, line;
    size_t i, k;
    double tie = 0.0;
    memset(&best, 0, sizeof best);
    best.s = best.p = -1;
    best.ft = tol;
    line = best;
    if (handle && e->tool == APE_T_SELECT && e->now.nsel == 1 && e->now.d.s[e->now.sel[0].s].kind == SBX_PARKING) {
        const sbx_surface *s = &e->now.d.s[e->now.sel[0].s];
        double hdg = s->have_heading ? s->heading : 0.0;
        xy h = flat(at, sbx_offset(s->pt[0], hdg, APE_HANDLE * tol / FT_PER_NM));
        if (len(h) <= tol) {
            best.kind = APE_H_HEADING;
            best.s = e->now.sel[0].s;
            best.p = 0;
            best.at = unflat(at, h.x, h.y);
            best.ft = len(h);
            return best;
        }
    }
    for (i = 0; i < e->now.d.ns; i++) {
        const sbx_surface *s = &e->now.d.s[i];
        int chosen = ape_touched(e, (int)i);
        xy a = {0, 0}, b;
        for (k = 0; k < s->npt; k++, a = b) {
            double d;
            b = flat(at, s->pt[k]);
            d = len(b);
            /* of points on one spot, the one of the surface that is chosen */
            if (d <= tol && (best.kind == APE_H_NONE || d - (chosen ? 0.35 * tol : 0.0) < best.ft - tie)) {
                best.kind = APE_H_POINT;
                best.s = (int)i;
                best.p = (int)k;
                best.at = s->pt[k];
                best.ft = d;
                tie = chosen ? 0.35 * tol : 0.0;
            }
            if (k > 0 && is_line(s)) {
                double t;
                xy q = nearest(a, b, &t);
                d = len(q);
                if (d <= tol && (line.kind == APE_H_NONE || d - (chosen ? 0.35 * tol : 0.0) < line.ft)) {
                    xy m;
                    line.kind = APE_H_LINE;
                    line.s = (int)i;
                    line.p = (int)k - 1;
                    line.at = unflat(at, q.x, q.y);
                    line.ft = d - (chosen ? 0.35 * tol : 0.0);
                    m.x = (a.x + b.x) / 2.0;
                    m.y = (a.y + b.y) / 2.0;
                    if (chosen && s->kind == SBX_TAXIWAY && e->now.nsel == 1 && len(m) <= tol && hypot(b.x - a.x, b.y - a.y) > 6.0 * tol) {
                        line.kind = APE_H_MID;
                        line.at = unflat(at, m.x, m.y);
                    }
                }
            }
        }
    }
    if (line.ft < 0.0)
        line.ft = 0.0;
    if (best.kind == APE_H_NONE && line.kind == APE_H_NONE && e->pave_open && e->tool == APE_T_SELECT &&
        (best.s = ring_at(e, at)) >= 0) {
        best.kind = APE_H_RING;
        best.at = at;
        best.ft = 0.0;
        return best;
    }
    return best.kind != APE_H_NONE ? best : line;
}

ape_hit ape_hit_test(const ape *e, sbx_pt at, double tol) { return hit(e, at, tol, 1); }

static int held_surface(const ape *e, int s)
{
    size_t i;
    for (i = 0; i < e->nheld; i++)
        if (e->held[i].s == s)
            return 1;
    return 0;
}

ape_snap ape_snap_at(const ape *e, sbx_pt at, double tol, int mods, int moving)
{
    ape_snap r;
    double pd = tol, ld = tol;
    size_t i, k;
    int own = moving ? e->grab.s : e->draft_s, taxi_only;
    ape_snap line;
    r.kind = APE_S_NONE;
    r.s = r.p = -1;
    r.at = at;
    line = r;
    if (mods & APE_M_FREE)
        return r;
    taxi_only = moving ? own >= 0 && e->now.d.s[own].kind == SBX_HOLD : e->tool == APE_T_HOLD;
    if (moving ? own >= 0 && e->now.d.s[own].kind == SBX_PARKING : e->tool == APE_T_PARKING)
        return r; /* a parking space is where it is put */
    for (i = 0; i < e->now.d.ns; i++) {
        const sbx_surface *s = &e->now.d.s[i];
        xy a = {0, 0}, b;
        if (!is_line(s) || (int)i == own || (taxi_only && s->kind != SBX_TAXIWAY) ||
            (moving && held_surface(e, (int)i)))
            continue;
        for (k = 0; k < s->npt; k++, a = b) {
            double d;
            b = flat(at, s->pt[k]);
            d = len(b);
            if (d <= pd) {
                pd = d;
                r.kind = APE_S_POINT;
                r.s = (int)i;
                r.p = (int)k;
                r.at = s->pt[k];
            }
            if (k > 0) {
                double t;
                xy q = nearest(a, b, &t);
                d = len(q);
                if (d < ld) {
                    ld = d;
                    line.kind = APE_S_LINE;
                    line.s = (int)i;
                    line.p = (int)k - 1;
                    line.at = unflat(at, q.x, q.y);
                }
            }
        }
    }
    if (r.kind != APE_S_NONE)
        return r;
    if (line.kind != APE_S_NONE)
        return line;
    if (!moving && (mods & APE_M_ADD) && e->ndraft > 0) {
        /* steps of 15 degrees from the leg before; the first leg, from the first runway */
        sbx_pt from = e->draft[e->ndraft - 1u].at;
        double base = 0.0, c, dist;
        if (e->ndraft > 1) {
            base = sbx_bearing(e->draft[e->ndraft - 2u].at, from);
        } else {
            for (i = 0; i < e->now.d.ns; i++)
                if (e->now.d.s[i].kind == SBX_RUNWAY && e->now.d.s[i].npt > 1) {
                    base = sbx_bearing(e->now.d.s[i].pt[0], e->now.d.s[i].pt[e->now.d.s[i].npt - 1u]);
                    break;
                }
        }
        c = base + 15.0 * floor(sbx_angle(base, sbx_bearing(from, at)) / 15.0 + 0.5);
        dist = sbx_dist_ft(from, at) * cos(sbx_angle(c, sbx_bearing(from, at)) * DEG);
        r.kind = APE_S_ANGLE;
        r.at = sbx_offset(from, sbx_norm360(c), dist / FT_PER_NM);
    }
    return r;
}

size_t ape_near_at(const ape *e, sbx_pt at, int skip, ape_near *out, size_t cap)
{
    size_t i, k, n = 0;
    double reach = SBX_JOIN_FT / FT_PER_DEG * 1.05, wide = reach / (cos(at.lat * DEG) + 1e-9);
    for (i = 0; i < e->now.d.ns; i++) {
        const sbx_surface *s = &e->now.d.s[i];
        ape_near m;
        size_t j;
        if (!is_line(s) || (int)i == skip)
            continue;
        m.s = (int)i;
        m.p = -1;
        m.ft = SBX_JOIN_FT;
        for (k = 0; k < s->npt; k++) {
            double d;
            if (fabs(s->pt[k].lat - at.lat) > reach || fabs(s->pt[k].lon - at.lon) > wide)
                continue;
            d = sbx_dist_ft(at, s->pt[k]);
            if (d <= m.ft) {
                m.ft = d;
                m.p = (int)k;
            }
        }
        if (m.p < 0)
            continue;
        for (j = n < cap ? n : cap; j > 0 && out[j - 1u].ft > m.ft; j--)
            if (j < cap)
                out[j] = out[j - 1u];
        if (j < cap) {
            out[j] = m;
            n = n < cap ? n + 1u : n;
        }
    }
    return n;
}

/* ---- changes: small pieces -------------------------------------------------------------------- */

/* Surface s is met at a place on its line: a point there, unless one is close. 0 or -1. */
static int meet(sbx_surface *s, sbx_pt at)
{
    size_t k, best = 0;
    double bd = -1.0, t;
    for (k = 0; k < s->npt; k++)
        if (sbx_dist_ft(s->pt[k], at) <= ON_LINE_FT)
            return 0;
    for (k = 1; k < s->npt; k++) {
        double d = len(nearest(flat(at, s->pt[k - 1u]), flat(at, s->pt[k]), &t));
        if (bd < 0.0 || d < bd) {
            bd = d;
            best = k;
        }
    }
    if (bd < 0.0)
        return -1;
    if (s->npt >= SBX_APT_MAX_POINTS)
        return -1;
    return sbx_surface_insert(s, best, at);
}

/* The selection's points that exist, after points came or went. */
static void sel_repair(ape *e)
{
    size_t i = 0;
    while (i < e->now.nsel) {
        ape_ref r = e->now.sel[i];
        if ((size_t)r.s >= e->now.d.ns || (r.p >= 0 && (size_t)r.p >= e->now.d.s[r.s].npt))
            sel_drop(e, r.s, r.p);
        else
            i++;
    }
    if (e->now.prime.s >= 0 && ((size_t)e->now.prime.s >= e->now.d.ns ||
                                (e->now.prime.p >= 0 && (size_t)e->now.prime.p >= e->now.d.s[e->now.prime.s].npt)))
        prime(e, e->now.nsel ? e->now.sel[0].s : -1, e->now.nsel ? e->now.sel[0].p : -1);
}

/* The same place in the document after others got points: which index of s it has now. */
static int point_at(const sbx_surface *s, sbx_pt at)
{
    size_t k;
    for (k = 0; k < s->npt; k++)
        if (s->pt[k].lat == at.lat && s->pt[k].lon == at.lon)
            return (int)k;
    return -1;
}

typedef enum { V_MOVE, V_DELETE, V_REVERSE, V_DUPLICATE } verb;

/* What a step does to the selection. One thing is named, several are counted. */
static void sel_words(const ape *e, verb v, char *z, size_t cap)
{
    size_t whole = ape_selected_whole(e);
    int n = (int)e->now.nsel;
    if (n == 1 && whole == 1) {
        const sbx_surface *f = &e->now.d.s[e->now.sel[0].s];
        char t[2 * SBX_NAME_MAX + 2];
        full_name(f, t, sizeof t);
        switch (v) {
        case V_MOVE:
            KIND_TEXT(z, cap, f->kind, gui_airport_step_move_runway, gui_airport_step_move_taxiway, gui_airport_step_move_hold,
                      gui_airport_step_move_stand, t);
            return;
        case V_DELETE:
            KIND_TEXT(z, cap, f->kind, gui_airport_step_delete_runway, gui_airport_step_delete_taxiway,
                      gui_airport_step_delete_hold, gui_airport_step_delete_stand, t);
            return;
        case V_REVERSE: /* only runways and taxiways have a direction */
            (void)text_snprintf(z, cap,
                                f->kind == SBX_RUNWAY ? T(gui_airport_step_reverse_runway) : T(gui_airport_step_reverse_taxiway), t);
            return;
        case V_DUPLICATE:
        default:
            KIND_TEXT(z, cap, f->kind, gui_airport_step_duplicate_runway, gui_airport_step_duplicate_taxiway,
                      gui_airport_step_duplicate_hold, gui_airport_step_duplicate_stand, t);
            return;
        }
    }
    if (whole > 0) {
        switch (v) {
        case V_MOVE: (void)text_snprintf(z, cap, TN(gui_airport_step_move_items, n), n); return;
        case V_DELETE: (void)text_snprintf(z, cap, TN(gui_airport_step_delete_items, n), n); return;
        case V_REVERSE: (void)text_snprintf(z, cap, TN(gui_airport_step_reverse_items, n), n); return;
        case V_DUPLICATE:
        default: (void)text_snprintf(z, cap, TN(gui_airport_step_duplicate_items, n), n); return;
        }
    }
    switch (v) { /* points: they are not duplicated */
    case V_DELETE:
        if (n == 1)
            put(z, cap, T(gui_airport_step_delete_point), NULL, NULL);
        else
            (void)text_snprintf(z, cap, TN(gui_airport_step_delete_points, n), n);
        return;
    case V_REVERSE:
        if (n == 1)
            put(z, cap, T(gui_airport_step_reverse_point), NULL, NULL);
        else
            (void)text_snprintf(z, cap, TN(gui_airport_step_reverse_points, n), n);
        return;
    case V_MOVE:
    case V_DUPLICATE:
    default:
        if (n == 1)
            put(z, cap, T(gui_airport_step_move_point), NULL, NULL);
        else
            (void)text_snprintf(z, cap, TN(gui_airport_step_move_points, n), n);
        return;
    }
}

/* ---- the pointer: tools ------------------------------------------------------------------------ */

static void hold(ape *e, int s, int p)
{
    size_t i, was = e->capheld;
    for (i = 0; i < e->nheld; i++)
        if (e->held[i].s == s && e->held[i].p == p)
            return;
    if (grow((void **)&e->held, &e->capheld, e->nheld + 1u, sizeof *e->held) != 0)
        return;
    if (e->capheld != was) {
        sbx_pt *w = realloc(e->was, e->capheld * sizeof *w);
        if (w == NULL) {
            e->capheld = was;
            return;
        }
        e->was = w;
    }
    e->held[e->nheld].s = s;
    e->held[e->nheld].p = p;
    e->was[e->nheld++] = e->now.d.s[s].pt[p];
}

/* What moves with a drag: the selection's points, and those of others on the same spots. */
static void hold_all(ape *e, int alone)
{
    size_t i, k, n;
    e->nheld = 0;
    for (i = 0; i < e->now.nsel; i++) {
        ape_ref r = e->now.sel[i];
        if (r.p >= 0) {
            hold(e, r.s, r.p);
            continue;
        }
        for (k = 0; k < e->now.d.s[r.s].npt; k++) /* each once: no search for them */
            hold(e, r.s, (int)k);
    }
    if (!e->linked || alone)
        return;
    n = e->nheld;
    for (i = 0; i < n; i++) {
        const sbx_surface *s = &e->now.d.s[e->held[i].s];
        ape_near nb[12];
        size_t m;
        if (s->kind == SBX_PARKING)
            continue;
        m = ape_near_at(e, s->pt[e->held[i].p], e->held[i].s, nb, 12);
        for (k = 0; k < m; k++)
            if (nb[k].ft <= APE_LINKED_FT && !ape_selected(e, nb[k].s, nb[k].p))
                hold(e, nb[k].s, nb[k].p);
    }
}

/* A runway stays a straight line when an end or a point of it moves: the
 * points between slide along it. */
static void lay_runways(ape *e)
{
    size_t i, k;
    for (i = 0; i < e->now.d.ns; i++) {
        sbx_surface *s = &e->now.d.s[i];
        const sbx_surface *was;
        xy a, b;
        double t;
        int bent = 0;
        if (s->kind != SBX_RUNWAY || s->npt < 3 || !held_surface(e, (int)i))
            continue;
        was = &e->past[e->npast - 1u].d.s[i]; /* a drag has a step open: where all of it was */
        if (was->npt != s->npt)
            continue;
        for (k = 1; k + 1u < s->npt && !bent; k++)
            bent = len(nearest(flat(was->pt[k], was->pt[0]), flat(was->pt[k], was->pt[was->npt - 1u]), &t)) > STRAIGHT_FT;
        if (bent)
            continue;
        for (k = 1; k + 1u < s->npt; k++) {
            sbx_pt from = was->pt[k];
            size_t h;
            xy q;
            for (h = 0; h < e->nheld; h++)
                if (e->held[h].s == (int)i && e->held[h].p == (int)k)
                    from = s->pt[k];
            a = flat(from, s->pt[0]);
            b = flat(from, s->pt[s->npt - 1u]);
            q = nearest(a, b, &t);
            s->pt[k] = unflat(from, q.x, q.y);
        }
    }
}

void ape_hover(ape *e, sbx_pt at, double tol, int mods)
{
    if (e->drag != APE_D_NONE)
        return;
    e->over = ape_hit_test(e, at, tol);
    if (e->tool == APE_T_SELECT || e->tool == APE_T_ROUTE) {
        e->snap.kind = APE_S_NONE;
        e->snap.at = at;
    } else {
        e->snap = ape_snap_at(e, at, tol, mods, 0);
    }
}

/* Parking spaces can be put right while the parking tool is on. */
static int selects(const ape *e, const ape_hit *h)
{
    return e->tool == APE_T_SELECT ||
           (e->ndraft == 0 && h->kind == APE_H_POINT &&
            ((e->tool == APE_T_PARKING && e->now.d.s[h->s].kind == SBX_PARKING) ||
             (e->tool == APE_T_HOLD && e->now.d.s[h->s].kind == SBX_HOLD)));
}

int ape_press(ape *e, sbx_pt at, double tol, int mods)
{
    ape_hit h = hit(e, at, tol, !(mods & APE_M_ADD));
    e->moved = 0;
    e->click_only = 0;
    e->from = e->to = at;
    e->grab = h;
    e->nheld = 0;
    if (!selects(e, &h)) {
        e->drag = APE_D_PAN; /* a click draws; a drag moves the map */
        return e->drag;
    }
    if (h.kind == APE_H_NONE || h.kind == APE_H_RING) {
        e->drag = (mods & APE_M_ADD) ? APE_D_BOX : APE_D_PAN;
        return e->drag;
    }
    if (h.kind == APE_H_HEADING) {
        e->drag = APE_D_WAIT;
        return e->drag;
    }
    if (mods & APE_M_ADD) {
        ape_select(e, h.s, h.kind == APE_H_POINT ? h.p : -1, 1);
        e->drag = APE_D_WAIT;
        e->grab.kind = APE_H_NONE; /* a drag does nothing */
        return e->drag;
    }
    if (h.kind == APE_H_LINE && ape_touched(e, h.s) != 2) {
        e->drag = APE_D_PAN; /* a line is moved only when it is chosen; a click chooses it */
        return e->drag;
    }
    if (h.kind == APE_H_POINT) {
        int whole = ape_touched(e, h.s) == 2;
        if (!ape_selected(e, h.s, h.p) || (whole && e->now.nsel == 1 && e->now.d.s[h.s].npt > 1))
            ape_select(e, h.s, h.p, 0);
        else
            e->click_only = 1;
    }
    e->drag = APE_D_WAIT;
    return e->drag;
}

int ape_drag(ape *e, sbx_pt at, double tol, int mods)
{
    size_t i;
    xy d;
    if (e->drag == APE_D_PAN || e->drag == APE_D_NONE) {
        e->moved = 1;
        return e->drag;
    }
    if (e->drag == APE_D_BOX) {
        e->moved = 1;
        e->to = at;
        return e->drag;
    }
    if (e->drag == APE_D_WAIT) {
        char z[APE_LABEL];
        if (e->grab.kind == APE_H_NONE)
            return e->drag;
        ape_seal(e);
        if (e->grab.kind == APE_H_HEADING) {
            if (step(e, T(gui_airport_step_turn_stand), K_DRAG) != 0) {
                e->grab.kind = APE_H_NONE;
                return e->drag;
            }
        } else if (e->grab.kind == APE_H_MID) {
            if (step(e, T(gui_airport_step_add_point), K_DRAG) != 0 ||
                sbx_surface_insert(&e->now.d.s[e->grab.s], (size_t)e->grab.p + 1u, e->grab.at) != 0) {
                give_up(e);
                e->grab.kind = APE_H_NONE;
                return e->drag;
            }
            e->grab.kind = APE_H_POINT;
            e->grab.p++;
            ape_select(e, e->grab.s, e->grab.p, 0);
        } else {
            sel_words(e, V_MOVE, z, sizeof z);
            if (step(e, z, K_DRAG) != 0) {
                e->grab.kind = APE_H_NONE;
                return e->drag;
            }
        }
        if (e->grab.kind != APE_H_HEADING)
            hold_all(e, (mods & APE_M_FREE) != 0);
        e->drag = APE_D_MOVE;
        e->moved = 1;
    }
    if (e->grab.kind == APE_H_HEADING) {
        sbx_surface *f = &e->now.d.s[e->grab.s];
        double c = sbx_bearing(f->pt[0], at), by = (mods & APE_M_ADD) ? 15.0 : 1.0;
        if (!(mods & APE_M_FREE))
            c = sbx_norm360(floor(c / by + 0.5) * by);
        f->have_heading = 1;
        f->heading = c;
        e->stand_heading = c;
        e->to = at;
        touch(e);
        return e->drag;
    }
    /* the grabbed place goes to the pointer, or to what it snaps to there */
    if (e->grab.kind == APE_H_POINT) {
        e->snap = ape_snap_at(e, at, tol, mods, 1);
        d = flat(e->grab.at, e->snap.at);
    } else {
        e->snap.kind = APE_S_NONE;
        e->snap.at = at;
        d = flat(e->from, at);
    }
    for (i = 0; i < e->nheld; i++)
        e->now.d.s[e->held[i].s].pt[e->held[i].p] = unflat(e->was[i], d.x, d.y);
    if (e->grab.kind == APE_H_POINT && e->snap.kind == APE_S_POINT)
        e->now.d.s[e->grab.s].pt[e->grab.p] = e->snap.at; /* exactly */
    if (!(mods & APE_M_FREE))
        lay_runways(e);
    e->to = at;
    touch(e);
    return e->drag;
}

static int same_place(sbx_pt a, sbx_pt b) { return sbx_dist_ft(a, b) < SAME_FT; }

static void draft_add(ape *e, ape_snap s)
{
    if (e->ndraft > 0 && same_place(e->draft[e->ndraft - 1u].at, s.at))
        return;
    if (e->ndraft >= SBX_APT_MAX_POINTS - 1u) {
        (void)text_snprintf(e->refused, sizeof e->refused, T(gui_airport_too_many_line_points), (int)SBX_APT_MAX_POINTS);
        return;
    }
    if (grow((void **)&e->draft, &e->capdraft, e->ndraft + 1u, sizeof *e->draft) != 0)
        return;
    e->draft[e->ndraft++] = s;
}

/* A hold point near a runway is for that runway. */
static void nearest_runway(const ape *e, sbx_surface *f)
{
    double best = 1000.0; /* feet from the centre line */
    size_t i, k;
    for (i = 0; i < e->now.d.ns; i++) {
        const sbx_surface *w = &e->now.d.s[i];
        if (w->kind != SBX_RUNWAY)
            continue;
        for (k = 1; k < w->npt; k++) {
            double t, d = len(nearest(flat(f->pt[0], w->pt[k - 1u]), flat(f->pt[0], w->pt[k]), &t));
            if (d < best) {
                best = d;
                f->hold = SBX_HOLD_RUNWAY;
                /* the end it is nearer to: where those who hold there line up */
                put(f->hold_runway, sizeof f->hold_runway,
                    sbx_dist_ft(f->pt[0], w->pt[0]) <= sbx_dist_ft(f->pt[0], w->pt[w->npt - 1u]) ? w->name : w->name2,
                    NULL, NULL);
            }
        }
    }
}

static void guess_hold(ape *e, int s) { nearest_runway(e, &e->now.d.s[s]); }

static void click_parking(ape *e, ape_snap s, sbx_kind kind)
{
    char name[SBX_NAME_MAX + 1];
    ape_tool t = kind == SBX_HOLD ? APE_T_HOLD : APE_T_PARKING;
    char title[APE_LABEL];
    sbx_surface *f;
    ape_next_name(e, kind, e->next[t], name);
    if (name[0] == '\0' || !room_for(e, 1))
        return;
    (void)text_snprintf(title, sizeof title, kind == SBX_HOLD ? T(gui_airport_step_add_hold) : T(gui_airport_step_add_stand), name);
    if (step(e, title, 0) != 0)
        return;
    f = sbx_apt_add(&e->now.d, kind, name, "");
    if (f != NULL && kind == SBX_PARKING && e->stand_heading >= 0.0) {
        f->have_heading = 1;
        f->heading = e->stand_heading;
    }
    if (f == NULL || sbx_surface_insert(f, 0, s.at) != 0 ||
        (kind == SBX_HOLD && s.kind == APE_S_LINE && meet(&e->now.d.s[s.s], s.at) != 0)) {
        give_up(e);
        return;
    }
    if (kind == SBX_HOLD)
        guess_hold(e, (int)e->now.d.ns - 1);
    ape_select(e, (int)e->now.d.ns - 1, -1, 0);
    if (done(e) == 0)
        put(e->next[t], sizeof e->next[t], name, NULL, NULL); /* the next one counts on from it */
}

void ape_release(ape *e, sbx_pt at, double tol, int mods)
{
    int was = e->drag;
    ape_hit h = e->grab;
    e->drag = APE_D_NONE;
    if (was == APE_D_MOVE) {
        ape_snap s = e->snap;
        if (e->grab.kind == APE_H_POINT && s.kind == APE_S_LINE && (size_t)s.s < e->now.d.ns)
            (void)meet(&e->now.d.s[s.s], s.at); /* they meet there now */
        e->nheld = 0;
        e->snap.kind = APE_S_NONE;
        touch(e);
        ape_seal(e);
        return;
    }
    e->nheld = 0;
    if (was == APE_D_BOX) {
        if (e->moved)
            ape_select_box(e, e->from, at, 1);
        return;
    }
    if (e->moved || was == APE_D_NONE)
        return;
    if (was == APE_D_WAIT) {
        if (h.kind == APE_H_HEADING) { /* the handle may lie on the next stand: a click means that one */
            h = hit(e, at, tol, 0);
            if ((h.kind == APE_H_POINT || h.kind == APE_H_LINE) && h.s != e->grab.s)
                ape_select(e, h.s, h.kind == APE_H_POINT ? h.p : -1, 0);
        } else if (e->click_only) /* one of several: now only this one */
            ape_select(e, h.s, h.kind == APE_H_POINT ? h.p : -1, 0);
        return;
    }
    /* a click where a drag would have moved the map */
    switch (e->tool) {
    case APE_T_SELECT:
        if (h.kind == APE_H_RING) {
            ape_select_none(e);
            e->ring = h.s;
        } else if (h.kind != APE_H_NONE)
            ape_select(e, h.s, h.kind == APE_H_POINT ? h.p : -1, (mods & APE_M_ADD) != 0);
        else if (!(mods & APE_M_ADD))
            ape_select_none(e);
        break;
    case APE_T_TAXIWAY: draft_add(e, ape_snap_at(e, at, tol, mods, 0)); break;
    case APE_T_RUNWAY:
        draft_add(e, ape_snap_at(e, at, tol, mods | (e->ndraft ? 0 : APE_M_FREE), 0));
        if (e->ndraft >= 2)
            (void)ape_finish(e);
        break;
    case APE_T_PARKING: click_parking(e, ape_snap_at(e, at, tol, mods, 0), SBX_PARKING); break;
    case APE_T_HOLD: click_parking(e, ape_snap_at(e, at, tol, mods, 0), SBX_HOLD); break;
    case APE_T_ROUTE:
        if (h.kind == APE_H_NONE)
            break;
        if (e->now.d.s[h.s].kind == SBX_PARKING && !e->route.path[0])
            (void)ape_route_from(e, e->now.d.s[h.s].name);
        else if (!e->route.have_start && e->now.d.s[h.s].kind != SBX_HOLD)
            ape_route_at(e, h.at);
        else
            ape_route_add(e, h.s, h.at);
        break;
    default: break;
    }
    e->snap.kind = APE_S_NONE;
}

void ape_double(ape *e, sbx_pt at, double tol, int mods)
{
    ape_hit h;
    (void)mods;
    e->drag = APE_D_NONE;
    if (e->tool == APE_T_TAXIWAY || e->tool == APE_T_RUNWAY) {
        (void)ape_finish(e); /* the first click put the point */
        return;
    }
    if (e->tool != APE_T_SELECT)
        return;
    h = ape_hit_test(e, at, tol);
    if (h.kind == APE_H_LINE || h.kind == APE_H_MID)
        (void)ape_insert(e, h.s, h.p + 1, h.at);
}

static void drop_draft(ape *e)
{
    e->ndraft = 0;
    e->draft_s = -1;
    e->snap.kind = APE_S_NONE;
}

static int finish_runway(ape *e)
{
    char name[2 * SBX_NAME_MAX + 2], a[SBX_NAME_MAX + 1], b[SBX_NAME_MAX + 1], z[APE_LABEL];
    sbx_surface *s;
    sbx_pt p0 = e->draft[0].at, p1 = e->draft[1].at;
    int i;
    put(name, sizeof name, e->numbers_auto ? "" : e->next[APE_T_RUNWAY], NULL, NULL);
    if (name[0] == '\0' || ape_name_check(e, SBX_RUNWAY, name, -1, NULL, 0) != 0)
        ape_runway_name(e, p0, p1, -1, name, sizeof name);
    if (runway_ends(name, a, b) != 0)
        return -1;
    (void)text_snprintf(z, sizeof z, T(gui_airport_step_draw_runway), name);
    if (!room_for(e, 1) || step(e, z, 0) != 0)
        return -1;
    s = sbx_apt_add(&e->now.d, SBX_RUNWAY, a, b);
    if (s == NULL || sbx_surface_insert(s, 0, p0) != 0 || sbx_surface_insert(s, 1, p1) != 0) {
        give_up(e);
        return -1;
    }
    i = (int)e->now.d.ns - 1;
    if (e->connect && sbx_apt_join(&e->now.d, i) < 0) {
        give_up(e);
        return -1;
    }
    ape_select(e, i, -1, 0);
    return done(e);
}

/* A new taxiway, right behind the other parts of that name in the file. Its index, or -1. */
static int add_taxiway(ape *e, const char *name)
{
    int i, last = -1;
    for (i = 0; (size_t)i < e->now.d.ns; i++)
        if (e->now.d.s[i].kind == SBX_TAXIWAY && same_name(e->now.d.s[i].name, name))
            last = i;
    if (sbx_apt_add(&e->now.d, SBX_TAXIWAY, name, "") == NULL)
        return -1;
    i = (int)e->now.d.ns - 1;
    if (last >= 0 && last + 1 < i) {
        size_t k;
        if (sbx_apt_move(&e->now.d, (size_t)i, (size_t)last + 1u) != 0)
            return -1;
        i = last + 1;
        for (k = 0; k < e->ndraft; k++) /* where the draft snapped to moved up */
            if (e->draft[k].s >= i)
                e->draft[k].s++;
    }
    return i;
}

static int finish_taxiway(ape *e)
{
    char name[SBX_NAME_MAX + 1], z[APE_LABEL];
    size_t k;
    int i = e->draft_s;
    sbx_surface *s;
    if (i >= 0) {
        (void)text_snprintf(z, sizeof z, T(gui_airport_step_extend), e->now.d.s[i].name);
        if (step(e, z, 0) != 0)
            return -1;
    } else {
        /* the name that was typed, also when it makes this another part of that taxiway */
        if (tidy(e->next[APE_T_TAXIWAY], name, sizeof name) != 0 || ape_name_check(e, SBX_TAXIWAY, name, -1, NULL, 0) < 0)
            ape_next_name(e, SBX_TAXIWAY, e->next[APE_T_TAXIWAY], name);
        (void)text_snprintf(z, sizeof z, T(gui_airport_step_draw_taxiway), name);
        if (name[0] == '\0' || !room_for(e, 1) || step(e, z, 0) != 0)
            return -1;
        i = add_taxiway(e, name);
        if (i < 0)
            goto fail;
    }
    s = &e->now.d.s[i];
    for (k = e->draft_s >= 0 ? 1u : 0u; k < e->ndraft; k++) /* an extension's first point is there already */
        if (s->npt >= SBX_APT_MAX_POINTS ||
            sbx_surface_insert(s, e->draft_s >= 0 && !e->draft_end ? 0 : s->npt, e->draft[k].at) != 0)
            goto fail;
    for (k = 0; k < e->ndraft; k++)
        if (e->draft[k].kind == APE_S_LINE && (size_t)e->draft[k].s < e->now.d.ns &&
            meet(&e->now.d.s[e->draft[k].s], e->draft[k].at) != 0)
            goto fail;
    if (e->connect && sbx_apt_join(&e->now.d, i) < 0)
        goto fail;
    ape_select(e, i, -1, 0);
    if (done(e) != 0)
        return -1;
    e->next[APE_T_TAXIWAY][0] = '\0';
    return 0;
fail:
    give_up(e);
    return -1;
}

int ape_finish(ape *e)
{
    size_t n = e->ndraft;
    if (n == 0)
        return 0;
    if (n >= 2) {
        if (e->tool == APE_T_RUNWAY)
            (void)finish_runway(e);
        else
            (void)finish_taxiway(e);
    }
    drop_draft(e);
    return 1;
}

int ape_branch(ape *e, int s, int p)
{
    ape_snap at;
    if (s < 0 || (size_t)s >= e->now.d.ns || e->now.d.s[s].kind != SBX_TAXIWAY || p < 0 ||
        (size_t)p >= e->now.d.s[s].npt)
        return -1;
    ape_set_tool(e, APE_T_TAXIWAY);
    (void)ape_finish(e);
    put(e->next[APE_T_TAXIWAY], sizeof e->next[0], e->now.d.s[s].name, NULL, NULL);
    at.kind = APE_S_POINT;
    at.s = s;
    at.p = p;
    at.at = e->now.d.s[s].pt[p];
    draft_add(e, at);
    return 0;
}

int ape_cancel(ape *e)
{
    if (e->drag == APE_D_MOVE) {
        give_up(e);
        e->drag = APE_D_NONE;
        e->nheld = 0;
        e->snap.kind = APE_S_NONE;
        return 1;
    }
    if (e->drag != APE_D_NONE) {
        int box = e->drag == APE_D_BOX;
        e->drag = APE_D_NONE;
        if (box)
            return 1;
    }
    if (e->ndraft > 0) {
        drop_draft(e);
        return 1;
    }
    if (e->tool != APE_T_SELECT) {
        ape_set_tool(e, APE_T_SELECT);
        return 1;
    }
    if (e->now.nsel > 0) {
        ape_select_none(e);
        return 1;
    }
    return 0;
}

void ape_set_tool(ape *e, ape_tool t)
{
    if (t == e->tool)
        return;
    (void)ape_finish(e); /* what was drawn so far is kept */
    if (e->drag == APE_D_MOVE)
        give_up(e);
    e->drag = APE_D_NONE;
    e->nheld = 0;
    e->tool = t;
    e->snap.kind = APE_S_NONE;
}

int ape_extend(ape *e, int s, int end)
{
    ape_snap p;
    if (s < 0 || (size_t)s >= e->now.d.ns || e->now.d.s[s].kind != SBX_TAXIWAY || e->now.d.s[s].npt == 0)
        return -1;
    ape_set_tool(e, APE_T_TAXIWAY);
    (void)ape_finish(e);
    p.kind = APE_S_NONE;
    p.s = p.p = -1;
    p.at = e->now.d.s[s].pt[end ? e->now.d.s[s].npt - 1u : 0u];
    draft_add(e, p);
    e->draft_s = s;
    e->draft_end = end != 0;
    return 0;
}

int ape_draft_measure(const ape *e, double *total, double *leg, double *course)
{
    size_t k;
    sbx_pt last;
    if (e->ndraft == 0)
        return -1;
    *total = 0.0;
    for (k = 1; k < e->ndraft; k++)
        *total += sbx_dist_ft(e->draft[k - 1u].at, e->draft[k].at);
    last = e->draft[e->ndraft - 1u].at;
    *leg = sbx_dist_ft(last, e->snap.at);
    *course = sbx_bearing(last, e->snap.at);
    *total += *leg;
    return 0;
}

/* ---- changes: the header ------------------------------------------------------------------------ */

static const struct {
    text_ref step; /* for the undo label */
    double lo, hi;
    text_ref why;
} FIELD[APE_FIELDS] = {
    {TR(gui_airport_step_set_icao), 0, 0, TR(gui_airport_why_icao)},
    {TR(gui_airport_step_set_name), 0, 0, TR(gui_airport_why_name)},
    {TR(gui_airport_step_set_variation), -180.0, 180.0, TR(gui_airport_why_variation)},
    {TR(gui_airport_step_set_elevation), -2000.0, 20000.0, TR(gui_airport_why_elevation)},
    {TR(gui_airport_step_set_pattern), -1000.0, 25000.0, TR(gui_airport_why_pattern)},
    {TR(gui_airport_step_set_pattern_size), 0.1, 20.0, TR(gui_airport_why_pattern_size)},
    {TR(gui_airport_step_set_climb_props), 100.0, 60000.0, TR(gui_airport_why_climb_props)},
    {TR(gui_airport_step_set_climb_jets), 100.0, 60000.0, TR(gui_airport_why_climb_jets)},
    {TR(gui_airport_step_set_jets), 0, 0, TR(gui_airport_why_jets)},
    {TR(gui_airport_step_set_turboprops), 0, 0, TR(gui_airport_why_turboprops)},
    {TR(gui_airport_step_set_registration), 0, 0, TR(gui_airport_why_registration)},
};

static double *field_num(sbx_apt *a, ape_field f)
{
    switch (f) {
    case APE_F_MAGVAR: return &a->magvar;
    case APE_F_FIELD: return &a->field_ft;
    case APE_F_PATTERN: return &a->pattern_ft;
    case APE_F_PATTERN_NM: return &a->pattern_nm;
    case APE_F_PROPS: return &a->climb_props_ft;
    case APE_F_JETS: return &a->climb_jets_ft;
    default: return NULL;
    }
}

/* As few decimals as say it (up to 6). */
static void put_num(double v, char *out, size_t cap)
{
    gm_str s;
    int d;
    for (d = 0; d < 6; d++) {
        double k = pow(10.0, d);
        if (fabs(floor(v * k + 0.5) / k - v) < 1e-7)
            break;
    }
    gm_str_init(&s, out, cap);
    gm_str_fixed(&s, v, d);
}

void ape_get(const ape *e, ape_field f, char *out, size_t cap)
{
    const sbx_apt *a = &e->now.d;
    gm_str s;
    gm_str_init(&s, out, cap);
    switch (f) {
    case APE_F_ICAO: gm_str_puts(&s, a->icao); return;
    case APE_F_NAME: gm_str_puts(&s, a->name); return;
    case APE_F_AIR_JETS: gm_str_puts(&s, a->jets); return;
    case APE_F_AIR_PROPS: gm_str_puts(&s, a->turboprops); return;
    case APE_F_REGISTRATION: gm_str_puts(&s, a->registration); return;
    case APE_F_MAGVAR:
        put_num(fabs(a->magvar), out, cap);
        s.n = strlen(out);
        if (a->magvar != 0.0)
            gm_str_puts(&s, a->magvar > 0.0 ? "W" : "E");
        return;
    default:
        put_num(*field_num((sbx_apt *)(uintptr_t)a, f), out, cap);
        return;
    }
}

/* "13W", "6.5 e". */
static int parse_magvar(const char *z, double *v)
{
    size_t n = strlen(z);
    int sign = 0;
    if (n > 0 && (z[n - 1u] == 'W' || z[n - 1u] == 'E')) {
        sign = z[n - 1u] == 'W' ? 1 : -1;
        n--;
        while (n > 0 && z[n - 1u] == ' ')
            n--;
    }
    if (slice_to_double(slice_make(z, n), v) != 0 || (sign != 0 && *v < 0.0) || (sign == 0 && *v != 0.0))
        return -1; /* half the files there are have the wrong sign: a letter leaves no doubt */
    if (sign < 0)
        *v = -*v;
    if (*v == 0.0)
        *v = 0.0; /* no -0 */
    return 0;
}

/* Codes in capitals, a comma between; blanks, semicolons and ends that are left over go. */
static int parse_airlines(const char *z, char *out, size_t cap)
{
    size_t n = 0, k;
    while (*z) {
        while (*z == ' ' || *z == ',' || *z == ';' || *z == '\t')
            z++;
        for (k = 0; is_alpha(z[k]) || is_digit(z[k]); k++)
            ;
        if (k == 0)
            return *z ? -1 : (out[n] = '\0', 0);
        if (k < 2 || k > 3 || n + k + 2u > cap)
            return -1;
        if (n > 0)
            out[n++] = ',';
        while (k-- > 0)
            out[n++] = up(*z++);
    }
    out[n] = '\0';
    return 0;
}

static int all_codes(const char *z)
{
    while (is_alpha(*z) || is_digit(*z))
        z++;
    return *z == '\0';
}

static int blank(char c) { return (unsigned char)c <= ' ' || c == 0x7F; } /* and what cannot be seen */

/* A name as its file will have it: one line, without blanks around it. 0, or -1: too long. */
static int one_line(const char *z, char *out, size_t cap)
{
    size_t n = strlen(z), i;
    while (n > 0 && blank(*z))
        z++, n--;
    while (n > 0 && blank(z[n - 1u]))
        n--;
    if (n >= cap)
        return -1;
    for (i = 0; i < n; i++)
        out[i] = blank(z[i]) ? ' ' : z[i];
    out[n] = '\0';
    return 0;
}

int ape_set(ape *e, ape_field f, const char *text, char *why, size_t cap)
{
    static const int unsaid[APE_FIELDS] = {
        [APE_F_ICAO] = SBX_APT_UNSAID_ICAO,
        [APE_F_MAGVAR] = SBX_APT_UNSAID_VARIATION,
        [APE_F_FIELD] = SBX_APT_UNSAID_ELEVATION,
        [APE_F_PATTERN] = SBX_APT_UNSAID_PATTERN_FT,
        [APE_F_PATTERN_NM] = SBX_APT_UNSAID_PATTERN_NM,
        [APE_F_PROPS] = SBX_APT_UNSAID_CLIMB_PROPS,
        [APE_F_JETS] = SBX_APT_UNSAID_CLIMB_JETS,
        [APE_F_AIR_JETS] = SBX_APT_UNSAID_JETS,
        [APE_F_AIR_PROPS] = SBX_APT_UNSAID_TURBOPROPS,
        [APE_F_REGISTRATION] = SBX_APT_UNSAID_REGISTRATION,
    };
    char z[SBX_AIRLINES_MAX + 1], name[sizeof e->now.d.name];
    double v = 0.0;
    int ok;
    if (tidy(text, z, sizeof z) != 0)
        return refuse(why, cap, text_get(text_lang_now, FIELD[f].why));
    switch (f) {
    case APE_F_ICAO: ok = strlen(z) == 4 && all_codes(z); break;
    case APE_F_NAME: ok = one_line(text, name, sizeof name) == 0; break;
    case APE_F_REGISTRATION: ok = strlen(z) >= 1 && strlen(z) < sizeof e->now.d.registration && all_codes(z); break;
    case APE_F_AIR_JETS:
    case APE_F_AIR_PROPS: {
        char list[SBX_AIRLINES_MAX + 1];
        ok = parse_airlines(z, list, sizeof list) == 0;
        if (ok)
            memcpy(z, list, sizeof z);
        break;
    }
    case APE_F_MAGVAR: ok = parse_magvar(z, &v) == 0; break;
    default: ok = slice_to_double(slice_cstr(z), &v) == 0; break;
    }
    if (ok && FIELD[f].lo < FIELD[f].hi)
        ok = v >= FIELD[f].lo && v <= FIELD[f].hi;
    if (!ok)
        return refuse(why, cap, text_get(text_lang_now, FIELD[f].why));
    if (step(e, text_get(text_lang_now, FIELD[f].step), K_FIELD + (unsigned)f) != 0)
        return no_memory(why, cap);
    switch (f) {
    case APE_F_ICAO: put(e->now.d.icao, sizeof e->now.d.icao, z, NULL, NULL); break;
    case APE_F_NAME: put(e->now.d.name, sizeof e->now.d.name, name, NULL, NULL); break;
    case APE_F_REGISTRATION: put(e->now.d.registration, sizeof e->now.d.registration, z, NULL, NULL); break;
    case APE_F_AIR_JETS: put(e->now.d.jets, sizeof e->now.d.jets, z, NULL, NULL); break;
    case APE_F_AIR_PROPS: put(e->now.d.turboprops, sizeof e->now.d.turboprops, z, NULL, NULL); break;
    default: *field_num(&e->now.d, f) = v; break;
    }
    e->now.d.unsaid &= ~unsaid[f];
    return done(e);
}

int ape_set_magvar(ape *e, double west)
{
    if (!(west >= -180.0 && west <= 180.0) || step(e, T(gui_airport_step_set_variation), 0) != 0)
        return -1;
    e->now.d.magvar = floor(west * 10.0 + 0.5) / 10.0;
    if (e->now.d.magvar == 0.0)
        e->now.d.magvar = 0.0;
    e->now.d.unsaid &= ~SBX_APT_UNSAID_VARIATION;
    return done(e);
}

/* ---- changes: surfaces ---------------------------------------------------------------------------- */

static int bad(const ape *e, int s) { return s < 0 || (size_t)s >= e->now.d.ns; }

int ape_add(ape *e, sbx_kind kind, const char *name, const sbx_pt *pt, size_t n, char *why, size_t cap)
{
    char a[SBX_NAME_MAX + 1], b[SBX_NAME_MAX + 1], z[APE_LABEL];
    size_t k;
    sbx_surface *s;
    b[0] = '\0';
    if (ape_name_check(e, kind, name, -1, why, cap) < 0)
        return -1;
    if (n < (kind == SBX_RUNWAY || kind == SBX_TAXIWAY ? 2u : 1u) || n > SBX_APT_MAX_POINTS ||
        ((kind == SBX_PARKING || kind == SBX_HOLD) && n != 1u))
        return refuse(why, cap, T(gui_airport_why_not_a_line));
    if (!room_for(e, 1))
        return refuse(why, cap, e->refused);
    if (kind == SBX_RUNWAY)
        (void)runway_ends(name, a, b);
    else
        (void)tidy(name, a, sizeof a);
    KIND_TEXT(z, sizeof z, kind, gui_airport_step_add_runway, gui_airport_step_add_taxiway, gui_airport_step_add_hold,
              gui_airport_step_add_stand, a);
    if (step(e, z, 0) != 0)
        return no_memory(why, cap);
    s = sbx_apt_add(&e->now.d, kind, a, b);
    for (k = 0; s != NULL && k < n; k++)
        if (sbx_surface_insert(s, k, pt[k]) != 0)
            s = NULL;
    if (s == NULL) {
        give_up(e);
        return no_memory(why, cap);
    }
    ape_select(e, (int)e->now.d.ns - 1, -1, 0);
    return done(e) == 0 ? (int)e->now.d.ns - 1 : refuse(why, cap, e->refused);
}

int ape_delete(ape *e)
{
    char z[APE_LABEL];
    size_t i;
    if (e->now.nsel == 0)
        return -1;
    sel_words(e, V_DELETE, z, sizeof z);
    if (step(e, z, 0) != 0)
        return -1;
    for (i = e->now.nsel; i > 0; i--) { /* from the back, so that what is left keeps its index */
        ape_ref r = e->now.sel[i - 1u];
        sbx_surface *s = &e->now.d.s[r.s];
        if (r.p < 0) {
            sbx_apt_remove(&e->now.d, (size_t)r.s);
            continue;
        }
        sbx_surface_remove(s, (size_t)r.p);
        /* less than two points left once the last of its chosen ones went */
        if ((i == 1u || e->now.sel[i - 2u].s != r.s) && s->npt < 2)
            sbx_apt_remove(&e->now.d, (size_t)r.s);
    }
    ape_select_none(e);
    return done(e);
}

int ape_move(ape *e, double north, double east)
{
    size_t i;
    char z[APE_LABEL];
    if (e->now.nsel == 0 || e->drag != APE_D_NONE)
        return -1;
    sel_words(e, V_MOVE, z, sizeof z);
    if (step(e, z, K_NUDGE) != 0)
        return -1;
    hold_all(e, 0);
    for (i = 0; i < e->nheld; i++)
        e->now.d.s[e->held[i].s].pt[e->held[i].p] = unflat(e->was[i], east, north);
    e->nheld = 0;
    return done(e);
}

int ape_set_point(ape *e, int s, int p, sbx_pt at)
{
    if (bad(e, s) || p < 0 || (size_t)p >= e->now.d.s[s].npt || !(fabs(at.lat) <= 90.0) || !(fabs(at.lon) <= 180.0) ||
        step(e, T(gui_airport_step_change_point), K_POINT + (unsigned)(s * 64 + p)) != 0)
        return -1;
    e->now.d.s[s].pt[p] = at;
    return done(e);
}

int ape_insert(ape *e, int s, int before, sbx_pt at)
{
    if (bad(e, s) || !is_line(&e->now.d.s[s]) || before < 0 || (size_t)before > e->now.d.s[s].npt ||
        e->now.d.s[s].npt >= SBX_APT_MAX_POINTS || step(e, T(gui_airport_step_add_point), 0) != 0)
        return -1;
    if (sbx_surface_insert(&e->now.d.s[s], (size_t)before, at) != 0) {
        give_up(e);
        return -1;
    }
    ape_select(e, s, before, 0);
    return done(e);
}

int ape_split(ape *e, int s, int p, int rename)
{
    char base[SBX_NAME_MAX + 1], name[SBX_NAME_MAX + 1], z[APE_LABEL];
    size_t k;
    sbx_surface *a, *b;
    if (bad(e, s) || e->now.d.s[s].kind != SBX_TAXIWAY || p < 1 || (size_t)p + 1u >= e->now.d.s[s].npt || !room_for(e, 1))
        return -1;
    put(base, sizeof base, e->now.d.s[s].name, NULL, NULL);
    k = strlen(base);
    while (k > 0 && is_digit(base[k - 1u]))
        k--;
    base[k] = '\0';
    if (k + 1u < sizeof base) {
        base[k] = '1'; /* A -> A1, or the next that is free */
        base[k + 1u] = '\0';
    }
    if (rename)
        ape_next_name(e, SBX_TAXIWAY, base, name);
    else
        put(name, sizeof name, e->now.d.s[s].name, NULL, NULL);
    (void)text_snprintf(z, sizeof z, T(gui_airport_step_split_taxiway), e->now.d.s[s].name);
    if (name[0] == '\0' || step(e, z, 0) != 0)
        return -1;
    b = sbx_apt_add(&e->now.d, SBX_TAXIWAY, name, "");
    if (b == NULL)
        goto fail;
    a = &e->now.d.s[s];
    b->width_ft = a->width_ft;
    for (k = (size_t)p; k < a->npt; k++)
        if (sbx_surface_insert(b, b->npt, a->pt[k]) != 0)
            goto fail;
    a->npt = (size_t)p + 1u;
    if (sbx_apt_move(&e->now.d, e->now.d.ns - 1u, (size_t)s + 1u) != 0) /* behind the first in the file */
        goto fail;
    ape_select(e, s + 1, -1, 0);
    return done(e);
fail:
    give_up(e);
    return -1;
}

int ape_join_lines(ape *e, char *why, size_t cap)
{
    int a, b, ia, ib;
    sbx_surface *sa, *sb;
    char z[APE_LABEL];
    size_t k;
    double best = -1.0;
    int ea = 0, eb = 0;
    if (e->now.nsel != 2 || e->now.sel[0].p >= 0 || e->now.sel[1].p >= 0 ||
        e->now.d.s[e->now.sel[0].s].kind != SBX_TAXIWAY || e->now.d.s[e->now.sel[1].s].kind != SBX_TAXIWAY)
        return refuse(why, cap, T(gui_airport_why_join_two));
    a = e->now.sel[0].s; /* the first in the file keeps its name */
    b = e->now.sel[1].s;
    sa = &e->now.d.s[a];
    sb = &e->now.d.s[b];
    if (sa->npt == 0 || sb->npt == 0 || sa->npt + sb->npt > SBX_APT_MAX_POINTS)
        return refuse(why, cap, T(gui_airport_why_join_long));
    for (ia = 0; ia < 2; ia++)
        for (ib = 0; ib < 2; ib++) {
            double d = sbx_dist_ft(sa->pt[ia ? sa->npt - 1u : 0u], sb->pt[ib ? sb->npt - 1u : 0u]);
            if (best < 0.0 || d < best) {
                best = d;
                ea = ia;
                eb = ib;
            }
        }
    if (same_name(sa->name, sb->name))
        (void)text_snprintf(z, sizeof z, T(gui_airport_step_join_parts), sa->name);
    else
        (void)text_snprintf(z, sizeof z, T(gui_airport_step_join_taxiways), sa->name, sb->name);
    if (step(e, z, 0) != 0)
        return no_memory(why, cap);
    for (k = best <= SAME_FT ? 1u : 0u; k < sb->npt; k++) {
        sbx_pt p = sb->pt[eb ? sb->npt - 1u - k : k];
        if (sbx_surface_insert(sa, ea ? sa->npt : 0u, p) != 0) {
            give_up(e);
            return no_memory(why, cap);
        }
    }
    if (sb->lead != NULL && sa->lead == NULL) { /* its comment stays in the file */
        sa->lead = sb->lead;
        sb->lead = NULL;
    }
    sbx_apt_remove(&e->now.d, (size_t)b);
    ape_select(e, a, -1, 0);
    return done(e);
}

int ape_reverse(ape *e)
{
    size_t i;
    int any = 0;
    char z[APE_LABEL];
    for (i = 0; i < e->now.nsel; i++)
        any |= is_line(&e->now.d.s[e->now.sel[i].s]);
    sel_words(e, V_REVERSE, z, sizeof z);
    if (!any || step(e, z, 0) != 0)
        return -1;
    for (i = 0; i < e->now.nsel; i++) {
        ape_ref r = e->now.sel[i];
        if (is_line(&e->now.d.s[r.s]) && (i == 0 || e->now.sel[i - 1u].s != r.s))
            sbx_surface_reverse(&e->now.d.s[r.s]);
    }
    /* the points chosen are at the other end now */
    if (e->now.nsel > 0 && ape_selected_whole(e) != e->now.nsel)
        ape_select(e, e->now.prime.s, e->now.prime.p < 0 ? -1 : (int)e->now.d.s[e->now.prime.s].npt - 1 - e->now.prime.p, 0);
    return done(e);
}

/* The points a selection has of one surface, first and last: 0, or -1 if there
 * are fewer than three of them, or of more than one surface. */
static int run_of(const ape *e, int *s, int *p0, int *p1)
{
    size_t n = e->now.nsel;
    if (n == 0 || e->now.sel[0].s != e->now.sel[n - 1u].s || !is_line(&e->now.d.s[e->now.sel[0].s]))
        return -1;
    *s = e->now.sel[0].s;
    if (e->now.sel[0].p < 0) {
        *p0 = 0;
        *p1 = (int)e->now.d.s[*s].npt - 1;
    } else {
        *p0 = e->now.sel[0].p;
        *p1 = e->now.sel[n - 1u].p;
    }
    return *p1 - *p0 >= 2 ? 0 : -1;
}

int ape_straighten(ape *e)
{
    int s, p0, p1, k;
    sbx_surface *f;
    if (run_of(e, &s, &p0, &p1) != 0 || step(e, T(gui_airport_step_straighten), 0) != 0)
        return -1;
    f = &e->now.d.s[s];
    for (k = p0 + 1; k < p1; k++) {
        double t;
        xy q;
        if (!ape_selected(e, s, k))
            continue;
        q = nearest(flat(f->pt[k], f->pt[p0]), flat(f->pt[k], f->pt[p1]), &t);
        f->pt[k] = unflat(f->pt[k], q.x, q.y);
    }
    return done(e);
}

/* Which points of a line are needed (Douglas and Peucker). */
static void needed(const sbx_surface *s, size_t a, size_t b, double ft, unsigned char *keep)
{
    size_t k, at = 0;
    double most = ft;
    for (k = a + 1u; k < b; k++) {
        double t, d = len(nearest(flat(s->pt[k], s->pt[a]), flat(s->pt[k], s->pt[b]), &t));
        if (d > most) {
            most = d;
            at = k;
        }
    }
    if (at == 0)
        return;
    keep[at] = 1;
    needed(s, a, at, ft, keep);
    needed(s, at, b, ft, keep);
}

int ape_simplify(ape *e, double ft)
{
    size_t i, k;
    int any = 0;
    if (e->now.nsel == 0 || step(e, T(gui_airport_step_simplify), 0) != 0)
        return -1;
    for (i = 0; i < e->now.nsel; i++) {
        int si = e->now.sel[i].s;
        sbx_surface *s = &e->now.d.s[si];
        unsigned char *keep;
        ape_near nb[1];
        if (e->now.sel[i].p >= 0 || !is_line(s) || s->npt < 3)
            continue;
        keep = calloc(s->npt, 1);
        if (keep == NULL) {
            give_up(e);
            return -1;
        }
        keep[0] = keep[s->npt - 1u] = 1;
        for (k = 1; k + 1u < s->npt; k++) /* where others meet it, it stays */
            keep[k] = ape_near_at(e, s->pt[k], si, nb, 1) > 0;
        for (k = 0; k + 1u < s->npt;) {
            size_t b = k + 1u;
            while (!keep[b])
                b++;
            needed(s, k, b, ft, keep);
            k = b;
        }
        for (k = s->npt; k > 0; k--)
            if (!keep[k - 1u]) {
                sbx_surface_remove(s, k - 1u);
                any = 1;
            }
        free(keep);
    }
    return done(e) == 0 && any ? 0 : -1;
}

int ape_duplicate(ape *e)
{
    size_t i, n = e->now.nsel, first;
    char z[APE_LABEL];
    if (n == 0 || ape_selected_whole(e) != n || !room_for(e, n))
        return -1;
    sel_words(e, V_DUPLICATE, z, sizeof z);
    if (step(e, z, 0) != 0)
        return -1;
    first = e->now.d.ns;
    for (i = 0; i < n; i++) {
        int from = e->now.sel[i].s;
        char name[2 * SBX_NAME_MAX + 2], a[SBX_NAME_MAX + 1], b[SBX_NAME_MAX + 1];
        const sbx_surface *f = &e->now.d.s[from];
        sbx_surface *s;
        size_t k;
        b[0] = '\0';
        if (f->kind == SBX_RUNWAY) {
            ape_runway_name(e, f->pt[0], f->pt[f->npt - 1u], -1, name, sizeof name);
            if (runway_ends(name, a, b) != 0)
                goto fail;
        } else {
            ape_next_name(e, f->kind, f->name, a);
            if (a[0] == '\0')
                goto fail;
        }
        s = sbx_apt_add(&e->now.d, f->kind, a, b);
        if (s == NULL)
            goto fail;
        f = &e->now.d.s[from];
        for (k = 0; k < f->npt; k++)
            if (sbx_surface_insert(s, k, unflat(f->pt[k], 200.0, -200.0)) != 0) /* beside it, to be seen */
                goto fail;
        s->have_displaced = f->have_displaced;
        memcpy(s->displaced_ft, f->displaced_ft, sizeof s->displaced_ft);
        s->turnoff = f->turnoff;
        s->have_heading = f->have_heading;
        s->heading = f->heading;
        s->size = f->size;
        s->use = f->use;
        memcpy(s->airlines, f->airlines, sizeof s->airlines);
        s->hold = f->hold;
        memcpy(s->hold_runway, f->hold_runway, sizeof s->hold_runway);
        s->width_ft = f->width_ft;
    }
    ape_select_range(e, (int)first, (int)e->now.d.ns - 1);
    return done(e);
fail:
    give_up(e);
    return -1;
}

int ape_reorder(ape *e, int from, int to)
{
    int whole;
    if (bad(e, from) || bad(e, to) || from == to || step(e, T(gui_airport_step_change_order), 0) != 0)
        return -1;
    whole = ape_touched(e, from) != 0;
    if (sbx_apt_move(&e->now.d, (size_t)from, (size_t)to) != 0) {
        give_up(e);
        return -1;
    }
    if (whole)
        ape_select(e, to, -1, 0);
    else
        ape_select_none(e);
    return done(e);
}

int ape_rename(ape *e, int s, const char *name, int parts, char *why, size_t cap)
{
    char a[SBX_NAME_MAX + 1], b[SBX_NAME_MAX + 1], old[2][SBX_NAME_MAX + 1], z[APE_LABEL], t[2 * SBX_NAME_MAX + 2];
    sbx_surface *f;
    size_t i;
    if (bad(e, s))
        return refuse(why, cap, T(gui_airport_why_gone));
    f = &e->now.d.s[s];
    if (ape_name_check(e, f->kind, name, s, why, cap) < 0)
        return -1;
    b[0] = '\0';
    if (f->kind == SBX_RUNWAY)
        (void)runway_ends(name, a, b);
    else
        (void)tidy(name, a, sizeof a);
    full_name(f, t, sizeof t);
    KIND_TEXT(z, sizeof z, f->kind, gui_airport_step_rename_runway, gui_airport_step_rename_taxiway, gui_airport_step_rename_hold,
              gui_airport_step_rename_stand, t);
    if (step(e, z, 0) != 0)
        return no_memory(why, cap);
    f = &e->now.d.s[s];
    put(old[0], sizeof old[0], f->name, NULL, NULL);
    put(old[1], sizeof old[1], f->name2, NULL, NULL);
    for (i = 0; i < e->now.d.ns; i++) {
        sbx_surface *o = &e->now.d.s[i];
        if (parts && f->kind == SBX_TAXIWAY && o->kind == SBX_TAXIWAY && o != f && same_name(o->name, old[0]))
            put(o->name, sizeof o->name, a, NULL, NULL);
        if (f->kind == SBX_RUNWAY && o->kind == SBX_HOLD && o->hold_runway[0]) {
            if (same_name(o->hold_runway, old[0]))
                put(o->hold_runway, sizeof o->hold_runway, a, NULL, NULL);
            else if (same_name(o->hold_runway, old[1]))
                put(o->hold_runway, sizeof o->hold_runway, b, NULL, NULL);
        }
    }
    put(f->name, sizeof f->name, a, NULL, NULL);
    put(f->name2, sizeof f->name2, b, NULL, NULL);
    return done(e);
}

int ape_set_displaced(ape *e, int s, int end, int ft, char *why, size_t cap)
{
    sbx_surface *f;
    double l;
    size_t k;
    if (bad(e, s) || e->now.d.s[s].kind != SBX_RUNWAY)
        return refuse(why, cap, T(gui_airport_why_gone));
    f = &e->now.d.s[s];
    for (k = 1, l = 0.0; k < f->npt; k++)
        l += sbx_dist_ft(f->pt[k - 1u], f->pt[k]);
    if (ft < 0 || (double)ft + (double)f->displaced_ft[end ? 0 : 1] >= l)
        return refuse(why, cap, T(gui_airport_why_displaced));
    if (step(e, T(gui_airport_step_change_displaced), K_DISPLACED + (unsigned)(2 * s + (end != 0))) != 0)
        return no_memory(why, cap);
    f = &e->now.d.s[s];
    f->displaced_ft[end != 0] = ft;
    f->have_displaced = f->displaced_ft[0] != 0 || f->displaced_ft[1] != 0;
    return done(e);
}

int ape_set_turnoff(ape *e, int s, int turnoff)
{
    if (bad(e, s) || e->now.d.s[s].kind != SBX_RUNWAY || turnoff < 0 || turnoff > 2 ||
        step(e, T(gui_airport_step_change_turnoff), 0) != 0)
        return -1;
    e->now.d.s[s].turnoff = turnoff;
    return done(e);
}

int ape_set_width(ape *e, int s, double ft)
{
    if (bad(e, s) || !is_line(&e->now.d.s[s]) || !(ft >= 0.0 && ft <= 1000.0) ||
        step(e, T(gui_airport_step_change_width), K_WIDTH + (unsigned)s) != 0)
        return -1;
    e->now.d.s[s].width_ft = ft;
    return done(e);
}

int ape_set_notes(ape *e, int s, const char *text)
{
    char **to, *z = NULL;
    size_t n = strlen(text);
    if (s >= 0 && bad(e, s))
        return -1;
    while (n > 0 && blank(text[n - 1u]))
        n--;
    if (n > 0) {
        size_t i, k = 0;
        z = malloc(n + 1u);
        if (z == NULL)
            return -1;
        for (i = 0; i < n; i++) {
            while (text[i] == '\n' && k > 0 && z[k - 1u] != '\n' && blank(z[k - 1u]))
                k--; /* no blanks at the end of a line: the file has none */
            if (text[i] != '\r')
                z[k++] = blank(text[i]) && text[i] != '\n' && text[i] != '\t' ? ' ' : text[i];
        }
        z[k] = '\0';
    }
    if (step(e, T(gui_airport_step_change_notes), K_NOTES + (unsigned)(s + 1)) != 0) {
        free(z);
        return -1;
    }
    to = s < 0 ? &e->now.d.lead : &e->now.d.s[s].lead;
    free(*to);
    *to = z;
    return done(e);
}

/* The next surface of a kind in the selection after *i, each once. NULL at the end. */
static sbx_surface *next_of(ape *e, sbx_kind kind, size_t *i)
{
    while (*i < e->now.nsel) {
        sbx_surface *s = &e->now.d.s[e->now.sel[(*i)++].s];
        if (s->kind == kind)
            return s;
    }
    return NULL;
}

static int stands_step(ape *e, const char *label, unsigned key)
{
    size_t i = 0;
    if (next_of(e, SBX_PARKING, &i) == NULL)
        return -1;
    return step(e, label, key);
}

int ape_set_heading(ape *e, double heading)
{
    size_t i = 0;
    sbx_surface *s;
    if (stands_step(e, T(gui_airport_step_turn_stands), K_HEADING) != 0)
        return -1;
    while ((s = next_of(e, SBX_PARKING, &i)) != NULL) {
        s->have_heading = heading >= 0.0;
        s->heading = heading >= 0.0 ? sbx_norm360(heading) : 0.0;
    }
    e->stand_heading = heading >= 0.0 ? sbx_norm360(heading) : -1.0;
    return done(e);
}

int ape_face_away(ape *e)
{
    size_t i = 0, j, k;
    sbx_surface *s;
    if (stands_step(e, T(gui_airport_step_turn_stands), 0) != 0)
        return -1;
    while ((s = next_of(e, SBX_PARKING, &i)) != NULL) {
        double best = -1.0;
        xy to = {0, 0};
        for (j = 0; j < e->now.d.ns; j++) {
            const sbx_surface *l = &e->now.d.s[j];
            if (l->kind != SBX_TAXIWAY)
                continue;
            for (k = 1; k < l->npt; k++) {
                double t;
                xy q = nearest(flat(s->pt[0], l->pt[k - 1u]), flat(s->pt[0], l->pt[k]), &t);
                if (best < 0.0 || len(q) < best) {
                    best = len(q);
                    to = q;
                }
            }
        }
        if (best > SAME_FT) {
            s->have_heading = 1;
            s->heading = sbx_norm360(floor(atan2(-to.x, -to.y) / DEG + 0.5));
        }
    }
    return done(e);
}

int ape_set_size(ape *e, char size)
{
    size_t i = 0;
    sbx_surface *s;
    size = up(size);
    if ((size != 0 && (size < 'A' || size > 'F')) || stands_step(e, T(gui_airport_step_change_sizes), 0) != 0)
        return -1;
    while ((s = next_of(e, SBX_PARKING, &i)) != NULL)
        s->size = size;
    return done(e);
}

int ape_set_use(ape *e, int use)
{
    size_t i = 0;
    sbx_surface *s;
    if (use < 0 || use > SBX_USE_HELICOPTER || stands_step(e, T(gui_airport_step_change_uses), 0) != 0)
        return -1;
    while ((s = next_of(e, SBX_PARKING, &i)) != NULL)
        s->use = use;
    return done(e);
}

int ape_set_airlines(ape *e, const char *text, char *why, size_t cap)
{
    char list[sizeof e->now.d.s->airlines];
    size_t i = 0;
    sbx_surface *s;
    if (parse_airlines(text, list, sizeof list) != 0)
        return refuse(why, cap, T(gui_airport_why_airlines));
    if (stands_step(e, T(gui_airport_step_change_airlines), K_AIRLINES) != 0)
        return refuse(why, cap, T(gui_airport_why_no_stands));
    while ((s = next_of(e, SBX_PARKING, &i)) != NULL)
        memcpy(s->airlines, list, sizeof list);
    return done(e);
}

int ape_set_hold(ape *e, int kind, const char *runway, char *why, size_t cap)
{
    char name[SBX_NAME_MAX + 1];
    size_t i = 0;
    int w = -1, end = 0;
    sbx_surface *s;
    if (kind < 0 || kind > SBX_HOLD_INTERMEDIATE || tidy(runway, name, sizeof name) != 0 ||
        (name[0] && (w = sbx_apt_find(&e->now.d, SBX_RUNWAY, name, &end)) < 0)) {
        (void)text_snprintf(why, cap, T(gui_airport_why_no_runway), runway);
        return -1;
    }
    if (w >= 0)
        put(name, sizeof name, end ? e->now.d.s[w].name2 : e->now.d.s[w].name, NULL, NULL);
    if (next_of(e, SBX_HOLD, &i) == NULL || step(e, T(gui_airport_step_change_holds), 0) != 0)
        return refuse(why, cap, T(gui_airport_why_no_holds));
    i = 0;
    while ((s = next_of(e, SBX_HOLD, &i)) != NULL) {
        s->hold = kind;
        put(s->hold_runway, sizeof s->hold_runway, name, NULL, NULL);
    }
    return done(e);
}

int ape_set_freq(ape *e, int i, const char *name, const char *mhz, char *why, size_t cap)
{
    uint32_t khz = 0;
    char called[sizeof e->now.d.freq[0].name];
    sbx_freq *f;
    size_t most = sizeof e->now.d.freq / sizeof e->now.d.freq[0];
    if (i < 0 || (size_t)i > e->now.d.nfreq || (size_t)i >= most)
        return refuse(why, cap, T(gui_airport_why_freqs_full));
    if (mhz == NULL && (size_t)i < e->now.d.nfreq)
        khz = e->now.d.freq[i].khz;
    else if (mhz == NULL || gm_parse_freq(mhz, &khz) != 0 || khz < 108000u || khz > 137000u)
        return refuse(why, cap, T(gui_airport_why_freq));
    if (name != NULL && one_line(name, called, sizeof called) != 0)
        return refuse(why, cap, T(gui_airport_why_freq_name));
    if (step(e, (size_t)i == e->now.d.nfreq ? T(gui_airport_step_add_freq) : T(gui_airport_step_change_freq),
             K_FREQ + (unsigned)i) != 0)
        return no_memory(why, cap);
    f = &e->now.d.freq[i];
    if ((size_t)i == e->now.d.nfreq) {
        memset(f, 0, sizeof *f);
        e->now.d.nfreq++;
    }
    if (name != NULL)
        put(f->name, sizeof f->name, called, NULL, NULL);
    f->khz = khz;
    return done(e);
}

int ape_drop_freq(ape *e, int i)
{
    if (i < 0 || (size_t)i >= e->now.d.nfreq || step(e, T(gui_airport_step_remove_freq), 0) != 0)
        return -1;
    free(e->now.d.freq[i].extra);
    memmove(&e->now.d.freq[i], &e->now.d.freq[i + 1], (e->now.d.nfreq - (size_t)i - 1u) * sizeof e->now.d.freq[0]);
    memset(&e->now.d.freq[--e->now.d.nfreq], 0, sizeof e->now.d.freq[0]);
    return done(e);
}

int ape_drop_pavement(ape *e, int ring)
{
    ape_pave *p = NULL;
    size_t i, k, n = 0, gone = 1, all = e->now.d.nring;
    const sbx_ring *was = e->now.d.ring;
    if (all == 0 || ring >= (int)all)
        return -1;
    if (ring >= 0) {
        while (!was[ring].hole && (size_t)ring + gone < all && was[(size_t)ring + gone].hole)
            gone++;
        if (gone < all) {
            p = calloc(1, sizeof *p);
            if (p == NULL || (p->ring = calloc(all - gone, sizeof *p->ring)) == NULL) {
                free(p);
                return -1;
            }
            p->refs = 1;
            for (i = 0; i < all; i++) {
                if (i >= (size_t)ring && i < (size_t)ring + gone)
                    continue;
                p->ring[n] = was[i];
                p->ring[n].pt = malloc((was[i].npt ? was[i].npt : 1u) * sizeof(sbx_pt));
                p->ring[n].extra = NULL;
                p->nring = n + 1u;
                if (was[i].extra != NULL && (p->ring[n].extra = malloc(strlen(was[i].extra) + 1u)) != NULL)
                    memcpy(p->ring[n].extra, was[i].extra, strlen(was[i].extra) + 1u);
                if (p->ring[n].pt == NULL || (was[i].extra != NULL && p->ring[n].extra == NULL)) {
                    pave_drop(p);
                    return -1;
                }
                for (k = 0; k < was[i].npt; k++)
                    p->ring[n].pt[k] = was[i].pt[k];
                n++;
            }
        }
    }
    if (step(e, ring < 0 ? T(gui_airport_step_remove_pavement) : T(gui_airport_step_remove_piece), 0) != 0) {
        pave_drop(p);
        return -1;
    }
    pave_drop(e->now.pave);
    e->now.pave = p;
    e->now.d.ring = p != NULL ? p->ring : NULL;
    e->now.d.nring = p != NULL ? p->nring : 0;
    e->ring = -1;
    return done(e);
}

int ape_renumber(ape *e, const char *prefix, int first, char *why, size_t cap)
{
    char base[SBX_NAME_MAX + 1], z[APE_LABEL];
    size_t n = 0, i, k;
    int *order;
    uint64_t num = (uint64_t)(first < 0 ? 0 : first);
    if (tidy(prefix, base, sizeof base) != 0 || (base[0] && !sbx_name_ok(SBX_PARKING, base, 0)))
        return refuse(why, cap, T(gui_airport_why_number_letters));
    order = malloc((e->now.nsel + 1u) * sizeof *order);
    if (order == NULL)
        return no_memory(why, cap);
    for (i = 0; i < e->now.nsel; i++)
        if (e->now.d.s[e->now.sel[i].s].kind == SBX_PARKING)
            order[n++] = e->now.sel[i].s;
    if (n == 0) {
        free(order);
        return refuse(why, cap, T(gui_airport_why_number_none));
    }
    /* from the one that is farthest out, always on to the nearest that is left */
    {
        sbx_pt mid = {0, 0};
        double most = -1.0;
        size_t at = 0;
        for (i = 0; i < n; i++) {
            mid.lat += e->now.d.s[order[i]].pt[0].lat / (double)n;
            mid.lon += e->now.d.s[order[i]].pt[0].lon / (double)n;
        }
        for (i = 0; i < n; i++) {
            double d = sbx_dist_ft(mid, e->now.d.s[order[i]].pt[0]);
            /* of the two ends of a row, the western, then the northern one */
            if (d > most + 1.0 || (d > most - 1.0 && e->now.d.s[order[i]].pt[0].lon < e->now.d.s[order[at]].pt[0].lon)) {
                most = d > most ? d : most;
                at = i;
            }
        }
        for (i = 0; i < n; i++) {
            int t = order[i];
            order[i] = order[at];
            order[at] = t;
            most = -1.0;
            for (k = i + 1u; k < n; k++) {
                double d = sbx_dist_ft(e->now.d.s[order[i]].pt[0], e->now.d.s[order[k]].pt[0]);
                if (most < 0.0 || d < most) {
                    most = d;
                    at = k;
                }
            }
        }
    }
    if (n == 1u)
        put(z, sizeof z, T(gui_airport_step_number_stand), NULL, NULL);
    else
        (void)text_snprintf(z, sizeof z, TN(gui_airport_step_number_stands, n), (int)n);
    if (step(e, z, 0) != 0) {
        free(order);
        return no_memory(why, cap);
    }
    for (i = 0; i < n; i++)
        e->now.d.s[order[i]].name[0] = '\0';
    for (i = 0; i < n; i++) {
        char name[SBX_NAME_MAX + 1];
        do {
            gm_str s;
            gm_str_init(&s, name, sizeof name);
            gm_str_puts(&s, base);
            gm_str_u64(&s, num);
            if (s.n >= SBX_NAME_MAX || num > 99999u) {
                free(order);
                give_up(e);
                return refuse(why, cap, T(gui_airport_why_number_long));
            }
            num++;
        } while (taken(e, SBX_PARKING, name, -1) >= 0); /* another one has it: go on */
        put(e->now.d.s[order[i]].name, SBX_NAME_MAX + 1u, name, NULL, NULL);
    }
    free(order);
    return done(e);
}

int ape_connect(ape *e, int s)
{
    int n;
    ape_ref keep = e->now.prime;
    sbx_pt at = {0, 0};
    if (step(e, T(gui_airport_step_connect), 0) != 0)
        return -1;
    if (keep.s >= 0 && keep.p >= 0)
        at = e->now.d.s[keep.s].pt[keep.p];
    n = sbx_apt_join(&e->now.d, s);
    if (n < 0) {
        give_up(e);
        return -1;
    }
    if (n > 0 && keep.s >= 0 && keep.p >= 0) { /* the point chosen may have another number now */
        int p = point_at(&e->now.d.s[keep.s], at);
        ape_select(e, keep.s, p, 0);
    }
    sel_repair(e);
    return done(e) == 0 ? n : -1;
}

/* ---- a route -------------------------------------------------------------------------------- */

void ape_route_clear(ape *e)
{
    sbx_route_free(&e->route.r);
    sbx_route_free(&e->route.next_r);
    memset(&e->route, 0, sizeof e->route);
}

int ape_route_from(ape *e, const char *parking)
{
    int s = sbx_apt_find(&e->now.d, SBX_PARKING, parking, NULL);
    if (s < 0)
        return -1;
    e->route.have_start = 1;
    e->route.start = e->now.d.s[s].pt[0];
    put(e->route.from, sizeof e->route.from, e->now.d.s[s].name, NULL, NULL);
    e->route.rev = e->route.next_rev = 0;
    return 0;
}

void ape_route_at(ape *e, sbx_pt at)
{
    e->route.have_start = 1;
    e->route.start = at;
    e->route.from[0] = '\0';
    e->route.rev = e->route.next_rev = 0;
}

void ape_route_path(ape *e, const char *path)
{
    if (strcmp(path, e->route.path) == 0)
        return;
    put(e->route.path, sizeof e->route.path, path, NULL, NULL);
    e->route.rev = 0;
    e->route.end = 0;
}

/* The path with that surface at its end, into z: where its last place begins, 0: it has none; -1: nothing to add. */
static int longer_path(const ape *e, int s, sbx_pt at, char *z, size_t cap)
{
    const ape_route *r = &e->route;
    const sbx_surface *f;
    const char *name, *last;
    size_t n = r->end > 0 ? r->end : strlen(r->path);
    char point[48];
    gm_str o;
    if (s < 0 || (size_t)s >= e->now.d.ns)
        return -1;
    f = &e->now.d.s[s];
    name = f->name;
    if (f->kind == SBX_HOLD)
        return -1;
    if (f->kind == SBX_RUNWAY && sbx_dist_ft(at, f->pt[f->npt - 1u]) < sbx_dist_ft(at, f->pt[0]))
        name = f->name2; /* the end that was clicked */
    while (n > 0 && r->path[n - 1u] == ' ')
        n--;
    point[0] = '\0';
    if (f->kind == SBX_TAXIWAY) {
        gm_str_init(&o, point, sizeof point);
        gm_str_putc(&o, ' ');
        gm_str_fixed(&o, at.lat, 5);
        gm_str_putc(&o, '/');
        gm_str_fixed(&o, at.lon, 5);
    }
    if (n + strlen(name) + strlen(point) + 2u > sizeof r->path)
        return -1;
    gm_str_init(&o, z, cap);
    gm_str_putn(&o, r->path, n);
    last = strrchr(z, ' ');
    last = last != NULL ? last + 1 : z;
    if (!same_name(last, name)) {
        if (n > 0)
            gm_str_putc(&o, ' ');
        gm_str_puts(&o, name);
    } else if (point[0] == '\0')
        return -1;
    n = strlen(z);
    gm_str_puts(&o, point);
    return point[0] != '\0' ? (int)n : 0;
}

void ape_route_add(ape *e, int s, sbx_pt at)
{
    char all[sizeof e->route.path];
    int end = longer_path(e, s, at, all, sizeof all);
    if (end < 0)
        return;
    memcpy(e->route.path, all, sizeof all);
    e->route.end = (size_t)end;
    e->route.rev = 0;
}

int ape_route_try(ape *e, int s, sbx_pt at)
{
    ape_route *r = &e->route;
    char all[sizeof r->path], err[APE_WHY];
    if (!r->have_start || longer_path(e, s, at, all, sizeof all) < 0)
        return 0;
    if (r->next_rev == e->now.rev && strcmp(all, r->next) == 0)
        return r->next_ok;
    memcpy(r->next, all, sizeof all);
    r->next_rev = e->now.rev;
    sbx_route_free(&r->next_r);
    memset(&r->next_r, 0, sizeof r->next_r);
    r->next_ok = sbx_route_plan(&e->now.d, r->start, NULL, 0, all, &r->next_r, text_lang_now, err, sizeof err) == 0;
    return r->next_ok;
}

void ape_route_update(ape *e)
{
    ape_route *r = &e->route;
    const char *p = r->path;
    if (r->rev == e->now.rev)
        return;
    r->rev = e->now.rev;
    if (r->from[0]) { /* the space may have been moved, renamed or removed */
        int s = sbx_apt_find(&e->now.d, SBX_PARKING, r->from, NULL);
        if (s >= 0)
            r->start = e->now.d.s[s].pt[0];
        else
            r->from[0] = '\0';
    }
    sbx_route_free(&r->r);
    memset(&r->r, 0, sizeof r->r);
    r->ok = 0;
    r->err[0] = '\0';
    while (*p == ' ')
        p++;
    if (!r->have_start || *p == '\0')
        return;
    r->ok = sbx_route_plan(&e->now.d, r->start, NULL, 0, p, &r->r, text_lang_now, r->err, sizeof r->err) == 0;
}

/* ---- what is wrong ---------------------------------------------------------------------------- */

void ape_check(ape *e)
{
    if (e->checked == e->now.rev)
        return;
    sbx_issues_free(&e->issues);
    sbx_issues_init(&e->issues);
    sbx_apt_check(&e->now.d, &e->issues);
    e->checked = e->now.rev;
}

/* The points of runways and taxiways, by latitude. */
typedef struct {
    double lat, lon;
    ape_ref r;
} spot;

static int spot_cmp(const void *a, const void *b)
{
    const spot *x = a, *y = b;
    if (x->lat != y->lat)
        return x->lat < y->lat ? -1 : 1;
    return ref_cmp(x->r, y->r.s, y->r.p);
}

void ape_find_crossings(ape *e)
{
    size_t i, k, n = 0;
    spot *v;
    const double reach = SBX_JOIN_FT / FT_PER_DEG * 1.05;
    if (e->crossed == e->now.rev)
        return;
    e->crossed = e->now.rev;
    e->ncross = 0;
    for (i = 0; i < e->now.d.ns; i++)
        if (is_line(&e->now.d.s[i]))
            n += e->now.d.s[i].npt;
    v = malloc((n + 1u) * sizeof *v);
    if (v == NULL)
        return;
    n = 0;
    for (i = 0; i < e->now.d.ns; i++)
        if (is_line(&e->now.d.s[i]))
            for (k = 0; k < e->now.d.s[i].npt; k++) {
                v[n].lat = e->now.d.s[i].pt[k].lat;
                v[n].lon = e->now.d.s[i].pt[k].lon;
                v[n].r.s = (int)i;
                v[n++].r.p = (int)k;
            }
    qsort(v, n, sizeof *v, spot_cmp);
    for (i = 0; i < n; i++) {
        double wide = reach / (cos(v[i].lat * DEG) + 1e-9);
        for (k = i + 1u; k < n && v[k].lat - v[i].lat <= reach; k++) {
            sbx_pt a, b;
            double d;
            if (v[k].r.s == v[i].r.s || fabs(v[k].lon - v[i].lon) > wide)
                continue;
            a.lat = v[i].lat;
            a.lon = v[i].lon;
            b.lat = v[k].lat;
            b.lon = v[k].lon;
            d = sbx_dist_ft(a, b);
            if (d > SBX_JOIN_FT || grow((void **)&e->cross, &e->capcross, e->ncross + 1u, sizeof *e->cross) != 0)
                continue;
            e->cross[e->ncross].a = v[i].r;
            e->cross[e->ncross].b = v[k].r;
            e->cross[e->ncross++].ft = d;
        }
    }
    free(v);
}

int ape_model_variation(const ape *e, double *west)
{
    sbx_pt c;
    if (sbx_apt_centre(&e->now.d, &c) != 0)
        return -1;
    *west = floor(sbx_magvar_west(c.lat, c.lon, e->now.d.field_ft, APE_MODEL_YEAR) * 10.0 + 0.5) / 10.0;
    return 0;
}

static void put_variation(double west, char *out, size_t cap)
{
    gm_str s;
    put_num(fabs(west), out, cap);
    gm_str_init(&s, out + strlen(out), cap - strlen(out));
    gm_str_puts(&s, west >= 0.0 ? "W" : "E");
}

/* Is there anything a line could be connected to: another within the reach of
 * an intersection? */
static int has_neighbour(const ape *e, int s)
{
    const sbx_surface *f = &e->now.d.s[s];
    size_t i, k, j;
    double t;
    for (i = 0; i < e->now.d.ns; i++) {
        const sbx_surface *o = &e->now.d.s[i];
        if ((int)i == s || !is_line(o))
            continue;
        for (k = 0; k < f->npt; k++)
            for (j = 1; j < o->npt; j++)
                if (len(nearest(flat(f->pt[k], o->pt[j - 1u]), flat(f->pt[k], o->pt[j]), &t)) <= SBX_JOIN_FT)
                    return 1;
        for (k = 1; k < f->npt; k++)
            for (j = 0; j < o->npt; j++)
                if (len(nearest(flat(o->pt[j], f->pt[k - 1u]), flat(o->pt[j], f->pt[k]), &t)) <= SBX_JOIN_FT)
                    return 1;
    }
    return 0;
}

/* A line that ends just short of another goes on to it, and they meet there. */
static int reach(ape *e, int s, int p, int other)
{
    sbx_surface *f, *o;
    sbx_pt from, to;
    double best = -1.0, t;
    size_t k;
    int last;
    if (bad(e, s) || bad(e, other) || s == other)
        return -1;
    f = &e->now.d.s[s];
    o = &e->now.d.s[other];
    if (!is_line(f) || !is_line(o) || f->npt < 2 || o->npt < 2 || f->npt >= SBX_APT_MAX_POINTS)
        return -1;
    last = p > 0;
    from = f->pt[last ? f->npt - 1u : 0u];
    to = from;
    for (k = 1; k < o->npt; k++) {
        xy q = nearest(flat(from, o->pt[k - 1u]), flat(from, o->pt[k]), &t);
        if (best < 0.0 || len(q) < best) {
            best = len(q);
            to = unflat(from, q.x, q.y);
        }
    }
    if (step(e, T(gui_airport_step_extend_line), 0) != 0)
        return -1;
    if (sbx_surface_insert(&e->now.d.s[s], last ? e->now.d.s[s].npt : 0u, to) != 0 || meet(&e->now.d.s[other], to) != 0) {
        give_up(e);
        return -1;
    }
    return done(e);
}

/* What the document has there now is what the issue is about: its indices are valid. */
static int fits_now(const ape *e, const sbx_issue *i)
{
    return i->surface < 0 || ((size_t)i->surface < e->now.d.ns &&
                              (i->point < 0 || (size_t)i->point < e->now.d.s[i->surface].npt));
}

int ape_fix_label(const ape *e, const sbx_issue *i, char *label, size_t cap)
{
    char z[2 * SBX_NAME_MAX + 2];
    const sbx_surface *f;
    double west;
    put(label, cap, "", NULL, NULL);
    if (!fits_now(e, i))
        return APE_FIX_NONE;
    f = i->surface >= 0 ? &e->now.d.s[i->surface] : NULL;
    switch (i->code) {
    case SBX_I_ICAO: put(label, cap, T(gui_airport_fix_enter), NULL, NULL); return APE_FIX_USER;
    case SBX_I_VALUE:
        if (i->surface >= 0)
            break;
        put(label, cap, T(gui_airport_fix_change), NULL, NULL);
        return APE_FIX_USER;
    case SBX_I_VARIATION_SIGN:
        put_variation(-e->now.d.magvar, z, sizeof z);
        (void)text_snprintf(label, cap, T(gui_airport_fix_make), z);
        return APE_FIX_DO;
    case SBX_I_VARIATION:
        if (ape_model_variation(e, &west) != 0)
            return APE_FIX_NONE;
        put_variation(west, z, sizeof z);
        (void)text_snprintf(label, cap, T(gui_airport_fix_set_variation), z);
        return APE_FIX_DO;
    default: break;
    }
    if (f == NULL)
        return APE_FIX_NONE;
    switch (i->code) {
    case SBX_I_NAME_BAD:
    case SBX_I_NAME_TWICE:
        if (f->kind == SBX_RUNWAY && f->npt > 1)
            ape_runway_name(e, f->pt[0], f->pt[f->npt - 1u], i->surface, z, sizeof z);
        else if (f->kind != SBX_RUNWAY)
            ape_next_name(e, f->kind, f->name, z);
        else
            z[0] = '\0';
        if (z[0] == '\0') {
            put(label, cap, T(gui_airport_fix_rename), NULL, NULL);
            return APE_FIX_USER;
        }
        (void)text_snprintf(label, cap, T(gui_airport_fix_call), z);
        return APE_FIX_DO;
    case SBX_I_RUNWAY_NUMBER:
        if (f->kind != SBX_RUNWAY || f->npt < 2)
            return APE_FIX_NONE;
        ape_runway_name(e, f->pt[0], f->pt[f->npt - 1u], i->surface, z, sizeof z);
        if (z[0] == '\0')
            return APE_FIX_NONE;
        (void)text_snprintf(label, cap, T(gui_airport_fix_call), z);
        return APE_FIX_DO;
    case SBX_I_FEW_POINTS: put(label, cap, T(gui_airport_fix_remove), NULL, NULL); return APE_FIX_DO;
    case SBX_I_FAR_AWAY: put(label, cap, f->npt > 2 ? T(gui_airport_fix_remove_point) : T(gui_airport_fix_remove), NULL, NULL); return APE_FIX_DO;
    case SBX_I_ALONE:
        if (!has_neighbour(e, i->surface))
            return APE_FIX_NONE;
        put(label, cap, T(gui_airport_fix_connect), NULL, NULL);
        return APE_FIX_DO;
    case SBX_I_CROSSING: put(label, cap, T(gui_airport_fix_connect), NULL, NULL); return APE_FIX_DO;
    case SBX_I_NEAR_MISS:
        if (bad(e, i->other))
            return APE_FIX_NONE;
        (void)text_snprintf(label, cap, T(gui_airport_fix_extend), e->now.d.s[i->other].name);
        return APE_FIX_DO;
    case SBX_I_HOLD_RUNWAY: {
        sbx_surface t = *f; /* what guess_hold would say */
        t.hold_runway[0] = '\0';
        nearest_runway(e, &t);
        if (f->kind != SBX_HOLD || t.hold_runway[0] == '\0') {
            put(label, cap, T(gui_airport_fix_choose_runway), NULL, NULL);
            return APE_FIX_USER;
        }
        (void)text_snprintf(label, cap, T(gui_airport_fix_set_runway), t.hold_runway);
        return APE_FIX_DO;
    }
    default: return APE_FIX_NONE;
    }
}

/* The document is the one the issue was found in. */
static int fix_now(ape *e, const sbx_issue *i)
{
    char label[APE_LABEL], name[2 * SBX_NAME_MAX + 2];
    int how = ape_fix_label(e, i, label, sizeof label), s = i->surface;
    double west;
    if (how == APE_FIX_NONE)
        return -1;
    if (how == APE_FIX_USER) {
        if (s >= 0)
            ape_select(e, s, -1, 0);
        return 1;
    }
    switch (i->code) {
    case SBX_I_VARIATION_SIGN: return ape_set_magvar(e, -e->now.d.magvar);
    case SBX_I_VARIATION: return ape_model_variation(e, &west) != 0 ? -1 : ape_set_magvar(e, west);
    case SBX_I_NAME_BAD:
    case SBX_I_NAME_TWICE:
    case SBX_I_RUNWAY_NUMBER:
        if (e->now.d.s[s].kind == SBX_RUNWAY)
            ape_runway_name(e, e->now.d.s[s].pt[0], e->now.d.s[s].pt[e->now.d.s[s].npt - 1u], s, name, sizeof name);
        else
            ape_next_name(e, e->now.d.s[s].kind, e->now.d.s[s].name, name);
        return ape_rename(e, s, name, 0, NULL, 0);
    case SBX_I_FEW_POINTS: ape_select(e, s, -1, 0); return ape_delete(e);
    case SBX_I_FAR_AWAY: ape_select(e, s, i->point, 0); return ape_delete(e);
    case SBX_I_ALONE:
    case SBX_I_CROSSING: return ape_connect(e, s) > 0 ? 0 : -1;
    case SBX_I_NEAR_MISS: return reach(e, s, i->point, i->other);
    case SBX_I_HOLD_RUNWAY:
        if (step(e, T(gui_airport_step_change_hold), 0) != 0)
            return -1;
        guess_hold(e, s);
        return done(e);
    default: return -1;
    }
}

/* The same issue in the document as it is now: into *out. 0, or -1: it is gone. */
static int again(ape *e, const sbx_issue *i, sbx_issue *out)
{
    size_t k;
    sbx_issue want = *i; /* it may be in the list that goes */
    if (e->checked != e->now.rev) {
        ape_seal(e);
        ape_check(e);
    }
    for (k = 0; k < e->issues.n; k++)
        if (e->issues.v[k].code == want.code && strcmp(e->issues.v[k].text, want.text) == 0) {
            *out = e->issues.v[k];
            return 0;
        }
    return -1;
}

int ape_fix(ape *e, const sbx_issue *i)
{
    sbx_issue now;
    return again(e, i, &now) == 0 ? fix_now(e, &now) : -1;
}

static int by_surface(const void *a, const void *b)
{
    const sbx_issue *x = a, *y = b;
    return x->surface != y->surface ? (x->surface > y->surface ? -1 : 1) : x->point > y->point ? -1 : x->point < y->point;
}

/* code 0: every kind but places far away, which may be meant. */
static int fix_many(ape *e, int code)
{
    int round, n = 0;
    ape_check(e);
    if (step(e, T(gui_airport_step_fix_problems), 0) != 0)
        return -1;
    e->nest++;
    for (round = 0; round < (code ? 40 : 3); round++) {
        sbx_issue *v;
        size_t k, m;
        int did = 0;
        if (round == 0 && code == 0) {
            int c = ape_connect(e, -1);
            n += c > 0 ? c : 0;
        }
        ape_check(e);
        m = e->issues.n;
        v = m > 0 ? malloc(m * sizeof *v) : NULL;
        if (v == NULL)
            break;
        memcpy(v, e->issues.v, m * sizeof *v);
        qsort(v, m, sizeof *v, by_surface); /* from the back: what goes moves nothing that is still to come */
        for (k = 0; k < m; k++) {
            char z[APE_LABEL];
            int last = -1; /* the surface dealt with: one at a time, for its points have moved */
            size_t j;
            for (j = k; j > 0 && last < 0 && v[j - 1u].surface == v[k].surface; j--)
                last = v[j - 1u].code < 0 ? v[k].surface : -1;
            if (code ? v[k].code != code : v[k].code == SBX_I_FAR_AWAY)
                continue;
            if (last >= 0)
                continue;
            if (ape_fix_label(e, &v[k], z, sizeof z) == APE_FIX_DO && fix_now(e, &v[k]) == 0) {
                did++;
                v[k].code = -1;
            }
        }
        free(v);
        n += did;
        if (did == 0)
            break;
    }
    e->nest--;
    ape_select_none(e);
    return done(e) == 0 ? n : -1;
}

int ape_fix_all(ape *e) { return fix_many(e, 0); }
int ape_fix_kind(ape *e, int code) { return code > 0 ? fix_many(e, code) : -1; }

/* ---- places as text --------------------------------------------------------------------------- */

/* One coordinate from z, up to `end`: "53.42", "N53.42", "53.42 W", "N053.25.17.000". */
static int parse_deg(const char *z, const char *end, int lon, double *out)
{
    static const char hemi[2][3] = {"NS", "EW"};
    double v = 0.0, part;
    int sign = 0, dots = 0, minus = 0;
    const char *p;
    while (z < end && (*z == ' ' || *z == '\t'))
        z++;
    while (end > z && (end[-1] == ' ' || end[-1] == '\t'))
        end--;
    if (z < end && strchr(hemi[lon], up(*z)) != NULL && up(*z) != '\0') {
        sign = up(*z) == hemi[lon][1] ? -1 : 1;
        z++;
    } else if (end > z && strchr(hemi[lon], up(end[-1])) != NULL) {
        sign = up(end[-1]) == hemi[lon][1] ? -1 : 1;
        end--;
        while (end > z && end[-1] == ' ')
            end--;
    }
    while (z < end && *z == ' ')
        z++;
    if (z < end && (*z == '-' || *z == '+')) {
        minus = *z == '-';
        z++;
    }
    if (z >= end || (minus && sign != 0))
        return -1;
    for (p = z; p < end; p++) {
        if (!is_digit(*p) && *p != '.')
            return -1;
        dots += *p == '.';
    }
    if (dots <= 1) {
        if (slice_to_double(slice_make(z, (size_t)(end - z)), &v) != 0)
            return -1;
    } else if (dots == 3) { /* degrees.minutes.seconds.thousandths */
        const char *a = memchr(z, '.', (size_t)(end - z)), *b = memchr(a + 1, '.', (size_t)(end - a - 1));
        if (slice_to_double(slice_make(z, (size_t)(a - z)), &v) != 0 ||
            slice_to_double(slice_make(a + 1, (size_t)(b - a - 1)), &part) != 0 || part >= 60.0)
            return -1;
        v += part / 60.0;
        if (slice_to_double(slice_make(b + 1, (size_t)(end - b - 1)), &part) != 0 || part >= 60.0)
            return -1;
        v += part / 3600.0;
    } else {
        return -1;
    }
    if (v > (lon ? 180.0 : 90.0))
        return -1;
    *out = sign < 0 || minus ? -v : v;
    return 0;
}

int ape_parse_pt(const char *text, sbx_pt *out)
{
    const char *end = text + strlen(text), *cut = strchr(text, ','), *p;
    sbx_pt r;
    if (cut != NULL) {
        if (cut > text && is_digit(cut[-1]) && is_digit(cut[1]) && strchr(text, '.') == NULL)
            return -1; /* "53,42": one number to those who write a comma in it */
        if (parse_deg(text, cut, 0, &r.lat) != 0 || parse_deg(cut + 1, end, 1, &r.lon) != 0)
            return -1;
        *out = r;
        return 0;
    }
    for (p = text; p < end; p++) /* the blank that makes two of it */
        if ((*p == ' ' || *p == '\t') && parse_deg(text, p, 0, &r.lat) == 0 && parse_deg(p, end, 1, &r.lon) == 0) {
            *out = r;
            return 0;
        }
    return -1;
}

void ape_put_pt(sbx_pt p, char *out, size_t cap)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_fixed(&s, p.lat, 6);
    gm_str_putc(&s, ' ');
    gm_str_fixed(&s, p.lon, 6);
}

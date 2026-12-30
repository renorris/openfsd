/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Airports by code or name: see sbxplace.h. */
#include "gui/sbxplace.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gui/model.h"

#define LOOK_NM 40.0         /* a map that shows more is not looking at one airport */
#define NEAR_NM 3.0          /* and an airport farther from its middle is not the one */

static char up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c; }
static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

static int same(const char *a, const char *b)
{
    while (*a != '\0' && up(*a) == up(*b)) {
        a++;
        b++;
    }
    return up(*a) == up(*b);
}

static void copy(char *dst, size_t cap, const char *src)
{
    gm_str s;
    gm_str_init(&s, dst, cap);
    gm_str_puts(&s, src);
}

/* Does z begin with what was typed, or a word of it (2), or is that somewhere inside (1)? In any case. */
static int has(const char *z, const char *want, size_t n)
{
    int best = 0;
    size_t i, k;
    for (i = 0; z[i] != '\0' && best < 2; i++) {
        for (k = 0; k < n && z[i + k] != '\0' && up(z[i + k]) == up(want[k]); k++) {}
        if (k == n)
            best = i == 0 || z[i - 1u] == ' ' || z[i - 1u] == '-' ? 2 : 1;
    }
    return best;
}

static int begins(const char *code, const char *want, size_t n)
{
    size_t k;
    for (k = 0; k < n && code[k] != '\0' && up(code[k]) == up(want[k]); k++) {}
    return n > 0 && k == n;
}

static const v2_sbx_hit *hit_of(const v2_sbx_found *x, const char *icao)
{
    uint32_t i;
    for (i = 0; x != NULL && i < x->nhit; i++)
        if (same(x->hit[i].icao, icao))
            return &x->hit[i];
    return NULL;
}

/* What was typed without blanks around it. */
static size_t trimmed(const char *text, char *out, size_t cap)
{
    size_t n;
    text += strspn(text, " \t");
    copy(out, cap, text);
    for (n = strlen(out); n > 0 && out[n - 1u] == ' '; n--)
        out[n - 1u] = '\0';
    return n;
}

typedef struct {
    spl_row *out;
    size_t n, cap;
} list;

static spl_row *put(list *l, const char *icao, const char *name)
{
    spl_row *r;
    if (l->n >= l->cap)
        return NULL;
    r = &l->out[l->n++];
    memset(r, 0, sizeof *r);
    copy(r->icao, sizeof r->icao, icao);
    copy(r->name, sizeof r->name, name);
    return r;
}

static void of_session(list *l, const sbxc_view *v, const char *want, size_t len)
{
    int pass;
    size_t i;
    for (pass = 0; pass < 2; pass++) /* those that somebody works before those that run by themselves */
        for (i = 0; i < v->nairports; i++) {
            const v2_sbx_airport *a = &v->airports[i].r;
            spl_row *r;
            if ((a->worked || a->primary) != (pass == 0) || a->icao[0] == '\0')
                continue;
            if (len > 0 && !begins(a->icao, want, len) && !has(a->name, want, len))
                continue;
            if ((r = put(l, a->icao, a->name)) == NULL)
                return;
            r->here = 1;
            r->worked = a->worked || a->primary;
            r->primary = a->primary;
            r->aircraft = a->aircraft;
            r->waiting = a->waiting;
        }
}

/* The file of the library that an airport of the session is of: another file of the same airport is something else to choose. */
static int in_use(const sbxc_view *v, const v2_sbx_file *f)
{
    size_t i;
    for (i = 0; i < v->nairports; i++) {
        const v2_sbx_airport *a = &v->airports[i].r;
        if (a->file[0] != '\0' ? strcmp(a->file, f->name) == 0 : same(a->icao, f->name))
            return 1;
    }
    return 0;
}

static int in_session(const sbxc_view *v, const char *icao)
{
    size_t i;
    for (i = 0; i < v->nairports; i++)
        if (same(v->airports[i].r.icao, icao))
            return 1;
    return 0;
}

static int in_library(const sbxc_view *v, const char *icao)
{
    size_t i;
    for (i = 0; i < v->nfiles; i++)
        if (v->files[i].kind == V2_SBX_F_AIRPORT && same(v->files[i].icao[0] != '\0' ? v->files[i].icao : v->files[i].name, icao))
            return 1;
    return 0;
}

/* exact: only the one with this code or name; else the others. */
static void of_library(list *l, const sbxc_view *v, const v2_sbx_found *x, const char *want, size_t len, int exact)
{
    size_t i;
    for (i = 0; i < v->nfiles; i++) {
        const v2_sbx_file *f = &v->files[i];
        const char *icao = f->icao[0] != '\0' ? f->icao : f->name;
        const v2_sbx_hit *e = hit_of(x, icao);
        const char *name = !same(f->name, icao) ? f->name : e != NULL ? e->name : "";
        spl_row *r;
        if (f->kind != V2_SBX_F_AIRPORT || in_use(v, f) || (len > 0 && (same(icao, want) || same(f->name, want)) != (exact != 0)))
            continue;
        if (len > 0 && !exact && !begins(icao, want, len) && !has(name, want, len) && (e == NULL || !has(e->name, want, len)))
            continue;
        if ((r = put(l, icao, name)) == NULL)
            return;
        if (!same(f->name, icao))
            copy(r->file, sizeof r->file, f->name);
        r->library = 1;
    }
}

/* A code nobody here knows: four letters or digits, the first a letter. */
static int may_be_one(const char *want, size_t len)
{
    size_t i;
    if (len != 4 || up(want[0]) < 'A' || up(want[0]) > 'Z')
        return 0;
    for (i = 0; i < len; i++)
        if ((up(want[i]) < 'A' || up(want[i]) > 'Z') && (want[i] < '0' || want[i] > '9'))
            return 0;
    return 1;
}

size_t spl_find(const char *text, const sbxc_view *v, const v2_sbx_found *x, const char *of, spl_row *out, size_t cap)
{
    char want[64], for_it[64];
    size_t len = trimmed(text, want, sizeof want), i;
    list l;
    int known = 0, fits;
    l.out = out;
    l.n = 0;
    l.cap = cap;
    of_session(&l, v, want, len);
    if (len == 0) {
        of_library(&l, v, x, want, 0, 0);
        return l.n;
    }
    fits = x != NULL && trimmed(of, for_it, sizeof for_it) == len && same(for_it, want);
    of_library(&l, v, x, want, len, 1);
    for (i = 0; x != NULL && i < x->nhit && same(x->hit[i].icao, want); i++) {} /* it begins with the one that has this code */
    if (i > 0 && !in_session(v, x->hit[0].icao) && !in_library(v, x->hit[0].icao))
        (void)put(&l, x->hit[0].icao, x->hit[0].name);
    of_library(&l, v, x, want, len, 0);
    for (; x != NULL && i < x->nhit; i++) {
        const v2_sbx_hit *e = &x->hit[i];
        /* the answer to what was typed before: what still fits */
        if ((fits || begins(e->icao, want, len) || has(e->name, want, len)) && !in_session(v, e->icao) && !in_library(v, e->icao))
            (void)put(&l, e->icao, e->name);
    }
    for (i = 0; i < l.n; i++)
        known |= same(out[i].icao, want) || same(out[i].file, want);
    if (!known && may_be_one(want, len) && v->source.state != V2_SBX_SOURCE_OFF && !(fits && !x->coming && v->source.state == V2_SBX_SOURCE_READY)) {
        for (i = 0; i < len; i++)
            want[i] = up(want[i]);
        if (l.n == cap && cap > 0)
            l.n--;
        out = put(&l, want, "");
        if (out != NULL)
            out->guess = 1;
    }
    return l.n;
}

size_t spl_best(const char *text, const spl_row *r, size_t n)
{
    char want[64];
    size_t i;
    if (trimmed(text, want, sizeof want) == 0)
        return 0;
    for (i = 0; i < n; i++)
        if (same(r[i].icao, want) && !r[i].guess)
            return i;
    for (i = 0; i < n; i++)
        if (same(r[i].file, want))
            return i;
    return 0;
}

int spl_line(const spl_row *r, int look, char *out, size_t cap)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, look ? "center " : "airport ");
    gm_str_puts(&s, !look && r->file[0] != '\0' ? r->file : r->icao);
    return strlen(out) + 1u < cap;
}

/* ---- in a session with several ------------------------------------------------------------ */

int spl_several(const sbxc_view *v)
{
    size_t i;
    int n = 0;
    for (i = 0; i < v->nairports; i++)
        n += v->airports[i].r.worked || v->airports[i].r.primary || v->airports[i].r.aircraft > 0;
    return n > 1;
}

void spl_name(const sbxc_view *v, const char *icao, const char *what, char *out, size_t cap)
{
    gm_str s;
    if (icao[0] == '\0' && v->nairports > 0)
        icao = v->airports[0].r.icao;
    gm_str_init(&s, out, cap);
    if (v->nairports > 1 && icao[0] != '\0') {
        if (what[0] == '@')
            gm_str_putc(&s, *what++);
        for (; *icao != '\0'; icao++)
            gm_str_putc(&s, low(*icao));
        gm_str_putc(&s, '/');
    }
    gm_str_puts(&s, what);
}

const sbxc_airport *spl_next(const sbxc_view *v, const char *icao)
{
    size_t i, at = v->nairports;
    for (i = 0; i < v->nairports; i++)
        if (same(v->airports[i].r.icao, icao))
            at = i;
    for (i = 1; i <= v->nairports; i++) {
        const sbxc_airport *a = &v->airports[((at < v->nairports ? at : v->nairports - 1u) + i) % v->nairports];
        if ((a->r.worked || a->r.primary) && !same(a->r.icao, icao))
            return a;
    }
    return NULL;
}

/* ---- what somebody looks at --------------------------------------------------------------- */

/* How far it is from the middle, to the east and to the north, in miles. */
static void off(sbx_pt mid, double lat, double lon, double *e, double *n)
{
    double d = lon - mid.lon;
    d -= 360.0 * floor((d + 180.0) / 360.0);
    *e = d * 60.0 * cos(mid.lat * (3.14159265358979 / 180.0));
    *n = (lat - mid.lat) * 60.0;
}

const v2_sbx_hit *spl_looks_at(const v2_sbx_found *x, sbx_pt mid, double across_nm)
{
    uint32_t i;
    double e, n;
    for (i = 0; x != NULL && across_nm < LOOK_NM && i < x->nhit; i++) {
        off(mid, x->hit[i].lat_e7 / 1e7, x->hit[i].lon_e7 / 1e7, &e, &n);
        if (hypot(e, n) <= NEAR_NM)
            return &x->hit[i];
    }
    return NULL;
}

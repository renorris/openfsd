/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "gui/sbxfiled.h"

#include <string.h>

#include "core/slice.h"
#include "gui/model.h"

#define WORD 24u
#define WORDS 280u           /* two letters and a blank each, in a line that is full */
#define FL_FROM 18000        /* from here on a level is written as one */
#define MOST_FT 60000        /* as in `fp` */

static char up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

static void copy(char *dst, size_t cap, const char *src)
{
    size_t i;
    for (i = 0; i + 1u < cap && src[i] != '\0'; i++)
        dst[i] = src[i];
    dst[i] = '\0';
}

uint32_t sbf_airspeed(const v2_sbx_aircraft *a) { return a->ias_kt != 0 ? a->ias_kt : a->gs_kt; }

void sbf_route(const v2_sbx_aircraft *a, char *out, size_t cap)
{
    copy(out, cap, a->route);
    copy(out + strlen(out), cap - strlen(out), a->route_rest);
}

/* The next word at *p, in capitals: 1, or 0 when there is none. What a command line would take for its own is a blank. */
static int word(const char **p, char out[WORD])
{
    size_t n = 0;
    while (**p != '\0' && ((unsigned char)**p <= ' ' || **p == ',' || **p == ';'))
        ++*p;
    for (; (unsigned char)**p > ' ' && **p != ',' && **p != ';'; ++*p)
        if (n + 1u < WORD)
            out[n++] = up(**p);
    out[n] = '\0';
    return n > 0;
}

static int letters(const char *z)
{
    size_t i;
    for (i = 0; z[i] >= 'A' && z[i] <= 'Z'; i++) {}
    return z[i] == '\0' && i > 0;
}

/* ---- as text --------------------------------------------------------------------------------------- */

static void add(gm_str *s, char last[WORD], const char *w)
{
    if (w[0] == '\0' || strcmp(w, last) == 0) /* a fix at which one part ends and the next begins: once */
        return;
    gm_str_puts(s, s->n > 0 ? " " : "");
    gm_str_puts(s, w);
    copy(last, WORD, w);
}

/* What is still to be flown of f, as a pilot would file it. 0: that cannot be said. */
static int ahead(const v2_sbx_fms *f, gm_str *s, char last[WORD])
{
    size_t i, k, first = 0;
    unsigned sec = 9;
    int on = 0; /* there is something before it that an airway can begin at */
    if (f->nleg >= V2_SBX_FMS_LEGS) /* there is more that did not come here */
        return 0;
    while (first < f->nleg && (f->leg[first].flags & V2_SBX_L_DONE))
        first++;
    for (i = first; i < f->nleg; i++) {
        const v2_sbx_leg *l = &f->leg[i];
        if (l->sec == 3 || l->sec == 4) /* the approach is not filed */
            break;
        if (l->sec == 1 || l->sec == 2) {
            if (l->sec != sec) {
                add(s, last, l->sec == 1 ? f->sid : f->star_trans);
                add(s, last, l->sec == 1 ? f->sid_trans : f->star);
            }
            sec = l->sec;
            on = 1;
            continue;
        }
        sec = l->sec;
        if (l->name[0] == '\0' || l->name[0] == '(' || (l->flags & (V2_SBX_L_OPEN | V2_SBX_L_HERE)))
            continue;
        if (l->via[0] != '\0' && on) { /* the airway once, and the fix where it is left */
            for (k = i + 1u; k < f->nleg && f->leg[k].sec == 0 && strcmp(f->leg[k].via, l->via) == 0; k++) {}
            add(s, last, l->via);
            i = k - 1u;
        }
        add(s, last, f->leg[i].name);
        on = 1;
    }
    return 1;
}

static void put_level(char *out, size_t cap, long ft)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    if (ft <= 0)
        return;
    if (ft >= FL_FROM && ft % 100 == 0) {
        gm_str_puts(&s, "FL");
        gm_str_u64(&s, (uint64_t)(ft / 100));
    } else
        gm_str_u64(&s, (uint64_t)ft);
}

void sbf_of(const v2_sbx_aircraft *a, const v2_sbx_fms *f, sbf_plan *out)
{
    char filed[SBX_ROUTE_MAX + 2u], w[WORD], last[WORD] = "", arr[WORD];
    const char *p = filed;
    gm_str s;
    long ft = (long)a->cruise_ft;
    int now;
    memset(out, 0, sizeof *out);
    copy(out->type, sizeof out->type, a->type);
    out->vfr = a->rules == 'V';
    if (ft <= 0) /* none is filed: as high as it was told, or is */
        ft = a->want_alt > 0 ? a->want_alt : a->on_ground || a->alt_ft < 250 ? 0 : ((long)a->alt_ft + 250) / 500 * 500;
    put_level(out->level, sizeof out->level, ft);
    sbf_route(a, filed, sizeof filed);
    if (strcmp(filed, "DCT GPS") == 0) /* `add` files that when it has nothing to say */
        filed[0] = '\0';
    gm_str_init(&s, out->route, sizeof out->route);
    copy(arr, sizeof arr, a->arr);
    add(&s, last, a->dep);
    now = a->rerouted && f != NULL && f->nleg > 0;
    if (now) {
        size_t was = s.n;
        if (f->arr[0] != '\0')
            copy(arr, sizeof arr, f->arr);
        now = ahead(f, &s, last);
        if (now && s.n == was) /* straight there */
            add(&s, last, "DCT");
    }
    if (now) /* it can be the last fix already */
        add(&s, last, arr);
    else {
        int any = 0;
        gm_str_init(&s, out->route, sizeof out->route);
        last[0] = '\0';
        add(&s, last, a->dep);
        while (word(&p, w)) {
            gm_str_puts(&s, s.n > 0 ? " " : "");
            gm_str_puts(&s, w);
            any = 1;
        }
        last[0] = '\0';
        if (!any && a->dep[0] != '\0' && arr[0] != '\0')
            add(&s, last, "DCT");
        last[0] = '\0';
        add(&s, last, arr);
    }
}

int sbf_same(const sbf_plan *a, const sbf_plan *b)
{
    const char *p = a->route, *q = b->route;
    char v[WORD], w[WORD];
    int more;
    do {
        more = word(&p, v);
        if (more != word(&q, w) || strcmp(v, w) != 0)
            return 0;
    } while (more);
    p = a->level;
    q = b->level;
    (void)word(&p, v);
    (void)word(&q, w);
    if (strcmp(v, w) != 0)
        return 0;
    p = a->type;
    q = b->type;
    (void)word(&p, v);
    (void)word(&q, w);
    return strcmp(v, w) == 0 && a->vfr == b->vfr;
}

/* ---- as a command ---------------------------------------------------------------------------------- */

long sbf_feet(const char *z)
{
    char w[WORD];
    const char *p = z, *d;
    int v = 0;
    if (!word(&p, w))
        return -1;
    d = w;
    p += strspn(p, " \t");
    if (*p != '\0')
        return -1;
    if (d[0] == 'F' && d[1] == 'L')
        d += 2;
    else if (d[0] == 'F' || d[0] == 'A')
        d++;
    if (slice_to_int(slice_cstr(d), 1, MOST_FT, &v) != 0)
        return -1;
    if (v < 1000)
        v *= 100;
    return v <= MOST_FT ? v : -1;
}

static int airport(const sbx_nav *n, const char *w)
{
    static const sbx_pt nowhere;
    if (strlen(w) != 4u)
        return 0;
    if (n != NULL) {
        if (sbx_nav_find(n, w, nowhere, "", 1u << SBX_NV_AIRPORT) != SBX_NAV_NONE)
            return 1;
        if (sbx_nav_find(n, w, nowhere, "", 0) != SBX_NAV_NONE || sbx_nav_airway_find(n, w) != NULL)
            return 0;
    }
    return letters(w); /* farther away than the data goes */
}

/* The words of p that are its route: from *from up to *to; and the airports. */
static size_t split(const sbf_plan *p, const v2_sbx_aircraft *a, const sbx_nav *n, const char *here, char w[][WORD], size_t *from, char dep[8], char arr[8])
{
    const char *z = p->route;
    size_t k = 0, i = 0;
    char last[WORD];
    copy(dep, 8, a->dep[0] != '\0' ? a->dep : here);
    copy(arr, 8, a->arr[0] != '\0' ? a->arr : here);
    while (k < WORDS && word(&z, w[k]))
        k++;
    if (k > 1u && (strcmp(w[0], a->dep) == 0 || airport(n, w[0])))
        copy(dep, 8, w[i++]);
    if (k > i) {
        copy(last, sizeof last, w[k - 1u]);
        last[strcspn(last, "/")] = '\0'; /* "EGLL/27R" */
        if (strlen(last) < 8u && ((a->arr[0] != '\0' && strcmp(last, a->arr) == 0) || airport(n, last))) {
            copy(arr, 8, last);
            k--;
        }
    }
    *from = i;
    return k;
}

void sbf_ends(const sbf_plan *p, const v2_sbx_aircraft *a, const sbx_nav *n, const char *here, char dep[8], char arr[8])
{
    static char w[WORDS][WORD];
    size_t from;
    (void)split(p, a, n, here, w, &from, dep, arr);
}

int sbf_line(const sbf_plan *p, const v2_sbx_aircraft *a, const sbx_nav *n, const char *here, char *out, size_t cap)
{
    static char w[WORDS][WORD];
    char dep[8], arr[8], type[WORD], other[WORD], line[SBX_LINE_MAX + 200u];
    const char *z = p->type;
    size_t i, from, to;
    long ft = sbf_feet(p->level);
    gm_str s;
    if (cap > 0)
        out[0] = '\0';
    z = p->route;
    if (!word(&z, other))
        return SBF_EMPTY;
    z = p->type;
    if (!word(&z, type) || strlen(type) > SBX_TYPE_MAX || word(&z, other))
        return SBF_TYPE;
    if (ft < 0)
        return SBF_LEVEL;
    to = split(p, a, n, here, w, &from, dep, arr);
    if (dep[0] == '\0' || arr[0] == '\0')
        return SBF_EMPTY;
    gm_str_init(&s, line, sizeof line);
    gm_str_puts(&s, p->vfr ? "vp " : "fp ");
    gm_str_puts(&s, type);
    gm_str_puts(&s, " ");
    gm_str_u64(&s, (uint64_t)(ft >= 10000 && ft % 100 == 0 ? ft / 100 : ft));
    gm_str_puts(&s, " ");
    gm_str_puts(&s, dep);
    for (i = from; i < to; i++) {
        gm_str_puts(&s, " ");
        gm_str_puts(&s, w[i]);
    }
    gm_str_puts(&s, " ");
    gm_str_puts(&s, arr);
    if (s.n > SBX_LINE_MAX || s.n >= cap)
        return SBF_LONG;
    for (i = 0; line[i] != '\0'; i++)
        out[i] = line[i] >= 'A' && line[i] <= 'Z' ? (char)(line[i] + 32) : line[i];
    out[i] = '\0';
    return SBF_OK;
}

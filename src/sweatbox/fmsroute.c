/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* From names to legs: a route as it is filed, airways, departures and arrivals with
 * the parts that belong to a runway. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/fms.h"
#include "text/sweatbox.h"

#define ROUTE_WORD 40

/* ---- parts of procedures --------------------------------------------------------- */

void froute_add(sbx_sim *s, fdraft *d, const sbx_nav_route *r, size_t from, int sec, int gap)
{
    size_t k;
    if (nav_spend(s, 20u * r->nleg))
        return;
    for (k = from; k < r->nleg; k++) {
        fleg l = fleg_of(s->nav, &r->leg[k], sec, r->id, fms_sec_var(s, &d->h, sec)), *last = d->n > 0 ? &d->v[d->n - 1u] : NULL, *z;
        if (last != NULL && fleg_ends_at_fix(last) && fms_same_place(&last->fix, &l.fix) &&
            (l.d.term == SBX_PT_IF || (k == from && (l.d.term == SBX_PT_TF || l.d.term == SBX_PT_DF || l.d.term == SBX_PT_CF)))) {
            /* the same place: one leg with what both say about it */
            if (l.d.alt != SBX_ALT_NONE && !last->told_alt) {
                last->d.alt = l.d.alt;
                last->d.alt1 = l.d.alt1;
                last->d.alt2 = l.d.alt2;
            }
            if (l.d.spd != SBX_SPD_NONE && !last->told_spd) {
                last->d.spd = l.d.spd;
                last->d.kt = l.d.kt;
            }
            last->d.flags |= (uint16_t)(l.d.flags & ~(unsigned)SBX_NL_TRUE);
            if (last->fix.id[0] == '\0' || l.fix.kind == SBX_NV_RUNWAY)
                last->fix = l.fix;
            continue;
        }
        if (l.d.term == SBX_PT_IF && last != NULL) {
            if (gap && k == from && !fleg_open(last))
                last->gap = 1;
            else if (!last->gap)
                l.d.term = fleg_ends_at_fix(last) ? SBX_PT_TF : SBX_PT_DF;
        } else if (k == from && gap && last != NULL && !fleg_open(last))
            last->gap = 1;
        if ((l.d.flags & SBX_NL_MISSED) != 0 && sec == FSEC_APPROACH)
            sec = l.sec = FSEC_MISSED;
        z = fdraft_add(d, d->n);
        if (z == NULL)
            return;
        *z = l;
    }
}

/* The rest of another draft behind d: what is the same place at the seam once. */
static void add_rest(fdraft *d, const fdraft *old, size_t from)
{
    size_t i;
    const fleg *last = d->n > 0 ? &d->v[d->n - 1u] : NULL;
    if (last != NULL && fleg_ends_at_fix(last))
        for (i = from; i < old->n && i < from + 12u; i++)
            if (fleg_ends_at_fix(&old->v[i]) && fms_same_place(&old->v[i].fix, &last->fix)) {
                d->v[d->n - 1u].gap = old->v[i].gap;
                from = i + 1u;
                break;
            }
    for (i = from; i < old->n; i++) {
        fleg *z = fdraft_add(d, d->n);
        if (z == NULL)
            return;
        *z = old->v[i];
        if (i == from && d->n > 1u && z->d.term == SBX_PT_IF && !d->v[d->n - 2u].gap)
            z->d.term = fleg_ends_at_fix(&d->v[d->n - 2u]) ? SBX_PT_TF : SBX_PT_DF;
    }
}

static int same_word(const char *a, const char *b) { return sbxt_ieq(slice_cstr(a), b); }

/* "NUGRA1A" and "NUGRA2A" are issues of one procedure: all the same but the last digit. */
static int same_issue(const char *a, const char *b)
{
    size_t n = strlen(a), i;
    if (strlen(b) != n || n < 4u)
        return 0;
    for (i = 0; i < n; i++) {
        int da = a[i] >= '0' && a[i] <= '9', db = b[i] >= '0' && b[i] <= '9';
        if (upper(a[i]) != upper(b[i]) && !(da && db && i + 2u >= n))
            return 0;
    }
    return 1;
}

const char *froute_find(sbx_sim *s, const char *apt, int kind, const char *name)
{
    const sbx_nav_route *r;
    char stem[8];
    size_t i, k, n = strlen(name);
    if (s->nav == NULL || apt[0] == '\0' || nav_spend(s, 50))
        return NULL;
    if (sbx_nav_procedure(s->nav, apt, kind, name, &r) > 0)
        return r[0].id;
    if (n < 4u || n > sizeof stem)
        return NULL;
    copy_upper(stem, n - 1u, name); /* what they have in common stands in front, so they are beside each other */
    k = sbx_nav_routes_from(s->nav, apt, kind, stem, &r);
    for (i = 0; i < k && strncmp(r[i].id, stem, n - 2u) == 0 && !nav_spend(s, 2); i++)
        if (same_issue(r[i].id, name))
            return r[i].id;
    return NULL;
}

/* What of a procedure is flown: its part for the runway, the common one, the transition. */
typedef struct {
    const sbx_nav_route *rw, *com, *tr;
    int other;               /* there are runway parts, but none for that runway */
} parts;

static parts parts_of(sbx_sim *s, const char *apt, int kind, const char *id, const char *trans, const char *runway)
{
    const sbx_nav_route *r;
    size_t i, k = sbx_nav_procedure(s->nav, apt, kind, id, &r);
    int some = 0;
    parts p;
    memset(&p, 0, sizeof p);
    if (nav_spend(s, 50u + 3u * k))
        return p;
    for (i = 0; i < k; i++) {
        int fits = runway[0] == '\0' || r[i].trans[0] == '\0' || sbx_nav_serves(r[i].trans, runway);
        if (r[i].part == SBX_NR_RUNWAY) {
            some = 1;
            if (fits && p.rw == NULL)
                p.rw = &r[i];
        } else if (r[i].part == SBX_NR_COMMON) {
            some |= r[i].trans[0] != '\0';
            if (fits && p.com == NULL)
                p.com = &r[i];
        } else if (r[i].part == SBX_NR_ENROUTE && trans != NULL && trans[0] != '\0' && same_word(r[i].trans, trans))
            p.tr = &r[i];
    }
    p.other = some && p.rw == NULL && p.com == NULL;
    return p;
}

/* The runway a transition "28L" is for; "28B" and "ALL" leave it open. */
static void runway_of(const sbx_nav_route *r, char *out, size_t cap)
{
    size_t n = r != NULL ? strlen(r->trans) : 0;
    if (n >= 2 && n < cap && r->trans[n - 1u] != 'B' && r->trans[0] >= '0' && r->trans[0] <= '9')
        copy_str(out, cap, r->trans);
}

int froute_sid(sbx_sim *s, fdraft *d, const char *id, const char *trans, const char *runway)
{
    parts p = parts_of(s, d->h.dep, SBX_NP_SID, id, trans, runway);
    fdraft e;
    size_t rest = 0;
    if (p.other || (p.rw == NULL && p.com == NULL && p.tr == NULL))
        return -1;
    fdraft_init(&e, NULL);
    e.h = d->h;
    copy_str(e.h.sid, sizeof e.h.sid, id);
    copy_str(e.h.sid_trans, sizeof e.h.sid_trans, p.tr != NULL ? p.tr->trans : "");
    if (runway[0] != '\0')
        copy_str(e.h.rwy_dep, sizeof e.h.rwy_dep, runway);
    else {
        e.h.rwy_dep[0] = '\0';
        runway_of(p.rw != NULL ? p.rw : p.com, e.h.rwy_dep, sizeof e.h.rwy_dep);
    }
    if (p.rw != NULL)
        froute_add(s, &e, p.rw, 0, FSEC_SID, 0);
    if (p.com != NULL)
        froute_add(s, &e, p.com, 0, FSEC_SID, 0);
    if (p.tr != NULL)
        froute_add(s, &e, p.tr, 0, FSEC_SID, 0);
    while (rest < d->n && d->v[rest].sec == FSEC_SID)
        rest++;
    add_rest(&e, d, rest);
    fdraft_free(d);
    *d = e;
    return 0;
}

static const sbx_nav_pt *ends_at_fix(const fdraft *d)
{
    size_t i;
    for (i = d->n; i-- > 0;)
        if (fleg_ends_at_fix(&d->v[i]) && !fleg_is_hold(&d->v[i]))
            return &d->v[i].fix;
    return NULL;
}

/* A departure by itself, to where it ends. */
static int sid_end(sbx_sim *s, const fdraft *d, const char *id, const char *trans, const char *runway, sbx_nav_pt *out)
{
    fdraft e;
    const sbx_nav_pt *q = NULL;
    fdraft_init(&e, NULL);
    e.h = d->h;
    if (froute_sid(s, &e, id, trans, runway) == 0 && !e.err && (q = ends_at_fix(&e)) != NULL)
        *out = *q;
    fdraft_free(&e);
    return q != NULL ? 0 : -1;
}

/* Where the legs of one route end; NULL: at no fix. */
static const sbx_nav_pt *route_end(const sbx_nav *n, const sbx_nav_route *r)
{
    size_t i;
    for (i = r->nleg; i-- > 0;) {
        const sbx_nav_leg *l = &r->leg[i];
        if (l->fix != SBX_NAV_NONE && fterm_ends_at_fix(l->term) && l->term != SBX_PT_HA && l->term != SBX_PT_HF && l->term != SBX_PT_HM)
            return sbx_nav_point(n, l->fix);
    }
    return NULL;
}

int froute_sid_like(sbx_sim *s, const fdraft *d, const char *was, const char *was_trans, const char *runway, char id[8], char trans[6])
{
    const sbx_nav_route *r;
    size_t i, k = sbx_nav_routes_from(s->nav, d->h.dep, SBX_NP_SID, "", &r);
    const char *tried = "";
    sbx_nav_pt to, end;
    if (runway[0] == '\0' || sid_end(s, d, was, was_trans, "", &to) != 0)
        return -1;
    for (i = 0; i < k && !nav_spend(s, 20); i++) {
        const char *tr = r[i].part == SBX_NR_ENROUTE ? r[i].trans : "";
        const sbx_nav_pt *q = tr[0] != '\0' ? route_end(s->nav, &r[i]) : NULL;
        if (strcmp(r[i].id, was) == 0 || (q != NULL && !fms_same_place(&to, q)))
            continue;
        if (tr[0] == '\0') { /* without a transition it is the same for each of its parts */
            if (strcmp(r[i].id, tried) == 0)
                continue;
            tried = r[i].id;
        }
        if (sid_end(s, d, r[i].id, tr, runway, &end) == 0 && fms_same_place(&to, &end)) {
            copy_str(id, 8, r[i].id);
            copy_str(trans, 6, tr);
            return 0;
        }
    }
    return -1;
}

/* The transition of an arrival that begins at a fix of the route: the last one there is. */
static const char *star_trans(sbx_sim *s, const fdraft *d, const char *id)
{
    const sbx_nav_route *r;
    size_t i, k = sbx_nav_procedure(s->nav, d->h.arr, SBX_NP_STAR, id, &r), j;
    for (j = d->n; j-- > 0;)
        if ((d->v[j].sec == FSEC_ENROUTE || d->v[j].sec == FSEC_SID) && fleg_ends_at_fix(&d->v[j]) && !nav_spend(s, 5u * k))
            for (i = 0; i < k; i++)
                if (r[i].part == SBX_NR_ENROUTE && r[i].nleg > 0) {
                    const sbx_nav_pt *q = sbx_nav_point(s->nav, r[i].leg[0].fix);
                    if (q != NULL && (fms_same_place(q, &d->v[j].fix) || froute_means(d, j, q)))
                        return r[i].trans;
                }
    return NULL;
}

/* Many names are in the world more than once. The last fix before an arrival is the one that the arrival names,
 * not the nearest one of that name, unless an airway says which one it is. */
int froute_means(const fdraft *d, size_t i, const sbx_nav_pt *q)
{
    const fleg *l = &d->v[i];
    return (i + 1u >= d->n || d->v[i + 1u].sec >= FSEC_STAR) && l->sec == FSEC_ENROUTE && l->via[0] == '\0' && fleg_ends_at_fix(l) && q->id[0] != '\0' && strcmp(l->fix.id, q->id) == 0 &&
           q->kind != SBX_NV_AIRPORT && q->kind != SBX_NV_RUNWAY;
}

/* The legs from `at` on are an arrival. When the route before it ends at a fix on the arrival's way, it joins there:
 * nobody goes back to where the arrival begins. */
static void star_from(fdraft *d, size_t at)
{
    size_t k;
    if (d->err || at == 0 || at >= d->n || d->v[at - 1u].sec >= FSEC_STAR || !fleg_ends_at_fix(&d->v[at - 1u]) || fleg_is_hold(&d->v[at - 1u]))
        return;
    for (k = at; k < d->n; k++) {
        fleg *z = &d->v[at - 1u];
        const fleg *q = &d->v[k];
        if (!fleg_ends_at_fix(q) || fleg_is_hold(q) || (!fms_same_place(&q->fix, &z->fix) && !froute_means(d, at - 1u, &q->fix)))
            continue;
        z->fix = q->fix;
        z->gap = 0;
        if (q->d.alt != SBX_ALT_NONE) {
            z->d.alt = q->d.alt;
            z->d.alt1 = q->d.alt1;
            z->d.alt2 = q->d.alt2;
        }
        fdraft_cut(d, at, k + 1u);
        return;
    }
}

int froute_star(sbx_sim *s, fdraft *d, const char *id, const char *trans, const char *runway)
{
    const char *tr = trans != NULL && trans[0] != '\0' ? trans : star_trans(s, d, id);
    parts p = parts_of(s, d->h.arr, SBX_NP_STAR, id, tr, runway);
    const sbx_nav_route *first;
    const sbx_nav_pt *begin = NULL;
    fdraft old;
    size_t i, keep = d->n, rest;
    if (p.other || (p.rw == NULL && p.com == NULL && p.tr == NULL) || nav_spend(s, 5u * d->n))
        return -1;
    if (trans != NULL && trans[0] != '\0' && p.tr == NULL)
        return -2;
    if (runway[0] == '\0' && p.tr == NULL && p.com == NULL)
        p.tr = NULL;
    old = *d;
    memset(d, 0, sizeof *d);
    d->h = old.h;
    copy_str(d->h.star, sizeof d->h.star, id);
    copy_str(d->h.star_trans, sizeof d->h.star_trans, p.tr != NULL ? p.tr->trans : "");
    if (runway[0] != '\0')
        copy_str(d->h.rwy_arr, sizeof d->h.rwy_arr, runway);
    for (i = 0; i < old.n; i++)
        if (old.v[i].sec == FSEC_STAR || old.v[i].sec == FSEC_APPROACH || old.v[i].sec == FSEC_MISSED) {
            keep = i;
            break;
        }
    rest = keep < old.n ? keep : old.n;
    while (rest < old.n && old.v[rest].sec != FSEC_APPROACH && old.v[rest].sec != FSEC_MISSED)
        rest++;
    first = p.tr != NULL ? p.tr : p.com != NULL ? p.com : p.rw;
    if (first->nleg > 0)
        begin = sbx_nav_point(s->nav, first->leg[0].fix);
    if (begin != NULL && keep > 0 && froute_means(&old, keep - 1u, begin))
        old.v[keep - 1u].fix = *begin;
    for (i = 0; begin != NULL && i < keep; i++) /* it begins on the way */
        if (fleg_ends_at_fix(&old.v[i]) && fms_same_place(begin, &old.v[i].fix))
            keep = i + 1u;
    for (i = 0; i < keep; i++) {
        fleg *z = fdraft_add(d, d->n);
        if (z == NULL)
            break;
        *z = old.v[i];
        if (i + 1u == keep)
            z->gap = 0;
    }
    if (p.tr != NULL)
        froute_add(s, d, p.tr, 0, FSEC_STAR, 0);
    if (p.com != NULL)
        froute_add(s, d, p.com, 0, FSEC_STAR, 0);
    if (p.rw != NULL && (runway[0] != '\0' || p.com == NULL))
        froute_add(s, d, p.rw, 0, FSEC_STAR, 0);
    if (p.tr == NULL)
        star_from(d, keep);
    if (rest < old.n && d->n > 0 && old.v[rest].sec == FSEC_APPROACH && !fleg_open(&d->v[d->n - 1u]) &&
        !fms_same_place(&d->v[d->n - 1u].fix, &old.v[rest].fix))
        d->v[d->n - 1u].gap = 1;
    if (rest < old.n && d->n > 0 && old.v[rest].sec == FSEC_APPROACH && fms_same_place(&d->v[d->n - 1u].fix, &old.v[rest].fix)) {
        d->v[d->n - 1u].d.flags |= old.v[rest].d.flags;
        rest++;
    }
    for (i = rest; i < old.n; i++) {
        fleg *z = fdraft_add(d, d->n);
        if (z == NULL)
            break;
        *z = old.v[i];
    }
    if (old.err)
        d->err = old.err;
    fdraft_free(&old);
    return 0;
}

/* The leg of d that ends where l does, from `from` on, no hold; d->n: none. */
static size_t fix_in(const fdraft *d, size_t from, const fleg *l)
{
    while (from < d->n && !(fleg_ends_at_fix(l) && fleg_ends_at_fix(&d->v[from]) && !fleg_is_hold(&d->v[from]) && fms_same_place(&d->v[from].fix, &l->fix)))
        from++;
    return from;
}

int froute_refit(sbx_sim *s, fdraft *d, int *leg, const char *runway)
{
    char id[8], tr[6];
    fdraft e;
    size_t k, q, now = (size_t)(*leg > 0 ? *leg : 0);
    if (d->err || now >= d->n)
        return -1;
    copy_str(id, sizeof id, d->h.star);
    copy_str(tr, sizeof tr, d->h.star_trans);
    e = *d;
    e.v = NULL;
    e.n = e.cap = 0;
    for (k = 0; k < d->n; k++) {
        fleg *z = fdraft_add(&e, k);
        if (z != NULL)
            *z = d->v[k];
    }
    if (e.err || froute_star(s, &e, id, tr, runway) != 0) {
        fdraft_free(&e);
        return -1;
    }
    /* the leg it flies now is the same one there, or was told: then it stays in front of the first one that is */
    for (q = 0; q < e.n; q++)
        if (e.v[q].d.term == d->v[now].d.term && e.v[q].sec == d->v[now].sec && (d->v[now].fix.kind == 0 || fms_same_place(&e.v[q].fix, &d->v[now].fix)))
            break;
    if (q >= e.n) {
        size_t to = now, i;
        for (k = now; k < d->n && q >= e.n; k++)
            if (d->v[k].sec < FSEC_APPROACH && !fleg_is_hold(&d->v[k])) {
                q = fix_in(&e, 0, &d->v[k]);
                to = k;
            }
        if (q >= e.n && now > 0) { /* a hold behind the last one of them */
            q = fix_in(&e, 0, &d->v[now - 1u]);
            if (q < e.n)
                q++;
            to = now + 1u;
        }
        if (q > e.n || (q == e.n && to != now + 1u)) {
            fdraft_free(&e);
            return -1;
        }
        for (i = now; i < to; i++) {
            fleg *z = fdraft_add(&e, q + i - now);
            if (z != NULL)
                *z = d->v[i];
        }
    }
    if (e.err) {
        fdraft_free(&e);
        return -1;
    }
    fdraft_free(d);
    *d = e;
    *leg = (int)q;
    return 0;
}

/* ---- a filed route ------------------------------------------------------------------------ */

typedef struct {
    sbx_sim *s;
    fdraft *d;
    sbx_pt near;
    char left[160];          /* the words nobody knows */
    int procs;               /* departures and arrivals too */
    int route;               /* something of the route has come */
    char instead[8];         /* the departure that was named, when another one is for its runway */
} reader;

static const char *word_of(const char *p, char *out, size_t cap)
{
    size_t n = 0;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',')
        p++;
    while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != ',') {
        if (n + 1u < cap)
            out[n++] = upper(*p);
        p++;
    }
    out[n] = '\0';
    return p;
}

static int digits(const char *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i] < '0' || p[i] > '9')
            return 0;
    return 1;
}

/* N0450F350, M082F390, K0830S1130, F350, VFR */
static int speed_level(const char *w)
{
    size_t n = strlen(w), k = 0;
    if (same_word(w, "VFR") || same_word(w, "IFR"))
        return 1;
    if ((w[0] == 'N' || w[0] == 'K') && n >= 9 && digits(w + 1, 4))
        k = 5;
    else if (w[0] == 'M' && n >= 8 && digits(w + 1, 3))
        k = 4;
    if (strchr("FASM", w[k]) == NULL || w[k] == '\0')
        return 0;
    return (n - k == 4 && digits(w + k + 1, 3)) || (n - k == 5 && k > 0 && digits(w + k + 1, 4));
}

static int runway_word(const char *w)
{
    size_t n = strlen(w);
    if (n > 2 && w[0] == 'R' && w[1] == 'W')
        return runway_word(w + 2);
    return n >= 1 && n <= 3 && digits(w, n > 1 && !digits(w + n - 1u, 1) ? n - 1u : n) && w[0] >= '0' && w[0] <= '3';
}

/* An arrival is what "LUMIX.LUMI2R/28R" or "LUMI2R/28R" names, and no departure from where it begins: whose runway that is. */
static int for_landing(const reader *r, const char *w)
{
    char one[ROUTE_WORD], *dot;
    const char *two = "";
    const fdraft *d = r->d;
    if (r->route)
        return 1;
    copy_str(one, sizeof one, w);
    dot = strchr(one, '.');
    if (dot != NULL) {
        *dot = '\0';
        two = dot + 1;
    }
    if (froute_find(r->s, d->h.dep, SBX_NP_SID, one) != NULL || froute_find(r->s, d->h.dep, SBX_NP_SID, two) != NULL)
        return 0;
    return froute_find(r->s, d->h.arr, SBX_NP_STAR, one) != NULL || froute_find(r->s, d->h.arr, SBX_NP_STAR, two) != NULL;
}

/* Four letters: airports have such names, fixes and navaids do not. */
static int airport_word(const char *w)
{
    size_t i;
    for (i = 0; w[i] != '\0'; i++)
        if (!((w[i] >= 'A' && w[i] <= 'Z') || (i > 0 && w[i] >= '0' && w[i] <= '9')))
            return 0;
    return i == 4u;
}

static void leave_word(reader *r, const char *w)
{
    size_t n = strlen(r->left);
    if (n + strlen(w) + 3u < sizeof r->left)
        text_snprintf(r->left + n, sizeof r->left - n, "%s%s", n > 0 ? " " : "", w);
}

static fleg *add_fix(reader *r, const sbx_nav_pt *q, const char *via)
{
    fleg *last = r->d->n > 0 ? &r->d->v[r->d->n - 1u] : NULL, *z;
    int term;
    if (last != NULL && fleg_ends_at_fix(last) && fms_same_place(&last->fix, q)) {
        r->near = q->pos;
        return last;
    }
    term = last != NULL && fleg_ends_at_fix(last) && !last->gap ? SBX_PT_TF : SBX_PT_DF;
    z = fdraft_add(r->d, r->d->n); /* and last may be gone */
    if (z == NULL)
        return NULL;
    *z = fleg_to(q, term, FSEC_ENROUTE, via);
    r->near = q->pos;
    r->route = 1;
    return z;
}

static int by_point(const void *x, const void *y)
{
    uint32_t a = *(const uint32_t *)x, b = *(const uint32_t *)y;
    return a < b ? -1 : a > b;
}

/* The points of an airway in order, to look them up. NULL: no memory. */
static uint32_t *points_of(const sbx_nav_airway *w)
{
    uint32_t *v = malloc((w->n + 1u) * sizeof *v);
    size_t i;
    if (v == NULL)
        return NULL;
    for (i = 0; i < w->n; i++)
        v[i] = w->p[i].pt;
    qsort(v, w->n, sizeof *v, by_point);
    return v;
}

/* A way along an airway from point a to point b: is it shorter than the one there is? The first one of equals. */
static void shorter(size_t a, size_t b, size_t *from, size_t *to)
{
    size_t now = a < b ? b - a : a - b, was = *from < *to ? *to - *from : *from - *to;
    if (was == 0 || now < was || (now == was && (a < *from || (a == *from && b < *to)))) {
        *from = a;
        *to = b;
    }
}

/* Along an airway from where the route is to a fix on it (or to where it meets another airway). 0, or -1: they are not both on it. */
static int along_airway(reader *r, const sbx_nav_airway *w, const char *to)
{
    const sbx_nav *n = r->s->nav;
    const sbx_nav_airway *other = sbx_nav_airway_find(n, to);
    const sbx_nav_pt *from = r->d->n > 0 && fleg_ends_at_fix(&r->d->v[r->d->n - 1u]) ? &r->d->v[r->d->n - 1u].fix : NULL;
    size_t i, a = 0, b = 0, here = w->n, there = w->n; /* the last places on this piece where the route is, and where it goes to */
    uint32_t *cross = NULL;
    if (from == NULL || nav_spend(r->s, 5u * w->n + (other != NULL ? 5u * other->n + 5u * w->n : 0u)))
        return -1;
    if (other != NULL && (cross = points_of(other)) == NULL) {
        r->d->err = 1;
        return -1;
    }
    for (i = 0; i < w->n; i++) {
        const sbx_nav_pt *q = sbx_nav_point(n, w->p[i].pt);
        int is = fms_same_place(q, from);
        int meets = same_word(q->id, to) || (cross != NULL && bsearch(&w->p[i].pt, cross, other->n, sizeof *cross, by_point) != NULL);
        if (meets && here < w->n)
            shorter(here, i, &a, &b);
        if (is && there < w->n)
            shorter(i, there, &a, &b);
        here = w->p[i].end ? w->n : is ? i : here;
        there = w->p[i].end ? w->n : meets ? i : there;
    }
    free(cross);
    if (a == b)
        return -1;
    for (i = a; i != b;) {
        i = b > a ? i + 1u : i - 1u;
        if (add_fix(r, sbx_nav_point(n, w->p[i].pt), w->id) == NULL)
            break;
    }
    return 0;
}

static int try_procedure(reader *r, char *w, int last)
{
    fdraft *d = r->d;
    char *dot = strchr(w, '.'), one[ROUTE_WORD], two[ROUTE_WORD] = "";
    const char *id;
    int i;
    copy_str(one, sizeof one, w);
    if (dot != NULL) {
        one[dot - w] = '\0';
        copy_str(two, sizeof two, dot + 1);
    }
    for (i = 0; i < 2; i++) {
        const char *name = i == 0 ? one : two, *tr = i == 0 ? two : one;
        if (name[0] == '\0')
            continue;
        if (!r->route && d->h.sid[0] == '\0' && !last && (id = froute_find(r->s, d->h.dep, SBX_NP_SID, name)) != NULL &&
            froute_sid(r->s, d, id, tr, d->h.rwy_dep) == 0) {
            r->route = 1;
            if (d->n > 0 && fleg_ends_at_fix(&d->v[d->n - 1u]))
                r->near = d->v[d->n - 1u].fix.pos;
            if (tr[0] != '\0' && d->h.sid_trans[0] == '\0')
                leave_word(r, tr);
            return 1;
        }
        if (!r->route && d->h.sid[0] == '\0' && !last && (id = froute_find(r->s, d->h.dep, SBX_NP_SID, name)) != NULL) {
            char like[8], like_tr[6]; /* it is for another runway */
            if (froute_sid_like(r->s, d, id, tr, d->h.rwy_dep, like, like_tr) == 0 && froute_sid(r->s, d, like, like_tr, d->h.rwy_dep) == 0) {
                r->route = 1;
                copy_str(r->instead, sizeof r->instead, id);
                if (d->n > 0 && fleg_ends_at_fix(&d->v[d->n - 1u]))
                    r->near = d->v[d->n - 1u].fix.pos;
                return 1;
            }
        }
        if ((id = froute_find(r->s, d->h.arr, SBX_NP_STAR, name)) != NULL) {
            int rc = froute_star(r->s, d, id, tr, d->h.rwy_arr);
            if (rc == -2 && (rc = froute_star(r->s, d, id, NULL, d->h.rwy_arr)) == 0)
                leave_word(r, tr);
            if (rc != 0) /* not for that runway: without one */
                rc = froute_star(r->s, d, id, NULL, "");
            if (rc == 0) {
                r->route = 1;
                return 1;
            }
        }
    }
    return 0;
}

/* The departure's transition to this fix, when the filed route has it as its next word. */
static int sid_transition(reader *r, const char *w)
{
    fdraft *d = r->d;
    if (d->h.sid[0] == '\0' || d->h.sid_trans[0] != '\0' || d->n == 0 || d->v[d->n - 1u].sec != FSEC_SID)
        return 0;
    if (sbx_nav_route_find(r->s->nav, d->h.dep, SBX_NP_SID, d->h.sid, SBX_NR_ENROUTE, w) == NULL)
        return 0;
    if (froute_sid(r->s, d, d->h.sid, w, d->h.rwy_dep) != 0)
        return 0;
    if (d->n > 0 && fleg_ends_at_fix(&d->v[d->n - 1u]))
        r->near = d->v[d->n - 1u].fix.pos;
    return 1;
}

static void read_route(reader *r, const char *text)
{
    const sbx_nav *n = r->s->nav;
    char w[ROUTE_WORD], next[ROUTE_WORD];
    const char *p = word_of(text, w, sizeof w), *q;
    int count = 0;
    while (w[0] != '\0' && count++ < 400 && !r->d->err && !nav_spend(r->s, 50)) {
        const sbx_nav_airway *airway;
        sbx_nav_pt pt;
        uint32_t i;
        char *cut = strchr(w, '/');
        q = word_of(p, next, sizeof next);
        if (speed_level(w) || same_word(w, "DCT") || same_word(w, "SID") || same_word(w, "STAR") || w[strspn(w, ".")] == '\0' || w[0] == '(')
            goto on;
        if (cut != NULL && fnav_place(r->s, w, r->near, NULL, &pt, &i) != 0) {
            *cut = '\0';
            if (runway_word(cut + 1)) {
                const char *rw = cut[1] == 'R' ? cut + 3 : cut + 1;
                if (for_landing(r, w))
                    fms_rwy(r->d->h.rwy_arr, rw);
                else
                    fms_rwy(r->d->h.rwy_dep, rw);
            }
        }
        if (r->procs) {
            /* the airports at both ends */
            if (strlen(w) == 4u && (count == 1 || next[0] == '\0' || same_word(w, r->d->h.arr) || (same_word(w, r->d->h.dep) && !r->route))) {
                uint32_t k = fnav_find(r->s, w, r->near, NULL, 1u << SBX_NV_AIRPORT);
                const sbx_nav_pt *f = k != SBX_NAV_NONE ? sbx_nav_point(n, k) : NULL;
                if ((f != NULL && fnav_find(r->s, w, r->near, NULL, 0) == SBX_NAV_NONE) || same_word(w, r->d->h.dep) || same_word(w, r->d->h.arr)) {
                    if (count == 1 && !(next[0] == '\0' && same_word(w, r->d->h.arr))) { /* a route that is only an airport ends there */
                        copy_str(r->d->h.dep, sizeof r->d->h.dep, w);
                        if (f != NULL)
                            r->near = f->pos;
                    } else
                        copy_str(r->d->h.arr, sizeof r->d->h.arr, w);
                    goto on;
                }
            }
            if (sid_transition(r, w) || try_procedure(r, w, 0))
                goto on;
        }
        airway = sbx_nav_airway_find(n, w);
        if (airway != NULL && next[0] != '\0') {
            char *slash = strchr(next, '/');
            if (slash != NULL)
                *slash = '\0';
            if (along_airway(r, airway, next) == 0) {
                if (sbx_nav_airway_find(n, next) == NULL) { /* that word is used up too */
                    p = q;
                    q = word_of(p, next, sizeof next);
                }
                goto on;
            }
        }
        if (airway == NULL) {
            const char *at, *apt = r->route ? r->d->h.arr : r->d->h.dep;
            if (fnav_place(r->s, w, r->near, apt[0] != '\0' ? apt : r->s->f->apt.icao, &pt, &i) == 0) {
                fms_own_place(&pt, w);
                if (sbx_dist_nm(pt.pos, r->near) < 5000.0) {
                    add_fix(r, &pt, "");
                    goto on;
                }
            } else if (r->procs && next[0] == '\0' && r->route && (at = fapp_find(r->s, r->d->h.arr, w)) != NULL && strcmp(at, w) == 0) {
                /* the approach that a plan ended with: its runway */
                const sbx_nav_route *f = sbx_nav_route_find(n, r->d->h.arr, SBX_NP_APPROACH, w, SBX_NR_FINAL, NULL);
                if (f != NULL && f->rwy[0] != '\0')
                    copy_str(r->d->h.rwy_arr, sizeof r->d->h.rwy_arr, f->rwy);
                goto on;
            } else if (r->procs && airport_word(w) && (count == 1 || (next[0] == '\0' && r->d->h.arr[0] == '\0'))) { /* farther away than the data goes */
                if (count == 1)
                    copy_str(r->d->h.dep, sizeof r->d->h.dep, w);
                else
                    copy_str(r->d->h.arr, sizeof r->d->h.arr, w);
                goto on;
            }
        }
        leave_word(r, w);
    on:
        p = q;
        copy_str(w, sizeof w, next);
    }
}

static int no_room(sbx_sim *s, const fdraft *d, fms_answer *a)
{
    return fms_refuse(s, a, "%s", d->err == 2 ? TL(s->cfg.lang, sweatbox_fms_too_long) : TL(s->cfg.lang, sweatbox_fms_no_memory));
}

/* The airport a route ends at, when its last word is one, or its only one: an arrival in front of it is one of that airport. It can be
 * farther away than the data goes: then it is a word like the name of an airport, and nothing else has that name. */
int fms_route_to(sbx_sim *s, sbx_pt near, const char *route, char arr[5])
{
    char w[ROUTE_WORD], next[ROUTE_WORD];
    const char *p = word_of(route, w, sizeof w);
    int count = 0;
    for (; w[0] != '\0' && count < 400; count++) {
        p = word_of(p, next, sizeof next);
        if (next[0] == '\0')
            break;
        copy_str(w, sizeof w, next);
    }
    w[strcspn(w, "/")] = '\0';
    if (!airport_word(w) ||
        (s->nav != NULL && fnav_find(s, w, near, NULL, 1u << SBX_NV_AIRPORT) == SBX_NAV_NONE && fnav_find(s, w, near, NULL, 0) != SBX_NAV_NONE))
        return 0;
    copy_str(arr, 5, w);
    return 1;
}

int fms_route_from(sbx_sim *s, sbx_pt near, const char *route, char dep[5])
{
    char w[ROUTE_WORD], next[ROUTE_WORD];
    const char *p = word_of(route, w, sizeof w);
    (void)word_of(p, next, sizeof next);
    w[strcspn(w, "/")] = '\0';
    if (next[0] == '\0' || !airport_word(w) ||
        (s->nav != NULL && fnav_find(s, w, near, NULL, 1u << SBX_NV_AIRPORT) == SBX_NAV_NONE && fnav_find(s, w, near, NULL, 0) != SBX_NAV_NONE))
        return 0;
    copy_str(dep, 5, w);
    return 1;
}

/* "F350", "A050", "S1130" (tens of metres), as feet */
static double level_ft(const char *w)
{
    double v = 0.0;
    size_t i;
    for (i = 1; w[i] >= '0' && w[i] <= '9'; i++)
        v = v * 10.0 + (w[i] - '0');
    return w[0] == 'F' || w[0] == 'A' ? v * 100.0 : floor(v * 10.0 / 0.3048 / 500.0 + 0.5) * 500.0;
}

const char *fms_route_level(const char *p, char fix[12], double *kt, double *ft)
{
    char w[ROUTE_WORD];
    for (p = word_of(p, w, sizeof w); w[0] != '\0'; p = word_of(p, w, sizeof w)) {
        char *cut = strchr(w, '/'), *g = cut != NULL ? cut + 1 : w;
        size_t k = g[0] == 'N' || g[0] == 'K' ? 5u : g[0] == 'M' && strlen(g) >= 8u ? 4u : 0u;
        double v = 0.0;
        size_t i;
        if (!speed_level(g) || same_word(g, "VFR") || same_word(g, "IFR"))
            continue;
        if (cut != NULL)
            *cut = '\0';
        copy_str(fix, 12, cut != NULL ? w : "");
        for (i = 1; i < k; i++)
            v = v * 10.0 + (g[i] - '0');
        *kt = k == 0 ? -1.0 : g[0] == 'N' ? v : g[0] == 'K' ? v / 1.852 : v * 5.75; /* of M0.82, high up */
        *ft = level_ft(g + k);
        return p;
    }
    return NULL;
}

int fms_route_says(const sbx_sim *s, const char *route)
{
    char w[ROUTE_WORD];
    const char *p = word_of(route, w, sizeof w);
    int count = 0;
    for (; w[0] != '\0' && count++ < 400; p = word_of(p, w, sizeof w))
        if (!speed_level(w) && !same_word(w, "DCT") && !same_word(w, s->f->apt.icao) && w[strspn(w, ".")] != '\0')
            return 1;
    return 0;
}

/* The plan that a route means; NULL: a->err says why there is none. */
static fplan *plan_of(sbx_sim *s, const ac *c, const char *route, const char *dep, const char *arr, fms_answer *a)
{
    text_lang l = s->cfg.lang;
    reader r;
    fdraft d;
    fplan *p;
    char had[4];
    fdraft_init(&d, NULL);
    d.h.var = (float)fms_var(s);
    if (dep != NULL && strlen(dep) < sizeof d.h.dep)
        copy_upper(d.h.dep, sizeof d.h.dep, dep);
    if (arr != NULL && strlen(arr) < sizeof d.h.arr)
        copy_upper(d.h.arr, sizeof d.h.arr, arr);
    if (d.h.arr[0] == '\0')
        (void)fms_route_to(s, c->pub.pos, route, d.h.arr);
    if (c->pub.on_ground && c->pub.runway[0] != '\0')
        fms_rwy(d.h.rwy_dep, c->pub.runway);
    else if (c->plan != NULL && (c->pub.on_ground || strcmp(c->plan->dep, d.h.dep) == 0)) /* in the air: its departure stays the one from there */
        copy_str(d.h.rwy_dep, sizeof d.h.rwy_dep, c->plan->rwy_dep);
    if (c->plan != NULL && c->plan->arr[0] != '\0' && strcmp(c->plan->arr, d.h.arr) == 0 && !fms_elsewhere(s, c, c->plan))
        copy_str(d.h.rwy_arr, sizeof d.h.rwy_arr, c->plan->rwy_arr);
    copy_str(had, sizeof had, d.h.rwy_arr);
    memset(&r, 0, sizeof r);
    r.s = s;
    r.d = &d;
    r.near = c->pub.pos;
    r.procs = 1;
    read_route(&r, route);
    copy_str(a->rwy, sizeof a->rwy, strcmp(d.h.rwy_arr, had) != 0 ? d.h.rwy_arr : "");
    if (!d.err && (d.n > 0 || r.left[0] == '\0')) /* without a word: straight to an airport that is known */
        fdest_complete(s, c, &d, a);
    if (!d.err && d.n == 0 && r.left[0] == '\0' && (!c->pub.on_ground || fms_not_here(s, &d.h)) && d.h.there.kind != 0) { /* to an airport that is worked */
        fleg *z = fdraft_add(&d, 0);
        if (z != NULL)
            *z = fleg_to(&d.h.there, SBX_PT_DF, FSEC_ENROUTE, "");
    }
    if (d.err || d.n == 0) {
        int err = d.err;
        if (!err && r.left[0] == '\0' && fms_elsewhere(s, c, &d.h)) /* there is only the airport, and the data does not have that one */
            leave_word(&r, d.h.arr);
        fdraft_free(&d);
        d.err = err;
        (void)(err ? no_room(s, &d, a) : r.left[0] != '\0' ? fms_refuse(s, a, TL(l, sweatbox_fms_nothing_known), r.left)
                                                           : fms_refuse(s, a, "%s", TL(l, sweatbox_fms_empty_route)));
        return NULL;
    }
    if (r.instead[0] != '\0')
        fms_note(a, TL(l, sweatbox_fms_sid_instead), r.instead, d.h.rwy_dep, d.h.sid);
    p = fdraft_plan(s, &d);
    if (p == NULL) {
        (void)no_room(s, &d, a);
        return NULL;
    }
    copy_str(a->left, sizeof a->left, r.left);
    if (r.left[0] != '\0')
        fms_note(a, TL(l, sweatbox_fms_left_out), r.left);
    return p;
}

/* The leg of p with which it goes on as now: the one to the fix that it flies to. -1: that is not in it, or is there behind something
 * that was not in front of it before: then that comes first. */
static int goes_on(const ac *c, const fplan *p)
{
    const fplan *old = c->plan;
    const fleg *l;
    size_t i, at = c->fms.leg > 0 ? (size_t)c->fms.leg : 0;
    if (c->nav != NAV_FMS || c->fms.join || c->fms.around || old == NULL || at >= old->n)
        return -1;
    l = &old->v[at];
    if (!fleg_ends_at_fix(l) || fleg_is_hold(l) || sbx_dist_nm(c->pub.pos, l->fix.pos) < 1.0) /* as good as there */
        return -1;
    for (i = 0; i < p->n && i < p->app_at; i++) {
        const fleg *q = &p->v[i];
        if (!fleg_ends_at_fix(q) || fleg_is_hold(q) || sbx_dist_nm(q->fix.pos, l->fix.pos) > 0.05)
            continue;
        if (i == 0 || (at > 0 && fleg_ends_at_fix(&p->v[i - 1u]) && fleg_ends_at_fix(&old->v[at - 1u]) &&
                       sbx_dist_nm(p->v[i - 1u].fix.pos, old->v[at - 1u].fix.pos) < 0.05))
            return (int)i;
        return -1;
    }
    return -1;
}

/* Has it flown past the fix of that leg on the plan that it has? */
static int is_past(const ac *c, const fleg *l)
{
    const fplan *old = c->plan;
    size_t i;
    for (i = 0; old != NULL && i < old->n && (int)i < c->fms.leg; i++)
        if (fleg_ends_at_fix(&old->v[i]) && sbx_dist_nm(old->v[i].fix.pos, l->fix.pos) < 0.05)
            return 1;
    return 0;
}

/* When it is past every fix that is left on the way to the session's airport, and no arrival ends there, the airport itself is next:
 * it does not turn back. Takes p. */
static fplan *past_all(sbx_sim *s, const ac *c, fplan *p)
{
    fdraft d;
    fplan *q;
    fleg *z;
    size_t i;
    if (c->nav != NAV_FMS || fms_elsewhere(s, c, p) || p->arr[0] == '\0' || p->star[0] != '\0' || p->app_at < p->n || p->there.kind == 0)
        return p;
    for (i = 0; i < p->n; i++)
        if (!fleg_ends_at_fix(&p->v[i]) || !is_past(c, &p->v[i]))
            return p;
    fdraft_init(&d, p);
    z = fdraft_add(&d, d.n);
    if (z != NULL)
        *z = fleg_to(&d.h.there, SBX_PT_DF, FSEC_ENROUTE, "");
    q = fdraft_plan(s, &d);
    if (q == NULL) {
        fdraft_free(&d);
        return p;
    }
    fplan_drop(p);
    return q;
}

/* From where it is along a plan that it did not have: ahead of it. amended: that is what it has filed now, no route that it was told. */
static void onto_plan(sbx_sim *s, ac *c, fplan *p, int amended, fms_answer *a)
{
    fjoin j;
    double top = c->fms.top;
    int filed = c->fms.filed != FFILED_NO, stays, on = amended ? goes_on(c, p) : -1;
    if (c->nav == NAV_FMS && (c->fms.vnav == VNAV_GLIDE || (c->fms.vnav == VNAV_VIA && c->hold_alt < c->pub.alt_ft)))
        c->hold_alt = fms_settled(c); /* the procedure that led it down is gone */
    memset(&c->fms, 0, sizeof c->fms);
    c->fms.top = top;
    if (on >= 0 || fms_choose(s, c, p, 0, 0, &j, &stays) != 0) {
        j.leg = on >= 0 ? on : 0;
        j.how = fleg_ends_at_fix(&p->v[j.leg]) ? FHOW_DIRECT : FHOW_PLAN;
        j.crs = 0.0;
    }
    if (fleg_ends_at_fix(&p->v[j.leg])) {
        char z[16];
        fleg_name(&p->v[j.leg], z, sizeof z);
        copy_str(a->joins, sizeof a->joins, z);
    }
    fms_take(s, c, p, j.leg, j.how, j.crs, 1);
    if (filed)
        fms_filed(s, c);
}

int fms_route(sbx_sim *s, ac *c, const char *route, const char *dep, const char *arr, fms_answer *a)
{
    fplan *p;
    int filed = c->fms.filed;
    a->left[0] = '\0';
    if (fms_has_data(s, a) != 0)
        return -1;
    if (!c->pub.on_ground && fms_flying(s, c, a) != 0)
        return -1;
    p = plan_of(s, c, route, dep, arr, a);
    if (p == NULL)
        return -1;
    if (c->pub.on_ground) {
        memset(&c->fms, 0, sizeof c->fms);
        c->fms.filed = filed;
        fms_take(s, c, p, 0, FHOW_PLAN, 0.0, 0);
        fms_chosen(s, c, a->rwy);
        return 0;
    }
    onto_plan(s, c, p, 0, a);
    return 0;
}

void fms_destination(ac *c)
{
    if (c->plan == NULL || c->plan->arr[0] == '\0' || strcmp(c->pub.arr, c->plan->arr) == 0)
        return;
    copy_str(c->pub.arr, sizeof c->pub.arr, c->plan->arr);
    c->pub.plan_rev++;
}

/* It has another way to the same airport now. The approach that it was told to expect, or is cleared for, comes behind that one too,
 * unless the new way is for another runway. */
static void expects_still(sbx_sim *s, ac *c, const char *app, const char *arr, const char *runway, int cleared)
{
    const fmsstate was = c->fms;
    const fplan *p = c->plan;
    fms_answer b;
    if (app[0] == '\0' || p == NULL || p->app[0] != '\0' || strcmp(p->arr, arr) != 0 || (p->rwy_arr[0] != '\0' && strcmp(p->rwy_arr, runway) != 0))
        return;
    b.err[0] = b.note[0] = b.joins[0] = '\0';
    if (fapp_load(s, c, app, NULL, c->nav == NAV_FMS ? cleared : 0, arr, &b) == 0 && c->nav != NAV_FMS)
        c->fms = was; /* it flies as it was told: only its plan is longer */
}

/* fms_file, but for the approach. */
static int file_route(sbx_sim *s, ac *c, const char *route, const char *dep, const char *arr, fms_answer *a)
{
    fplan *p;
    const fplan *old = c->plan;
    int stays, circling = c->nav == NAV_LEG || c->nav == NAV_PATH || c->nav == NAV_SPOT || c->nav == NAV_LIFT;
    size_t i, leg = c->fms.leg > 0 ? (size_t)c->fms.leg : 0;
    if (fms_has_data(s, a) != 0)
        return -1;
    if (c->pub.on_ground)
        return fms_route(s, c, route, dep, arr, a) != 0 ? -1 : 1;
    p = plan_of(s, c, route, dep, arr, a);
    if (p == NULL)
        return -1;
    stays = circling || c->man != MAN_NONE || c->fms.join || c->nav == NAV_DIRECT || (c->nav == NAV_HEADING && c->told_hdg);
    if (!stays && c->nav == NAV_FMS && old != NULL && leg < old->n && /* "expect vectors" is published, not told: the route is what it waits for */
        ((fms_told_leg(c) && !(fleg_open(&old->v[leg]) && old->v[leg].via[0] != '\0')) || c->fms.around || (c->fms.cleared == 1 && leg >= old->app_at && strcmp(p->arr, old->arr) == 0)))
        stays = 1;
    if (!stays) {
        onto_plan(s, c, past_all(s, c, p), 1, a);
        return 1;
    }
    if (old != NULL && old->n > 0 && leg < old->n && strcmp(p->arr, old->arr) == 0 && p->app[0] == '\0' &&
        (leg >= old->app_at || c->fms.cleared || c->fms.join)) {
        /* on its approach, or near: that belongs to the new plan too */
        fdraft d;
        fplan *q;
        size_t from = old->app_at < old->n && leg >= old->app_at ? old->app_at : leg, at;
        fdraft_init(&d, p);
        if (!d.err && d.n > 0)
            d.v[d.n - 1u].gap = FGAP_UNKNOWN;
        at = d.n;
        for (i = from; i < old->n; i++) {
            fleg *z = fdraft_add(&d, d.n);
            if (z != NULL)
                *z = old->v[i];
        }
        copy_str(d.h.app, sizeof d.h.app, old->app);
        copy_str(d.h.app_trans, sizeof d.h.app_trans, old->app_trans);
        copy_str(d.h.rwy_arr, sizeof d.h.rwy_arr, old->rwy_arr);
        d.h.app_type = old->app_type;
        d.h.rwy = old->rwy;
        q = fdraft_plan(s, &d);
        fplan_drop(p);
        if (q == NULL)
            return no_room(s, &d, a);
        fms_take(s, c, q, (int)(at + leg - from), -1, 0.0, 0);
        c->fms.spd_leg = 0;
        return 0;
    }
    if (c->nav == NAV_FMS && old != NULL && leg < old->n) {
        /* the leg it was told stays, and the new plan is behind it, from what is ahead of there */
        fdraft d;
        fplan *q;
        fleg *z;
        fjoin j;
        size_t at = 0;
        char old_arr[5];
        sbx_pt pos = c->pub.pos;
        double hdg = air_way(c);
        copy_str(old_arr, sizeof old_arr, old->arr);
        if (fleg_ends_at_fix(&old->v[leg])) { /* from there, as it arrives there */
            pos = old->v[leg].fix.pos;
            if (c->fms.way.n > 0)
                hdg = fway_end(&c->fms.way, NULL).h;
            else if (sbx_dist_nm(c->pub.pos, pos) > 0.05)
                hdg = sbx_bearing(c->pub.pos, pos);
        }
        if (fms_ahead_of(p, 0, pos, hdg, fms_cond(c, air_tas(c)).r, 0, &j) == 0)
            at = (size_t)j.leg;
        fdraft_init(&d, p);
        z = fdraft_add(&d, at);
        if (z != NULL) {
            *z = old->v[leg];
            z->sec = FSEC_ENROUTE;
            if (z->gap == FGAP_UNKNOWN)
                z->gap = FGAP_NONE;
        }
        q = fdraft_plan(s, &d);
        fplan_drop(p);
        if (q == NULL)
            return no_room(s, &d, a);
        if (strcmp(old_arr, q->arr) != 0) /* cleared for an approach of the other airport */
            fms_uncleared(c);
        fms_take(s, c, q, (int)at, -1, 0.0, 0);
        c->fms.around = c->fms.spd_leg = 0;
        return 0;
    }
    {
        /* what counts for legs of the old one is over; its altitude and its speed stay */
        int rate_how = c->fms.alt_how;
        double rate = c->fms.rate, mach = c->fms.mach;
        memset(&c->fms, 0, sizeof c->fms);
        c->fms.alt_how = rate_how;
        c->fms.rate = rate;
        c->fms.mach = mach;
        fms_take(s, c, p, 0, FHOW_PLAN, 0.0, 0);
        fms_abeam(c);
    }
    return 0;
}

int fms_file(sbx_sim *s, ac *c, const char *route, const char *dep, const char *arr, fms_answer *a)
{
    char app[8] = "", to[5] = "", runway[4] = "";
    int cleared = c->fms.cleared, rc;
    if (c->plan != NULL && !c->pub.on_ground) {
        copy_str(app, sizeof app, c->plan->app);
        copy_str(to, sizeof to, c->plan->arr);
        copy_str(runway, sizeof runway, c->plan->rwy_arr);
    }
    rc = file_route(s, c, route, dep, arr, a);
    if (rc >= 0)
        expects_still(s, c, app, to, runway, cleared);
    return rc;
}

/* `then` with an airport at the end: that is its destination, and nothing of the old way behind leg `at` is flown. */
static int then_to(sbx_sim *s, ac *c, size_t at, const char *route, const char *to, fms_answer *a)
{
    text_lang l = s->cfg.lang;
    const fplan *was = c->plan;
    reader r;
    fdraft d;
    fplan *p;
    size_t i, end, app;
    int filed = c->fms.filed, same = strcmp(was->arr, to) == 0, home;
    fdraft_init(&d, was);
    fdraft_cut(&d, at + 1u, d.n);
    if (!same)
        for (i = 0; !d.err && i < d.n; i++) /* only a way now */
            if (d.v[i].sec == FSEC_STAR)
                d.v[i].sec = FSEC_ENROUTE;
    fdest_goes_to(s, &d, to);
    if (same && !d.err && d.v[at].sec == FSEC_STAR) {
        copy_str(d.h.star, sizeof d.h.star, was->star);
        copy_str(d.h.star_trans, sizeof d.h.star_trans, was->star_trans);
    }
    home = !fms_elsewhere(s, c, &d.h);
    app = same && home && was->app_at < was->n && was->app_at > at ? was->app_at : was->n;
    if (app < was->n)
        copy_str(d.h.rwy_arr, sizeof d.h.rwy_arr, was->rwy_arr);
    memset(&r, 0, sizeof r);
    r.s = s;
    r.d = &d;
    r.procs = r.route = 1;
    if (!d.err) {
        d.v[at].gap = 0;
        r.near = d.v[at].fix.pos;
        read_route(&r, route);
    }
    if (!d.err && d.n == at + 1u && r.left[0] != '\0') {
        fdraft_free(&d);
        return fms_refuse(s, a, TL(l, sweatbox_fms_nothing_known), r.left);
    }
    if (home && !d.err && d.n == at + 1u && !fms_same_place(&d.v[at].fix, &d.h.there)) { /* from there straight to it */
        fleg *z = fdraft_add(&d, d.n);
        if (z != NULL)
            *z = fleg_to(&d.h.there, SBX_PT_TF, FSEC_ENROUTE, "");
    }
    end = d.n;
    if (home && app < was->n)
        fdest_keep_approach(&d, was);
    fdest_complete(s, c, &d, a);
    p = fdraft_plan(s, &d);
    if (p == NULL)
        return no_room(s, &d, a);
    if (r.left[0] != '\0')
        fms_note(a, TL(l, sweatbox_fms_left_out), r.left);
    fms_uncleared(c);
    fms_take(s, c, p, c->fms.leg, -1, 0.0, 0);
    c->fms.put = (int)end;
    if (filed != FFILED_NO && c->nav == NAV_FMS)
        fms_filed(s, c);
    return 0;
}

int fms_then(sbx_sim *s, ac *c, const char *after, const char *route, fms_answer *a)
{
    text_lang l = s->cfg.lang;
    reader r;
    fdraft d, piece;
    fplan *p;
    size_t at, i, rest;
    int k = -1, leg = c->fms.leg, gap, back = 0, chosen = c->fms.chosen;
    char to[5];
    if (fms_has_plan(s, c, a) != 0 || fms_has_data(s, a) != 0)
        return -1;
    if (after != NULL && after[0] != '\0') {
        k = fms_find(c, after);
        if (k < leg)
            return fms_refuse(s, a, TL(l, sweatbox_fms_not_in_plan), after);
        if (k + 1 != c->fms.put)
            chosen = 0;
    } else {
        k = c->fms.put > leg ? c->fms.put - 1 : leg;
        if (c->fms.put <= leg)
            chosen = 0;
    }
    if ((size_t)k >= c->plan->n || !fleg_ends_at_fix(&c->plan->v[k]))
        return fms_refuse(s, a, "%s", TL(l, sweatbox_fms_after_what));
    at = (size_t)k;
    if (fms_route_to(s, c->plan->v[at].fix.pos, route, to) &&
        (sbxt_ieq(slice_cstr(to), s->f->apt.icao) || strcmp(to, c->plan->arr) == 0 ||
         fnav_find(s, to, c->plan->v[at].fix.pos, NULL, 1u << SBX_NV_AIRPORT) != SBX_NAV_NONE)) {
        p = c->plan;
        if (strcmp(to, p->arr) == 0 && !fms_elsewhere(s, c, p) && p->app[0] != '\0' && !c->fms.around) { /* its approach is the way there */
            char name[24];
            size_t n = strlen(to);
            if (c->fms.cleared == 1) {
                sbx_app_words(name, sizeof name, p->app_type, p->app, p->rwy_arr);
                return fms_refuse(s, a, TL(l, sweatbox_navcmd_return_cleared), name);
            }
            if (at >= p->app_at && sbxt_ieq(slice_cstr(route), to) && route[n] == '\0')
                return 0;
        }
        return then_to(s, c, at, route, to, a);
    }
    fdraft_init(&piece, NULL);
    piece.h = c->plan[0];
    piece.h.v = NULL;
    piece.h.n = 0;
    memset(&r, 0, sizeof r);
    r.s = s;
    r.d = &piece;
    if (fdraft_add(&piece, 0) != NULL) /* it goes on from there */
        piece.v[0] = c->plan->v[at];
    if (!piece.err) {
        piece.v[0].gap = 0;
        r.near = piece.v[0].fix.pos;
        read_route(&r, route);
    }
    if (piece.err || piece.n < 2u) {
        int err = piece.err;
        fdraft_free(&piece);
        piece.err = err;
        return err ? no_room(s, &piece, a) : r.left[0] != '\0' ? fms_refuse(s, a, TL(l, sweatbox_fms_nothing_known), r.left)
                                                               : fms_refuse(s, a, "%s", TL(l, sweatbox_fms_empty_route));
    }
    fdraft_init(&d, c->plan);
    if (chosen > 0 && c->fms.put_n > 0 && !d.err) { /* nobody had said how it goes on from there: once more, from the end of this piece */
        size_t n = (size_t)c->fms.put_n, begins = at + 1u - n, from = (size_t)chosen - 1u, first = 0;
        const fleg *last;
        int join = -1;
        for (i = 0; i + 1u < n; i++) { /* with the places it had before */
            fleg *z = fdraft_add(&piece, i);
            if (z != NULL)
                *z = d.v[begins + i];
        }
        fdraft_cut(&d, begins, at + 1u);
        if (!piece.err) {
            last = &piece.v[piece.n - 1u];
            fms_put_in(s, c, &d, from, &piece, FDCT_ON,
                       piece.n > 1u && fleg_ends_at_fix(last - 1) && fleg_ends_at_fix(last) ? sbx_bearing(last[-1].fix.pos, last->fix.pos) : air_way(c), &first, &join);
        } else
            d.err = piece.err;
        n = piece.n;
        fdraft_free(&piece);
        p = fdraft_plan(s, &d);
        if (p == NULL)
            return no_room(s, &d, a);
        if (r.left[0] != '\0')
            fms_note(a, TL(l, sweatbox_fms_left_out), r.left);
        fms_take(s, c, p, leg >= (int)begins ? leg - (int)begins + (int)first : leg, -1, 0.0, 0);
        if (join >= 0) {
            char z[16];
            fleg_name(&p->v[join], z, sizeof z);
            copy_str(a->joins, sizeof a->joins, z);
        }
        if (join >= 0 && (size_t)join < first + n) /* it ends in the plan: that was said */
            c->fms.put = join + 1;
        else {
            c->fms.put = (int)(first + n);
            c->fms.put_n = (int)n;
            c->fms.chosen = (int)from + 1;
        }
        return 0;
    }
    gap = d.err ? 0 : d.v[at].gap;
    rest = at + 1u;
    for (i = rest; !d.err && i < d.n; i++) /* it leads back into the plan */
        if (fleg_ends_at_fix(&d.v[i]) && d.v[i].sec != FSEC_MISSED && fms_same_place(&d.v[i].fix, &piece.v[piece.n - 1u].fix)) {
            piece.n--; /* the plan has that one with its limits */
            back = 1;
            d.v[i].d.term = SBX_PT_TF;
            gap = 0;
            fdraft_cut(&d, rest, i);
            break;
        }
    if (!d.err)
        d.v[at].gap = 0;
    for (i = 1; i < piece.n; i++) {
        fleg *z = fdraft_add(&d, at + i);
        if (z == NULL)
            break;
        *z = piece.v[i];
        if (i + 1u == piece.n)
            z->gap = (unsigned char)gap;
    }
    if (!d.err && !gap && at + piece.n < d.n && d.v[at + piece.n].d.term == SBX_PT_IF)
        d.v[at + piece.n].d.term = SBX_PT_TF;
    k = (int)(at + piece.n) + back; /* the next `then` goes on behind its last fix */
    fdraft_free(&piece);
    p = fdraft_plan(s, &d);
    if (p == NULL)
        return no_room(s, &d, a);
    if (r.left[0] != '\0')
        fms_note(a, TL(l, sweatbox_fms_left_out), r.left);
    fms_take(s, c, p, leg, -1, 0.0, 0);
    c->fms.put = k;
    return 0;
}

size_t fms_route_text(const fplan *p, size_t from, char *out, size_t cap)
{
    size_t i, n = 0;
    int sec = -1;
    char z[24];
    out[0] = '\0';
    for (i = from; i < p->n && n + 24u < cap; i++) {
        const fleg *l = &p->v[i];
        z[0] = '\0';
        if (l->sec == FSEC_MISSED)
            break;
        if (l->sec != FSEC_ENROUTE) {
            if (l->sec == sec)
                continue;
            sec = l->sec;
            if (sec == FSEC_SID)
                text_snprintf(z, sizeof z, "%s%s%s", p->sid, p->sid_trans[0] != '\0' ? "." : "", p->sid_trans);
            else if (sec == FSEC_STAR)
                text_snprintf(z, sizeof z, "%s%s%s", p->star_trans, p->star_trans[0] != '\0' ? "." : "", p->star);
            else
                copy_str(z, sizeof z, p->app);
        } else {
            sec = -1;
            fleg_name(l, z, sizeof z);
            if (l->fix.id[0] != '\0' && (l->d.term == SBX_PT_FM || fleg_is_hold(l))) { /* a radial until told, a hold; its fix once */
                const char *id = i > from && fleg_ends_at_fix(l - 1) && fms_same_place(&p->v[i - 1u].fix, &l->fix) ? "" : l->fix.id;
                if (l->d.term == SBX_PT_FM)
                    text_snprintf(z, sizeof z, "%s%sR%03.0f", id, id[0] != '\0' ? " " : "", (double)l->d.course);
                else
                    text_snprintf(z, sizeof z, "%s%s(HOLD)", id, id[0] != '\0' ? " " : "");
            }
            if (l->via[0] != '\0') { /* the airway once, and the fix where it is left */
                char fix[12];
                if (i + 1u < p->n && p->v[i + 1u].sec == FSEC_ENROUTE && strcmp(p->v[i + 1u].via, l->via) == 0)
                    continue;
                copy_str(fix, sizeof fix, z);
                text_snprintf(z, sizeof z, "%s %s", l->via, fix);
            }
        }
        n += (size_t)text_snprintf(out + n, cap - n, "%s%s", n > 0 ? " " : "", z);
    }
    return n;
}

/* ---- another departure, arrival, runway ------------------------------------------------------- */

/* The leg of the new plan that is the one it flies: the same way to the same place. -1: gone. */
static int same_leg(const ac *c, const fdraft *d)
{
    const fleg *l;
    size_t i;
    if (c->plan == NULL || (size_t)c->fms.leg >= c->plan->n)
        return -1;
    l = &c->plan->v[c->fms.leg];
    for (i = 0; i < d->n; i++)
        if (d->v[i].d.term == l->d.term && d->v[i].sec == l->sec && fabsf(d->v[i].crs_true - l->crs_true) < 3.0f &&
            ((d->v[i].fix.kind == 0 && l->fix.kind == 0) || fms_same_place(&d->v[i].fix, &l->fix)))
            return (int)i;
    for (i = 0; i < d->n; i++)
        if (fleg_ends_at_fix(&d->v[i]) && fleg_ends_at_fix(l) && fms_same_place(&d->v[i].fix, &l->fix))
            return (int)i;
    return -1;
}

static void split_name(const char *name, const char **trans, char *one, char *two)
{
    char *dot;
    copy_upper(one, ROUTE_WORD, name);
    dot = strchr(one, '.');
    if (dot != NULL) {
        *dot = '\0';
        copy_str(two, ROUTE_WORD, dot + 1);
        *trans = two;
    }
}

/* A draft of its plan, or the beginning of one. */
static void draft_of(sbx_sim *s, const ac *c, fdraft *d)
{
    fdraft_init(d, c->plan);
    if (c->plan != NULL)
        return;
    d->h.var = (float)fms_var(s);
    if (strlen(c->pub.dep) < sizeof d->h.dep)
        copy_upper(d->h.dep, sizeof d->h.dep, c->pub.dep);
    if (strlen(c->pub.arr) < sizeof d->h.arr)
        copy_upper(d->h.arr, sizeof d->h.arr, c->pub.arr);
    if (d->h.dep[0] == '\0' && c->pub.on_ground && strlen(s->f->apt.icao) < sizeof d->h.dep)
        copy_upper(d->h.dep, sizeof d->h.dep, s->f->apt.icao);
    if (d->h.arr[0] == '\0' && !c->pub.on_ground && strlen(s->f->apt.icao) < sizeof d->h.arr)
        copy_upper(d->h.arr, sizeof d->h.arr, s->f->apt.icao);
}

/* A procedure is put in where it is, and begins with leg i: that one, or the next when it is on its fix, or has just passed it and
 * flies the way that the next one goes. Nobody named that fix to send it there, so there is no circle back to it. */
static int begins_with(const ac *c, const fplan *p, int i)
{
    const fleg *l = &p->v[i];
    double b, crs;
    sbx_pt on;
    int k = fms_beyond(c, p, i);
    if (k > i || (size_t)i + 1u >= p->n || l->gap || !fleg_ends_at_fix(l) || fleg_is_hold(l) || fpath_line(p, (size_t)i + 1u, &on, &crs) != 0)
        return k;
    b = sbx_bearing(c->pub.pos, l->fix.pos);
    return sbx_dist_ft(c->pub.pos, l->fix.pos) < 1.5 * fms_cond(c, air_tas(c)).r && fabs(sbx_angle(air_way(c), b)) > 90.0 &&
                   fabs(sbx_angle(air_way(c), crs)) < 90.0
               ? i + 1
               : i;
}

/* Takes the changed draft: it goes on with the leg it flies if that is still there. */
static int take_draft(sbx_sim *s, ac *c, fdraft *d, int else_leg, fms_answer *a)
{
    int leg = same_leg(c, d), on = c->nav == NAV_FMS, how = -1;
    fplan *p;
    if (c->pub.on_ground)
        leg = 0;
    else if (leg < 0) {
        leg = else_leg;
        how = FHOW_DIRECT;
    }
    p = fdraft_plan(s, d);
    if (p == NULL)
        return no_room(s, d, a);
    if (how == FHOW_DIRECT && leg < (int)p->n && begins_with(c, p, leg) > leg) {
        leg++;
        how = FHOW_PLAN;
    }
    fms_take(s, c, p, leg, how, c->fms.crs, on);
    return 0;
}

/* It is on its way there, or will be: nobody has cleared it for anything yet. */
static int comes_there(const ac *c)
{
    return c->plan != NULL && !c->fms.around && c->fms.cleared != 1 &&
           (c->pub.on_ground || c->nav == NAV_FMS || c->nav == NAV_HEADING || c->nav == NAV_DIRECT);
}

void fms_waits_there(sbx_sim *s, ac *c)
{
    const fplan *p = c->plan;
    size_t leg = c->fms.leg > 0 ? (size_t)c->fms.leg : 0;
    int filed = c->fms.filed;
    fdraft d;
    fplan *q;
    if (!comes_there(c) || p->app_at >= p->n || (!c->pub.on_ground && leg >= p->app_at)) /* on its approach it goes on */
        return;
    fdraft_init(&d, p);
    if (p->app_at == 0) { /* the approach is all there is: to the airport first */
        fleg *z = fdraft_add(&d, 0);
        if (z != NULL)
            *z = fleg_to(&d.h.there, SBX_PT_DF, FSEC_ENROUTE, "");
    }
    if (!d.err)
        d.v[p->app_at > 0 ? p->app_at - 1u : 0].gap = FGAP_UNKNOWN;
    q = fdraft_plan(s, &d);
    if (q == NULL)
        return; /* no memory: it lands by itself */
    fms_uncleared(c);
    fms_take(s, c, q, (int)leg, -1, 0.0, 0);
    if (filed != FFILED_NO && c->nav == NAV_FMS)
        fms_filed(s, c);
}

void fms_by_itself(sbx_sim *s, ac *c)
{
    fms_answer a;
    fdraft d;
    size_t i;
    int waits = c->fms.loose; /* in the hold at the end of its way: nobody said that one */
    if (!comes_there(c))
        return;
    memset(&a, 0, sizeof a);
    draft_of(s, c, &d);
    i = c->plan->app_at;
    if (!d.err && i > 0 && i < d.n && !fdest_is_airport(&d.h, &d.v[i - 1u]))
        d.v[i - 1u].gap = FGAP_NONE; /* the one that it expects */
    else
        fdest_complete(s, c, &d, &a);
    for (i = 0; i + 1u < d.n && d.v[i].sec != FSEC_APPROACH; i++) {
    }
    if (d.err || d.n == 0) {
        fdraft_free(&d);
        return;
    }
    if (take_draft(s, c, &d, (int)i, &a) != 0 || c->nav != NAV_FMS)
        return;
    if (waits && fleg_is_hold(&c->plan->v[c->fms.leg]) && c->fms.hold_out == 0)
        c->fms.hold_out = 1;
    fms_down_in_time(s, c);
}

int fms_sid(sbx_sim *s, ac *c, const char *name, const char *trans, const char *runway, fms_answer *a)
{
    text_lang l = s->cfg.lang;
    char one[ROUTE_WORD], two[ROUTE_WORD], rw[4];
    const char *id;
    fdraft d;
    if (fms_has_data(s, a) != 0)
        return -1;
    split_name(name, &trans, one, two);
    draft_of(s, c, &d);
    fms_rwy(rw, runway);
    if (rw[0] == '\0')
        fms_rwy(rw, c->pub.on_ground && c->pub.runway[0] != '\0' ? c->pub.runway : d.h.rwy_dep);
    id = froute_find(s, d.h.dep, SBX_NP_SID, one);
    if (id == NULL) {
        fdraft_free(&d);
        return fms_refuse(s, a, TL(l, sweatbox_fms_no_sid), d.h.dep, one);
    }
    if (trans != NULL && trans[0] != '\0' && sbx_nav_route_find(s->nav, d.h.dep, SBX_NP_SID, id, SBX_NR_ENROUTE, trans) == NULL) {
        fdraft_free(&d);
        return fms_refuse(s, a, TL(l, sweatbox_fms_no_transition), id, trans);
    }
    if (froute_sid(s, &d, id, trans, rw) != 0) {
        fdraft_free(&d);
        return fms_refuse(s, a, TL(l, sweatbox_fms_not_for_runway), id, rw);
    }
    if (strcmp(id, one) != 0)
        fms_note(a, TL(l, sweatbox_fms_other_issue), id, one);
    return take_draft(s, c, &d, 0, a);
}

/* An arrival has ways to some runways, and none to this one: what is common to all of them is flown. */
static void ends_early(sbx_sim *s, const fdraft *d, fms_answer *a)
{
    const sbx_nav_route *r;
    size_t i, k = sbx_nav_procedure(s->nav, d->h.arr, SBX_NP_STAR, d->h.star, &r);
    int some = 0;
    if (d->h.rwy_arr[0] == '\0')
        return;
    for (i = 0; i < k; i++)
        if (r[i].part == SBX_NR_RUNWAY) {
            if (r[i].trans[0] == '\0' || sbx_nav_serves(r[i].trans, d->h.rwy_arr))
                return;
            some = 1;
        }
    if (some)
        fms_note(a, TL(s->cfg.lang, sweatbox_fms_star_ends_early), d->h.star, d->h.rwy_arr);
}

int fms_star(sbx_sim *s, ac *c, const char *name, const char *trans, const char *runway, fms_answer *a)
{
    text_lang l = s->cfg.lang;
    char one[ROUTE_WORD], two[ROUTE_WORD], rw[4], said[4];
    const char *id;
    fdraft d;
    fplan *p;
    int i, rc, leg, chosen = c->pub.on_ground && c->chose[0] != '\0' && c->plan != NULL && strcmp(c->plan->app, c->chose) == 0;
    size_t k, first;
    if (fms_has_data(s, a) != 0 || (!c->pub.on_ground && fms_flying(s, c, a) != 0))
        return -1;
    split_name(name, &trans, one, two);
    draft_of(s, c, &d);
    fms_rwy(rw, runway);
    copy_str(said, sizeof said, rw);
    if (rw[0] == '\0' && fms_elsewhere(s, c, &d.h) && !chosen)
        d.h.rwy_arr[0] = '\0'; /* it chose that one itself, and does so again */
    if (rw[0] == '\0')
        copy_str(rw, sizeof rw, d.h.rwy_arr);
    id = froute_find(s, d.h.arr, SBX_NP_STAR, one);
    if (id == NULL && trans != NULL && (id = froute_find(s, d.h.arr, SBX_NP_STAR, trans)) != NULL) /* "TRANS.STAR" */
        trans = one;
    if (id == NULL && !c->pub.on_ground && fms_not_here(s, &d.h) && strlen(s->f->apt.icao) < sizeof d.h.arr) { /* one of the airport it is at: */
        const char *with = trans;                                                                           /* it comes back */
        id = froute_find(s, s->f->apt.icao, SBX_NP_STAR, one);
        if (id == NULL && trans != NULL && (id = froute_find(s, s->f->apt.icao, SBX_NP_STAR, trans)) != NULL)
            with = one;
        if (id != NULL) {
            fdraft_cut(&d, 0, d.n);
            fdest_goes_to(s, &d, s->f->apt.icao);
            d.h.sid[0] = d.h.sid_trans[0] = '\0';
            trans = with;
            if (runway == NULL || runway[0] == '\0')
                rw[0] = '\0';
        }
    }
    if (id == NULL) {
        fdraft_free(&d);
        return fms_refuse(s, a, TL(l, sweatbox_fms_no_star), d.h.arr, one);
    }
    if (!c->pub.on_ground && c->plan == NULL)
        d.n = 0;
    rc = froute_star(s, &d, id, trans, rw);
    if (rc == -1 && (runway == NULL || runway[0] == '\0') && rw[0] != '\0')
        rc = froute_star(s, &d, id, trans, "");
    if (rc != 0) {
        fdraft_free(&d);
        return rc == -2 ? fms_refuse(s, a, TL(l, sweatbox_fms_no_transition), id, trans) : fms_refuse(s, a, TL(l, sweatbox_fms_not_for_runway), id, rw);
    }
    if (strcmp(id, one) != 0 && (trans == NULL || strcmp(trans, one) != 0))
        fms_note(a, TL(l, sweatbox_fms_other_issue), id, one);
    ends_early(s, &d, a);
    if (fms_elsewhere(s, c, &d.h))
        fdest_complete(s, c, &d, a);
    if (c->pub.on_ground) {
        rc = take_draft(s, c, &d, 0, a);
        if (rc == 0)
            fms_chosen(s, c, said);
        return rc;
    }
    leg = same_leg(c, &d);
    if (leg >= 0 && d.v[leg].sec != FSEC_APPROACH && d.v[leg].sec != FSEC_MISSED)
        return take_draft(s, c, &d, leg, a);
    /* What it flew is gone, or comes after the arrival: to the nearest fix of the arrival that is not behind it. */
    p = fdraft_plan(s, &d);
    if (p == NULL)
        return no_room(s, &d, a);
    first = p->n;
    leg = -1;
    {
        double best = 1e18;
        for (k = 0; k < p->n; k++) {
            double x, turn;
            if (p->v[k].sec != FSEC_STAR || !fleg_ends_at_fix(&p->v[k]))
                continue;
            if (first == p->n)
                first = k;
            x = sbx_dist_ft(c->pub.pos, p->v[k].fix.pos);
            turn = fabs(sbx_angle(air_way(c), sbx_bearing(c->pub.pos, p->v[k].fix.pos)));
            x *= turn > 90.0 ? 3.0 : 1.0;
            if (x < best) {
                best = x;
                leg = (int)k;
            }
        }
    }
    i = c->nav == NAV_FMS || c->plan == NULL;
    if (trans != NULL && trans[0] != '\0' && first < p->n) /* it was said where it begins */
        leg = (int)first;
    if (leg < 0)
        leg = 0;
    k = (size_t)begins_with(c, p, leg);
    fms_take(s, c, p, (int)k, (int)k > leg ? FHOW_PLAN : FHOW_DIRECT, 0.0, i);
    return 0;
}

int fms_runway(sbx_sim *s, ac *c, const char *runway, fms_answer *a)
{
    text_lang l = s->cfg.lang;
    char rw[4], name[12];
    fdraft d;
    fplan *p;
    int rc, leg;
    if (fms_has_data(s, a) != 0 || fms_has_plan(s, c, a) != 0)
        return -1;
    fms_rwy(rw, runway);
    draft_of(s, c, &d);
    if (c->pub.on_ground) {
        char id[8], tr[6];
        copy_str(d.h.rwy_dep, sizeof d.h.rwy_dep, rw);
        if (d.h.sid[0] == '\0')
            return take_draft(s, c, &d, 0, a);
        copy_str(id, sizeof id, d.h.sid);
        copy_str(tr, sizeof tr, d.h.sid_trans);
        if (froute_sid(s, &d, id, tr, rw) != 0) {
            fdraft_free(&d);
            return fms_refuse(s, a, TL(l, sweatbox_fms_not_for_runway), id, rw);
        }
        return take_draft(s, c, &d, 0, a);
    }
    if (fnav_find(s, rw, c->pub.pos, d.h.arr, 1u << SBX_NV_RUNWAY) == SBX_NAV_NONE) {
        fdraft_free(&d);
        return fms_refuse(s, a, TL(l, sweatbox_fms_no_runway), d.h.arr, rw);
    }
    copy_str(d.h.rwy_arr, sizeof d.h.rwy_arr, rw);
    leg = c->fms.leg;
    if (d.h.star[0] != '\0') {
        if (froute_refit(s, &d, &leg, rw) != 0)
            fms_note(a, TL(l, sweatbox_fms_star_other_runway), d.h.star, rw);
        else
            ends_early(s, &d, a);
    }
    rc = d.h.app[0] != '\0';
    p = fdraft_plan(s, &d);
    if (p == NULL)
        return no_room(s, &d, a);
    fms_take(s, c, p, leg, -1, 0.0, c->nav == NAV_FMS);
    if (!rc)
        return 0;
    copy_str(name, sizeof name, rw);
    return fapp_load(s, c, name, NULL, c->fms.cleared, c->plan->arr, a);
}

/* ---- lists ------------------------------------------------------------------------------------------- */

size_t fms_procedures(sbx_sim *s, const char *airport, int kind, const char *runway, fms_line_fn out, void *ud)
{
    const char *apt = airport != NULL && airport[0] != '\0' ? airport : s->f->apt.icao;
    const sbx_nav_route *r;
    size_t n, i, j, count = 0;
    char line[300], rws[80], trs[180], rw[4];
    if (s->nav == NULL)
        return 0;
    fms_rwy(rw, runway);
    n = sbx_nav_routes(s->nav, apt, &r);
    if (nav_spend(s, 30u * n))
        return 0;
    for (i = 0; i < n; i = j) {
        int fits = rw[0] == '\0', named = 0;
        rws[0] = trs[0] = '\0';
        for (j = i; j < n && r[j].kind == r[i].kind && strcmp(r[j].id, r[i].id) == 0; j++) {
            int run = r[j].part == SBX_NR_RUNWAY || (r[j].part == SBX_NR_COMMON && r[j].trans[0] != '\0');
            char *list = run ? rws : trs;
            size_t cap = run ? sizeof rws : sizeof trs, k = strlen(list);
            const char *t = r[j].part == SBX_NR_FINAL ? r[j].rwy : r[j].trans;
            if (r[j].part == SBX_NR_FINAL) {
                list = rws;
                cap = sizeof rws;
                k = strlen(rws);
                run = 1;
            }
            if (run) {
                named = 1;
                fits |= r[j].part == SBX_NR_FINAL ? strcmp(t, rw) == 0 : t[0] == '\0' || sbx_nav_serves(t, rw);
            }
            if (t[0] != '\0' && k + 10u < cap)
                text_snprintf(list + k, cap - k, "%s%s", k > 0 ? " " : "", t);
        }
        if ((kind != 0 && r[i].kind != kind) || (named && !fits))
            continue;
        text_snprintf(line, sizeof line, "%s%s%s%s%s", r[i].id, rws[0] != '\0' ? " " : "", rws, trs[0] != '\0' ? ": " : "", trs);
        out(ud, line);
        count++;
    }
    return count;
}

static size_t put_limits(const fleg *l, char *out, size_t cap)
{
    size_t n = 0;
    const sbx_nav_leg *d = &l->d;
    out[0] = '\0';
    switch (d->alt) {
    case SBX_ALT_AT: case SBX_ALT_GLIDE: n = (size_t)text_snprintf(out, cap, " %d", (int)d->alt1); break;
    case SBX_ALT_ABOVE: n = (size_t)text_snprintf(out, cap, " +%d", (int)d->alt1); break;
    case SBX_ALT_BELOW: n = (size_t)text_snprintf(out, cap, " -%d", (int)d->alt1); break;
    case SBX_ALT_BETWEEN: n = (size_t)text_snprintf(out, cap, " %d-%d", (int)d->alt2, (int)d->alt1); break;
    default: break;
    }
    if (d->spd != SBX_SPD_NONE && n < cap)
        n += (size_t)text_snprintf(out + n, cap - n, " %s%dkt", d->spd == SBX_SPD_MOST ? "-" : d->spd == SBX_SPD_LEAST ? "+" : "", (int)d->kt);
    return n;
}

int froute_is(sbx_sim *s, const char *apt, const char *id, const char *trans)
{
    const sbx_nav_route *r;
    size_t i, n;
    int kind;
    if (s->nav == NULL || id == NULL || id[0] == '\0' || nav_spend(s, 200))
        return 0;
    for (kind = SBX_NP_SID; kind <= SBX_NP_APPROACH; kind++) {
        n = sbx_nav_procedure(s->nav, apt, kind, id, &r);
        if (n == 0 || nav_spend(s, n))
            continue;
        if (trans == NULL)
            return kind;
        for (i = 0; i < n; i++) /* an approach for a runway has the runway's name there */
            if ((r[i].part == SBX_NR_TRANSITION || r[i].part == SBX_NR_ENROUTE) && same_word(trans, r[i].trans))
                return kind;
    }
    return 0;
}

int fms_chart(sbx_sim *s, const char *airport, const char *name, const char *trans, fms_line_fn out, void *ud, fms_answer *a)
{
    static const char TERM[SBX_PT_COUNT][3] = {"", "IF", "TF", "CF", "DF", "FA", "FC", "FD", "FM", "CA", "CD", "CI", "CR", "RF",
                                               "AF", "VA", "VD", "VI", "VM", "VR", "PI", "HA", "HF", "HM"};
    const char *apt = airport != NULL && airport[0] != '\0' ? airport : s->f->apt.icao, *id = name;
    const sbx_nav_route *r;
    size_t n, i, k;
    char line[120], fix[16], lim[48], crs[8];
    int kind, only;
    if (fms_has_data(s, a) != 0)
        return -1;
    kind = froute_is(s, apt, name, NULL); /* the very one before another issue of a departure */
    if (kind == 0 && (id = fapp_find(s, apt, name)) != NULL)
        kind = SBX_NP_APPROACH;
    if (kind == 0 && (id = froute_find(s, apt, SBX_NP_SID, name)) != NULL)
        kind = SBX_NP_SID;
    if (kind == 0 && (id = froute_find(s, apt, SBX_NP_STAR, name)) != NULL)
        kind = SBX_NP_STAR;
    if (kind == 0)
        return fms_refuse(s, a, TL(s->cfg.lang, sweatbox_fms_no_procedure), apt, name);
    only = trans != NULL && trans[0] != '\0';
    if (only && froute_is(s, apt, id, trans) != kind) {
        if (kind != SBX_NP_APPROACH || !fapp_enters(s, apt, id, trans))
            return fms_refuse(s, a, TL(s->cfg.lang, sweatbox_fms_no_transition), id, trans);
        only = 0; /* a fix on its way: all of it */
    }
    n = sbx_nav_procedure(s->nav, apt, kind, id, &r);
    for (i = 0; i < n && !nav_spend(s, 50u + 150u * r[i].nleg); i++) {
        if (only && (r[i].part == SBX_NR_TRANSITION || r[i].part == SBX_NR_ENROUTE) && !same_word(trans, r[i].trans))
            continue;
        text_snprintf(line, sizeof line, "%s %s", r[i].id, r[i].part == SBX_NR_FINAL ? r[i].rwy : r[i].trans);
        out(ud, line);
        for (k = 0; k < r[i].nleg; k++) {
            fleg l = fleg_of(s->nav, &r[i].leg[k], FSEC_ENROUTE, "", 0.0);
            fleg_name(&l, fix, sizeof fix);
            put_limits(&l, lim, sizeof lim);
            crs[0] = '\0';
            if (l.d.course >= 0.0f)
                text_snprintf(crs, sizeof crs, " %03.0f", (double)l.d.course);
            text_snprintf(line, sizeof line, "  %s %s%s%s%s%s", l.d.term < SBX_PT_COUNT ? TERM[l.d.term] : "", fix, crs,
                          l.d.turn == 'L' ? " L" : l.d.turn == 'R' ? " R" : "", lim, (l.d.flags & SBX_NL_MISSED) != 0 ? " (missed)" : "");
            out(ud, line);
        }
    }
    return 0;
}

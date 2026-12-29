/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What every set of navigation data keeps to, whether the builder made it or it
 * came as a file (navset.h): its order, its names, the range of its numbers. */
#include "sweatbox/navset.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- the set ---------------------------------------------------------------- */

sbx_nav *nav_new(void)
{
    sbx_nav *n = calloc(1, sizeof *n);
    if (n != NULL)
        n->refs = 1;
    return n;
}

/* The count is all that ever changes in a set. */
const sbx_nav *sbx_nav_keep(const sbx_nav *n)
{
    if (n != NULL)
        ((sbx_nav *)(uintptr_t)n)->refs++;
    return n;
}

void sbx_nav_drop(const sbx_nav *k)
{
    sbx_nav *n = (sbx_nav *)(uintptr_t)k;
    if (n == NULL || --n->refs > 0)
        return;
    free(n->pt);
    free(n->wp);
    free(n->aw);
    free(n->leg);
    free(n->rt);
    free(n->hold);
    free(n->mora);
    free(n->space);
    free(n->corner);
    free(n->cell);
    free(n->key);
    free(n->first);
    free(n);
}

uint32_t nav_square(sbx_pt p)
{
    int la = (int)floor(p.lat) + 90, lo = (int)floor(p.lon) + 180;
    la = la < 0 ? 0 : la > 179 ? 179 : la;
    lo = lo < 0 ? 0 : lo >= 360 ? 0 : lo; /* 180 E is 180 W */
    return (uint32_t)(la * 360 + lo);
}

/* Counting, not sorting: the points of a square stay in their order. */
int nav_index(sbx_nav *n)
{
    enum { SQUARES = 180 * 360 };
    uint32_t *at = calloc(SQUARES + 1u, sizeof *at);
    size_t i, k = 0;
    uint32_t sum = 0;
    if (at == NULL)
        return -1;
    for (i = 0; i < n->npt; i++)
        at[nav_square(n->pt[i].pos)]++;
    for (i = 0; i < SQUARES; i++)
        n->nkey += at[i] > 0;
    n->cell = malloc((n->npt + 1u) * sizeof *n->cell);
    n->key = malloc((n->nkey + 1u) * sizeof *n->key);
    n->first = malloc((n->nkey + 1u) * sizeof *n->first);
    if (n->cell == NULL || n->key == NULL || n->first == NULL) {
        free(at);
        return -1;
    }
    for (i = 0; i < SQUARES; i++) {
        uint32_t c = at[i];
        if (c == 0)
            continue;
        n->key[k] = (uint32_t)i;
        n->first[k++] = sum;
        at[i] = sum;
        sum += c;
    }
    n->key[k] = SQUARES;
    n->first[k] = sum;
    for (i = 0; i < n->npt; i++)
        n->cell[at[nav_square(n->pt[i].pos)]++] = (uint32_t)i;
    free(at);
    return 0;
}

void nav_count(sbx_nav *n)
{
    size_t i;
    n->about.points = n->npt;
    n->about.airways = n->naw;
    n->about.routes = n->nrt;
    n->about.legs = 0;
    n->about.holds = n->nhold;
    n->about.spaces = n->nspace;
    n->about.airports = 0;
    for (i = 0; i < n->nrt; i++) {
        n->about.legs += n->rt[i].nleg;
        n->about.airports += i == 0 || n->rt[i].apt != n->rt[i - 1u].apt;
    }
}

/* ---- order ------------------------------------------------------------------ */

static int cmp_num(double a, double b) { return a < b ? -1 : a > b; }

int nav_pt_cmp(const sbx_nav_pt *a, const sbx_nav_pt *b)
{
    int c = strcmp(a->id, b->id);
    if (c == 0)
        c = (int)a->kind - (int)b->kind;
    if (c == 0)
        c = strcmp(a->region, b->region);
    if (c == 0)
        c = strcmp(a->apt, b->apt);
    if (c == 0)
        c = cmp_num(a->pos.lat, b->pos.lat);
    return c != 0 ? c : cmp_num(a->pos.lon, b->pos.lon);
}

int nav_route_cmp(const sbx_nav_route *a, const sbx_nav_route *b)
{
    int c = a->apt < b->apt ? -1 : a->apt > b->apt;
    if (c == 0)
        c = (int)a->kind - (int)b->kind;
    if (c == 0)
        c = strcmp(a->id, b->id);
    if (c == 0)
        c = (int)a->part - (int)b->part;
    return c != 0 ? c : strcmp(a->trans, b->trans);
}

/* The first point that does not come before that name and kind, or npt. */
static size_t from_name(const sbx_nav *n, const char *id, int kind)
{
    size_t lo = 0, hi = n->npt;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        int c = strcmp(n->pt[mid].id, id);
        if (c < 0 || (c == 0 && (int)n->pt[mid].kind < kind))
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

size_t nav_first(const sbx_nav *n, const char *id)
{
    size_t i = from_name(n, id, 0);
    return i < n->npt && strcmp(n->pt[i].id, id) == 0 ? i : n->npt;
}

size_t nav_behind(const sbx_nav *n, const char *id) { return from_name(n, id, 256); }

uint32_t nav_airport(const sbx_nav *n, const char *icao)
{
    size_t i = from_name(n, icao, SBX_NV_AIRPORT);
    return i < n->npt && n->pt[i].kind == SBX_NV_AIRPORT && strcmp(n->pt[i].id, icao) == 0 ? (uint32_t)i : SBX_NAV_NONE;
}

/* ---- numbers and names -------------------------------------------------------- */

int64_t nav_fixed(double v, double per)
{
    v = v * per;
    if (!(v > -9e15 && v < 9e15))
        return 0;
    return (int64_t)floor(v + 0.5);
}

int nav_name_ok(const char *s, int empty)
{
    if (s[0] == '\0')
        return empty;
    for (; *s != '\0'; s++)
        if (!((*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '-'))
            return 0;
    return 1;
}

int nav_text_ok(const char *s)
{
    for (; *s != '\0'; s++)
        if (*s < 0x20 || *s > 0x7E)
            return 0;
    return 1;
}

int nav_runway(const char *s, char out[4])
{
    int v = 0, n = 0;
    if ((s[0] == 'R' || s[0] == 'r') && (s[1] == 'W' || s[1] == 'w'))
        s += s[2] == 'Y' || s[2] == 'y' ? 3 : 2;
    while (*s >= '0' && *s <= '9' && n < 3) {
        v = v * 10 + (*s++ - '0');
        n++;
    }
    if (n == 0 || n > 2 || v < 1 || v > 36)
        return -1;
    out[0] = (char)('0' + v / 10);
    out[1] = (char)('0' + v % 10);
    out[2] = out[3] = '\0';
    if ((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z'))
        out[2] = (char)(*s >= 'a' ? *s++ - 'a' + 'A' : *s++);
    return *s == '\0' ? 0 : -1;
}

static int in(double v, double lo, double hi) { return v >= lo && v <= hi; } /* no NaN is */

int nav_pt_ok(const sbx_nav_pt *p)
{
    return nav_name_ok(p->id, 0) && nav_name_ok(p->region, 1) && nav_name_ok(p->apt, 1) && nav_text_ok(p->name) &&
           p->kind >= SBX_NV_FIX && p->kind < SBX_NV_KINDS && p->has_dme <= 1 && p->has_gs <= 1 &&
           in(p->pos.lat, -90, 90) && in(p->pos.lon, -180, 180) && p->khz <= 10000000u && in(p->var, -180, 180) &&
           in(p->course, 0, 360) && in(p->gs, 0, 30) && in(p->elev_ft, -2000, 40000) && in(p->length_ft, 0, 60000) &&
           in(p->tch_ft, 0, 1000) && in(p->trans_alt, 0, 100000) && in(p->trans_level, 0, 100000);
}

unsigned nav_leg_needs(int term)
{
    switch (term) {
    case SBX_PT_IF: case SBX_PT_TF: case SBX_PT_DF:
        return NAV_NEED_FIX;
    case SBX_PT_CF: case SBX_PT_FM:
        return NAV_NEED_FIX | NAV_NEED_COURSE;
    case SBX_PT_FA:
        return NAV_NEED_FIX | NAV_NEED_COURSE | NAV_NEED_ALT;
    case SBX_PT_FC:
        return NAV_NEED_FIX | NAV_NEED_COURSE | NAV_NEED_DIST;
    case SBX_PT_FD:
        return NAV_NEED_FIX | NAV_NEED_COURSE | NAV_NEED_DIST | NAV_NEED_REC;
    case SBX_PT_CA: case SBX_PT_VA:
        return NAV_NEED_COURSE | NAV_NEED_ALT;
    case SBX_PT_CD: case SBX_PT_VD:
        return NAV_NEED_COURSE | NAV_NEED_DIST | NAV_NEED_REC;
    case SBX_PT_CI: case SBX_PT_VI: case SBX_PT_VM:
        return NAV_NEED_COURSE;
    case SBX_PT_CR: case SBX_PT_VR:
        return NAV_NEED_COURSE | NAV_NEED_REC | NAV_NEED_THETA;
    case SBX_PT_RF:
        return NAV_NEED_FIX | NAV_NEED_CENTER | NAV_NEED_TURN;
    case SBX_PT_AF:
        return NAV_NEED_FIX | NAV_NEED_REC | NAV_NEED_RHO | NAV_NEED_TURN;
    case SBX_PT_PI:
        return NAV_NEED_FIX | NAV_NEED_COURSE | NAV_NEED_DIST;
    case SBX_PT_HA:
        return NAV_NEED_FIX | NAV_NEED_COURSE | NAV_NEED_DIST | NAV_NEED_TURN | NAV_NEED_ALT;
    case SBX_PT_HF: case SBX_PT_HM:
        return NAV_NEED_FIX | NAV_NEED_COURSE | NAV_NEED_DIST | NAV_NEED_TURN;
    default:
        return 0;
    }
}

unsigned nav_leg_lacks(const sbx_nav_leg *l)
{
    unsigned have = 0;
    have |= l->fix != SBX_NAV_NONE ? NAV_NEED_FIX : 0u;
    have |= l->rec != SBX_NAV_NONE ? NAV_NEED_REC : 0u;
    have |= l->center != SBX_NAV_NONE ? NAV_NEED_CENTER : 0u;
    have |= l->course >= 0 ? NAV_NEED_COURSE : 0u;
    have |= l->dist > 0 ? NAV_NEED_DIST : 0u;
    have |= l->alt != SBX_ALT_NONE ? NAV_NEED_ALT : 0u;
    have |= l->theta >= 0 ? NAV_NEED_THETA : 0u;
    have |= l->rho > 0 ? NAV_NEED_RHO : 0u;
    have |= l->turn != 0 ? NAV_NEED_TURN : 0u;
    return nav_leg_needs(l->term) & ~have;
}

static int given(double v, double hi) { return v == -1.0 || in(v, 0, hi); }

int nav_leg_ok(const sbx_nav_leg *l)
{
    int two = l->alt == SBX_ALT_BETWEEN || l->alt == SBX_ALT_GLIDE;
    return l->term >= SBX_PT_IF && l->term < SBX_PT_COUNT && (l->turn == 0 || l->turn == 'L' || l->turn == 'R') &&
           l->alt <= SBX_ALT_GLIDE && l->spd <= SBX_SPD_LEAST && l->flags < 2u * SBX_NL_STEP && given(l->theta, 360) &&
           given(l->rho, 1000) && given(l->course, 360) && given(l->dist, 1000) && in(l->radius, 0, 1000) &&
           in(l->vangle, -30, 30) && in(l->rnp, 0, 100) && in(l->alt1, -2000, 100000) && in(l->alt2, -2000, 100000) &&
           (l->alt != SBX_ALT_NONE || l->alt1 == 0) && (two || l->alt2 == 0) &&
           (l->alt != SBX_ALT_BETWEEN || l->alt1 >= l->alt2) &&
           (l->spd != SBX_SPD_NONE ? l->kt > 0 && l->kt <= 2000 : l->kt == 0) && nav_leg_lacks(l) == 0;
}

/* Stretches of two points or more, each with an end. */
int nav_airway_ok(const sbx_nav_awpt *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (p[i].dir > 2 || p[i].end > 1 || !in(p[i].min_ft, 0, 100000) || !in(p[i].max_ft, 0, 100000))
            return 0;
        if (p[i].end ? i == 0 || p[i - 1u].end || p[i].dir != 0 || p[i].min_ft != 0 || p[i].max_ft != 0
                     : i + 1u == n || p[i].pt == p[i + 1u].pt)
            return 0;
    }
    return n >= 2;
}

int nav_route_ok(const sbx_nav_route *r)
{
    int part = r->part, ok;
    if (r->kind == SBX_NP_APPROACH)
        ok = part == SBX_NR_TRANSITION || part == SBX_NR_FINAL;
    else
        ok = (r->kind == SBX_NP_SID || r->kind == SBX_NP_STAR) && part >= SBX_NR_RUNWAY && part <= SBX_NR_ENROUTE;
    return ok && nav_name_ok(r->id, 0) && nav_name_ok(r->trans, 1) && nav_name_ok(r->rwy, 1) &&
           (r->type == '\0' || (r->type >= 'A' && r->type <= 'Z') || (r->type >= '0' && r->type <= '9'));
}

int nav_hold_ok(const sbx_nav_hold *h)
{
    return (h->turn == 'L' || h->turn == 'R') && in(h->inbound, 0, 360) && in(h->minutes, 0, 60) && in(h->miles, 0, 1000) &&
           (h->minutes > 0) != (h->miles > 0) && in(h->min_ft, 0, 100000) && in(h->max_ft, 0, 100000) && in(h->kt, 0, 2000);
}

int nav_points_ok(const sbx_nav *n)
{
    size_t i, from = 0;
    for (i = 1; i < n->npt; i++) {
        if (strcmp(n->pt[i].id, n->pt[from].id) != 0)
            from = i;
        if (i - from >= NAV_NAMED_MAX)
            return 0;
    }
    return 1;
}

int nav_airways_ok(const sbx_nav *n)
{
    size_t i;
    for (i = 0; i < n->naw; i++)
        if (n->aw[i].n > NAV_AIRWAY_MAX)
            return 0;
    return 1;
}

int nav_routes_ok(const sbx_nav *n)
{
    size_t i, apt = 0, proc = 0, legs = 0;
    for (i = 0; i < n->nrt; i++) {
        const sbx_nav_route *r = &n->rt[i];
        if (r->apt != n->rt[apt].apt)
            apt = i;
        if (r->apt != n->rt[proc].apt || r->kind != n->rt[proc].kind || strcmp(r->id, n->rt[proc].id) != 0) {
            proc = i;
            legs = 0;
        }
        legs += r->nleg;
        if (i - apt >= NAV_APT_ROUTES_MAX || i - proc >= NAV_PROC_ROUTES_MAX || legs > NAV_PROC_LEGS_MAX)
            return 0;
    }
    return 1;
}

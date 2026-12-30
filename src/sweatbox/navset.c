/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Making a set of navigation data (navdata.h) from what an importer read.
 *
 * 1. The builder keeps everything as it comes, by names, in blocks that never
 *    move: the whole world has 300,000 points, 120,000 pieces of airways and 700,000
 *    legs, about 130 MB.
 * 2. Names are resolved by a hash of them. A name can be in the world many times:
 *    what fits best by kind, region and airport is taken (score), and among equals
 *    the nearest to the points around it in the procedure, or to the other end of
 *    the piece of an airway.
 * 3. The cut: what is around the airport, and every point that a procedure or
 *    airway in it needs. When it does not fit in a file, it is made again, smaller.
 * 4. Everything is put in one order that does not depend on the order it came in,
 *    written as a file and read back: a set is always what the reader makes of its
 *    file, so that everybody who has it flies by the same numbers. */
#include "sweatbox/navset.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/text.h"
#include "text/sweatbox.h"

#define NONE SBX_NAV_NONE
#define LOST (UINT32_MAX - 1u)   /* a name that is not in the data */
#define NO_VAR 999.0f            /* the variation there is not known */

/* More than any source has. */
#define MOST_POINTS 3000000u
#define MOST_PIECES 2000000u
#define MOST_ROUTES 2000000u
#define MOST_LEGS 8000000u
#define MOST_HOLDS 1000000u

#define RADIUS_NM 600u
#define APT_NM 600u /* where a flight goes, too: its arrival and approach */
#define WORLD_NM 10800u /* nothing is farther away */

/* ---- blocks ------------------------------------------------------------------- */

#define BLOCK 4096u

typedef struct {
    unsigned char **b;
    size_t nb, cap, n, size;
} blocks;

static void *at(const blocks *v, size_t i) { return v->b[i / BLOCK] + i % BLOCK * v->size; }

/* Room for `count` things in a row (at most BLOCK), zeroed. NULL: no memory, or more than max. */
static void *add(blocks *v, size_t count, size_t max)
{
    size_t from = v->n;
    void *p;
    if (from % BLOCK + count > BLOCK)
        from += BLOCK - from % BLOCK; /* the rest of the block stays empty */
    if (from + count > max)
        return NULL;
    while (from / BLOCK >= v->nb) {
        if (v->nb == v->cap) {
            size_t c = v->cap ? 2u * v->cap : 64u;
            unsigned char **b = realloc(v->b, c * sizeof *b);
            if (b == NULL)
                return NULL;
            v->b = b;
            v->cap = c;
        }
        v->b[v->nb] = malloc(BLOCK * v->size);
        if (v->b[v->nb] == NULL)
            return NULL;
        v->nb++;
    }
    p = v->b[from / BLOCK] + from % BLOCK * v->size;
    memset(p, 0, count * v->size);
    v->n = from + count;
    return p;
}

static void blocks_free(blocks *v)
{
    size_t i;
    for (i = 0; i < v->nb; i++)
        free(v->b[i]);
    free(v->b);
    memset(v, 0, sizeof *v);
}

/* ---- the builder ---------------------------------------------------------------- */

typedef struct {
    char id[8];
    sbx_navb_ref a, z;
    int32_t min_ft, max_ft;
    unsigned char dir, done;
    uint32_t ia, iz;
} piece;

typedef struct {
    sbx_nav_route r;         /* leg and apt are not set */
    char apt[5];
    unsigned char done;      /* its names are resolved: into fix, rec and center of the legs */
    sbx_navb_leg *leg;
    size_t nleg;
} raw_route;

typedef struct {
    sbx_navb_ref fix;
    sbx_nav_hold h;
} raw_hold;

struct sbx_navb {
    blocks pts, pieces, routes, legs, holds;
    uint16_t *mora;          /* 180 * 360, hundreds of feet, or NULL */
    nav_raw_spaces spaces;
    char cycle[8], from[12], to[12], source[48];
    size_t odd;              /* points that cannot be */
    /* points by name, made when they are needed (hash_names) */
    uint32_t *head, *next;
    size_t slots, hashed;    /* slots: a power of two. hashed: points in it */
    uint32_t *home;          /* of each point: the airport it belongs to, or NONE */
};

sbx_navb *sbx_navb_new(void)
{
    sbx_navb *b = calloc(1, sizeof *b);
    if (b == NULL)
        return NULL;
    b->pts.size = sizeof(sbx_nav_pt);
    b->pieces.size = sizeof(piece);
    b->routes.size = sizeof(raw_route);
    b->legs.size = sizeof(sbx_navb_leg);
    b->holds.size = sizeof(raw_hold);
    return b;
}

void sbx_navb_free(sbx_navb *b)
{
    if (b == NULL)
        return;
    blocks_free(&b->pts);
    blocks_free(&b->pieces);
    blocks_free(&b->routes);
    blocks_free(&b->legs);
    blocks_free(&b->holds);
    nav_spaces_free(&b->spaces);
    free(b->mora);
    free(b->head);
    free(b->next);
    free(b->home);
    free(b);
}

/* A name in capitals, without blanks around it. 0, or -1: it is none, or too long. */
static int take_name(char *dst, size_t cap, const char *src, size_t max)
{
    slice s;
    s.p = src;
    for (s.n = 0; s.n < max && src[s.n] != '\0'; s.n++)
        ;
    if (sbxt_copy_up(dst, cap, s) || !nav_name_ok(dst, 1)) {
        dst[0] = '\0';
        return -1;
    }
    return 0;
}

static void take_text(char *dst, size_t cap, const char *src, size_t max)
{
    size_t i, n = 0;
    for (i = 0; i < max && src[i] != '\0' && n + 1u < cap; i++)
        if (src[i] >= 0x20 && src[i] <= 0x7E && (src[i] != ' ' || n > 0))
            dst[n++] = src[i];
    while (n > 0 && dst[n - 1u] == ' ')
        n--;
    dst[n] = '\0';
}

void sbx_navb_cycle(sbx_navb *b, const char *cycle, const char *from, const char *to, const char *source)
{
    take_text(b->cycle, sizeof b->cycle, cycle != NULL ? cycle : "", 100);
    take_text(b->from, sizeof b->from, from != NULL ? from : "", 100);
    take_text(b->to, sizeof b->to, to != NULL ? to : "", 100);
    take_text(b->source, sizeof b->source, source != NULL ? source : "", 100);
}

/* v as a file keeps it, or `none` when it is not between lo and hi. */
static float fit(double v, double per, double lo, double hi, double none)
{
    return (float)(v >= lo && v <= hi ? (double)nav_fixed(v, per) / per : none);
}

static int32_t fit_int(int32_t v, int32_t lo, int32_t hi) { return v >= lo && v <= hi ? v : 0; }

int sbx_navb_point(sbx_navb *b, const sbx_nav_pt *in)
{
    sbx_nav_pt p = *in, *q;
    int bad = take_name(p.id, sizeof p.id, in->id, sizeof in->id) != 0 || p.id[0] == '\0';
    bad |= take_name(p.region, sizeof p.region, in->region, sizeof in->region) != 0;
    bad |= take_name(p.apt, sizeof p.apt, in->apt, sizeof in->apt) != 0;
    bad |= p.kind < SBX_NV_FIX || p.kind >= SBX_NV_KINDS;
    bad |= !(in->pos.lat >= -90 && in->pos.lat <= 90 && in->pos.lon >= -180 && in->pos.lon <= 180);
    if (p.kind == SBX_NV_RUNWAY) {
        char rw[4];
        bad |= nav_runway(p.id, rw) != 0 || p.apt[0] == '\0';
        if (!bad)
            memcpy(p.id, rw, sizeof rw);
    }
    if (bad) {
        b->odd++;
        return 0;
    }
    if (p.kind == SBX_NV_AIRPORT)
        p.apt[0] = '\0';
    take_text(p.name, sizeof p.name, in->name, sizeof in->name);
    p.has_dme = in->has_dme != 0;
    p.has_gs = in->has_gs != 0;
    p.pos.lat = (double)nav_fixed(in->pos.lat, NAV_PER_DEG) / NAV_PER_DEG;
    p.pos.lon = (double)nav_fixed(in->pos.lon, NAV_PER_DEG) / NAV_PER_DEG;
    p.khz = in->khz <= 10000000u ? in->khz : 0;
    p.var = fit(in->var, nav_per_angle(p.kind), -180, 180, (double)NO_VAR);
    if (p.var == 0.0f && (p.kind == SBX_NV_FIX || p.kind == SBX_NV_NDB || p.kind == SBX_NV_AIRPORT))
        p.var = NO_VAR;
    p.course = fit(in->course, nav_per_angle(p.kind), 0, 360, 0);
    p.gs = fit(in->gs, NAV_PER_ANGLE, 0, 30, 0);
    p.elev_ft = fit(in->elev_ft, 1, -2000, 40000, 0);
    p.length_ft = fit(in->length_ft, 1, 0, 60000, 0);
    p.tch_ft = fit(in->tch_ft, 1, 0, 1000, 0);
    p.trans_alt = fit_int(in->trans_alt, 0, 100000);
    p.trans_level = fit_int(in->trans_level, 0, 100000);
    q = add(&b->pts, 1, MOST_POINTS);
    if (q == NULL)
        return -1;
    memcpy(q->id, p.id, sizeof q->id);
    memcpy(q->region, p.region, sizeof q->region);
    memcpy(q->apt, p.apt, sizeof q->apt);
    memcpy(q->name, p.name, sizeof q->name);
    q->kind = p.kind;
    q->has_dme = p.has_dme;
    q->has_gs = p.has_gs;
    q->pos = p.pos;
    q->khz = p.khz;
    q->var = p.var;
    q->course = p.course;
    q->gs = p.gs;
    q->elev_ft = p.elev_ft;
    q->length_ft = p.length_ft;
    q->tch_ft = p.tch_ft;
    q->trans_alt = p.trans_alt;
    q->trans_level = p.trans_level;
    return 0;
}

static void take_ref(sbx_navb_ref *to, const sbx_navb_ref *in)
{
    char rw[4];
    memset(to, 0, sizeof *to);
    if (in == NULL)
        return;
    (void)take_name(to->id, sizeof to->id, in->id, sizeof in->id);
    (void)take_name(to->region, sizeof to->region, in->region, sizeof in->region);
    (void)take_name(to->apt, sizeof to->apt, in->apt, sizeof in->apt);
    to->kind = in->kind < SBX_NV_KINDS ? in->kind : 0;
    if (to->id[0] == '\0' && in->id[0] != '\0')
        memcpy(to->id, "?", 2); /* a name that cannot be: nothing is found by it */
    if (to->kind == SBX_NV_RUNWAY && nav_runway(to->id, rw) == 0)
        memcpy(to->id, rw, sizeof rw);
}

int sbx_navb_airway(sbx_navb *b, const char *id, const sbx_navb_ref *a, const sbx_navb_ref *z, int32_t min_ft, int32_t max_ft, int dir)
{
    char name[8];
    piece *p;
    if (take_name(name, sizeof name, id, 100) != 0 || name[0] == '\0')
        return 0;
    p = add(&b->pieces, 1, MOST_PIECES);
    if (p == NULL)
        return -1;
    memcpy(p->id, name, sizeof name);
    take_ref(&p->a, a);
    take_ref(&p->z, z);
    p->min_ft = fit_int(min_ft, 0, 100000);
    p->max_ft = fit_int(max_ft, 0, 100000);
    p->dir = (unsigned char)(dir == 1 || dir == 2 ? dir : 0);
    return 0;
}

static void take_leg(sbx_navb_leg *to, const sbx_navb_leg *in)
{
    const sbx_nav_leg *s = &in->leg;
    sbx_nav_leg *l = &to->leg;
    l->term = s->term < SBX_PT_COUNT ? s->term : 0;
    l->turn = s->turn == 'L' || s->turn == 'R' ? s->turn : 0;
    l->alt = s->alt <= SBX_ALT_GLIDE ? s->alt : SBX_ALT_NONE;
    l->spd = s->spd <= SBX_SPD_LEAST && s->kt > 0 && s->kt <= 2000 ? s->spd : SBX_SPD_NONE;
    l->flags = s->flags & (2u * SBX_NL_STEP - 1u);
    l->theta = fit(s->theta, NAV_PER_ANGLE, 0, 360, -1);
    l->rho = fit(s->rho, NAV_PER_NM, 0, 1000, -1);
    l->course = fit(s->course, NAV_PER_ANGLE, 0, 360, -1);
    l->dist = fit(s->dist, NAV_PER_NM, 0, 1000, -1);
    l->radius = fit(s->radius, NAV_PER_RADIUS, 0, 1000, 0);
    l->vangle = fit(s->vangle, NAV_PER_ANGLE, -30, 30, 0);
    l->rnp = fit(s->rnp, NAV_PER_RNP, 0, 100, 0);
    if (l->alt != SBX_ALT_NONE) {
        l->alt1 = fit_int(s->alt1, -2000, 100000);
        if (l->alt == SBX_ALT_BETWEEN || l->alt == SBX_ALT_GLIDE)
            l->alt2 = fit_int(s->alt2, -2000, 100000);
        if (l->alt == SBX_ALT_BETWEEN && l->alt1 < l->alt2) {
            int32_t t = l->alt1;
            l->alt1 = l->alt2;
            l->alt2 = t;
        }
    }
    l->kt = l->spd != SBX_SPD_NONE ? s->kt : 0;
    take_ref(&to->fix, &in->fix);
    take_ref(&to->rec, &in->rec);
    take_ref(&to->center, &in->center);
}

int sbx_navb_route(sbx_navb *b, const char *apt, int kind, const char *id, int part, const char *trans, const char *rwy, char type,
                   const sbx_navb_leg *leg, size_t nleg)
{
    raw_route t, *r;
    char name[6], rw[4];
    size_t i;
    memset(&t, 0, sizeof t);
    t.r.kind = (unsigned char)kind;
    t.r.part = (unsigned char)part;
    t.r.type = sbxt_up(type);
    if (take_name(t.apt, sizeof t.apt, apt, 100) != 0 || take_name(t.r.id, sizeof t.r.id, id, 100) != 0 ||
        take_name(t.r.trans, sizeof t.r.trans, trans != NULL ? trans : "", 100) != 0 || nleg == 0)
        return 0;
    (void)take_name(name, sizeof name, rwy != NULL ? rwy : "", 100);
    if (nav_runway(name, rw) == 0)
        memcpy(t.r.rwy, rw, sizeof rw);
    if ((part == SBX_NR_RUNWAY || part == SBX_NR_COMMON) && nav_runway(t.r.trans, rw) == 0)
        memcpy(t.r.trans, rw, sizeof rw);
    if (kind < 0 || kind > 255 || part < 0 || part > 255 || !nav_route_ok(&t.r))
        return 0;
    nleg = nleg > NAV_ROUTE_LEGS_MAX ? NAV_ROUTE_LEGS_MAX : nleg;
    t.leg = add(&b->legs, nleg, MOST_LEGS);
    t.nleg = nleg;
    if (t.leg == NULL)
        return -1;
    for (i = 0; i < nleg; i++)
        take_leg(&t.leg[i], &leg[i]);
    r = add(&b->routes, 1, MOST_ROUTES);
    if (r == NULL)
        return -1;
    *r = t;
    return 0;
}

int sbx_navb_hold(sbx_navb *b, const sbx_navb_ref *fix, const sbx_nav_hold *h)
{
    raw_hold t, *r;
    memset(&t, 0, sizeof t);
    take_ref(&t.fix, fix);
    t.h.fix = NONE;
    t.h.turn = h->turn == 'L' ? 'L' : 'R';
    t.h.inbound = fit(h->inbound, NAV_PER_ANGLE, 0, 360, -1);
    t.h.miles = fit(h->miles, NAV_PER_NM, 0, 1000, 0);
    t.h.minutes = t.h.miles > 0 ? 0.0f : fit(h->minutes, NAV_PER_NM, 0, 60, 0);
    if (t.h.minutes == 0.0f && t.h.miles == 0.0f)
        t.h.minutes = 1.0f;
    t.h.min_ft = fit_int(h->min_ft, 0, 100000);
    t.h.max_ft = fit_int(h->max_ft, 0, 100000);
    t.h.kt = fit_int(h->kt, 0, 2000);
    if (!nav_hold_ok(&t.h))
        return 0;
    r = add(&b->holds, 1, MOST_HOLDS);
    if (r == NULL)
        return -1;
    *r = t;
    return 0;
}

int sbx_navb_mora(sbx_navb *b, int lat, int lon, int ft)
{
    if (lat < -90 || lat > 89 || lon < -180 || lon > 180 || ft <= 0 || ft > 100000)
        return 0;
    if (b->mora == NULL)
        b->mora = calloc(180u * 360u, sizeof *b->mora);
    if (b->mora == NULL)
        return -1;
    b->mora[(lat + 90) * 360 + (lon == 180 ? 0 : lon + 180)] = (uint16_t)((ft + 99) / 100);
    return 0;
}

int sbx_navb_space(sbx_navb *b, int kind, sbx_navb_level low, sbx_navb_level high, const sbx_pt *p, size_t n)
{
    return nav_spaces_add(&b->spaces, kind, low, high, p, n);
}

void sbx_navb_have_spaces(sbx_navb *b) { b->spaces.have = 1; }

/* ---- names ------------------------------------------------------------------------ */

static const sbx_nav_pt *raw(const sbx_navb *b, size_t i) { return at(&b->pts, i); }

/* Runways are called "09" everywhere: they are found together with their airport. */
static size_t slot_of(const sbx_navb *b, const char *id, const char *apt)
{
    uint64_t h = 1469598103934665603u;
    for (; *id != '\0'; id++)
        h = (h ^ (unsigned char)*id) * 1099511628211u;
    for (; *apt != '\0'; apt++)
        h = (h ^ (unsigned char)*apt) * 1099511628211u;
    return (size_t)(h ^ h >> 29) & (b->slots - 1u);
}

static uint32_t raw_airport(const sbx_navb *b, const char *icao)
{
    uint32_t i;
    for (i = icao[0] != '\0' ? b->head[slot_of(b, icao, "")] : NONE; i != NONE; i = b->next[i])
        if (raw(b, i)->kind == SBX_NV_AIRPORT && strcmp(raw(b, i)->id, icao) == 0)
            return i;
    return NONE;
}

static int hash_names(sbx_navb *b)
{
    size_t n = b->pts.n, i, slots = 1024;
    if (b->head != NULL && b->hashed == n)
        return 0;
    while (slots < 2u * n)
        slots *= 2u;
    free(b->head);
    free(b->next);
    free(b->home);
    b->head = malloc(slots * sizeof *b->head);
    b->next = malloc((n + 1u) * sizeof *b->next);
    b->home = malloc((n + 1u) * sizeof *b->home);
    if (b->head == NULL || b->next == NULL || b->home == NULL) {
        free(b->head);
        b->head = NULL;
        return -1;
    }
    b->slots = slots;
    b->hashed = n;
    memset(b->head, 0xFF, slots * sizeof *b->head); /* NONE */
    for (i = n; i-- > 0;) { /* so that the first one that came is the first one found */
        const sbx_nav_pt *p = raw(b, i);
        size_t s = slot_of(b, p->id, p->kind == SBX_NV_RUNWAY ? p->apt : "");
        b->next[i] = b->head[s];
        b->head[s] = (uint32_t)i;
    }
    for (i = 0; i < n; i++)
        b->home[i] = raw_airport(b, raw(b, i)->kind == SBX_NV_AIRPORT ? raw(b, i)->id : raw(b, i)->apt);
    /* what was found before may be another point now */
    for (i = 0; i < b->pieces.n; i++)
        ((piece *)at(&b->pieces, i))->done = 0;
    for (i = 0; i < b->routes.n; i++)
        ((raw_route *)at(&b->routes, i))->done = 0;
    return 0;
}

/* How well a point fits what was said about it: 0 best, LOOSE and more doubtful, -1 not at all. apt: whose
 * procedure asks, or "".
 *
 * Sources name a VHF navaid without saying what it is: VOR means a DME alone, too. With an airport it is first a DME
 * of that airport, the one of its ILS, and then the station en route. A terminal point that the airport does not have
 * is one that it shares with a neighbour: the caller takes the nearest. */
#define LOOSE 8

static int score(const sbx_nav_pt *p, const sbx_navb_ref *r, const char *apt)
{
    static const unsigned char alike[SBX_NV_KINDS] = {0, 1, 1, 3, 1, 2, 2, 0, 0}; /* bits; a DME can be an ILS's */
    int s = 0;
    if (r->kind == 0) {
        if (p->kind == SBX_NV_RUNWAY)
            return -1;
        s += p->kind == SBX_NV_AIRPORT || p->kind == SBX_NV_LOC || p->kind == SBX_NV_GLS ? 2 * LOOSE : 0;
    } else if ((p->kind == SBX_NV_DME && r->kind == SBX_NV_VOR) || (p->kind == SBX_NV_VOR && r->kind == SBX_NV_DME)) {
        s += 1;
    } else if (p->kind != r->kind) {
        if ((alike[p->kind] & alike[r->kind]) == 0)
            return -1;
        s += 2 * LOOSE;
    }
    if (r->region[0] != '\0' && strcmp(p->region, r->region) != 0 && p->kind != SBX_NV_RUNWAY)
        s += p->region[0] != '\0' ? LOOSE : 1;
    if (strcmp(p->apt, r->apt) == 0)
        return s;
    if (p->kind == SBX_NV_RUNWAY)
        return r->apt[0] == '\0' && strcmp(p->apt, apt) == 0 ? s : -1;
    if (r->apt[0] != '\0')
        return s + 2; /* en route, or another airport's */
    return s + (strcmp(p->apt, apt) == 0 ? 2 : LOOSE);
}

#define CLOSE_NM 300.0       /* what does not fit well must be near */
#define FAR_NM 1500.0
#define TIES 32u

/* The points that fit best within reach of `near` (NULL: anywhere), the nearest first in v. Returns how many. */
static size_t look(const sbx_navb *b, const sbx_navb_ref *r, const char *apt, const sbx_pt *near, uint32_t v[TIES])
{
    const char *whose = r->kind != SBX_NV_RUNWAY ? "" : r->apt[0] != '\0' ? r->apt : apt;
    uint32_t i = b->head[slot_of(b, r->id, whose)];
    int best = 1000;
    double least = 0;
    size_t n = 0;
    for (; i != NONE; i = b->next[i]) {
        const sbx_nav_pt *p = raw(b, i);
        double d;
        int s = strcmp(p->id, r->id) == 0 ? score(p, r, apt) : -1, other;
        if (s < 0 || s > best)
            continue;
        other = p->apt[0] != '\0' && strcmp(p->apt, r->apt) != 0 && strcmp(p->apt, apt) != 0;
        d = near != NULL ? sbx_dist_nm(*near, p->pos) : 0.0;
        if (d > (s < LOOSE && !other ? FAR_NM : CLOSE_NM))
            continue;
        if (s < best) {
            best = s;
            n = 0;
        }
        if (n == 0 || d < least) {
            if (n > 0 && n < TIES)
                v[n] = v[0];
            v[0] = i;
            least = d;
            n += n < TIES;
        } else if (n < TIES) {
            v[n++] = i;
        }
    }
    return n;
}

static uint32_t nearest(const sbx_navb *b, const sbx_navb_ref *r, const char *apt, sbx_pt near, size_t *ties)
{
    uint32_t v[TIES];
    sbx_navb_ref rw;
    if (r->id[0] == '\0')
        return NONE;
    *ties = look(b, r, apt, &near, v);
    if (*ties == 0 && r->kind != SBX_NV_RUNWAY && r->id[0] == 'R' && r->id[1] == 'W') { /* a runway called a fix */
        rw = *r;
        rw.kind = SBX_NV_RUNWAY;
        if (nav_runway(r->id, rw.id) == 0)
            *ties = look(b, &rw, apt, &near, v);
    }
    return *ties > 0 ? v[0] : LOST;
}

static int is_point(uint32_t i) { return i != NONE && i != LOST; }

static void resolve_route(const sbx_navb *b, raw_route *r, sbx_pt home)
{
    size_t k, j, ties;
    int pass;
    for (pass = 0; pass < 2; pass++) { /* first the names that mean one point only, then the others beside them */
        for (k = 0; k < r->nleg; k++) {
            sbx_navb_leg *l = &r->leg[k];
            sbx_pt near = home;
            uint32_t i;
            if (pass == 1 && l->leg.fix != LOST)
                continue;
            for (j = k; pass == 1 && j > 0 && !is_point(r->leg[j - 1u].leg.fix); j--)
                ;
            if (pass == 1 && j == 0)
                for (j = k + 1u; j < r->nleg && !is_point(r->leg[j].leg.fix); j++)
                    ;
            else if (pass == 1)
                j--;
            if (pass == 1 && j < r->nleg)
                near = raw(b, r->leg[j].leg.fix)->pos;
            ties = 1;
            i = nearest(b, &l->fix, r->apt, near, &ties);
            l->leg.fix = pass == 0 && ties > 1 ? LOST : i;
        }
    }
    for (k = 0; k < r->nleg; k++) {
        sbx_navb_leg *l = &r->leg[k];
        if (is_point(l->leg.fix))
            home = raw(b, l->leg.fix)->pos; /* and near the last fix there was */
        l->leg.rec = nearest(b, &l->rec, r->apt, home, &ties);
        l->leg.center = nearest(b, &l->center, r->apt, home, &ties);
    }
    r->done = 1;
}

static void resolve_piece(const sbx_navb *b, piece *p)
{
    uint32_t a[TIES], z[TIES];
    size_t na = look(b, &p->a, "", NULL, a), nz = look(b, &p->z, "", NULL, z), i, k;
    double least = FAR_NM;
    p->ia = p->iz = LOST;
    for (i = 0; i < na; i++) {
        for (k = 0; k < nz; k++) {
            double d = sbx_dist_nm(raw(b, a[i])->pos, raw(b, z[k])->pos);
            if (d < least) {
                least = d;
                p->ia = a[i];
                p->iz = z[k];
            }
        }
    }
    p->done = 1;
}

/* ---- legs --------------------------------------------------------------------------- */

/* A leg as the set will have it: its points still by their numbers here. What sources
 * sometimes leave out and has only one meaning is put in. from: the fix before it, or
 * NONE. Returns what it lacks (nav_leg_lacks). When that is not 0, or its fix is LOST,
 * the whole route is left out: a procedure with a hole in it is worse than none. A
 * recommended navaid that is not there only costs its bearing and distance, unless the
 * leg ends by it. */
static unsigned mend_leg(const sbx_navb *b, const sbx_navb_leg *s, uint32_t from, sbx_nav_leg *l)
{
    *l = s->leg;
    l->fix = is_point(l->fix) ? l->fix : NONE;
    l->rec = is_point(l->rec) ? l->rec : NONE;
    l->center = is_point(l->center) ? l->center : NONE;
    if (l->rec == NONE)
        l->theta = l->rho = -1.0f;
    switch (l->term) {
    case SBX_PT_CF:
        if (l->course < 0)
            l->term = from != NONE ? SBX_PT_TF : SBX_PT_DF;
        break;
    case SBX_PT_AF:
        if (l->rec != NONE && l->fix != NONE && !(l->rho > 0))
            l->rho = fit(sbx_dist_nm(raw(b, l->rec)->pos, raw(b, l->fix)->pos), NAV_PER_NM, 0, 1000, -1);
        break;
    case SBX_PT_RF:
        if (l->center != NONE && l->fix != NONE)
            l->radius = fit(sbx_dist_nm(raw(b, l->center)->pos, raw(b, l->fix)->pos), NAV_PER_RADIUS, 0, 1000, 0);
        break;
    case SBX_PT_HA: case SBX_PT_HF: case SBX_PT_HM:
        if (l->turn == 0)
            l->turn = 'R';
        if (!(l->dist > 0)) {
            l->dist = 1.0f;
            l->flags |= SBX_NL_MINUTES;
        }
        if (l->term == SBX_PT_HA && l->alt == SBX_ALT_NONE)
            l->term = SBX_PT_HF;
        break;
    case SBX_PT_PI:
        if (!(l->dist > 0))
            l->dist = 10.0f;
        break;
    default:
        break;
    }
    return l->term == 0 || s->leg.fix == LOST ? NAV_NEED_FIX : nav_leg_lacks(l);
}

/* ---- airways -------------------------------------------------------------------------- */

typedef struct {
    char id[8];
    uint32_t a, z;           /* a < z */
    int32_t min_ft, max_ft;
    unsigned char dir, used;
} edge;

static int by_edge(const void *x, const void *y)
{
    const edge *a = x, *b = y;
    int c = strcmp(a->id, b->id);
    if (c == 0)
        c = a->a < b->a ? -1 : a->a > b->a;
    if (c == 0)
        c = a->z < b->z ? -1 : a->z > b->z;
    if (c == 0)
        c = a->min_ft < b->min_ft ? -1 : a->min_ft > b->min_ft;
    if (c == 0)
        c = a->max_ft < b->max_ft ? -1 : a->max_ft > b->max_ft;
    return c != 0 ? c : (int)a->dir - (int)b->dir;
}

typedef struct {             /* an edge as one of its ends sees it */
    uint32_t pt, to;
    size_t e;
} spoke;

static int by_spoke(const void *x, const void *y)
{
    const spoke *a = x, *b = y;
    int c = a->pt < b->pt ? -1 : a->pt > b->pt;
    return c != 0 ? c : a->to < b->to ? -1 : a->to > b->to;
}

static size_t first_spoke(const spoke *v, size_t n, uint32_t pt)
{
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if (v[mid].pt < pt)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

/* From a point as far as unused pieces lead, straight on where there are several. Adds a stretch to the set. */
static void stretch(sbx_nav *n, edge *e, const spoke *v, size_t nv, uint32_t from)
{
    size_t start = n->nwp, i, k;
    double course = -1.0;
    int one_way = 0;
    for (;;) {
        size_t s = first_spoke(v, nv, from), best = nv;
        double least = 0;
        for (i = s; i < nv && v[i].pt == from; i++) {
            double turn = course >= 0 ? fabs(sbx_angle(course, sbx_bearing(n->pt[from].pos, n->pt[v[i].to].pos))) : 0.0;
            if (!e[v[i].e].used && (best == nv || turn < least)) {
                best = i;
                least = turn;
            }
        }
        n->wp[n->nwp].pt = from;
        if (best == nv)
            break;
        {
            edge *g = &e[v[best].e];
            sbx_nav_awpt *w = &n->wp[n->nwp];
            g->used = 1;
            w->min_ft = g->min_ft;
            w->max_ft = g->max_ft;
            w->dir = g->dir == 0 || g->a == from ? g->dir : (unsigned char)(3 - g->dir);
            one_way += w->dir == 1 ? 1 : w->dir == 2 ? -1 : 0;
            /* the course it arrives with there */
            course = sbx_norm360(sbx_bearing(n->pt[v[best].to].pos, n->pt[from].pos) + 180.0);
            from = v[best].to;
        }
        n->nwp++;
    }
    n->wp[n->nwp].min_ft = n->wp[n->nwp].max_ft = 0;
    n->wp[n->nwp].dir = 0;
    n->wp[n->nwp].end = 1;
    n->nwp++;
    if (one_way < 0) { /* most of it is flown the other way: so it is listed */
        size_t len = n->nwp - start;
        sbx_nav_awpt *w = &n->wp[start];
        for (i = 0; i < len / 2u; i++) {
            uint32_t t = w[i].pt;
            w[i].pt = w[len - 1u - i].pt;
            w[len - 1u - i].pt = t;
        }
        for (i = 0, k = len - 2u; i < k; i++, k--) {
            sbx_nav_awpt t = w[i];
            w[i].min_ft = w[k].min_ft;
            w[i].max_ft = w[k].max_ft;
            w[i].dir = w[k].dir;
            w[k].min_ft = t.min_ft;
            w[k].max_ft = t.max_ft;
            w[k].dir = t.dir;
        }
        for (i = 0; i + 1u < len; i++)
            w[i].dir = w[i].dir == 0 ? 0 : (unsigned char)(3 - w[i].dir);
    }
}

/* The pieces of one name (n of them, sorted), into stretches: from the ends inwards, then what goes round. */
static void join_airway(sbx_nav *n, edge *e, size_t ne, spoke *v)
{
    sbx_nav_airway *w = &n->aw[n->naw++];
    size_t i, k, first = n->nwp, nv = 0;
    int pass;
    memcpy(w->id, e[0].id, sizeof w->id);
    for (i = 0; i < ne; i++) {
        v[nv].pt = e[i].a;
        v[nv].to = e[i].z;
        v[nv++].e = i;
        v[nv].pt = e[i].z;
        v[nv].to = e[i].a;
        v[nv++].e = i;
    }
    qsort(v, nv, sizeof *v, by_spoke);
    for (pass = 0; pass < 3; pass++) {
        for (i = 0; i < nv; i = k) {
            size_t left = 0;
            for (k = i; k < nv && v[k].pt == v[i].pt; k++)
                left += !e[v[k].e].used;
            if (pass == 0 ? left == 1 && k - i == 1 : pass == 1 ? left % 2u == 1 : left > 0)
                stretch(n, e, v, nv, v[i].pt);
            if (pass == 2 && left > 2)
                k = i; /* there is more to do here */
        }
    }
    w->p = n->wp + first;
    w->n = n->nwp - first;
}

/* ---- the cut ---------------------------------------------------------------------------- */

typedef struct {
    const sbx_nav_pt *p;
    uint32_t i;
} sorted_pt;

static int by_pt(const void *x, const void *y)
{
    const sorted_pt *a = x, *b = y;
    int c = nav_pt_cmp(a->p, b->p);
    return c != 0 ? c : a->i < b->i ? -1 : a->i > b->i;
}

static int same_name(const sbx_nav_pt *a, const sbx_nav_pt *b)
{
    return a->kind == b->kind && strcmp(a->id, b->id) == 0 && strcmp(a->region, b->region) == 0 && strcmp(a->apt, b->apt) == 0;
}

typedef struct {
    sbx_nav_route r;
    size_t from;             /* its first leg in the set */
    size_t order;            /* as it came */
} sorted_route;

static int by_route(const void *x, const void *y)
{
    const sorted_route *a = x, *b = y;
    int c = nav_route_cmp(&a->r, &b->r);
    return c != 0 ? c : a->order < b->order ? -1 : a->order > b->order;
}

static int by_hold(const void *x, const void *y)
{
    const sbx_nav_hold *a = x, *b = y;
    int c = a->fix < b->fix ? -1 : a->fix > b->fix;
    if (c == 0) /* the lowest one first, and by the minute rather than by miles */
        c = a->min_ft < b->min_ft ? -1 : a->min_ft > b->min_ft;
    if (c == 0)
        c = a->miles < b->miles ? -1 : a->miles > b->miles;
    if (c == 0)
        c = a->minutes < b->minutes ? -1 : a->minutes > b->minutes;
    if (c == 0)
        c = a->inbound < b->inbound ? -1 : a->inbound > b->inbound;
    if (c == 0)
        c = (int)a->turn - (int)b->turn;
    if (c == 0)
        c = a->max_ft < b->max_ft ? -1 : a->max_ft > b->max_ft;
    return c != 0 ? c : a->kt < b->kt ? -1 : a->kt > b->kt;
}

typedef struct {             /* what one cut works with */
    sbx_navb *b;
    uint32_t centre;         /* NONE: everything */
    double radius, apt_nm;
    float *nm;               /* of each point, from the airport */
    unsigned char *keep;     /* of each point */
    uint32_t *map;           /* its number in the set */
} cutting;

static int near_airport(const cutting *c, uint32_t home)
{
    return home != NONE && (home == c->centre || (double)c->nm[home] <= c->apt_nm);
}

/* The points, in their order, each once. */
static int cut_points(const cutting *c, sbx_nav *n)
{
    const sbx_navb *b = c->b;
    size_t i, k, m = 0;
    sorted_pt *v;
    for (i = 0; i < b->pts.n; i++)
        m += c->keep[i];
    if (m > NAV_POINTS_MAX)
        return SBX_TOO_LARGE;
    v = malloc((m + 1u) * sizeof *v);
    n->pt = malloc((m + 1u) * sizeof *n->pt);
    if (v == NULL || n->pt == NULL) {
        free(v);
        return -1;
    }
    for (i = 0, k = 0; i < b->pts.n; i++) {
        if (c->keep[i]) {
            v[k].p = raw(b, i);
            v[k++].i = (uint32_t)i;
        }
    }
    qsort(v, m, sizeof *v, by_pt);
    for (i = 0; i < m; i++) {
        for (k = n->npt; k > 0 && same_name(&n->pt[k - 1u], v[i].p); k--)
            if (sbx_dist_nm(n->pt[k - 1u].pos, v[i].p->pos) < 0.05) /* the same point again */
                break;
        if (k > 0 && same_name(&n->pt[k - 1u], v[i].p)) {
            c->map[v[i].i] = (uint32_t)(k - 1u);
            continue;
        }
        c->map[v[i].i] = (uint32_t)n->npt;
        n->pt[n->npt] = *v[i].p;
        if (n->pt[n->npt].var == NO_VAR)
            n->pt[n->npt].var = (float)nav_var(n, n->pt[n->npt].pos);
        n->npt++;
    }
    free(v);
    return 0;
}

/* The routes and their legs: with the points' numbers here (cut_routes), and in the set (place_routes). */
static int cut_routes(const cutting *c, sbx_nav *n, sorted_route **out, size_t *nout)
{
    sbx_navb *b = c->b;
    size_t i, k, nr = 0, nl = 0;
    sorted_route *v;
    for (i = 0; i < b->routes.n; i++) {
        const raw_route *r = at(&b->routes, i);
        if (near_airport(c, raw_airport(b, r->apt))) {
            nr++;
            nl += r->nleg;
        }
    }
    if (nr > NAV_ROUTES_MAX || nl > NAV_LEGS_MAX)
        return SBX_TOO_LARGE;
    *out = v = malloc((nr + 1u) * sizeof *v);
    n->rt = malloc((nr + 1u) * sizeof *n->rt);
    n->leg = malloc((nl + 1u) * sizeof *n->leg);
    if (v == NULL || n->rt == NULL || n->leg == NULL)
        return -1;
    for (i = 0, nr = 0; i < b->routes.n; i++) {
        raw_route *r = at(&b->routes, i);
        uint32_t home = raw_airport(b, r->apt), from = NONE;
        if (!near_airport(c, home))
            continue;
        if (!r->done)
            resolve_route(b, r, raw(b, home)->pos);
        v[nr].r = r->r;
        v[nr].from = n->nleg;
        v[nr].order = i;
        for (k = 0; k < r->nleg; k++) {
            if (mend_leg(b, &r->leg[k], from, &n->leg[n->nleg + k]) != 0)
                break;
            from = n->leg[n->nleg + k].fix;
        }
        if (k < r->nleg)
            continue;
        for (k = 0; k < r->nleg; k++) {
            const sbx_nav_leg *l = &n->leg[n->nleg++];
            if (l->fix != NONE)
                c->keep[l->fix] = 1;
            if (l->rec != NONE)
                c->keep[l->rec] = 1;
            if (l->center != NONE)
                c->keep[l->center] = 1;
        }
        v[nr].r.nleg = r->nleg;
        v[nr++].r.apt = home;
    }
    *nout = nr;
    return 0;
}

static void place_routes(const cutting *c, sbx_nav *n, sorted_route *v, size_t nr)
{
    size_t i, k;
    for (i = 0; i < n->nleg; i++) {
        sbx_nav_leg *l = &n->leg[i];
        l->fix = l->fix != NONE ? c->map[l->fix] : NONE;
        l->rec = l->rec != NONE ? c->map[l->rec] : NONE;
        l->center = l->center != NONE ? c->map[l->center] : NONE;
    }
    for (i = 0; i < nr; i++)
        v[i].r.apt = c->map[v[i].r.apt];
    qsort(v, nr, sizeof *v, by_route);
    for (i = 0; i < nr; i++) {
        if (n->nrt > 0 && nav_route_cmp(&n->rt[n->nrt - 1u], &v[i].r) == 0)
            continue; /* there twice: the first one counts */
        n->rt[n->nrt] = v[i].r;
        n->rt[n->nrt++].leg = n->leg + v[i].from;
    }
    for (i = nr = 0; i < n->nrt; i++) { /* transitions to an approach that is not there lead nowhere */
        const sbx_nav_route *r = &n->rt[i];
        for (k = i; r->kind == SBX_NP_APPROACH && k + 1u < n->nrt && n->rt[k + 1u].apt == r->apt && strcmp(n->rt[k + 1u].id, r->id) == 0; k++)
            ;
        if (r->kind != SBX_NP_APPROACH || n->rt[k].part == SBX_NR_FINAL)
            n->rt[nr++] = *r;
    }
    n->nrt = nr;
}

static int cut_airways(const cutting *c, sbx_nav *n)
{
    const sbx_navb *b = c->b;
    size_t i, k, ne = 0, m = 0;
    edge *e;
    spoke *v;
    for (i = 0; i < b->pieces.n; i++)
        ne += ((const piece *)at(&b->pieces, i))->done == 2;
    e = malloc((ne + 1u) * sizeof *e);
    v = malloc((2u * ne + 1u) * sizeof *v);
    n->aw = malloc((ne + 1u) * sizeof *n->aw);
    n->wp = calloc(2u * ne + 1u, sizeof *n->wp);
    if (e == NULL || v == NULL || n->aw == NULL || n->wp == NULL) {
        free(e);
        free(v);
        return -1;
    }
    for (i = 0; i < b->pieces.n; i++) {
        const piece *p = at(&b->pieces, i);
        edge *g = &e[m];
        if (p->done != 2 || c->map[p->ia] == c->map[p->iz])
            continue;
        memcpy(g->id, p->id, sizeof g->id);
        g->a = c->map[p->ia];
        g->z = c->map[p->iz];
        g->dir = p->dir;
        g->min_ft = p->min_ft;
        g->max_ft = p->max_ft;
        g->used = 0;
        if (g->a > g->z) {
            uint32_t t = g->a;
            g->a = g->z;
            g->z = t;
            g->dir = g->dir == 0 ? 0 : (unsigned char)(3 - g->dir);
        }
        m++;
    }
    qsort(e, m, sizeof *e, by_edge);
    for (i = 0, ne = 0; i < m; i++) { /* the same piece again */
        edge *l = ne > 0 ? &e[ne - 1u] : NULL;
        if (l == NULL || strcmp(l->id, e[i].id) != 0 || l->a != e[i].a || l->z != e[i].z) {
            e[ne++] = e[i];
            continue;
        }
        if (l->min_ft == 0)
            l->min_ft = e[i].min_ft;
        if (l->max_ft < e[i].max_ft)
            l->max_ft = e[i].max_ft;
        if (l->dir != e[i].dir)
            l->dir = 0;
    }
    for (i = 0; i < ne; i = k) {
        for (k = i; k < ne && strcmp(e[k].id, e[i].id) == 0; k++)
            ;
        join_airway(n, e + i, k - i, v);
    }
    free(e);
    free(v);
    return n->nwp > NAV_WAYPTS_MAX ? SBX_TOO_LARGE : 0;
}

static int cut_holds(const cutting *c, sbx_nav *n)
{
    const sbx_navb *b = c->b;
    size_t i, k = 0;
    n->hold = malloc((b->holds.n + 1u) * sizeof *n->hold);
    if (n->hold == NULL)
        return -1;
    for (i = 0; i < b->holds.n; i++) {
        const raw_hold *h = at(&b->holds, i);
        uint32_t home = raw_airport(b, h->fix.apt), f, v[TIES];
        size_t ties;
        if (home != NONE || c->centre != NONE)
            f = nearest(b, &h->fix, "", raw(b, home != NONE ? home : c->centre)->pos, &ties);
        else /* no place to look around: the name and region have to mean one point */
            f = look(b, &h->fix, "", NULL, v) == 1u ? v[0] : LOST;
        if (!is_point(f) || !c->keep[f])
            continue;
        n->hold[n->nhold] = h->h;
        n->hold[n->nhold++].fix = c->map[f];
    }
    qsort(n->hold, n->nhold, sizeof *n->hold, by_hold);
    for (i = 0; i < n->nhold; i++)
        if (k == 0 || by_hold(&n->hold[k - 1u], &n->hold[i]) != 0)
            n->hold[k++] = n->hold[i];
    n->nhold = k;
    return k > NAV_HOLDS_MAX ? SBX_TOO_LARGE : 0;
}

static sbx_pt middle_of(const cutting *c)
{
    static const sbx_pt any = {0.0, 0.0};
    return c->centre != NONE ? raw(c->b, c->centre)->pos : any;
}

static int cut_mora(const cutting *c, sbx_nav *n)
{
    sbx_pt o = middle_of(c);
    double la = c->radius / 60.0, k = cos((fabs(o.lat) + la) * 3.14159265358979323846 / 180.0), lo;
    int r, l, any = 0;
    if (c->b->mora == NULL)
        return 0;
    lo = fabs(o.lat) + la < 89.0 && la / k < 179.0 ? la / k : 180.0;
    n->mora_lat = (int)floor(o.lat - la > -90 ? o.lat - la : -90);
    r = (int)floor(o.lat + la < 89 ? o.lat + la : 89);
    n->mora_nlat = r - n->mora_lat + 1;
    n->mora_lon = lo < 180 ? (int)floor(sbx_angle(0, o.lon - lo)) : -180;
    n->mora_nlon = lo < 180 ? (int)ceil(2.0 * lo) + 1 : 360;
    n->mora_lon = n->mora_lon >= 180 ? -180 : n->mora_lon;
    n->mora_nlon = n->mora_nlon > 360 ? 360 : n->mora_nlon;
    n->mora = malloc((size_t)(n->mora_nlat * n->mora_nlon) * sizeof *n->mora);
    if (n->mora == NULL)
        return -1;
    for (r = 0; r < n->mora_nlat; r++) {
        for (l = 0; l < n->mora_nlon; l++) {
            uint16_t v = c->b->mora[(n->mora_lat + 90 + r) * 360 + (n->mora_lon + 180 + l) % 360];
            n->mora[r * n->mora_nlon + l] = v;
            any |= v;
        }
    }
    if (!any) {
        free(n->mora);
        n->mora = NULL;
        n->mora_nlat = n->mora_nlon = n->mora_lat = n->mora_lon = 0;
    }
    return 0;
}

/* One set, with these radii. 0, SBX_TOO_LARGE or -1. */
static int cut_out(const cutting *c, sbx_nav **out)
{
    sbx_navb *b = c->b;
    sbx_nav *n = nav_new();
    sorted_route *v = NULL;
    size_t i, nr = 0;
    int rc;
    if (n == NULL)
        return -1;
    memcpy(n->about.cycle, b->cycle, sizeof n->about.cycle);
    memcpy(n->about.from, b->from, sizeof n->about.from);
    memcpy(n->about.to, b->to, sizeof n->about.to);
    memcpy(n->about.source, b->source, sizeof n->about.source);
    if (c->centre != NONE)
        memcpy(n->about.icao, raw(b, c->centre)->id, sizeof n->about.icao - 1u);
    n->about.radius_nm = (unsigned)c->radius;
    n->about.apt_nm = (unsigned)c->apt_nm;
    for (i = 0; i < b->pts.n; i++) {
        const sbx_nav_pt *p = raw(b, i);
        uint32_t home = b->home[i];
        int inside = (double)c->nm[i] <= c->radius, own = near_airport(c, home);
        if (p->kind == SBX_NV_AIRPORT)
            c->keep[i] = home == i && (inside || own); /* one airport for a name */
        else if (p->apt[0] == '\0' || p->kind == SBX_NV_VOR || p->kind == SBX_NV_DME || p->kind == SBX_NV_NDB)
            c->keep[i] = (unsigned char)(inside || (own && p->apt[0] != '\0'));
        else
            c->keep[i] = (unsigned char)own;
    }
    for (i = 0; i < b->pieces.n; i++) {
        piece *p = at(&b->pieces, i);
        if (p->done == 0)
            resolve_piece(b, p);
        p->done = 1;
        if (!is_point(p->ia) || !((double)c->nm[p->ia] <= c->radius || (double)c->nm[p->iz] <= c->radius))
            continue;
        p->done = 2; /* in this cut */
        c->keep[p->ia] = c->keep[p->iz] = 1;
    }
    rc = cut_routes(c, n, &v, &nr);
    if (rc == 0)
        rc = cut_points(c, n);
    if (rc == 0) {
        place_routes(c, n, v, nr);
        rc = cut_airways(c, n);
    }
    free(v);
    if (rc == 0 && !(nav_points_ok(n) && nav_airways_ok(n) && nav_routes_ok(n)))
        rc = SBX_TOO_LARGE;
    if (rc == 0)
        rc = cut_holds(c, n);
    if (rc == 0)
        rc = cut_mora(c, n);
    if (rc == 0)
        rc = nav_index(n);
    if (rc == 0)
        rc = nav_spaces_cut(&b->spaces, middle_of(c), c->radius, n);
    if (rc != 0) {
        sbx_nav_drop(n);
        return rc;
    }
    nav_count(n);
    *out = n;
    return 0;
}

/* ---- what was lost ------------------------------------------------------------------------ */

static void tell(const cutting *c, sbx_issues *is)
{
    const sbx_navb *b = c->b;
    text_lang lang = sbx_issues_lang(is);
    size_t i, k, j;
    if (b->odd > 0)
        sbx_issue_add(is, SBX_WARN, 0, -1, -1, TNL(lang, sweatbox_nav_odd_points, b->odd), (unsigned)b->odd);
    if (!b->spaces.have)
        sbx_issue_add(is, SBX_INFO, 0, -1, -1, "%s", TL(lang, sweatbox_nav_no_airspaces));
    for (i = 0; i < b->routes.n; i++) {
        const raw_route *r = at(&b->routes, i);
        const sbx_navb_leg *s = r->leg;
        uint32_t from = NONE;
        sbx_nav_leg l;
        char name[16];
        if (!near_airport(c, raw_airport(b, r->apt)))
            continue;
        snprintf(name, sizeof name, "%s%s%s", r->r.id, r->r.trans[0] != '\0' ? "." : "", r->r.trans);
        for (k = 0; k < r->nleg && mend_leg(b, &s[k], from, &l) == 0; k++)
            from = l.fix;
        if (k < r->nleg) {
            const char *lost = s[k].leg.fix == LOST ? s[k].fix.id : s[k].leg.rec == LOST ? s[k].rec.id : s[k].leg.center == LOST ? s[k].center.id : "";
            if (lost[0] != '\0')
                sbx_issue_add(is, SBX_WARN, 0, -1, -1, TL(lang, sweatbox_nav_route_no_point), name, r->apt, lost);
            else
                sbx_issue_add(is, SBX_WARN, 0, -1, -1, TL(lang, sweatbox_nav_route_not_whole), name, r->apt);
            continue;
        }
        for (k = 0; k < r->nleg; k++) {
            for (j = 0; j < k && (s[j].leg.rec != LOST || strcmp(s[j].rec.id, s[k].rec.id) != 0); j++)
                ;
            if (s[k].leg.rec == LOST && j == k) /* once for each name */
                sbx_issue_add(is, SBX_WARN, 0, -1, -1, TL(lang, sweatbox_nav_no_navaid), name, r->apt, s[k].rec.id);
        }
    }
}

/* ---- making it ------------------------------------------------------------------------------ */

static int make(cutting *c, const sbx_nav **out, buf *file)
{
    for (;;) {
        sbx_nav *n = NULL;
        double by = 0.7;
        int rc = cut_out(c, &n);
        if (rc == 0) {
            buf_reset(file);
            rc = nav_put(n, file);
            by = 0.95 * sqrt((double)SBX_NAV_FILE_MAX / (double)(file->len + 1u));
            if (rc == 0 && file->len <= SBX_NAV_FILE_MAX) {
                *out = n;
                return 0;
            }
            sbx_nav_drop(n);
        }
        if (rc != 0 && rc != SBX_TOO_LARGE)
            return -1;
        if (c->radius <= 20 || c->centre == NONE)
            return SBX_TOO_LARGE;
        by = by < 0.5 ? 0.5 : by > 0.95 ? 0.95 : by;
        c->radius = floor(c->radius * by / 10.0) * 10.0;
        c->apt_nm = floor(c->apt_nm * by / 5.0) * 5.0;
        c->apt_nm = c->apt_nm < c->radius ? c->apt_nm : c->radius;
    }
}

int sbx_navb_make(sbx_navb *b, const sbx_navb_cut *cut, const sbx_nav **out, sbx_issues *issues, text_lang lang, char *err, size_t cap)
{
    cutting c;
    char icao[6];
    size_t i;
    buf file;
    const sbx_nav *n = NULL;
    int rc = -1, all;
    double wanted;
    *out = NULL;
    memset(&c, 0, sizeof c);
    c.b = b;
    if (hash_names(b) != 0) {
        text_snprintf(err, cap, "%s", TL(lang, sweatbox_nav_no_memory));
        return -1;
    }
    all = cut->icao == NULL || cut->icao[0] == '\0';
    c.centre = !all && take_name(icao, sizeof icao, cut->icao, 100) == 0 ? raw_airport(b, icao) : NONE;
    if (!all && (c.centre == NONE || strlen(icao) > 4)) {
        char q[48];
        text_snprintf(err, cap, TL(lang, sweatbox_nav_no_airport), sbxt_quote(slice_cstr(cut->icao), q, sizeof q));
        return -1;
    }
    c.radius = all ? WORLD_NM : cut->radius_nm != 0 ? cut->radius_nm : RADIUS_NM;
    c.radius = c.radius > WORLD_NM ? WORLD_NM : c.radius;
    c.apt_nm = all ? WORLD_NM : cut->apt_nm != 0 ? cut->apt_nm : APT_NM;
    c.apt_nm = c.apt_nm > c.radius ? c.radius : c.apt_nm;
    wanted = c.radius;
    c.nm = malloc((b->pts.n + 1u) * sizeof *c.nm);
    c.keep = malloc(b->pts.n + 1u);
    c.map = malloc((b->pts.n + 1u) * sizeof *c.map);
    buf_init(&file, 2u * SBX_NAV_FILE_MAX);
    if (c.nm != NULL && c.keep != NULL && c.map != NULL) {
        for (i = 0; i < b->pts.n; i++)
            c.nm[i] = all ? 0.0f : (float)sbx_dist_nm(raw(b, c.centre)->pos, raw(b, i)->pos);
        rc = make(&c, &n, &file);
    }
    if (rc == 0) {
        sbx_nav_drop(n);
        rc = sbx_nav_read(buf_slice(&file), out, lang, err, cap);
        if (rc == 0 && issues != NULL)
            tell(&c, issues);
        if (rc == 0 && c.radius < wanted)
            sbx_issue_add(issues, SBX_INFO, 0, -1, -1, TL(sbx_issues_lang(issues), sweatbox_nav_smaller), (unsigned)c.radius, (unsigned)c.apt_nm);
    } else {
        text_snprintf(err, cap, "%s", rc == SBX_TOO_LARGE ? TL(lang, sweatbox_nav_too_much) : TL(lang, sweatbox_nav_no_memory));
        rc = -1;
    }
    buf_free(&file);
    free(c.nm);
    free(c.keep);
    free(c.map);
    return rc;
}

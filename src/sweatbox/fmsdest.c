/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* How a flight ends. An airport that somebody works is an instructor's business: an arrival
 * waits there for its approach. At any other airport nobody controls it: it gets the
 * arrival and the approach that fit, comes down in time, lands, and leaves the session.
 * And whatever flies on without anybody leading it leaves once it is far away. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/fms.h"
#include "text/sweatbox.h"

#define AWAY_NM 250.0      /* from every airport of the session: a flight that nobody leads ends there, */
#define ALONE_S 900.0      /* after so long */
#define DOWN_NM 170.0      /* so far before its destination it looks for where to begin its descent */
#define VECTORS_S FMS_VECTORS_S

/* ---- where ---------------------------------------------------------------------------- */

/* The only airport may have no name: then every flight goes to it. */
static int nameless(const sbx_sim *s) { return s->nfield == 1u && sim_field_of(s, s->primary)->apt.icao[0] == '\0'; }

int fms_elsewhere(const sbx_sim *s, const ac *c, const fplan *p)
{
    return p != NULL && p->arr[0] != '\0' && sim_have(s) && !nameless(s) && !sim_worked(s, c, p->arr);
}

int fms_not_here(const sbx_sim *s, const fplan *p)
{
    return p != NULL && p->arr[0] != '\0' && sim_have(s) && s->f->apt.icao[0] != '\0' && !sbxt_ieq(slice_cstr(p->arr), s->f->apt.icao);
}

/* The airport it goes to, when it is one of the session; or NULL. */
static const sbx_field *arrives_at(const sbx_sim *s, const fplan *p)
{
    int k = sim_slot(s, p->arr);
    return k >= 0 ? sim_field_of(s, (unsigned)k) : nameless(s) ? sim_field_of(s, s->primary) : NULL;
}

double fms_field(const sbx_sim *s, const ac *c, const fplan *p)
{
    const sbx_field *to = arrives_at(s, p);
    if (p->there.kind == 0 || (to != NULL && !fms_elsewhere(s, c, p)))
        return to != NULL ? to->apt.field_ft : sim_field(s);
    if (p->arr[0] == '\0')
        return sim_field(s);
    return p->rwy.kind != 0 && fabsf(p->rwy.elev_ft) > 0.0f ? (double)p->rwy.elev_ft : (double)p->there.elev_ft;
}

double fms_ground(const sbx_sim *s, const ac *c)
{
    double there, here;
    if (c->plan == NULL || !fms_not_here(s, c->plan) || c->plan->there.kind == 0)
        return sim_field(s);
    there = sbx_dist_nm(c->pub.pos, c->plan->there.pos);
    here = sbx_dist_nm(c->pub.pos, s->f->g.pl.o);
    if (there < 50.0 && there < here)
        return fms_field(s, c, c->plan);
    if (here < 50.0)
        return sim_field(s);
    return fmin(sim_field(s), fms_field(s, c, c->plan)); /* between the two the lower one: no step up on the way out */
}

/* ---- the arrival and the approach that nobody will say ----------------------------------- */

static const sbx_nav_pt *last_fix(const fdraft *d)
{
    size_t i;
    for (i = d->n; i-- > 0;)
        if (fleg_ends_at_fix(&d->v[i]))
            return &d->v[i].fix;
    return NULL;
}

/* The way of an arrival to a runway, by itself. trans "": without one. 0, or -1: it is not for that runway. */
static int star_alone(sbx_sim *s, const fplan *h, const char *id, const char *trans, const char *rw, fdraft *e)
{
    fdraft_init(e, NULL);
    e->h = *h;
    e->h.v = NULL;
    e->h.n = 0;
    if (froute_star(s, e, id, trans, rw) == 0 && !e->err && e->n > 0)
        return 0;
    fdraft_free(e);
    return -1;
}

/* Where one can land there: the best approach of each runway, and those that are for none. */
typedef struct {
    const sbx_nav_route *f;
    const sbx_nav_pt *rwy;   /* NULL: not known, or for none */
    double x;                /* how good that is by itself: less is better */
    size_t i;                /* of two that are as good the first one */
} landing;
typedef struct {
    landing *v;              /* the best first */
    size_t n;
} landings;

static int by_worth(const void *x, const void *y)
{
    const landing *a = x, *b = y;
    return a->x < b->x ? -1 : a->x > b->x ? 1 : a->i < b->i ? -1 : a->i > b->i;
}

static landings all_landings(sbx_sim *s, const fplan *h)
{
    const sbx_nav_route *r;
    size_t i, k = sbx_nav_routes_from(s->nav, h->arr, SBX_NP_APPROACH, "", &r);
    landings o;
    o.n = 0;
    o.v = malloc((k + 1u) * sizeof *o.v);
    for (i = 0; o.v != NULL && i < k && !nav_spend(s, 2); i++) {
        landing *z = &o.v[o.n];
        uint32_t at;
        int rank = 0;
        if (r[i].part != SBX_NR_FINAL || (r[i].rwy[0] != '\0' && fapp_best(s, h->arr, r[i].rwy, &rank) != &r[i]))
            continue; /* each runway once */
        z->f = &r[i];
        z->rwy = NULL;
        z->x = rank * 8.0;
        if (r[i].rwy[0] != '\0' && (at = fnav_find(s, r[i].rwy, h->there.pos, h->arr, 1u << SBX_NV_RUNWAY)) != SBX_NAV_NONE)
            z->rwy = sbx_nav_point(s->nav, at);
        if (z->rwy != NULL && z->rwy->length_ft > 0.0f)
            z->x += z->rwy->length_ft < 5000.0f ? 100.0 : -8.0 * fmin((double)z->rwy->length_ft, 12000.0) / 1000.0;
        if (z->rwy != NULL) {
            air_rwy a;
            air_runway_at(s, z->rwy->pos, (double)z->rwy->elev_ft, (double)z->rwy->course + (double)z->rwy->var, &a);
            z->x += air_costs(&a);
        }
        z->i = o.n++;
    }
    if (o.n > 1)
        qsort(o.v, o.n, sizeof *o.v, by_worth);
    return o;
}

/* What is best for that arrival (id "": none; the route ends at `from` then): the runway with its approach. Less is better; < 1e8.
 * Whatever does not fit makes it worse: only those that are good enough by themselves are looked at. below: a result that is not less
 * than that is of no use. */
static double best_runway(sbx_sim *s, const landings *all, const fplan *h, const char *id, const char *trans, const sbx_nav_pt *from, const char *only,
                          double below, const sbx_nav_route **out)
{
    size_t i, first = 0;
    double best = 1e9;
    int circling;
    *out = NULL;
    for (circling = 0; circling < 2 && *out == NULL; circling++) /* an approach that is for no runway only when there is nothing else */
        for (i = 0; i < all->n; i++) {
            const landing *z = &all->v[i];
            const sbx_nav_route *f = z->f;
            const sbx_nav_pt *end = from;
            double x = z->x;
            fdraft e;
            if ((f->rwy[0] == '\0') != circling || (only[0] != '\0' && strcmp(f->rwy, only) != 0) || nav_spend(s, 10))
                continue;
            if (x > below + 1e-6)
                return best;
            if (x > best)
                break;
            fdraft_init(&e, NULL);
            if (id[0] != '\0' && star_alone(s, h, id, trans, f->rwy, &e) != 0) {
                x += 1000.0;
                if (star_alone(s, h, id, trans, "", &e) != 0)
                    fdraft_init(&e, NULL);
            }
            if (e.n > 0)
                end = last_fix(&e);
            if (e.n == 0 || !fapp_joins(s, h->arr, f, &e)) {
                x += 60.0;
                if (z->rwy != NULL && end != NULL)
                    x += 0.3 * fabs(sbx_angle(sbx_bearing(end->pos, h->there.pos), (double)z->rwy->course + (double)z->rwy->var));
            }
            fdraft_free(&e);
            if (x < best || (x <= best && z->i < first)) {
                best = x;
                first = z->i;
                *out = f;
            }
        }
    return best;
}

/* An arrival that goes on from the last fix of the route. */
static int find_star(sbx_sim *s, const landings *all, const fdraft *d, const char *only, char id[8], char trans[6])
{
    const sbx_nav_route *r, *f;
    const sbx_nav_pt *from = last_fix(d);
    size_t i, j, k = sbx_nav_routes_from(s->nav, d->h.arr, SBX_NP_STAR, "", &r);
    double best = 1e9;
    id[0] = trans[0] = '\0';
    if (from == NULL)
        return -1;
    for (i = 0; i < k && !nav_spend(s, 5u * r[i].nleg); i++) {
        const char *tr = r[i].part == SBX_NR_ENROUTE ? r[i].trans : "";
        if (r[i].part == SBX_NR_RUNWAY)
            continue;
        for (j = 0; j < r[i].nleg; j++) {
            const sbx_nav_pt *q = r[i].leg[j].fix != SBX_NAV_NONE ? sbx_nav_point(s->nav, r[i].leg[j].fix) : NULL;
            double x = (r[i].part == SBX_NR_ENROUTE ? 0.0 : 20.0) + (double)j * 15.0;
            if (q == NULL || (!fms_same_place(q, from) && !(d->n > 0 && from == &d->v[d->n - 1u].fix && froute_means(d, d->n - 1u, q))))
                continue;
            x += best_runway(s, all, &d->h, r[i].id, tr, from, only, best - x, &f);
            if (x < best) {
                best = x;
                copy_str(id, 8, r[i].id);
                copy_str(trans, 6, tr);
            }
            break;
        }
    }
    return id[0] != '\0' ? 0 : -1;
}

/* The arrival behind the route, from its last fix on. */
static void add_star(sbx_sim *s, fdraft *d, const char *id, const char *trans, const char *rw)
{
    const sbx_nav_pt *from = last_fix(d);
    fdraft e;
    size_t i, k;
    if (from == NULL || (star_alone(s, &d->h, id, trans, rw, &e) != 0 && star_alone(s, &d->h, id, trans, "", &e) != 0))
        return;
    for (k = 0; k < e.n; k++)
        if (fleg_ends_at_fix(&e.v[k]) && (fms_same_place(&e.v[k].fix, from) || (from == &d->v[d->n - 1u].fix && froute_means(d, d->n - 1u, &e.v[k].fix))))
            break;
    if (k < e.n) {
        while (d->n > 0 && !fleg_ends_at_fix(&d->v[d->n - 1u]))
            fdraft_cut(d, d->n - 1u, d->n);
        d->v[d->n - 1u].gap = 0;
        d->v[d->n - 1u].fix = e.v[k].fix;
        if (e.v[k].d.alt != SBX_ALT_NONE) {
            d->v[d->n - 1u].d.alt = e.v[k].d.alt;
            d->v[d->n - 1u].d.alt1 = e.v[k].d.alt1;
            d->v[d->n - 1u].d.alt2 = e.v[k].d.alt2;
        }
        for (i = k + 1u; i < e.n; i++) {
            fleg *z = fdraft_add(d, d->n);
            if (z != NULL)
                *z = e.v[i];
        }
        copy_str(d->h.star, sizeof d->h.star, e.h.star);
        copy_str(d->h.star_trans, sizeof d->h.star_trans, e.h.star_trans);
    }
    fdraft_free(&e);
}

/* Nobody gives vectors there: "outbound until told", with the way back behind it, is left out of the arrival and the approach. */
static void no_open(fdraft *d)
{
    size_t i;
    for (i = d->n; i-- > 0;)
        if ((d->v[i].sec == FSEC_STAR || d->v[i].sec == FSEC_APPROACH) && fleg_open(&d->v[i]))
            fdraft_cut(d, i, i + 1u);
}

void fdest_goes_to(sbx_sim *s, fdraft *d, const char *airport)
{
    fplan *h = &d->h;
    const sbx_field *f;
    uint32_t at;
    if (airport != NULL) {
        copy_upper(h->arr, sizeof h->arr, strlen(airport) < sizeof h->arr ? airport : "");
        h->star[0] = h->star_trans[0] = h->app[0] = h->app_trans[0] = h->app_type = h->rwy_arr[0] = '\0';
        memset(&h->rwy, 0, sizeof h->rwy);
    }
    memset(&h->there, 0, sizeof h->there);
    if (h->arr[0] == '\0')
        return;
    if (s->nav != NULL && (at = fnav_find(s, h->arr, s->f->g.pl.o, NULL, 1u << SBX_NV_AIRPORT)) != SBX_NAV_NONE)
        h->there = *sbx_nav_point(s->nav, at);
    else if ((f = arrives_at(s, h)) != NULL) { /* the data may not have an airport of the session */
        h->there.kind = SBX_NV_AIRPORT;
        copy_str(h->there.id, sizeof h->there.id, h->arr);
        h->there.pos = f->g.pl.o;
        h->there.elev_ft = (float)f->apt.field_ft;
        h->there.var = (float)fms_var_at(s, f);
    }
}

int fdest_is_airport(const fplan *h, const fleg *l)
{
    return l->fix.kind == SBX_NV_AIRPORT && h->there.kind != 0 && !fleg_is_hold(l) && fleg_ends_at_fix(l) && fms_same_place(&l->fix, &h->there);
}

void fdest_complete(sbx_sim *s, const ac *c, fdraft *d, fms_answer *a)
{
    text_lang l = s->cfg.lang;
    const sbx_nav_route *f = NULL;
    char id[8], trans[6], only[4];
    landings all;
    size_t i;
    if (s->nav == NULL || d->err)
        return;
    fdest_goes_to(s, d, NULL);
    if (!fms_elsewhere(s, c, &d->h))
        return;
    for (i = 0; i < d->n; i++)
        if (d->v[i].sec == FSEC_APPROACH || d->v[i].sec == FSEC_MISSED) {
            fdraft_cut(d, i, d->n);
            break;
        }
    d->h.app[0] = d->h.app_trans[0] = d->h.app_type = '\0';
    memset(&d->h.rwy, 0, sizeof d->h.rwy);
    if (d->h.there.kind == 0) {
        fms_note(a, TL(l, sweatbox_fms_no_destination), d->h.arr);
        return;
    }
    copy_str(only, sizeof only, d->h.rwy_arr);
    copy_str(id, sizeof id, d->h.star);
    copy_str(trans, sizeof trans, d->h.star_trans);
    all = all_landings(s, &d->h);
    if (id[0] != '\0') {
        fdraft e;
        (void)best_runway(s, &all, &d->h, id, trans, last_fix(d), only, 1e9, &f);
        if (f == NULL && only[0] != '\0')
            (void)best_runway(s, &all, &d->h, id, trans, last_fix(d), "", 1e9, &f);
        if (f != NULL && f->rwy[0] != '\0' && star_alone(s, &d->h, id, trans, f->rwy, &e) == 0) { /* it fits itself to the runway */
            fdraft_free(&e);
            (void)froute_star(s, d, id, trans, f->rwy);
        }
    } else {
        if (find_star(s, &all, d, only, id, trans) == 0) {
            (void)best_runway(s, &all, &d->h, id, trans, last_fix(d), only, 1e9, &f);
            if (f != NULL)
                add_star(s, d, id, trans, f->rwy);
        }
        if (f == NULL)
            (void)best_runway(s, &all, &d->h, "", "", last_fix(d), only, 1e9, &f);
        if (f == NULL && only[0] != '\0')
            (void)best_runway(s, &all, &d->h, "", "", last_fix(d), "", 1e9, &f);
    }
    free(all.v);
    if (f != NULL) {
        no_open(d);
        fapp_append(s, d, d->h.arr, f);
        no_open(d);
        return;
    }
    fms_note(a, TL(l, sweatbox_fms_no_landing), d->h.arr);
    while (d->n > 0 && (fleg_open(&d->v[d->n - 1u]) || fleg_is_hold(&d->v[d->n - 1u])))
        fdraft_cut(d, d->n - 1u, d->n);
    if (d->n > 0 && fleg_ends_at_fix(&d->v[d->n - 1u]) && fms_same_place(&d->v[d->n - 1u].fix, &d->h.there))
        return;
    {
        fleg to = fleg_to(&d->h.there, d->n > 0 && fleg_ends_at_fix(&d->v[d->n - 1u]) ? SBX_PT_TF : SBX_PT_DF, FSEC_ENROUTE, ""), *z;
        if (d->n > 0)
            d->v[d->n - 1u].gap = 0;
        z = fdraft_add(d, d->n);
        if (z != NULL)
            *z = to;
    }
}

/* ---- down ------------------------------------------------------------------------------------ */

double fms_down_to(const sbx_sim *s, const ac *c, size_t end, int away)
{
    const fplan *p = c->plan;
    size_t i;
    double nm = 0.0, up = 1e9, least = away ? -1.0 : fms_via_end(c, 0);
    const sbx_field *to = arrives_at(s, p);
    for (i = (size_t)c->fms.leg; i < end && i <= p->app_at; i++) /* the approach's own altitudes come with its clearance */
        if (p->v[i].d.alt == SBX_ALT_AT || p->v[i].d.alt == SBX_ALT_BELOW || p->v[i].d.alt == SBX_ALT_BETWEEN)
            up = fmin(up, fmax(p->v[i].d.alt1, least));
    i = end - 1u;
    while (i > (size_t)c->fms.leg && !fleg_ends_at_fix(&p->v[i]))
        i--;
    if (fleg_ends_at_fix(&p->v[i]))
        nm = sbx_dist_nm(p->v[i].fix.pos, away ? p->there.pos : to != NULL ? to->g.pl.o : s->f->g.pl.o);
    return fmin(fmax(ceil((fms_field(s, c, p) + 3000.0 + 250.0 * nm) / 1000.0) * 1000.0, least), up);
}

void fms_down_in_time(sbx_sim *s, ac *c)
{
    fmsstate *f = &c->fms;
    const fplan *p = c->plan;
    size_t end;
    double left, low;
    int away;
    if (p == NULL || c->nav != NAV_FMS || f->around || f->vnav == VNAV_GLIDE || (size_t)f->leg >= p->n)
        return;
    away = fms_elsewhere(s, c, p) && p->there.kind != 0;
    if (f->filed == FFILED_DOWN && (!away || p->app_at >= p->n))
        return;
    end = p->missed_at < p->n ? p->missed_at : p->n;
    if ((!away && f->filed != FFILED_UP) || fms_climbing(&p->v[f->leg]) || (size_t)f->leg >= end)
        return;
    left = away && p->app_at < p->n ? fms_to_runway(c) : fms_ahead(c, end - 1u);
    if (left < 0.0 || left > DOWN_NM * NM_FT)
        return;
    f->unable = 0;
    if (away && p->app_at < p->n) {
        f->level = c->hold_alt;
        f->vnav = VNAV_GLIDE;
        f->tan_gp = 0.0;
        if (f->filed != FFILED_NO)
            f->filed = FFILED_DOWN;
        return;
    }
    low = fms_down_to(s, c, end, away);
    f->filed = FFILED_DOWN;
    if (low >= c->hold_alt)
        return;
    f->level = c->hold_alt;
    c->hold_alt = low;
    f->top = 0.0;
    f->vnav = VNAV_VIA;
}

/* ---- the end ------------------------------------------------------------------------------------ */

int fms_there(sbx_sim *s, ac *c, int ended)
{
    const fplan *p = c->plan;
    size_t leg = c->fms.leg > 0 ? (size_t)c->fms.leg : 0;
    int here = ended;
    if (c->dead)
        return 1;
    if (!fms_elsewhere(s, c, p) || p->there.kind == 0 || c->fms.around)
        return 0;
    if (p->app_at < p->n) {
        double to = leg >= p->faf ? fms_to_runway(c) : -1.0;
        here |= (p->map < p->n && leg > p->map) || (to >= 0.0 && to < 0.2 * NM_FT);
    } else
        here |= leg + 1u >= p->n && sbx_dist_nm(c->pub.pos, p->there.pos) < 1.0;
    if (!here || sbx_dist_nm(c->pub.pos, p->there.pos) > 8.0)
        return 0;
    c->dead = 1;
    sim_say(s, SBX_SAY_NOTICE, c, TL(s->cfg.lang, sweatbox_notice_landed_elsewhere), p->arr);
    return 1;
}

void fms_adrift(sbx_sim *s, ac *c)
{
    fmsstate *f = &c->fms;
    const fplan *p = c->plan;
    int alone;
    if (c->dead || c->pub.on_ground || p == NULL)
        return;
    alone = c->nav == NAV_HEADING ? f->loose && !c->told_hdg && c->man == MAN_NONE
                                  : c->nav == NAV_FMS && (size_t)f->leg < p->n && fleg_open(&p->v[f->leg]) && p->v[f->leg].via[0] != '\0' && f->wait_s >= VECTORS_S;
    if (alone && c->nav == NAV_HEADING)
        f->wait_s = fmin(f->wait_s + DT, 1e6);
    if (!alone || f->wait_s < ALONE_S || sim_miles_to_any(s, c->pub.pos) < AWAY_NM)
        return;
    c->dead = 1;
    sim_say(s, SBX_SAY_NOTICE, c, "%s", TL(s->cfg.lang, sweatbox_notice_left_area));
}

int fms_end_hold(const sbx_sim *s, const ac *c, size_t done, fleg *out)
{
    const fplan *p = c->plan;
    const fleg *l = &p->v[done];
    if (!sim_worked(s, c, p->arr) || l->gap == FGAP_TOLD ||
        (l->gap == FGAP_NONE && done + 1u < p->n) || !fleg_ends_at_fix(l) || fleg_is_hold(l) || (c->fms.around ? l->sec != FSEC_MISSED : l->sec >= FSEC_APPROACH))
        return 0;
    *out = fms_hold_at(s, &l->fix, NULL, l->ends >= 0.0f ? (double)l->ends : air_way(c));
    out->sec = l->sec;
    return 1;
}

/* A departure ends with "expect vectors", and nobody gives any: on along the plan. */
void fms_no_vectors(sbx_sim *s, ac *c)
{
    fmsstate *f = &c->fms;
    const fleg *l;
    char at[12];
    if ((f->told & FTOLD_WAITS) == 0 || (size_t)f->leg >= c->plan->n || !fleg_open(&c->plan->v[f->leg]))
        return;
    l = &c->plan->v[f->leg];
    f->wait_s = fmin(f->wait_s + DT, 1e6);
    if (f->wait_s < VECTORS_S || f->wait_s >= VECTORS_S + DT || l->sec != FSEC_SID || l->via[0] == '\0')
        return;
    if (fms_on_course(s, c, at) == 0)
        sim_report(s, c, TL(s->cfg.lang, sweatbox_fmsreport_on_course), at);
}

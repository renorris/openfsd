/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Aircraft on the ground: along a way (taxi, lining up, leaving a runway) or
 * along a runway (takeoff and landing roll). */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "sweatbox/fms.h"
#include "text/sweatbox.h"

#define SPEED_UP_FT 2.0   /* ft/s2 when taxiing */
#define HARD_FT 8.0       /* ft/s2: as hard as it brakes when it has to */
#define STILL 0.05        /* ft/s: stands */
#define LANDS_S 4.4       /* so many seconds behind where the glide path ends it looks for a way off: it has floated, and rolled a second */

double ac_fps(const ac *c)
{
    return c->pub.gs_kt * KT;
}

double stop_ft(double fps, double rate)
{
    return fps * fps / (2.0 * rate);
}

/* Fastest at the end of a step from which it still stops d feet on. */
static double brake_to(double v, double d, double rate)
{
    double q;
    if (d <= 0.0)
        return 0.0;
    q = DT * DT / 4.0 - 2.0 * (v * DT / 2.0 - d) / rate;
    if (q <= 0.0)
        return 0.0;
    q = rate * (sqrt(q) - DT / 2.0);
    return q > 0.0 ? q : 0.0;
}

static int holds(const ac *c, unsigned i)
{
    const wayhold *h = &c->way->hold[i];
    if (!(c->held & (1u << i)))
        return 0;
    if ((h->flags & H_DEPARTURE) && (c->line_up || c->pub.cleared_takeoff))
        return 0;
    if ((h->flags & H_CLEAR) && c->no_stop)
        return 0;
    return 1;
}

int next_hold(const ac *c)
{
    unsigned i;
    if (c->way == NULL)
        return -1;
    for (i = 0; i < c->way->nhold; i++)
        if (holds(c, i) && c->way->hold[i].s >= c->s - 1.0)
            return (int)i;
    return -1;
}

int at_hold(const ac *c)
{
    int i = next_hold(c);
    return i >= 0 && ac_fps(c) < STILL && c->way->hold[i].s - c->s < 1.0 ? i : -1;
}

void ground_no_way(ac *c)
{
    way_drop(c->way);
    c->way = NULL;
    c->s = 0.0;
    c->wi = 0;
    c->held = 0;
    c->off.x = c->off.y = 0.0;
    c->gap_s = -1.0;
    c->behind = 0;
    c->pushed = 0;
}

void ground_drive(sbx_sim *s, ac *c, way *w)
{
    unsigned i;
    ground_no_way(c);
    c->way = w;
    if (w->no == 0) /* else it has its number since it was looked for: ground_ahead */
        w->no = ++s->ways;
    for (i = 0; i < w->nhold; i++)
        c->held |= w->hold[i].flags & H_LET ? 0 : 1u << i;
    c->off.x = c->p.x - w->p[0].p.x;
    c->off.y = c->p.y - w->p[0].p.y;
    c->stop = 0;
    c->at_park = -1;
    c->pause_s = 0.0;
    memset(c->pass, 0, sizeof c->pass);
    c->wait_s = 0.0;
    c->told_stuck = 0;
    if (w->req.rw_surf < 0) { /* else it is still about the runway it has landed on */
        c->rw_surf = w->dep_surf;
        c->rw_end = w->dep_end;
    }
}

void ground_make_req(const sbx_sim *s, const ac *c, wayreq *r)
{
    memset(r, 0, sizeof *r);
    r->kind = W_TAXI;
    r->ends = use_ends(s, c->slot);
    r->from.p = c->p;
    r->from.h = c->pub.hdg;
    r->v = ac_fps(c);
    r->surf = c->surf;
    r->parked = c->pub.st == SBX_ST_PARKED || (c->surf < 0 && r->v < 1.0);
    r->rw_surf = r->rw_end = -1;
    copy_str(r->type, sizeof r->type, c->t->icao);
}

int ground_rolling_view(const sbx_sim *s, const ac *c, rwview *v)
{
    if (!sim_have(s) || c->rw_surf < 0)
        return -1;
    return rw_view(&s->f->g, c->rw_surf, c->rw_end, v);
}

static size_t ways_bytes(const sbx_sim *s)
{
    size_t i, sum = 0;
    for (i = 0; i < s->st.n; i++) {
        sum += s->st.a[i].way != NULL ? way_bytes(s->st.a[i].way) : 0;
        sum += s->st.a[i].then != NULL ? way_bytes(s->st.a[i].then) : 0;
    }
    return sum;
}

/* No way for later is known, and none was looked for. */
static void no_then(ac *c)
{
    way_drop(c->then);
    c->then = NULL;
    memset(c->then_of, 0, sizeof c->then_of);
}

/* What it is to do after the pushback, or once it has left the runway. */
static void set_pend(ac *c, const char *path)
{
    no_then(c); /* that was for another instruction */
    copy_str(c->pend, sizeof c->pend, path);
}

/* Has it landed, and is not clear of that runway yet? Also when it was told to stop on its way off, or waits for someone. */
static int leaving(const ac *c)
{
    const way *w = c->way;
    unsigned i;
    if (c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_CLEARING)
        return 1;
    if (w == NULL || w->req.rw_surf < 0 || c->rw_surf < 0 || c->pub.st == SBX_ST_CLEAR)
        return 0;
    for (i = 0; i < w->nhold; i++)
        if ((w->hold[i].flags & H_CLEAR) && (c->held & (1u << i)))
            return 1;
    return w->req.kind == W_EXIT;
}

/* Which ways off it was told no longer counts. */
void ground_any_exit(ac *c)
{
    c->exit_side = 0;
    c->exit_to = -1;
}

/* The way off the runway that is the first thing in that instruction, or -1. */
static int names_exit(const sbx_sim *s, const ac *c, const char *path)
{
    rwords k;
    rwview rv;
    const rw_exit *e;
    size_t n, i;
    char err[400];
    if (ground_rolling_view(s, c, &rv) != 0 || route_words(&s->f->g, path, &k, s->cfg.lang, err, sizeof err) != 0 || k.n == 0 ||
        k.st[0].kind != SBX_TAXIWAY)
        return -1;
    n = net_exits(&s->f->g, &rv, &e);
    for (i = 0; i < n; i++)
        if (s->f->g.head[e[i].surf] == s->f->g.head[k.st[0].surf])
            return s->f->g.head[k.st[0].surf];
    return -1;
}

/* The same, but -1 for the one that it was told to take already (`exit`): for that it brakes harder than for a route, and it takes it
 * whatever else the route says. */
static int names_another(const sbx_sim *s, const ac *c, const char *path)
{
    int at = names_exit(s, c, path);
    return at == c->exit_to ? -1 : at;
}

/* From where it is clear of the runway, then. */
void ground_taxi_later(ac *c, const char *path)
{
    set_pend(c, path);
    c->no_stop = 1;
    c->stop = 0;
}

/* The same while it rolls: a route that it was told before counts no longer, and it chooses where to leave the runway. */
static void choose_later(ac *c, const char *path)
{
    if (c->way != NULL && c->way->req.kind == W_TAXI) {
        ground_no_way(c);
        c->pause_s = 5.0;
    }
    ground_taxi_later(c, path);
}

/* Is there such a way from the end of the one it drives along, or, end NULL, from where it is, once it stands there? */
static int from_standing(sbx_sim *s, const wayreq *r, const way *end, char *note, size_t ncap, char *err, size_t cap)
{
    wayreq q = *r;
    way *w;
    if (end != NULL) {
        waypt at;
        size_t wi = 0;
        way_at(end, end->len, &wi, &at);
        q.from.p = at.p;
        q.from.h = at.h;
        q.surf = at.surf;
    }
    q.v = 0.0;
    q.rw_surf = q.rw_end = -1;
    w = way_plan(&s->f->g, &q, &s->work, s->cfg.lang, err, cap);
    if (w == NULL)
        return 0;
    copy_str(note, ncap, w->note);
    way_drop(w);
    return 1;
}

static double usual_fps(const ac *c)
{
    return c->t->taxi_kt * KT;
}

/* So far along its way off the runway it still goes on without a stop, when it knows where to. */
static double go_on_at(const ac *c)
{
    return fmax(c->way->s_off, c->way->len - stop_ft(usual_fps(c), TAXI_SLOW_FT) - 20.0);
}

static double stop_at(sbx_sim *s, ac *c, const rwview *rv);

/* Does that way leave the runway only beyond the other one that it was told to hold short of? */
static int beyond_lahso(sbx_sim *s, ac *c, const way *w)
{
    rwview rv;
    waypt at;
    size_t wi = 0;
    double end;
    if (c->lahso < 0 || ground_rolling_view(s, c, &rv) != 0)
        return 0;
    end = stop_at(s, c, &rv);
    way_at(w, w->s_off, &wi, &at);
    return c->lahso >= 0 && rw_u(&rv, at.p) > end;
}

/* It was let onto a runway, and is at its line or past it but not on it yet, when it gets another way across: it does not
 * stop there again. Which of the new way's holds those are, bit by bit. */
static unsigned let_on(const ac *c, const way *w)
{
    const way *old = c->way;
    unsigned i, k, bits = 0;
    if (old == NULL || old == w || old->req.kind == W_PUSH)
        return 0;
    for (i = 0; i < old->nhold; i++) {
        const wayhold *h = &old->hold[i];
        if (h->surf < 0 || (h->flags & (H_CLEAR | H_DEPARTURE)) || (c->held & (1u << i)) || c->s < h->s - 1.0 || c->s > h->at)
            continue;
        for (k = 0; k < w->nhold && w->hold[k].surf != h->surf; k++)
            ;
        if (k < w->nhold && !(w->hold[k].flags & H_DEPARTURE) && w->hold[k].at < h->at - c->s + 60.0)
            bits |= 1u << k;
    }
    return bits;
}

/* Off it goes. Takes the reference. landed: it comes from the runway. */
static void taxi_along(sbx_sim *s, ac *c, way *w, int landed)
{
    unsigned on = let_on(c, w);
    c->pend[0] = '\0';
    c->pub.cleared_takeoff = 0;
    c->line_up = 0;
    if (w->dep_surf >= 0)
        c->dep_hdg = -1.0;
    ground_drive(s, c, w);
    c->held &= ~on;
    c->no_stop = landed; /* it knows where to go: it does not stop beside the runway */
    if (!landed) {
        c->pub.st = SBX_ST_TAXI;
        c->pub.landing = w->dep_surf >= 0 ? c->pub.landing : SBX_LAND_FULL_STOP;
    } else if (c->pub.st != SBX_ST_LANDING)
        c->pub.st = SBX_ST_CLEARING;
}

/* From where it stands once it has been pushed back. */
static void from_push(const way *push, wayreq *r)
{
    waypt end;
    size_t wi = 0;
    way_at(push, push->len, &wi, &end);
    r->from.p = end.p;
    r->from.h = end.h;
    r->surf = end.surf;
    r->v = 0.0;
    r->parked = end.surf < 0;
}

/* Is it pushed back still, so that it taxies only then? */
static int first_pushed(const ac *c)
{
    const way *w = c->way;
    return w != NULL && w->req.kind == W_PUSH && !c->stop && c->s < w->len - 0.1;
}

/* Can it still stop at the first line of that way, at the speed it was planned for? */
static int can_hold(const way *w)
{
    unsigned i;
    for (i = 0; i < w->nhold && (w->hold[i].flags & H_CLEAR); i++) /* there it goes on */
        ;
    return i == w->nhold || w->hold[i].s >= stop_ft(w->req.v, TAXI_SLOW_FT);
}

/* From where a route begins that it is told now. */
static void taxi_from(const sbx_sim *s, const ac *c, wayreq *r)
{
    ground_make_req(s, c, r);
    if (leaving(c) && (c->pub.st != SBX_ST_LANDING || c->surf == c->rw_surf)) {
        r->rw_surf = c->rw_surf;
        r->rw_end = c->rw_end;
    }
    if (first_pushed(c))
        from_push(c->way, r);
}

int ground_read(sbx_sim *s, const ac *c, const char *said, char path[SBX_LINE_MAX + 1], char *err, size_t cap)
{
    wayreq r;
    rwview rv;
    taxi_from(s, c, &r);
    if (!c->pub.on_ground && ground_rolling_view(s, c, &rv) == 0) { /* as if it had landed */
        r.from.p = rw_at(&rv, rv.thr + aim_ft(&rv, c->t), 0.0);
        r.from.h = rv.course;
        r.surf = rv.surf;
        r.v = 0.0;
        r.parked = 0;
    }
    return way_read(&s->f->g, &r, said, path, &s->work, s->cfg.lang, err, cap);
}

/* Does the route for later say that it may cross that runway? Then that is used up: 1. */
static int let_later(const sbx_sim *s, ac *c, int surf)
{
    static const char word[] = " CROSS ";
    char *p = c->pend, name[SBX_NAME_MAX + 1];
    for (; (p = strstr(p, word)) != NULL; p++) {
        const char *q = p + sizeof word - 1u;
        size_t n = strcspn(q, " ");
        if (n > SBX_NAME_MAX)
            continue;
        memcpy(name, q, n);
        name[n] = '\0';
        if (sbx_apt_find(&s->f->apt, SBX_RUNWAY, name[0] == '0' ? name + 1 : name, NULL) != surf)
            continue;
        memmove(p, q + n, strlen(q + n) + 1u);
        return 1;
    }
    return 0;
}

/* On its way off the runway another one comes first, and its route says that it may cross that. */
static void let_off(const sbx_sim *s, ac *c)
{
    unsigned i;
    for (i = 0; c->way->req.kind == W_EXIT && i < c->way->nhold; i++)
        if ((c->held & (1u << i)) && c->way->hold[i].surf >= 0 && let_later(s, c, c->way->hold[i].surf))
            c->held &= ~(1u << i);
}

int ground_taxi(sbx_sim *s, ac *c, const char *path, char *err, size_t cap, char *note, size_t ncap)
{
    wayreq r;
    way *w;
    const way *old = c->way;
    int landed = leaving(c), rolling = c->pub.st == SBX_ST_LANDING && c->surf == c->rw_surf;
    int off = landed && old != NULL && old->req.kind == W_EXIT; /* it drives off the runway, and no further yet */
    taxi_from(s, c, &r);
    copy_str(r.path, sizeof r.path, path);
    if (ways_bytes(s) > WAYS_BYTES) {
        copy_str(err, cap, TL(s->cfg.lang, sweatbox_route_too_many_routes));
        return -1;
    }
    if (first_pushed(c)) {
        w = way_plan(&s->f->g, &r, &s->work, s->cfg.lang, err, cap);
        if (w == NULL)
            return -1;
        copy_str(note, ncap, w->note);
        way_drop(w);
        set_pend(c, path);
        return 0;
    }
    w = way_plan(&s->f->g, &r, &s->work, s->cfg.lang, err, cap);
    if (w != NULL && rolling && beyond_lahso(s, c, w)) { /* first it stops there */
        int at = names_another(s, c, path);
        copy_str(note, ncap, w->note);
        way_drop(w);
        if (at >= 0) {
            c->exit_to = at;
            c->exit_side = 0;
        }
        choose_later(c, path);
        return 0;
    }
    if (w != NULL && landed && !way_in_time(w)) {
        way_drop(w);
        w = NULL;
        copy_str(err, cap, TL(s->cfg.lang, sweatbox_route_too_fast));
    }
    if (off && (w == NULL || (w->loose && c->s < go_on_at(c)) || !can_hold(w))) {
        /* Not from here, or only by a way that it was not told, and it turns off already: from where it will be clear. */
        char e2[400];
        if (from_standing(s, &r, old, note, ncap, e2, sizeof e2)) {
            way_drop(w);
            ground_taxi_later(c, path);
            let_off(s, c);
            return 0;
        }
        if (w == NULL)
            copy_str(err, cap, e2);
    } else if (w == NULL && rolling && (old == NULL || c->s < old->s_off - 60.0) && names_another(s, c, path) < 0) {
        /* Too fast for every way there: it leaves the runway where it can, and taxies from there. */
        char e2[400];
        if (from_standing(s, &r, NULL, note, ncap, e2, sizeof e2)) {
            choose_later(c, path);
            return 0;
        }
    }
    if (w == NULL)
        return -1;
    copy_str(note, ncap, w->note);
    if (rolling && (c->exit_side != 0 || c->exit_to >= 0)) {
        if (names_another(s, c, path) < 0) { /* off the runway where it was told to leave it */
            way_drop(w);
            choose_later(c, path);
            return 0;
        }
        ground_any_exit(c); /* it has been told another one */
    }
    taxi_along(s, c, w, landed);
    return 0;
}

/* `taxi` on final. It is looked at now, and counts from the touchdown on: as if it stood on the runway already; or, when it names a way
 * off, as it will roll there, a second after the touchdown. */
int ground_taxi_then(sbx_sim *s, ac *c, const char *path, char *err, size_t cap, char *note, size_t ncap)
{
    wayreq r;
    rwview rv;
    way *w;
    int at = names_another(s, c, path), to = c->exit_to, side = c->exit_side;
    if (ground_rolling_view(s, c, &rv) != 0) {
        copy_str(err, cap, TL(s->cfg.lang, sweatbox_refused_not_landing));
        return -1;
    }
    if (at >= 0) { /* can it leave the runway there? */
        if (ground_exit(s, c, at, 0, err, cap) != 0)
            return -1;
        c->exit_to = to;
        c->exit_side = side;
    }
    ground_make_req(s, c, &r);
    r.from.p = rw_at(&rv, rv.thr + aim_ft(&rv, c->t), 0.0);
    r.from.h = rv.course;
    r.surf = rv.surf;
    r.parked = 0;
    copy_str(r.path, sizeof r.path, path);
    if (at >= 0) {
        r.v = 0.94 * c->t->final_kt * KT;
        r.from.p = rw_at(&rv, rv.thr + aim_ft(&rv, c->t) + LANDS_S * r.v, 0.0);
        r.rw_surf = c->rw_surf;
        r.rw_end = c->rw_end;
        w = way_plan(&s->f->g, &r, &s->work, s->cfg.lang, err, cap);
        if (w == NULL || !way_in_time(w)) {
            if (w != NULL)
                copy_str(err, cap, TL(s->cfg.lang, sweatbox_route_too_fast));
            way_drop(w);
            return -1;
        }
        copy_str(note, ncap, w->note);
        way_drop(w);
        ground_any_exit(c); /* it has been told another one */
    } else if (!from_standing(s, &r, NULL, note, ncap, err, cap))
        return -1;
    ground_taxi_later(c, path);
    return 0;
}

int ground_forgets_taxi(ac *c, int surf, int end)
{
    int lands = c->rw_surf >= 0 && c->rw_surf == surf && c->rw_end == end && c->pub.landing == SBX_LAND_FULL_STOP;
    if (c->pend[0] == '\0' || lands || (c->pub.on_ground && (c->way != NULL || c->pub.st != SBX_ST_LANDING)))
        return 0;
    c->pend[0] = '\0';
    c->no_stop = 0;
    return 1;
}

int ground_push(sbx_sim *s, ac *c, const char *where, char *err, size_t cap)
{
    wayreq r;
    way *w;
    ground_make_req(s, c, &r);
    r.kind = W_PUSH;
    r.v = 0.0;
    copy_str(r.path, sizeof r.path, where);
    if (ways_bytes(s) > WAYS_BYTES) {
        copy_str(err, cap, TL(s->cfg.lang, sweatbox_route_too_many_routes));
        return -1;
    }
    w = way_plan(&s->f->g, &r, &s->work, s->cfg.lang, err, cap);
    if (w == NULL)
        return -1;
    c->pend[0] = '\0';
    c->pub.cleared_takeoff = 0;
    c->line_up = c->no_stop = 0;
    c->lahso = -1;
    c->dep_hdg = -1.0;
    ground_drive(s, c, w);
    c->pub.st = SBX_ST_TAXI;
    return 0;
}

/* ---- one more line to hold at --------------------------------------------------- */

#define HOLD_FT 5.0 /* ft/s2: so hard it brakes at the most for a line that it is told of late */

/* Is that hold for this runway, taxiway or holding point? */
static int is_for(const net *g, const wayhold *h, const rstep *x)
{
    return h->surf >= 0 && !(h->flags & H_CLEAR) &&
           (h->surf == x->surf || (x->kind != SBX_HOLD && g->apt->s[h->surf].kind != SBX_HOLD && g->head[h->surf] == x->surf));
}

/* Does b lead exactly where a does? */
static int same_line(const way *a, const way *b)
{
    size_t i;
    for (i = 0; a->n == b->n && i < a->n; i++)
        if (sbx_xy_dist(a->p[i].p, b->p[i].p) > 0.01)
            return 0;
    return a->n == b->n;
}

/* The same way with those lines too. from: so far along it the aircraft is. NULL: err. */
static way *with_holds(sbx_sim *s, const way *w, const rwords *more, double from, double fps, char *err, size_t cap)
{
    wayreq r = w->req;
    way *n;
    unsigned i, k, there = 0;
    size_t len = strlen(r.path);
    for (i = 0; i < more->nhs; i++) {
        size_t z = strlen(more->hs[i].name) + 4u;
        if (len + z >= sizeof r.path) {
            text_snprintf(err, cap, TL(s->cfg.lang, sweatbox_refused_too_long), SBX_LINE_MAX);
            return NULL;
        }
        snprintf(r.path + len, sizeof r.path - len, " HS %s", more->hs[i].name);
        len = strlen(r.path);
    }
    if (ways_bytes(s) > WAYS_BYTES) {
        copy_str(err, cap, TL(s->cfg.lang, sweatbox_route_too_many_routes));
        return NULL;
    }
    n = way_plan(&s->f->g, &r, &s->work, s->cfg.lang, err, cap);
    if (n == NULL)
        return NULL;
    for (i = 0; i < more->nhs; i++) {
        const rstep *x = &more->hs[i];
        const wayhold *h = NULL;
        for (k = 0; k < n->nhold && (h == NULL || h->s < from - 1.0); k++) /* the first one ahead, else one behind it */
            if (is_for(&s->f->g, &n->hold[k], x))
                h = &n->hold[k];
        if (h == NULL && n->nhold >= SBX_MAX_HOLDS)
            text_snprintf(err, cap, TL(s->cfg.lang, sweatbox_route_too_many_holds), SBX_MAX_HOLDS);
        else if (h == NULL || !same_line(w, n))
            text_snprintf(err, cap, h == NULL && x->kind != SBX_HOLD && way_on(&s->f->g, x->surf, w->p[0].p) ? TL(s->cfg.lang, sweatbox_refused_hs_near)
                                                                                                          : TL(s->cfg.lang, sweatbox_refused_hs_not_there), x->name);
        else if (h->at < from)
            text_snprintf(err, cap, TL(s->cfg.lang, sweatbox_refused_hs_behind), x->name);
        else if (h->s - from < stop_ft(fps, HOLD_FT))
            text_snprintf(err, cap, TL(s->cfg.lang, sweatbox_refused_hs_near), x->name);
        else
            there++;
        if (there <= i) {
            way_drop(n);
            return NULL;
        }
    }
    return n;
}

/* On the way that it drives along. */
static int hold_on_way(sbx_sim *s, ac *c, rwords *x, char *err, size_t cap)
{
    way *w = c->way, *n;
    double v = ac_fps(c);
    unsigned held = c->held, i, k, keep = 0;
    int runway = 0;
    for (i = 0; i < x->nhs; i++) {
        for (k = 0; k < w->nhold && !(is_for(&s->f->g, &w->hold[k], &x->hs[i]) && w->hold[k].s >= c->s - 1.0); k++)
            ;
        if (k == w->nhold) {
            x->hs[keep++] = x->hs[i];
            continue;
        }
        if (holds(c, k))
            continue; /* it does already */
        if (w->hold[k].s - c->s < stop_ft(v, HOLD_FT)) {
            text_snprintf(err, cap, TL(s->cfg.lang, sweatbox_refused_hs_near), x->hs[i].name);
            return -1;
        }
        held |= 1u << k;
        runway |= (w->hold[k].flags & H_DEPARTURE) != 0;
    }
    x->nhs = keep;
    if (keep > 0) {
        unsigned now = 0;
        n = with_holds(s, w, x, c->s, v, err, cap);
        if (n == NULL)
            return -1;
        for (k = 0; k < n->nhold; k++) {
            int on = n->hold[k].s >= c->s - 1.0;
            for (i = 0; i < w->nhold; i++)
                if (w->hold[i].surf == n->hold[k].surf && fabs(w->hold[i].s - n->hold[k].s) < 3.0)
                    on = (held >> i) & 1u;
            now |= (unsigned)on << k;
        }
        held = now;
        n->no = ++s->ways;
        way_drop(w);
        c->way = n;
    }
    c->held = held;
    if (runway) {
        c->line_up = 0;
        c->pub.cleared_takeoff = 0;
    }
    return 0;
}

/* On the way that waits until it has been pushed back, or is off the runway. */
static int hold_later(sbx_sim *s, ac *c, rwords *x, char *err, size_t cap)
{
    way *n;
    unsigned i, k, keep = 0;
    int again = 0;
    ground_ahead(s, c);
    if (c->then == NULL) {
        text_snprintf(err, cap, TL(s->cfg.lang, sweatbox_refused_hs_not_there), x->hs[0].name);
        return -1;
    }
    for (i = 0; i < x->nhs; i++) {
        for (k = 0; k < c->then->nhold && !is_for(&s->f->g, &c->then->hold[k], &x->hs[i]); k++)
            ;
        if (k == c->then->nhold)
            x->hs[keep++] = x->hs[i];
        else if (c->then->hold[k].flags & H_LET) /* it might cross there: not any more */
            again |= let_later(s, c, c->then->hold[k].surf);
    }
    x->nhs = keep;
    if (again) {
        char path[SBX_LINE_MAX + 1];
        copy_str(path, sizeof path, c->pend);
        set_pend(c, path);
        ground_ahead(s, c);
    }
    if (keep == 0)
        return 0;
    if (c->then == NULL) {
        text_snprintf(err, cap, TL(s->cfg.lang, sweatbox_refused_hs_not_there), x->hs[0].name);
        return -1;
    }
    n = way_plan(&s->f->g, &c->then->req, &s->work, s->cfg.lang, err, cap); /* `then` may begin with what comes before it */
    if (n != NULL) {
        way *w = with_holds(s, n, x, 0.0, 0.0, err, cap);
        way_drop(n);
        n = w;
    }
    if (n == NULL)
        return -1;
    set_pend(c, n->req.path);
    way_drop(n);
    return 0;
}

/* The next runway on that way, from there on: there is a line for each, also where it may cross. NULL: none. */
const char *ground_next_runway(const net *g, uint64_t ends, const way *w, double from)
{
    unsigned k;
    for (k = 0; k < w->nhold; k++)
        if (w->hold[k].surf >= 0 && w->hold[k].s >= from - 1.0 && g->apt->s[g->head[w->hold[k].surf]].kind == SBX_RUNWAY)
            return use_hold(g, ends, &w->hold[k]);
    return NULL;
}

/* `cross 16`, when it comes there only on the route for later: behind the pushback or the landing. 0, or -1: not on that route, or
 * it may cross there already. *dep: only at its departure runway. */
int ground_cross_later(sbx_sim *s, ac *c, int surf, int *dep)
{
    char path[SBX_LINE_MAX + 1];
    unsigned k;
    if (c->pend[0] == '\0')
        return -1;
    ground_ahead(s, c);
    for (k = 0; c->then != NULL && k < c->then->nhold; k++) {
        const wayhold *h = &c->then->hold[k];
        if (h->surf != surf || (h->flags & H_LET))
            continue;
        if (h->flags & H_DEPARTURE) {
            *dep = 1;
            continue;
        }
        if ((size_t)snprintf(path, sizeof path, "%s CROSS %s", c->pend, use_name(s, c->slot, surf)) >= sizeof path)
            return -1;
        set_pend(c, path);
        return 0;
    }
    return -1;
}

/* Leaving a runway: it holds short of another one that it comes onto before it is clear. Takes those out of the list, and says how many
 * are left. */
static unsigned on_way_off(const sbx_sim *s, ac *c, rwords *x)
{
    unsigned i, k, keep = 0;
    for (i = 0; i < x->nhs; i++) {
        for (k = 0; k < c->way->nhold && !(is_for(&s->f->g, &c->way->hold[k], &x->hs[i]) && c->way->hold[k].s - c->s >= stop_ft(ac_fps(c), HOLD_FT)); k++)
            ;
        if (k == c->way->nhold)
            x->hs[keep++] = x->hs[i];
        else
            c->held |= 1u << k;
    }
    return x->nhs = keep;
}

int ground_hold_short(sbx_sim *s, ac *c, const char *names, char *err, size_t cap)
{
    rwords x;
    int rc;
    if (route_holds(&s->f->g, names, &x, s->cfg.lang, err, cap) != 0)
        return -1;
    if (c->way != NULL && c->way->req.kind == W_EXIT && on_way_off(s, c, &x) == 0)
        return 0;
    if (c->pend[0] == '\0' && c->exit_to >= 0 && (c->way == NULL || c->way->req.kind == W_EXIT)) {
        /* "exit c, hold short of 28r": on along that taxiway up to there */
        int no_stop = c->no_stop, stop = c->stop;
        ground_taxi_later(c, s->f->apt.s[c->exit_to].name);
        rc = hold_later(s, c, &x, err, cap);
        if (rc != 0) {
            set_pend(c, "");
            c->no_stop = no_stop;
        }
        c->stop = stop;
        return rc;
    }
    if (c->pend[0] != '\0')
        return hold_later(s, c, &x, err, cap);
    if (c->way != NULL && c->way->req.kind == W_TAXI)
        return hold_on_way(s, c, &x, err, cap);
    text_snprintf(err, cap, TL(s->cfg.lang, sweatbox_refused_hs_not_there), x.hs[0].name);
    return -1;
}

int ground_pushing(const ac *c)
{
    const way *w = c->way;
    return w != NULL && w->back > 0.0 && (w->back > c->s || w->back >= w->len - 0.5);
}

/* ---- the attitude on wheels ------------------------------------------------- */

static double toward(double v, double to, double step)
{
    return v < to ? fmin(v + step, to) : fmax(v - step, to);
}

/* Moves it by a step that ends at p, heading h, speed v (ft/s). */
static void put(ac *c, xy p, double h, double v)
{
    double d = sbx_xy_dist(c->p, p);
    c->pub.turn_dps = sbx_angle(c->pub.hdg, h) / DT;
    if (d > 1e-4)
        c->pub.track = xy_bearing(c->p, p);
    else
        c->pub.track = h;
    c->pub.hdg = h;
    c->pub.gs_kt = v / KT;
    c->pub.vs_fpm = 0.0;
    c->pub.bank = toward(c->pub.bank, 0.0, 12.0 * DT);
    c->p = p;
}

/* ---- along a way --------------------------------------------------------------- */

void ground_parked(sbx_sim *s, ac *c, int park)
{
    const char *space = s->f->apt.s[park].name;
    ground_no_way(c);
    c->surf = -1;
    c->pub.st = SBX_ST_PARKED;
    c->pub.cleared_takeoff = 0;
    c->rw_surf = c->rw_end = -1;
    c->at_park = park;
    if (s->st.delete_parked) {
        c->dead = 1;
        sim_say(s, SBX_SAY_NOTICE, c, TL(s->cfg.lang, sweatbox_notice_deleted_parked), space);
    } else
        sim_report(s, c, TL(s->cfg.lang, sweatbox_report_parked), space);
}

static const char *surf_name(const sbx_sim *s, int surf)
{
    return surf >= 0 && (size_t)surf < s->f->apt.ns ? s->f->apt.s[surf].name : "";
}

static void say_clear(sbx_sim *s, ac *c, int rw_surf, int rw_end)
{
    const char *on = surf_name(s, c->surf);
    if (c->rw_surf == rw_surf && c->rw_end >= 0) /* it is called as it landed on it, also when it turned round there */
        rw_end = c->rw_end;
    if (on[0] != '\0' && s->f->apt.s[c->surf].kind == SBX_TAXIWAY)
        sim_report(s, c, TL(s->cfg.lang, sweatbox_report_clear_on), rw_name(&s->f->g, rw_surf, rw_end), on);
    else
        sim_report(s, c, TL(s->cfg.lang, sweatbox_report_clear), rw_name(&s->f->g, rw_surf, rw_end));
}

/* Is it at one end of a taxiway or runway, or somewhere in between? A taxiway can have several lines that go on one from the other. */
static int at_an_end(const sbx_sim *s, int surf, xy p)
{
    const net *g = &s->f->g;
    size_t i, k;
    int last;
    for (i = 0; i < g->apt->ns; i++)
        for (last = 0; g->head[i] == g->head[surf] && g->first[i + 1] > g->first[i] && last < 2; last++) {
            size_t q = last ? g->first[i + 1] - 1u : g->first[i];
            if (sbx_xy_dist(p, g->p[q]) > 50.0)
                continue;
            for (k = g->lat[q]; k < g->lat[q + 1] && g->head[g->surf[g->link[k].to]] != g->head[surf]; k++)
                ;
            if (k == g->lat[q + 1])
                return 1;
        }
    return 0;
}

static void way_ended(sbx_sim *s, ac *c)
{
    way *w = c->way;
    if (w->req.kind == W_EXIT) {
        int rs = w->req.rw_surf, re = w->req.rw_end;
        ground_no_way(c);
        c->pub.st = SBX_ST_CLEAR;
        say_clear(s, c, rs, re);
        c->rw_surf = c->rw_end = -1;
        ground_any_exit(c);
        c->lahso = -1;
        c->pub.traffic = 0;
        c->pub.landing = SBX_LAND_FULL_STOP;
        if (c->pend[0] != '\0') {
            char path[SBX_LINE_MAX + 1], err[400], note[8];
            copy_str(path, sizeof path, c->pend);
            if (ground_taxi(s, c, path, err, sizeof err, note, sizeof note) != 0) {
                c->pend[0] = '\0';
                sim_report(s, c, TL(s->cfg.lang, sweatbox_report_unable), err);
            }
        }
        c->no_stop = 0;
    } else if (w->park >= 0) {
        ground_parked(s, c, w->park);
    } else if (w->dep_surf >= 0) {
        c->rw_surf = w->dep_surf;
        c->rw_end = w->dep_end;
        ground_no_way(c);
        c->surf = c->rw_surf;
        c->line_up = 0;
        c->pub.st = SBX_ST_POSITION;
    } else {
        int push = w->req.kind == W_PUSH, surf = c->surf;
        if (surf < 0) { /* at a point: what is it on there? */
            surf = sim_surface_at(s, c->p, 60.0, SBX_TAXIWAY);
            surf = surf < 0 ? sim_surface_at(s, c->p, 60.0, SBX_RUNWAY) : surf;
        }
        ground_no_way(c);
        c->surf = surf;
        c->rw_surf = c->rw_end = -1;
        c->pub.st = SBX_ST_HOLD;
        if (push && c->pend[0] != '\0' && c->then != NULL) { /* the way that everybody sees already */
            taxi_along(s, c, way_keep(c->then), 0);
        } else if (c->pend[0] != '\0') {
            char path[SBX_LINE_MAX + 1], err[400], note[8];
            copy_str(path, sizeof path, c->pend);
            c->pend[0] = '\0';
            if (ground_taxi(s, c, path, err, sizeof err, note, sizeof note) == 0)
                return;
            sim_report(s, c, TL(s->cfg.lang, sweatbox_report_unable), err);
        } else if (push)
            sim_report(s, c, "%s", TL(s->cfg.lang, sweatbox_report_pushed));
        else if (surf < 0)
            sim_report(s, c, "%s", TL(s->cfg.lang, sweatbox_report_end_point));
        else
            sim_report(s, c, at_an_end(s, surf, c->p) ? TL(s->cfg.lang, sweatbox_report_end) : TL(s->cfg.lang, sweatbox_report_on), surf_name(s, surf));
    }
}

/* What it is doing on its way, as it stands or rolls now. */
static void way_state(sbx_sim *s, ac *c)
{
    const way *w = c->way;
    sbx_status was = c->pub.st;
    int still = ac_fps(c) < STILL, i;
    unsigned k;
    if (still && c->stop) {
        c->pub.st = was == SBX_ST_CLEAR ? SBX_ST_CLEAR : SBX_ST_HOLD;
        return;
    }
    i = at_hold(c);
    if (i >= 0) {
        if (w->hold[i].flags & H_CLEAR) {
            c->pub.st = SBX_ST_CLEAR;
            if (was != SBX_ST_CLEAR)
                say_clear(s, c, w->req.rw_surf, w->req.rw_end);
        } else {
            c->pub.st = SBX_ST_HOLD_SHORT;
            if (was != SBX_ST_HOLD_SHORT)
                sim_report(s, c, TL(s->cfg.lang, sweatbox_report_holding_short), use_hold_of(s, c, &w->hold[i]));
        }
        return;
    }
    if (still && c->gap_s >= 0.0 && c->gap_s - c->s < 1.0) {
        c->pub.st = SBX_ST_FOLLOW;
        return;
    }
    if (w->req.rw_surf >= 0 && c->s < w->s_off && was != SBX_ST_CLEARING && was != SBX_ST_HOLD) { /* hold: only on its way off */
        c->pub.st = SBX_ST_LANDING;
    } else if (w->req.kind == W_EXIT) {
        c->pub.st = SBX_ST_CLEARING;
    } else {
        c->pub.st = SBX_ST_TAXI;
        for (k = 0; k < w->nhold; k++) {
            if ((w->hold[k].flags & H_CLEAR) && (c->held & (1u << k)))
                c->pub.st = SBX_ST_CLEARING;
            /* at the line and free to go, or past it */
            if ((w->hold[k].flags & H_DEPARTURE) && c->s > w->hold[k].s + (holds(c, k) ? 1.0 : -1.0))
                c->pub.st = SBX_ST_POSITION;
        }
        if (w->dep_surf >= 0 && c->surf == w->dep_surf && w->req.surf == w->dep_surf)
            c->pub.st = SBX_ST_POSITION;
    }
}

/* The sum of two numbers of ten bits: most are near the middle. */
double pilot_habit(const ac *c)
{
    return c->pilot == 0 ? 0.0 : ((c->pilot >> 1 & 1023u) + (c->pilot >> 11 & 1023u)) / 1023.0 - 1.0;
}

double pilot_drift(const sbx_sim *s, const ac *c, double slow)
{
    double round = slow * (70.0 + 4.0 * (c->pilot >> 21 & 15u));
    return c->pilot == 0 ? 0.0 : sin(360.0 * RAD * (s->st.ms / 1000.0 / round + (c->pilot >> 25) / 128.0));
}

/* No two pilots taxi alike. */
double ground_pace(const ac *c)
{
    double z = pilot_habit(c);
    return 1.0 + z * (z < 0.0 ? 0.07 : 0.06);
}

/* And none holds it exactly: half a knot up and down at most. Nobody is faster than told. */
double ground_taxi_kt(const sbx_sim *s, const ac *c)
{
    int told = c->taxi_kt > 0 ? c->taxi_kt : s->st.taxi_kt;
    double kt = told > 0 ? told : c->t->taxi_kt, v = kt * ground_pace(c) + fmin(0.5, 0.03 * kt) * pilot_drift(s, c, 1.0);
    return told > 0 ? fmin(v, kt) : v;
}

/* The most degrees its nose comes round while it rolls ds feet in a step: the nose wheel turns only so far,
 * the tyres hold it only so well, and no pilot spins it round. */
static double turn_most(const ac *c, double ds)
{
    double most = ds / (0.45 * turn_radius_ft(c->t)) / RAD;
    if (ds > 0.0)
        most = fmin(most, 2.0 * TAXI_SIDE_FT * DT * DT / ds / RAD);
    return fmin(most, TURN_MOST * DT);
}

static void drive_step(sbx_sim *s, ac *c)
{
    way *w = c->way;
    double v = ac_fps(c), slow, v2, cap, ds, d = w->len - c->s, dh, most, usual = usual_fps(c), was = c->s;
    int h = next_hold(c);
    unsigned k;
    size_t wi = c->wi;
    waypt q;
    xy p;
    rwview rv;
    int rolling = w->req.rw_surf >= 0 && c->s < w->s_off;

    if (c->pause_s > 0.0) {
        c->pause_s -= DT;
        put(c, c->p, c->pub.hdg, 0.0);
        way_state(s, c);
        return;
    }
    /* takeoff begins as soon as it is lined up */
    if (c->pub.cleared_takeoff && w->dep_surf >= 0 && rw_view(&s->f->g, w->dep_surf, w->dep_end, &rv) == 0 && c->s > w->back &&
        fabs(sbx_angle(c->pub.hdg, rv.course)) < 1.5 && fabs(rw_w(&rv, c->p)) < 8.0 && (h < 0 || c->s > w->hold[h].at) &&
        w->len - c->s < 90.0 + c->t->length_ft) {
        c->rw_surf = w->dep_surf;
        c->rw_end = w->dep_end;
        ground_begin_roll(s, c);
        ground_step(s, c);
        return;
    }
    if (!c->pushed && w->back > 0.0)
        d = fmin(d, w->back - c->s);
    if (h >= 0)
        d = fmin(d, w->hold[h].s - c->s);
    if (c->gap_s >= 0.0)
        d = fmin(d, c->gap_s - c->s);
    way_at(w, c->s + v * DT, &wi, &q);
    slow = q.surf == w->req.rw_surf && rolling ? 0.85 * c->t->brake * KT : TAXI_SLOW_FT;
    cap = q.v;
    if (wi + 1 < w->n) {
        double left = w->p[wi + 1].s - (c->s + v * DT), a = rolling ? 5.0 : TAXI_SLOW_FT;
        cap = fmin(cap, sqrt(w->p[wi + 1].e * w->p[wi + 1].e + 2.0 * a * fmax(left, 0.0)));
    }
    if (rolling) {
        cap = fmin(cap, usual);
        if (q.v > usual - 1.0) {
            double e = fmin(w->p[wi + 1 < w->n ? wi + 1 : wi].e, usual);
            cap = fmax(cap, fmin(76.0, sqrt(e * e + 10.0 * fmax(w->s_off - c->s - v * DT, 0.0))));
        }
    }
    if (!rolling && w->req.kind != W_PUSH && c->s >= w->back) /* in turns those that are slower are so by half as much, and nobody is faster */
        cap *= fmin(1.0, 0.5 + 0.5 * ground_pace(c));
    /* every stop on the way counts as the end */
    if (c->stop) {
        v2 = fmax(v - 4.0 * DT, 0.0);
    } else {
        double stop = brake_to(v, d, rolling ? fmin(slow, 5.0) : TAXI_SLOW_FT);
        v2 = fmin(v + SPEED_UP_FT * DT, cap);
        if (v2 < v - slow * DT)
            v2 = fmax(v2, v - (v > cap + 1.0 ? HARD_FT : slow) * DT); /* told late: harder */
        if (!rolling)
            v2 = fmin(v2, fmax(ground_taxi_kt(s, c) * KT, v - TAXI_SLOW_FT * DT)); /* a slower speed: without haste */
        if (stop < v2)
            v2 = fmax(stop, v - HARD_FT * DT);
    }
    ds = (v + v2) * 0.5 * DT;
    if (v < STILL && h >= 0 && at_hold(c) == h) { /* stands there */
        ds = v2 = 0.0;
    } else if (d < 0.05 && v < 1.0 && d > -3.0) { /* there */
        ds = fmax(d, 0.0);
        v2 = 0.0;
    }
    c->s = fmin(c->s + ds, w->len);
    way_at(w, c->s, &c->wi, &q);
    /* what is left of having been beside the way */
    most = sqrt(c->off.x * c->off.x + c->off.y * c->off.y);
    if (most > 0.0) {
        double left = fmax(0.0, most - 0.08 * ds);
        c->off.x *= left / most;
        c->off.y *= left / most;
    }
    p.x = q.p.x + c->off.x;
    p.y = q.p.y + c->off.y;
    dh = sbx_angle(c->pub.hdg, q.h) * (1.0 - exp(-DT / 0.35));
    most = turn_most(c, ds);
    dh = clampd(dh, -most, most);
    put(c, p, sbx_norm360(c->pub.hdg + dh), v2);
    if (ds < 0.02)
        c->pub.track = w->back > c->s ? sbx_norm360(c->pub.hdg + 180.0) : c->pub.hdg;
    c->surf = q.surf;
    c->pub.pitch = toward(c->pub.pitch, 0.0, 2.0 * DT);

    if (!c->pushed && w->back > 0.0 && c->s >= w->back - 0.05 && v2 < STILL) {
        c->pushed = 1;
        c->pause_s = w->req.kind == W_PUSH ? 3.0 : 8.0; /* the tug pulls now, or leaves */
        c->s = w->back + 0.01;
        way_at(w, c->s, &c->wi, &q);
        c->off.x = c->p.x - q.p.x; /* it has not moved */
        c->off.y = c->p.y - q.p.y;
        way_state(s, c);
        return;
    }
    /* holds it has passed */
    for (k = 0; k < w->nhold; k++) {
        if (!(c->held & (1u << k)) || w->hold[k].s >= c->s - 1.0)
            continue;
        c->held &= ~(1u << k);
        if (w->hold[k].flags & H_CLEAR)
            say_clear(s, c, w->req.rw_surf, w->req.rw_end);
    }
    if (w->req.kind == W_TAXI && w->req.rw_surf >= 0 && c->s > w->s_off) { /* done with the runway it has landed on */
        for (k = 0; k < w->nhold && !((w->hold[k].flags & H_CLEAR) && (c->held & (1u << k))); k++)
            ;
        if (k == w->nhold) {
            c->rw_surf = w->dep_surf;
            c->rw_end = w->dep_end;
            ground_any_exit(c);
        }
    }
    if (w->req.kind == W_EXIT && c->pend[0] != '\0' && !c->stop) {
        /* It knows where it goes from here: without a stop, when there is a way from the taxiway it is on already. */
        double there = go_on_at(c);
        if (c->s >= there && (was < there || v < STILL) && at_hold(c) < 0) {
            char path[SBX_LINE_MAX + 1], err[400], note[8];
            copy_str(path, sizeof path, c->pend);
            (void)ground_taxi(s, c, path, err, sizeof err, note, sizeof note);
            way_state(s, c);
            return;
        }
    }
    if (c->s >= w->len - 0.05 && v2 < STILL) {
        way_ended(s, c);
        return;
    }
    way_state(s, c);
}

/* ---- along a runway --------------------------------------------------------------- */

/* One step along the runway, kept near its middle. */
static void roll(ac *c, const rwview *rv, double v, double v2)
{
    double ds, w = rw_w(rv, c->p), h, off, most;
    v2 = fmax(v2, 0.0);
    ds = (v + v2) * 0.5 * DT;
    off = clampd(-w / fmax(v * 3.0, 60.0) / RAD, -4.0, 4.0);
    h = sbx_angle(c->pub.hdg, sbx_norm360(rv->course + off));
    most = fmin(3.0 * DT, turn_most(c, ds));
    h = clampd(h * 0.25, -most, most);
    h = sbx_norm360(c->pub.hdg + h);
    put(c, xy_go(c->p, h, ds), h, v2);
    if (ds < 0.02)
        c->pub.track = c->pub.hdg;
    c->surf = rv->surf;
}

/* So fast over the ground it lifts its nose: the wind against it does the rest. */
static double lifts_fps(const sbx_sim *s, const ac *c, const rwview *rv)
{
    double kt = air_true(c, c->t->rotate_kt);
    air_rwy a;
    air_runway(s, rv, &a);
    return fmax(kt - a.head, 0.3 * kt) * KT;
}

/* And so fast it lands there, knots over the ground; part: of its speed on final. */
static double lands_kt(const sbx_sim *s, const ac *c, const rwview *rv, double part)
{
    double kt = air_true_at(c, part * c->t->final_kt, sim_field(s));
    air_rwy a;
    air_runway(s, rv, &a);
    return fmax(kt - a.head, 0.3 * kt);
}

void ground_begin_roll(sbx_sim *s, ac *c)
{
    rwview rv;
    double v = ac_fps(c), vr, room, need;
    ground_no_way(c);
    c->line_up = 0;
    c->abort = 0;
    c->waiting_go = 0;
    c->pend[0] = '\0';
    c->pub.st = SBX_ST_TAKEOFF;
    c->pub.cleared_takeoff = 1;
    c->roll_acc = c->t->roll_accel * KT;
    if (ground_rolling_view(s, c, &rv) != 0)
        return;
    c->surf = c->rw_surf;
    vr = lifts_fps(s, c, &rv) * 1.06;
    /* A short runway: full power, light load. */
    room = 0.85 * (rv.len - rw_u(&rv, c->p));
    need = (vr * vr - v * v) / (2.0 * c->roll_acc);
    if (need > room && room > 100.0)
        c->roll_acc = fmin(c->roll_acc * need / room, c->roll_acc * 1.7);
}

static void takeoff_step(sbx_sim *s, ac *c, const rwview *rv)
{
    double v = ac_fps(c), v2, vr = lifts_fps(s, c, rv), nose = c->t->engine == 'J' ? 8.0 : 6.0;
    if (c->abort) {
        v2 = fmax(0.0, v - 0.9 * c->t->brake * KT * DT);
        roll(c, rv, v, v2);
        c->pub.pitch = toward(c->pub.pitch, 0.0, 2.0 * DT);
        if (v2 < STILL) {
            c->abort = 0;
            c->pub.st = SBX_ST_POSITION;
            sim_report(s, c, TL(s->cfg.lang, sweatbox_report_stopped), rw_name(&s->f->g, c->rw_surf, c->rw_end));
        }
        return;
    }
    v2 = v + c->roll_acc * DT;
    roll(c, rv, v, v2);
    if (v2 >= vr)
        c->pub.pitch = toward(c->pub.pitch, nose, 2.5 * DT);
    if (v2 >= vr * 1.05 && c->pub.pitch > nose * 0.6) {
        c->pub.on_ground = 0;
        c->surf = -1;
        air_lift(s, c);
        if (!(c->counted & 2)) {
            sim_counts(s, 1);
            c->counted |= 2;
        }
        pattern_climb_out(s, c);
    }
}

void ground_touchdown(sbx_sim *s, ac *c)
{
    c->pub.on_ground = 1;
    air_land(c);
    c->pub.alt_ft = sim_field(s);
    c->pub.vs_fpm = 0.0;
    c->pub.st = SBX_ST_LANDING;
    c->nav = NAV_HEADING;
    c->man = MAN_NONE;
    c->going_around = 0;
    ground_no_way(c);
    c->surf = c->rw_surf;
    c->pause_s = 0.0;
    c->waiting_go = 0;
    c->abort = 0;
    c->pub.cleared_takeoff = 0;
    c->hold_kt = 0.0;
    fms_landed(c);
    c->counted &= ~2; /* the next takeoff counts again */
    if (!(c->counted & 1)) {
        sim_counts(s, 0);
        c->counted |= 1;
    }
}

/* Is that way off taken by someone who stands there? */
static int exit_taken(const sbx_sim *s, const ac *c, const rwview *rv, const rw_exit *e)
{
    size_t i;
    for (i = 0; i < s->st.n; i++) {
        const ac *o = &s->st.a[i];
        double w;
        if (o == c || !o->pub.on_ground || !sim_same_field(o, c) || o->pub.st == SBX_ST_PARKED || sbx_xy_dist(o->p, s->f->g.p[e->point]) > 450.0)
            continue;
        w = rw_w(rv, o->p);
        if (fabs(w) > rv->half - 15.0 && (w > 0.0) == (e->side == SBX_TURNOFF_RIGHT) && o->surf >= 0 &&
            s->f->g.head[o->surf] == s->f->g.head[e->surf])
            return 1;
    }
    return 0;
}

static int take_exit(sbx_sim *s, ac *c, const rw_exit *e, int end)
{
    wayreq r;
    char err[400];
    way *w;
    ground_make_req(s, c, &r);
    r.kind = W_EXIT;
    r.parked = 0;
    r.rw_surf = c->rw_surf;
    r.rw_end = end;
    r.point = e->point;
    r.step = e->step;
    w = way_plan(&s->f->g, &r, &s->work, s->cfg.lang, err, sizeof err);
    if (w == NULL)
        return -1;
    /* Too fast for it, or not on that runway at all: a damaged session can do that. */
    if (stop_ft(ac_fps(c), 7.0) > w->len + 20.0 || sbx_xy_dist(c->p, w->p[0].p) > 500.0 || !way_in_time(w)) {
        way_drop(w);
        return -1;
    }
    ground_drive(s, c, w);
    let_off(s, c);
    return 0;
}

/* Is it that taxiway, on that side? side 0: either. */
static int is_exit(const sbx_sim *s, const rw_exit *e, int surf, int side)
{
    return s->f->g.head[e->surf] == s->f->g.head[surf] && (side == 0 || e->side == side);
}

/* From u along the runway, at v: does it still slow down for that way off, when it brakes hard? */
static int can_exit(const ac *c, const rw_exit *e, double u, double v)
{
    return e->u - e->lead > u + fmax(0.0, v * v - e->v * e->v) / (2.0 * fmin(1.1 * c->t->brake * KT, 8.0));
}

/* The next way off of the taxiway it was told to leave at, or NULL: it cannot take one any more. *soon: it has to brake for it now. */
static const rw_exit *told_exit(const sbx_sim *s, const ac *c, const rwview *rv, int *soon)
{
    const rw_exit *e;
    size_t n = net_exits(&s->f->g, rv, &e), i;
    double u = rw_u(rv, c->p), v = ac_fps(c), br = fmin(0.8 * c->t->brake * KT, 5.0);
    *soon = 0;
    if (c->exit_to < 0)
        return NULL;
    for (i = 0; i < n; i++)
        if (is_exit(s, &e[i], c->exit_to, c->exit_side) && can_exit(c, &e[i], u, v)) {
            *soon = v <= 80.0 || e[i].u - e[i].lead - u < 1.3 * (v * v - e[i].v * e[i].v) / (2.0 * br) + 400.0;
            return &e[i];
        }
    return NULL;
}

/* Leave the runway at the next way off that it can take: on the side asked
 * for or the runway's own, else on the other. */
/* The best of them, from u along the runway at v, but for those tried already; n: none. pass: that side, then the other; in each the
 * free ones before those where someone stands. And all that before one that leads onto another runway before it is clear of this one. A way
 * that leads back is taken when it saves enough of the runway: a small aircraft turns off there, an airliner rolls on. */
#define EXIT_PASSES 8
static size_t best_exit(const sbx_sim *s, const ac *c, const rwview *rv, const rw_exit *e, size_t n, double u, double v, double limit,
                        int pass, const unsigned char *tried)
{
    double br = 0.8 * c->t->brake * KT, sharp = 1000.0 + 30.0 * c->t->length_ft;
    size_t best = n, i;
    int side = c->exit_side;
    if (side == 0) {
        side = s->f->apt.s[rv->surf].turnoff;
        if (rv->end && side != 0)
            side = side == SBX_TURNOFF_LEFT ? SBX_TURNOFF_RIGHT : SBX_TURNOFF_LEFT;
    }
    for (i = 0; i < n; i++) {
        double need = fmax(0.0, (v * v - e[i].v * e[i].v) / (2.0 * fmin(br, 5.0))) + v * 0.6 + e[i].lead + 10.0;
        if (tried[i] || (side != 0 && ((pass & 2) == 0) != (e[i].side == side)) || (pass < 4 && e[i].over < HOLD_RUNWAY_FT + c->t->length_ft))
            continue;
        if (e[i].u < u + need || e[i].u > limit || (!(pass & 1) && exit_taken(s, c, rv, &e[i])))
            continue;
        if (best == n || e[i].u + (e[i].turn > 115.0 ? sharp : 0.0) < e[best].u + (e[best].turn > 115.0 ? sharp : 0.0))
            best = i;
    }
    return best;
}

static int choose_exit(sbx_sim *s, ac *c, const rwview *rv, double limit)
{
    const rw_exit *e;
    size_t n = net_exits(&s->f->g, rv, &e);
    double u = rw_u(rv, c->p), v = ac_fps(c);
    int pass;
    for (pass = 0; pass < EXIT_PASSES; pass++) {
        unsigned char tried[EXITS_MAX] = {0};
        for (;;) {
            size_t best = best_exit(s, c, rv, e, n, u, v, limit, pass, tried);
            if (best == n)
                break;
            if (take_exit(s, c, &e[best], rv->end) == 0)
                return 1;
            tried[best] = 1;
        }
    }
    return 0;
}

/* At the end of the runway and nothing ahead: back to the last way off. */
static int back_track(sbx_sim *s, ac *c)
{
    rwview rv;
    const rw_exit *e;
    size_t n, i;
    double u;
    if (rw_view(&s->f->g, c->rw_surf, !c->rw_end, &rv) != 0)
        return 0;
    n = net_exits(&s->f->g, &rv, &e);
    u = rw_u(&rv, c->p);
    for (i = 0; i < n; i++)
        if (e[i].u > u + 4.0 * turn_radius_ft(c->t) && take_exit(s, c, &e[i], !c->rw_end) == 0)
            return 1;
    for (i = n; i-- > 0;)
        if (take_exit(s, c, &e[i], !c->rw_end) == 0)
            return 1;
    return 0;
}

/* Where it has to stop on that runway: before the one it holds short of, or at the end. */
static double stop_at(sbx_sim *s, ac *c, const rwview *rv)
{
    double end = rv->len - 60.0 - c->t->length_ft / 2.0, t;
    const net_rwy *x = c->lahso >= 0 ? net_runway(&s->f->g, c->lahso) : NULL;
    if (x != NULL && seg_cross(rv->o, rw_at(rv, rv->len, 0.0), x->a, x->b, &t)) {
        double stop = t * rv->len - HOLD_RUNWAY_FT - c->t->length_ft / 2.0;
        if (stop > rw_u(rv, c->p) - 1.0)
            end = fmin(end, stop);
        else
            c->lahso = -1;
    }
    return end;
}

/* The names of ways off, for people: "E5, E6". */
static void add_exit(const sbx_sim *s, const rw_exit *e, char *list, size_t cap)
{
    const char *name = s->f->apt.s[e->surf].name, *p = list;
    size_t n = strlen(list), k = strlen(name);
    while ((p = strstr(p, name)) != NULL) {
        if ((p == list || p[-1] == ' ') && (p[k] == ',' || p[k] == '\0'))
            return;
        p += k;
    }
    if (k > 0 && n + k + 3u < cap)
        text_snprintf(list + n, cap - n, "%s%s", n > 0 ? ", " : "", name);
}

/* `exit E6`: leaves the runway there. 0, or -1 with the reason in err. */
int ground_exit(sbx_sim *s, ac *c, int surf, int side, char *err, size_t cap)
{
    text_lang l = s->cfg.lang;
    rwview rv, back;
    const rw_exit *e;
    size_t n, i;
    char all[160] = "", ahead[160] = "";
    double u, v, end;
    int meets = 0, can = 0, before = 0, stands = c->pub.st == SBX_ST_STOPPED;
    if (ground_rolling_view(s, c, &rv) != 0) {
        copy_str(err, cap, TL(l, sweatbox_refused_not_landing));
        return -1;
    }
    /* What is accepted here is made: it counts from where it begins to brake, a second after the touchdown, and has some feet to spare. */
    if (!c->pub.on_ground) {
        v = lands_kt(s, c, &rv, 0.95) * KT;
        u = rv.thr + aim_ft(&rv, c->t) + 3.8 * lands_kt(s, c, &rv, 1.0) * KT;
    } else {
        double wait = c->way == NULL && !stands ? fmax(0.0, 1.0 - c->pause_s) : 0.0;
        v = ac_fps(c);
        u = rw_u(&rv, c->p) + v * wait;
        v = fmax(0.0, v - 1.5 * KT * wait);
    }
    u += 0.2 * v;
    end = stop_at(s, c, &rv);
    n = net_exits(&s->f->g, &rv, &e);
    for (i = 0; i < n; i++) {
        add_exit(s, &e[i], all, sizeof all);
        if (can_exit(c, &e[i], u, v))
            add_exit(s, &e[i], ahead, sizeof ahead);
        if (is_exit(s, &e[i], surf, side)) {
            meets = 1;
            if (can_exit(c, &e[i], u, v)) {
                can = 1;
                before |= e[i].u < end;
            }
        }
    }
    if (!can && stands && rw_view(&s->f->g, c->rw_surf, !c->rw_end, &back) == 0) { /* behind it: it turns round */
        n = net_exits(&s->f->g, &back, &e);
        for (i = 0; i < n && !can; i++)
            if (is_exit(s, &e[i], surf, side == 0 ? 0 : side == SBX_TURNOFF_LEFT ? SBX_TURNOFF_RIGHT : SBX_TURNOFF_LEFT)) {
                meets = 1;
                can = take_exit(s, c, &e[i], !c->rw_end) == 0;
            }
    }
    if (!meets) {
        if (all[0] != '\0')
            text_snprintf(err, cap, TL(l, sweatbox_refused_exit_not_there), s->f->apt.s[surf].name, rw_name(&s->f->g, c->rw_surf, c->rw_end), all);
        else
            text_snprintf(err, cap, TL(l, sweatbox_refused_exit_none), rw_name(&s->f->g, c->rw_surf, c->rw_end));
        return -1;
    }
    if (!can) {
        if (ahead[0] != '\0')
            text_snprintf(err, cap, TL(l, sweatbox_refused_exit_late), s->f->apt.s[surf].name, ahead);
        else
            text_snprintf(err, cap, TL(l, sweatbox_refused_exit_too_late), s->f->apt.s[surf].name);
        return -1;
    }
    c->exit_to = s->f->g.head[surf];
    c->exit_side = side;
    c->pub.landing = SBX_LAND_FULL_STOP;
    if (stands && (c->way != NULL || c->lahso < 0 || before)) { /* else it goes on after `res` */
        c->waiting_go = 0;
        c->pub.st = SBX_ST_LANDING;
        if (c->way == NULL)
            c->pause_s = 5.0;
    }
    return 0;
}

/* The speed a step later, on the landing roll from the second after the touchdown on: it has to stop in `left` feet. soon: it brakes for the
 * way off that it was told. */
static double roll_out(const ac *c, double v, double left, int soon)
{
    double br = c->t->brake * KT, v2 = v > 76.0 ? fmax(v - (soon ? 1.1 : 0.8) * br * DT, 76.0) : v; /* 45 knots, until there is a way off */
    double stop = brake_to(v, left, 0.6 * br);
    if (stop < v2)
        return fmax(stop, v - fmin(1.3 * br, 12.0) * DT);
    return v < 40.0 && v2 < 40.0 ? fmin(v + SPEED_UP_FT * DT, fmin(40.0, stop)) : v2;
}

static void landing_step(sbx_sim *s, ac *c, const rwview *rv)
{
    double v = ac_fps(c), v2, u = rw_u(rv, c->p), br = c->t->brake * KT, end;
    const rw_exit *told;
    int soon;
    c->pub.pitch = toward(c->pub.pitch, 0.0, 2.0 * DT);
    c->pause_s += DT; /* since the touchdown */
    if (c->pub.landing == SBX_LAND_TOUCH_GO || (c->pub.landing == SBX_LAND_LOW_APP)) {
        v2 = v - 1.2 * KT * DT;
        roll(c, rv, v, v2);
        if (c->pause_s >= 4.0 || u > rv->len * 0.55 || v2 < 0.72 * c->t->rotate_kt * KT) {
            c->pause_s = 0.0;
            c->counted &= ~1;
            ground_begin_roll(s, c);
        }
        return;
    }
    if (c->pub.landing == SBX_LAND_STOP_GO) {
        v2 = fmax(0.0, c->pause_s < 1.5 ? v - 1.5 * KT * DT : fmin(v - 0.8 * br * DT, v));
        roll(c, rv, v, v2);
        if (v2 < STILL) {
            c->pub.st = SBX_ST_STOPPED;
            c->counted &= ~1;
            c->waiting_go = c->sg_s < 0.0;
            c->pause_s = fmax(c->sg_s, 0.0);
            sim_report(s, c, TL(s->cfg.lang, sweatbox_report_stopped), rw_name(&s->f->g, c->rw_surf, c->rw_end));
        }
        return;
    }
    end = stop_at(s, c, rv);
    told = told_exit(s, c, rv, &soon);
    v2 = c->pause_s < 1.0 ? v - 1.5 * KT * DT : roll_out(c, v, end - u, soon);
    roll(c, rv, v, v2);
    if (c->pause_s < 1.0)
        return;
    if (c->pend[0] != '\0' && c->pause_s < 1.0 + DT && c->exit_to < 0 && c->exit_side == 0) { /* told on final */
        char path[SBX_LINE_MAX + 1], err[400], note[8];
        copy_str(path, sizeof path, c->pend);
        if (ground_taxi(s, c, path, err, sizeof err, note, sizeof note) != 0) {
            int at = names_exit(s, c, path);
            char e2[400];
            if (s->work < 0) { /* too many others have asked in this step: from where it has left the runway */
                c->exit_to = at;
            } else if (at >= 0 && ground_exit(s, c, at, 0, e2, sizeof e2) != 0) { /* else it brakes harder, as for `exit` */
                c->pend[0] = '\0';
                c->no_stop = 0;
                sim_report(s, c, TL(s->cfg.lang, sweatbox_report_unable), err);
            }
        }
        if (c->way != NULL)
            return;
        told = told_exit(s, c, rv, &soon);
    }
    if (told != NULL) {
        if (soon && (c->lahso < 0 || told->u <= end) && take_exit(s, c, told, rv->end) == 0)
            return;
    } else {
        if (c->exit_to >= 0) {
            sim_report(s, c, TL(s->cfg.lang, sweatbox_report_exit_missed), s->f->apt.s[c->exit_to].name);
            ground_any_exit(c);
        }
        if (choose_exit(s, c, rv, c->lahso >= 0 ? end : 1e9))
            return;
    }
    if (v2 < STILL && end - rw_u(rv, c->p) < 2.0) {
        if (c->lahso >= 0) {
            c->pub.st = SBX_ST_STOPPED;
            c->waiting_go = 1;
            sim_report(s, c, TL(s->cfg.lang, sweatbox_report_holding_short), use_name(s, c->slot, c->lahso));
        } else if (!back_track(s, c)) {
            c->pub.st = SBX_ST_STOPPED;
            c->waiting_go = 1;
            sim_report(s, c, TL(s->cfg.lang, sweatbox_report_stopped), rw_name(&s->f->g, c->rw_surf, c->rw_end));
        }
    }
}

/* ---- what comes after that ----------------------------------------------------------- */

#define ROLL_STEPS 1500 /* five minutes */

/* Where it will leave the runway, when nothing comes in between: it rolls along it from u, at v, as landing_step has it do. NULL: it
 * cannot say. */
static const rw_exit *exit_ahead(sbx_sim *s, ac *c, const rwview *rv, double u, double v)
{
    static const unsigned char none[EXITS_MAX];
    const rw_exit *e;
    size_t n = net_exits(&s->f->g, rv, &e), i;
    double end = stop_at(s, c, rv), limit = c->lahso >= 0 ? end : 1e9;
    int pass, k;
    for (i = 0; c->exit_to >= 0 && i < n; i++)
        if (is_exit(s, &e[i], c->exit_to, c->exit_side) && can_exit(c, &e[i], u, v))
            return &e[i];
    for (k = 0; k < ROLL_STEPS && u < rv->len; k++) {
        double v2;
        for (pass = 0; pass < EXIT_PASSES; pass++)
            if ((i = best_exit(s, c, rv, e, n, u, v, limit, pass, none)) < n)
                return &e[i];
        v2 = roll_out(c, v, end - u, 0);
        u += (v + v2) / 2.0 * DT;
        v = v2;
        if (v < STILL && limit < 1e9) { /* it holds short, and goes on when it is told */
            limit = 1e9;
            end = rv->len - 60.0 - c->t->length_ft / 2.0;
        } else if (v < STILL)
            break;
    }
    return NULL;
}

/* The same as take_exit gives it, for one that is not there yet. */
static way *exit_way(sbx_sim *s, const ac *c, const rwview *rv, const rw_exit *e, long *work)
{
    wayreq r;
    char err[400];
    ground_make_req(s, c, &r);
    r.kind = W_EXIT;
    r.parked = 0;
    r.from.p = rw_at(rv, e->u - e->lead - 1.0, 0.0);
    r.from.h = rv->course;
    r.v = e->v;
    r.surf = rv->surf;
    r.rw_surf = c->rw_surf;
    r.rw_end = c->rw_end;
    r.point = e->point;
    r.step = e->step;
    return way_plan(&s->f->g, &r, work, s->cfg.lang, err, sizeof err);
}

/* Where `pend` leads from the way off the runway `off`: from where it goes on without a stop when it can, else from its end (as drive_step
 * and way_ended have it). from: that part of `off` before it is in it too, from there on. */
static way *from_exit(sbx_sim *s, const ac *c, const way *off, double from, long *work)
{
    char err[400];
    double at = fmax(off->s_off, off->len - stop_ft(usual_fps(c), TAXI_SLOW_FT) - 20.0);
    int round;
    for (round = 0; round < 2 && *work >= 0; round++, at = off->len) {
        wayreq r;
        waypt q;
        size_t wi = 0;
        way *w, *all;
        way_at(off, at, &wi, &q);
        ground_make_req(s, c, &r);
        copy_str(r.path, sizeof r.path, c->pend);
        r.from.p = q.p;
        r.from.h = q.h;
        r.surf = q.surf;
        r.parked = 0;
        r.v = round == 0 ? fmin(usual_fps(c), q.v) : 0.0;
        if (round == 0) {
            r.rw_surf = off->req.rw_surf;
            r.rw_end = off->req.rw_end;
        }
        w = way_plan(&s->f->g, &r, work, s->cfg.lang, err, sizeof err);
        if (w == NULL || (round == 0 && (w->loose || !way_in_time(w) || !can_hold(w)))) {
            way_drop(w);
            continue;
        }
        if (from >= at - 1.0)
            return w;
        all = way_join(off, from, at, w);
        way_drop(w);
        return all;
    }
    return NULL;
}

/* The route for after the landing: it is on final, or rolls and does not leave the runway yet. */
static way *from_runway(sbx_sim *s, ac *c, const rwview *rv, long *work)
{
    const rw_exit *e;
    char err[400];
    wayreq r;
    way *w = NULL, *off;
    double u, v;
    if (!c->pub.on_ground) {
        v = lands_kt(s, c, rv, 0.94) * KT;
        u = rv->thr + aim_ft(rv, c->t) + LANDS_S * v;
    } else {
        v = ac_fps(c);
        u = rw_u(rv, c->p);
    }
    ground_make_req(s, c, &r);
    copy_str(r.path, sizeof r.path, c->pend);
    r.parked = 0;
    r.from.h = rv->course;
    r.surf = rv->surf;
    if ((!c->pub.on_ground || (c->pub.st == SBX_ST_LANDING && c->pause_s < 1.0)) && c->exit_to < 0 && c->exit_side == 0) {
        /* As it will be told a second after the touchdown. */
        r.from.p = rw_at(rv, u, 0.0);
        r.v = v;
        r.rw_surf = c->rw_surf;
        r.rw_end = c->rw_end;
        w = way_plan(&s->f->g, &r, work, s->cfg.lang, err, sizeof err);
        if (w != NULL && way_in_time(w) && !beyond_lahso(s, c, w)) {
            off = way_join(w, fmax(0.0, w->s_off - 1.0), w->len, NULL); /* the runway itself says nothing */
            way_drop(w);
            return off;
        }
        way_drop(w);
        w = NULL;
    }
    e = exit_ahead(s, c, rv, u, v);
    if (e != NULL && *work >= 0 && (off = exit_way(s, c, rv, e, work)) != NULL) {
        w = from_exit(s, c, off, 0.0, work);
        way_drop(off);
    }
    if (w != NULL || *work < 0)
        return w;
    r.from.p = rw_at(rv, clampd(u, 0.0, rv->len - 60.0), 0.0); /* it turns round, or nobody knows */
    r.v = 0.0;
    r.rw_surf = r.rw_end = -1;
    return way_plan(&s->f->g, &r, work, s->cfg.lang, err, sizeof err);
}

void ground_ahead(sbx_sim *s, ac *c)
{
    const way *w = c->way;
    uint32_t of[4];
    long work = s->ahead;
    rwview rv;
    if (c->pend[0] == '\0' || !sim_have(s)) {
        if (c->then != NULL || c->then_of[0] != 0)
            no_then(c);
        return;
    }
    of[0] = 1u | (c->pub.on_ground ? 2u : 0) | (c->pub.st == SBX_ST_STOPPED ? 4u : 0) | (uint32_t)(c->exit_side + 1) << 4 |
            (uint32_t)(c->rw_end + 1) << 8 | (c->pub.on_ground && w == NULL && c->pause_s < 1.0 ? 1u << 12 : 0);
    of[1] = w != NULL ? w->no : 0;
    of[2] = (uint32_t)(c->exit_to + 1);
    of[3] = (uint32_t)(c->rw_surf + 1) << 16 | (uint32_t)(c->lahso + 1);
    if (memcmp(of, c->then_of, sizeof of) == 0 || work < 0)
        return;
    {
        way *was = c->then;
        c->then = NULL;
        if (ways_bytes(s) > WAYS_BYTES)
            ; /* too many: it is told when it is there */
        else if (w != NULL && w->req.kind == W_PUSH) {
            wayreq r;
            char err[400];
            ground_make_req(s, c, &r);
            copy_str(r.path, sizeof r.path, c->pend);
            from_push(w, &r);
            c->then = way_plan(&s->f->g, &r, &work, s->cfg.lang, err, sizeof err);
        } else if (w != NULL)
            c->then = from_exit(s, c, w, 1e9, &work);
        else if (ground_rolling_view(s, c, &rv) == 0)
            c->then = from_runway(s, c, &rv, &work);
        s->ahead = work;
        if (c->then == NULL && work < 0) { /* too much for this step: in the next one. Until then the last one is better than none */
            c->then = was;
            return;
        }
        way_drop(was);
    }
    if (c->then != NULL)
        c->then->no = ++s->ways;
    memcpy(c->then_of, of, sizeof of);
}

void ground_step(sbx_sim *s, ac *c)
{
    rwview rv;
    if (c->way != NULL) {
        drive_step(s, c);
        return;
    }
    switch (c->pub.st) {
    case SBX_ST_TAKEOFF:
        if (ground_rolling_view(s, c, &rv) == 0) {
            takeoff_step(s, c, &rv);
            return;
        }
        break;
    case SBX_ST_LANDING:
        if (ground_rolling_view(s, c, &rv) == 0) {
            landing_step(s, c, &rv);
            return;
        }
        break;
    case SBX_ST_POSITION:
        if (c->pub.cleared_takeoff && ground_rolling_view(s, c, &rv) == 0) {
            ground_begin_roll(s, c);
            takeoff_step(s, c, &rv);
            return;
        }
        break;
    case SBX_ST_STOPPED:
        if (!c->waiting_go) {
            c->pause_s -= DT;
            if (c->pause_s <= 0.0 && ground_rolling_view(s, c, &rv) == 0) {
                c->pause_s = 0.0;
                ground_begin_roll(s, c);
                takeoff_step(s, c, &rv);
                return;
            }
        }
        break;
    default:
        break;
    }
    /* stands, or comes to a stop */
    {
        double v = ac_fps(c), v2 = fmax(0.0, v - 5.0 * DT);
        put(c, xy_go(c->p, c->pub.hdg, (v + v2) * 0.5 * DT), c->pub.hdg, v2);
        c->pub.pitch = toward(c->pub.pitch, 0.0, 2.0 * DT);
    }
}

/* ---- keeping apart while taxiing ----------------------------------------------------- */

typedef struct {
    double at;            /* feet ahead on the way to where the other is */
    double gap;           /* how close it gets */
} seen;

/* Which way it moves there: tail first it is not the way its nose points. */
static double moves_to(const way *w, const waypt *q)
{
    return w->back > q->s ? sbx_norm360(q->h + 180.0) : q->h;
}

/* Does its body stand on or beside my way within `look` feet? */
static int sees(const ac *me, const ac *o, double look, double wide, seen *r)
{
    double d, best = wide;
    size_t wi = me->wi;
    int hit = 0;
    double step = fmax(8.0, look / 40.0), e = sbx_xy_dist(me->p, o->p);
    if (e > look + wide + 50.0)
        return 0;
    for (d = 0.0; d <= look; d += step) {
        double x;
        if (me->s + d > me->way->len)
            break;
        x = sbx_xy_dist(way_xy(me->way, me->s + d, &wi), o->p);
        if (x < best) {
            best = x;
            r->at = d;
            r->gap = x;
            hit = 1;
        } else if (hit && x > best + 60.0)
            break;
    }
    return hit;
}

double ground_wide(const ac *me, const ac *o)
{
    if (o->pub.st == SBX_ST_PARKED)
        return 0.2 * (me->t->span_ft + o->t->span_ft);
    return 0.40 * me->t->span_ft + 0.33 * fmax(o->t->span_ft, o->t->length_ft);
}

static int taxiing(const ac *c)
{
    return c->pub.on_ground && c->way != NULL && c->pub.st != SBX_ST_LANDING && !c->dead;
}

/* Feet of its way that it will surely use: to its next stop. */
static double claim(const ac *c)
{
    double v = ac_fps(c), d = stop_ft(v, TAXI_SLOW_FT) + 60.0;
    int h = next_hold(c);
    if (v < 1.0 || c->stop)
        return 0.0;
    if (h >= 0)
        d = fmin(d, c->way->hold[h].s - c->s);
    if (c->gap_s >= 0.0)
        d = fmin(d, c->gap_s - c->s);
    return fmin(fmax(d, 0.0), c->way->len - c->s);
}

/* Where two ways cross ahead: feet for me and for the other. */
static int ways_cross(const ac *me, const ac *o, double look, double wide, double *mine, double *theirs)
{
    double cl = claim(o), a, b, step = 25.0;
    size_t wi = me->wi, wo;
    xy p;
    if (cl < 20.0)
        return 0;
    for (a = 0.0; a <= look && me->s + a <= me->way->len; a += step) {
        p = way_xy(me->way, me->s + a, &wi);
        if (sbx_xy_dist(p, o->p) > cl + wide)
            continue;
        wo = o->wi;
        for (b = 20.0; b <= cl; b += step) {
            if (sbx_xy_dist(p, way_xy(o->way, o->s + b, &wo)) < wide) {
                waypt q, r;
                way_at(me->way, me->s + a, &wi, &q);
                way_at(o->way, o->s + b, &wo, &r);
                if (fabs(sbx_angle(moves_to(me->way, &q), moves_to(o->way, &r))) < 30.0)
                    return 0; /* one behind the other */
                *mine = a;
                *theirs = b;
                return 1;
            }
        }
    }
    return 0;
}

/* only: behind that one alone, 0: behind everybody. */
static void space_one(sbx_sim *s, ac *c, uint32_t only)
{
    double v = ac_fps(c), look = stop_ft(v, TAXI_SLOW_FT) + 130.0 + 1.6 * c->t->length_ft, stop = 1e9;
    uint32_t who = 0, first = c->gives_to;
    size_t i;
    int h = next_hold(c);
    double wait = give_way_at(s, c);
    c->giving = 0;
    if (h >= 0)
        look = fmin(look, c->way->hold[h].s - c->s + c->t->length_ft);
    for (i = 0; i < s->st.n; i++) {
        ac *o = &s->st.a[i];
        double wide, room, at, mine, theirs;
        seen m, t;
        unsigned k;
        if (o == c || (only != 0 && o->pub.id != only) || !o->pub.on_ground || o->dead || !sim_same_field(o, c) || fabs(o->p.x - c->p.x) > look + 700.0 || fabs(o->p.y - c->p.y) > look + 700.0)
            continue;
        for (k = 0; k < PASS_MAX && c->pass[k] != o->pub.id; k++) {}
        if (k < PASS_MAX) {
            if (sbx_xy_dist(o->p, c->p) > 450.0)
                c->pass[k] = 0;
            continue;
        }
        wide = ground_wide(c, o);
        room = 0.5 * c->t->length_ft + 0.5 * fmax(o->t->length_ft, o->t->span_ft) + 25.0 + 0.2 * c->t->length_ft;
        if (sees(c, o, look, wide, &m)) {
            double turn;
            size_t wi = c->wi;
            waypt q;
            if (m.at < 1.0) {
                /* beside or behind me already: only what is ahead counts */
                double b = fabs(sbx_angle(c->pub.track, xy_bearing(c->p, o->p)));
                if (b > 75.0)
                    continue;
            }
            way_at(c->way, c->s + m.at, &wi, &q);
            turn = fabs(sbx_angle(moves_to(c->way, &q), o->pub.track));
            at = m.at - room;
            if (taxiing(o) && turn < 60.0) {
                double vo = ac_fps(o);
                at += vo * vo / (2.0 * TAXI_SLOW_FT);
            } else if (taxiing(o) && turn < 140.0 && sees(o, c, stop_ft(ac_fps(o), TAXI_SLOW_FT) + 130.0 + 1.6 * o->t->length_ft, ground_wide(o, c), &t)) {
                /* each stands in the other's way at a crossing: the nearer one goes */
                if (t.at > m.at + 1.0 || (fabs(t.at - m.at) <= 1.0 && c->pub.id < o->pub.id))
                    continue;
            }
            if (at < stop) {
                stop = at;
                who = o->pub.id;
            }
            continue;
        }
        if (taxiing(o) && ways_cross(c, o, look, wide, &mine, &theirs)) {
            double tm = mine / fmax(v, 6.0), to = theirs / fmax(ac_fps(o), 6.0);
            if (tm < to - 0.5 || (fabs(tm - to) <= 0.5 && c->pub.id < o->pub.id))
                continue;
            at = mine - 0.5 * c->t->length_ft - wide * 0.5 - 20.0;
            if (at < stop_ft(v, 4.0))
                continue; /* too late to stop short of it */
            if (at < stop) {
                stop = at;
                who = o->pub.id;
            }
        }
    }
    if (wait >= 0.0 && wait - c->s <= stop) {
        stop = wait - c->s;
        who = first;
        c->giving = 1;
    }
    if (who == 0) {
        c->gap_s = -1.0;
        c->behind = 0;
        return;
    }
    /* standing, it waits for some room before it goes on */
    if (v < STILL && c->gap_s >= 0.0 && stop < 25.0)
        stop = 0.0;
    c->gap_s = c->s + fmax(stop, 0.0);
    c->behind = who;
}

/* Someone who waits and waits says why. */
static void stuck(sbx_sim *s, ac *c, double secs)
{
    const ac *o, *p;
    int n = 0;
    if (c->pub.st != SBX_ST_FOLLOW || c->behind == 0) {
        c->wait_s = c->gives_still = 0.0;
        c->told_stuck = 0;
        return;
    }
    c->wait_s += secs;
    if (c->giving && c->told_stuck && (o = sim_get(s, c->behind)) != NULL && o->pub.gs_kt > 0.1) /* it does, after all */
        c->told_stuck = 0;
    if (c->told_stuck || c->wait_s < 20.0 || (s->st.ms / SBX_STEP_MS + c->pub.id) % 5u != 0)
        return; /* once a second: a long queue is a long walk */
    o = sim_get(s, c->behind);
    if (o == NULL)
        return;
    if (c->giving) {
        c->gives_still = o->pub.gs_kt < 0.1 ? c->gives_still + 5.0 * secs : 0.0;
        if (c->gives_still > 90.0) {
            c->told_stuck = 1;
            sim_report(s, c, TL(s->cfg.lang, sweatbox_report_first_stands), o->pub.callsign);
        }
        return;
    }
    if (o->behind == c->pub.id) {
        c->told_stuck = 1;
        if (c->pub.id < o->pub.id || o->told_stuck == 0)
            sim_report(s, c, TL(s->cfg.lang, sweatbox_report_nose_to_nose), o->pub.callsign);
        return;
    }
    for (p = o; p != NULL && p->behind != 0 && n < 100; n++) {
        p = sim_get(s, p->behind);
        if (p == c) {
            c->told_stuck = 1;
            sim_report(s, c, TL(s->cfg.lang, sweatbox_report_nobody_can_move), o->pub.callsign);
            return;
        }
    }
    if (c->wait_s > 90.0 && o->pub.gs_kt < 0.1 && (o->way == NULL || o->stop)) {
        c->told_stuck = 1;
        sim_report(s, c, TL(s->cfg.lang, sweatbox_report_stopped_behind), o->pub.callsign);
    }
}

/* A command has let it go, stopped it or given it another way: what it does now. */
void ground_told(sbx_sim *s, ac *c)
{
    if (!c->pub.on_ground || c->way == NULL)
        return;
    if ((s->st.spacing || c->gives_to != 0) && taxiing(c) && ac_fps(c) < STILL) {
        c->gap_s = c->s; /* it stands: it wants some room to begin */
        space_one(s, c, s->st.spacing ? 0 : c->gives_to);
    }
    way_state(s, c);
}

void ground_spacing(sbx_sim *s)
{
    size_t i;
    uint32_t turn = s->st.ms / SBX_STEP_MS;
    for (i = 0; i < s->st.n; i++) {
        ac *c = &s->st.a[i];
        sim_about(s, c);
        if (!taxiing(c)) {
            c->behind = 0;
            c->giving = 0;
            if (c->gives_to != 0 && c->way == NULL)
                (void)give_way_at(s, c);
            continue;
        }
        if (!s->st.spacing && c->gives_to == 0) {
            c->gap_s = -1.0;
            c->behind = 0;
            continue;
        }
        if ((turn + c->pub.id) % 2 == 0) /* every other step will do */
            space_one(s, c, s->st.spacing ? 0 : c->gives_to);
        stuck(s, c, DT);
    }
    sim_rest(s);
}

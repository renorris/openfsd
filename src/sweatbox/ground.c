/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Aircraft on the ground: along a way (taxi, lining up, leaving a runway) or
 * along a runway (takeoff and landing roll). */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "sweatbox/internal.h"
#include "text/sweatbox.h"

#define SPEED_UP_FT 2.0   /* ft/s2 when taxiing */
#define HARD_FT 8.0       /* ft/s2: as hard as it brakes when it has to */
#define STILL 0.05        /* ft/s: stands */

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
    ground_no_way(c);
    c->way = w;
    w->no = ++s->ways;
    c->held = (1u << w->nhold) - 1u;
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
    (void)s;
    memset(r, 0, sizeof *r);
    r->kind = W_TAXI;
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
    if (!s->have_apt || c->rw_surf < 0)
        return -1;
    return rw_view(&s->g, c->rw_surf, c->rw_end, v);
}

static size_t ways_bytes(const sbx_sim *s)
{
    size_t i, sum = 0;
    for (i = 0; i < s->st.n; i++)
        sum += s->st.a[i].way != NULL ? way_bytes(s->st.a[i].way) : 0;
    return sum;
}

int ground_taxi(sbx_sim *s, ac *c, const char *path, char *err, size_t cap, char *note, size_t ncap)
{
    wayreq r;
    way *w;
    int landed = c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_CLEARING;
    int nostop = c->no_stop;
    ground_make_req(s, c, &r);
    copy_str(r.path, sizeof r.path, path);
    if (c->pub.st == SBX_ST_CLEARING || (c->pub.st == SBX_ST_LANDING && c->surf == c->rw_surf)) {
        r.rw_surf = c->rw_surf;
        r.rw_end = c->rw_end;
    }
    if (ways_bytes(s) > WAYS_BYTES) {
        copy_str(err, cap, TL(s->cfg.lang, sweatbox_route_too_many_routes));
        return -1;
    }
    if (c->way != NULL && c->way->req.kind == W_PUSH && !c->stop && c->s < c->way->len - 0.1) {
        /* Once it has been pushed back. */
        waypt end;
        size_t wi = 0;
        way_at(c->way, c->way->len, &wi, &end);
        r.from.p = end.p;
        r.from.h = end.h;
        r.surf = end.surf;
        r.v = 0.0;
        r.parked = end.surf < 0;
        w = way_plan(&s->g, &r, &s->work, s->cfg.lang, err, cap);
        if (w == NULL)
            return -1;
        copy_str(note, ncap, w->note);
        way_drop(w);
        copy_str(c->pend, sizeof c->pend, path);
        return 0;
    }
    w = way_plan(&s->g, &r, &s->work, s->cfg.lang, err, cap);
    if (landed && (w == NULL || (w->loose && c->way != NULL))) {
        /* Not from here, or only by a way that it was not told, and it turns off already: from where it will be clear. */
        wayreq q = r;
        char e2[400];
        way *then;
        if (c->way != NULL) {
            waypt end;
            size_t wi = 0;
            way_at(c->way, c->way->len, &wi, &end);
            q.from.p = end.p;
            q.from.h = end.h;
            q.surf = end.surf;
            q.v = 0.0;
            q.rw_surf = q.rw_end = -1;
            then = way_plan(&s->g, &q, &s->work, s->cfg.lang, e2, sizeof e2);
            if (then != NULL) {
                copy_str(note, ncap, then->note);
                way_drop(then);
                way_drop(w);
                copy_str(c->pend, sizeof c->pend, path);
                return 0;
            }
            if (w == NULL)
                copy_str(err, cap, e2);
        }
    }
    if (w == NULL)
        return -1;
    copy_str(note, ncap, w->note);
    c->pend[0] = '\0';
    c->pub.cleared_takeoff = 0;
    c->line_up = 0;
    if (w->dep_surf >= 0)
        c->dep_hdg = -1.0;
    ground_drive(s, c, w);
    c->no_stop = landed ? nostop : 0;
    if (!landed) {
        c->pub.st = SBX_ST_TAXI;
        c->pub.landing = w->dep_surf >= 0 ? c->pub.landing : SBX_LAND_FULL_STOP;
    }
    return 0;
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
    w = way_plan(&s->g, &r, &s->work, s->cfg.lang, err, cap);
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
    const char *space = s->apt.s[park].name;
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
    return surf >= 0 && (size_t)surf < s->apt.ns ? s->apt.s[surf].name : "";
}

static void say_clear(sbx_sim *s, ac *c, int rw_surf, int rw_end)
{
    const char *on = surf_name(s, c->surf);
    if (on[0] != '\0' && s->apt.s[c->surf].kind == SBX_TAXIWAY)
        sim_report(s, c, TL(s->cfg.lang, sweatbox_report_clear_on), rw_name(&s->g, rw_surf, rw_end), on);
    else
        sim_report(s, c, TL(s->cfg.lang, sweatbox_report_clear), rw_name(&s->g, rw_surf, rw_end));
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
        c->exit_side = 0;
        c->lahso = -1;
        c->pub.traffic = 0;
        c->pub.landing = SBX_LAND_FULL_STOP;
        if (c->pend[0] != '\0') {
            char path[SBX_LINE_MAX + 1], err[400], note[8];
            int go = c->no_stop;
            copy_str(path, sizeof path, c->pend);
            if (ground_taxi(s, c, path, err, sizeof err, note, sizeof note) != 0) {
                c->pend[0] = '\0';
                sim_report(s, c, TL(s->cfg.lang, sweatbox_report_unable), err);
            } else if (!go) {
                c->stop = 1; /* `res` sends it on */
                c->pub.st = SBX_ST_CLEAR;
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
        if (c->pend[0] != '\0') {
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
            sim_report(s, c, TL(s->cfg.lang, sweatbox_report_end), surf_name(s, surf));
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
                sim_report(s, c, TL(s->cfg.lang, sweatbox_report_holding_short), w->hold[i].name);
        }
        return;
    }
    if (still && c->gap_s >= 0.0 && c->gap_s - c->s < 1.0) {
        c->pub.st = SBX_ST_FOLLOW;
        return;
    }
    if (w->req.rw_surf >= 0 && c->s < w->s_off && was != SBX_ST_CLEARING) {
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

static void drive_step(sbx_sim *s, ac *c)
{
    way *w = c->way;
    double v = ac_fps(c), slow, v2, cap, ds, d = w->len - c->s, dh, most;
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
    if (c->pub.cleared_takeoff && w->dep_surf >= 0 && rw_view(&s->g, w->dep_surf, w->dep_end, &rv) == 0 && c->s > w->back &&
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
    if (rolling && q.v > c->t->taxi_kt * KT - 1.0)
        cap = fmax(cap, fmin(76.0, sqrt(w->p[wi + 1 < w->n ? wi + 1 : wi].e * w->p[wi + 1 < w->n ? wi + 1 : wi].e +
                                        10.0 * fmax(w->s_off - c->s - v * DT, 0.0))));
    /* every stop on the way counts as the end */
    if (c->stop) {
        v2 = fmax(v - 4.0 * DT, 0.0);
    } else {
        double stop = brake_to(v, d, rolling ? fmin(slow, 5.0) : TAXI_SLOW_FT);
        v2 = fmin(v + SPEED_UP_FT * DT, cap);
        if (v2 < v - slow * DT)
            v2 = fmax(v2, v - (v > cap + 1.0 ? HARD_FT : slow) * DT); /* told late: harder */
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
    most = ds / (0.45 * turn_radius_ft(c->t)) / RAD; /* wheels only turn it while they roll */
    dh = clampd(dh, -most, most);
    put(c, p, sbx_norm360(c->pub.hdg + dh), v2);
    if (ds < 0.02)
        c->pub.track = w->back > c->s ? sbx_norm360(c->pub.hdg + 180.0) : c->pub.hdg;
    c->surf = q.surf;
    c->pub.pitch = toward(c->pub.pitch, 0.0, 2.0 * DT);

    if (!c->pushed && w->back > 0.0 && c->s >= w->back - 0.05 && v2 < STILL) {
        c->pushed = 1;
        c->pause_s = 8.0; /* the tug leaves */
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
    most = fmin(3.0 * DT, ds / (0.45 * turn_radius_ft(c->t)) / RAD);
    h = clampd(h * 0.25, -most, most);
    h = sbx_norm360(c->pub.hdg + h);
    put(c, xy_go(c->p, h, ds), h, v2);
    if (ds < 0.02)
        c->pub.track = c->pub.hdg;
    c->surf = rv->surf;
}

void ground_begin_roll(sbx_sim *s, ac *c)
{
    rwview rv;
    double v = ac_fps(c), vr = c->t->rotate_kt * KT * 1.06, room, need;
    ground_no_way(c);
    c->line_up = 0;
    c->abort = 0;
    c->waiting_go = 0;
    c->pub.st = SBX_ST_TAKEOFF;
    c->pub.cleared_takeoff = 1;
    c->roll_acc = c->t->roll_accel * KT;
    if (ground_rolling_view(s, c, &rv) != 0)
        return;
    c->surf = c->rw_surf;
    /* A short runway: full power, light load. */
    room = 0.85 * (rv.len - rw_u(&rv, c->p));
    need = (vr * vr - v * v) / (2.0 * c->roll_acc);
    if (need > room && room > 100.0)
        c->roll_acc = fmin(c->roll_acc * need / room, c->roll_acc * 1.7);
}

static void takeoff_step(sbx_sim *s, ac *c, const rwview *rv)
{
    double v = ac_fps(c), v2, vr = c->t->rotate_kt * KT, nose = c->t->engine == 'J' ? 8.0 : 6.0;
    if (c->abort) {
        v2 = fmax(0.0, v - 0.9 * c->t->brake * KT * DT);
        roll(c, rv, v, v2);
        c->pub.pitch = toward(c->pub.pitch, 0.0, 2.0 * DT);
        if (v2 < STILL) {
            c->abort = 0;
            c->pub.st = SBX_ST_POSITION;
            sim_report(s, c, TL(s->cfg.lang, sweatbox_report_stopped), rw_name(&s->g, c->rw_surf, c->rw_end));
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
        if (!(c->counted & 2)) {
            s->st.departures++;
            c->counted |= 2;
        }
        pattern_climb_out(s, c);
    }
}

void ground_touchdown(sbx_sim *s, ac *c)
{
    c->pub.on_ground = 1;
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
    c->counted &= ~2; /* the next takeoff counts again */
    if (!(c->counted & 1)) {
        s->st.arrivals++;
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
        if (o == c || !o->pub.on_ground || o->pub.st == SBX_ST_PARKED || sbx_xy_dist(o->p, s->g.p[e->point]) > 450.0)
            continue;
        w = rw_w(rv, o->p);
        if (fabs(w) > rv->half - 15.0 && (w > 0.0) == (e->side == SBX_TURNOFF_RIGHT) && o->surf >= 0 &&
            s->g.head[o->surf] == s->g.head[e->surf])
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
    w = way_plan(&s->g, &r, &s->work, s->cfg.lang, err, sizeof err);
    if (w == NULL)
        return -1;
    /* Too fast for it, or not on that runway at all: a damaged session can do that. */
    if (stop_ft(ac_fps(c), 7.0) > w->len + 20.0 || sbx_xy_dist(c->p, w->p[0].p) > 500.0) {
        way_drop(w);
        return -1;
    }
    ground_drive(s, c, w);
    return 0;
}

/* Leave the runway at the next way off that it can take: on the side asked
 * for or the runway's own, else on the other. */
static int choose_exit(sbx_sim *s, ac *c, const rwview *rv, double limit)
{
    const rw_exit *e;
    size_t n = net_exits(&s->g, rv, &e), i;
    double u = rw_u(rv, c->p), v = ac_fps(c), br = 0.8 * c->t->brake * KT, sharp;
    int side = c->exit_side, pass;
    if (side == 0) {
        side = s->apt.s[rv->surf].turnoff;
        if (rv->end && side != 0)
            side = side == SBX_TURNOFF_LEFT ? SBX_TURNOFF_RIGHT : SBX_TURNOFF_LEFT;
    }
    /* That side, then the other; in each the free ones before those where
     * someone stands. A way that leads back is taken when it saves enough of
     * the runway: a small aircraft turns off there, an airliner rolls on. */
    sharp = 1000.0 + 30.0 * c->t->length_ft;
    for (pass = 0; pass < 4; pass++) {
        unsigned char tried[EXITS_MAX] = {0};
        for (;;) {
            size_t best = n;
            for (i = 0; i < n; i++) {
                double need = fmax(0.0, (v * v - e[i].v * e[i].v) / (2.0 * fmin(br, 5.0))) + v * 0.6 + e[i].lead + 10.0;
                if (tried[i] || (side != 0 && (pass < 2) != (e[i].side == side)))
                    continue;
                if (e[i].u < u + need || e[i].u > limit || (!(pass & 1) && exit_taken(s, c, rv, &e[i])))
                    continue;
                if (best == n || e[i].u + (e[i].turn > 115.0 ? sharp : 0.0) < e[best].u + (e[best].turn > 115.0 ? sharp : 0.0))
                    best = i;
            }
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
    if (rw_view(&s->g, c->rw_surf, !c->rw_end, &rv) != 0)
        return 0;
    n = net_exits(&s->g, &rv, &e);
    u = rw_u(&rv, c->p);
    for (i = 0; i < n; i++)
        if (e[i].u > u + 4.0 * turn_radius_ft(c->t) && take_exit(s, c, &e[i], !c->rw_end) == 0)
            return 1;
    for (i = n; i-- > 0;)
        if (take_exit(s, c, &e[i], !c->rw_end) == 0)
            return 1;
    return 0;
}

static void landing_step(sbx_sim *s, ac *c, const rwview *rv)
{
    double v = ac_fps(c), v2, u = rw_u(rv, c->p), br = c->t->brake * KT, end = rv->len - 60.0 - c->t->length_ft / 2.0;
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
            sim_report(s, c, TL(s->cfg.lang, sweatbox_report_stopped), rw_name(&s->g, c->rw_surf, c->rw_end));
        }
        return;
    }
    if (c->lahso >= 0) {
        const net_rwy *x = net_runway(&s->g, c->lahso);
        double t;
        if (x != NULL && seg_cross(rv->o, rw_at(rv, rv->len, 0.0), x->a, x->b, &t)) {
            double stop = t * rv->len - HOLD_RUNWAY_FT - c->t->length_ft / 2.0;
            if (stop > u - 1.0)
                end = fmin(end, stop);
            else
                c->lahso = -1;
        }
    }
    if (c->pause_s < 1.0) {
        v2 = v - 1.5 * KT * DT;
    } else {
        double stop;
        v2 = v > 76.0 ? fmax(v - 0.8 * br * DT, 76.0) : v; /* 45 knots, until there is a way off */
        stop = brake_to(v, end - u, 0.6 * br);
        if (stop < v2)
            v2 = fmax(stop, v - fmin(1.3 * br, 12.0) * DT);
        else if (v < 40.0 && v2 < 40.0)
            v2 = fmin(v + SPEED_UP_FT * DT, fmin(40.0, stop));
    }
    roll(c, rv, v, v2);
    if (c->pause_s < 1.0)
        return;
    if (choose_exit(s, c, rv, c->lahso >= 0 ? end : 1e9))
        return;
    if (v2 < STILL && end - rw_u(rv, c->p) < 2.0) {
        if (c->lahso >= 0) {
            c->pub.st = SBX_ST_STOPPED;
            c->waiting_go = 1;
            sim_report(s, c, TL(s->cfg.lang, sweatbox_report_holding_short), rw_name(&s->g, c->lahso, 0));
        } else if (!back_track(s, c)) {
            c->pub.st = SBX_ST_STOPPED;
            c->waiting_go = 1;
            sim_report(s, c, TL(s->cfg.lang, sweatbox_report_stopped), rw_name(&s->g, c->rw_surf, c->rw_end));
        }
    }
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

static double wide_of(const ac *me, const ac *o)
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
                if (fabs(sbx_angle(q.h, r.h)) < 30.0)
                    return 0; /* one behind the other */
                *mine = a;
                *theirs = b;
                return 1;
            }
        }
    }
    return 0;
}

static void space_one(sbx_sim *s, ac *c)
{
    double v = ac_fps(c), look = stop_ft(v, TAXI_SLOW_FT) + 130.0 + 1.6 * c->t->length_ft, stop = 1e9;
    uint32_t who = 0;
    size_t i;
    int h = next_hold(c);
    if (h >= 0)
        look = fmin(look, c->way->hold[h].s - c->s + c->t->length_ft);
    for (i = 0; i < s->st.n; i++) {
        ac *o = &s->st.a[i];
        double wide, room, at, mine, theirs;
        seen m, t;
        unsigned k;
        if (o == c || !o->pub.on_ground || o->dead || fabs(o->p.x - c->p.x) > look + 700.0 || fabs(o->p.y - c->p.y) > look + 700.0)
            continue;
        for (k = 0; k < PASS_MAX && c->pass[k] != o->pub.id; k++) {}
        if (k < PASS_MAX) {
            if (sbx_xy_dist(o->p, c->p) > 450.0)
                c->pass[k] = 0;
            continue;
        }
        wide = wide_of(c, o);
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
            turn = fabs(sbx_angle(q.h, o->pub.track));
            at = m.at - room;
            if (taxiing(o) && turn < 60.0) {
                double vo = ac_fps(o);
                at += vo * vo / (2.0 * TAXI_SLOW_FT);
            } else if (taxiing(o) && turn < 140.0 && sees(o, c, stop_ft(ac_fps(o), TAXI_SLOW_FT) + 130.0 + 1.6 * o->t->length_ft, wide_of(o, c), &t)) {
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
        c->wait_s = 0.0;
        c->told_stuck = 0;
        return;
    }
    c->wait_s += secs;
    if (c->told_stuck || c->wait_s < 20.0 || (s->st.ms / SBX_STEP_MS + c->pub.id) % 5u != 0)
        return; /* once a second: a long queue is a long walk */
    o = sim_get(s, c->behind);
    if (o == NULL)
        return;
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
    if (s->st.spacing && taxiing(c) && ac_fps(c) < STILL) {
        c->gap_s = c->s; /* it stands: it wants some room to begin */
        space_one(s, c);
    }
    way_state(s, c);
}

void ground_spacing(sbx_sim *s)
{
    size_t i;
    uint32_t turn = s->st.ms / SBX_STEP_MS;
    for (i = 0; i < s->st.n; i++) {
        ac *c = &s->st.a[i];
        if (!taxiing(c)) {
            c->behind = 0;
            continue;
        }
        if (!s->st.spacing) {
            c->gap_s = -1.0;
            c->behind = 0;
            continue;
        }
        if ((turn + c->pub.id) % 2 == 0) /* every other step will do */
            space_one(s, c);
        stuck(s, c, DT);
    }
}

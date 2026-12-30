/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "sbx_check.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "sweatbox/fms.h"

#define OFF_KT 50.0      /* the fastest that a way off a runway allows is 49 */
#define OFF_SIDE_FT 7.0  /* and the firmest turn onto one, ft/s2 */

void sbx_check_init(sbx_check *k)
{
    memset(k, 0, sizeof *k);
}

#if defined(__GNUC__)
__attribute__((format(printf, 4, 5)))
#endif
static void bad(sbx_check *k, const sbx_sim *s, const ac *c, const char *fmt, ...)
{
    va_list ap;
    char text[200];
    if (k->bad++ > 0)
        return;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    snprintf(k->first, sizeof k->first, "at %.1f s, %s (%s, \"%s\", %.0f kt, %.0f ft, %.1f %.1f): %s", s->st.ms / 1000.0,
             c->pub.callsign, c->t->icao, c->pub.status, c->pub.gs_kt, c->pub.alt_ft, c->p.x, c->p.y, text);
    if (c->way != NULL) {
        const wayreq *r = &c->way->req;
        size_t n = strlen(k->first);
        snprintf(k->first + n, sizeof k->first - n, " [at %.1f of %.1f of %s \"%s\" from %.1f %.1f %.1f, %.1f ft/s, on %d, rw %d/%d]", c->s,
                 c->way->len, r->kind == W_EXIT ? "exit" : "taxi", r->path, r->from.p.x, r->from.p.y, r->from.h, r->v, r->surf,
                 r->rw_surf, r->rw_end);
    }
}

static int fine(double v)
{
    return v == v && fabs(v) < 1e9;
}

/* No name missing in it, so no blank or comma too many. */
static int whole(const char *p)
{
    size_t n = strlen(p);
    return p[0] != ' ' && p[0] != ',' && (n == 0 || (p[n - 1u] != ' ' && p[n - 1u] != ',')) && strstr(p, "  ") == NULL &&
           strstr(p, " ,") == NULL && strstr(p, ",,") == NULL && strstr(p, ", ,") == NULL && strstr(p, " .") == NULL;
}

static void said(sbx_check *k, const sbx_sim *s, const ac *c)
{
    const sbx_ac *a = &c->pub;
    if (a->status[0] == '\0' || !whole(a->status) || !whole(a->todo))
        bad(k, s, c, "status \"%s\", to do \"%s\"", a->status, a->todo);
    if ((a->st == SBX_ST_HOLD_SHORT) != (a->hold_short[0] != '\0') && a->st != SBX_ST_STOPPED)
        bad(k, s, c, "status \"%s\", holds short of \"%s\"", a->status, a->hold_short);
}

void sbx_check_text(sbx_check *k, const sbx_sim *s, uint32_t id)
{
    size_t i;
    for (i = 0; i < s->st.n; i++)
        if (s->st.a[i].pub.id == id)
            said(k, s, &s->st.a[i]);
}

/* It has landed: whatever it is told and when, it leaves the runway no faster than its turn there allows. */
static void leaves(sbx_check *k, const sbx_sim *s, const ac *c)
{
    const way *w = c->way;
    int landing = c->pub.st == SBX_ST_LANDING && c->rw_surf >= 0;
    double v = c->pub.gs_kt * KT, side = fabs(c->pub.turn_dps) * RAD * v;
    rwview rv;
    if (!c->pub.on_ground || (!landing && (w == NULL || w->req.rw_surf < 0)) ||
        rw_view(&s->f->g, landing ? c->rw_surf : w->req.rw_surf, landing ? c->rw_end : w->req.rw_end, &rv) != 0)
        return;
    if (fabs(rw_w(&rv, c->p)) > rv.half + 10.0 && c->pub.gs_kt > OFF_KT)
        bad(k, s, c, "leaves the runway at %.0f kt", c->pub.gs_kt);
    if (fabs(sbx_angle(rv.course, c->pub.hdg)) > 5.0 && side > OFF_SIDE_FT)
        bad(k, s, c, "leaves the runway in a turn of %.1f ft/s2 at %.0f kt", side, c->pub.gs_kt);
}

static void one(sbx_check *k, sbx_sim *s, const ac *c, sbx_seen *o)
{
    const sbx_ac *a = &c->pub, *b = &o->was;
    double field = fms_ground(s, c), moved, v0, v1, dh, da, acc, wind = hypot(c->felt.u, c->felt.v);
    int heli = c->t->engine == 'H', i;

    if (!fine(a->pos.lat) || !fine(a->pos.lon) || !fine(a->alt_ft) || !fine(a->hdg) || !fine(a->bank) || !fine(a->pitch) ||
        !fine(a->gs_kt) || !fine(a->ias_kt) || !fine(a->track_dps) || !fine(wind) || !fine(a->vs_fpm) || !fine(a->turn_dps) || !fine(c->p.x) || !fine(c->p.y) || !fine(a->track)) {
        bad(k, s, c, "not a number");
        return;
    }
    if (a->alt_ft < field - 0.01)
        bad(k, s, c, "%.1f ft under the ground", field - a->alt_ft);
    if (a->on_ground && (fabs(a->alt_ft - field) > 0.01 || fabs(a->bank) > 12.0))
        bad(k, s, c, "on the ground, but in the air");
    if (a->hdg < 0.0 || a->hdg >= 360.0 || a->track < 0.0 || a->track >= 360.0 || a->gs_kt < 0.0)
        bad(k, s, c, "heading %.3f, track %.3f, speed %.3f", a->hdg, a->track, a->gs_kt);
    /* a helicopter: 20 degrees, or what 3 degrees a second need, which is how it turns in a hold. And more in a circuit in the wind, so that
     * it keeps its shape */
    if (fabs(a->bank) > (heli ? fmax(20.0, atan(3.0 * RAD * air_tas(c) * KT / G_FT) / RAD) : c->t->bank) * (air_blows(c) && (c->nav == NAV_LEG || fabs(a->bank) < fabs(b->bank)) ? 1.2 : 1.0) + 1.0)
        bad(k, s, c, "bank %.1f", a->bank);
    if (a->pitch < -13.0 || a->pitch > 20.0)
        bad(k, s, c, "pitch %.1f", a->pitch);
    if (!a->on_ground) {
        if (air_tas(c) > sbx_type_max_kt(c->t, a->alt_ft) + 1.0)
            bad(k, s, c, "faster than it can");
        if (!heli && a->ias_kt < c->t->min_kt * 0.97 && a->alt_ft - field > 80.0)
            bad(k, s, c, "slower than it can");
        if (a->vs_fpm > c->t->climb_fpm * 1.05 + 50.0 || a->vs_fpm < -air_descend_fpm(c, a->alt_ft) * 1.05 - 50.0)
            bad(k, s, c, "%.0f ft/min", a->vs_fpm);
        if (!heli && fabs(a->turn_dps) > 7.5)
            bad(k, s, c, "turns %.1f degrees a second", a->turn_dps);
    }
    if (a->st <= 0 || a->st >= SBX_ST_COUNT || a->status[0] == '\0')
        bad(k, s, c, "status %d", (int)a->st);
    if (a->on_ground != (a->st <= SBX_ST_TAKEOFF || a->st >= SBX_ST_LANDING))
        bad(k, s, c, "status %d on ground %d", (int)a->st, a->on_ground);
    /* a hold that holds is not crossed */
    if (c->way != NULL)
        for (i = 0; i < (int)c->way->nhold; i++) {
            const wayhold *h = &c->way->hold[i];
            if ((c->held & (1u << i)) && !((h->flags & H_DEPARTURE) && (c->line_up || a->cleared_takeoff)) &&
                !((h->flags & H_CLEAR) && c->no_stop) && c->s > h->s + 1.0)
                bad(k, s, c, "%.1f ft past the hold at %s", c->s - h->s, h->name);
        }

    if (o->jumps != a->jumps)
        return; /* put somewhere else: nothing to compare */
    v0 = b->gs_kt * KT;
    v1 = a->gs_kt * KT;
    moved = sbx_dist_ft(a->pos, b->pos);
    {
        double most = (v0 > v1 ? v0 : v1) * DT, least = (v0 < v1 ? v0 : v1) * DT;
        if (moved > most * 1.03 + (a->on_ground ? 0.35 : 0.1) || moved < least * 0.97 - (a->on_ground ? 0.35 : 0.1))
            bad(k, s, c, "moved %.2f ft at %.2f to %.2f ft/s", moved, v0, v1);
    }
    dh = sbx_angle(b->hdg, a->hdg);
    if (fabs(dh - a->turn_dps * DT) > 0.02)
        bad(k, s, c, "turned %.3f degrees at %.3f a second", dh, a->turn_dps);
    if (!a->on_ground && air_blows(c) && ((v1 > 10.0 && fabs(sbx_angle(a->track, air_way(c))) > 4.0 + 60.0 / v1) || fabs(a->gs_kt - air_tas(c)) > wind + 0.01))
        bad(k, s, c, "nose %.1f, moves %.1f at %.1f kt, %.1f kt through a wind of %.1f", a->hdg, a->track, a->gs_kt, air_tas(c), wind);
    else if (!air_blows(c) && moved > 0.5 && fabs(sbx_angle(a->track, a->on_ground && c->way != NULL && c->way->back > 0.0 && c->s <= c->way->back + 0.02 ? sbx_norm360(a->hdg + 180.0) : a->hdg)) > 50.0)
        bad(k, s, c, "slides: nose %.1f, moves %.1f", a->hdg, a->track);
    if (a->on_ground && moved < 0.02 && fabs(dh) > 0.5)
        bad(k, s, c, "turns on the spot by %.2f", dh);
    if (a->on_ground && fabs(a->turn_dps) > TURN_MOST + 0.1)
        bad(k, s, c, "turns %.1f degrees a second on the ground", a->turn_dps);
    if (a->on_ground && fabs(dh) * RAD * 0.44 * turn_radius_ft(c->t) > moved + 0.05) /* its nose wheel */
        bad(k, s, c, "turns by %.1f degrees while it rolls %.2f ft", dh, moved);
    if (a->on_ground && fabs(a->turn_dps) * RAD * v1 > (a->gs_kt > 60.0 ? 16.0 : 12.0)) /* fast: it lines up as it touches down */
        bad(k, s, c, "turns %.1f degrees a second at %.0f kt on the ground", a->turn_dps, a->gs_kt);
    leaves(k, s, c);
    /* In a circle, back to where the turn began? Two sharp turns one after the other are none. */
    if (!a->on_ground || c->way != o->way || (fabs(dh) > 0.05 && dh * o->round < 0.0) || o->round_s > 60.0)
        o->round = o->round_s = 0.0;
    if (fabs(dh) > 0.05) {
        if (o->round == 0.0)
            o->round_at = b->pos;
        o->round += dh;
        o->round_s = 0.0;
        if (fabs(o->round) > 330.0 && sbx_dist_ft(a->pos, o->round_at) < 1.2 * turn_radius_ft(c->t)) {
            k->circles++;
            o->round = 0.0;
        }
    } else
        o->round_s += moved;
    da = a->alt_ft - b->alt_ft;
    if (fabs(da - (a->vs_fpm + b->vs_fpm) / 120.0 * DT) > 0.6)
        bad(k, s, c, "altitude changed %.2f at %.0f to %.0f ft/min", da, b->vs_fpm, a->vs_fpm);
    if (fabs(a->bank - b->bank) > 15.0 * DT)
        bad(k, s, c, "bank from %.1f to %.1f", b->bank, a->bank);
    if (fabs(a->pitch - b->pitch) > 4.0 * DT)
        bad(k, s, c, "pitch from %.2f to %.2f", b->pitch, a->pitch);
    if (!a->on_ground && !b->on_ground && (o->blown || air_blows(c))) /* what counts is the air */
        v0 = o->tas * KT, v1 = air_tas(c) * KT;
    acc = (v1 - v0) / DT;
    if (acc > (b->on_ground ? c->t->roll_accel * 1.75 : c->t->accel) * KT + 0.6)
        bad(k, s, c, "gets faster by %.1f ft/s2", acc);
    if (acc < -(a->on_ground ? 12.5 : fmax(c->t->decel * KT, b->on_ground ? 9.0 : 0.0) + 0.3))
        bad(k, s, c, "slows down by %.1f ft/s2", -acc);

    /* stands although nothing keeps it */
    if (a->on_ground && c->way != NULL && !c->stop && at_hold(c) < 0 && c->gap_s < 0.0 && c->pause_s <= 0.0 && moved < 0.001)
        o->still_s += DT;
    else
        o->still_s = 0.0;
    if (o->still_s > 30.0) {
        bad(k, s, c, "stands for nothing at %.1f of %.1f", c->s, c->way->len);
        o->still_s = 0.0;
    }
    /* who stands for long waits for something, and says so (waits.c); who rolls does not. Where nobody works nobody is waited for */
    if (sim_worked(s, c, a->at) && a->on_ground && a->st != SBX_ST_PARKED && a->waits == SBX_WAITS_NO && moved < 0.001 && !(a->st == SBX_ST_STOPPED && !c->waiting_go))
        o->idle_s += DT;
    else
        o->idle_s = 0.0;
    if (o->idle_s > 60.0) {
        bad(k, s, c, "stands for a minute, and does not wait");
        o->idle_s = 0.0;
    }
    if (a->on_ground && a->waits != SBX_WAITS_NO && a->gs_kt > 1.0)
        bad(k, s, c, "waits (%d) while it rolls", a->waits);
    if ((a->waits == SBX_WAITS_BEHIND && a->st != SBX_ST_FOLLOW) || a->waits_s > s->st.ms / 1000u || (a->waits == SBX_WAITS_NO && a->waits_s != 0))
        bad(k, s, c, "waits %d since %u s", a->waits, (unsigned)a->waits_s);
    if (!a->on_ground && c->nav == NAV_PATH && c->man == MAN_NONE &&
        c->enter_s > c->path.total / (fmax(0.8 * fmax(c->t->min_kt, 25.0) - wind, 20.0) * KT) + 60.0 + o->air_s) {
        bad(k, s, c, "never gets into the pattern: %.0f s for %.0f ft", c->enter_s, c->path.total);
        o->air_s = 1e9;
    }
}

void sbx_check_step(sbx_check *k, sbx_sim *s)
{
    size_t i, j = 0, n = 0;
    static const sbx_seen none;
    sbx_seen next;
    for (i = 0; i < s->st.n; i++) {
        const ac *c = &s->st.a[i];
        while (j < k->n && k->v[j].id < c->pub.id)
            j++;
        next = none;
        sim_about(s, c);
        said(k, s, c);
        if (j < k->n && k->v[j].id == c->pub.id) {
            next = k->v[j++];
            one(k, s, c, &next);
        }
        next.id = c->pub.id;
        next.jumps = c->pub.jumps;
        next.was = c->pub;
        next.tas = air_tas(c);
        next.blown = air_blows(c);
        next.way = c->way; /* only compared, never looked into */
        k->v[n++] = next; /* never past j, both are in order of ids, unless new ones came */
    }
    sim_rest(s);
    k->n = n;
}

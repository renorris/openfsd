/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "gui/sbxtry.h"
#include "gui/sbxfiled.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gui/model.h"
#include "sweatbox/air.h"
#include "sweatbox/types.h"
#include "sweatbox/wind.h"

#define PI 3.14159265358979323846
#define KT_CMS 51.4444 /* cm/s in a knot */

struct sbt {
    sbx_sim *s;
    const sbx_nav *nav;
    double magvar;           /* of the airport: true + this is magnetic */
    int missed;
};

sbt *sbt_new(void)
{
    sbt *t = calloc(1, sizeof *t);
    sbx_sim_config cfg;
    if (t == NULL)
        return NULL;
    memset(&cfg, 0, sizeof cfg);
    t->s = sbx_sim_new(&cfg);
    if (t->s == NULL) {
        free(t);
        return NULL;
    }
    return t;
}

void sbt_free(sbt *t)
{
    if (t == NULL)
        return;
    sbx_sim_free(t->s);
    free(t);
}

void sbt_world(sbt *t, const sbx_apt *a, const sbx_nav *n)
{
    char err[200];
    sbx_sim_delete_all(t->s);
    if (a != NULL)
        (void)sbx_sim_set_airport(t->s, a, err, sizeof err);
    sbx_sim_set_nav(t->s, n, "");
    t->nav = sbx_sim_nav(t->s);
    t->magvar = a != NULL ? a->magvar : 0.0;
}

static void put(char *dst, size_t cap, const char *src)
{
    gm_str s;
    gm_str_init(&s, dst, cap);
    gm_str_puts(&s, src);
}

typedef struct {
    char *out;
    size_t cap;
} heard;

static void hear(void *ud, const char *z)
{
    const heard *h = ud;
    if (h != NULL)
        put(h->out, h->cap, z);
}

/* The plan as the records have it, as the simulation says one. */
static void told(const v2_sbx_fms *in, sbx_fms *out)
{
    size_t i;
    memset(out, 0, sizeof *out);
    out->no = in->fms;
    put(out->dep, sizeof out->dep, in->dep);
    put(out->arr, sizeof out->arr, in->arr);
    put(out->rwy_dep, sizeof out->rwy_dep, in->rwy_dep);
    put(out->rwy_arr, sizeof out->rwy_arr, in->rwy_arr);
    put(out->sid, sizeof out->sid, in->sid);
    put(out->sid_trans, sizeof out->sid_trans, in->sid_trans);
    put(out->star, sizeof out->star, in->star);
    put(out->star_trans, sizeof out->star_trans, in->star_trans);
    put(out->app, sizeof out->app, in->app);
    put(out->app_trans, sizeof out->app_trans, in->app_trans);
    for (i = 0; i < in->nleg && i < SBX_FMS_LEGS; i++) {
        const v2_sbx_leg *l = &in->leg[i];
        sbx_fms_leg *o = &out->leg[i];
        put(o->name, sizeof o->name, l->name);
        put(o->via, sizeof o->via, l->via);
        o->sec = l->sec;
        o->flags = l->flags;
        o->pos.lat = l->pos.lat_e7 * 1e-7;
        o->pos.lon = l->pos.lon_e7 * 1e-7;
        o->alt = l->alt;
        o->alt1 = l->alt1;
        o->alt2 = l->alt2;
        o->spd = l->spd;
        o->kt = (int)l->kt;
        o->crs = l->crs;
        o->nm = l->nm10 / 10.0;
        o->turn = (char)l->turn;
    }
    out->nleg = i;
}

/* The wind that it is in, everywhere: what is between its way through the air and that over the ground. */
static void in_its_wind(sbt *t, const v2_sbx_aircraft *a)
{
    double alt = a->alt_cm / 30.48, h = a->hdg16 * (2.0 * PI / 65536.0), tas, e, n, kt;
    sbx_sim_wind_everywhere(t->s, 0.0, 0.0);
    if (a->on_ground || !a->motion || a->ias_kt == 0)
        return; /* or an older server, which has none */
    tas = sbx_tas_kt((double)a->ias_kt, alt, sbx_isa_c(alt));
    e = a->ve / KT_CMS - tas * sin(h);
    n = a->vn / KT_CMS - tas * cos(h);
    kt = sqrt(e * e + n * n);
    if (kt >= 3.0) /* the speeds are rounded */
        sbx_sim_wind_everywhere(t->s, sbx_norm360(atan2(-e, -n) * 180.0 / PI), kt);
}

int sbt_try(sbt *t, const v2_sbx_aircraft *a, const v2_sbx_fms *f, const char *line, sbx_fms *out, char *why, size_t cap)
{
    sbx_acdef d;
    sbx_air_entry e;
    sbx_air air;
    const sbx_ac *c;
    static sbx_fms plan; /* 20 kB: not on the stack */
    sbx_fms_now now;
    heard h;
    sbx_issues is;
    int there;
    if (cap > 0)
        why[0] = '\0';
    if (t == NULL || t->nav == NULL)
        return -1;
    h.out = why;
    h.cap = cap;
    sbx_acdef_init(&d);
    put(d.callsign, sizeof d.callsign, a->callsign);
    put(d.type, sizeof d.type, a->type);
    d.engine = (char)a->engine;
    d.rules = 'I';
    put(d.dep, sizeof d.dep, a->dep);
    put(d.arr, sizeof d.arr, a->arr);
    d.cruise_ft = (int)a->cruise_ft;
    sbf_route(a, d.route, sizeof d.route); /* what it filed: `rte` alone, `sid` and the rest go by it */
    d.pos.lat = a->lat_e7 * 1e-7;
    d.pos.lon = a->lon_e7 * 1e-7;
    d.resolved = 1;
    d.alt_ft = a->alt_ft;
    d.speed_kt = a->on_ground ? 0.0 : (double)sbf_airspeed(a);
    d.heading = a->hdg == 0 ? 360.0 : (double)a->hdg;
    if (a->motion) { /* not rounded to a degree: that is miles beside the line at the far end of a long intercept */
        d.heading = sbx_norm360((double)a->hdg16 * (360.0 / 65536.0) + t->magvar);
        d.alt_ft = (double)a->alt_cm / 30.48;
    }
    if (a->on_ground)
        d.unsaid |= SBX_AC_UNSAID_ALT | SBX_AC_UNSAID_SPEED;
    else
        d.have_alt = d.have_speed = 1;
    memset(&e, 0, sizeof e);
    e.is_ac = 1;
    e.ac = d;
    sbx_air_init(&air);
    air.e = &e;
    air.n = 1;
    sbx_sim_delete_all(t->s);
    in_its_wind(t, a);
    sbx_issues_init(&is);
    there = sbx_sim_add_scenario(t->s, &air, &is) > 0;
    sbx_issues_free(&is);
    if (!there || (c = sbx_sim_find(t->s, a->callsign)) == NULL)
        return -1;
    if (f != NULL)
        told(f, &plan);
    now.lnav = a->lnav;
    now.vnav = a->vnav;
    now.app_cleared = a->app_cleared;
    now.missed = a->missed;
    now.want_hdg = a->want_hdg > 0 ? (double)a->want_hdg : a->hdg == 0 ? 360.0 : (double)a->hdg;
    now.want_alt = a->want_alt > 0 ? (double)a->want_alt : -1.0;
    if (sbx_sim_take_fms(t->s, c->id, f != NULL && f->nleg > 0 ? &plan : NULL, &now) != 0)
        return -1;
    if (cap > 0)
        why[0] = '\0';
    if (sbx_sim_command(t->s, c->id, line, hear, &h) != 0)
        return 0;
    sbx_sim_look(t->s, c->id);
    t->missed = c->missed;
    return sbx_sim_fms(t->s, c->id, out) ? 1 : 0;
}

/* The lines that it says, one under the other. */
static void hear_all(void *ud, const char *z)
{
    const heard *h = ud;
    size_t n = strlen(h->out);
    gm_str s;
    if (n + 2u >= h->cap)
        return;
    gm_str_init(&s, h->out + n, h->cap - n);
    if (n > 0)
        gm_str_putc(&s, '\n');
    gm_str_puts(&s, z);
}

/* Those who are there, as far as it matters for a new one: their names, and where they are. */
static void there_are(sbt *t, const v2_sbx_aircraft *ac, size_t n)
{
    sbx_air air;
    sbx_issues is;
    size_t i;
    sbx_sim_delete_all(t->s);
    if (n == 0)
        return;
    sbx_air_init(&air);
    air.e = calloc(n, sizeof *air.e);
    if (air.e == NULL)
        return;
    for (i = 0; i < n; i++) {
        sbx_acdef *d = &air.e[i].ac;
        air.e[i].is_ac = 1;
        sbx_acdef_init(d);
        put(d->callsign, sizeof d->callsign, ac[i].callsign);
        put(d->type, sizeof d->type, ac[i].type);
        d->engine = (char)ac[i].engine;
        d->rules = (char)ac[i].rules;
        d->pos.lat = ac[i].lat_e7 * 1e-7;
        d->pos.lon = ac[i].lon_e7 * 1e-7;
        d->resolved = 1;
        d->alt_ft = ac[i].alt_ft;
        d->speed_kt = ac[i].on_ground ? 0.0 : (double)sbf_airspeed(&ac[i]);
        d->heading = ac[i].hdg == 0 ? 360.0 : (double)ac[i].hdg;
        if (ac[i].on_ground)
            d->unsaid |= SBX_AC_UNSAID_ALT | SBX_AC_UNSAID_SPEED;
        else
            d->have_alt = d->have_speed = 1;
    }
    air.n = n;
    sbx_issues_init(&is);
    (void)sbx_sim_add_scenario(t->s, &air, &is);
    for (i = 0; i < n; i++) {
        const sbx_ac *c = sbx_sim_find(t->s, ac[i].callsign);
        if (c != NULL)
            sbx_sim_climbs(t->s, c->id, ac[i].vs_fpm);
    }
    sbx_issues_free(&is);
    free(air.e);
}

int sbt_add(sbt *t, const v2_sbx_aircraft *ac, size_t n, const char *line, sbt_adds *out)
{
    heard h;
    size_t was, i;
    int rc;
    memset(out, 0, sizeof *out);
    if (t == NULL || t->nav == NULL)
        return -1;
    there_are(t, ac, n);
    was = sbx_sim_count(t->s);
    h.out = out->note;
    h.cap = sizeof out->note;
    rc = sbx_sim_command(t->s, 0, line, hear_all, &h);
    if (rc != 0)
        return 0;
    i = strcspn(out->note, "\n"); /* the first line says who was added */
    memmove(out->note, out->note + i + (out->note[i] != '\0'), strlen(out->note + i + (out->note[i] != '\0')) + 1u);
    for (i = was; i < sbx_sim_count(t->s) && out->n < SBT_NEW; i++) {
        const sbx_ac *c = sbx_sim_at(t->s, i);
        sbt_one *o = &out->ac[out->n++];
        const sbx_type *y = sbx_type_like(c->type, c->engine, c->weight);
        put(o->callsign, sizeof o->callsign, c->callsign);
        put(o->type, sizeof o->type, c->type);
        o->engine = c->engine;
        o->pos = c->pos;
        o->alt_ft = c->alt_ft;
        o->hdg = c->hdg;
        o->vs_fpm = c->vs_fpm;
        o->length_ft = y->length_ft;
    }
    if (out->n == 0)
        return 0;
    i = sbx_sim_at(t->s, was)->id;
    if (!sbx_sim_fms(t->s, (uint32_t)i, &out->fms))
        return 0;
    (void)sbx_sim_along(t->s, (uint32_t)i, &out->way);
    return 1;
}

int sbt_missed(const sbt *t) { return t != NULL && t->missed; }

static int32_t e7(double deg) { return (int32_t)(deg * 1e7 + (deg < 0.0 ? -0.5 : 0.5)); }

void sbt_plan(const sbx_fms *in, v2_sbx_fms *out)
{
    size_t i;
    memset(out, 0, sizeof *out);
    out->fms = in->no;
    put(out->dep, sizeof out->dep, in->dep);
    put(out->arr, sizeof out->arr, in->arr);
    put(out->rwy_dep, sizeof out->rwy_dep, in->rwy_dep);
    put(out->rwy_arr, sizeof out->rwy_arr, in->rwy_arr);
    put(out->sid, sizeof out->sid, in->sid);
    put(out->sid_trans, sizeof out->sid_trans, in->sid_trans);
    put(out->star, sizeof out->star, in->star);
    put(out->star_trans, sizeof out->star_trans, in->star_trans);
    put(out->app, sizeof out->app, in->app);
    put(out->app_trans, sizeof out->app_trans, in->app_trans);
    for (i = 0; i < in->nleg && i < V2_SBX_FMS_LEGS; i++) {
        const sbx_fms_leg *l = &in->leg[i];
        v2_sbx_leg *o = &out->leg[i];
        put(o->name, sizeof o->name, l->name);
        put(o->via, sizeof o->via, l->via);
        o->sec = l->sec;
        o->flags = l->flags;
        o->pos.lat_e7 = e7(l->pos.lat);
        o->pos.lon_e7 = e7(l->pos.lon);
        o->alt = l->alt;
        o->alt1 = l->alt1;
        o->alt2 = l->alt2;
        o->spd = l->spd;
        o->kt = l->kt > 0 ? (uint32_t)l->kt : 0;
        o->crs = l->crs < 0.0 ? -1 : (int32_t)(l->crs + 0.5);
        o->nm10 = l->nm > 0.0 ? (uint32_t)(l->nm * 10.0 + 0.5) : 0;
        o->turn = (uint8_t)l->turn;
    }
    out->nleg = (uint32_t)i;
}

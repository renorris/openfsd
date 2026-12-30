/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Where the aircraft of a scenario are: places by name worked out, and what is
 * wrong or doubtful in a scenario. */
#include "sweatbox/air.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/cmd.h"
#include "sweatbox/geom.h"
#include "sweatbox/text.h"
#include "text/sweatbox.h"

#define GLIDE_FT_PER_NM 318.4   /* 3 degrees */
#define SAME_SPOT_FT 30.0
#define NEAR_SURFACE_FT 300.0
#define OTHER_AIRPORT_NM 150.0

/* ---- placing ----------------------------------------------------------------- */

static double heading_of(double magnetic)
{
    double h = sbxt_round(sbx_norm360(magnetic), SBX_DEC_NUM);
    return h <= 0 ? 360 : h > 360 ? h - 360 : h;
}

/* The true heading of an aircraft on a stand: as the airport says, or away from
 * the nearest taxiway (runway, if there is none), as if it had taxied in. */
static double stand_heading(const sbx_apt *a, int stand)
{
    const sbx_surface *s = &a->s[stand];
    sbx_plane pl;
    sbx_xy o = {0, 0}, at = {0, 0};
    double best = -1;
    int kind;
    size_t i, k;
    if (s->have_heading)
        return s->heading;
    sbx_plane_init(&pl, s->pt[0]);
    for (kind = SBX_TAXIWAY; kind >= SBX_RUNWAY && best < 0; kind--) {
        for (i = 0; i < a->ns; i++) {
            const sbx_surface *w = &a->s[i];
            sbx_xy p, q, n;
            if ((int)w->kind != kind || w->npt < 2)
                continue;
            p = sbx_to_xy(&pl, w->pt[0]);
            for (k = 1; k < w->npt; k++, p = q) {
                double t, d;
                q = sbx_to_xy(&pl, w->pt[k]);
                d = sbx_seg_near(p, q, o, &t, &n);
                if (best < 0 || d < best) {
                    best = d;
                    at = n;
                }
            }
        }
    }
    if (best < SBX_SAME_FT)
        return 0;
    return sbx_norm360(atan2(-at.x, -at.y) * (180.0 / 3.14159265358979323846));
}

static void put_on_stand(sbx_acdef *d, const sbx_apt *a, int stand, double true_heading)
{
    d->pos = sbxt_round_pt(a->s[stand].pt[0]);
    d->alt_ft = a->field_ft;
    d->speed_kt = 0;
    if (!d->have_heading)
        d->heading = heading_of(true_heading + a->magvar);
    d->resolved = 1;
}

/* What an aircraft with that engine flies so far out on the approach. */
static double final_speed(char engine, double nm)
{
    double slow = engine == 'J' ? 140 : engine == 'T' ? 115 : engine == 'H' ? 60 : 70;
    double fast = engine == 'J' ? 210 : engine == 'T' ? 170 : engine == 'H' ? 90 : 100;
    double t = (nm - 4.0) / 8.0;
    return floor(slow + (t < 0 ? 0 : t > 1 ? 1 : t) * (fast - slow) + 0.5);
}

static double area_speed(char engine)
{
    return engine == 'J' ? 220 : engine == 'T' ? 180 : engine == 'H' ? 90 : 100;
}

static void put_on_final(sbx_acdef *d, const sbx_apt *a, const sbx_runway *r)
{
    double top = d->engine == 'J' || d->engine == 'T' ? 10000 : 3000;
    double up = d->at_nm * GLIDE_FT_PER_NM;
    d->pos = sbxt_round_pt(sbx_offset(r->threshold, r->course + 180.0, d->at_nm));
    if (!d->have_alt)
        d->alt_ft = floor(a->field_ft + (up < top ? up : top) + 0.5);
    if (!d->have_speed)
        d->speed_kt = final_speed(d->engine, d->at_nm);
    d->heading = heading_of(r->course + a->magvar);
    d->resolved = 1;
}

static void put_on_radial(sbx_acdef *d, const sbx_apt *a, sbx_pt centre)
{
    d->pos = sbxt_round_pt(sbx_offset(centre, d->at_bearing - a->magvar, d->at_nm));
    if (!d->have_alt)
        d->alt_ft = a->pattern_ft;
    if (!d->have_speed)
        d->speed_kt = area_speed(d->engine);
    d->heading = heading_of(d->at_bearing + 180.0); /* towards the field */
    d->resolved = 1;
}

/* Where it is, only a session with navigation data knows: the middle of the field stands in, or 0 0. */
static void put_on_fix(sbx_acdef *d, const sbx_apt *a, const sbx_pt *centre)
{
    if (centre != NULL)
        d->pos = sbxt_round_pt(*centre);
    if (!d->have_alt)
        d->alt_ft = a->pattern_ft;
    if (!d->have_speed)
        d->speed_kt = area_speed(d->engine);
    d->heading = 360;
    d->resolved = 1;
}

/* What nobody gave, also when it was worked out before: for another airport, or none. */
static void put_on_position(sbx_acdef *d, const sbx_apt *a)
{
    int alt = (!d->resolved && !d->have_alt) || sbx_acdef_unsaid(d, SBX_AC_UNSAID_ALT);
    int speed = (!d->resolved && !d->have_speed) || sbx_acdef_unsaid(d, SBX_AC_UNSAID_SPEED);
    if (alt)
        d->alt_ft = a->field_ft;
    if (speed)
        d->speed_kt = !alt && d->alt_ft > a->field_ft + 100 ? area_speed(d->engine) : 0;
    sbx_acdef_leave_open(d, (alt ? SBX_AC_UNSAID_ALT : 0) | (speed ? SBX_AC_UNSAID_SPEED : 0));
    d->unsaid |= SBX_AC_WORKED_OUT;
    d->resolved = 1;
}

static int fail(char *err, size_t cap, const char *why)
{
    if (err != NULL && cap > 0) {
        snprintf(err, cap, "%s", why);
        sbxt_mend(err, cap);
    }
    return -1;
}

/* There is no stand (runway) of that name. */
static int no_name(char *err, size_t cap, text_lang lang, int at, const char *name)
{
    char q[48], why[400];
    (void)sbxt_quote(slice_cstr(name), q, sizeof q);
    if (at == SBX_AT_PARKING)
        text_snprintf(why, sizeof why, TL(lang, sweatbox_place_no_stand), q);
    else
        text_snprintf(why, sizeof why, TL(lang, sweatbox_place_no_runway), q);
    return fail(err, cap, why);
}

static int nm_ok(double nm) { return nm > 0 && nm <= 500; }

/* Is it at that airport, as far as it says? */
static int is_at(const sbx_acdef *d, const sbx_apt *a) { return d->at_airport[0] == '\0' || sbxt_icmp(d->at_airport, a->icao) == 0; }

/* The place by name, with nothing worked out yet. */
static void name_place(sbx_acdef *d, const sbx_apt *a, int at, const char *name, double nm, double bearing)
{
    if (!is_at(d, a))
        d->at_airport[0] = '\0';
    d->at = at;
    sbxt_copy(d->at_name, sizeof d->at_name, slice_cstr(name));
    d->at_nm = sbxt_round(nm, SBX_DEC_NM);
    d->at_bearing = bearing;
    d->have_alt = d->have_speed = d->have_heading = d->resolved = 0;
    d->unsaid &= ~(SBX_AC_UNSAID_ALT | SBX_AC_UNSAID_SPEED);
}

int sbx_place_parking(sbx_acdef *d, const sbx_apt *a, const char *space, text_lang lang, char *err, size_t cap)
{
    int i = sbx_apt_find(a, SBX_PARKING, space, NULL);
    if (i < 0 || a->s[i].npt == 0)
        return no_name(err, cap, lang, SBX_AT_PARKING, space);
    name_place(d, a, SBX_AT_PARKING, a->s[i].name, 0, 0);
    put_on_stand(d, a, i, stand_heading(a, i));
    return 0;
}

int sbx_place_final(sbx_acdef *d, const sbx_apt *a, const char *runway, double nm, text_lang lang, char *err, size_t cap)
{
    sbx_runway r;
    if (sbx_apt_runway(a, runway, &r) != 0)
        return no_name(err, cap, lang, SBX_AT_FINAL, runway);
    if (!nm_ok(sbxt_round(nm, SBX_DEC_NM)))
        return fail(err, cap, TL(lang, sweatbox_place_distance));
    name_place(d, a, SBX_AT_FINAL, r.end ? a->s[r.surface].name2 : a->s[r.surface].name, nm, 0);
    put_on_final(d, a, &r);
    return 0;
}

int sbx_place_radial(sbx_acdef *d, const sbx_apt *a, double bearing, double nm, double alt_ft, text_lang lang, char *err,
                     size_t cap)
{
    sbx_pt centre;
    if (sbx_apt_centre(a, &centre) != 0)
        return fail(err, cap, TL(lang, sweatbox_place_nothing_to_measure));
    if (!(bearing >= 0 && bearing <= 360))
        return fail(err, cap, TL(lang, sweatbox_place_bearing));
    if (!nm_ok(sbxt_round(nm, SBX_DEC_NM)))
        return fail(err, cap, TL(lang, sweatbox_place_distance));
    if (!(alt_ft >= -2000 && alt_ft <= 60000))
        return fail(err, cap, TL(lang, sweatbox_place_altitude));
    name_place(d, a, SBX_AT_RADIAL, "", nm, heading_of(bearing));
    d->alt_ft = sbxt_round(alt_ft, SBX_DEC_NUM);
    d->have_alt = 1;
    put_on_radial(d, a, centre);
    return 0;
}

int sbx_place_fix(sbx_acdef *d, const sbx_apt *a, const char *fix, double nm, double alt_ft, text_lang lang, char *err, size_t cap)
{
    sbx_pt centre;
    int k = sbx_apt_centre(a, &centre) == 0;
    if (!(nm >= -500 && nm <= 500))
        return fail(err, cap, TL(lang, sweatbox_place_distance));
    if (!(alt_ft <= 60000))
        return fail(err, cap, TL(lang, sweatbox_place_altitude));
    name_place(d, a, SBX_AT_FIX, fix, nm, 0);
    if (alt_ft >= 0) {
        d->alt_ft = sbxt_round(alt_ft, SBX_DEC_NUM);
        d->have_alt = 1;
    }
    put_on_fix(d, a, k ? &centre : NULL);
    return 0;
}

int sbx_place_route(sbx_acdef *d, const sbx_apt *a, double percent, double alt_ft, text_lang lang, char *err, size_t cap)
{
    if (!(percent >= 0 && percent <= 100))
        return fail(err, cap, TL(lang, sweatbox_place_share));
    if (sbx_place_fix(d, a, "", percent, alt_ft, lang, err, cap) != 0)
        return -1;
    d->at = SBX_AT_ROUTE;
    return 0;
}

typedef struct {             /* one airport, while places at it are worked out */
    const sbx_apt *apt;
    double *turn;            /* of each stand, once it was needed: many can name the same */
    sbx_pt centre;
    int have_centre;
} site;

typedef struct {
    site at[SBX_SIM_FIELDS];
    size_t n;
} sites;

static void site_open(site *t, const sbx_apt *apt)
{
    t->apt = apt;
    t->turn = NULL;
    t->have_centre = sbx_apt_centre(apt, &t->centre) == 0;
}

static site *site_of(sites *v, const sbx_apt *apt)
{
    size_t i;
    for (i = 0; i < v->n && v->at[i].apt != apt; i++)
        ;
    if (i == SBX_SIM_FIELDS) { /* no session has that many: the last one is worked out again */
        free(v->at[--i].turn);
        site_open(&v->at[i], apt);
    } else if (i == v->n) {
        site_open(&v->at[v->n++], apt);
    }
    return &v->at[i];
}

static double turn_of(site *t, int stand)
{
    size_t i;
    if (t->turn == NULL) {
        t->turn = malloc((t->apt->ns + 1u) * sizeof *t->turn);
        if (t->turn == NULL)
            return stand_heading(t->apt, stand);
        for (i = 0; i < t->apt->ns; i++)
            t->turn[i] = -1;
    }
    if (t->turn[stand] < 0)
        t->turn[stand] = stand_heading(t->apt, stand);
    return t->turn[stand];
}

/* 0, or -1 with an issue: it is not at this airport. */
static int resolve_at(sbx_acdef *d, site *t, int line, int i, sbx_issues *issues)
{
    const text_lang lang = sbxt_lang(issues);
    const sbx_apt *apt = t->apt;
    sbx_runway r;
    int k;
    switch (d->at) {
    case SBX_AT_PARKING:
        k = sbx_apt_find(apt, SBX_PARKING, d->at_name, NULL);
        if (k < 0 || apt->s[k].npt == 0) {
            sbx_issue_add_code(issues, SBX_I_PLACE, SBX_ERROR, line, i, -1, -1, TL(lang, sweatbox_scenario_no_stand), d->callsign, d->at_name);
            return -1;
        }
        put_on_stand(d, apt, k, turn_of(t, k));
        return 0;
    case SBX_AT_FINAL:
        if (sbx_apt_runway(apt, d->at_name, &r) != 0 || !nm_ok(d->at_nm)) {
            sbx_issue_add_code(issues, SBX_I_PLACE, SBX_ERROR, line, i, -1, -1, TL(lang, sweatbox_scenario_no_runway), d->callsign, d->at_name);
            return -1;
        }
        put_on_final(d, apt, &r);
        return 0;
    case SBX_AT_RADIAL:
        if (!t->have_centre || !nm_ok(d->at_nm)) {
            sbx_issue_add_code(issues, SBX_I_PLACE, SBX_ERROR, line, i, -1, -1, TL(lang, sweatbox_scenario_no_radial), d->callsign);
            return -1;
        }
        put_on_radial(d, apt, t->centre);
        return 0;
    case SBX_AT_FIX:
    case SBX_AT_ROUTE: put_on_fix(d, apt, t->have_centre ? &t->centre : NULL); return 0;
    default: put_on_position(d, apt); return 0;
    }
}

/* Nothing about it depends on an airport. */
static int in_full(const sbx_acdef *d)
{
    return d->at == SBX_AT_POSITION && (d->resolved || (d->have_alt && d->have_speed)) && !sbx_acdef_unsaid(d, SBX_AC_UNSAID_ALT | SBX_AC_UNSAID_SPEED);
}

int sbx_air_resolve_all(sbx_air *a, sbx_air_apt_fn apt, void *ctx, sbx_issues *issues)
{
    sites v;
    size_t i;
    int bad = 0;
    v.n = 0;
    for (i = 0; i < a->n; i++) {
        sbx_acdef *d = &a->e[i].ac;
        const char *icao = d->at_airport[0] != '\0' ? d->at_airport : a->airport;
        const sbx_apt *there;
        if (!a->e[i].is_ac)
            continue;
        there = apt(ctx, icao);
        if (there == NULL && in_full(d)) {
            d->resolved = 1;
            continue;
        }
        if (there == NULL)
            sbx_issue_add_code(issues, SBX_I_PLACE, SBX_ERROR, a->e[i].line, (int)i, -1, -1,
                               TL(sbxt_lang(issues), sweatbox_scenario_no_airport), d->callsign, icao);
        if (there == NULL || resolve_at(d, site_of(&v, there), a->e[i].line, (int)i, issues) != 0) {
            d->resolved = 0;
            bad++;
        }
    }
    for (i = 0; i < v.n; i++)
        free(v.at[i].turn);
    return bad;
}

typedef struct {
    const sbx_air *a;
    const sbx_apt *apt;
} only;

static const sbx_apt *only_one(void *ctx, const char *icao)
{
    const only *o = ctx;
    return icao == o->a->airport || sbxt_icmp(icao, o->apt->icao) == 0 ? o->apt : NULL;
}

int sbx_air_resolve(sbx_air *a, const sbx_apt *apt, sbx_issues *issues)
{
    only o;
    o.a = a;
    o.apt = apt;
    return sbx_air_resolve_all(a, only_one, &o, issues);
}

/* ---- checks -------------------------------------------------------------------- */

static int on_ground(const sbx_acdef *d, const sbx_apt *apt)
{
    return d->alt_ft <= apt->field_ft + 50 && d->speed_kt < 40;
}

typedef struct {
    int *other;              /* same spot: the lowest entry there, or -1. Near: 1 */
    const sbx_air *a;
} spots;

static int same_spot(void *ctx, const sbx_seg *a, const sbx_seg *b)
{
    spots *x = ctx;
    int hi = a->s > b->s ? a->s : b->s, lo = a->s > b->s ? b->s : a->s;
    if (sbx_xy_dist(a->a, b->a) <= SAME_SPOT_FT && fabs(x->a->e[lo].ac.alt_ft - x->a->e[hi].ac.alt_ft) < 100 &&
        x->a->e[lo].ac.delay_s == x->a->e[hi].ac.delay_s && (x->other[hi] < 0 || lo < x->other[hi]))
        x->other[hi] = lo;
    return 0;
}

static int near_surface(void *ctx, const sbx_seg *a, const sbx_seg *b)
{
    spots *x = ctx;
    const sbx_seg *way = a->group ? a : b, *ac = a->group ? b : a;
    double t;
    sbx_xy q;
    if (x->other[ac->s] == 0 && sbx_seg_near(way->a, way->b, ac->a, &t, &q) <= NEAR_SURFACE_FT)
        x->other[ac->s] = 1;
    return 0;
}

static int usable(const sbx_acdef *d)
{
    return d->resolved && fabs(d->pos.lat) <= 90 && fabs(d->pos.lon) <= 180;
}

/* Aircraft as points into v; returns how many. */
static size_t aircraft_points(const sbx_air *a, const sbx_apt *ground, const sbx_plane *pl, sbx_seg *v)
{
    size_t i, n = 0;
    for (i = 0; i < a->n; i++) {
        const sbx_acdef *d = &a->e[i].ac;
        if (!a->e[i].is_ac || !usable(d) || (ground != NULL && (!is_at(d, ground) || !on_ground(d, ground))))
            continue;
        memset(&v[n], 0, sizeof v[n]);
        v[n].a = v[n].b = sbx_to_xy(pl, d->pos);
        v[n].s = (int)i;
        sbx_seg_box(&v[n++]);
    }
    return n;
}

static void check_spots(const sbx_air *a, sbx_issues *is)
{
    sbx_seg *v = malloc((a->n + 1u) * sizeof *v);
    int *other = malloc((a->n + 1u) * sizeof *other);
    sbx_plane pl;
    spots x;
    size_t i, n;
    x.other = other;
    x.a = a;
    for (i = 0; i < a->n && !(a->e[i].is_ac && usable(&a->e[i].ac)); i++)
        ;
    if (v == NULL || other == NULL || i == a->n)
        goto done;
    sbx_plane_init(&pl, a->e[i].ac.pos);
    n = aircraft_points(a, NULL, &pl, v);
    for (i = 0; i < a->n; i++)
        other[i] = -1;
    sbx_seg_pairs(v, n, SAME_SPOT_FT, 1, same_spot, &x);
    for (i = 0; i < a->n; i++)
        if (other[i] >= 0)
            sbx_issue_add_code(is, SBX_I_SAME_SPOT, SBX_WARN, a->e[i].line, (int)i, -1, other[i],
                               TL(sbxt_lang(is), sweatbox_scenario_same_place),
                               a->e[i].ac.callsign, a->e[other[i]].ac.callsign);
done:
    free(v);
    free(other);
}

static void check_ground(const sbx_air *a, const sbx_apt *apt, sbx_pt mid, sbx_issues *is)
{
    size_t i, k, n = a->n + 1u, m;
    sbx_seg *v;
    spots x;
    sbx_plane pl;
    for (i = 0; i < apt->ns; i++)
        n += apt->s[i].npt;
    v = malloc(n * sizeof *v);
    x.other = calloc(a->n + 1u, sizeof *x.other);
    x.a = a;
    if (v != NULL && x.other != NULL) {
        sbx_plane_init(&pl, mid);
        m = n = aircraft_points(a, apt, &pl, v);
        for (i = 0; i < apt->ns; i++) {
            const sbx_surface *s = &apt->s[i];
            for (k = 0; k < s->npt; k++) {
                if (k > 0 && k + 1u == s->npt)
                    break; /* the last segment had it */
                v[m].a = sbx_to_xy(&pl, s->pt[k]);
                v[m].b = k + 1u < s->npt ? sbx_to_xy(&pl, s->pt[k + 1u]) : v[m].a;
                v[m].s = (int)i;
                v[m].i = (int)k;
                v[m].group = 1;
                sbx_seg_box(&v[m++]);
            }
        }
        if (n > 0 && m > n && sbx_seg_pairs(v, m, NEAR_SURFACE_FT, 0, near_surface, &x) == 0)
            for (i = 0; i < a->n; i++)
                if (a->e[i].is_ac && usable(&a->e[i].ac) && is_at(&a->e[i].ac, apt) && on_ground(&a->e[i].ac, apt) && !x.other[i])
                    sbx_issue_add_code(is, SBX_I_NO_SURFACE, SBX_WARN, a->e[i].line, (int)i, -1, -1,
                                       TL(sbxt_lang(is), sweatbox_scenario_no_surface),
                                       a->e[i].ac.callsign);
    }
    free(v);
    free(x.other);
}

typedef struct {
    const char *cs;
    int i;
} name_at;

static int by_name(const void *a, const void *b)
{
    const name_at *x = a, *y = b;
    int c = strcmp(x->cs, y->cs);
    return c ? c : (x->i > y->i) - (x->i < y->i);
}

static void check_callsigns(const sbx_air *a, sbx_issues *is)
{
    name_at *v = malloc((a->n + 1u) * sizeof *v);
    int *first = malloc((a->n + 1u) * sizeof *first);
    size_t i, n = 0;
    if (v != NULL && first != NULL) {
        for (i = 0; i < a->n; i++) {
            first[i] = -1;
            if (a->e[i].is_ac) {
                v[n].cs = a->e[i].ac.callsign;
                v[n++].i = (int)i;
            }
        }
        qsort(v, n, sizeof *v, by_name);
        for (i = 1; i < n; i++)
            if (strcmp(v[i].cs, v[i - 1u].cs) == 0)
                first[v[i].i] = first[v[i - 1u].i] >= 0 ? first[v[i - 1u].i] : v[i - 1u].i;
        for (i = 0; i < a->n; i++) {
            const char *cs = a->e[i].ac.callsign;
            size_t len = strlen(cs);
            if (!a->e[i].is_ac)
                continue;
            if (len < 2 || strspn(cs, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") != len)
                sbx_issue_add_code(is, SBX_I_CALLSIGN_BAD, SBX_ERROR, a->e[i].line, (int)i, -1, -1,
                                   TL(sbxt_lang(is), sweatbox_scenario_bad_callsign), cs);
            else if (first[i] >= 0)
                sbx_issue_add_code(is, SBX_I_CALLSIGN_TWICE, SBX_ERROR, a->e[i].line, (int)i, -1, first[i],
                                   TL(sbxt_lang(is), sweatbox_scenario_callsign_twice), cs);
        }
    }
    free(v);
    free(first);
}

static void check_commands(const sbx_air *a, int i, sbx_issues *is)
{
    const sbx_acdef *d = &a->e[i].ac;
    char one[SBX_LINE_MAX + 1], q[48];
    size_t k;
    for (k = 0; k < d->ncmd; k++) {
        const char *p = d->cmd[k];
        while (p != NULL && *p != '\0') {
            const sbx_cmd *c;
            size_t n;
            p = sbx_cmd_split(p, one, sizeof one);
            n = strcspn(one, " \t");
            if (n == 0)
                continue;
            c = sbx_cmd_read(one, 1, NULL);
            if (c == NULL || (c->flags & (SBX_C_DESK | SBX_C_ADMIN))) {
                sbx_issue_add_code(is, SBX_I_COMMAND, SBX_WARN, a->e[i].line, i, (int)k, -1,
                                   c == NULL ? TL(sbxt_lang(is), sweatbox_scenario_no_command)
                                             : TL(sbxt_lang(is), sweatbox_scenario_not_for_aircraft),
                                   d->callsign, sbxt_quote(slice_make(one, n), q, sizeof q));
                break;
            }
        }
    }
}

static void check_flying(const sbx_air *a, int i, const sbx_apt *apt, sbx_issues *is)
{
    const sbx_acdef *d = &a->e[i].ac;
    int line = a->e[i].line;
    if (d->alt_ft < apt->field_ft - 20) /* on the ground many files say 0 ft */
        sbx_issue_add_code(is, SBX_I_BELOW_FIELD, d->speed_kt < 40 ? SBX_INFO : SBX_WARN, line, i, -1, -1,
                           TL(sbxt_lang(is), sweatbox_scenario_below_field), d->callsign, d->alt_ft, apt->field_ft);
    if (d->alt_ft > apt->field_ft + 200 && d->speed_kt < 40 && d->engine != 'H')
        sbx_issue_add_code(is, SBX_I_SPEED, SBX_WARN, line, i, -1, -1,
                           TL(sbxt_lang(is), sweatbox_scenario_too_slow), d->callsign, d->speed_kt);
    else if (d->speed_kt > (d->engine == 'J' ? 600 : d->engine == 'T' ? 400 : 300))
        sbx_issue_add_code(is, SBX_I_SPEED, SBX_WARN, line, i, -1, -1,
                           TL(sbxt_lang(is), sweatbox_scenario_too_fast), d->callsign,
                           d->speed_kt);
}

void sbx_air_check(const sbx_air *a, const sbx_apt *apt, sbx_issues *is)
{
    sbx_pt mid = {0, 0};
    int here = 1, n = 0, far_away = 0;
    size_t i;
    if (is == NULL)
        return;
    check_callsigns(a, is);
    if (apt != NULL && sbx_apt_centre(apt, &mid) != 0)
        apt = NULL;
    if (apt != NULL) {
        for (i = 0; i < a->n; i++) {
            if (a->e[i].is_ac && usable(&a->e[i].ac) && is_at(&a->e[i].ac, apt)) {
                n++;
                far_away += sbx_dist_nm(a->e[i].ac.pos, mid) > OTHER_AIRPORT_NM;
            }
        }
        if (a->airport[0] != '\0' && sbxt_icmp(a->airport, apt->icao) != 0) {
            sbx_issue_add_code(is, SBX_I_AIRPORT, SBX_WARN, 0, -1, -1, -1,
                               TL(sbxt_lang(is), sweatbox_scenario_other_airport),
                               a->airport, apt->icao);
        } else if (n > 0 && 2 * far_away > n) {
            sbx_issue_add_code(is, SBX_I_AIRPORT, SBX_WARN, 0, -1, -1, -1,
                               TL(sbxt_lang(is), sweatbox_scenario_far_away), apt->icao);
            here = 0;
        }
    }
    for (i = 0; i < a->n; i++) {
        if (!a->e[i].is_ac)
            continue;
        check_commands(a, (int)i, is);
        if (apt != NULL && here && usable(&a->e[i].ac) && is_at(&a->e[i].ac, apt))
            check_flying(a, (int)i, apt, is);
    }
    check_spots(a, is);
    if (apt != NULL && here)
        check_ground(a, apt, mid, is);
}

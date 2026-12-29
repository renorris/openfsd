/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* New aircraft: `add`, streams of arrivals, departures on free stands, and
 * the aircraft of a scenario. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/fms.h"
#include "text/sweatbox.h"

#define GEN_MAX 50           /* aircraft of one command */
#define STAND_FT 60.0        /* that near to a stand it is on it */

/* ---- callsigns ---------------------------------------------------------------------- */

int callsign_form(const char *cs)
{
    /* v2_label_valid (v2/msg.h) has the same rule: a test compares them. */
    size_t n = strlen(cs), i;
    if (n < 2 || n > SBX_CALLSIGN_MAX)
        return 0;
    for (i = 0; i < n; i++)
        if (!((cs[i] >= 'A' && cs[i] <= 'Z') || (cs[i] >= '0' && cs[i] <= '9') || cs[i] == '-' || cs[i] == '_'))
            return 0;
    return strcmp(cs, "SERVER") != 0 && strcmp(cs, "CLIENT") != 0 && strcmp(cs, "FP") != 0;
}

int callsign_ok(sbx_sim *s, const char *cs)
{
    if (!callsign_form(cs) || sim_find(s, cs) != NULL)
        return 0;
    return s->cfg.callsign_free == NULL || s->cfg.callsign_free(s->cfg.ud, cs);
}

static char letter(sbx_sim *s)
{
    static const char abc[] = "ABCDEFGHJKLMNPQRSTUVWXYZ"; /* no I, no O */
    return abc[sim_random(s, 24)];
}

static int new_callsign(sbx_sim *s, const char *airline, char cs[SBX_CALLSIGN_MAX + 1])
{
    int tries;
    for (tries = 0; tries < 200; tries++) {
        size_t n, i;
        if (airline[0] != '\0') {
            static const uint32_t up_to[] = {90, 900, 900, 4000};
            uint32_t k = sim_random(s, 4), v = k == 0 ? 10u + sim_random(s, up_to[0]) : k == 3u ? 1000u + sim_random(s, up_to[3]) : 100u + sim_random(s, up_to[k]);
            snprintf(cs, SBX_CALLSIGN_MAX + 1, "%s%u", airline, (unsigned)v);
        } else {
            char reg[4];
            copy_upper(reg, sizeof reg, s->apt.registration[0] != '\0' ? s->apt.registration : "N");
            if (strcmp(reg, "N") == 0) {
                snprintf(cs, SBX_CALLSIGN_MAX + 1, "N%u", 100u + (unsigned)sim_random(s, 900));
                n = strlen(cs);
                cs[n++] = letter(s);
                cs[n++] = letter(s);
                cs[n] = '\0';
            } else {
                copy_str(cs, SBX_CALLSIGN_MAX + 1, reg);
                n = strlen(cs);
                for (i = n; i < 5u; i++)
                    cs[n++] = letter(s);
                cs[n] = '\0';
            }
        }
        if (callsign_ok(s, cs))
            return 0;
    }
    return -1;
}

/* ---- types ------------------------------------------------------------------------------ */

/* What a type needs of a runway to land and to take off again. */
double needs_ft(const sbx_type *t)
{
    double v = t->final_kt * KT, r = t->rotate_kt * KT * 1.06;
    double land = v * 2.0 + v * v / (2.0 * 0.8 * t->brake * KT), off = r * r / (2.0 * t->roll_accel * KT) / 0.85;
    return fmax(land + 400.0, off);
}

typedef struct {
    char engine;
    char weight;             /* 0: any */
    double runway_ft;        /* 0: any */
    double span_ft;          /* the widest, 0: any */
    const sbx_type *type;    /* this one, NULL: any */
} wish;

static int fits(const wish *w, const sbx_type *t)
{
    if (w->type != NULL)
        return t == w->type;
    return t->engine == w->engine && (w->weight == 0 || t->weight == w->weight) && (w->runway_ft <= 0.0 || needs_ft(t) < w->runway_ft) &&
           (w->span_ft <= 0.0 || t->span_ft <= w->span_ft);
}

/* Shares, the best first: what that airline flies; what airlines fly or, for
 * one without, what people fly themselves; what is usual; anything. */
static unsigned share(const sbx_type *t, const char *airline, int pass)
{
    switch (pass) {
    case 0: return airline[0] != '\0' ? sbx_type_share(airline, t) : 0u;
    case 1: return (airline[0] == '\0') == type_private(t) ? t->common : 0u;
    case 2: return t->common;
    default: return 1u;
    }
}

/* A type for that airline ("": none). */
static const sbx_type *pick_type(sbx_sim *s, const wish *w, const char *airline)
{
    int pass;
    for (pass = 0; pass < 4; pass++) {
        size_t i;
        uint32_t sum = 0, k;
        for (i = 0; i < sbx_type_count(); i++)
            if (fits(w, sbx_type_at(i)))
                sum += share(sbx_type_at(i), airline, pass);
        if (sum == 0)
            continue;
        k = sim_random(s, sum);
        for (i = 0; i < sbx_type_count(); i++) {
            const sbx_type *t = sbx_type_at(i);
            uint32_t n = fits(w, t) ? share(t, airline, pass) : 0u;
            if (k < n)
                return t;
            k -= n;
        }
    }
    return NULL;
}

static int flies(const char *airline, const wish *w)
{
    size_t i;
    for (i = 0; i < sbx_type_count(); i++)
        if (fits(w, sbx_type_at(i)) && sbx_type_share(airline, sbx_type_at(i)) > 0)
            return 1;
    return 0;
}

/* The next of "AAL,ACA,DAL": what follows it, NULL when there is none. */
static const char *next_airline(const char *p, char out[4])
{
    size_t k = 0;
    while (*p == ' ' || *p == ',')
        p++;
    if (*p == '\0')
        return NULL;
    for (; *p != '\0' && *p != ','; p++)
        if (k < 3u && *p != ' ')
            out[k++] = upper(*p);
    out[k] = '\0';
    return p;
}

/* The airline an aircraft of that kind has: one of the airport's that flies
 * such a type. "": none, it goes by its registration. */
static void airline_for(sbx_sim *s, char rules, const wish *w, char out[4])
{
    const char *list = w->engine == 'J' ? s->apt.jets : s->apt.turboprops, *p;
    char one[4];
    int pass;
    out[0] = '\0';
    if (rules != 'I' || (w->engine != 'J' && w->engine != 'T'))
        return;
    if (s->st.airline[0] != '\0') {
        copy_str(out, 4, s->st.airline);
        return;
    }
    for (pass = 0; pass < 2; pass++) {
        uint32_t n = 0; /* any of them, with the same chance */
        for (p = list; (p = next_airline(p, one)) != NULL;)
            if ((pass > 0 || flies(one, w)) && sim_random(s, ++n) == 0)
                copy_str(out, 4, one);
        if (n > 0 || (w->type != NULL && type_private(w->type)) || w->weight == 'S' || w->weight == 'M')
            return; /* none has business jets and the like */
    }
}

/* ---- putting one there -------------------------------------------------------------------- */

/* Who stands on that place, or taxis to it? */
static const ac *stands_on(const sbx_sim *s, xy p, int park)
{
    size_t i;
    for (i = 0; i < s->st.n; i++) {
        const ac *c = &s->st.a[i];
        if (c->dead || !c->pub.on_ground)
            continue;
        if (sbx_xy_dist(c->p, p) < STAND_FT || (park >= 0 && c->way != NULL && c->way->park == park))
            return c;
    }
    return NULL;
}

static char weight_of(const sbx_acdef *d)
{
    const char *p = strchr(d->type, '/');
    if (p == d->type + 1 && strchr("SMLH", upper(d->type[0])) != NULL && d->type[0] != '\0')
        return upper(d->type[0]);
    return 0;
}

/* Is that a route that an aircraft can follow? */
static int has_route(const sbx_sim *s, const ac *c)
{
    return s->nav != NULL && c->pub.rules == 'I' && c->pub.route[0] != '\0' && strcmp(c->pub.route, "DCT GPS") != 0;
}

/* And one that says a way: an aircraft that is put somewhere in the air near its airport is there for vectors otherwise. */
static int has_way(const sbx_sim *s, const ac *c)
{
    return has_route(s, c) && (fms_route_says(s, c->pub.route) || sbxt_icmp(c->pub.arr, s->apt.icao) != 0);
}

void plan_on_ground(sbx_sim *s, ac *c)
{
    fms_answer a;
    if (!c->pub.on_ground || c->plan != NULL || !has_route(s, c) || sbxt_icmp(c->pub.dep, s->apt.icao) != 0)
        return;
    a.err[0] = a.note[0] = a.joins[0] = '\0';
    (void)fms_route(s, c, c->pub.route, c->pub.dep, c->pub.arr, &a);
}

/* At a fix, or so many miles before it, on the way along its route; without one towards the airport. */
static int put_at_fix(sbx_sim *s, ac *c, const sbx_acdef *d, text_lang lang, char *err, size_t cap)
{
    double field = sim_field(s), alt = d->have_alt ? fmax(d->alt_ft, field + 500.0) : -1.0, h, far, up, kt;
    fms_answer a;
    sbx_nav_pt q;
    sbx_pt at;
    uint32_t i;
    if (s->nav == NULL || fnav_place(s, d->at_name, s->g.pl.o, s->apt.icao, &q, &i) != 0) {
        text_snprintf(err, cap, s->nav == NULL ? TL(lang, sweatbox_notice_fix_no_data) : TL(lang, sweatbox_notice_no_fix), c->pub.callsign, d->at_name);
        return -1;
    }
    far = sbx_dist_nm(q.pos, s->g.pl.o);
    h = far > 0.3 ? sbx_bearing(q.pos, s->g.pl.o) : 0.0;
    at = d->at_nm > 0.0 ? sbx_offset(q.pos, h + 180.0, d->at_nm) : q.pos;
    up = clampd(floor((field + 3000.0 + far * 240.0) / 1000.0) * 1000.0, field + 1500.0, 35000.0);
    if (c->pub.cruise_ft > 0)
        up = fmax(fmin(up, c->pub.cruise_ft), field + 1500.0);
    up = alt >= 0.0 ? alt : up;
    kt = clampd(d->have_speed ? d->speed_kt : c->t->cruise_kt, fmax(c->t->min_kt, 1.0), sbx_type_max_kt(c->t, up));
    ac_place(s, c, at, up, h, kt);
    c->hold_alt = up;
    c->pub.st = SBX_ST_FLYING;
    fly_heading(c, h, 0);
    a.err[0] = a.note[0] = a.joins[0] = '\0';
    if (has_way(s, c) && fms_route(s, c, c->pub.route, c->pub.dep, c->pub.arr, &a) == 0) {
        if (a.note[0] != '\0')
            copy_str(err, cap, a.note);
        if (fms_put(s, c, d->at_name, alt, &a) == 0 && d->at_nm > 0.0) { /* before it, on the way to it */
            h = c->pub.hdg;
            kt = c->pub.gs_kt;
            ac_place(s, c, sbx_offset(q.pos, h + 180.0, d->at_nm), c->pub.alt_ft, h, kt);
            (void)fms_direct(s, c, d->at_name, -1.0, &a);
        }
    } else if (d->at_nm > 0.0)
        (void)fms_direct(s, c, d->at_name, -1.0, &a);
    if (d->have_speed)
        c->pub.gs_kt = clampd(d->speed_kt, fmax(c->t->min_kt, 1.0), sbx_type_max_kt(c->t, c->pub.alt_ft));
    return 0;
}

/* The command has looked at more of the navigation data than it may, for this aircraft: it does not come, rather than without half of
 * its flight plan. 0, or -1 with the reason. */
static int too_much(sbx_sim *s, uint32_t id, text_lang lang, char *err, size_t cap)
{
    if (s->looks >= 0)
        return 0;
    if (id != 0)
        (void)sbx_sim_delete(s, id);
    copy_str(err, cap, TL(lang, sweatbox_fms_too_much));
    s->looks = 0; /* this is told */
    return -1;
}

/* From the state of the generator, which it leaves alone, and the callsign: the same again after a rewind, and after a save. Not 0. */
static uint32_t pilot_of(const sbx_sim *s, const char *cs)
{
    uint64_t z = s->st.rng;
    while (*cs != '\0')
        z = (z ^ (unsigned char)*cs++) * UINT64_C(0x100000001b3);
    z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
    return (uint32_t)(z >> 32) | 1u;
}

int gen_from_def(sbx_sim *s, const sbx_acdef *d, text_lang lang, char *err, size_t cap, uint32_t *id)
{
    char cs[SBX_CALLSIGN_MAX + 1];
    ac *c;
    double field = sim_field(s), hdg = to_true(s, d->heading), kt = d->speed_kt;
    rwview rv;
    size_t i;
    err[0] = '\0';
    copy_upper(cs, sizeof cs, d->callsign);
    if (!callsign_ok(s, cs)) {
        text_snprintf(err, cap, callsign_form(cs) ? TL(lang, sweatbox_notice_callsign_taken) : TL(lang, sweatbox_notice_callsign), cs);
        return -1;
    }
    c = sim_new_ac(s);
    if (c == NULL) {
        text_snprintf(err, cap, TNL(lang, sweatbox_notice_full, s->cfg.max_aircraft), s->cfg.max_aircraft);
        return -1;
    }
    *id = c->pub.id;
    copy_str(c->pub.callsign, sizeof c->pub.callsign, cs);
    c->pilot = pilot_of(s, cs);
    ac_set_type(c, d->type, d->engine, weight_of(d));
    c->pub.rules = d->rules != 0 ? upper(d->rules) : 'V';
    copy_upper(c->pub.dep, sizeof c->pub.dep, d->dep);
    copy_upper(c->pub.arr, sizeof c->pub.arr, d->arr);
    c->pub.cruise_ft = d->cruise_ft;
    copy_str(c->pub.route, sizeof c->pub.route, d->route);
    copy_str(c->pub.remarks, sizeof c->pub.remarks, d->remarks);
    c->pub.squawk = d->squawk;
    c->pub.xpdr = upper(d->mode) == 'S' ? SBX_XPDR_STANDBY : SBX_XPDR_NORMAL;
    if (!(kt >= 0.0))
        kt = 0.0;
    if (d->at == SBX_AT_FIX) {
        if (put_at_fix(s, c, d, lang, err, cap) != 0) {
            (void)sbx_sim_delete(s, *id);
            *id = 0;
            return -1;
        }
    } else if (d->at == SBX_AT_PARKING || (d->alt_ft < field + 100.0 && kt < fmax(30.0, 0.7 * c->t->rotate_kt) && d->at == SBX_AT_POSITION)) {
        /* on the ground */
        c->pub.on_ground = 1;
        ac_place(s, c, d->pos, field, hdg, 0.0);
        c->at_park = sim_surface_at(s, c->p, STAND_FT, SBX_PARKING);
        c->pub.st = SBX_ST_PARKED;
        if (c->at_park >= 0) {
            if (s->apt.s[c->at_park].have_heading)
                c->pub.hdg = c->pub.track = sbx_norm360(s->apt.s[c->at_park].heading);
        } else {
            int on = sim_surface_at(s, c->p, 60.0, SBX_RUNWAY), end;
            for (end = 0; on >= 0 && end < 2; end++)
                if (rw_view(&s->g, on, end, &rv) == 0 && fabs(sbx_angle(c->pub.hdg, rv.course)) < 20.0 &&
                    fabs(rw_w(&rv, c->p)) < 40.0 && rw_u(&rv, c->p) < 0.7 * rv.len) {
                    /* on the runway, ready to go */
                    c->surf = c->rw_surf = on;
                    c->rw_end = end;
                    c->pub.st = SBX_ST_POSITION;
                }
            if (c->pub.st == SBX_ST_PARKED && (on = sim_surface_at(s, c->p, 40.0, 0)) >= 0) {
                c->surf = on;
                c->pub.st = SBX_ST_HOLD;
            }
        }
        plan_on_ground(s, c);
    } else {
        double alt = d->alt_ft;
        if (alt < field + 200.0 && d->at != SBX_AT_FINAL) {
            text_snprintf(err, cap, TL(lang, sweatbox_notice_too_low), cs, alt, field + 500.0);
            alt = field + 500.0;
        }
        kt = clampd(kt, fmax(c->t->min_kt, 1.0), sbx_type_max_kt(c->t, alt));
        ac_place(s, c, d->pos, alt, hdg, kt);
        c->hold_alt = alt;
        c->pub.st = SBX_ST_FLYING;
        fly_heading(c, hdg, 0);
        if (d->at != SBX_AT_FINAL && has_way(s, c)) { /* it follows its flight plan, as far as the data knows that */
            fms_answer a;
            a.err[0] = a.note[0] = a.joins[0] = '\0';
            if (fms_file(s, c, c->pub.route, c->pub.dep, c->pub.arr, &a) >= 0 && err[0] == '\0')
                copy_str(err, cap, a.note);
        }
        if (d->at == SBX_AT_FINAL && rw_find(&s->g, d->at_name, &rv) == 0) {
            /* exactly on the glide path, if it is near it */
            double dtg = rv.thr - rw_u(&rv, c->p), h = glide_ft(dtg, aim_ft(&rv, c->t));
            c->pub.hdg = c->pub.track = rv.course;
            if (!d->have_speed)
                c->pub.gs_kt = clampd(final_speed(c, dtg / NM_FT), fmax(c->t->min_kt, 1.0), sbx_type_max_kt(c->t, alt));
            if (fabs(field + h - alt) < 150.0) {
                c->pub.alt_ft = field + h;
                c->pub.vs_fpm = -ac_fps(c) * 60.0 * tan(3.0 * RAD);
            }
            pattern_final_from(s, c, &rv);
        }
    }
    fms_destination(c);
    ac_refresh(s, c);
    if (s->looks < 0 && s->depth == 0) /* of a scenario: it comes all the same */
        text_snprintf(err, cap, TL(lang, sweatbox_notice_route_too_much), cs);
    for (i = 0; i < d->ncmd; i++) /* they can take long: as work of their own */
        if (sim_later(s, *id, s->st.ms, d->cmd[i], 1) != 0 && err[0] == '\0')
            text_snprintf(err, cap, TL(lang, sweatbox_notice_no_memory), cs);
    return 0;
}

/* One of the airport's departures and where it leads, as a route: "LUMI1A LUMIX". 0: there is none. */
static int some_departure(sbx_sim *s, char *route, size_t cap)
{
    const sbx_nav_route *r;
    size_t i, k = s->nav != NULL ? sbx_nav_routes_from(s->nav, s->apt.icao, SBX_NP_SID, "", &r) : 0;
    const sbx_nav_route *one = NULL, *tr = NULL;
    uint32_t n = 0;
    if (nav_spend(s, 3u * k))
        return 0;
    for (i = 0; i < k; i++)
        if ((i == 0 || strcmp(r[i - 1u].id, r[i].id) != 0) && sim_random(s, ++n) == 0)
            one = &r[i];
    if (one == NULL)
        return 0;
    k = sbx_nav_procedure(s->nav, s->apt.icao, SBX_NP_SID, one->id, &r);
    for (i = n = 0; i < k; i++)
        if (r[i].part == SBX_NR_ENROUTE && sim_random(s, ++n) == 0)
            tr = &r[i];
    text_snprintf(route, cap, "%s%s%s", one->id, tr != NULL ? " " : "", tr != NULL ? tr->trans : "");
    return 1;
}

/* The definition of a new aircraft as `add` files it. */
static void plan_for(sbx_sim *s, sbx_acdef *d, const sbx_type *t, char rules, int leaving)
{
    d->engine = t->engine;
    d->rules = rules;
    d->mode = 'N';
    d->squawk = 1200;
    if (rules != 'I' || !leaving || !some_departure(s, d->route, sizeof d->route))
        copy_str(d->route, sizeof d->route, "DCT GPS");
    copy_str(d->remarks, sizeof d->remarks, "Auto generated");
    copy_str(leaving ? d->dep : d->arr, sizeof d->dep, s->apt.icao);
    if (rules == 'V') {
        copy_str(d->dep, sizeof d->dep, s->apt.icao);
        copy_str(d->arr, sizeof d->arr, s->apt.icao);
    }
    d->cruise_ft = t->engine == 'J' ? 34000 : t->engine == 'T' ? 16000 : rules == 'I' ? 6000 : t->engine == 'H' ? 1500 : 3500;
}

/* The type as it is filed: "H/B763/L" in the United States. */
static void file_type(const sbx_sim *s, char *out, size_t cap, const sbx_type *t)
{
    if (upper(s->apt.icao[0]) != 'K' && upper(s->apt.icao[0]) != 'P') {
        copy_str(out, cap, t->icao);
        return;
    }
    snprintf(out, cap, "%s%s/%c", t->weight == 'H' ? "H/" : "", t->icao, t->equip != 0 ? t->equip : 'A');
}

/* ---- add -------------------------------------------------------------------------------------- */

static int add_no(const sbx_sim *s, char *text, size_t cap, text_ref why)
{
    copy_str(text, cap, text_get(s->cfg.lang, why));
    return -1;
}

/* "9000", "9,000", "fl120", "120": an altitude, three figures as a flight level. ("f100" is a type.) */
static int level_word(const char *w, double *alt)
{
    char z[16];
    size_t n = 0;
    int fl = (w[0] == 'f' || w[0] == 'F') && (w[1] == 'l' || w[1] == 'L');
    for (w += fl ? 2 : 0; *w != '\0' && n + 1u < sizeof z; w++)
        if (*w != ',')
            z[n++] = *w;
    z[n] = '\0';
    if (word_num(z, 10.0, 60000.0, alt) != 0 || (*alt > 600.0 && *alt < 1000.0) || (fl && *alt > 600.0))
        return 0;
    if (*alt <= 600.0)
        *alt *= 100.0;
    return 1;
}

/* Where aircraft come from by name: an arrival, "LUMI2R", "LUMI2R.LUMIX", or a fix. */
typedef struct {
    char fix[SBX_NAME_MAX + 1];
    char route[40];          /* "LUMIX LUMI2R", "" */
    char star[8];
} from_where;

static int where_from(sbx_sim *s, const char *word, from_where *o)
{
    char one[32], two[32] = "";
    const char *id = NULL, *trans = NULL;
    char *dot;
    const sbx_nav_route *r;
    size_t i, k;
    sbx_nav_pt q;
    uint32_t at;
    int best = 99;
    memset(o, 0, sizeof *o);
    copy_upper(one, sizeof one, word);
    dot = strchr(one, '.');
    if (dot != NULL) {
        *dot = '\0';
        copy_str(two, sizeof two, dot + 1);
    }
    if ((id = froute_find(s, s->apt.icao, SBX_NP_STAR, one)) != NULL)
        trans = two;
    else if (two[0] != '\0' && (id = froute_find(s, s->apt.icao, SBX_NP_STAR, two)) != NULL)
        trans = one;
    if (id == NULL) {
        if (dot != NULL || fnav_place(s, one, s->g.pl.o, s->apt.icao, &q, &at) != 0 || strlen(one) >= sizeof o->fix)
            return -1;
        copy_str(o->fix, sizeof o->fix, one);
        return 0;
    }
    k = sbx_nav_procedure(s->nav, s->apt.icao, SBX_NP_STAR, id, &r);
    for (i = 0; i < k; i++) { /* its transition, or the part that all of them fly */
        const sbx_nav_pt *f = r[i].nleg > 0 ? sbx_nav_point(s->nav, r[i].leg[0].fix) : NULL;
        int rank = r[i].part == SBX_NR_COMMON ? 0 : r[i].part == SBX_NR_ENROUTE ? 1 : 2;
        if (f == NULL)
            continue;
        if (trans[0] != '\0') {
            if (r[i].part != SBX_NR_ENROUTE || strcmp(r[i].trans, trans) != 0)
                continue;
            rank = -1;
        }
        if (rank < best) {
            best = rank;
            copy_str(o->fix, sizeof o->fix, f->id);
        }
    }
    if (best == 99)
        return -1;
    copy_str(o->star, sizeof o->star, id);
    text_snprintf(o->route, sizeof o->route, "%s%s%s", trans, trans[0] != '\0' ? " " : "", id);
    return 0;
}

/* The runway it was told, and down via the arrival. What does not go is said. */
static void settle_arrival(sbx_sim *s, uint32_t id, const char *rw, int via, char *err, size_t cap)
{
    ac *c = sim_get(s, id);
    fms_answer a;
    a.err[0] = a.note[0] = a.joins[0] = '\0';
    if (c == NULL || c->plan == NULL)
        return;
    if (rw[0] != '\0' && fms_runway(s, c, rw, &a) != 0)
        copy_str(err, cap, a.err);
    a.err[0] = '\0';
    if (via && fms_via(s, c, 0, -1.0, &a) != 0 && err[0] == '\0')
        copy_str(err, cap, a.err);
    ac_refresh(s, c);
}

/* "rte" and what is behind it: cut off, the route of the new aircraft. */
static const char *route_behind(const char *args, char *front, size_t cap)
{
    const char *p = args;
    char w[32];
    copy_str(front, cap, args);
    while (*p != '\0') {
        const char *at = p;
        p = next_word(p, w, sizeof w);
        if (at != args && (sbxt_icmp(w, "rte") == 0 || sbxt_icmp(w, "route") == 0)) {
            if ((size_t)(at - args) < cap)
                front[at - args] = '\0';
            return p;
        }
    }
    return "";
}

int gen_add(sbx_sim *s, const char *line, char *text, size_t cap)
{
    const text_lang lang = s->cfg.lang;
    char w[8][32], err[400], airline[4], args[SBX_LINE_MAX + 1], rw[4] = "";
    const char *route = route_behind(line, args, sizeof args);
    int via = 0;
    from_where from;
    size_t n = 0;
    const char *p = args, *named = "";
    char rules, weight, engine;
    const sbx_type *t = NULL;
    sbx_acdef d;
    uint32_t id = 0;
    int rc, stand = -1;
    double nm = 0.0, bearing = 0.0, alt = 0.0;
    wish wi;
    enum { STAND, FINAL, RADIAL, FIX } form;
    while (p[0] != '\0' && n < 8u)
        p = next_word(p, w[n++], sizeof w[0]);
    if (n < 4u)
        return add_no(s, text, cap, TR(sweatbox_refused_add_missing));
    if ((n > 7u && sbxt_icmp(w[7], "via") != 0) || p[0] != '\0')
        return add_no(s, text, cap, TR(sweatbox_refused_add_parameters));
    rules = upper(w[0][0]);
    weight = upper(w[1][0]);
    engine = upper(w[2][0]);
    if ((rules != 'V' && rules != 'I') || w[0][1] != '\0')
        return add_no(s, text, cap, TR(sweatbox_refused_add_rules));
    if (strchr("SMLH", weight) == NULL || weight == '\0' || w[1][1] != '\0')
        return add_no(s, text, cap, TR(sweatbox_refused_add_weight));
    if (strchr("PTJH", engine) == NULL || engine == '\0' || w[2][1] != '\0')
        return add_no(s, text, cap, TR(sweatbox_refused_add_engine));
    if (!sbx_type_combination(weight, engine))
        return add_no(s, text, cap, TR(sweatbox_refused_add_combination));
    if (w[3][0] == '@') {
        form = STAND;
        if (n > 5u)
            return add_no(s, text, cap, TR(sweatbox_refused_add_parameters));
        named = n == 5u ? w[4] : "";
        stand = sbx_apt_find(&s->apt, SBX_PARKING, w[3] + 1, NULL);
        if (stand < 0) {
            text_snprintf(text, cap, TL(lang, sweatbox_refused_add_no_stand), w[3] + 1);
            return -1;
        }
    } else if (w[3][0] == '-') {
        form = RADIAL;
        if (n < 6u || n > 7u)
            return add_no(s, text, cap, TR(sweatbox_refused_add_radial_parameters));
        named = n == 7u ? w[6] : "";
        if (word_num(w[3] + 1, 0.0, 360.0, &bearing) != 0)
            return add_no(s, text, cap, TR(sweatbox_refused_add_radial));
        if (word_num(w[4], 1.0, 500.0, &nm) != 0)
            return add_no(s, text, cap, TR(sweatbox_refused_add_distance));
        if (word_num(w[5], -2000.0, 60000.0, &alt) != 0)
            return add_no(s, text, cap, TR(sweatbox_refused_add_altitude));
        if (alt < sim_field(s) + 200.0) {
            text_snprintf(text, cap, TL(lang, sweatbox_refused_add_low), alt, ceil(sim_field(s) + 200.0));
            return -1;
        }
    } else if (sbx_apt_find(&s->apt, SBX_RUNWAY, w[3], NULL) < 0 && strchr("0123456789", w[3][0]) == NULL) {
        size_t i;
        form = FIX;
        if (s->nav == NULL) {
            text_snprintf(text, cap, TL(lang, sweatbox_refused_add_no_data), w[3]);
            return -1;
        }
        if (where_from(s, w[3], &from) != 0) {
            text_snprintf(text, cap, TL(lang, sweatbox_refused_add_no_fix), w[3]);
            return -1;
        }
        for (i = 4; i < n; i++) {
            double v;
            sbx_runway r;
            if (sbxt_icmp(w[i], "via") == 0)
                via = 1;
            else if (alt <= 0.0 && level_word(w[i], &v))
                alt = v;
            else if (rw[0] == '\0' && sbx_apt_runway(&s->apt, w[i], &r) == 0)
                fms_rwy(rw, w[i]);
            else if (named[0] == '\0' && strchr("0123456789", w[i][0]) == NULL)
                named = w[i];
            else
                return add_no(s, text, cap, TR(sweatbox_refused_add_fix_parameters));
        }
        if (alt > 0.0 && alt < sim_field(s) + 200.0) {
            text_snprintf(text, cap, TL(lang, sweatbox_refused_add_low), alt, ceil(sim_field(s) + 200.0));
            return -1;
        }
    } else {
        form = FINAL;
        if (n == 4u)
            return add_no(s, text, cap, TR(sweatbox_refused_add_fourth));
        if (n > 6u)
            return add_no(s, text, cap, TR(sweatbox_refused_add_parameters));
        named = n == 6u ? w[5] : "";
        if (sbx_apt_find(&s->apt, SBX_RUNWAY, w[3], NULL) < 0) {
            text_snprintf(text, cap, TL(lang, sweatbox_refused_no_runway), w[3]);
            return -1;
        }
        if (word_num(w[4], 1.0, 500.0, &nm) != 0)
            return add_no(s, text, cap, TR(sweatbox_refused_add_distance));
    }
    memset(&wi, 0, sizeof wi);
    wi.engine = engine;
    wi.weight = weight;
    if (named[0] != '\0') {
        if (strlen(named) > SBX_TYPE_MAX) {
            text_snprintf(text, cap, TL(lang, sweatbox_refused_add_type), SBX_TYPE_MAX);
            return -1;
        }
        wi.type = t = sbx_type_like(named, engine, weight);
    }
    airline_for(s, rules, &wi, airline);
    if (t == NULL)
        t = pick_type(s, &wi, airline);
    if (t == NULL)
        return add_no(s, text, cap, TR(sweatbox_refused_add_combination));
    if (stand >= 0) {
        const ac *o = stands_on(s, s->g.p[s->g.first[stand]], stand);
        if (o != NULL) {
            text_snprintf(text, cap, TL(lang, sweatbox_refused_stand_taken), s->apt.s[stand].name, o->pub.callsign);
            return -1;
        }
    }
    sbx_acdef_init(&d);
    plan_for(s, &d, t, rules, form == STAND);
    if (named[0] != '\0')
        copy_upper(d.type, sizeof d.type, named);
    else
        file_type(s, d.type, sizeof d.type, t);
    if (route[0] != '\0') {
        char to[5];
        copy_upper(d.route, sizeof d.route, route);
        if (form != FINAL && fms_route_to(s, s->g.pl.o, d.route, to))
            copy_str(d.arr, sizeof d.arr, to);
    } else if (form == FIX && from.route[0] != '\0')
        copy_str(d.route, sizeof d.route, from.route);
    if (form == FIX) {
        rc = sbx_place_fix(&d, &s->apt, from.fix, 0.0, alt > 0.0 ? alt : -1.0, lang, err, sizeof err);
    } else if (form == STAND)
        rc = sbx_place_parking(&d, &s->apt, w[3] + 1, lang, err, sizeof err);
    else if (form == FINAL)
        rc = sbx_place_final(&d, &s->apt, w[3], nm, lang, err, sizeof err);
    else
        rc = sbx_place_radial(&d, &s->apt, bearing, nm, alt, lang, err, sizeof err);
    if (rc == 0 && new_callsign(s, airline, d.callsign) != 0) {
        copy_str(err, sizeof err, TL(lang, sweatbox_refused_no_callsign));
        rc = -1;
    }
    if (rc == 0)
        rc = gen_from_def(s, &d, lang, err, sizeof err, &id);
    if (rc == 0 && form == FIX)
        settle_arrival(s, id, rw, via, err, sizeof err);
    if (rc == 0 && form == STAND && route[0] != '\0' && err[0] == '\0') { /* what of the route it cannot fly, is said here */
        ac *c = sim_get(s, id);
        fms_answer a;
        a.err[0] = a.note[0] = a.joins[0] = '\0';
        if (has_route(s, c) && fms_route(s, c, c->pub.route, c->pub.dep, c->pub.arr, &a) != 0)
            copy_str(err, sizeof err, a.err);
        else
            copy_str(err, sizeof err, a.note);
    }
    if (rc == 0)
        rc = too_much(s, id, lang, err, sizeof err);
    if (rc == 0) {
        const ac *c = sim_get(s, id);
        if (err[0] != '\0')
            text_snprintf(text, cap, TL(lang, sweatbox_answer_added_but), c->pub.callsign, c->pub.type, err);
        else
            text_snprintf(text, cap, TL(lang, sweatbox_answer_added), c->pub.callsign, c->pub.type);
    } else
        copy_str(text, cap, err);
    sbx_acdef_free(&d);
    return rc;
}

/* ---- streams ------------------------------------------------------------------------------------- */

static int mix_ok(const char *mix)
{
    size_t i;
    for (i = 0; mix[i] != '\0'; i++)
        if (strchr("JTPH", upper(mix[i])) == NULL)
            return 0;
    return 1;
}

/* Seconds from that far out to the threshold. */
static double seconds_to_go(const sbx_type *t, double nm)
{
    ac c;
    double x, sum = 0.0;
    memset(&c, 0, sizeof c);
    c.t = t;
    for (x = 0.0; x < nm; x += 0.25)
        sum += 0.25 * 3600.0 / fmax(final_speed(&c, x + 0.125), 30.0);
    return sum;
}

typedef struct {
    char list[600];
    unsigned n;
} names;

static void add_name(names *l, const char *cs)
{
    size_t n = strlen(l->list);
    if (l->n < 12u)
        snprintf(l->list + n, sizeof l->list - n, "%s%s", l->n > 0 ? ", " : "", cs);
    else if (l->n == 12u)
        snprintf(l->list + n, sizeof l->list - n, ", ...");
    l->n++;
}

/* How far behind an arrival's first fix the last one is that is on its way there; < 0: past it, -1e9: nobody. */
static double last_before(const sbx_sim *s, const from_where *f, sbx_pt at)
{
    double last = -1e9;
    size_t i;
    for (i = 0; i < s->st.n; i++) {
        const ac *c = &s->st.a[i];
        int leg;
        double nm;
        if (c->dead || c->pub.on_ground || c->plan == NULL || (f->star[0] != '\0' && strcmp(c->plan->star, f->star) != 0))
            continue;
        leg = fms_find(c, f->fix);
        nm = sbx_dist_nm(c->pub.pos, at);
        if (leg >= 0 && leg >= c->fms.leg && c->nav == NAV_FMS)
            last = fmax(last, nm);
        else if (nm < 60.0)
            last = fmax(last, -nm);
    }
    return last;
}

/* `arrivals` along a STAR or over a fix: one behind the other. */
static int arrivals_by_name(sbx_sim *s, const char *args, const from_where *f, sbx_out_fn out, void *ctx)
{
    const text_lang lang = s->cfg.lang;
    char w[10][32], text[SAY_MAX], err[400] = "", rw[4] = "", said[400] = "";
    const char *p = args, *mix = "";
    size_t n = 0, i;
    int count, k, given = 0, via = 0;
    double gap = 5.0, alt = -1.0, last, longest = 0.0;
    sbx_nav_pt q;
    uint32_t at;
    names l;
#define SAY(t) (out != NULL && s->looks >= 0 ? out(ctx, (t)) : (void)0) /* < 0: sbx_sim_command says that it was too much */
    memset(&l, 0, sizeof l);
    memset(w, 0, sizeof w);
    while (p[0] != '\0' && n < 10u)
        p = next_word(p, w[n++], sizeof w[0]);
    if (n < 2u || slice_to_int(slice_cstr(w[1]), 1, GEN_MAX, &count) != 0) {
        SAY(n < 2u ? TL(lang, sweatbox_refused_arrivals_what) : TL(lang, sweatbox_refused_arrivals_count));
        return -1;
    }
    for (i = 2; i < n; i++) {
        double v;
        sbx_runway r;
        if (word_num(w[i], 2.0, 50.0, &v) == 0 && !given) {
            gap = v;
            given = 1;
        } else if (sbxt_icmp(w[i], "via") == 0)
            via = 1;
        else if (alt < 0.0 && level_word(w[i], &v) && v >= sim_field(s) + 500.0)
            alt = v;
        else if (rw[0] == '\0' && sbx_apt_runway(&s->apt, w[i], &r) == 0)
            fms_rwy(rw, w[i]);
        else if (mix[0] == '\0' && mix_ok(w[i]))
            mix = w[i];
        else {
            SAY(TL(lang, sweatbox_refused_arrivals_star));
            return -1;
        }
    }
    if (fnav_place(s, f->fix, s->g.pl.o, s->apt.icao, &q, &at) != 0)
        return -1;
    for (i = 0; i < s->g.nrw; i++)
        longest = fmax(longest, s->g.rw[i].len);
    if (mix[0] == '\0')
        mix = longest > 6000.0 ? "jjjt" : longest > 4000.0 ? "ttp" : "p";
    last = last_before(s, f, q.pos);
    for (k = 0; k < count; k++) {
        sbx_acdef d;
        const sbx_type *t;
        char airline[4];
        wish wi;
        uint32_t id = 0;
        double nm = fmax(last + gap, 0.0);
        int rc;
        memset(&wi, 0, sizeof wi);
        wi.engine = upper(mix[sim_random(s, (uint32_t)strlen(mix))]);
        wi.runway_ft = longest;
        airline_for(s, 'I', &wi, airline);
        t = pick_type(s, &wi, airline);
        if (t == NULL) {
            copy_str(err, sizeof err, TL(lang, sweatbox_refused_arrivals_no_type));
            break;
        }
        if (nm > 250.0) {
            copy_str(err, sizeof err, TL(lang, sweatbox_refused_arrivals_far));
            break;
        }
        sbx_acdef_init(&d);
        plan_for(s, &d, t, 'I', 0);
        if (f->route[0] != '\0')
            copy_str(d.route, sizeof d.route, f->route);
        file_type(s, d.type, sizeof d.type, t);
        rc = sbx_place_fix(&d, &s->apt, f->fix, nm, alt, lang, err, sizeof err);
        if (rc == 0 && new_callsign(s, airline, d.callsign) != 0) {
            copy_str(err, sizeof err, TL(lang, sweatbox_refused_no_callsign));
            rc = -1;
        }
        if (rc == 0)
            rc = gen_from_def(s, &d, lang, err, sizeof err, &id);
        if (rc == 0) {
            settle_arrival(s, id, rw, via, said, sizeof said);
            rc = too_much(s, id, lang, err, sizeof err);
        }
        if (rc == 0)
            add_name(&l, d.callsign);
        sbx_acdef_free(&d);
        if (rc != 0)
            break;
        last = nm;
    }
    if (l.n == 0) {
        SAY(err);
        return -1;
    }
    text_snprintf(text, sizeof text, TNL(lang, sweatbox_answer_arrivals_by, l.n), l.n, f->star[0] != '\0' ? f->star : f->fix, f->fix, l.list);
    SAY(text);
    if ((int)l.n < count)
        SAY(err);
    if (said[0] != '\0')
        SAY(said);
    return 0;
}

int gen_arrivals(sbx_sim *s, const char *args, sbx_out_fn out, void *ctx)
{
    const text_lang lang = s->cfg.lang;
    char w[5][32], rw[32], text[SAY_MAX], err[400];
    size_t n = 0, i;
    const char *p = args, *mix = "";
    rwview rv;
    int count, k, given = 0;
    double gap = 5.0, last_nm = 0.0, last_s = 0.0, first = 0.0, len;
    names l;
    memset(&l, 0, sizeof l);
    memset(w, 0, sizeof w);
    while (p[0] != '\0' && n < 5u)
        p = next_word(p, w[n++], sizeof w[0]);
    if (n >= 1u && s->nav != NULL && w[0][0] > '9' && rw_find(&s->g, w[0], &rv) != 0) {
        from_where from;
        if (where_from(s, w[0], &from) == 0)
            return arrivals_by_name(s, args, &from, out, ctx);
        text_snprintf(text, sizeof text, TL(lang, sweatbox_refused_add_no_fix), w[0]);
        SAY(text);
        return -1;
    }
    if (n < 2u || n > 4u) {
        SAY(TL(lang, sweatbox_refused_arrivals_what));
        return -1;
    }
    if (rw_find(&s->g, w[0], &rv) != 0) {
        text_snprintf(text, sizeof text, TL(lang, sweatbox_refused_no_runway), w[0]);
        SAY(text);
        return -1;
    }
    if (slice_to_int(slice_cstr(w[1]), 1, GEN_MAX, &count) != 0) {
        SAY(TL(lang, sweatbox_refused_arrivals_count));
        return -1;
    }
    for (i = 2; i < n; i++) {
        double nm;
        if (word_num(w[i], 2.0, 50.0, &nm) == 0 && !given) {
            gap = nm;
            given = 1;
        } else if (w[i][0] != '\0' && mix_ok(w[i])) {
            mix = w[i];
        } else {
            SAY(TL(lang, sweatbox_refused_arrivals_mix));
            return -1;
        }
    }
    len = rv.len - rv.thr;
    if (mix[0] == '\0')
        mix = len > 6000.0 ? "jjjt" : len > 4000.0 ? "ttp" : "p";
    /* behind those who are on their way to it already */
    for (i = 0; i < s->st.n; i++) {
        const ac *c = &s->st.a[i];
        double nm;
        if (c->dead || c->pub.on_ground || c->rw_surf != rv.surf || c->rw_end != rv.end || !(c->nav == NAV_LEG || c->nav == NAV_PATH))
            continue;
        nm = (rv.thr - rw_u(&rv, c->p)) / NM_FT;
        if (nm < 0.0)
            continue;
        last_nm = fmax(last_nm, nm);
        last_s = fmax(last_s, seconds_to_go(c->t, nm));
    }
    for (k = 0; k < count; k++) {
        size_t m = strlen(mix);
        sbx_acdef d;
        const sbx_type *t;
        char airline[4], rules;
        wish wi;
        uint32_t id;
        double nm, behind;
        int rc;
        memset(&wi, 0, sizeof wi);
        wi.engine = upper(mix[sim_random(s, (uint32_t)m)]);
        wi.runway_ft = len;
        rules = wi.engine == 'J' || wi.engine == 'T' ? 'I' : 'V';
        airline_for(s, rules, &wi, airline);
        t = pick_type(s, &wi, airline);
        if (t == NULL) {
            copy_str(err, sizeof err, TL(lang, sweatbox_refused_arrivals_no_type));
            break;
        }
        behind = gap * 3600.0 / t->final_kt;
        nm = fmax(t->engine == 'J' ? 6.0 : t->engine == 'T' ? 5.0 : 3.0, last_nm > 0.0 ? last_nm + gap : 0.0);
        while (last_nm > 0.0 && nm < 200.0 && seconds_to_go(t, nm) < last_s + behind)
            nm += 0.25;
        if (nm >= 200.0) {
            copy_str(err, sizeof err, TL(lang, sweatbox_refused_arrivals_far));
            break;
        }
        sbx_acdef_init(&d);
        plan_for(s, &d, t, rules, 0);
        file_type(s, d.type, sizeof d.type, t);
        rc = sbx_place_final(&d, &s->apt, w[0], nm, lang, err, sizeof err);
        if (rc == 0 && new_callsign(s, airline, d.callsign) != 0) {
            copy_str(err, sizeof err, TL(lang, sweatbox_refused_no_callsign));
            rc = -1;
        }
        if (rc == 0)
            rc = gen_from_def(s, &d, lang, err, sizeof err, &id);
        if (rc == 0)
            add_name(&l, d.callsign);
        sbx_acdef_free(&d);
        if (rc != 0)
            break;
        if (first <= 0.0)
            first = nm;
        last_nm = nm;
        last_s = seconds_to_go(t, nm);
    }
    if (l.n == 0) {
        SAY(err);
        return -1;
    }
    copy_upper(rw, sizeof rw, w[0]);
    text_snprintf(text, sizeof text, TNL(lang, sweatbox_answer_arrivals, l.n), l.n, rw, first, last_nm, l.list);
    SAY(text);
    if ((int)l.n < count)
        SAY(err);
    return 0;
}

/* What a stand is for: said, or guessed from its name. */
static int stand_use(const sbx_surface *p)
{
    static const struct {
        const char *in;
        int use;
    } hint[] = {{"CARGO", SBX_USE_CARGO}, {"FREIGHT", SBX_USE_CARGO}, {"HELI", SBX_USE_HELICOPTER}, {"FIRE", SBX_USE_HELICOPTER},
                {"MIL", SBX_USE_MILITARY}, {"GA", SBX_USE_GA},        {"FBO", SBX_USE_GA}};
    char up[SBX_NAME_MAX + 1];
    size_t i;
    if (p->use != 0)
        return p->use;
    copy_upper(up, sizeof up, p->name);
    for (i = 0; i < sizeof hint / sizeof hint[0]; i++)
        if (strncmp(up, hint[i].in, strlen(hint[i].in)) == 0)
            return hint[i].use;
    return 0;
}

static int has_airline(const char *list, const char *airline)
{
    const char *p = airline[0] != '\0' ? strstr(list, airline) : NULL;
    return p != NULL && (p == list || p[-1] == ',' || p[-1] == ' ');
}

/* The parking spaces as `departures` sees them. */
typedef struct {
    int at;                  /* the surface */
    int use;
    int taken;
    double near;             /* feet to the nearest aircraft that stands around there */
    double room;             /* half the span of one that fits beside its neighbours */
    size_t len;              /* of its list of airlines */
} stand;

static void stand_beside(const sbx_sim *s, stand *v, size_t n, const ac *c)
{
    size_t i;
    if (c->dead)
        return;
    if (c->way != NULL && c->way->park >= 0)
        for (i = 0; i < n; i++)
            v[i].taken |= v[i].at == c->way->park;
    if (!c->pub.on_ground || c->way != NULL)
        return;
    for (i = 0; i < n; i++) {
        xy q = s->g.p[s->g.first[v[i].at]];
        double d;
        if (fabs(q.x - c->p.x) > 600.0 || fabs(q.y - c->p.y) > 600.0)
            continue;
        d = sbx_xy_dist(q, c->p);
        v[i].near = fmin(v[i].near, d);
        v[i].room = fmin(v[i].room, d - 0.5 * c->t->span_ft - 5.0);
    }
}

static size_t stands_now(const sbx_sim *s, stand *v)
{
    size_t i, k, n = 0;
    for (i = 0; i < s->apt.ns; i++)
        if (s->apt.s[i].kind == SBX_PARKING && s->apt.s[i].npt > 0) {
            v[n].at = (int)i;
            v[n].use = stand_use(&s->apt.s[i]);
            v[n].taken = 0;
            v[n].near = v[n].room = 1e9;
            v[n++].len = strlen(s->apt.s[i].airlines);
        }
    for (i = 0; i < s->st.n; i++)
        stand_beside(s, v, n, &s->st.a[i]);
    for (i = 0; i < s->st.nw; i++) /* someone in the scenario comes here later */
        for (k = 0; s->st.w[i].def->stand >= 0 && k < n; k++)
            if (v[k].at == s->st.w[i].def->stand) {
                v[k].taken = 1;
                break;
            }
    return n;
}

/* How well it suits: < 0 not at all. */
static int stand_suits(sbx_sim *s, const stand *v, const sbx_type *t, const char *airline)
{
    const sbx_surface *p = &s->apt.s[v->at];
    int score = 10;
    if (v->taken || v->near < STAND_FT || v->room < 0.5 * t->span_ft)
        return -1; /* wing to wing with those beside it, or nearer */
    if (p->size != 0 && sbx_type_size(t) > upper(p->size))
        return -1;
    if (v->use == SBX_USE_HELICOPTER && t->engine != 'H')
        return -1;
    if (v->use == SBX_USE_MILITARY)
        score -= 8;
    if (v->use == SBX_USE_GA)
        score += t->weight == 'S' && airline[0] == '\0' ? 6 : t->weight == 'S' || t->weight == 'M' ? 0 : -20;
    if (v->use == SBX_USE_CARGO)
        score -= 5;
    if (v->use == SBX_USE_HELICOPTER)
        score += 10;
    if (v->use == SBX_USE_AIRLINE)
        score += airline[0] != '\0' ? 6 : -8;
    if (v->len > 0) {
        score += has_airline(p->airlines, airline) ? 12 : -6;
        s->work -= (long)(v->len / 8u);
    }
    return score < 0 ? -1 : score;
}

int gen_departures(sbx_sim *s, const char *args, sbx_out_fn out, void *ctx)
{
    const text_lang lang = s->cfg.lang;
    char w[3][32], text[SAY_MAX], err[400];
    size_t n = 0, i;
    const char *p = args, *mix = "";
    int count, k;
    double longest = 0.0;
    size_t ns;
    stand *v;
    names l;
    memset(&l, 0, sizeof l);
    memset(w, 0, sizeof w);
    copy_str(err, sizeof err, TL(lang, sweatbox_refused_departures_no_stand));
    while (p[0] != '\0' && n < 3u)
        p = next_word(p, w[n++], sizeof w[0]);
    if (n < 1u || n > 2u || slice_to_int(slice_cstr(w[0]), 1, GEN_MAX, &count) != 0) {
        SAY(TL(lang, sweatbox_refused_departures_count));
        return -1;
    }
    if (n == 2u) {
        mix = w[1];
        if (!mix_ok(mix)) {
            SAY(TL(lang, sweatbox_refused_departures_mix));
            return -1;
        }
    }
    for (i = 0; i < s->g.nrw; i++)
        longest = fmax(longest, s->g.rw[i].len);
    v = malloc((s->apt.ns + 1u) * sizeof *v);
    if (v == NULL) {
        SAY(TL(lang, sweatbox_load_no_memory));
        return -1;
    }
    ns = stands_now(s, v);
    if (ns == 0) {
        free(v);
        SAY(TL(lang, sweatbox_refused_departures_no_stands));
        return -1;
    }
    if (mix[0] == '\0')
        mix = longest > 6000.0 ? "jjjt" : longest > 4000.0 ? "ttp" : "p";
    for (k = 0; k < count; k++) {
        int tries, done = 0, rc = 0;
        for (tries = 0; tries < 12 && !done; tries++) {
            wish wi;
            const sbx_type *t;
            char airline[4], rules;
            int best = -1, same = 0, at = -1;
            sbx_acdef d;
            uint32_t id;
            memset(&wi, 0, sizeof wi);
            wi.engine = upper(mix[sim_random(s, (uint32_t)strlen(mix))]);
            wi.runway_ft = longest;
            wi.span_ft = tries > 6 ? 120.0 : 0.0; /* smaller ones, if there is little room */
            rules = wi.engine == 'J' || wi.engine == 'T' ? 'I' : 'V';
            airline_for(s, rules, &wi, airline);
            t = pick_type(s, &wi, airline);
            if (t == NULL)
                continue;
            s->work -= (long)(3u * ns);
            for (i = 0; i < ns; i++) {
                int q = stand_suits(s, &v[i], t, airline);
                if (q < 0 || q < best)
                    continue;
                same = q > best ? 1 : same + 1; /* one of the best, any of them */
                best = q;
                if (sim_random(s, (uint32_t)same) == 0)
                    at = v[i].at;
            }
            if (s->work < 0) {
                copy_str(err, sizeof err, TL(lang, sweatbox_refused_departures_work));
                break;
            }
            if (at < 0)
                continue;
            s->work -= (long)(3u * s->g.np); /* which way does it stand? */
            sbx_acdef_init(&d);
            plan_for(s, &d, t, rules, 1);
            file_type(s, d.type, sizeof d.type, t);
            rc = sbx_place_parking(&d, &s->apt, s->apt.s[at].name, lang, err, sizeof err);
            if (rc == 0 && new_callsign(s, airline, d.callsign) != 0) {
                copy_str(err, sizeof err, TL(lang, sweatbox_refused_no_callsign));
                rc = -1;
            }
            if (rc == 0 && (rc = gen_from_def(s, &d, lang, err, sizeof err, &id)) == 0)
                rc = too_much(s, id, lang, err, sizeof err);
            if (rc == 0) {
                char one[100];
                stand_beside(s, v, ns, sim_get(s, id));
                text_snprintf(one, sizeof one, TL(lang, sweatbox_answer_departure), d.callsign, s->apt.s[at].name);
                add_name(&l, one);
                copy_str(err, sizeof err, TL(lang, sweatbox_refused_departures_no_other_stand));
            }
            sbx_acdef_free(&d);
            done = 1;
        }
        if (!done || rc != 0)
            break;
    }
    free(v);
    if (l.n == 0) {
        SAY(err);
        return -1;
    }
    text_snprintf(text, sizeof text, TNL(lang, sweatbox_answer_departures, l.n), l.n, l.list);
    SAY(text);
    if ((int)l.n < count)
        SAY(err);
    return 0;
#undef SAY
}

/* ---- scenarios -------------------------------------------------------------------------------------- */

static double number(double v, double lo, double hi)
{
    return v >= lo ? fmin(v, hi) : lo; /* also what is not a number */
}

static void def_numbers(sbx_acdef *d)
{
    d->pos.lat = number(d->pos.lat, -90.0, 90.0);
    d->pos.lon = number(d->pos.lon, -180.0, 180.0);
    d->alt_ft = number(d->alt_ft, -2000.0, 60000.0);
    d->speed_kt = number(d->speed_kt, 0.0, 2000.0);
    d->heading = number(d->heading, 0.0, 360.0);
    d->at_nm = number(d->at_nm, 0.0, 500.0);
    d->at_bearing = number(d->at_bearing, 0.0, 360.0);
}

/* An entry of a scenario as the simulation can take it: what it holds can be
 * saved, and loaded again. */
static void def_tidy(sbx_acdef *d)
{
    size_t i, k;
#define TIDY(field) copy_text((field), sizeof(field), (field))
    TIDY(d->callsign);
    TIDY(d->type);
    TIDY(d->dep);
    TIDY(d->arr);
    TIDY(d->route);
    TIDY(d->remarks);
    TIDY(d->at_name);
    TIDY(d->note);
#undef TIDY
    if (d->engine == '\0' || strchr("PTJH", d->engine) == NULL)
        d->engine = d->engine == '\0' || strchr("PTJH", upper(d->engine)) == NULL ? 'P' : upper(d->engine);
    d->rules = d->rules == '\0' || strchr("VIDS", upper(d->rules)) == NULL ? 'V' : upper(d->rules);
    d->mode = upper(d->mode) == 'S' ? 'S' : 'N';
    d->cruise_ft = d->cruise_ft < 0 ? 0 : d->cruise_ft > SBX_CRUISE_MAX ? SBX_CRUISE_MAX : d->cruise_ft;
    if (d->squawk < 0 || d->squawk > 7777 || d->squawk % 10 > 7 || d->squawk / 10 % 10 > 7 || d->squawk / 100 % 10 > 7)
        d->squawk = 1200;
    if (d->delay_s < 0)
        d->delay_s = 0;
    if (d->at < SBX_AT_POSITION || d->at > SBX_AT_FIX)
        d->at = SBX_AT_POSITION;
    d->have_alt = d->have_alt != 0;
    d->have_speed = d->have_speed != 0;
    d->have_heading = d->have_heading != 0;
    d->resolved = d->resolved != 0;
    def_numbers(d);
    for (i = k = 0; i < d->ncmd; i++) {
        size_t n = strlen(d->cmd[i]);
        copy_text(d->cmd[i], n + 1u, d->cmd[i]);
        if (n == 0 || n > SBX_LINE_MAX)
            free(d->cmd[i]);
        else
            d->cmd[k++] = d->cmd[i];
    }
    for (i = k; i < d->ncmd; i++)
        d->cmd[i] = NULL;
    d->ncmd = k;
    for (i = 0; d->extra != NULL && d->extra[i] != '\0'; i++)
        if (((unsigned char)d->extra[i] < 0x20u && strchr("\r\n\t", d->extra[i]) == NULL) || d->extra[i] == 0x7f)
            d->extra[i] = ' ';
}

/* Works out where entry i is. 0, or -1 and there is an issue about it. */
static int resolve(const sbx_sim *s, sbx_acdef *d, int line, int i, sbx_issues *issues)
{
    sbx_air one;
    sbx_air_entry e;
    size_t k = issues->n;
    sbx_air_init(&one);
    memset(&e, 0, sizeof e);
    e.is_ac = 1;
    e.line = line;
    e.ac = *d;
    one.e = &e;
    one.n = 1;
    sbx_air_resolve(&one, &s->apt, issues);
    *d = e.ac;
    for (; k < issues->n; k++)
        issues->v[k].surface = i;
    def_numbers(d);
    return d->resolved ? 0 : -1;
}

int gen_next(sbx_sim *s)
{
    size_t i;
    for (i = 0; i < s->st.nw; i++) {
        waiting w = s->st.w[i];
        char err[400];
        uint32_t id = 0;
        const sbx_acdef *d = &w.def->d;
        sbx_acdef here;
        if (w.at_ms > s->st.ms)
            continue;
        s->about = d->callsign;
        s->looks = NAV_WORK_MAX;
        if (!d->resolved) {
            sbx_issues is;
            int rc;
            sbx_issues_init(&is);
            is.lang = s->cfg.lang;
            here = *d;
            rc = resolve(s, &here, 0, 0, &is);
            if (rc != 0) {
                memmove(&s->st.w[i], &s->st.w[i + 1u], (s->st.nw - i - 1u) * sizeof *s->st.w);
                s->st.nw--;
                sim_say(s, SBX_SAY_NOTICE, NULL, "%s", is.n > 0 ? is.v[0].text : d->callsign);
                sbx_issues_free(&is);
                waitdef_drop(w.def);
                return 1;
            }
            sbx_issues_free(&is);
            d = &here;
        }
        if (d->at == SBX_AT_PARKING || d->speed_kt < 1.0) {
            const ac *o = stands_on(s, sbx_to_xy(&s->g.pl, d->pos), -1);
            if (o != NULL && w.def->d.delay_s > 0) { /* later, then */
                s->st.w[i].at_ms = s->st.ms + 10000u;
                if (!w.told)
                    sim_say(s, SBX_SAY_NOTICE, NULL, TL(s->cfg.lang, sweatbox_notice_place_taken), d->callsign, o->pub.callsign);
                s->st.w[i].told = 1;
                continue;
            }
        }
        memmove(&s->st.w[i], &s->st.w[i + 1u], (s->st.nw - i - 1u) * sizeof *s->st.w);
        s->st.nw--;
        if (gen_from_def(s, d, s->cfg.lang, err, sizeof err, &id) != 0) {
            sim_say(s, SBX_SAY_NOTICE, NULL, "%s", err);
        } else {
            if (w.def->d.delay_s > 0)
                sim_say(s, SBX_SAY_NOTICE, sim_get(s, id), "%s", TL(s->cfg.lang, sweatbox_notice_joined));
            if (err[0] != '\0')
                sim_say(s, SBX_SAY_NOTICE, sim_get(s, id), "%s", err);
        }
        waitdef_drop(w.def);
        return 1;
    }
    return 0;
}

/* What an entry costs grows with the airport: that many can be there at once,
 * the others come as work for the step. */
#define ENTRIES_WORK 250000u

int sbx_sim_add_scenario(sbx_sim *s, const sbx_air *air, sbx_issues *issues)
{
    const text_lang lang = sbxt_lang(issues);
    size_t i, work = 0, text = 0;
    long looked = 0;
    int added = 0;
    if (!s->have_apt) {
        sbx_issue_add(issues, SBX_ERROR, 0, -1, -1, "%s", TL(lang, sweatbox_refused_no_airport));
        return 0;
    }
    s->st.paused = 1;
    for (i = 0; i < air->ntop; i++)
        if (fms_set_top(s, s->apt.icao, air->top[i].sid, air->top[i].ft) != 0) {
            sbx_issue_add(issues, SBX_ERROR, 0, -1, -1, TL(lang, sweatbox_file_scenario_tops_many), SBX_TOPS_MAX);
            break;
        }
    for (i = 0; i < s->st.nw; i++)
        text += waitdef_text(s->st.w[i].def);
    for (i = 0; i < air->n; i++) {
        const sbx_air_entry *e = &air->e[i];
        waitdef *q;
        char err[400];
        uint32_t id;
        if (!e->is_ac)
            continue;
        q = calloc(1, sizeof *q);
        if (q == NULL || sbx_acdef_copy(&q->d, &e->ac) != 0) {
            free(q);
            sbx_issue_add(issues, SBX_ERROR, e->line, (int)i, -1, "%s", TL(lang, sweatbox_load_no_memory));
            break;
        }
        q->by.refs = 1;
        def_tidy(&q->d);
        work += 1000u + s->g.np + s->apt.ns;
        if (work > ENTRIES_WORK || looked > NAV_WORK_MAX) {
            if (q->d.at == SBX_AT_POSITION && q->d.resolved) { /* what is given stays */
                q->d.have_alt = !sbx_acdef_unsaid(&q->d, SBX_AC_UNSAID_ALT);
                q->d.have_speed = !sbx_acdef_unsaid(&q->d, SBX_AC_UNSAID_SPEED);
            }
            q->d.resolved = 0;
        } else if (resolve(s, &q->d, e->line, (int)i, issues) != 0) {
            waitdef_drop(q);
            continue;
        }
        if (q->d.delay_s > 0 || !q->d.resolved) {
            text += waitdef_text(q);
            if (text > WAIT_TEXT_MAX) {
                waitdef_drop(q);
                sbx_issue_add(issues, SBX_ERROR, e->line, (int)i, -1, "%s", TL(lang, sweatbox_scenario_too_many_commands));
                break;
            }
            if (sim_wait_for(s, q, s->st.ms + (uint32_t)(q->d.delay_s < 1000000 ? q->d.delay_s : 1000000) * 1000u) != 0) {
                sbx_issue_add(issues, SBX_ERROR, e->line, (int)i, -1, "%s", TL(lang, sweatbox_scenario_too_many_waiting));
                break;
            }
            added++;
            continue;
        }
        s->looks = NAV_WORK_MAX;
        if (gen_from_def(s, &q->d, lang, err, sizeof err, &id) != 0) {
            sbx_issue_add(issues, SBX_ERROR, e->line, (int)i, -1, "%s", err);
        } else {
            if (err[0] != '\0')
                sbx_issue_add(issues, SBX_WARN, e->line, (int)i, -1, "%s", err);
            added++;
        }
        looked += NAV_WORK_MAX - s->looks;
        waitdef_drop(q);
    }
    sim_waits(s);
    return added;
}

int sbx_sim_to_scenario(const sbx_sim *s, sbx_air *out)
{
    size_t i, k;
    sbx_acdef d;
    sbx_air_init(out);
    copy_str(out->airport, sizeof out->airport, s->have_apt ? s->apt.icao : "");
    copy_str(out->title, sizeof out->title, s->have_apt ? s->apt.icao : "");
    for (i = 0; i < s->st.ntop; i++)
        if (strcmp(s->st.top[i].apt, out->airport) == 0)
            (void)sbx_air_set_top(out, s->st.top[i].sid, s->st.top[i].ft);
    for (i = 0; i < s->st.n; i++) {
        const ac *c = &s->st.a[i];
        int rc;
        sbx_acdef_init(&d);
        copy_str(d.callsign, sizeof d.callsign, c->pub.callsign);
        copy_str(d.type, sizeof d.type, c->pub.type);
        d.engine = c->pub.engine;
        d.rules = c->pub.rules;
        copy_str(d.dep, sizeof d.dep, c->pub.dep);
        copy_str(d.arr, sizeof d.arr, c->pub.arr);
        d.cruise_ft = c->pub.cruise_ft;
        copy_str(d.route, sizeof d.route, c->pub.route);
        copy_str(d.remarks, sizeof d.remarks, c->pub.remarks);
        d.squawk = c->pub.squawk;
        d.mode = c->pub.xpdr == SBX_XPDR_STANDBY ? 'S' : 'N';
        d.pos = c->pub.pos;
        d.alt_ft = floor(c->pub.alt_ft + 0.5);
        d.speed_kt = floor(c->pub.gs_kt + 0.5);
        d.heading = floor(to_mag(s, c->pub.hdg) + 0.5);
        if (d.heading < 1.0 || d.heading > 360.0)
            d.heading = 360.0;
        d.have_alt = d.have_speed = d.resolved = 1;
        if (c->pub.on_ground && c->at_park >= 0) {
            d.at = SBX_AT_PARKING;
            copy_str(d.at_name, sizeof d.at_name, s->apt.s[c->at_park].name);
        }
        for (k = 0; k < s->st.nl; k++) /* first commands that it did not get yet */
            if (s->st.l[k].first && s->st.l[k].id == c->pub.id)
                (void)sbx_acdef_add_cmd(&d, s->st.l[k].line->text);
        rc = sbx_air_insert(out, out->n, &d);
        sbx_acdef_free(&d);
        if (rc != 0)
            goto fail;
    }
    for (i = 0; i < s->st.nw; i++) {
        int rc;
        if (sbx_acdef_copy(&d, &s->st.w[i].def->d) != 0)
            goto fail;
        d.delay_s = s->st.w[i].at_ms > s->st.ms ? (int)((s->st.w[i].at_ms - s->st.ms + 999u) / 1000u) : d.delay_s > 0;
        rc = sbx_air_insert(out, out->n, &d);
        sbx_acdef_free(&d);
        if (rc != 0)
            goto fail;
    }
    return 0;
fail:
    sbx_air_free(out);
    sbx_air_init(out);
    return -1;
}

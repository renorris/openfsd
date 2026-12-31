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
            copy_upper(reg, sizeof reg, s->f->apt.registration[0] != '\0' ? s->f->apt.registration : "N");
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
    const char *list = w->engine == 'J' ? s->f->apt.jets : s->f->apt.turboprops, *p;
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
        if (c->dead || !c->pub.on_ground || c->slot != s->at)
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
    return has_route(s, c) && (fms_route_says(s, c->pub.route) || sbxt_icmp(c->pub.arr, s->f->apt.icao) != 0);
}

void plan_on_ground(sbx_sim *s, ac *c)
{
    fms_answer a;
    if (!c->pub.on_ground || c->plan != NULL || !has_route(s, c) || sbxt_icmp(c->pub.dep, s->f->apt.icao) != 0)
        return;
    a.err[0] = a.note[0] = a.joins[0] = '\0';
    (void)fms_route(s, c, c->pub.route, c->pub.dep, c->pub.arr, &a);
}

#define ROOM_NM 5.0        /* miles behind another one on the same way, when nobody has said how many */

/* Aircraft that begin on their route: how far apart, and where the last one is. */
typedef struct {
    double gap;              /* miles to the one in front, whatever its altitude; 0: one alone */
    double next;             /* the next one begins there: miles along the way */
    int have_next;
    double x;                /* the last one does, */
    double back;             /* so much further back than it was to, because of */
    char who[SBX_CALLSIGN_MAX + 1];
    char rw[4];              /* the runway it is to land on, "": as it is */
    int only;                /* a place that is not on the route is no place */
} trail;

/* On its route, as if it had flown there. 0; -1: refused; 1: the place has a name that is not on the route. */
static int put_on_route(sbx_sim *s, ac *c, const sbx_acdef *d, double alt, trail *t, fms_answer *a)
{
    text_lang l = s->cfg.lang;
    fms_line *o = fms_line_of(s, c);
    const ac *who = NULL;
    const char *p;
    char fix[12];
    double x = t->next, kt, ft, y, back = 0.0;
    fms_spot w;
    int rc = 0, i;
    if (o == NULL)
        return fms_refuse(s, a, "%s", TL(l, sweatbox_fms_no_place));
    memset(&w, 0, sizeof w);
    if (d->at == SBX_AT_ROUTE) {
        w.kind = FSPOT_SHARE;
        w.share = d->at_nm / 100.0;
    } else if (d->at_name[0] != '\0') {
        w.kind = FSPOT_NAME;
        w.nm = -d->at_nm;
        copy_upper(w.name, sizeof w.name, d->at_name);
    }
    if (!t->have_next)
        rc = fms_spot_at(s, c, o, &w, &x, a);
    for (p = c->pub.route; rc == 0 && (p = fms_route_level(p, fix, &kt, &ft)) != NULL;)
        if (fix[0] != '\0' && ft > 0.0 && fms_line_has(o, c, fix, &y) && y <= x + 0.5) /* the level that it has filed from there on */
            c->pub.cruise_ft = (int)ft;
    t->back = 0.0;
    t->who[0] = '\0';
    for (i = 0; rc == 0; i++) {
        if (x - back < fms_line_least(o) - 0.05 || i > 60) {
            rc = who != NULL ? fms_refuse(s, a, TL(l, sweatbox_fms_no_room), who->pub.callsign) : fms_refuse(s, a, "%s", TL(l, sweatbox_fms_no_more_room));
            break;
        }
        x -= back;
        t->back += back;
        if ((rc = fms_begin(s, c, o, x, alt, a)) != 0 || (back = fms_room(s, c, o, x, t->gap > 0.0 ? t->gap : ROOM_NM, t->gap > 0.0, &who)) <= 0.0)
            break;
        copy_str(t->who, sizeof t->who, who->pub.callsign);
    }
    fms_line_free(o);
    if (rc == 0) {
        t->x = x;
        t->next = x - t->gap;
        t->have_next = 1;
    }
    return rc;
}

/* Somebody is as good as there already: that one, or NULL. */
static const ac *taken_by(const sbx_sim *s, const ac *c)
{
    size_t i;
    for (i = 0; i < s->st.n; i++) {
        const ac *q = &s->st.a[i];
        if (q != c && !q->dead && !q->pub.on_ground && fabs(q->pub.alt_ft - c->pub.alt_ft) < FMS_ROOM_FT &&
            sbx_dist_nm(q->pub.pos, c->pub.pos) < FMS_ROOM_NM)
            return q;
    }
    return NULL;
}

/* At a fix, or so many miles before or after it on the way along its route, or at a share of that way; without a route towards the
 * airport. t NULL: beginning with an arrival, it keeps its altitude. */
static int put_at_fix(sbx_sim *s, ac *c, const sbx_acdef *d, trail *t, text_lang lang, char *err, size_t cap)
{
    double field = sim_field(s), alt = d->have_alt ? fmax(d->alt_ft, field + 500.0) : -1.0, h, far, up, kt;
    fms_answer a;
    sbx_nav_pt q;
    sbx_pt at;
    uint32_t i;
    int found, has = has_way(s, c) || (t != NULL && has_route(s, c) && c->pub.dep[0] != '\0'), rc = 1, tries; /* from one airport to another is a route */
    if (s->nav == NULL) {
        text_snprintf(err, cap, TL(lang, sweatbox_notice_fix_no_data), c->pub.callsign, d->at_name);
        return -1;
    }
    found = d->at == SBX_AT_FIX && d->at_name[0] != '\0' && fnav_place(s, d->at_name, s->f->g.pl.o, s->f->apt.icao, &q, &i) == 0;
    if (!found) {
        if (!has || t == NULL) {
            if (d->at == SBX_AT_FIX)
                text_snprintf(err, cap, TL(lang, sweatbox_notice_no_fix), c->pub.callsign, d->at_name);
            else
                text_snprintf(err, cap, TL(lang, sweatbox_notice_no_route), c->pub.callsign);
            return -1;
        }
        memset(&q, 0, sizeof q);
        q.pos = s->f->g.pl.o;
    }
    far = sbx_dist_nm(q.pos, s->f->g.pl.o);
    h = far > 0.3 ? sbx_bearing(q.pos, s->f->g.pl.o) : 0.0;
    at = found && (d->at_nm < 0.0 || d->at_nm > 0.0) ? sbx_offset(q.pos, h + 180.0, d->at_nm) : q.pos;
    up = clampd(floor((field + 3000.0 + far * 240.0) / 1000.0) * 1000.0, field + 1500.0, 35000.0);
    if (c->pub.cruise_ft > 0)
        up = fmax(fmin(up, c->pub.cruise_ft), field + 1500.0);
    up = alt >= 0.0 ? alt : up;
    kt = clampd(d->have_speed ? d->speed_kt : c->t->cruise_kt, fmax(c->t->min_kt, 1.0), air_shown_at(c, sbx_type_max_kt(c->t, up), up));
    ac_place(s, c, at, up, h, kt);
    c->hold_alt = up;
    c->pub.st = SBX_ST_FLYING;
    fly_heading(c, h, 0);
    a.err[0] = a.note[0] = a.joins[0] = '\0';
    if (has && fms_route(s, c, c->pub.route, c->pub.dep, c->pub.arr, &a) == 0) {
        if (t != NULL && t->rw[0] != '\0' && fms_runway(s, c, t->rw, &a) != 0) {
            copy_str(err, cap, a.err);
            return -1;
        }
        if (a.note[0] != '\0')
            copy_str(err, cap, a.note);
        if (t != NULL) {
            rc = put_on_route(s, c, d, alt, t, &a);
            if (rc < 0 || (rc != 0 && (!found || t->only))) {
                copy_str(err, cap, a.err);
                return -1;
            }
        } else if (fms_put(s, c, d->at_name, alt, &a) == 0 && d->at_nm > 0.0) { /* before it, on the way to it */
            h = air_way(c);
            kt = air_ias(c);
            ac_place(s, c, sbx_offset(q.pos, h + 180.0, d->at_nm), c->pub.alt_ft, h, kt);
            (void)fms_direct(s, c, d->at_name, -1.0, &a);
        }
    } else if (!found) {
        copy_str(err, cap, a.err);
        return -1;
    } else if (d->at_nm > 0.0)
        (void)fms_direct(s, c, d->at_name, -1.0, &a);
    for (tries = 0; rc != 0 && tries < 40; tries++) { /* not beside another one, but behind it */
        const ac *o = taken_by(s, c);
        if (o == NULL)
            break;
        h = air_way(c);
        kt = air_ias(c);
        ac_place(s, c, sbx_offset(c->pub.pos, h + 180.0, ROOM_NM), c->pub.alt_ft, h, kt);
        if (d->at_nm >= 0.0)
            (void)fms_direct(s, c, d->at_name, -1.0, &a);
        if (t != NULL) {
            t->back += ROOM_NM;
            copy_str(t->who, sizeof t->who, o->pub.callsign);
        }
    }
    if (d->have_speed)
        air_speed(c, clampd(d->speed_kt, fmax(c->t->min_kt, 1.0), air_shown(c, sbx_type_max_kt(c->t, c->pub.alt_ft))));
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

/* The route as it is filed: what is between the airports. Those have members of their own, and stand in it when somebody writes them there. */
static void put_filed(ac *c, const char *route)
{
    size_t a = strspn(route, " "), n = strlen(route), w = strcspn(route + a, " "), k;
    while (n > a && route[n - 1u] == ' ')
        n--;
    if (w < n - a && w == strlen(c->pub.dep) && sbxt_ieq(slice_make(route + a, w), c->pub.dep))
        a += w + strspn(route + a + w, " ");
    if (a > 0 && sbxt_ieq(slice_make(route + a, n - a), c->pub.arr)) { /* only the two airports */
        copy_str(c->pub.route, sizeof c->pub.route, "DCT");
        return;
    }
    for (k = n; k > a && route[k - 1u] != ' '; k--) {}
    if (k > a && sbxt_ieq(slice_make(route + k, n - k), c->pub.arr))
        for (n = k; n > a && route[n - 1u] == ' '; n--) {}
    n = n - a < sizeof c->pub.route ? n - a : sizeof c->pub.route - 1u;
    memcpy(c->pub.route, route + a, n);
    c->pub.route[n] = '\0';
}

/* t: for one that begins on its route; NULL: one that `add` puts on an arrival, or at a fix. */
static int def_in(sbx_sim *s, const sbx_acdef *d, trail *t, text_lang lang, char *err, size_t cap, uint32_t *id)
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
    put_filed(c, d->route);
    copy_str(c->pub.remarks, sizeof c->pub.remarks, d->remarks);
    c->pub.squawk = d->squawk;
    c->pub.xpdr = upper(d->mode) == 'S' ? SBX_XPDR_STANDBY : SBX_XPDR_NORMAL;
    if (!(kt >= 0.0))
        kt = 0.0;
    if (d->at == SBX_AT_FIX || d->at == SBX_AT_ROUTE) {
        if (put_at_fix(s, c, d, t, lang, err, cap) != 0) {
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
            if (s->f->apt.s[c->at_park].have_heading)
                c->pub.hdg = c->pub.track = sbx_norm360(s->f->apt.s[c->at_park].heading);
        } else {
            int on = sim_surface_at(s, c->p, 60.0, SBX_RUNWAY), end;
            for (end = 0; on >= 0 && end < 2; end++)
                if (rw_view(&s->f->g, on, end, &rv) == 0 && fabs(sbx_angle(c->pub.hdg, rv.course)) < 20.0 &&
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
        kt = clampd(kt, fmax(c->t->min_kt, 1.0), air_shown_at(c, sbx_type_max_kt(c->t, alt), alt));
        ac_place(s, c, d->pos, alt, hdg, kt);
        air_faces(c, hdg);
        c->hold_alt = alt;
        c->pub.st = SBX_ST_FLYING;
        fly_heading(c, hdg, 0);
        if (d->at != SBX_AT_FINAL && has_way(s, c)) { /* it follows its flight plan, as far as the data knows that */
            fms_answer a;
            a.err[0] = a.note[0] = a.joins[0] = '\0';
            if (fms_file(s, c, c->pub.route, c->pub.dep, c->pub.arr, &a) >= 0 && err[0] == '\0')
                copy_str(err, cap, a.note);
        }
        if (d->at == SBX_AT_FINAL && rw_find(&s->f->g, d->at_name, &rv) == 0) {
            /* exactly on the glide path, if it is near it */
            double dtg = rv.thr - rw_u(&rv, c->p), h = glide_ft(dtg, aim_ft(&rv, c->t));
            air_begin(s, c, rv.course, d->have_speed ? kt : clampd(final_speed(c, dtg / NM_FT), fmax(c->t->min_kt, 1.0), air_shown_at(c, sbx_type_max_kt(c->t, alt), alt)));
            if (fabs(field + h - alt) < 150.0) {
                c->pub.alt_ft = field + h;
                c->pub.vs_fpm = fmax(-ac_fps(c) * 60.0 * tan(3.0 * RAD), -c->t->descend_fpm);
            }
            pattern_final_from(s, c, &rv);
        }
    }
    fms_destination(c);
    if (air_ias(c) > law_most(s, c))
        air_speed(c, law_most(s, c));
    ac_refresh(s, c);
    if (s->looks < 0 && s->depth == 0) /* of a scenario: it comes all the same */
        text_snprintf(err, cap, TL(lang, sweatbox_notice_route_too_much), cs);
    for (i = 0; i < d->ncmd; i++) /* they can take long: as work of their own */
        if (sim_later(s, *id, s->st.ms, d->cmd[i], 1) != 0 && err[0] == '\0')
            text_snprintf(err, cap, TL(lang, sweatbox_notice_no_memory), cs);
    return 0;
}

int gen_from_def(sbx_sim *s, const sbx_acdef *d, text_lang lang, char *err, size_t cap, uint32_t *id)
{
    trail t;
    int rc;
    memset(&t, 0, sizeof t);
    rc = def_in(s, d, &t, lang, err, cap, id);
    if (rc == 0 && t.back > 0.0 && err[0] == '\0')
        text_snprintf(err, cap, TL(lang, sweatbox_notice_moved_back), sim_get(s, *id)->pub.callsign, t.back, t.who);
    return rc;
}

/* One of the airport's departures and where it leads, as a route: "LUMI1A LUMIX". 0: there is none. */
static int some_departure(sbx_sim *s, char *route, size_t cap)
{
    const sbx_nav_route *r;
    size_t i, k = s->nav != NULL ? sbx_nav_routes_from(s->nav, s->f->apt.icao, SBX_NP_SID, "", &r) : 0;
    const sbx_nav_route *one = NULL, *tr = NULL;
    uint32_t n = 0;
    if (nav_spend(s, 3u * k))
        return 0;
    for (i = 0; i < k; i++)
        if ((i == 0 || strcmp(r[i - 1u].id, r[i].id) != 0) && sim_random(s, ++n) == 0)
            one = &r[i];
    if (one == NULL)
        return 0;
    k = sbx_nav_procedure(s->nav, s->f->apt.icao, SBX_NP_SID, one->id, &r);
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
    copy_str(leaving ? d->dep : d->arr, sizeof d->dep, s->f->apt.icao);
    if (rules == 'V') {
        copy_str(d->dep, sizeof d->dep, s->f->apt.icao);
        copy_str(d->arr, sizeof d->arr, s->f->apt.icao);
    }
    d->cruise_ft = t->engine == 'J' ? 34000 : t->engine == 'T' ? 16000 : rules == 'I' ? 6000 : t->engine == 'H' ? 1500 : 3500;
}

/* The type as it is filed: "H/B763/L" in the United States. */
static void file_type(const sbx_sim *s, char *out, size_t cap, const sbx_type *t)
{
    if (upper(s->f->apt.icao[0]) != 'K' && upper(s->f->apt.icao[0]) != 'P') {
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
    if ((id = froute_find(s, s->f->apt.icao, SBX_NP_STAR, one)) != NULL)
        trans = two;
    else if (two[0] != '\0' && (id = froute_find(s, s->f->apt.icao, SBX_NP_STAR, two)) != NULL)
        trans = one;
    if (id == NULL) {
        if (dot != NULL || fnav_place(s, one, s->f->g.pl.o, s->f->apt.icao, &q, &at) != 0 || strlen(one) >= sizeof o->fix)
            return -1;
        copy_str(o->fix, sizeof o->fix, one);
        return 0;
    }
    k = sbx_nav_procedure(s->nav, s->f->apt.icao, SBX_NP_STAR, id, &r);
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

/* "rte" and what is behind it: cut off, the route of the new aircraft. NULL: there is no "rte". */
static const char *route_behind(const char *args, char *front, size_t cap)
{
    const char *p = args;
    char w[32];
    copy_str(front, cap, args);
    while (*p != '\0') {
        const char *at = p;
        p = next_word(p, w, sizeof w);
        if ((sbxt_icmp(w, "rte") == 0 || sbxt_icmp(w, "route") == 0)) {
            if ((size_t)(at - args) < cap)
                front[at - args] = '\0';
            return p;
        }
    }
    return NULL;
}

static int mix_ok(const char *mix)
{
    size_t i;
    for (i = 0; mix[i] != '\0'; i++)
        if (strchr("JTPH", upper(mix[i])) == NULL)
            return 0;
    return 1;
}

/* ---- on a route ---------------------------------------------------------------------------------- */

#define GEN_MAX_NAMES 50u

/* What stands in front of "rte" in `add` and `arrivals`. */
typedef struct {
    char rules, weight, engine; /* 0: not said */
    char place[SBX_NAME_MAX + 9]; /* "LUMIX-20", "" */
    int count;               /* arrivals; `add`: 1 */
    double gap;
    double alt, kt;          /* < 0: not said */
    char type[SBX_TYPE_MAX + 1];
    char rw[4];
    int via;
    char mix[32];
    char names[SBX_LINE_MAX + 1]; /* behind "as": "EIN123/A320,RYR4" */
} asked;

/* "250kt" */
static int speed_word(const char *w, double *kt)
{
    char z[8];
    size_t n = strcspn(w, "kK");
    if (n == 0 || n >= sizeof z || sbxt_icmp(w + n, "kt") != 0)
        return 0;
    copy_str(z, n + 1u, w);
    return word_num(z, 40.0, 700.0, kt) == 0;
}

/* i of "EIN123/A320,RYR4": 1, or 0: there are no more. */
static int name_at(const char *list, int i, char cs[SBX_CALLSIGN_MAX + 2], char type[SBX_TYPE_MAX + 1])
{
    size_t n, k;
    for (; i > 0 && list[0] != '\0'; i--) {
        list += strcspn(list, ",");
        list += list[0] == ',';
    }
    n = strcspn(list, ",");
    k = strcspn(list, ",/");
    if (n == 0)
        return 0;
    copy_upper(cs, k < SBX_CALLSIGN_MAX + 1u ? k + 1u : SBX_CALLSIGN_MAX + 2u, list);
    type[0] = '\0';
    if (k < n)
        copy_upper(type, n - k - 1u < SBX_TYPE_MAX ? n - k : SBX_TYPE_MAX + 1u, list + k + 1u);
    return 1;
}

static int one_of(const char *w, const char *letters) { return w[0] != '\0' && w[1] == '\0' && strchr(letters, upper(w[0])) != NULL; }

/* 0, or -1 with the reason. */
static int read_asked(sbx_sim *s, const char *args, int stream, asked *o, char *err, size_t cap)
{
    const text_lang lang = s->cfg.lang;
    char w[SBX_LINE_MAX + 1], w2[4][32];
    const char *p = args, *q;
    int k, counted = 0, spaced = 0;
    memset(o, 0, sizeof *o);
    o->alt = o->kt = -1.0;
    o->count = 1;
    for (k = 0, q = args; k < 3; k++)
        q = next_word(q, w2[k], sizeof w2[0]);
    if (!stream && one_of(w2[0], "VI") && one_of(w2[1], "SMLH") && one_of(w2[2], "PTJH")) {
        o->rules = upper(w2[0][0]);
        o->weight = upper(w2[1][0]);
        o->engine = upper(w2[2][0]);
        p = q;
        if (!sbx_type_combination(o->weight, o->engine))
            return add_no(s, err, cap, TR(sweatbox_refused_add_combination));
    }
    for (p = next_word(p, w, sizeof w); w[0] != '\0'; p = next_word(p, w, sizeof w)) {
        double v;
        sbx_runway r;
        fms_spot at;
        if (sbxt_icmp(w, "via") == 0)
            o->via = 1;
        else if (sbxt_icmp(w, "as") == 0) {
            p = next_word(p, o->names, sizeof o->names);
            if (o->names[0] == '\0')
                return add_no(s, err, cap, TR(sweatbox_refused_route_as));
        } else if (stream && !counted && slice_to_int(slice_cstr(w), 1, GEN_MAX, &k) == 0) {
            o->count = k;
            counted = 1;
        } else if (stream && counted && !spaced && word_num(w, 2.0, 50.0, &v) == 0) {
            o->gap = v;
            spaced = 1;
        } else if (stream && counted && !spaced && w[0] >= '0' && w[0] <= '9' && slice_to_int(slice_cstr(w), 0, 99, &k) == 0)
            return add_no(s, err, cap, TR(sweatbox_refused_route_gap));
        else if (o->place[0] == '\0' && strpbrk(w, "-+%") != NULL && strlen(w) < sizeof o->place && fms_spot_read(w, &at) == 0)
            copy_upper(o->place, sizeof o->place, w);
        else if (o->alt < 0.0 && level_word(w, &v))
            o->alt = v;
        else if (o->kt < 0.0 && speed_word(w, &v))
            o->kt = v;
        else if (o->type[0] == '\0' && strlen(w) <= SBX_TYPE_MAX && sbx_type_find(w) != NULL)
            copy_upper(o->type, sizeof o->type, w);
        else if (stream && counted && o->mix[0] == '\0' && strlen(w) < sizeof o->mix && mix_ok(w))
            copy_str(o->mix, sizeof o->mix, w);
        else if (o->rw[0] == '\0' && (o->place[0] != '\0' || counted) && sbx_apt_runway(&s->f->apt, w, &r) == 0)
            fms_rwy(o->rw, w);
        else if (o->place[0] == '\0' && !counted && strlen(w) < sizeof o->place)
            copy_upper(o->place, sizeof o->place, w);
        else if (!stream && o->type[0] == '\0' && strlen(w) <= SBX_TYPE_MAX && o->engine != 0) /* one that nobody knows */
            copy_upper(o->type, sizeof o->type, w);
        else {
            text_snprintf(err, cap, stream ? TL(lang, sweatbox_refused_route_arrivals) : TL(lang, sweatbox_refused_route_add), w);
            return -1;
        }
    }
    if (stream && !counted)
        return add_no(s, err, cap, TR(sweatbox_refused_route_count));
    if (stream && !spaced)
        o->gap = ROOM_NM;
    if (o->alt >= 0.0 && o->alt < sim_field(s) + 200.0) {
        text_snprintf(err, cap, TL(lang, sweatbox_refused_add_low), o->alt, ceil(sim_field(s) + 200.0));
        return -1;
    }
    return 0;
}

/* Who flies such a route: by its level and speed. */
static char engine_for(double ft, double kt)
{
    if (kt > 0.0)
        return kt > 320.0 ? 'J' : kt > 190.0 ? 'T' : 'P';
    return ft <= 0.0 || ft >= 20000.0 ? 'J' : ft >= 10000.0 ? 'T' : 'P';
}

/* The next one on that route. t: where it begins, and where it did. 0, or -1: err. */
static int one_on_route(sbx_sim *s, const asked *w, const char *route, int k, trail *t, double longest, char *err, size_t cap, uint32_t *id)
{
    const text_lang lang = s->cfg.lang;
    char airline[4], fix[12], to[5], cs[SBX_CALLSIGN_MAX + 2] = "", type[SBX_TYPE_MAX + 1] = "";
    const sbx_type *y = NULL;
    double kt = -1.0, ft = -1.0;
    fms_spot at;
    sbx_acdef d;
    wish wi;
    int rc = -1;
    err[0] = '\0';
    memset(&at, 0, sizeof at);
    if (w->place[0] != '\0') {
        from_where from;
        if (strchr(w->place, '.') != NULL && w->place[strcspn(w->place, "+-%")] == '\0' && where_from(s, w->place, &from) == 0) { /* "LUMI2R.LUMIX" */
            at.kind = FSPOT_NAME;
            copy_str(at.name, sizeof at.name, from.fix);
        } else if (fms_spot_read(w->place, &at) != 0) {
            text_snprintf(err, cap, TL(lang, sweatbox_fms_not_on_route), w->place);
            return -1;
        }
    }
    if (fms_route_level(route, fix, &kt, &ft) == NULL) /* the first one is what it has filed, wherever that stands; put_on_route has those behind it */
        kt = ft = -1.0;
    if (!name_at(w->names, k, cs, type))
        cs[0] = '\0';
    if (type[0] == '\0')
        copy_str(type, sizeof type, w->type);
    memset(&wi, 0, sizeof wi);
    wi.engine = w->engine != 0 ? w->engine : w->mix[0] != '\0' ? upper(w->mix[sim_random(s, (uint32_t)strlen(w->mix))]) : engine_for(ft, kt);
    wi.weight = w->weight;
    if (type[0] != '\0')
        wi.type = y = sbx_type_like(type, wi.engine, wi.weight);
    if (y != NULL)
        wi.engine = y->engine;
    if (w->engine == 0 && fms_route_to(s, s->f->g.pl.o, route, to) && sbxt_ieq(slice_cstr(to), s->f->apt.icao))
        wi.runway_ft = longest; /* it can land there */
    airline_for(s, 'I', &wi, airline);
    if (y == NULL && (y = pick_type(s, &wi, airline)) == NULL)
        return add_no(s, err, cap, TR(sweatbox_refused_arrivals_no_type));
    sbx_acdef_init(&d);
    plan_for(s, &d, y, 'I', 0);
    if (type[0] != '\0')
        copy_str(d.type, sizeof d.type, type);
    else
        file_type(s, d.type, sizeof d.type, y);
    copy_upper(d.route, sizeof d.route, route);
    if (fms_route_to(s, s->f->g.pl.o, route, to))
        copy_str(d.arr, sizeof d.arr, to);
    else if (fms_route_from(s, s->f->g.pl.o, route, to) && sbxt_ieq(slice_cstr(to), s->f->apt.icao))
        d.arr[0] = '\0'; /* away from here, to no airport that it says */
    if (fms_route_from(s, s->f->g.pl.o, route, to))
        copy_str(d.dep, sizeof d.dep, to);
    if (ft > 0.0)
        d.cruise_ft = (int)ft;
    if (w->alt > (double)d.cruise_ft) /* it is up there, so that is what it has filed */
        d.cruise_ft = (int)w->alt;
    rc = at.kind == FSPOT_SHARE ? sbx_place_route(&d, &s->f->apt, at.share * 100.0, w->alt, lang, err, cap)
                                : sbx_place_fix(&d, &s->f->apt, at.name, -at.nm, w->alt, lang, err, cap);
    if (w->kt > 0.0) {
        d.have_speed = 1;
        d.speed_kt = w->kt;
    }
    if (rc == 0 && cs[0] != '\0') {
        copy_str(d.callsign, sizeof d.callsign, cs);
        if (strlen(cs) > SBX_CALLSIGN_MAX || !callsign_ok(s, cs)) {
            text_snprintf(err, cap, strlen(cs) <= SBX_CALLSIGN_MAX && callsign_form(cs) ? TL(lang, sweatbox_refused_callsign_taken) : TL(lang, sweatbox_refused_callsign), cs);
            rc = -1;
        }
    } else if (rc == 0 && new_callsign(s, airline, d.callsign) != 0)
        rc = add_no(s, err, cap, TR(sweatbox_refused_no_callsign));
    t->only = 1;
    if (rc == 0)
        rc = def_in(s, &d, t, lang, err, cap, id);
    if (rc == 0) {
        ac *c = sim_get(s, *id);
        fms_answer a;
        if (w->via && w->alt >= 0.0) /* else it goes down by itself */
            settle_arrival(s, *id, "", 1, err, cap);
        a.err[0] = a.note[0] = a.joins[0] = '\0';
        if (w->kt > 0.0)
            (void)fms_speed(s, c, FSPD_EXACT, air_ias(c), NULL, 0.0, &a);
        ac_refresh(s, c);
        rc = too_much(s, *id, lang, err, cap);
    }
    sbx_acdef_free(&d);
    return rc;
}

/* One more line under those that are there. */
static void one_more(char *text, size_t cap, const char *what)
{
    size_t n = strlen(text);
    if (what[0] != '\0' && n + 2u < cap)
        snprintf(text + n, cap - n, "%s%s", n > 0 ? "\n" : "", what);
}

/* Miles to the fix that it flies to, "" and 0: it is over it. */
static double from_fix(const ac *c, char fix[12])
{
    size_t i = c->fms.leg > 0 ? (size_t)c->fms.leg : 0;
    char z[16] = "";
    double nm = 0.0;
    if (c->plan != NULL && i < c->plan->n) {
        nm = sbx_dist_nm(c->pub.pos, c->plan->v[i].fix.pos);
        if (i > 0 && fleg_ends_at_fix(&c->plan->v[i - 1u]) && sbx_dist_nm(c->pub.pos, c->plan->v[i - 1u].fix.pos) < 0.5) {
            i--;
            nm = 0.0;
        }
        fleg_name(&c->plan->v[i], z, sizeof z);
    }
    copy_str(fix, 12, z);
    return nm < 0.5 ? 0.0 : nm;
}

static double round_ft(double ft) { return floor(ft / 100.0 + 0.5) * 100.0; }

/* `add ... rte ROUTE` */
static int add_on_route(sbx_sim *s, const char *args, const char *route, char *text, size_t cap)
{
    const text_lang lang = s->cfg.lang;
    char err[400], more[300], fix[12];
    uint32_t id = 0;
    const ac *c;
    double nm;
    asked w;
    trail t;
    if (read_asked(s, args, 0, &w, text, cap) != 0)
        return -1;
    if (w.rules == 'V')
        return add_no(s, text, cap, TR(sweatbox_refused_route_rules));
    memset(&t, 0, sizeof t);
    copy_str(t.rw, sizeof t.rw, w.rw);
    if (one_on_route(s, &w, route, 0, &t, 0.0, err, sizeof err, &id) != 0) {
        copy_str(text, cap, err);
        return -1;
    }
    c = sim_get(s, id);
    nm = from_fix(c, fix);
    if (nm > 0.0)
        text_snprintf(text, cap, TL(lang, sweatbox_answer_added_before), c->pub.callsign, c->pub.type, nm, fix, round_ft(c->pub.alt_ft));
    else
        text_snprintf(text, cap, TL(lang, sweatbox_answer_added_over), c->pub.callsign, c->pub.type, fix, round_ft(c->pub.alt_ft));
    if (t.back > 0.0) {
        text_snprintf(more, sizeof more, TL(lang, sweatbox_notice_moved_back), c->pub.callsign, t.back, t.who);
        one_more(text, cap, more);
    }
    one_more(text, cap, err);
    return 0;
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
    if (route != NULL && route[0] == '\0')
        return add_no(s, text, cap, TR(sweatbox_fms_empty_route));
    if (route != NULL && !(n > 3u && one_of(w[0], "VI") && one_of(w[1], "SMLH") && one_of(w[2], "PTJH") &&
                           (w[3][0] == '@' || w[3][0] == '-' || (n > 4u && sbx_apt_find(&s->f->apt, SBX_RUNWAY, w[3], NULL) >= 0)))) {
        if (s->nav == NULL)
            return add_no(s, text, cap, TR(sweatbox_refused_route_no_data));
        return add_on_route(s, args, route, text, cap);
    }
    route = route != NULL ? route : "";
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
        stand = sbx_apt_find(&s->f->apt, SBX_PARKING, w[3] + 1, NULL);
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
    } else if (sbx_apt_find(&s->f->apt, SBX_RUNWAY, w[3], NULL) < 0 && strchr("0123456789", w[3][0]) == NULL) {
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
            else if (rw[0] == '\0' && sbx_apt_runway(&s->f->apt, w[i], &r) == 0)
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
        if (sbx_apt_find(&s->f->apt, SBX_RUNWAY, w[3], NULL) < 0) {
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
        const ac *o = stands_on(s, s->f->g.p[s->f->g.first[stand]], stand);
        if (o != NULL) {
            text_snprintf(text, cap, TL(lang, sweatbox_refused_stand_taken), s->f->apt.s[stand].name, o->pub.callsign);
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
        if (form != FINAL && fms_route_to(s, s->f->g.pl.o, d.route, to))
            copy_str(d.arr, sizeof d.arr, to);
    } else if (form == FIX && from.route[0] != '\0')
        copy_str(d.route, sizeof d.route, from.route);
    if (form == FIX) {
        rc = sbx_place_fix(&d, &s->f->apt, from.fix, 0.0, alt > 0.0 ? alt : -1.0, lang, err, sizeof err);
    } else if (form == STAND)
        rc = sbx_place_parking(&d, &s->f->apt, w[3] + 1, lang, err, sizeof err);
    else if (form == FINAL)
        rc = sbx_place_final(&d, &s->f->apt, w[3], nm, lang, err, sizeof err);
    else
        rc = sbx_place_radial(&d, &s->f->apt, bearing, nm, alt, lang, err, sizeof err);
    if (rc == 0 && new_callsign(s, airline, d.callsign) != 0) {
        copy_str(err, sizeof err, TL(lang, sweatbox_refused_no_callsign));
        rc = -1;
    }
    if (rc == 0)
        rc = def_in(s, &d, NULL, lang, err, sizeof err, &id);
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
        else if (rw[0] == '\0' && sbx_apt_runway(&s->f->apt, w[i], &r) == 0)
            fms_rwy(rw, w[i]);
        else if (mix[0] == '\0' && mix_ok(w[i]))
            mix = w[i];
        else {
            SAY(TL(lang, sweatbox_refused_arrivals_star));
            return -1;
        }
    }
    if (fnav_place(s, f->fix, s->f->g.pl.o, s->f->apt.icao, &q, &at) != 0)
        return -1;
    for (i = 0; i < s->f->g.nrw; i++)
        longest = fmax(longest, s->f->g.rw[i].len);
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
        rc = sbx_place_fix(&d, &s->f->apt, f->fix, nm, alt, lang, err, sizeof err);
        if (rc == 0 && new_callsign(s, airline, d.callsign) != 0) {
            copy_str(err, sizeof err, TL(lang, sweatbox_refused_no_callsign));
            rc = -1;
        }
        if (rc == 0)
            rc = def_in(s, &d, NULL, lang, err, sizeof err, &id);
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

/* `arrivals ... rte ROUTE`: one behind the other on that route, wherever it leads. */
static int arrivals_on_route(sbx_sim *s, const char *args, const char *route, sbx_out_fn out, void *ctx)
{
    const text_lang lang = s->cfg.lang;
    char text[SAY_MAX], err[400] = "", said[400] = "", fix[12] = "", moved[300] = "";
    double nm = 0.0, ft = 0.0, longest = 0.0;
    size_t i;
    int k;
    asked w;
    trail t;
    names l;
    if (read_asked(s, args, 1, &w, err, sizeof err) != 0) {
        SAY(err);
        return -1;
    }
    memset(&l, 0, sizeof l);
    memset(&t, 0, sizeof t);
    t.gap = w.gap;
    copy_str(t.rw, sizeof t.rw, w.rw);
    for (i = 0; i < s->f->g.nrw; i++)
        longest = fmax(longest, s->f->g.rw[i].len);
    for (k = 0; k < w.count; k++) {
        uint32_t id = 0;
        const ac *c;
        if (one_on_route(s, &w, route, k, &t, longest, err, sizeof err, &id) != 0)
            break;
        c = sim_get(s, id);
        if (k == 0) {
            nm = from_fix(c, fix);
            ft = c->pub.alt_ft;
            copy_str(said, sizeof said, err);
            if (t.back > 0.0)
                text_snprintf(moved, sizeof moved, TL(lang, sweatbox_notice_moved_back), c->pub.callsign, t.back, t.who);
        }
        err[0] = '\0';
        add_name(&l, c->pub.callsign);
    }
    if (l.n == 0) {
        SAY(err);
        return -1;
    }
    if (nm > 0.0)
        text_snprintf(text, sizeof text, TNL(lang, sweatbox_answer_on_route_before, l.n), l.n, w.gap, nm, fix, round_ft(ft), l.list);
    else
        text_snprintf(text, sizeof text, TNL(lang, sweatbox_answer_on_route_over, l.n), l.n, w.gap, fix, round_ft(ft), l.list);
    SAY(text);
    if (moved[0] != '\0')
        SAY(moved);
    if (said[0] != '\0')
        SAY(said);
    if ((int)l.n < w.count)
        SAY(err);
    return 0;
}

int gen_arrivals(sbx_sim *s, const char *args, sbx_out_fn out, void *ctx)
{
    const text_lang lang = s->cfg.lang;
    char w[5][32], rw[32], text[SAY_MAX], err[400];
    size_t n = 0, i;
    char front[SBX_LINE_MAX + 1];
    const char *route = route_behind(args, front, sizeof front), *p = args, *mix = "";
    rwview rv;
    int count, k, given = 0;
    double gap = 5.0, last_nm = 0.0, last_s = 0.0, first = 0.0, len;
    names l;
    memset(&l, 0, sizeof l);
    memset(w, 0, sizeof w);
    while (p[0] != '\0' && n < 5u)
        p = next_word(p, w[n++], sizeof w[0]);
    if (route != NULL) {
        if (s->nav == NULL || route[0] == '\0') {
            SAY(s->nav == NULL ? TL(lang, sweatbox_refused_route_no_data) : TL(lang, sweatbox_fms_empty_route));
            return -1;
        }
        return arrivals_on_route(s, front, route, out, ctx);
    }
    if (n >= 1u && s->nav != NULL && w[0][0] > '9' && rw_find(&s->f->g, w[0], &rv) != 0) {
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
    if (rw_find(&s->f->g, w[0], &rv) != 0) {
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
        if (c->dead || c->slot != s->at || c->pub.on_ground || c->rw_surf != rv.surf || c->rw_end != rv.end || !(c->nav == NAV_LEG || c->nav == NAV_PATH))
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
        rc = sbx_place_final(&d, &s->f->apt, w[0], nm, lang, err, sizeof err);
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
    if (c->dead || c->slot != s->at)
        return;
    if (c->way != NULL && c->way->park >= 0)
        for (i = 0; i < n; i++)
            v[i].taken |= v[i].at == c->way->park;
    if (!c->pub.on_ground || c->way != NULL)
        return;
    for (i = 0; i < n; i++) {
        xy q = s->f->g.p[s->f->g.first[v[i].at]];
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
    for (i = 0; i < s->f->apt.ns; i++)
        if (s->f->apt.s[i].kind == SBX_PARKING && s->f->apt.s[i].npt > 0) {
            v[n].at = (int)i;
            v[n].use = stand_use(&s->f->apt.s[i]);
            v[n].taken = 0;
            v[n].near = v[n].room = 1e9;
            v[n++].len = strlen(s->f->apt.s[i].airlines);
        }
    for (i = 0; i < s->st.n; i++)
        stand_beside(s, v, n, &s->st.a[i]);
    for (i = 0; i < s->st.nw; i++) /* someone in the scenario comes here later */
        for (k = 0; s->st.w[i].slot == s->at && s->st.w[i].def->stand >= 0 && k < n; k++)
            if (v[k].at == s->st.w[i].def->stand) {
                v[k].taken = 1;
                break;
            }
    return n;
}

/* How well it suits: < 0 not at all. */
static int stand_suits(sbx_sim *s, const stand *v, const sbx_type *t, const char *airline)
{
    const sbx_surface *p = &s->f->apt.s[v->at];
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
    for (i = 0; i < s->f->g.nrw; i++)
        longest = fmax(longest, s->f->g.rw[i].len);
    v = malloc((s->f->apt.ns + 1u) * sizeof *v);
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
            s->work -= (long)(3u * s->f->g.np); /* which way does it stand? */
            sbx_acdef_init(&d);
            plan_for(s, &d, t, rules, 1);
            file_type(s, d.type, sizeof d.type, t);
            rc = sbx_place_parking(&d, &s->f->apt, s->f->apt.s[at].name, lang, err, sizeof err);
            if (rc == 0 && new_callsign(s, airline, d.callsign) != 0) {
                copy_str(err, sizeof err, TL(lang, sweatbox_refused_no_callsign));
                rc = -1;
            }
            if (rc == 0 && (rc = gen_from_def(s, &d, lang, err, sizeof err, &id)) == 0)
                rc = too_much(s, id, lang, err, sizeof err);
            if (rc == 0) {
                char one[100];
                stand_beside(s, v, ns, sim_get(s, id));
                text_snprintf(one, sizeof one, TL(lang, sweatbox_answer_departure), d.callsign, s->f->apt.s[at].name);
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
    d->at_nm = number(d->at_nm, d->at == SBX_AT_FIX ? -500.0 : 0.0, d->at == SBX_AT_ROUTE ? 100.0 : 500.0);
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
    if (d->at < SBX_AT_POSITION || d->at > SBX_AT_ROUTE)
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
static int resolve(const sbx_apt *a, sbx_acdef *d, int line, int i, sbx_issues *issues)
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
    sbx_air_resolve(&one, a, issues);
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
        if (w.slot == SLOT_NONE) { /* later, then: it is asked for (sbx_sim_needs) */
            s->st.w[i].at_ms = s->st.ms + 10000u;
            if (!w.told)
                sim_say(s, SBX_SAY_NOTICE, NULL, TL(s->cfg.lang, sweatbox_notice_no_airport_yet), d->callsign, d->at_airport);
            s->st.w[i].told = 1;
            continue;
        }
        sim_about_slot(s, w.slot);
        if (!d->resolved) {
            sbx_issues is;
            int rc;
            sbx_issues_init(&is);
            is.lang = s->cfg.lang;
            here = *d;
            rc = resolve(&s->f->apt, &here, 0, 0, &is);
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
            const ac *o = stands_on(s, sbx_to_xy(&s->f->g.pl, d->pos), -1);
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

/* The airport of an entry: its number, or -1: it is not loaded. */
static int slot_for(const sbx_sim *s, const sbx_air *air, unsigned own, const char *icao)
{
    return icao[0] == '\0' || sbxt_ieq(slice_cstr(icao), air->airport) ? (int)own : sim_slot(s, icao);
}

/* Somebody works from now on at every airport that is loaded and that the scenario needs, but for those that it says run by themselves. */
static void work_there(sbx_sim *s, const sbx_air *air, unsigned own)
{
    char name[SBX_SIM_FIELDS][SBX_NAME_MAX + 1];
    size_t n = sbx_air_airports(air, name), i, j;
    sim_about_slot(s, own);
    sim_work_here(s);
    for (i = 0; i < n; i++) {
        int k = slot_for(s, air, own, name[i]);
        for (j = 0; j < air->nmore && !(air->more[j].alone && sbxt_ieq(slice_cstr(name[i]), air->more[j].icao)); j++) {
        }
        if (k < 0 || j < air->nmore)
            continue;
        sim_about_slot(s, (unsigned)k);
        sim_work_here(s);
    }
}

/* Top altitudes. 0, or -1: there is no room for all of them. */
static int tops_for(sbx_sim *s, const char *icao, const sbx_air_top *top, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (fms_set_top(s, icao, top[i].sid, top[i].ft) != 0)
            return -1;
    return 0;
}

int sbx_sim_add_scenario(sbx_sim *s, const sbx_air *air, sbx_issues *issues)
{
    const text_lang lang = sbxt_lang(issues);
    size_t i, work = 0, text = 0;
    long looked = 0;
    int added = 0, k, rc;
    unsigned own;
    if (!sim_have(s)) {
        sbx_issue_add(issues, SBX_ERROR, 0, -1, -1, "%s", TL(lang, sweatbox_refused_no_airport));
        return 0;
    }
    s->told = 1;
    s->st.paused = 1;
    k = sim_slot(s, air->airport);
    own = k >= 0 ? (unsigned)k : s->primary;
    work_there(s, air, own);
    rc = tops_for(s, sim_field_of(s, own)->apt.icao, air->top, air->ntop);
    for (i = 0; i < air->nmore && rc == 0; i++)
        rc = tops_for(s, air->more[i].icao, air->more[i].top, air->more[i].ntop);
    if (rc != 0)
        sbx_issue_add(issues, SBX_ERROR, 0, -1, -1, TL(lang, sweatbox_file_scenario_tops_many), SBX_TOPS_MAX);
    for (i = 0; i < s->st.nw; i++)
        text += waitdef_text(s->st.w[i].def);
    for (i = 0; i < air->n; i++) {
        const sbx_air_entry *e = &air->e[i];
        waitdef *q;
        char err[400];
        uint32_t id;
        if (!e->is_ac)
            continue;
        if ((k = slot_for(s, air, own, e->ac.at_airport)) < 0) {
            sbx_issue_add_code(issues, SBX_I_PLACE, SBX_ERROR, e->line, (int)i, -1, -1, TL(lang, sweatbox_scenario_no_airport), e->ac.callsign,
                               e->ac.at_airport);
            continue;
        }
        sim_about_slot(s, (unsigned)k);
        q = calloc(1, sizeof *q);
        if (q == NULL || sbx_acdef_copy(&q->d, &e->ac) != 0) {
            free(q);
            sbx_issue_add(issues, SBX_ERROR, e->line, (int)i, -1, "%s", TL(lang, sweatbox_load_no_memory));
            break;
        }
        q->by.refs = 1;
        copy_str(q->d.at_airport, sizeof q->d.at_airport, (unsigned)k != s->primary ? s->f->apt.icao : "");
        def_tidy(&q->d);
        work += 1000u + s->f->g.np + s->f->apt.ns;
        if (work > ENTRIES_WORK || looked > NAV_WORK_MAX) {
            if (q->d.at == SBX_AT_POSITION && q->d.resolved) { /* what is given stays */
                q->d.have_alt = !sbx_acdef_unsaid(&q->d, SBX_AC_UNSAID_ALT);
                q->d.have_speed = !sbx_acdef_unsaid(&q->d, SBX_AC_UNSAID_SPEED);
            }
            q->d.resolved = 0;
        } else if (resolve(&s->f->apt, &q->d, e->line, (int)i, issues) != 0) {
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
    sim_rest(s);
    return added;
}

/* What it says about the other airports: which of them run by themselves although it has aircraft for them, which ones somebody works at
 * that no aircraft names, and the top altitudes of their departures. 0 or -1. */
static int say_airports(const sbx_sim *s, sbx_air *out)
{
    char name[SBX_SIM_FIELDS][SBX_NAME_MAX + 1];
    const size_t n = sbx_air_airports(out, name);
    unsigned k;
    size_t i, j;
    for (k = 0; k < SBX_SIM_FIELDS; k++) {
        const char *icao = sim_field_of(s, k)->apt.icao;
        sbx_air_airport *m = NULL;
        if (s->slot[k].f == NULL || k == s->primary)
            continue;
        for (i = 0; i < n && !sbxt_ieq(slice_cstr(icao), name[i]); i++) {
        }
        if (i == n && !s->slot[k].worked)
            continue;
        if ((i == n || !s->slot[k].worked) && (m = sbx_air_more(out, icao)) == NULL)
            return -1;
        if (m != NULL)
            m->alone = !s->slot[k].worked;
        for (j = 0; j < s->st.ntop; j++)
            if (sbxt_ieq(slice_cstr(icao), s->st.top[j].apt) &&
                ((m = sbx_air_more(out, icao)) == NULL || sbx_air_more_top(m, s->st.top[j].sid, s->st.top[j].ft) != 0))
                return -1;
    }
    return 0;
}

int sbx_sim_to_scenario(const sbx_sim *s, sbx_air *out)
{
    size_t i, k;
    sbx_acdef d;
    sbx_air_init(out);
    copy_str(out->airport, sizeof out->airport, sim_have(s) ? s->f->apt.icao : "");
    copy_str(out->title, sizeof out->title, sim_have(s) ? s->f->apt.icao : "");
    for (i = 0; i < s->st.ntop; i++)
        if (strcmp(s->st.top[i].apt, out->airport) == 0)
            (void)sbx_air_set_top(out, s->st.top[i].sid, s->st.top[i].ft);
    for (i = 0; i < s->st.n; i++) {
        const ac *c = &s->st.a[i];
        const sbx_field *f = sim_field_of(s, c->slot);
        int rc;
        sbx_acdef_init(&d);
        copy_str(d.at_airport, sizeof d.at_airport, c->slot != s->primary ? f->apt.icao : "");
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
        d.speed_kt = floor(air_ias(c) + 0.5);
        d.heading = floor(field_mag(f, c->pub.hdg) + 0.5);
        if (d.heading < 1.0 || d.heading > 360.0)
            d.heading = 360.0;
        d.have_alt = d.have_speed = d.resolved = 1;
        if (c->pub.on_ground && c->at_park >= 0) {
            d.at = SBX_AT_PARKING;
            copy_str(d.at_name, sizeof d.at_name, f->apt.s[c->at_park].name);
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
        if (s->st.w[i].slot != SLOT_NONE) /* else it says that already */
            copy_str(d.at_airport, sizeof d.at_airport, s->st.w[i].slot != s->primary ? sim_field_of(s, s->st.w[i].slot)->apt.icao : "");
        d.delay_s = s->st.w[i].at_ms > s->st.ms ? (int)((s->st.w[i].at_ms - s->st.ms + 999u) / 1000u) : d.delay_s > 0;
        rc = sbx_air_insert(out, out->n, &d);
        sbx_acdef_free(&d);
        if (rc != 0)
            goto fail;
    }
    if (say_airports(s, out) != 0)
        goto fail;
    return 0;
fail:
    sbx_air_free(out);
    sbx_air_init(out);
    return -1;
}

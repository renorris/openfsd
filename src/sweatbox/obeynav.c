/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The commands for navigation and approaches (cmd.h has the table, fms.h what
 * they are made of): what somebody says, in the order and with the words
 * controllers use, taken apart. Where a word can mean two things, the answer
 * says which it was. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "sweatbox/obey.h"
#include "text/sweatbox.h"

#define AT_MAX 20u               /* commands that wait for a place or an altitude, for one aircraft */
#define PASSED_NM 2.0            /* so near it has to come to a fix that is not in its flight plan */
#define LIST_LINES 40u           /* of procedures in one answer */
#define HALF_DAY 43200

static text_lang lang(const call *k) { return k->s->cfg.lang; }

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static void tell(call *k, const char *fmt, ...)
{
    char text[SAY_MAX];
    va_list ap;
    va_start(ap, fmt);
    text_vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    sbxt_mend(text, sizeof text);
    obey_say(k, text);
}

#define NO(k, key) obey_no(k, TR(key))

/* What the flight code has answered. */
static int answered(call *k, int rc, const fms_answer *a)
{
    if (rc != 0)
        tell(k, "%s", a->err);
    else if (a->note[0] != '\0')
        tell(k, "%s", a->note);
    return rc != 0 ? -1 : 0;
}

static fms_answer nothing(void)
{
    fms_answer a;
    a.err[0] = a.note[0] = a.joins[0] = '\0';
    return a;
}

static int rounded(double v) { return (int)floor(v + 0.5); }

static double heading_true(const call *k, double mag) { return sbx_norm360(to_true(k->s, mag)); }

static const char *here(const call *k)   /* the airport it is about */
{
    const ac *c = k->c;
    return c != NULL && c->plan != NULL && c->plan->arr[0] != '\0' && !c->pub.on_ground && !k->s->named ? c->plan->arr : k->s->f->apt.icao;
}

/* ---- words ------------------------------------------------------------------------------ */

#define WORDS_MAX 24
#define WORD_CAP 28
typedef struct {
    char v[WORDS_MAX][WORD_CAP]; /* small letters, without a comma behind it */
    char up[WORDS_MAX][WORD_CAP]; /* the same in capitals, for names */
    const char *from[WORDS_MAX]; /* where it is in the line */
    const char *rest;        /* what there was no room for */
    int n;
    int i;                       /* the next one */
} words;

static char small(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

static void split(words *w, const char *line)
{
    int i;
    w->n = w->i = 0;
    while (*line != '\0' && w->n < WORDS_MAX) {
        char *z = w->v[w->n];
        size_t j, n;
        w->from[w->n] = line;
        line = next_word(line, z, WORD_CAP);
        for (j = 0; z[j] != '\0'; j++)
            z[j] = small(z[j]);
        n = j;
        while (n > 0 && z[n - 1u] == ',')
            z[--n] = '\0';
        copy_upper(w->up[w->n], WORD_CAP, z);
        if (n > 0)
            w->n++;
    }
    w->rest = line;
    for (i = w->n; i < WORDS_MAX; i++) /* what is not there is "" */
        w->v[i][0] = w->up[i][0] = '\0';
}

static const char *now(const words *w) { return w->i < w->n ? w->v[w->i] : ""; }
static const char *name(const words *w) { return w->i < w->n ? w->up[w->i] : ""; } /* of a fix, an aircraft... */
static const char *after(const words *w, int k) { return w->i + k < w->n ? w->v[w->i + k] : ""; }

static int is_one(const char *w, const char *list)
{
    size_t n = strlen(w);
    while (*list != '\0') {
        size_t m = strcspn(list, " ");
        if (m == n && n > 0 && memcmp(list, w, n) == 0)
            return 1;
        list += m + (list[m] == ' ');
    }
    return 0;
}

static int take(words *w, const char *list) /* the next word, if it is one of these */
{
    if (!is_one(now(w), list))
        return 0;
    w->i++;
    return 1;
}

static void skip(words *w, const char *list)
{
    while (take(w, list)) {
    }
}

/* A number with a unit against it: "5nm" is 5 and "nm", "5,000" is 5000 and "". 0, or -1 and the unit "". */
static int number(const char *w, double *v, const char **unit)
{
    char z[WORD_CAP];
    size_t n = 0, i = 0;
    *unit = "";
    if (w[i] == '+' || w[i] == '-')
        i++;
    for (; (w[i] >= '0' && w[i] <= '9') || w[i] == '.' || w[i] == ','; i++)
        if (w[i] != ',')
            z[n++] = w[i];
    z[n] = '\0';
    if (n == 0 || word_num(z, 0.0, 1e6, v) != 0)
        return -1;
    if (w[0] == '-')
        *v = -*v;
    *unit = w + i;
    return 0;
}

static int plain_number(const char *w, double *v)
{
    const char *unit;
    return number(w, v, &unit) == 0 && *unit == '\0' ? 0 : -1;
}

/* A number and its unit, which can be the next word: "5nm", "5 nm", "5". Which of the units (their list) it has: unit "" none. */
static int measure(words *w, const char *units, double *v, char unit[8])
{
    const char *u;
    if (number(now(w), v, &u) != 0 || (*u != '\0' && !is_one(u, units)))
        return -1;
    unit[0] = '\0';
    if (*u != '\0') {
        copy_str(unit, 8, u);
        w->i++;
    } else {
        w->i++;
        if (is_one(now(w), units))
            copy_str(unit, 8, w->v[w->i++]);
    }
    return 0;
}

#define FEET "ft feet"
#define MILES "nm mi mile miles"
#define MINUTES "min mins minute minutes"
#define KNOTS "kt kts knots"

/* An altitude: 5000, 5,000 ft, FL120, "fl 120". 1: taken; 0: this is none. Three figures that are below the airport are a flight
 * level when there is navigation data (without it `cm` is TWRTrainer's), and that is said. */
static int altitude(call *k, words *w, double *alt)
{
    double v, field = sim_field(k->s);
    const char *z = now(w), *unit;
    sbx_clr_alt other;
    if (strcmp(z, "fl") == 0 && plain_number(after(w, 1), &v) == 0 && v >= 1.0 && v <= 600.0) {
        w->i += 2;
        *alt = v * 100.0;
        return 1;
    }
    if (z[0] == 'f' && plain_number(z + (z[1] == 'l' ? 2 : 1), &v) == 0 && v >= 1.0 && v <= 600.0) {
        w->i++;
        *alt = v * 100.0;
        return 1;
    }
    if (sbx_clr_altitude(z, 0, &other) == SBX_CLR_OK && (other.as == SBX_CLR_METRES || z[0] == 'a')) { /* "900m", "a050" */
        w->i++;
        *alt = other.ft;
        return 1;
    }
    if (number(z, &v, &unit) != 0 || z[0] == '+' || z[0] == '-' || (*unit != '\0' && !is_one(unit, FEET)) || v > 60000.0)
        return 0;
    w->i++;
    *alt = v;
    if (*unit != '\0' || take(w, FEET))
        return 1;
    if (k->s->nav != NULL && v >= 10.0 && v <= 600.0 && v == floor(v)) {
        if (v < field) {
            *alt = v * 100.0;
            k->took = (int)v;
        } else if (v >= 100.0 && k->c != NULL && k->c->pub.alt_ft > field + 3000.0) {
            k->took = -(int)v;
        }
    }
    return 1;
}

void nav_took(call *k)
{
    if (k->took > 0)
        tell(k, TL(lang(k), sweatbox_navcmd_taken_level), k->took);
    else if (k->took < 0)
        tell(k, TL(lang(k), sweatbox_navcmd_taken_feet), -k->took, -k->took);
    k->took = 0;
    if (k->other_way != 0 && k->c != NULL)
        tell(k, k->other_way > 0 ? TL(lang(k), sweatbox_navcmd_it_descends) : TL(lang(k), sweatbox_navcmd_it_climbs), 100 * rounded(k->c->pub.alt_ft / 100.0));
    k->other_way = 0;
}

/* A course or heading: 0 to 360. */
static int course(words *w, double *v)
{
    if (plain_number(now(w), v) != 0 || *v < 0.0 || *v > 360.0)
        return -1;
    w->i++;
    return 0;
}

static int side_word(const char *z) { return is_one(z, "l left") ? -1 : is_one(z, "r right") ? 1 : 0; }

/* "28l", "rwy28l", "9": a runway, with its zero, into rw. *variant: the letter behind it, "28lz". */
static int runway_word(const char *z, char rw[4], char *variant)
{
    int n = 0, num = 0;
    char side = '\0';
    if (strncmp(z, "rwy", 3) == 0)
        z += 3;
    else if (strncmp(z, "rw", 2) == 0)
        z += 2;
    while (z[n] >= '0' && z[n] <= '9' && n < 3)
        num = num * 10 + (z[n++] - '0');
    if (n < 1 || n > 2 || num < 1 || num > 36)
        return 0;
    if (z[n] == 'l' || z[n] == 'r' || z[n] == 'c')
        side = upper(z[n++]);
    *variant = '\0';
    if (z[n] == '-' && z[n + 1] != '\0')
        n++;
    if (z[n] >= 'a' && z[n] <= 'z' && z[n + 1] == '\0')
        *variant = upper(z[n++]);
    if (z[n] != '\0')
        return 0;
    rw[0] = (char)('0' + num / 10);
    rw[1] = (char)('0' + num % 10);
    rw[2] = side;
    rw[3] = '\0';
    return 1;
}

static int is_runway(const char *z)
{
    char rw[4], v;
    return runway_word(z, rw, &v) && v == '\0';
}

/* All that is left was understood? For words that nobody asked for: refused with the example of the command. */
static int no_more(call *k, const words *w)
{
    if (w->i >= w->n)
        return 0;
    tell(k, TL(lang(k), sweatbox_navcmd_too_much), w->v[w->i], k->cmd->example);
    return -1;
}

static int missing(call *k) /* what the command needs is not there */
{
    tell(k, TL(lang(k), sweatbox_navcmd_missing), k->cmd->name, k->cmd->params, k->cmd->example);
    return -1;
}

/* ---- the flight plan it has filed ------------------------------------------------------------ */

static int filed_here(const call *k)
{
    const ac *c = k->c;
    return c->pub.rules == 'I' && c->pub.route[0] != '\0' && k->s->nav != NULL;
}

/* A departure of the same family for that runway, or one that leads to where the route begins. */
static const char *other_sid(const call *k, const char *like, const char *to, const char *rw, char trans[6])
{
    const sbx_nav_route *r;
    size_t i, j, n = sbx_nav_routes_from(k->s->nav, k->s->f->apt.icao, SBX_NP_SID, "", &r), stem = strlen(like);
    const char *found = NULL;
    trans[0] = '\0';
    if (stem > 2u) /* NUGRA1A: without its number and letter */
        stem -= 2u;
    if (nav_spend(k->s, 4u * n))
        return NULL;
    for (i = 0; i < n; i = j) {
        int serves = 0, leads = 0, any = 0;
        char tr[6] = "";
        for (j = i; j < n && strcmp(r[j].id, r[i].id) == 0; j++) {
            const sbx_nav_leg *last = r[j].nleg > 0 ? &r[j].leg[r[j].nleg - 1u] : NULL;
            const sbx_nav_pt *q = last != NULL ? sbx_nav_point(k->s->nav, last->fix) : NULL;
            int run = r[j].part == SBX_NR_RUNWAY || (r[j].part == SBX_NR_COMMON && r[j].trans[0] != '\0');
            any |= run;
            serves |= run && sbx_nav_serves(r[j].trans, rw);
            if (q != NULL && to[0] != '\0' && strcmp(q->id, to) == 0) {
                leads = 1;
                if (r[j].part == SBX_NR_ENROUTE)
                    copy_str(tr, sizeof tr, r[j].trans);
            }
        }
        if (any && !serves)
            continue;
        if (like[0] != '\0' ? strlen(r[i].id) > stem && strncmp(r[i].id, like, stem) == 0 : leads) {
            copy_str(trans, 6, tr);
            found = r[i].id;
            break;
        }
    }
    return found;
}

/* On the ground: the plan that belongs to what it has filed. quiet: a route that says nothing is no reason to speak. What is left out
 * of it is told, or put in told->note for a command that may still be refused: a refusal is one line. */
static void plan_filed(call *k, int quiet, fms_answer *told)
{
    ac *c = k->c;
    fms_answer a = nothing();
    if (!filed_here(k) || c->plan != NULL)
        return;
    if (fms_route(k->s, c, c->pub.route, c->pub.dep, c->pub.arr, &a) != 0) {
        if (!quiet && !fms_route_says(k->s, c->pub.route) && sbxt_ieq(slice_cstr(c->pub.arr), k->s->f->apt.icao))
            tell(k, "%s", TL(lang(k), sweatbox_navcmd_filed_no_way)); /* round the airport, or back to it: nothing is wrong with that */
        else if (!quiet)
            tell(k, "%s", a.err);
    } else {
        fms_destination(c);
        if (told != NULL)
            *told = a;
        else if (a.note[0] != '\0')
            tell(k, "%s", a.note);
    }
}

/* The departure for the runway it takes off from. */
static void fit_departure(call *k, const char *runway)
{
    ac *c = k->c;
    const fplan *p = c->plan;
    fms_answer a = nothing();
    char rw[4], was[8], tr[6], to[8] = "";
    const char *id;
    if (p == NULL || p->n == 0 || k->s->nav == NULL || runway[0] == '\0' ||
        !sbxt_ieq(slice_cstr(p->dep[0] != '\0' ? p->dep : k->s->f->apt.icao), k->s->f->apt.icao))
        return;
    fms_rwy(rw, runway);
    copy_str(was, sizeof was, p->sid);
    if (was[0] == '\0') { /* none in the route: one that leads to its first fix */
        fleg_name(&p->v[0], to, sizeof to);
        id = other_sid(k, "", to, rw, tr);
        if (id != NULL && fms_sid(k->s, c, id, tr, rw, &a) == 0)
            tell(k, TL(lang(k), sweatbox_navcmd_sid_chosen), id, to);
        return;
    }
    if (strcmp(p->rwy_dep, rw) == 0)
        return;
    copy_str(tr, sizeof tr, p->sid_trans);
    if (fms_sid(k->s, c, was, tr, rw, &a) == 0)
        return;
    fleg_name(&p->v[0], to, sizeof to);
    {
        char t2[6];
        id = other_sid(k, was, "", rw, t2);
    }
    a = nothing();
    if (id != NULL && (fms_sid(k->s, c, id, tr, rw, &a) == 0 || fms_sid(k->s, c, id, NULL, rw, &a) == 0))
        tell(k, TL(lang(k), sweatbox_navcmd_sid_other), id, was, rw);
    else
        tell(k, TL(lang(k), sweatbox_navcmd_sid_none), was, rw);
}

void nav_departs(call *k, int runway_heading)
{
    ac *c = k->c;
    rwview rv;
    int how;
    if (c->pub.traffic != 0 || c->t->engine == 'H')
        return;
    plan_filed(k, 1, NULL);
    how = runway_heading || c->dep_hdg >= 0.0 ? CLR_DEP_ANY : clr_departs(k->s, c);
    if (c->plan == NULL)
        return;
    if (runway_heading || how == CLR_DEP_RUNWAY_HEADING) { /* that, and not its departure */
        const way *w = c->way;
        int surf = c->rw_surf >= 0 ? c->rw_surf : w != NULL ? w->dep_surf : -1, end = c->rw_surf >= 0 ? c->rw_end : w != NULL ? w->dep_end : -1;
        if (surf >= 0 && rw_view(&k->s->f->g, surf, end, &rv) == 0)
            c->dep_hdg = rv.course;
    } else if (c->dep_hdg < 0.0 && how == CLR_DEP_ANY)
        fit_departure(k, c->pub.runway);
}

void nav_fit_departure(call *k, const char *runway, sbx_out_fn out, void *ctx)
{
    const sbx_out_fn was = k->out;
    void *const its = k->ctx;
    k->out = out;
    k->ctx = ctx;
    fit_departure(k, runway);
    k->out = was;
    k->ctx = its;
}

/* The airport it is to go to. */
static void goes_to(const ac *c, char out[8])
{
    copy_str(out, 8, c->plan != NULL && c->plan->arr[0] != '\0' ? c->plan->arr : c->pub.arr);
}

/* A command about its route has given it another destination: that is said, and what an aircraft that comes back needs next. */
static void say_destination(call *k, const char *was)
{
    ac *c = k->c;
    const fplan *p = c->plan;
    if (p == NULL || p->arr[0] == '\0' || strcmp(p->arr, was) == 0)
        return;
    fms_destination(c);
    if (fms_elsewhere(k->s, c, p))
        tell(k, TL(lang(k), sweatbox_navcmd_destination), p->arr);
    else
        tell(k, p->app[0] != '\0' ? TL(lang(k), sweatbox_navcmd_destination_app) : TL(lang(k), sweatbox_navcmd_destination_home), p->arr);
}

void nav_filed(call *k)
{
    ac *c = k->c;
    fms_answer a = nothing();
    char was[8];
    int rc;
    c->pub.rerouted = 0;
    if (c->pub.on_ground) {
        fms_forget(k->s, c);
        plan_filed(k, 0, NULL);
        if (c->plan != NULL)
            tell(k, "%s", TL(lang(k), sweatbox_navcmd_filed_ground));
        clr_filed_again(k->s, c);
        return;
    }
    if (!filed_here(k))
        return;
    goes_to(c, was);
    rc = fms_file(k->s, c, c->pub.route, c->pub.dep, c->pub.arr, &a);
    if (rc < 0)
        tell(k, TL(lang(k), sweatbox_navcmd_filed_but), a.err);
    else if (rc == 0)
        tell(k, "%s", TL(lang(k), sweatbox_navcmd_filed_in_air));
    else if (a.joins[0] != '\0')
        tell(k, TL(lang(k), sweatbox_navcmd_filed_flown), a.joins);
    if (rc >= 0 && a.note[0] != '\0')
        tell(k, "%s", a.note);
    if (rc >= 0 && !fms_elsewhere(k->s, c, c->plan))
        say_destination(k, was);
}

/* All of a command or nothing: how the aircraft was, with its flight plan. */
static ac remember(const ac *c)
{
    fplan_keep(c->plan);
    return *c;
}

static int settle(ac *c, const ac *was, int rc)
{
    if (rc != 0) {
        fplan *made = c->plan;
        *c = *was;
        fplan_drop(made);
    } else
        fplan_drop(was->plan);
    return rc;
}

/* ---- the route ----------------------------------------------------------------------------------- */

static int do_rte(call *k)
{
    fms_answer a = nothing();
    ac *c = k->c;
    char text[700], to[5], was[8];
    words w;
    if (k->args[0] == '\0') {
        if (c->plan == NULL || (size_t)c->fms.leg >= c->plan->n) {
            if (c->pub.route[0] == '\0')
                return NO(k, sweatbox_fms_no_plan);
            tell(k, TL(lang(k), sweatbox_navcmd_route_filed), c->pub.route);
            return 0;
        }
        fms_route_text(c->plan, c->fms.leg > 0 ? (size_t)c->fms.leg : 0, text, sizeof text);
        tell(k, TL(lang(k), sweatbox_navcmd_route), text);
        return 0;
    }
    if (k->s->nav == NULL)
        return NO(k, sweatbox_fms_no_data);
    if (!fms_route_to(k->s, c->pub.pos, k->args, to))
        copy_str(to, sizeof to, c->plan != NULL && c->plan->arr[0] ? c->plan->arr : strlen(c->pub.arr) < sizeof to ? c->pub.arr : "");
    goes_to(c, was);
    if (answered(k, fms_route(k->s, c, k->args, c->plan != NULL && c->plan->dep[0] ? c->plan->dep : c->pub.dep, to, &a), &a) != 0)
        return -1;
    fms_destination(c);
    split(&w, k->args);
    skip(&w, "dct direct to via");
    if (!c->pub.on_ground && a.joins[0] != '\0' && strcmp(a.joins, w.i < w.n ? name(&w) : "") != 0) /* not where the route begins */
        tell(k, TL(lang(k), sweatbox_navcmd_filed_flown), a.joins);
    if (!c->pub.on_ground) {
        say_destination(k, was);
        obey_said(k, &c->way_said);
    }
    return 0;
}

/* The navigation data has something of that name, or its flight plan has. */
static int known(const call *k, const char *z)
{
    sbx_nav_pt q;
    uint32_t i;
    return fnav_place(k->s, z, k->c->pub.pos, here(k), &q, &i) == 0 || sbx_nav_airway_find(k->s->nav, z) != NULL ||
           (k->c->plan != NULL && fms_find(k->c, z) >= 0);
}

/* "proceed direct X, then proceed on course": what is said around the names. */
typedef struct {
    int on;                  /* "on course": the rest of its flight plan behind the last name, as without the words */
    int only;                /* nothing behind it */
} onward;

/* Only the names stay in w, from w->i on. */
static onward names_only(words *w)
{
    static const char *const phrase[] = {"rejoin", "asfiled"};
    onward o = {0, 0};
    int i, j, to = w->i;
    for (i = w->i; i < w->n; i++) {
        const char *q = NULL;
        size_t f;
        for (f = 0; f < 2u && q == NULL; f++)
            q = sbx_cmd_said(w->from[i], phrase[f]);
        if (q != NULL) {
            o.on = 1;
            for (j = i + 1; j < w->n && w->from[j] + strspn(w->from[j], " \t") < q; j++) {
            }
            i = j - 1;
            continue;
        }
        if (is_one(w->v[i], "then proceed direct dct to and at via"))
            continue;
        if (to > w->i && is_one(w->v[i], "onc oncourse rejoin lnav asfiled")) {
            o.on = 1;
            continue;
        }
        if (to > w->i && i == w->n - 1 && is_one(w->v[i], "only alone")) {
            o.only = 1;
            continue;
        }
        if (to != i) {
            memcpy(w->v[to], w->v[i], WORD_CAP);
            memcpy(w->up[to], w->up[i], WORD_CAP);
            w->from[to] = w->from[i];
        }
        to++;
    }
    for (i = to; i < w->n; i++)
        w->v[i][0] = w->up[i][0] = '\0';
    w->n = to;
    return o;
}

/* The names from w->i on, as one text, without what was said around them. */
static void names_text(const words *w, char *out, size_t cap)
{
    size_t len = 0;
    int j;
    for (out[0] = '\0', j = w->i; j < w->n; j++) {
        text_snprintf(out + len, cap - len, "%s%s", j > w->i ? " " : "", w->up[j]);
        len += strlen(out + len);
    }
    if (w->rest[0] != '\0')
        text_snprintf(out + len, cap - len, " %s", w->rest);
}

/* Where it is back on its flight plan, when that is not what it flies to anyway. */
static void say_joins(call *k, const fms_answer *a, const char *last, int had) /* had: a plan before, all of which may be left out now */
{
    if (a->joins[0] == '\0') {
        if (had)
            tell(k, TL(lang(k), sweatbox_navcmd_nothing_left), last);
    } else if (strcmp(a->joins, last) != 0)
        tell(k, TL(lang(k), sweatbox_navcmd_joins), a->joins);
}

/* FIX, FIX COURSE, FIX FIX..., and with an airway or a procedure among them a route. */
static int direct(call *k, words *w, onward o)
{
    int j, route = 0, n;
    fms_answer a = nothing(), b = nothing();
    double crs = -1.0;
    const char *fix[WORDS_MAX];
    char went[8];
    ac was;
    int rc, home, had = k->c->plan != NULL;
    fix[0] = name(w);
    w->i++;
    if (w->i < w->n && course(w, &crs) == 0) {
        if (o.only) { /* a line that it joins leads on */
            tell(k, TL(lang(k), sweatbox_navcmd_too_much), "only", k->cmd->example);
            return -1;
        }
        if (no_more(k, w) != 0 || answered(k, fms_direct(k->s, k->c, fix[0], crs, &a), &a) != 0)
            return -1;
        say_joins(k, &a, fix[0], had);
        k->c->dep_hdg = -1.0;
        return 0;
    }
    for (n = 1, j = w->i; j < w->n; j++) {
        if (!known(k, w->up[j])) {
            tell(k, TL(lang(k), sweatbox_fms_no_fix), w->up[j]);
            return -1;
        }
        route |= sbx_nav_airway_find(k->s->nav, w->up[j]) != NULL;
        fix[n++] = w->up[j];
    }
    if (!route && n > (int)FDCT_MOST) {
        tell(k, TL(lang(k), sweatbox_navcmd_too_much), fix[FDCT_MOST], k->cmd->example);
        return -1;
    }
    /* the session's airport at the end: it comes back, and nothing of the old way is behind that */
    home = !o.on && !o.only && sim_have(k->s) && sbxt_ieq(slice_cstr(fix[n - 1]), k->s->f->apt.icao);
    goes_to(k->c, went);
    was = remember(k->c);
    if (home && !route)
        rc = answered(k, fms_home_over(k->s, k->c, fix, (size_t)n - 1u, &a), &a);
    else if (!route)
        rc = answered(k, fms_direct_to(k->s, k->c, fix, (size_t)n, o.only ? FDCT_ONLY : FDCT_ON, &a), &a);
    else {
        char rest[SBX_LINE_MAX + 1];
        names_text(w, rest, sizeof rest);
        rc = answered(k, fms_direct(k->s, k->c, fix[0], -1.0, &a), &a);
        if (rc == 0)
            rc = answered(k, fms_then(k->s, k->c, NULL, rest, &b), &b);
    }
    if (settle(k->c, &was, rc) != 0)
        return -1;
    if (o.only)
        tell(k, TL(lang(k), sweatbox_navcmd_only), fix[n - 1]);
    else if (!route && !home)
        say_joins(k, &a, fix[n - 1], had);
    if (home && !route) {
        fms_destination(k->c);
        tell(k, TL(lang(k), sweatbox_navcmd_direct_home), k->s->f->apt.icao);
    } else
        say_destination(k, went);
    k->c->dep_hdg = -1.0;
    return 0;
}

int nav_dct(call *k)
{
    words w;
    double v, u;
    rwview rv;
    onward o = {0, 0};
    int more;
    split(&w, k->args);
    skip(&w, "to the fix");
    if (w.n - w.i > 1)
        o = names_only(&w);
    more = o.on || o.only;
    if (w.i >= w.n)
        return NAV_NOT;
    if (k->s->nav != NULL && plain_number(now(&w), &v) == 0 && plain_number(after(&w, 1), &u) == 0 && (more || w.n - w.i > 2)) {
        w.i++; /* "53.42 -6.27 on course": a place in two words */
        char typed[WORD_CAP];
        text_snprintf(typed, sizeof typed, "%s/%s", w.up[w.i - 1], w.up[w.i]);
        if (strlen(typed) < 12u) /* as long as a name can be: "53.42/-6.27" */
            copy_str(w.up[w.i], WORD_CAP, typed);
        else
            text_snprintf(w.up[w.i], WORD_CAP, "%.5f/%.5f", v, u);
        copy_str(w.v[w.i], WORD_CAP, w.up[w.i]);
    } else if (now(&w)[0] == '@' || plain_number(now(&w), &v) == 0 ||
               (rw_find(&k->s->f->g, now(&w), &rv) == 0 && (k->s->nav == NULL || (!more && w.n - w.i == 1)))) {
        if (!more)
            return NAV_NOT; /* a stand, a place in degrees, a runway: from there it flies on, on the same heading */
        tell(k, TL(lang(k), sweatbox_navcmd_on_course_fix), name(&w));
        return -1;
    }
    if (k->s->nav == NULL && !((now(&w)[0] >= 'a' && now(&w)[0] <= 'z') && k->c->plan != NULL && fms_find(k->c, now(&w)) >= 0)) {
        if (now(&w)[0] < 'a' || now(&w)[0] > 'z')
            return NAV_NOT;
        tell(k, TL(lang(k), sweatbox_navcmd_fix_no_data), name(&w));
        return -1;
    }
    if (direct(k, &w, o) != 0)
        return -1;
    obey_said(k, &k->c->way_said);
    return 0;
}

int nav_turn(call *k, int dir)
{
    fms_answer a = nothing();
    words w;
    split(&w, k->args);
    skip(&w, "direct dct to");
    if (k->s->nav == NULL || now(&w)[0] < 'a' || now(&w)[0] > 'z')
        return NAV_NOT;
    if (w.n - w.i > 1)
        return NAV_NOT;
    if (answered(k, fms_direct_turn(k->s, k->c, name(&w), dir, &a), &a) != 0)
        return -1;
    k->c->dep_hdg = -1.0;
    obey_said(k, &k->c->way_said);
    return 0;
}

static int do_rejoin(call *k);

static int do_then(call *k)
{
    fms_answer a = nothing();
    words w;
    char fix[WORD_CAP] = "", route[SBX_LINE_MAX + 1], was[8];
    onward o;
    split(&w, k->args);
    skip(&w, "direct dct");
    if (take(&w, "after")) {
        copy_str(fix, sizeof fix, name(&w));
        w.i++;
        skip(&w, "direct dct");
    }
    if (w.i >= w.n)
        return missing(k);
    o = names_only(&w);
    if (w.i >= w.n) { /* "then on course": it does that anyway */
        k->args = "";
        return !o.on ? missing(k) : k->c->nav == NAV_FMS ? 0 : do_rejoin(k);
    }
    if (o.only) {
        tell(k, TL(lang(k), sweatbox_navcmd_too_much), "only", k->cmd->example);
        return -1;
    }
    names_text(&w, route, sizeof route);
    goes_to(k->c, was);
    if (answered(k, fms_then(k->s, k->c, fix[0] != '\0' ? fix : NULL, route, &a), &a) != 0)
        return -1;
    say_joins(k, &a, w.up[w.n - 1], 0);
    say_destination(k, was);
    obey_said(k, &k->c->way_said);
    return 0;
}

static int do_via(call *k)
{
    fms_answer a = nothing();
    words w;
    char route[2 * WORD_CAP + 2];
    ac was;
    split(&w, k->args);
    if (w.n < 2)
        return missing(k);
    if (is_one(w.v[1], "to until"))
        w.i = 1;
    text_snprintf(route, sizeof route, "%s %s", w.up[0], w.i + 1 < w.n ? w.up[w.i + 1] : "");
    if (sbx_nav_airway_find(k->s->nav, w.v[0]) == NULL) {
        tell(k, TL(lang(k), sweatbox_navcmd_no_airway), w.up[0]);
        return -1;
    }
    w.i += 2;
    if (no_more(k, &w) != 0)
        return -1;
    was = remember(k->c);
    if (settle(k->c, &was, fms_then(k->s, k->c, NULL, route, &a) != 0 || a.note[0] != '\0' ? -1 : 0) != 0) { /* a note: without the airway */
        if (fms_has_plan(k->s, k->c, &a) != 0)
            return answered(k, -1, &a);
        tell(k, TL(lang(k), sweatbox_navcmd_not_along), w.up[0], w.up[w.i - 1]);
        return -1;
    }
    return answered(k, 0, &a);
}

/* The plan it has filed. 0, or -1 and it was said why. */
static int filed_plan(call *k)
{
    ac *c = k->c;
    fms_answer a = nothing();
    if (!filed_here(k))
        return 0;
    if (answered(k, fms_route(k->s, c, c->pub.route, c->pub.dep, c->pub.arr, &a), &a) != 0)
        return -1;
    fms_destination(c);
    return 0;
}

/* What was said for the name in the plan: all of it, or without the runway behind it ("LUMI2" for LUMI2R). */
static int same_procedure(const char *its, const char *said)
{
    size_t n = strlen(said), i;
    if (n < 4u || n > strlen(its) || strlen(its) - n > 2u)
        return 0;
    for (i = 0; i < n; i++)
        if (upper(its[i]) != upper(said[i]))
            return 0;
    return 1;
}

/* "Descend via the NAME arrival": 1 and past it when that is what its plan has, 0 when it is no name of a procedure; else it says
 * what the plan has, -1. */
static int own_procedure(call *k, words *w, int kind)
{
    const fplan *p = k->c->plan;
    const char *z = now(w), *sid = p != NULL ? p->sid : "", *star = p != NULL ? p->star : "";
    char other[WORD_CAP];
    size_t n = strlen(z);
    if (n < 4u || z[0] < 'a' || z[0] > 'z' || strcspn(z, "0123456789") == n)
        return 0;
    if ((kind != 'A' && same_procedure(sid, z)) || (kind != 'D' && same_procedure(star, z))) {
        w->i++;
        return 1;
    }
    copy_str(other, sizeof other, name(w));
    if (kind != 0 && (z[1] < 'a' || z[1] > 'z' || (z[0] == 'f' && z[1] == 'l'))) /* FL240 */
        return 0;
    if (kind == 0 && froute_is(k->s, k->s->f->apt.icao, other, NULL) == 0 && (p == NULL || froute_is(k->s, p->arr, other, NULL) == 0))
        return 0;
    if (kind == 'D' || (kind == 0 && star[0] == '\0')) {
        if (sid[0] != '\0')
            tell(k, TL(lang(k), sweatbox_navcmd_other_sid), sid, other, other);
        else
            tell(k, TL(lang(k), sweatbox_navcmd_not_its_sid), other);
    } else if (star[0] != '\0')
        tell(k, TL(lang(k), sweatbox_navcmd_other_star), star, other, other);
    else
        tell(k, TL(lang(k), sweatbox_navcmd_not_its_star), other);
    return -1;
}

static int do_rejoin(call *k)
{
    fms_answer a = nothing();
    ac *c = k->c;
    words w;
    ac was;
    const char *fix = NULL;
    int rc = 0;
    split(&w, k->args);
    skip(&w, "at to via direct dct own nav navigation flight plan route the");
    if (w.i < w.n && (rc = own_procedure(k, &w, 0)) != 0) { /* "resume the LUMI2 arrival" */
        if (rc < 0)
            return -1;
        rc = 0;
        skip(&w, "arrival departure sid star");
    }
    if (w.i < w.n) {
        fix = name(&w);
        w.i++;
        if (no_more(k, &w) != 0)
            return -1;
    }
    was = remember(c);
    if (c->plan == NULL)
        rc = filed_plan(k);
    if (rc == 0)
        rc = answered(k, fms_rejoin(k->s, c, fix, &a), &a);
    if (settle(c, &was, rc) != 0)
        return -1;
    c->dep_hdg = -1.0;
    return 0;
}

/* Everything to the pilot: the route it has filed, not one that it was given since, with its altitudes and speeds. */
static int do_asfiled(call *k)
{
    fms_answer a = nothing();
    ac *c = k->c;
    ac was;
    int rc;
    if (c->plan == NULL && !filed_here(k))
        return NO(k, sweatbox_navcmd_nothing_filed);
    was = remember(c);
    rc = filed_plan(k);
    if (rc == 0 && c->pub.on_ground)
        fit_departure(k, k->c->pub.runway);
    if (rc == 0)
        rc = answered(k, fms_as_filed(k->s, c, &a), &a);
    return settle(c, &was, rc);
}

static int do_int(call *k)
{
    fms_answer a = nothing();
    words w;
    double crs;
    const char *fix;
    int out = 0;
    split(&w, k->args);
    skip(&w, "the course");
    fix = name(&w);
    w.i++;
    skip(&w, "course inbound");
    if (fix[0] == '\0' || w.i >= w.n)
        return missing(k);
    if (is_runway(fix) || course(&w, &crs) != 0)
        return NO(k, sweatbox_fms_which_course);
    if (take(&w, "out outbound from"))
        out = 1;
    else
        skip(&w, "in inbound to");
    if (no_more(k, &w) != 0)
        return -1;
    return answered(k, fms_join(k->s, k->c, fix, crs, out, &a), &a);
}

static int do_radial(call *k)
{
    fms_answer a = nothing();
    words w;
    double r;
    const char *fix;
    int out = -1, rc;
    split(&w, k->args);
    skip(&w, "the");
    fix = name(&w);
    w.i++;
    skip(&w, "radial r");
    if (fix[0] == '\0' || w.i >= w.n)
        return missing(k);
    if (course(&w, &r) != 0) {
        tell(k, TL(lang(k), sweatbox_navcmd_which_radial), k->cmd->example);
        return -1;
    }
    skip(&w, "radial");
    if (take(&w, "out outbound from"))
        out = 1;
    else if (take(&w, "in inbound to"))
        out = 0;
    if (no_more(k, &w) != 0)
        return -1;
    if (out < 0) { /* the way it is going */
        double e = fabs(sbx_angle(heading_true(k, r), air_way(k->c)));
        out = e <= 90.0;
        rc = answered(k, fms_join(k->s, k->c, fix, out ? r : sbx_norm360(r + 180.0), out, &a), &a);
        if (rc == 0)
            tell(k, out ? TL(lang(k), sweatbox_navcmd_radial_out) : TL(lang(k), sweatbox_navcmd_radial_in), rounded(r), fix);
        return rc;
    }
    return answered(k, fms_join(k->s, k->c, fix, out ? r : sbx_norm360(r + 180.0), out, &a), &a);
}

static int do_offset(call *k)
{
    fms_answer a = nothing();
    words w;
    double nm = -1.0;
    int side = 0;
    const char *unit;
    split(&w, k->args);
    if (w.n == 0)
        return missing(k);
    if (take(&w, "off none cancel 0")) {
        if (no_more(k, &w) != 0)
            return -1;
        return answered(k, fms_offset(k->s, k->c, 0.0, &a), &a);
    }
    for (; w.i < w.n; w.i++) {
        const char *z = now(&w);
        double v;
        if (is_one(z, "of route the " MILES))
            continue;
        if (side_word(z) != 0)
            side = side_word(z);
        else if (number(z, &v, &unit) == 0 && v > 0.0 && (*unit == '\0' || is_one(unit, MILES) || side_word(unit) != 0)) {
            nm = v;
            if (side_word(unit) != 0)
                side = side_word(unit);
        } else
            return no_more(k, &w);
    }
    if (nm <= 0.0 || side == 0)
        return missing(k);
    return answered(k, fms_offset(k->s, k->c, side * nm, &a), &a);
}

static int do_arc(call *k)
{
    fms_answer a = nothing();
    words w;
    double nm = -1.0, until = -1.0, v;
    int side = 0;
    const char *fix = "", *unit;
    split(&w, k->args);
    if (w.n == 0)
        return missing(k);
    for (; w.i < w.n; w.i++) {
        const char *z = now(&w);
        if (is_one(z, "dme arc of the turn " MILES))
            continue;
        if (is_one(z, "until til to radial")) {
            w.i++;
            skip(&w, "the radial");
            if (course(&w, &until) != 0) {
                tell(k, TL(lang(k), sweatbox_navcmd_which_radial), k->cmd->example);
                return -1;
            }
            w.i--;
        } else if (side == 0 && side_word(z) != 0)
            side = side_word(z);
        else if (nm < 0.0 && number(z, &v, &unit) == 0 && v > 0.0 && (*unit == '\0' || is_one(unit, MILES)))
            nm = v;
        else if (fix[0] == '\0' && number(z, &v, &unit) != 0)
            fix = name(&w);
        else
            return no_more(k, &w);
    }
    if (nm < 0.0 || fix[0] == '\0')
        return missing(k);
    if (side == 0)
        return NO(k, sweatbox_navcmd_arc_side);
    return answered(k, fms_arc(k->s, k->c, fix, nm, side, until, &a), &a);
}

static int do_depart(call *k)
{
    fms_answer a = nothing();
    words w;
    double hdg;
    const char *fix;
    split(&w, k->args);
    fix = name(&w);
    w.i++;
    skip(&w, "heading hdg on fh");
    if (fix[0] == '\0' || w.i >= w.n)
        return missing(k);
    if (course(&w, &hdg) != 0) {
        tell(k, TL(lang(k), sweatbox_refused_heading), "depart dub");
        return -1;
    }
    if (no_more(k, &w) != 0)
        return -1;
    return answered(k, fms_depart(k->s, k->c, fix, hdg, &a), &a);
}

static int do_skipfix(call *k)
{
    fms_answer a = nothing();
    words w;
    split(&w, k->args);
    if (w.n == 0)
        return missing(k);
    if (w.n > 1) {
        w.i = 1;
        return no_more(k, &w);
    }
    return answered(k, fms_skip(k->s, k->c, name(&w), &a), &a);
}

/* ---- procedures ------------------------------------------------------------------------------------ */

/* Procedures belong to the airport that it leaves (goes to): is there one? 0, or -1 and it was said how to give it one. */
static int has_airport(call *k, int arr)
{
    const ac *c = k->c;
    const sbx_cmd *fp;
    if (c->plan != NULL ? (arr ? c->plan->arr : c->plan->dep)[0] != '\0' : (arr ? c->pub.arr : c->pub.dep)[0] != '\0')
        return 0;
    if (c->plan == NULL && arr != c->pub.on_ground) /* then it is the airport of the session */
        return 0;
    fp = sbx_cmd_find("fp", 2);
    tell(k, arr ? TL(lang(k), sweatbox_navcmd_no_destination) : TL(lang(k), sweatbox_navcmd_no_departure), fp != NULL ? fp->example : "fp");
    return -1;
}

static int procedure(call *k, int star)
{
    fms_answer a = nothing(), filed = nothing();
    words w;
    int rc;
    char rw[4] = "", v, name[WORD_CAP], trans[WORD_CAP] = "", went[8];
    const char *id = NULL;
    split(&w, k->args);
    skip(&w, "the departure arrival sid star");
    if (w.i >= w.n)
        return missing(k);
    copy_str(name, sizeof name, now(&w));
    for (w.i++; w.i < w.n; w.i++) {
        const char *z = now(&w);
        if (is_one(z, "departure arrival transition runway rwy for via"))
            continue;
        if (rw[0] == '\0' && runway_word(z, rw, &v) && v == '\0')
            continue;
        if (trans[0] == '\0')
            copy_str(trans, sizeof trans, z);
        else
            return no_more(k, &w);
    }
    if (k->c->pub.on_ground)
        plan_filed(k, 1, &filed);
    if (has_airport(k, star) != 0)
        return -1;
    goes_to(k->c, went);
    /* "LUMIX LUMI1R": an arrival is said with the transition in front */
    if (trans[0] != '\0' && strchr(name, '.') == NULL && froute_find(k->s, here(k), star ? SBX_NP_STAR : SBX_NP_SID, name) == NULL &&
        (id = froute_find(k->s, here(k), star ? SBX_NP_STAR : SBX_NP_SID, trans)) != NULL) {
        copy_str(trans, sizeof trans, name);
        copy_str(name, sizeof name, id);
    }
    if (star)
        rc = fms_star(k->s, k->c, name, trans[0] ? trans : NULL, rw[0] ? rw : NULL, &a);
    else
        rc = fms_sid(k->s, k->c, name, trans[0] ? trans : NULL, rw[0] ? rw : NULL, &a);
    if (rc == 0 && filed.note[0] != '\0')
        tell(k, "%s", filed.note);
    if (answered(k, rc, &a) != 0)
        return -1;
    if (star && !k->c->pub.on_ground)
        say_destination(k, went);
    return 0;
}

static int do_sid(call *k) { return procedure(k, 0); }
static int do_star(call *k) { return procedure(k, 1); }

static int do_rwy(call *k)
{
    fms_answer a = nothing();
    words w;
    char rw[4], v;
    split(&w, k->args);
    skip(&w, "runway rwy to");
    if (w.i >= w.n)
        return missing(k);
    if (!runway_word(now(&w), rw, &v) || v != '\0') {
        tell(k, TL(lang(k), sweatbox_refused_runway), w.v[w.i]);
        return -1;
    }
    w.i++;
    if (obey_in_circuit(k->c)) {
        rwview rv;
        int side = 0;
        skip(&w, "make");
        if (w.i < w.n && is_one(now(&w), "l left r right"))
            side = w.v[w.i++][0] == 'l' ? -1 : 1;
        skip(&w, "hand closed traffic pattern");
        if (no_more(k, &w) != 0)
            return -1;
        if (rw_find(&k->s->f->g, rw, &rv) != 0) {
            tell(k, TL(lang(k), sweatbox_refused_runway), rw);
            return -1;
        }
        return obey_circuit(k, &rv, side);
    }
    if (no_more(k, &w) != 0)
        return -1;
    if (!k->c->pub.on_ground && has_airport(k, 1) != 0)
        return -1;
    if (k->s->named && !k->c->pub.on_ground && fms_not_here(k->s, k->c->plan)) {
        tell(k, TL(lang(k), sweatbox_navcmd_rwy_elsewhere), k->icao, k->c->plan->arr);
        return -1;
    }
    if (on_final(k->c) || fms_on_glide(k->s, k->c)) { /* not back to where another approach begins, if that one is beside it */
        ac *c = k->c;
        rwview its, other;
        if (c->plan != NULL && c->plan->app[0] != '\0' && rw_find(&k->s->f->g, obey_lands_at(k->s, c), &its) == 0 &&
            rw_find(&k->s->f->g, rw, &other) == 0 && fabs(sbx_angle(its.course, other.course)) < 15.0)
            return answered(k, fms_sidestep(k->s, c, rw, &a), &a);
    }
    return answered(k, fms_runway(k->s, k->c, rw, &a), &a);
}

typedef struct {
    call *k;
    size_t n, most;
} lines;

static void a_line(void *ud, const char *line)
{
    lines *l = ud;
    if (l->n++ < l->most)
        obey_say(l->k, line);
}

static int do_procs(call *k)
{
    words w;
    char rw[4] = "", v;
    int kind = 0;
    rwview rv;
    lines l;
    split(&w, k->args);
    for (; w.i < w.n; w.i++) {
        const char *z = now(&w);
        if (is_one(z, "sid sids departure departures dep"))
            kind = SBX_NP_SID;
        else if (is_one(z, "star stars arrival arrivals arr"))
            kind = SBX_NP_STAR;
        else if (is_one(z, "app apps approach approaches"))
            kind = SBX_NP_APPROACH;
        else if (is_one(z, "runway rwy for"))
            continue;
        else if (rw[0] != '\0' || !runway_word(z, rw, &v) || v != '\0')
            return no_more(k, &w);
    }
    if (rw[0] != '\0' && rw_find(&k->s->f->g, rw, &rv) != 0) {
        tell(k, TL(lang(k), sweatbox_refused_runway), rw);
        return -1;
    }
    l.k = k;
    l.n = 0;
    l.most = LIST_LINES;
    if (fms_procedures(k->s, NULL, kind, rw[0] != '\0' ? rw : NULL, a_line, &l) == 0)
        return NO(k, sweatbox_navcmd_no_procedures);
    if (l.n > l.most)
        tell(k, TNL(lang(k), sweatbox_navcmd_more_procedures, l.n - l.most), (unsigned)(l.n - l.most));
    return 0;
}

/* ---- approaches -------------------------------------------------------------------------------------- */

typedef struct {
    char name[40];           /* "ils z 28l", "28L", "" */
    char rw[4];              /* it was only a runway */
    char from[WORD_CAP];     /* a transition, a fix, "VECTORS", "" */
    char circle[4];
    int kind;                /* a kind of approach was said */
    int said_from;           /* "from", "via": what follows is a fix */
    int straight;
} wanted;

#define KIND_WORDS "ils igs gls loc localizer lda sdf rnav rnp gps gnss lpv vor ndb tacan tcn fms vor/dme vordme ndb/dme " \
                   "rnav(gps) rnav(rnp) rnp(ar) rnp-ar"

/* "ils28l", "vor-a", "rnavz10r": a kind and what is behind it. */
static int kind_and_more(const char *z)
{
    static const char *const K[] = {"ils", "igs", "gls", "loc", "lda", "sdf", "rnav", "rnp", "gps", "gnss", "lpv", "vor", "ndb"};
    size_t i;
    for (i = 0; i < sizeof K / sizeof *K; i++) {
        size_t n = strlen(K[i]);
        if (strncmp(z, K[i], n) == 0) {
            const char *r = z + n;
            char rw[4], v;
            if (r[0] == '-' && r[1] >= 'a' && r[1] <= 'z' && r[2] == '\0')
                return 1;
            r += *r == '-';
            r += *r >= 'a' && *r <= 'z' && ((r[1] >= '0' && r[1] <= '9') || r[1] == '-');
            r += *r == '-';
            if (runway_word(r, rw, &v))
                return 1;
        }
    }
    return 0;
}

int nav_reads_place(const char *z)
{
    char rw[4], v;
    return ((z[0] == '@' || z[0] == '-') && z[1] != '\0') || runway_word(z, rw, &v) || kind_and_more(z) || is_one(z, KIND_WORDS) ||
           (z[0] >= 'a' && z[0] <= 'z' && runway_word(z + 1, rw, &v)); /* "i28l", as `procs` lists them */
}

static const char *its_airport(const call *k, const char *approach) { return k->home ? k->s->f->apt.icao : fapp_airport(k->s, k->c, approach); }

/* The words of an approach, in any order: "ils 28l", "28l ils", "rnav z 10r from dub", "vor a circle 34". Or as `procs` lists them, with
 * a transition: "r28lz dub". tells 0: only a try, nothing is said. */
static int read_approach(call *k, words *w, wanted *o, int tells)
{
    char kind[16] = "", rw[4] = "", letter = '\0', v, whole[WORD_CAP] = "";
    const char *id = NULL, *apt = NULL;
    memset(o, 0, sizeof *o);
    for (; w->i < w->n; w->i++) {
        const char *z = now(w);
        if (id != NULL && o->from[0] == '\0' && fapp_enters(k->s, apt, id, z) && !(w->i + 1 < w->n && fapp_enters(k->s, apt, id, after(w, 1)))) {
            copy_str(o->from, sizeof o->from, name(w)); /* whatever else that word can mean */
            continue;
        }
        if (id == NULL && whole[0] == '\0' && kind[0] == '\0' && rw[0] == '\0' && k->s->nav != NULL) {
            apt = its_airport(k, z);
            if (froute_is(k->s, apt, name(w), NULL) == SBX_NP_APPROACH && (id = fapp_find(k->s, apt, z)) != NULL) {
                copy_str(whole, sizeof whole, z);
                continue;
            }
        }
        if (is_one(z, "via from at over")) {
            o->said_from = 1;
            continue;
        }
        if (is_one(z, "the approach app runway rwy cleared for to dme in rwy landing land"))
            continue;
        if (is_one(z, "straight straightin straight-in si")) {
            o->straight = 1;
        } else if (z[0] == 'v' && z[1] == '\0' && kind[0] != '\0' && rw[0] == '\0' && letter == '\0' && is_runway(after(w, 1))) {
            letter = 'V'; /* "ils v 28l" */
        } else if (is_one(z, "vectors vector vec vectored v")) {
            copy_str(o->from, sizeof o->from, "VECTORS");
        } else if (is_one(z, "circle circling")) {
            w->i++;
            skip(w, "to runway rwy");
            if (!runway_word(now(w), o->circle, &v) || v != '\0')
                return tells ? missing(k) : -1;
        } else if (is_one(z, KIND_WORDS) && kind[0] == '\0') {
            size_t n = strcspn(z, "/(-");
            copy_str(kind, n + 1u < sizeof kind ? n + 1u : sizeof kind, strcmp(z, "localizer") == 0 ? "loc" : z);
        } else if (rw[0] == '\0' && whole[0] == '\0' && runway_word(z, rw, &v)) {
            if (v != '\0')
                letter = v;
        } else if (z[1] == '\0' && z[0] >= 'a' && z[0] <= 'z' && letter == '\0' && id == NULL) {
            letter = upper(z[0]);
        } else if (whole[0] == '\0' && rw[0] == '\0' &&
                   (kind_and_more(z) || fapp_find(k->s, its_airport(k, z), z) != NULL)) {
            copy_str(whole, sizeof whole, z);
        } else if (o->from[0] == '\0') {
            copy_str(o->from, sizeof o->from, name(w));
        } else
            return tells ? no_more(k, w) : -1;
    }
    o->kind = kind[0] != '\0' || whole[0] != '\0' || letter != '\0';
    if (whole[0] != '\0' && letter != '\0') /* "ils28l z" */
        text_snprintf(o->name, sizeof o->name, "%s%c", whole, letter);
    else if (whole[0] != '\0')
        copy_str(o->name, sizeof o->name, whole);
    else if (rw[0] != '\0' && !o->kind) {
        copy_str(o->name, sizeof o->name, rw);
        copy_str(o->rw, sizeof o->rw, rw);
    } else if (rw[0] != '\0' && kind[0] == '\0')
        text_snprintf(o->name, sizeof o->name, "%s%c", rw, letter);
    else if (rw[0] != '\0' && letter != '\0')
        text_snprintf(o->name, sizeof o->name, "%s %c %s", kind, letter, rw);
    else if (rw[0] != '\0')
        text_snprintf(o->name, sizeof o->name, "%s %s", kind, rw);
    else if (kind[0] != '\0' && letter != '\0')
        text_snprintf(o->name, sizeof o->name, "%s-%c", kind, letter);
    else if (kind[0] != '\0')
        copy_str(o->name, sizeof o->name, kind);
    return 0;
}

static int approach_words(call *k, words *w, wanted *o)
{
    if (k->s->nav != NULL && w->n - w->i > 1) {
        /* The last word is a fix of the approach that is said before it: that, whatever else it can mean: there are fixes TO, V and
         * LAND. But a letter that makes the name of another approach belongs to the name. */
        words less = *w;
        const char *last = w->v[w->n - 1], *id = NULL, *apt;
        less.n--;
        if (read_approach(k, &less, o, 0) == 0 && o->name[0] != '\0' && o->from[0] == '\0') {
            apt = its_airport(k, o->name);
            id = fapp_find(k->s, apt, o->name);
            if (id != NULL && fapp_enters(k->s, apt, id, last)) {
                words all = *w;
                wanted with;
                if (last[1] == '\0' && last[0] != 'v' && read_approach(k, &all, &with, 0) == 0 && with.from[0] == '\0' &&
                    fapp_find(k->s, its_airport(k, with.name), with.name) != NULL) {
                    *o = with;
                } else
                    copy_str(o->from, sizeof o->from, w->up[w->n - 1]);
                w->i = w->n;
                return 0;
            }
        }
    }
    return read_approach(k, w, o, 1);
}

/* NAME, NAME TRANSITION, NAME.TRANSITION, and of an arrival TRANSITION.NAME: as `procs` and the route show them; an approach also as
 * people say it. */
static int do_chart(call *k)
{
    fms_answer a = nothing();
    const char *apt = k->s->f->apt.icao, *trans = NULL, *id;
    char one[WORD_CAP], two[WORD_CAP] = "";
    lines l;
    words w;
    wanted o;
    if (k->args[0] == '\0')
        return missing(k);
    if (k->s->nav == NULL)
        return NO(k, sweatbox_fms_no_data);
    l.k = k;
    l.n = 0;
    l.most = 200;
    split(&w, k->args);
    copy_str(one, sizeof one, name(&w));
    if (w.n == 1 && strchr(one, '.') != NULL) {
        char *dot = strchr(one, '.');
        copy_str(two, sizeof two, dot + 1);
        *dot = '\0';
    } else if (w.n == 2)
        copy_str(two, sizeof two, w.up[1]);
    if (w.n <= 2) { /* exactly as they are called */
        if (froute_is(k->s, apt, one, two[0] != '\0' ? two : NULL))
            return answered(k, fms_chart(k->s, apt, one, two, a_line, &l, &a), &a);
        if (two[0] != '\0' && froute_is(k->s, apt, two, one))
            return answered(k, fms_chart(k->s, apt, two, one, a_line, &l, &a), &a);
    }
    if (approach_words(k, &w, &o) != 0)
        return -1;
    id = o.name[0] != '\0' ? o.name : one;
    if (o.name[0] != '\0' || two[0] == '\0') {
        trans = o.name[0] != '\0' && strcmp(o.from, "VECTORS") != 0 ? o.from : NULL;
        if (fapp_find(k->s, apt, id) == NULL && k->c != NULL && fapp_find(k->s, here(k), id) != NULL)
            apt = here(k); /* the one that it expects at its destination */
    } else if (froute_find(k->s, apt, SBX_NP_SID, one) != NULL || froute_find(k->s, apt, SBX_NP_STAR, one) != NULL)
        trans = two; /* another issue of it */
    else if (froute_find(k->s, apt, SBX_NP_STAR, two) != NULL) {
        id = two;
        trans = one;
    }
    {
        char big[40];
        copy_upper(big, sizeof big, id);
        return answered(k, fms_chart(k->s, apt, big, trans, a_line, &l, &a), &a);
    }
}

/* Which approach it has taken and from where, when that was not all said. */
static void say_approach(call *k, int cleared)
{
    const ac *c = k->c;
    const fplan *p = c->plan;
    char name[24], from[16] = "";
    size_t i;
    sbx_app_words(name, sizeof name, p->app_type, p->app, p->rwy_arr);
    if (c->fms.join) {
        if (fapp_leads(c))
            tell(k, TL(lang(k), sweatbox_navcmd_app_vectors), name);
        else
            tell(k, TL(lang(k), sweatbox_navcmd_app_leads_away), name, p->app);
        return;
    }
    for (i = p->app_at; i < p->n && !fleg_ends_at_fix(&p->v[i]); i++) {
    }
    if (p->app_trans[0] != '\0')
        copy_str(from, sizeof from, p->app_trans);
    else if (p->app_at > 0 && p->app_at <= p->n && fleg_ends_at_fix(&p->v[p->app_at - 1u]) && (int)p->app_at > c->fms.leg)
        fleg_name(&p->v[p->app_at - 1u], from, sizeof from);
    else if (i < p->n)
        fleg_name(&p->v[i], from, sizeof from);
    tell(k, cleared ? TL(lang(k), sweatbox_navcmd_app_from) : TL(lang(k), sweatbox_navcmd_app_expect), name, from);
}

/* The runway of the visual approach that it was told to expect, "" none. */
static const char *visual_expected(const ac *c) { return c->expects[0] == 'V' && c->expects[1] >= '0' && c->expects[1] <= '9' ? c->expects + 1 : ""; }

/* An approach is in its plan, or it is cleared for one: what was said before about another one is over, and so is its speed. */
static void approach_told(call *k, int cleared, const char *from)
{
    ac *c = k->c;
    c->expects[0] = c->chose[0] = '\0';
    if (c->pub.on_ground) {
        if (c->plan != NULL) {
            copy_str(c->chose, sizeof c->chose, c->plan->app);
            copy_str(c->chose_to, sizeof c->chose_to, c->plan->arr);
            copy_str(c->chose_from, sizeof c->chose_from, from);
        }
        return;
    }
    c->land_rw = 0;
    if (cleared)
        obey_speed_over(k);
}

static int put_later(call *k, const waitfor *on, uint32_t ms, const char *line);

/* In front of a runway in a command that waits: by then it may belong to another one. */
static const char *own_airport(const call *k, char out[9])
{
    out[0] = '\0';
    if (k->s->nfield > 1u)
        text_snprintf(out, 9, "%.7s/", k->s->f->apt.icao);
    return out;
}

/* To the final by sight. "Direct LUMIX, cleared visual approach runway 28L": there first, and it is told so from there. */
static int by_sight(call *k, const rwview *rv)
{
    ac *c = k->c;
    const fplan *p = c->plan;
    size_t at = (size_t)(c->fms.put > c->fms.leg ? c->fms.put - 1 : c->fms.leg);
    if (sim_same_line(k->s, &c->way_said) && c->nav == NAV_FMS && p != NULL && at < p->n && fleg_ends_at_fix(&p->v[at])) {
        waitfor on;
        char line[32], code[9];
        memset(&on, 0, sizeof on);
        on.kind = WAIT_FIX;
        copy_str(on.name, sizeof on.name, p->v[at].fix.id[0] != '\0' ? p->v[at].fix.id : p->v[at].fix.name);
        on.pos = p->v[at].fix.pos;
        on.near_nm = sbx_dist_nm(c->pub.pos, on.pos);
        on.side = 1;
        text_snprintf(line, sizeof line, "visual %s%s", own_airport(k, code), rw_name(&k->s->f->g, rv->surf, rv->end));
        return put_later(k, &on, 0, line);
    }
    if (obey_final(k, rv) != 0)
        return -1;
    obey_speed_over(k);
    return 0;
}

static int load_approach(call *k, const wanted *o, int cleared)
{
    fms_answer a = nothing(), b = nothing(), d = nothing();
    const char *name = o->name[0] != '\0' ? o->name : k->c->plan != NULL ? k->c->plan->app : "";
    char keep[40], went[8];
    ac was;
    int rc;
    copy_upper(keep, sizeof keep, name);
    goes_to(k->c, went);
    was = remember(k->c);
    rc = fms_approach(k->s, k->c, keep, o->from[0] != '\0' ? o->from : NULL, cleared, &a);
    if (rc != 0 && o->name[0] == '\0' && !o->said_from && strcmp(o->from, "VECTORS") != 0) /* one word that is nothing here */
        tell(k, TL(lang(k), sweatbox_navcmd_no_approach), o->from);
    else
        rc = answered(k, rc, &a);
    if (rc == 0 && o->straight)
        rc = answered(k, fms_straight_in(k->s, k->c, &b), &b);
    if (rc == 0 && o->circle[0] != '\0')
        rc = answered(k, fms_circle(k->s, k->c, o->circle, &d), &d);
    if (settle(k->c, &was, rc) != 0)
        return -1;
    approach_told(k, cleared, o->from);
    if (!k->c->pub.on_ground)
        k->c->dep_hdg = -1.0;
    if (o->from[0] == '\0' || o->rw[0] != '\0' || o->name[0] == '\0')
        say_approach(k, cleared);
    say_destination(k, went);
    return 0;
}

int nav_app(call *k)
{
    words w;
    wanted o;
    rwview rv;
    double v;
    char active[SBX_NAME_MAX + 1];
    ac *c = k->c;
    split(&w, k->args);
    if (approach_words(k, &w, &o) != 0)
        return -1;
    if (w.n == 0 && c->expects[0] == '\0' && (c->plan == NULL || c->plan->app[0] == '\0') && use_word(k, active) == 0) {
        split(&w, active); /* nobody said which one: the active runway */
        if (approach_words(k, &w, &o) != 0)
            return -1;
    }
    if (k->s->nav == NULL && o.rw[0] == '\0' && plain_number(w.v[0], &v) == 0) { /* no runway has that number */
        tell(k, TL(lang(k), sweatbox_refused_runway), w.v[0]);
        return -1;
    }
    if (o.name[0] == '\0' && c->expects[0] != '\0') { /* the last one it was told to expect */
        const char *visual = visual_expected(c);
        if (visual[0] != '\0' && w.n == 0 && rw_find(&k->s->f->g, visual, &rv) == 0) {
            return by_sight(k, &rv);
        }
        if (visual[0] == '\0')
            copy_str(o.name, sizeof o.name, c->expects);
    }
    if (o.name[0] == '\0') {
        if (c->plan == NULL || c->plan->app[0] == '\0') {
            if (o.from[0] == '\0')
                return w.n == 0 ? NAV_NOT : NO(k, sweatbox_fms_none_expected);
            if (k->s->nav == NULL)
                return NO(k, sweatbox_fms_no_data);
            if (o.said_from || strcmp(o.from, "VECTORS") == 0)
                return NO(k, sweatbox_fms_none_expected);
            tell(k, TL(lang(k), sweatbox_navcmd_no_approach), o.from);
            return -1;
        }
        if (o.from[0] == '\0' && !o.straight && o.circle[0] == '\0') {
            fms_answer a = nothing();
            if (answered(k, fms_clear_approach(k->s, c, &a), &a) != 0)
                return -1;
            c->dep_hdg = -1.0;
            approach_told(k, 1, "");
            say_approach(k, 1);
            return 0;
        }
        return load_approach(k, &o, 1);
    }
    if (o.rw[0] != '\0') { /* a runway: the best approach it has, or as without any data */
        int vectors = strcmp(o.from, "VECTORS") == 0;
        const char *apt = fapp_airport(k->s, c, NULL); /* the airport it is near: its runway, with or without an approach */
        int has = fapp_find(k->s, apt, o.rw) != NULL ||
                  (!(sbxt_ieq(slice_cstr(apt), k->s->f->apt.icao) && rw_find(&k->s->f->g, o.rw, &rv) == 0) && fapp_find(k->s, fapp_airport(k->s, c, o.rw), o.rw) != NULL);
        if (!has || (c->pub.rules == 'V' && (o.from[0] == '\0' || vectors))) {
            if (o.from[0] != '\0' && !vectors)
                return k->s->nav == NULL ? NO(k, sweatbox_fms_no_data) : load_approach(k, &o, 1);
            if (rw_find(&k->s->f->g, o.rw, &rv) != 0) {
                tell(k, TL(lang(k), sweatbox_refused_runway), o.rw);
                return -1;
            }
            if (k->s->nav != NULL && c->pub.rules != 'V')
                tell(k, TL(lang(k), sweatbox_navcmd_app_none), o.rw);
            return by_sight(k, &rv);
        }
    }
    if (k->s->nav == NULL)
        return NO(k, sweatbox_fms_no_data);
    return load_approach(k, &o, 1);
}

/* "Expect vectors ILS 28L": news for the pilot. It stays on its way until it is told something, and knows then which one. */
static int expect_vectors(call *k, const wanted *o)
{
    ac *c = k->c;
    const char *name = o->name[0] != '\0' ? o->name : c->plan != NULL ? c->plan->app : "", *apt = its_airport(k, name), *id = fapp_find(k->s, apt, name);
    char words_of[24], big[40];
    if (name[0] == '\0')
        return NO(k, sweatbox_fms_which_approach);
    if (id == NULL) {
        copy_upper(big, sizeof big, name);
        tell(k, TL(lang(k), sweatbox_fms_no_approach), apt, big);
        return -1;
    }
    copy_str(c->expects, sizeof c->expects, id);
    fapp_words(k->s, apt, id, words_of, sizeof words_of);
    tell(k, TL(lang(k), sweatbox_navcmd_expect_vectors), words_of, id);
    return 0;
}

/* "Expect visual 28R", with or without data. */
static int expect_visual(call *k, words *w)
{
    char rw[4], v;
    rwview rv;
    skip(w, "approach runway rwy app");
    if (w->i >= w->n)
        return missing(k);
    if (!runway_word(now(w), rw, &v) || v != '\0' || rw_find(&k->s->f->g, rw, &rv) != 0) {
        tell(k, TL(lang(k), sweatbox_refused_runway), now(w));
        return -1;
    }
    w->i++;
    skip(w, "approach");
    if (no_more(k, w) != 0)
        return -1;
    text_snprintf(k->c->expects, sizeof k->c->expects, "V%s", rw_name(&k->s->f->g, rv.surf, rv.end));
    tell(k, TL(lang(k), sweatbox_navcmd_expect_visual), k->c->expects + 1, k->c->expects + 1);
    return 0;
}

static int do_expect(call *k)
{
    words w;
    wanted o;
    split(&w, k->args);
    if (w.n == 0)
        return missing(k);
    if (take(&w, "visual"))
        return expect_visual(k, &w);
    if (k->s->nav == NULL)
        return NO(k, sweatbox_fms_no_data);
    if (approach_words(k, &w, &o) != 0)
        return -1;
    if (strcmp(o.from, "VECTORS") == 0)
        return expect_vectors(k, &o);
    if (o.name[0] == '\0' && (k->c->plan == NULL || k->c->plan->app[0] == '\0')) {
        if (o.from[0] == '\0' || o.said_from || strcmp(o.from, "VECTORS") == 0)
            return NO(k, sweatbox_fms_which_approach);
        tell(k, TL(lang(k), sweatbox_navcmd_no_approach), o.from);
        return -1;
    }
    return load_approach(k, &o, 0);
}

/* Position, turn, altitude, clearance. */
static int do_ptac(call *k)
{
    words w;
    wanted o;
    double hdg, alt;
    int dir = 0, rc, said;
    const char *apt, *id;
    ac was;
    split(&w, k->args);
    skip(&w, "turn fly");
    if (side_word(now(&w)) != 0)
        dir = side_word(w.v[w.i++]);
    skip(&w, "heading hdg");
    if (w.n - w.i < 2)
        return missing(k);
    if (course(&w, &hdg) != 0) {
        tell(k, TL(lang(k), sweatbox_refused_heading), "fh");
        return -1;
    }
    said = is_one(now(&w), "maintain at altitude");
    skip(&w, "maintain at altitude");
    if (said || (w.i + 1 < w.n && plain_number(now(&w), &alt) == 0) || is_one(now(&w), "fl")) {
        if (!altitude(k, &w, &alt))
            return NO(k, sweatbox_refused_altitude);
    } else { /* "turn left heading 250, cleared ILS 28L": it stays that high. "F70" is an altitude too */
        words more = w;
        if (w.i + 1 < w.n && fapp_find(k->s, fapp_airport(k->s, k->c, now(&w)), now(&w)) == NULL && !is_one(now(&w), KIND_WORDS) && altitude(k, &more, &alt))
            w = more;
        else
            alt = -1.0;
    }
    skip(&w, "until established");
    if (approach_words(k, &w, &o) != 0)
        return -1;
    if (o.name[0] == '\0')
        return missing(k);
    apt = fapp_airport(k->s, k->c, o.name);
    id = fapp_find(k->s, apt, o.name);
    if (id == NULL || (o.from[0] != '\0' && strcmp(o.from, "VECTORS") != 0 && !fapp_enters(k->s, apt, id, o.from))) { /* before anything has changed */
        char big[40];
        copy_upper(big, sizeof big, o.name);
        if (id == NULL)
            tell(k, TL(lang(k), sweatbox_fms_no_approach), apt, big);
        else
            tell(k, TL(lang(k), sweatbox_fms_no_transition), id, o.from);
        return -1;
    }
    /* "5 miles from FIX, turn left heading 250...": the fix says where it is. It joins from its heading */
    copy_str(o.from, sizeof o.from, "VECTORS");
    was = remember(k->c);
    rc = obey_turn(k, heading_true(k, hdg), dir);
    if (rc == 0 && alt >= 0.0)
        rc = obey_altitude(k, alt);
    if (rc == 0)
        rc = load_approach(k, &o, 1);
    return settle(k->c, &was, rc);
}

static int one_runway(call *k, words *w, char rw[4]) /* 0, -1 refused */
{
    wanted o;
    char v;
    if (approach_words(k, w, &o) != 0)
        return -1;
    if (o.rw[0] != '\0') {
        copy_str(rw, 4, o.rw);
        return 0;
    }
    if (o.name[0] != '\0') { /* "ils28l": the runway of it */
        const char *z = o.name + strcspn(o.name, "0123456789");
        if (runway_word(z, rw, &v))
            return 0;
    }
    return missing(k);
}

static int do_loc(call *k)
{
    fms_answer a = nothing();
    words w;
    char rw[4] = "", active[SBX_NAME_MAX + 1];
    split(&w, k->args);
    if (w.n == 0 && (k->c->plan == NULL || k->c->plan->rwy_arr[0] == '\0') && use_word(k, active) == 0)
        split(&w, active);
    if (w.n > 0 ? one_runway(k, &w, rw) != 0 : k->c->plan == NULL || k->c->plan->rwy_arr[0] == '\0')
        return w.n > 0 ? -1 : missing(k);
    return answered(k, fms_localizer(k->s, k->c, rw[0] != '\0' ? rw : NULL, &a), &a);
}

static int do_capp(call *k)
{
    fms_answer a = nothing();
    if (k->args[0] != '\0') { /* elsewhere this word means the opposite */
        tell(k, TL(lang(k), sweatbox_navcmd_capp_name), k->args);
        return -1;
    }
    return answered(k, fms_cancel_approach(k->s, k->c, &a), &a);
}

/* So far it has to stay behind another one on final. */
double room_nm(const ac *front, const ac *c)
{
    static const char W[] = "SMLH";
    const char *f = strchr(W, front->t->weight), *b = strchr(W, c->t->weight);
    int heavier = (int)((f != NULL ? f - W : 2) - (b != NULL ? b - W : 2));
    return front->t->weight == 'H' ? 4.0 + (heavier > 0 ? 1.0 : 0.0) : front->t->weight == 'S' && c->t->weight == 'S' ? 1.5 : 3.0;
}

/* Miles from a runway's threshold, for one that is on its way to it; < 0: landed. */
static double to_go_nm(const sbx_sim *s, const ac *c, const rwview *rv)
{
    (void)s;
    if (c->pub.on_ground)
        return -1.0;
    return sbx_xy_dist(c->p, rw_at(rv, rv->thr, 0.0)) / NM_FT;
}

/* Is there room behind the other one, on its way to that runway? */
static int has_room(sbx_sim *s, const ac *c, const char *callsign, const char *runway)
{
    const ac *o = sim_find(s, callsign);
    rwview rv;
    if (o == NULL || o->pub.on_ground || !sim_same_field(o, c) || rw_find(&s->f->g, runway, &rv) != 0)
        return 1;
    /* a turn to the final makes its own way longer */
    return to_go_nm(s, c, &rv) + fabs(sbx_angle(air_way(c), rv.course)) / 180.0 * 3.0 >= to_go_nm(s, o, &rv) + room_nm(o, c);
}

static int do_visual(call *k)
{
    words w;
    rwview rv;
    char rw[4], v, line[24], code[9], active[SBX_NAME_MAX + 1];
    const ac *o;
    split(&w, k->args);
    skip(&w, "approach runway rwy app");
    if (w.i >= w.n) { /* the one it expects */
        const fplan *p = k->c->plan;
        copy_str(rw, sizeof rw, visual_expected(k->c)[0] != '\0' ? visual_expected(k->c) : p != NULL && !fms_not_here(k->s, p) ? p->rwy_arr : "");
        if (rw_find(&k->s->f->g, rw, &rv) != 0 && (use_word(k, active) != 0 || rw_find(&k->s->f->g, active, &rv) != 0))
            return missing(k);
        copy_str(rw, sizeof rw, rw_name(&k->s->f->g, rv.surf, rv.end));
    } else {
        if (!runway_word(now(&w), rw, &v) || v != '\0' || rw_find(&k->s->f->g, rw, &rv) != 0) {
            tell(k, TL(lang(k), sweatbox_refused_runway), now(&w));
            return -1;
        }
        w.i++;
    }
    if (take(&w, "behind follow following after traffic")) {
        char cs[WORD_CAP];
        waitfor on;
        copy_str(cs, sizeof cs, name(&w));
        w.i++;
        o = cs[0] != '\0' ? sim_find(k->s, cs) : NULL;
        if (o == NULL || o == k->c) {
            tell(k, TL(lang(k), sweatbox_navcmd_no_leader), cs);
            return -1;
        }
        if (no_more(k, &w) != 0)
            return -1;
        if (o->pub.on_ground) {
            tell(k, TL(lang(k), sweatbox_navcmd_leader_down), o->pub.callsign);
        } else if (!has_room(k->s, k->c, o->pub.callsign, rw)) {
            memset(&on, 0, sizeof on);
            on.kind = WAIT_ROOM;
            copy_str(on.name, sizeof on.name, o->pub.callsign);
            text_snprintf(line, sizeof line, "visual %s%s", own_airport(k, code), rw);
            if (sim_later(k->s, k->id, UINT32_MAX, line, 0) != 0)
                return NO(k, sweatbox_refused_too_many_wait);
            k->s->st.l[k->s->st.nl - 1u].on = on;
            tell(k, TL(lang(k), sweatbox_navcmd_behind), o->pub.callsign);
            return 0;
        }
    }
    if (no_more(k, &w) != 0)
        return -1;
    return by_sight(k, &rv);
}

static int do_circle(call *k)
{
    fms_answer a = nothing();
    words w;
    char rw[4];
    split(&w, k->args);
    skip(&w, "to land");
    if (w.i >= w.n)
        return missing(k);
    if (k->c->plan == NULL)
        return NO(k, sweatbox_fms_none_expected);
    if (one_runway(k, &w, rw) != 0)
        return -1;
    return answered(k, fms_circle(k->s, k->c, rw, &a), &a);
}

static int do_sidestep(call *k)
{
    fms_answer a = nothing();
    words w;
    char rw[4];
    split(&w, k->args);
    if (w.n == 0)
        return missing(k);
    if (k->c->plan == NULL)
        return NO(k, sweatbox_fms_none_expected);
    if (one_runway(k, &w, rw) != 0)
        return -1;
    return answered(k, fms_sidestep(k->s, k->c, rw, &a), &a);
}

static int do_missed(call *k)
{
    fms_answer a = nothing();
    if (k->args[0] != '\0')
        return missing(k);
    return answered(k, fms_missed(k->s, k->c, &a), &a);
}

int nav_ga(call *k)
{
    ac *c = k->c;
    words w;
    double hdg = -1.0, alt = -1.0, v;
    rwview rv;
    int final = on_final(c) || (c->nav == NAV_PATH && c->leg == SBX_ST_FINAL), rh = 0, dir = 0;
    int along = c->nav == NAV_FMS && fms_can_miss(c);
    split(&w, k->args);
    if (w.n == 0) {
        fms_answer a = nothing();
        return along && !final ? answered(k, fms_missed(k->s, c, &a), &a) : NAV_NOT;
    }
    if (!final && !along)
        return NAV_NOT; /* it is not on final, as always */
    for (; w.i < w.n;) {
        if (take(&w, "fly heading hdg fh climb and maintain to the cm runway"))
            continue;
        if (take(&w, "rh"))
            rh = 1;
        else if (dir == 0 && hdg < 0.0 && side_word(now(&w)) != 0)
            dir = side_word(w.v[w.i++]);
        else if (hdg < 0.0 && !rh && plain_number(now(&w), &v) == 0 && v >= 0.0 && v <= 360.0) {
            hdg = v;
            w.i++;
        } else if (alt >= 0.0 || !altitude(k, &w, &alt))
            return no_more(k, &w);
    }
    if (alt >= 0.0 && alt < sim_field(k->s) + 300.0) {
        tell(k, TL(lang(k), sweatbox_refused_below_field), alt, sim_field(k->s));
        return -1;
    }
    if (dir != 0 && hdg < 0.0) {
        tell(k, TL(lang(k), sweatbox_refused_heading), "ga");
        return -1;
    }
    if (hdg < 0.0 && !rh) { /* only an altitude: the usual way, that high */
        if (alt < 0.0)
            return missing(k);
        if (along && !final) {
            fms_answer a = nothing();
            if (answered(k, fms_missed(k->s, c, &a), &a) != 0)
                return -1;
        } else
            pattern_go_around(k->s, c, AROUND_TOLD);
        c->hold_alt = alt;
        return 0;
    }
    if (ground_rolling_view(k->s, c, &rv) == 0)
        v = rv.course;
    else
        v = air_dir(c);
    pattern_leave(c);
    fms_told_speed(c);
    c->fms.cleared = 0;
    c->hold_kt = 0.0;
    fly_heading(c, v, 0);
    fms_told_altitude(c, alt >= 0.0 ? alt : initial_climb(k->s, c)); /* its approach does not lead it any more */
    c->told_hdg = 1;
    c->pub.st = SBX_ST_DEPARTING;
    c->dep_hdg = rh ? -1.0 : heading_true(k, hdg); /* turns once it is high enough */
    c->dep_turn = dir;
    return 0;
}

/* ---- holds -------------------------------------------------------------------------------------------- */

/* "north", "ne": the side of the fix on which it holds; the course to the fix is the other way. */
static double side_of_fix(const char *z)
{
    static const char *const D[8] = {"n north", "ne northeast north-east", "e east", "se southeast south-east",
                                     "s south", "sw southwest south-west", "w west", "nw northwest north-west"};
    int i;
    for (i = 0; i < 8; i++)
        if (is_one(z, D[i]))
            return i * 45.0;
    return -1.0;
}

static int hold_words(call *k, words *w, const char *fix)
{
    fms_answer a = nothing();
    fms_holding h;
    int published = 0, said = 0;
    double v;
    const char *unit;
    memset(&h, 0, sizeof h);
    h.inbound = -1.0;
    for (; w->i < w->n; w->i++) {
        const char *z = now(w);
        if (is_one(z, "as turns turn legs leg inbound course the on of hold"))
            continue;
        if (is_one(z, "published pub p")) {
            published = 1;
            continue;
        }
        said = 1;
        if (side_word(z) != 0)
            h.turn = side_word(z);
        else if (side_of_fix(z) >= 0.0)
            h.inbound = sbx_norm360(side_of_fix(z) + 180.0);
        else if (strcmp(z, "radial") == 0) {
            w->i++;
            if (course(w, &v) != 0)
                return no_more(k, w) != 0 ? -1 : missing(k);
            w->i--;
            h.inbound = sbx_norm360(v + 180.0);
        } else if (number(z, &v, &unit) == 0 && v >= 0.0) {
            const char *next = after(w, 1);
            int miles = is_one(unit, MILES) || (*unit == '\0' && is_one(next, MILES));
            int minutes = is_one(unit, MINUTES " m") || (*unit == '\0' && is_one(next, MINUTES));
            if (*unit != '\0' && !miles && !minutes)
                return no_more(k, w);
            if (*unit == '\0' && (miles || minutes))
                w->i++;
            if (!miles && !minutes && h.inbound < 0.0 && v <= 360.0 && (v > 10.0 || h.turn == 0))
                h.inbound = v;
            else if (miles && v >= 1.0 && v <= 50.0)
                h.nm = v;
            else if (!miles && v > 0.0 && v <= 10.0)
                h.minutes = v;
            else
                return NO(k, sweatbox_navcmd_hold_leg);
        } else
            return no_more(k, w);
    }
    if (published && k->s->nav != NULL && fix != NULL) {
        sbx_nav_pt q;
        uint32_t i;
        fms_answer b = nothing();
        if (fms_place(k->s, k->c, fix, &q, &b) != 0)
            return answered(k, -1, &b);
        if (fnav_place(k->s, fix, q.pos, here(k), &q, &i) != 0 || i == SBX_NAV_NONE || sbx_nav_hold_at(k->s->nav, i) == NULL) {
            tell(k, TL(lang(k), sweatbox_navcmd_no_published), fix, fix);
            return -1;
        }
    }
    if (h.inbound < 0.0 && said && fix != NULL && k->s->nav != NULL) { /* the rest as published, if it is */
        sbx_nav_pt q;
        uint32_t i;
        const sbx_nav_hold *z = fnav_place(k->s, fix, k->c->pub.pos, here(k), &q, &i) == 0 && i != SBX_NAV_NONE
                                    ? sbx_nav_hold_at(k->s->nav, i) : NULL;
        if (z != NULL) {
            h.inbound = z->inbound;
            if (h.turn == 0)
                h.turn = z->turn == 'L' ? -1 : 1;
            if (h.minutes <= 0.0 && h.nm <= 0.0) {
                h.minutes = z->minutes;
                h.nm = z->miles;
            }
        }
    }
    return answered(k, fms_hold(k->s, k->c, fix, said ? &h : NULL, &a), &a);
}

static int do_hfix(call *k)
{
    words w;
    char fix[WORD_CAP];
    int rc;
    split(&w, k->args);
    skip(&w, "at over");
    if (w.i >= w.n)
        return missing(k);
    if (side_of_fix(now(&w)) >= 0.0 && is_one(after(&w, 1), "of")) { /* "hold north of DUB" */
        if (w.i + 2 >= w.n)
            return missing(k);
        copy_str(fix, sizeof fix, w.up[w.i + 2]);
        copy_str(w.v[w.i + 2], WORD_CAP, "of");
    } else {
        copy_str(fix, sizeof fix, name(&w));
        w.i++;
    }
    if (fix[0] == '\0')
        return missing(k);
    rc = hold_words(k, &w, fix);
    if (rc == 0)
        k->c->dep_hdg = -1.0;
    return rc;
}

static int do_hhere(call *k)
{
    words w;
    split(&w, k->args);
    return hold_words(k, &w, NULL);
}

int nav_hold(call *k)
{
    if (k->s->nav == NULL && k->c->plan == NULL)
        return obey_no_now(k, TR(sweatbox_refused_not_taxiing));
    if (k->args[0] == '\0')
        return obey_no_now(k, TR(sweatbox_navcmd_hold_how));
    return do_hfix(k);
}

static int do_xhold(call *k)
{
    fms_answer a = nothing();
    words w;
    const char *fix;
    split(&w, k->args);
    skip(&w, "at over");
    fix = name(&w);
    w.i++;
    return no_more(k, &w) != 0 ? -1 : answered(k, fms_leave_hold(k->s, k->c, fix, &a), &a);
}

/* ---- times --------------------------------------------------------------------------------------------- */

/* "10", "10min", "+10": minutes from now; "1432z", "14:32", "1432": the time of day. 1: *ms is that time of the session; 0: this is
 * no time; -1: refused. */
static int time_word(call *k, words *w, uint32_t *ms)
{
    const char *z = now(w), *unit;
    double v;
    char t[WORD_CAP];
    size_t n = 0, i;
    int colon = 0;
    long gone;
    if (number(z, &v, &unit) == 0 && z[0] != '-' && (is_one(unit, MINUTES " m") || *unit == '\0')) {
        int plain = *unit == '\0';
        if ((z[0] == '+' || !plain || v < 100.0 || is_one(after(w, 1), MINUTES)) && strlen(z) < 4u + (size_t)(z[0] == '+') + strlen(unit)) {
            if (!(v > 0.0 && v <= 1440.0))
                return NO(k, sweatbox_navcmd_time);
            w->i++;
            if (plain)
                (void)take(w, MINUTES);
            *ms = k->s->st.ms + (uint32_t)(v * 60000.0);
            return 1;
        }
    }
    for (i = 0; z[i] != '\0' && n + 1u < sizeof t; i++)
        if (z[i] == ':')
            colon++;
        else
            t[n++] = z[i];
    if (n == 5u && t[4] == 'z')
        n = 4;
    t[n] = '\0';
    if (n != 4u || colon > 1)
        return 0;
    for (i = 0; i < 4u; i++)
        if (t[i] < '0' || t[i] > '9')
            return 0;
    w->i++;
    (void)take(w, "z utc");
    n = (size_t)(t[0] - '0') * 10u + (size_t)(t[1] - '0');
    i = (size_t)(t[2] - '0') * 10u + (size_t)(t[3] - '0');
    if (n > 23u || i > 59u)
        return NO(k, sweatbox_navcmd_time);
    if (k->s->utc_s < 0)
        return NO(k, sweatbox_navcmd_time_unknown);
    gone = (long)(n * 3600u + i * 60u) - (long)k->s->utc_s;
    if (gone <= 0)
        gone += 86400;
    if (gone > HALF_DAY) {
        tell(k, TL(lang(k), sweatbox_navcmd_time_past), t);
        return -1;
    }
    *ms = k->s->st.ms + (uint32_t)gone * 1000u;
    return 1;
}

static int do_efc(call *k)
{
    fms_answer a = nothing();
    words w;
    uint32_t ms = 0;
    int rc;
    split(&w, k->args);
    skip(&w, "at time");
    if (w.i >= w.n)
        return missing(k);
    if (!take(&w, "off none cancel")) {
        rc = time_word(k, &w, &ms);
        if (rc <= 0)
            return rc < 0 ? -1 : NO(k, sweatbox_navcmd_time);
    }
    if (no_more(k, &w) != 0)
        return -1;
    return answered(k, fms_hold_until(k->s, k->c, ms, &a), &a);
}

/* ---- altitudes ------------------------------------------------------------------------------------------- */

static int via(call *k, int up)
{
    fms_answer a = nothing();
    words w;
    double alt = -1.0;
    ac *c = k->c;
    split(&w, k->args);
    skip(&w, "except maintain to and then sid star the");
    if (w.i < w.n && own_procedure(k, &w, up ? 'D' : 'A') < 0)
        return -1;
    skip(&w, "departure arrival sid star except maintain to and then");
    if (w.i < w.n) {
        if (!altitude(k, &w, &alt))
            return NO(k, sweatbox_refused_altitude);
        if (no_more(k, &w) != 0)
            return -1;
        if (alt < sim_field(k->s)) {
            tell(k, TL(lang(k), sweatbox_refused_below_field), alt, sim_field(k->s));
            return -1;
        }
    }
    if (!c->pub.on_ground) {
        if (answered(k, fms_via(k->s, c, up, alt, &a), &a) != 0)
            return -1;
        if (!up)
            obey_speed_over(k);
        return 0;
    }
    if (!up)
        return obey_no_now(k, TR(sweatbox_refused_not_airborne));
    plan_filed(k, 1, &a); /* with its departure clearance: that is how it will climb */
    if (c->plan == NULL || c->plan->sid[0] == '\0')
        return NO(k, sweatbox_navcmd_no_sid);
    if (a.note[0] != '\0')
        tell(k, "%s", a.note);
    c->dep_alt = alt;
    c->fms.filed = FFILED_NO; /* no higher than the top altitude of the departure */
    return 0;
}

static int do_cvia(call *k) { return via(k, 1); }

/* How high aircraft on that departure climb by themselves, and why. */
static void say_top(call *k, const char *sid)
{
    const char *apt = k->s->f->apt.icao;
    int ft = fms_top_set(k->s, apt, sid), low, high;
    if (ft >= 0)
        tell(k, TL(lang(k), sweatbox_navcmd_top_set), sid, ft);
    else if (fms_sid_paths(k->s, apt, sid, &low, &high)) {
        if (low == high)
            tell(k, TL(lang(k), sweatbox_navcmd_top_path), sid, low);
        else
            tell(k, TL(lang(k), sweatbox_navcmd_top_paths), sid, low, high);
    } else
        tell(k, TL(lang(k), sweatbox_navcmd_top_airport), sid, rounded(first_climb(k->s, 1)), rounded(first_climb(k->s, 0)));
}

/* Is there a departure of that name, in any version? */
static int leaves_by(call *k, const char *sid)
{
    const sbx_nav_route *r;
    char its[SBX_SID_STEM + 1];
    size_t n = sbx_nav_routes_from(k->s->nav, k->s->f->apt.icao, SBX_NP_SID, sid, &r), i;
    for (i = 0; i < n && strncmp(r[i].id, sid, strlen(sid)) == 0 && !nav_spend(k->s, 1); i++) {
        sbx_sid_stem(r[i].id, its);
        if (strcmp(its, sid) == 0)
            return 1;
    }
    return 0;
}

static int do_topalt(call *k)
{
    const char *apt = k->s->f->apt.icao;
    char sid[SBX_SID_STEM + 1], one[WORD_CAP];
    double alt = -1.0;
    size_t i, some = 0;
    words w;
    split(&w, k->args);
    skip(&w, "the sid departure");
    if (w.i >= w.n) {
        for (i = 0; i < k->s->st.ntop; i++)
            if (strcmp(k->s->st.top[i].apt, apt) == 0) {
                say_top(k, k->s->st.top[i].sid);
                some++;
            }
        return some > 0 ? 0 : (tell(k, TL(lang(k), sweatbox_navcmd_top_none), k->cmd->example), 0);
    }
    copy_str(one, sizeof one, name(&w));
    one[strcspn(one, ".")] = '\0'; /* its transition does not matter */
    sbx_sid_stem(one, sid);
    if (sid[0] == '\0') {
        tell(k, TL(lang(k), sweatbox_navcmd_top_name), w.v[w.i], k->cmd->example);
        return -1;
    }
    if (k->s->nav != NULL && fms_top_set(k->s, apt, sid) < 0 && !leaves_by(k, sid)) {
        tell(k, TL(lang(k), sweatbox_navcmd_top_no_sid), apt, one);
        return -1;
    }
    w.i++;
    skip(&w, "top altitude departure sid at to is");
    if (w.i >= w.n) {
        say_top(k, sid);
        return 0;
    }
    if (!take(&w, "off none normal")) {
        if (!altitude(k, &w, &alt))
            return NO(k, sweatbox_refused_altitude);
        if (alt < sim_field(k->s) || alt < SBX_TOP_MIN) {
            tell(k, TL(lang(k), sweatbox_refused_below_field), alt, sim_field(k->s));
            return -1;
        }
    }
    if (no_more(k, &w) != 0)
        return -1;
    if (fms_set_top(k->s, apt, sid, alt < 0.0 ? -1 : rounded(alt)) != 0) {
        tell(k, TL(lang(k), sweatbox_navcmd_top_many), SBX_TOPS_MAX);
        return -1;
    }
    say_top(k, sid);
    return 0;
}

static int do_dvia(call *k) { return via(k, 0); }

/* So fast it would have to climb or descend: a rate, and whether it can. */
static void rate_for(call *k, double alt, double minutes)
{
    const ac *c = k->c;
    double fpm = fabs(alt - c->pub.alt_ft) / minutes, can = alt > c->pub.alt_ft ? c->t->climb_fpm : air_descend_fpm(c, 0.5 * (alt + c->pub.alt_ft));
    if (fpm > can)
        tell(k, "%s", TL(lang(k), sweatbox_fms_not_in_time));
    fms_rate(k->c, FALT_NORMAL, fmax(fpm, 100.0));
}

/* "Climb and maintain 350", "descend and maintain 240": the flight level, because nobody is told in words to fly at 350 ft. Not for a
 * helicopter, and not near the ground for what descends. */
static int three_figures(const call *k, const words *w, int updown, double *alt)
{
    double v, field = sim_field(k->s);
    if (updown == 0 || k->c->t->engine == 'H' || plain_number(now(w), &v) != 0 || v < 100.0 || v > 600.0 || v != floor(v) ||
        v > field + 1000.0 || is_one(after(w, 1), FEET) || (updown < 0 && k->c->pub.alt_ft < field + 3000.0))
        return 0;
    *alt = v * 100.0;
    return 1;
}

/* The word "climb" or "descend" is taken out: 1, -1, or 0 without it. */
static int climbs_or_descends(words *w)
{
    int i, j, updown = 0;
    for (i = j = 0; i < w->n; i++) {
        if (is_one(w->v[i], "climb descend")) {
            updown = w->v[i][0] == 'c' ? 1 : -1;
            continue;
        }
        if (j != i) {
            copy_str(w->v[j], WORD_CAP, w->v[i]);
            copy_str(w->up[j], WORD_CAP, w->up[i]);
            w->from[j] = w->from[i];
        }
        j++;
    }
    for (w->n = j; j < i; j++)
        w->v[j][0] = w->up[j][0] = '\0';
    return updown;
}

int nav_cm(call *k)
{
    fms_answer a = nothing();
    words w;
    double alt, v, level = 0.0;
    ac *c = k->c;
    int updown, is_level;
    split(&w, k->args);
    updown = climbs_or_descends(&w);
    skip(&w, "to and maintain");
    is_level = three_figures(k, &w, updown, &level);
    if (w.n == 0 || !altitude(k, &w, &alt))
        return NAV_NOT; /* which says what an altitude is */
    if (is_level) {
        k->took = (int)(level / 100.0);
        alt = level;
    }
    if (updown != 0 && !c->pub.on_ground && (updown > 0 ? alt < c->pub.alt_ft - 50.0 : alt > c->pub.alt_ft + 50.0))
        k->other_way = updown;
    if (w.i >= w.n)
        return obey_altitude(k, alt);
    if (c->pub.on_ground)
        return obey_no_now(k, TR(sweatbox_refused_not_airborne));
    if (take(&w, "now fast immediately expedite exp")) {
        if (no_more(k, &w) != 0 || obey_altitude(k, alt) != 0)
            return -1;
        fms_rate(c, FALT_FAST, 0.0);
        return 0;
    }
    if (take(&w, "until")) { /* "until established": it does that by itself */
        if (!take(&w, "established") || no_more(k, &w) != 0)
            return NO(k, sweatbox_navcmd_cm_how);
        return obey_altitude(k, alt);
    }
    if (alt < sim_field(k->s)) {
        tell(k, TL(lang(k), sweatbox_refused_below_field), alt, sim_field(k->s));
        return -1;
    }
    if (take(&w, "by before")) {
        const char *fix = name(&w);
        w.i++;
        if (fix[0] == '\0')
            return NO(k, sweatbox_navcmd_cm_how);
        if (no_more(k, &w) != 0)
            return -1;
        return answered(k, fms_altitude_by(k->s, c, alt, fix, -1.0, &a), &a);
    }
    if (take(&w, "in within")) {
        char unit[8];
        if (measure(&w, MILES " " MINUTES " m", &v, unit) != 0 || v <= 0.0)
            return NO(k, sweatbox_navcmd_cm_how);
        skip(&w, "or less");
        if (no_more(k, &w) != 0)
            return -1;
        if (unit[0] == '\0' || is_one(unit, MILES))
            return answered(k, fms_altitude_by(k->s, c, alt, NULL, v, &a), &a);
        if (obey_altitude(k, alt) != 0)
            return -1;
        rate_for(k, alt, v);
        return 0;
    }
    return NO(k, sweatbox_navcmd_cm_how);
}

static int do_level(call *k)
{
    ac *c = k->c;
    double alt;
    if (k->args[0] != '\0') {
        tell(k, TL(lang(k), sweatbox_navcmd_level_altitude), k->args);
        return -1;
    }
    if (on_final(c) || (c->nav == NAV_FMS && c->fms.cleared == 1 && c->plan != NULL && c->plan->faf < c->plan->n && (size_t)c->fms.leg > c->plan->faf))
        return obey_no_now(k, TR(sweatbox_navcmd_final_down));
    alt = floor((c->pub.alt_ft + c->pub.vs_fpm / 60.0 * 5.0) / 100.0 + 0.5) * 100.0;
    if (alt < sim_field(k->s) + 300.0)
        alt = floor((sim_field(k->s) + 300.0) / 100.0 + 1.0) * 100.0;
    return obey_altitude(k, alt);
}

static int do_exp(call *k)
{
    words w;
    double alt;
    split(&w, k->args);
    skip(&w, "climb descent descend");
    if (take(&w, "through until passing leaving")) { /* it goes on to the altitude that it was given */
        double now_ft = k->c->pub.alt_ft, to = k->c->hold_alt;
        skip(&w, "passing leaving reaching");
        if (!altitude(k, &w, &alt))
            return NO(k, sweatbox_refused_altitude);
        if (no_more(k, &w) != 0)
            return -1;
        if (alt > now_ft ? to < alt - 1.0 : to > alt + 1.0) {
            tell(k, TL(lang(k), sweatbox_navcmd_exp_not_through), alt, to, alt);
            return -1;
        }
        fms_rate(k->c, FALT_FAST, 0.0);
        return 0;
    }
    skip(&w, "climb descent descend to until through");
    if (w.i < w.n) {
        if (!altitude(k, &w, &alt))
            return NO(k, sweatbox_refused_altitude);
        if (no_more(k, &w) != 0 || obey_altitude(k, alt) != 0)
            return -1;
    }
    fms_rate(k->c, FALT_FAST, 0.0);
    return 0;
}

static int do_rate(call *k)
{
    words w;
    double v;
    const char *unit;
    split(&w, k->args);
    if (w.n == 0)
        return missing(k);
    if (take(&w, "normal usual off")) {
        if (no_more(k, &w) != 0)
            return -1;
        fms_rate(k->c, FALT_NORMAL, 0.0);
        return 0;
    }
    if (take(&w, "fast max maximum best")) {
        if (no_more(k, &w) != 0)
            return -1;
        fms_rate(k->c, FALT_FAST, 0.0);
        return 0;
    }
    if (number(now(&w), &v, &unit) != 0 || (*unit != '\0' && !is_one(unit, "fpm ft/min")) || fabs(v) < 100.0 || fabs(v) > 10000.0)
        return NO(k, sweatbox_navcmd_rate);
    w.i++;
    skip(&w, "fpm ft/min feet a per minute or greater more");
    if (no_more(k, &w) != 0)
        return -1;
    {
        const ac *c = k->c;
        double can = c->hold_alt >= c->pub.alt_ft ? c->t->climb_fpm : air_descend_fpm(c, c->pub.alt_ft);
        if (fabs(v) > can * 1.05)
            tell(k, TL(lang(k), sweatbox_navcmd_rate_can), (int)(floor(can / 100.0) * 100.0));
    }
    fms_rate(k->c, FALT_NORMAL, fabs(v));
    return 0;
}

static int do_pd(call *k)
{
    fms_answer a = nothing();
    words w;
    double alt;
    split(&w, k->args);
    skip(&w, "to descend climb maintain and");
    if (w.i >= w.n)
        return missing(k);
    if (!altitude(k, &w, &alt))
        return NO(k, sweatbox_refused_altitude);
    if (no_more(k, &w) != 0)
        return -1;
    if (alt < sim_field(k->s) || alt > k->c->pub.alt_ft + 50.0) /* up: nothing to wait for */
        return obey_altitude(k, alt);
    return answered(k, fms_discretion(k->s, k->c, alt, &a), &a);
}

static int do_block(call *k)
{
    words w;
    double lo, hi, alt = k->c->pub.alt_ft;
    split(&w, k->args);
    skip(&w, "maintain altitude");
    if (w.n - w.i < 2)
        return missing(k);
    if (!altitude(k, &w, &lo))
        return NO(k, sweatbox_refused_altitude);
    skip(&w, "through to and");
    if (!altitude(k, &w, &hi))
        return NO(k, sweatbox_refused_altitude);
    if (no_more(k, &w) != 0)
        return -1;
    if (lo > hi) {
        double z = lo;
        lo = hi;
        hi = z;
    }
    alt = alt < lo ? lo : alt > hi ? hi : clampd(floor(alt / 100.0 + 0.5) * 100.0, lo, hi);
    if (obey_altitude(k, alt) != 0)
        return -1;
    tell(k, TL(lang(k), sweatbox_navcmd_block), rounded(lo), rounded(hi), rounded(alt));
    return 0;
}

static int do_xalt(call *k)
{
    fms_answer a = nothing();
    words w;
    split(&w, k->args);
    skip(&w, "all at");
    return answered(k, fms_no_altitudes(k->s, k->c, w.i < w.n ? name(&w) : NULL, &a), &a);
}

static int do_xspd(call *k)
{
    fms_answer a = nothing();
    words w;
    split(&w, k->args);
    skip(&w, "all at");
    if (w.i >= w.n && !k->c->pub.on_ground) { /* what it was told goes too */
        fms_told_speed(k->c);
        k->c->hold_kt = 0.0;
    }
    if (k->c->plan == NULL) {
        if (w.i < w.n)
            return k->s->nav == NULL ? NO(k, sweatbox_fms_no_data) : NO(k, sweatbox_fms_no_plan);
        k->c->fms.no_limits = 1;
        return 0;
    }
    return answered(k, fms_no_speeds(k->s, k->c, w.i < w.n ? name(&w) : NULL, &a), &a);
}

/* What the law says there: how fast, and why. */
static void law_says(call *k, const speedlaw_limit *l)
{
    text_lang to = lang(k);
    switch (l->why) {
    case SPEEDLAW_BELOW: l->level ? tell(k, TL(to, sweatbox_law_level), l->kt, l->ft / 100) : tell(k, TL(to, sweatbox_law_below), l->kt, l->ft); break;
    case SPEEDLAW_UNDER: tell(k, TL(to, sweatbox_law_under), l->kt); break;
    case SPEEDLAW_NEAR: tell(k, TL(to, sweatbox_law_near), l->kt, l->nm, l->ft); break;
    default: tell(k, TL(to, sweatbox_law_airspace), l->kt); break;
    }
}

/* cfix FIX [at|above|below] ALTITUDE [KNOTS], cfix FIX KNOTSkt, cfix 10nm before FIX ..., cfix FIX TIME */
static int cross_words(call *k, words *w)
{
    fms_answer a = nothing();
    double before = 0.0, alt = -1.0, kt = -1.0, v;
    int alt_kind = SBX_ALT_AT, spd_kind = SBX_SPD_AT;
    uint32_t ms = 0;
    const char *unit;
    char fix[WORD_CAP], u[8];
    if (number(now(w), &v, &unit) == 0 && !is_runway(now(w))) { /* "10nm before DUB" */
        if (measure(w, MILES, &before, u) == 0 && is_one(now(w), "west east north south northeast northwest southeast southwest")) {
            char rest[SBX_LINE_MAX + 1], line[SBX_LINE_MAX + 40];
            w->i++;
            skip(w, "of");
            names_text(w, rest, sizeof rest);
            text_snprintf(line, sizeof line, "cfix %gnm before %s", before, rest);
            tell(k, TL(lang(k), sweatbox_phrase_ask_side), line);
            return -1;
        }
        if (before <= 0.0 || !take(w, "before from of prior"))
            return missing(k);
        skip(w, "of to");
    }
    copy_str(fix, sizeof fix, name(w));
    w->i++;
    if (fix[0] == '\0' || w->i >= w->n)
        return missing(k);
    while (w->i < w->n) {
        const char *z = now(w);
        size_t n = strlen(z);
        int num = number(z, &v, &unit) == 0;
        if (is_one(z, "at and or speed altitude cross crossing maintain to"))
            w->i++;
        else if (is_one(z, "above higher more greater"))
            alt >= 0.0 && kt >= 0.0 && is_one(z, "more greater") ? (void)(spd_kind = SBX_SPD_LEAST) : (void)(alt_kind = SBX_ALT_ABOVE), w->i++;
        else if (is_one(z, "below lower less"))
            kt >= 0.0 && strcmp(z, "less") == 0 ? (void)(spd_kind = SBX_SPD_MOST) : (void)(alt_kind = SBX_ALT_BELOW), w->i++;
        else if (num && is_one(unit, KNOTS) && kt < 0.0) {
            kt = v;
            w->i++;
        } else if (num && *unit == '\0' && is_one(after(w, 1), KNOTS) && kt < 0.0) {
            kt = v;
            w->i += 2;
        } else if (n > 2u && (z[n - 1u] == 'z' || strchr(z, ':') != NULL || is_one(unit, MINUTES)) && ms == 0) {
            int rc = time_word(k, w, &ms);
            if (rc <= 0)
                return rc < 0 ? -1 : NO(k, sweatbox_navcmd_time);
        } else if (alt >= 0.0 && kt < 0.0 && plain_number(z, &v) == 0 && v < 1000.0) {
            kt = v;
            w->i++;
        } else if (alt < 0.0 && n > 1u && (z[n - 1u] == '+' || z[n - 1u] == '-')) { /* "5000+" as on charts */
            words one = *w;
            one.v[one.i][n - 1u] = '\0';
            if (!altitude(k, &one, &alt))
                return NO(k, sweatbox_refused_altitude);
            alt_kind = z[n - 1u] == '+' ? SBX_ALT_ABOVE : SBX_ALT_BELOW;
            w->i++;
        } else if (alt >= 0.0 || !altitude(k, w, &alt))
            return no_more(k, w);
    }
    if (alt >= 0.0 && alt < sim_field(k->s)) {
        tell(k, TL(lang(k), sweatbox_refused_below_field), alt, sim_field(k->s));
        return -1;
    }
    if (kt >= 0.0 && (kt < 40.0 || kt > 600.0)) {
        tell(k, TL(lang(k), sweatbox_refused_speed), "spd");
        return -1;
    }
    if (ms != 0) { /* the speed that brings it there then */
        int leg = fms_find(k->c, fix);
        double nm, s = (double)(ms - k->s->st.ms) / 1000.0;
        nm = leg >= 0 && k->c->nav == NAV_FMS ? fms_nm_to(k->s, k->c, leg) : -1.0;
        if (nm <= 0.0) {
            tell(k, TL(lang(k), sweatbox_fms_not_in_plan), fix);
            return -1;
        }
        /* what it has to read for that, in the wind that it has now, if it were the straight way */
        kt = air_shown(k->c, air_tas_for(k->c, sbx_bearing(k->c->pub.pos, k->c->plan->v[leg].fix.pos), nm / s * 3600.0));
        if (kt > air_shown(k->c, sbx_type_max_kt(k->c->t, k->c->pub.alt_ft)) || kt < k->c->t->min_kt) {
            tell(k, kt > k->c->t->cruise_kt ? TL(lang(k), sweatbox_navcmd_time_early) : TL(lang(k), sweatbox_navcmd_time_late), rounded(kt));
            return -1;
        }
        if (alt >= 0.0 && answered(k, fms_cross(k->s, k->c, fix, before, alt_kind, alt, SBX_SPD_NONE, 0.0, &a), &a) != 0)
            return -1;
        a = nothing();
        return answered(k, fms_speed(k->s, k->c, FSPD_EXACT, kt, fix, 0.0, &a), &a);
    }
    if (alt < 0.0 && kt < 0.0)
        return missing(k);
    if (answered(k, fms_cross(k->s, k->c, fix, before, alt >= 0.0 ? alt_kind : SBX_ALT_NONE, alt, kt >= 0.0 ? spd_kind : SBX_SPD_NONE, kt, &a), &a) != 0)
        return -1;
    if (alt >= 0.0)
        obey_said(k, &k->c->cross_said);
    if (kt > 0.0 && spd_kind != SBX_SPD_MOST && fms_find(k->c, fix) >= 0) {
        speedlaw_limit l = law_at(k->s, k->c, k->c->plan->v[fms_find(k->c, fix)].fix.pos, alt >= 0.0 ? alt : k->c->pub.alt_ft, 1);
        double can = speedlaw_kt(l, k->c->t->min_kt);
        if (kt > can + 1.0) {
            law_says(k, &l);
            tell(k, TL(lang(k), sweatbox_law_passes), fix, rounded(can));
        }
    }
    return 0;
}

static int do_cfix(call *k)
{
    words w;
    split(&w, k->args);
    skip(&w, "cross");
    if (w.i >= w.n)
        return missing(k);
    return cross_words(k, &w);
}

int nav_cross(call *k)
{
    words w;
    split(&w, k->args);
    if ((k->s->nav == NULL && k->c->plan == NULL) || w.n < 2)
        return NAV_NOT;
    return cross_words(k, &w);
}

/* ---- speeds --------------------------------------------------------------------------------------------------- */

static int mach_word(const char *z, double *m)
{
    double v;
    if (z[0] == 'm')
        z++;
    if (plain_number(z, &v) != 0 || v <= 0.0)
        return -1;
    if (v >= 40.0 && v < 100.0 && v == floor(v))
        v /= 100.0; /* "78" */
    else if (v >= 400.0 && v < 1000.0)
        v /= 1000.0;
    *m = v;
    return 0;
}

void obey_speed_now(call *k)
{
    k->c->kt_line = k->s->lines;
    k->c->kt_ms = k->s->st.ms;
}

void obey_speed_over(call *k)
{
    ac *c = k->c;
    const fmsstate *f = &c->fms;
    if (f->spd_leg > 0 || f->spd_nm > 0.0) /* "until 5 mile final" */
        return;
    if (c->hold_kt <= 0.0 && f->mach <= 0.0)
        return;
    if (c->kt_line == k->s->lines && c->kt_ms == k->s->st.ms)
        return;
    fms_told_speed(c);
    c->hold_kt = 0.0;
    tell(k, "%s", TL(lang(k), sweatbox_navcmd_speed_over));
}

/* "20 knots more": than it was told, or than it flies. */
static double speed_from(const ac *c)
{
    return c->hold_kt > 0.0 && c->fms.spd_kind == FSPD_EXACT ? c->hold_kt : floor(air_ias(c) / 5.0 + 0.5) * 5.0;
}

/* It was told a speed that the law does not allow where it is: that comes later. */
void obey_speed_law(call *k)
{
    const ac *c = k->c;
    speedlaw_limit l;
    double can, told = c->fms.mach > 0.0 ? fms_mach_kt(c) : c->hold_kt;
    if (c->pub.on_ground || told <= 0.0 || (c->fms.mach <= 0.0 && c->fms.spd_kind == FSPD_MOST))
        return;
    l = law_at(k->s, c, c->pub.pos, c->pub.alt_ft, 1);
    can = speedlaw_kt(l, c->t->min_kt);
    if (told <= can + 1.0)
        return;
    law_says(k, &l);
    if (c->fms.mach <= 0.0)
        tell(k, TL(lang(k), sweatbox_law_flies), rounded(can), rounded(c->hold_kt));
}

/* As fast as the law allows: without the speed that it was told, the published ones, and the 250 knots that pilots keep low down. */
static int no_speed_limits(call *k)
{
    ac *c = k->c;
    speedlaw_limit was = law_at(k->s, c, c->pub.pos, c->pub.alt_ft, 0), l = law_at(k->s, c, c->pub.pos, c->pub.alt_ft, 1);
    if (l.kt > 0 && l.kt <= was.kt) { /* nothing is gained by it */
        law_says(k, &l);
        return NO(k, sweatbox_law_not_lifted);
    }
    k->args = "";
    if (do_xspd(k) != 0)
        return -1;
    c->law.lifted = 1;
    if (l.kt == 0) /* and lower down? */
        l = law_at(k->s, c, c->pub.pos, fmin(c->pub.alt_ft, 9000.0), 1);
    if (l.kt > 0)
        law_says(k, &l);
    return 0;
}

static int spd(call *k);
int nav_spd(call *k)
{
    int rc = spd(k);
    if (rc == 0) {
        obey_speed_law(k);
        obey_speed_now(k);
    }
    return rc;
}

static int spd(call *k)
{
    fms_answer a = nothing();
    words w;
    double kt, v, nm = 0.0;
    int kind = FSPD_EXACT;
    const char *z, *unit, *fix = NULL;
    char u[8], one[WORD_CAP];
    size_t n;
    split(&w, k->args);
    z = now(&w);
    if (w.n == 0 || (w.n == 1 && plain_number(z, &v) == 0 && z[0] != '+' && z[0] != '-' && z[0] != '.' && v >= 1.0))
        return NAV_NOT;
    if (k->c->pub.on_ground)
        return obey_no_now(k, TR(sweatbox_refused_not_airborne));
    if (take(&w, "normal resume off")) {
        skip(&w, "normal speed");
        if (no_more(k, &w) != 0)
            return -1;
        fms_normal_speed(k->c);
        return 0;
    }
    if (take(&w, "high free")) {
        skip(&w, "speed approved");
        return no_more(k, &w) != 0 ? -1 : no_speed_limits(k);
    }
    if (take(&w, "present current this")) {
        skip(&w, "speed");
        if (no_more(k, &w) != 0)
            return -1;
        return answered(k, fms_speed(k->s, k->c, FSPD_EXACT, floor(air_ias(k->c) / 5.0 + 0.5) * 5.0, NULL, 0.0, &a), &a);
    }
    if (((z[0] == 'm' && z[1] != '\0') || z[0] == '.' || (z[0] == '0' && z[1] == '.')) && mach_word(z, &v) == 0) {
        w.i++;
        if (no_more(k, &w) != 0)
            return -1;
        return answered(k, fms_mach(k->s, k->c, v, &a), &a);
    }
    copy_str(one, sizeof one, z);
    n = strlen(one);
    if (n > 1u && (one[n - 1u] == '+' || one[n - 1u] == '-')) {
        kind = one[n - 1u] == '+' ? FSPD_LEAST : FSPD_MOST;
        one[n - 1u] = '\0';
    } else if (one[0] == '+' || one[0] == '-') {
        kind = one[0] == '+' ? FSPD_LEAST : FSPD_MOST;
        memmove(one, one + 1, n);
    }
    if (number(one, &kt, &unit) != 0 || (*unit != '\0' && !is_one(unit, KNOTS)) || kt < 0.0 || kt > 2000.0)
        return NAV_NOT; /* which says what a speed is */
    if ((z[0] == '+' || z[0] == '-') && kt <= 60.0) { /* nobody flies 20 knots: that much more, or less */
        kt = speed_from(k->c) + (z[0] == '+' ? kt : -kt);
        kind = FSPD_EXACT;
    }
    w.i++;
    skip(&w, KNOTS);
    for (; w.i < w.n;) {
        if (take(&w, "or and"))
            continue;
        if (take(&w, "greater more above +"))
            kind = FSPD_LEAST;
        else if (take(&w, "less below -"))
            kind = FSPD_MOST;
        else if (take(&w, "until til till to")) {
            if (is_one(now(&w), "final")) {
                nm = k->c->t->engine == 'J' ? 5.0 : 3.0;
                w.i++;
            } else if (measure(&w, MILES, &nm, u) == 0) {
                if (nm <= 0.0 || nm > 100.0)
                    return NO(k, sweatbox_navcmd_speed_until);
                skip(&w, "final from the runway");
            } else if (now(&w)[0] != '\0')
                fix = w.up[w.i++];
            else
                return NO(k, sweatbox_navcmd_speed_until);
        } else
            return no_more(k, &w);
    }
    return answered(k, fms_speed(k->s, k->c, kind, kt, fix, nm, &a), &a);
}

static int do_mach(call *k)
{
    fms_answer a = nothing();
    words w;
    double m;
    split(&w, k->args);
    skip(&w, "mach");
    if (w.i >= w.n)
        return missing(k);
    if (take(&w, "off normal")) {
        if (no_more(k, &w) != 0)
            return -1;
        fms_normal_speed(k->c);
        return 0;
    }
    if (mach_word(now(&w), &m) != 0)
        return NO(k, sweatbox_fms_mach_range);
    w.i++;
    if (no_more(k, &w) != 0)
        return -1;
    if (answered(k, fms_mach(k->s, k->c, m, &a), &a) != 0)
        return -1;
    obey_speed_law(k);
    return 0;
}

static int do_rns(call *k)
{
    fms_normal_speed(k->c);
    return 0;
}

static int speed_of(call *k, int kind)
{
    fms_answer a = nothing();
    if (answered(k, fms_speed(k->s, k->c, kind, 0.0, NULL, 0.0, &a), &a) != 0)
        return -1;
    obey_speed_law(k);
    return 0;
}

static int do_slowest(call *k) { return speed_of(k, FSPD_SLOWEST); }
static int do_fastest(call *k) { return speed_of(k, FSPD_FASTEST); }
static int do_fas(call *k) { return speed_of(k, FSPD_FINAL); }

/* ---- headings ---------------------------------------------------------------------------------------------------- */

static int by_degrees(call *k, int dir)
{
    words w;
    double v;
    split(&w, k->args);
    if (w.n == 0)
        return missing(k);
    if (plain_number(now(&w), &v) != 0 || v < 1.0 || v > 359.0) {
        tell(k, TL(lang(k), sweatbox_navcmd_degrees), k->cmd->example);
        return -1;
    }
    w.i++;
    skip(&w, "degrees deg");
    if (no_more(k, &w) != 0)
        return -1;
    return obey_turn(k, heading_true(k, rounded(sbx_norm360(to_mag(k->s, k->c->pub.hdg) + dir * v))), dir);
}

static int do_tld(call *k) { return by_degrees(k, -1); }
static int do_trd(call *k) { return by_degrees(k, 1); }

/* ---- what is where ---------------------------------------------------------------------------------------------- */

static int do_fix(call *k)
{
    fms_answer a = nothing();
    words w;
    sbx_nav_pt q;
    sbx_pt me;
    char id[WORD_CAP];
    split(&w, k->args);
    if (w.n == 0)
        return missing(k);
    if (fms_place(k->s, k->c, name(&w), &q, &a) != 0)
        return answered(k, -1, &a);
    copy_str(id, sizeof id, name(&w));
    switch (q.kind) {
    case SBX_NV_VOR:
    case SBX_NV_DME:
        tell(k, q.kind == SBX_NV_VOR ? TL(lang(k), sweatbox_navcmd_is_vor) : TL(lang(k), sweatbox_navcmd_is_dme), id, q.name, (double)q.khz / 1000.0, q.pos.lat, q.pos.lon);
        break;
    case SBX_NV_NDB: tell(k, TL(lang(k), sweatbox_navcmd_is_ndb), id, q.name, (unsigned)q.khz, q.pos.lat, q.pos.lon); break;
    case SBX_NV_AIRPORT: tell(k, TL(lang(k), sweatbox_navcmd_is_airport), id, q.name, q.pos.lat, q.pos.lon); break;
    case SBX_NV_RUNWAY: tell(k, TL(lang(k), sweatbox_navcmd_is_runway), id, (double)q.course, q.pos.lat, q.pos.lon); break;
    default: tell(k, TL(lang(k), sweatbox_navcmd_is_fix), id, q.pos.lat, q.pos.lon); break;
    }
    me = k->c != NULL ? k->c->pub.pos : k->s->f->g.pl.o;
    if (sbx_dist_nm(me, q.pos) > 0.05) {
        double b = to_mag(k->s, sbx_bearing(me, q.pos)), nm = sbx_dist_nm(me, q.pos);
        if (k->c != NULL)
            tell(k, TL(lang(k), sweatbox_navcmd_from_aircraft), k->c->pub.callsign, b, nm);
        else
            tell(k, TL(lang(k), sweatbox_navcmd_from_airport), b, nm);
    }
    return 0;
}

typedef struct {
    const sbx_nav *n;
    sbx_pt at;
    double best;
    const sbx_nav_pt *q;
} nearest;

static int nearer(void *ud, uint32_t i)
{
    nearest *x = ud;
    const sbx_nav_pt *q = sbx_nav_point(x->n, i);
    double d = sbx_dist_nm(x->at, q->pos);
    if (d < x->best) {
        x->best = d;
        x->q = q;
    }
    return 0;
}

static int do_where(call *k)
{
    const ac *c = k->c;
    nearest x;
    x.n = k->s->nav;
    x.at = c->pub.pos;
    x.best = 1e9;
    x.q = NULL;
    if (x.n != NULL) {
        sbx_nav_around(x.n, x.at, 80.0, 1u << SBX_NV_VOR, nearer, &x);
        if (x.q == NULL)
            sbx_nav_around(x.n, x.at, 80.0, 1u << SBX_NV_NDB | 1u << SBX_NV_FIX, nearer, &x);
    }
    if (x.q != NULL) {
        const sbx_nav_pt *q = x.q;
        double b = sbx_norm360(sbx_bearing(q->pos, x.at) - (double)q->var);
        if (x.best < 0.3)
            tell(k, TL(lang(k), sweatbox_navcmd_over), q->id, c->pub.alt_ft);
        else
            tell(k, TL(lang(k), sweatbox_navcmd_position), x.best, q->id, rounded(b) == 0 ? 360 : rounded(b), c->pub.alt_ft);
    } else {
        sbx_pt o = k->s->f->g.pl.o;
        double nm = sbx_dist_nm(o, x.at);
        tell(k, TL(lang(k), sweatbox_navcmd_position_airport), nm, to_mag(k->s, sbx_bearing(o, x.at)), c->pub.alt_ft);
    }
    if (c->pub.next[0] != '\0' && c->pub.next_nm >= 0.0 && c->pub.next_s >= 0.0)
        tell(k, TL(lang(k), sweatbox_navcmd_next), c->pub.next, c->pub.next_nm, c->pub.next_s / 60.0);
    if (c->pub.tod != SBX_TOD_NONE && c->pub.tod_nm > 0.0)
        tell(k, TL(lang(k), sweatbox_navcmd_top_of_descent), c->pub.tod_nm, c->pub.tod_nm / fmax(c->pub.gs_kt, 1.0) * 60.0);
    return 0;
}

/* ---- at: what is asked for later ------------------------------------------------------------------------------- */

static double to_nm(const ac *c, sbx_pt at) { return sbx_dist_nm(c->pub.pos, at); }

/* Is that fix ahead of it in its flight plan? */
static int ahead(const ac *c, const waitfor *on)
{
    size_t i;
    if (c->nav != NAV_FMS || c->plan == NULL)
        return 0;
    for (i = c->fms.leg > 0 ? (size_t)c->fms.leg : 0; i < c->plan->n; i++) {
        const fleg *l = &c->plan->v[i];
        if (l->sec == FSEC_MISSED && !c->fms.around)
            break;
        if (fleg_ends_at_fix(l) && sbx_dist_nm(l->fix.pos, on->pos) < 0.1)
            return 1;
    }
    return 0;
}

static int established(const ac *c)
{
    return on_final(c) || (c->nav == NAV_FMS && c->plan != NULL && (c->fms.told & FTOLD_ESTABLISHED) != 0 && !c->fms.around);
}

/* The words between `at` and the command. 0 and *on, or *ms for a time; -1: refused. */
static int condition(call *k, const char *text, waitfor *on, uint32_t *ms)
{
    fms_answer a = nothing();
    words w;
    double v;
    const char *z, *unit;
    char u[8];
    int rc;
    const ac *c = k->c;
    memset(on, 0, sizeof *on);
    split(&w, text);
    skip(&w, "passing leaving reaching crossing over altitude fix");
    z = now(&w);
    if (w.i >= w.n)
        return missing(k);
    if (take(&w, "established final")) {
        on->kind = WAIT_ESTABLISHED;
        return no_more(k, &w);
    }
    if (number(z, &v, &unit) == 0 && (is_one(unit, MILES) || (*unit == '\0' && is_one(after(&w, 1), MILES)))) {
        (void)measure(&w, MILES, &v, u);
        if (!(v >= 0.1 && v <= 500.0))
            return NO(k, sweatbox_navcmd_at_miles);
        on->kind = WAIT_MILES;
        on->value = v;
        if (take(&w, "from before to")) {
            sbx_nav_pt q;
            if (fms_place(k->s, c, name(&w), &q, &a) != 0)
                return answered(k, -1, &a);
            copy_str(on->name, sizeof on->name, name(&w));
            on->pos = q.pos;
            w.i++;
        } else { /* from its runway, or from the airport */
            rwview rv;
            const char *rw = c->plan != NULL && c->plan->rwy_arr[0] != '\0' && !c->pub.on_ground ? c->plan->rwy_arr : c->pub.runway;
            if (rw[0] != '\0' && rw_find(&k->s->f->g, rw, &rv) == 0) {
                copy_str(on->name, sizeof on->name, rw_name(&k->s->f->g, rv.surf, rv.end));
                on->pos = sbx_from_xy(&k->s->f->g.pl, rw_at(&rv, rv.thr, 0.0));
            } else {
                copy_str(on->name, sizeof on->name, k->s->f->apt.icao);
                on->pos = k->s->f->g.pl.o;
            }
        }
        on->side = to_nm(c, on->pos) > v ? 1 : -1;
        return no_more(k, &w);
    }
    if (number(z, &v, &unit) == 0 && (z[0] == '+' || is_one(unit, MINUTES " z") || strchr(z, ':') != NULL || is_one(after(&w, 1), MINUTES " z"))) {
        rc = time_word(k, &w, ms);
        if (rc <= 0)
            return rc < 0 ? -1 : NO(k, sweatbox_navcmd_time);
        return no_more(k, &w);
    }
    if (!is_runway(z) || z[strlen(z) - 1u] <= '9') {
        rc = altitude(k, &w, &v);
        if (rc) {
            if (v < sim_field(k->s)) {
                tell(k, TL(lang(k), sweatbox_refused_below_field), v, sim_field(k->s));
                return -1;
            }
            on->kind = WAIT_ALT;
            on->value = v;
            on->side = c->pub.alt_ft < v ? -1 : 1;
            return no_more(k, &w);
        }
    }
    {
        sbx_nav_pt q;
        if (fms_place(k->s, c, name(&w), &q, &a) != 0)
            return answered(k, -1, &a);
        copy_str(on->name, sizeof on->name, name(&w));
        on->pos = q.pos;
        on->kind = WAIT_FIX;
        on->near_nm = to_nm(c, q.pos);
        on->side = ahead(c, on);
        w.i++;
    }
    return no_more(k, &w);
}

/* "At DUB: fh 120" */
static void when_line(const sbx_sim *s, const later *l, char *out, size_t cap)
{
    const char *line = l->line->text;
    text_lang g = s->cfg.lang;
    switch (l->on.kind) {
    case WAIT_FIX: text_snprintf(out, cap, TL(g, sweatbox_navcmd_when_fix), l->on.name, line); break;
    case WAIT_ALT: text_snprintf(out, cap, TL(g, sweatbox_navcmd_when_altitude), rounded(l->on.value), line); break;
    case WAIT_MILES: text_snprintf(out, cap, TL(g, sweatbox_navcmd_when_miles), l->on.value, l->on.name, line); break;
    case WAIT_ESTABLISHED: text_snprintf(out, cap, TL(g, sweatbox_navcmd_when_established), line); break;
    case WAIT_ROOM: text_snprintf(out, cap, TL(g, sweatbox_navcmd_when_room), l->on.name, line); break;
    default: {
        uint32_t left = l->at_ms > s->st.ms ? (l->at_ms - s->st.ms + 999u) / 1000u : 0;
        text_snprintf(out, cap, TL(g, sweatbox_navcmd_when_time), (int)(left / 60u), (int)(left % 60u), line);
        break;
    }
    }
    sbxt_mend(out, cap);
}

size_t sbx_sim_told_later(const sbx_sim *s, uint32_t id, sbx_out_fn out, void *ctx)
{
    size_t i, n = 0;
    char text[SAY_MAX];
    for (i = 0; i < s->st.nl; i++) {
        const later *l = &s->st.l[i];
        if (l->id != id || l->first || id == 0)
            continue;
        n++;
        if (out == NULL)
            continue;
        when_line(s, l, text, sizeof text);
        out(ctx, text);
    }
    return n;
}

static int put_later(call *k, const waitfor *on, uint32_t ms, const char *line)
{
    char text[SAY_MAX];
    size_t i, n = 0;
    state *st = &k->s->st;
    for (i = 0; i < st->nl; i++)
        n += st->l[i].id == k->id && st->l[i].on.kind != WAIT_TIME;
    if (n >= AT_MAX) {
        tell(k, TL(lang(k), sweatbox_navcmd_at_many), AT_MAX);
        return -1;
    }
    if (sim_later(k->s, k->id, on->kind == WAIT_TIME ? ms : UINT32_MAX, line, 0) != 0)
        return NO(k, sweatbox_refused_too_many_wait);
    st->l[st->nl - 1u].on = *on;
    when_line(k->s, &st->l[st->nl - 1u], text, sizeof text);
    obey_say(k, text);
    return 0;
}

static int do_at(call *k)
{
    const char *line = sbx_cmd_behind_when(k->args);
    char text[SBX_LINE_MAX + 1];
    waitfor on;
    uint32_t ms = 0;
    size_t n = (size_t)(line - k->args);
    const sbx_cmd *cmd;
    if (k->args[0] == '\0')
        return missing(k);
    memcpy(text, k->args, n);
    text[n] = '\0';
    if (condition(k, text, &on, &ms) != 0 || obey_for_later(k, line, &cmd) != 0)
        return -1;
    on.report = on.kind != WAIT_TIME && on.kind != WAIT_ROOM && strcmp(cmd->name, "report") == 0 && next_word(line, text, sizeof text)[0] == '\0';
    return put_later(k, &on, ms, line);
}

static int do_report(call *k)
{
    waitfor on;
    uint32_t ms = 0;
    char line[SBX_LINE_MAX + 1];
    if (k->args[0] == '\0')
        return missing(k);
    if (*sbx_cmd_behind_when(k->args) != '\0') { /* more than one place */
        words w;
        split(&w, sbx_cmd_behind_when(k->args));
        return no_more(k, &w);
    }
    if (condition(k, k->args, &on, &ms) != 0)
        return -1;
    if (on.kind == WAIT_TIME)
        return missing(k);
    on.report = 1;
    text_snprintf(line, sizeof line, "%s", "report");
    return put_later(k, &on, 0, line);
}

static int do_atx(call *k)
{
    state *st = &k->s->st;
    size_t i;
    unsigned n = 0;
    for (i = 0; i < st->nl; i++)
        if (st->l[i].id == k->id && !st->l[i].first) {
            sim_forget_later(k->s, i--);
            n++;
        }
    if (n == 0)
        return NO(k, sweatbox_navcmd_at_none);
    tell(k, TNL(lang(k), sweatbox_navcmd_at_forgotten, n), n);
    return 0;
}

void nav_says(sbx_sim *s, const ac *c, const waitfor *on)
{
    char text[SAY_MAX];
    text_lang g = s->cfg.lang;
    switch (on->kind) {
    case WAIT_FIX: text_snprintf(text, sizeof text, TL(g, sweatbox_navcmd_report_fix), on->name); break;
    case WAIT_ALT: text_snprintf(text, sizeof text, TL(g, sweatbox_navcmd_report_altitude), rounded(on->value)); break;
    case WAIT_MILES: text_snprintf(text, sizeof text, TL(g, sweatbox_navcmd_report_miles), on->value, on->name); break;
    default: copy_str(text, sizeof text, TL(g, sweatbox_navcmd_report_established)); break;
    }
    sbxt_mend(text, sizeof text);
    (void)sim_emit(s, SBX_SAY_REPORT, c->pub.id, 0, text);
}

/* Is it time? */
static int has_come(sbx_sim *s, const ac *c, later *l)
{
    waitfor *on = &l->on;
    double d;
    int is;
    switch (on->kind) {
    case WAIT_ALT:
        if (strncmp(l->line->text, "return", 6) == 0 && fly_runway_ahead(s, c) > 0.0) /* return_later */
            return 0;
        return fabs(c->pub.alt_ft - on->value) <= 50.0 || (on->side < 0 ? c->pub.alt_ft >= on->value : c->pub.alt_ft <= on->value);
    case WAIT_MILES:
        d = to_nm(c, on->pos);
        return on->side > 0 ? d <= on->value : d >= on->value;
    case WAIT_ESTABLISHED: return !c->pub.on_ground && established(c);
    case WAIT_ROOM: {
        const char *rw = strchr(l->line->text, ' '), *airport = strchr(l->line->text, '/');
        return has_room(s, c, on->name, airport != NULL ? airport + 1 : rw != NULL ? rw + 1 : "");
    }
    case WAIT_FIX:
        d = to_nm(c, on->pos);
        is = ahead(c, on);
        if (d < on->near_nm)
            on->near_nm = d;
        if (d < 0.12 || (on->near_nm < PASSED_NM && d > on->near_nm + 0.05 && !is))
            return 1;
        if (on->side && !is && c->nav == NAV_FMS && d < 10.0)
            return 1; /* it flies the leg behind it */
        on->side = is;
        return 0;
    default: return 0;
    }
}

void nav_watch(sbx_sim *s)
{
    state *st = &s->st;
    size_t i;
    for (i = 0; i < st->nl; i++) {
        later *l = &st->l[i];
        const ac *c;
        if (l->on.kind == WAIT_TIME || l->at_ms != UINT32_MAX)
            continue;
        c = sim_get(s, l->id);
        if (c == NULL)
            continue;
        sim_about(s, c);
        if (has_come(s, c, l))
            l->at_ms = st->ms;
    }
    sim_rest(s);
}

/* ---- back to the airport ------------------------------------------------------------------------------- */

#define FIRST_FT 400.0       /* above the airport: lower than that nobody turns after a take-off */

/* The runway that is in use: in the direction of the active one that which others land on, or are about to; else the one that it took
 * off from itself; else the active one. The one that the instructor has set before all others. Without any, a long one, with an
 * approach, that is not at the far side for it. */
static int runway_in_use(call *k, rwview *out)
{
    const sbx_sim *s = k->s;
    const ac *me = k->c;
    double best = -1e18, back = sbx_bearing(me->pub.pos, s->f->g.pl.o);
    rwview use;
    int surf, end, found = -1, active = use_view(s, s->at, &use) == 0;
    size_t i;
    for (surf = 0; (size_t)surf < s->f->apt.ns; surf++)
        for (end = 0; end < 2; end++) {
            rwview v, u;
            double score;
            if (s->f->apt.s[surf].kind != SBX_RUNWAY || rw_view(&s->f->g, surf, end, &v) != 0)
                continue;
            score = cos(sbx_angle(v.course, back) * RAD) + v.len / 10000.0 + (fapp_find(k->s, s->f->apt.icao, rw_name(&s->f->g, surf, end)) != NULL ? 2.0 : 0.0);
            if (sim_from_rw(s, me) == 1 + 2 * surf + end)
                score += 1000.0;
            if (active && cos(sbx_angle(v.course, use.course) * RAD) > 0.5)
                score += 1e6;
            if (active && surf == use.surf && end == use.end)
                score += s->st.use[s->at].from == SBX_ACTIVE_HAND ? 1e7 : 500.0;
            for (i = 0; i < s->st.n; i++) {
                const ac *x = &s->st.a[i];
                if (x == me || x->pub.on_ground || x->slot != s->at)
                    continue;
                if (x->nav == NAV_LEG || x->nav == NAV_PATH)
                    score += x->rw_surf == surf && x->rw_end == end ? 3000.0 : 0.0;
                else if (x->plan != NULL && x->plan->rwy_arr[0] != '\0' && !fms_not_here(s, x->plan) && rw_find(&s->f->g, x->plan->rwy_arr, &u) == 0)
                    score += u.surf == surf && u.end == end ? 2000.0 : 0.0;
            }
            if (score > best) {
                best = score;
                *out = v;
                found = 0;
            }
        }
    return found;
}

/* Its order to return that waits for the altitude: which of the commands that wait, and what is behind the word. -1: there is none */
static int return_that_waits(const call *k, const char **args)
{
    const state *st = &k->s->st;
    const sbx_cmd *cmd;
    size_t i;
    for (i = 0; i < st->nl; i++)
        if (st->l[i].id == k->id && !st->l[i].first && st->l[i].on.kind == WAIT_ALT && (cmd = sbx_cmd_read(st->l[i].line->text, 1, args)) != NULL &&
            strcmp(cmd->name, "return") == 0)
            return (int)i;
    return -1;
}

/* "28L at 5000" is "28L" and 5000. The altitude: -1 without one, -2 when it is none. */
static double at_altitude(call *k, words *w)
{
    double alt = -1.0;
    int i;
    for (i = w->i; i < w->n; i++) {
        words end = *w;
        if (!is_one(w->v[i], "at maintain"))
            continue;
        end.i = i + 1;
        skip(&end, "maintain");
        if (!altitude(k, &end, &alt) || end.i < end.n || alt < sim_field(k->s) + 300.0)
            return -2.0;
        w->n = i;
        w->v[i][0] = w->up[i][0] = '\0';
        return alt;
    }
    return -1.0;
}

static int return_later(call *k, const char *why)
{
    char line[SBX_LINE_MAX + 1];
    waitfor on;
    int i;
    while ((i = return_that_waits(k, NULL)) >= 0) /* told before: once is enough, and the last word counts */
        sim_forget_later(k->s, (size_t)i);
    memset(&on, 0, sizeof on);
    on.kind = WAIT_ALT;
    on.value = ceil((sim_field(k->s) + FIRST_FT) / 100.0) * 100.0;
    on.side = -1;
    if (why != NULL)
        obey_say(k, why);
    text_snprintf(line, sizeof line, "return%s%s", k->args[0] != '\0' ? " " : "", k->args);
    return put_later(k, &on, 0, line);
}

static void comes_home(call *k)
{
    ac *c = k->c;
    c->pub.landing = SBX_LAND_FULL_STOP;
    c->expects[0] = '\0';
    if (strcmp(c->pub.arr, k->s->f->apt.icao) != 0 && strlen(k->s->f->apt.icao) < sizeof c->pub.arr) {
        copy_str(c->pub.arr, sizeof c->pub.arr, k->s->f->apt.icao);
        c->pub.plan_rev++;
    }
}

/* The last word counts: another way takes the place of the order to return, a clearance for an approach too, and an altitude is the one
 * that it comes back at. */
void nav_return_waits(call *k)
{
    static const char elsewhere[] = "fh fhn tl tr tld trd fph dct land rte then rejoin asfiled int radial offset arc depart hfix hhere sid star "
                                    "elc eld elb erc erd erb ef el er mlt mrt missed";
    ac *c = k->c;
    const char *args;
    int i;
    if (c == NULL || k->cmd == NULL || strcmp(k->cmd->name, "return") == 0 || (i = return_that_waits(k, &args)) < 0)
        return;
    if (is_one(k->cmd->name, "cm exp pd level")) {
        double alt = c->pub.on_ground ? c->dep_alt : c->hold_alt;
        char line[SBX_LINE_MAX + 1], all[SBX_LINE_MAX + 1] = "";
        words w;
        split(&w, args);
        if (alt < 0.0 || at_altitude(k, &w) < -1.0)
            return;
        names_text(&w, all, sizeof all);
        text_snprintf(line, sizeof line, "%s%sat %d", all, all[0] != '\0' ? " " : "", rounded(alt));
        k->args = line;
        (void)return_later(k, NULL);
        k->args = "";
    } else if (is_one(k->cmd->name, "app ptac visual loc ctoc")) {
        sim_forget_later(k->s, (size_t)i);
        if (strcmp(k->cmd->name, "ctoc") != 0)
            comes_home(k);
    } else if (is_one(k->cmd->name, elsewhere) && (k->args[0] != '\0' || strcmp(k->cmd->name, "rte") != 0)) { /* "rte" alone only asks */
        sim_forget_later(k->s, (size_t)i);
        tell(k, "%s", TL(lang(k), sweatbox_navcmd_return_off));
    }
}

/* It is on its way down to a runway here already. 1: that was said */
static int lands_already(call *k, const wanted *o, const rwview *rv)
{
    ac *c = k->c;
    const fplan *p = c->plan;
    char name[24];
    if ((c->nav == NAV_LEG || c->nav == NAV_PATH) && !c->going_around && c->rw_surf >= 0 && !o->kind && (o->rw[0] == '\0' || (rv->surf == c->rw_surf && rv->end == c->rw_end))) {
        c->pub.landing = SBX_LAND_FULL_STOP;
        tell(k, on_final(c) || (c->nav == NAV_PATH && c->leg == SBX_ST_FINAL) ? TL(lang(k), sweatbox_navcmd_return_final) : TL(lang(k), sweatbox_navcmd_return_lands),
             rw_name(&k->s->f->g, c->rw_surf, c->rw_end));
        return 1;
    }
    if (c->nav == NAV_FMS && p != NULL && !fms_not_here(k->s, p) && c->fms.cleared == 1 && !c->fms.around && p->app[0] != '\0' && o->from[0] == '\0' &&
        (o->name[0] == '\0' || (fapp_find(k->s, p->arr, o->name) != NULL && strcmp(fapp_find(k->s, p->arr, o->name), p->app) == 0))) {
        sbx_app_words(name, sizeof name, p->app_type, p->app, p->rwy_arr);
        tell(k, TL(lang(k), sweatbox_navcmd_return_cleared), name);
        return 1;
    }
    return 0;
}

/* The approach can begin at that fix. */
static int enters(call *k, const char *approach, const char *fix)
{
    const char *id = fapp_find(k->s, k->s->f->apt.icao, approach);
    return id != NULL && fapp_enters(k->s, k->s->f->apt.icao, id, fix);
}

/* return [RUNWAY|APPROACH] [FIX] [at ALTITUDE]: whatever it does, it gives up its route and comes back. */
static int do_return(call *k)
{
    fms_answer a = nothing();
    ac *c = k->c;
    words w;
    wanted o;
    rwview rv;
    sbx_nav_pt there;
    ac was;
    char name[40], rw[SBX_NAME_MAX + 1];
    double alt;
    char line[SBX_LINE_MAX + 1];
    int rc, side;
    if (c->pub.on_ground && (c->pub.st != SBX_ST_TAKEOFF || c->abort))
        return c->pub.cleared_takeoff ? NO(k, sweatbox_navcmd_return_not_yet) : NO(k, sweatbox_navcmd_return_ground);
    split(&w, k->args);
    skip(&w, "to for with");
    alt = at_altitude(k, &w);
    if (alt < -1.0)
        return NO(k, sweatbox_refused_altitude);
    if (alt < 0.0 && !c->pub.on_ground && c->fms.given) { /* "climb and maintain 6000, return": that high */
        alt = c->hold_alt;
        text_snprintf(line, sizeof line, "%s%sat %d", k->args, k->args[0] != '\0' ? " " : "", rounded(alt));
        k->args = line;
    }
    k->home = 1;
    if (approach_words(k, &w, &o) != 0)
        return -1;
    if (o.straight || o.circle[0] != '\0' || strcmp(o.from, "VECTORS") == 0) {
        tell(k, TL(lang(k), sweatbox_navcmd_too_much), o.straight ? "straight" : o.circle[0] != '\0' ? "circle" : "vectors", k->cmd->example);
        return -1;
    }
    if (o.rw[0] != '\0' ? rw_find(&k->s->f->g, o.rw, &rv) != 0 : runway_in_use(k, &rv) != 0) {
        tell(k, TL(lang(k), sweatbox_refused_runway), o.rw);
        return -1;
    }
    copy_str(rw, sizeof rw, rw_name(&k->s->f->g, rv.surf, rv.end));
    if (o.name[0] != '\0' && o.rw[0] == '\0') { /* an approach */
        copy_upper(name, sizeof name, o.name);
        if (fapp_find(k->s, k->s->f->apt.icao, name) == NULL) {
            if (k->s->nav == NULL)
                return NO(k, sweatbox_fms_no_data);
            tell(k, TL(lang(k), sweatbox_fms_no_approach), k->s->f->apt.icao, name);
            return -1;
        }
    } else
        fms_rwy(name, rw);
    if (o.from[0] != '\0' && (c->pub.on_ground || c->nav == NAV_LEG || c->nav == NAV_PATH) && !enters(k, name, o.from) &&
        fms_place(k->s, c, o.from, &there, &a) != 0) /* what it does now would hide that */
        return answered(k, -1, &a);
    if (c->pub.on_ground)
        return return_later(k, c->pub.gs_kt > 0.85 * c->t->rotate_kt ? TL(lang(k), sweatbox_navcmd_return_first_fast) : TL(lang(k), sweatbox_navcmd_return_first));
    if (lands_already(k, &o, &rv)) {
        comes_home(k);
        return 0;
    }
    if (c->nav == NAV_LIFT || ((c->pub.st == SBX_ST_DEPARTING || (c->nav == NAV_LEG && c->leg == SBX_ST_UPWIND)) && c->pub.alt_ft < sim_field(k->s) + FIRST_FT) ||
        fly_runway_ahead(k->s, c) > 0.0)
        return return_later(k, NULL);
    if (c->pub.rules == 'V' && !o.kind && o.from[0] == '\0') { /* as everybody who flies by sight */
        size_t n = strlen(rw);
        side = c->pub.traffic != 0 ? c->pub.traffic : n > 0 && rw[n - 1u] == 'R' ? 1 : -1;
        was = remember(c);
        fms_forget(k->s, c);
        if (settle(c, &was, obey_downwind(k, &rv, side)) != 0)
            return -1;
        comes_home(k);
        tell(k, side < 0 ? TL(lang(k), sweatbox_navcmd_return_left) : TL(lang(k), sweatbox_navcmd_return_right), rw, rw);
        return 0;
    }
    was = remember(c);
    rc = fapp_find(k->s, k->s->f->apt.icao, name) != NULL ? fms_home(k->s, c, name, o.from[0] != '\0' ? o.from : NULL, &a) : -2;
    if (rc == -2) { /* no approach is known to begin anywhere */
        if (o.from[0] != '\0') {
            tell(k, TL(lang(k), sweatbox_navcmd_no_approach), o.from);
            rc = -1;
        } else
            rc = answered(k, fms_home(k->s, c, NULL, NULL, &a), &a);
    } else if (rc != 0 && o.name[0] == '\0' && o.from[0] != '\0') { /* one word that is nothing here */
        tell(k, TL(lang(k), sweatbox_navcmd_no_approach), o.from);
    } else
        rc = answered(k, rc, &a);
    if (settle(c, &was, rc) != 0)
        return -1;
    c->dep_hdg = -1.0;
    comes_home(k);
    if (alt >= 0.0)
        fms_told_altitude(c, alt);
    if (c->plan->app[0] != '\0') {
        sbx_app_words(name, sizeof name, c->plan->app_type, c->plan->app, c->plan->rwy_arr);
        tell(k, TL(lang(k), sweatbox_navcmd_return_app), a.joins, name, rounded(c->hold_alt));
    } else
        tell(k, TL(lang(k), sweatbox_navcmd_return_over), k->s->f->apt.icao, rounded(c->hold_alt), rw);
    return 0;
}

/* ---- which one it is ------------------------------------------------------------------------------------------------ */

enum { AIR = 1, DATA = 2, PLAN = 4 }; /* it has to be in the air; needs navigation data; or a flight plan, which it has from data */
static const struct {
    const char *name;
    int (*fn)(call *k);
    int needs;
} todo[] = {
    {"rte", do_rte, 0}, {"then", do_then, DATA}, {"via", do_via, DATA}, {"rejoin", do_rejoin, AIR | PLAN}, {"asfiled", do_asfiled, PLAN}, {"return", do_return, 0},
    {"int", do_int, AIR},
    {"radial", do_radial, AIR}, {"offset", do_offset, AIR | PLAN}, {"arc", do_arc, AIR}, {"depart", do_depart, AIR}, {"skipfix", do_skipfix, PLAN},
    {"sid", do_sid, DATA}, {"star", do_star, DATA}, {"rwy", do_rwy, 0}, {"procs", do_procs, DATA}, {"chart", do_chart, DATA},
    {"cvia", do_cvia, PLAN}, {"dvia", do_dvia, PLAN}, {"topalt", do_topalt, 0}, {"cfix", do_cfix, AIR | PLAN}, {"xalt", do_xalt, PLAN}, {"xspd", do_xspd, 0},
    {"hfix", do_hfix, AIR}, {"hhere", do_hhere, AIR}, {"xhold", do_xhold, AIR}, {"efc", do_efc, AIR},
    {"fix", do_fix, 0}, {"where", do_where, 0}, {"at", do_at, 0}, {"atx", do_atx, 0}, {"report", do_report, 0},
    {"expect", do_expect, 0}, {"ptac", do_ptac, AIR | DATA}, {"loc", do_loc, AIR}, {"visual", do_visual, AIR},
    {"circle", do_circle, AIR | PLAN}, {"sidestep", do_sidestep, AIR | PLAN}, {"capp", do_capp, AIR}, {"missed", do_missed, AIR},
    {"tld", do_tld, AIR}, {"trd", do_trd, AIR}, {"level", do_level, AIR}, {"exp", do_exp, AIR}, {"rate", do_rate, AIR},
    {"pd", do_pd, AIR}, {"block", do_block, AIR}, {"mach", do_mach, AIR}, {"rns", do_rns, AIR}, {"slowest", do_slowest, AIR},
    {"fastest", do_fastest, AIR}, {"fas", do_fas, AIR},
};

/* These say another route than the one it has filed; an approach does as well when it changes the arrival or the destination. */
static int reroutes(const call *k)
{
    static const char *const name[] = {"rte", "then", "via", "skipfix", "sid", "star", "return"};
    size_t i;
    for (i = 0; i < sizeof name / sizeof *name; i++)
        if (strcmp(k->cmd->name, name[i]) == 0)
            return 1;
    return 0;
}

typedef struct {
    char sid[8], star[8], arr[8];
    int planned;             /* it has a plan */
    int asks;                /* only a question */
} ways;

static ways ways_of(const call *k)
{
    ways w;
    const ac *c = k->c;
    memset(&w, 0, sizeof w);
    if (c == NULL)
        return w;
    w.asks = k->args[0] == '\0' && strcmp(k->cmd->name, "return") != 0;
    w.planned = c->plan != NULL;
    if (w.planned) {
        copy_str(w.sid, sizeof w.sid, c->plan->sid);
        copy_str(w.star, sizeof w.star, c->plan->star);
    }
    goes_to(c, w.arr);
    return w;
}

int nav_obey(call *k, int *rc)
{
    const ways was = ways_of(k);
    const char *const said = k->args;
    ways now_is;
    size_t i;
    if (strcmp(k->cmd->name, "wind") == 0) { /* of the air, not of the way through it: also without an airport */
        *rc = wind_obey(k);
        return 1;
    }
    if (strcmp(k->cmd->name, "clr") == 0) { /* the commands it is made of say what else changes */
        *rc = clr_obey(k);
        k->args = said;
        return 1;
    }
    for (i = 0; i < sizeof todo / sizeof *todo; i++) {
        if (strcmp(todo[i].name, k->cmd->name) != 0)
            continue;
        if (!sim_have(k->s))
            *rc = NO(k, sweatbox_refused_no_airport);
        else if ((todo[i].needs & AIR) && k->c->pub.on_ground)
            *rc = obey_no_now(k, TR(sweatbox_refused_not_airborne));
        else if (k->s->nav == NULL && ((todo[i].needs & DATA) || ((todo[i].needs & PLAN) && k->c->plan == NULL)))
            *rc = NO(k, sweatbox_fms_no_data);
        else {
            *rc = todo[i].fn(k);
            k->args = said; /* some put a line of their own there, which is gone now */
            if (*rc == 0 && k->c != NULL && k->c->plan != NULL) {
                now_is = ways_of(k);
                if (strcmp(k->cmd->name, "asfiled") == 0)
                    k->c->pub.rerouted = 0;
                else if ((reroutes(k) && !was.asks) || strcmp(was.arr, now_is.arr) != 0 ||
                         (was.planned && (strcmp(was.sid, now_is.sid) != 0 || strcmp(was.star, now_is.star) != 0)))
                    k->c->pub.rerouted = 1;
            }
        }
        return 1;
    }
    return 0;
}

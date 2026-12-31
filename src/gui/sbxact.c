/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What can be said to an aircraft now: see sbxact.h. */
#include "gui/sbxact.h"

#include "gui/sbxclear.h"

#include <math.h>
#include <string.h>

#include "gui/model.h"
#include "gui/sbxnav.h"
#include "sweatbox/cmd.h"
#include "sweatbox/fmstype.h"
#include "sweatbox/sim.h"
#include "sweatbox/types.h"
#include "text/gui.h"

static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

static void copy(char *dst, size_t cap, const char *src)
{
    gm_str s;
    gm_str_init(&s, dst, cap);
    gm_str_puts(&s, src);
}

static void copy_low(char *dst, size_t cap, const char *src)
{
    gm_str s;
    gm_str_init(&s, dst, cap);
    for (; *src != '\0'; src++)
        gm_str_putc(&s, low(*src));
}

static int text_cmp(const char *a, const char *b)
{
    while (*a != '\0' && low(*a) == low(*b)) {
        a++;
        b++;
    }
    return (unsigned char)low(*a) - (unsigned char)low(*b);
}

static int same(const char *a, const char *b) { return text_cmp(a, b) == 0; }

/* ---- what is known of it ------------------------------------------------------------------- */

typedef struct {
    const sca_seen *s;
    const v2_sbx_aircraft *a;
    const v2_sbx_fms *f;     /* with a leg at least, or NULL */
    const v2_sbx_leg *leg;   /* the one it flies, or NULL */
    const sbx_type *t;
    int air, ifr, helo;
    int spot, lifts;         /* a helicopter that comes down to a place, or has just left it */
    double agl;
    int has_rw;              /* rw: the runway it takes off from or lands on */
    sbx_runway rw;
    double u, w;             /* so far along that and beside it, feet */
    double off;              /* its nose against the course of that, right positive */
} facts;

static sbx_pt place_of(const v2_sbx_aircraft *a)
{
    sbx_pt p;
    p.lat = a->lat_e7 / 1e7;
    p.lon = a->lon_e7 / 1e7;
    return p;
}

static void look(const sca_seen *s, facts *k)
{
    const v2_sbx_aircraft *a = s->a;
    memset(k, 0, sizeof *k);
    k->s = s;
    k->a = a;
    k->t = sbx_type_like(a->type, a->engine != 0 ? (char)a->engine : 'J', (char)a->weight);
    k->air = sct_flies(a);
    k->ifr = a->rules != 'V';
    k->helo = a->helo != 0;
    if (s->f != NULL && s->f->nleg > 0 && a->fms != 0)
        k->f = s->f;
    if (k->f != NULL && a->fms_leg >= 0 && (uint32_t)a->fms_leg < k->f->nleg) {
        uint32_t i; /* the legs start a few before the one that it flies, which has a mark */
        for (i = 0; i < k->f->nleg && k->leg == NULL; i++)
            if (k->f->leg[i].flags & V2_SBX_L_ACTIVE)
                k->leg = &k->f->leg[i];
    }
    k->agl = a->alt_ft - (s->apt != NULL ? (double)s->apt->field_ft : 0.0);
    if (s->apt != NULL && a->runway[0] != '\0' && sbx_apt_runway(s->apt, a->runway, &k->rw) == 0) {
        sbx_pt p = place_of(a);
        double d = sbx_dist_ft(k->rw.start, p), h = sbx_angle(k->rw.course, sbx_bearing(k->rw.start, p)) * 0.017453292519943;
        k->has_rw = 1;
        k->u = d * cos(h);
        k->w = d * sin(h);
        k->off = sbx_angle(k->rw.course + s->apt->magvar, a->hdg);
    }
    k->spot = k->air && k->helo && a->st == SBX_ST_FINAL && (!k->has_rw || fabs(k->w) > 400.0);
    k->lifts = k->air && k->helo && a->st == SBX_ST_DEPARTING && a->runway[0] == '\0' && a->want_hdg < 0;
}

/* Miles to the middle of the airport's runways, 0 when it has none. */
static double from_field(const facts *k)
{
    const sbx_apt *p = k->s->apt;
    sbx_pt m = {0.0, 0.0};
    size_t i, n = 0;
    for (i = 0; p != NULL && i < p->ns; i++)
        if (p->s[i].kind == SBX_RUNWAY && p->s[i].npt > 0) {
            m.lat += p->s[i].pt[0].lat + p->s[i].pt[p->s[i].npt - 1u].lat;
            m.lon += p->s[i].pt[0].lon + p->s[i].pt[p->s[i].npt - 1u].lon;
            n += 2;
        }
    if (n == 0)
        return 0.0;
    m.lat /= (double)n;
    m.lon /= (double)n;
    return sbx_dist_nm(place_of(k->a), m);
}

double sca_miles(const sca_seen *s)
{
    facts k;
    look(s, &k);
    return from_field(&k);
}

/* The command of a line: its first word. */
static const sbx_cmd *command(const char *line) { return sbx_cmd_find(line, strcspn(line, " ;")); }
static int is(const sbx_cmd *c, const char *name) { return c != NULL && strcmp(c->name, name) == 0; }

/* It was told this last, so many seconds ago at most. */
static int told(const facts *k, const char *name, double most)
{
    const char *p = k->s->told, *q;
    if (p == NULL || p[0] == '\0' || k->s->told_s > most)
        return 0;
    while ((q = strchr(p, ';')) != NULL)
        for (p = q + 1; *p == ' '; p++) {}
    return is(command(p), name);
}

/* ---- the holds of its taxi route ------------------------------------------------------------- */

/* The first that still holds it; departure: that of the runway it takes off from. NULL. */
static const v2_sbx_hold *next_hold(const facts *k, int *departure)
{
    const v2_sbx_route *r = k->s->r;
    uint32_t i;
    *departure = 0;
    if (r == NULL || k->a->way == 0 || r->way != k->a->way)
        return NULL;
    for (i = 0; i < r->nhold && i < 32u; i++)
        if ((k->a->way_held >> i) & 1u) {
            *departure = k->a->runway[0] != '\0' && i + 1u == r->nhold && same(r->hold[i].name, k->a->runway);
            return &r->hold[i];
        }
    return NULL;
}

/* So many feet along its route is that point. */
static double route_ft(const v2_sbx_route *r, uint32_t point)
{
    double d = 0.0;
    uint32_t i;
    for (i = 1; i <= point && i < r->npoint && i < V2_SBX_ROUTE_POINTS; i++) {
        sbx_pt a, b;
        a.lat = r->point[i - 1u].lat_e7 / 1e7;
        a.lon = r->point[i - 1u].lon_e7 / 1e7;
        b.lat = r->point[i].lat_e7 / 1e7;
        b.lon = r->point[i].lon_e7 / 1e7;
        d += sbx_dist_ft(a, b);
    }
    return d;
}

/* It is pushed back, or was, and has not begun to taxi. */
static int pushed(const facts *k)
{
    const v2_sbx_route *r = k->s->r;
    return k->a->on_ground && r != NULL && k->a->way != 0 && r->way == k->a->way && r->back > 0 &&
           (r->back + 1u >= r->npoint || route_ft(r, r->back) > k->a->way_ft);
}

/* It holds short of the runway that it is to take off from. The runway of one that has just landed is that one still, and its way to the
 * stand can lead back across it. */
static int holds_at_departure(const facts *k)
{
    int dep;
    return k->a->st == SBX_ST_HOLD_SHORT && k->a->runway[0] != '\0' && same(k->a->hold_short, k->a->runway) && (next_hold(k, &dep) == NULL || dep);
}

/* At its runway, or on the way there with nothing in between. */
static int near_departure(const facts *k)
{
    const v2_sbx_aircraft *a = k->a;
    int dep;
    if (a->runway[0] == '\0' || pushed(k))
        return 0;
    if (a->st == SBX_ST_HOLD_SHORT)
        return holds_at_departure(k);
    if (a->st != SBX_ST_TAXI && a->st != SBX_ST_FOLLOW)
        return 0;
    return next_hold(k, &dep) != NULL && dep;
}

/* What it is to cross next, "" nothing. */
static void crossing(const facts *k, char out[SBX_NAME_MAX + 1])
{
    const v2_sbx_aircraft *a = k->a;
    int dep;
    const v2_sbx_hold *h;
    out[0] = '\0';
    if (!a->on_ground || pushed(k))
        return;
    if (a->st == SBX_ST_HOLD_SHORT) {
        if (!holds_at_departure(k))
            copy(out, SBX_NAME_MAX + 1u, a->hold_short);
        return;
    }
    if (a->st != SBX_ST_TAXI && a->st != SBX_ST_FOLLOW && a->st != SBX_ST_HOLD)
        return;
    h = next_hold(k, &dep);
    if (h != NULL && !dep)
        copy(out, SBX_NAME_MAX + 1u, h->name);
}

/* ---- its flight plan --------------------------------------------------------------------------- */

static const char *home(const facts *k) { return k->s->apt != NULL ? k->s->apt->icao : ""; }

/* The airport that it goes to, by its plan or what it has filed; "" it says none. */
static const char *goes_to(const facts *k) { return k->f != NULL && k->f->arr[0] != '\0' ? k->f->arr : k->a->arr; }

static int lands_here(const facts *k)
{
    const char *to = goes_to(k);
    return to[0] == '\0' || same(to, home(k));
}

/* The procedure's airport for this aircraft: that of its plan, else the session's. */
static const char *procs_of(const facts *k) { return k->f != NULL && k->f->arr[0] != '\0' ? k->f->arr : home(k); }

static int along(const facts *k) { return k->f != NULL && (k->a->lnav == LNAV_ON || k->a->lnav == LNAV_HOLD); }

/* Off its plan, or told to fly to a fix and no further: "on course" says something new. */
static int off_plan(const facts *k)
{
    if (k->a->fms == 0 || k->f == NULL)
        return 1;
    return k->a->lnav == LNAV_OFF ? !sbn_lands(k->a, k->f, home(k)) : k->a->lnav == LNAV_ON && sbn_over(k->f) < k->f->nleg;
}

/* Is there something of the plan that is not flown? */
static int ahead(const facts *k)
{
    uint32_t i;
    for (i = 0; k->f != NULL && i < k->f->nleg; i++)
        if (!(k->f->leg[i].flags & V2_SBX_L_DONE) && k->f->leg[i].sec != 4 && sbn_named(&k->f->leg[i]))
            return 1;
    return 0;
}

/* ... behind the hold that it flies or flies to: the plan goes on after it. Where that has a gap, one that flies along it gets no further
 * by itself. */
static int goes_on(const facts *k)
{
    uint32_t i;
    for (i = 0; k->f != NULL && i < k->f->nleg && !(k->a->lnav != LNAV_OFF && (k->f->leg[i].flags & V2_SBX_L_GAP) && !(k->f->leg[i].flags & V2_SBX_L_DONE)); i++)
        if (!(k->f->leg[i].flags & (V2_SBX_L_DONE | V2_SBX_L_HOLD)) && k->f->leg[i].sec != 4 && sbn_named(&k->f->leg[i]))
            return 1;
    return 0;
}

/* Taken off its final by a heading: the runway is still ahead in its plan. */
static int runway_ahead(const facts *k)
{
    uint32_t i;
    for (i = 0; k->f != NULL && k->a->lnav == LNAV_OFF && !sbn_lands(k->a, k->f, home(k)) && i < k->f->nleg; i++)
        if ((k->f->leg[i].flags & (V2_SBX_L_DONE | V2_SBX_L_MAP)) == V2_SBX_L_MAP)
            return 1;
    return 0;
}

/* Along its plan nothing comes before the runway any more. */
static int runway_next(const facts *k)
{
    uint32_t i;
    for (i = 0; k->f != NULL && i < k->f->nleg; i++)
        if (!(k->f->leg[i].flags & V2_SBX_L_DONE))
            return (k->f->leg[i].flags & V2_SBX_L_MAP) != 0;
    return 0;
}

/* The altitude that its departure (up) or arrival leads it to by what is published; -1: none. */
static int leads_to(const facts *k, int up)
{
    uint32_t i;
    int to = -1;
    for (i = 0; k->f != NULL && i < k->f->nleg; i++) {
        const v2_sbx_leg *l = &k->f->leg[i];
        if ((l->flags & V2_SBX_L_DONE) || l->alt == SBX_ALT_NONE || l->name[0] == '(')
            continue;
        if (up ? l->sec == 1 : l->sec == 2)
            to = l->alt == SBX_ALT_BETWEEN && !up ? l->alt2 : l->alt1;
        else if (!up && l->sec == 3) {
            if (to < 0)
                to = l->alt1;
            break;
        }
    }
    return to;
}

static int by_published(const facts *k, int up)
{
    int to = leads_to(k, up);
    return along(k) && to >= 0 && (up ? k->a->alt_ft < to - 300 : k->a->alt_ft > to + 300);
}

static int limits(const facts *k, int speed)
{
    uint32_t i;
    for (i = 0; k->f != NULL && i < k->f->nleg; i++)
        if (!(k->f->leg[i].flags & V2_SBX_L_DONE) && k->f->leg[i].sec != 4 &&
            (speed ? k->f->leg[i].spd != SBX_SPD_NONE : k->f->leg[i].alt != SBX_ALT_NONE && k->f->leg[i].name[0] != '('))
            return 1;
    return 0;
}

/* ---- runways and approaches ------------------------------------------------------------------------ */

/* "28L" of an approach's name, "I28L", "R28LZ". */
static void app_runway(const char *app, char out[4])
{
    const char *p = app + strcspn(app, "0123456789");
    size_t n = strspn(p, "0123456789");
    out[0] = '\0';
    if (n == 0 || n > 2u)
        return;
    memcpy(out, p, n);
    if (p[n] != '\0' && strchr("LRC", p[n]) != NULL) {
        out[n] = p[n];
        n++;
    }
    out[n] = '\0';
}

static int one_of(int st, unsigned set) { return (int)((set >> st) & 1u); }
#define ST(x) (1u << SBX_ST_##x)
#define ROLLS (ST(TAKEOFF) | ST(LANDING))
#define LEGS (ST(UPWIND) | ST(CROSSWIND) | ST(DOWNWIND) | ST(BASE) | ST(FINAL))

static int has_runway(const facts *k, const char *name)
{
    sbx_runway r;
    return name != NULL && name[0] != '\0' && k->s->apt != NULL && sbx_apt_runway(k->s->apt, name, &r) == 0;
}

static void runway_for(const facts *k, char out[SBX_NAME_MAX + 1])
{
    const sbx_apt *p = k->s->apt;
    const v2_sbx_aircraft *a = k->a;
    char rw[4];
    double best = -1.0;
    size_t i;
    int e;
    out[0] = '\0';
    if (p == NULL)
        return;
    if (a->on_ground) {
        copy(out, SBX_NAME_MAX + 1u, a->runway);
        return;
    }
    if (((one_of(a->st, LEGS) && a->traffic != 0) || a->st == SBX_ST_FINAL || (a->app_cleared && lands_here(k))) && has_runway(k, a->runway)) {
        /* in the circuit of a runway, or led to another one than its plan has: beside it, or by a circle */
        copy(out, SBX_NAME_MAX + 1u, a->runway);
        return;
    }
    if (k->f != NULL && lands_here(k)) {
        app_runway(k->f->app, rw);
        copy(out, SBX_NAME_MAX + 1u, has_runway(k, rw) ? rw : k->f->rwy_arr);
        if (has_runway(k, out))
            return;
    }
    copy(out, SBX_NAME_MAX + 1u, a->st == SBX_ST_DEPARTING && !has_runway(k, k->s->runway) ? a->runway : a->st != SBX_ST_DEPARTING ? a->runway : "");
    if (out[0] == '\0' && has_runway(k, k->s->runway))
        copy(out, SBX_NAME_MAX + 1u, k->s->runway);
    if (out[0] != '\0')
        return;
    for (i = 0; i < p->ns; i++) /* the longest, and of its ends the one that lies ahead */
        for (e = 0; e < 2 && p->s[i].kind == SBX_RUNWAY; e++) {
            sbx_runway r;
            double v;
            const char *name = e ? p->s[i].name2 : p->s[i].name;
            if (name[0] == '\0' || sbx_apt_runway(p, name, &r) != 0)
                continue;
            v = r.length_ft + 0.5 * cos(sbx_angle(r.course, sbx_bearing(place_of(a), r.threshold)) * 0.017453292519943);
            if (v > best) {
                best = v;
                copy(out, SBX_NAME_MAX + 1u, name);
            }
        }
}

void sca_runway(const sca_seen *s, char out[SBX_NAME_MAX + 1])
{
    facts k;
    look(s, &k);
    runway_for(&k, out);
}

/* The runway that it uses, "" none, and what that says about the one in use: one that lands more than all that only plan to, and one of those
 * more than all that leave. One that comes in has its runway only from the final on; before that it is in the name of the approach that it
 * expects or is cleared for, or its plan says it. */
#define LANDS 1000000
#define PLANS 1000
static int uses(const v2_sbx_aircraft *a, const v2_sbx_fms *f, const char *apt, char rw[SBX_NAME_MAX + 1])
{
    char r4[4] = "";
    copy(rw, SBX_NAME_MAX + 1u, a->runway);
    if (a->st >= SBX_ST_UPWIND && a->st <= SBX_ST_LANDING && rw[0] != '\0')
        return LANDS;
    if (!a->on_ground && a->approach[0] != '\0' && (a->arr[0] == '\0' || same(a->arr, apt)))
        app_runway(a->approach, r4);
    if (r4[0] != '\0') {
        copy(rw, SBX_NAME_MAX + 1u, r4);
        return LANDS;
    }
    if (a->on_ground || f == NULL || f->rwy_arr[0] == '\0' || !same(f->arr, apt))
        return 1;
    copy(rw, SBX_NAME_MAX + 1u, f->rwy_arr);
    return PLANS;
}

void sca_in_use(const v2_sbx_aircraft *ac, size_t n, const sbxc *box, sca_fms_of *fms, const char *apt, uint64_t but, int small, char out[SBX_NAME_MAX + 1])
{
    struct {
        char name[SBX_NAME_MAX + 1];
        long long says;
    } r[24];
    size_t i, k, nr = 0;
    long long most = 0;
    out[0] = '\0';
    for (i = 0; i < n; i++) {
        char rw[SBX_NAME_MAX + 1];
        int says;
        if (ac[i].session == but || (!small && ac[i].weight == 'S'))
            continue;
        says = uses(&ac[i], fms != NULL && ac[i].fms != 0 && !ac[i].on_ground ? fms(box, ac[i].session) : NULL, apt, rw);
        for (k = 0; k < nr && !same(r[k].name, rw); k++) {}
        if (rw[0] == '\0' || k == sizeof r / sizeof *r)
            continue;
        if (k == nr) {
            copy(r[nr].name, sizeof r[nr].name, rw);
            r[nr++].says = 0;
        }
        r[k].says += says;
    }
    for (k = 0; k < nr; k++)
        if (r[k].says > most || (r[k].says == most && text_cmp(r[k].name, out) < 0)) {
            most = r[k].says;
            copy(out, SBX_NAME_MAX + 1u, r[k].name);
        }
}

/* Where a line names a runway or an approach: in its first word, or in the second when the first is none ("expect visual 28r"); only in the
 * second; in its last; nowhere. */
enum { NOWHERE = 0, FIRST_WORD, SECOND_WORD, LAST_WORD };
static int names_runway(const char *cmd)
{
    static const char *const FIRST_OF[] = {"app", "expect", "return", "loc", "visual", "cl", "circle", "sidestep", "rwy", "elc", "eld", "elb", "erc", "erd", "erb", "ef"};
    size_t i;
    for (i = 0; i < sizeof FIRST_OF / sizeof *FIRST_OF; i++)
        if (strcmp(cmd, FIRST_OF[i]) == 0)
            return FIRST_WORD;
    return strcmp(cmd, "star") == 0 ? SECOND_WORD : strcmp(cmd, "ptac") == 0 ? LAST_WORD : NOWHERE;
}

int sca_lands_on(const char *line, const v2_sbx_aircraft *a, const sbx_apt *apt, const char *icao, char out[SBX_NAME_MAX + 1])
{
    const sbx_cmd *c = sbx_cmd_find(line, strcspn(line, " "));
    int where = c != NULL ? names_runway(c->name) : NOWHERE, at;
    const char *p = line;
    char rw[SBX_NAME_MAX + 1] = "", r4[4] = "";
    sbx_runway r;
    out[0] = '\0';
    if (where == NOWHERE || a->on_ground || apt == NULL || (a->arr[0] != '\0' && !same(a->arr, icao) && strcmp(c->name, "return") != 0))
        return 0;
    for (at = 0; *p != '\0' && !(at == 2 && where == FIRST_WORD && r4[0] != '\0'); at++) {
        size_t n = strcspn(p, " "), i;
        char word[24] = "";
        for (i = 0; i < n && i + 1u < sizeof word; i++)
            word[i] = (char)(p[i] >= 'a' && p[i] <= 'z' ? p[i] - 32 : p[i]);
        if (strcmp(word, "BEHIND") == 0) /* of whom comes then */
            break;
        if (at == 2 || (at == 1 && where != SECOND_WORD) || (at > 2 && where == LAST_WORD))
            app_runway(word, r4);
        for (p += n; *p == ' '; p++) {}
    }
    if (r4[0] != '\0')
        copy(rw, sizeof rw, r4);
    else if (uses(a, NULL, icao, rw) != LANDS) /* "app" alone: what it expects */
        return 0;
    if (sbx_apt_runway(apt, rw, &r) != 0)
        return 0;
    copy(out, SBX_NAME_MAX + 1u, rw);
    return 1;
}

/* The approach that it is most likely cleared for: that of its plan, else the best one to its runway. id "" there is none; without
 * navigation data it is the runway's name. name: as it is said. */
static void approach_for(const facts *k, char id[12], char name[24])
{
    char rw[SBX_NAME_MAX + 1], r4[4];
    sbn_proc p[1];
    id[0] = name[0] = '\0';
    if (k->s->data && k->f != NULL && k->f->app[0] != '\0') {
        app_runway(k->f->app, r4);
        copy_low(id, 12, k->f->app);
        sbx_app_words(name, 24, k->f->app[0], k->f->app, r4);
        return;
    }
    runway_for(k, rw);
    if (k->s->data && k->s->nav != NULL && k->ifr) {
        const char *apt = procs_of(k);
        if (same(apt, home(k)) ? rw[0] != '\0' && sbn_procs(k->s->nav, apt, SBX_NP_APPROACH, rw, p, 1) > 0
                               : sbn_procs(k->s->nav, apt, SBX_NP_APPROACH, "", p, 1) > 0) {
            copy_low(id, 12, p[0].id);
            copy(name, 24, p[0].name);
            return;
        }
    }
    if (rw[0] != '\0' && lands_here(k)) {
        copy_low(id, 12, rw);
        copy(name, 24, rw);
    }
}

/* It names no procedure, only the runway: without navigation data, and for one that flies by sight. It goes straight to the final then,
 * and a heading would not last. */
static int by_runway(const facts *k, const char *id) { return !k->s->data || (id[0] >= '0' && id[0] <= '9'); }

/* How it would come into the circuit from where it is: straight in, or into the downwind on its side of the runway. */
static int joins(const facts *k)
{
    char rw[SBX_NAME_MAX + 1];
    sbx_runway r;
    double h;
    runway_for(k, rw);
    if (rw[0] == '\0' || sbx_apt_runway(k->s->apt, rw, &r) != 0)
        return 0;
    h = sbx_angle(r.course, sbx_bearing(r.threshold, place_of(k->a))); /* 180: on the final */
    return fabs(h) > 150.0 && sbx_dist_nm(r.threshold, place_of(k->a)) > 2.0 ? 2 : h < 0.0 ? -1 : 1;
}

/* Another runway in the same direction, close beside this one; "" none. */
static void parallel(const facts *k, char out[SBX_NAME_MAX + 1])
{
    const sbx_apt *p = k->s->apt;
    sbx_runway r;
    double best = 1.1 * 6076.12;
    size_t i;
    int e;
    out[0] = '\0';
    for (i = 0; k->has_rw && i < p->ns; i++)
        for (e = 0; e < 2 && p->s[i].kind == SBX_RUNWAY && (int)i != k->rw.surface; e++) {
            const char *name = e ? p->s[i].name2 : p->s[i].name;
            double d;
            if (name[0] == '\0' || sbx_apt_runway(p, name, &r) != 0 || fabs(sbx_angle(r.course, k->rw.course)) > 12.0)
                continue;
            d = sbx_dist_ft(k->rw.threshold, r.threshold);
            d = fabs(d * sin(sbx_angle(k->rw.course, sbx_bearing(k->rw.threshold, r.threshold)) * 0.017453292519943));
            if (d < best) {
                best = d;
                copy(out, SBX_NAME_MAX + 1u, name);
            }
        }
}

/* ---- would the simulation do it? ------------------------------------------------------------------- */

typedef int rule(const facts *k, const char *arg);

static int may_any(const facts *k, const char *arg) { return (void)k, (void)arg, 1; }
static int may_air(const facts *k, const char *arg) { return (void)arg, k->air; }

/* It flies, and nothing that it cannot leave: it can be sent somewhere. */
static int may_fly(const facts *k, const char *arg)
{
    (void)arg;
    return k->air && !k->spot && !k->lifts && !(k->a->st == SBX_ST_FINAL && k->agl < 380.0);
}

static int may_data(const facts *k, const char *arg) { return k->s->data && may_fly(k, arg); }
static int may_numbers(const facts *k, const char *arg) { return (void)arg, (k->air && !k->spot) || k->a->st == SBX_ST_TAKEOFF; }

static int turns_in(const facts *k) /* from base to final */
{
    return k->air && k->a->st == SBX_ST_BASE && k->has_rw && fabs(k->off) < 70.0;
}

static int may_taxi(const facts *k, const char *arg)
{
    const v2_sbx_aircraft *a = k->a;
    (void)arg;
    if (k->s->apt == NULL)
        return 0;
    if (k->air)
        return (a->st == SBX_ST_FINAL || turns_in(k)) && a->landing == SBX_LAND_FULL_STOP && !k->spot && k->has_rw && !a->missed;
    if (a->st == SBX_ST_LANDING)
        return a->landing == SBX_LAND_FULL_STOP;
    return a->st != SBX_ST_TAKEOFF;
}

static int may_push(const facts *k, const char *arg)
{
    (void)arg;
    return k->a->on_ground && !k->helo && k->a->gs_kt == 0 &&
           one_of(k->a->st, ST(PARKED) | ST(TAXI) | ST(HOLD) | ST(FOLLOW) | ST(HOLD_SHORT) | ST(CLEAR));
}

static int may_hold(const facts *k, const char *arg)
{
    (void)arg;
    return k->a->on_ground && k->a->way != 0 && one_of(k->a->st, ST(TAXI) | ST(FOLLOW) | ST(CLEARING)) && !told(k, "hold", 60.0);
}

static int may_go_on(const facts *k, const char *arg)
{
    const v2_sbx_aircraft *a = k->a;
    (void)arg;
    if (!a->on_ground || a->way == 0)
        return 0;
    return a->st == SBX_ST_HOLD || (a->st == SBX_ST_TAXI && told(k, "hold", 60.0)) || (a->st == SBX_ST_HOLD_SHORT && !holds_at_departure(k));
}

static int may_cross(const facts *k, const char *arg)
{
    const v2_sbx_route *r = k->s->r;
    char x[SBX_NAME_MAX + 1];
    uint32_t i;
    crossing(k, x);
    if (x[0] == '\0')
        return 0;
    if (arg[0] == '\0' || same(arg, x))
        return 1;
    for (i = 0; r != NULL && r->way == k->a->way && i < r->nhold && i < 32u; i++)
        if (((k->a->way_held >> i) & 1u) && same(arg, r->hold[i].name) && !same(arg, k->a->runway))
            return 1;
    return 0;
}

static int may_not_stop(const facts *k, const char *arg)
{
    (void)arg;
    return !k->spot && one_of(k->a->st, ST(FINAL) | ST(LANDING) | ST(CLEARING));
}

static int may_pass(const facts *k, const char *arg) { return (void)arg, k->a->st == SBX_ST_FOLLOW; }
static int may_taxi_speed(const facts *k, const char *arg) { return (void)arg, k->a->on_ground && !one_of(k->a->st, ROLLS); }

static int may_line_up(const facts *k, const char *arg)
{
    (void)arg;
    return near_departure(k) || (k->a->st == SBX_ST_POSITION && k->a->cleared_takeoff);
}

/* `hs` says "hold short after all" to an aircraft that lines up; with a name behind it, once there is such a command, where one that
 * taxies holds short. */
static int may_hold_short(const facts *k, const char *arg)
{
    const sbx_cmd *c = sbx_cmd_find("hs", 2);
    const v2_sbx_route *r = k->s->r;
    int points = c != NULL && c->params[0] != '\0';
    double v, left;
    if (arg[0] != '\0')
        return points && k->a->on_ground && k->a->way != 0 && !pushed(k) &&
               one_of(k->a->st, ST(TAXI) | ST(FOLLOW) | ST(HOLD) | ST(HOLD_SHORT) | ST(CLEARING));
    if (r == NULL || r->way != k->a->way || k->a->way == 0 || r->nhold == 0 || r->nhold > V2_SBX_ROUTE_HOLDS || pushed(k) ||
        !(k->a->cleared_takeoff || told(k, "pos", 1e9)) || !one_of(k->a->st, ST(TAXI) | ST(FOLLOW) | ST(HOLD_SHORT) | ST(POSITION)))
        return 0;
    /* past the line, or too fast to stop before it, there is no way back */
    v = k->a->gs_kt * 1.68781;
    left = route_ft(r, r->hold[r->nhold - 1u].at) - k->a->way_ft;
    return left > 0.15 * v * v + (v > 0.0 ? 25.0 : 1.0);
}

static int may_take_off(const facts *k, const char *arg)
{
    (void)arg;
    return k->a->runway[0] != '\0' && k->a->on_ground && (near_departure(k) || k->a->st == SBX_ST_POSITION);
}

static int may_lift(const facts *k, const char *arg)
{
    (void)arg;
    return k->helo && k->a->on_ground && !one_of(k->a->st, ROLLS) && k->a->gs_kt < 3;
}

static int may_cancel_take_off(const facts *k, const char *arg)
{
    (void)arg;
    if (!k->a->on_ground || !k->a->cleared_takeoff)
        return 0;
    return k->a->st != SBX_ST_TAKEOFF || k->a->gs_kt < 0.7 * k->t->rotate_kt;
}

static int may_altitude(const facts *k, const char *arg)
{
    int64_t n;
    if (!may_numbers(k, arg) || (k->a->st == SBX_ST_TAKEOFF && k->a->traffic != 0)) /* into the circuit: that has its own altitude */
        return 0;
    return arg[0] == '\0' || k->s->apt == NULL || slice_to_i64(slice_cstr(arg), &n) != 0 || (double)n >= k->s->apt->field_ft;
}

static int may_level(const facts *k, const char *arg) { return (void)arg, k->air && !k->spot && !k->lifts && k->a->st != SBX_ST_FINAL && k->a->vnav != VNAV_GLIDE; }
static int may_land(const facts *k, const char *arg) { return (void)arg, k->helo && k->air; }
static int may_circle_here(const facts *k, const char *arg) { return (void)arg, k->air && !k->spot && !k->lifts && k->agl > 380.0; }

/* The nose is where it is on that part of the circuit: it does not turn, and makes no 360. */
static int straight(const facts *k)
{
    double to = 0.0, side = k->a->traffic > 0 ? 90.0 : -90.0;
    if (!k->has_rw)
        return 1;
    switch (k->a->st) {
    case SBX_ST_CROSSWIND: to = side; break;
    case SBX_ST_DOWNWIND: to = 180.0; break;
    case SBX_ST_BASE: to = -side; break;
    case SBX_ST_UPWIND:
    case SBX_ST_FINAL: break;
    default: return 1;
    }
    if (k->a->traffic == 0 && one_of(k->a->st, ST(CROSSWIND) | ST(BASE)))
        return fabs(fabs(k->off) - 90.0) < 20.0;
    return fabs(sbx_angle(to, k->off)) < 20.0;
}

/* In the circuit of a runway, or on its way into it. An older server does not say so. */
static int rounds(const facts *k) { return k->air && k->has_rw && k->a->traffic != 0 && k->a->circuit_nm10 > 0 && !k->spot; }

static int turned_lately(const facts *k)
{
    return told(k, "ml3", 150.0) || told(k, "mr3", 150.0) || told(k, "m2", 110.0) || told(k, "mls", 90.0) || told(k, "mrs", 90.0);
}

static int may_360(const facts *k, const char *arg) { return may_circle_here(k, arg) && straight(k) && !turned_lately(k); }

static int may_270(const facts *k, const char *arg)
{
    (void)arg;
    return k->air && one_of(k->a->st, LEGS & ~ST(FINAL)) && !k->a->app_cleared && straight(k) && !turned_lately(k) &&
           !(k->a->circuit & V2_SBX_CIRCUIT_270);
}

static int may_no_270(const facts *k, const char *arg)
{
    (void)arg;
    return k->air && one_of(k->a->st, LEGS & ~ST(FINAL)) && (rounds(k) ? (k->a->circuit & V2_SBX_CIRCUIT_270) != 0 : told(k, "m2", 60.0));
}

static int may_s_turns(const facts *k, const char *arg)
{
    double v = k->a->gs_kt * 1.68781, r, small = k->t->weight == 'S' ? 0.45 : k->t->weight == 'M' ? 0.8 : 1.3, thr;
    (void)arg;
    if (!k->air || k->spot || k->a->st != SBX_ST_FINAL || !k->has_rw || !straight(k) || fabs(k->w) > 300.0 || turned_lately(k))
        return 0;
    r = fmax(v * v / (32.174 * tan(k->t->bank * 0.8 * 0.017453292519943)), v / (6.0 * 0.017453292519943));
    thr = sbx_dist_ft(k->rw.start, k->rw.threshold);
    return thr - k->u - small * 6076.12 > 2.2 * 3.6 * r;
}

static int may_extend(const facts *k, const char *arg)
{
    (void)arg;
    return k->air && k->a->traffic != 0 && one_of(k->a->st, ST(UPWIND) | ST(CROSSWIND) | ST(DOWNWIND) | ST(DEPARTING));
}

static int may_crosswind(const facts *k, const char *arg) { return (void)arg, k->air && k->a->traffic != 0 && one_of(k->a->st, ST(UPWIND) | ST(DEPARTING)); }
static int may_downwind(const facts *k, const char *arg) { return (void)arg, k->air && k->a->st == SBX_ST_CROSSWIND; }

static int may_base(const facts *k, const char *arg) /* once it is past the threshold */
{
    (void)arg;
    return k->air && k->a->st == SBX_ST_DOWNWIND && k->has_rw && k->u < sbx_dist_ft(k->rw.start, k->rw.threshold) - 100.0;
}

static int may_shorten(const facts *k, const char *arg)
{
    (void)arg;
    return k->air && k->a->traffic != 0 && !turns_in(k) &&
           (one_of(k->a->st, ST(CROSSWIND) | ST(DOWNWIND) | ST(BASE)) || (rounds(k) && k->a->st != SBX_ST_FINAL));
}

static int may_size(const facts *k, const char *arg) { return (void)arg, k->air && k->a->traffic != 0 && one_of(k->a->st, LEGS | ST(DEPARTING)); }

/* Round and round: from the runway, or right behind it. */
static int may_stay(const facts *k, const char *arg)
{
    const v2_sbx_aircraft *a = k->a;
    (void)arg;
    if (a->runway[0] == '\0' || k->spot || pushed(k))
        return 0;
    if (a->on_ground)
        return one_of(a->st, ST(TAXI) | ST(HOLD_SHORT) | ST(FOLLOW) | ST(POSITION) | ST(TAKEOFF) | ST(STOPPED));
    if (one_of(a->st, ST(FINAL) | ST(UPWIND)))
        return 1;
    return a->st == SBX_ST_DEPARTING && a->lnav == LNAV_OFF && k->has_rw && fabs(k->off) < 8.0 && fabs(k->w) < 1300.0;
}

static int may_join(const facts *k, const char *arg)
{
    return k->air && !k->spot && !k->lifts && (arg[0] == '\0' || has_runway(k, arg)) && !(k->a->st == SBX_ST_FINAL && k->agl < 380.0);
}

static int may_end(const facts *k, const char *arg) /* how it lands */
{
    const v2_sbx_aircraft *a = k->a;
    (void)arg;
    if (k->spot || a->runway[0] == '\0')
        return 0;
    if (a->on_ground)
        return a->traffic != 0 && one_of(a->st, ST(TAXI) | ST(HOLD_SHORT) | ST(FOLLOW) | ST(POSITION) | ST(TAKEOFF));
    return one_of(a->st, LEGS) || (a->st == SBX_ST_DEPARTING && a->traffic != 0);
}

static int may_start_again(const facts *k, const char *arg) { return (void)arg, k->a->st == SBX_ST_STOPPED && k->a->landing == SBX_LAND_STOP_GO; }

/* On the approach of its plan, before the runway. */
static int on_approach(const facts *k)
{
    return k->air && k->f != NULL && k->leg != NULL && k->leg->sec == 3 && k->a->lnav == LNAV_ON && k->a->app_cleared && !k->a->missed;
}

static int may_go_around(const facts *k, const char *arg)
{
    (void)arg;
    return !k->spot && ((k->air && k->a->st == SBX_ST_FINAL) || turns_in(k) || on_approach(k));
}

static int may_miss(const facts *k, const char *arg) { return (void)arg, on_approach(k); }

static int may_exit(const facts *k, const char *arg)
{
    const v2_sbx_aircraft *a = k->a;
    (void)arg;
    if (k->spot || a->landing != SBX_LAND_FULL_STOP || a->runway[0] == '\0')
        return 0;
    return (k->air && a->st == SBX_ST_FINAL) || turns_in(k) || (a->st == SBX_ST_LANDING && a->way == 0);
}

static int may_exit_at(const facts *k, const char *arg)
{
    return may_exit(k, arg) || k->a->st == SBX_ST_STOPPED;
}

/* Land and hold short: is there a runway that crosses this one, and room before it? */
static int may_hold_short_landing(const facts *k, const char *arg)
{
    const sbx_apt *p = k->s->apt;
    size_t i;
    (void)arg;
    if (!k->air || !k->has_rw || k->spot || !one_of(k->a->st, ST(FINAL) | ST(BASE) | ST(DOWNWIND)))
        return 0;
    for (i = 0; i < p->ns; i++) {
        sbx_join_at at[1];
        const sbx_surface *s = &p->s[i];
        if (s->kind == SBX_RUNWAY && (int)i != k->rw.surface && sbx_surface_joins(s, &p->s[k->rw.surface], at, 1) > 0 &&
            sbx_dist_ft(k->rw.threshold, s->pt[at[0].ia]) > 4000.0)
            return 1;
    }
    return 0;
}

/* ---- with navigation data */

static int may_plan(const facts *k, const char *arg) { return may_fly(k, arg) && ahead(k); }

/* Behind the fix that it flies to; a leg that ends elsewhere has nothing to go on from. */
static int may_then(const facts *k, const char *arg)
{
    return k->s->data && may_plan(k, arg) && k->leg != NULL && sbn_named(k->leg) && !(k->leg->flags & (V2_SBX_L_MAP | V2_SBX_L_OPEN)) && k->leg->sec < 3;
}

/* Is there a fix that the plan can do without: not the last, and not what the final approach needs? */
static int may_skip(const facts *k, const char *arg)
{
    uint32_t i, last = 0;
    if (!may_plan(k, arg))
        return 0;
    for (i = 0; i < k->f->nleg; i++)
        last = i;
    for (i = 0; i < last; i++) {
        const v2_sbx_leg *l = &k->f->leg[i];
        if (!(l->flags & (V2_SBX_L_DONE | V2_SBX_L_FAF | V2_SBX_L_MAP)) && l->sec != 4 && sbn_named(l))
            return 1;
    }
    return 0;
}

static int may_jet(const facts *k, const char *arg) { return may_fly(k, arg) && k->a->engine == 'J'; }

static int may_rejoin(const facts *k, const char *arg)
{
    if (!may_fly(k, arg) || !k->s->data)
        return 0;
    return k->a->fms != 0 ? goes_on(k) || runway_ahead(k) : k->ifr && k->a->route[0] != '\0' && !lands_here(k);
}

/* Does the navigation data know a fix of the route that it has filed? */
static int knows_route(const facts *k)
{
    const char *z = k->a->route;
    if (k->s->nav == NULL)
        return 1;
    while (*z != '\0') {
        char w[12];
        size_t n = strcspn(z, " ./");
        if (n >= 2u && n < sizeof w) {
            memcpy(w, z, n);
            w[n] = '\0';
            if (sbx_nav_find(k->s->nav, w, place_of(k->a), "", 0) != SBX_NAV_NONE)
                return 1;
        }
        z += n;
        z += strspn(z, " ./");
    }
    return 0;
}

static int may_as_filed(const facts *k, const char *arg)
{
    if (!k->s->data || !k->ifr || !knows_route(k))
        return 0;
    if (k->a->on_ground)
        return k->a->fms == 0 && !one_of(k->a->st, ROLLS | ST(CLEARING) | ST(CLEAR) | ST(STOPPED)) && !same(k->a->dep, k->a->arr) && same(k->a->dep, home(k));
    return may_fly(k, arg) && ahead(k) && !lands_here(k);
}

static int may_climb_via(const facts *k, const char *arg)
{
    if (!k->s->data || (k->air && !may_fly(k, arg)))
        return 0;
    if (!k->air)
        return k->f != NULL && k->f->sid[0] != '\0' && !one_of(k->a->st, ROLLS | ST(CLEARING) | ST(CLEAR) | ST(STOPPED));
    return k->f != NULL && k->f->sid[0] != '\0' && by_published(k, 1);
}

static int may_descend_via(const facts *k, const char *arg) { return may_data(k, arg) && k->f != NULL && k->f->star[0] != '\0' && by_published(k, 0); }

static int may_approach(const facts *k, const char *arg)
{
    if (!may_fly(k, arg))
        return 0;
    if (arg[0] == '\0')
        return k->s->data ? k->f != NULL && k->f->app[0] != '\0' && !k->a->missed : k->s->apt != NULL;
    return k->s->data || has_runway(k, arg);
}

/* Has the navigation data procedures of that kind for the airport that it leaves, or goes to? Not known: yes. */
static int has_procs(const facts *k, int kind)
{
    sbn_proc p[1];
    const char *apt = kind == SBX_NP_SID ? (k->f != NULL && k->f->dep[0] != '\0' ? k->f->dep : k->a->dep[0] != '\0' ? k->a->dep : home(k)) : procs_of(k);
    return k->s->nav == NULL || sbn_procs(k->s->nav, apt, kind, "", p, 1) > 0;
}

static int may_expect(const facts *k, const char *arg) { return may_data(k, arg) && has_procs(k, SBX_NP_APPROACH); }
static int may_localizer(const facts *k, const char *arg)
{
    char rw[SBX_NAME_MAX + 1];
    sbn_proc p[8];
    size_t i, n;
    if (!may_data(k, arg) || k->s->nav == NULL)
        return 0;
    copy(rw, sizeof rw, arg);
    for (i = 0; rw[i] != '\0'; i++)
        rw[i] = rw[i] >= 'a' && rw[i] <= 'z' ? (char)(rw[i] - 'a' + 'A') : rw[i];
    n = sbn_procs(k->s->nav, procs_of(k), SBX_NP_APPROACH, rw, p, sizeof p / sizeof *p);
    for (i = 0; i < n && i < sizeof p / sizeof *p; i++)
        if (strchr("IBLXG", p[i].type) != NULL)
            return 1;
    return 0;
}
static int may_visual(const facts *k, const char *arg)
{
    char rw[8];
    size_t n = strcspn(arg, " ");
    if (!may_data(k, arg))
        return 0;
    if (n == 0)
        return 1;
    copy(rw, n + 1u < sizeof rw ? n + 1u : sizeof rw, arg);
    return has_runway(k, rw);
}
static int may_circle(const facts *k, const char *arg)
{
    return may_data(k, arg) && k->f != NULL && k->f->app[0] != '\0' && !k->a->missed && lands_here(k) && (arg[0] == '\0' || has_runway(k, arg));
}
static int may_sidestep(const facts *k, const char *arg)
{
    char p[SBX_NAME_MAX + 1];
    parallel(k, p);
    return may_circle(k, arg) && p[0] != '\0';
}
static int may_cancel_approach(const facts *k, const char *arg) { return may_data(k, arg) && k->a->app_cleared; }
static int holds(const facts *k) { return k->a->lnav == LNAV_HOLD && (k->leg == NULL || (k->leg->flags & V2_SBX_L_HOLD)); /* its plan can have changed */ }
static int may_further(const facts *k, const char *arg) { return may_data(k, arg) && holds(k); }
/* The next hold of its plan that it is not in yet, NULL: none. */
static const v2_sbx_leg *hold_ahead(const facts *k)
{
    int first, i = k->f != NULL && !holds(k) ? sbn_hold(k->f, k->a->missed, "", &first) : -1;
    return i >= 0 ? &k->f->leg[i] : NULL;
}
static int may_leave_hold(const facts *k, const char *arg) { return may_data(k, arg) && (holds(k) || hold_ahead(k) != NULL); }
static int may_offset(const facts *k, const char *arg)
{
    return may_data(k, arg) && k->a->lnav == LNAV_ON && k->leg != NULL && k->leg->sec < 3 && !k->a->app_cleared && !k->a->missed && ahead(k) &&
           !(k->leg + 1 < k->f->leg + k->f->nleg && (k->leg[1].flags & V2_SBX_L_HOLD)); /* nor just before a hold */
}
static int may_lift_altitudes(const facts *k, const char *arg) { return may_data(k, arg) && limits(k, 0); }
static int may_lift_speeds(const facts *k, const char *arg) { return may_data(k, arg) && limits(k, 1); }
static int may_procedures(const facts *k, const char *arg)
{
    (void)arg;
    return k->s->data && k->ifr && (k->air ? may_fly(k, "") : !one_of(k->a->st, ROLLS | ST(CLEARING) | ST(CLEAR) | ST(STOPPED)));
}
static int may_departure(const facts *k, const char *arg) { return may_procedures(k, arg) && has_procs(k, SBX_NP_SID) && k->a->dep[0] != '\0' && (!k->air || k->a->st == SBX_ST_DEPARTING || (k->leg != NULL && k->leg->sec == 1)); }
static int may_arrival(const facts *k, const char *arg) { return may_procedures(k, arg) && k->air && has_procs(k, SBX_NP_STAR) && (k->f != NULL ? k->f->arr[0] : k->a->arr[0]) != '\0'; }
/* In the circuit, "28r" or "28r left": into that of another runway, or the same to the other side. */
static int may_change_circuit(const facts *k, const char *arg)
{
    char rw[SBX_NAME_MAX + 1];
    size_t n = strcspn(arg, " "), i;
    int side;
    sbx_runway r;
    if (n == 0) { /* to any at all? */
        const sbx_apt *p = k->s->apt;
        for (i = 0; i < 2u * p->ns; i++)
            if (p->s[i / 2u].kind == SBX_RUNWAY && may_change_circuit(k, i % 2u ? p->s[i / 2u].name2 : p->s[i / 2u].name))
                return 1;
        return 0;
    }
    for (i = 0; i < n && i < SBX_NAME_MAX; i++)
        rw[i] = (char)(arg[i] >= 'a' && arg[i] <= 'z' ? arg[i] - 'a' + 'A' : arg[i]);
    rw[i] = '\0';
    if (n > SBX_NAME_MAX || sbx_apt_runway(k->s->apt, rw, &r) != 0)
        return 0;
    arg += n + strspn(arg + n, " ");
    side = arg[0] == '\0' ? 0 : low(arg[0]) == 'l' ? -1 : 1;
    if (r.surface == k->rw.surface && r.end == k->rw.end)
        return side != 0 && side != k->a->traffic;
    return fabs(sbx_angle(r.course, k->rw.course)) < 15.0 || k->agl > 480.0 || /* low it only goes on straight ahead */
           one_of(k->a->st, ST(DEPARTING) | ST(UPWIND) | ST(CROSSWIND) | ST(DOWNWIND) | ST(BASE));
}

/* The runway of its plan: of the airport that it leaves, and in the air of the one that it goes to. */
static int may_change_runway(const facts *k, const char *arg)
{
    char v[1][4];
    if (rounds(k))
        return may_change_circuit(k, arg);
    if (k->f == NULL || !may_procedures(k, arg))
        return 0;
    return !k->air || (k->f->arr[0] != '\0' && (lands_here(k) || (k->s->nav != NULL && sbn_app_runways(k->s->nav, k->f->arr, v, 1) > 0)));
}
/* What waits for it is not in its record: only when that was the last that it was told. */
static int may_not_wait(const facts *k, const char *arg) { return (void)arg, k->air && told(k, "at", 1e9); }
/* An arc has a radius of 60 miles at most, and begins within 40 of it: around the navaid at the airport, or one near it. */
static int may_arc(const facts *k, const char *arg) { return may_data(k, arg) && from_field(k) < 95.0; }
static int may_wait_for(const facts *k, const char *arg) { return (void)arg, k->s->data && k->air; }

/* ---- commands that this program may not have yet: sbx_cmd_find says it */

static int may_land_cleared(const facts *k, const char *arg)
{
    (void)arg;
    return k->air && !k->spot && (one_of(k->a->st, ST(FINAL) | ST(BASE) | ST(DOWNWIND)) || (k->a->app_cleared == 1 && !k->a->missed && k->a->lnav != LNAV_OFF)); /* 2: only for the localizer */
}
static int may_return(const facts *k, const char *arg) { return may_fly(k, arg) && k->s->apt != NULL; }
static int may_give_way(const facts *k, const char *arg)
{
    return (void)arg, k->a->on_ground && k->a->way != 0 && !pushed(k) && one_of(k->a->st, ST(TAXI) | ST(FOLLOW) | ST(HOLD));
}

/* ---- landing behind another one: what sweatbox/numbertwo.c asks, as far as the records say it. In doubt no. */

#define NM_FT 6076.1155

/* Where p is along the runway and beside it, feet from its threshold. */
static void beside(const sbx_runway *r, sbx_pt p, double *u, double *w)
{
    double d = sbx_dist_ft(r->threshold, p), h = sbx_angle(r->course, sbx_bearing(r->threshold, p)) * 0.017453292519943;
    *u = d * cos(h);
    *w = d * sin(h);
}

/* Does the final of b, or its pavement, cross that of a? */
static int crosses(const sbx_runway *a, const sbx_runway *b)
{
    double u0, w0, u1, w1, u;
    beside(a, sbx_offset(b->threshold, b->course + 180.0, 4.8), &u0, &w0);
    beside(a, b->stop, &u1, &w1);
    if ((w0 > 0.0) == (w1 > 0.0) || fabs(w1 - w0) < 1.0)
        return 0;
    u = u0 + (u1 - u0) * w0 / (w0 - w1);
    return u > -4.8 * NM_FT && u < a->length_ft - sbx_dist_ft(a->start, a->threshold);
}

static const v2_sbx_aircraft *called(const sca_seen *s, const char *callsign)
{
    size_t i;
    for (i = 0; s->ac != NULL && callsign[0] != '\0' && i < s->nac; i++)
        if (same(s->ac[i].callsign, callsign))
            return &s->ac[i];
    return NULL;
}

/* On its way to the downwind or crosswind leg: only what it was told last says it. */
static int comes_in(const facts *k)
{
    static const char *const W[] = {"eld", "erd", "elc", "erc", "follow"};
    size_t i;
    if (k->a->st != SBX_ST_FLYING || !k->has_rw || k->a->lnav != LNAV_OFF || k->a->traffic == 0)
        return 0;
    for (i = 0; i < sizeof W / sizeof *W; i++)
        if (told(k, W[i], 1e9))
            return 1;
    return 0;
}

static int may_follow_that(const facts *k, const v2_sbx_aircraft *o)
{
    const v2_sbx_aircraft *a = k->a, *p;
    int leg = o->st, final = 0, comes = comes_in(k), n;
    char rw[SBX_NAME_MAX + 1], r4[4];
    const sbx_type *t;
    sbx_runway r;
    double thr, u, w, mine, theirs, need;
    size_t i;
    if (!k->air || k->spot || !k->has_rw || (!one_of(a->st, LEGS) && !comes) || turns_in(k) || o->on_ground || o->session == a->session)
        return 0;
    copy(rw, sizeof rw, o->runway);
    if (!one_of(o->st, LEGS)) { /* along an approach */
        if (o->app_cleared != 1 || o->lnav == LNAV_OFF || o->missed || (o->arr[0] != '\0' && !same(o->arr, home(k))))
            return 0;
        app_runway(o->approach, r4);
        copy(rw, sizeof rw, r4);
        leg = SBX_ST_FINAL;
        final = 1;
    }
    if (rw[0] == '\0' || sbx_apt_runway(k->s->apt, rw, &r) != 0 || (!same(rw, a->runway) && !crosses(&k->rw, &r)))
        return 0;
    beside(&r, place_of(o), &u, &w);
    if (hypot(u, w) > 14.8 * NM_FT || (leg == SBX_ST_FINAL && (u > -100.0 || (!final && fabs(w) > 0.5 * NM_FT)))) /* over the runway; a helicopter that comes down elsewhere */
        return 0;
    for (i = 0; i < k->s->nac; i++) /* one is behind it already */
        if (!k->s->ac[i].on_ground && k->s->ac[i].session != a->session && same(k->s->ac[i].behind, o->callsign))
            return 0;
    for (p = o, n = 0; p != NULL && n < 100; n++) { /* or it is behind this one */
        if (p->behind[0] != '\0' && same(p->behind, a->callsign))
            return 0;
        p = called(k->s, p->behind);
    }
    thr = sbx_dist_ft(k->rw.start, k->rw.threshold);
    if (a->st == SBX_ST_BASE || a->st == SBX_ST_FINAL) {
        if (leg < SBX_ST_BASE)
            return 0;
        need = o->weight == 'H' ? 5.0 : o->weight == 'S' && a->weight == 'S' ? 1.5 : 3.0;
        mine = thr - k->u + (a->st == SBX_ST_BASE ? fabs(k->w) - (a->engine == 'J' ? 0.7 : 0.3) * NM_FT : 0.0);
        theirs = -u + fabs(w);
        t = sbx_type_like(o->type, o->engine != 0 ? (char)o->engine : 'J', (char)o->weight); /* and it is no slower than that when the other one lands */
        need = (0.5 * need + 0.2) * NM_FT / (a->st == SBX_ST_BASE ? 0.7 : 1.0); /* from the side it is nearer than along the way, by up to that much */
        return k->u < thr && fmin(mine - theirs, mine - theirs * fmax(k->t->base_kt, k->t->final_kt) / t->final_kt) > need;
    }
    if (leg >= SBX_ST_BASE)
        return 1;
    if (comes) /* it comes into the downwind before the threshold: one that is past it there is ahead */
        return leg == SBX_ST_DOWNWIND && u < 0.0 && same(rw, a->runway);
    if (!same(rw, a->runway) || leg < a->st)
        return 0;
    if (leg > a->st)
        return 1;
    u += thr;
    return a->st == SBX_ST_UPWIND ? u > k->u + 200.0 : a->st == SBX_ST_DOWNWIND ? u < k->u - 200.0 : fabs(w) > fabs(k->w) + 200.0;
}

int sca_may_land_behind(const sca_seen *s, const v2_sbx_aircraft *o)
{
    facts k;
    look(s, &k);
    return may_follow_that(&k, o);
}

static int may_follow(const facts *k, const char *arg)
{
    const v2_sbx_aircraft *o = called(k->s, arg);
    size_t i;
    if (!k->air)
        return may_give_way(k, arg);
    if (arg[0] != '\0')
        return o != NULL && may_follow_that(k, o);
    for (i = 0; k->s->ac != NULL && i < k->s->nac; i++)
        if (may_follow_that(k, &k->s->ac[i]))
            return 1;
    return 0;
}

static const struct {
    const char *cmd;
    rule *may;
} RULES[] = {
    {"taxi", may_taxi}, {"push", may_push}, {"hold", may_hold}, {"res", may_go_on}, {"cross", may_cross}, {"nostop", may_not_stop},
    {"pass", may_pass}, {"tspd", may_taxi_speed}, {"giveway", may_give_way}, {"follow", may_follow},
    {"pos", may_line_up}, {"hs", may_hold_short}, {"cto", may_take_off}, {"ctomlt", may_take_off}, {"ctomrt", may_take_off}, {"ctopp", may_lift},
    {"ctoc", may_cancel_take_off},
    {"fh", may_numbers}, {"tl", may_numbers}, {"tr", may_numbers}, {"fph", may_air}, {"cm", may_altitude}, {"spd", may_numbers}, {"dct", may_fly},
    {"orbit", may_circle_here}, {"land", may_land}, {"tld", may_air}, {"trd", may_air}, {"level", may_level}, {"exp", may_air}, {"rate", may_air},
    {"pd", may_fly}, {"block", may_fly}, {"mach", may_jet}, {"rns", may_fly}, {"slowest", may_fly}, {"fastest", may_fly}, {"fas", may_fly},
    {"rte", may_procedures}, {"then", may_then}, {"via", may_plan}, {"asfiled", may_as_filed}, {"rejoin", may_rejoin}, {"int", may_data},
    {"radial", may_data}, {"offset", may_offset}, {"arc", may_arc}, {"depart", may_data}, {"skipfix", may_skip}, {"sid", may_departure},
    {"star", may_arrival}, {"rwy", may_change_runway}, {"cvia", may_climb_via}, {"dvia", may_descend_via}, {"cfix", may_plan},
    {"xalt", may_lift_altitudes}, {"xspd", may_lift_speeds}, {"hfix", may_data}, {"hhere", may_data}, {"xhold", may_leave_hold},
    {"efc", may_further}, {"where", may_wait_for}, {"at", may_wait_for}, {"atx", may_not_wait}, {"report", may_wait_for},
    {"app", may_approach}, {"expect", may_expect}, {"ptac", may_expect}, {"loc", may_localizer}, {"visual", may_visual}, {"circle", may_circle},
    {"sidestep", may_sidestep}, {"capp", may_cancel_approach}, {"missed", may_miss}, {"return", may_return}, {"cl", may_land_cleared},
    {"elc", may_join}, {"eld", may_join}, {"elb", may_join}, {"erc", may_join}, {"erd", may_join}, {"erb", may_join}, {"ef", may_join},
    {"mlt", may_stay}, {"mrt", may_stay}, {"fs", may_end}, {"tg", may_end}, {"sg", may_end}, {"la", may_end}, {"go", may_start_again},
    {"ga", may_go_around}, {"ext", may_extend}, {"tc", may_crosswind}, {"td", may_downwind}, {"tb", may_base}, {"msa", may_shorten},
    {"mna", may_shorten}, {"ps", may_size}, {"ml3", may_360}, {"mr3", may_360}, {"m2", may_270}, {"no270", may_no_270}, {"mls", may_s_turns},
    {"mrs", may_s_turns}, {"lahso", may_hold_short_landing}, {"el", may_exit}, {"er", may_exit}, {"exit", may_exit_at},
    {"sq", may_any}, {"sqi", may_any}, {"id", may_any}, {"sn", may_any}, {"ss", may_any}, {"say", may_any}, {"contact", may_any},
    {"fp", may_any}, {"vp", may_any}, {"remarks", may_any}, {"rename", may_any}, {"del", may_any}, {"info", may_any},
};

static int can(const facts *k, const char *line)
{
    const sbx_cmd *c = command(line);
    const char *arg = line + strcspn(line, " ");
    size_t i;
    if (c == NULL)
        return 0;
    while (*arg == ' ')
        arg++;
    for (i = 0; i < sizeof RULES / sizeof *RULES; i++)
        if (is(c, RULES[i].cmd))
            return RULES[i].may(k, arg);
    return 0;
}

int sca_can(const sca_seen *s, const char *line)
{
    facts k;
    look(s, &k);
    return can(&k, line);
}

/* ---- the situation ---------------------------------------------------------------------------------- */

static int state(const facts *k)
{
    const v2_sbx_aircraft *a = k->a;
    int plan = k->f != NULL;
    switch (a->st) {
    case SBX_ST_PARKED: return SCA_PARKED;
    case SBX_ST_TAXI: return pushed(k) ? SCA_PUSHED : told(k, "hold", 60.0) && a->way != 0 ? SCA_HELD : SCA_TAXIES;
    case SBX_ST_HOLD: return pushed(k) || a->way == 0 ? SCA_STANDS : SCA_HELD;
    case SBX_ST_FOLLOW: return SCA_BEHIND;
    case SBX_ST_HOLD_SHORT: return !holds_at_departure(k) ? SCA_CROSSES : a->cleared_takeoff ? SCA_TAKES_OFF : SCA_READY;
    case SBX_ST_POSITION: return a->cleared_takeoff ? SCA_TAKES_OFF : SCA_LINED_UP;
    case SBX_ST_TAKEOFF: return SCA_TAKES_OFF;
    case SBX_ST_LANDING:
    case SBX_ST_CLEARING: return SCA_LANDED;
    case SBX_ST_CLEAR: return SCA_CLEAR;
    case SBX_ST_STOPPED: return SCA_STOPPED;
    case SBX_ST_CROSSWIND: return SCA_CROSSWIND;
    case SBX_ST_DOWNWIND: return SCA_DOWNWIND;
    default: break;
    }
    if (a->lnav == LNAV_HOLD)
        return SCA_HOLDS;
    if (k->spot)
        return SCA_SPOT;
    if (a->missed && plan)
        return SCA_MISSED;
    if (a->st == SBX_ST_FINAL)
        return k->ifr ? SCA_FINAL : SCA_V_FINAL;
    if (a->st == SBX_ST_BASE)
        return k->ifr && a->traffic == 0 ? SCA_APPROACH : SCA_BASE;
    if (a->st == SBX_ST_UPWIND)
        return k->ifr ? SCA_MISSED : SCA_V_CLIMBS;
    if (!k->ifr)
        return a->st == SBX_ST_DEPARTING ? SCA_V_CLIMBS : SCA_V_FLIES;
    if (a->app_cleared && a->lnav != LNAV_OFF) /* told a heading since: it waits to be told again */
        return SCA_APPROACH;
    if (a->st == SBX_ST_DEPARTING || (k->leg != NULL && k->leg->sec == 1))
        return SCA_CLIMBS;
    if (!lands_here(k))
        return !along(k) && same(a->dep, home(k)) && (uint32_t)(a->alt_ft + 1000) < a->cruise_ft ? SCA_CLIMBS : SCA_ENROUTE;
    return along(k) ? SCA_ARRIVES : SCA_VECTORS;
}

int sca_state(const sca_seen *s)
{
    facts k;
    look(s, &k);
    return state(&k);
}

/* ---- all instructions there are ------------------------------------------------------------------------ */

/* What a line or a label still needs. A line that needs something there is not (no approach is known) is none. */
enum { NEEDS_NOTHING = 0, V_RUNWAY /* to land on */, V_DEPARTURE /* to take off from */, V_APPROACH, V_CROSS, V_FIX /* the next one */, V_PARALLEL,
       V_SID, V_STAR, V_HOME /* the session's airport */ };

enum { /* in the order of the menu */
       I_DIRECT, I_REJOIN, I_FILED, I_RETURN, I_HDG, I_LEFT, I_RIGHT, I_PRESENT, I_LEFT_BY, I_RIGHT_BY, I_HOLD_AT, I_HOLD_FIX, I_HOLD_HERE, I_XHOLD, I_EFC,
       I_CIRCLE_L, I_CIRCLE_R, I_LEFT_360, I_RIGHT_360, I_INTERCEPT, I_RADIAL, I_ARC, I_OFFSET, I_ROUTE, I_THEN, I_VIA, I_SKIP, I_DEPART, I_SID, I_STAR, I_RWY,
       I_AT, I_ATX,
       I_ALT, I_CVIA, I_DVIA, I_CROSS_FIX, I_CROSS_AT, I_LEVEL, I_EXPEDITE, I_RATE, I_PD, I_BLOCK, I_XALT, I_SPD, I_NORMAL, I_SLOWEST, I_FASTEST, I_FAS, I_MACH, I_XSPD,
       I_LAND, I_APP, I_APP_OTHER, I_EXPECT, I_VECTORS, I_LOC, I_VISUAL, I_VISUAL_AFTER, I_CAPP, I_CIRCLE, I_SIDESTEP, I_AROUND, I_MISSED, I_EXIT, I_EXIT_L, I_EXIT_R,
       I_NOSTOP, I_LAHSO, I_S_LEFT, I_S_RIGHT, I_LAND_HERE,
       I_ENTER, I_ELD, I_ERD, I_ELB, I_ERB, I_EF, I_ELC, I_ERC, I_LEFT_PATTERN, I_RIGHT_PATTERN, I_CROSSWIND, I_DOWNWIND, I_BASE, I_EXTEND, I_SHORT, I_USUAL,
       I_270, I_NO_270, I_SIZE, I_FULL, I_TOUCH, I_STOP_GO, I_LOW, I_FOLLOW,
       I_PUSH, I_TAXI, I_HOLD, I_GO_ON, I_CROSS, I_CROSS_HS, I_HS, I_GIVE_WAY, I_FOLLOW_TAXI, I_PASS, I_TSPD, I_LINE_UP, I_CTO, I_CTO_HDG, I_CTO_L, I_CTO_R, I_LIFT,
       I_LIFT_HDG, I_CTOC, I_BACK, I_GO,
       I_CONTACT, I_SAY, I_IDENT, I_REPORT, I_WHERE, I_SQ, I_SQI, I_SN, I_SS,
       I_CLEARANCE, I_PLAN, I_REMARKS, I_RENAME, I_INFO, I_DEL,
       ITEMS };

typedef struct {
    const char *cmd;         /* with a blank at its end when it needs a value */
    text_ref label;          /* "Cleared %s" when it needs one */
    unsigned char needs, says; /* V_* of the line, of the label */
    const char *tail;
    unsigned char group, takes, what;
} item;

#define L(x) TR(gui_sweatbox_action_##x)
#define NUMBERS (SCA_ALT | SCA_SPD)
static const item ITEM[ITEMS] = {
    [I_DIRECT] = {"dct ", L(direct), 0, 0, "", SCA_G_TURN, NUMBERS, SCA_SAYS},
    [I_REJOIN] = {"rejoin", L(rejoin), 0, 0, "", SCA_G_TURN, NUMBERS, SCA_SAYS},
    [I_FILED] = {"asfiled", L(as_filed), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_RETURN] = {"return", L(return_to), 0, V_HOME, "", SCA_G_TURN, NUMBERS, SCA_SAYS},
    [I_HDG] = {"fh ", L(heading), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_LEFT] = {"tl ", L(turn_left), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_RIGHT] = {"tr ", L(turn_right), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_PRESENT] = {"fph", L(present_heading), 0, 0, "", SCA_G_TURN, NUMBERS, SCA_SAYS},
    [I_LEFT_BY] = {"tld ", L(turn_left_by), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_RIGHT_BY] = {"trd ", L(turn_right_by), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_HOLD_AT] = {"hfix ", L(hold_at), 0, 0, "", SCA_G_TURN, NUMBERS, SCA_SAYS},
    [I_HOLD_FIX] = {"hfix ", L(hold_fix), V_FIX, V_FIX, "", SCA_G_TURN, NUMBERS, SCA_SAYS},
    [I_HOLD_HERE] = {"hhere", L(hold_here), 0, 0, "", SCA_G_TURN, NUMBERS, SCA_SAYS},
    [I_XHOLD] = {"xhold", L(leave_hold), 0, 0, "", SCA_G_TURN, NUMBERS, SCA_SAYS},
    [I_EFC] = {"efc ", L(expect_further), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_CIRCLE_L] = {"orbit l", L(circle_left), 0, 0, "", SCA_G_TURN, NUMBERS, SCA_SAYS},
    [I_CIRCLE_R] = {"orbit r", L(circle_right), 0, 0, "", SCA_G_TURN, NUMBERS, SCA_SAYS},
    [I_LEFT_360] = {"ml3", L(left_360), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_RIGHT_360] = {"mr3", L(right_360), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_INTERCEPT] = {"int ", L(intercept), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_RADIAL] = {"radial ", L(radial), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_ARC] = {"arc ", L(arc), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_OFFSET] = {"offset ", L(offset), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_ROUTE] = {"rte ", L(route), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_THEN] = {"then ", L(then_route), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_VIA] = {"via ", L(via_airway), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_SKIP] = {"skipfix ", L(skip_fix), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_DEPART] = {"depart ", L(leave_fix), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_SID] = {"sid ", L(sid), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_STAR] = {"star ", L(star), 0, 0, "", SCA_G_TURN, NUMBERS, SCA_SAYS},
    [I_RWY] = {"rwy ", L(plan_runway), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_AT] = {"at ", L(later), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},
    [I_ATX] = {"atx", L(later_off), 0, 0, "", SCA_G_TURN, 0, SCA_SAYS},

    [I_ALT] = {"cm ", L(altitude), 0, 0, "", SCA_G_LEVEL, 0, SCA_SAYS},
    [I_CVIA] = {"cvia", L(climb_via), 0, V_SID, "", SCA_G_LEVEL, SCA_ALT, SCA_VIA},
    [I_DVIA] = {"dvia", L(descend_via), 0, V_STAR, "", SCA_G_LEVEL, SCA_ALT, SCA_VIA},
    [I_CROSS_FIX] = {"cfix ", L(cross_fix), V_FIX, V_FIX, " ", SCA_G_LEVEL, 0, SCA_SAYS},
    [I_CROSS_AT] = {"cfix ", L(cross_at), 0, 0, "", SCA_G_LEVEL, 0, SCA_SAYS},
    [I_LEVEL] = {"level", L(level), 0, 0, "", SCA_G_LEVEL, 0, SCA_SAYS},
    [I_EXPEDITE] = {"exp", L(expedite), 0, 0, "", SCA_G_LEVEL, 0, SCA_SAYS},
    [I_RATE] = {"rate ", L(rate), 0, 0, "", SCA_G_LEVEL, 0, SCA_SAYS},
    [I_PD] = {"pd ", L(when_ready), 0, 0, "", SCA_G_LEVEL, 0, SCA_SAYS},
    [I_BLOCK] = {"block ", L(block), 0, 0, "", SCA_G_LEVEL, 0, SCA_SAYS},
    [I_XALT] = {"xalt", L(no_altitudes), 0, 0, "", SCA_G_LEVEL, 0, SCA_SAYS},
    [I_SPD] = {"spd ", L(speed), 0, 0, "", SCA_G_LEVEL, 0, SCA_SAYS},
    [I_NORMAL] = {"rns", L(normal_speed), 0, 0, "", SCA_G_LEVEL, 0, SCA_SAYS},
    [I_SLOWEST] = {"slowest", L(slowest), 0, 0, "", SCA_G_LEVEL, 0, SCA_SAYS},
    [I_FASTEST] = {"fastest", L(fastest), 0, 0, "", SCA_G_LEVEL, 0, SCA_SAYS},
    [I_FAS] = {"fas", L(final_speed), 0, 0, "", SCA_G_LEVEL, 0, SCA_SAYS},
    [I_MACH] = {"mach ", L(mach), 0, 0, "", SCA_G_LEVEL, 0, SCA_SAYS},
    [I_XSPD] = {"xspd", L(no_speeds), 0, 0, "", SCA_G_LEVEL, 0, SCA_SAYS},

    [I_LAND] = {"cl ", L(clear_to_land), V_RUNWAY, V_RUNWAY, "", SCA_G_LAND, 0, SCA_SAYS},
    [I_APP] = {"app ", L(cleared), V_APPROACH, V_APPROACH, "", SCA_G_LAND, SCA_HDG | NUMBERS, SCA_CLEARS},
    [I_APP_OTHER] = {"app ", L(approach), 0, 0, "", SCA_G_LAND, NUMBERS, SCA_SAYS},
    [I_EXPECT] = {"expect ", L(expect), 0, 0, "", SCA_G_LAND, NUMBERS, SCA_SAYS},
    [I_VECTORS] = {"ptac ", L(vectors), 0, 0, "", SCA_G_LAND, 0, SCA_SAYS},
    [I_LOC] = {"loc ", L(localizer), V_RUNWAY, V_RUNWAY, "", SCA_G_LAND, NUMBERS, SCA_SAYS},
    [I_VISUAL] = {"visual ", L(visual), V_RUNWAY, V_RUNWAY, "", SCA_G_LAND, SCA_SPD, SCA_SAYS},
    [I_VISUAL_AFTER] = {"visual ", L(visual_behind), V_RUNWAY, V_RUNWAY, " behind ", SCA_G_LAND, 0, SCA_SAYS},
    [I_CAPP] = {"capp", L(cancel_approach), 0, 0, "", SCA_G_LAND, NUMBERS, SCA_SAYS},
    [I_CIRCLE] = {"circle ", L(circle_to_land), 0, 0, "", SCA_G_LAND, 0, SCA_SAYS},
    [I_SIDESTEP] = {"sidestep ", L(sidestep), V_PARALLEL, V_PARALLEL, "", SCA_G_LAND, 0, SCA_SAYS},
    [I_AROUND] = {"ga", L(go_around), 0, 0, "", SCA_G_LAND, SCA_HDG | SCA_ALT, SCA_AROUND},
    [I_MISSED] = {"missed", L(missed), 0, 0, "", SCA_G_LAND, 0, SCA_SAYS},
    [I_EXIT] = {"exit ", L(exit_at), 0, 0, "", SCA_G_LAND, 0, SCA_SAYS},
    [I_EXIT_L] = {"el", L(exit_left), 0, 0, "", SCA_G_LAND, 0, SCA_SAYS},
    [I_EXIT_R] = {"er", L(exit_right), 0, 0, "", SCA_G_LAND, 0, SCA_SAYS},
    [I_NOSTOP] = {"nostop", L(no_stop), 0, 0, "", SCA_G_LAND, 0, SCA_SAYS},
    [I_LAHSO] = {"lahso ", L(land_hold_short), 0, 0, "", SCA_G_LAND, 0, SCA_SAYS},
    [I_S_LEFT] = {"mls", L(s_turns_left), 0, 0, "", SCA_G_LAND, 0, SCA_SAYS},
    [I_S_RIGHT] = {"mrs", L(s_turns_right), 0, 0, "", SCA_G_LAND, 0, SCA_SAYS},
    [I_LAND_HERE] = {"land", L(land_here), 0, 0, "", SCA_G_LAND, 0, SCA_SAYS},

    [I_ENTER] = {"", L(enter_pattern), 0, 0, "", SCA_G_PATTERN, 0, SCA_ENTERS},
    [I_ELD] = {"eld ", L(join_left_downwind), V_RUNWAY, V_RUNWAY, "", SCA_G_PATTERN, NUMBERS, SCA_SAYS},
    [I_ERD] = {"erd ", L(join_right_downwind), V_RUNWAY, V_RUNWAY, "", SCA_G_PATTERN, NUMBERS, SCA_SAYS},
    [I_ELB] = {"elb ", L(join_left_base), V_RUNWAY, V_RUNWAY, "", SCA_G_PATTERN, NUMBERS, SCA_SAYS},
    [I_ERB] = {"erb ", L(join_right_base), V_RUNWAY, V_RUNWAY, "", SCA_G_PATTERN, NUMBERS, SCA_SAYS},
    [I_EF] = {"ef ", L(join_final), V_RUNWAY, V_RUNWAY, "", SCA_G_PATTERN, NUMBERS, SCA_SAYS},
    [I_ELC] = {"elc ", L(join_left_crosswind), V_RUNWAY, V_RUNWAY, "", SCA_G_PATTERN, NUMBERS, SCA_SAYS},
    [I_ERC] = {"erc ", L(join_right_crosswind), V_RUNWAY, V_RUNWAY, "", SCA_G_PATTERN, NUMBERS, SCA_SAYS},
    [I_LEFT_PATTERN] = {"mlt", L(left_traffic), 0, 0, "", SCA_G_PATTERN, 0, SCA_SAYS},
    [I_RIGHT_PATTERN] = {"mrt", L(right_traffic), 0, 0, "", SCA_G_PATTERN, 0, SCA_SAYS},
    [I_CROSSWIND] = {"tc", L(turn_crosswind), 0, 0, "", SCA_G_PATTERN, 0, SCA_SAYS},
    [I_DOWNWIND] = {"td", L(turn_downwind), 0, 0, "", SCA_G_PATTERN, 0, SCA_SAYS},
    [I_BASE] = {"tb", L(turn_base), 0, 0, "", SCA_G_PATTERN, 0, SCA_SAYS},
    [I_EXTEND] = {"ext", L(extend_upwind), 0, 0, "", SCA_G_PATTERN, 0, SCA_SAYS},
    [I_SHORT] = {"msa", L(short_approach), 0, 0, "", SCA_G_PATTERN, 0, SCA_SAYS},
    [I_USUAL] = {"mna", L(normal_approach), 0, 0, "", SCA_G_PATTERN, 0, SCA_SAYS},
    [I_270] = {"m2", L(turn_270), 0, 0, "", SCA_G_PATTERN, 0, SCA_SAYS},
    [I_NO_270] = {"no270", L(no_270), 0, 0, "", SCA_G_PATTERN, 0, SCA_SAYS},
    [I_SIZE] = {"ps ", L(pattern_size), 0, 0, "", SCA_G_PATTERN, 0, SCA_SAYS},
    [I_FULL] = {"fs", L(full_stop), 0, 0, "", SCA_G_PATTERN, 0, SCA_SAYS},
    [I_TOUCH] = {"tg", L(touch_and_go), 0, 0, "", SCA_G_PATTERN, 0, SCA_SAYS},
    [I_STOP_GO] = {"sg", L(stop_and_go), 0, 0, "", SCA_G_PATTERN, 0, SCA_SAYS},
    [I_LOW] = {"la", L(low_approach), 0, 0, "", SCA_G_PATTERN, 0, SCA_SAYS},
    [I_FOLLOW] = {"follow ", L(follow), 0, 0, "", SCA_G_PATTERN, 0, SCA_SAYS},

    [I_PUSH] = {"push ", L(push), 0, 0, "", SCA_G_GROUND, 0, SCA_SAYS},
    [I_TAXI] = {"taxi ", L(taxi), 0, 0, "", SCA_G_GROUND, 0, SCA_SAYS},
    [I_HOLD] = {"hold", L(hold), 0, 0, "", SCA_G_GROUND, 0, SCA_SAYS},
    [I_GO_ON] = {"res", L(go_on), 0, 0, "", SCA_G_GROUND, 0, SCA_SAYS},
    [I_CROSS] = {"cross ", L(cross_runway), V_CROSS, V_CROSS, "", SCA_G_GROUND, 0, SCA_SAYS},
    [I_CROSS_HS] = {"cross ", L(cross_hold_short), V_CROSS, V_CROSS, "; hs ", SCA_G_GROUND, 0, SCA_SAYS},
    [I_HS] = {"hs ", L(hold_short), 0, 0, "", SCA_G_GROUND, 0, SCA_SAYS},
    [I_GIVE_WAY] = {"giveway ", L(give_way), 0, 0, "", SCA_G_GROUND, 0, SCA_SAYS},
    [I_FOLLOW_TAXI] = {"follow ", L(follow), 0, 0, "", SCA_G_GROUND, 0, SCA_SAYS},
    [I_PASS] = {"pass", L(pass), 0, 0, "", SCA_G_GROUND, 0, SCA_SAYS},
    [I_TSPD] = {"tspd ", L(taxi_speed), 0, 0, "", SCA_G_GROUND, 0, SCA_SAYS},
    [I_LINE_UP] = {"pos", L(line_up), 0, 0, "", SCA_G_GROUND, 0, SCA_SAYS},
    [I_CTO] = {"cto", L(take_off), 0, V_DEPARTURE, "", SCA_G_GROUND, SCA_HDG, SCA_TAKEOFF},
    [I_CTO_HDG] = {"cto ", L(take_off_heading), 0, 0, "", SCA_G_GROUND, 0, SCA_SAYS},
    [I_CTO_L] = {"ctomlt", L(take_off_left), 0, 0, "", SCA_G_GROUND, 0, SCA_SAYS},
    [I_CTO_R] = {"ctomrt", L(take_off_right), 0, 0, "", SCA_G_GROUND, 0, SCA_SAYS},
    [I_LIFT] = {"ctopp", L(take_off_here), 0, 0, "", SCA_G_GROUND, 0, SCA_SAYS},
    [I_LIFT_HDG] = {"ctopp ", L(take_off_heading), 0, 0, "", SCA_G_GROUND, 0, SCA_SAYS},
    [I_CTOC] = {"ctoc", L(cancel_takeoff), 0, 0, "", SCA_G_GROUND, 0, SCA_SAYS},
    [I_BACK] = {"hs", L(back_to_hold), 0, 0, "", SCA_G_GROUND, 0, SCA_SAYS},
    [I_GO] = {"go", L(take_off), 0, V_DEPARTURE, "", SCA_G_GROUND, 0, SCA_SAYS},

    [I_CONTACT] = {"contact ", L(contact), 0, 0, "", SCA_G_RADIO, 0, SCA_SAYS},
    [I_SAY] = {"say ", L(say), 0, 0, "", SCA_G_RADIO, 0, SCA_SAYS},
    [I_IDENT] = {"id", L(ident), 0, 0, "", SCA_G_RADIO, 0, SCA_SAYS},
    [I_REPORT] = {"report ", L(report), 0, 0, "", SCA_G_RADIO, 0, SCA_SAYS},
    [I_WHERE] = {"where", L(where), 0, 0, "", SCA_G_RADIO, 0, SCA_SAYS},
    [I_SQ] = {"sq ", L(squawk), 0, 0, "", SCA_G_RADIO, 0, SCA_SAYS},
    [I_SQI] = {"sqi ", L(squawk_ident), 0, 0, "", SCA_G_RADIO, 0, SCA_SAYS},
    [I_SN] = {"sn", L(squawk_on), 0, 0, "", SCA_G_RADIO, 0, SCA_SAYS},
    [I_SS] = {"ss", L(squawk_standby), 0, 0, "", SCA_G_RADIO, 0, SCA_SAYS},

    [I_CLEARANCE] = {"", TR(gui_sweatbox_clearance_open), 0, 0, "", SCA_G_SELF, 0, SCA_CLEARANCE},
    [I_PLAN] = {"", L(edit_plan), 0, 0, "", SCA_G_SELF, 0, SCA_PLAN},
    [I_REMARKS] = {"remarks ", L(remarks), 0, 0, "", SCA_G_SELF, 0, SCA_SAYS},
    [I_RENAME] = {"rename ", L(rename), 0, 0, "", SCA_G_SELF, 0, SCA_SAYS},
    [I_INFO] = {"info", L(info), 0, 0, "", SCA_G_SELF, 0, SCA_SAYS},
    [I_DEL] = {"del", L(del), 0, 0, "", SCA_G_SELF, 0, SCA_SAYS},
};

const char *sca_group_name(int group)
{
    static const text_ref G[SCA_GROUPS] = {TR(gui_sweatbox_action_group_turn), TR(gui_sweatbox_action_group_level), TR(gui_sweatbox_action_group_land),
                                           TR(gui_sweatbox_action_group_pattern), TR(gui_sweatbox_action_group_ground), TR(gui_sweatbox_action_group_radio),
                                           TR(gui_sweatbox_action_group_self)};
    return group >= 0 && group < SCA_GROUPS ? text_get(text_lang_now, G[group]) : "";
}

/* Values: line, as it is typed; say, as it is said. "" there is none. */
static void value(const facts *k, int v, char line[24], char say[24])
{
    char z[SBX_NAME_MAX + 1] = "", id[12];
    line[0] = say[0] = '\0';
    switch (v) {
    case V_APPROACH:
        approach_for(k, id, say);
        copy(line, 24, id);
        return;
    case V_RUNWAY: runway_for(k, z); break;
    case V_DEPARTURE: copy(z, sizeof z, k->a->runway); break;
    case V_CROSS: crossing(k, z); break;
    case V_PARALLEL: parallel(k, z); break;
    case V_FIX:
        if (k->a->next[0] != '\0' && k->a->next[0] != '(' && along(k))
            copy(z, sizeof z, k->a->next);
        break;
    case V_SID: copy(z, sizeof z, k->f != NULL ? k->f->sid : ""); break;
    case V_STAR: copy(z, sizeof z, k->f != NULL ? k->f->star : ""); break;
    case V_HOME: copy(z, sizeof z, home(k)); break;
    default: return;
    }
    copy(say, 24, z);
    copy_low(line, 24, z);
}

/* A text with one value in it: "Cleared %s", and in a translation "%1$s" (core/text.h). By hand, as the compiler cannot check a text that
 * comes from a table. */
static void fill(char *out, size_t cap, const char *text, const char *v)
{
    const char *p = strchr(text, '%'), *end = p;
    gm_str s;
    gm_str_init(&s, out, cap);
    if (p != NULL)
        for (end = p + 1; (*end >= '0' && *end <= '9') || *end == '$'; end++) {}
    if (p == NULL || *end != 's') {
        gm_str_puts(&s, text);
        return;
    }
    gm_str_putn(&s, text, (size_t)(p - text));
    gm_str_puts(&s, v);
    gm_str_puts(&s, end + 1);
}

/* An instruction, if there is everything to say it, and the simulation would do it. label: NULL, its own. */
static int make(const facts *k, int i, text_ref label, sca_action *out)
{
    const item *m = &ITEM[i];
    const v2_sbx_leg *ahead_of;
    char line[24], say[24], dummy[24];
    gm_str s;
    memset(out, 0, sizeof *out);
    value(k, m->needs, line, dummy);
    if (m->needs != NEEDS_NOTHING && line[0] == '\0')
        return 0;
    value(k, m->says, dummy, say);
    if (m->says != NEEDS_NOTHING && say[0] == '\0')
        return 0;
    gm_str_init(&s, out->line, sizeof out->line);
    gm_str_puts(&s, m->cmd);
    gm_str_puts(&s, line);
    if (m->what == SCA_ENTERS) {
        char rw[SBX_NAME_MAX + 1];
        runway_for(k, rw);
        if (rw[0] == '\0' || !may_join(k, ""))
            return 0;
    } else if (m->what == SCA_CLEARANCE) {
        if (!scl_may(k->a))
            return 0;
    } else if (m->what != SCA_PLAN && !can(k, out->line))
        return 0;
    if (i == I_HS && !may_hold_short(k, "x"))
        return 0;
    if (i == I_CROSS_HS && !may_hold_short(k, "x"))
        return 0;
    if (i == I_BACK && !may_hold_short(k, ""))
        return 0;
    if (i == I_LIFT_HDG && may_take_off(k, "")) /* the runway's take-off says the same */
        return 0;
    if ((i == I_FOLLOW && !k->air) || ((i == I_GIVE_WAY || i == I_FOLLOW_TAXI) && k->air))
        return 0;
    if ((i == I_FOLLOW || i == I_GIVE_WAY || i == I_FOLLOW_TAXI || i == I_VISUAL_AFTER) && !k->s->others)
        return 0;
    if (i == I_SIDESTEP && k->air && k->a->st != SBX_ST_FINAL && !k->a->app_cleared)
        return 0;
    gm_str_puts(&s, m->tail);
    if (label == NULL && i == I_EXTEND)
        label = k->a->st == SBX_ST_DOWNWIND ? L(extend_downwind) : k->a->st == SBX_ST_CROSSWIND ? L(extend_crosswind) : NULL;
    if (label == NULL && i == I_APP && by_runway(k, line))
        label = L(cleared_runway);
    if (label == NULL && i == I_XHOLD && (ahead_of = hold_ahead(k)) != NULL) {
        label = L(cancel_hold);
        copy(say, sizeof say, ahead_of->name);
    }
    fill(out->label, sizeof out->label, text_get(text_lang_now, label != NULL ? label : m->label), say);
    out->group = m->group;
    out->what = m->what;
    out->takes = m->takes;
    if (i == I_APP) {
        copy(out->arg, sizeof out->arg, line);
        if (by_runway(k, line))
            out->takes = NUMBERS;
    }
    if (i == I_APP_OTHER && (!k->s->data || !k->ifr)) /* a runway will come: it goes to the final then, at a speed of its own */
        out->takes = SCA_ALT;
    if ((m->what == SCA_TAKEOFF && !k->a->on_ground) || (i == I_RETURN && k->a->traffic != 0)) /* that is a circuit again, which has its own */
        out->takes = 0;
    /* an altitude would not last: back on course is down to the runway; and what is still to be completed is said after the
     * numbers, when leaving the circuit or the final gives it an altitude of its own */
    if ((i == I_REJOIN && runway_next(k)) ||
        (out->line[0] != '\0' && out->line[strlen(out->line) - 1u] == ' ' && k->air && (one_of(k->a->st, LEGS) || (k->a->st == SBX_ST_FLYING && k->a->runway[0] != '\0'))))
        out->takes &= ~SCA_ALT;
    return 1;
}

/* ---- the buttons ------------------------------------------------------------------------------------------ */

enum { NOT_FIRST = 0, FIRST = 1, IF_OFF = 2 /* only when it does not do so already */, IF_FIRST = 4 /* only when nothing is before it */,
       IF_NEAR = 8 /* within 12 miles of the airport: before that it is not this controller's to say */,
       SIDE = 16 /* the circuit that it flies after a go-around, when it has no missed approach: both sides, and which one is on */,
       NO_CHOICE = 64 /* only where sca_circuit has no choices, which have the same */,
       IF_GIVEN = 32 /* a hold that it was told: one that is published belongs to its approach, and is in the menu */ };
typedef struct {
    int item;
    unsigned how;
    text_ref label;
} pick;

static const pick
    PARKED_IFR[] = {{I_PUSH, FIRST, NULL}, {I_TAXI, 0, NULL}, {I_FILED, IF_OFF, NULL}, {-1, 0, NULL}},
    PARKED_VFR[] = {{I_TAXI, FIRST, NULL}, {I_PUSH, 0, NULL}, {-1, 0, NULL}},
    PARKED_HELO[] = {{I_LIFT, FIRST, NULL}, {I_LIFT_HDG, 0, NULL}, {I_TAXI, 0, L(air_taxi)}, {-1, 0, NULL}},
    PUSHED[] = {{I_TAXI, FIRST, L(then_taxi)}, {I_HOLD, 0, NULL}, {-1, 0, NULL}},
    STANDS[] = {{I_TAXI, FIRST, NULL}, {I_PUSH, 0, NULL}, {-1, 0, NULL}},
    DESCENDS[] = {{I_DVIA, FIRST | IF_OFF, NULL}, {I_ALT, FIRST | IF_FIRST, L(descend)}, {I_ALT, 0, L(descend)}, {I_DIRECT, 0, NULL}, {I_XHOLD, IF_GIVEN, NULL},
                  {I_HOLD_FIX, IF_OFF, NULL}, {-1, 0, NULL}},
    TAXIES[] = {{I_HOLD, 0, NULL}, {I_TAXI, 0, L(taxi_other)}, {I_CROSS, 0, NULL}, {I_LINE_UP, IF_OFF, NULL}, {I_CTO, IF_OFF, NULL}, {I_CTOC, 0, NULL},
                {I_HS, 0, NULL}, {I_GIVE_WAY, 0, NULL}, {-1, 0, NULL}},
    HELD[] = {{I_GO_ON, FIRST, NULL}, {I_TAXI, 0, L(taxi_other)}, {I_PUSH, 0, NULL}, {-1, 0, NULL}},
    BEHIND[] = {{I_HOLD, 0, NULL}, {I_PASS, 0, NULL}, {I_TAXI, 0, L(taxi_other)}, {-1, 0, NULL}},
    CROSSES[] = {{I_CROSS, FIRST, NULL}, {I_GO_ON, FIRST | IF_FIRST, NULL}, {I_CROSS_HS, 0, NULL}, {I_TAXI, 0, L(taxi_other)}, {-1, 0, NULL}},
    READY[] = {{I_CTO, FIRST, NULL}, {I_LINE_UP, IF_OFF, NULL}, {I_TAXI, 0, L(taxi_other)}, {-1, 0, NULL}},
    READY_VFR[] = {{I_CTO, FIRST, NULL}, {I_LINE_UP, IF_OFF, NULL}, {I_TAXI, 0, L(taxi_other)}, {I_CTO_L, 0, NULL}, {I_CTO_R, 0, NULL}, {-1, 0, NULL}},
    LINED_UP[] = {{I_CTO, FIRST, NULL}, {I_TAXI, 0, L(leave_runway)}, {-1, 0, NULL}},
    LINED_UP_VFR[] = {{I_CTO, FIRST, NULL}, {I_CTO_L, 0, NULL}, {I_CTO_R, 0, NULL}, {I_TAXI, 0, L(leave_runway)}, {-1, 0, NULL}},
    TAKES_OFF[] = {{I_CTOC, 0, NULL}, {-1, 0, NULL}},
    LANDED[] = {{I_TAXI, FIRST, L(then_taxi)}, {I_EXIT, 0, NULL}, {I_EXIT_L, 0, NULL}, {I_EXIT_R, 0, NULL}, {-1, 0, NULL}},
    CLEAR[] = {{I_TAXI, FIRST, L(taxi_to_stand)}, {-1, 0, NULL}},
    STOPPED[] = {{I_GO, FIRST, NULL}, {I_TAXI, FIRST | IF_FIRST, L(leave_runway)}, {I_TAXI, 0, L(leave_runway)}, {-1, 0, NULL}},
    CLIMBS[] = {{I_REJOIN, IF_OFF, NULL}, {I_DIRECT, 0, NULL}, {I_CVIA, IF_OFF, NULL}, {I_XHOLD, IF_GIVEN, NULL}, {I_RETURN, 0, NULL}, {-1, 0, NULL}},
    ENROUTE[] = {{I_REJOIN, FIRST | IF_OFF, NULL}, {I_DIRECT, 0, NULL}, {I_DVIA, IF_OFF, NULL}, {I_XHOLD, IF_GIVEN, NULL}, {I_RETURN, 0, NULL}, {-1, 0, NULL}},
    ARRIVES[] = {{I_DIRECT, 0, NULL}, {I_DVIA, IF_OFF, NULL}, {I_APP, 0, NULL}, {I_XHOLD, IF_GIVEN, NULL}, {I_HOLD_FIX, IF_OFF, NULL}, {-1, 0, NULL}},
    FAR_OUT[] = {{I_DIRECT, 0, NULL}, {I_REJOIN, IF_OFF, NULL}, {I_APP, 0, NULL}, {I_XHOLD, IF_GIVEN, NULL}, {I_HOLD_HERE, 0, NULL}, {-1, 0, NULL}},
    VECTORS[] = {{I_APP, FIRST, NULL}, {I_LOC, 0, NULL}, {I_DIRECT, 0, NULL}, {I_REJOIN, IF_OFF, NULL}, {-1, 0, NULL}},
    APPROACH[] = {{I_LAND, FIRST | IF_NEAR | IF_OFF, NULL}, {I_CAPP, 0, NULL}, {I_DIRECT, 0, NULL}, {I_CIRCLE, 0, NULL}, {-1, 0, NULL}},
    HOLDS[] = {{I_XHOLD, FIRST, NULL}, {I_EFC, 0, NULL}, {I_DIRECT, 0, NULL}, {I_APP, 0, NULL}, {-1, 0, NULL}},
    MISSED[] = {{I_APP, FIRST, NULL}, {I_LEFT_PATTERN, SIDE | NO_CHOICE, NULL}, {I_RIGHT_PATTERN, SIDE | NO_CHOICE, NULL}, {I_DIRECT, 0, NULL}, {I_REJOIN, IF_OFF, NULL}, {-1, 0, NULL}},
    FINAL[] = {{I_LAND, FIRST | IF_OFF, NULL}, {I_EXIT, 0, NULL}, {I_TAXI, 0, L(then_taxi)}, {I_SIDESTEP, 0, NULL}, {-1, 0, NULL}},
    V_CLIMBS[] = {{I_CROSSWIND, FIRST, NULL}, {I_EXTEND, 0, NULL}, {I_LEFT_PATTERN, IF_OFF | NO_CHOICE, NULL}, {I_RIGHT_PATTERN, IF_OFF | NO_CHOICE, NULL}, {I_DIRECT, 0, NULL},
                  {I_RETURN, 0, NULL}, {-1, 0, NULL}},
    V_FLIES[] = {{I_ERD, FIRST, NULL}, {I_ELD, FIRST, NULL}, {I_EF, FIRST, NULL}, {I_ENTER, 0, NULL}, {I_LAND_HERE, 0, NULL}, {I_DIRECT, 0, NULL}, {I_RETURN, 0, NULL}, {I_CIRCLE_L, 0, NULL}, {I_CIRCLE_R, 0, NULL},
                 {-1, 0, NULL}},
    CROSSWIND[] = {{I_DOWNWIND, FIRST, NULL}, {I_EXTEND, 0, NULL}, {I_270, 0, NULL}, {I_NO_270, 0, NULL}, {I_LEFT_360, 0, NULL}, {I_RIGHT_360, 0, NULL}, {-1, 0, NULL}},
    DOWNWIND[] = {{I_BASE, FIRST, NULL}, {I_EXTEND, 0, NULL}, {I_SHORT, NO_CHOICE, NULL}, {I_270, 0, NULL}, {I_NO_270, 0, NULL}, {I_LEFT_360, 0, NULL}, {I_RIGHT_360, 0, NULL}, {I_FOLLOW, 0, NULL},
                  {-1, 0, NULL}},
    BASE[] = {{I_LAND, FIRST | IF_OFF, NULL}, {I_SHORT, NO_CHOICE, NULL}, {I_270, 0, NULL}, {I_NO_270, 0, NULL}, {I_LEFT_360, 0, NULL}, {I_RIGHT_360, 0, NULL}, {-1, 0, NULL}},
    V_FINAL[] = {{I_LAND, FIRST | IF_OFF, NULL}, {I_EXIT, 0, NULL}, {I_TAXI, 0, L(then_taxi)}, {I_S_LEFT, 0, L(s_turns)}, {-1, 0, NULL}},
    SPOT[] = {{I_PRESENT, 0, NULL}, {-1, 0, NULL}};

int sca_wants_down(const v2_sbx_aircraft *a) { return a->tod_nm10 != 0 && a->waits == V2_SBX_WAITS_YOU && a->lnav == LNAV_ON; }

static const pick *list_of(const facts *k)
{
    int v = !k->ifr, st = state(k);
    if (sca_wants_down(k->a) && (st == SCA_ENROUTE || st == SCA_ARRIVES))
        return DESCENDS;
    switch (st) {
    case SCA_PARKED: return k->helo ? PARKED_HELO : v || k->t->weight == 'S' ? PARKED_VFR : PARKED_IFR;
    case SCA_PUSHED: return PUSHED;
    case SCA_STANDS: return STANDS;
    case SCA_TAXIES: return TAXIES;
    case SCA_HELD: return HELD;
    case SCA_BEHIND: return BEHIND;
    case SCA_CROSSES: return CROSSES;
    case SCA_READY: return v ? READY_VFR : READY;
    case SCA_LINED_UP: return v ? LINED_UP_VFR : LINED_UP;
    case SCA_TAKES_OFF: return TAKES_OFF;
    case SCA_LANDED: return LANDED;
    case SCA_CLEAR: return CLEAR;
    case SCA_STOPPED: return STOPPED;
    case SCA_CLIMBS: return CLIMBS;
    case SCA_ENROUTE: return ENROUTE;
    case SCA_ARRIVES: return ARRIVES;
    case SCA_VECTORS: return from_field(k) > 35.0 ? FAR_OUT : VECTORS;
    case SCA_APPROACH: return APPROACH;
    case SCA_HOLDS: return HOLDS;
    case SCA_MISSED: return MISSED;
    case SCA_FINAL: return FINAL;
    case SCA_V_CLIMBS: return V_CLIMBS;
    case SCA_V_FLIES: return V_FLIES;
    case SCA_CROSSWIND: return CROSSWIND;
    case SCA_DOWNWIND: return DOWNWIND;
    case SCA_BASE: return BASE;
    case SCA_V_FINAL: return V_FINAL;
    default: return SPOT;
    }
}

/* It is so already, or was told so. */
static int already(const facts *k, int i)
{
    const v2_sbx_aircraft *a = k->a;
    int first;
    switch (i) {
    case I_HOLD_FIX: return k->f != NULL && sbn_hold(k->f, a->missed, a->next, &first) >= 0;
    case I_FILED: return a->fms != 0 || told(k, "asfiled", 1e9);
    case I_REJOIN: return !off_plan(k);
    case I_LINE_UP: return a->cleared_takeoff || told(k, "pos", 120.0);
    case I_CTO: return a->cleared_takeoff;
    case I_LAND: return a->cleared_land != 0;
    case I_CVIA:
    case I_DVIA: return a->vnav == VNAV_VIA;
    case I_LEFT_PATTERN: return a->traffic < 0;
    case I_RIGHT_PATTERN: return a->traffic > 0;
    default: return 0;
    }
}

/* Only one of two: the circle away from the runway, with room to the others; and one way into the circuit. */
static int wrong_side(const facts *k, int i)
{
    int side = k->a->traffic != 0 ? k->a->traffic : 1;
    if (i == I_ELD || i == I_ERD || i == I_EF)
        return joins(k) != (i == I_ELD ? -1 : i == I_ERD ? 1 : 2);
    return (i == I_LEFT_360 && side < 0) || (i == I_RIGHT_360 && side > 0);
}

size_t sca_actions(const sca_seen *s, sca_action out[SCA_BUTTONS])
{
    const pick *p;
    const v2_sbx_leg *l;
    facts k;
    size_t n = 0;
    look(s, &k);
    for (p = list_of(&k); p->item >= 0 && n < SCA_BUTTONS; p++) {
        if (((p->how & IF_OFF) && already(&k, p->item)) || ((p->how & IF_FIRST) && n > 0) || ((p->how & IF_NEAR) && from_field(&k) > 12.0) ||
            ((p->how & SIDE) && k.f != NULL && k.a->missed) || ((p->how & NO_CHOICE) && rounds(&k)) || ((p->how & IF_GIVEN) && ((l = hold_ahead(&k)) == NULL || !(l->flags & V2_SBX_L_HERE))) ||
            wrong_side(&k, p->item) || !make(&k, p->item, p->label, &out[n]))
            continue;
        if (n > 0 && strcmp(out[n].line, out[n - 1u].line) == 0)
            continue;
        if (n == 0 && (p->how & FIRST))
            out[n].kind = SCT_FIRST;
        if (((p->how & SIDE) && already(&k, p->item)) || (p->item == I_EXTEND && rounds(&k) && (k.a->circuit & V2_SBX_CIRCUIT_EXTENDS)))
            out[n].kind = SCT_ON;
        n++;
    }
    return n;
}

int sca_go_around(const sca_seen *s, sca_action *out)
{
    facts k;
    look(s, &k);
    return make(&k, I_AROUND, NULL, out);
}

size_t sca_landings(const sca_seen *s, sca_action out[4])
{
    static const unsigned char KIND[4] = {SBX_LAND_FULL_STOP, SBX_LAND_TOUCH_GO, SBX_LAND_STOP_GO, SBX_LAND_LOW_APP};
    static const unsigned char WHICH[4] = {I_FULL, I_TOUCH, I_STOP_GO, I_LOW};
    facts k;
    size_t i;
    look(s, &k);
    if (k.ifr && k.a->traffic == 0)
        return 0;
    switch (rounds(&k) ? SCA_DOWNWIND : state(&k)) {
    case SCA_DOWNWIND:
    case SCA_BASE:
    case SCA_V_FINAL:
    case SCA_FINAL: break;
    default: return 0;
    }
    for (i = 0; i < 4; i++) {
        if (!make(&k, WHICH[i], NULL, &out[i]))
            return 0;
        out[i].kind = k.a->landing == KIND[i] ? SCT_ON : SCT_PLAIN;
    }
    return 4;
}

/* One of the choices: what is on it, and its line. */
static void choice(sca_action *out, const char *label, const char *cmd, const char *value, const char *rest, int on)
{
    gm_str z;
    memset(out, 0, sizeof *out);
    copy(out->label, sizeof out->label, label);
    gm_str_init(&z, out->line, sizeof out->line);
    gm_str_puts(&z, cmd);
    gm_str_puts(&z, value);
    gm_str_puts(&z, rest);
    out->group = SCA_G_PATTERN;
    out->kind = on ? SCT_ON : SCT_PLAIN;
}

size_t sca_circuit(const sca_seen *s, int row, sca_action out[SCA_CHOICES])
{
    static const struct {
        unsigned nm10;
        const char *value;
    } SIZE[] = {{5, "0.5"}, {10, "1"}, {15, "1.5"}, {20, "2"}, {30, "3"}};
    char rw[SBX_NAME_MAX + 1], z[40];
    size_t n = 0, i;
    facts k;
    int e;
    look(s, &k);
    if (!rounds(&k))
        return 0;
    copy_low(rw, sizeof rw, k.a->runway);
    switch (row) {
    case SCA_ROW_RUNWAY:
        for (i = 0; i < s->apt->ns; i++)
            for (e = 0; e < 2 && s->apt->s[i].kind == SBX_RUNWAY && n < SCA_CHOICES; e++) {
                const char *name = e ? s->apt->s[i].name2 : s->apt->s[i].name;
                int on = same(name, k.a->runway);
                if (name[0] == '\0' || (!on && !may_change_circuit(&k, name)))
                    continue;
                copy_low(rw, sizeof rw, name);
                choice(&out[n++], name, "rwy ", rw, "", on);
            }
        break;
    case SCA_ROW_SIDE:
        choice(&out[n++], T(gui_sweatbox_action_left_traffic), "rwy ", rw, " left", k.a->traffic < 0);
        choice(&out[n++], T(gui_sweatbox_action_right_traffic), "rwy ", rw, " right", k.a->traffic > 0);
        break;
    case SCA_ROW_APPROACH:
        e = (k.a->circuit & V2_SBX_CIRCUIT_SHORT) != 0;
        if (!may_shorten(&k, ""))
            break;
        choice(&out[n++], T(gui_sweatbox_action_normal_approach), "mna", "", "", !e);
        choice(&out[n++], T(gui_sweatbox_action_short_approach), "msa", "", "", e);
        break;
    case SCA_ROW_SIZE:
        for (i = 0; i < sizeof SIZE / sizeof SIZE[0] && may_size(&k, ""); i++) {
            (void)text_snprintf(z, sizeof z, T(gui_sweatbox_action_circuit_miles), SIZE[i].nm10 / 10.0);
            choice(&out[n++], z, "ps ", SIZE[i].value, "", k.a->circuit_nm10 == SIZE[i].nm10);
        }
        break;
    default: break;
    }
    return n;
}

int sca_join(const sca_seen *s, const char *runway, int side, int part, sca_action *out)
{
    static const unsigned char WAY[SCA_PARTS][2] = {{I_ELC, I_ERC}, {I_ELD, I_ERD}, {I_ELB, I_ERB}, {I_EF, I_EF}};
    const item *m;
    char rw[SBX_NAME_MAX + 1];
    gm_str z;
    facts k;
    memset(out, 0, sizeof *out);
    look(s, &k);
    if (part < 0 || part >= SCA_PARTS || !may_join(&k, runway))
        return 0;
    m = &ITEM[WAY[part][side > 0]];
    gm_str_init(&z, out->line, sizeof out->line);
    gm_str_puts(&z, m->cmd);
    copy_low(rw, sizeof rw, runway);
    gm_str_puts(&z, rw);
    fill(out->label, sizeof out->label, text_get(text_lang_now, m->label), runway);
    out->kind = SCT_FIRST;
    out->group = m->group;
    out->takes = m->takes;
    copy(out->arg, sizeof out->arg, rw);
    return 1;
}

int sca_joins(const sca_seen *s, int *side)
{
    facts k;
    int how;
    look(s, &k);
    how = joins(&k);
    *side = how == 2 || how < 0 ? -1 : 1;
    return how == 2 ? SCA_STRAIGHT_IN : SCA_DOWNWIND_LEG;
}

size_t sca_all(const sca_seen *s, sca_action *out, size_t cap)
{
    facts k;
    size_t n = 0, i, j;
    look(s, &k);
    for (i = 0; i < ITEMS && n < cap; i++) {
        if (i == I_ENTER || !make(&k, (int)i, NULL, &out[n]))
            continue; /* the menu has its parts */
        for (j = 0; j < n && strcmp(out[j].line, out[n].line) != 0; j++) {}
        n += j == n;
    }
    return n;
}

/* The text has a word that begins with that. */
static int has_word(const char *text, const char *z, size_t n)
{
    size_t i;
    const char *p;
    for (p = text; *p != '\0'; p++) {
        if (p != text && p[-1] != ' ' && p[-1] != '-' && p[-1] != '(')
            continue;
        for (i = 0; i < n && low(p[i]) == low(z[i]); i++) {}
        if (i == n)
            return 1;
    }
    return 0;
}

int sca_match(const sca_action *a, const char *typed)
{
    const char *p = typed, *cmd = a->line;
    size_t n, i;
    int all = 1;
    while (*p == ' ')
        p++;
    for (i = 0; p[i] != '\0' && low(p[i]) == low(cmd[i]); i++) {} /* "app i2": a command as far as it goes */
    if (p[i] == '\0')
        return 1;
    while (*p != '\0' && all) {
        n = strcspn(p, " ");
        all = has_word(a->label, p, n) || has_word(cmd, p, n); /* "behind", which is a word of commands in every language */
        for (p += n; *p == ' '; p++) {}
    }
    return all;
}

static int starts(const char *z, const char *with, size_t n)
{
    size_t i;
    for (i = 0; i < n && low(z[i]) == low(with[i]); i++) {}
    return i == n;
}

int sca_meant(const sca_action *a, const char *typed)
{
    size_t n;
    while (*typed == ' ')
        typed++;
    for (n = strlen(typed); n > 0 && typed[n - 1u] == ' '; n--) {}
    if (n == 0)
        return 0;
    if (starts(a->line, typed, n))
        return strcspn(a->line, " ;") == n ? 3 : starts(a->label, typed, n) ? 2 : 1;
    return starts(a->label, typed, n) ? 2 : 0;
}

/* ---- numbers ------------------------------------------------------------------------------------------------- */

static int whole(const char *z, int *v)
{
    int64_t n;
    if (z[0] == '\0' || strlen(z) > 5u || slice_to_i64(slice_cstr(z), &n) != 0 || n < 0 || n > 99999)
        return 0;
    *v = (int)n;
    return 1;
}

/* Feet; "FL120" and "12000". level: it was typed as one. */
static int feet_of(const char *z, int *ft, int *level)
{
    int v;
    *level = low(z[0]) == 'f' && low(z[1]) == 'l';
    if (!whole(z + (*level ? 2 : 0), &v))
        return 0;
    *ft = *level ? v * 100 : v;
    return *ft >= (*level ? 100 : 300) && *ft <= 60000;
}

int sca_number_ok(int which, const char *z)
{
    int v, level;
    if (which == SCA_ALT)
        return feet_of(z, &v, &level);
    if (!whole(z, &v))
        return 0;
    return which == SCA_HDG ? v <= 360 : v >= 20 && v <= 700;
}

int sca_filled(const sca_numbers *n)
{
    return (sca_number_ok(SCA_HDG, n->hdg) ? SCA_HDG : 0) | (sca_number_ok(SCA_ALT, n->alt) ? SCA_ALT : 0) | (sca_number_ok(SCA_SPD, n->spd) ? SCA_SPD : 0);
}

/* As they are said, and as they are sent. */
typedef struct {
    char hdg[8], alt[16], spd[8];
    char ft[8];
} spoken;

static void speak(const sca_numbers *n, spoken *o)
{
    int v = 0, level = 0;
    gm_str s;
    memset(o, 0, sizeof *o);
    if (whole(n->hdg, &v)) {
        gm_str_init(&s, o->hdg, sizeof o->hdg);
        gm_str_zpad(&s, (uint64_t)(v == 0 ? 360 : v), 3);
    }
    if (feet_of(n->alt, &v, &level)) {
        (void)(level ? text_snprintf(o->alt, sizeof o->alt, T(gui_sweatbox_action_flight_level), v / 100)
                     : text_snprintf(o->alt, sizeof o->alt, T(gui_sweatbox_action_feet), v));
        copy_low(o->ft, sizeof o->ft, n->alt);
    }
    if (whole(n->spd, &v)) {
        gm_str_init(&s, o->spd, sizeof o->spd);
        gm_str_u64(&s, (uint64_t)v);
    }
}

static void say_numbers(int which, const spoken *o, char *out, size_t cap)
{
    switch (which) {
    case SCA_HDG: (void)text_snprintf(out, cap, T(gui_sweatbox_action_say_h), o->hdg); break;
    case SCA_ALT: (void)text_snprintf(out, cap, "%s", o->alt); break;
    case SCA_SPD: (void)text_snprintf(out, cap, T(gui_sweatbox_action_say_s), o->spd); break;
    case SCA_HDG | SCA_ALT: (void)text_snprintf(out, cap, T(gui_sweatbox_action_say_ha), o->hdg, o->alt); break;
    case SCA_HDG | SCA_SPD: (void)text_snprintf(out, cap, T(gui_sweatbox_action_say_hs), o->hdg, o->spd); break;
    case SCA_ALT | SCA_SPD: (void)text_snprintf(out, cap, T(gui_sweatbox_action_say_as), o->alt, o->spd); break;
    case SCA_HDG | SCA_ALT | SCA_SPD: (void)text_snprintf(out, cap, T(gui_sweatbox_action_say_has), o->hdg, o->alt, o->spd); break;
    default: out[0] = '\0'; break;
    }
}

static void add_piece(gm_str *s, const char *cmd, const char *v)
{
    if (s->n > 0)
        gm_str_puts(s, "; ");
    gm_str_puts(s, cmd);
    gm_str_puts(s, v);
}

static void number_lines(gm_str *s, int which, const spoken *o, int turn)
{
    if (which & SCA_HDG)
        add_piece(s, turn < 0 ? "tl " : turn > 0 ? "tr " : "fh ", o->hdg);
    if (which & SCA_ALT)
        add_piece(s, "cm ", o->ft);
    if (which & SCA_SPD)
        add_piece(s, "spd ", o->spd);
}

int sca_say_numbers(const sca_seen *s, const sca_numbers *n, int turn, sca_action *out)
{
    int which = sca_filled(n);
    spoken o;
    facts k;
    gm_str l;
    memset(out, 0, sizeof *out);
    look(s, &k);
    if (!may_numbers(&k, ""))
        return 0;
    speak(n, &o);
    if ((which & SCA_ALT) && !may_altitude(&k, o.ft))
        which &= ~SCA_ALT;
    if (which == 0)
        return 0;
    say_numbers(which, &o, out->label, sizeof out->label);
    gm_str_init(&l, out->line, sizeof out->line);
    number_lines(&l, which, &o, turn);
    out->group = SCA_G_TURN;
    return which;
}

/* Can it be vectored to an approach now? Right after the take-off it does not turn yet, and the clearance would lose the heading. */
static int may_vector(const facts *k) { return k->a->st != SBX_ST_DEPARTING || k->agl > 420.0; }

/* Cleared for an approach, with numbers. id: "i28l", or the runway, "28l"; way: "" or where it begins, "nolda", "vectors". A heading is for one
 * that comes by vectors. */
static void clears(const facts *k, int which, const spoken *o, const char *id, const char *way, gm_str *l)
{
    int with = which & (SCA_HDG | SCA_ALT), rw = by_runway(k, id);
    if (rw && (with & SCA_ALT))
        add_piece(l, "cm ", o->ft); /* first: then it goes down to the runway */
    if (!rw && with == (SCA_HDG | SCA_ALT)) {
        gm_str_puts(l, "ptac ");
        gm_str_puts(l, o->hdg);
        gm_str_putc(l, ' ');
        gm_str_puts(l, o->ft);
        gm_str_putc(l, ' ');
        gm_str_puts(l, id);
    } else {
        if (!rw && with == SCA_HDG)
            add_piece(l, "fh ", o->hdg);
        add_piece(l, "app ", id);
        if (way[0] != '\0' || (!rw && with == SCA_HDG)) {
            gm_str_putc(l, ' ');
            gm_str_puts(l, way[0] != '\0' ? way : "vectors");
        }
        if (!rw && with == SCA_ALT)
            add_piece(l, "cm ", o->ft);
    }
    if (which & SCA_SPD)
        add_piece(l, "spd ", o->spd);
}

int sca_with(const sca_seen *s, const sca_action *a, const sca_numbers *n, sca_action *out)
{
    int which = sca_filled(n) & a->takes;
    spoken o;
    char numbers[64], line[sizeof out->line], what[24], up[24], id[12];
    size_t len = strlen(a->line);
    gm_str l;
    facts k;
    *out = *a;
    if (which == 0)
        return 0;
    look(s, &k);
    speak(n, &o);
    if ((which & SCA_ALT) && !(a->what == SCA_TAKEOFF) && k.air && !may_altitude(&k, o.ft))
        which &= ~SCA_ALT;
    if (a->what == SCA_CLEARS && !may_vector(&k))
        which &= ~SCA_HDG;
    if (which == 0)
        return 0;
    gm_str_init(&l, line, sizeof line);
    say_numbers(which, &o, numbers, sizeof numbers);
    switch (a->what) {
    case SCA_CLEARS:
        approach_for(&k, id, what);
        clears(&k, which, &o, a->arg, "", &l);
        if (!by_runway(&k, a->arg))
            (void)text_snprintf(out->label, sizeof out->label, T(gui_sweatbox_action_cleared_with), numbers, what);
        else
            (void)text_snprintf(out->label, sizeof out->label, T(gui_sweatbox_action_cleared_runway_with), numbers, what);
        break;
    case SCA_TAKEOFF:
        gm_str_puts(&l, a->line);
        gm_str_putc(&l, ' ');
        gm_str_puts(&l, o.hdg);
        (void)text_snprintf(out->label, sizeof out->label, T(gui_sweatbox_action_take_off_with), o.hdg, k.a->runway);
        break;
    case SCA_AROUND:
        gm_str_puts(&l, a->line);
        if (which == (SCA_HDG | SCA_ALT) && k.a->st == SBX_ST_FINAL) { /* before that, "ga 250 4000" does not go to 4000 */
            gm_str_putc(&l, ' ');
            gm_str_puts(&l, o.hdg);
            gm_str_putc(&l, ' ');
            gm_str_puts(&l, o.ft);
        } else
            number_lines(&l, which, &o, 0);
        (void)text_snprintf(out->label, sizeof out->label, T(gui_sweatbox_action_go_around_with), numbers);
        break;
    case SCA_VIA:
        gm_str_puts(&l, a->line);
        gm_str_putc(&l, ' ');
        gm_str_puts(&l, o.ft);
        copy(up, sizeof up, strcmp(a->line, "cvia") == 0 ? (k.f != NULL ? k.f->sid : "") : k.f != NULL ? k.f->star : "");
        if (strcmp(a->line, "cvia") == 0)
            (void)text_snprintf(out->label, sizeof out->label, T(gui_sweatbox_action_climb_via_to), up, o.alt);
        else
            (void)text_snprintf(out->label, sizeof out->label, T(gui_sweatbox_action_descend_via_to), up, o.alt);
        break;
    default:
        if (len > 0 && a->line[len - 1u] == ' ') { /* it is still to be completed: at the end */
            number_lines(&l, which, &o, 0);
            add_piece(&l, a->line, "");
        } else {
            gm_str_puts(&l, a->line);
            number_lines(&l, which, &o, 0);
        }
        (void)text_snprintf(out->label, sizeof out->label, T(gui_sweatbox_action_with_numbers), numbers, a->label);
        break;
    }
    copy(out->line, sizeof out->line, line);
    out->takes = 0;
    return which;
}

int sca_procedure(const sca_seen *s, const char *cmd, const char *id, const char *way, const char *rest, const char *said, const sca_numbers *n, sca_action *out)
{
    int which, app = strcmp(cmd, "app") == 0, expects = strcmp(cmd, "expect") == 0, vectors = strcmp(way, "vectors") == 0;
    char numbers[64];
    spoken o;
    gm_str l;
    facts k;
    memset(out, 0, sizeof *out);
    look(s, &k);
    speak(n, &o);
    /* a heading would take it off the way that it is given, unless there is none */
    which = !k.air ? 0 : sca_filled(n) & (vectors && may_vector(&k) ? SCA_HDG | SCA_ALT | SCA_SPD : SCA_ALT | SCA_SPD);
    if ((which & SCA_ALT) && !may_altitude(&k, o.ft))
        which &= ~SCA_ALT;
    gm_str_init(&l, out->line, sizeof out->line);
    if (app)
        clears(&k, which, &o, id, way, &l);
    else {
        gm_str_puts(&l, cmd);
        gm_str_putc(&l, ' ');
        gm_str_puts(&l, id);
        if (way[0] != '\0') {
            gm_str_putc(&l, strcmp(cmd, "sid") == 0 || strcmp(cmd, "star") == 0 ? '.' : ' ');
            gm_str_puts(&l, way);
        }
        if (rest[0] != '\0') {
            gm_str_putc(&l, ' ');
            gm_str_puts(&l, rest);
        }
        number_lines(&l, which, &o, 0);
    }
    if (which == 0) {
        copy(out->label, sizeof out->label, said);
        return 0;
    }
    say_numbers(which, &o, numbers, sizeof numbers);
    if (app)
        (void)text_snprintf(out->label, sizeof out->label, T(gui_sweatbox_action_cleared_with), numbers, said);
    else if (expects)
        (void)text_snprintf(out->label, sizeof out->label, T(gui_sweatbox_action_expect_with), numbers, said);
    else
        (void)text_snprintf(out->label, sizeof out->label, T(gui_sweatbox_action_with_numbers), numbers, said);
    return which;
}

int sca_step(int which, int v, int by)
{
    int step = which == SCA_ALT ? (v < 5000 || (v == 5000 && by < 0) ? 500 : 1000) : 10, up = by > 0;
    v = up ? (v / step + 1) * step : ((v + step - 1) / step - 1) * step;
    if (which == SCA_HDG)
        return v <= 0 ? 360 : v > 360 ? 10 : v;
    if (which == SCA_ALT)
        return v < 500 ? 500 : v > 60000 ? 60000 : v;
    return v < 40 ? 40 : v > 600 ? 600 : v;
}

int sca_cells(const sca_seen *s)
{
    facts k;
    look(s, &k);
    if (may_numbers(&k, ""))
        return SCA_HDG | SCA_ALT | SCA_SPD;
    switch (state(&k)) {
    case SCA_READY:
    case SCA_LINED_UP: return SCA_HDG;
    default: return 0;
    }
}

int sca_assigned(const sca_seen *s, int which, char back[24])
{
    const v2_sbx_aircraft *a = s->a;
    facts k;
    int v = which == SCA_HDG ? a->want_hdg : which == SCA_ALT ? a->want_alt : a->want_kt;
    back[0] = '\0';
    look(s, &k);
    if (v < 0 || (a->on_ground && (which != SCA_HDG || a->st == SBX_ST_LANDING || !a->cleared_takeoff)))
        return -1;
    if (which == SCA_ALT && (a->st == SBX_ST_FINAL || a->vnav == VNAV_GLIDE || a->st == SBX_ST_BASE))
        return -1; /* it goes down to the runway: what it was told before no longer counts */
    if (a->on_ground)
        return v;
    if (which == SCA_HDG && can(&k, "rejoin"))
        copy(back, 24, "rejoin");
    else if (which == SCA_SPD && can(&k, "rns"))
        copy(back, 24, "rns");
    else if (which == SCA_ALT && a->vnav != VNAV_VIA)
        copy(back, 24, can(&k, "cvia") ? "cvia" : can(&k, "dvia") ? "dvia" : "");
    return v;
}

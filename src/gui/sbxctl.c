/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab without a window: see sbxctl.h. */
#include "gui/sbxctl.h"

#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "gui/model.h"
#include "sweatbox/native.h"
#include "sweatbox/navdata.h"
#include "sweatbox/sim.h"
#include "sweatbox/types.h"
#include "sweatbox/wind.h"
#include "text/gui.h"

static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

static void copy(char *dst, size_t cap, const char *src)
{
    gm_str s;
    gm_str_init(&s, dst, cap);
    gm_str_puts(&s, src);
}

/* ---- the window's title ------------------------------------------------------------------ */

void sct_title(char *out, size_t cap, const char *what, int changed, const char *network)
{
    char z[200];
    gm_str s;
    gm_str_init(&s, z, sizeof z);
    if (changed && what[0])
        gm_str_puts(&s, "* ");
    gm_str_puts(&s, what);
    if (z[0] && network[0])
        (void)text_snprintf(out, cap, T(gui_sweatbox_title_of_network), z, network);
    else if (z[0])
        (void)text_snprintf(out, cap, T(gui_sweatbox_title_of), z);
    else if (network[0])
        (void)text_snprintf(out, cap, T(gui_sweatbox_title_network), network);
    else {
        gm_str_init(&s, out, cap);
        gm_str_puts(&s, T(gui_sweatbox_title));
    }
}

void sct_session_title(char *out, size_t cap, const char *name, const char *icao)
{
    gm_str s;
    if (name[0] && icao[0]) {
        (void)text_snprintf(out, cap, T(gui_sweatbox_title_session), name, icao);
        return;
    }
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, name[0] ? name : icao);
}

/* ---- the list ------------------------------------------------------------------------- */

int sct_waits(const v2_sbx_aircraft *a)
{
    if (a->waits != V2_SBX_WAITS_NO || a->waits_s != 0) /* the server says it: -1 s when it does not wait */
        return a->waits;
    switch (a->st) {
    case SBX_ST_HOLD_SHORT:
    case SBX_ST_POSITION: return a->cleared_takeoff ? V2_SBX_WAITS_NO : V2_SBX_WAITS_YOU;
    case SBX_ST_CLEAR: return V2_SBX_WAITS_YOU;
    case SBX_ST_STOPPED: return V2_SBX_WAITS_YOU;
    case SBX_ST_HOLD: /* told to, or pushed back: it cannot be seen */
    case SBX_ST_FOLLOW: return V2_SBX_WAITS_BEHIND;
    default: return V2_SBX_WAITS_NO;
    }
}

int sct_waited(const v2_sbx_aircraft *a, uint32_t elapsed_s)
{
    if (a->waits == V2_SBX_WAITS_NO || a->waits_s < 0)
        return -1;
    return elapsed_s > (uint32_t)a->waits_s ? (int)((elapsed_s - (uint32_t)a->waits_s) & 0x7fffffffu) : 0; /* the record can be newer */
}

int sct_group(const v2_sbx_aircraft *a)
{
    return sct_waits(a) == V2_SBX_WAITS_YOU ? SCT_WAITING : a->st == SBX_ST_PARKED ? SCT_PARKED : SCT_MOVING;
}

/* Is the word (lower case, n bytes) somewhere in z? */
static int has(const char *z, const char *word, size_t n)
{
    size_t i;
    for (; *z != '\0'; z++) {
        for (i = 0; i < n && low(z[i]) == low(word[i]); i++) {}
        if (i == n)
            return 1;
    }
    return 0;
}

int sct_match(const v2_sbx_aircraft *a, const char *f)
{
    char sq[8];
    gm_str s;
    gm_str_init(&s, sq, sizeof sq);
    gm_str_zpad(&s, a->squawk, 4);
    for (;;) {
        size_t n;
        while (*f == ' ')
            f++;
        n = strcspn(f, " ");
        if (n == 0)
            return 1;
        if (n >= 4u && has("waiting", f, n)) { /* for whoever asks, not behind another aircraft */
            if (sct_waits(a) != 2)
                return 0;
        } else if (n >= 6u && has("clearance", f, n)) { /* who has none yet; "clear" is in what they do as well */
            if (a->clearance != V2_SBX_CLR_WAITS)
                return 0;
        } else if (!has(a->callsign, f, n) && !has(a->type, f, n) && !has(a->status, f, n) && !has(a->todo, f, n) && !has(sq, f, n) &&
            !has(a->rules == 'I' ? "ifr" : "vfr", f, n) && !has(a->on_ground ? "ground" : "air", f, n) &&
            !has(a->dep, f, n) && !has(a->arr, f, n) && !has(a->at, f, n))
            return 0;
        f += n;
    }
}

int sct_list_find(const sct_list *l, uint64_t id)
{
    size_t i;
    for (i = 0; i < l->n; i++)
        if (l->row[i].ac.session == id)
            return (int)i;
    return -1;
}

/* qsort has no context: what is compared is put beside each row first. */
typedef struct {
    int by, down;
    double num;
    const char *text;
    const sct_row *r;
} sortkey;

static int text_cmp(const char *a, const char *b)
{
    while (*a != '\0' && low(*a) == low(*b))
        a++, b++;
    return (int)(unsigned char)low(*a) - (int)(unsigned char)low(*b);
}

static int key_cmp(const void *x, const void *y)
{
    const sortkey *a = x, *b = y;
    int c = a->text != NULL ? text_cmp(a->text, b->text) : a->num < b->num ? -1 : a->num > b->num;
    if (a->text != NULL && c != 0 && (a->text[0] == '\0' || b->text[0] == '\0'))
        return a->text[0] == '\0' ? 1 : -1; /* nothing to say is last either way */
    if (a->down)
        c = -c;
    return c != 0 ? c : text_cmp(a->r->ac.callsign, b->r->ac.callsign);
}

static void sort_key(sortkey *k, const sct_row *r, int by, int down)
{
    const v2_sbx_aircraft *a = &r->ac;
    memset(k, 0, sizeof *k);
    k->by = by;
    k->down = down;
    k->r = r;
    switch (by) {
    case SCT_BY_SITUATION: k->num = r->group == SCT_WAITING ? a->waits_s - 1e9 : r->group; break;
    case SCT_BY_TYPE: k->text = a->type; break;
    case SCT_BY_AIRPORT: k->text = a->at; break;
    case SCT_BY_ALT: k->num = a->alt_ft; break;
    case SCT_BY_SPEED: k->num = a->gs_kt; break;
    default: k->text = a->callsign; break;
    }
}

static int sort_rows(sct_list *l)
{
    sortkey *k = malloc((l->n + 1u) * sizeof *k);
    sct_row *r = malloc((l->n + 1u) * sizeof *r);
    size_t i;
    if (k == NULL || r == NULL) {
        free(k);
        free(r);
        return -1;
    }
    for (i = 0; i < l->n; i++)
        sort_key(&k[i], &l->row[i], l->by, l->down);
    qsort(k, l->n, sizeof *k, key_cmp);
    for (i = 0; i < l->n; i++)
        r[i] = *k[i].r;
    free(k);
    free(l->row);
    l->row = r;
    l->cap = l->n + 1u;
    return 0;
}

static int add_row(sct_list *l, const v2_sbx_aircraft *a, int group)
{
    if (l->n == l->cap) {
        size_t cap = l->cap ? 2u * l->cap : 32u;
        sct_row *r = realloc(l->row, cap * sizeof *r);
        if (r == NULL)
            return -1;
        l->row = r;
        l->cap = cap;
    }
    memset(&l->row[l->n], 0, sizeof l->row[0]);
    l->row[l->n].group = group;
    l->row[l->n++].ac = *a;
    return 0;
}

int sct_list_update(sct_list *l, const v2_sbx_aircraft *ac, size_t n, int held)
{
    size_t i, k;
    int changed = l->by != l->was_by || l->down != l->was_down || strcmp(l->filter, l->was_filter) != 0;
    l->was_by = l->by;
    l->was_down = l->down;
    copy(l->was_filter, sizeof l->was_filter, l->filter);
    if (!held || changed) {
        l->n = 0;
        for (i = 0; i < n; i++)
            if (sct_match(&ac[i], l->filter) && add_row(l, &ac[i], sct_group(&ac[i])) != 0)
                return -1;
        return sort_rows(l);
    }
    for (i = 0; i < l->n; i++)
        l->row[i].gone = 1;
    for (i = 0; i < n; i++) {
        int in = sct_match(&ac[i], l->filter);
        /* they mostly are where they were */
        k = i < l->n && l->row[i].ac.session == ac[i].session ? i : (size_t)sct_list_find(l, ac[i].session);
        if (k < l->n) {
            l->row[k].ac = ac[i];
            l->row[k].gone = 0;
            l->row[k].out = !in;
        } else if (in && add_row(l, &ac[i], SCT_NEW) != 0)
            return -1;
    }
    return 0;
}

void sct_list_free(sct_list *l)
{
    free(l->row);
    memset(l, 0, sizeof *l);
}

int sct_flies(const v2_sbx_aircraft *a)
{
    return !a->on_ground && a->st != SBX_ST_LANDING;
}

/* Feet from p to the line a b, on a plane about a. */
static double beside(sbx_pt p, sbx_pt a, sbx_pt b)
{
    double fy = 364567.0, fx = fy * cos(a.lat * 0.017453292519943), x = (p.lon - a.lon) * fx, y = (p.lat - a.lat) * fy,
           dx = (b.lon - a.lon) * fx, dy = (b.lat - a.lat) * fy, n = dx * dx + dy * dy, u = n > 0.0 ? (x * dx + y * dy) / n : 0.0;
    u = u < 0.0 ? 0.0 : u > 1.0 ? 1.0 : u;
    return hypot(x - u * dx, y - u * dy);
}

/* On which side of the line a b is p? */
static int left_of(sbx_pt p, sbx_pt a, sbx_pt b)
{
    return (b.lon - a.lon) * (p.lat - a.lat) > (b.lat - a.lat) * (p.lon - a.lon);
}

int sct_meets(const sbx_apt *apt, size_t surface, const char *rw)
{
    const sbx_surface *t = &apt->s[surface];
    size_t i, k, m;
    for (i = 0; i < apt->ns; i++) {
        const sbx_surface *r = &apt->s[i];
        if (r->kind != SBX_RUNWAY || i == surface || (rw[0] != '\0' && text_cmp(r->name, rw) != 0 && text_cmp(r->name2, rw) != 0))
            continue;
        for (k = 0; k + 1u < r->npt; k++)
            for (m = 0; m < t->npt; m++) {
                sbx_pt a = r->pt[k], b = r->pt[k + 1u], p = t->pt[m];
                if (beside(p, a, b) < fmax(r->width_ft, 100.0) / 2.0)
                    return 1;
                if (m + 1u < t->npt && left_of(p, a, b) != left_of(t->pt[m + 1u], a, b) &&
                    left_of(a, p, t->pt[m + 1u]) != left_of(b, p, t->pt[m + 1u]))
                    return 1;
            }
    }
    return 0;
}

/* ---- who taxies ---------------------------------------------------------------------------- */

#define KT_FT 1.6878         /* a knot in feet a second */
#define SLOW_FT 30.0         /* so many feet a second it turns off the runway with */
#define SLOWS_FT 5.5         /* and so hard it brakes for that, in feet a second, each second: as in sweatbox/route.c */
#define LANDS_S 4.4          /* so many seconds beyond where the glide path ends the simulation expects it when it is told to taxi on final */
#define ROLLS_FT 76.0        /* so fast it rolls on along the runway until there is a way off */
#define LEAVES_MAX 96
#define ROOM_FT 10.0         /* and a little more: it rolls on until the command arrives */
#define RUNWAY_NEAR_FT 40.0  /* so far beside the runway it is on the taxiway */
#define CLEAR_FT 200.0       /* so far beside it is an aircraft clear of it, where there is no holding point */
#define TAXI_SLOWS_FT 2.2    /* a taxiing aircraft: as in sweatbox/internal.h */
#define STEP_FT 10.0
#define NEVER 1e9

static sbx_pt route_pt(const v2_sbx_point *p)
{
    sbx_pt q;
    q.lat = p->lat_e7 * 1e-7;
    q.lon = p->lon_e7 * 1e-7;
    return q;
}

static sbx_pt between_pt(sbx_pt a, sbx_pt b, double u)
{
    a.lat += u * (b.lat - a.lat);
    a.lon += u * (b.lon - a.lon);
    return a;
}

static int has_name(const sbx_surface *s, const char *z) { return text_cmp(s->name, z) == 0 || (s->name2[0] && text_cmp(s->name2, z) == 0); }

static double off_surface(const sbx_surface *s, sbx_pt p)
{
    double best = 1e9;
    size_t k;
    for (k = 0; k + 1u < s->npt; k++)
        best = fmin(best, beside(p, s->pt[k], s->pt[k + 1u]));
    return best;
}

/* The taxiway or runway nearest to a place, within 100 feet, or NULL. rw: only taxiways that meet that runway, "" any. */
static const sbx_surface *surface_near(const sbx_apt *apt, sbx_pt at, const char *rw)
{
    const sbx_surface *is = NULL;
    double best = 100.0;
    size_t i;
    for (i = 0; i < apt->ns; i++) {
        const sbx_surface *s = &apt->s[i];
        double d;
        if (s->kind != SBX_TAXIWAY && (s->kind != SBX_RUNWAY || rw[0] != '\0'))
            continue;
        d = off_surface(s, at);
        if (d < best && (rw[0] == '\0' || sct_meets(apt, i, rw))) {
            best = d;
            is = s;
        }
    }
    return is;
}

/* So many feet along the runway the glide path ends. */
static double aims_at(const sbx_surface *rw, int far_end, const sbx_type *t)
{
    double len = sbx_dist_ft(rw->pt[0], rw->pt[rw->npt - 1u]) - rw->displaced_ft[far_end];
    return rw->displaced_ft[far_end] + fmin(t->weight == 'S' || t->engine == 'P' ? 450.0 : t->weight == 'M' ? 800.0 : 1000.0, len * 0.14);
}

/* On final: so many feet along the runway it chooses its way off, a second after it has touched down, and with *v feet a second. */
/* How fast it is over the ground, in knots, with that airspeed just above this runway: more where the air is thin, less into the wind,
 * which is the airport's as the session's record has it, "270/15G25", magnetic. */
static double over_runway(const sbx_apt *apt, const char *wind, const sbx_surface *rw, int far_end, double ias)
{
    double kt = sbx_tas_kt(ias, apt->field_ft, sbx_isa_c(apt->field_ft)), most = 0.3 * kt, dir = 0.0, blows = 0.0;
    const char *p = wind != NULL ? wind : "";
    if (p[0] == '\0')
        return kt;
    for (; *p >= '0' && *p <= '9'; p++)
        dir = dir * 10.0 + (*p - '0');
    for (p += *p == '/'; *p >= '0' && *p <= '9'; p++)
        blows = blows * 10.0 + (*p - '0');
    dir -= apt->magvar + sbx_bearing(rw->pt[far_end ? rw->npt - 1u : 0], rw->pt[far_end ? 0 : rw->npt - 1u]);
    return fmax(kt - blows * cos(dir * 0.017453292519943) + 1.0, most); /* the record is rounded: rather too fast than too slow */
}

static double lands_at(const sbx_surface *rw, int far_end, const sbx_type *t, double final_kt, double *v)
{
    *v = 0.93 * final_kt * KT_FT;
    return aims_at(rw, far_end, t) + (t->weight == 'S' || t->engine == 'P' ? 2.7 : t->weight == 'H' ? 4.1 : 3.7) * final_kt * KT_FT;
}

/* A runway in the direction in which it lands: a place is so many feet along it (returned), and w to the right of it. */
typedef struct {
    sbx_pt from, to;
    double fx, fy, x, y;     /* feet in a degree, and the direction */
    double len, course, half;
} strip;

static double strip_at(const strip *r, sbx_pt p, double *w)
{
    double e = (p.lon - r->from.lon) * r->fx, n = (p.lat - r->from.lat) * r->fy;
    *w = e * r->y - n * r->x;
    return e * r->x + n * r->y;
}

static strip strip_of(const sbx_surface *rw, int far_end)
{
    strip r;
    r.from = rw->pt[far_end ? rw->npt - 1u : 0];
    r.to = rw->pt[far_end ? 0 : rw->npt - 1u];
    r.len = sbx_dist_ft(r.from, r.to);
    r.course = sbx_bearing(r.from, r.to);
    r.fy = 364567.0;
    r.fx = r.fy * cos(r.from.lat * 0.017453292519943);
    r.x = sin(r.course * 0.017453292519943);
    r.y = cos(r.course * 0.017453292519943);
    r.half = rw->width_ft / 2.0;
    return r;
}

/* So far before the place where it is clear of the runway it goes on along its route without a stop: from there on it would slow down. */
static double goes_on_ft(const sbr_who *w)
{
    double v = sbx_type_like(w->ac.type, 'J', 'L')->taxi_kt * KT_FT;
    return v * v / (2.0 * TAXI_SLOWS_FT) + 20.0;
}

/* A taxiway ends at p: the one that goes on from there, straight on and not back to the runway. NULL: none. *dir and *k as in clear_at. */
static const sbx_surface *goes_on(const sbx_apt *apt, const sbx_surface *s, sbx_pt p, double hdg, const strip *r, int *dir, size_t *k)
{
    const sbx_surface *is = NULL;
    double best = 0.0, w, w1;
    size_t i, m;
    int d;
    (void)strip_at(r, p, &w);
    for (i = 0; i < apt->ns; i++) {
        const sbx_surface *o = &apt->s[i];
        if (o == s || o->kind != SBX_TAXIWAY || off_surface(o, p) > 30.0)
            continue;
        for (d = -1; d <= 1; d += 2)
            for (m = 0; m + 1u < o->npt; m++) {
                sbx_pt a = o->pt[d > 0 ? m : o->npt - 1u - m], b = o->pt[d > 0 ? m + 1u : o->npt - 2u - m];
                double turn = fabs(sbx_angle(hdg, sbx_bearing(a, b)));
                if (beside(p, a, b) > 30.0 || sbx_dist_ft(p, b) < 30.0 || turn > 150.0)
                    continue;
                (void)strip_at(r, b, &w1);
                turn = 200.0 - turn + (fabs(w1) >= fabs(w) - 20.0 ? 100.0 : 0.0);
                if (turn > best) {
                    best = turn;
                    is = o;
                    *dir = d;
                    *k = m;
                }
            }
    }
    return is;
}

/* Along a taxiway from its k-th point (dir -1: counted from the other end), leaving the runway: where the whole aircraft is clear of
 * it, behind the holding point if there is one; or, when it has room there, in front of the next taxiway. The simulation has it stop
 * there. No farther than `most` feet. Returns how far that is. */
static double clear_at(const sbx_apt *apt, const sbx_surface *s, int dir, size_t k, const strip *r, double length_ft, double most, sbr_who *to)
{
    double line = CLEAR_FT, stop = 1e9, w, u, len, half = length_ft / 2.0, gone = 0.0;
    int hops;
    size_t i;
    for (i = 0; i < apt->ns; i++)
        if (apt->s[i].kind == SBX_HOLD && apt->s[i].npt > 0 && off_surface(s, apt->s[i].pt[0]) < 30.0) {
            u = strip_at(r, apt->s[i].pt[0], &w);
            if (fabs(w) > r->half && fabs(w) < 600.0 && fabs(u - strip_at(r, to->ac.from, &len)) < 2000.0)
                line = fabs(w);
        }
    (void)strip_at(r, s->pt[dir > 0 ? s->npt - 1u : 0], &w);
    if (fabs(w) - 45.0 - length_ft >= r->half + 10.0)
        stop = fabs(w) - 45.0;
    for (hops = 0; s != NULL && hops < 4; hops++) {
        to->ac.on = s->name;
        for (; k + 1u < s->npt; k++) {
            sbx_pt a = s->pt[dir > 0 ? k : s->npt - 1u - k], b = s->pt[dir > 0 ? k + 1u : s->npt - 2u - k];
            double h = sbx_bearing(a, b) * 0.017453292519943, x, nose;
            len = sbx_dist_ft(a, b);
            x = hops > 0 || sbx_dist_ft(a, to->ac.from) > len ? 0.0 : sbx_dist_ft(a, to->ac.from);
            for (u = x; u < len; u += STEP_FT, gone += STEP_FT) {
                to->ac.from = between_pt(a, b, u / len);
                to->ac.hdg_true = sbx_bearing(a, b);
                (void)strip_at(r, to->ac.from, &w);
                x = half * (sin(h) * r->y - cos(h) * r->x); /* so much farther from it is the nose */
                nose = fabs(w + x);
                if (fabs(w - x) >= line || nose >= stop || gone >= most)
                    return gone;
            }
            to->ac.from = b;
        }
        s = goes_on(apt, s, to->ac.from, to->ac.hdg_true, r, &dir, &k);
        stop = 1e9;
    }
    return gone;
}

/* A way off a runway, in the direction in which it lands. */
typedef struct {
    size_t surface, k;       /* a taxiway, and in which piece of it (dir: counted from which end) it is beside the runway, */
    int dir, side;           /* to the left (-1) or right */
    sbx_pt beside;
    double at, turn;         /* so far along the runway it leaves it, and turns by so many degrees, */
    double lead, v;          /* begins to turn so far before that, and is no faster there. As find_exits of sweatbox/net.c has it */
} leaves;

static void add_leaves(const strip *r, sbx_pt meet, sbx_pt m, leaves *e, leaves *out, size_t *n)
{
    double c, radius;
    e->beside = m;
    e->turn = fabs(sbx_angle(r->course, sbx_bearing(meet, m)));
    c = 1.0 / cos(fmin(e->turn, 175.0) * 0.5 * 0.017453292519943) - 1.0;
    radius = c < 0.04 ? 1500.0 : 60.0 / c;
    e->lead = fmin(radius * tan(fmin(e->turn, 175.0) * 0.5 * 0.017453292519943), 700.0);
    e->v = fmax(14.0, sqrt(radius * 4.5));
    if (*n < LEAVES_MAX)
        out[(*n)++] = *e;
}

/* All ways off a runway: where a taxiway comes from it and is beside it. */
static size_t find_leaves(const sbx_apt *apt, const sbx_surface *rw, const strip *r, leaves *out)
{
    double near_ft = fmax(rw->width_ft, 100.0) / 2.0, u, w;
    size_t i, n = 0;
    for (i = 0; i < apt->ns; i++) {
        const sbx_surface *s = &apt->s[i];
        leaves e;
        if (s->kind != SBX_TAXIWAY || !sct_meets(apt, i, rw->name))
            continue;
        memset(&e, 0, sizeof e);
        e.surface = i;
        for (e.dir = -1; e.dir <= 1; e.dir += 2) {
            double least = NEVER;
            sbx_pt meet = s->pt[0];
            for (e.k = 0; e.k + 1u < s->npt; e.k++) {
                sbx_pt p = s->pt[e.dir > 0 ? e.k : s->npt - 1u - e.k], q = s->pt[e.dir > 0 ? e.k + 1u : s->npt - 2u - e.k];
                double len = sbx_dist_ft(p, q);
                for (u = 0.0; u <= len; u += STEP_FT) {
                    sbx_pt m = between_pt(p, q, len > 0.0 ? u / len : 0.0);
                    double at = strip_at(r, m, &w);
                    if (fabs(w) < r->half + RUNWAY_NEAR_FT) {
                        if (fabs(w) < least) {
                            least = fabs(w);
                            e.at = at;
                            meet = m;
                        }
                        continue;
                    }
                    e.side = w < 0.0 ? -1 : 1;
                    if (least <= near_ft) /* it has come from the runway */
                        add_leaves(r, meet, m, &e, out, &n);
                    least = NEVER;
                }
            }
        }
    }
    return n;
}

/* Can it take that one, when it is so far along the runway, and so fast? spare: feet that it keeps in hand. */
static int can_leave(const leaves *e, double u, double v, double brake, double spare)
{
    return e->turn <= 150.0 && e->at - e->lead >= u + spare + fmax(0.0, v * v - e->v * e->v) / (2.0 * brake);
}

/* The taxiway that it was told to take, on that side if it was told one. NULL: it cannot. As told_exit of sweatbox/ground.c. */
static const leaves *leaves_told(const sbx_apt *apt, const leaves *e, size_t n, const v2_sbx_aircraft *a, const sbx_type *t, double u, double v)
{
    const leaves *best = NULL;
    size_t i;
    for (i = 0; i < n; i++)
        if (text_cmp(apt->s[e[i].surface].name, a->exit) == 0 && (a->exit_side == 0 || e[i].side == a->exit_side) &&
            can_leave(&e[i], u, v, fmin(1.1 * t->brake * KT_FT, 8.0), 0.0) && (best == NULL || e[i].at < best->at))
            best = &e[i];
    return best;
}

/* The speed STEP_FT farther on, when it brakes so hard. */
static double slowed(double v, double brake) { return sqrt(fmax(0.0, v * v - 2.0 * brake * STEP_FT)); }

/* The one that it takes when it was told none: it brakes to 45 knots and rolls on until there is one that it can take. When there is
 * none, it turns round at the end. side: where it looks first, 0: anywhere. As landing_step, choose_exit and back_track of
 * sweatbox/ground.c. NULL: there are none at all. */
static const leaves *leaves_alone(const leaves *e, size_t n, const sbx_type *t, int side, double len, double u, double v)
{
    double end = len - 60.0 - t->length_ft / 2.0, slows = t->brake * KT_FT, sharp = 1000.0 + 30.0 * t->length_ft, to, stop, cost = NEVER;
    const leaves *best = NULL;
    size_t i;
    for (; best == NULL && u < end; u += STEP_FT) {
        for (i = 0; i < n; i++) {
            double c = e[i].at + (e[i].turn > 115.0 ? sharp : 0.0) + (side != 0 && e[i].side != side ? 1e6 : 0.0);
            if (can_leave(&e[i], u, v, fmin(0.8 * slows, 5.0), v * 0.6 + ROOM_FT) && c < cost - 1.0) {
                best = &e[i];
                cost = c;
            }
        }
        to = v > ROLLS_FT ? fmax(ROLLS_FT, slowed(v, 0.8 * slows)) : v;
        stop = sqrt(1.2 * slows * fmax(1.0, end - u)); /* so fast, it still stops at the end */
        v = stop < to ? fmax(stop, slowed(v, fmin(1.3 * slows, 12.0))) : to;
    }
    if (best != NULL)
        return best;
    end -= 4.0 * (10.0 + 0.38 * t->length_ft); /* it has room to turn round for this one; the last of those, or the first of the others */
    for (i = 0; i < n; i++)
        if (e[i].turn >= 30.0 && (best == NULL || (e[i].at < end ? best->at >= end || e[i].at > best->at : e[i].at < best->at)))
            best = &e[i];
    return best;
}

/* The way begins on this way off: where the aircraft goes on along its route. */
static void begins_at(const sbx_apt *apt, const strip *r, const leaves *e, sbr_who *w)
{
    const sbx_surface *s = &apt->s[e->surface];
    const sbx_type *t = sbx_type_like(w->ac.type, 'J', 'L');
    double all;
    w->ac.gs_kt = t->taxi_kt;
    w->ac.landing = 1;
    w->ac.from = e->beside;
    all = clear_at(apt, s, e->dir, e->k, r, t->length_ft, NEVER, w);
    w->ac.from = e->beside;
    (void)clear_at(apt, s, e->dir, e->k, r, t->length_ft, fmax(0.0, all - goes_on_ft(w)), w);
}

/* Is the first taxiway of the line another way off that runway than the one that it takes? */
static int other_exit(const sbx_apt *apt, const char *line, const char *runway, const char *exit)
{
    const char *p = line + strcspn(line, " ");
    char name[SBX_NAME_MAX + 1] = "";
    size_t n, i;
    p += strspn(p, " ");
    n = strcspn(p, " ");
    if (n == 0 || n >= sizeof name || p[n] == '\0') /* or it is being written still */
        return 0;
    memcpy(name, p, n);
    if (text_cmp(name, exit) == 0)
        return 0;
    for (i = 0; i < apt->ns; i++)
        if (apt->s[i].kind == SBX_TAXIWAY && text_cmp(apt->s[i].name, name) == 0 && sct_meets(apt, i, runway))
            return 1;
    return 0;
}

static sbx_pt along(const strip *r, double u) { return between_pt(r->from, r->to, fmax(0.0, fmin(u, r->len - 200.0)) / r->len); }

/* It lands on this runway, or rolls along it. line: the command as it is so far. */
static void on_runway(const sbx_apt *apt, const char *wind, const sbx_surface *rw, const v2_sbx_aircraft *a, const char *line, sbr_who *w)
{
    int far_end = text_cmp(rw->name2, a->runway) == 0 && text_cmp(rw->name, a->runway) != 0, side = a->exit_side;
    const sbx_type *t = sbx_type_like(w->ac.type, 'J', 'L');
    const leaves *told, *alone;
    leaves e[LEAVES_MAX];
    const double final_kt = over_runway(apt, wind, rw, far_end, t->final_kt);
    double v = w->ac.gs_kt * KT_FT, u, beside_ft;
    size_t n;
    strip r = strip_of(rw, far_end);
    if (r.len < 1.0)
        return;
    u = a->on_ground ? strip_at(&r, w->ac.from, &beside_ft) : lands_at(rw, far_end, t, final_kt, &v);
    w->ac.from = along(&r, u);
    w->ac.hdg_true = r.course;
    w->ac.gs_kt = v / KT_FT;
    w->ac.on = rw->name;
    w->ac.landing = 1;
    w->ac.parked = 0;
    if (!a->on_ground || a->exit_side != 0)
        w->latest = w->ac;
    if (!a->on_ground) {
        w->latest.gs_kt = 0.94 * final_kt;
        w->latest.from = along(&r, aims_at(rw, far_end, t) + LANDS_S * w->latest.gs_kt * KT_FT);
    }
    if (side == 0 && rw->turnoff != SBX_TURNOFF_NONE)
        side = (rw->turnoff == SBX_TURNOFF_LEFT) != far_end ? -1 : 1;
    n = find_leaves(apt, rw, &r, e);
    alone = leaves_alone(e, n, t, side, r.len, u, v);
    told = a->exit[0] != '\0' ? leaves_told(apt, e, n, a, t, u, v) : a->exit_side != 0 ? alone : NULL;
    if (told != NULL && !other_exit(apt, line, rw->name, apt->s[told->surface].name)) {
        begins_at(apt, &r, told, w);
        w->told = 1;
        copy(w->exit, sizeof w->exit, apt->s[told->surface].name);
        return;
    }
    if (alone != NULL) { /* too fast for its route it leaves the runway as if it had none */
        sbr_who off = *w;
        begins_at(apt, &r, alone, &off);
        w->then = off.ac;
    }
    /* The planner looks for ways off from where it is slow enough to turn off (sweatbox/route.c): so far ahead the way is drawn from. */
    w->ahead = along(&r, u + fmax(0.0, (v * v - SLOW_FT * SLOW_FT) / (2.0 * SLOWS_FT)) + ROOM_FT);
    w->rolls = 1;
}

/* As ground_exit of sweatbox/ground.c: what is accepted there is made. */
size_t sct_exits(const sbx_apt *apt, const char *wind, const v2_sbx_aircraft *a, sct_exit *out, size_t cap)
{
    const sbx_type *t = sbx_type_like(a->type, 'J', 'L');
    const int i = sbx_apt_find(apt, SBX_RUNWAY, a->runway, NULL);
    leaves e[LEAVES_MAX];
    size_t n, k, m, all = 0;
    double u, v, off_ft;
    int far_end;
    strip r;
    if (i < 0 || a->runway[0] == '\0')
        return 0;
    far_end = text_cmp(apt->s[i].name2, a->runway) == 0 && text_cmp(apt->s[i].name, a->runway) != 0;
    r = strip_of(&apt->s[i], far_end);
    if (r.len < 1.0)
        return 0;
    if (a->on_ground) {
        sbx_pt p;
        p.lat = a->lat_e7 * 1e-7;
        p.lon = a->lon_e7 * 1e-7;
        v = a->gs_kt * KT_FT;
        u = strip_at(&r, p, &off_ft);
    } else {
        v = over_runway(apt, wind, &apt->s[i], far_end, 0.95 * t->final_kt) * KT_FT;
        u = aims_at(&apt->s[i], far_end, t) + 3.8 * over_runway(apt, wind, &apt->s[i], far_end, t->final_kt) * KT_FT;
    }
    u += 0.2 * v;
    n = find_leaves(apt, &apt->s[i], &r, e);
    for (k = 0; k < n; k++) {
        if (!can_leave(&e[k], u, v, fmin(1.1 * t->brake * KT_FT, 8.0), 60.0)) /* find_leaves is not as exact as the simulation */
            continue;
        for (m = 0; m < all && (out[m].surface != e[k].surface || out[m].side != e[k].side); m++) {}
        if (m < all || all == cap)
            continue;
        out[all].surface = e[k].surface;
        out[all].side = e[k].side;
        out[all].both = 0;
        out[all++].at = e[k].beside;
    }
    for (k = 0; k < all; k++)
        for (m = 0; m < all; m++)
            out[k].both |= out[m].side != out[k].side && text_cmp(apt->s[out[m].surface].name, apt->s[out[k].surface].name) == 0;
    return all;
}

/* It is on its way off this runway, and a route begins on that way: where it goes on without a stop (goes_on_ft), or, when it has a route
 * from there already, just beside the runway. Where is that, and which taxiway does it take there? 1, or 0: it is past that. */
static int off_runway(const sbx_apt *apt, const sbx_surface *rw, const v2_sbx_aircraft *a, const v2_sbx_route *r, sbr_who *w)
{
    double clear = rw->width_ft / 2.0 + RUNWAY_NEAR_FT, all = 0.0, off = 0.0, s = 0.0, len = 0.0;
    size_t end = r->npoint - 1u, i;
    const sbx_surface *exit = NULL, *on;
    sbx_pt p, q;
    for (i = 0; i < r->nhold; i++)
        if (r->hold[i].name[0] == '\0' && r->hold[i].at > 0 && r->hold[i].at < r->npoint) {
            end = r->hold[i].at;
            w->say_exit = 1;
        }
    for (i = 1; i <= end; i++, all += len) {
        double u;
        p = route_pt(&r->point[i - 1u]);
        q = route_pt(&r->point[i]);
        len = sbx_dist_ft(p, q);
        for (u = 0.0; exit == NULL && u <= len; u += STEP_FT) {
            sbx_pt m = between_pt(p, q, len > 0.0 ? u / len : 0.0);
            off = all + u;
            if (off_surface(rw, m) > clear)
                exit = surface_near(apt, m, rw->name);
        }
    }
    if (!w->say_exit || exit == NULL)
        off = fmax(exit != NULL ? off : 0.0, all - goes_on_ft(w));
    if ((double)a->way_ft >= off)
        return 0;
    for (i = 1; i < end && s + (len = sbx_dist_ft(route_pt(&r->point[i - 1u]), route_pt(&r->point[i]))) <= off; i++)
        s += len;
    p = route_pt(&r->point[i - 1u]);
    q = route_pt(&r->point[i]);
    len = sbx_dist_ft(p, q);
    w->ac.from = between_pt(p, q, len > 0.0 ? fmin(1.0, (off - s) / len) : 0.0);
    w->ac.hdg_true = len > 0.1 ? sbx_bearing(p, q) : w->ac.hdg_true;
    w->ac.gs_kt = sbx_type_like(w->ac.type, 'J', 'L')->taxi_kt;
    w->ac.landing = 1;
    on = exit != NULL && off_surface(exit, w->ac.from) < 10.0 ? exit : surface_near(apt, w->ac.from, "");
    w->ac.on = on != NULL ? on->name : "";
    if (exit != NULL)
        copy(w->exit, sizeof w->exit, exit->name);
    else
        w->say_exit = 0;
    return 1;
}

int sct_in_use(const char *runways, const char *end)
{
    size_t n;
    for (; runways != NULL && end[0] != '\0' && *runways != '\0'; runways += n + (runways[n] == ' ')) {
        n = strcspn(runways, " ");
        if (strlen(end) == n && memcmp(runways, end, n) == 0)
            return 1;
    }
    return 0;
}

const char *sct_end_in_use(const char *runways, const sbx_surface *rw)
{
    return sct_in_use(runways, rw->name) ? rw->name : sct_in_use(runways, rw->name2) ? rw->name2 : NULL;
}

int sct_runway_at(const sbx_apt *apt, sbx_pt at)
{
    size_t i;
    for (i = 0; i < apt->ns; i++) {
        const sbx_surface *s = &apt->s[i];
        if (s->kind == SBX_RUNWAY && s->npt > 1u) {
            const strip r = strip_of(s, 0);
            double w, u = strip_at(&r, at, &w);
            if (u >= 0.0 && u <= r.len && fabs(w) <= (r.half > 0.0 ? r.half : 75.0))
                return (int)i;
        }
    }
    return -1;
}

#define OTHER_END 0.15          /* so much of the runway belongs to the end that is not in use */

int sct_end_meant(const char *runways, const sbx_surface *rw, sbx_pt at)
{
    const char *use = sct_end_in_use(runways, rw);
    double a = sbx_dist_ft(rw->pt[0], at), b = sbx_dist_ft(rw->pt[rw->npt - 1u], at), len = sbx_dist_ft(rw->pt[0], rw->pt[rw->npt - 1u]);
    if (use == NULL)
        return a > b;
    return use == rw->name ? b < OTHER_END * len : a >= OTHER_END * len;
}

void sct_who_taxies(const sbx_apt *apt, const char *wind, const char *runways, const v2_sbx_aircraft *a, const v2_sbx_route *r, int push, const char *line, sbr_who *w)
{
    const sbx_surface *rw = NULL;
    int landed = a->st == SBX_ST_LANDING || a->st == SBX_ST_CLEARING;
    size_t i;
    memset(w, 0, sizeof *w);
    w->ac.from.lat = a->lat_e7 * 1e-7;
    w->ac.from.lon = a->lon_e7 * 1e-7;
    w->ac.hdg_true = a->motion ? (double)a->hdg16 * 360.0 / 65536.0 : (double)a->hdg - apt->magvar;
    w->ac.gs_kt = push ? 0.0 : (double)a->gs_kt;
    w->ac.type = sbx_type_like(a->type, (char)a->engine, (char)a->weight)->icao;
    w->ac.on = a->st == SBX_ST_PARKED ? "" : a->on;
    w->ac.parked = a->st == SBX_ST_PARKED;
    w->ac.active = runways;
    w->push = push;
    for (i = 0; i < apt->ns && w->ac.parked; i++) { /* on the stand, to the last inch: so its way is planned here as the server does it */
        const sbx_surface *s = &apt->s[i];
        if (s->kind == SBX_PARKING && s->npt > 0 && s->have_heading && has_name(s, a->on) && sbx_dist_ft(s->pt[0], w->ac.from) < 1.0 &&
            fabs(sbx_angle(s->heading, w->ac.hdg_true)) < (a->motion ? 0.01 : 1.0)) {
            w->ac.from = s->pt[0];
            w->ac.hdg_true = s->heading;
            break;
        }
    }
    if (push)
        return;
    r = r != NULL && r->npoint >= 2u && r->way == a->way ? r : NULL;
    if (r != NULL && a->st == SBX_ST_TAXI && (r->push || (r->back > 0 && r->back + 1u == r->npoint))) { /* an older server does not say push */
        sbx_pt p = route_pt(&r->point[r->npoint - 2u]), q = route_pt(&r->point[r->npoint - 1u]);
        const sbx_surface *on = surface_near(apt, q, "");
        w->ac.from = q;
        w->ac.hdg_true = r->back + 1u < r->npoint ? sbx_bearing(p, q) : sbx_bearing(q, p); /* pulled forward at the end, or not */
        w->ac.gs_kt = 0.0;
        w->ac.on = on != NULL ? on->name : "";
        return;
    }
    for (i = 0; i < apt->ns && rw == NULL && (landed || a->st == SBX_ST_FINAL); i++)
        rw = apt->s[i].kind == SBX_RUNWAY && apt->s[i].npt > 1u && has_name(&apt->s[i], a->runway[0] ? a->runway : a->on) ? &apt->s[i]
                                                                                                                         : NULL;
    if (rw == NULL)
        return;
    copy(w->runway, sizeof w->runway, rw->name);
    if (landed && r != NULL) {
        sbr_who here = *w;
        if (off_runway(apt, rw, a, r, w) && !other_exit(apt, line, rw->name, w->exit))
            return;
        *w = here;
    }
    if (a->st == SBX_ST_CLEARING)
        return;
    on_runway(apt, wind, rw, a, line, w);
}

/* ---- a command line ------------------------------------------------------------------------ */

static int blank(char c) { return c == ' ' || c == '\t'; }

/* Does the word (n bytes) begin z, in any case? */
static int begins(const char *z, const char *word, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (z[i] == '\0' || low(z[i]) != low(word[i]))
            return 0;
    return 1;
}

static int same(const char *z, const char *word, size_t n) { return begins(z, word, n) && z[n] == '\0'; }

static void offer(sct_hint *h, const char *text, const char *tail, const char *note)
{
    gm_str s;
    size_t i;
    for (i = 0; i < h->n; i++) { /* two parts of a taxiway are one name */
        size_t n = strlen(text);
        if (begins(h->v[i].text, text, n) && strcmp(h->v[i].text + n, tail) == 0)
            return;
    }
    if (h->n == SCT_OFFERS) {
        h->more++;
        return;
    }
    gm_str_init(&s, h->v[h->n].text, sizeof h->v[0].text);
    gm_str_puts(&s, text);
    gm_str_puts(&s, tail);
    copy(h->v[h->n++].note, sizeof h->v[0].note, note);
}

static void offer_command(sct_hint *h, const sbx_cmd *c, const char *alias, const char *tail)
{
    char note[sizeof h->v[0].note], name[32];
    gm_str s;
    gm_str_init(&s, note, sizeof note);
    if (alias != NULL) {
        gm_str_fmt(&s, T(gui_sweatbox_offer_alias), c->name);
        gm_str_putc(&s, ' ');
    } else if (c->params[0]) {
        gm_str_puts(&s, strlen(c->params) < 40u ? c->params : "...");
        gm_str_puts(&s, "  ");
    }
    gm_str_puts(&s, sbx_cmd_what(c, text_lang_now));
    if (alias != NULL) {
        gm_str_init(&s, name, sizeof name);
        gm_str_putn(&s, alias, strcspn(alias, " "));
    }
    offer(h, alias != NULL ? name : c->name, c->params[0] ? tail : "", note);
}

static void offer_commands(sct_hint *h, const char *word, size_t n, const char *tail)
{
    size_t i;
    int pass;
    for (pass = 0; pass < 3; pass++) /* what was typed exactly, those that begin with it, other names for one */
        for (i = 0; i < sbx_cmd_count(); i++) {
            const sbx_cmd *c = sbx_cmd_at(i);
            const char *a;
            if ((c->flags & SBX_C_HIDDEN) || (n == 0 && c->group == SBX_G_DEBUG))
                continue;
            if (pass < 2 && begins(c->name, word, n) && (c->name[n] == '\0') == (pass == 0))
                offer_command(h, c, NULL, tail);
            for (a = c->aliases; pass == 2 && n > 0 && *a != '\0'; a += strcspn(a, " "), a += *a == ' ')
                if (begins(a, word, n) && !begins(c->name, word, n))
                    offer_command(h, c, a, tail);
        }
}

/* Is that word this command, by any of its names? */
static int is_command(const char *word, size_t n, const char *name)
{
    const sbx_cmd *c = sbx_cmd_find(word, n);
    return c != NULL && strcmp(c->name, name) == 0;
}

/* "giveway EIN123 taxi b": what can come behind the callsign. */
static const char *const WAY[] = {"taxi", "push"};

static void offer_way(sct_hint *h, const char *word, size_t n)
{
    size_t i;
    for (i = 0; i < sizeof WAY / sizeof WAY[0]; i++)
        if (begins(WAY[i], word, n))
            offer_command(h, sbx_cmd_find(WAY[i], strlen(WAY[i])), NULL, " ");
}

void sct_names_other(const char *line, sct_other *o)
{
    const char *p = line + strspn(line, " "), *w = p;
    size_t n = strcspn(p, " "), i;
    int what;
    memset(o, 0, sizeof *o);
    if (n == 0 || strchr(line, ';') != NULL)
        return;
    what = is_command(p, n, "giveway") ? SCT_GIVES_WAY : is_command(p, n, "follow") ? SCT_FOLLOWS : is_command(p, n, "visual") ? SCT_BEHIND : SCT_NO_OTHER;
    if (what == SCT_NO_OTHER)
        return;
    for (i = 0; what == SCT_BEHIND && !(n == 6u && begins("behind", w, n)); i++) { /* it is the word before, or the runway is */
        w += n;
        w += strspn(w, " ");
        n = strcspn(w, " ");
        if (n == 0 || i == 3u)
            return;
    }
    w += n;
    w += strspn(w, " ");
    n = strcspn(w, " ");
    p = w + n;
    p += strspn(p, " ");
    for (i = 0; what != SCT_BEHIND && i < sizeof WAY / sizeof WAY[0]; i++) {
        size_t k = strlen(WAY[i]);
        if (strncmp(p, WAY[i], k) == 0 && (p[k] == ' ' || p[k] == '\0'))
            o->way = (size_t)(p - line);
    }
    if (*p != '\0' && o->way == 0)
        return; /* something else is being written there */
    o->what = what;
    o->at = (size_t)(w - line);
    o->n = n > 0 && w[n - 1u] == ',' ? n - 1u : n;
}

size_t sct_way_at(const char *line)
{
    sct_other o;
    sct_names_other(line, &o);
    return o.way;
}

const v2_sbx_aircraft *sct_other_of(const sbxc_view *v, const char *line, const sct_other *o)
{
    const v2_sbx_aircraft *is = NULL;
    size_t i, at;
    int how, several = 0;
    for (how = 0; how < 3 && is == NULL && o->n > 0; how++) /* all of it; its end; anything in it */
        for (i = 0; i < v->nac && (how == 0 || (o->n >= 2u && o->what != SCT_BEHIND)); i++) {
            const char *cs = v->ac[i].callsign;
            const size_t len = strlen(cs);
            if (len < o->n || (how == 0 && len != o->n))
                continue;
            for (at = how < 2 ? len - o->n : 0; at + o->n <= len && !begins(cs + at, line + o->at, o->n); at++) {}
            if (at + o->n > len)
                continue;
            several += is != NULL;
            is = &v->ac[i];
        }
    return several ? NULL : is;
}

/* but: not this one, or NULL. */
static void offer_callsigns(sct_hint *h, const sct_names *x, const char *word, size_t n, const char *tail, const char *but)
{
    size_t i;
    for (i = 0; x->v != NULL && i < x->v->nac; i++)
        if (begins(x->v->ac[i].callsign, word, n) && (but == NULL || text_cmp(x->v->ac[i].callsign, but) != 0))
            offer(h, x->v->ac[i].callsign, tail, x->v->ac[i].status);
}

static int stand_taken(const sct_names *x, const char *name)
{
    size_t i;
    for (i = 0; x->v != NULL && i < x->v->nac; i++)
        if (x->v->ac[i].on_ground && text_cmp(x->v->ac[i].on, name) == 0 &&
            (x->apt == NULL || x->v->ac[i].at[0] == '\0' || strcmp(x->v->ac[i].at, x->apt->icao) == 0)) /* another airport has such a one, too */
            return 1;
    return 0;
}

static void lower(const char *z, char *out, size_t cap)
{
    size_t i;
    for (i = 0; z[i] != '\0' && i + 1u < cap; i++)
        out[i] = low(z[i]);
    out[i] = '\0';
}

/* Names of the airport's surfaces of these kinds (bits by sbx_kind) that begin with the word. meets: only those that meet
 * this runway, "" any; NULL all. */
static void offer_those(sct_hint *h, const sct_names *x, unsigned kinds, const char *word, size_t n, const char *meets)
{
    size_t i;
    int e, k;
    static const int order[] = {SBX_TAXIWAY, SBX_RUNWAY, SBX_HOLD, SBX_PARKING};
    for (k = 0; k < 4 && x->apt != NULL; k++)
        for (i = 0; i < x->apt->ns; i++) {
            const sbx_surface *s = &x->apt->s[i];
            char z[SBX_NAME_MAX + 2];
            if ((int)s->kind != order[k] || !(kinds & (1u << s->kind)) || (meets != NULL && !sct_meets(x->apt, i, meets)))
                continue;
            for (e = 0; e < (s->kind == SBX_RUNWAY ? 2 : 1); e++) {
                if (s->kind == SBX_PARKING) {
                    z[0] = '@';
                    lower(s->name, z + 1, sizeof z - 1u);
                } else
                    lower(e ? s->name2 : s->name, z, sizeof z);
                if (z[0] != '\0' && begins(z, word, n))
                    offer(h, z, " ",
                          s->kind == SBX_RUNWAY ? T(gui_sweatbox_offer_runway) : s->kind == SBX_TAXIWAY ? T(gui_sweatbox_offer_taxiway)
                          : s->kind == SBX_HOLD ? T(gui_sweatbox_offer_hold) : stand_taken(x, s->name) ? T(gui_sweatbox_offer_stand_taken)
                          : T(gui_sweatbox_offer_stand_free));
            }
        }
}

static void offer_surfaces(sct_hint *h, const sct_names *x, unsigned kinds, const char *word, size_t n)
{
    offer_those(h, x, kinds, word, n, NULL);
}

/* The taxiways off the runway that the aircraft of the line lands on. */
static void offer_exits(sct_hint *h, const sct_names *x, const char *word, size_t n)
{
    const char *rw = "";
    size_t i;
    for (i = 0; x->v != NULL && x->mine != NULL && i < x->v->nac; i++)
        if (text_cmp(x->v->ac[i].callsign, x->mine) == 0)
            rw = x->v->ac[i].runway;
    offer_those(h, x, 1u << SBX_TAXIWAY, word, n, rw);
}

static void offer_files(sct_hint *h, const sct_names *x, int kind, const char *word, size_t n)
{
    size_t i;
    for (i = 0; x->v != NULL && i < x->v->nfiles; i++)
        if (x->v->files[i].kind == kind && begins(x->v->files[i].name, word, n))
            offer(h, x->v->files[i].name, "", x->v->files[i].icao);
}

/* ---- names of the navigation data, near the airport first ---- */

static sbx_pt middle(const sct_names *x)
{
    sbx_nav_about about;
    sbx_pt p = {0.0, 0.0};
    uint32_t i;
    if (x->apt != NULL && sbx_apt_centre(x->apt, &p) == 0)
        return p;
    sbx_nav_get_about(x->nav, &about); /* that of the whole world is about none */
    i = sbx_nav_find(x->nav, about.icao, p, NULL, 1u << SBX_NV_AIRPORT);
    return i != SBX_NAV_NONE ? sbx_nav_point(x->nav, i)->pos : p;
}

static void offer_fixes(sct_hint *h, const sct_names *x, const char *word, size_t n)
{
    char z[16], name[16], note[80];
    uint32_t at[SCT_OFFERS + 1];
    sbx_pt here;
    size_t i, k;
    unsigned aids = 1u << SBX_NV_VOR | 1u << SBX_NV_DME | 1u << SBX_NV_NDB;
    for (i = 0; x->fms != NULL && i < x->fms->nleg; i++) { /* what it flies to is the likeliest */
        const v2_sbx_leg *l = &x->fms->leg[i];
        if ((l->flags & (V2_SBX_L_DONE | V2_SBX_L_MAP)) != 0 || l->name[0] == '(' || !begins(l->name, word, n))
            continue;
        lower(l->name, name, sizeof name);
        offer(h, name, " ", T(gui_sweatbox_offer_plan_fix));
    }
    if (x->nav == NULL || n >= sizeof z)
        return;
    memcpy(z, word, n);
    z[n] = '\0';
    here = middle(x);
    k = sbx_nav_complete(x->nav, z, here, x->apt != NULL ? x->apt->icao : "", n == 0 ? aids : aids | 1u << SBX_NV_FIX, at, SCT_OFFERS + 1);
    for (i = 0; i < k; i++) {
        const sbx_nav_pt *p = sbx_nav_point(x->nav, at[i]);
        (void)text_snprintf(note, sizeof note,
                            p->kind == SBX_NV_FIX ? T(gui_sweatbox_offer_fix)
                            : p->kind == SBX_NV_NDB ? T(gui_sweatbox_offer_ndb)
                            : p->kind == SBX_NV_VOR ? T(gui_sweatbox_offer_vor) : T(gui_sweatbox_offer_dme),
                            sbx_dist_nm(here, p->pos));
        lower(p->id, name, sizeof name);
        offer(h, name, " ", note);
    }
}

static void offer_airways(sct_hint *h, const sct_names *x, const char *word, size_t n)
{
    char z[16];
    size_t i;
    for (i = 0; x->nav != NULL && n > 0 && i < sbx_nav_airways(x->nav); i++)
        if (begins(sbx_nav_airway_at(x->nav, i)->id, word, n)) {
            lower(sbx_nav_airway_at(x->nav, i)->id, z, sizeof z);
            offer(h, z, " ", T(gui_sweatbox_offer_airway));
        }
}

/* Departures, arrivals or approaches of the airport. With the whole name written, its transitions too. */
static void offer_procedures(sct_hint *h, const sct_names *x, int kind, const char *word, size_t n)
{
    const sbx_nav_route *r;
    sbx_nav_about about;
    size_t i, k;
    if (x->nav == NULL)
        return;
    sbx_nav_get_about(x->nav, &about);
    k = sbx_nav_routes(x->nav, x->apt != NULL && x->apt->icao[0] != '\0' ? x->apt->icao : about.icao, &r);
    for (i = 0; i < k; i++) {
        char name[24], z[32];
        size_t j, m = 0, id = strlen(r[i].id);
        if (r[i].kind != kind)
            continue;
        if (kind == SBX_NP_APPROACH) {
            sbx_app_words(name, sizeof name, r[i].type, r[i].id, r[i].rwy);
            for (j = 0; name[j] != '\0'; j++) /* "ILS 28L": ils28l */
                if (name[j] != ' ')
                    z[m++] = low(name[j]);
            z[m] = '\0';
            if (begins(z, word, n) || begins(r[i].id, word, n))
                offer(h, z, " ", T(gui_sweatbox_offer_approach));
            continue;
        }
        lower(r[i].id, z, sizeof z);
        if (begins(z, word, n))
            offer(h, z, " ", kind == SBX_NP_SID ? T(gui_sweatbox_offer_sid) : T(gui_sweatbox_offer_star));
        if (n >= id && begins(word, z, id) && r[i].part == SBX_NR_ENROUTE && r[i].trans[0] != '\0') {
            z[id] = '.';
            lower(r[i].trans, z + id + 1u, sizeof z - id - 1u);
            if (begins(z, word, n))
                offer(h, z, " ", T(gui_sweatbox_offer_transition));
        }
    }
}

/* The parameters of a command as its table writes them: words, of which
 * brackets and bars say how they are used. The n'th of them. */
static int param(const char *p, size_t n, size_t *from, size_t *to)
{
    size_t i = 0;
    for (;; n--) {
        while (p[i] == ' ' || p[i] == '[' || p[i] == ']')
            i++;
        if (p[i] == '\0')
            return 0;
        *from = i;
        while (p[i] != '\0' && p[i] != ' ' && p[i] != ']')
            i++;
        *to = i;
        if (n == 0)
            return 1;
    }
}

/* Is it typed as it is (lower case)? "hs" of "PATH [hs POINTS]", but not a choice. */
static int literal(const char *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i] < 'a' || p[i] > 'z')
            return 0;
    return n > 0;
}

/* A value that goes on over several words. */
static int is_long(const char *p, size_t n)
{
    static const char *const W[] = {"PATH", "PLACE", "POINTS", "TEXT", "ROUTE", "NAME", "COMMAND"};
    size_t i;
    for (i = 0; i < sizeof W / sizeof W[0]; i++)
        if (strlen(W[i]) == n && memcmp(W[i], p, n) == 0)
            return 1;
    return 0;
}

static int part_is(const char *p, size_t n, const char *z) { return strlen(z) == n && memcmp(z, p, n) == 0; }

/* What comes behind the taxiways of a push back. */
static void offer_push_words(sct_hint *h, const char *word, size_t n)
{
    if (begins("facing", word, n))
        offer(h, "facing", " ", T(gui_sweatbox_offer_facing));
    if (begins("pull", word, n))
        offer(h, "pull", " forward ", T(gui_sweatbox_offer_pull));
}

/* The offers for one of the words of a parameter: `RUNWAY`, `on`, `@STAND`. */
static void offer_value(sct_hint *h, const sct_names *x, const sbx_cmd *c, const char *p, size_t pn, const char *word, size_t n,
                        const char *first, size_t nfirst)
{
    char z[24];
    if (literal(p, pn)) {
        gm_str s;
        gm_str_init(&s, z, sizeof z);
        gm_str_putn(&s, p, pn);
        if (begins(z, word, n))
            offer(h, z, " ", "");
    } else if (part_is(p, pn, "RUNWAY"))
        offer_surfaces(h, x, 1u << SBX_RUNWAY, word, n);
    else if (part_is(p, pn, "TAXIWAY") && strcmp(c->name, "exit") == 0)
        offer_exits(h, x, word, n);
    else if (part_is(p, pn, "TAXIWAY"))
        offer_surfaces(h, x, 1u << SBX_TAXIWAY, word, n);
    else if (part_is(p, pn, "HOLD"))
        offer_surfaces(h, x, 1u << SBX_HOLD, word, n);
    else if (part_is(p, pn, "@STAND")) {
        if (n > 0 && word[0] == '@')
            offer_surfaces(h, x, 1u << SBX_PARKING, word, n);
        else if (n == 0)
            offer(h, "@", "", T(gui_sweatbox_offer_stand));
    } else if (part_is(p, pn, "PATH") && strcmp(c->name, "push") == 0) { /* behind an empty word there are more taxiways than room */
        if (n == 0)
            offer_push_words(h, word, n);
        offer_surfaces(h, x, 1u << SBX_TAXIWAY, word, n);
        if (n > 0)
            offer_push_words(h, word, n);
    } else if (part_is(p, pn, "PLACE")) {
        if (begins("abeam", word, n))
            offer(h, "abeam", " ", "");
        offer_surfaces(h, x, n > 0 && word[0] == '@' ? 1u << SBX_PARKING : 1u << SBX_TAXIWAY, word, n);
    } else if (part_is(p, pn, "DIRECTION")) {
        static const char *const TO[] = {"north", "northeast", "east", "southeast", "south", "southwest", "west", "northwest"};
        size_t i;
        for (i = 0; i < sizeof TO / sizeof TO[0]; i++)
            if (begins(TO[i], word, n))
                offer(h, TO[i], " ", "");
    } else if (part_is(p, pn, "PATH")) {
        offer_surfaces(h, x, n > 0 && word[0] == '@' ? 1u << SBX_PARKING : 1u << SBX_TAXIWAY | 1u << SBX_RUNWAY, word, n);
    } else if (part_is(p, pn, "POINTS"))
        offer_surfaces(h, x, 1u << SBX_RUNWAY | 1u << SBX_TAXIWAY | 1u << SBX_HOLD, word, n);
    else if (part_is(p, pn, "NAME")) {
        int kind = same("airport", c->name, strlen(c->name)) ? V2_SBX_F_AIRPORT : same("scenario", c->name, strlen(c->name)) ? V2_SBX_F_SCENARIO
                   : same("resume", c->name, strlen(c->name)) ? V2_SBX_F_SAVED
                   : same("navdata", c->name, strlen(c->name)) ? V2_SBX_F_NAVDATA : 0;
        size_t i;
        if (same("rm", c->name, strlen(c->name)))
            kind = same("airport", first, nfirst) ? V2_SBX_F_AIRPORT : same("scenario", first, nfirst) ? V2_SBX_F_SCENARIO
                   : same("navdata", first, nfirst) ? V2_SBX_F_NAVDATA : V2_SBX_F_SAVED;
        if (kind != 0)
            offer_files(h, x, kind, word, n);
        for (i = 0; same("join", c->name, strlen(c->name)) && x->v != NULL && i < x->v->nsessions; i++)
            if (begins(x->v->sessions[i].name, word, n))
                offer(h, x->v->sessions[i].name, "", x->v->sessions[i].icao);
    } else if (part_is(p, pn, "FIX"))
        offer_fixes(h, x, word, n);
    else if (part_is(p, pn, "AIRWAY"))
        offer_airways(h, x, word, n);
    else if (part_is(p, pn, "SID"))
        offer_procedures(h, x, SBX_NP_SID, word, n);
    else if (part_is(p, pn, "STAR"))
        offer_procedures(h, x, SBX_NP_STAR, word, n);
    else if (part_is(p, pn, "APPROACH"))
        offer_procedures(h, x, SBX_NP_APPROACH, word, n);
    else if (part_is(p, pn, "ROUTE")) {
        if (n > 0) {
            offer_airways(h, x, word, n);
            offer_procedures(h, x, SBX_NP_SID, word, n);
            offer_procedures(h, x, SBX_NP_STAR, word, n);
        }
        offer_fixes(h, x, word, n);
    } else if (part_is(p, pn, "CALLSIGN") && !(c->flags & SBX_C_DESK) && strcmp(c->name, "rename") != 0)
        offer_callsigns(h, x, word, n, " ", x->mine); /* it does nothing behind itself */
    else if (part_is(p, pn, "COMMAND") && !(c->flags & SBX_C_DESK))
        offer_commands(h, word, n, " ");
    else if (part_is(p, pn, "COMMAND"))
        offer_commands(h, word, n, "");
}

/* `add` says where in four ways: a runway and miles, a stand, a bearing, miles
 * and an altitude, or an arrival or a fix. Which of its parameters word `at` is,
 * by the fourth. */
static size_t add_param(const char *const *w, size_t at)
{
    enum { MILES = 4, MILES_OUT, ALTITUDE, FIX_ALTITUDE, TYPE };
    if (at <= 3u)
        return at;
    if (w[3][0] == '@')
        return TYPE;
    if (w[3][0] == '-')
        return at == 4u ? MILES_OUT : at == 5u ? ALTITUDE : TYPE;
    if (low(w[3][0]) >= 'a' && low(w[3][0]) <= 'z')
        return at == 4u ? FIX_ALTITUDE : TYPE;
    return at == 4u ? MILES : TYPE;
}

/* Behind the "rte" of `add` and `arrivals` comes the route, their last parameter: which one that is, or 0. */
static size_t route_param(const char *params, const char *const *word, const size_t *len, size_t nw)
{
    size_t i, k = 0, from, to;
    for (i = 1; i + 1u < nw && !same("rte", word[i], len[i]); i++)
        ;
    if (i + 1u >= nw)
        return 0;
    while (param(params, k + 1u, &from, &to))
        k++;
    return k;
}

void sct_complete(const char *line, size_t cursor, const sct_names *x, sct_hint *h)
{
    const char *word[64], *p = line, *q;
    char cs[16], cmd[V2_SBX_LINE_MAX + 1];
    size_t len[64], nw = 0, i, k, n, from, to, pi, wi;
    int inside = 0, way = 0;
    sct_names said;
    memset(h, 0, sizeof *h);
    n = strlen(line);
    cursor = cursor > n ? n : cursor;
    /* the command the cursor is in */
    for (q = p; (q = sbx_cmd_split(q, cmd, sizeof cmd)) != NULL && (size_t)(q - line) <= cursor;)
        p = q;
    while (blank(*p) && (size_t)(p - line) < cursor)
        p++;
    if (sbx_cmd_address(p, cs, sizeof cs, &q) && (size_t)(q - line) <= cursor) {
        p = q;
        inside = 1;
        said = *x; /* the line is for that one, whoever is selected */
        said.mine = cs;
        x = &said;
    }
    for (;;) { /* and what is behind `in 30` or `at DUB` is one too */
        const char *behind;
        nw = 0;
        for (i = (size_t)(p - line); i < cursor && nw < 63u;) {
            while (i < cursor && blank(line[i]))
                i++;
            if (i == cursor)
                break;
            word[nw] = line + i;
            while (i < cursor && !blank(line[i]))
                i++;
            len[nw] = (size_t)(line + i - word[nw]);
            nw++;
        }
        if (nw == 0 || cursor == 0 || blank(line[cursor - 1u])) { /* a new word begins at the cursor */
            word[nw] = line + cursor;
            len[nw++] = 0;
        }
        if (nw < 3u)
            break;
        if (same("in", word[0], len[0]))
            behind = word[2];
        else if (same("at", word[0], len[0]) && (size_t)(sbx_cmd_behind_when(word[0] + 2) - line) <= cursor && blank(line[cursor - 1u]))
            behind = sbx_cmd_behind_when(word[0] + 2);
        else if (same("at", word[0], len[0]) && (size_t)(sbx_cmd_behind_when(word[0] + 2) - line) < cursor)
            behind = sbx_cmd_behind_when(word[0] + 2);
        else if (is_command(word[0], len[0], "giveway") || is_command(word[0], len[0], "follow")) {
            behind = word[2];
            way = 1;
        } else
            break;
        p = behind;
        inside = 1;
    }
    h->from = (size_t)(word[nw - 1u] - line);
    h->to = cursor;
    while (h->to < n && !blank(line[h->to]) && line[h->to] != ';' && line[h->to] != ',')
        h->to++;
    h->word = (size_t)(word[0] - line);
    if (nw == 1u) {
        size_t whole = h->to - h->from;
        if (way)
            offer_way(h, word[0], len[0]);
        else
            offer_commands(h, word[0], len[0], " ");
        if (len[0] > 0 && !inside)
            offer_callsigns(h, x, word[0], len[0], ", ", NULL);
        h->cmd = sbx_cmd_find(word[0], whole);
        if (h->cmd != NULL && (h->cmd->flags & SBX_C_HIDDEN))
            h->cmd = NULL;
        return;
    }
    h->cmd = sbx_cmd_find(word[0], len[0]);
    if (h->cmd == NULL) {
        h->unknown = 1;
        return;
    }
    /* which parameter the cursor is at: the words before it use up those before that */
    pi = strstr(h->cmd->params, "[rte ROUTE]") != NULL ? route_param(h->cmd->params, word, len, nw) : 0;
    if (pi != 0)
        ;
    else if (same("add", h->cmd->name, strlen(h->cmd->name)))
        pi = add_param(word + 1, nw - 2u);
    else if (same("then", h->cmd->name, strlen(h->cmd->name)) && nw > 2u && !same("after", word[1], len[1]))
        pi = 2; /* the route at once */
    else
        for (wi = 1; wi + 1u < nw && param(h->cmd->params, pi, &from, &to); wi++) {
            const char *t = h->cmd->params + from;
            size_t f2, t2;
            if (literal(t, to - from) || !is_long(t, to - from)) {
                pi++;
                continue;
            }
            /* over several words, until one that is typed as it is */
            for (k = pi + 1u; param(h->cmd->params, k, &f2, &t2); k++)
                if (literal(h->cmd->params + f2, t2 - f2) && t2 - f2 == len[wi] && begins(h->cmd->params + f2, word[wi], len[wi])) {
                    pi = k + 1u;
                    break;
                }
        }
    if (!param(h->cmd->params, pi, &from, &to))
        return;
    if (pi == 6u && same("add", h->cmd->name, strlen(h->cmd->name)))
        to = from + strcspn(h->cmd->params + from, "|"); /* of -BEARING MILES ALTITUDE */
    h->p0 = from;
    h->p1 = to;
    { /* NAME is all of the rest: what is there of it is one word */
        const char *w = word[nw - 1u];
        size_t wn = len[nw - 1u];
        if (part_is(h->cmd->params + from, to - from, "NAME") || (to - from > 5u && memcmp(h->cmd->params + to - 5, "|NAME", 5) == 0)) {
            size_t firstw = same("rm", h->cmd->name, strlen(h->cmd->name)) ? 2u : 1u;
            if (nw > firstw) {
                w = word[firstw];
                wn = (size_t)(line + cursor - w);
                h->from = (size_t)(w - line);
                h->to = n;
            }
        }
        if (pi == 3u && same("add", h->cmd->name, strlen(h->cmd->name))) {
            offer_value(h, x, h->cmd, "@STAND", 6, w, wn, "", 0);
            offer_value(h, x, h->cmd, "STAR", 4, w, wn, "", 0);
            if (wn > 0)
                offer_value(h, x, h->cmd, "FIX", 3, w, wn, "", 0);
        }
        if (pi == 0 && same("then", h->cmd->name, strlen(h->cmd->name)))
            offer_value(h, x, h->cmd, "ROUTE", 5, w, wn, "", 0);
        while (from < to) { /* one or the other */
            size_t m = strcspn(h->cmd->params + from, "| ]");
            offer_value(h, x, h->cmd, h->cmd->params + from, m, w, wn, nw > 1u ? word[1] : "", nw > 1u ? len[1] : 0);
            from += m + 1u;
        }
        if (part_is(h->cmd->params + h->p0, h->p1 - h->p0, "PATH") && strcmp(h->cmd->name, "taxi") == 0 && wn == 0)
            offer(h, "hs", " ", T(gui_sweatbox_offer_hold_short));
    }
}

size_t sct_take(char *line, size_t cap, const sct_hint *h, size_t i)
{
    size_t n = strlen(line), t;
    if (i >= h->n || h->from > h->to || h->to > n)
        return 0;
    t = strlen(h->v[i].text);
    if (n - (h->to - h->from) + t + 1u > cap)
        return 0;
    memmove(line + h->from + t, line + h->to, n - h->to + 1u);
    memcpy(line + h->from, h->v[i].text, t);
    if (h->from + t > 0 && line[h->from + t - 1u] == ' ' && line[h->from + t] == ' ') /* one blank is enough */
        memmove(line + h->from + t, line + h->from + t + 1u, strlen(line + h->from + t));
    return h->from + t;
}

int sct_for_aircraft(const char *cmd)
{
    const char *p;
    const sbx_cmd *c = sbx_cmd_read(cmd, 1, &p);
    while (c != NULL && strcmp(c->name, "in") == 0) {
        p += strcspn(p, " \t");
        c = sbx_cmd_read(p, 1, &p);
    }
    return c != NULL && (c->flags & SBX_C_AIRCRAFT) != 0;
}

int sct_next(const char **at, char to[16], char *cmd, size_t cap, char *err, size_t ecap)
{
    char one[V2_SBX_LINE_MAX + 1], cs[16];
    const char *rest;
    while (*at != NULL) {
        size_t n;
        const char *from = *at + strspn(*at, " \t");
        *at = sbx_cmd_split(*at, one, sizeof one);
        if (one[0] == '\0' && from[0] != '\0' && from[0] != ';') { /* it did not fit */
            copy(err, ecap, T(gui_sweatbox_line_too_long));
            return -1;
        }
        rest = one;
        if (sbx_cmd_address(one, cs, sizeof cs, &rest)) {
            copy(to, 16, cs);
            if (rest[0] == '\0')
                continue; /* only a name: it is for what follows */
        }
        if (rest[0] == '\0')
            continue;
        n = strlen(rest);
        if (n >= cap) {
            copy(err, ecap, T(gui_sweatbox_line_too_long));
            return -1;
        }
        memcpy(cmd, rest, n + 1u);
        if (sct_for_aircraft(cmd) && to[0] == '\0') {
            (void)text_snprintf(err, ecap, T(gui_sweatbox_line_for_aircraft), (int)strcspn(cmd, " "), cmd);
            return -1;
        }
        return 1;
    }
    return 0;
}

/* ---- names ----------------------------------------------------------------------------------- */

void sct_file_name(const char *path, char *out, size_t cap)
{
    static const char *const ext[] = {SBX_AIRPORT_EXT, SBX_SCENARIO_EXT, SBX_NAV_EXT, ".apt", ".air", ".json", NULL};
    const char *base = path;
    size_t n, i;
    int e;
    for (i = 0; path[i] != '\0'; i++)
        if (path[i] == '/' || path[i] == '\\')
            base = path + i + 1;
    n = strlen(base);
    for (e = 0; ext[e] != NULL; e++) {
        size_t m = strlen(ext[e]);
        if (n > m && same(ext[e], base + n - m, m)) {
            n -= m;
            break;
        }
    }
    n = n < cap ? n : cap - 1u;
    for (i = 0; i < n; i++) {
        char c = base[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("._-() ", c) != NULL;
        out[i] = ok && c != '\0' ? c : '-';
    }
    while (n > 0 && (out[n - 1u] == ' ' || out[n - 1u] == '.'))
        n--;
    for (i = 0; i < n && (out[i] == ' ' || out[i] == '.'); i++)
        out[i] = '-';
    out[n] = '\0';
    if (n == 0)
        copy(out, cap, "file");
}

void sct_rating(uint32_t r, char out[SCT_RATING])
{
    static const char *const names[] = {"OBS", "S1", "S2", "S3", "C1", "C2", "C3", "I1", "I2", "I3", "SUP", "ADM"};
    gm_str s;
    gm_str_init(&s, out, SCT_RATING);
    if (r >= 1u && r <= 12u) {
        gm_str_puts(&s, names[r - 1u]);
        gm_str_puts(&s, " (");
    }
    gm_str_zpad(&s, r, 1);
    if (r >= 1u && r <= 12u)
        gm_str_putc(&s, ')');
}

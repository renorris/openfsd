/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* From "A B 27 HS 33L" to the corners of a way over the airport.
 *
 * 1. The words: steps, and what to hold short of. A step is a taxiway or runway,
 *    a stand, or a point anywhere: "53.42134/-6.27011".
 * 2. Points cut the way into legs. From point to point it is a straight line.
 * 3. Every other leg is a search over the points of the surfaces, layer by layer:
 *    one layer for each taxiway or runway that was named, all parts of it, and the
 *    next begins where a point of the one is within SBX_JOIN_FT of a point of the
 *    other. Where two names do not meet, where it does not stand on a taxiway and
 *    before a stand there is a layer of all taxiways between them, so that it finds
 *    the rest of the way itself. Runways cost a lot there, and it holds short of them.
 *
 * A place in the search is a point and how it was reached: along its surface in the
 * one direction, in the other, or from another surface. So a turn has its price: the
 * way leads round a block sooner than through a corner that nobody could turn in. */
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/internal.h"
#include "text/sweatbox.h"

#define MAX_CORNERS 6000u
#define FAR 1e18
#define NONE UINT32_MAX

/* What things cost, in feet. */
#define OFF_COST 3.0          /* a foot beside the pavement, across an apron */
#define FAR_OFF 500.0         /* further than that is no apron: */
#define FAR_OFF_COST 30.0
#define ROUND_COST 1500.0     /* begins with turning round */
#define WIDE_COST 30.0        /* a foot by which that turn is wider than a taxiway */
#define SKIP_COST 1000.0      /* it is on a later step already, and leaves out those before it */
#define NAME_COST 250.0       /* another taxiway, when it chooses itself */
#define ALONG_COST 5.0        /* a foot along a runway, the same */
#define RUNWAY_COST 3000.0    /* onto or over a runway, the same */
#define FRONT_COST 1500.0     /* out of or into a stand through what is in front of it */
/* Into a stand with a heading: */
#define ASIDE_COST 2.0        /* a foot beside the line that leads into it, for one along that line */
#define NOT_LED_COST 4000.0   /* from a place where that line does not begin */
#define NOSE_COST 7000.0      /* from in front of it: it has to turn round there */
#define OTHERS_COST 3000.0    /* over another stand */
#define STRAIGHT_ON 300.0     /* so far it goes on beyond the end of a taxiway, or where that turns away */
#define GRASS_COST 20000.0    /* off a runway straight to a stand, where taxiways lead there too */
#define FULL_COST 3.0         /* a foot of the departure runway that is not used */
#define PUSH_LOOK 3000.0      /* so much further than the nearest taxiway it looks for a place to push it to */
#define BEYOND 6000.0         /* it looks so much further than the first place where the next taxiway begins */

/* ---- the words -------------------------------------------------------------- */

static int runway_name(const char *s)
{
    int n = 0, v = 0;
    while (s[n] >= '0' && s[n] <= '9' && n < 3)
        v = v * 10 + (s[n++] - '0');
    if (n == 0 || n > 2 || v < 1 || v > 36)
        return 0;
    if (s[n] == 'L' || s[n] == 'R' || s[n] == 'C')
        n++;
    return s[n] == '\0';
}

#define WORD_MAX 40u

/* The next word in capitals; 0 at the end, -1 too long to be anything. */
static int path_word(const char **p, char out[WORD_MAX + 1u])
{
    size_t n = 0;
    int longer = 0;
    while (**p == ' ' || **p == '\t' || **p == ',')
        (*p)++;
    if (**p == '\0')
        return 0;
    while (**p != '\0' && **p != ' ' && **p != '\t' && **p != ',') {
        if (n < WORD_MAX)
            out[n++] = upper(**p);
        else
            longer = 1;
        (*p)++;
    }
    out[n] = '\0';
    return longer ? -1 : 1;
}

/* "53.42134/-6.27011" */
static int is_point(const net *g, const char *w, xy *at)
{
    char lat[WORD_MAX + 1u];
    const char *cut = strchr(w, '/');
    sbx_pt q;
    if (cut == NULL || strchr(w, '.') == NULL)
        return 0;
    copy_str(lat, sizeof lat, w);
    lat[cut - w] = '\0';
    if (word_num(lat, -89.0, 89.0, &q.lat) != 0 || word_num(cut + 1, -180.0, 180.0, &q.lon) != 0)
        return 0;
    *at = sbx_to_xy(&g->pl, q);
    return 1;
}

static int find_step(const net *g, const char *w, int hold, rstep *st, text_lang lang, char *err, size_t cap)
{
    int i;
    memset(st, 0, sizeof *st);
    copy_str(st->name, sizeof st->name, w[0] == '@' ? w + 1 : w);
    if (is_point(g, w, &st->at)) {
        st->kind = STEP_POINT;
        st->surf = -1;
        st->name[0] = '\0';
        return 0;
    }
    if (w[0] == '@') {
        st->kind = SBX_PARKING;
        st->surf = sbx_apt_find(g->apt, SBX_PARKING, w + 1, NULL);
        if (st->surf < 0 || g->apt->s[st->surf].npt == 0) {
            text_snprintf(err, cap, TL(lang, sweatbox_route_no_stand), w + 1);
            return -1;
        }
        return 0;
    }
    if (runway_name(w)) {
        const char *q = w[0] == '0' ? w + 1 : w;
        i = sbx_apt_find(g->apt, SBX_RUNWAY, q, &st->end);
        if (i >= 0 && net_runway(g, i) != NULL) {
            st->kind = SBX_RUNWAY;
            st->surf = i;
            copy_str(st->name, sizeof st->name, rw_name(g, i, st->end));
            return 0;
        }
    }
    i = sbx_apt_find(g->apt, SBX_TAXIWAY, w, NULL);
    if (i >= 0) {
        st->kind = SBX_TAXIWAY;
        st->surf = g->head[i];
        return 0;
    }
    if (hold) {
        i = sbx_apt_find(g->apt, SBX_HOLD, w, NULL);
        if (i >= 0 && g->apt->s[i].npt > 0) {
            st->kind = SBX_HOLD;
            st->surf = i;
            return 0;
        }
    }
    if (runway_name(w))
        text_snprintf(err, cap, TL(lang, sweatbox_route_no_runway), w);
    else if (w[0] >= 'A' && w[0] <= 'Z')
        text_snprintf(err, cap, TL(lang, sweatbox_route_no_taxiway), w);
    else
        text_snprintf(err, cap, TL(lang, sweatbox_route_unknown_step), w);
    return -1;
}

/* hold: what it holds short of begins at once. */
static int read_words(const net *g, const char *path, int hold, rwords *out, text_lang lang, char *err, size_t cap)
{
    char w[WORD_MAX + 1u];
    int rc;
    out->n = out->nhs = 0;
    out->nose = -1.0;
    while ((rc = path_word(&path, w)) != 0) {
        rstep st;
        if (rc < 0) {
            text_snprintf(err, cap, TL(lang, sweatbox_route_unknown_step), w);
            return -1;
        }
        if (strcmp(w, "HS") == 0) {
            hold = 1;
            continue;
        }
        if (hold && w[0] == '@') {
            copy_str(err, cap, TL(lang, sweatbox_route_hold_stand));
            return -1;
        }
        if (find_step(g, w, hold, &st, lang, err, cap) != 0)
            return -1;
        if (hold && st.kind == STEP_POINT) {
            copy_str(err, cap, TL(lang, sweatbox_route_hold_point));
            return -1;
        }
        if (hold) {
            if (out->nhs == SBX_MAX_HOLDS) {
                text_snprintf(err, cap, TL(lang, sweatbox_route_too_many_holds), SBX_MAX_HOLDS);
                return -1;
            }
            out->hs[out->nhs++] = st;
            continue;
        }
        if (out->n == SBX_TAXI_MAX_STEPS) {
            text_snprintf(err, cap, TL(lang, sweatbox_route_too_many_steps), SBX_TAXI_MAX_STEPS);
            return -1;
        }
        if (out->n > 0 && out->st[out->n - 1].kind == SBX_PARKING) {
            copy_str(err, cap, TL(lang, sweatbox_route_stand_last));
            return -1;
        }
        if (out->n > 0 && st.surf >= 0 && out->st[out->n - 1].surf == st.surf) {
            text_snprintf(err, cap, TL(lang, sweatbox_route_twice), st.name);
            return -1;
        }
        out->st[out->n++] = st;
    }
    out->asked = out->nhs;
    return 0;
}

int route_words(const net *g, const char *path, rwords *out, text_lang lang, char *err, size_t cap)
{
    if (read_words(g, path, 0, out, lang, err, cap) != 0)
        return -1;
    if (out->n == 0) {
        copy_str(err, cap, TL(lang, sweatbox_route_nothing));
        return -1;
    }
    if (out->st[out->n - 1].kind == SBX_RUNWAY && out->nhs == SBX_MAX_HOLDS) {
        text_snprintf(err, cap, TL(lang, sweatbox_route_too_many_holds), SBX_MAX_HOLDS);
        return -1;
    }
    return 0;
}

int route_holds(const net *g, const char *names, rwords *out, text_lang lang, char *err, size_t cap)
{
    return read_words(g, names, 1, out, lang, err, cap);
}

/* ---- the words of a pushback -------------------------------------------------- */

/* "push onto b, tail north": words that people say, and that mean nothing here. A taxiway of that name comes first. */
static int says_nothing(const char *w)
{
    static const char *const WORDS[] = {"BACK", "ONTO", "ON", "INTO", "TO", "VIA", "THEN", "AND", "THE", "OUT", "TAXIWAY"};
    size_t i;
    for (i = 0; i < sizeof WORDS / sizeof WORDS[0]; i++)
        if (strcmp(w, WORDS[i]) == 0)
            return 1;
    return 0;
}

/* A direction as people say it: on the map, true. Or a heading, magnetic. The word after it may belong to it: NORTH EAST. */
static int direction(const net *g, const char **path, double *h)
{
    static const struct { const char *is, *word; double h; } DIR[] = {
        {"N", "NORTH", 0.0}, {"NE", "NORTHEAST", 45.0}, {"E", "EAST", 90.0}, {"SE", "SOUTHEAST", 135.0},
        {"S", "SOUTH", 180.0}, {"SW", "SOUTHWEST", 225.0}, {"W", "WEST", 270.0}, {"NW", "NORTHWEST", 315.0}};
    char w[WORD_MAX + 1u], two[2u * WORD_MAX + 1u], *q, *d;
    const char *after;
    int rc, v;
    size_t i;
    do {
        rc = path_word(path, w);
    } while (rc == 1 && (strcmp(w, "TO") == 0 || strcmp(w, "TOWARDS") == 0 || strcmp(w, "THE") == 0 || strcmp(w, "HEADING") == 0));
    if (rc != 1)
        return -1;
    if (slice_to_int(slice_cstr(w), 0, 360, &v) == 0) {
        *h = sbx_norm360(v - g->apt->magvar);
        return 0;
    }
    for (q = d = w; *q != '\0'; q++) /* NORTH-EAST */
        if (*q != '-')
            *d++ = *q;
    *d = '\0';
    after = *path;
    if ((strcmp(w, "NORTH") == 0 || strcmp(w, "SOUTH") == 0) && path_word(&after, two) == 1 &&
        (strcmp(two, "EAST") == 0 || strcmp(two, "WEST") == 0)) {
        copy_str(w + 5, sizeof w - 5u, two);
        *path = after;
    }
    for (i = 0; i < sizeof DIR / sizeof DIR[0]; i++)
        if (strcmp(w, DIR[i].is) == 0 || strcmp(w, DIR[i].word) == 0) {
            *h = DIR[i].h;
            return 0;
        }
    return -1;
}

/* Where two taxiways meet, nearest to p. */
static int meeting(const net *g, int a, int b, xy p, xy *at)
{
    size_t f, i, e;
    double best = FAR;
    for (f = 0; f < g->apt->ns; f++)
        for (i = g->first[f]; g->head[f] == a && i < g->first[f + 1]; i++)
            for (e = g->lat[i]; e < g->lat[i + 1]; e++)
                if (g->head[g->surf[g->link[e].to]] == b && sbx_xy_dist(p, g->p[i]) < best) {
                    best = sbx_xy_dist(p, g->p[i]);
                    *at = g->p[i];
                }
    return best < FAR;
}

/* push A B facing east; push onto B, tail north; push B 270; push B 53.4213/-6.2701 pull forward abeam 23 */
int push_words(const net *g, const char *path, pushwords *out, text_lang lang, char *err, size_t cap)
{
    char w[WORD_MAX + 1u];
    rwords *k = &out->back;
    int rc, abeam = 0, i, v;
    memset(out, 0, sizeof *out);
    out->back.nose = out->fwd.nose = -1.0;
    while ((rc = path_word(&path, w)) != 0) {
        rstep st;
        if (rc < 0)
            goto how;
        i = abeam ? -1 : sbx_apt_find(g->apt, SBX_TAXIWAY, w, NULL);
        if (i < 0 && strcmp(w, "HS") == 0)
            goto how; /* it is told to stand somewhere, never to wait on its way */
        if (i < 0 && !abeam && (strcmp(w, "FACING") == 0 || strcmp(w, "FACE") == 0 || strcmp(w, "NOSE") == 0 || strcmp(w, "TAIL") == 0)) {
            int tail = strcmp(w, "TAIL") == 0;
            if (out->back.nose >= 0.0 || direction(g, &path, &out->back.nose) != 0) {
                copy_str(err, cap, TL(lang, sweatbox_route_push_facing));
                return -1;
            }
            out->back.nose = sbx_norm360(out->back.nose + (tail ? 180.0 : 0.0));
            continue;
        }
        if (i < 0 && !abeam && strcmp(w, "PULL") == 0 && k == &out->back) {
            const char *after = path;
            k = &out->fwd;
            while (path_word(&after, w) == 1 && (strcmp(w, "FORWARD") == 0 || strcmp(w, "UP") == 0 || strcmp(w, "IT") == 0))
                path = after;
            continue;
        }
        if (i < 0 && !abeam && (strcmp(w, "ABEAM") == 0 || strcmp(w, "BESIDE") == 0)) {
            abeam = 1;
            continue;
        }
        if (i < 0 && says_nothing(w))
            continue;
        if (i < 0 && !abeam && k == &out->back && k->nose < 0.0 && slice_to_int(slice_cstr(w), 0, 360, &v) == 0) {
            k->nose = sbx_norm360(v - g->apt->magvar);
            continue;
        }
        memset(&st, 0, sizeof st);
        if (abeam && w[0] != '@' && (st.surf = sbx_apt_find(g->apt, SBX_PARKING, w, NULL)) >= 0 && g->apt->s[st.surf].npt > 0) {
            st.kind = SBX_PARKING;
            copy_str(st.name, sizeof st.name, w);
        } else if (w[0] == '@' || strchr(w, '/') != NULL || i >= 0 || abeam || runway_name(w) || (w[0] >= 'A' && w[0] <= 'Z')) {
            if (find_step(g, w, 0, &st, lang, err, cap) != 0)
                return -1;
        } else
            goto how;
        if (st.kind == SBX_RUNWAY) {
            text_snprintf(err, cap, TL(lang, sweatbox_route_push_runway), st.name);
            return -1;
        }
        if (k->n > 0 && k->st[k->n - 1u].kind == SBX_PARKING) {
            copy_str(err, cap, TL(lang, sweatbox_route_stand_last));
            return -1;
        }
        if (abeam && st.kind == SBX_TAXIWAY) { /* where that one meets the one it is on */
            const rwords *on = k->n > 0 ? k : &out->back;
            for (i = (int)on->n - 1; i >= 0 && on->st[i].kind != SBX_TAXIWAY; i--) {}
            if (i < 0)
                goto how;
            if (!meeting(g, on->st[i].surf, st.surf, g->p[g->first[st.surf]], &st.at)) {
                text_snprintf(err, cap, TL(lang, sweatbox_route_no_crossing), on->st[i].name, st.name);
                return -1;
            }
            st.kind = STEP_POINT;
            st.surf = -1;
        }
        abeam = 0;
        if (k->n == SBX_TAXI_MAX_STEPS) {
            text_snprintf(err, cap, TL(lang, sweatbox_route_too_many_steps), SBX_TAXI_MAX_STEPS);
            return -1;
        }
        if (k->n > 0 && st.surf >= 0 && k->st[k->n - 1u].surf == st.surf) {
            text_snprintf(err, cap, TL(lang, sweatbox_route_twice), st.name);
            return -1;
        }
        k->st[k->n++] = st;
    }
    if (abeam || (k == &out->fwd && k->n == 0))
        goto how;
    return 0;
how:
    copy_str(err, cap, TL(lang, sweatbox_route_push_how));
    return -1;
}

/* ---- corners ---------------------------------------------------------------- */

void corner_add(corners *c, xy p, int surf)
{
    if (c->err)
        return;
    if (c->n == c->cap) {
        size_t cap = c->cap ? c->cap * 2 : 64;
        rcorner *q = c->n >= MAX_CORNERS ? NULL : realloc(c->v, cap * sizeof *q);
        if (q == NULL) {
            c->err = c->n >= MAX_CORNERS ? LIST_TOO_LONG : LIST_NO_MEMORY;
            return;
        }
        c->v = q;
        c->cap = cap;
    }
    c->v[c->n].p = p;
    c->v[c->n++].surf = surf;
}

xy surfaces_meet(const xy *before, xy i, xy j, const xy *after)
{
    xy m;
    if (sbx_xy_dist(i, j) < 0.5)
        return j;
    m.x = (i.x + j.x) / 2.0;
    m.y = (i.y + j.y) / 2.0;
    if (before != NULL && after != NULL && sbx_xy_dist(*before, i) > 1.0 && sbx_xy_dist(j, *after) > 1.0) {
        double h1 = xy_bearing(*before, i), h2 = xy_bearing(j, *after), t = fabs(sbx_angle(h1, h2));
        if (t > 15.0 && t < 165.0) {
            xy a0 = xy_go(i, h1, -400.0), a1 = xy_go(i, h1, 400.0), b0 = xy_go(j, h2, -400.0), b1 = xy_go(j, h2, 400.0), c;
            double k;
            if (seg_cross(a0, a1, b0, b1, &k)) {
                c.x = a0.x + k * (a1.x - a0.x);
                c.y = a0.y + k * (a1.y - a0.y);
                if (sbx_xy_dist(c, i) < 150.0 && sbx_xy_dist(c, j) < 150.0)
                    return c;
            }
        }
    }
    return m;
}

/* ---- the search ------------------------------------------------------------- */

enum { NOWHERE = 0, SEED, SAME, BEFORE };
enum { FORTH = 0, BACK, OVER, WAYS_IN };  /* along the surface as it is drawn, against that, from another surface */

typedef struct {
    double d;                 /* what it cost to get here */
    double extra;             /* so much of that is not feet */
    float h;                  /* moving that way */
    uint32_t from;            /* a place of this layer or, BEFORE, of the one before; a seed's number */
    uint32_t via;             /* the point of this surface it came over from another, or NONE */
    unsigned char how;
} place;

typedef struct {
    int any;                  /* all taxiways and runways, else the parts of `head` */
    int unsaid;               /* the taxiway it is on, which the instruction does not name */
    int head;
    uint32_t n;               /* points */
    uint32_t *pt;             /* their numbers in the net; NULL: `any`, all of them */
    place *v;                 /* WAYS_IN for each */
} layer;

typedef struct {
    xy q;                     /* the place on the surface */
    double off;               /* how far that is */
    double cost;              /* of getting from or to it, without the foot itself */
    uint32_t a;               /* between this point and the next */
    double turn[2];           /* a stand: what turning into it costs, coming FORTH and BACK */
    int led;                  /* a stand: the line that leads into it begins there, or straight ahead of there: */
    xy lead;                  /* where that is */
} foot;

#define FEET_MAX 48u

typedef struct {
    float d; /* near enough: a place that gets cheaper comes again */
    uint32_t i;
} heapent;

typedef struct {
    heapent *e;
    size_t n, cap;
    int err;
} heap;

typedef struct {
    const net *g;
    long *work;
    int nomem;
    int dep;                  /* the departure runway when this leg ends there, or -1 */
    rwview depv;
    int rolling;              /* it is still on the runway it landed on, fast */
    rwview rv;                /* that one */
    double umin, need;        /* where it is on it, and how far it needs to slow down */
    int on_rw;                /* the runway it is on at the start, or -1 */
    short *in;                /* by point: on that runway's pavement (number in g->rw), -1 none, -2 not known */
    short *over;              /* by point: the line to the next one crosses that runway */
    heap h;
    layer *l;
    unsigned nl, room;
    foot seed[2u * FEET_MAX + 2u];
    unsigned nseed;
    foot goal[FEET_MAX + 2u];
    unsigned ngoal;
    double longest;           /* of the pieces with a goal */
    /* the end */
    unsigned end_layer;
    uint32_t end;             /* a place in it */
    int end_goal;             /* the number of the goal, or -1 */
    double best;
    corners on;               /* a pushback: from the end on, past the junction */
} search;

/* Counts n more things looked at: 1 when that is enough. */
static int spent(long *work, size_t n)
{
    *work -= (long)n;
    return *work < 0;
}

/* Four below each: less far down than with two, and they are beside one another in memory. */
static void heap_put(heap *h, double cost, uint32_t i)
{
    float d = (float)cost;
    size_t k;
    if (h->n == h->cap) {
        size_t cap = h->cap ? h->cap * 2 : 256;
        heapent *q = realloc(h->e, cap * sizeof *q);
        if (q == NULL) {
            h->err = 1;
            return;
        }
        h->e = q;
        h->cap = cap;
    }
    k = h->n++;
    while (k > 0 && h->e[(k - 1) / 4].d > d) {
        h->e[k] = h->e[(k - 1) / 4];
        k = (k - 1) / 4;
    }
    h->e[k].d = d;
    h->e[k].i = i;
}

static heapent heap_take(heap *h)
{
    heapent *e = h->e, top = e[0], last = e[--h->n];
    size_t k = 0, n = h->n;
    for (;;) {
        size_t c = 4 * k + 1, end = c + 4 < n ? c + 4 : n, best = c;
        if (c >= n)
            break;
        while (++c < end)
            if (e[c].d < e[best].d)
                best = c;
        if (e[best].d >= last.d)
            break;
        e[k] = e[best];
        k = best;
    }
    if (n > 0)
        e[k] = last;
    return top;
}

/* What a turn of so many degrees costs: nothing for a bend, more than going round
 * the block for one that leads back. */
static double turn_cost(double deg)
{
    deg = fabs(deg);
    return deg <= 30.0    ? 0.0
           : deg <= 100.0 ? (deg - 30.0) * 0.5
           : deg <= 135.0 ? 35.0 + (deg - 100.0) * 5.0
           : deg <= 160.0 ? 210.0 + (deg - 135.0) * 40.0
                          : 1210.0 + (deg - 160.0) * 100.0;
}

static double off_cost(double ft)
{
    return OFF_COST * fmin(ft, FAR_OFF) + FAR_OFF_COST * fmax(0.0, ft - FAR_OFF);
}

static uint32_t point_of(const layer *l, uint32_t i) { return l->pt != NULL ? l->pt[i / WAYS_IN] : i / WAYS_IN; }

static uint32_t place_of(const net *g, const layer *l, uint32_t p, int dir)
{
    return (l->any ? p : g->hpos[p]) * WAYS_IN + (uint32_t)dir;
}

static int is_paved(const net *g, uint32_t p)
{
    int k = (int)g->apt->s[g->surf[p]].kind;
    return k == SBX_TAXIWAY || k == SBX_RUNWAY;
}

static int belongs(const search *s, const layer *l, uint32_t p)
{
    int f = s->g->surf[p];
    return l->any ? is_paved(s->g, p) && f != s->dep : s->g->head[f] == l->head;
}

static layer *layer_add(search *s, int any, int head)
{
    const net *g = s->g;
    layer *l = &s->l[s->nl];
    size_t i, j;
    memset(l, 0, sizeof *l);
    l->any = any;
    l->head = any ? -1 : head;
    l->n = any ? (uint32_t)g->np : g->hcount[head];
    if (spent(s->work, any ? g->np / 4u : g->apt->ns + 8u * l->n))
        return l;
    s->nl++;
    l->v = malloc((l->n * (size_t)WAYS_IN + 1u) * sizeof *l->v);
    if (!any)
        l->pt = malloc((l->n + 1u) * sizeof *l->pt);
    if (l->v == NULL || (!any && l->pt == NULL)) {
        s->nomem = 1;
        return l;
    }
    for (i = 0; i < l->n * (size_t)WAYS_IN; i++) {
        l->v[i].d = FAR;
        l->v[i].how = NOWHERE;
    }
    for (i = 0; !any && i < g->apt->ns; i++)
        if (g->head[i] == head)
            for (j = g->first[i]; j < g->first[i + 1]; j++)
                l->pt[g->hpos[j]] = (uint32_t)j;
    return l;
}

static void search_free(search *s)
{
    unsigned k;
    for (k = 0; s->l != NULL && k < s->nl; k++) {
        free(s->l[k].pt);
        free(s->l[k].v);
    }
    free(s->l);
    free(s->h.e);
    free(s->in);
    free(s->over);
    free(s->on.v);
    memset(s, 0, sizeof *s);
}

/* The runway whose pavement p is on: its number in g->rw, or -1. */
static int pavement_at(const net *g, xy p, long *work)
{
    size_t i;
    (void)spent(work, g->nrw);
    for (i = 0; i < g->nrw; i++) {
        const net_rwy *r = &g->rw[i];
        if (seg_dist(p, r->a, r->b, NULL) < r->half + 10.0)
            return (int)i;
    }
    return -1;
}

static int in_runway(search *s, uint32_t p)
{
    if (s->in[p] == -2)
        s->in[p] = (short)pavement_at(s->g, s->g->p[p], s->work);
    return s->in[p];
}

static int crossed(const net *g, xy a, xy b, long *work)
{
    size_t i;
    double t;
    (void)spent(work, g->nrw);
    for (i = 0; i < g->nrw; i++)
        if (seg_cross(a, b, g->rw[i].a, g->rw[i].b, &t))
            return (int)i;
    return -1;
}

/* The runway it comes onto or over on the way from point a to point b, neighbours
 * on a surface or two that are linked. -1: none. */
static int enters(search *s, uint32_t a, uint32_t b)
{
    int from = in_runway(s, a), to = in_runway(s, b);
    uint32_t low = a < b ? a : b;
    if (to >= 0)
        return to != from ? to : -1;
    if (from >= 0 || s->g->surf[a] != s->g->surf[b])
        return -1;
    if (s->over[low] == -2)
        s->over[low] = (short)crossed(s->g, s->g->p[low], s->g->p[low + 1u], s->work);
    return s->over[low];
}

/* The same between a place on the piece from point a on and one of the two points of that piece. */
static int enters_from(search *s, xy q, uint32_t p, int away)
{
    int from = pavement_at(s->g, q, s->work), to = in_runway(s, p);
    if (from == to)
        return -1;
    if (from >= 0 || to >= 0)
        return away ? from : to;
    return crossed(s->g, q, s->g->p[p], s->work);
}

static void reach(search *s, layer *l, uint32_t p, int dir, double d, double extra, double h, int how, uint32_t from, uint32_t via)
{
    uint32_t i = place_of(s->g, l, p, dir);
    place *q = &l->v[i];
    if (d >= q->d)
        return;
    q->d = d;
    q->extra = extra;
    q->h = (float)h;
    q->how = (unsigned char)how;
    q->from = from;
    q->via = via;
    if (dir != OVER || s->g->lat[p + 1u] - s->g->lat[p] > 1u) /* else that leads only back: it goes on along the surface */
        heap_put(&s->h, d, i);
}

/* What the piece from a to b costs in a layer beyond its length: < 0 when it cannot go there. */
static double beyond_length(search *s, const layer *l, uint32_t a, uint32_t b, double ft)
{
    const net *g = s->g;
    int f = g->surf[a], rw;
    double c = 0.0;
    if (s->rolling && f == s->rv.surf && f == g->surf[b] && rw_u(&s->rv, g->p[b]) < rw_u(&s->rv, g->p[a]))
        return -1.0; /* not back while it rolls */
    if (!l->any)
        return 0.0;
    if (g->apt->s[f].kind == SBX_RUNWAY && f == g->surf[b])
        c += (f == s->on_rw ? 1.0 : ALONG_COST - 1.0) * ft;
    rw = enters(s, a, b);
    if (rw >= 0 && g->rw[rw].surf == s->dep)
        return in_runway(s, b) == rw ? c : -1.0; /* onto the departure runway, never over it */
    if (rw < 0 && s->dep >= 0) {
        int was = in_runway(s, a);
        if (was >= 0 && g->rw[was].surf == s->dep && in_runway(s, b) != was)
            return -1.0; /* and there it ends */
    }
    return rw >= 0 ? c + RUNWAY_COST : c;
}

/* Along its surface to the next point (dir FORTH) or the one before. d: until p; h: moving that way there, < 0: no turn. */
static void along(search *s, layer *l, uint32_t p, int dir, double d, double extra, double h, int how, uint32_t from, uint32_t via)
{
    const net *g = s->g;
    int f = g->surf[p];
    uint32_t q;
    double ft, more, to, turned;
    if (dir == FORTH ? p + 1u >= g->first[f + 1] : p <= g->first[f])
        return;
    q = dir == FORTH ? p + 1u : p - 1u;
    ft = sbx_xy_dist(g->p[p], g->p[q]);
    if (d + ft >= l->v[place_of(g, l, q, dir)].d)
        return; /* most of them: it has been there for less */
    more = beyond_length(s, l, p, q, ft);
    if (more < 0.0)
        return;
    to = dir == FORTH ? (double)g->dir[p] : g->dir[q] >= 180.0f ? (double)g->dir[q] - 180.0 : (double)g->dir[q] + 180.0;
    turned = h < 0.0 ? 0.0 : turn_cost(sbx_angle(h, to));
    reach(s, l, q, dir, d + ft + more + turned, extra + more + turned, to, how, from, via);
}

/* Over to point q of another surface in layer l, from a place at p that moves in direction h. */
static void over(search *s, layer *l, uint32_t p, uint32_t q, double ft, const place *x, int how, uint32_t from)
{
    const net *g = s->g;
    double d = 2.0 * ft + 1.0, more = 0.0;
    int f = g->surf[q];
    if (l->any) {
        more = beyond_length(s, l, p, q, 0.0);
        if (more < 0.0)
            return;
        if (g->head[f] != g->head[g->surf[p]])
            more += NAME_COST;
    }
    if (s->rolling && g->surf[p] == s->rv.surf && rw_u(&s->rv, g->p[p]) < s->umin + s->need)
        return; /* no room to slow down for the turn */
    if (f == s->dep && !l->any)
        more += FULL_COST * fmax(0.0, rw_u(&s->depv, g->p[q])); /* the full length, if it can */
    d += x->d + more;
    more += x->extra;
    reach(s, l, q, OVER, d, more, x->h, how, from, NONE);
    if (q + 1u < g->first[f + 1])
        along(s, l, q, FORTH, d, more, x->h, how, from, q);
    if (q > g->first[f])
        along(s, l, q, BACK, d, more, x->h, how, from, q);
}

/* Is the way over when it gets here? */
static void look_for_goal(search *s, unsigned k, uint32_t i)
{
    const net *g = s->g;
    const place *x = &s->l[k].v[i];
    uint32_t p = point_of(&s->l[k], i);
    int dir = (int)(i % WAYS_IN);
    unsigned j;
    if (dir == OVER)
        return;
    for (j = 0; j < s->ngoal; j++) {
        const foot *t = &s->goal[j];
        double left, cost;
        if (dir == FORTH ? t->a + 1u != p : t->a != p)
            continue;
        if (s->rolling && g->surf[t->a] == s->rv.surf && rw_u(&s->rv, t->q) < s->umin + s->need)
            continue; /* no room to slow down for the turn */
        left = sbx_xy_dist(t->q, g->p[p]);
        if (x->how == SEED && sbx_xy_dist(s->seed[x->from].q, g->p[p]) < left)
            continue; /* it begins beyond it */
        cost = x->d - left + t->cost + t->turn[dir];
        if (s->l[k].any && cost < s->best) { /* it does not get as far as p, nor onto a runway between */
            int rw = enters_from(s, t->q, p, 0);
            cost -= rw >= 0 ? RUNWAY_COST : 0.0;
            rw = enters_from(s, t->q, dir == FORTH ? p - 1u : p + 1u, 1);
            cost += rw >= 0 ? RUNWAY_COST : 0.0;
        }
        if (cost < s->best) {
            s->best = cost;
            s->end = i;
            s->end_layer = k;
            s->end_goal = (int)j;
        }
    }
}

/* All costs in a layer, from those its places have already. The next layer (or the goals) says how far to look. */
static void spread(search *s, unsigned k, const layer *next, int goals)
{
    const net *g = s->g;
    layer *l = &s->l[k];
    double enough = FAR;
    while (s->h.n > 0 && !s->h.err) {
        heapent t = heap_take(&s->h);
        place x = l->v[t.i];
        uint32_t p;
        size_t e;
        int f, dir = (int)(t.i % WAYS_IN);
        if (t.d > (float)x.d) {
            (void)spent(s->work, 2u);
            continue;
        }
        if (t.d > enough || (goals && t.d - s->longest > s->best))
            break;
        if (l->any && next == NULL && !goals && enough >= FAR)
            enough = t.d + PUSH_LOOK; /* a pushback to the next best place */
        p = point_of(l, t.i);
        f = g->surf[p];
        if (spent(s->work, 12u + g->lat[p + 1] - g->lat[p])) /* most of the time goes into the heap */
            break;
        if (goals)
            look_for_goal(s, k, t.i);
        if (l->any && next != NULL && next->head == s->dep) {
            for (e = g->lat[p]; e < g->lat[p + 1]; e++)
                if (g->surf[g->link[e].to] == s->dep)
                    enough = fmin(enough, t.d + FULL_COST * fmax(0.0, rw_u(&s->depv, g->p[g->link[e].to])) + SBX_JOIN_FT * 3.0);
        } else if (l->any && next != NULL && g->head[f] == next->head)
            enough = fmin(enough, t.d + BEYOND);
        if (dir != OVER) { /* what came over has gone on already */
            along(s, l, p, dir, x.d, x.extra, -1.0, SAME, t.i, NONE);
            if (!(s->rolling && f == s->rv.surf))
                along(s, l, p, !dir, x.d + turn_cost(180.0), x.extra + turn_cost(180.0), -1.0, SAME, t.i, NONE);
        }
        for (e = g->lat[p]; e < g->lat[p + 1]; e++)
            if (belongs(s, l, g->link[e].to))
                over(s, l, p, g->link[e].to, g->link[e].ft, &x, SAME, t.i);
    }
    s->h.n = 0;
    s->nomem |= s->h.err;
}

/* From one layer into the next. Returns 1 when some place was reached. */
static int onward(search *s, unsigned k)
{
    const net *g = s->g;
    layer *a = &s->l[k], *b = &s->l[k + 1u];
    uint32_t i;
    size_t e;
    for (i = 0; i < a->n * WAYS_IN; i++) {
        const place *x = &a->v[i];
        uint32_t p;
        if (x->d >= FAR)
            continue;
        p = point_of(a, i);
        if (spent(s->work, 1u + g->lat[p + 1] - g->lat[p]))
            return 1;
        if ((a->any || b->any) && belongs(s, b, p)) {
            reach(s, b, p, (int)(i % WAYS_IN), x->d, x->extra, x->h, BEFORE, i, NONE);
            continue;
        }
        if (a->any != b->any && b->head != s->dep)
            continue; /* the links are inside the layer of all */
        for (e = g->lat[p]; e < g->lat[p + 1]; e++)
            if (belongs(s, b, g->link[e].to))
                over(s, b, p, g->link[e].to, g->link[e].ft, x, BEFORE, i);
    }
    s->nomem |= s->h.err;
    return s->h.n > 0;
}

/* The nearest place of a surface (surf >= 0) or of a whole taxiway or runway. off FAR: it has none. */
static foot nearest_foot(const net *g, int head, int surf, xy p, long *work)
{
    foot best;
    size_t f;
    uint32_t a;
    memset(&best, 0, sizeof best);
    best.q = p;
    best.off = FAR;
    (void)spent(work, g->apt->ns);
    for (f = 0; f < g->apt->ns; f++) {
        if (g->head[f] != head || (surf >= 0 && (int)f != surf))
            continue;
        (void)spent(work, g->first[f + 1] - g->first[f]);
        for (a = (uint32_t)g->first[f]; a + 1u < g->first[f + 1]; a++) {
            double t, d = seg_dist(p, g->p[a], g->p[a + 1u], &t);
            if (d < best.off) {
                best.off = d;
                best.a = a;
                best.q.x = g->p[a].x + t * (g->p[a + 1u].x - g->p[a].x);
                best.q.y = g->p[a].y + t * (g->p[a + 1u].y - g->p[a].y);
            }
        }
    }
    return best;
}

/* The taxiways around p: every piece not much further than the nearest one. stand:
 * the heading of who stands or will stand there, < 0 when that says nothing. */
static unsigned feet_around(const net *g, xy p, double stand, foot *out, unsigned n, long *work)
{
    net_iter it;
    uint32_t k;
    double near = 4000.0, t;
    net_look(&it, p, p, near, 1u << SBX_TAXIWAY, work);
    while (net_next(g, &it, &k)) {
        double d;
        if (k + 1u >= g->first[g->surf[k] + 1])
            continue;
        d = seg_dist(p, g->p[k], g->p[k + 1u], NULL);
        if (d < near) {
            near = d;
            net_closer(&it, p, d);
        }
    }
    if (near >= 4000.0)
        return n;
    near += 300.0;
    net_look(&it, p, p, near, 1u << SBX_TAXIWAY, work);
    while (n < FEET_MAX && net_next(g, &it, &k)) {
        foot *f = &out[n];
        if (k + 1u >= g->first[g->surf[k] + 1])
            continue;
        memset(f, 0, sizeof *f);
        f->off = seg_dist(p, g->p[k], g->p[k + 1u], &t);
        if (f->off > near)
            continue;
        f->a = k;
        f->q.x = g->p[k].x + t * (g->p[k + 1u].x - g->p[k].x);
        f->q.y = g->p[k].y + t * (g->p[k + 1u].y - g->p[k].y);
        f->cost = off_cost(f->off);
        if (stand >= 0.0 && f->off > 40.0 && fabs(sbx_angle(stand, xy_bearing(p, f->q))) < 75.0)
            f->cost += FRONT_COST;
        if (crossed(g, p, f->q, work) >= 0)
            f->cost += RUNWAY_COST;
        n++;
    }
    return n;
}

/* Where to leave the piece from point k on for a stand with a heading. An aircraft gets into it along the line that comes
 * from behind it, so that is where this line crosses the piece. A taxiway that ends or turns away before the line: straight
 * on from there. Else the place that is nearest to the line and to the stand. off: as far as that is, more or less. */
static void stand_foot(const net *g, xy p, double h, uint32_t k, foot *f)
{
    xy a = g->p[k], b = g->p[k + 1u], n = xy_dir(h);
    int s = g->surf[k], i, dir;
    double len = sbx_xy_dist(a, b), course = xy_bearing(a, b);
    double back[2], side[2], try[4], best = FAR;
    back[0] = -((a.x - p.x) * n.x + (a.y - p.y) * n.y); /* behind the stand */
    back[1] = -((b.x - p.x) * n.x + (b.y - p.y) * n.y);
    side[0] = (a.x - p.x) * n.y - (a.y - p.y) * n.x; /* beside the line */
    side[1] = (b.x - p.x) * n.y - (b.y - p.y) * n.x;
    memset(f, 0, sizeof *f);
    f->a = k;
    try[0] = side[0] * side[1] < 0.0 ? side[0] / (side[0] - side[1]) : 0.0; /* on the line */
    try[1] = 0.0;
    try[2] = 1.0;
    try[3] = back[0] * back[1] < 0.0 ? back[0] / (back[0] - back[1]) : 0.0; /* right beside the stand */
    for (i = 0; i < 4 && !(i > 0 && f->led); i++) {
        double u = back[0] + try[i] * (back[1] - back[0]), w = fabs(side[0] + try[i] * (side[1] - side[0]));
        if (fabs(u) + ASIDE_COST * w < best) {
            best = fabs(u) + ASIDE_COST * w;
            f->off = fabs(u) + w;
            f->q.x = a.x + try[i] * (b.x - a.x);
            f->q.y = a.y + try[i] * (b.y - a.y);
            f->led = u > 0.0 && w < 3.0;
            f->lead = f->led ? xy_go(p, h, -u) : f->q;
        }
    }
    for (dir = 0; dir < 2; dir++)
        f->turn[dir] = turn_cost(sbx_angle(dir == FORTH ? course : course + 180.0, h));
    if (!f->led && len > 1.0 && fabs(side[0] - side[1]) > 0.05 * len) {
        double at = side[0] / (side[0] - side[1]), u = back[0] + at * (back[1] - back[0]), on = at > 1.0 ? (at - 1.0) * len : -at * len;
        int last = at > 1.0 ? k + 2u == g->first[s + 1] || fabs(sbx_angle(g->dir[k], g->dir[k + 1u])) > 30.0
                            : k == g->first[s] || fabs(sbx_angle(g->dir[k - 1u], g->dir[k])) > 30.0;
        if (last && u > 0.0 && on > 0.0 && on < STRAIGHT_ON && u + on < best) {
            f->led = 1;
            f->off = u + on;
            f->q = at > 1.0 ? b : a;
            f->lead = xy_go(p, h, -u);
            f->turn[at > 1.0 ? BACK : FORTH] = turn_cost(180.0) + ROUND_COST;
        }
    }
}

/* Other stands that it would pass over from a to stand p. What is closer to it than an aircraft is wide is the same place
 * with another name. */
static unsigned stands_between(const net *g, xy a, xy p, long *work)
{
    net_iter it;
    uint32_t k;
    unsigned n = 0;
    net_look(&it, a, p, OVER_STAND_FT, 1u << SBX_PARKING, work);
    while (net_next(g, &it, &k))
        n += sbx_xy_dist(g->p[k], p) > SAME_STAND_FT && seg_dist(g->p[k], a, p, NULL) < OVER_STAND_FT;
    return n;
}

/* The places where the way to a stand with a heading may leave the taxiways: one on each piece that is not much further
 * from it than the best one. head: only pieces of this taxiway or runway, or -1. The cheapest ones, when they are many. */
static unsigned stand_feet(const net *g, xy p, double h, int head, foot *out, unsigned n, long *work)
{
    net_iter it;
    uint32_t k;
    double led = 4000.0, near = 4000.0, front = 4000.0; /* the best one with that line, of the others, in front of the nose */
    unsigned first = n, most = head >= 0 ? n + FEET_MAX / 2u : FEET_MAX, i;
    int round;
    for (round = 0; round < 2; round++) {
        double reach = round == 0 ? 4000.0 : near + 300.0;
        if (round == 1 && near >= 4000.0)
            break;
        if (head >= 0)
            net_look_at(g, &it, head, p, p, reach, work);
        else
            net_look(&it, p, p, reach, 1u << SBX_TAXIWAY, work);
        while (net_next(g, &it, &k)) {
            foot f;
            int ahead;
            if (k + 1u >= g->first[g->surf[k] + 1])
                continue;
            (void)spent(work, 4u);
            stand_foot(g, p, h, k, &f);
            ahead = f.off > 40.0 && fabs(sbx_angle(h, xy_bearing(p, f.q))) < 75.0;
            if (round == 0) { /* how far the best one is */
                if (f.led && f.off < led) {
                    led = f.off;
                    net_closer(&it, p, led);
                } else if (!f.led && !ahead)
                    near = fmin(near, f.off);
                else if (!f.led)
                    front = fmin(front, f.off);
                continue;
            }
            if (f.off > near + 300.0)
                continue;
            f.cost = off_cost(f.off) + OTHERS_COST * stands_between(g, f.lead, p, work);
            if (!f.led)
                f.cost += ahead ? NOSE_COST : NOT_LED_COST;
            if (crossed(g, p, f.q, work) >= 0)
                f.cost += RUNWAY_COST;
            if (n < most) {
                out[n++] = f;
                continue;
            }
            for (i = first; i + 1u < n; i++) /* the dearest one goes */
                if (out[i].cost > out[n - 1u].cost) {
                    foot t = out[i];
                    out[i] = out[n - 1u];
                    out[n - 1u] = t;
                }
            if (f.cost < out[n - 1u].cost)
                out[n - 1u] = f;
        }
        near = led < 4000.0 ? led : near < 4000.0 ? near : front;
    }
    return n;
}

/* Where a leg begins. */
typedef struct {
    xy p;
    double h;
    int surf;                 /* on, or -1 */
    int know_h;               /* it comes that way, and would have to turn round */
    double stand;             /* the heading of the stand it is on, if it is a large aircraft: else -1 */
    double line;              /* it is pushed back from beside the taxiways: its heading, and that line leads out. Else -1 */
    double round;             /* what it costs to turn round where it is: a large aircraft cannot do that on a taxiway */
} begin;

static void plant(search *s, layer *l, const foot *f, const begin *b)
{
    const net *g = s->g;
    unsigned k, n = s->nseed++;
    s->seed[n] = *f;
    for (k = 0; k < 2; k++) {
        uint32_t p = f->a + k;
        double ft = sbx_xy_dist(f->q, g->p[p]), extra = f->cost, h = xy_bearing(g->p[f->a + 1u - k], g->p[p]);
        if (b->line >= 0.0)
            extra += f->turn[k ? BACK : FORTH]; /* the same as coming in the other way */
        if (s->rolling && g->surf[p] == s->rv.surf && rw_u(&s->rv, g->p[p]) < s->umin - 1.0)
            continue;
        if (b->know_h && ft > 1.0 && fabs(sbx_angle(b->h, h)) > 100.0)
            extra += b->round;
        if (l->any) {
            int rw = enters_from(s, f->q, p, 0);
            extra += rw >= 0 && g->rw[rw].surf != s->on_rw ? RUNWAY_COST : 0.0;
        }
        reach(s, l, p, k ? FORTH : BACK, ft + extra, extra, h, SEED, n, NONE);
    }
}

static int do_meet(const net *g, int a, int b, long *work)
{
    size_t f, p, e;
    (void)spent(work, g->apt->ns);
    for (f = 0; f < g->apt->ns; f++) {
        if (g->head[f] != a)
            continue;
        for (p = g->first[f]; p < g->first[f + 1]; p++) {
            (void)spent(work, 1u + g->lat[p + 1] - g->lat[p]);
            for (e = g->lat[p]; e < g->lat[p + 1]; e++)
                if (g->head[g->surf[g->link[e].to]] == b)
                    return 1;
        }
    }
    return 0;
}

int route_meet(const net *g, int a, int b, long *work) { return do_meet(g, a, b, work); }

/* Does the way over the last layer to that place meet something to hold short of? */
static int passes_hold(const search *s, const layer *l, uint32_t i, const rwords *w)
{
    const net *g = s->g;
    for (;;) {
        uint32_t p = point_of(l, i);
        unsigned k;
        size_t e;
        if (spent(s->work, 1u + w->nhs * (1u + g->lat[p + 1] - g->lat[p])))
            return 0;
        for (k = 0; k < w->nhs; k++) {
            if (w->hs[k].kind == SBX_HOLD && sbx_xy_dist(g->p[p], g->p[g->first[w->hs[k].surf]]) < 200.0)
                return 1;
            for (e = g->lat[p]; e < g->lat[p + 1]; e++)
                if (g->head[g->surf[g->link[e].to]] == w->hs[k].surf)
                    return 1;
        }
        if (l->v[i].how != SAME)
            return 0;
        i = l->v[i].from;
    }
}

/* No destination: on along the last taxiway to its end, past what it was told to hold short
 * of when only one way leads there, and without turning round if it can. */
static void last_end(search *s, const rwords *w)
{
    const net *g = s->g;
    unsigned k = s->nl - 1u;
    const layer *l = &s->l[k];
    uint32_t i;
    double least = FAR;
    int round;
    s->end_layer = k;
    for (round = 0; round < 2; round++)
        for (i = 0; i < l->n * WAYS_IN; i++) {
            const place *x = &l->v[i], *at = x - i % WAYS_IN;
            uint32_t p = point_of(l, i);
            int f = g->surf[p];
            double score;
            if (x->d >= FAR || (p != g->first[f] && p + 1u != g->first[f + 1]))
                continue;
            if (at[FORTH].d < x->d || at[BACK].d < x->d || at[OVER].d < x->d)
                continue; /* it came by there before */
            if (round == 0) {
                least = fmin(least, x->extra);
                continue;
            }
            score = -(x->d - x->extra) + (x->extra >= least + 1000.0 ? 1e9 : 0.0) - (passes_hold(s, l, i, w) ? 1e12 : 0.0);
            if (score < s->best) {
                s->best = score;
                s->end = i;
            }
        }
}

double push_past(const sbx_type *t, double turn)
{
    return PUSH_TURN * turn_radius_ft(t) * tan(fmin(fabs(turn), 130.0) * 0.5 * RAD) + 0.5 * t->length_ft + 20.0;
}

double route_on(const net *g, int head, xy p, double h, double ft, corners *c, long *work)
{
    const double STEP = 20.0;
    foot f = nearest_foot(g, head, -1, p, work);
    uint32_t at;
    double got = 0.0, from[8];
    int dir, hops;
    size_t i;
    if (f.off >= FAR)
        return 0.0;
    for (i = 0; i < g->nrw && i < 8u; i++)
        from[i] = seg_dist(p, g->rw[i].a, g->rw[i].b, NULL);
    dir = fabs(sbx_angle(g->dir[f.a], h)) <= 90.0 ? 1 : -1;
    at = f.a + (dir > 0 ? 1u : 0u);
    p = f.q;
    for (hops = 0; hops < 400 && !spent(work, 8u); hops++) {
        int s = g->surf[at];
        double left = sbx_xy_dist(p, g->p[at]), to = left > 0.5 ? xy_bearing(p, g->p[at]) : h;
        while (left > 0.5) {
            double go = fmin(fmin(left, STEP), ft - got);
            xy q = xy_go(p, to, go);
            for (i = 0; i < g->nrw && i < 8u; i++) {
                double d = seg_dist(q, g->rw[i].a, g->rw[i].b, NULL);
                if (d < HOLD_RUNWAY_FT && d < from[i] - 1.0)
                    break;
            }
            if (i < g->nrw && i < 8u) { /* a runway: no further */
                corner_add(c, p, s);
                return got;
            }
            (void)spent(work, 1u + g->nrw);
            p = q;
            got += go;
            left -= go;
            if (got >= ft - 0.1) {
                corner_add(c, p, s);
                return got;
            }
        }
        p = g->p[at];
        corner_add(c, p, s);
        h = to;
        if (dir > 0 ? at + 1u < g->first[s + 1] : at > g->first[s]) {
            at = dir > 0 ? at + 1u : at - 1u;
        } else { /* it ends: on along what leads straight on */
            double best = 40.0;
            uint32_t next = NONE;
            size_t e;
            for (e = g->lat[at]; e < g->lat[at + 1u]; e++) {
                uint32_t q = g->link[e].to;
                int o = g->surf[q], k;
                if (g->apt->s[o].kind != SBX_TAXIWAY)
                    continue;
                for (k = 0; k < 2; k++) {
                    double a;
                    if (k ? q + 1u >= g->first[o + 1] : q <= g->first[o])
                        continue;
                    a = fabs(sbx_angle(h, k ? g->dir[q] : g->dir[q - 1u] + 180.0)) + (g->head[o] == head ? 0.0 : 5.0);
                    if (a < best) {
                        best = a;
                        next = k ? q + 1u : q - 1u;
                        dir = k ? 1 : -1;
                        p = g->p[q];
                    }
                }
            }
            if (next == NONE)
                return got;
            at = next;
        }
    }
    return got;
}

static unsigned stands_over(const net *g, xy a, xy b, long *work)
{
    net_iter it;
    uint32_t k;
    unsigned n = 0;
    net_look(&it, a, b, OVER_STAND_FT, 1u << SBX_PARKING, work);
    while (net_next(g, &it, &k))
        n += seg_dist(g->p[k], a, b, NULL) < OVER_STAND_FT;
    return n;
}

/* A pushback that ends on a taxiway, and nobody said where: past the first junction with it, so that it stands straight. Of
 * the cheapest ways there and the two ways to turn there the first that has the room and faces as it should. */
#define ENDS_MAX 16u
#define NO_ROOM_COST 8.0      /* a foot that is missing to stand straight */
static void push_end(search *s, const sbx_type *t, double nose)
{
    typedef struct {
        double d, h, turn; /* what it costs, which way it goes on from there, and how far it turns for that */
        uint32_t i;
    } ending;
    const net *g = s->g;
    const layer *l = &s->l[s->nl - 1u];
    ending e[ENDS_MAX];
    unsigned n = 0, k;
    uint32_t i;
    corners on;
    memset(&on, 0, sizeof on);
    s->end_layer = s->nl - 1u;
    for (i = 0; i < 2u * WAYS_IN * l->n; i++) { /* each place, and the two ways on from it */
        const place *x = &l->v[i / 2u];
        int dir = (int)(i / 2u % WAYS_IN), fwd = (int)(i % 2u);
        uint32_t p;
        ending q;
        if (x->d >= FAR || (x->how != SEED && (dir != OVER || (!l->any && x->how != BEFORE))))
            continue;
        p = point_of(l, i / 2u);
        q.d = x->d;
        q.i = i / 2u;
        q.turn = 0.0;
        if (l->any && g->apt->s[g->surf[p]].kind != SBX_TAXIWAY)
            continue;
        if (x->how == SEED) { /* from there on: the place itself is beyond */
            if (dir == OVER || fwd != (dir == FORTH))
                continue;
            q.d -= sbx_xy_dist(s->seed[x->from].q, g->p[p]);
            q.h = x->h;
            q.turn = s->seed[x->from].led ? 90.0 : 30.0;
        } else {
            if (fwd ? p + 1u >= g->first[g->surf[p] + 1] : p <= g->first[g->surf[p]])
                continue;
            q.h = fwd ? (double)g->dir[p] : sbx_norm360(g->dir[p - 1u] + 180.0);
            q.turn = fabs(sbx_angle(x->h, q.h));
            if (q.turn > 140.0)
                continue;
            q.d += turn_cost(q.turn);
        }
        if (nose >= 0.0 && fabs(sbx_angle(q.h + 180.0, nose)) > 90.0)
            continue;
        if (n == ENDS_MAX && q.d >= e[n - 1u].d)
            continue;
        n += n < ENDS_MAX;
        for (k = n - 1u; k > 0 && e[k - 1u].d > q.d; k--)
            e[k] = e[k - 1u];
        e[k] = q;
    }
    (void)spent(s->work, l->n / 4u);
    for (k = 0; k < n && e[k].d < s->best && *s->work >= 0; k++) {
        const place *x = &l->v[e[k].i];
        uint32_t p = point_of(l, e[k].i);
        double past = push_past(t, e[k].turn), got, cost;
        xy from = x->how == SEED ? s->seed[x->from].q : g->p[p];
        on.n = 0;
        got = route_on(g, g->head[g->surf[p]], from, e[k].h, past, &on, s->work);
        cost = e[k].d + NO_ROOM_COST * fmax(0.0, past - got);
        for (i = 0; i < on.n; i++)
            cost += OTHERS_COST * stands_over(g, i > 0 ? on.v[i - 1u].p : from, on.v[i].p, s->work);
        if (on.n > 0 && got >= past - 0.7 * t->length_ft && cost < s->best) {
            corners was = s->on;
            s->on = on;
            on = was;
            s->end = e[k].i;
            s->best = cost;
        }
    }
    if (on.err)
        s->on.err = on.err;
    free(on.v);
}

/* Where it can be pushed onto the taxiways from beside them: as stand_feet, but the line behind it is there to be used, and
 * costs no more than a taxiway. */
#define LINE_MOST 1200.0      /* longer, it is none */
static unsigned feet_behind(const net *g, xy p, double h, int head, foot *out, long *work)
{
    unsigned n = stand_feet(g, p, h, head, out, 0, work), i;
    for (i = 0; i < n; i++) /* no way beyond the end of a taxiway */
        if (out[i].led && sbx_xy_dist(out[i].lead, out[i].q) > 50.0) {
            out[i].led = 0;
            out[i].cost += NOT_LED_COST;
        } else if (out[i].led)
            out[i].cost += out[i].off + FAR_OFF_COST * fmax(0.0, out[i].off - LINE_MOST) - off_cost(out[i].off);
    return n;
}

int route_out_of(const net *g, xy p, double h, long *work)
{
    foot f[FEET_MAX];
    unsigned n = feet_behind(g, p, h, -1, f, work), i, best = 0;
    for (i = 1; i < n; i++)
        if (f[i].cost < f[best].cost)
            best = i;
    return n > 0 ? g->head[g->surf[f[best].a]] : -1;
}

static void cheapest(search *s)
{
    const layer *l = &s->l[s->nl - 1u];
    uint32_t i;
    s->end_layer = s->nl - 1u;
    for (i = 0; i < l->n * WAYS_IN; i++)
        if (i % WAYS_IN == OVER && l->v[i].d < s->best) {
            s->best = l->v[i].d;
            s->end = i;
        }
}

/* ---- a leg ------------------------------------------------------------------ */

typedef struct {
    const net *g;
    const wayreq *r;
    rwords *w;                /* holds are added */
    long *work;
    text_lang lang;
    char *err;
    size_t cap;
    taxiroute *out;
} planner;

/* A name for what people read. The same one twice is one. */
static void show(taxiroute *o, const char *name)
{
    if (o->nvia > 0 && strcmp(o->via[o->nvia - 1u], name) == 0)
        return;
    if (o->nvia < ROUTE_VIA_MAX)
        copy_str(o->via[o->nvia++], sizeof o->via[0], name);
}

/* It chose to cross that runway itself: it holds short of it. */
static int hold_short(planner *q, int rw)
{
    rwords *w = q->w;
    int surf = q->g->rw[rw].surf;
    unsigned i;
    rstep *h;
    for (i = 0; i < w->n; i++)
        if (w->st[i].surf == surf)
            return 0;
    for (i = 0; i < w->nhs; i++)
        if (w->hs[i].surf == surf)
            return 0;
    if (w->nhs + (w->n > 0 && w->st[w->n - 1u].kind == SBX_RUNWAY) >= SBX_MAX_HOLDS) {
        text_snprintf(q->err, q->cap, TL(q->lang, sweatbox_route_too_many_holds), SBX_MAX_HOLDS);
        return -1;
    }
    h = &w->hs[w->nhs++];
    memset(h, 0, sizeof *h);
    h->kind = SBX_RUNWAY;
    h->surf = surf;
    copy_str(h->name, sizeof h->name, rw_name(q->g, surf, 0));
    return 0;
}

typedef struct {
    uint32_t p;
    unsigned layer;
} passed;

/* Nobody named what it taxies on there: it holds short of runways. */
static int own_choice(const layer *l) { return l->any || l->unsaid; }

/* The corners of the way found, the names on it, and the runways. */
static int trace(planner *q, search *s, const begin *b)
{
    const net *g = s->g;
    corners *out = &q->out->c;
    passed *v = NULL;
    size_t n = 0, cap = 0, i;
    unsigned k = s->end_layer, seed;
    uint32_t at = s->end;
    double ft = 0.0;
    int rc = -1;
    for (;;) {
        const place *x = &s->l[k].v[at];
        int m;
        if (n + 2u > cap) {
            passed *t;
            cap = cap ? cap * 2u : 64u;
            t = n > MAX_CORNERS ? NULL : realloc(v, cap * sizeof *v);
            if (t == NULL) {
                out->err = n > MAX_CORNERS ? LIST_TOO_LONG : LIST_NO_MEMORY;
                goto out;
            }
            v = t;
        }
        for (m = 0; m < 2; m++) {
            uint32_t p = m == 0 ? point_of(&s->l[k], at) : x->via;
            if (p == NONE || (n > 0 && v[n - 1u].p == p))
                continue; /* the same point in the next layer */
            v[n].p = p;
            v[n++].layer = k;
        }
        if (x->how == SEED || x->how == NOWHERE)
            break;
        if (x->how == BEFORE)
            k--;
        at = x->from;
    }
    seed = s->l[k].v[at].from;
    if (s->end_goal >= 0 || (n == 1 && s->on.n > 0)) { /* it does not get as far as that point */
        for (i = 1; i < n; i++)
            v[i - 1u] = v[i];
        n--;
    }
    if (b->line >= 0.0 && s->seed[seed].led) { /* straight back along the line that leads out */
        corner_add(out, b->p, -1);
        if (sbx_xy_dist(s->seed[seed].lead, s->seed[seed].q) > 3.0)
            corner_add(out, s->seed[seed].lead, -1);
    }
    corner_add(out, s->seed[seed].q, n > 0 ? g->surf[v[n - 1u].p] : g->surf[s->seed[seed].a]);
    if (own_choice(&s->l[k]) && crossed(g, b->p, s->seed[seed].q, s->work) >= 0 &&
        hold_short(q, crossed(g, b->p, s->seed[seed].q, s->work)) != 0)
        goto out;
    for (i = n; i-- > 0;) {
        uint32_t a = v[i].p;
        int f = g->surf[a];
        /* what it passed: names and runways */
        if (i + 1u < n) {
            uint32_t z = v[i + 1u].p;
            const layer *l = &s->l[v[i].layer];
            int rw = own_choice(l) ? enters(s, z, a) : -1;
            ft = g->head[g->surf[z]] == g->head[f] ? ft + sbx_xy_dist(g->p[z], g->p[a]) : 0.0;
            if (l->any && ft > 60.0 && f != q->r->rw_surf) /* the runway it has landed on needs no name */
                show(q->out, g->apt->s[f].name);
            if (rw >= 0 && g->rw[rw].surf != s->dep && g->rw[rw].surf != s->on_rw && hold_short(q, rw) != 0)
                goto out;
        } else if (own_choice(&s->l[v[i].layer])) {
            int rw = enters_from(s, s->seed[seed].q, a, 0);
            if (s->l[v[i].layer].any && sbx_xy_dist(s->seed[seed].q, g->p[a]) > 60.0 && f != q->r->rw_surf)
                show(q->out, g->apt->s[f].name);
            if (rw >= 0 && g->rw[rw].surf != s->dep && g->rw[rw].surf != s->on_rw && hold_short(q, rw) != 0)
                goto out;
        }
        if (!s->l[v[i].layer].any && (g->apt->s[f].kind != SBX_RUNWAY || (int)f != s->dep)) {
            unsigned j;
            for (j = 0; j < q->w->n && q->w->st[j].surf != g->head[f]; j++) {}
            if (j < q->w->n)
                show(q->out, q->w->st[j].name);
        }
    }
    for (i = n; i-- > 0;) {
        uint32_t a = v[i].p;
        if (i > 0 && g->surf[v[i - 1u].p] != g->surf[a]) {
            /* over to another surface: the two points are one corner */
            uint32_t c = v[i - 1u].p;
            xy before = out->n > 0 ? out->v[out->n - 1].p : b->p, after = g->p[c];
            int have_after = 0;
            if (i >= 2 && g->surf[v[i - 2u].p] == g->surf[c]) {
                after = g->p[v[i - 2u].p];
                have_after = 1;
            } else if (i == 1 && s->end_goal >= 0) {
                after = s->goal[s->end_goal].q;
                have_after = 1;
            } else if (i == 1 && s->on.n > 0) {
                after = s->on.v[0].p;
                have_after = sbx_xy_dist(after, g->p[c]) > 1.0;
            } else if (i == 1 && g->apt->s[g->surf[c]].kind == SBX_RUNWAY) {
                const net_rwy *rw = net_runway(g, g->surf[c]);
                if (rw != NULL) {
                    after = xy_go(g->p[c], rw->course, 500.0);
                    have_after = 1;
                }
            }
            corner_add(out, surfaces_meet(&before, g->p[a], g->p[c], have_after ? &after : NULL), g->surf[c]);
            i--;
            continue;
        }
        corner_add(out, g->p[a], g->surf[a]);
    }
    if (s->end_goal >= 0) {
        const foot *t = &s->goal[s->end_goal];
        corner_add(out, t->q, g->surf[t->a]);
        q->out->led = t->led;
        q->out->lead = t->lead;
        if (own_choice(&s->l[s->end_layer]) && out->n >= 2) {
            int rw = n > 0 ? enters_from(s, t->q, v[0].p, 1) : -1;
            if (s->l[s->end_layer].any && sbx_xy_dist(out->v[out->n - 2].p, t->q) > 60.0)
                show(q->out, g->apt->s[g->surf[t->a]].name);
            if (rw >= 0 && g->rw[rw].surf != s->on_rw && hold_short(q, rw) != 0)
                goto out;
        }
    }
    for (i = 0; i < s->on.n; i++)
        corner_add(out, s->on.v[i].p, s->on.v[i].surf);
    rc = out->err || s->on.err ? -1 : 0;
out:
    free(v);
    return rc;
}

/* From a runway straight over the grass to a stand: only where no taxiway leads there, and not at all while it rolls. */
static void over_grass(search *s)
{
    const net *g = s->g;
    unsigned i, n = 0, taxiways = 0;
    for (i = 0; i < s->ngoal; i++)
        taxiways += g->apt->s[g->surf[s->goal[i].a]].kind == SBX_TAXIWAY;
    for (i = 0; i < s->ngoal; i++) {
        foot f = s->goal[i];
        if (taxiways > 0 && g->apt->s[g->surf[f.a]].kind == SBX_RUNWAY) {
            if (s->rolling)
                continue;
            f.cost += GRASS_COST;
        }
        s->goal[n++] = f;
    }
    s->ngoal = n;
}

/* LINK5, EXIT2: what an airport made from X-Plane's data calls a taxiway that has no name (aptconv.c). */
static int is_connector(const char *name)
{
    if (strncmp(name, "LINK", 4) != 0 && strncmp(name, "EXIT", 4) != 0)
        return 0;
    for (name += 4; *name >= '0' && *name <= '9'; name++) {}
    return *name == '\0';
}

/* Between these two names, from o->via[i] on, there are only taxiways that nobody can name: nothing to tell. */
static int only_connectors(const taxiroute *o, unsigned i, const char *one, const char *next)
{
    unsigned n = 0;
    for (; i < o->nvia && strcmp(o->via[i], one) != 0; i++) {}
    for (i++; i < o->nvia && is_connector(o->via[i]); i++)
        n++;
    return n > 0 && i < o->nvia && strcmp(o->via[i], next) == 0;
}

#define PUSH_ON_FT 60.0    /* a place that is no farther from a taxiway is on it: a push back ends there */

/* The names st[0..n) between a place and an end. end NULL: the last name is the end of the way.
 * Returns 0, or -1 with the reason in err; with work used up 0, and nothing is found. */
static int leg(planner *q, const begin *b, const rstep *st, unsigned n, const rstep *end)
{
    const net *g = q->g;
    const wayreq *r = q->r;
    search s;
    const char *names[SBX_TAXI_MAX_STEPS + 2u];
    int heads[SBX_TAXI_MAX_STEPS + 2u], rc = -1, auto_ok = !r->strict, unsaid = 0, tail = end != NULL && end->kind != SBX_RUNWAY;
    unsigned nh = 0, k, i, gaps = 0, skipped = 0, shown;
    unsigned char gap[SBX_TAXI_MAX_STEPS + 2u];
    foot straight;
    double straight_cost = FAR;
    memset(&s, 0, sizeof s);
    memset(&straight, 0, sizeof straight);
    s.g = g;
    s.work = q->work;
    s.dep = s.on_rw = -1;
    s.best = FAR;
    s.end_goal = -1;
    if (end != NULL && end->kind == SBX_RUNWAY) {
        if (rw_view(g, end->surf, end->end, &s.depv) != 0) {
            copy_str(q->err, q->cap, TL(q->lang, sweatbox_route_invalid_runway));
            return -1;
        }
        s.dep = end->surf;
    }
    s.rolling = b->surf >= 0 && b->surf == r->surf && b->surf == r->rw_surf && r->v > 30.0 &&
                rw_view(g, r->rw_surf, r->rw_end, &s.rv) == 0;
    if (s.rolling) {
        s.umin = rw_u(&s.rv, b->p);
        s.need = (r->v * r->v - 30.0 * 30.0) / (2.0 * 5.5) + 60.0;
    }
    if (b->surf >= 0 && g->apt->s[b->surf].kind == SBX_RUNWAY)
        s.on_rw = b->surf;
    /* the layers by name: where it is, then what was said */
    if (b->surf >= 0 && (n == 0 || g->head[b->surf] != st[0].surf)) {
        heads[nh] = g->head[b->surf];
        names[nh++] = g->apt->s[heads[0]].name;
        unsaid = auto_ok && g->apt->s[b->surf].kind == SBX_TAXIWAY;
    }
    for (k = 0; k < n; k++) {
        heads[nh] = st[k].surf;
        names[nh++] = st[k].name;
    }
    if (s.dep >= 0) {
        heads[nh] = s.dep;
        names[nh++] = end->name;
    }
    for (k = 0; k < nh; k++)
        if (g->hcount[heads[k]] < 2) {
            text_snprintf(q->err, q->cap, TL(q->lang, sweatbox_route_short_taxiway), g->apt->s[heads[k]].name);
            return -1;
        }
    /* and where it has to find something between them */
    gap[0] = auto_ok && b->surf < 0;
    gaps += gap[0];
    for (k = 1; k < nh; k++) {
        gap[k] = !do_meet(g, heads[k - 1u], heads[k], q->work);
        if (gap[k] && !auto_ok) {
            if (k == 1 && b->surf >= 0 && nh > n + (s.dep >= 0))
                text_snprintf(q->err, q->cap, TL(q->lang, sweatbox_route_first_step), names[0], names[1]);
            else
                text_snprintf(q->err, q->cap, TL(q->lang, sweatbox_route_no_crossing), names[k - 1u], names[k]);
            return -1;
        }
        gaps += gap[k];
    }
    if (q->out->c.n == 0 && b->surf >= 0)
        q->out->loose = n == 0 ? nh == 1 : nh > n + (s.dep >= 0) && gap[1];
    if (*q->work < 0)
        return 0;
    s.room = nh + gaps + 2u;
    s.l = calloc(s.room, sizeof *s.l);
    if (s.l == NULL)
        goto nomem;
    if (gaps > 0 || unsaid || (tail && auto_ok) || (r->kind == W_PUSH && end == NULL && n == 0)) {
        s.in = malloc((g->np + 1u) * sizeof *s.in);
        s.over = malloc((g->np + 1u) * sizeof *s.over);
        if (s.in == NULL || s.over == NULL)
            goto nomem;
        for (i = 0; i < g->np; i++)
            s.in[i] = s.over[i] = -2;
    }
    /* the places where a stand or a point is reached */
    if (tail) {
        xy at = end->kind == SBX_PARKING ? g->p[g->first[end->surf]] : end->at;
        double stand = end->kind == SBX_PARKING && g->apt->s[end->surf].have_heading ? sbx_norm360(g->apt->s[end->surf].heading) : -1.0;
        int here = r->kind == W_PUSH && n > 0; /* on the taxiway that was said, and no other */
        if (nh > 0 && stand >= 0.0)
            s.ngoal = stand_feet(g, at, stand, heads[nh - 1u], s.goal, 0, q->work);
        if (nh > 0 && s.ngoal == 0) {
            s.goal[0] = nearest_foot(g, heads[nh - 1u], -1, at, q->work);
            s.goal[0].cost = off_cost(s.goal[0].off);
            s.ngoal = 1;
        }
        here = here && (end->kind != STEP_POINT || s.goal[0].off <= PUSH_ON_FT); /* else it is on another one, farther on */
        if (auto_ok && !here)
            s.ngoal = stand >= 0.0 ? stand_feet(g, at, stand, -1, s.goal, s.ngoal, q->work)
                                   : feet_around(g, at, stand, s.goal, s.ngoal, q->work);
        if (end->kind == SBX_PARKING && r->kind != W_PUSH)
            over_grass(&s);
        if (r->kind == W_PUSH && !here && end->kind == STEP_POINT) { /* on the taxiway that is there, not on another one beside it */
            for (k = 0, i = 0; k < s.ngoal; k++)
                if (s.goal[k].off <= PUSH_ON_FT)
                    s.goal[i++] = s.goal[k];
            s.ngoal = i;
            if (i == 0) {
                copy_str(q->err, q->cap, TL(q->lang, sweatbox_route_push_beside));
                goto out;
            }
        }
        for (k = 0; k < s.ngoal; k++)
            s.longest = fmax(s.longest, sbx_xy_dist(g->p[s.goal[k].a], g->p[s.goal[k].a + 1u]));
    }
    if (r->kind == W_PUSH && end == NULL && n == 0)
        nh = 0; /* onto any of them */
    for (k = 0; k < nh || (k == nh && ((tail && auto_ok) || (nh == 0 && end == NULL))); k++) {
        int named = k < nh, goals;
        layer *l;
        if (!named || gap[k]) {
            l = layer_add(&s, 1, -1);
            if (s.nomem)
                goto nomem;
            if (*q->work < 0)
                goto done;
            if (s.nl == 1) {
                foot f[FEET_MAX + 2u];
                unsigned m = b->line >= 0.0 ? feet_behind(g, b->p, b->line, -1, f, q->work) : 0;
                if (m == 0)
                    m = feet_around(g, b->p, b->stand, f, 0, q->work);
                for (i = 0; i < m; i++)
                    plant(&s, l, &f[i], b);
            } else
                (void)onward(&s, s.nl - 2u);
            goals = tail && !named;
            {
                layer next;
                memset(&next, 0, sizeof next);
                next.head = named ? heads[k] : -1;
                spread(&s, s.nl - 1u, named ? &next : NULL, goals);
            }
            if (s.nomem)
                goto nomem;
            if (*q->work < 0)
                goto done;
            if (!named)
                break;
        }
        l = layer_add(&s, 0, heads[k]);
        if (s.nomem)
            goto nomem;
        if (*q->work < 0)
            goto done;
        l->unsaid = k == 0 && unsaid;
        if (k == 0 && b->line >= 0.0) { /* tail first: from the line that leads out of the stand. Before the others, which come there too */
            foot f[FEET_MAX + 2u];
            unsigned m = feet_behind(g, b->p, b->line, heads[0], f, q->work);
            for (i = 0; i < m; i++)
                plant(&s, l, &f[i], b);
        }
        if (s.nl > 1)
            (void)onward(&s, s.nl - 2u);
        if (k == 0 && b->line < 0.0) { /* onto it from where it is */
            foot f = nearest_foot(g, heads[0], b->surf >= 0 && g->head[b->surf] == heads[0] ? b->surf : -1, b->p, q->work);
            f.cost = off_cost(f.off);
            if (heads[0] == s.dep) {
                straight = f;
                straight_cost = f.cost + 1000.0 + FULL_COST * fmax(0.0, rw_u(&s.depv, f.q));
            } else
                plant(&s, l, &f, b);
        }
        if (k > 1 && !skipped && !r->strict && b->surf >= 0 && g->head[b->surf] == heads[k] && heads[k] != s.dep) {
            foot f = nearest_foot(g, heads[k], b->surf, b->p, q->work);
            f.cost = SKIP_COST;
            plant(&s, l, &f, b);
            skipped = 1;
        }
        if (*q->work < 0)
            goto done;
        if (s.h.n == 0 && heads[k] != s.dep) {
            if (s.rolling && s.nl == 2)
                text_snprintf(q->err, q->cap, TL(q->lang, sweatbox_route_behind), names[k]);
            else
                text_snprintf(q->err, q->cap, TL(q->lang, sweatbox_route_unreachable), names[k]);
            goto out;
        }
        if (heads[k] == s.dep && k + 1u == nh) {
            s.h.n = 0;
            break; /* the first contact with the departure runway is the end */
        }
        spread(&s, s.nl - 1u, NULL, tail && k + 1u == nh);
        if (s.nomem)
            goto nomem;
        if (*q->work < 0)
            goto done;
    }
    if (s.dep >= 0)
        cheapest(&s);
    else if (!tail && r->kind == W_PUSH) {
        push_end(&s, sbx_type_like(r->type, 'J', 'L'), q->w->nose);
        if (s.nomem || s.on.err == LIST_NO_MEMORY)
            goto nomem;
        if (*q->work < 0)
            goto done;
        if (s.best >= FAR) {
            if (nh > 0)
                text_snprintf(q->err, q->cap, TL(q->lang, sweatbox_route_push_room), names[nh - 1u]);
            else
                copy_str(q->err, q->cap, TL(q->lang, sweatbox_route_push_nowhere));
            goto out;
        }
    } else if (!tail)
        last_end(&s, q->w);
    if (s.dep >= 0 && straight_cost < s.best) {
        double u = rw_u(&s.depv, straight.q);
        corner_add(&q->out->c, rw_at(&s.depv, clampd(u, 0.0, s.depv.len), 0.0), s.dep);
        rc = q->out->c.err ? -1 : 0;
        goto out;
    }
    if (s.best >= FAR && nh == 0) { /* no taxiways at this airport */
        q->out->straight = end->kind == SBX_PARKING;
        corner_add(&q->out->c, b->p, -1);
        if (q->out->straight)
            corner_add(&q->out->c, g->p[g->first[end->surf]], -1);
        goto done;
    }
    if (s.best >= FAR) {
        if (s.rolling && s.nl == 2 && s.dep >= 0)
            text_snprintf(q->err, q->cap, TL(q->lang, sweatbox_route_behind), end->name);
        else
            text_snprintf(q->err, q->cap, TL(q->lang, sweatbox_route_unreachable), end != NULL && end->kind != STEP_POINT ? end->name : nh > 0 ? names[nh - 1u] : "");
        goto out;
    }
    q->err[0] = '\0';
    shown = q->out->nvia > 0 ? q->out->nvia - 1u : 0;
    if (trace(q, &s, b) != 0) {
        if (q->err[0] != '\0')
            goto out;
        if (q->out->c.err == 0)
            q->out->c.err = LIST_NO_MEMORY;
        rc = 0; /* the caller says so */
        goto out;
    }
    if (r->kind == W_PUSH && end == NULL)
        show(q->out, g->apt->s[g->surf[point_of(&s.l[s.end_layer], s.end)]].name);
    else if (r->kind == W_PUSH && n > 0 && (s.end_goal < 0 || g->head[g->surf[s.goal[s.end_goal].a]] == heads[nh - 1u])) /* or farther on */
        show(q->out, names[nh - 1u]);
    /* what was said and does not meet: whoever said it should know */
    for (k = 1; k < nh; k++)
        if (gap[k] && k < nh - (s.dep >= 0) && k >= nh - n - (s.dep >= 0) + 1u && q->out->gap[0][0] == '\0' &&
            !only_connectors(q->out, shown, names[k - 1u], names[k])) {
            copy_str(q->out->gap[0], sizeof q->out->gap[0], names[k - 1u]);
            copy_str(q->out->gap[1], sizeof q->out->gap[1], names[k]);
        }
done:
    rc = 0;
    goto out;
nomem:
    copy_str(q->err, q->cap, TL(q->lang, sweatbox_load_no_memory));
out:
    search_free(&s);
    return rc;
}

/* ---- the whole way ---------------------------------------------------------- */

static int on_stand(const net *g, xy p)
{
    net_iter it;
    uint32_t k;
    net_look(&it, p, p, 60.0, 1u << SBX_PARKING, NULL);
    while (net_next(g, &it, &k))
        if (sbx_xy_dist(p, g->p[k]) < 60.0)
            return 1;
    return 0;
}

void route_free(taxiroute *o)
{
    free(o->c.v);
    memset(o, 0, sizeof *o);
}

/* round: what it costs to begin with turning round. */
static int find_with(const net *g, const wayreq *r, rwords *w, double round, taxiroute *o, long *work, text_lang lang, char *err, size_t cap)
{
    const sbx_type *t = sbx_type_like(r->type, 'J', 'L');
    const rstep *last = &w->st[w->n > 0 ? w->n - 1u : 0];
    planner q;
    begin b;
    unsigned at = 0;
    memset(o, 0, sizeof *o);
    memset(&q, 0, sizeof q);
    q.g = g;
    q.r = r;
    q.w = w;
    q.work = work;
    q.lang = lang;
    q.err = err;
    q.cap = cap;
    q.out = o;
    b.p = r->from.p;
    b.h = r->from.h;
    b.surf = r->surf;
    b.know_h = r->surf >= 0 && !r->parked && !r->any_heading;
    b.round = round;
    b.stand = r->parked && !r->any_heading && (t->engine == 'J' || t->engine == 'T') && t->weight != 'S' && on_stand(g, b.p) ? r->from.h : -1.0;
    b.line = r->kind == W_PUSH && r->surf < 0 ? sbx_norm360(r->from.h + 180.0) : -1.0;
    while ((at < w->n || (at == 0 && r->kind == W_PUSH)) && *work >= 0 && o->c.err == 0) {
        unsigned n = 0;
        const rstep *end = NULL;
        while (at + n < w->n && w->st[at + n].kind != STEP_POINT && w->st[at + n].kind != SBX_PARKING &&
               !(at + n + 1u == w->n && w->st[at + n].kind == SBX_RUNWAY))
            n++;
        if (at + n < w->n)
            end = &w->st[at + n];
        if (r->kind == W_PUSH) { /* from place to place on the taxiways, never straight there */
            size_t k;
            if (leg(&q, &b, &w->st[at], n, end) != 0)
                return -1;
            if (*work < 0)
                return 0;
            if (o->c.err != 0 || end == NULL)
                break;
            k = o->c.n;
            if (end->kind == STEP_POINT && (k == 0 || sbx_xy_dist(o->c.v[k - 1u].p, end->at) > PUSH_ON_FT)) {
                copy_str(err, cap, TL(lang, sweatbox_route_push_beside));
                return -1;
            }
            b.know_h = k >= 2u && sbx_xy_dist(o->c.v[k - 2u].p, o->c.v[k - 1u].p) > 1.0;
            if (b.know_h)
                b.h = xy_bearing(o->c.v[k - 2u].p, o->c.v[k - 1u].p);
            b.p = o->c.v[k - 1u].p;
            b.surf = o->c.v[k - 1u].surf;
            b.stand = b.line = -1.0;
            at += n + 1u;
            continue;
        }
        if (n == 0 && end != NULL && end->kind == STEP_POINT) { /* straight there */
            if (o->c.n == 0) {
                corner_add(&o->c, b.p, b.surf);
                o->by_points = 1;
                o->first = end->at;
            }
            corner_add(&o->c, end->at, -1);
            if (at > 0 && o->c.n >= 2u)
                o->c.v[o->c.n - 2u].surf = -1;
            o->npoint++;
        } else if (n == 0 && end != NULL && end->kind == SBX_PARKING && b.surf < 0 &&
                   (r->strict || sbx_xy_dist(b.p, g->p[g->first[end->surf]]) < 500.0)) {
            if (o->c.n == 0) {
                o->straight = 1; /* from one stand to the next */
                corner_add(&o->c, b.p, -1);
                corner_add(&o->c, g->p[g->first[end->surf]], -1);
            } /* else it turns onto the stand from the last point */
        } else if (n == 0 && end != NULL && end->kind == SBX_RUNWAY && b.surf == end->surf) {
            rwview rv; /* it is on it: lines up */
            if (rw_view(g, end->surf, end->end, &rv) != 0) {
                copy_str(err, cap, TL(lang, sweatbox_route_invalid_runway));
                return -1;
            }
            corner_add(&o->c, rw_at(&rv, clampd(rw_u(&rv, b.p), 0.0, rv.len), 0.0), end->surf);
        } else {
            if (leg(&q, &b, &w->st[at], n, end) != 0)
                return -1;
            if (*work < 0)
                return 0;
            if (at == 0 && r->any_heading && o->c.n > 0 && sbx_xy_dist(o->c.v[0].p, b.p) > 3.0) {
                corner_add(&o->c, b.p, -1); /* the preview begins where the aircraft would stand */
                if (o->c.err == 0) {
                    memmove(&o->c.v[1], &o->c.v[0], (o->c.n - 1u) * sizeof o->c.v[0]);
                    o->c.v[0].p = b.p;
                    o->c.v[0].surf = -1;
                }
            }
            if (end != NULL && end->kind == STEP_POINT) {
                if (o->c.err == 0 && o->c.n > 0)
                    o->c.v[o->c.n - 1u].surf = -1;
                corner_add(&o->c, end->at, -1);
                o->npoint++;
            }
        }
        if (o->c.err != 0)
            break;
        if (end == NULL)
            break;
        if (end->kind == STEP_POINT) {
            b.know_h = o->c.n >= 2u && sbx_xy_dist(o->c.v[o->c.n - 2u].p, end->at) > 1.0;
            if (b.know_h)
                b.h = xy_bearing(o->c.v[o->c.n - 2u].p, end->at);
            b.p = end->at;
            b.surf = -1;
            b.stand = -1.0;
            show(o, "");      /* a point among the names */
        }
        at += n + 1u;
    }
    if (r->kind != W_PUSH && o->c.err == 0 && last->kind == SBX_RUNWAY && o->c.n > 0) {
        rwview rv;
        double u;
        if (rw_view(g, last->surf, last->end, &rv) != 0) {
            copy_str(err, cap, TL(lang, sweatbox_route_invalid_runway));
            return -1;
        }
        u = rw_u(&rv, o->c.v[o->c.n - 1u].p);
        if (o->c.n > 1u)
            o->c.v[o->c.n - 1u].p = rw_at(&rv, u, 0.0);
        o->c.v[o->c.n - 1u].surf = last->surf;
        corner_add(&o->c, rw_at(&rv, fmax(u, 0.0) + 90.0 + t->length_ft, 0.0), last->surf);
    } else if (o->c.err == 0 && last->kind == SBX_PARKING && !o->straight && r->kind != W_PUSH) {
        if (o->c.n > 0)
            o->c.v[o->c.n - 1u].surf = -1;
        if (!g->apt->s[last->surf].have_heading)
            corner_add(&o->c, g->p[g->first[last->surf]], -1);
    }
    return 0;
}

/* Does it soon lead onto a runway that is not where it goes? */
static int over_runway(const net *g, const taxiroute *o, int to, long *work)
{
    double ft = 0.0;
    size_t i;
    for (i = 0; i + 1u < o->c.n && ft < 3000.0; i++) {
        int at = pavement_at(g, o->c.v[i + 1u].p, work), over = crossed(g, o->c.v[i].p, o->c.v[i + 1u].p, work);
        if ((at >= 0 && g->rw[at].surf != to) || (over >= 0 && g->rw[over].surf != to))
            return 1;
        ft += sbx_xy_dist(o->c.v[i].p, o->c.v[i + 1u].p);
    }
    return 0;
}

/* What turns in a wide circle has to go over the grass for it: rather a long way round. But not round over a runway, which
 * nobody has cleared it for: then it turns round where it is as if it were a small one. */
int route_find(const net *g, const wayreq *r, rwords *w, taxiroute *o, long *work, text_lang lang, char *err, size_t cap)
{
    int to = w->n > 0 && w->st[w->n - 1u].kind == SBX_RUNWAY ? w->st[w->n - 1u].surf : -1;
    double wide = WIDE_COST * fmax(0.0, 2.0 * turn_radius_ft(sbx_type_like(r->type, 'J', 'L')) - 75.0);
    rwords was = *w;
    long before = *work;
    int rc = find_with(g, r, w, ROUND_COST + wide, o, work, lang, err, cap);
    if (rc != 0 || wide <= 0.0 || o->c.err != 0 || *work < 2 * (before - *work) ||
        !over_runway(g, o, to, work))
        return rc;
    route_free(o);
    *w = was;
    return find_with(g, r, w, ROUND_COST, o, work, lang, err, cap);
}

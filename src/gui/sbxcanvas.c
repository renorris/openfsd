/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox's map: see sbxcanvas.h. */
#include "gui/sbxcanvas.h"
#include "gui/sbxroute.h"
#include "gui/sbxsign.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gui/geo.h"
#include "text/gui.h"

#define PI 3.14159265358979323846
#define RAD (PI / 180.0)
#define CLICK_MOVE 4.0f   /* units a press may move and still be a click */
#define TWICE_S 0.4
#define GLIDE_S 0.35       /* so long the map takes to where it is sent */
#define COAST_FT (950.0 * SBV_FT_PER_NM)
#define EARTH_FT (180.0 / PI * 60.0 * SBV_FT_PER_NM)
#define RUNWAY_FT 150.0   /* widths of an airport that does not say */
#define TAXIWAY_FT 75.0
#define RUNWAY_PRIO 40
#define HERE_PRIO 35      /* the name of what the mouse is on: always there */
#define CODE_PRIO 240      /* one of several: they stay where they are while aircraft go by. After what must be seen */
#define PLACE_PRIO 130    /* the airport seen from far away: before the names of fixes and navaids round it */
#define SMALL_AIRPORT 200.0 /* units on the screen: only below it an airport shows its name for want of room */
#define THIN_AIRPORT 400.0  /* one of several, so small: without what is hardly seen, but would be drawn at each */
#define RING_SEVERAL 44.0 /* so small one of several is a ring: aircraft, 16 units each, would lie over all of it */
#define RING_AIRPORT 22.0  /* and below that it is a ring */
#define MINOR_FT 7000.0    /* an airport with no longer runway, and nobody there, */
#define MINOR_NM 150.0     /* is not on a map that is farther across */
#define NEAR_FT 1e5        /* 16 nm: an airport that moved by less is still at the same place */
#define JUMP_NM 40.0       /* farther than that, and more than JUMP_VIEWS windows, the map does not glide: it is there */
#define JUMP_VIEWS 3.0
#define BY_NM 30.0         /* somebody looks at an approach to the airport that is this near, */
#define MUCH_NM 5.0        /* and so much nearer than the one that the map was at */
#define LOD_MARKS 0.045    /* edges and centre lines of runways, wide and narrow ones alike */
#define GAP 5.0f          /* between a symbol and its name: more than sbv_place keeps free around a new one */
#define NOWHERE -1e9f     /* a place that cannot be had */
#define EDGE 60.0         /* what is drawn around the view: symbols reach into it */
#define OWN (1ull << 48)  /* keys of the airports' own names: their kind from bit 40 on, which airport from bit 52 on */
#define KEY_KIND(k) ((k) >> 40 & 0xffu)
#define KEY_AIRPORT(k) ((int)((k) >> 52))
enum { KEY_RUNWAY = 1, KEY_TAXIWAY, KEY_STAND, KEY_HOLD, KEY_AIRPORT_NAME };

/* Below these (units per foot) a thing is not drawn. */
#define LOD_AIRPORT 0.0016  /* less: one symbol for all of it */
#define LOD_TAXIWAY 0.0035
#define LOD_CENTRE 0.05
#define LOD_STAND 0.022
#define LOD_TAXI_NAME 0.011
#define LOD_STAND_NAME 0.07
#define LOD_HOLD_NAME 0.11
#define LOD_PAINT 0.22
/* On a quiet map (SBC_SHOW_QUIET); the second one with SBC_SHOW_DETAIL. */
static const double LOD_QUIET_STAND[2] = {0.24, 0.06};      /* a stand's line and outline, before that a dot */
static const double LOD_QUIET_STAND_NAME[2] = {0.27, 0.12};
static const double LOD_QUIET_HOLD_NAME[2] = {0.42, 0.24};
#define SAME_NAME 260.0    /* units between two of the same name */
#define NAME_STEP 300.0    /* feet between the places where a taxiway's name can be */
#define CORRIDOR 90.0f     /* units before a runway's end where aircraft land and take off: its number is beside that */
#define CORRIDOR_HALF 9.0f
#define COAST_PPF 0.04      /* closer, the coastlines are too coarse to be right */

static const struct nk_color C_SEA = {15, 18, 23, 255};
static const struct nk_color C_COAST = {58, 78, 100, 255};
static const struct nk_color C_BORDER = {60, 60, 72, 255};
static const struct nk_color C_APRON = {38, 43, 51, 255};
static const struct nk_color C_TAXI = {50, 56, 66, 255};
static const struct nk_color C_NAME_BACK = {20, 23, 29, 220};
static const struct nk_color C_RUNWAY_NAME = {222, 228, 237, 255};
static const struct nk_color C_RUNWAY_BACK = {24, 29, 37, 235};
static const struct nk_color C_TAKEN = {196, 120, 74, 255};
static const struct nk_color C_SELECTED = {86, 166, 255, 255};
static const struct nk_color C_WRONG = {240, 92, 92, 255};

/* An airport to work on, and one that is the ground under aircraft: nothing of it is as bright as they are, or as a route. */
typedef struct {
    struct nk_color runway, paint, centre, hold, stand, stand_name, taxi_name, taxi_back;
} tones;
static const tones TONES[2] = {{{74, 80, 91, 255}, {205, 211, 220, 255}, {150, 128, 52, 255}, {226, 178, 60, 255},
                                {104, 122, 146, 255}, {146, 160, 180, 255}, {238, 200, 84, 255}, {20, 23, 29, 220}},
                               {{62, 68, 78, 255}, {146, 153, 165, 255}, {98, 90, 60, 255}, {150, 134, 84, 255},
                                {82, 95, 114, 255}, {124, 137, 156, 255}, {176, 160, 104, 255}, {38, 43, 51, 235}}};

/* ---- what is kept --------------------------------------------------------------------- */

typedef struct {
    sbx_kind kind;
    char name[SBX_NAME_MAX + 1], name2[SBX_NAME_MAX + 1];
    size_t first, n;       /* its points */
    sbv_box box;
    double length, width;  /* feet */
    int displaced[2];
    int have_dir;          /* stand: where the nose points; hold: along its taxiway */
    double own_dir, dir;   /* on the airport's own plane, and on the map's */
    char size;
    int hold;
    int mark;
} surf;

typedef struct {
    size_t tri, ntri;      /* indices of its triangles */
    size_t ring, nring;
    sbv_box box;
} pave;

typedef struct {
    uint32_t on;           /* the plane that its points are on (sbc.plane_no), 0: none yet */
    sbv_box box;
} coast;

typedef enum { I_LINE, I_LOOP, I_POLY, I_TRIS, I_RECT, I_TEXT, I_SIGN, I_DOTS } item_kind;
typedef struct {
    item_kind kind;
    struct nk_color col;
    float width;           /* a line's; a rectangle's rounding */
    float r;               /* of dots */
    size_t first, n;       /* points, or bytes of text */
    const struct nk_user_font *font;
    struct nk_color halo;  /* of a text */
    int32_t next;
} item;

typedef struct {
    uint64_t key;
    int must, nline;
    size_t text[SBC_TAG_LINES], tail[SBC_TAG_LINES]; /* tail: 0 none */
    struct nk_color col[SBC_TAG_LINES], tail_col[SBC_TAG_LINES], back, edge, halo;
    unsigned char bar[SBC_TAG_LINES];
    const struct nk_user_font *font;
    int less;
    int leader;
    float x, y, gap;       /* the place it belongs to */
    float far_out;
} tag;

typedef struct {
    uint64_t key;
    struct nk_rect r;
    float x, y;            /* the place it belongs to */
    int boxed;
} shown;

typedef struct {
    double x0, y0, x1, y1, half; /* on the screen */
} strip;

typedef struct {
    int surface;
    double ft;             /* where along it */
    double from;           /* it is there from so many units per foot on */
    int first;             /* of its name */
} name_at;

typedef struct {
    void *v;
    size_t n, cap;
} vec;

enum { NOT_SEEN = 0, AS_RING, AS_FIELD }; /* how an airport is drawn */

/* An airport. Its places are kept on a plane of its own, about its middle, and brought to the map's when it is drawn. */
typedef struct {
    int no;                /* the same as long as it is here: in the keys of its names */
    char icao[SBX_NAME_MAX + 1];
    uint32_t gen;          /* sbc_airport_put's; 0: from sbc_airport */
    int have;              /* its layout is here */
    sbx_apt *apt;          /* a copy (sbc_airport_put), and */
    sbr *ways;             /* the ways of that, once somebody asks */
    sbv_plane own;
    vec own_pt, own_rpt;
    sbv_box own_all;
    uint32_t on;           /* the map's plane that the following is on (sbc.plane_no), 0: none */
    vec pt;                /* sbv_xy: of all surfaces */
    vec cum;               /* double: feet from the first point of its surface */
    vec s;                 /* surf */
    sbv_box all;           /* on the map's plane at any time: nearly, until all of it is */
    uint64_t rings_hash;
    vec rpt;               /* sbv_xy: pavement */
    vec rfirst;            /* size_t: where each ring begins, and the end */
    vec pv;                /* pave */
    sbv_tris tri;
    vec names;             /* name_at: of taxiways, by name, those that come first when the map comes nearer first */
    int names_done;
    double longest;        /* runway, feet */
    /* from far away: sbc_ring */
    int ring;              /* it was called */
    sbx_pt ring_at;
    char below[64];
    int says, waiting, hollow; /* says: below is not NULL */
    /* this frame */
    int how;               /* NOT_SEEN ... */
    int whole;             /* all of it is in the view */
    struct nk_rect sign, name; /* the ring and its name in the window, w 0: not there */
    size_t item, nitem;    /* what the ring is made of (sbc.it) */
    int left_out;          /* there was no place for its name in the last frame, and nobody is there */
} field;

#define BLOCKS 16

struct sbc {
    sbv_plane plane;
    uint32_t plane_no;     /* another number: another plane */
    int have_plane;
    int several;           /* there is more than one airport, or was: the plane goes where the view goes. How they are drawn: MANY */
    int follows;           /* sbv_follow */
    sbv_view was;          /* the view at the end of the last sbc_begin, on this plane */
    uint32_t was_no;       /* which plane that is */
    int have_was;
    sbv_xy cells;          /* the place on the plane that the lines beside which labels go are counted from (sbv_lines_begin) */
    /* the airports, the first one first */
    field **port;
    size_t nport;
    field *about;          /* sbc_about; NULL: the one that the map is at */
    field *at;             /* and which that is */
    unsigned show;
    char lit[SBX_NAME_MAX + 1]; /* sbc_runway, and whose */
    const field *lit_of;
    struct nk_color lit_col;
    int under;             /* the stand or hold under the mouse on a quiet map, or -1; and whose */
    const field *under_of;
    /* the coast, on this plane */
    gg_map geo;
    int geo_state;         /* 0 not read, 1 there, -1 not to be had */
    struct nk_vec2 *cpt;   /* in feet, for each point of geo; and for each chunk */
    coast *cl;
    /* the view */
    sbv_view v;
    field *fitted;         /* it shows all of this airport and was not moved since */
    int keep_it;           /* sbc_keep: not fitted to its next area */
    int glide;             /* 1: it begins with the next frame, 2: it goes */
    sbv_xy glide_from, glide_to; /* the middle of the view */
    double glide_at;
    int placed;            /* the area is known */
    int asked;             /* before that: 1 sbc_look, 2 sbc_fit_points, to be done in the first frame */
    sbx_pt ask_at[2];
    double ask_nm;
    sbv_box seen;          /* the view with its edge, on the plane */
    /* the mouse */
    struct nk_rect block[BLOCKS];
    int nblock, nover; /* of this frame, of the last one */
    int held;              /* 0, 1 left, 2 another button */
    int grab, moved, was_down[2];
    float px, py, lx, ly;
    sbv_xy pressed;
    double clicked_s;
    float clicked_x, clicked_y;
    sbc_mouse m;
    int by_mouse;          /* it has moved the map in this frame, */
    int wheel;             /* and so its wheel has */
    /* the frame */
    struct nk_context *ctx;
    const gui_fonts *f;
    float scale;
    struct nk_rect area;
    vec it;                /* item */
    int32_t head[SBC_LAYERS], tail[SBC_LAYERS];
    vec dp;                /* struct nk_vec2 */
    vec text;              /* char */
    vec lab;               /* sbv_label */
    vec tags;              /* tag */
    vec shown;             /* shown: tags as drawn last */
    vec keep;              /* sbv_rect: what labels do not cover */
    vec sign;              /* sgn */
    vec beside;            /* sbv_xy, two for each piece of a flight's line */
    vec strip;             /* strip: runways, no place for other names */
    sbv_placer placer, numbers; /* the runways' numbers have their own: nothing else counts for them */
    size_t num_at, num_n;  /* which of lab they are */
    sbc_stats stat;
};

#define PT(a) ((sbv_xy *)(a)->pt.v)
#define CUM(a) ((double *)(a)->cum.v)
#define SURF(a) ((surf *)(a)->s.v)
#define QUIET(c) (((c)->show & SBC_SHOW_QUIET) != 0)
#define DETAIL(c) (((c)->show & SBC_SHOW_DETAIL) != 0)
#define TONE(c) (&TONES[QUIET(c)])
#define MANY(c) ((c)->nport > 1u)
#define DP(c) ((struct nk_vec2 *)(c)->dp.v)
#define ITEM(c) ((item *)(c)->it.v)

/* Room for `more` elements at the end: where they go (not counted yet), or NULL. */
static void *room(vec *a, size_t more, size_t each)
{
    if (a->n + more > a->cap) {
        size_t cap = a->cap ? a->cap : 64u;
        void *v;
        while (cap < a->n + more)
            cap *= 2u;
        v = realloc(a->v, cap * each);
        if (v == NULL)
            return NULL;
        a->v = v;
        a->cap = cap;
    }
    return a->v == NULL ? NULL : (char *)a->v + a->n * each;
}

static void drop(vec *a)
{
    free(a->v);
    memset(a, 0, sizeof *a);
}

sbc *sbc_new(void)
{
    sbc *c = calloc(1, sizeof *c);
    sbx_pt dub;
    if (c == NULL)
        return NULL;
    dub.lat = 53.42;
    dub.lon = -6.27;
    sbv_plane_at(&c->plane, dub);
    c->plane_no = 1;
    sbv_placer_init(&c->placer);
    sbv_placer_init(&c->numbers);
    c->show = SBC_SHOW_ALL;
    c->under = -1;
    c->v.ppf = 0.0025;
    c->v.w = 800.0f;
    c->v.h = 600.0f;
    c->clicked_s = -10.0;
    return c;
}

/* The layout goes, the airport stays. */
static void field_empty(field *a)
{
    drop(&a->own_pt);
    drop(&a->own_rpt);
    drop(&a->pt);
    drop(&a->cum);
    drop(&a->s);
    drop(&a->rpt);
    drop(&a->rfirst);
    drop(&a->pv);
    drop(&a->names);
    free(a->tri.v);
    memset(&a->tri, 0, sizeof a->tri);
    sbr_free(a->ways); /* they are of that copy */
    a->ways = NULL;
    if (a->apt != NULL)
        sbx_apt_free(a->apt);
    free(a->apt);
    a->apt = NULL;
    a->have = a->names_done = 0;
    a->rings_hash = 0;
    a->longest = 0.0;
}

static void forget(sbc *c, size_t i)
{
    field *a = c->port[i];
    c->about = c->about == a ? NULL : c->about;
    c->at = c->at == a ? NULL : c->at;
    c->lit_of = c->lit_of == a ? NULL : c->lit_of;
    c->under_of = c->under_of == a ? NULL : c->under_of;
    c->fitted = c->fitted == a ? NULL : c->fitted;
    field_empty(a);
    free(a);
    memmove(&c->port[i], &c->port[i + 1u], (c->nport - i - 1u) * sizeof c->port[0]);
    c->nport--;
}

void sbc_free(sbc *c)
{
    if (c == NULL)
        return;
    while (c->nport > 0)
        forget(c, c->nport - 1u);
    free(c->port);
    free(c->cpt);
    free(c->cl);
    drop(&c->it);
    drop(&c->dp);
    drop(&c->text);
    drop(&c->lab);
    drop(&c->tags);
    drop(&c->shown);
    drop(&c->keep);
    drop(&c->strip);
    drop(&c->sign);
    drop(&c->beside);
    gg_free(&c->geo);
    sbv_placer_free(&c->placer);
    sbv_placer_free(&c->numbers);
    free(c);
}

/* ---- the airports --------------------------------------------------------------------- */

static void box_none(sbv_box *b)
{
    b->x0 = b->y0 = HUGE_VAL;
    b->x1 = b->y1 = -HUGE_VAL;
}

static void box_add(sbv_box *b, sbv_xy p)
{
    b->x0 = p.x < b->x0 ? p.x : b->x0;
    b->y0 = p.y < b->y0 ? p.y : b->y0;
    b->x1 = p.x > b->x1 ? p.x : b->x1;
    b->y1 = p.y > b->y1 ? p.y : b->y1;
}

static int box_meets(const sbv_box *a, const sbv_box *b, double more)
{
    return a->x0 - more <= b->x1 && a->x1 + more >= b->x0 && a->y0 - more <= b->y1 && a->y1 + more >= b->y0;
}

static uint64_t rings_hash(const sbx_apt *a)
{
    uint64_t h = 1469598103934665603ull;
    size_t i, k;
    for (i = 0; i < a->nring; i++) {
        h = (h ^ (a->ring[i].npt * 2u + (a->ring[i].hole != 0))) * 1099511628211ull;
        for (k = 0; k < a->ring[i].npt; k++) {
            uint64_t u[2];
            memcpy(&u[0], &a->ring[i].pt[k].lat, 8);
            memcpy(&u[1], &a->ring[i].pt[k].lon, 8);
            h = (h ^ u[0] ^ u[0] >> 32) * 1099511628211ull;
            h = (h ^ u[1] ^ u[1] >> 29) * 1099511628211ull;
        }
    }
    return h;
}

static int set_rings(field *f, const sbx_apt *a)
{
    size_t i, k, j;
    f->own_rpt.n = f->rfirst.n = f->pv.n = f->tri.n = 0;
    for (i = 0; i < a->nring; i++) {
        sbv_xy *p = room(&f->own_rpt, a->ring[i].npt, sizeof *p);
        size_t *n = room(&f->rfirst, 2, sizeof *n);
        if (p == NULL || n == NULL)
            return -1;
        *n = f->own_rpt.n;
        f->rfirst.n++;
        for (k = 0; k < a->ring[i].npt; k++)
            p[k] = sbv_to(&f->own, a->ring[i].pt[k]);
        f->own_rpt.n += a->ring[i].npt;
        ((size_t *)f->rfirst.v)[f->rfirst.n] = f->own_rpt.n; /* the end, not counted */
    }
    for (i = 0; i < a->nring; i = j) { /* an outline and the holes after it */
        const size_t *n = f->rfirst.v;
        const sbv_xy *p = f->own_rpt.v;
        size_t *rel;
        pave *v = room(&f->pv, 1, sizeof *v);
        for (j = i + 1u; j < a->nring && a->ring[j].hole; j++)
            ;
        rel = malloc((j - i) * sizeof *rel);
        if (v == NULL || rel == NULL) {
            free(rel);
            return -1;
        }
        for (k = i; k < j; k++)
            rel[k - i] = n[k] - n[i];
        v->ring = i;
        v->nring = j - i;
        v->tri = f->tri.n;
        if (n[j] > n[i] && sbv_triangulate(p + n[i], n[j] - n[i], rel, j - i, &f->tri) != 0) {
            free(rel);
            return -1;
        }
        free(rel);
        for (k = v->tri; k < f->tri.n; k++)
            f->tri.v[k] += (uint32_t)n[i];
        v->ntri = f->tri.n - v->tri;
        f->pv.n++;
    }
    return 0;
}

/* The nearest runway or taxiway to a place, of `kind`: its index, or -1. */
static int nearest_line(const field *a, sbv_xy at, sbx_kind kind, double within, size_t *seg, double *t)
{
    size_t i, k;
    int best = -1;
    double d, u;
    for (i = 0; i < a->s.n; i++) {
        const surf *s = &SURF(a)[i];
        const sbv_xy *p = PT(a) + s->first;
        if (s->kind != kind || at.x < s->box.x0 - within || at.x > s->box.x1 + within ||
            at.y < s->box.y0 - within || at.y > s->box.y1 + within)
            continue;
        for (k = 0; k + 1u < s->n; k++) {
            d = sbv_dist(at, p[k], p[k + 1u], &u);
            if (d <= within) {
                within = d;
                best = (int)i;
                *seg = k;
                *t = u;
            }
        }
    }
    return best;
}

static double plane_dir(sbv_xy a, sbv_xy b)
{
    double d = atan2(b.x - a.x, b.y - a.y) / RAD;
    return d < 0.0 ? d + 360.0 : d;
}

static field *first_of(const sbc *c) { return c->nport > 0 ? c->port[0] : NULL; }
static field *at_of(const sbc *c) { return c->at != NULL ? c->at : first_of(c); }
static field *about_of(const sbc *c) { return c->about != NULL ? c->about : at_of(c); }

static field *named(const sbc *c, const char *icao)
{
    size_t i;
    for (i = 0; i < c->nport; i++)
        if (strcmp(c->port[i]->icao, icao) == 0)
            return c->port[i];
    return NULL;
}

/* "": the first one. */
static field *port_of(const sbc *c, const char *icao) { return icao == NULL || icao[0] == '\0' ? first_of(c) : named(c, icao); }

static int same_plane(const sbv_plane *a, const sbv_plane *b) { return a->lat0 == b->lat0 && a->lon0 == b->lon0; }

/* Where it is on the map's plane now: its box at once, and the rest when it is drawn (on_map). */
static void find_box(const sbc *c, field *a)
{
    const sbv_box *o = &a->own_all;
    sbv_turn t;
    int i;
    box_none(&a->all);
    if (!a->have) {
        if (a->ring)
            box_add(&a->all, sbv_to(&c->plane, a->ring_at));
        return;
    }
    if (same_plane(&a->own, &c->plane) || o->x0 > o->x1) {
        a->all = *o;
        return;
    }
    t = sbv_turn_of(&a->own, &c->plane);
    for (i = 0; i < 4; i++) {
        sbv_xy p;
        p.x = i & 1 ? o->x1 : o->x0;
        p.y = i & 2 ? o->y1 : o->y0;
        box_add(&a->all, sbv_turned(&t, p));
    }
}

static void on_map(sbc *c, field *a)
{
    const int same = same_plane(&a->own, &c->plane);
    const sbv_xy *from = a->own_pt.v, *ring = a->own_rpt.v;
    sbv_xy *to = a->rpt.v;
    sbv_turn t;
    double turned = 0.0;
    size_t i, k;
    if (!a->have || a->on == c->plane_no)
        return;
    memset(&t, 0, sizeof t);
    if (!same) {
        t = sbv_turn_of(&a->own, &c->plane);
        turned = atan2(t.xy, t.yy) / RAD;
    }
    box_none(&a->all);
    for (i = 0; i < a->s.n; i++) {
        surf *s = &SURF(a)[i];
        box_none(&s->box);
        for (k = s->first; k < s->first + s->n; k++) {
            PT(a)[k] = same ? from[k] : sbv_turned(&t, from[k]);
            box_add(&s->box, PT(a)[k]);
            box_add(&a->all, PT(a)[k]);
        }
        s->dir = same ? s->own_dir : fmod(s->own_dir + turned + 360.0, 360.0);
    }
    for (k = 0; k < a->rpt.n; k++)
        to[k] = same ? ring[k] : sbv_turned(&t, ring[k]);
    for (i = 0; i < a->pv.n; i++) {
        pave *v = &((pave *)a->pv.v)[i];
        const size_t *first = a->rfirst.v;
        box_none(&v->box);
        for (k = first[v->ring]; k < first[v->ring + 1u]; k++)
            box_add(&v->box, to[k]);
    }
    a->on = c->plane_no;
}

/* The map has another plane than `was`; what is at (x, y) in the window has stayed there, and c->v is about the new one already. */
static void replaned(sbc *c, const sbv_plane *was, double x, double y)
{
    const sbv_xy now = sbv_world(&c->v, x, y), old = sbv_to(was, sbv_from(&c->plane, now));
    size_t i;
    c->pressed = sbv_to(&c->plane, sbv_from(was, c->pressed));
    c->glide_from = sbv_to(&c->plane, sbv_from(was, c->glide_from));
    c->glide_to = sbv_to(&c->plane, sbv_from(was, c->glide_to));
    c->cells.x += now.x - old.x;
    c->cells.y += now.y - old.y;
    if (!c->several)
        c->cells.x = c->cells.y = 0.0;
    if (++c->plane_no == 0)
        c->plane_no = 1;
    for (i = 0; i < c->nport; i++)
        find_box(c, c->port[i]);
}

static void plane_about(sbc *c, const sbv_plane *to)
{
    const sbv_plane was = c->plane;
    const double x = (double)(c->v.x + c->v.w / 2.0f), y = (double)(c->v.y + c->v.h / 2.0f);
    c->plane = *to;
    c->have_plane = 1;
    sbv_move(&c->v, &was, to, x, y);
    replaned(c, &was, x, y);
}

static void plane_about_pt(sbc *c, sbx_pt at)
{
    sbv_plane to;
    sbv_plane_at(&to, at);
    plane_about(c, &to);
}

/* Of the box of everything, or a little around the only thing there is. An airport whose layout is not here: some miles around it. */
static void fit_all(sbc *c, field *a)
{
    sbv_box b;
    sbv_xy lo, hi;
    double grow;
    if (a == NULL || a->all.x0 > a->all.x1)
        return;
    if (c->several && a->have && !same_plane(&a->own, &c->plane))
        plane_about(c, &a->own);
    else if (c->several && !a->have)
        plane_about_pt(c, a->ring_at);
    b = a->all;
    grow = (a->have ? 2500.0 : 5.0 * SBV_FT_PER_NM) - (b.x1 - b.x0 > b.y1 - b.y0 ? b.x1 - b.x0 : b.y1 - b.y0);
    grow = grow > 0.0 ? grow / 2.0 : 0.0;
    lo.x = b.x0 - grow;
    lo.y = b.y0 - grow;
    hi.x = b.x1 + grow;
    hi.y = b.y1 + grow;
    sbv_fit(&c->v, lo, hi, 48.0);
    c->fitted = a;
    c->at = a;
    c->asked = 0;
    c->glide = 0;
}

/* The user, or somebody for them, moved it. */
static void by_hand(sbc *c)
{
    c->fitted = NULL;
    c->glide = 0;
}

/* The layout of an airport, on that plane. 0, or -1 (no memory): then it has none. */
static int fill(sbc *c, field *a, const sbx_apt *d, const sbv_plane *own)
{
    const uint64_t h = rings_hash(d);
    const int moved = !a->have || !same_plane(own, &a->own);
    size_t i, k;
    a->own = *own;
    a->names.n = 0;
    a->names_done = 0;
    a->on = 0;
    a->own_pt.n = a->pt.n = a->cum.n = a->s.n = 0;
    a->longest = 0.0;
    box_none(&a->own_all);
    for (i = 0; i < d->ns; i++) {
        const sbx_surface *q = &d->s[i];
        surf *s = room(&a->s, 1, sizeof *s);
        sbv_xy *p = room(&a->own_pt, q->npt, sizeof *p);
        double *u = room(&a->cum, q->npt, sizeof *u);
        if (s == NULL || p == NULL || u == NULL)
            goto none;
        memset(s, 0, sizeof *s);
        s->kind = q->kind;
        gw_copy(s->name, sizeof s->name, q->name);
        gw_copy(s->name2, sizeof s->name2, q->name2);
        s->first = a->own_pt.n;
        s->n = q->npt;
        box_none(&s->box);
        for (k = 0; k < q->npt; k++) {
            p[k] = sbv_to(own, q->pt[k]);
            u[k] = k == 0 ? 0.0 : u[k - 1u] + hypot(p[k].x - p[k - 1u].x, p[k].y - p[k - 1u].y);
            box_add(&s->box, p[k]);
            box_add(&a->own_all, p[k]);
        }
        s->length = q->npt ? u[q->npt - 1u] : 0.0;
        s->width = q->width_ft > 0.0 ? q->width_ft : q->kind == SBX_RUNWAY ? RUNWAY_FT : TAXIWAY_FT;
        a->longest = q->kind == SBX_RUNWAY && s->length > a->longest ? s->length : a->longest;
        if (q->have_displaced) {
            s->displaced[0] = q->displaced_ft[0];
            s->displaced[1] = q->displaced_ft[1];
        }
        s->size = q->size;
        s->hold = q->hold;
        if (q->kind == SBX_PARKING && q->have_heading && q->npt) {
            s->have_dir = 1;
            s->own_dir = sbv_heading(own, q->pt[0], q->heading);
        }
        a->own_pt.n += q->npt;
        a->cum.n += q->npt;
        a->s.n++;
    }
    if (room(&a->pt, a->own_pt.n + 1u, sizeof(sbv_xy)) == NULL)
        goto none;
    a->pt.n = a->own_pt.n;
    if (a->own_pt.n > 0)
        memcpy(a->pt.v, a->own_pt.v, a->own_pt.n * sizeof(sbv_xy));
    for (i = 0; i < a->s.n; i++) { /* a hold lies across its taxiway */
        surf *s = &SURF(a)[i];
        size_t seg = 0;
        double t = 0.0;
        int on;
        if (s->kind != SBX_HOLD || s->n == 0)
            continue;
        on = nearest_line(a, PT(a)[s->first], SBX_TAXIWAY, 2.0 * SBX_JOIN_FT, &seg, &t);
        if (on >= 0) {
            const surf *w = &SURF(a)[on];
            s->have_dir = 1;
            s->own_dir = plane_dir(PT(a)[w->first + seg], PT(a)[w->first + seg + 1u]);
            s->width = w->width;
        }
    }
    if (h != a->rings_hash || moved) {
        a->rpt.n = 0;
        if (set_rings(a, d) != 0 || room(&a->rpt, a->own_rpt.n + 1u, sizeof(sbv_xy)) == NULL)
            goto none;
        a->rpt.n = a->own_rpt.n;
        a->rings_hash = h;
    }
    a->have = 1;
    find_box(c, a);
    if (same_plane(own, &c->plane))
        on_map(c, a);
    return 0;
none:
    field_empty(a);
    find_box(c, a);
    return -1;
}

static field *port_new(sbc *c, const char *icao)
{
    field **v = realloc(c->port, (c->nport + 1u) * sizeof *v), *a = v != NULL ? calloc(1, sizeof *a) : NULL;
    size_t i;
    if (v != NULL)
        c->port = v;
    if (a == NULL)
        return NULL;
    gw_copy(a->icao, sizeof a->icao, icao);
    box_none(&a->all);
    for (i = 0; i < c->nport; i++) /* the first number that is free */
        if (c->port[i]->no == a->no) {
            a->no++;
            i = (size_t)-1;
        }
    c->port[c->nport++] = a;
    c->several |= c->nport > 1u;
    return a;
}

static int is_far(const sbv_plane *p, sbx_pt at)
{
    const sbv_xy d = sbv_to(p, at);
    return d.x * d.x + d.y * d.y > NEAR_FT * NEAR_FT;
}

int sbc_airport(sbc *c, const sbx_apt *d)
{
    field *a = first_of(c);
    const int other = d == NULL || a == NULL || !a->have || strcmp(a->icao, d->icao) != 0;
    int fit = other;
    sbv_plane own;
    sbx_pt mid;
    if (d == NULL) {
        while (c->nport > 0)
            forget(c, c->nport - 1u);
        c->several = c->follows = 0;
        return 0;
    }
    while (c->nport > (other ? 0u : 1u))
        forget(c, c->nport - 1u);
    if (other && (a = port_new(c, d->icao)) == NULL)
        return -1;
    own = other || !c->several ? c->plane : a->own;
    if (sbx_apt_centre(d, &mid) == 0) {
        if (c->several && !other) { /* the same one: the map stays where it is, on the plane that it has */
            if (is_far(&own, mid))
                sbv_plane_at(&own, mid);
        } else if (!c->have_plane || c->several || is_far(&c->plane, mid)) { /* another place */
            c->several = c->follows = 0;
            plane_about_pt(c, mid);
            own = c->plane;
            fit = 1;
        }
    }
    a->gen = 0;
    sbr_free(a->ways); /* they were of the copy */
    a->ways = NULL;
    if (a->apt != NULL)
        sbx_apt_free(a->apt);
    free(a->apt);
    a->apt = NULL;
    if (fill(c, a, d, &own) != 0)
        return -1;
    if (fit)
        fit_all(c, a);
    return 0;
}

int sbc_airport_put(sbc *c, const char *icao, const sbx_apt *d, uint32_t gen)
{
    field *a = named(c, icao);
    const int first = c->nport == 0, was = a != NULL && a->have;
    sbv_plane own = c->plane;
    sbx_apt *copy;
    sbx_pt mid;
    if (a == NULL && (a = port_new(c, icao)) == NULL)
        return -1;
    if (d == NULL) {
        field_empty(a);
        a->gen = gen;
        find_box(c, a);
        return 0;
    }
    copy = malloc(sizeof *copy);
    if (copy == NULL || sbx_apt_copy(copy, d) != 0) {
        free(copy);
        return -1;
    }
    if (sbx_apt_centre(d, &mid) == 0) {
        if (was && !is_far(&a->own, mid))
            own = a->own;
        else if (c->several)
            sbv_plane_at(&own, mid);
        else if (!c->have_plane || is_far(&c->plane, mid)) {
            plane_about_pt(c, mid);
            own = c->plane;
        }
    }
    if (fill(c, a, d, &own) != 0) {
        sbx_apt_free(copy);
        free(copy);
        return -1;
    }
    sbr_free(a->ways);
    a->ways = NULL;
    if (a->apt != NULL)
        sbx_apt_free(a->apt);
    free(a->apt);
    a->apt = copy;
    a->gen = gen;
    if (first || (!was && c->fitted == a)) /* the map was waiting for it there */
        fit_all(c, a);
    return 0;
}

void sbc_airport_drop(sbc *c, const char *icao)
{
    size_t i;
    for (i = 0; i < c->nport; i++)
        if (strcmp(c->port[i]->icao, icao) == 0) {
            forget(c, i);
            return;
        }
}

void sbc_ring(sbc *c, const char *icao, sbx_pt at, const char *below, int waiting, int hollow)
{
    field *a = named(c, icao);
    if (a == NULL && (a = port_new(c, icao)) == NULL)
        return;
    a->ring = 1;
    a->ring_at = at;
    a->says = below != NULL;
    gw_copy(a->below, sizeof a->below, below != NULL ? below : "");
    a->waiting = waiting;
    a->hollow = hollow;
    if (!a->have)
        find_box(c, a);
}

void sbc_about(sbc *c, const char *icao) { c->about = icao == NULL || icao[0] == '\0' ? NULL : named(c, icao); }
const char *sbc_at(const sbc *c) { return at_of(c) != NULL ? at_of(c)->icao : ""; }
size_t sbc_airports(const sbc *c) { return c->nport; }
const char *sbc_airport_no(const sbc *c, size_t i) { return i < c->nport ? c->port[i]->icao : ""; }

uint32_t sbc_airport_gen(const sbc *c, const char *icao)
{
    const field *a = port_of(c, icao);
    return a != NULL ? a->gen : 0;
}

const sbx_apt *sbc_apt(const sbc *c, const char *icao)
{
    const field *a = port_of(c, icao);
    return a != NULL ? a->apt : NULL;
}

sbr *sbc_ways(sbc *c, const char *icao, int make)
{
    field *a = port_of(c, icao);
    if (make && a != NULL && a->ways == NULL && a->apt != NULL)
        a->ways = sbr_new(a->apt);
    return a != NULL ? a->ways : NULL;
}

int sbc_is_ring(const sbc *c, const char *icao)
{
    const field *a = port_of(c, icao);
    return MANY(c) && a != NULL && a->how == AS_RING;
}

int sbc_is_drawn(const sbc *c, const char *icao)
{
    const field *a = port_of(c, icao);
    return a != NULL && a->how == AS_FIELD;
}

void sbc_everywhere(sbc *c)
{
    if (c->nport > 0)
        c->several = 1;
}

int sbc_by_wheel(const sbc *c, sbx_pt *at)
{
    if (!c->wheel)
        return 0;
    *at = sbc_pt(c, c->m.at);
    return 1;
}

const char *sbc_ring_at(const sbc *c, float x, float y)
{
    size_t i;
    for (i = 0; MANY(c) && i < c->nport; i++) {
        const field *a = c->port[i];
        if ((a->sign.w > 0.0f && gw_in_rect(a->sign, x, y)) || (a->name.w > 0.0f && gw_in_rect(a->name, x, y)))
            return a->icao;
    }
    return NULL;
}

uint32_t sbc_plane(const sbc *c) { return c->plane_no; }

void sbc_show(sbc *c, unsigned what) { c->show = what; }

void sbc_runway(sbc *c, const char *name, struct nk_color col)
{
    gw_copy(c->lit, sizeof c->lit, name != NULL ? name : "");
    c->lit_of = about_of(c);
    c->lit_col = col;
}

void sbc_mark(sbc *c, int surface, int mark)
{
    field *a = about_of(c);
    if (a != NULL && surface >= 0 && (size_t)surface < a->s.n)
        SURF(a)[surface].mark = mark;
}

void sbc_mark_none(sbc *c)
{
    size_t i, k;
    for (k = 0; k < c->nport; k++)
        for (i = 0; i < c->port[k]->s.n; i++)
            SURF(c->port[k])[i].mark = SBC_MARK_NONE;
}

/* ---- the view ------------------------------------------------------------------------- */

sbv_xy sbc_xy(const sbc *c, sbx_pt at) { return sbv_to(&c->plane, at); }
sbx_pt sbc_pt(const sbc *c, sbv_xy at) { return sbv_from(&c->plane, at); }
double sbc_dir(const sbc *c, sbx_pt at, double true_deg) { return sbv_heading(&c->plane, at, true_deg); }
const sbv_view *sbc_view(const sbc *c) { return &c->v; }

void sbc_look(sbc *c, sbx_pt at, double across_nm)
{
    const field *a = first_of(c);
    sbv_xy p;
    if ((c->several || a == NULL || (a->pt.n == 0 && a->rpt.n == 0)) && is_far(&c->plane, at)) /* another place, or nothing is drawn yet: true to scale around there */
        plane_about_pt(c, at);
    p = sbc_xy(c, at);
    if (!c->placed) {
        c->asked = 1;
        c->ask_at[0] = at;
        c->ask_nm = across_nm;
    }
    by_hand(c);
    if (across_nm > 0.0) {
        double half = across_nm * SBV_FT_PER_NM / 2.0;
        sbv_xy lo, hi;
        lo.x = p.x - half;
        lo.y = p.y - half;
        hi.x = p.x + half;
        hi.y = p.y + half;
        sbv_fit(&c->v, lo, hi, 0.0);
    } else {
        c->v.cx = p.x;
        c->v.cy = p.y;
        sbv_pan(&c->v, 0.0, 0.0);
    }
}

void sbc_fit_airport(sbc *c) { fit_all(c, about_of(c)); }

void sbc_fit_points(sbc *c, const sbx_pt *p, size_t n)
{
    sbv_box b;
    sbv_xy lo, hi;
    size_t i;
    if (n == 0)
        return;
    box_none(&b);
    for (i = 0; i < n; i++)
        box_add(&b, sbc_xy(c, p[i]));
    if (c->several) {
        sbv_xy mid;
        mid.x = (b.x0 + b.x1) / 2.0;
        mid.y = (b.y0 + b.y1) / 2.0;
        if (hypot(mid.x, mid.y) > NEAR_FT) {
            plane_about_pt(c, sbc_pt(c, mid));
            box_none(&b);
            for (i = 0; i < n; i++)
                box_add(&b, sbc_xy(c, p[i]));
        }
    }
    lo.x = b.x0 - 300.0;
    lo.y = b.y0 - 300.0;
    hi.x = b.x1 + 300.0;
    hi.y = b.y1 + 300.0;
    if (!c->placed) {
        c->asked = 2;
        c->ask_at[0] = sbc_pt(c, lo);
        c->ask_at[1] = sbc_pt(c, hi);
    }
    sbv_fit(&c->v, lo, hi, 48.0);
    by_hand(c);
}

void sbc_step(sbc *c, int in)
{
    sbv_zoom(&c->v, in > 0 ? 1.4 : 1.0 / 1.4, (double)(c->v.x + c->v.w / 2.0f), (double)(c->v.y + c->v.h / 2.0f));
    by_hand(c);
}

/* How far a place has to go to be in view, in units of the window: 1, or 0: it is there. */
static int out_by(const sbc *c, sbx_pt at, float margin, double *ox, double *oy)
{
    double x, y, dx = 0.0, dy = 0.0, l = (double)(c->v.x + margin), r = (double)(c->v.x + c->v.w - margin),
                 t = (double)(c->v.y + margin), b = (double)(c->v.y + c->v.h - margin);
    sbv_screen(&c->v, sbc_xy(c, at), &x, &y);
    if (x < l)
        dx = l - x;
    else if (x > r)
        dx = r - x;
    if (y < t)
        dy = t - y;
    else if (y > b)
        dy = b - y;
    *ox = dx;
    *oy = dy;
    return dx != 0.0 || dy != 0.0;
}

void sbc_reveal(sbc *c, sbx_pt at, float margin)
{
    double dx, dy;
    if (out_by(c, at, margin, &dx, &dy)) {
        sbv_pan(&c->v, dx, dy);
        by_hand(c);
    }
}

static void glide_to(sbc *c, sbv_xy mid)
{
    const double far_off = hypot(mid.x - c->v.cx, mid.y - c->v.cy);
    if (c->several && far_off > JUMP_NM * SBV_FT_PER_NM && far_off * c->v.ppf > JUMP_VIEWS * (double)fmaxf(c->v.w, c->v.h)) {
        sbc_look(c, sbc_pt(c, mid), 0.0);
        return;
    }
    by_hand(c);
    c->glide = 1;
    c->glide_from.x = c->v.cx;
    c->glide_from.y = c->v.cy;
    c->glide_to = mid;
}

void sbc_glide(sbc *c, sbx_pt at, float margin)
{
    double dx, dy;
    sbv_xy to;
    if (!out_by(c, at, margin, &dx, &dy))
        return;
    to.x = c->v.cx - dx / c->v.ppf;
    to.y = c->v.cy + dy / c->v.ppf;
    glide_to(c, to);
}

void sbc_glide_mid(sbc *c, sbx_pt at) { glide_to(c, sbc_xy(c, at)); }

int sbc_gliding(const sbc *c) { return c->glide != 0; }
void sbc_keep(sbc *c) { c->keep_it = 1; }

static void glide(sbc *c, double now)
{
    double k;
    if (c->glide == 1) {
        c->glide = 2;
        c->glide_at = now;
    }
    k = (now - c->glide_at) / GLIDE_S;
    if (k >= 1.0)
        c->glide = 0;
    k = k < 0.0 ? 1.0 : k < 1.0 ? 1.0 - k : 0.0;
    k = 1.0 - k * k * k; /* it comes to rest slowly */
    c->v.cx = c->glide_from.x + (c->glide_to.x - c->glide_from.x) * k;
    c->v.cy = c->glide_from.y + (c->glide_to.y - c->glide_from.y) * k;
    sbv_pan(&c->v, 0.0, 0.0);
}

/* ---- the display list ----------------------------------------------------------------- */

static struct nk_vec2 at_screen(const sbc *c, sbv_xy p)
{
    double x, y;
    sbv_screen(&c->v, p, &x, &y);
    return nk_vec2((float)x, (float)y);
}

static item *add_item(sbc *c, int layer, item_kind kind, struct nk_color col)
{
    item *it = room(&c->it, 1, sizeof *it);
    int32_t me = (int32_t)c->it.n;
    if (it == NULL || layer < 0 || layer >= SBC_LAYERS)
        return NULL;
    memset(it, 0, sizeof *it);
    it->kind = kind;
    it->col = col;
    it->next = -1;
    if (c->tail[layer] >= 0)
        ITEM(c)[c->tail[layer]].next = me;
    else
        c->head[layer] = me;
    c->tail[layer] = me;
    c->it.n++;
    return it;
}

/* The points added since `first` as an item. */
static void points_item(sbc *c, int layer, item_kind kind, size_t first, float width, struct nk_color col)
{
    size_t n = c->dp.n - first;
    item *it = n >= (kind == I_LINE ? 2u : 3u) ? add_item(c, layer, kind, col) : NULL;
    if (it == NULL) {
        c->dp.n = first;
        return;
    }
    it->first = first;
    it->n = n;
    it->width = width;
}

static int put_pt(sbc *c, float x, float y)
{
    struct nk_vec2 *p = room(&c->dp, 1, sizeof *p);
    if (p == NULL)
        return -1;
    p->x = x;
    p->y = y;
    c->dp.n++;
    return 0;
}

static void disc(sbc *c, int layer, struct nk_vec2 at, float r, float width, struct nk_color col)
{
    size_t first = c->dp.n;
    int i, n = r < 3.0f ? 10 : r < 12.0f ? 20 : r < 60.0f ? 40 : 96;
    for (i = 0; i < n; i++) {
        double a = 2.0 * PI * i / n;
        if (put_pt(c, at.x + r * (float)sin(a), at.y - r * (float)cos(a)) != 0)
            return;
    }
    points_item(c, layer, width > 0.0f ? I_LOOP : I_POLY, first, width, col);
}

static int in_view(const sbc *c, sbv_xy p)
{
    return p.x >= c->seen.x0 && p.x <= c->seen.x1 && p.y >= c->seen.y0 && p.y <= c->seen.y1;
}

void sbc_dots(sbc *c, int layer, const sbx_pt *at, size_t n, float r, float width, struct nk_color col)
{
    const size_t first = c->dp.n;
    item *it;
    size_t i;
    for (i = 0; i < n; i++) {
        const sbv_xy p = sbc_xy(c, at[i]);
        struct nk_vec2 s;
        if (!in_view(c, p))
            continue;
        s = at_screen(c, p);
        if (put_pt(c, s.x, s.y) != 0)
            break;
    }
    if (c->dp.n == first || (it = add_item(c, layer, I_DOTS, col)) == NULL) {
        c->dp.n = first;
        return;
    }
    it->first = first;
    it->n = c->dp.n - first;
    it->r = r;
    it->width = width;
}

/* One straight run of a line that is all in view, in dashes if dash > 0:
 * `along` units of the line came before it, so dashes stay where they are
 * when the map moves. */
static void dashes(sbc *c, int layer, struct nk_vec2 a, struct nk_vec2 b, double along, float dash, float gap, float width,
                   struct nk_color col)
{
    double dx = (double)(b.x - a.x), dy = (double)(b.y - a.y), len = hypot(dx, dy), step = (double)(dash + gap), t;
    if (len <= 0.0)
        return;
    for (t = -fmod(along, step); t < len; t += step) {
        double u = t < 0.0 ? 0.0 : t, w = t + (double)dash > len ? len : t + (double)dash;
        size_t first = c->dp.n;
        if (w <= u)
            continue;
        if (put_pt(c, a.x + (float)(dx * u / len), a.y + (float)(dy * u / len)) != 0 ||
            put_pt(c, a.x + (float)(dx * w / len), a.y + (float)(dy * w / len)) != 0)
            return;
        points_item(c, layer, I_LINE, first, width, col);
    }
}

/* A corner this sharp would grow a spike when stroked in one piece. */
static int sharp(struct nk_vec2 a, struct nk_vec2 b, struct nk_vec2 d)
{
    float x1 = b.x - a.x, y1 = b.y - a.y, x2 = d.x - b.x, y2 = d.y - b.y;
    return x1 * x2 + y1 * y2 < 0.0f;
}

void sbc_line(sbc *c, int layer, const sbv_xy *p, size_t n, float width, float dash, struct nk_color col)
{
    sbc_dashed(c, layer, p, n, width, dash, dash, col);
}

/* Round ends and corners: a dot at each. Only where nothing shows through, and where the line bends enough to have a corner. */
static void rounds(sbc *c, int layer, const sbv_xy *p, size_t n, float width, struct nk_color col)
{
    size_t i;
    struct nk_vec2 was = {0, 0};
    for (i = 0; i < n; i++) {
        struct nk_vec2 at = at_screen(c, p[i]), to = at_screen(c, p[i + 1u < n ? i + 1u : i]);
        float ax = at.x - was.x, ay = at.y - was.y, bx = to.x - at.x, by = to.y - at.y, a = hypotf(ax, ay), b = hypotf(bx, by);
        if (in_view(c, p[i]) && (i == 0 || i + 1u == n || (a > 0.5f && b > 0.5f && ax * bx + ay * by < 0.9f * a * b)))
            disc(c, layer, at, width / 2.0f + 0.2f, 0.0f, col);
        was = at;
    }
}

void sbc_dashed(sbc *c, int layer, const sbv_xy *p, size_t n, float width, float dash, float gap, struct nk_color col)
{
    size_t i, first;
    double along = 0.0;
    int open = 0;
    if (dash <= 0.0f && width >= 1.8f && col.a == 255 && n >= 2u)
        rounds(c, layer, p, n, width, col);
    first = c->dp.n;
    for (i = 0; i + 1u < n; i++) {
        sbv_xy a = p[i], b = p[i + 1u], a0 = a;
        double len = hypot(b.x - a.x, b.y - a.y) * c->v.ppf;
        if (!sbv_clip(&c->seen, &a, &b)) {
            if (open)
                points_item(c, layer, I_LINE, first, width, col);
            open = 0;
            along += len;
            continue;
        }
        if (dash > 0.0f) {
            dashes(c, layer, at_screen(c, a), at_screen(c, b), along + hypot(a.x - a0.x, a.y - a0.y) * c->v.ppf, dash, gap,
                   width, col);
            along += len;
            continue;
        }
        {
            struct nk_vec2 u = at_screen(c, a), w = at_screen(c, b), last;
            int entered = a.x != a0.x || a.y != a0.y;
            if (open && entered) {
                points_item(c, layer, I_LINE, first, width, col);
                open = 0;
            }
            if (!open) {
                first = c->dp.n;
                if (put_pt(c, u.x, u.y) != 0)
                    return;
                open = 1;
            }
            last = DP(c)[c->dp.n - 1u];
            /* points closer than most of a pixel add nothing, but the last one counts */
            if (fabsf(w.x - last.x) + fabsf(w.y - last.y) < 0.8f && (i + 2u < n || c->dp.n - first >= 2u)) {
                if (i + 2u == n) /* it takes the place of the one before: so short a piece has no direction, and the end would be a wedge */
                    DP(c)[c->dp.n - 1u] = w;
                continue;
            }
            if (c->dp.n - first >= 2u && sharp(DP(c)[c->dp.n - 2u], last, w)) {
                points_item(c, layer, I_LINE, first, width, col);
                first = c->dp.n;
                if (put_pt(c, last.x, last.y) != 0)
                    return;
            }
            if (put_pt(c, w.x, w.y) != 0)
                return;
            if (b.x != p[i + 1u].x || b.y != p[i + 1u].y) { /* it leaves the view */
                points_item(c, layer, I_LINE, first, width, col);
                open = 0;
            }
        }
    }
    if (open)
        points_item(c, layer, I_LINE, first, width, col);
}

/* A convex polygon on the plane, cut at the view. */
static void poly(sbc *c, int layer, const sbv_xy *p, size_t n, struct nk_color col)
{
    sbv_xy q[SBV_CLIP_MAX];
    size_t i, m = sbv_clip_poly(&c->seen, p, n, q), first = c->dp.n;
    for (i = 0; i < m; i++) {
        struct nk_vec2 s = at_screen(c, q[i]);
        if (put_pt(c, s.x, s.y) != 0)
            return;
    }
    points_item(c, layer, I_POLY, first, 0.0f, col);
}

void sbc_band(sbc *c, int layer, const sbv_xy *p, size_t n, double feet, float least, struct nk_color col)
{
    double half = feet / 2.0, w = feet * c->v.ppf;
    size_t i;
    if (w <= (double)least || w < 2.0) {
        sbc_line(c, layer, p, n, least > (float)w ? least : (float)w, 0.0f, col);
        return;
    }
    for (i = 0; i + 1u < n; i++) {
        double dx = p[i + 1u].x - p[i].x, dy = p[i + 1u].y - p[i].y, l = hypot(dx, dy);
        sbv_xy q[4];
        if (l <= 0.0)
            continue;
        dx *= half / l;
        dy *= half / l;
        q[0].x = p[i].x - dy, q[0].y = p[i].y + dx;
        q[1].x = p[i + 1u].x - dy, q[1].y = p[i + 1u].y + dx;
        q[2].x = p[i + 1u].x + dy, q[2].y = p[i + 1u].y - dx;
        q[3].x = p[i].x + dy, q[3].y = p[i].y - dx;
        poly(c, layer, q, 4, col);
        if (i > 0 && w > 3.0 && p[i].x + half >= c->seen.x0 && p[i].x - half <= c->seen.x1 &&
            p[i].y + half >= c->seen.y0 && p[i].y - half <= c->seen.y1 && w < 1500.0)
            disc(c, layer, at_screen(c, p[i]), (float)(w / 2.0), 0.0f, col); /* the bend */
    }
}

void sbc_symbol(sbc *c, int layer, sbv_xy at, int shape, float r, float width, struct nk_color col)
{
    static const signed char sq[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}, di[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
    struct nk_vec2 s;
    size_t first;
    int i;
    if (!in_view(c, at))
        return;
    s = at_screen(c, at);
    if (shape == SBC_DOT || shape == SBC_RING) {
        disc(c, layer, s, r, shape == SBC_RING ? width : 0.0f, col);
        return;
    }
    if (shape == SBC_CROSS) {
        for (i = 0; i < 2; i++) {
            first = c->dp.n;
            if (put_pt(c, s.x - r, i ? s.y + r : s.y - r) != 0 || put_pt(c, s.x + r, i ? s.y - r : s.y + r) != 0)
                return;
            points_item(c, layer, I_LINE, first, width, col);
        }
        return;
    }
    if (shape == SBC_TRIANGLE || shape == SBC_HEXAGON) {
        static const float tri[3][2] = {{0.0f, -1.15f}, {1.0f, 0.6f}, {-1.0f, 0.6f}},
                           hex[6][2] = {{-0.5f, -0.87f}, {0.5f, -0.87f}, {1.0f, 0.0f}, {0.5f, 0.87f}, {-0.5f, 0.87f}, {-1.0f, 0.0f}};
        int n = shape == SBC_TRIANGLE ? 3 : 6;
        first = c->dp.n;
        for (i = 0; i < n; i++)
            if (put_pt(c, s.x + r * (n == 3 ? tri[i][0] : hex[i][0]), s.y + r * (n == 3 ? tri[i][1] : hex[i][1])) != 0)
                return;
        points_item(c, layer, I_LOOP, first, width, col);
        return;
    }
    first = c->dp.n;
    for (i = 0; i < 4; i++) {
        const signed char *k = shape == SBC_DIAMOND ? di[i] : sq[i];
        if (put_pt(c, s.x + r * (float)k[0], s.y + r * (float)k[1]) != 0)
            return;
    }
    points_item(c, layer, shape == SBC_BOX ? I_LOOP : I_POLY, first, width, col);
}

void sbc_sign(sbc *c, int layer, sbv_xy at, int sign, float r, double dir, float width, struct nk_color line, struct nk_color fill)
{
    sgn *s = in_view(c, at) ? room(&c->sign, 1, sizeof *s) : NULL;
    struct nk_vec2 p = at_screen(c, at);
    item *it = s != NULL ? add_item(c, layer, I_SIGN, line) : NULL;
    if (it == NULL)
        return;
    s->sign = sign;
    s->x = p.x;
    s->y = p.y;
    s->r = r;
    s->dir = (float)dir;
    s->width = width;
    s->line = line;
    s->fill = fill;
    it->first = c->sign.n++;
}

void sbc_beside(sbc *c, const sbv_xy *p, size_t n, float half, int flight)
{
    size_t i;
    for (i = 0; i + 1u < n; i++) {
        sbv_xy a = p[i], b = p[i + 1u], *k;
        double x0, y0, x1, y1;
        if (!sbv_clip(&c->seen, &a, &b))
            continue;
        sbv_screen(&c->v, a, &x0, &y0);
        sbv_screen(&c->v, b, &x1, &y1);
        sbv_lines_add(&c->placer, x0, y0, x1, y1, (double)half, flight);
        if (flight && (k = room(&c->beside, 2, sizeof *k)) != NULL) {
            k[0].x = x0, k[0].y = y0;
            k[1].x = x1, k[1].y = y1;
            c->beside.n += 2u;
        }
    }
}

int sbc_line_in(const sbc *c, struct nk_rect r)
{
    sbv_rect k;
    k.x = r.x, k.y = r.y, k.w = r.w, k.h = r.h;
    return sbv_lines_in(&c->placer, k, 0);
}

void sbc_circle(sbc *c, int layer, sbv_xy at, double feet, float width, float dash, struct nk_color col)
{
    sbv_xy p[129];
    int i;
    for (i = 0; i <= 128; i++) {
        p[i].x = at.x + feet * sin(PI * i / 64.0);
        p[i].y = at.y + feet * cos(PI * i / 64.0);
    }
    sbc_line(c, layer, p, 129, width, dash, col);
}

/* Aircraft from above, one long, the nose up: convex parts. */
typedef struct {
    int n;
    float p[8][2];
} part;
static const part jet[] = {
    {7, {{0.0f, 0.5f}, {0.045f, 0.41f}, {0.05f, -0.3f}, {0.02f, -0.5f}, {-0.02f, -0.5f}, {-0.05f, -0.3f}, {-0.045f, 0.41f}}},
    {4, {{0.03f, 0.16f}, {0.47f, -0.15f}, {0.47f, -0.22f}, {0.03f, -0.07f}}},
    {4, {{-0.03f, 0.16f}, {-0.03f, -0.07f}, {-0.47f, -0.22f}, {-0.47f, -0.15f}}},
    {4, {{0.01f, -0.34f}, {0.19f, -0.46f}, {0.19f, -0.51f}, {0.01f, -0.45f}}},
    {4, {{-0.01f, -0.34f}, {-0.01f, -0.45f}, {-0.19f, -0.51f}, {-0.19f, -0.46f}}}};
static const part prop[] = {
    {7, {{0.0f, 0.5f}, {0.06f, 0.4f}, {0.06f, -0.05f}, {0.02f, -0.5f}, {-0.02f, -0.5f}, {-0.06f, -0.05f}, {-0.06f, 0.4f}}},
    {4, {{0.6f, 0.24f}, {0.6f, 0.08f}, {-0.6f, 0.08f}, {-0.6f, 0.24f}}},
    {4, {{0.21f, -0.36f}, {0.21f, -0.48f}, {-0.21f, -0.48f}, {-0.21f, -0.36f}}}};
static const part heli[] = {
    {8, {{0.0f, 0.42f}, {0.1f, 0.33f}, {0.12f, 0.12f}, {0.06f, -0.08f}, {-0.06f, -0.08f}, {-0.12f, 0.12f}, {-0.1f, 0.33f}}},
    {4, {{0.025f, 0.0f}, {0.02f, -0.5f}, {-0.02f, -0.5f}, {-0.025f, 0.0f}}},
    {4, {{0.12f, -0.42f}, {0.12f, -0.48f}, {-0.12f, -0.48f}, {-0.12f, -0.42f}}},
    {4, {{0.36f, 0.54f}, {0.39f, 0.51f}, {-0.36f, -0.22f}, {-0.39f, -0.19f}}},
    {4, {{0.39f, -0.19f}, {0.36f, -0.22f}, {-0.39f, 0.51f}, {-0.36f, 0.54f}}}};

void sbc_aircraft(sbc *c, int layer, sbv_xy at, double dir, char engine, double feet, float least,
                  struct nk_color col, struct nk_color edge)
{
    const part *q = engine == 'h' || engine == 'H' ? heli : engine == 'j' || engine == 'J' ? jet : prop;
    int parts = q == prop ? 3 : 5, pass, i, k, n;
    double len = feet * c->v.ppf;
    float l = len > (double)least ? (float)len : least, sn = (float)sin(dir * RAD), cs = (float)cos(dir * RAD);
    struct nk_vec2 s;
    if (!in_view(c, at))
        return;
    s = at_screen(c, at);
    for (pass = edge.a ? 0 : 1; pass < 2; pass++)
        for (i = 0; i < parts; i++) {
            size_t first = c->dp.n;
            n = q[i].n > 7 ? 7 : q[i].n;
            for (k = 0; k < n; k++) {
                float x = q[i].p[k][0] * l, y = q[i].p[k][1] * l;
                if (put_pt(c, s.x + x * cs + y * sn, s.y + x * sn - y * cs) != 0)
                    return;
            }
            points_item(c, layer, pass ? I_POLY : I_LOOP, first, 3.0f, pass ? col : edge);
        }
}

static float snap(const sbc *c, float v) { return floorf(v * c->scale + 0.5f) / c->scale; }

void sbc_text(sbc *c, int layer, float x, float y, const char *z, const struct nk_user_font *f, struct nk_color col)
{
    size_t n = strlen(z);
    char *t = room(&c->text, n + 1u, 1);
    item *it = t != NULL && n > 0 ? add_item(c, layer, I_TEXT, col) : NULL;
    size_t first = c->dp.n;
    if (it == NULL || put_pt(c, snap(c, x), snap(c, y)) != 0 || put_pt(c, gw_text_w(f, z), f->height) != 0)
        return;
    it = &ITEM(c)[c->it.n - 1u];
    memcpy(t, z, n + 1u);
    it->font = f;
    it->first = c->text.n;
    it->n = first;
    c->text.n += n + 1u;
}

void sbc_fill(sbc *c, int layer, struct nk_rect r, float rounding, struct nk_color col)
{
    size_t first = c->dp.n;
    item *it;
    if (put_pt(c, r.x, r.y) != 0 || put_pt(c, r.w, r.h) != 0)
        return;
    it = add_item(c, layer, I_RECT, col);
    if (it == NULL)
        return;
    it->first = first;
    it->width = rounding;
}

static void replay(void *canvas, short x, short y, unsigned short w, unsigned short h, nk_handle ud)
{
    struct nk_draw_list *l = canvas;
    const sbc *c = ud.ptr;
    const struct nk_vec2 *dp = c->dp.v;
    int layer;
    (void)x, (void)y, (void)w, (void)h;
    for (layer = 0; layer < SBC_LAYERS; layer++) {
        int32_t i;
        for (i = c->head[layer]; i >= 0; i = ITEM(c)[i].next) {
            const item *it = &ITEM(c)[i];
            size_t k;
            switch (it->kind) {
            case I_LINE:
            case I_LOOP:
                nk_draw_list_stroke_poly_line(l, dp + it->first, (unsigned)it->n, it->col,
                                              it->kind == I_LOOP ? NK_STROKE_CLOSED : NK_STROKE_OPEN, it->width,
                                              NK_ANTI_ALIASING_ON);
                break;
            case I_POLY:
                nk_draw_list_fill_poly_convex(l, dp + it->first, (unsigned)it->n, it->col, NK_ANTI_ALIASING_ON);
                break;
            case I_TRIS: /* smooth edges between them would show as seams */
                for (k = 0; k + 2u < it->n; k += 3u)
                    nk_draw_list_fill_poly_convex(l, dp + it->first + k, 3, it->col, NK_ANTI_ALIASING_OFF);
                break;
            case I_RECT:
                nk_draw_list_fill_rect(l, nk_rect(dp[it->first].x, dp[it->first].y, dp[it->first + 1u].x, dp[it->first + 1u].y),
                                       it->col, it->width);
                break;
            case I_DOTS:
                for (k = 0; k < it->n; k++) { /* so small that eight corners are round */
                    static const float at[8][2] = {{0.383f, -0.924f}, {0.924f, -0.383f}, {0.924f, 0.383f}, {0.383f, 0.924f},
                                                   {-0.383f, 0.924f}, {-0.924f, 0.383f}, {-0.924f, -0.383f}, {-0.383f, -0.924f}};
                    struct nk_vec2 p[8];
                    int j;
                    for (j = 0; j < 8; j++)
                        p[j] = nk_vec2(dp[it->first + k].x + it->r * at[j][0], dp[it->first + k].y + it->r * at[j][1]);
                    if (it->width > 0.0f)
                        nk_draw_list_stroke_poly_line(l, p, 8, it->col, NK_STROKE_CLOSED, it->width, NK_ANTI_ALIASING_ON);
                    else
                        nk_draw_list_fill_poly_convex(l, p, 8, it->col, NK_ANTI_ALIASING_ON);
                }
                break;
            case I_SIGN: sgn_draw(l, (const sgn *)c->sign.v + it->first); break;
            case I_TEXT: {
                const char *z = (const char *)c->text.v + it->first;
                static const float side[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {0.8f, 0.8f}, {-0.8f, 0.8f}, {0.8f, -0.8f}, {-0.8f, -0.8f}};
                for (k = 0; it->halo.a > 0 && k < 8u; k++) /* the letters in the colour of the map, a little to every side */
                    nk_draw_list_add_text(l, it->font, nk_rect(dp[it->n].x + 1.5f * side[k][0], dp[it->n].y + 1.5f * side[k][1],
                                                               dp[it->n + 1u].x + 4.0f, dp[it->n + 1u].y), z, (int)strlen(z), it->font->height, it->halo);
                nk_draw_list_add_text(l, it->font, nk_rect(dp[it->n].x, dp[it->n].y, dp[it->n + 1u].x, dp[it->n + 1u].y),
                                      z, (int)strlen(z), it->font->height, it->col);
                break;
            }
            }
        }
    }
}

/* ---- the airport on it ---------------------------------------------------------------- */

static struct nk_color fade(struct nk_color c, double v, double none, double full)
{
    double a = (v - none) / (full - none);
    c.a = (nk_byte)(a <= 0.0 ? 0.0 : a >= 1.0 ? c.a : a * c.a);
    return c;
}

void sbc_avoid(sbc *c, struct nk_rect r)
{
    sbv_rect *k = room(&c->keep, 1, sizeof *k);
    if (k == NULL)
        return;
    k->x = r.x;
    k->y = r.y;
    k->w = r.w;
    k->h = r.h;
    c->keep.n++;
}

/* Would a name there lie on a runway? */
static int on_strip(const sbc *c, float x, float y, float w, float h)
{
    const strip *s = c->strip.v;
    size_t k;
    sbv_rect r;
    r.x = x, r.y = y, r.w = w, r.h = h;
    for (k = 0; k < c->strip.n; k++)
        if (sbv_band_meets(s[k].x0, s[k].y0, s[k].x1, s[k].y1, s[k].half, r))
            return 1;
    return 0;
}

/* A name of the airport's own. off are the places for its middle, in units
 * from `at`; x and y are where its width and height count: half of them is
 * added on that side. */
typedef struct {
    float dx, dy, x, y;
} spot;

static sbv_label *own_label(sbc *c, const field *a, uint64_t key, int prio, sbv_xy at, const char *z, const struct nk_user_font *f,
                            struct nk_color col, struct nk_color back, const spot *off, int noff)
{
    sbv_label *l = room(&c->lab, 1, sizeof *l);
    tag *t = room(&c->tags, 1, sizeof *t);
    size_t n = strlen(z);
    char *s = room(&c->text, n + 1u, 1);
    struct nk_vec2 p;
    int i;
    if (l == NULL || t == NULL || s == NULL || n == 0)
        return NULL;
    memset(l, 0, sizeof *l);
    memset(t, 0, sizeof *t);
    p = at_screen(c, at);
    l->key = t->key = (uint64_t)a->no << 52 | OWN | key;
    l->prio = prio;
    l->w = gw_text_w(f, z) + 8.0f;
    l->h = f->height + 2.0f;
    l->nplace = noff > SBV_PLACES ? SBV_PLACES : noff;
    l->lines = KEY_KIND(key) == KEY_TAXIWAY ? SBV_LINES_ANY : SBV_LINES_NEVER; /* a taxiway has its name on it, also where somebody taxies */
    for (i = 0; i < l->nplace; i++) {
        l->place[i].x = p.x + off[i].dx + off[i].x * l->w / 2.0f - l->w / 2.0f;
        l->place[i].y = p.y + off[i].dy + off[i].y * l->h / 2.0f - l->h / 2.0f;
        if (prio < HERE_PRIO && on_strip(c, l->place[i].x, l->place[i].y, l->w, l->h)) /* it would read like the runway's name */
            l->place[i].x = NOWHERE;
    }
    memcpy(s, z, n + 1u);
    t->text[0] = c->text.n;
    t->nline = 1;
    t->font = f;
    t->x = p.x;
    t->y = p.y;
    t->must = prio == HERE_PRIO;
    t->col[0] = col;
    t->back = back;
    c->text.n += n + 1u;
    c->lab.n++;
    c->tags.n++;
    return l;
}

/* Places around something that reaches rx and ry units from its middle: below, above, beside. */
static void around(spot o[4], float rx, float ry)
{
    static const float side[4][2] = {{0, 1}, {0, -1}, {1, 0}, {-1, 0}};
    int i;
    for (i = 0; i < 4; i++) {
        o[i].dx = side[i][0] * (rx + GAP);
        o[i].dy = side[i][1] * (ry + GAP);
        o[i].x = side[i][0];
        o[i].y = side[i][1];
    }
}

/* Nothing covers a line of a symbol: boxes along it. */
static void avoid_line(sbc *c, sbv_xy a, sbv_xy b)
{
    struct nk_vec2 p = at_screen(c, a), q = at_screen(c, b);
    float dx = q.x - p.x, dy = q.y - p.y, d = fabsf(dx) < fabsf(dy) ? fabsf(dx) : fabsf(dy), w, h;
    int i, n = d > 60.0f ? 10 : 1 + (int)(d / 6.0f);
    w = fabsf(dx) / (float)n + 3.0f;
    h = fabsf(dy) / (float)n + 3.0f;
    for (i = 0; i < n; i++) {
        float k = ((float)i + 0.5f) / (float)n;
        sbc_avoid(c, nk_rect(p.x + k * dx - w / 2.0f, p.y + k * dy - h / 2.0f, w, h));
    }
}

/* How such a one looks here: where aircraft are, is seen by them on a quiet map. */
static int mark_of(const sbc *c, const surf *s) { return QUIET(c) && s->mark == SBC_MARK_TAKEN ? SBC_MARK_NONE : s->mark; }

static struct nk_color mark_col(int mark, struct nk_color none)
{
    return mark == SBC_MARK_TAKEN ? C_TAKEN : mark == SBC_MARK_SELECTED ? C_SELECTED : mark == SBC_MARK_WRONG ? C_WRONG : none;
}

/* The place `ft` along a line. */
static sbv_xy along(const field *a, const surf *s, double ft, double *dir)
{
    const sbv_xy *p = PT(a) + s->first;
    const double *u = CUM(a) + s->first;
    size_t lo = 0, hi = s->n - 1u;
    sbv_xy r;
    double t;
    while (hi - lo > 1u) {
        size_t mid = (lo + hi) / 2u;
        if (u[mid] <= ft)
            lo = mid;
        else
            hi = mid;
    }
    t = u[hi] > u[lo] ? (ft - u[lo]) / (u[hi] - u[lo]) : 0.0;
    r.x = p[lo].x + t * (p[hi].x - p[lo].x);
    r.y = p[lo].y + t * (p[hi].y - p[lo].y);
    if (dir != NULL)
        *dir = plane_dir(p[lo], p[hi]);
    return r;
}

static sbv_xy off(sbv_xy p, double dir, double ahead, double right)
{
    double s = sin(dir * RAD), k = cos(dir * RAD);
    p.x += ahead * s + right * k;
    p.y += ahead * k - right * s;
    return p;
}

/* What is painted on a runway, in feet, as the FAA has it (AC 150/5340-1). From the threshold on: stripes along the runway, its letter, its
 * number, the centre line. A strip that is short or narrow has no stripes. Before a displaced threshold there are arrows in place of the
 * centre line. */
#define STRIPES_AT 20.0
#define STRIPES_FT 150.0
#define STRIPE_FT 5.75     /* wide, and as far apart; twice that in the middle */
#define SIGN_FT 60.0       /* a letter or number is so high, */
#define SIGN_WIDE 20.0     /* and so wide, */
#define SIGN_GAP 15.0      /* and so far from the one beside it, */
#define SIGN_NEXT 80.0     /* and the number so much farther than the letter */
#define PAINT_GAP 40.0     /* between one kind of paint and the next */
#define DASH_FT 120.0      /* of the centre line; an arrow is as long */
#define DASH_GAP 80.0
#define PLAIN_LONG 2000.0  /* shorter than that, or narrower: a strip with a number alone */
#define PLAIN_WIDE 55.0

static const struct {
    char ch;
    const char *path; /* points, x and y: 0..8 across and a..y up, 2.5 ft each; a space between strokes */
} glyphs[] = {{'0', "1f1t2w4x6w7t7f6c4b2c1f"},
              {'1', "1s4x4b"},
              {'2', "1t2w4x6w7t7q6n1b7b"},
              {'3', "1t2w4x6w7t7q6n4m6l7i7f6c4b2c1f"},
              {'4', "5b5x1i7i"},
              {'5', "7x1x1n4o6n7k7f6c4b2c1f"},
              {'6', "7t6w4x2w1t1f2c4b6c7f7k6n4o2n1k"},
              {'7', "1x7x3b"},
              {'8', "4m2n1q1t2w4x6w7t7q6n4m6l7i7f6c4b2c1f1i2l4m"},
              {'9', "1f2c4b6c7f7t6w4x2w1t1o2l4k6l7o"},
              {'L', "1x1b7b"},
              {'R', "1b1x4x6w7t7q6n4m1m 4m7b"},
              {'C', "7t6w4x2w1t1f2c4b6c7f"}};

/* "28L" is "28" and "L". */
static void runway_sign(const char *z, char num[4], char let[2])
{
    size_t i, n = 0;
    for (i = 0; z[i] >= '0' && z[i] <= '9' && n < 2u; i++)
        num[n++] = z[i];
    num[n] = '\0';
    let[0] = z[i] == 'L' || z[i] == 'R' || z[i] == 'C' ? z[i] : '\0';
    let[1] = '\0';
}

static int is_plain(const surf *s, double moved) { return s->width < PLAIN_WIDE || s->length - moved < PLAIN_LONG; }

/* On a narrow runway everything about its number is smaller. */
static double sign_scale(const surf *s) { return fmin(1.0, fmax(s->width - 12.0, 10.0) / (2.0 * SIGN_WIDE + SIGN_GAP)); }

/* How far from the threshold the number or its letter begins, and the centre line. */
static double sign_from(const surf *s, double moved) { return STRIPES_AT + (is_plain(s, moved) ? 0.0 : STRIPES_FT + PAINT_GAP); }

static double centre_from(const surf *s, const char *name, double moved)
{
    char num[4], let[2];
    runway_sign(name, num, let);
    return sign_from(s, moved) + (num[0] ? (SIGN_FT + (let[0] ? SIGN_NEXT : 0.0)) * sign_scale(s) + PAINT_GAP : 0.0);
}

/* The number and its letter, the letter nearer to the threshold; f: how large. */
static void paint_sign(sbc *c, sbv_xy at, double dir, const char *z, double f)
{
    char text[2][4] = {"", ""};
    int r;
    runway_sign(z, text[1], text[0]);
    for (r = 0; r < 2; r++) {
        const size_t w = strlen(text[r]);
        size_t i, k;
        for (i = 0; i < w; i++) {
            const double x0 = ((double)i - (double)(w - 1u) / 2.0) * (SIGN_WIDE + SIGN_GAP) - SIGN_WIDE / 2.0,
                         y0 = r && text[0][0] ? SIGN_NEXT : 0.0;
            const char *q = "";
            sbv_xy p[24];
            size_t np = 0;
            for (k = 0; k < sizeof glyphs / sizeof glyphs[0]; k++)
                if (glyphs[k].ch == text[r][i])
                    q = glyphs[k].path;
            for (;;) {
                if (*q == ' ' || *q == '\0' || np == sizeof p / sizeof p[0]) {
                    sbc_band(c, SBC_LINES, p, np, 5.0 * f, 1.0f, TONE(c)->paint);
                    np = 0;
                    if (*q == '\0')
                        break;
                    q += *q == ' ';
                    continue;
                }
                p[np++] = off(at, dir, f * (y0 + 2.5 * (q[1] - 'a')), f * (x0 + 2.5 * (q[0] - '0')));
                q += 2;
            }
        }
    }
}

/* From one place on the runway to another one, both in feet from its first end. */
static void paint_along(sbc *c, const field *a, const surf *s, double from, double to, double feet, struct nk_color col)
{
    sbv_xy q[2];
    q[0] = along(a, s, from, NULL);
    q[1] = along(a, s, to, NULL);
    sbc_band(c, SBC_LINES, q, 2, feet, 1.0f, col);
}

/* The centre line between the numbers: it begins and ends with a dash, so the dashes are a little longer or shorter than they should be. */
static void paint_centre(sbc *c, const field *a, const surf *s, double from, double to)
{
    const struct nk_color col = fade(TONE(c)->paint, c->v.ppf, 0.02, 0.2);
    const double n = floor((to - from + DASH_GAP) / (DASH_FT + DASH_GAP) + 0.5), k = (to - from) / (n * (DASH_FT + DASH_GAP) - DASH_GAP);
    double i;
    if (to - from < DASH_FT / 2.0 || n < 1.0)
        return;
    for (i = 0.0; i < n; i += 1.0)
        paint_along(c, a, s, from + i * k * (DASH_FT + DASH_GAP), from + k * (i * (DASH_FT + DASH_GAP) + DASH_FT), 3.0, col);
}

/* Arrows up to a displaced threshold. e: which end; moved: how far it is from there. */
static void paint_arrows(sbc *c, const field *a, const surf *s, int e, double moved)
{
    const struct nk_color col = fade(TONE(c)->paint, c->v.ppf, 0.03, 0.1);
    double k;
    for (k = moved - PAINT_GAP; k > DASH_FT + 10.0 || (k > 50.0 && k > moved - PAINT_GAP - 1.0); k -= DASH_FT + DASH_GAP) {
        const double back = fmax(k - DASH_FT, 10.0);
        double dir;
        sbv_xy q[3];
        q[1] = along(a, s, e ? s->length - k : k, &dir);
        dir += e ? 180.0 : 0.0;
        q[0] = off(q[1], dir, -35.0, -14.0);
        q[2] = off(q[1], dir, -35.0, 14.0);
        sbc_band(c, SBC_LINES, q, 3, 4.0, 1.0f, col);
        paint_along(c, a, s, e ? s->length - k : k, e ? s->length - back : back, 3.0, col);
    }
}

/* numbers: at its ends. */
static void draw_runway(sbc *c, const field *a, const surf *s, int index, int numbers)
{
    const sbv_xy *p = PT(a) + s->first;
    double ppf = c->v.ppf, half = s->width / 2.0, dir, moved[2];
    struct nk_color pave_col = s->mark ? mark_col(s->mark, TONE(c)->runway) : TONE(c)->runway;
    int e;
    size_t i;
    if (s->n < 2u || !box_meets(&s->box, &c->seen, 2.0 * s->width))
        return;
    for (e = 0; e < 2; e++)
        moved[e] = s->displaced[e] > 0 && s->displaced[e] < s->length ? s->displaced[e] : 0.0;
    if (s->mark)
        sbc_band(c, SBC_LINES, p, s->n, s->width + 6.0 / ppf, 4.0f, pave_col);
    sbc_band(c, SBC_LINES, p, s->n, s->width, 2.0f, TONE(c)->runway);
    if (ppf > LOD_MARKS && s->width * ppf > 3.0) { /* edges, and the centre line between the numbers */
        for (e = -1; e <= 1; e += 2) {
            sbv_xy q[2];
            for (i = 0; i + 1u < s->n; i++) {
                dir = plane_dir(p[i], p[i + 1u]);
                q[0] = off(p[i], dir, 0.0, e * (half - 3.0));
                q[1] = off(p[i + 1u], dir, 0.0, e * (half - 3.0));
                sbc_band(c, SBC_LINES, q, 2, 3.0, 1.0f, fade(TONE(c)->paint, ppf, 0.02, 0.2));
            }
        }
        paint_centre(c, a, s, moved[0] + centre_from(s, s->name, moved[0]), s->length - moved[1] - centre_from(s, s->name2, moved[1]));
    }
    for (e = 0; e < 2; e++) {
        const char *name = e ? s->name2 : s->name;
        sbv_xy end = e ? p[s->n - 1u] : p[0], thr = along(a, s, e ? s->length - moved[e] : moved[e], NULL);
        dir = e ? plane_dir(p[s->n - 1u], p[s->n - 2u]) : plane_dir(p[0], p[1]);
        if (ppf > LOD_MARKS && s->width * ppf > 3.0) {
            sbv_xy q[2];
            if (moved[e] > 0.0) { /* a bar across it; that of others is where the runway ends */
                q[0] = off(thr, dir, -5.0, 1.5 - half);
                q[1] = off(thr, dir, -5.0, half - 1.5);
                sbc_band(c, SBC_LINES, q, 2, 10.0, 2.0f, TONE(c)->paint);
                paint_arrows(c, a, s, e, moved[e]);
            }
            if (ppf > 0.05 && !is_plain(s, moved[e])) {
                const int n = 2 * (int)fmin((half - 3.0) / (2.0 * STRIPE_FT) + 1e-6, 8.0);
                int k;
                for (k = 0; k < n; k++) {
                    const double x = (k % 2 ? -1.0 : 1.0) * STRIPE_FT * (1.5 + 2.0 * (k / 2));
                    q[0] = off(thr, dir, STRIPES_AT, x);
                    q[1] = off(thr, dir, STRIPES_AT + STRIPES_FT, x);
                    sbc_band(c, SBC_LINES, q, 2, STRIPE_FT, 1.0f, fade(TONE(c)->paint, ppf, 0.05, 0.12));
                }
            }
        }
        if (ppf > LOD_PAINT && in_view(c, off(thr, dir, sign_from(s, moved[e]) + SIGN_FT, 0.0)))
            paint_sign(c, off(thr, dir, sign_from(s, moved[e]), 0.0), dir, name, sign_scale(s));
        if (numbers && (c->show & SBC_SHOW_NAMES) && a->longest * ppf > 26.0 && name[0] != '\0' && in_view(c, end)) {
            /* beside where aircraft land and take off, on the side that is away from the airport, where nobody waits.
             * How far ahead of the end and to that side, in halves of the tag, and what is left free besides */
            static const struct {
                float ahead, more, side, wider;
            } by[9] = {{1, 2, 1, 0}, {0, 0, 1, 0}, {1, 2, -1, 0}, {0, 0, -1, 0}, {3, 10, 1, 0}, {1, 5, 0, 0}, {3, 14, 0, 0},
                       {3, 10, -1, 0}, {0, 0, 1, 26}};
            const sbv_xy out = off(end, dir, 0.0, 1.0);
            const double mx = (a->all.x0 + a->all.x1) / 2.0, my = (a->all.y0 + a->all.y1) / 2.0;
            const float side = hypot(out.x - mx, out.y - my) >= hypot(end.x - mx, end.y - my) ? 1.0f : -1.0f;
            const int lit = c->lit_of == a && c->lit[0] != '\0' && strcmp(c->lit, name) == 0;
            const float sn = (float)sin(dir * RAD), cs = (float)cos(dir * RAD),
                        free_by = (float)fmin(fmax(half * ppf + 4.0, CORRIDOR_HALF * (fabsf(sn) + fabsf(cs)) + GAP), 60.0),
                        w = (gw_text_w(c->f->small, name) + 8.0f) / 2.0f, h = (c->f->small->height + 2.0f) / 2.0f,
                        deep = fabsf(sn) * w + fabsf(cs) * h, across = fabsf(cs) * w + fabsf(sn) * h;
            spot o[9];
            memset(o, 0, sizeof o);
            for (i = 0; i < 9; i++) {
                const float ahead = by[i].ahead * deep + by[i].more, right = by[i].side * side * (free_by + across + by[i].wider);
                o[i].dx = right * cs - ahead * sn;
                o[i].dy = right * sn + ahead * cs;
            }
            if (own_label(c, a, (uint64_t)KEY_RUNWAY << 40 | (uint64_t)index << 8 | (uint64_t)e, RUNWAY_PRIO, end, name, c->f->small,
                          lit ? c->lit_col : C_RUNWAY_NAME, C_RUNWAY_BACK, o, 9) != NULL) {
                c->num_n++;
                if (lit)
                    ((tag *)c->tags.v)[c->tags.n - 1u].edge = nk_rgba(c->lit_col.r, c->lit_col.g, c->lit_col.b, 150);
            }
        }
    }
}

/* Names along a taxiway: at 1/2 of it, then at the quarters, the eighths...,
 * as far apart on the screen as they need: closer in, more appear between
 * those that are there. One that has no room there moves along a little. */
static void taxi_names(sbc *c, const field *a, const surf *s, int index)
{
    static const double by[5] = {0.0, 1.0 / 6.0, -1.0 / 6.0, 1.0 / 3.0, -1.0 / 3.0};
    double px = s->length * c->v.ppf;
    int level = 1;
    uint32_t j, parts;
    if (px < 26.0 || s->n < 2u)
        return;
    while (level < 12 && px / (double)(1u << (level + 1)) > 150.0)
        level++;
    parts = 1u << level;
    for (j = 1; j < parts; j++) {
        uint32_t k = j;
        int m = level, i;
        double step = s->length / parts;
        sbv_xy at = along(a, s, step * j, NULL);
        struct nk_vec2 p = at_screen(c, at), q;
        spot o[5];
        if (!in_view(c, at))
            continue;
        while ((k & 1u) == 0) {
            k >>= 1;
            m--;
        }
        memset(o, 0, sizeof o);
        for (i = 1; i < 5; i++) {
            q = at_screen(c, along(a, s, step * (j + by[i]), NULL));
            o[i].dx = q.x - p.x;
            o[i].dy = q.y - p.y;
        }
        (void)own_label(c, a, (uint64_t)KEY_TAXIWAY << 40 | (uint64_t)index << 20 | (uint64_t)m << 13 | (uint64_t)k, 30 - (m > 9 ? 9 : m), at,
                        s->name, c->f->small, s->mark ? mark_col(s->mark, TONE(c)->taxi_name) : TONE(c)->taxi_name, TONE(c)->taxi_back, o, 5);
    }
}

/* On a quiet map a name stands once for each stretch of it that is seen, however many surfaces have it, and again only
 * SAME_NAME units farther. Where, is worked out once for an airport: for each name the place in the middle of its longest
 * surface, then always the one that is there from farthest away: so none goes when the map comes nearer. */
static void name_places(field *a)
{
    unsigned char *done = calloc(a->s.n + 1u, 1);
    size_t i, k, j;
    a->names.n = 0;
    a->names_done = 1;
    for (i = 0; done != NULL && i < a->s.n; i++) {
        const char *name = SURF(a)[i].name;
        const double wide = 26.0 + 7.0 * (double)strlen(name);
        const size_t from = a->names.n;
        name_at *o;
        size_t n;
        if (SURF(a)[i].kind != SBX_TAXIWAY || name[0] == '\0' || done[i])
            continue;
        for (k = i; k < a->s.n; k++) {
            const surf *s = &SURF(a)[k];
            size_t parts = 1u + 2u * (size_t)fmin(s->length / (2.0 * NAME_STEP), 200.0);
            if (s->kind != SBX_TAXIWAY || strcmp(s->name, name) != 0)
                continue;
            done[k] = 1;
            o = s->n > 1u && s->length > 1.0 ? room(&a->names, parts, sizeof *o) : NULL;
            if (o == NULL)
                continue;
            for (j = 0; j < parts; j++) {
                o[j].surface = (int)k;
                o[j].ft = s->length * ((double)j + 0.5) / (double)parts;
                o[j].from = wide / s->length * (1.0 + 0.01 * fabs((double)j / (double)parts - 0.5)); /* its middle first */
                o[j].first = 0;
            }
            a->names.n += parts;
        }
        n = a->names.n - from;
        o = (name_at *)a->names.v + from;
        for (k = 0; k < n; k++) { /* the next one, and then how far the others are from it */
            size_t best = k;
            name_at t;
            sbv_xy at;
            for (j = k + 1u; j < n; j++)
                best = o[j].from < o[best].from ? j : best;
            t = o[k];
            o[k] = o[best];
            o[best] = t;
            o[k].first = k == 0;
            at = along(a, &SURF(a)[o[k].surface], o[k].ft, NULL);
            for (j = k + 1u; j < n; j++) {
                const sbv_xy q = along(a, &SURF(a)[o[j].surface], o[j].ft, NULL);
                const double d = hypot(q.x - at.x, q.y - at.y);
                o[j].from = fmax(o[j].from, SAME_NAME / fmax(d, 1.0));
            }
        }
    }
    free(done);
}

static void quiet_names(sbc *c, field *a)
{
    const double ppf = c->v.ppf;
    size_t i;
    int seen = 0, over = 0;
    if (!a->names_done)
        name_places(a);
    for (i = 0; i < a->names.n; i++) {
        const name_at *n = &((const name_at *)a->names.v)[i];
        const surf *s = &SURF(a)[n->surface];
        const double wide = 26.0 + 7.0 * (double)strlen(s->name);
        struct nk_vec2 p, q;
        spot o[5];
        int k;
        if (n->first)
            seen = over = 0;
        if (over || s->length * ppf < wide)
            continue;
        if (n->from > ppf && seen) {
            over = 1;
            continue;
        }
        p = at_screen(c, along(a, s, n->ft, NULL));
        if (p.x < c->area.x + 12.0f || p.x > c->area.x + c->area.w - 12.0f || p.y < c->area.y + 9.0f || p.y > c->area.y + c->area.h - 9.0f)
            continue;
        seen = 1; /* the first one that is in view is there, too, when none is that should be */
        over = n->from > ppf;
        memset(o, 0, sizeof o);
        for (k = 1; k < 5; k++) { /* one that has no room there moves along a little */
            const double ft = n->ft + (k & 1 ? 1.0 : -1.0) * (k > 2 ? 72.0 : 36.0) / ppf;
            q = at_screen(c, along(a, s, fmax(0.0, fmin(s->length, ft)), NULL));
            o[k].dx = q.x - p.x;
            o[k].dy = q.y - p.y;
        }
        (void)own_label(c, a, (uint64_t)KEY_TAXIWAY << 40 | (uint64_t)n->surface << 20 | (uint64_t)(n->ft / 4.0), n->first ? 30 : 28,
                        along(a, s, n->ft, NULL), s->name, c->f->small, s->mark ? mark_col(s->mark, TONE(c)->taxi_name) : TONE(c)->taxi_name,
                        TONE(c)->taxi_back, o, 5);
    }
}

static double span_ft(char size)
{
    static const double ft[] = {49, 79, 118, 171, 213, 262}; /* the widest wings of each code letter */
    return size >= 'A' && size <= 'F' ? ft[size - 'A'] : 100.0;
}

/* names: they have theirs from near. */
static void draw_stand(sbc *c, const field *a, const surf *s, int index, int names)
{
    double ppf = c->v.ppf;
    sbv_xy at = PT(a)[s->first];
    const int mark = mark_of(c, s), quiet = QUIET(c), here = index == c->under && a == c->under_of;
    struct nk_color col = mark_col(mark, here ? TONE(c)->stand_name : TONE(c)->stand);
    const double lines = quiet ? LOD_QUIET_STAND[DETAIL(c)] : 0.06, room_of = quiet ? LOD_QUIET_STAND[0] : 0.12;
    spot o[4];
    around(o, 5.0f, 5.0f);
    if (s->n == 0 || !in_view(c, at) || (ppf < LOD_STAND && !mark && !here))
        return;
    if (s->have_dir && (ppf > lines || (here && ppf > 0.06))) { /* the lead-in line, a bar where the nose stops, the room it has */
        double half = span_ft(s->size) / 2.0, len = half * 0.9;
        sbv_xy q[5];
        q[0] = off(at, s->dir, -len, 0.0);
        q[1] = off(at, s->dir, len, 0.0);
        sbc_line(c, SBC_LINES, q, 2, mark ? 2.0f : 1.2f, 0.0f, col);
        avoid_line(c, q[0], q[1]);
        q[0] = off(at, s->dir, len, -half * 0.35);
        q[1] = off(at, s->dir, len, half * 0.35);
        sbc_line(c, SBC_LINES, q, 2, mark ? 2.5f : 2.0f, 0.0f, col);
        avoid_line(c, q[0], q[1]);
        { /* the name before the nose, else behind the tail, else beside */
            float sn = (float)sin(s->dir * RAD), cs = (float)cos(s->dir * RAD), l = (float)(len * ppf) + GAP + 1.0f,
                  b = (float)(half * 0.35 * ppf) + GAP;
            o[0].dx = sn * l, o[0].dy = -cs * l, o[0].x = sn, o[0].y = -cs;
            o[1].dx = -sn * l, o[1].dy = cs * l, o[1].x = -sn, o[1].y = cs;
            o[2].dx = cs * b, o[2].dy = sn * b, o[2].x = cs, o[2].y = sn;
            o[3].dx = -cs * b, o[3].dy = -sn * b, o[3].x = -cs, o[3].y = -sn;
        }
        if (s->size && (ppf > room_of || (here && ppf > 0.06))) {
            struct nk_color thin = col;
            thin.a = 90;
            q[0] = off(at, s->dir, len, -half);
            q[1] = off(at, s->dir, len, half);
            q[2] = off(at, s->dir, -len, half);
            q[3] = off(at, s->dir, -len, -half);
            q[4] = q[0];
            sbc_line(c, SBC_LINES, q, 5, 1.0f, 0.0f, thin);
        }
        if (mark)
            sbc_symbol(c, SBC_LINES, at, SBC_DOT, 3.5f, 0.0f, col);
    } else if (quiet && !mark && !here) { /* a dot, larger the nearer it is */
        sbc_symbol(c, SBC_LINES, at, SBC_DOT, (float)fmin(1.3 + ppf * 5.0, 2.2), 0.0f, fade(col, ppf, LOD_STAND * 0.8, LOD_STAND * 1.6));
    } else if (ppf > 0.05 || mark || here) {
        struct nk_vec2 p = at_screen(c, at);
        sbc_symbol(c, SBC_LINES, at, SBC_RING, ppf > 0.15 ? 5.0f : 3.5f, 1.5f, col);
        sbc_avoid(c, nk_rect(p.x - 5.0f, p.y - 5.0f, 10.0f, 10.0f));
        if (mark)
            sbc_symbol(c, SBC_LINES, at, SBC_DOT, 2.5f, 0.0f, col);
    } else
        sbc_symbol(c, SBC_LINES, at, SBC_DOT, 1.5f, 0.0f, fade(col, ppf, LOD_STAND * 0.8, LOD_STAND * 1.6));
    if ((c->show & SBC_SHOW_NAMES) && ((names && ppf > (quiet ? LOD_QUIET_STAND_NAME[DETAIL(c)] : LOD_STAND_NAME)) || mark == SBC_MARK_SELECTED || here))
        (void)own_label(c, a, (uint64_t)KEY_STAND << 40 | (uint64_t)index, here ? HERE_PRIO : mark ? 25 : 12, at, s->name, c->f->small,
                        mark ? col : here ? C_RUNWAY_NAME : TONE(c)->stand_name, here ? C_NAME_BACK : nk_rgba(0, 0, 0, 0), o, 4);
}

static void draw_hold(sbc *c, const field *a, const surf *s, int index, int names)
{
    double ppf = c->v.ppf, half = s->width / 2.0;
    sbv_xy at = PT(a)[s->first], q[2];
    struct nk_color col = mark_col(s->mark, TONE(c)->hold);
    const int here = index == c->under && a == c->under_of;
    int i, bars = s->hold == SBX_HOLD_INTERMEDIATE ? 1 : 2;
    if (s->n == 0 || !in_view(c, at) || (ppf < LOD_STAND && !s->mark))
        return;
    if (s->have_dir) {
        if (half * ppf < 4.0)
            half = 4.0 / ppf;
        for (i = 0; i < bars; i++) {
            double k = (i - (bars - 1) / 2.0) * (ppf > 0.5 ? 6.0 : 3.0 / ppf);
            q[0] = off(at, s->dir, k, -half);
            q[1] = off(at, s->dir, k, half);
            sbc_line(c, SBC_LINES, q, 2, ppf > 0.5 ? (float)(2.0 * ppf) : 1.2f,
                     s->hold == SBX_HOLD_INTERMEDIATE || (s->hold == SBX_HOLD_ILS && i) ? 3.0f : 0.0f,
                     QUIET(c) && !DETAIL(c) ? fade(col, ppf, 0.03, 0.16) : fade(col, ppf, LOD_STAND * 0.8, LOD_STAND * 2.0));
        }
    } else
        sbc_symbol(c, SBC_LINES, at, SBC_DIAMOND, 4.0f, 0.0f, col);
    if (s->mark)
        sbc_symbol(c, SBC_LINES, at, SBC_RING, 8.0f, 2.0f, col);
    if (s->have_dir) {
        q[0] = off(at, s->dir, 0.0, -half);
        q[1] = off(at, s->dir, 0.0, half);
        avoid_line(c, q[0], q[1]);
    } else {
        struct nk_vec2 p = at_screen(c, at);
        sbc_avoid(c, nk_rect(p.x - 4.0f, p.y - 4.0f, 8.0f, 8.0f));
    }
    if ((c->show & SBC_SHOW_NAMES) && ((names && ppf > (QUIET(c) ? LOD_QUIET_HOLD_NAME[DETAIL(c)] : LOD_HOLD_NAME)) || s->mark == SBC_MARK_SELECTED || here)) {
        spot o[4];
        float rx = 4.0f, ry = 4.0f;
        if (s->have_dir) { /* across its line it needs that line's length */
            rx = (float)(fabs(cos(s->dir * RAD)) * half * ppf) + 2.0f;
            ry = (float)(fabs(sin(s->dir * RAD)) * half * ppf) + 2.0f;
        }
        around(o, rx, ry);
        (void)own_label(c, a, (uint64_t)KEY_HOLD << 40 | (uint64_t)index, here ? HERE_PRIO : s->mark ? 26 : 14, at, s->name, c->f->small, here ? C_RUNWAY_NAME : col, C_NAME_BACK, o, 4);
    }
}

/* One of several, and small. */
static int is_thin(const sbc *c, const field *a)
{
    return MANY(c) && fmax(a->all.x1 - a->all.x0, a->all.y1 - a->all.y0) * c->v.ppf < THIN_AIRPORT;
}

/* The edge of a piece of pavement, closed. thin: the points of a small one of many airports are nearer to each other than can be seen, and
 * there are thousands: those right beside the one before are left out. */
static void draw_edge(sbc *c, const sbv_xy *p, size_t n, int thin)
{
    const double least = 1.5 / c->v.ppf;
    sbv_xy q[64];
    size_t i, m = 0;
    if (!thin) {
        sbc_line(c, SBC_GROUND, p, n, 1.2f, 0.0f, C_APRON);
        q[0] = p[n - 1u];
        q[1] = p[0];
        sbc_line(c, SBC_GROUND, q, 2, 1.2f, 0.0f, C_APRON);
        return;
    }
    q[m++] = p[0];
    for (i = 1; i <= n; i++) {
        const sbv_xy to = p[i % n];
        if (i < n && fabs(to.x - q[m - 1u].x) < least && fabs(to.y - q[m - 1u].y) < least)
            continue;
        q[m++] = to;
        if (m == sizeof q / sizeof q[0] || i == n) {
            sbc_line(c, SBC_GROUND, q, m, 1.2f, 0.0f, C_APRON);
            q[0] = q[m - 1u];
            m = 1;
        }
    }
}

static void draw_pavement(sbc *c, const field *a)
{
    size_t i, k, r;
    const sbv_xy *p = a->rpt.v;
    const size_t *f = a->rfirst.v;
    const double ppf = c->v.ppf;
    const int thin = is_thin(c, a);
    const double least = thin ? 1.0 : 0.05; /* twice the area of what is too small to be seen, below its edges */
    for (i = 0; i < a->pv.n; i++) {
        const pave *v = &((const pave *)a->pv.v)[i];
        size_t first = c->dp.n;
        if (!box_meets(&v->box, &c->seen, 0.0) || (v->box.x1 - v->box.x0 + v->box.y1 - v->box.y0) * ppf < (thin ? 4.0 : 1.5))
            continue;
        for (k = v->tri; k + 2u < v->tri + v->ntri; k += 3u) {
            sbv_xy u = p[a->tri.v[k]], b = p[a->tri.v[k + 1u]], d = p[a->tri.v[k + 2u]];
            struct nk_vec2 *o, s;
            sbv_box t;
            box_none(&t);
            box_add(&t, u);
            box_add(&t, b);
            box_add(&t, d);
            if (!box_meets(&t, &c->seen, 0.0) || fabs((b.x - u.x) * (d.y - u.y) - (b.y - u.y) * (d.x - u.x)) * ppf * ppf < least)
                continue;
            o = room(&c->dp, 3, sizeof *o);
            if (o == NULL)
                return;
            s = at_screen(c, u), o[0] = s;
            s = at_screen(c, b), o[1] = s;
            s = at_screen(c, d), o[2] = s;
            c->dp.n += 3u;
        }
        points_item(c, SBC_GROUND, I_TRIS, first, 0.0f, C_APRON);
        for (r = v->ring; r < v->ring + v->nring; r++) /* its edges smooth */
            if (f[r + 1u] - f[r] >= 3u)
                draw_edge(c, p + f[r], f[r + 1u] - f[r], thin);
    }
}

/* The coast's data, and room for where it is on the map's plane. */
static void read_coast(sbc *c)
{
    size_t len;
    const unsigned char *data = gg_embedded(&len);
    c->geo_state = gg_load(&c->geo, data, len) == 0 ? 1 : -1;
    if (c->geo_state < 0)
        return;
    c->cpt = malloc((c->geo.npts + 1u) * sizeof *c->cpt);
    c->cl = calloc(c->geo.nch + 1u, sizeof *c->cl);
    if (c->cpt == NULL || c->cl == NULL)
        c->geo_state = -1;
}

/* Those lines of the level that can be in the view, brought to the map's plane when they come into it. */
static void draw_coast(sbc *c)
{
    const double ppf = c->v.ppf, la = c->plane.lat0 * RAD, lo = c->plane.lon0 * RAD, reach = COAST_FT / EARTH_FT;
    const double up[3] = {cos(la) * cos(lo), cos(la) * sin(lo), sin(la)}, e[2] = {-sin(lo), cos(lo)},
                 nn[3] = {-sin(la) * cos(lo), -sin(la) * sin(lo), cos(la)};
    const int level = gg_level(ppf * SBV_FT_PER_NM);
    double mid[3], half, hs, hc;
    sbv_xy m;
    sbx_pt at;
    size_t i, k;
    if (ppf >= COAST_PPF)
        return;
    if (c->geo_state == 0)
        read_coast(c);
    if (c->geo_state < 0)
        return;
    m.x = c->v.cx;
    m.y = c->v.cy;
    at = sbc_pt(c, m);
    mid[0] = cos(at.lat * RAD) * cos(at.lon * RAD), mid[1] = cos(at.lat * RAD) * sin(at.lon * RAD), mid[2] = sin(at.lat * RAD);
    half = 1.15 * hypot(c->seen.x1 - c->seen.x0, c->seen.y1 - c->seen.y0) / 2.0 / EARTH_FT + 1e-4; /* more than the plane can be off */
    hs = half < PI ? sin(half) : 0.0;
    hc = half < PI ? cos(half) : -1.0;
    for (i = c->geo.lv[level]; i < c->geo.lv[level + 1]; i++) {
        const gg_chunk *h = &c->geo.ch[i];
        struct nk_vec2 *q = &c->cpt[h->first];
        coast *o = &c->cl[i];
        sbv_xy p[GG_CHUNK];
        if (o->on != c->plane_no) {
            /* there are thousands in each frame, of which few are in view: the sine and cosine of `half` and its own radius tell */
            const double v = (double)h->cx * mid[0] + (double)h->cy * mid[1] + (double)h->cz * mid[2],
                         rs = (double)h->sin_r, rc = (double)h->cos_r;
            double d;
            if (hs * rc + hc * rs > 0.0 && v < hc * rc - hs * rs)
                continue;
            d = (double)h->cx * up[0] + (double)h->cy * up[1] + (double)h->cz * up[2];
            if (h->n > GG_CHUNK || acos(d > 1.0 ? 1.0 : d < -1.0 ? -1.0 : d) - atan2(rs, rc) > reach)
                continue;
            o->on = c->plane_no;
            box_none(&o->box);
            for (k = 0; k < h->n; k++) {
                const float *u = &c->geo.xyz[3u * (h->first + k)];
                double x = (double)u[0] * e[0] + (double)u[1] * e[1],
                       y = (double)u[0] * nn[0] + (double)u[1] * nn[1] + (double)u[2] * nn[2],
                       z = (double)u[0] * up[0] + (double)u[1] * up[1] + (double)u[2] * up[2], s = hypot(x, y),
                       f = s < 1e-9 ? 0.0 : atan2(s, z) / s * EARTH_FT;
                sbv_xy w;
                w.x = f * x;
                w.y = f * y;
                q[k] = nk_vec2((float)w.x, (float)w.y);
                box_add(&o->box, w);
            }
        }
        if (!box_meets(&o->box, &c->seen, 0.0))
            continue;
        for (k = 0; k < h->n; k++) {
            p[k].x = (double)q[k].x;
            p[k].y = (double)q[k].y;
        }
        sbc_line(c, SBC_GROUND, p, h->n, 1.2f, 0.0f, fade(h->kind == GG_COAST ? C_COAST : C_BORDER, ppf, COAST_PPF, COAST_PPF * 0.6));
    }
}

/* Where the runways are on the screen, and whether all of the airport is seen. */
static void runways_for_names(sbc *c, field *a)
{
    double ppf = c->v.ppf;
    size_t i, k;
    a->whole = a->all.x0 > c->seen.x0 && a->all.x1 < c->seen.x1 && a->all.y0 > c->seen.y0 && a->all.y1 < c->seen.y1;
    for (i = 0; i < a->s.n; i++) {
        const surf *s = &SURF(a)[i];
        const sbv_xy *p = PT(a) + s->first;
        if (s->kind != SBX_RUNWAY)
            continue;
        for (k = 0; k + 1u < s->n && box_meets(&s->box, &c->seen, s->width); k++) {
            strip *w = room(&c->strip, 1, sizeof *w);
            struct nk_vec2 u = at_screen(c, p[k]), b = at_screen(c, p[k + 1u]);
            if (w == NULL)
                return;
            w->x0 = (double)u.x;
            w->y0 = (double)u.y;
            w->x1 = (double)b.x;
            w->y1 = (double)b.y;
            w->half = s->width * ppf / 2.0 < 1.0 ? 1.0 : s->width * ppf / 2.0;
            c->strip.n++;
        }
    }
}

/* The scale in the lower left corner. */
static struct nk_rect scale_at(const sbc *c) { return nk_rect(c->area.x + 8.0f, c->area.y + c->area.h - 34.0f, 146.0f, 28.0f); }

/* Such a block is there for the mouse, which a list has that hangs open: the map is seen beside that. */
static int over_all(const sbc *c, struct nk_rect b)
{
    return b.x <= c->area.x && b.y <= c->area.y && b.x + b.w >= c->area.x + c->area.w && b.y + b.h >= c->area.y + c->area.h;
}

static int rects_meet(struct nk_rect a, struct nk_rect b) { return a.x < b.x + b.w && a.x + a.w > b.x && a.y < b.y + b.h && a.y + a.h > b.y; }

int sbc_covered(const sbc *c, struct nk_rect r)
{
    int i;
    for (i = 0; i < c->nblock; i++)
        if (rects_meet(r, c->block[i]) && !over_all(c, c->block[i]))
            return 1;
    return rects_meet(r, scale_at(c));
}

/* No name goes where it cannot be seen. */
static void avoid_covers(sbc *c)
{
    int i;
    for (i = 0; i < c->nblock; i++)
        if (!over_all(c, c->block[i]))
            sbc_avoid(c, c->block[i]);
    sbc_avoid(c, scale_at(c));
}

/* Labels of the map itself, lab[at..at + n): each gets its place, and stays
 * there. First clear of stands and holds, then only of what is in front of the
 * map, then of the scale, then only of each other. Returns how many have none. */
static size_t fix_labels(sbc *c, sbv_placer *p, size_t at, size_t n)
{
    size_t i, none = 0, first;
    sbv_rect view;
    int tier;
    view.x = c->area.x + 2.0f;
    view.y = c->area.y + 2.0f;
    view.w = c->area.w - 4.0f;
    view.h = c->area.h - 4.0f;
    first = c->keep.n;
    avoid_covers(c);
    for (tier = 0; tier < 4; tier++) {
        sbv_label *l = (sbv_label *)c->lab.v + at;
        const sbv_rect *keep = c->keep.v;
        size_t from = tier == 0 ? 0 : tier == 1 ? first : tier == 2 && c->keep.n > 0 ? c->keep.n - 1u : c->keep.n;
        p->nseen = 0; /* the best place that is free now, not the last one: only the view changes it */
        sbv_place(p, l, n, view, keep != NULL ? keep + from : NULL, c->keep.n - from);
        for (i = 0, none = 0; i < n; i++) {
            if (l[i].slot < 0) {
                none++;
                continue;
            }
            l[i].place[0] = l[i].place[l[i].slot];
            l[i].nplace = l[i].fixed = 1;
            l[i].prio = 100000;
        }
        if (none == 0)
            break;
    }
    for (i = 0; i < n; i++) { /* half of one says something else: not at all, then */
        sbv_label *l = (sbv_label *)c->lab.v + at + i;
        if (l->slot >= 0 && sbc_covered(c, nk_rect(l->place[0].x + 3.0f, l->place[0].y + 1.0f, l->w - 6.0f, l->h - 2.0f))) {
            l->slot = -1;
            l->nplace = l->fixed = 0;
        }
    }
    c->keep.n = first;
    return none;
}

/* The runways' numbers belong to the map, as the pavement does: where they are
 * comes from the airports and the view alone, aircraft pass over them and tags go
 * around. The only airport, so small that they have no room beside each other, has its name. */
static void number_runways(sbc *c)
{
    size_t none, i, k, j, keep = c->keep.n;
    const field *a = first_of(c);
    if (c->num_n == 0)
        return;
    for (j = 0; j < c->nport; j++) /* where aircraft are often: in front of a runway's end, and at the holding points */
        for (i = 0; c->port[j]->how == AS_FIELD && i < c->port[j]->s.n; i++) {
            const surf *s = &SURF(c->port[j])[i];
            const sbv_xy *p = PT(c->port[j]) + s->first;
            struct nk_vec2 u, b;
            if (s->kind == SBX_HOLD && s->n > 0 && in_view(c, p[0])) {
                u = at_screen(c, p[0]);
                sbc_avoid(c, nk_rect(u.x - 10.0f, u.y - 10.0f, 20.0f, 20.0f));
            }
            for (k = 0; k < 12u && s->kind == SBX_RUNWAY && s->n > 1u; k++) {
                const int e = k >= 6u;
                const double dir = (e ? plane_dir(p[s->n - 2u], p[s->n - 1u]) : plane_dir(p[1], p[0])) * RAD;
                const float by = CORRIDOR * ((float)(k % 6u) + 0.5f) / 6.0f;
                b = at_screen(c, p[e ? s->n - 1u : 0]);
                sbc_avoid(c, nk_rect(b.x + (float)sin(dir) * by - CORRIDOR_HALF, b.y - (float)cos(dir) * by - CORRIDOR_HALF,
                                    CORRIDOR_HALF * 2.0f, CORRIDOR_HALF * 2.0f));
            }
        }
    for (i = 0; i < c->num_n; i++) { /* on another runway it would read like that one's number: there last */
        sbv_label *l = (sbv_label *)c->lab.v + c->num_at + i, was = *l;
        int pass, n = 0, q;
        for (pass = 0; pass < 2; pass++)
            for (q = 0; q < was.nplace; q++)
                if (on_strip(c, was.place[q].x, was.place[q].y, was.w, was.h) == pass)
                    l->place[n++] = was.place[q];
    }
    none = fix_labels(c, &c->numbers, c->num_at, c->num_n);
    c->keep.n = keep;
    if (none > 0 && !MANY(c) && a->whole && fmax(a->all.x1 - a->all.x0, a->all.y1 - a->all.y0) * c->v.ppf < SMALL_AIRPORT) {
        spot o[4];
        sbv_xy m;
        double ppf = c->v.ppf;
        for (i = 0; i < c->num_n; i++)
            ((sbv_label *)c->lab.v)[c->num_at + i].nplace = ((sbv_label *)c->lab.v)[c->num_at + i].fixed = 0;
        m.x = (a->all.x0 + a->all.x1) / 2.0;
        m.y = (a->all.y0 + a->all.y1) / 2.0;
        around(o, (float)((a->all.x1 - a->all.x0) * ppf / 2.0), (float)((a->all.y1 - a->all.y0) * ppf / 2.0));
        c->num_at = c->lab.n;
        c->num_n = own_label(c, a, (uint64_t)KEY_AIRPORT_NAME << 40, RUNWAY_PRIO, m, a->icao, c->f->bold, C_RUNWAY_NAME, C_NAME_BACK, o, 4) != NULL;
        if (c->num_n == 0)
            return;
        (void)fix_labels(c, &c->numbers, c->num_at, 1);
    }
    for (i = 0; i < c->num_n; i++) /* its end is just outside of the view */
        if (((sbv_label *)c->lab.v)[c->num_at + i].slot < 0)
            ((sbv_label *)c->lab.v)[c->num_at + i].nplace = 0;
}

static size_t keep_text(sbc *c, const char *z)
{
    size_t n = strlen(z), at = c->text.n;
    char *s = room(&c->text, n + 1u, 1);
    if (s == NULL)
        return 0;
    memcpy(s, z, n + 1u);
    c->text.n += n + 1u;
    return at;
}

#define TAIL 5.0f /* between a line's text and what is small behind it */

static sbv_xy middle_of(const field *a)
{
    sbv_xy m;
    m.x = (a->all.x0 + a->all.x1) / 2.0;
    m.y = (a->all.y0 + a->all.y1) / 2.0;
    return m;
}

/* The only airport from far away: one symbol for all of it. */
static void draw_only_ring(sbc *c, const field *a)
{
    const sbv_xy m = middle_of(a);
    spot by[8]; /* the corners too: there may be a lot around it */
    size_t i;
    around(by, 7.0f, 7.0f);
    for (i = 4; i < 8u; i++) {
        by[i].x = i & 1u ? -1.0f : 1.0f;
        by[i].y = i & 2u ? -1.0f : 1.0f;
        by[i].dx = by[i].x * 6.0f;
        by[i].dy = by[i].y * 6.0f;
    }
    sbc_symbol(c, SBC_LINES, m, SBC_RING, 6.0f, 2.0f, TONE(c)->stand_name);
    if (in_view(c, m) && (c->show & SBC_SHOW_NAMES))
        (void)own_label(c, a, (uint64_t)KEY_AIRPORT_NAME << 40, PLACE_PRIO, m, a->icao, c->f->bold, C_RUNWAY_NAME, C_NAME_BACK, by, 8);
}

/* It has nothing to say but its code. */
static int nobody_there(const sbc *c, const field *a) { return !a->says && a->waiting == 0 && a != at_of(c); }

/* An airport among others: its code, and below it what sbc_ring said. rx, ry: how far what is drawn of it reaches from its middle. */
static void name_airport(sbc *c, field *a, float rx, float ry)
{
    /* a ring's beside it, where one below the other they read as a list; that of a layout below it */
    static const float side[2][8][2] = {{{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {1, -1}, {-1, 1}, {-1, -1}},
                                        {{0, 1}, {0, -1}, {1, 0}, {-1, 0}, {1, 1}, {-1, 1}, {1, -1}, {-1, -1}}};
    const int laid = a->how == AS_FIELD;
    const struct nk_user_font *f = c->f->small;
    const int prio = CODE_PRIO + (a->waiting > 0 ? 4 : 0) + (a == at_of(c) ? 2 : 0) + (a->says ? 1 : 0);
    const char *below = a->how == AS_RING ? a->below : ""; /* from nearer the aircraft are there to be seen */
    char wait[48] = "";
    spot by[8];
    sbv_label *l;
    tag *t;
    float w;
    int i;
    for (i = 0; i < 8; i++) {
        by[i].x = side[laid][i][0];
        by[i].y = side[laid][i][1];
        by[i].dx = by[i].x * (rx + GAP);
        by[i].dy = by[i].y * (ry + (i < 4 ? GAP : -2.0f));
    }
    l = own_label(c, a, (uint64_t)KEY_AIRPORT_NAME << 40 | (uint64_t)laid, prio, middle_of(a), a->icao, c->f->bold, a->hollow || !a->have ? GW_DIM : C_RUNWAY_NAME, C_NAME_BACK, by, 8);
    if (l == NULL)
        return;
    t = (tag *)c->tags.v + c->tags.n - 1u;
    l->lines = SBV_LINES_RATHER;
    if (!laid && !nobody_there(c, a)) { /* rather a little farther away, with a line to it, than not at all */
        t->leader = 1;
        t->gap = 24.0f; /* beside the ring there is no line */
        t->far_out = 56.0f;
    }
    if (a->waiting > 0 && a->how == AS_RING)
        (void)text_snprintf(wait, sizeof wait, TN(gui_sweatbox_map_ring_waiting, a->waiting), a->waiting);
    w = gw_text_w(f, below) + gw_text_w(f, wait) + (below[0] != '\0' && wait[0] != '\0' ? TAIL : 0.0f);
    if (w <= 0.0f)
        return;
    /* the same with a line below; and that goes where there is no room for it */
    l->nless = 1;
    l->less[0].w = l->w;
    l->less[0].h = l->h;
    for (i = 0; i < 8; i++) {
        l->less[0].place[i].x = l->place[i].x;
        l->less[0].place[i].y = l->place[i].y;
    }
    l->w = fmaxf(l->w, w + 8.0f);
    l->h += f->height + 1.0f;
    for (i = 0; i < 8; i++) {
        l->place[i].x += (by[i].x - 1.0f) * (l->w - l->less[0].w) / 2.0f;
        l->place[i].y += (by[i].y - 1.0f) * (l->h - l->less[0].h) / 2.0f;
    }
    t->nline = 2;
    t->less = 1;
    t->text[1] = keep_text(c, below);
    t->col[1] = GW_DIM;
    if (wait[0] != '\0') {
        t->tail[1] = keep_text(c, wait);
        t->tail_col[1] = GW_WARN;
    }
}

/* From far away: a ring, with a dot when its layout is here. */
static void draw_ring(sbc *c, field *a)
{
    const sbv_xy m = middle_of(a);
    const struct nk_vec2 p = at_screen(c, m);
    const int here = a->have && !a->hollow;
    const struct nk_color col = here ? TONE(c)->stand_name : TONE(c)->stand;
    a->nitem = 0;
    if (!in_view(c, m)) {
        a->left_out = 0;
        return;
    }
    a->item = c->it.n;
    sbc_symbol(c, SBC_LINES, m, SBC_DOT, 6.0f, 0.0f, C_SEA); /* no line of the coast goes through it */
    sbc_symbol(c, SBC_LINES, m, SBC_RING, 6.0f, here ? 1.8f : 1.3f, col);
    if (here)
        sbc_symbol(c, SBC_LINES, m, SBC_DOT, 2.2f, 0.0f, a->waiting > 0 ? GW_WARN : col);
    a->nitem = c->it.n - a->item;
    if (!a->left_out)
        a->sign = nk_rect(p.x - 9.0f, p.y - 9.0f, 18.0f, 18.0f);
    sbc_avoid(c, nk_rect(p.x - 7.0f, p.y - 7.0f, 14.0f, 14.0f));
    if (c->show & SBC_SHOW_NAMES)
        name_airport(c, a, 7.0f, 7.0f);
}

/* How each is drawn in this frame. */
static void look_at_airports(sbc *c)
{
    const double across = (double)c->v.w / c->v.ppf / SBV_FT_PER_NM;
    size_t i;
    for (i = 0; i < c->nport; i++) {
        field *a = c->port[i];
        const double size = hypot(a->all.x1 - a->all.x0, a->all.y1 - a->all.y0) * c->v.ppf;
        a->sign.w = a->name.w = 0.0f;
        a->how = NOT_SEEN;
        if (!MANY(c)) {
            on_map(c, a);
            a->how = !a->have || a->s.n == 0 ? NOT_SEEN : size < RING_AIRPORT ? AS_RING : AS_FIELD;
            continue;
        }
        if (a->all.x0 > a->all.x1 || !box_meets(&a->all, &c->seen, 0.0))
            continue;
        if (a->have && a->s.n > 0 && size >= RING_SEVERAL) {
            on_map(c, a);
            a->how = AS_FIELD;
        } else if (a->says || a->waiting > 0 || a == at_of(c) || across <= MINOR_NM || (a->have && a->longest >= MINOR_FT))
            a->how = AS_RING;
    }
}

static void draw_field(sbc *c, field *a)
{
    const double ppf = c->v.ppf;
    const int thin = is_thin(c, a) && a->pv.n > 0, names = (c->show & SBC_SHOW_NAMES) && ppf > LOD_TAXI_NAME && (!MANY(c) || a == about_of(c));
    size_t i;
    int pass;
    if ((c->show & SBC_SHOW_PAVEMENT) && ppf > 0.002)
        draw_pavement(c, a);
    if ((c->show & SBC_SHOW_TAXIWAYS) && ppf > LOD_TAXIWAY)
        for (pass = 0; pass < 2; pass++) /* every band before the first line on one */
            for (i = 0; i < a->s.n; i++) {
                const surf *s = &SURF(a)[i];
                const sbv_xy *p = PT(a) + s->first;
                if (s->kind != SBX_TAXIWAY || s->n < 2u || !box_meets(&s->box, &c->seen, s->width))
                    continue;
                if (pass == 0 && s->mark)
                    sbc_band(c, SBC_GROUND, p, s->n, s->width + 6.0 / ppf, 4.0f, mark_col(s->mark, C_TAXI));
                if (pass == 0 && (a->pv.n == 0 || !(c->show & SBC_SHOW_PAVEMENT) || s->mark))
                    sbc_band(c, SBC_GROUND, p, s->n, s->width, 1.2f, C_TAXI);
                if (pass == 1 && !thin && ppf > (a->pv.n ? 0.012 : LOD_CENTRE))
                    sbc_line(c, SBC_GROUND, p, s->n, ppf > 0.7 ? (float)(1.6 * ppf) : 1.1f, 0.0f,
                             a->pv.n ? fade(TONE(c)->centre, ppf, 0.005, 0.05) : fade(TONE(c)->centre, ppf, LOD_CENTRE, 0.1));
                if (pass == 1 && names && !QUIET(c))
                    taxi_names(c, a, s, (int)i);
            }
    if ((c->show & SBC_SHOW_TAXIWAYS) && names && QUIET(c))
        quiet_names(c, a);
}

static void draw_signs(sbc *c, const field *a)
{
    const int names = !MANY(c) || a == about_of(c);
    size_t i, k;
    for (i = 0; i < a->s.n; i++) {
        if (SURF(a)[i].kind == SBX_PARKING && (c->show & SBC_SHOW_STANDS))
            draw_stand(c, a, &SURF(a)[i], (int)i, names);
        if (SURF(a)[i].kind == SBX_HOLD && (c->show & SBC_SHOW_HOLDS))
            draw_hold(c, a, &SURF(a)[i], (int)i, names);
        if ((c->show & SBC_SHOW_POINTS) && c->v.ppf > LOD_TAXIWAY && SURF(a)[i].n > 1u)
            for (k = 0; k < SURF(a)[i].n; k++)
                sbc_symbol(c, SBC_LINES, PT(a)[SURF(a)[i].first + k], SBC_SQUARE, c->v.ppf > 0.05 ? 2.5f : 1.5f, 0.0f,
                           mark_col(SURF(a)[i].mark, TONE(c)->centre));
    }
}

/* One of several is so small, or not the one that the map is about: which is it? Its code says it, the numbers would not. */
static int has_code(const sbc *c, const field *a)
{
    return MANY(c) && (fmax(a->all.x1 - a->all.x0, a->all.y1 - a->all.y0) * c->v.ppf < SMALL_AIRPORT || (a != about_of(c) && in_view(c, middle_of(a))));
}

static void draw_airports(sbc *c)
{
    size_t i, k;
    if (c->show & SBC_SHOW_COAST)
        draw_coast(c);
    if (c->nport == 1u && c->port[0]->how == AS_RING) {
        draw_only_ring(c, c->port[0]);
        return;
    }
    for (k = 0; k < c->nport; k++)
        if (c->port[k]->how == AS_FIELD)
            runways_for_names(c, c->port[k]);
    for (k = 0; k < c->nport; k++)
        if (c->port[k]->how == AS_FIELD)
            draw_field(c, c->port[k]);
    c->num_at = c->lab.n;
    c->num_n = 0;
    for (k = 0; k < c->nport && (c->show & SBC_SHOW_RUNWAYS); k++)
        for (i = 0; c->port[k]->how == AS_FIELD && i < c->port[k]->s.n; i++)
            if (SURF(c->port[k])[i].kind == SBX_RUNWAY)
                draw_runway(c, c->port[k], &SURF(c->port[k])[i], (int)i, !has_code(c, c->port[k]));
    for (k = 0; k < c->nport; k++)
        if (c->port[k]->how == AS_FIELD)
            draw_signs(c, c->port[k]);
    number_runways(c);
    for (i = 0; i < 2u; i++) /* those that matter more lie over the others */
        for (k = 0; MANY(c) && k < c->nport; k++)
            if (c->port[k]->how == AS_RING && (c->port[k]->waiting > 0 || c->port[k] == at_of(c)) == (i > 0))
                draw_ring(c, c->port[k]);
    for (k = 0; MANY(c) && k < c->nport; k++) {
        field *a = c->port[k];
        const struct nk_vec2 m = at_screen(c, middle_of(a));
        const float w = (float)((a->all.x1 - a->all.x0) * c->v.ppf / 2.0), h = (float)((a->all.y1 - a->all.y0) * c->v.ppf / 2.0);
        if (a->how == AS_FIELD && has_code(c, a) && (c->show & SBC_SHOW_NAMES)) {
            sbc_avoid(c, nk_rect(m.x - w, m.y - h, 2.0f * w, 2.0f * h));
            name_airport(c, a, w, h);
        }
    }
}

/* ---- what is under the mouse ---------------------------------------------------------- */

/* A runway's number is a sign for that end of it, and covers what is under it. */
static int pick_number(const sbc *c, const field *only, float x, float y, sbc_hit *out)
{
    const sbv_label *l = c->lab.v;
    size_t i;
    for (i = c->num_at; i < c->num_at + c->num_n && i < c->lab.n; i++) {
        const uint64_t key = l[i].key;
        const field *a = NULL;
        size_t at = (size_t)(key >> 8 & 0xFFFFFFFFu), k;
        const surf *s;
        float dx, dy;
        int e = (int)(key & 1u);
        for (k = 0; k < c->nport && a == NULL; k++)
            a = c->port[k]->no == KEY_AIRPORT(key) ? c->port[k] : NULL;
        if (KEY_KIND(key) != KEY_RUNWAY || l[i].nplace == 0 || l[i].slot < 0 || a == NULL || at >= a->s.n || (only != NULL && a != only))
            continue; /* the airport's name, or not there */
        dx = x - l[i].place[l[i].slot].x;
        dy = y - l[i].place[l[i].slot].y;
        if (dx < 0.0f || dy < 0.0f || dx > l[i].w || dy > l[i].h)
            continue;
        s = &SURF(a)[at];
        gw_copy(out->icao, sizeof out->icao, a->icao);
        out->on = SBC_ON_RUNWAY;
        out->surface = (int)at;
        out->point = e ? (int)s->n - 1 : 0;
        out->seg = e ? (int)s->n - 2 : 0;
        out->t = e ? 1.0 : 0.0;
        out->at = PT(a)[s->first + (size_t)out->point];
        return 1;
    }
    return 0;
}

/* So near to its place or line the mouse is on what is drawn of it, in units. */
static double drawn_size(const surf *s, double ppf)
{
    switch (s->kind) {
    case SBX_PARKING:
        return fmax(6.0, s->have_dir ? span_ft(s->size) / 2.0 * 0.8 * ppf : 0.0);
    case SBX_HOLD:
        return fmax(6.0, fmin(14.0, s->width / 2.0 * 0.6 * ppf));
    case SBX_TAXIWAY:
        return fmax(4.0, fmin(20.0, s->width / 2.0 * 0.6 * ppf));
    case SBX_RUNWAY:
        break;
    }
    return s->width / 2.0 * ppf; /* anywhere on it */
}

/* The best thing of one airport, if it is better than *best. */
static void pick_at(const sbc *c, const field *a, sbv_xy at, double reach, unsigned what, double *best, sbc_hit *out)
{
    const double ppf = c->v.ppf;
    size_t i, k;
    for (i = 0; i < a->s.n; i++) {
        const surf *s = &SURF(a)[i];
        const sbv_xy *p = PT(a) + s->first;
        int on = s->kind == SBX_PARKING ? SBC_ON_STAND : s->kind == SBX_HOLD ? SBC_ON_HOLD :
                 s->kind == SBX_TAXIWAY ? SBC_ON_TAXIWAY : SBC_ON_RUNWAY;
        int point = on == SBC_ON_STAND || on == SBC_ON_HOLD;
        double size = drawn_size(s, ppf), r = on == SBC_ON_TAXIWAY ? reach : fmax(reach, size / ppf), d, t;
        if (!(what & (unsigned)on) || s->n == 0)
            continue;
        if (at.x < s->box.x0 - r || at.x > s->box.x1 + r || at.y < s->box.y0 - r || at.y > s->box.y1 + r)
            continue;
        for (k = 0; k + (point ? 0u : 1u) < s->n; k++) {
            double score;
            d = sbv_dist(at, p[k], point ? p[k] : p[k + 1u], &t);
            if (d > r)
                continue;
            /* on what is drawn: the nearer to its middle, the better; a runway is only the ground below. Beside it: how far */
            score = d * ppf > size ? d * ppf - size : on == SBC_ON_RUNWAY ? 0.0 : d * ppf / size - 1.0;
            if (score >= *best)
                continue;
            *best = score;
            gw_copy(out->icao, sizeof out->icao, a->icao);
            out->on = on;
            out->surface = (int)i;
            out->seg = point ? -1 : (int)k;
            out->t = t;
            out->at.x = point ? p[k].x : p[k].x + t * (p[k + 1u].x - p[k].x);
            out->at.y = point ? p[k].y : p[k].y + t * (p[k + 1u].y - p[k].y);
            out->units = on == SBC_ON_RUNWAY && d <= s->width / 2.0 ? 0.0 : d * ppf;
            out->point = point ? 0 : -1;
        }
    }
}

static int pick(const sbc *c, const field *only, float x, float y, double within, unsigned what, sbc_hit *out)
{
    const sbv_xy at = sbv_world(&c->v, (double)x, (double)y);
    const double reach = within / c->v.ppf;
    double best = HUGE_VAL;
    const field *of = NULL;
    size_t i, k;
    memset(out, 0, sizeof *out);
    out->surface = out->point = out->seg = -1;
    if (what & SBC_ON_RUNWAY && pick_number(c, only, x, y, out))
        return 1;
    for (i = 0; i < c->nport; i++) {
        const field *a = c->port[i];
        const double was = best;
        if (a->on != c->plane_no || (MANY(c) && a->how != AS_FIELD) || (only != NULL && a != only))
            continue; /* it is not drawn */
        pick_at(c, a, at, reach, what, &best, out);
        of = best < was ? a : of;
    }
    if (out->surface >= 0 && out->seg >= 0) { /* and one of its points, if there is one as near */
        const surf *s = &SURF(of)[out->surface];
        double d = reach;
        for (k = 0; k < s->n; k++) {
            sbv_xy p = PT(of)[s->first + k];
            double e = hypot(p.x - at.x, p.y - at.y);
            if (e <= d) {
                d = e;
                out->point = (int)k;
            }
        }
    }
    return out->surface >= 0;
}

int sbc_pick(const sbc *c, float x, float y, double within, unsigned what, sbc_hit *out) { return pick(c, NULL, x, y, within, what, out); }

int sbc_pick_of(const sbc *c, const char *icao, float x, float y, double within, unsigned what, sbc_hit *out)
{
    const field *a = port_of(c, icao);
    if (a != NULL)
        return pick(c, a, x, y, within, what, out);
    memset(out, 0, sizeof *out);
    out->surface = out->point = out->seg = -1;
    return 0;
}

/* ---- tags ----------------------------------------------------------------------------- */

/* How high a line of a tag is, with the lines over and under its text. */
static float row_h(const struct nk_user_font *f, unsigned bar)
{
    return f->height + 1.0f + (bar & SBC_BAR_OVER ? 2.0f : 0.0f) + (bar & SBC_BAR_UNDER ? 2.0f : 0.0f);
}

/* The places of a label so large, around its thing. */
static void places(const sbc_tag_def *d, struct nk_vec2 p, float w, float h, float (*out)[2])
{
    static const float side[8][2] = {{1, -1}, {1, 1}, {-1, -1}, {-1, 1}, {1, 0}, {-1, 0}, {0, -1}, {0, 1}};
    static const float under[8][2] = {{0, 1}, {0, -1}, {1, 0}, {-1, 0}, {1, 1}, {-1, 1}, {1, -1}, {-1, -1}};
    int i;
    for (i = 0; i < 8; i++) {
        const float *q = d->below ? under[i] : side[i];
        out[i][0] = q[0] > 0.0f ? p.x + d->gap : q[0] < 0.0f ? p.x - d->gap - w : p.x - w / 2.0f;
        out[i][1] = q[1] > 0.0f ? p.y + d->gap * (q[0] == 0.0f ? 1.0f : 0.3f)
                    : q[1] < 0.0f ? p.y - d->gap * (q[0] == 0.0f ? 1.0f : 0.3f) - h : p.y - h / 2.0f;
    }
}

/* The side that it goes to first is this one: the places in that order. */
static void towards(sbv_label *l, const sbc_tag_def *d, struct nk_vec2 p)
{
    float score[8], n = hypotf(d->to_x, d->to_y);
    int i, k;
    for (i = 0; i < 8; i++) {
        float x = l->place[i].x + l->w / 2.0f - p.x, y = l->place[i].y + l->h / 2.0f - p.y, m = hypotf(x, y);
        score[i] = m > 0.0f ? (x * d->to_x + y * d->to_y) / (m * n) + (x > 1.0f ? 0.12f : 0.0f) : 0.0f; /* to the right is easier to read */
        for (k = i; k > 0 && score[l->order[k - 1]] < score[i]; k--)
            l->order[k] = l->order[k - 1];
        l->order[k] = (uint8_t)i;
    }
    l->ordered = 1;
}

void sbc_tag(sbc *c, const sbc_tag_def *d)
{
    /* beside it first, a little up: where one looks for the name of something that moves */
    sbv_label *l;
    tag *t;
    struct nk_vec2 p;
    const struct nk_user_font *f = d->small ? c->f->small : c->f->mono;
    float w[2] = {0.0f, 0.0f}, h[2] = {0.0f, 0.0f}, pad = d->back.a ? 8.0f : 2.0f, at[8][2];
    int i, k;
    if (!in_view(c, d->at))
        return;
    l = room(&c->lab, 1, sizeof *l);
    t = room(&c->tags, 1, sizeof *t);
    if (l == NULL || t == NULL)
        return;
    memset(l, 0, sizeof *l);
    memset(t, 0, sizeof *t);
    p = at_screen(c, d->at);
    t->key = l->key = d->key;
    t->must = d->must;
    t->font = f;
    t->back = d->back;
    t->edge = d->edge;
    t->halo = d->halo;
    t->leader = d->leader;
    t->far_out = d->far_out;
    t->x = p.x;
    t->y = p.y;
    t->gap = d->gap;
    t->less = d->less;
    if (c->text.n == 0) /* a text at 0 is none */
        (void)keep_text(c, "");
    for (i = 0; i < SBC_TAG_LINES && d->line[i] != NULL; i++) {
        float tw = gw_text_w(f, d->line[i]);
        t->text[i] = keep_text(c, d->line[i]);
        t->col[i] = d->col[i];
        t->bar[i] = d->bar[i];
        if (d->tail[i] != NULL && d->tail[i][0] != '\0') {
            t->tail[i] = keep_text(c, d->tail[i]);
            t->tail_col[i] = d->tail_col[i];
            tw += (tw > 0.0f ? TAIL : 0.0f) + gw_text_w(c->f->small, d->tail[i]);
        }
        t->nline++;
        for (k = 0; k < 2; k++)
            if (k == 0 || i < d->less) {
                w[k] = tw > w[k] ? tw : w[k];
                h[k] += row_h(f, d->bar[i]);
            }
    }
    l->prio = d->must ? 1000 : 100 + d->prio;
    l->lines = d->lines;
    l->stays = d->stays;
    l->w = w[0] + pad;
    l->h = h[0] + (d->back.a ? 3.0f : 1.0f);
    l->nplace = d->on_it ? 1 : 8;
    places(d, p, l->w, l->h, at);
    if (d->on_it) {
        at[0][0] = p.x - l->w / 2.0f;
        at[0][1] = p.y - l->h / 2.0f;
    }
    for (i = 0; i < 8; i++) {
        l->place[i].x = at[i][0];
        l->place[i].y = at[i][1];
    }
    if ((d->to_x != 0.0f || d->to_y != 0.0f) && !d->on_it)
        towards(l, d, p);
    if (d->less > 0 && d->less < t->nline) {
        l->nless = 1;
        l->less[0].w = w[1] + pad;
        l->less[0].h = h[1] + (d->back.a ? 3.0f : 1.0f);
        places(d, p, l->less[0].w, l->less[0].h, at);
        for (i = 0; i < 8; i++) {
            l->less[0].place[i].x = at[i][0];
            l->less[0].place[i].y = at[i][1];
        }
    }
    c->lab.n++;
    c->tags.n++;
}

uint64_t sbc_tag_at(const sbc *c, float x, float y)
{
    size_t i;
    for (i = c->shown.n; i-- > 0;) {
        const shown *s = &((const shown *)c->shown.v)[i];
        if (gw_in_rect(s->r, x, y))
            return s->key;
    }
    return 0;
}

static float held_in(float v, float lo, float hi) { return v > hi ? (hi > lo ? hi : lo) : v < lo ? lo : v; }

/* Where a label was placed. */
static struct nk_rect where_it_is(const sbv_label *l)
{
    return l->size == 0 ? nk_rect(l->place[l->slot].x, l->place[l->slot].y, l->w, l->h)
                        : nk_rect(l->less[l->size - 1].place[l->slot].x, l->less[l->size - 1].place[l->slot].y, l->less[l->size - 1].w, l->less[l->size - 1].h);
}

/* A tag that must be seen, with no free place: over other names if it has to
 * be, but not over a runway's number. 0: everywhere about it something hangs over the map. */
static int squeezed_in(const sbc *c, size_t at, const sbv_rect *view, struct nk_rect *out)
{
    const sbv_label *l = c->lab.v, *a = &l[at];
    const tag *t = (const tag *)c->tags.v + at;
    int far_out, k;
    size_t i;
    for (far_out = 1; far_out < 10; far_out++) /* a little farther away there may be room */
        for (k = 0; k < a->nplace; k++) {
            int s = a->ordered ? a->order[k] : k;
            float dx = a->place[s].x + a->w / 2.0f - t->x, dy = a->place[s].y + a->h / 2.0f - t->y, d = hypotf(dx, dy),
                  by = d > 1.0f ? 9.0f * (float)far_out / d : 0.0f;
            sbv_rect r;
            r.x = a->place[s].x + dx * by;
            r.y = a->place[s].y + dy * by;
            r.w = a->w;
            r.h = a->h;
            r.x = held_in(r.x, view->x, view->x + view->w - r.w); /* at the edge of the map it slides along that */
            r.y = held_in(r.y, view->y, view->y + view->h - r.h);
            if ((t->x < r.x - 4.0f || t->x > r.x + r.w + 4.0f || t->y < r.y - 4.0f || t->y > r.y + r.h + 4.0f) && sbv_is_free(&c->placer, *view, r)) {
                *out = nk_rect(r.x, r.y, r.w, r.h);
                return 1;
            }
        }
    for (far_out = 0; far_out < 8; far_out++)
        for (k = 0; k < a->nplace; k++) {
            float dx = a->place[k].x + a->w / 2.0f - t->x, dy = a->place[k].y + a->h / 2.0f - t->y, d = hypotf(dx, dy),
                  by = d > 1.0f ? 14.0f * (float)far_out / d : 0.0f;
            struct nk_rect r = nk_rect(a->place[k].x + dx * by, a->place[k].y + dy * by, a->w, a->h);
            if (r.x < view->x || r.y < view->y || r.x + r.w > view->x + view->w || r.y + r.h > view->y + view->h || sbc_covered(c, r))
                continue;
            for (i = 0; i < c->lab.n; i++) { /* not over a runway's number, nor over another that must be seen */
                struct nk_rect o;
                if (i == at || l[i].slot < 0 || (!l[i].fixed && !((const tag *)c->tags.v)[i].must))
                    continue;
                o = where_it_is(&l[i]);
                if (r.x < o.x + o.w && r.x + r.w > o.x && r.y < o.y + o.h && r.y + r.h > o.y)
                    break;
            }
            if (i >= c->lab.n) {
                *out = r;
                return 1;
            }
        }
    *out = nk_rect(held_in(a->place[0].x, view->x, view->x + view->w - a->w), held_in(a->place[0].y, view->y, view->y + view->h - a->h), a->w, a->h);
    return !sbc_covered(c, *out);
}

/* Nothing of what is shown is there. */
static int is_room(const sbc *c, const sbv_rect *view, struct nk_rect r)
{
    const sbv_label *l = c->lab.v;
    size_t k;
    sbv_rect q;
    q.x = r.x;
    q.y = r.y;
    q.w = r.w;
    q.h = r.h;
    if (r.x < view->x || r.y < view->y || r.x + r.w > view->x + view->w || r.y + r.h > view->y + view->h || !sbv_is_free(&c->placer, *view, q))
        return 0;
    for (k = 0; k < c->lab.n; k++)
        if (l[k].slot >= 0) {
            struct nk_rect o = where_it_is(&l[k]);
            if (r.x < o.x + o.w && r.x + r.w > o.x && r.y < o.y + o.h && r.y + r.h > o.y)
                return 0;
        }
    return 1;
}

/* A tag with a line to its place, and no room beside it: a little farther away. Where it was in the last frame, if that is still free. */
static void farther_out(sbc *c, size_t at, const sbv_rect *view)
{
    sbv_label *a = (sbv_label *)c->lab.v + at;
    const tag *t = (const tag *)c->tags.v + at;
    const shown *s = c->shown.v;
    struct nk_rect r = nk_rect(0.0f, 0.0f, a->w, a->h);
    float by;
    size_t i;
    int k, found = 0;
    for (i = 0; i < c->shown.n && !found; i++)
        if (s[i].key == t->key) {
            r.x = t->x + s[i].r.x - s[i].x;
            r.y = t->y + s[i].r.y - s[i].y;
            found = is_room(c, view, r);
            break;
        }
    for (by = 8.0f; by <= t->far_out && !found; by += 8.0f)
        for (k = 0; k < a->nplace && !found; k++) {
            float dx = a->place[k].x + a->w / 2.0f - t->x, dy = a->place[k].y + a->h / 2.0f - t->y, d = hypotf(dx, dy);
            r.x = a->place[k].x + (d > 1.0f ? dx * by / d : 0.0f);
            r.y = a->place[k].y + (d > 1.0f ? dy * by / d : 0.0f);
            found = is_room(c, view, r);
        }
    if (found) {
        a->place[0].x = r.x;
        a->place[0].y = r.y;
        a->slot = 0;
        a->size = 0;
        return;
    }
    r.w = a->less[0].w;
    r.h = a->less[0].h;
    for (by = 0.0f; t->key >= OWN && a->nless > 0 && by <= t->far_out; by += 8.0f) /* an airport: its code alone */
        for (k = 0; k < a->nplace; k++) {
            const float dx = a->less[0].place[k].x + r.w / 2.0f - t->x, dy = a->less[0].place[k].y + r.h / 2.0f - t->y, d = hypotf(dx, dy);
            r.x = a->less[0].place[k].x + (d > 1.0f ? dx * by / d : 0.0f);
            r.y = a->less[0].place[k].y + (d > 1.0f ? dy * by / d : 0.0f);
            if (!is_room(c, view, r))
                continue;
            a->less[0].place[0].x = r.x;
            a->less[0].place[0].y = r.y;
            a->slot = 0;
            a->size = 1;
            return;
        }
}

/* Tags that must be seen and found no room are put in all the same; others in their way go, rather than show half. */
static void squeeze_in(sbc *c, const sbv_rect *view)
{
    sbv_label *l = c->lab.v;
    const tag *t = c->tags.v;
    size_t i, k;
    for (i = 0; i < c->lab.n; i++) {
        struct nk_rect r;
        if (!t[i].must || l[i].slot >= 0)
            continue;
        if (!squeezed_in(c, i, view, &r))
            continue;
        l[i].place[0].x = r.x;
        l[i].place[0].y = r.y;
        l[i].slot = 0;
        l[i].size = 0;
        for (k = 0; k < c->lab.n; k++)
            if (l[k].slot >= 0 && !t[k].must && !l[k].fixed) {
                struct nk_rect o = where_it_is(&l[k]);
                if (r.x < o.x + o.w && r.x + r.w > o.x && r.y < o.y + o.h && r.y + r.h > o.y)
                    l[k].slot = -1;
            }
    }
    for (i = 0; i < c->lab.n; i++)
        if (!t[i].must && t[i].far_out > 0.0f && l[i].slot < 0)
            farther_out(c, i, view);
}

/* A text of the tags as an item. 0, or -1 (no memory). */
static int put_text(sbc *c, int layer, float x, float y, size_t at, const struct nk_user_font *f, struct nk_color col, struct nk_color halo)
{
    size_t first = c->dp.n;
    item *it;
    if (put_pt(c, snap(c, x), snap(c, y)) != 0 || put_pt(c, gw_text_w(f, (const char *)c->text.v + at), f->height) != 0)
        return -1;
    it = add_item(c, layer, I_TEXT, col);
    if (it == NULL)
        return -1;
    it->font = f;
    it->first = at;
    it->n = first;
    it->halo = halo;
    return 0;
}

/* What is below an airport's code is small. */
static const struct nk_user_font *row_font(const sbc *c, const tag *t, int k) { return k > 0 && t->key >= OWN ? c->f->small : t->font; }

/* One line of a tag, w wide, from x on, y its top: the text, what is small behind it, and lines over and under it. */
static int put_row(sbc *c, int layer, const tag *t, int k, float x, float y, float w)
{
    const char *z = (const char *)c->text.v;
    float lift = t->bar[k] & SBC_BAR_OVER ? 2.0f : 0.0f;
    const struct nk_user_font *f = row_font(c, t, k);
    struct nk_color thin = t->col[k];
    if (put_text(c, layer, x, y + lift, t->text[k], f, t->col[k], t->halo) != 0)
        return -1;
    if (t->bar[k] & SBC_BAR_OVER)
        sbc_fill(c, layer, nk_rect(snap(c, x), snap(c, y + 1.0f), w, 1.0f), 0.0f, thin);
    if (t->bar[k] & SBC_BAR_UNDER)
        sbc_fill(c, layer, nk_rect(snap(c, x), snap(c, y + lift + f->height + 1.0f), w, 1.0f), 0.0f, thin);
    if (t->tail[k] != 0)
        return put_text(c, layer, x + (z[t->text[k]] ? w + TAIL : 0.0f), y + lift + (f->height - c->f->small->height) / 2.0f, t->tail[k], c->f->small,
                        t->tail_col[k], t->halo);
    return 0;
}

static void leader(sbc *c, const tag *t, struct nk_rect r)
{
    float ex = held_in(t->x, r.x, r.x + r.w), ey = held_in(t->y, r.y + 2.0f, r.y + r.h - 2.0f), dx = ex - t->x, dy = ey - t->y,
          d = hypotf(dx, dy), in = t->gap * 0.75f;
    size_t first = c->dp.n;
    if (d > in + 1.0f && put_pt(c, t->x + dx * in / d, t->y + dy * in / d) == 0 && put_pt(c, ex, ey) == 0) {
        struct nk_color thin = t->col[0];
        thin.a = 120;
        points_item(c, SBC_NAMES, I_LINE, first, 1.0f, thin);
    }
}

static void place_labels(sbc *c, const sbv_rect *keep, size_t nkeep)
{
    sbv_label *l = c->lab.v;
    const tag *t = c->tags.v;
    sbv_rect view;
    size_t i;
    int k, pass, layer;
    view.x = c->area.x + 2.0f;
    view.y = c->area.y + 2.0f;
    view.w = c->area.w - 4.0f;
    view.h = c->area.h - 4.0f;
    sbv_place(&c->placer, l, c->lab.n, view, keep, nkeep);
    squeeze_in(c, &view);
    c->shown.n = 0;
    c->stat.labels = c->lab.n;
    for (pass = 0; pass < 2; pass++) /* those that must be seen are above the others */
        for (i = 0; i < c->lab.n; i++) {
            struct nk_rect r;
            float y, pad = t[i].back.a ? 4.0f : 1.0f;
            int left, boxed = t[i].back.a != 0;
            if ((t[i].must != 0) != pass || l[i].slot < 0)
                continue;
            r = where_it_is(&l[i]);
            r.x = snap(c, held_in(r.x, view.x, view.x + view.w - r.w));
            r.y = snap(c, held_in(r.y, view.y, view.y + view.h - r.h));
            layer = l[i].fixed ? SBC_LINES : SBC_NAMES; /* aircraft pass over the runways' numbers */
            if (t[i].leader)
                leader(c, &t[i], r);
            if (t[i].edge.a)
                sbc_fill(c, layer, nk_rect(r.x - 1.0f, r.y - 1.0f, r.w + 2.0f, r.h + 2.0f), 4.0f, t[i].edge);
            if (boxed)
                sbc_fill(c, layer, r, 3.0f, t[i].back);
            y = r.y + (t[i].key >= OWN ? 1.0f : boxed ? 2.0f : 0.0f);
            left = t[i].key >= OWN ? t[i].nline > 1 && r.x + r.w <= t[i].x ? 1 : t[i].nline > 1 && r.x >= t[i].x ? -1 : 0
                   : !boxed ? (r.x + r.w <= t[i].x ? 1 : r.x >= t[i].x ? -1 : 0) : -1; /* 1: it ends at its symbol, 0: it is above or below */
            for (k = 0; k < (l[i].size > 0 ? t[i].less : t[i].nline); k++) {
                const char *z = (const char *)c->text.v;
                float w = gw_text_w(row_font(c, &t[i], k), z + t[i].text[k]), all = w, x;
                if (t[i].tail[k] != 0)
                    all += (w > 0.0f ? TAIL : 0.0f) + gw_text_w(c->f->small, z + t[i].tail[k]);
                x = left < 0 ? r.x + pad : left > 0 ? r.x + r.w - pad - all : r.x + (r.w - all) / 2.0f;
                if ((w > 0.0f || t[i].tail[k] != 0) && put_row(c, layer, &t[i], k, x, y, w) != 0)
                    return;
                y += row_h(row_font(c, &t[i], k), t[i].bar[k]);
            }
            if (KEY_KIND(t[i].key) == KEY_AIRPORT_NAME && t[i].key >= OWN)
                for (k = 0; k < (int)c->nport; k++)
                    if (c->port[k]->no == KEY_AIRPORT(t[i].key))
                        c->port[k]->name = r;
            c->stat.shown++;
            if (t[i].key < OWN) {
                shown *s = room(&c->shown, 1, sizeof *s);
                if (s != NULL) {
                    s->key = t[i].key;
                    s->r = r;
                    s->x = t[i].x;
                    s->y = t[i].y;
                    s->boxed = boxed;
                    c->shown.n++;
                }
            }
        }
}

/* ---- a frame -------------------------------------------------------------------------- */

void sbc_block(sbc *c, struct nk_rect r)
{
    if (c->nblock < BLOCKS)
        c->block[c->nblock++] = r;
}

int sbc_blocked(const sbc *c, struct nk_rect r)
{
    int i;
    for (i = 0; i < c->nblock; i++)
        if (r.x < c->block[i].x + c->block[i].w && r.x + r.w > c->block[i].x && r.y < c->block[i].y + c->block[i].h && r.y + r.h > c->block[i].y)
            return 1;
    return 0;
}

static void see(sbc *c)
{
    sbv_xy a = sbv_world(&c->v, (double)c->v.x - EDGE, (double)(c->v.y + c->v.h) + EDGE),
           b = sbv_world(&c->v, (double)(c->v.x + c->v.w) + EDGE, (double)c->v.y - EDGE);
    c->seen.x0 = a.x;
    c->seen.y0 = a.y;
    c->seen.x1 = b.x;
    c->seen.y1 = b.y;
}

static void mouse(sbc *c, const struct nk_input *in, double now, int live)
{
    sbc_mouse *m = &c->m;
    float x = in->mouse.pos.x, y = in->mouse.pos.y;
    int down[2], i, grab = c->grab;
    memset(m, 0, sizeof *m);
    m->x = x;
    m->y = y;
    m->shift = in->keyboard.keys[NK_KEY_SHIFT].down != 0;
    m->ctrl = in->keyboard.keys[NK_KEY_CTRL].down != 0;
    down[0] = in->mouse.buttons[NK_BUTTON_LEFT].down != 0;
    down[1] = in->mouse.buttons[NK_BUTTON_RIGHT].down != 0 || in->mouse.buttons[NK_BUTTON_MIDDLE].down != 0;
    m->over = live && gw_in_rect(c->area, x, y);
    c->by_mouse = c->wheel = 0;
    for (i = 0; i < c->nblock && m->over; i++)
        if (gw_in_rect(c->block[i], x, y))
            m->over = 0;
    if (!live)
        c->held = c->grab = 0;
    if (m->over && in->mouse.scroll_delta.y != 0.0f) {
        double f = pow(1.18, (double)in->mouse.scroll_delta.y);
        sbv_zoom(&c->v, f > 4.0 ? 4.0 : f < 0.25 ? 0.25 : f, (double)x, (double)y);
        c->by_mouse = c->wheel = 1;
        by_hand(c);
    }
    if (c->held) {
        int k = c->held - 1;
        if (!c->moved && (fabsf(x - c->px) > CLICK_MOVE || fabsf(y - c->py) > CLICK_MOVE))
            c->moved = 1;
        if (c->moved && !c->grab) {
            sbv_pan(&c->v, (double)(x - c->lx), (double)(y - c->ly));
            by_hand(c);
            c->by_mouse = 1;
            c->lx = x;
            c->ly = y;
        }
        m->from_x = c->px;
        m->from_y = c->py;
        m->from = c->pressed;
        m->moved = c->moved;
        m->drag = c->grab;
        if (!down[k]) {
            if (c->moved)
                m->drop = grab;
            else if (k == 0) {
                m->click = 1;
                m->x = c->px;
                m->y = c->py;
                m->twice = now - c->clicked_s < TWICE_S && fabsf(c->clicked_x - c->px) + fabsf(c->clicked_y - c->py) < 8.0f;
                c->clicked_s = m->twice ? -10.0 : now;
                c->clicked_x = c->px;
                c->clicked_y = c->py;
            } else
                m->menu = 1;
            m->drag = 0;
            c->held = c->grab = 0;
        }
    } else if (m->over)
        for (i = 0; i < 2; i++)
            if (down[i] && !c->was_down[i]) {
                c->held = i + 1;
                c->grab = c->moved = 0;
                c->px = c->lx = x;
                c->py = c->ly = y;
                c->pressed = sbv_world(&c->v, (double)x, (double)y);
                m->press = i == 0;
                break;
            }
    c->was_down[0] = down[0];
    c->was_down[1] = down[1];
    m->at = sbv_world(&c->v, (double)m->x, (double)m->y);
}

/* With several airports the map's plane goes where the view goes. */
static void follow(sbc *c)
{
    const double x = c->by_mouse ? (double)c->m.x : (double)(c->v.x + c->v.w / 2.0f), y = c->by_mouse ? (double)c->m.y : (double)(c->v.y + c->v.h / 2.0f);
    const sbv_plane was = c->plane;
    if (c->several && c->have_was && c->was_no == c->plane_no && c->was.w == c->v.w && c->was.h == c->v.h &&
        sbv_follow(&c->plane, &c->v, sbv_moved(&c->was, &c->v), x, y, &c->follows)) {
        replaned(c, &was, x, y);
        c->m.at = sbv_world(&c->v, (double)c->m.x, (double)c->m.y);
        c->m.from = c->pressed;
    }
    c->was = c->v;
    c->was_no = c->plane_no;
    c->have_was = 1;
}

static double off_middle(const sbc *c, const field *a)
{
    const sbv_xy m = middle_of(a);
    return hypot(m.x - c->v.cx, m.y - c->v.cy);
}

/* Which airport the map is at: the one that it was at, until that is out of the view and another one is about the middle, or the middle is
 * on an approach to another one: that is near, and this one is not. */
static void where_it_is_at(sbc *c)
{
    const double w = (double)c->v.w / c->v.ppf / 2.0, h = (double)c->v.h / c->v.ppf / 2.0;
    double least = HUGE_VAL, near_by = BY_NM * SBV_FT_PER_NM;
    field *to = NULL, *by = NULL;
    sbv_box all, mid;
    size_t i;
    if (c->at == NULL)
        c->at = first_of(c);
    if (!MANY(c) || c->at == NULL || c->held)
        return;
    all.x0 = c->v.cx - w, all.x1 = c->v.cx + w, all.y0 = c->v.cy - h, all.y1 = c->v.cy + h;
    mid.x0 = c->v.cx - w / 2.0, mid.x1 = c->v.cx + w / 2.0, mid.y0 = c->v.cy - h / 2.0, mid.y1 = c->v.cy + h / 2.0;
    if (box_meets(&c->at->all, &all, 0.0))
        return;
    for (i = 0; i < c->nport; i++) {
        field *a = c->port[i];
        const double d = off_middle(c, a);
        if (a->have && d < least && box_meets(&a->all, &mid, 0.0)) {
            least = d;
            to = a;
        }
        if (a->have && d < near_by) {
            near_by = d;
            by = a;
        }
    }
    if (to == NULL && by != NULL && (c->at->all.x0 > c->at->all.x1 || near_by + MUCH_NM * SBV_FT_PER_NM < off_middle(c, c->at)))
        to = by;
    c->at = to != NULL ? to : c->at;
}

void sbc_begin(sbc *c, struct nk_context *ctx, struct nk_rect area, const gui_fonts *f, float scale, double now, int live)
{
    int i, resized;
    c->ctx = ctx;
    c->f = f;
    c->scale = scale > 0.1f ? scale : 1.0f;
    resized = !c->placed || area.w != c->v.w || area.h != c->v.h || area.x != c->v.x || area.y != c->v.y;
    if (resized) {
        if (c->placed && (!c->fitted || c->keep_it)) { /* what is seen stays where it is on the screen */
            double dx = (double)(area.x + area.w / 2.0f - c->v.x - c->v.w / 2.0f) / c->v.ppf,
                   dy = (double)(area.y + area.h / 2.0f - c->v.y - c->v.h / 2.0f) / c->v.ppf;
            c->v.cx += dx;
            c->v.cy -= dy;
            c->glide_from.x += dx;
            c->glide_from.y -= dy;
            c->glide_to.x += dx;
            c->glide_to.y -= dy;
        }
        c->v.x = area.x;
        c->v.y = area.y;
        c->v.w = area.w > 1.0f ? area.w : 1.0f;
        c->v.h = area.h > 1.0f ? area.h : 1.0f;
        if (c->fitted && !c->keep_it)
            fit_all(c, c->fitted);
        c->placed = 1;
        if (c->asked == 1)
            sbc_look(c, c->ask_at[0], c->ask_nm);
        else if (c->asked == 2)
            sbv_fit(&c->v, sbc_xy(c, c->ask_at[0]), sbc_xy(c, c->ask_at[1]), 48.0);
        c->asked = 0;
    }
    c->keep_it = 0;
    if (c->glide)
        glide(c, now);
    c->area = area;
    c->it.n = c->dp.n = c->text.n = c->lab.n = c->tags.n = c->keep.n = c->strip.n = c->num_at = c->num_n = 0;
    c->sign.n = c->beside.n = 0;
    memset(&c->stat, 0, sizeof c->stat);
    for (i = 0; i < SBC_LAYERS; i++)
        c->head[i] = c->tail[i] = -1;
    /* a list that hangs open over the window takes the mouse */
    if (ctx->current->layout->flags & NK_WINDOW_ROM || (ctx->current->popup.win != NULL && ctx->current->popup.type != NK_PANEL_TOOLTIP))
        live = 0;
    mouse(c, &ctx->input, now, live);
    follow(c);
    see(c);
    where_it_is_at(c);
    look_at_airports(c);
    {
        sbc_hit h;
        c->under = -1;
        c->under_of = NULL;
        if (QUIET(c) && c->m.over && !c->held && sbc_pick(c, c->m.x, c->m.y, 5.0, SBC_ON_STAND | SBC_ON_HOLD, &h)) {
            c->under = h.surface;
            c->under_of = named(c, h.icao);
        }
    }
    {
        sbv_rect view;
        double x, y;
        view.x = area.x, view.y = area.y, view.w = area.w, view.h = area.h;
        sbv_screen(&c->v, c->cells, &x, &y);
        (void)sbv_lines_begin(&c->placer, view, x, y); /* without memory names may lie on lines */
    }
    draw_airports(c);
}

sbc_mouse sbc_mouse_of(const sbc *c) { return c->m; }

void sbc_grab(sbc *c)
{
    if (c->held == 1)
        c->grab = 1;
}

/* A ring without a name says nothing: one where nobody is goes when there is no place for it. */
static void leave_out(sbc *c)
{
    size_t i, k;
    for (k = 0; MANY(c) && k < c->nport; k++) {
        field *a = c->port[k];
        a->left_out = a->how == AS_RING && a->nitem > 0 && (c->show & SBC_SHOW_NAMES) && a->name.w <= 0.0f && nobody_there(c, a);
        for (i = 0; a->left_out && i < a->nitem; i++) {
            ITEM(c)[a->item + i].kind = I_LINE;
            ITEM(c)[a->item + i].n = 0;
        }
    }
}

void sbc_end(sbc *c)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(c->ctx);
    struct nk_rect clip = cv->clip;
    sbv_bar bar = sbv_scale_bar(c->v.ppf, 130.0);
    char z[48], n[24];
    gm_str s;
    size_t first;
    float x = c->area.x + 14.0f, y = c->area.y + c->area.h - 14.0f, w = (float)bar.units;
    avoid_covers(c);
    place_labels(c, c->keep.v, c->keep.n);
    leave_out(c);
    sbc_fill(c, SBC_TOP, nk_rect(x - 6.0f, y - 20.0f, w + 12.0f, 26.0f), 4.0f, nk_rgba(12, 16, 22, 200));
    first = c->dp.n;
    if (put_pt(c, x, y - 5.0f) == 0 && put_pt(c, x, y) == 0 && put_pt(c, x + w, y) == 0 && put_pt(c, x + w, y - 5.0f) == 0)
        points_item(c, SBC_TOP, I_LINE, first, 1.5f, GW_DIM);
    gm_str_init(&s, n, sizeof n);
    gm_str_fixed(&s, bar.value, bar.value < 1.0 ? 1 : 0);
    (void)text_snprintf(z, sizeof z, bar.nm ? T(gui_sweatbox_map_scale_miles) : T(gui_sweatbox_map_scale_feet), n);
    sbc_text(c, SBC_TOP, x + 5.0f, y - 16.0f, z, c->f->small, GW_DIM);
    c->nover = c->nblock;
    c->nblock = 0;
    c->stat.items = c->it.n;
    c->stat.points = c->dp.n;
    nk_fill_rect(cv, c->area, 0.0f, C_SEA);
    nk_push_scissor(cv, c->area);
    nk_push_custom(cv, c->area, replay, nk_handle_ptr(c));
    nk_push_scissor(cv, clip);
}

sbc_stats sbc_stat(const sbc *c) { return c->stat; }

const sbc *sbc_of(const struct nk_command_custom *k) { return k->callback == replay ? k->callback_data.ptr : NULL; }

void sbc_each_text(const sbc *c, void (*fn)(void *ud, float x, float y, float w, float h, const char *z, struct nk_color col),
                   void *ud)
{
    size_t i;
    for (i = 0; i < c->it.n; i++) {
        const item *it = &ITEM(c)[i];
        if (it->kind == I_TEXT)
            fn(ud, DP(c)[it->n].x, DP(c)[it->n].y, DP(c)[it->n + 1u].x, DP(c)[it->n + 1u].y,
               (const char *)c->text.v + it->first, it->col);
    }
}

void sbc_each_beside(const sbc *c, void (*fn)(void *ud, float x0, float y0, float x1, float y1), void *ud)
{
    const sbv_xy *k = c->beside.v;
    size_t i;
    for (i = 0; i + 1u < c->beside.n; i += 2u)
        fn(ud, (float)k[i].x, (float)k[i].y, (float)k[i + 1u].x, (float)k[i + 1u].y);
}

void sbc_each_line(const sbc *c, void (*fn)(void *ud, float x0, float y0, float x1, float y1, float width, struct nk_color col), void *ud)
{
    size_t i;
    for (i = 0; i < c->it.n; i++) {
        const item *it = &ITEM(c)[i];
        if (it->kind == I_LINE && it->n == 2u)
            fn(ud, DP(c)[it->first].x, DP(c)[it->first].y, DP(c)[it->first + 1u].x, DP(c)[it->first + 1u].y, it->width, it->col);
    }
}

void sbc_each_cover(const sbc *c, void (*fn)(void *ud, struct nk_rect r), void *ud)
{
    int i;
    for (i = 0; i < c->nover; i++)
        if (!over_all(c, c->block[i]))
            fn(ud, c->block[i]);
    fn(ud, scale_at(c));
}

void sbc_each_tag(const sbc *c, void (*fn)(void *ud, uint64_t key, struct nk_rect r, int boxed), void *ud)
{
    const shown *s = c->shown.v;
    size_t i;
    for (i = 0; i < c->shown.n; i++)
        fn(ud, s[i].key, s[i].r, s[i].boxed);
}

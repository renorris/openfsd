/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "gui/sbxsign.h"

#include <math.h>

#define PI 3.14159265358979323846
#define MOST 40

typedef struct {
    struct nk_draw_list *l;
    const sgn *s;
    float ux, uy; /* `dir` as a direction in the window */
} pen;

/* A place beside the middle: along `dir`, and to the right of it. */
static struct nk_vec2 at(const pen *p, float ahead, float right)
{
    return nk_vec2(p->s->x + ahead * p->ux - right * p->uy, p->s->y + ahead * p->uy + right * p->ux);
}

static void outline(const pen *p, const struct nk_vec2 *v, unsigned n, float width, struct nk_color c)
{
    nk_draw_list_stroke_poly_line(p->l, v, n, c, NK_STROKE_CLOSED, width, NK_ANTI_ALIASING_ON);
}

static void fill(const pen *p, const struct nk_vec2 *v, unsigned n, struct nk_color c)
{
    if (c.a > 0)
        nk_draw_list_fill_poly_convex(p->l, v, n, c, NK_ANTI_ALIASING_ON);
}

static unsigned round_of(const pen *p, float r, struct nk_vec2 *v)
{
    unsigned i, n = r < 3.0f ? 12u : r < 8.0f ? 24u : MOST;
    for (i = 0; i < n; i++) {
        double a = 2.0 * PI * i / n;
        v[i] = nk_vec2(p->s->x + r * (float)sin(a), p->s->y - r * (float)cos(a));
    }
    return n;
}

static void disc(const pen *p, float r, struct nk_color c)
{
    struct nk_vec2 v[MOST];
    unsigned n = round_of(p, r, v);
    fill(p, v, n, c);
}

static void ring(const pen *p, float r, float width, struct nk_color c)
{
    struct nk_vec2 v[MOST];
    unsigned n = round_of(p, r, v);
    outline(p, v, n, width, c);
}

/* Four points, the sides between them drawn in: what charts have for a waypoint. */
static void star(const pen *p, float r)
{
    static const float in[3][2] = {{0.42f, 0.17f}, {0.25f, 0.25f}, {0.17f, 0.42f}}; /* from one point to the next: a curve */
    struct nk_vec2 v[16], k[4];
    unsigned i, j;
    for (i = 0; i < 4; i++) {
        double a = PI / 2.0 * i;
        float ax = (float)sin(a), ay = -(float)cos(a), bx = -ay, by = ax;
        v[i * 4u] = nk_vec2(p->s->x + r * ax, p->s->y + r * ay);
        for (j = 0; j < 3; j++)
            v[i * 4u + 1u + j] = nk_vec2(p->s->x + r * (in[j][0] * ax + in[j][1] * bx), p->s->y + r * (in[j][0] * ay + in[j][1] * by));
    }
    for (i = 0; i < 4; i++) { /* it is hollow at its sides: each of its points with the middle, and what is between them */
        k[0] = v[i * 4u];
        k[1] = v[i * 4u + 1u];
        k[2] = nk_vec2(p->s->x, p->s->y);
        k[3] = v[(i * 4u + 15u) % 16u];
        fill(p, k, 4, p->s->fill);
        k[0] = k[2];
        k[2] = v[i * 4u + 2u];
        k[3] = v[i * 4u + 3u];
        fill(p, k, 4, p->s->fill);
    }
    outline(p, v, 16, p->s->width, p->s->line);
}

/* A cross of four arms that grow wider: the final approach fix. */
static void maltese(const pen *p, float r)
{
    unsigned i;
    for (i = 0; i < 4; i++) {
        double a = PI / 2.0 * i;
        float ax = (float)sin(a), ay = -(float)cos(a), bx = -ay, by = ax;
        struct nk_vec2 v[4];
        v[0] = nk_vec2(p->s->x + r * 0.12f * bx, p->s->y + r * 0.12f * by);
        v[1] = nk_vec2(p->s->x + r * (ax + 0.55f * bx), p->s->y + r * (ay + 0.55f * by));
        v[2] = nk_vec2(p->s->x + r * (ax - 0.55f * bx), p->s->y + r * (ay - 0.55f * by));
        v[3] = nk_vec2(p->s->x - r * 0.12f * bx, p->s->y - r * 0.12f * by);
        fill(p, v, 4, p->s->line);
    }
}

static void polygon(const pen *p, const float (*k)[2], unsigned n, float r)
{
    struct nk_vec2 v[8];
    unsigned i;
    for (i = 0; i < n; i++)
        v[i] = nk_vec2(p->s->x + r * k[i][0], p->s->y + r * k[i][1]);
    fill(p, v, n, p->s->fill);
    outline(p, v, n, p->s->width, p->s->line);
}

/* A racetrack beside its fix: the inbound leg ends there. right: the side that it turns to. */
static void racetrack(const pen *p, float r, float side)
{
    struct nk_vec2 v[MOST];
    unsigned i, n = 0;
    float half = r * 0.62f, back = r * 1.9f;
    for (i = 0; i <= 8u; i++) { /* the turn at the fix */
        double a = PI * i / 8.0;
        v[n++] = at(p, half * (float)sin(a), side * half * (1.0f - (float)cos(a)));
    }
    for (i = 0; i <= 8u; i++) {
        double a = PI * i / 8.0;
        v[n++] = at(p, -back - half * (float)sin(a), side * half * (1.0f + (float)cos(a)));
    }
    fill(p, v, n, p->s->fill);
    outline(p, v, n, p->s->width, p->s->line);
}

void sgn_draw(struct nk_draw_list *l, const sgn *s)
{
    static const float tri[3][2] = {{0.0f, -1.1f}, {0.98f, 0.62f}, {-0.98f, 0.62f}}, box[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}},
                       hex[6][2] = {{-0.5f, -0.87f}, {0.5f, -0.87f}, {1.0f, 0.0f}, {0.5f, 0.87f}, {-0.5f, 0.87f}, {-1.0f, 0.0f}};
    /* one that is filled with the colour of its lines has its inner parts dark */
    int full = s->fill.a > 0 && s->fill.r == s->line.r && s->fill.g == s->line.g && s->fill.b == s->line.b;
    struct nk_vec2 v[4];
    pen p, in;
    sgn inner = *s;
    float r = s->r;
    unsigned i;
    p.l = l;
    p.s = s;
    p.ux = (float)sin((double)s->dir * PI / 180.0);
    p.uy = -(float)cos((double)s->dir * PI / 180.0);
    in = p;
    in.s = &inner;
    if (full) {
        inner.line = inner.fill = nk_rgb(15, 18, 23);
        inner.width = 1.0f;
    }
    switch (s->sign) {
    case SBN_SIGN_WAYPOINT: star(&p, r * 1.25f); break;
    case SBN_SIGN_FLYOVER:
        disc(&p, r * 1.3f, s->fill);
        ring(&p, r * 1.3f, s->width, s->line);
        star(&in, r * (full ? 0.95f : 1.05f));
        break;
    case SBN_SIGN_FIX: polygon(&p, tri, 3, r); break;
    case SBN_SIGN_VOR:
        polygon(&p, hex, 6, r);
        disc(&p, r * 0.24f, inner.line);
        break;
    case SBN_SIGN_VORDME:
        polygon(&p, box, 4, r);
        if (!full)
            inner.fill.a = 0;
        polygon(&in, hex, 6, r * (full ? 0.8f : 0.98f));
        disc(&p, r * 0.24f, s->line);
        break;
    case SBN_SIGN_DME:
        polygon(&p, box, 4, r * 0.85f);
        disc(&p, r * 0.24f, inner.line);
        break;
    case SBN_SIGN_NDB: /* dots round a dot */
        disc(&p, r * 1.25f, s->fill);
        disc(&p, r * 0.3f, inner.line);
        for (i = 0; i < 10u; i++) {
            pen q = p;
            sgn dot = *s;
            double a = 2.0 * PI * i / 10.0;
            dot.x += r * (float)sin(a);
            dot.y -= r * (float)cos(a);
            q.s = &dot;
            disc(&q, r * 0.17f, inner.line);
        }
        break;
    case SBN_SIGN_FAF:
        disc(&p, r * 1.4f, s->fill);
        maltese(&in, r * (full ? 0.95f : 1.15f));
        break;
    case SBN_SIGN_RUNWAY: /* from the threshold on, with a little of the centre line before it */
        v[0] = at(&p, 0.0f, -r * 0.42f);
        v[1] = at(&p, 0.0f, r * 0.42f);
        v[2] = at(&p, r * 2.4f, r * 0.42f);
        v[3] = at(&p, r * 2.4f, -r * 0.42f);
        fill(&p, v, 4, s->line);
        break;
    case SBN_SIGN_HOLD_RIGHT: racetrack(&p, r, 1.0f); break;
    case SBN_SIGN_HOLD_LEFT: racetrack(&p, r, -1.0f); break;
    case SBN_SIGN_ARROW: /* the way a line goes */
        v[0] = at(&p, -r * 0.55f, -r * 0.8f);
        v[1] = at(&p, r * 0.55f, 0.0f);
        v[2] = at(&p, -r * 0.55f, r * 0.8f);
        nk_draw_list_stroke_poly_line(l, v, 3, s->line, NK_STROKE_OPEN, s->width, NK_ANTI_ALIASING_ON);
        break;
    case SBN_SIGN_DOT:
        disc(&p, r * 0.5f + s->width, s->fill);
        disc(&p, r * 0.5f, s->line);
        break;
    case SBN_SIGN_END: /* where a way ends */
        disc(&p, r + 2.0f, s->fill);
        disc(&p, r, s->line);
        break;
    default: break;
    }
}

static void put(void *list, short x, short y, unsigned short w, unsigned short h, nk_handle of)
{
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    sgn_draw(list, of.ptr);
}

void sgn_put(struct nk_command_buffer *cv, sgn *s)
{
    float r = 3.2f * s->r;
    nk_push_custom(cv, nk_rect(s->x - r, s->y - r, 2.0f * r, 2.0f * r), put, nk_handle_ptr(s));
}

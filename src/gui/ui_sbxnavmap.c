/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Navigation on the Control tab's map: fixes, navaids, airways and
 * procedures as far as the user switched them on, the flight plan of the
 * aircraft selected, what a command would make of it, and fixes for commands
 * by clicking. See ui_sbxnav.h.
 *
 * What is drawn of a flight is what will be flown: the server's line for the
 * plan it has, and that of a simulation of the window's own (sbxtry.h) for a
 * command that was not given yet. Where the plan has a gap, so has the line.
 */
#include "gui/ui_sbxnav.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gui/model.h"
#include "gui/sbxact.h"
#include "sweatbox/cmd.h"
#include "sweatbox/fmstype.h"

#define NM SBV_FT_PER_NM
#define REACH 14.0f        /* units: so near a fix the mouse is on it */
#define MENU_W 256.0f
#define LAYERS_W 172.0f
#define LAYERS_H 172.0f
#define LAYERS_LOW 108.0f /* two and two side by side */
#define LAYERS_ROW 32.0f  /* above them the one that needs no navigation data */
#define OFFER_W 264.0f /* what is said where the switches would be, while the session has no data */
#define TRY_S 1.0          /* what a command would do is worked out again after this: the aircraft flies on */
#define OFF_LINE (3.0 * NM) /* a fix this far from the line is not on it, but where a sharp turn cuts the corner (sbn_ends) */
#define KEY(kind, id) ((1ull << 47) | (1ull << 46) | (uint64_t)(kind) << 40 | (uint64_t)(id))
enum { K_POINT = 1, K_AIRWAY, K_PROC, K_LEG, K_NEXT, K_TOP };

static const struct nk_color C_MAP = {15, 18, 23, 255};
static const struct nk_color C_FIX = {112, 126, 150, 255};
static const struct nk_color C_NAVAID = {104, 146, 182, 255};
static const struct nk_color C_AIRWAY = {92, 110, 142, 255};
static const struct nk_color C_FINAL = {150, 164, 190, 255};
static const struct nk_color C_HALO = {12, 15, 20, 215};

/* How a flight is drawn. */
enum { SHOW_PLAN = 0,      /* what it flies */
       SHOW_OFF,           /* its plan, but it does not follow it now */
       SHOW_OLD,           /* the same, and something else is shown in its place */
       SHOW_NEW };         /* what would become of it */
enum { LINE_NOW = 0, LINE_NEXT, LINE_EXPECTED, LINE_MISSED, LINE_NONE };

struct nk_color ctl_nav_mix(struct nk_color c, struct nk_color behind, float k)
{
    c.r = (nk_byte)((float)behind.r + k * (float)(c.r - behind.r));
    c.g = (nk_byte)((float)behind.g + k * (float)(c.g - behind.g));
    c.b = (nk_byte)((float)behind.b + k * (float)(c.b - behind.b));
    c.a = 255;
    return c;
}

static struct nk_color mix(struct nk_color c, float k) { return ctl_nav_mix(c, C_MAP, k); }

static struct nk_color faint(struct nk_color c, int a)
{
    c.a = (nk_byte)a;
    return c;
}

/* West positive, of the airport of the aircraft selected. */
static double magvar(const ctl *t)
{
    const char *icao = ctl_airport_of(t, ctl_sel(t));
    const sbx_apt *d = sbc_apt(t->c, icao);
    const sbxc_airport *p = d == NULL ? sbxc_airport_of(sbw_box(t->w), icao) : NULL;
    return d != NULL ? d->magvar : p != NULL ? -0.1 * p->r.var10 : 0.0;
}

/* ---- lines ------------------------------------------------------------------------------ */

static sbx_pt pt_of(const v2_sbx_point *p)
{
    sbx_pt q;
    q.lat = p->lat_e7 * 1e-7;
    q.lon = p->lon_e7 * 1e-7;
    return q;
}

static double across_nm(const ctl *t)
{
    const sbv_view *v = sbc_view(t->c);
    return v->ppf > 0.0 ? (double)v->w / v->ppf / NM : 0.0;
}

/* What is left of a line for something that flies along it: where the line first comes near enough, else where it is nearest. */
static double left_of(const sbv_xy *p, size_t n, sbv_xy at)
{
    size_t i;
    double least = 1e18, best = 0.0, d, k;
    for (i = 0; i + 1u < n; i++) {
        d = sbv_dist(at, p[i], p[i + 1u], &k);
        if (d < least) {
            least = d;
            best = (double)i + k;
        } else if (least < 0.5 * NM && d > least + 0.3 * NM)
            break; /* it was past it here; a hold comes by again */
    }
    return best;
}

static uint64_t mixed(uint64_t h, const void *p, size_t n)
{
    const unsigned char *b = p;
    while (n-- > 0)
        h = (h ^ *b++) * 1099511628211ull;
    return h;
}

/* The line on the map's plane, and the legs along it. missed: it flies the missed approach; -1: the server did not say. */
static void lay(ctl *t, nav_course *c, const sbx_pt *pts, size_t npt, const v2_sbx_fms *f, int missed)
{
    const uint32_t plane = sbc_plane(t->c);
    uint64_t of = mixed(14695981039346656037ull ^ t->apt_gen, pts, npt * sizeof *pts);
    sbv_xy fix[V2_SBX_FMS_LEGS];
    double end[V2_SBX_FMS_LEGS];
    unsigned char leg[V2_SBX_FMS_LEGS];
    size_t i, k = 0;
    int open = 0;
    of = mixed(of, &f->fms, sizeof f->fms);
    of = mixed(of, &missed, sizeof missed);
    of = mixed(of, &plane, sizeof plane);
    of = mixed(of, f->leg, f->nleg * sizeof f->leg[0]);
    if (of == c->of && c->n == npt)
        return;
    c->of = of;
    c->n = npt > V2_SBX_FMS_POINTS ? V2_SBX_FMS_POINTS : npt;
    for (i = 0; i < c->n; i++)
        c->p[i] = sbc_xy(t->c, pts[i]);
    for (i = 0; i < f->nleg; i++)
        c->fix[i] = sbc_xy(t->c, pt_of(&f->leg[i].pos));
    c->around = missed >= 0 ? missed : sbn_goes_around(f, c->p, c->n, c->fix);
    c->over = sbn_over(f);
    for (i = 0; i < f->nleg; i++) {
        c->end[i] = -1.0;
        /* the missed approach begins where the line ends, unless it is flown now; and the line ends where nothing leads on */
        if (!(f->leg[i].flags & V2_SBX_L_DONE) && (f->leg[i].sec != 4 || c->around) && !open && i < c->over) {
            fix[k] = c->fix[i];
            leg[k++] = (unsigned char)i;
            open = sbn_vectors(&f->leg[i]);
        }
    }
    sbn_ends(c->p, c->n, fix, k, OFF_LINE, end);
    for (i = 0; i < k; i++) {
        double to = (double)c->n - 1.0;
        size_t j;
        for (j = i + 1u; j < k; j++)
            if (end[j] >= 0.0) {
                to = end[j];
                break;
            }
        c->end[leg[i]] = end[i] >= 0.0 && (f->leg[leg[i]].flags & V2_SBX_L_HOLD) ? sbn_round(c->p, c->n, end[i], to, fix[i], 0.4 * NM) : end[i];
    }
}

/* A piece of it in one of the looks. */
static void piece(ctl *t, const sbv_xy *p, size_t n, int look, int kind)
{
    static const struct {
        float width, tone, dash, gap;
    } LINE[] = {{3.0f, 1.0f, 0.0f, 0.0f}, {2.0f, NAV_NEXT, 0.0f, 0.0f}, {1.6f, NAV_EXPECTED, 11.0f, 7.0f}, {1.2f, NAV_MISSED, 4.0f, 4.0f}};
    const sbv_view *v = sbc_view(t->c);
    struct nk_color base = look == SHOW_NEW ? NAV_LOOKED : NAV_GIVEN;
    size_t i;
    double all = 0.0, half;
    if (n < 2u || kind == LINE_NONE)
        return;
    if (look == SHOW_OLD) {
        sbc_dashed(t->c, SBC_UNDER, p, n, 1.4f, 0.0f, 0.0f, mix(base, NAV_OLD));
        sbc_beside(t->c, p, n, 1.0f, 0);
        return;
    }
    if (look == SHOW_OFF && kind < LINE_EXPECTED)
        kind = LINE_EXPECTED;
    sbc_dashed(t->c, SBC_UNDER, p, n, LINE[kind].width, LINE[kind].dash, LINE[kind].gap, mix(base, LINE[kind].tone));
    sbc_beside(t->c, p, n, LINE[kind].width / 2.0f + 1.0f, 1);
    /* which way: on what is long enough to have room for it */
    for (i = 1; i < n; i++)
        all += hypot(p[i].x - p[i - 1u].x, p[i].y - p[i - 1u].y);
    if (all * v->ppf < 130.0 || kind == LINE_MISSED)
        return;
    half = all / 2.0;
    for (i = 1; i < n; i++) {
        double d = hypot(p[i].x - p[i - 1u].x, p[i].y - p[i - 1u].y);
        if (half <= d && d > 0.0) {
            sbv_xy at;
            at.x = p[i - 1u].x + (p[i].x - p[i - 1u].x) * half / d;
            at.y = p[i - 1u].y + (p[i].y - p[i - 1u].y) * half / d;
            sbc_sign(t->c, SBC_OVER, at, SBN_SIGN_ARROW, kind == LINE_NOW ? 5.0f : 4.0f, atan2(p[i].x - p[i - 1u].x, p[i].y - p[i - 1u].y) * 180.0 / 3.14159265358979,
                     kind == LINE_NOW ? 2.0f : 1.6f, mix(base, LINE[kind].tone + 0.12f > 1.0f ? 1.0f : LINE[kind].tone + 0.12f), faint(C_MAP, 0));
            return;
        }
        half -= d;
    }
}

static int kind_of_line(const nav_course *c, const v2_sbx_fms *f, size_t i, int cleared)
{
    const v2_sbx_leg *l = &f->leg[i];
    int flown = c->lands && !(l->flags & V2_SBX_L_DONE) && (i == 0 || (l[-1].flags & V2_SBX_L_DONE));
    return (l->flags & V2_SBX_L_ACTIVE) || flown ? LINE_NOW : l->sec == 4 ? (c->around ? LINE_NEXT : LINE_MISSED) : l->sec == 3 && !cleared && !c->around ? LINE_EXPECTED : LINE_NEXT;
}

/* The flight. from: where on the line the aircraft is, at that place. kept: where it goes as before (SHOW_NEW, drawn as
 * that; SHOW_OLD, drawn already); same: and from this leg on, where the line does not lead. missed: also the missed approach. */
static void draw_flight(ctl *t, const nav_course *c, const v2_sbx_fms *f, int look, double from, const sbv_xy *at, const sbn_span *kept, size_t nkept, size_t same, int cleared, int missed)
{
    static sbv_xy p[V2_SBX_FMS_POINTS + 3u]; /* one window draws at a time */
    const size_t cap = sizeof p / sizeof p[0];
    size_t i, k, n = c->over, last = n;
    double was = from;
    sbv_xy here = c->n > 0 ? c->p[c->n - 1u] : c->fix[0];
    int gap = 0, begun = c->n >= 2u;
    for (i = 0; i < n; i++)
        last = c->end[i] >= 0.0 ? i : last;
    for (i = 0; i < n; i++) {
        const v2_sbx_leg *l = &f->leg[i];
        int kind = kind_of_line(c, f, i, cleared);
        if ((l->flags & V2_SBX_L_DONE) || (l->sec == 4 && !missed && kind != LINE_NOW))
            continue;
        if (c->end[i] >= 0.0 && l->name[0] == '(' && sbn_vectors(l) && kind != LINE_NOW) { /* on a heading, how far nobody knows: an arrow */
            double to = sbn_ahead(c->p, c->n, was, 7.0 * NM);
            struct nk_color col = mix(look == SHOW_NEW ? NAV_LOOKED : NAV_GIVEN, look == SHOW_OLD ? NAV_OLD : NAV_NEXT);
            sbv_xy tip = sbn_on(c->p, c->n, to), tail = sbn_on(c->p, c->n, to - 0.01);
            k = sbn_cut(c->p, c->n, was, to, p, cap);
            sbc_dashed(t->c, SBC_UNDER, p, k, 1.4f, 0.0f, 0.0f, col);
            sbc_beside(t->c, p, k, 2.0f, look != SHOW_OLD);
            if (look != SHOW_OLD)
                sbc_sign(t->c, SBC_OVER, tip, SBN_SIGN_ARROW, 4.5f, atan2(tip.x - tail.x, tip.y - tail.y) * 180.0 / 3.14159265358979, 1.4f, col, faint(C_MAP, 0));
        } else if (c->end[i] >= 0.0) {
            double to = i == last ? (double)c->n - 1.0 : c->end[i], x = was;
            size_t j;
            if (look == SHOW_OFF && !begun) { /* it does not fly there now */
                was = c->end[i];
                here = c->fix[i];
                begun = 1;
                gap = sbn_vectors(l);
                continue;
            }
            for (j = 0; j <= nkept; j++) { /* what is new up to the next stretch that stays, and that */
                double a = j < nkept ? kept[j].from : to, b = j < nkept ? kept[j].to : to;
                a = a < x ? x : a > to ? to : a;
                b = b > to ? to : b;
                if (j < nkept && b <= a)
                    continue;
                k = sbn_cut(c->p, c->n, x, a, p, cap);
                if (k > 0 && at != NULL && x <= from)
                    p[0] = *at;
                piece(t, p, k, look, kind);
                k = look == SHOW_OLD ? 0 : sbn_cut(c->p, c->n, a, b, p, cap);
                if (k > 0 && at != NULL && a <= from)
                    p[0] = *at;
                piece(t, p, k, SHOW_PLAN, kind == LINE_NOW ? LINE_NEXT : kind);
                x = b;
            }
            was = to > was ? to : was;
            here = sbn_on(c->p, c->n, was);
        } else if (begun && gap && l->sec != 4) { /* the controller has to bring it there */
            p[0] = here;
            p[1] = c->fix[i];
            if (look != SHOW_OLD || i <= same) /* else the new plan has it too, and draws it */
                sbc_dashed(t->c, SBC_UNDER, p, 2, look == SHOW_OLD ? 1.2f : 2.0f, 2.0f, 6.0f, mix(NAV_VECTORS, look == SHOW_OLD ? 0.25f : 0.75f));
            sbc_beside(t->c, p, 2, 2.0f, look != SHOW_OLD);
            here = c->fix[i];
        } else if (begun) {
            sbx_pt way[80];
            size_t m = sbn_leg_path(t->nav->set, f->arr, f->app, sbc_pt(t->c, here), l, way, sizeof way / sizeof way[0]);
            p[0] = here;
            for (k = 0; k < m; k++)
                p[k + 1u] = sbc_xy(t->c, way[k]);
            piece(t, p, m + 1u, look == SHOW_NEW && i > same ? SHOW_PLAN : look, look == SHOW_OLD && i > same ? LINE_NONE : kind);
            here = c->fix[i];
        } else
            here = c->fix[i];
        begun = 1;
        gap = sbn_vectors(l);
    }
}

/* ---- names ------------------------------------------------------------------------------- */

/* This fix is on the map now. */
static void said(ctl *t, const char *name, sbv_xy at)
{
    ctl_nav *n = t->nav;
    if (n->nsaid < sizeof n->said / sizeof n->said[0]) {
        gw_copy(n->said[n->nsaid].name, sizeof n->said[0].name, name);
        n->said[n->nsaid++].at = at;
    }
}

static int is_said(const ctl_nav *n, const char *name, sbv_xy at)
{
    size_t j;
    for (j = 0; j < n->nsaid; j++)
        if (strcmp(n->said[j].name, name) == 0 && hypot(n->said[j].at.x - at.x, n->said[j].at.y - at.y) < 0.3 * NM)
            return 1;
    return 0;
}

/* The side of a fix where its name is out of the way: the outer side of the turn there, or beside a line that goes on straight. */
static void outside(const ctl *t, const sbv_xy *before, sbv_xy at, const sbv_xy *after, float *x, float *y)
{
    double ux = 0.0, uy = 0.0, vx = 0.0, vy = 0.0, d;
    (void)t;
    if (before != NULL && (d = hypot(at.x - before->x, at.y - before->y)) > 0.0)
        ux = (at.x - before->x) / d, uy = -(at.y - before->y) / d; /* down in the window */
    if (after != NULL && (d = hypot(after->x - at.x, after->y - at.y)) > 0.0)
        vx = (after->x - at.x) / d, vy = -(after->y - at.y) / d;
    *x = (float)(ux - vx);
    *y = (float)(uy - vy);
    if (hypotf(*x, *y) < 0.3f) { /* above it, or at its right */
        d = 0.8 * -uy + 1.0 * -ux > 0.0 ? 1.0 : -1.0;
        *x = (float)(-uy * d);
        *y = (float)(ux * d);
    }
}

/* A name with its limits as a label without a box. */
static void name_tag(ctl *t, const char *name, const sbn_chart *k, sbv_xy at, uint64_t key, int prio, int must, float r, struct nk_color col, struct nk_color limit,
                     float to_x, float to_y)
{
    sbc_tag_def d;
    int i, line = 1;
    memset(&d, 0, sizeof d);
    d.at = at;
    d.key = key;
    d.prio = prio;
    d.must = must;
    d.gap = r + 5.0f;
    d.line[0] = name;
    d.col[0] = col;
    d.halo = C_HALO;
    d.to_x = to_x;
    d.to_y = to_y;
    d.less = 1;
    for (i = 0; k != NULL && i < k->n; i++, line++) {
        d.line[line] = k->alt[i];
        d.col[line] = limit;
        d.bar[line] = k->bar[i];
    }
    if (k != NULL && k->spd[0] != '\0') {
        if (k->n == 0)
            d.line[line++] = "";
        d.tail[line - 1] = k->spd;
        d.tail_col[line - 1] = mix(limit, 0.72f);
    }
    sbc_tag(t->c, &d);
}

/* The fixes of a flight: symbols, names, and limits where they matter now. */
static void draw_fixes(ctl *t, const nav_course *c, const v2_sbx_fms *f, int look, const sbn_span *spans, size_t nspan, size_t same, int cleared, int missed)
{
    ctl_nav *n = t->nav;
    const sbv_view *v = sbc_view(t->c);
    size_t i, j, order = 0;
    double apart = 0.0;
    int pairs = 0, calm, drawn = 0, far_out = v->ppf * NM < 4.5;
    sbv_xy sign_at[V2_SBX_FMS_LEGS];
    const ctl_pose *pose = ctl_pose_of(t, t->sel);
    sbv_xy here;
    const sbv_xy *before = NULL;
    if (pose != NULL && look != SHOW_OLD) {
        here = sbc_xy(t->c, pose->at);
        before = &here;
    }
    if (n->trans_fms != f->fms || n->trans_ft == 0) {
        n->trans_fms = f->fms;
        n->trans_ft = sbn_trans_ft(n->set, f->arr[0] != '\0' ? f->arr : ctl_airport_of(t, ctl_sel(t)));
    }
    for (i = 1; i < c->over; i++)
        if (!(f->leg[i - 1u].flags & V2_SBX_L_DONE) && f->leg[i].sec != 4 && sbn_named(&f->leg[i])) {
            double d = hypot(c->fix[i].x - c->fix[i - 1u].x, c->fix[i].y - c->fix[i - 1u].y) * v->ppf;
            if (d > 1.0) {
                apart += d < 400.0 ? d : 400.0;
                pairs++;
            }
        }
    calm = pairs > 0 && apart / pairs > 130.0; /* so far apart that there is room for all of it */
    for (i = 0; i < c->over; i++) {
        const v2_sbx_leg *l = &f->leg[i], *z = i + 1u < c->over ? l + 1 : NULL;
        int active = (l->flags & V2_SBX_L_ACTIVE) != 0, kept = look == SHOW_NEW && (c->end[i] >= 0.0 ? sbn_in(spans, nspan, c->end[i]) : i >= same), sign, full, hot, kind, prio;
        unsigned flags = l->flags;
        struct nk_color base = look == SHOW_NEW && !kept ? NAV_LOOKED : NAV_GIVEN, col, limit;
        float r, to_x, to_y;
        sbn_chart k;
        if ((l->flags & V2_SBX_L_DONE) || l->name[0] == '\0')
            continue;
        kind = kind_of_line(c, f, i, cleared);
        if (l->sec == 4 && !missed && !active)
            continue;
        if (l->name[0] == '(' && !active) { /* no place of its own */
            continue;
        }
        if (!active && l->name[0] != '(' && is_said(n, l->name, c->fix[i]))
            continue; /* it comes there a second time */
        if (far_out && l->sec >= 3 && !active && n->hot != (int)i + 1)
            continue; /* all of an approach is one place from there */
        sbn_chart_of(l, n->trans_ft, &k);
        if (z != NULL && l->name[0] != '(' && strcmp(z->name, l->name) == 0) { /* the next one ends there too: once is enough */
            sbn_chart more;
            sbn_chart_of(z, n->trans_ft, &more);
            if (!active && (k.n == 0 || more.n > 0) && (k.spd[0] == '\0' || more.spd[0] != '\0') && !(z->flags & V2_SBX_L_MAP))
                continue;
            if (k.n == 0 && k.spd[0] == '\0')
                k = more;
            flags |= z->flags;
            i++;
        }
        hot = (look == SHOW_PLAN || look == SHOW_OFF) && (n->hot == (int)i + 1 || (n->on[0] != '\0' && strcmp(n->on, l->name) == 0));
        full = (order < 3u && !far_out) || active || calm || hot || (l->flags & V2_SBX_L_TOLD);
        prio = hot ? 99 : active ? 98 : kind == LINE_MISSED ? 40 : order < 3u ? 96 - (int)order : order < 30u ? 88 - (int)order : 58;
        order += l->sec != 4 || c->around;
        sign = sbn_leg_sign(n->set, l);
        r = active ? 6.0f : order <= 3u || sign == SBN_SIGN_FAF ? 5.0f : 4.0f;
        col = kind == LINE_MISSED ? mix(base, 0.5f) : kind == LINE_EXPECTED || look == SHOW_OFF ? mix(base, 0.72f) : active ? base : mix(base, 0.86f);
        for (j = 0; (int)j < drawn && hypot(sign_at[j].x - c->fix[i].x, sign_at[j].y - c->fix[i].y) * v->ppf > (sign == SBN_SIGN_RUNWAY ? 4.0 : 9.0); j++) {}
        if ((int)j == drawn || active || hot) {
            double dir = l->crs >= 0 ? sbc_dir(t->c, pt_of(&l->pos), l->crs - magvar(t)) : 0.0;
            double x, y;
            sbv_screen(v, c->fix[i], &x, &y);
            if (sign != SBN_SIGN_RUNWAY) { /* the runway itself is on the map */
                if (flags & V2_SBX_L_HOLD && c->end[i] < 0.0) /* else the line itself goes round it */
                    sbc_sign(t->c, SBC_OVER, c->fix[i], sbn_hold_sign(n->set, l), 8.0f, dir, 1.4f, col, faint(C_MAP, 0));
                sbc_sign(t->c, SBC_OVER, c->fix[i], sign, r, dir, active ? 1.6f : 1.3f, col, active ? col : C_MAP);
                sbc_avoid(t->c, nk_rect((float)x - r, (float)y - r, 2.0f * r, 2.0f * r));
            }
            sign_at[drawn++] = c->fix[i];
        }
        if (l->name[0] == '(' || (sign == SBN_SIGN_RUNWAY && across_nm(t) > 40.0)) {
            said(t, l->name, c->fix[i]);
            continue; /* an airport's own name is there then */
        }
        outside(t, before, c->fix[i], i + 1u < c->over && f->leg[i + 1u].sec != 4 ? &c->fix[i + 1u] : NULL, &to_x, &to_y);
        limit = l->flags & V2_SBX_L_TOLD ? NAV_TOLD : kind == LINE_MISSED || kind == LINE_EXPECTED ? mix(NAV_LIMIT, 0.8f) : NAV_LIMIT;
        name_tag(t, l->name, full ? &k : NULL, c->fix[i], KEY(look == SHOW_NEW && !kept ? K_NEXT : K_LEG, i), prio, 0, r, active ? mix(GW_TEXT, 1.0f) : col, limit, to_x, to_y);
        said(t, l->name, c->fix[i]);
        before = &c->fix[i];
    }
}

/* Where it has to leave its cruising altitude: a ring on its line, amber when it waits for that. from: where the aircraft is on it. */
static void draw_top(ctl *t, const nav_course *c, const v2_sbx_aircraft *a, const v2_sbx_fms *f, double from)
{
    ctl_nav *n = t->nav;
    const uint32_t plane = sbc_plane(t->c);
    const struct nk_color col = sca_wants_down(a) ? GW_WARN : NAV_GIVEN;
    double at = sbn_top(a, f, c->p, c->n, c->end, from), x, y;
    float to_x, to_y;
    sbv_xy p, before, after;
    if (at < 0.0) {
        n->top_fms = 0;
        return;
    }
    p = sbn_on(c->p, c->n, at);
    if (n->top_fms == f->fms && n->top_plane == plane && hypot(p.x - n->top_at.x, p.y - n->top_at.y) < 0.25 * NM)
        p = n->top_at;
    n->top_at = p;
    n->top_fms = f->fms;
    n->top_plane = plane;
    before = sbn_on(c->p, c->n, at - 0.01);
    after = sbn_on(c->p, c->n, at + 0.01);
    sbc_symbol(t->c, SBC_OVER, p, SBC_DOT, 5.0f, 0.0f, C_MAP);
    sbc_symbol(t->c, SBC_OVER, p, SBC_RING, 5.0f, 2.0f, col);
    sbv_screen(sbc_view(t->c), p, &x, &y);
    sbc_avoid(t->c, nk_rect((float)x - 6.0f, (float)y - 6.0f, 12.0f, 12.0f));
    outside(t, &before, p, &after, &to_x, &to_y);
    name_tag(t, T(gui_sweatbox_navigation_top_of_descent), NULL, p, KEY(K_TOP, 0), 97, 0, 5.0f, col, NAV_LIMIT, to_x, to_y);
}

/* ---- the layers ------------------------------------------------------------------------------ */

/* The layers' data was put on the plane that the map had then. With several airports the map's plane moves on, and going over all of the
 * data each time would take too long: it is asked with the map's view as it is on that plane, and what comes of it is put where it
 * belongs. 1: it is still the same one. */
static int as_laid(const ctl *t)
{
    const sbv_plane *p = sbn_plane(t->nav->map);
    sbx_pt ref;
    sbv_xy at;
    ref.lat = p->lat0;
    ref.lon = p->lon0;
    at = sbc_xy(t->c, ref);
    return hypot(at.x, at.y) < 0.01;
}

static sbv_view view_there(const ctl *t)
{
    const sbv_plane *p = sbn_plane(t->nav->map);
    sbv_view v = *sbc_view(t->c);
    const double w = (double)v.w * 1.01, h = (double)v.h * 1.01;
    double turned;
    sbv_xy mid;
    sbx_pt at;
    if (as_laid(t))
        return v;
    mid.x = v.cx;
    mid.y = v.cy;
    at = sbc_pt(t->c, mid);
    mid = sbv_to(p, at);
    turned = (sbv_heading(p, at, 0.0) - sbc_dir(t->c, at, 0.0)) * 3.14159265358979 / 180.0;
    v.cx = mid.x;
    v.cy = mid.y;
    v.w = (float)(w * fabs(cos(turned)) + h * fabs(sin(turned)));
    v.h = (float)(h * fabs(cos(turned)) + w * fabs(sin(turned)));
    return v;
}

static sbv_xy there(const ctl *t, uint32_t pt, float x, float y, int laid)
{
    const sbx_nav_pt *q = laid ? NULL : sbx_nav_point(t->nav->set, pt);
    sbv_xy at;
    at.x = (double)x;
    at.y = (double)y;
    return q != NULL ? sbc_xy(t->c, q->pos) : at;
}

/* The points of the layers, but for the places where a flight has a symbol already. */
static void points(ctl *t)
{
    ctl_nav *n = t->nav;
    const sbv_view *v = sbc_view(t->c);
    float tone = t->sel != 0 ? 0.55f : 0.8f; /* behind the flight of the aircraft selected */
    double room = (double)v->w * (double)v->h, each_fix, each_aid;
    size_t i, aids = 0;
    const int laid = n->npt == 0 || as_laid(t);
    for (i = 0; i < n->npt; i++)
        aids += n->pt[i]->kind != SBX_NV_FIX;
    each_fix = n->npt > 0 ? room / (double)n->npt : 0.0;
    each_aid = aids > 0 ? room / (double)aids : 0.0;
    for (i = 0; i < n->npt; i++) {
        const sbn_pt *p = n->pt[i];
        const sbx_nav_pt *q = sbx_nav_point(n->set, p->pt);
        int navaid = p->kind != SBX_NV_FIX;
        struct nk_color col = mix(navaid ? C_NAVAID : C_FIX, tone);
        sbc_tag_def d;
        double x, y;
        float r = navaid ? 5.0f : 3.4f;
        memset(&d, 0, sizeof d);
        d.at = there(t, p->pt, p->x, p->y, laid);
        if (q == NULL || is_said(n, q->id, d.at))
            continue;
        sbc_sign(t->c, SBC_LINES, d.at, sbn_sign_of(q), r, 0.0, navaid ? 1.2f : 1.0f, col, C_MAP);
        sbv_screen(v, d.at, &x, &y);
        if ((navaid ? each_aid : each_fix) < 8000.0)
            continue; /* names only when there is room for them: the mouse has them at any time */
        sbc_avoid(t->c, nk_rect((float)x - r, (float)y - r, 2.0f * r, 2.0f * r));
        d.key = KEY(K_POINT, p->pt);
        d.prio = navaid ? 9 : 7 - p->rank;
        d.gap = r + 5.0f;
        d.line[0] = q->id;
        d.col[0] = mix(navaid ? C_NAVAID : C_FIX, tone + 0.1f);
        d.halo = C_HALO;
        d.lines = SBV_LINES_AVOID;
        d.below = 1;
        d.small = 1;
        sbc_tag(t->c, &d);
    }
}

static void airways(ctl *t)
{
    ctl_nav *n = t->nav;
    const sbn_seg *const *g;
    const sbv_view *v = sbc_view(t->c), at = view_there(t);
    const int laid = as_laid(t);
    struct nk_color col = mix(C_AIRWAY, (t->sel != 0 ? 0.3f : 0.45f) * (v->ppf * NM < 3.0 ? 0.75f : 1.0f));
    struct { uint32_t awy; double x, y; } named[64]; /* where an airway has its name already */
    size_t i, j, k, nnamed = 0;
    if (across_nm(t) < 12.0)
        return; /* at the airport they are only in the way */
    k = sbn_airways(n->map, &at, &g);
    for (i = 0; i < k; i++) {
        sbv_xy p[2];
        double x, y;
        p[0] = there(t, g[i]->a, g[i]->x0, g[i]->y0, laid);
        p[1] = there(t, g[i]->b, g[i]->x1, g[i]->y1, laid);
        sbc_line(t->c, SBC_GROUND, p, 2, 1.0f, 0.0f, col);
        sbc_beside(t->c, p, 2, 1.0f, 0);
        if (hypot(p[1].x - p[0].x, p[1].y - p[0].y) * v->ppf < 110.0 || nnamed == sizeof named / sizeof named[0])
            continue;
        sbv_screen(v, sbn_on(p, 2, 0.5), &x, &y);
        if (x < (double)v->x || y < (double)v->y || x > (double)(v->x + v->w) || y > (double)(v->y + v->h))
            continue;
        for (j = 0; j < nnamed && (named[j].awy != g[i]->awy || hypot(named[j].x - x, named[j].y - y) > 420.0); j++) {}
        if (j == nnamed) {
            char z[48];
            sbc_tag_def d;
            memset(&d, 0, sizeof d);
            named[nnamed].awy = g[i]->awy;
            named[nnamed].x = x;
            named[nnamed++].y = y;
            sbn_seg_name(n->map, g[i], z, sizeof z);
            d.at = sbn_on(p, 2, 0.5);
            d.key = KEY(K_AIRWAY, (uint32_t)(g[i]->a * 40503u) ^ g[i]->b);
            d.prio = 2;
            d.line[0] = z;
            d.col[0] = mix(C_AIRWAY, t->sel != 0 ? 0.62f : 0.8f);
            d.halo = faint(C_MAP, 255);
            d.small = 1;
            d.gap = 0.0f;
            d.on_it = 1;
            sbc_tag(t->c, &d);
        }
    }
}

/* ---- procedures --------------------------------------------------------------------------- */

/* The layer, of the airport that the map is at: the straight ways in to the runways, and, when no aircraft has the map, faintly where departures and arrivals go. */
static void procedures(ctl *t)
{
    static uint64_t have[2048]; /* pieces that many procedures share are drawn once */
    ctl_nav *n = t->nav;
    const sbx_nav_route *r;
    sbn_final f[40];
    const char *icao = t->ground.at;
    size_t i, j, k = sbx_nav_routes(n->set, icao, &r);
    if (across_nm(t) < 6.0)
        return;
    memset(have, 0, sizeof have);
    for (i = 0; i < k && t->sel == 0; i++) {
        sbx_pt q[200];
        size_t m = r[i].kind != SBX_NP_APPROACH ? sbn_trace(n->set, &r[i], 0, q, sizeof q / sizeof q[0]) : 0;
        for (j = 0; j + 1u < m; j++) {
            uint64_t key = mixed(mixed(14695981039346656037ull, &q[j], sizeof q[j]), &q[j + 1u], sizeof q[j]) | 1u;
            size_t at = (size_t)(key >> 20) % (sizeof have / sizeof have[0]), tries;
            sbv_xy p[2];
            for (tries = 0; tries < 32u && have[at] != 0 && have[at] != key; tries++)
                at = (at + 1u) % (sizeof have / sizeof have[0]);
            if (have[at] == key)
                continue;
            have[at] = have[at] == 0 ? key : have[at];
            p[0] = sbc_xy(t->c, q[j]);
            p[1] = sbc_xy(t->c, q[j + 1u]);
            sbc_line(t->c, SBC_GROUND, p, 2, 1.0f, 0.0f, mix(C_FINAL, 0.24f));
        }
    }
    k = sbn_finals(n->set, icao, 12.0, f, sizeof f / sizeof f[0]);
    for (i = 0; i < k; i++) {
        sbv_xy p[2];
        sbc_tag_def d;
        double x, y, tx, ty;
        p[0] = sbc_xy(t->c, f[i].from);
        p[1] = sbc_xy(t->c, f[i].to);
        sbc_dashed(t->c, SBC_LINES, p, 2, 1.2f, 9.0f, 5.0f, mix(C_FINAL, t->sel != 0 ? 0.42f : 0.65f));
        sbc_beside(t->c, p, 2, 1.0f, 0);
        sbv_screen(sbc_view(t->c), p[0], &x, &y);
        sbv_screen(sbc_view(t->c), p[1], &tx, &ty);
        memset(&d, 0, sizeof d);
        d.at = p[1];
        d.key = KEY(K_PROC, i);
        d.prio = 12;
        d.gap = 3.0f;
        d.line[0] = f[i].rwy;
        d.col[0] = mix(C_FINAL, t->sel != 0 ? 0.65f : 0.9f);
        d.halo = C_HALO;
        d.small = 1;
        d.to_x = (float)(tx - x); /* at its far end */
        d.to_y = (float)(ty - y);
        sbc_tag(t->c, &d);
    }
}

/* One procedure whose row the mouse is on, when there is no aircraft that could fly it now: as it is published. */
static void published(ctl *t, int pick, const char *id)
{
    static v2_sbx_fms f; /* each of its parts as if it were a plan */
    static nav_course c;
    ctl_nav *n = t->nav;
    const sbx_nav_route *r;
    int kind = pick == PICK_SID ? SBX_NP_SID : pick == PICK_STAR ? SBX_NP_STAR : SBX_NP_APPROACH, part;
    size_t i, j, k = sbx_nav_routes(n->set, n->pick_apt, &r);
    for (i = 0; i < k; i++) {
        if (r[i].kind != kind || strcmp(r[i].id, id) != 0)
            continue;
        for (part = 0; part < (r[i].part == SBX_NR_FINAL ? 2 : 1); part++) {
            sbx_pt q[200];
            size_t m = sbn_trace(n->set, &r[i], part, q, sizeof q / sizeof q[0]);
            memset(&f, 0, sizeof f);
            f.fms = (uint32_t)(i * 2u + (size_t)part + 1u);
            gw_copy(f.arr, sizeof f.arr, n->pick_apt);
            for (j = 0; j < r[i].nleg && f.nleg < V2_SBX_FMS_LEGS; j++) {
                const sbx_nav_leg *g = &r[i].leg[j];
                const sbx_nav_pt *p = sbx_nav_point(n->set, g->fix);
                v2_sbx_leg *l = &f.leg[f.nleg];
                sbv_xy at;
                if (g->flags & SBX_NL_MISSED && part == 0)
                    break;
                if (p == NULL || (part == 1 && f.nleg == 0 && !(g->flags & SBX_NL_MISSED) && j + 1u < r[i].nleg && !(r[i].leg[j + 1u].flags & SBX_NL_MISSED)))
                    continue;
                at = sbc_xy(t->c, p->pos);
                if (is_said(n, p->id, at))
                    continue;
                gw_copy(l->name, sizeof l->name, p->id);
                l->sec = (uint8_t)(part ? 0 : 1);
                l->pos.lat_e7 = (int32_t)(p->pos.lat * 1e7);
                l->pos.lon_e7 = (int32_t)(p->pos.lon * 1e7);
                l->alt = g->alt;
                l->alt1 = g->alt1;
                l->alt2 = g->alt2;
                l->spd = g->spd;
                l->kt = (uint32_t)g->kt;
                l->crs = -1;
                l->flags = (g->flags & SBX_NL_FAF ? V2_SBX_L_FAF : 0u) | (g->flags & SBX_NL_MAP ? V2_SBX_L_MAP : 0u) | (g->flags & SBX_NL_OVERFLY ? V2_SBX_L_OVERFLY : 0u);
                f.nleg++;
            }
            lay(t, &c, q, m, &f, 0);
            piece(t, c.p, c.n, SHOW_NEW, part ? LINE_MISSED : r[i].part == SBX_NR_TRANSITION ? LINE_NEXT : LINE_NOW);
            draw_fixes(t, &c, &f, SHOW_NEW, NULL, 0, V2_SBX_FMS_LEGS, 1, 1);
        }
    }
}

/* ---- what a command would do ------------------------------------------------------------------ */

/* From which leg on is the new plan the old one? What is behind the first of them is the same way. */
static size_t same_from(const v2_sbx_fms *new_one, const v2_sbx_fms *old)
{
    size_t i = new_one->nleg, j = old != NULL ? old->nleg : 0;
    while (i > 0 && j > 0 && new_one->leg[i - 1u].sec == old->leg[j - 1u].sec && strcmp(new_one->leg[i - 1u].name, old->leg[j - 1u].name) == 0 &&
           !(old->leg[j - 1u].flags & V2_SBX_L_DONE) && gm_dist_nm(new_one->leg[i - 1u].pos.lat_e7 * 1e-7, new_one->leg[i - 1u].pos.lon_e7 * 1e-7, old->leg[j - 1u].pos.lat_e7 * 1e-7,
                      old->leg[j - 1u].pos.lon_e7 * 1e-7) < 0.05) {
        i--;
        j--;
    }
    return i;
}

#define SAME_WAY (0.04 * NM) /* both are worked out alike, so what is the same is nearly equal */

/* What of the two lines is the same way. */
static void compare(ctl_nav *n, const v2_sbx_aircraft *a)
{
    size_t i, k;
    n->try_of = n->now.of;
    n->try_nkept = n->try_nstays = 0;
    if (a->on_ground)
        return;
    n->try_nkept = sbn_same(n->next.p, n->next.n, n->now.p, n->now.n, SAME_WAY, n->try_kept, NAV_SPANS);
    n->try_nstays = sbn_same(n->now.p, n->now.n, n->next.p, n->next.n, SAME_WAY, n->try_stays, NAV_SPANS);
    for (k = 0; k < n->try_nkept; k++) /* two that meet at a fix are close already before it */
        for (i = 0; i < n->try_plan.nleg; i++)
            if (n->try_kept[k].from > 0.0 && n->next.end[i] > n->try_kept[k].from && n->next.end[i] < n->try_kept[k].to &&
                sbn_ahead(n->next.p, n->next.n, n->try_kept[k].from, 2.0 * NM) >= n->next.end[i]) {
                n->try_kept[k].from = n->next.end[i];
                break;
            }
    if (a->lnav != 0)
        return;
    for (i = 0; i < n->try_plan.nleg && n->next.end[i] < 0.0; i++) {} /* it does not follow its plan: at least the way back to it is new */
    for (k = 0; i < n->try_plan.nleg && k < n->try_nkept; k++) {
        n->try_kept[k].from = n->try_kept[k].from < n->next.end[i] ? n->next.end[i] : n->try_kept[k].from;
        n->try_kept[k].to = n->try_kept[k].to < n->next.end[i] ? n->next.end[i] : n->try_kept[k].to;
    }
    for (i = k = 0; k < n->try_nkept; k++) /* nothing is left of some */
        if (n->try_kept[k].to > n->try_kept[k].from)
            n->try_kept[i++] = n->try_kept[k];
    n->try_nkept = i;
}

/* sbt_try for the aircraft selected; worked out once for a line, and again when it has flown on. */
static int would(ctl *t, const char *line)
{
    ctl_nav *n = t->nav;
    const v2_sbx_aircraft *a = ctl_sel(t);
    double age = t->f->now - n->try_at;
    if (a == NULL || line[0] == '\0' || n->set == NULL || !sbxc_has_nav(t->s))
        return -1; /* without data in the session the server could not do it either */
    if (n->try_line[0] != '\0' && strcmp(line, n->try_line) == 0 && n->try_ac == a->session && age >= 0.0 && age < TRY_S)
        return n->try_is;
    gw_copy(n->try_line, sizeof n->try_line, line);
    n->try_ac = a->session;
    n->try_at = t->f->now;
    n->try_is = sbt_try(n->tries, a, sbxc_fms(sbw_box(t->w), a->session), line, &n->try_fms, n->try_why, sizeof n->try_why);
    if (n->try_is > 0) {
        sbt_plan(&n->try_fms, &n->try_plan);
        lay(t, &n->next, n->try_fms.pt, n->try_fms.npt, &n->try_plan, sbt_missed(n->tries));
        n->try_same = same_from(&n->try_plan, sbxc_fms(sbw_box(t->w), a->session));
        compare(n, a);
    }
    return n->try_is;
}

/* Draw what comes of it. to: the fix it is about, NULL none; when nothing can be worked out, at least the straight way there. */
static int preview(ctl *t, const char *line, const sbx_pt *to)
{
    ctl_nav *n = t->nav;
    const ctl_pose *q = ctl_pose_of(t, t->sel);
    int is = would(t, line);
    if (is > 0 && n->try_fms.nleg > 0) {
        const v2_sbx_aircraft *a = ctl_sel(t);
        int cleared = strncmp(line, "app ", 4) == 0 || strncmp(line, "capp", 4) == 0 || (a != NULL && a->app_cleared && strncmp(line, "expect ", 7) != 0);
        sbv_xy at = q != NULL ? sbc_xy(t->c, q->at) : n->next.p[0];
        double from = n->next.n >= 2u ? left_of(n->next.p, n->next.n, at) : 0.0;
        size_t i, k;
        lay(t, &n->next, n->try_fms.pt, n->try_fms.npt, &n->try_plan, sbt_missed(n->tries)); /* the map can have another plane since */
        if (a != NULL && a->on_ground)
            from = 0.0;
        if (a != NULL && n->try_of != n->now.of) /* it has flown on, or something else was said */
            compare(n, a);
        draw_flight(t, &n->next, &n->try_plan, SHOW_NEW, from, from > 0.0 ? &at : NULL, n->try_kept, n->try_nkept, n->try_same, cleared, n->preview_kind == PICK_APPROACH);
        draw_fixes(t, &n->next, &n->try_plan, SHOW_NEW, n->try_kept, n->try_nkept, n->try_same, cleared, n->preview_kind == PICK_APPROACH);
        for (k = 0; k < n->try_nkept; k++) {
            sbv_xy join = sbn_on(n->next.p, n->next.n, n->try_kept[k].from);
            for (i = 0; i < n->try_plan.nleg && (n->next.end[i] < 0.0 || hypot(n->next.fix[i].x - join.x, n->next.fix[i].y - join.y) * sbc_view(t->c)->ppf > 14.0); i++) {}
            if (n->try_kept[k].from > from + 0.01 && i == n->try_plan.nleg) { /* here it is on its plan again, not at a fix */
                if (hypot(join.x - at.x, join.y - at.y) * sbc_view(t->c)->ppf > 24.0) /* and not where the aircraft is */
                    sbc_sign(t->c, SBC_OVER, join, SBN_SIGN_END, 3.4f, 0.0, 1.0f, NAV_LOOKED, C_MAP);
            }
        }
        return 1;
    }
    if (is < 0 && to != NULL && q != NULL) {
        sbv_xy p[2];
        p[0] = sbc_xy(t->c, q->at);
        p[1] = sbc_xy(t->c, *to);
        sbc_dashed(t->c, SBC_UNDER, p, 2, 2.0f, 6.0f, 4.0f, NAV_LOOKED);
        sbc_beside(t->c, p, 2, 2.0f, 1);
    }
    return is;
}

/* Aircraft that the form for new ones would put on a route: what is behind them, what they will fly, and who they are. */
static void along(ctl *t)
{
    static sbv_xy p[SBX_ALONG_MAX + 1u];
    nav_along *a = &t->nav->along;
    const sbx_along *w = &a->adds.way;
    size_t i, k = 0;
    if (!a->shows || a->adds.n == 0)
        return;
    lay(t, &a->course, a->adds.fms.pt, a->adds.fms.npt, &a->plan, 0);
    for (i = 0; i < w->n && w->p[i].nm < w->at; i++)
        p[k++] = sbc_xy(t->c, w->p[i].pos);
    if (k > 0) {
        p[k++] = sbc_xy(t->c, a->adds.ac[0].pos);
        sbc_dashed(t->c, SBC_UNDER, p, k, 1.6f, 0.0f, 0.0f, mix(NAV_LOOKED, 0.4f));
        sbc_beside(t->c, p, k, 2.0f, 1);
    }
    draw_flight(t, &a->course, &a->plan, SHOW_NEW, 0.0, NULL, NULL, 0, V2_SBX_FMS_LEGS, 0, 0);
    draw_fixes(t, &a->course, &a->plan, SHOW_NEW, NULL, 0, V2_SBX_FMS_LEGS, 0, 0);
    for (i = 0; i < w->n; i++) { /* the fixes that it has passed: it could begin there as well */
        sbv_xy at = sbc_xy(t->c, w->p[i].pos);
        if (w->p[i].name[0] == '\0' || w->p[i].nm < w->least || is_said(t->nav, w->p[i].name, at))
            continue;
        sbc_sign(t->c, SBC_OVER, at, SBN_SIGN_WAYPOINT, 4.0f, 0.0, 1.2f, mix(NAV_LOOKED, 0.55f), C_MAP);
        name_tag(t, w->p[i].name, NULL, at, KEY(K_NEXT, V2_SBX_FMS_LEGS + i), 50, 0, 4.0f, mix(NAV_LOOKED, 0.6f), NAV_LIMIT, 0.0f, 0.0f);
        said(t, w->p[i].name, at);
    }
    for (i = a->adds.n; i-- > 0;) {
        const sbt_one *o = &a->adds.ac[i];
        char level[24];
        double x, y;
        gm_str s;
        sbc_tag_def d;
        sbv_xy at = sbc_xy(t->c, o->pos);
        sbc_aircraft(t->c, SBC_OVER, at, sbc_dir(t->c, o->pos, o->hdg), (char)(o->engine | 0x20), o->length_ft, 16.0f, NAV_LOOKED, C_MAP);
        sbv_screen(sbc_view(t->c), at, &x, &y);
        sbc_avoid(t->c, nk_rect((float)x - 8.0f, (float)y - 8.0f, 16.0f, 16.0f));
        gm_str_init(&s, level, sizeof level);
        gm_str_zpad(&s, (uint64_t)(o->alt_ft / 100.0 + 0.5), 3); /* as the labels of those who are there */
        gm_str_puts(&s, o->vs_fpm > 200.0 ? "\xe2\x86\x91" : o->vs_fpm < -200.0 ? "\xe2\x86\x93" : "");
        gm_str_putc(&s, ' ');
        gm_str_puts(&s, o->type);
        memset(&d, 0, sizeof d);
        d.key = KEY(K_NEXT, V2_SBX_FMS_LEGS + SBX_ALONG_MAX + i);
        d.at = at;
        d.gap = 14.0f;
        d.must = i == 0;
        d.prio = 97;
        d.leader = 1;
        d.far_out = 48.0f;
        d.back = nk_rgba(24, 40, 62, 236);
        d.edge = NAV_LOOKED;
        d.line[0] = o->callsign;
        d.col[0] = NAV_LOOKED;
        d.line[1] = level;
        d.col[1] = GW_DIM;
        sbc_tag(t->c, &d);
    }
}

#define SOON (10.0 * NM) /* so far from the runway a missed approach comes into view; a final approach fix can be 20 miles out */

/* The missed approach is worth a line when it could be flown soon (it is on final), is being flown, or somebody looks at it. */
static int shows_missed(const ctl *t, const v2_sbx_fms *f)
{
    const nav_course *c = &t->nav->now;
    const ctl_pose *pose = ctl_pose_of(t, t->sel);
    sbv_xy here;
    size_t i, k;
    if (c->around || (t->nav->hot > 0 && (size_t)t->nav->hot <= f->nleg && f->leg[t->nav->hot - 1].sec == 4))
        return 1;
    for (i = 0; i < f->nleg && (f->leg[i].flags & V2_SBX_L_DONE); i++) {}
    if (i == f->nleg || f->leg[i].sec != 3 || pose == NULL || sbn_off(ctl_sel(t), f, ctl_airport_of(t, ctl_sel(t))))
        return 0;
    for (k = i; k + 1u < f->nleg && f->leg[k + 1u].sec != 4; k++) {} /* the runway */
    here = sbc_xy(t->c, pose->at);
    return hypot(here.x - c->fix[k].x, here.y - c->fix[k].y) < SOON;
}

/* ---- fixes under the mouse ---------------------------------------------------------------------- */

/* A fix within reach: one of the aircraft's plan, or one that the map shows. */
static int fix_at(ctl *t, float x, float y, char name[12], sbx_pt *at)
{
    const v2_sbx_fms *f = t->sel != 0 ? sbxc_fms(sbw_box(t->w), t->sel) : NULL;
    const sbv_view *v = sbc_view(t->c);
    double least = (double)REACH;
    int got = 0;
    size_t i;
    for (i = 0; f != NULL && i < sbn_over(f); i++) {
        double sx, sy, d;
        if ((f->leg[i].flags & V2_SBX_L_DONE) || !sbn_named(&f->leg[i]))
            continue;
        sbv_screen(v, sbc_xy(t->c, pt_of(&f->leg[i].pos)), &sx, &sy);
        d = hypot(sx - (double)x, sy - (double)y);
        if (d < least) {
            least = d;
            gw_copy(name, 12, f->leg[i].name);
            *at = pt_of(&f->leg[i].pos);
            got = 1;
        }
    }
    if (!got && t->nav->map != NULL && t->nav->npt > 0) {
        const sbv_view as = view_there(t);
        const sbn_pt *p;
        const sbx_nav_pt *q;
        double sx = (double)x, sy = (double)y;
        if (!as_laid(t))
            sbv_screen(&as, sbv_to(sbn_plane(t->nav->map), sbc_pt(t->c, sbv_world(v, sx, sy))), &sx, &sy);
        p = sbn_at(t->nav->map, &as, sx, sy, (double)REACH);
        q = p != NULL ? sbx_nav_point(t->nav->set, p->pt) : NULL;
        if (q != NULL) {
            gw_copy(name, 12, q->id);
            *at = q->pos;
            got = 1;
        }
    }
    return got;
}

int ctl_nav_mode(const ctl *t)
{
    int w;
    if (ctl_sel(t) == NULL || !t->can || t->line[0] == '\0' || ctl_taxiing(t) || ctl_pushing(t) || ctl_exiting(t) || t->side == SIDE_ADD)
        return NAV_MODE_NONE;
    w = sbn_wants(&t->hint);
    return w == SBN_FIX ? NAV_MODE_FIX : w == SBN_ROUTE ? NAV_MODE_ROUTE : NAV_MODE_NONE;
}

static void with_name(const char *cmd, const char *fix, const char *behind, char *out, size_t cap)
{
    char low[12];
    gm_str s;
    sbn_low(fix, low, sizeof low);
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, cmd);
    gm_str_puts(&s, low);
    gm_str_puts(&s, behind);
}

/* The note beside the mouse while a fix is chosen: its name, or why not. */
static void note(ctl *t, const char *name, int is)
{
    char z[340];
    if (is == 0 && t->nav->try_why[0] != '\0') {
        ctl_beside(t, t->nav->try_why, GW_ERR);
        return;
    }
    gw_copy(z, sizeof z, name);
    ctl_beside(t, z, GW_TEXT);
}

static void open_menu(ctl *t, struct nk_rect map, const char *name, sbx_pt at, float x, float y)
{
    ctl_nav *n = t->nav;
    float h;
    n->menu = 1;
    gw_copy(n->menu_fix, sizeof n->menu_fix, name);
    n->menu_at = at;
    h = 40.0f + ctl_nav_actions(t, 0, 0, MENU_W - 2.0f * GW_EDGE, n->menu_fix, NULL, 0);
    x = x + 10.0f + MENU_W > map.x + map.w ? x - 10.0f - MENU_W : x + 10.0f;
    y = y + h > map.y + map.h - 6.0f ? map.y + map.h - 6.0f - h : y;
    n->menu_box = nk_rect(x < map.x + 6.0f ? map.x + 6.0f : x, y < map.y + 6.0f ? map.y + 6.0f : y, MENU_W, h);
}

/* ---- the map ----------------------------------------------------------------------------------------- */



/* Where it would come back to its plan, as far as the plan alone says it: the first point that is not flown. */
static int next_of(const v2_sbx_fms *f, sbx_pt *at)
{
    size_t i;
    for (i = 0; f != NULL && i < f->nleg; i++)
        if (!(f->leg[i].flags & V2_SBX_L_DONE) && sbn_named(&f->leg[i])) {
            *at = pt_of(&f->leg[i].pos);
            return 1;
        }
    return 0;
}

/* What the popover says when there is nothing to be shown. */
static const char *no_layers(const ctl *t)
{
    return t->nav->coming[0] != '\0' ? t->nav->coming : sbxc_has_nav(t->s) ? T(gui_sweatbox_navdata_private_other) : T(gui_sweatbox_navigation_no_data);
}

/* How high the switch for the airports is in a popover so wide, with what is said below it while there are none. */
static float airports_h(const ctl *t, float w)
{
    char z[240];
    const char *lack = ctl_dots_lack(t, z, sizeof z);
    return LAYERS_ROW + (t->nav->set == NULL ? 6.0f : 0.0f) /* below it is no switch, but words */ + (lack[0] != '\0' ? gw_lines(nk_window_get_canvas(t->f->ctx), t->f->f->small, lack, 0.0f, 0.0f, w - 2.0f * GW_EDGE, GW_DIM, 0) + 8.0f : 0.0f);
}

/* Below the button: the switches, side by side where the map is low; or what to do about it that there are none. */
static struct nk_rect popover(ctl *t, struct nk_rect map)
{
    const struct nk_rect b = ctl_layers_at(t, map), said = t->banner;
    const float right = b.x + b.w;
    float w = LAYERS_W, h = LAYERS_H, y = b.y + b.h + 6.0f, offer = ctl_nav_offer_h(t, OFFER_W - 2.0f * GW_EDGE), room;
    if (said.w > 0.0f && said.y > b.y && said.x + said.w > right - OFFER_W) /* what a click does now is said there */
        y = said.y + said.h + 6.0f;
    if (offer > 0.0f) {
        w = OFFER_W;
        h = offer + 10.0f + (t->nav->set != NULL ? LAYERS_LOW : 0.0f);
    } else if (t->nav->set == NULL)
        h = 10.0f + gw_lines(nk_window_get_canvas(t->f->ctx), t->f->f->small, no_layers(t), 0.0f, 0.0f, w - 2.0f * GW_EDGE, GW_DIM, 0) + 8.0f + 38.0f;
    room = map.y + map.h - 4.0f - y - airports_h(t, w);
    if (offer <= 0.0f && t->nav->set != NULL && h > room) {
        w = fminf(2.0f * w - 2.0f * GW_EDGE + 6.0f, map.w - 2.0f * GW_EDGE);
        h = LAYERS_LOW;
    }
    return nk_rect(right - w, y, w, h + airports_h(t, w));
}

const char *ctl_nav_banner(const ctl *t, const char **brief, const char **why)
{
    const v2_sbx_aircraft *a = ctl_sel(t);
    const v2_sbx_fms *f = a != NULL && a->fms != 0 ? sbxc_fms(sbw_box(t->w), a->session) : NULL;
    const char *what;
    sbx_pt at;
    *brief = T(gui_sweatbox_navigation_banner_short);
    *why = "";
    if (t->nav->set != NULL)
        return ctl_nav_mode(t) == NAV_MODE_FIX ? T(gui_sweatbox_navigation_banner_fix) : T(gui_sweatbox_navigation_banner_route);
    if (next_of(f, &at)) /* those the map has */
        return T(gui_sweatbox_navigation_banner_planned);
    if (t->nav->coming[0] != '\0')
        return *brief = t->nav->coming;
    what = sbxc_has_nav(t->s) ? T(gui_sweatbox_navigation_banner_type) : T(gui_sweatbox_navigation_banner_none);
    *why = sbxc_has_nav(t->s) ? T(gui_sweatbox_navigation_banner_type_why) : T(gui_sweatbox_navigation_banner_none_why);
    *brief = what;
    return what;
}

void ctl_nav_block(ctl *t, struct nk_rect map)
{
    if (t->nav->layers_open)
        sbc_block(t->c, popover(t, map));
    if (t->nav->menu)
        sbc_block(t->c, t->nav->menu_box);
}

/* Which way the line, of two points or more, leaves the aircraft: its label goes to the other side. */
static void leads(ctl *t, const nav_course *c, sbv_xy at)
{
    double from = left_of(c->p, c->n, at), far_ft = 70.0 / sbc_view(t->c)->ppf;
    size_t i = (size_t)from + 1u;
    sbv_xy to;
    while (i + 1u < c->n && hypot(c->p[i].x - at.x, c->p[i].y - at.y) < far_ft)
        i++;
    to = c->p[i < c->n ? i : c->n - 1u];
    if (hypot(to.x - at.x, to.y - at.y) > 0.0) {
        t->nav->lead_x = (float)(to.x - at.x);
        t->nav->lead_y = (float)-(to.y - at.y);
    }
}

int ctl_nav_map(ctl *t, struct nk_rect map, int how, uint64_t over)
{
    ctl_nav *n = t->nav;
    const v2_sbx_aircraft *a = ctl_sel(t);
    const v2_sbx_fms *f = a != NULL && a->fms != 0 ? sbxc_fms(sbw_box(t->w), a->session) : NULL;
    const v2_sbx_fms_line *l = f != NULL ? sbxc_fms_line(sbw_box(t->w), a->session) : NULL;
    sbc_mouse m = sbc_mouse_of(t->c);
    const int takes = how == NAV_MAP_TAKES;
    int mode = takes ? ctl_nav_mode(t) : NAV_MODE_NONE, on = 0, used = mode != NAV_MODE_NONE, told = 0, put = 0;
    unsigned layers = n->layers;
    char line[V2_SBX_LINE_MAX + 1];
    size_t i;
    n->hot = n->hot_next;
    n->hot_next = 0;
    if (f != NULL) {
        static sbx_pt p[V2_SBX_FMS_POINTS];
        size_t k = 0;
        if (l != NULL && l->fms == f->fms)
            for (k = 0; k < l->npoint; k++)
                p[k] = pt_of(&l->point[k]);
        lay(t, &n->now, p, k, f, a->motion ? a->missed != 0 : -1); /* a server from before there was the motion does not say it */
        n->now.lands = sbn_lands(a, f, ctl_airport_of(t, a));
    } else
        n->now.n = 0;
    if (mode != NAV_MODE_NONE || n->drag)
        layers |= SBN_FIXES | SBN_NAVAIDS; /* to be clicked */
    if (n->map != NULL && t->s != NULL) {
        if (layers & SBN_AIRWAYS)
            airways(t);
        if (layers & SBN_PROCS)
            procedures(t);
    }
    n->nsaid = 0;
    n->npt = 0;
    if (n->map != NULL && layers != 0) {
        const sbv_view v = view_there(t);
        n->npt = sbn_points(n->map, &v, layers, &n->pt);
    }
    if (m.over || n->drag)
        on = fix_at(t, m.x, m.y, n->on, &n->on_at);
    if (!on)
        n->on[0] = '\0';
    if (n->menu && (m.press || m.menu || a == NULL)) { /* anywhere else closes it */
        n->menu = 0;
        used = 1;
    }
    /* what would come of it: the procedure or button under the mouse in the panel, the fix under it here, or the line as it is */
    if (n->preview_kind != PICK_NONE || n->preview[0] != '\0') {
        sbx_pt join;
        int back = strcmp(n->preview, "rejoin") == 0 && next_of(f, &join);
        told = n->preview[0] != '\0' && preview(t, n->preview, back ? &join : NULL) > 0;
        if (!told && n->preview_kind != PICK_NONE && n->set != NULL) {
            published(t, n->preview_kind, n->preview_id);
            told = 1;
        }
    } else if (n->drag) {
        const ctl_pose *q = ctl_pose_of(t, t->sel);
        if (a == NULL || q == NULL || (!m.drag && !m.drop))
            n->drag = 0;
        else if (on && (m.moved || m.drop)) {
            with_name("dct ", n->on, "", line, sizeof line);
            if (m.drop) {
                ctl_say(t, t->sel, line);
                n->drag = 0;
            } else {
                int is = preview(t, line, &n->on_at);
                told = is > 0;
                sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, n->on_at), SBC_RING, 11.0f, 1.8f, NAV_LOOKED);
                (void)text_snprintf(line, sizeof line, f != NULL ? T(gui_sweatbox_navigation_drag_on) : T(gui_sweatbox_navigation_drag_to), n->on);
                note(t, line, is);
            }
        } else if (m.drop)
            n->drag = 0; /* on nothing: nothing */
        else if (m.moved) {
            sbv_xy p[2];
            p[0] = sbc_xy(t->c, q->at);
            p[1] = m.at;
            sbc_line(t->c, SBC_UNDER, p, 2, 1.6f, 5.0f, mix(NAV_LOOKED, 0.55f));
            ctl_beside(t, T(gui_sweatbox_navigation_drag), GW_DIM);
        }
        used = !m.click; /* it was not dragged: a click like any other */
    } else if (mode != NAV_MODE_NONE && on && sbn_fill(t->line, &t->hint, n->on, line, sizeof line) == 0) {
        int is = m.click ? -1 : preview(t, line, mode == NAV_MODE_FIX ? &n->on_at : NULL);
        told = is > 0;
        sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, n->on_at), SBC_RING, 11.0f, 1.8f, NAV_LOOKED);
        note(t, line, is);
        if (m.click) {
            ctl_write(t, line);
            gw_copy(n->click_line, sizeof n->click_line, line);
            put = 1;
        }
    } else if (how != NAV_MAP_NOTHING && t->sel != 0 && t->line[0] != '\0' && sbn_shows(&t->hint))
        told = preview(t, t->line, NULL) > 0;
    if (m.twice && n->click_ok && strcmp(t->line, n->click_line) == 0) { /* the first click put the fix there, and nothing else was typed */
        ctl_send_line(t);
        used = 1;
        put = 0;
    }
    if (m.click)
        n->click_ok = put;
    if (ctl_map_mode(t) == MAP_ADD && t->add_how == ADD_ROUTE)
        along(t);
    /* its own plan: most of it goes while another one is shown */
    n->lead_x = n->lead_y = 0.0f;
    if (f != NULL) {
        const ctl_pose *q = ctl_pose_of(t, t->sel);
        int lands = n->now.lands, look = told ? SHOW_OLD : sbn_off(a, f, ctl_airport_of(t, a)) ? SHOW_OFF : SHOW_PLAN, missed = shows_missed(t, f);
        int flies = (a->lnav != 0 || lands) && !a->on_ground && q != NULL && n->now.n >= 2u;
        sbv_xy at = q != NULL ? sbc_xy(t->c, q->at) : n->now.p[0];
        double from = flies ? left_of(n->now.p, n->now.n, at) : 0.0;
        size_t tail = n->try_plan.nleg - n->try_same, old_same = f->nleg > tail ? f->nleg - tail : 0; /* so many legs at the end are as before */
        draw_flight(t, &n->now, f, look, from, flies ? &at : NULL, n->try_stays, told ? n->try_nstays : 0, old_same, a->app_cleared || lands, missed && !told);
        if (!told)
            draw_fixes(t, &n->now, f, look, NULL, 0, 0, a->app_cleared || lands, missed);
        if (!told && flies)
            draw_top(t, &n->now, a, f, from);
        if (n->now.n >= 2u && !a->on_ground)
            leads(t, told && n->try_is > 0 && n->next.n >= 2u ? &n->next : &n->now, at); /* what comes of it may have no line */
        for (i = 0; !told && n->leg_open > 0 && n->leg_fms == f->fms && i < f->nleg; i++)
            if ((int)i + 1 == n->leg_open)
                sbc_symbol(t->c, SBC_OVER, n->now.fix[i], SBC_RING, 11.0f, 1.6f, GW_ACCENT); /* the one that is open in the panel */
    }
    points(t);
    if (!takes || used)
        return used;
    if (m.press && over != 0 && over == t->sel && a != NULL && t->can && !a->on_ground) { /* drag it to a fix */
        sbc_grab(t->c);
        n->drag = 1;
        return 0;
    }
    if (on && over == 0) {
        sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, n->on_at), SBC_RING, 11.0f, 1.4f, mix(GW_TEXT, 0.6f));
        if (m.menu) {
            open_menu(t, map, n->on, n->on_at, m.x, m.y);
            return 1;
        }
    }
    return 0;
}

int ctl_nav_esc(ctl *t)
{
    ctl_nav *n = t->nav;
    if (n->menu || n->layers_open || n->pick != PICK_NONE || n->leg_open) {
        if (n->menu)
            n->menu = 0;
        else if (n->layers_open)
            n->layers_open = 0;
        else {
            n->pick = PICK_NONE;
            n->leg_open = 0;
        }
        return 1;
    }
    return 0;
}

/* ---- commands for a fix ----------------------------------------------------------------------------------- */

/* "rte lumix ul975 tevka": the plan as it is, up to a fix en route, so that what is behind it goes. */
static int up_to(const v2_sbx_fms *f, const v2_sbx_leg *leg, char *out, size_t cap)
{
    size_t i;
    int n = 0;
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, "rte");
    for (i = 0; i < f->nleg; i++) {
        const v2_sbx_leg *l = &f->leg[i];
        char low[12];
        if ((l->flags & V2_SBX_L_DONE) || l->sec != 0 || !sbn_named(l))
            continue;
        if (l->via[0] != '\0' && n > 0) {
            sbn_low(l->via, low, sizeof low);
            gm_str_putc(&s, ' ');
            gm_str_puts(&s, low);
        }
        sbn_low(l->name, low, sizeof low);
        gm_str_putc(&s, ' ');
        gm_str_puts(&s, low);
        n++;
        if (l == leg)
            return strlen(out) + 1u < cap ? 0 : -1;
    }
    return -1;
}

/* "dct lumix only"; before there was that word, a route of nothing but the fix did the same. */
static int knows_only(void)
{
    const sbx_cmd *c = sbx_cmd_find("dct", 3);
    return c != NULL && strstr(c->params, "only") != NULL;
}

float ctl_nav_actions(ctl *t, float x, float y, float w, const char *fix, const v2_sbx_leg *leg, int draw)
{
    enum { SEND, WRITE };
    static const struct {
        text_ref label;
        const char *cmd, *behind;
        int how;
    } A[] = {{TR(gui_sweatbox_navigation_do_direct), "dct ", "", SEND},      {TR(gui_sweatbox_navigation_do_direct_only), "rte ", "", SEND},
             {TR(gui_sweatbox_navigation_do_hold), "hfix ", "", SEND},       {TR(gui_sweatbox_navigation_do_report), "report ", "", SEND},
             {TR(gui_sweatbox_navigation_do_cross), "cfix ", " ", WRITE},    {TR(gui_sweatbox_navigation_do_intercept), "int ", " ", WRITE},
             {TR(gui_sweatbox_navigation_do_depart), "depart ", " ", WRITE}, {TR(gui_sweatbox_navigation_do_skip), "skipfix ", "", SEND}};
    enum { DIRECT = 0, ONLY = 1, HOLD = 2, SKIP = 7, LAST = 8 };
    const v2_sbx_fms *f = t->sel != 0 ? sbxc_fms(sbw_box(t->w), t->sel) : NULL;
    const v2_sbx_aircraft *a = t->sel != 0 ? sbxc_aircraft(sbw_box(t->w), t->sel) : NULL;
    const struct nk_input *in = &t->f->ctx->input;
    char line[V2_SBX_LINE_MAX + 1];
    float half = (w - 6.0f) / 2.0f;
    size_t i, n = 0, row = 0, col = 0;
    int off = ctl_off(t), planned = leg != NULL, is[LAST + 1], first = 1, hold = f != NULL && a != NULL ? sbn_hold(f, a->missed, fix, &first) : -1;
    for (i = 0; f != NULL && !planned && i < f->nleg; i++)
        planned = !(f->leg[i].flags & V2_SBX_L_DONE) && strcmp(f->leg[i].name, fix) == 0;
    for (i = 0; i <= LAST; i++) /* some only with a plan, and for a fix of it */
        if (i == LAST ? leg != NULL && leg->sec == 0 && up_to(f, leg, line, sizeof line) == 0 : (i != SKIP || planned) && (i != ONLY || f != NULL))
            is[n++] = (int)i;
    for (i = 0; i < n; i++) { /* two in a row; the first ones, and one that has no other beside it, take all of theirs */
        const int what = is[i], wide = what <= ONLY || (col == 0 && i + 1u == n), how = what == LAST ? SEND : A[what].how;
        const char *label = what == LAST ? T(gui_sweatbox_navigation_do_delete_after)
                            : what == HOLD && hold >= 0 ? (a->lnav == LNAV_HOLD && (f->leg[hold].flags & V2_SBX_L_ACTIVE) ? T(gui_sweatbox_navigation_do_leave_hold) : T(gui_sweatbox_navigation_do_cancel_hold))
                            : what == DIRECT && f != NULL ? T(gui_sweatbox_navigation_do_direct_on) : text_get(text_lang_now, A[what].label);
        const struct nk_rect r = nk_rect(x + (half + 6.0f) * (float)col, y + 32.0f * (float)row, wide ? w : half, 26.0f);
        col = wide || col > 0 ? 0 : 1u;
        row += col == 0;
        if (!draw)
            continue;
        if (what == LAST)
            (void)up_to(f, leg, line, sizeof line);
        else if (what == HOLD && hold >= 0) /* an older server knows it without a fix only */
            with_name(first ? "xhold" : "xhold ", first ? "" : fix, "", line, sizeof line);
        else
            with_name(what == ONLY && knows_only() ? "dct " : A[what].cmd, fix, what == ONLY && knows_only() ? " only" : A[what].behind, line, sizeof line);
        if (how == SEND && !off && t->f->live && gw_in_rect(r, in->mouse.pos.x, in->mouse.pos.y))
            gw_copy(t->nav->preview_next, sizeof t->nav->preview_next, line);
        if (ctl_button(t, r, label, line, LOOK_QUIET | (how == WRITE ? LOOK_ASK : what == DIRECT ? SCT_FIRST : SCT_PLAIN) | off)) {
            if (how == SEND)
                ctl_say(t, t->sel, line);
            else
                ctl_write(t, line);
            t->nav->menu = 0;
            t->nav->leg_open = 0;
        }
    }
    return 32.0f * (float)(row + col);
}

/* ---- above the map ------------------------------------------------------------------------------------------ */

static void menu(ctl *t)
{
    ctl_nav *n = t->nav;
    struct nk_rect b = n->menu_box;
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    char z[160], khz[16];
    uint32_t i = n->set != NULL ? sbx_nav_find(n->set, n->menu_fix, n->menu_at, t->icao, 0) : 0;
    const sbx_nav_pt *p = n->set != NULL ? sbx_nav_point(n->set, i) : NULL;
    gm_str s;
    nk_fill_rect(cv, b, 7.0f, nk_rgba(16, 21, 29, 248));
    nk_stroke_rect(cv, b, 7.0f, 1.0f, GW_LINE);
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, n->menu_fix);
    if (p != NULL && p->khz != 0 && strcmp(p->id, n->menu_fix) == 0) { /* 114.90, or 339 */
        gm_str k;
        gm_str_init(&k, khz, sizeof khz);
        if (p->khz >= 100000u)
            gm_str_fixed(&k, p->khz / 1000.0, 2);
        else
            gm_str_u64(&k, p->khz);
        gm_str_puts(&s, "   ");
        gm_str_puts(&s, khz);
    }
    ctl_text(t, b.x + GW_EDGE, b.y + 9.0f, b.w - 2.0f * GW_EDGE, z, t->f->f->bold, GW_TEXT);
    (void)ctl_nav_actions(t, b.x + GW_EDGE, b.y + 34.0f, b.w - 2.0f * GW_EDGE, n->menu_fix, NULL, 1);
}

static void layer_switches(ctl *t, struct nk_rect p)
{
    static const struct {
        unsigned bit;
        text_ref name;
    } L[] = {{SBN_FIXES, TR(gui_sweatbox_navigation_layer_fixes)}, {SBN_NAVAIDS, TR(gui_sweatbox_navigation_layer_navaids)},
             {SBN_AIRWAYS, TR(gui_sweatbox_navigation_layer_airways)}, {SBN_PROCS, TR(gui_sweatbox_navigation_layer_procedures)}};
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    ctl_nav *n = t->nav;
    char z[240];
    const char *lack = ctl_dots_lack(t, z, sizeof z);
    const float top = airports_h(t, p.w);
    float offer = ctl_nav_offer_h(t, p.w - 2.0f * GW_EDGE);
    int wide = p.h - top < LAYERS_H || offer > 0.0f;
    float each = wide ? (p.w - 2.0f * GW_EDGE - 6.0f) / 2.0f : p.w - 2.0f * GW_EDGE;
    size_t i;
    nk_fill_rect(cv, p, 7.0f, nk_rgba(16, 21, 29, 248));
    nk_stroke_rect(cv, p, 7.0f, 1.0f, GW_LINE);
    if (lack[0] != '\0')
        (void)gw_lines(cv, t->f->f->small, lack, p.x + GW_EDGE, p.y + GW_EDGE + LAYERS_ROW, p.w - 2.0f * GW_EDGE, GW_DIM, 1);
    if (ctl_button(t, nk_rect(p.x + GW_EDGE, p.y + GW_EDGE, p.w - 2.0f * GW_EDGE, 26.0f), T(gui_sweatbox_navigation_layer_airports), "",
                   ctl_dots_on(t) ? SCT_ON : SCT_PLAIN))
        ctl_dots_switch(t);
    p.y += top;
    p.h -= top;
    if (offer > 0.0f) { /* the session has none: one click for what this computer has */
        float low = n->set != NULL ? LAYERS_LOW : 0.0f;
        (void)ctl_nav_offer(t, p.x + GW_EDGE, p.y + 10.0f + low, p.w - 2.0f * GW_EDGE);
        if (t->desk != DESK_SHUT) {
            n->layers_open = 0;
            return;
        }
        if (n->set == NULL)
            return;
        p.h = low; /* what is here can be seen all the same */
    }
    if (n->set == NULL) { /* none to be shown: what to do about it */
        (void)gw_lines(cv, t->f->f->small, no_layers(t), p.x + GW_EDGE, p.y + 10.0f, p.w - 2.0f * GW_EDGE, GW_DIM, 1);
        if (ctl_button(t, nk_rect(p.x + GW_EDGE, p.y + p.h - 38.0f, p.w - 2.0f * GW_EDGE, 26.0f), T(gui_sweatbox_navdata_offer_page), "", LOOK_ASK)) {
            t->desk = DESK_NAVDATA;
            t->desk_y = 0;
            n->layers_open = 0;
        }
        return;
    }
    for (i = 0; i < 4; i++)
        if (ctl_button(t, nk_rect(p.x + GW_EDGE + (wide && (i & 1u) ? each + 6.0f : 0.0f), p.y + GW_EDGE + 32.0f * (float)(wide ? i / 2u : i), each, 26.0f), text_get(text_lang_now, L[i].name), "",
                       n->layers & L[i].bit ? SCT_ON : SCT_PLAIN)) {
            char k[8];
            n->layers ^= L[i].bit;
            ctl_num(k, sizeof k, (long long)n->layers, 0);
            sbw_conf_set(t->w, "navdata.layers", k);
        }
    (void)text_snprintf(z, sizeof z, T(gui_sweatbox_navdata_cycle), n->about.cycle);
    ctl_text(t, p.x + GW_EDGE, p.y + p.h - 28.0f, p.w - 2.0f * GW_EDGE, n->about.cycle[0] ? z : n->about.source, t->f->f->small, n->from == NAV_OTHER_CYCLE ? GW_WARN : GW_FAINT);
}

void ctl_nav_over(ctl *t, struct nk_rect map)
{
    ctl_nav *n = t->nav;
    if (n->layers_open)
        layer_switches(t, popover(t, map));
    if (n->menu)
        menu(t);
}

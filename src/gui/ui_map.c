/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The map window's screen (ui.h). Layout, in logical units:
 *
 *   +---------------------------------------------------------------+
 *   | * Online  OBS1  Demo network        [Find a callsign] [P2P] [x] |  top bar
 *   +-------------------------------------------------+-------------+
 *   | +------------+                                  | Traffic     |
 *   | | selected   |          map                     |  list       |
 *   | | aircraft   |                                  |             |
 *   | +------------+                            [+/-] |             |
 *   +-------------------------------------------------+             |
 *   | Server | 122.800 | Log                      [v] |             |
 *   | chat lines                                      |             |
 *   | [message                    ] [Send] [freq][+]  |             |
 *   +-------------------------------------------------+-------------+
 *   | signed in with the device key, RTT, loss, peers   24 on the map |  footer
 *   +---------------------------------------------------------------+
 *
 * The map is drawn on a Nuklear canvas: the globe (model.h's orthographic
 * view) on dark space, coastlines and borders at the zoom's level of detail
 * (geo.h), lat/lon grid, range rings around the centre, aircraft with a
 * one-minute track vector and a data block (label, altitude, ground speed,
 * type) placed by gm_place_labels. The selected aircraft's card, the zoom
 * buttons and the connection card float over it as windows of their own;
 * the map takes no input under them.
 */
#include "gui/ui.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "text/gui.h"

#define PI 3.14159265358979323846
#define DEG (PI / 180.0)
#define NM_PER_RAD (180.0 / PI * 60.0)
#define MAX_LABELS 400 /* data blocks placed per frame */
#define TOP_H 52.0f
#define FOOT_H 28.0f
#define TABS_H 40.0f

/* ---- map colours ---------------------------------------------------------------------- */

static const struct nk_color C_SPACE = {6, 9, 13, 255};
static const struct nk_color C_MAP = {15, 23, 32, 255};
static const struct nk_color C_LIMB = {52, 76, 100, 255};
static const struct nk_color C_COAST = {80, 110, 136, 255};
static const struct nk_color C_BORDER = {54, 68, 86, 255};
static const struct nk_color C_GRID = {28, 40, 53, 255};
static const struct nk_color C_GRID_TEXT = {74, 92, 112, 255};
static const struct nk_color C_RING = {32, 56, 50, 255};
static const struct nk_color C_RING_TEXT = {66, 104, 88, 255};
static const struct nk_color C_AIR = {94, 224, 140, 255};
static const struct nk_color C_GROUND = {150, 162, 176, 255};
static const struct nk_color C_ATC = {96, 165, 255, 255};
static const struct nk_color C_OBS = {170, 170, 182, 255};
static const struct nk_color C_SEL = {255, 204, 77, 255};
static const struct nk_color C_LABEL_BG = {10, 15, 21, 215};
static const struct nk_color C_CHIP = {13, 18, 25, 220};

/* ---- formatting ----------------------------------------------------------------------- */

static void fmt_alt(gm_str *s, const gm_traffic *t)
{
    double a = t->alt_ft < 0 ? 0 : t->alt_ft;
    if (t->on_ground) {
        gm_str_puts(s, T(gui_map_ground));
        return;
    }
    gm_str_puts(s, a >= 18000.0 ? "FL" : "A");
    gm_str_zpad(s, (uint64_t)((a + 50.0) / 100.0), 3);
}

static void fmt_latlon(gm_str *s, double lat, double lon, int decimals)
{
    gm_str_fixed(s, fabs(lat), decimals);
    gm_str_puts(s, "\xc2\xb0");
    gm_str_putc(s, lat < 0 ? 'S' : 'N');
    gm_str_puts(s, "  ");
    gm_str_fixed(s, fabs(lon), decimals);
    gm_str_puts(s, "\xc2\xb0");
    gm_str_putc(s, lon < 0 ? 'W' : 'E');
}

static void fmt_squawk(gm_str *s, uint16_t sq)
{
    gm_str_u64(s, (uint64_t)((sq >> 9) & 7u));
    gm_str_u64(s, (uint64_t)((sq >> 6) & 7u));
    gm_str_u64(s, (uint64_t)((sq >> 3) & 7u));
    gm_str_u64(s, (uint64_t)(sq & 7u));
}

/* A number as a value of a text: written without printf, so that no locale has a say. */
static const char *fixed(char z[24], double v, int decimals)
{
    gm_str s;
    gm_str_init(&s, z, 24);
    gm_str_fixed(&s, v, decimals);
    return z;
}

static const char *whole(char z[24], double v)
{
    gm_str s;
    gm_str_init(&s, z, 24);
    gm_str_i64(&s, (int64_t)floor(v + 0.5));
    return z;
}

/* Degrees from north, "045". */
static const char *bearing(char z[24], double deg)
{
    gm_str s;
    gm_str_init(&s, z, 24);
    gm_str_zpad(&s, (uint64_t)fmod(deg + 360.5, 360.0), 3);
    return z;
}

static const char *facility_name(uint8_t f)
{
    static const text_ref names[] = {TR(gui_map_facility_observer), TR(gui_map_facility_flight_service), TR(gui_map_facility_delivery),
                                     TR(gui_map_facility_ground), TR(gui_map_facility_tower), TR(gui_map_facility_approach),
                                     TR(gui_map_facility_centre)};
    return f < sizeof names / sizeof names[0] ? text_get(text_lang_now, names[f]) : T(gui_map_facility_other);
}

static const char *facility_short(uint8_t f)
{
    static const char *const names[] = {"OBS", "FSS", "DEL", "GND", "TWR", "APP", "CTR"};
    return f < sizeof names / sizeof names[0] ? names[f] : "ATC";
}

static const char *kind_name(uint8_t k)
{
    return k == V2_ROLE_PILOT ? T(gui_map_kind_pilot) : k == V2_ROLE_ATC ? T(gui_map_kind_controller)
           : k == V2_ROLE_OBSERVER ? T(gui_map_kind_observer) : "?";
}

static struct nk_color kind_color(const gm_traffic *t)
{
    if (t->kind == V2_ROLE_ATC)
        return C_ATC;
    if (t->kind != V2_ROLE_PILOT)
        return C_OBS;
    return t->on_ground ? C_GROUND : C_AIR;
}

static struct nk_color traffic_color(const gui_map *g, const gm_traffic *t)
{
    return t->session == g->m->selected ? C_SEL : kind_color(t);
}

/* The data block: up to three lines. */
static int block_lines(const gm_traffic *t, char lines[3][40])
{
    gm_str s;
    int n = 0;
    gm_str_init(&s, lines[n++], 40);
    gm_str_puts(&s, t->label);
    if (t->kind == V2_ROLE_PILOT) {
        gm_str_init(&s, lines[n++], 40);
        fmt_alt(&s, t);
        gm_str_puts(&s, t->vs_fpm > 300.0 ? "\xe2\x86\x91" : t->vs_fpm < -300.0 ? "\xe2\x86\x93" : " ");
        gm_str_putc(&s, ' ');
        gm_str_zpad(&s, (uint64_t)(t->gs_kt < 0 ? 0 : t->gs_kt + 0.5), 3);
        if (t->aircraft[0]) {
            gm_str_init(&s, lines[n++], 40);
            gm_str_puts(&s, t->aircraft);
        }
    } else if (t->kind == V2_ROLE_ATC && t->nfreq > 0) {
        gm_str_init(&s, lines[n++], 40);
        gm_fmt_freq(&s, t->freq_khz[0]);
    }
    return n;
}

/* ---- state ---------------------------------------------------------------------------- */

void gui_map_init(gui_map *g, gm_model *m)
{
    memset(g, 0, sizeof *g);
    g->m = m;
    g->chat_shown = -1;
    g->p2p = V2_P2P_OFF;
    gm_view_init(&g->v, 53.42, -6.27, 60.0, 800.0f, 600.0f); /* EIDW, Dublin Airport */
    {
        size_t n;
        const unsigned char *d = gg_embedded(&n);
        (void)gg_load(&g->geo, d, n); /* without it the map has no coastlines */
    }
}

void gui_map_free(gui_map *g)
{
    free(g->lab);
    free(g->lab_session);
    g->lab = NULL;
    g->lab_session = NULL;
    gg_free(&g->geo);
}

void gui_map_select(gui_map *g, uint64_t session)
{
    gm_traffic *t;
    if (session != g->m->selected)
        g->follow = 0;
    gm_select(g->m, session);
    if (session == 0 || g->s == NULL)
        return;
    t = gm_find(g->m, session);
    if (t != NULL && t->kind == V2_ROLE_PILOT) {
        gm_plan *p = gm_plan_find(g->m, session);
        if (p == NULL || p->state == GM_PLAN_NONE)
            (void)gs_query_plan(g->s, session);
    }
}

static void open_private(gui_map *g, uint64_t session)
{
    int ch = gm_chat_channel(g->m, GM_CH_PRIVATE, session, 0);
    if (ch >= 0) {
        gm_chat_open(g->m, ch);
        g->show_log = 0;
        g->panel_closed = 0;
    }
}

static void centre_on(gui_map *g, uint64_t session)
{
    gm_traffic *t = gm_find(g->m, session);
    if (t != NULL && t->have_pose) {
        g->v.lat0 = t->lat;
        g->v.lon0 = t->lon;
    }
}

static int blocked(const gui_map *g, float x, float y)
{
    int i;
    for (i = 0; i < g->nblocked; i++)
        if (gw_in_rect(g->blocked[i], x, y))
            return 1;
    return 0;
}

static void block(gui_map *g, struct nk_rect r)
{
    if (g->nblocked < GUI_BLOCKED)
        g->blocked[g->nblocked++] = r;
}

/* ---- the map -------------------------------------------------------------------------- */

static void stroke_path(struct nk_command_buffer *cv, float *pts, int n, struct nk_color c)
{
    if (n >= 2)
        nk_stroke_polyline(cv, pts, n, 1.0f, c);
}

static void fmt_deg(gm_str *s, double v, double step, char pos, char neg)
{
    double a = fabs(v) + 1e-9;
    int d = (int)a, mi = (int)((a - d) * 60.0 + 0.5);
    if (mi == 60) {
        d++;
        mi = 0;
    }
    gm_str_u64(s, (uint64_t)d);
    gm_str_puts(s, "\xc2\xb0"); /* degree sign */
    if (step < 1.0) {
        gm_str_zpad(s, (uint64_t)mi, 2);
        gm_str_putc(s, '\'');
    }
    if (fabs(v) > 1e-9)
        gm_str_putc(s, v < 0 ? neg : pos);
}

/* A line of constant latitude (along = 0) or longitude (along = 1) from a
 * to b, broken where the projection fails or jumps. Returns the label point:
 * the leftmost (parallels) or lowest (meridians) point inside the map. */
static int grid_line(gui_map *g, struct nk_command_buffer *cv, struct nk_rect b, int along, double fixed, double a0,
                     double a1, float *lx, float *ly)
{
    float pts[2 * 129];
    int n = 0, i, have = 0, steps = 128;
    float px = 0, py = 0;
    for (i = 0; i <= steps; i++) {
        double t = a0 + (a1 - a0) * (double)i / (double)steps;
        float x, y;
        int ok = along == 0 ? gm_project(&g->v, fixed, t, &x, &y) : gm_project(&g->v, t, fixed, &x, &y);
        if (ok == 0 && n > 0 && (fabsf(x - px) > b.w || fabsf(y - py) > b.h))
            ok = -1; /* wrapped around the far side */
        if (ok != 0) {
            stroke_path(cv, pts, n, C_GRID);
            n = 0;
            continue;
        }
        pts[2 * n] = x;
        pts[2 * n + 1] = y;
        n++;
        px = x;
        py = y;
        if (gw_in_rect(b, x, y)) {
            if (!have || (along == 0 ? x < *lx : y > *ly)) {
                *lx = x;
                *ly = y;
            }
            have = 1;
        }
    }
    stroke_path(cv, pts, n, C_GRID);
    return have;
}

/* The globe's outline: about 2 pixels a side, so its edge is smooth at
 * every size. 0 when the globe covers the whole map. */
static int globe_outline(gui_map *g, struct nk_rect b, float *pts, int cap)
{
    double r = gm_globe_px(&g->v), hw = b.w / 2.0, hh = b.h / 2.0;
    float cx = b.x + b.w / 2.0f, cy = b.y + b.h / 2.0f;
    int n, i;
    if (r * r >= hw * hw + hh * hh)
        return 0;
    n = (int)(PI * r);
    n = n < 64 ? 64 : n > cap ? cap : n;
    for (i = 0; i < n; i++) {
        double a = 2.0 * PI * (double)i / (double)n;
        pts[2 * i] = cx + (float)(r * cos(a));
        pts[2 * i + 1] = cy + (float)(r * sin(a));
    }
    return n;
}

/* Space, and the globe's disc on it. */
static void draw_globe(gui_map *g, struct nk_command_buffer *cv, struct nk_rect b)
{
    float pts[2 * 512];
    int n = globe_outline(g, b, pts, 512);
    nk_fill_rect(cv, b, 0, n > 0 ? C_SPACE : C_MAP);
    if (n > 0)
        nk_fill_polygon(cv, pts, n, C_MAP);
}

static void draw_limb(gui_map *g, struct nk_command_buffer *cv, struct nk_rect b)
{
    float pts[2 * 512];
    int n = globe_outline(g, b, pts, 512);
    if (n > 0)
        nk_stroke_polygon(cv, pts, n, 1.0f, C_LIMB);
}

static void geo_line(void *ctx, int kind, const float *xy, int n)
{
    nk_stroke_polyline((struct nk_command_buffer *)ctx, xy, n, 1.0f, kind == GG_COAST ? C_COAST : C_BORDER);
}

static void draw_geo(gui_map *g, struct nk_command_buffer *cv)
{
    (void)gg_draw(&g->geo, &g->v, gg_level(g->v.ppnm), geo_line, cv);
}

static void draw_grid(gui_map *g, struct nk_command_buffer *cv, struct nk_rect b, const struct nk_user_font *f)
{
    double step = gm_grid_step_deg(&g->v), r = gm_view_radius_nm(&g->v), dlat = r / 60.0 + step;
    double la0 = g->v.lat0 - dlat, la1 = g->v.lat0 + dlat, lo0, lo1, maxlat, k;
    int count = 0;
    if (la0 < -90.0)
        la0 = -90.0;
    if (la1 > 90.0)
        la1 = 90.0;
    maxlat = fabs(la0) > fabs(la1) ? fabs(la0) : fabs(la1);
    if (maxlat > 85.0 || r > 3000.0) {
        lo0 = -180.0;
        lo1 = 180.0;
    } else {
        double dlon = r / (60.0 * cos(maxlat * DEG)) + step;
        if (dlon >= 180.0) {
            lo0 = -180.0;
            lo1 = 180.0;
        } else {
            lo0 = g->v.lon0 - dlon;
            lo1 = g->v.lon0 + dlon;
        }
    }
    for (k = ceil(lo0 / step); k * step <= lo1 && count < 400; k += 1.0, count++) {
        float lx = 0, ly = 0;
        double lon = k * step;
        if (grid_line(g, cv, b, 1, lon, la0, la1, &lx, &ly)) {
            char z[24];
            gm_str s;
            double w = lon;
            while (w > 180.0)
                w -= 360.0;
            while (w < -180.0)
                w += 360.0;
            gm_str_init(&s, z, sizeof z);
            fmt_deg(&s, w, step, 'E', 'W');
            gw_text(cv, lx + 4, ly - f->height - 4, z, f, C_GRID_TEXT);
        }
    }
    for (k = ceil(la0 / step); k * step <= la1 && count < 800; k += 1.0, count++) {
        float lx = 0, ly = 0;
        double lat = k * step;
        if (lat <= -90.0 || lat >= 90.0)
            continue;
        if (grid_line(g, cv, b, 0, lat, lo0, lo1, &lx, &ly)) {
            char z[24];
            gm_str s;
            gm_str_init(&s, z, sizeof z);
            fmt_deg(&s, lat, step, 'N', 'S');
            gw_text(cv, lx + 4, ly - f->height - 2, z, f, C_GRID_TEXT);
        }
    }
}

static void draw_rings(gui_map *g, struct nk_command_buffer *cv, struct nk_rect b, const struct nk_user_font *f)
{
    double step = gm_ring_step_nm(&g->v), r = gm_view_radius_nm(&g->v), d;
    float cx = b.x + b.w / 2.0f, cy = b.y + b.h / 2.0f;
    int n = 0;
    /* a ring d nm out is a circle on the globe, sin(d / R) * R on the screen */
    for (d = step; d <= r * 1.05 && d < NM_PER_RAD * PI / 2.0 && n < 60; d += step, n++) {
        float rp = (float)(sin(d / NM_PER_RAD) * gm_globe_px(&g->v));
        char z[48], n1[24];
        gm_str s;
        nk_stroke_circle(cv, nk_rect(cx - rp, cy - rp, 2 * rp, 2 * rp), 1.0f, C_RING);
        gm_str_init(&s, z, sizeof z);
        gm_str_fmt(&s, T(gui_map_ring), step < 1.0 ? fixed(n1, d, 1) : whole(n1, d));
        gw_text(cv, cx + 4, cy - rp + 2, z, f, C_RING_TEXT);
    }
    nk_stroke_line(cv, cx - 6, cy, cx + 6, cy, 1.0f, C_RING_TEXT);
    nk_stroke_line(cv, cx, cy - 6, cx, cy + 6, 1.0f, C_RING_TEXT);
}

static int reserve_labels(gui_map *g, size_t n)
{
    gm_label *l;
    uint64_t *s;
    if (n <= g->lab_cap)
        return 0;
    l = realloc(g->lab, n * sizeof *l);
    if (l == NULL)
        return -1;
    g->lab = l;
    s = realloc(g->lab_session, n * sizeof *s);
    if (s == NULL)
        return -1;
    g->lab_session = s;
    g->lab_cap = n;
    return 0;
}

static void draw_symbol(struct nk_command_buffer *cv, const gm_traffic *t, float x, float y, struct nk_color c,
                        int selected)
{
    if (selected)
        nk_stroke_circle(cv, nk_rect(x - 10, y - 10, 20, 20), 1.5f, nk_rgba(c.r, c.g, c.b, 150));
    if (t->kind == V2_ROLE_ATC) {
        nk_stroke_circle(cv, nk_rect(x - 5, y - 5, 10, 10), 1.5f, c);
        nk_fill_circle(cv, nk_rect(x - 1.5f, y - 1.5f, 3, 3), c);
    } else if (t->kind != V2_ROLE_PILOT) {
        nk_stroke_line(cv, x - 4, y - 4, x + 4, y + 4, 1.5f, c);
        nk_stroke_line(cv, x - 4, y + 4, x + 4, y - 4, 1.5f, c);
    } else if (t->on_ground) {
        nk_stroke_rect(cv, nk_rect(x - 3, y - 3, 6, 6), 1.0f, 1.5f, c);
    } else {
        /* a diamond, filled */
        nk_fill_triangle(cv, x, y - 5, x + 5, y, x - 5, y, c);
        nk_fill_triangle(cv, x - 5, y, x + 5, y, x, y + 5, c);
    }
}

static void draw_traffic(gui_map *g, struct nk_command_buffer *cv, struct nk_rect b, const struct nk_user_font *f)
{
    gm_model *m = g->m;
    size_t i, n = 0;
    float lh = f->height + 2.0f;
    for (i = 0; i < m->ntr; i++) {
        gm_traffic *t = &m->tr[i];
        float x, y;
        t->on_screen = 0;
        if (!t->have_pose || gm_project(&g->v, t->lat, t->lon, &x, &y) != 0)
            continue;
        if (x < b.x - 30 || x > b.x + b.w + 30 || y < b.y - 30 || y > b.y + b.h + 30)
            continue;
        t->on_screen = 1;
        t->sx = x;
        t->sy = y;
        n++;
    }
    if (reserve_labels(g, n > MAX_LABELS ? MAX_LABELS : n) != 0)
        n = 0;
    /* the selection first: its label gets the best place */
    g->nlab = 0;
    {
        gm_traffic *sel = m->selected ? gm_find(m, m->selected) : NULL;
        size_t pass;
        for (pass = 0; pass < 2; pass++)
            for (i = 0; i < m->ntr && g->nlab < n && g->nlab < MAX_LABELS; i++) {
                gm_traffic *t = &m->tr[i];
                char lines[3][40];
                int k, nl;
                gm_label *l;
                if (!t->on_screen || (pass == 0) != (t == sel))
                    continue;
                l = &g->lab[g->nlab];
                nl = block_lines(t, lines);
                l->x = t->sx;
                l->y = t->sy;
                l->w = 0;
                for (k = 0; k < nl; k++) {
                    float w = gw_text_w(f, lines[k]);
                    if (w > l->w)
                        l->w = w;
                }
                l->w += 10.0f;
                l->h = (float)nl * lh + 4.0f;
                l->prev = t->label_slot;
                g->lab_session[g->nlab++] = t->session;
            }
    }
    gm_place_labels(g->lab, g->nlab, b.x, b.y, b.w, b.h, 8.0f, 5.0f);

    /* track vectors and symbols */
    for (i = 0; i < m->ntr; i++) {
        gm_traffic *t = &m->tr[i];
        struct nk_color c;
        if (!t->on_screen)
            continue;
        c = traffic_color(g, t);
        if (t->kind == V2_ROLE_PILOT && t->gs_kt > 30.0 && !t->on_ground) {
            double la, lo;
            float x2, y2;
            gm_destination(t->lat, t->lon, t->trk_deg, t->gs_kt / 60.0, &la, &lo); /* one minute ahead */
            if (gm_project(&g->v, la, lo, &x2, &y2) == 0 && fabsf(x2 - t->sx) + fabsf(y2 - t->sy) > 6.0f)
                nk_stroke_line(cv, t->sx, t->sy, x2, y2, 1.0f, nk_rgba(c.r, c.g, c.b, 190));
        }
        draw_symbol(cv, t, t->sx, t->sy, c, t->session == m->selected);
    }
    /* data blocks */
    for (i = 0; i < g->nlab; i++) {
        gm_label *l = &g->lab[i];
        gm_traffic *t = gm_find(m, g->lab_session[i]);
        char lines[3][40];
        int k, nl;
        float nx, ny, dx, dy, d;
        struct nk_color c;
        if (t == NULL)
            continue;
        t->label_slot = l->slot;
        c = traffic_color(g, t);
        nl = block_lines(t, lines);
        /* leader from the symbol's edge to the block's nearest point */
        nx = t->sx < l->lx ? l->lx : t->sx > l->lx + l->w ? l->lx + l->w : t->sx;
        ny = t->sy < l->ly ? l->ly : t->sy > l->ly + l->h ? l->ly + l->h : t->sy;
        dx = nx - t->sx;
        dy = ny - t->sy;
        d = sqrtf(dx * dx + dy * dy);
        if (d > 8.0f)
            nk_stroke_line(cv, t->sx + dx / d * 7.0f, t->sy + dy / d * 7.0f, nx, ny, 1.0f, nk_rgba(c.r, c.g, c.b, 120));
        nk_fill_rect(cv, nk_rect(l->lx, l->ly, l->w, l->h), 3, C_LABEL_BG);
        if (t->session == m->selected)
            nk_stroke_rect(cv, nk_rect(l->lx, l->ly, l->w, l->h), 3, 1.0f, nk_rgba(c.r, c.g, c.b, 160));
        for (k = 0; k < nl; k++)
            gw_text(cv, l->lx + 5, l->ly + 2 + (float)k * lh, lines[k], f, k == 0 ? c : nk_rgba(c.r, c.g, c.b, 190));
    }
}

static uint64_t pick(gui_map *g, float x, float y)
{
    size_t i;
    uint64_t s = gm_pick(g->m, x, y, 10.0f);
    if (s != 0)
        return s;
    for (i = g->nlab; i-- > 0;) {
        gm_label *l = &g->lab[i];
        if (x >= l->lx && x < l->lx + l->w && y >= l->ly && y < l->ly + l->h)
            return g->lab_session[i];
    }
    return 0;
}

static void zoom_rects(const struct nk_rect b, struct nk_rect *in, struct nk_rect *out);
static void draw_zoom(gui_map *g, struct nk_command_buffer *cv, struct nk_context *ctx, struct nk_rect b);

static void map_input(gui_map *g, struct nk_context *ctx, struct nk_rect b)
{
    struct nk_input *in = &ctx->input;
    struct nk_mouse_button *lb = &in->mouse.buttons[NK_BUTTON_LEFT];
    struct nk_mouse_button *rb = &in->mouse.buttons[NK_BUTTON_RIGHT];
    float mx = in->mouse.pos.x, my = in->mouse.pos.y;
    int hover = gw_in_rect(b, mx, my) && !blocked(g, mx, my);
    if (hover && in->mouse.scroll_delta.y != 0.0f) {
        if (g->follow)
            gm_view_zoom(&g->v, pow(1.25, (double)in->mouse.scroll_delta.y), b.x + b.w / 2.0f, b.y + b.h / 2.0f);
        else
            gm_view_zoom(&g->v, pow(1.25, (double)in->mouse.scroll_delta.y), mx, my);
        in->mouse.scroll_delta = nk_vec2(0, 0);
    }
    {
        struct nk_rect zi, zo;
        zoom_rects(b, &zi, &zo);
        if (!lb->down && lb->clicked && !g->drag) {
            if (gw_in_rect(zi, lb->clicked_pos.x, lb->clicked_pos.y))
                gm_view_zoom(&g->v, 1.6, b.x + b.w / 2.0f, b.y + b.h / 2.0f);
            else if (gw_in_rect(zo, lb->clicked_pos.x, lb->clicked_pos.y))
                gm_view_zoom(&g->v, 1.0 / 1.6, b.x + b.w / 2.0f, b.y + b.h / 2.0f);
        }
    }
    if (lb->down && lb->clicked && gw_in_rect(b, lb->clicked_pos.x, lb->clicked_pos.y) &&
        !blocked(g, lb->clicked_pos.x, lb->clicked_pos.y)) {
        g->drag = 1;
        g->drag_moved = 0;
    }
    if (g->drag && lb->down && (in->mouse.delta.x != 0.0f || in->mouse.delta.y != 0.0f)) {
        gm_view_pan(&g->v, in->mouse.delta.x, in->mouse.delta.y);
        g->drag_moved += fabsf(in->mouse.delta.x) + fabsf(in->mouse.delta.y);
        if (g->drag_moved >= 5.0f)
            g->follow = 0; /* the user moved the map away */
    }
    if (!lb->down && lb->clicked) {
        float x = lb->clicked_pos.x, y = lb->clicked_pos.y;
        int inside = gw_in_rect(b, x, y) && !blocked(g, x, y);
        if ((g->drag && g->drag_moved < 5.0f) || (!g->drag && inside))
            gui_map_select(g, pick(g, x, y));
        g->drag = 0;
    }
    if (!lb->down && !lb->clicked)
        g->drag = 0;
    /* right click: centre the map there */
    if (!rb->down && rb->clicked && gw_in_rect(b, rb->clicked_pos.x, rb->clicked_pos.y) &&
        !blocked(g, rb->clicked_pos.x, rb->clicked_pos.y)) {
        gm_view_pan(&g->v, b.x + b.w / 2.0f - rb->clicked_pos.x, b.y + b.h / 2.0f - rb->clicked_pos.y);
        g->follow = 0;
    }
}

/* Text on a rounded chip, for overlays on the map. */
static float chip(struct nk_command_buffer *cv, float x, float y, const char *z, const struct nk_user_font *f,
                  struct nk_color c)
{
    float w = gw_text_w(f, z) + 16.0f, h = f->height + 10.0f;
    nk_fill_rect(cv, nk_rect(x, y, w, h), 6.0f, C_CHIP);
    gw_text(cv, x + 8.0f, y + 5.0f, z, f, c);
    return w;
}

static void draw_map(gui_map *g, struct nk_context *ctx, struct nk_rect r)
{
    struct nk_command_buffer *cv;
    struct nk_rect b;
    const struct nk_user_font *small = g->f.small;
    nk_style_push_vec2(ctx, &ctx->style.window.padding, nk_vec2(0, 0));
    nk_style_push_float(ctx, &ctx->style.window.border, 0.0f);
    nk_window_set_bounds(ctx, "map", r);
    if (nk_begin(ctx, "map", r, NK_WINDOW_NO_SCROLLBAR | NK_WINDOW_BACKGROUND)) {
        cv = nk_window_get_canvas(ctx);
        b = nk_window_get_content_region(ctx);
        nk_layout_row_dynamic(ctx, b.h, 1);
        (void)nk_widget(&b, ctx);
        gm_view_set_rect(&g->v, b.x, b.y, b.w, b.h);
        if (g->want_range > 0.0 && b.w > 0.0f && b.h > 0.0f) {
            gm_view_init(&g->v, g->v.lat0, g->v.lon0, g->want_range, b.w, b.h);
            gm_view_set_rect(&g->v, b.x, b.y, b.w, b.h);
            g->want_range = 0.0;
        }
        if (g->follow && g->m->selected)
            centre_on(g, g->m->selected);
        map_input(g, ctx, b);
        nk_push_scissor(cv, b);
        draw_globe(g, cv, b);
        draw_geo(g, cv);
        draw_limb(g, cv, b);
        draw_grid(g, cv, b, small);
        draw_rings(g, cv, b, small);
        draw_traffic(g, cv, b, g->f.mono);
        draw_zoom(g, cv, ctx, b);
        {
            char z[256], n1[24], n2[24];
            gm_str s;
            double la, lo;
            float left = b.x + 12.0f;
            /* the card covers the top left: the range goes beside it */
            if (g->m->selected)
                left = b.x + 12.0f + 300.0f + 12.0f;
            gm_str_init(&s, z, sizeof z);
            if (gm_view_whole(&g->v)) {
                gm_str_puts(&s, T(gui_map_whole_globe));
            } else {
                gm_str_fmt(&s, T(gui_map_range), whole(n1, gm_view_range_nm(&g->v)));
            }
            gm_str_puts(&s, "   ");
            fmt_latlon(&s, g->v.lat0, g->v.lon0, 2);
            if (g->follow) {
                gm_str_puts(&s, "   ");
                gm_str_puts(&s, T(gui_map_following));
            }
            (void)chip(cv, left, b.y + 12.0f, z, small, g->follow ? C_SEL : GW_DIM);
            if (gw_in_rect(b, ctx->input.mouse.pos.x, ctx->input.mouse.pos.y) &&
                !blocked(g, ctx->input.mouse.pos.x, ctx->input.mouse.pos.y) &&
                gm_unproject(&g->v, ctx->input.mouse.pos.x, ctx->input.mouse.pos.y, &la, &lo) == 0) {
                gm_str_init(&s, z, sizeof z);
                fmt_latlon(&s, la, lo, 3);
                gm_str_puts(&s, "   ");
                gm_str_fmt(&s, T(gui_map_from_centre), whole(n1, gm_dist_nm(g->v.lat0, g->v.lon0, la, lo)),
                           bearing(n2, gm_bearing_deg(g->v.lat0, g->v.lon0, la, lo)));
                (void)chip(cv, b.x + 12.0f, b.y + b.h - small->height - 22.0f, z, small, GW_DIM);
            }
            if (g->s != NULL && g->m->st.state != GM_ONLINE && g->m->st.state != GM_FAILED) {
                gm_str_init(&s, z, sizeof z);
                gm_str_fmt(&s, g->m->st.state == GM_RECONNECTING ? T(gui_map_reconnecting_to) : T(gui_map_connecting_to),
                           g->m->st.server);
                (void)chip(cv, b.x + b.w / 2.0f - (gw_text_w(g->f.ui, z) + 16.0f) / 2.0f, b.y + 14.0f, z, g->f.ui,
                           GW_WARN);
            }
        }
    }
    nk_end(ctx);
    nk_style_pop_float(ctx);
    nk_style_pop_vec2(ctx);
}

/* Zoom buttons at the map's lower right, drawn on its canvas: the rects
 * for "+" and "-". */
static void zoom_rects(const struct nk_rect b, struct nk_rect *in, struct nk_rect *out)
{
    *in = nk_rect(b.x + b.w - 12.0f - 34.0f, b.y + b.h - 12.0f - 68.0f, 34.0f, 34.0f);
    *out = nk_rect(in->x, in->y + 34.0f, 34.0f, 34.0f);
}

static void draw_zoom(gui_map *g, struct nk_command_buffer *cv, struct nk_context *ctx, struct nk_rect b)
{
    struct nk_rect zi, zo;
    float mx = ctx->input.mouse.pos.x, my = ctx->input.mouse.pos.y;
    zoom_rects(b, &zi, &zo);
    nk_fill_rect(cv, nk_rect(zi.x, zi.y, zi.w, zi.h + zo.h), 7.0f, GW_CARD);
    if (gw_in_rect(zi, mx, my))
        nk_fill_rect(cv, zi, 7.0f, GW_HOVER);
    if (gw_in_rect(zo, mx, my))
        nk_fill_rect(cv, zo, 7.0f, GW_HOVER);
    nk_stroke_rect(cv, nk_rect(zi.x, zi.y, zi.w, zi.h + zo.h), 7.0f, 1.0f, GW_LINE);
    nk_stroke_line(cv, zi.x + 6.0f, zo.y, zi.x + zi.w - 6.0f, zo.y, 1.0f, GW_LINE);
    /* + and - as strokes: crisp at any scale */
    nk_stroke_line(cv, zi.x + 11.0f, zi.y + 17.0f, zi.x + 23.0f, zi.y + 17.0f, 1.6f, GW_TEXT);
    nk_stroke_line(cv, zi.x + 17.0f, zi.y + 11.0f, zi.x + 17.0f, zi.y + 23.0f, 1.6f, GW_TEXT);
    nk_stroke_line(cv, zo.x + 11.0f, zo.y + 17.0f, zo.x + 23.0f, zo.y + 17.0f, 1.6f, GW_TEXT);
    (void)g;
}

/* ---- scrolling text ------------------------------------------------------------------- */

typedef int (*line_fn)(gui_map *g, unsigned i, char *out, size_t cap, struct nk_color *c);

static float wrap_rows(const struct nk_user_font *f, const char *z, float avail)
{
    float w = gw_text_w(f, z) * 1.08f; /* words wrap before the edge */
    float rows = avail > 20.0f ? ceilf(w / avail) : 1.0f;
    return rows < 1.0f ? 1.0f : rows;
}

/* count lines from fn in a pane of height h; to_end: scroll to the last
 * line. empty: what it says with no lines. */
static void text_pane(gui_map *g, struct nk_context *ctx, const char *id, float h, unsigned count, line_fn fn,
                      nk_uint *xo, nk_uint *yo, int to_end, const char *empty)
{
    char z[GM_TEXT_LEN + 64];
    struct nk_color c;
    struct nk_rect cr = nk_window_get_content_region(ctx);
    const struct nk_user_font *f = g->f.ui;
    float lh = f->height + 6.0f;
    float avail = cr.w - 2.0f * ctx->style.window.group_padding.x - ctx->style.window.scrollbar_size.x - 8.0f;
    float sp = ctx->style.window.spacing.y, total = 0.0f;
    unsigned i;
    if (to_end) {
        for (i = 0; i < count; i++)
            if (fn(g, i, z, sizeof z, &c) == 0)
                total += wrap_rows(f, z, avail) * lh + sp;
        total += 2.0f * ctx->style.window.group_padding.y + 4.0f;
        *yo = total > h - 6.0f ? (nk_uint)(total - (h - 6.0f)) : 0u;
    }
    nk_layout_row_dynamic(ctx, h, 1);
    gw_push_bg(ctx, GW_BG);
    if (nk_group_scrolled_offset_begin(ctx, xo, yo, id, 0)) {
        if (count == 0) {
            nk_layout_row_dynamic(ctx, lh, 1);
            nk_label_colored(ctx, empty, NK_TEXT_LEFT, GW_FAINT);
        }
        for (i = 0; i < count; i++) {
            if (fn(g, i, z, sizeof z, &c) != 0)
                continue;
            nk_layout_row_dynamic(ctx, wrap_rows(f, z, avail) * lh, 1);
            nk_label_colored_wrap(ctx, z, c);
        }
        nk_group_end(ctx);
    }
    gw_pop_bg(ctx);
}

static int chat_line(gui_map *g, unsigned i, char *out, size_t cap, struct nk_color *c)
{
    const gm_line *l = gm_chat_line(g->m, g->m->active_ch, i);
    gm_str s;
    if (l == NULL)
        return -1;
    gm_str_init(&s, out, cap);
    if (l->who[0]) {
        gm_str_puts(&s, l->who);
        gm_str_puts(&s, ":  ");
    }
    gm_str_puts(&s, l->text);
    *c = l->outgoing ? nk_rgb(140, 190, 255) : g->m->ch[g->m->active_ch].kind == GM_CH_SERVER ? GW_WARN : GW_TEXT;
    return 0;
}

static int log_line(gui_map *g, unsigned i, char *out, size_t cap, struct nk_color *c)
{
    const gm_logline *l = gm_log_at(g->m, i);
    if (l == NULL)
        return -1;
    gw_copy(out, cap, l->text);
    *c = l->level >= 2 ? GW_ERR : l->level == 1 ? GW_WARN : GW_DIM;
    return 0;
}

/* ---- the top bar ---------------------------------------------------------------------- */

static void state_of(const gui_map *g, const char **name, struct nk_color *c)
{
    switch (g->s == NULL ? (g->m->st.state == GM_FAILED ? GM_FAILED : GM_OFFLINE) : g->m->st.state) {
    case GM_ONLINE:
        *name = T(gui_map_state_online);
        *c = GW_OK;
        break;
    case GM_CONNECTING:
        *name = T(gui_map_state_connecting);
        *c = GW_WARN;
        break;
    case GM_RECONNECTING:
        *name = T(gui_map_state_reconnecting);
        *c = GW_WARN;
        break;
    case GM_FAILED:
        *name = T(gui_map_state_failed);
        *c = GW_ERR;
        break;
    default:
        *name = T(gui_map_state_offline);
        *c = GW_FAINT;
        break;
    }
}

/* What Enter in the find field does: one match in view is selected and
 * centred; otherwise the network is searched. */
static void find_commit(gui_map *g)
{
    size_t idx[2], n;
    if (g->find[0] == '\0')
        return;
    n = gm_filter(g->m, g->find, idx, 2);
    if (n == 1) {
        gui_map_select(g, g->m->tr[idx[0]].session);
        centre_on(g, g->m->tr[idx[0]].session);
    } else if (g->s != NULL) {
        (void)gs_search(g->s, g->find);
    }
}

static void draw_top(gui_map *g, struct nk_context *ctx, struct nk_rect r)
{
    const char *const p2p_names[] = {T(gui_map_p2p_off), T(gui_map_p2p_group), T(gui_map_p2p_nearby)};
    const char *const p2p_items[] = {T(gui_map_p2p_item_off), T(gui_map_p2p_item_group), T(gui_map_p2p_item_nearby)};
    static const int p2p_modes[] = {V2_P2P_OFF, V2_P2P_GROUP, V2_P2P_NEARBY};
    gw_push_bg(ctx, GW_PANEL);
    nk_style_push_vec2(ctx, &ctx->style.window.padding, nk_vec2(14, 10));
    nk_window_set_bounds(ctx, "top", r);
    if (nk_begin(ctx, "top", r, NK_WINDOW_NO_SCROLLBAR)) {
        struct nk_rect cr = nk_window_get_content_region(ctx), slot;
        struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
        float right = 230.0f + 212.0f + 98.0f + 3.0f * ctx->style.window.spacing.x;
        float left = cr.w - right - ctx->style.window.spacing.x;
        const char *state;
        struct nk_color sc;
        nk_flags fl;
        int k, cur = 0, none = g->s != NULL && g->m->st.p2p_offered == 0;
        state_of(g, &state, &sc);
        nk_layout_row_begin(ctx, NK_STATIC, GW_ROW, 4);
        nk_layout_row_push(ctx, left > 60.0f ? left : 60.0f);
        if (nk_widget(&slot, ctx) != NK_WIDGET_INVALID) {
            /* * Online   OBS1   Demo network */
            float x = slot.x, cy = slot.y + slot.h / 2.0f;
            char z[160];
            gw_dot(cv, x + 5.0f, cy, 4.5f, sc);
            x += 16.0f;
            gw_text(cv, x, cy - g->f.bold->height / 2.0f - 1.0f, state, g->f.bold, sc);
            x += gw_text_w(g->f.bold, state) + 16.0f;
            if (g->m->st.label[0]) {
                gw_text(cv, x, cy - g->f.title->height / 2.0f - 1.0f, g->m->st.label, g->f.title, GW_TEXT);
                x += gw_text_w(g->f.title, g->m->st.label) + 12.0f;
            }
            {
                gm_str s;
                gm_str_init(&s, z, sizeof z);
                gm_str_puts(&s, g->net_title[0] ? g->net_title : g->m->st.server);
                if (g->net_title[0] && g->m->st.server[0]) {
                    gm_str_puts(&s, "  \xc2\xb7  ");
                    gm_str_puts(&s, g->m->st.server);
                }
                if (slot.x + slot.w - x > 40.0f) {
                    char fit[160];
                    gw_fit(g->f.ui, z, slot.x + slot.w - x, fit, sizeof fit);
                    gw_text(cv, x, cy - g->f.ui->height / 2.0f - 1.0f, fit, g->f.ui, GW_DIM);
                }
            }
        }
        nk_layout_row_push(ctx, 230.0f);
        if (nk_widget_is_hovered(ctx) && g->find[0] == '\0')
            nk_tooltip(ctx, T(gui_map_find_tip));
        fl = gw_edit(ctx, g->find, (int)sizeof g->find, gw_filter_label, T(gui_map_find),
                     NK_EDIT_SIG_ENTER | NK_EDIT_AUTO_SELECT);
        gw_upper(g->find);
        if (fl & NK_EDIT_COMMITED)
            find_commit(g);
        nk_layout_row_push(ctx, 212.0f);
        for (k = 0; k < 3; k++)
            if (p2p_modes[k] == g->p2p)
                cur = k;
        if (nk_combo_begin_label(ctx, p2p_names[cur], nk_vec2(none ? 300.0f : 200.0f, none ? 176.0f : 120.0f))) {
            nk_layout_row_dynamic(ctx, 26.0f, 1);
            for (k = 0; k < 3; k++)
                if (nk_combo_item_label(ctx, p2p_items[k], NK_TEXT_LEFT) && p2p_modes[k] != g->p2p) {
                    if (p2p_modes[k] == V2_P2P_GROUP && g->group[0] == '\0') {
                        gm_log(g->m, 0, 1, T(gui_map_p2p_no_group));
                    } else {
                        g->p2p = p2p_modes[k];
                        if (g->s != NULL)
                            (void)gs_set_p2p(g->s, (uint8_t)g->p2p, g->group);
                    }
                }
            if (none)
                gw_wrapped(ctx, T(gui_map_p2p_none), g->f.small, GW_WARN);
            nk_combo_end(ctx);
        }
        nk_layout_row_push(ctx, 98.0f);
        if (gw_button(ctx, T(gui_map_log_off), 1))
            g->request = GUI_MREQ_CLOSE;
        nk_layout_row_end(ctx);
    }
    nk_end(ctx);
    nk_style_pop_vec2(ctx);
    gw_pop_bg(ctx);
}

/* ---- the traffic list ----------------------------------------------------------------- */

static void draw_search(gui_map *g, struct nk_context *ctx)
{
    gm_model *m = g->m;
    char z[192], n1[24];
    gm_str s, num;
    size_t k;
    static const float head[] = {0.75f, 0.25f};
    nk_layout_row(ctx, NK_DYNAMIC, 22.0f, 2, head);
    gm_str_init(&s, z, sizeof z);
    if (m->search.state == GM_SEARCH_PENDING) {
        gm_str_fmt(&s, T(gui_map_search_pending), m->search.label);
    } else {
        gm_str_fmt(&s, TN(gui_map_search_found, m->search.count), (int)m->search.count, m->search.label);
    }
    gw_label(ctx, z, g->f.small, GW_DIM, NK_TEXT_LEFT);
    if (gw_button_flat(ctx, T(gui_map_search_clear), GW_DIM))
        m->search.state = GM_SEARCH_NONE;
    for (k = 0; k < m->search.count && k < 6; k++) {
        const gm_candidate *c = &m->search.c[k];
        struct nk_rect r;
        struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
        int here = gm_find(m, c->session) != NULL;
        if (gw_row(ctx, 26.0f, c->session == m->selected, &r)) {
            if (here) {
                gui_map_select(g, c->session);
                centre_on(g, c->session);
            } else {
                open_private(g, c->session);
            }
        }
        gw_text(cv, r.x + 8.0f, r.y + (r.h - g->f.bold->height) / 2.0f - 1.0f, c->label, g->f.bold, GW_TEXT);
        gm_str_init(&s, z, sizeof z);
        if (c->distance_dnm == 0xFFFFFFFFu)
            gm_str_puts(&s, kind_name(c->kind));
        else {
            gm_str_init(&num, n1, sizeof n1);
            gm_str_u64(&num, (uint64_t)((c->distance_dnm + 5u) / 10u));
            gm_str_fmt(&s, c->kind == V2_ROLE_PILOT ? T(gui_map_search_pilot_at) : c->kind == V2_ROLE_ATC ? T(gui_map_search_controller_at)
                           : c->kind == V2_ROLE_OBSERVER ? T(gui_map_search_observer_at) : T(gui_map_search_unknown_at), n1);
        }
        if (!here) {
            gm_str_puts(&s, "  \xc2\xb7  ");
            gm_str_puts(&s, T(gui_map_search_message));
        }
        gw_text(cv, r.x + r.w * 0.42f, r.y + (r.h - g->f.small->height) / 2.0f - 1.0f, z, g->f.small,
                here ? GW_DIM : GW_ACCENT);
    }
    gw_space(ctx, 4.0f);
}

static void draw_list(gui_map *g, struct nk_context *ctx, struct nk_rect r)
{
    gm_model *m = g->m;
    gw_push_bg(ctx, GW_PANEL);
    nk_style_push_vec2(ctx, &ctx->style.window.padding, nk_vec2(12, 12));
    nk_window_set_bounds(ctx, "traffic", r);
    if (nk_begin(ctx, "traffic", r, NK_WINDOW_NO_SCROLLBAR)) {
        struct nk_rect cr = nk_window_get_content_region(ctx), cols;
        struct nk_command_buffer *cv;
        float sp = ctx->style.window.spacing.y, rest;
        size_t cap = m->ntr ? m->ntr : 1u, n, i;
        size_t *idx = malloc(cap * sizeof *idx);
        char z[128];
        gm_str s;
        static const float head[] = {0.5f, 0.5f};

        n = idx ? gm_filter(m, g->find, idx, cap) : 0u;
        nk_layout_row(ctx, NK_DYNAMIC, 24.0f, 2, head);
        gw_label(ctx, T(gui_map_list_title), g->f.bold, GW_TEXT, NK_TEXT_LEFT);
        gm_str_init(&s, z, sizeof z);
        if (g->find[0])
            gm_str_fmt(&s, TN(gui_map_list_matching, m->ntr), (int)n, (int)m->ntr);
        else
            gm_str_fmt(&s, TN(gui_map_list_in_view, m->ntr), (int)m->ntr);
        gw_label(ctx, z, g->f.small, GW_DIM, NK_TEXT_RIGHT);
        gw_space(ctx, 2.0f);

        if (m->search.state != GM_SEARCH_NONE)
            draw_search(g, ctx);

        /* column heads */
        nk_layout_row_dynamic(ctx, g->f.small->height + 4.0f, 1);
        cols = nk_widget_bounds(ctx);
        gw_skip(ctx, 1);
        cv = nk_window_get_canvas(ctx);
        gw_text(cv, cols.x + 22.0f, cols.y, T(gui_map_list_callsign), g->f.small, GW_FAINT);
        gw_text(cv, cols.x + cols.w * 0.44f, cols.y, T(gui_map_list_type), g->f.small, GW_FAINT);
        gw_text(cv, cols.x + cols.w * 0.64f, cols.y, T(gui_map_list_altitude), g->f.small, GW_FAINT);
        gw_text(cv, cols.x + cols.w * 0.84f, cols.y, T(gui_map_list_speed), g->f.small, GW_FAINT);

        cr = nk_window_get_content_region(ctx);
        rest = cr.y + cr.h - ctx->current->layout->at_y - ctx->current->layout->row.height - sp;
        if (rest < 40.0f)
            rest = 40.0f;
        nk_layout_row_dynamic(ctx, rest, 1);
        nk_style_push_vec2(ctx, &ctx->style.window.group_padding, nk_vec2(0, 2));
        nk_style_push_vec2(ctx, &ctx->style.window.spacing, nk_vec2(0, 1));
        if (nk_group_begin(ctx, "traffic-list", 0)) {
            if (n == 0) {
                gw_space(ctx, 8.0f);
                gw_wrapped(ctx,
                           m->ntr == 0 ? (g->s != NULL && m->st.state == GM_ONLINE
                                              ? T(gui_map_list_nobody)
                                              : T(gui_map_list_offline))
                                       : T(gui_map_list_no_match),
                           g->f.ui, GW_FAINT);
            }
            for (i = 0; i < n; i++) {
                gm_traffic *t = &m->tr[idx[i]];
                int sel = t->session == m->selected;
                struct nk_color c = kind_color(t);
                struct nk_rect rr;
                float ty;
                if (gw_row(ctx, 26.0f, sel, &rr)) {
                    gui_map_select(g, sel ? 0 : t->session);
                    if (!sel)
                        centre_on(g, t->session);
                }
                cv = nk_window_get_canvas(ctx);
                ty = rr.y + (rr.h - g->f.ui->height) / 2.0f - 1.0f;
                gw_dot(cv, rr.x + 11.0f, rr.y + rr.h / 2.0f, 3.5f, sel ? C_SEL : c);
                gw_text(cv, rr.x + 22.0f, ty, t->label, g->f.ui, sel ? GW_TEXT : GW_TEXT);
                if (t->kind == V2_ROLE_PILOT) {
                    gw_text(cv, rr.x + rr.w * 0.44f, ty, t->aircraft[0] ? t->aircraft : "\xe2\x80\x93", g->f.ui,
                            GW_DIM);
                    gm_str_init(&s, z, sizeof z);
                    fmt_alt(&s, t);
                    gw_text(cv, rr.x + rr.w * 0.64f, ty, t->have_pose ? z : "\xe2\x80\x93", g->f.ui, GW_DIM);
                    gm_str_init(&s, z, sizeof z);
                    gm_str_u64(&s, (uint64_t)(t->gs_kt < 0 ? 0 : t->gs_kt + 0.5));
                    gw_text(cv, rr.x + rr.w * 0.84f, ty, t->have_pose ? z : "\xe2\x80\x93", g->f.ui, GW_DIM);
                } else {
                    gw_text(cv, rr.x + rr.w * 0.44f, ty, t->kind == V2_ROLE_ATC ? facility_short(t->facility) : "OBS",
                            g->f.ui, GW_DIM);
                    if (t->kind == V2_ROLE_ATC && t->nfreq) {
                        gm_str_init(&s, z, sizeof z);
                        gm_fmt_freq(&s, t->freq_khz[0]);
                        gw_text(cv, rr.x + rr.w * 0.64f, ty, z, g->f.ui, GW_DIM);
                    }
                }
            }
            nk_group_end(ctx);
        }
        nk_style_pop_vec2(ctx);
        nk_style_pop_vec2(ctx);
        free(idx);
    }
    nk_end(ctx);
    nk_style_pop_vec2(ctx);
    gw_pop_bg(ctx);
}

/* ---- the selected aircraft ------------------------------------------------------------ */

static void kv(gui_map *g, struct nk_context *ctx, const char *k, const char *v)
{
    static const float r[] = {0.38f, 0.62f};
    nk_layout_row(ctx, NK_DYNAMIC, g->f.ui->height + 6.0f, 2, r);
    gw_label(ctx, k, g->f.ui, GW_DIM, NK_TEXT_LEFT);
    gw_label(ctx, v, g->f.ui, GW_TEXT, NK_TEXT_LEFT);
}

static void hhmm(gm_str *s, const char *h, const char *mi)
{
    gm_str_fmt(s, T(gui_map_plan_duration), h[0] ? h : "0", mi[0] ? mi : "0");
}

static void draw_plan(gui_map *g, struct nk_context *ctx, uint64_t session)
{
    gm_plan *p = gm_plan_find(g->m, session);
    char z[200];
    gm_str s;
    static const float head[] = {0.7f, 0.3f};
    gw_space(ctx, 6.0f);
    nk_layout_row(ctx, NK_DYNAMIC, 22.0f, 2, head);
    gw_label(ctx, T(gui_map_plan_title), g->f.small, GW_FAINT, NK_TEXT_LEFT);
    if (gw_button_flat(ctx, T(gui_map_plan_refresh), GW_ACCENT) && g->s != NULL)
        (void)gs_query_plan(g->s, session);
    if (p == NULL || p->state == GM_PLAN_NONE) {
        gw_wrapped(ctx, T(gui_map_plan_not_asked), g->f.ui, GW_FAINT);
        return;
    }
    if (p->state == GM_PLAN_ASKED) {
        gw_wrapped(ctx, T(gui_map_plan_asking), g->f.ui, GW_FAINT);
        return;
    }
    if (p->state == GM_PLAN_MISSING) {
        gw_wrapped(ctx, T(gui_map_plan_missing), g->f.ui, GW_FAINT);
        return;
    }
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, p->dep[0] ? p->dep : "?");
    gm_str_puts(&s, "  \xe2\x86\x92  ");
    gm_str_puts(&s, p->dest[0] ? p->dest : "?");
    nk_layout_row_dynamic(ctx, g->f.title->height + 8.0f, 1);
    gw_label(ctx, z, g->f.title, GW_TEXT, NK_TEXT_LEFT);
    if (p->alternate[0]) {
        gm_str_init(&s, z, sizeof z);
        gm_str_fmt(&s, T(gui_map_plan_alternate), p->alternate);
        nk_layout_row_dynamic(ctx, g->f.small->height + 4.0f, 1);
        gw_label(ctx, z, g->f.small, GW_DIM, NK_TEXT_LEFT);
    }
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, p->rules[0] == 'I' ? "IFR" : p->rules[0] == 'V' ? "VFR" : p->rules);
    kv(g, ctx, T(gui_map_plan_rules), z);
    kv(g, ctx, T(gui_map_plan_aircraft), p->aircraft[0] ? p->aircraft : "\xe2\x80\x93");
    gm_str_init(&s, z, sizeof z);
    gm_str_fmt(&s, T(gui_map_plan_cruise_value), p->alt, p->tas);
    kv(g, ctx, T(gui_map_plan_cruise), z);
    gm_str_init(&s, z, sizeof z);
    if (p->act_dep_time[0])
        gm_str_fmt(&s, T(gui_map_plan_departure_off), p->dep_time[0] ? p->dep_time : "\xe2\x80\x93", p->act_dep_time);
    else
        gm_str_puts(&s, p->dep_time[0] ? p->dep_time : "\xe2\x80\x93");
    kv(g, ctx, T(gui_map_plan_departure), z);
    gm_str_init(&s, z, sizeof z);
    hhmm(&s, p->hrs_enroute, p->min_enroute);
    kv(g, ctx, T(gui_map_plan_en_route), z);
    gm_str_init(&s, z, sizeof z);
    hhmm(&s, p->hrs_fuel, p->min_fuel);
    kv(g, ctx, T(gui_map_plan_fuel), z);
    gw_space(ctx, 2.0f);
    nk_layout_row_dynamic(ctx, g->f.small->height + 4.0f, 1);
    gw_label(ctx, T(gui_map_plan_route), g->f.small, GW_DIM, NK_TEXT_LEFT);
    gw_wrapped(ctx, p->route[0] ? p->route : "\xe2\x80\x93", g->f.mono, GW_TEXT);
    if (p->remarks[0]) {
        nk_layout_row_dynamic(ctx, g->f.small->height + 4.0f, 1);
        gw_label(ctx, T(gui_map_plan_remarks), g->f.small, GW_DIM, NK_TEXT_LEFT);
        gw_wrapped(ctx, p->remarks, g->f.ui, GW_DIM);
    }
}

static void draw_card(gui_map *g, struct nk_context *ctx, struct nk_rect r)
{
    gm_model *m = g->m;
    gm_traffic *t = gm_find(m, m->selected);
    gw_push_bg(ctx, GW_CARD);
    nk_style_push_vec2(ctx, &ctx->style.window.padding, nk_vec2(14, 12));
    nk_style_push_float(ctx, &ctx->style.window.rounding, 8.0f);
    nk_window_set_bounds(ctx, "selected", r);
    if (nk_begin(ctx, "selected", r, NK_WINDOW_BORDER)) {
        char z[256], n1[24], n2[24];
        gm_str s;
        float cw = nk_window_get_content_region(ctx).w;
        nk_layout_row_begin(ctx, NK_STATIC, 30.0f, 2);
        nk_layout_row_push(ctx, cw - 36.0f - ctx->style.window.spacing.x);
        if (t == NULL) {
            gm_str_init(&s, z, sizeof z);
            gm_name_of(m, m->selected, &s);
            gw_label(ctx, z, g->f.title, GW_DIM, NK_TEXT_LEFT);
        } else {
            gw_label(ctx, t->label, g->f.title, traffic_color(g, t), NK_TEXT_LEFT);
        }
        nk_layout_row_push(ctx, 30.0f);
        if (gw_button_flat(ctx, "\xc3\x97", GW_DIM))
            gui_map_select(g, 0);
        nk_layout_row_end(ctx);
        if (t == NULL) {
            gw_wrapped(ctx, T(gui_map_card_gone), g->f.ui, GW_FAINT);
        } else {
            static const float btn[] = {0.33f, 0.34f, 0.33f};
            gm_str_init(&s, z, sizeof z);
            gm_str_puts(&s, t->kind == V2_ROLE_ATC ? facility_name(t->facility) : kind_name(t->kind));
            if (t->kind == V2_ROLE_PILOT && t->aircraft[0]) {
                gm_str_puts(&s, "  \xc2\xb7  ");
                gm_str_puts(&s, t->aircraft);
            }
            if (t->real_name[0]) {
                gm_str_puts(&s, "  \xc2\xb7  ");
                gm_str_puts(&s, t->real_name);
            }
            gw_wrapped(ctx, z, g->f.ui, GW_DIM);
            gw_space(ctx, 2.0f);
            nk_layout_row(ctx, NK_DYNAMIC, 28.0f, 3, btn);
            if (gw_button(ctx, T(gui_map_card_centre), t->have_pose))
                centre_on(g, t->session);
            {
                struct nk_style_button b = ctx->style.button;
                if (g->follow) {
                    b.normal = b.hover = nk_style_item_color(GW_ACCENT_DIM);
                    b.border_color = GW_ACCENT;
                }
                if (nk_widget_is_hovered(ctx))
                    nk_tooltip(ctx, T(gui_map_card_follow_tip));
                if (nk_button_label_styled(ctx, &b, g->follow ? T(gui_map_card_following) : T(gui_map_card_follow)))
                    g->follow = !g->follow;
            }
            if (gw_button(ctx, T(gui_map_card_message), 1))
                open_private(g, t->session);
            gw_space(ctx, 6.0f);
            if (t->kind == V2_ROLE_PILOT && t->have_pose) {
                gm_str_init(&s, z, sizeof z);
                if (t->on_ground)
                    gm_str_fmt(&s, T(gui_map_card_altitude_ground), whole(n1, t->alt_ft));
                else {
                    gm_str q;
                    gm_str_init(&q, n2, sizeof n2);
                    fmt_alt(&q, t);
                    gm_str_fmt(&s, T(gui_map_card_altitude_value), whole(n1, t->alt_ft), n2);
                }
                kv(g, ctx, T(gui_map_card_altitude), z);
                gm_str_init(&s, z, sizeof z);
                gm_str_fmt(&s, T(gui_map_card_vertical_value), whole(n1, t->vs_fpm));
                kv(g, ctx, T(gui_map_card_vertical), z);
                gm_str_init(&s, z, sizeof z);
                gm_str_fmt(&s, T(gui_map_card_speed_value), whole(n1, t->gs_kt < 0 ? 0 : t->gs_kt));
                kv(g, ctx, T(gui_map_card_speed), z);
                gm_str_init(&s, z, sizeof z);
                gm_str_fmt(&s, T(gui_map_card_direction_value), bearing(n1, t->trk_deg), bearing(n2, t->hdg_deg));
                kv(g, ctx, T(gui_map_card_direction), z);
                gm_str_init(&s, n1, sizeof n1);
                fmt_squawk(&s, t->squawk);
                gm_str_init(&s, z, sizeof z);
                gm_str_fmt(&s, t->xpdr_mode == V2_XPDR_IDENT    ? T(gui_map_card_squawk_ident)
                               : t->xpdr_mode == V2_XPDR_MODE_C ? T(gui_map_card_squawk_mode_c)
                                                                : T(gui_map_card_squawk_standby), n1);
                kv(g, ctx, T(gui_map_card_squawk), z);
            }
            if (t->kind == V2_ROLE_ATC) {
                unsigned k;
                gm_str_init(&s, z, sizeof z);
                for (k = 0; k < t->nfreq; k++) {
                    if (k)
                        gm_str_puts(&s, ", ");
                    gm_fmt_freq(&s, t->freq_khz[k]);
                }
                kv(g, ctx, T(gui_map_card_frequencies), t->nfreq ? z : "\xe2\x80\x93");
                gm_str_init(&s, z, sizeof z);
                gm_str_fmt(&s, T(gui_map_card_visibility_value), whole(n1, (double)t->range_nm));
                kv(g, ctx, T(gui_map_card_visibility), z);
            }
            if (t->have_pose) {
                gm_str_init(&s, z, sizeof z);
                fmt_latlon(&s, t->lat, t->lon, 4);
                kv(g, ctx, T(gui_map_card_position), z);
            }
            gm_str_init(&s, n1, sizeof n1);
            if (t->cid)
                gm_str_u64(&s, t->cid);
            else
                gm_str_puts(&s, "\xe2\x80\x93");
            gm_str_init(&s, z, sizeof z);
            gm_str_fmt(&s, T(gui_map_card_cid_value), n1, (int)t->rating);
            kv(g, ctx, T(gui_map_card_cid), z);
            if (t->kind == V2_ROLE_PILOT)
                draw_plan(g, ctx, t->session);
        }
    }
    nk_end(ctx);
    nk_style_pop_float(ctx);
    nk_style_pop_vec2(ctx);
    gw_pop_bg(ctx);
}

/* ---- the connection card -------------------------------------------------------------- */

static void draw_conn(gui_map *g, struct nk_context *ctx, struct nk_rect r)
{
    gw_push_bg(ctx, GW_CARD);
    nk_style_push_vec2(ctx, &ctx->style.window.padding, nk_vec2(20, 16));
    nk_style_push_float(ctx, &ctx->style.window.rounding, 10.0f);
    nk_window_set_bounds(ctx, "connection", r);
    if (nk_begin(ctx, "connection", r, NK_WINDOW_BORDER | NK_WINDOW_NO_SCROLLBAR)) {
        static const float btn[] = {0.5f, 0.5f};
        const char *why = g->m->st.reason[0] ? g->m->st.reason : T(gui_map_ended_no_reason);
        nk_layout_row_dynamic(ctx, 30.0f, 1);
        gw_label(ctx, g->m->st.state == GM_FAILED ? T(gui_map_ended_failed) : T(gui_map_ended_title), g->f.title, GW_TEXT,
                 NK_TEXT_LEFT);
        gw_wrapped(ctx, why, g->f.ui, GW_DIM);
        if (g->m->st.need_password)
            gw_wrapped(ctx, T(gui_map_ended_password), g->f.ui, GW_DIM);
        gw_space(ctx, 4.0f);
        nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 2, btn);
        if (gw_button_primary(ctx, T(gui_map_ended_retry), 1))
            g->request = GUI_MREQ_RETRY;
        if (gw_button(ctx, T(gui_map_ended_close), 1))
            g->request = GUI_MREQ_CLOSE;
    }
    nk_end(ctx);
    nk_style_pop_float(ctx);
    nk_style_pop_vec2(ctx);
    gw_pop_bg(ctx);
}

/* ---- chat and log --------------------------------------------------------------------- */

static void draw_comms(gui_map *g, struct nk_context *ctx, struct nk_rect r)
{
    gm_model *m = g->m;
    gw_push_bg(ctx, GW_PANEL);
    nk_style_push_vec2(ctx, &ctx->style.window.padding, nk_vec2(10, 6));
    nk_window_set_bounds(ctx, "comms", r);
    if (nk_begin(ctx, "comms", r, NK_WINDOW_NO_SCROLLBAR)) {
        struct nk_rect cr = nk_window_get_content_region(ctx);
        float sp = ctx->style.window.spacing.x, used = 0.0f, avail = cr.w - 36.0f - 2.0f * sp, h;
        int k, ntabs = 0, active = m->active_ch;
        char titles[GM_CHANNELS][48];
        float tw[GM_CHANNELS];
        const struct nk_user_font *small = g->f.small;

        for (k = 0; k < GM_CHANNELS; k++) {
            gm_str s;
            if (!m->ch[k].used)
                continue;
            gm_str_init(&s, titles[k], sizeof titles[k]);
            gm_str_puts(&s, m->ch[k].title);
            tw[k] = gw_text_w(g->f.ui, titles[k]) + 24.0f +
                    (m->ch[k].unread && (k != active || g->show_log) ? 32.0f : 0.0f);
            ntabs++;
        }
        nk_layout_row_begin(ctx, NK_STATIC, 30.0f, ntabs + 3);
        for (k = 0; k < GM_CHANNELS; k++) {
            float w;
            int on;
            if (!m->ch[k].used)
                continue;
            w = tw[k];
            if (used + w > avail - 60.0f)
                w = avail - 60.0f - used > 40.0f ? avail - 60.0f - used : 40.0f;
            used += w + sp;
            nk_layout_row_push(ctx, w);
            on = k == active && !g->show_log;
            if (gw_tab(ctx, titles[k], on, on ? 0u : m->ch[k].unread, small)) {
                gm_chat_open(m, k);
                g->show_log = 0;
                g->panel_closed = 0;
            }
        }
        nk_layout_row_push(ctx, 56.0f);
        used += 56.0f + sp;
        if (gw_tab(ctx, T(gui_map_chat_log), g->show_log, 0u, small)) {
            g->show_log = 1;
            g->panel_closed = 0;
        }
        nk_layout_row_push(ctx, avail - used > 1.0f ? avail - used : 1.0f);
        gw_skip(ctx, 1);
        nk_layout_row_push(ctx, 30.0f);
        if (nk_widget_is_hovered(ctx))
            nk_tooltip(ctx, g->panel_closed ? T(gui_map_chat_show) : T(gui_map_chat_hide));
        if (gw_button_flat(ctx, g->panel_closed ? "\xe2\x96\xb2" : "\xe2\x96\xbc", GW_DIM))
            g->panel_closed = !g->panel_closed;
        nk_layout_row_end(ctx);

        if (!g->panel_closed && g->show_log) {
            unsigned count = m->log_count;
            int to_end = count != g->log_seen || count == GM_LOG_LINES;
            g->log_seen = count;
            h = cr.y + cr.h - ctx->current->layout->at_y - ctx->current->layout->row.height - 2.0f * sp;
            text_pane(g, ctx, "log-lines", h < 30.0f ? 30.0f : h, count, log_line, &g->log_x, &g->log_y, to_end,
                      T(gui_map_chat_log_empty));
        } else if (!g->panel_closed) {
            const gm_channel *ac = &m->ch[m->active_ch];
            unsigned count = ac->count;
            int to_end = count != g->chat_seen || g->chat_shown != m->active_ch, ro = ac->kind == GM_CH_SERVER;
            char hint[128];
            gm_str s;
            nk_flags fl;
            g->chat_seen = count;
            g->chat_shown = m->active_ch;
            h = cr.y + cr.h - ctx->current->layout->at_y - ctx->current->layout->row.height - GW_ROW - 3.0f * sp;
            text_pane(g, ctx, "chat-lines", h < 30.0f ? 30.0f : h, count, chat_line, &g->chat_x, &g->chat_y, to_end,
                      ro ? T(gui_map_chat_server_empty) : T(gui_map_chat_empty));
            if (ac->unread)
                gm_chat_open(m, m->active_ch);
            gm_str_init(&s, hint, sizeof hint);
            switch (ac->kind) {
            case GM_CH_SERVER: gm_str_puts(&s, T(gui_map_chat_hint_server)); break;
            case GM_CH_PRIVATE:
            case GM_CH_FREQ: gm_str_fmt(&s, T(gui_map_chat_hint), ac->title); break;
            case GM_CH_BROADCAST: gm_str_puts(&s, T(gui_map_chat_hint_broadcast)); break;
            case GM_CH_ATC: gm_str_puts(&s, T(gui_map_chat_hint_atc)); break;
            default: gm_str_puts(&s, T(gui_map_chat_hint_nearby)); break;
            }
            nk_layout_row_begin(ctx, NK_STATIC, GW_ROW, 5);
            nk_layout_row_push(ctx, cr.w - 70.0f - 12.0f - 96.0f - 64.0f - 4.0f * sp);
            fl = gw_edit(ctx, g->chat, (int)sizeof g->chat, nk_filter_default, hint, NK_EDIT_SIG_ENTER);
            nk_layout_row_push(ctx, 70.0f);
            if ((gw_button_primary(ctx, T(gui_map_chat_send), !ro && g->chat[0]) || (fl & NK_EDIT_COMMITED)) && g->chat[0]) {
                if (ro)
                    gm_log(m, 0, 1, T(gui_map_chat_read_only));
                else if (g->s != NULL && gs_send_text(g->s, m->active_ch, g->chat) == 0)
                    g->chat[0] = '\0';
                else
                    gm_log(m, 0, 1, T(gui_map_chat_offline));
            }
            nk_layout_row_push(ctx, 12.0f);
            gw_skip(ctx, 1);
            nk_layout_row_push(ctx, 96.0f);
            fl = gw_edit(ctx, g->tune, (int)sizeof g->tune, gw_filter_freq, "122.800", NK_EDIT_SIG_ENTER);
            nk_layout_row_push(ctx, 64.0f);
            if (nk_widget_is_hovered(ctx))
                nk_tooltip(ctx, T(gui_map_chat_tune_tip));
            if (gw_button(ctx, T(gui_map_chat_tune), 1) || (fl & NK_EDIT_COMMITED)) {
                uint32_t khz;
                if (gm_parse_freq(g->tune, &khz) == 0) {
                    int ch = gm_chat_channel(m, GM_CH_FREQ, 0, khz);
                    if (ch >= 0)
                        gm_chat_open(m, ch);
                    g->tune[0] = '\0';
                } else if (g->tune[0]) {
                    gm_log(m, 0, 1, T(gui_map_chat_bad_frequency));
                }
            }
            nk_layout_row_end(ctx);
        }
    }
    nk_end(ctx);
    nk_style_pop_vec2(ctx);
    gw_pop_bg(ctx);
}

/* ---- the footer ----------------------------------------------------------------------- */

#define DOT "   \xc2\xb7   " /* between two facts */

static void draw_footer(gui_map *g, struct nk_context *ctx, struct nk_rect r)
{
    const gm_status *st = &g->m->st;
    gw_push_bg(ctx, GW_PANEL);
    nk_style_push_vec2(ctx, &ctx->style.window.padding, nk_vec2(14, 4));
    nk_window_set_bounds(ctx, "footer", r);
    if (nk_begin(ctx, "footer", r, NK_WINDOW_NO_SCROLLBAR)) {
        char z[512], right[128];
        gm_str s;
        size_t i, shown = 0;
        char n1[24], n2[24];
        static const float cols[] = {0.75f, 0.25f};
        gm_str_init(&s, z, sizeof z);
        if (g->s != NULL && st->state == GM_ONLINE) {
            gm_str_puts(&s, st->auth == V2_AUTH_DEVICE ? T(gui_map_foot_with_key) : T(gui_map_foot_with_password));
            if (st->have_rtt) {
                gm_str_puts(&s, DOT);
                gm_str_fmt(&s, T(gui_map_foot_link), fixed(n1, st->rtt_ms, st->rtt_ms < 10.0 ? 1 : 0), fixed(n2, st->loss_pct, 1));
            }
        } else if (g->s != NULL) {
            gm_str_puts(&s, st->reason[0] ? st->reason : T(gui_map_foot_connecting));
        } else {
            gm_str_puts(&s, st->reason[0] ? st->reason : T(gui_map_foot_not_connected));
        }
        if (g->s != NULL && st->p2p_mode != V2_P2P_OFF) {
            gm_str_puts(&s, DOT);
            if (st->p2p_offered == 0)
                gm_str_puts(&s, T(gui_map_foot_no_direct));
            else if (st->p2p_mode == V2_P2P_GROUP)
                gm_str_fmt(&s, TN(gui_map_foot_p2p_group, st->p2p_peers), (int)st->p2p_peers, (int)st->p2p_direct);
            else
                gm_str_fmt(&s, TN(gui_map_foot_p2p_nearby, st->p2p_peers), (int)st->p2p_peers, (int)st->p2p_direct);
        }
        if (st->resumes || st->failovers || st->drops) {
            char drops[64], resumed[64], failovers[64];
            (void)text_snprintf(drops, sizeof drops, TN(gui_map_foot_drops, st->drops), (int)st->drops);
            (void)text_snprintf(resumed, sizeof resumed, TN(gui_map_foot_resumed, st->resumes), (int)st->resumes);
            (void)text_snprintf(failovers, sizeof failovers, TN(gui_map_foot_failovers, st->failovers), (int)st->failovers);
            gm_str_puts(&s, DOT);
            gm_str_fmt(&s, T(gui_map_foot_breaks), drops, resumed, failovers);
        }
        for (i = 0; i < g->m->ntr; i++)
            shown += (size_t)g->m->tr[i].on_screen;
        gm_str_init(&s, right, sizeof right);
        gm_str_fmt(&s, TN(gui_map_foot_shown, shown), (int)shown);
        nk_layout_row(ctx, NK_DYNAMIC, r.h - 8.0f, 2, cols);
        gw_label(ctx, z, g->f.small, GW_DIM, NK_TEXT_LEFT);
        gw_label(ctx, right, g->f.small, GW_DIM, NK_TEXT_RIGHT);
    }
    nk_end(ctx);
    nk_style_pop_vec2(ctx);
    gw_pop_bg(ctx);
}

/* ---- the frame ------------------------------------------------------------------------ */

/* About how tall the selected aircraft's card is: no taller than that. */
static float card_height(const gui_map *g)
{
    const gm_traffic *t = gm_find(g->m, g->m->selected);
    float row = g->f.ui->height + 6.0f + 6.0f, h = 24.0f + 36.0f + 26.0f + 40.0f;
    gm_plan *p;
    if (t == NULL)
        return h + 30.0f;
    h += row * (t->kind == V2_ROLE_PILOT && t->have_pose ? 5.0f : 0.0f) + row * (t->kind == V2_ROLE_ATC ? 2.0f : 0.0f) +
         row * (t->have_pose ? 2.0f : 1.0f) + 12.0f;
    if (t->kind != V2_ROLE_PILOT)
        return h;
    p = gm_plan_find(g->m, t->session);
    h += 40.0f;
    if (p == NULL || p->state != GM_PLAN_HAVE)
        return h + 26.0f;
    h += 36.0f + (p->alternate[0] ? 20.0f : 0.0f) + 6.0f * row + 30.0f;
    h += (g->f.mono->height + 5.0f) * (1.0f + (float)(int)(gw_text_w(g->f.mono, p->route) * 1.1f / 260.0f));
    if (p->remarks[0])
        h += 24.0f + (g->f.ui->height + 5.0f) * (1.0f + (float)(int)(gw_text_w(g->f.ui, p->remarks) * 1.1f / 260.0f));
    return h;
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* In place of the whole map. */
static void draw_slow(gui_map *g, struct nk_context *ctx, float w, float h)
{
    struct nk_rect r = nk_rect(0, 0, w, h);
    gw_push_bg(ctx, GW_BG);
    nk_style_push_vec2(ctx, &ctx->style.window.padding, nk_vec2(w > 560.0f ? (w - 480.0f) / 2.0f : 40.0f, 0));
    nk_window_set_bounds(ctx, "slow", r);
    if (nk_begin(ctx, "slow", r, NK_WINDOW_NO_SCROLLBAR)) {
        gw_space(ctx, clampf(h / 2.0f - 120.0f, 12.0f, 1e6f));
        nk_layout_row_dynamic(ctx, 30.0f, 1);
        gw_label(ctx, T(gui_map_slow_title), g->f.title, GW_TEXT, NK_TEXT_LEFT);
        gw_wrapped(ctx, T(gui_map_slow_driver), g->f.ui, GW_DIM);
        gw_space(ctx, 6.0f);
        gw_wrapped(ctx, T(gui_map_slow_not_needed), g->f.ui, GW_DIM);
        gw_space(ctx, 10.0f);
        nk_layout_row_static(ctx, GW_ROW, 160, 1);
        if (gw_button(ctx, T(gui_map_slow_close), 1))
            g->request = GUI_MREQ_CLOSE;
    }
    nk_end(ctx);
    nk_style_pop_vec2(ctx);
    gw_pop_bg(ctx);
}

void gui_map_draw(gui_map *g, struct nk_context *ctx, float w, float h)
{
    float side = clampf(w * 0.24f, 270.0f, 360.0f), mw = w - side;
    float ph = g->panel_closed ? TABS_H + 12.0f : clampf(h * 0.28f, 180.0f, 290.0f);
    float mh = h - TOP_H - FOOT_H - ph;
    struct nk_rect map, card, zoom, conn;
    int show_conn = g->s == NULL;
    if (g->slow) {
        draw_slow(g, ctx, w, h);
        return;
    }
    if (mh < 120.0f) {
        ph -= 120.0f - mh;
        mh = 120.0f;
        if (ph < TABS_H + 12.0f)
            ph = TABS_H + 12.0f;
    }
    map = nk_rect(0, TOP_H, mw, mh);
    card = nk_rect(map.x + 12.0f, map.y + 12.0f, 300.0f, clampf(card_height(g), 100.0f, mh - 24.0f));
    zoom = nk_rect(map.x + mw - 12.0f - 34.0f, map.y + mh - 12.0f - 68.0f, 34.0f, 68.0f);
    conn = nk_rect(map.x + (mw - 400.0f) / 2.0f, map.y + clampf((mh - 190.0f) / 2.0f, 12.0f, 1e6f), 400.0f, 190.0f);
    g->nblocked = 0;
    block(g, zoom);
    if (g->m->selected)
        block(g, card);
    if (show_conn)
        block(g, conn);

    draw_map(g, ctx, map);
    draw_top(g, ctx, nk_rect(0, 0, w, TOP_H));
    draw_list(g, ctx, nk_rect(mw, TOP_H, side, h - TOP_H - FOOT_H));
    draw_comms(g, ctx, nk_rect(0, TOP_H + mh, mw, ph));
    draw_footer(g, ctx, nk_rect(0, h - FOOT_H, w, FOOT_H));
    if (g->m->selected)
        draw_card(g, ctx, card);
    if (show_conn)
        draw_conn(g, ctx, conn);
}

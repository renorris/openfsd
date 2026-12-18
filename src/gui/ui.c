/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's screens (ui.h). Layout, in logical units:
 *
 *   +--------------------------------------+------------+
 *   | map                                  | traffic    |
 *   |                                      |            |
 *   |                                      +------------+
 *   +------------------------+-------------+ selected   |
 *   | chat                   | log         |            |
 *   +------------------------+-------------+------------+
 *   | status bar                                        |
 *   +---------------------------------------------------+
 *
 * The map is drawn on a Nuklear canvas: lat/lon grid, range rings around
 * the centre, aircraft with a one-minute track vector and a data block
 * (label, altitude, ground speed, type) placed by gm_place_labels.
 */
#include "gui/ui.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/center.h"
#include "crypto/crypto.h"
#include "gui/settings.h"

#define DEG (3.14159265358979323846 / 180.0)
#define ROW 22.0f      /* a row of widgets */
#define LINE 15.0f     /* a line of text in a list */
#define MAX_LABELS 400 /* data blocks placed per frame */

/* ---- colours -------------------------------------------------------------------------- */

static const struct nk_color C_MAP = {14, 22, 30, 255};
static const struct nk_color C_GRID = {36, 50, 64, 255};
static const struct nk_color C_GRID_TEXT = {84, 104, 124, 255};
static const struct nk_color C_RING = {40, 66, 56, 255};
static const struct nk_color C_RING_TEXT = {74, 112, 92, 255};
static const struct nk_color C_AIR = {112, 222, 132, 255};
static const struct nk_color C_GROUND = {150, 160, 170, 255};
static const struct nk_color C_ATC = {110, 172, 255, 255};
static const struct nk_color C_OBS = {176, 176, 176, 255};
static const struct nk_color C_SEL = {255, 206, 84, 255};
static const struct nk_color C_LABEL_BG = {14, 22, 30, 200};
static const struct nk_color C_TEXT = {210, 216, 222, 255};
static const struct nk_color C_DIM = {130, 140, 150, 255};
static const struct nk_color C_OUT = {150, 200, 255, 255};
static const struct nk_color C_OK = {112, 222, 132, 255};
static const struct nk_color C_WARN = {255, 196, 84, 255};
static const struct nk_color C_ERR = {255, 110, 100, 255};

void gui_style(struct nk_context *ctx)
{
    struct nk_color t[NK_COLOR_COUNT];
    int i;
    for (i = 0; i < NK_COLOR_COUNT; i++)
        t[i] = nk_rgba(40, 48, 58, 255);
    t[NK_COLOR_TEXT] = C_TEXT;
    t[NK_COLOR_WINDOW] = nk_rgba(24, 30, 38, 255);
    t[NK_COLOR_HEADER] = nk_rgba(34, 42, 52, 255);
    t[NK_COLOR_BORDER] = nk_rgba(52, 62, 74, 255);
    t[NK_COLOR_BUTTON] = nk_rgba(44, 56, 70, 255);
    t[NK_COLOR_BUTTON_HOVER] = nk_rgba(56, 72, 90, 255);
    t[NK_COLOR_BUTTON_ACTIVE] = nk_rgba(66, 86, 108, 255);
    t[NK_COLOR_TOGGLE] = nk_rgba(44, 56, 70, 255);
    t[NK_COLOR_TOGGLE_HOVER] = nk_rgba(56, 72, 90, 255);
    t[NK_COLOR_TOGGLE_CURSOR] = nk_rgba(110, 172, 255, 255);
    t[NK_COLOR_SELECT] = nk_rgba(24, 30, 38, 255);
    t[NK_COLOR_SELECT_ACTIVE] = nk_rgba(60, 78, 100, 255);
    t[NK_COLOR_EDIT] = nk_rgba(16, 20, 26, 255);
    t[NK_COLOR_EDIT_CURSOR] = C_TEXT;
    t[NK_COLOR_COMBO] = nk_rgba(44, 56, 70, 255);
    t[NK_COLOR_SCROLLBAR] = nk_rgba(24, 30, 38, 255);
    t[NK_COLOR_SCROLLBAR_CURSOR] = nk_rgba(56, 68, 82, 255);
    t[NK_COLOR_SCROLLBAR_CURSOR_HOVER] = nk_rgba(70, 84, 100, 255);
    t[NK_COLOR_SCROLLBAR_CURSOR_ACTIVE] = nk_rgba(84, 100, 118, 255);
    t[NK_COLOR_TAB_HEADER] = nk_rgba(34, 42, 52, 255);
    nk_style_from_table(ctx, t);
    ctx->style.window.padding = nk_vec2(6, 4);
    ctx->style.window.spacing = nk_vec2(4, 3);
    ctx->style.window.group_padding = nk_vec2(4, 2);
    ctx->style.window.header.padding = nk_vec2(6, 3);
    ctx->style.window.scrollbar_size = nk_vec2(8, 8);
    ctx->style.button.rounding = 2;
    ctx->style.edit.rounding = 2;
}

/* ---- helpers -------------------------------------------------------------------------- */

static float text_w_font(const struct nk_user_font *f, const char *z)
{
    return f->width(f->userdata, f->height, z, (int)strlen(z));
}

static float text_w(const struct nk_context *ctx, const char *z) { return text_w_font(ctx->style.font, z); }

static void copy_z(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap)
        n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int in_rect(struct nk_rect r, float x, float y)
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

static nk_bool filter_label(const struct nk_text_edit *box, nk_rune r)
{
    (void)box;
    return (r >= 'A' && r <= 'Z') || (r >= 'a' && r <= 'z') || (r >= '0' && r <= '9') || r == '_' || r == '-';
}

static nk_bool filter_freq(const struct nk_text_edit *box, nk_rune r)
{
    (void)box;
    return (r >= '0' && r <= '9') || r == '.';
}

static void upper(char *z)
{
    for (; *z; z++)
        if (*z >= 'a' && *z <= 'z')
            *z = (char)(*z - 'a' + 'A');
}

static void fmt_alt(gm_str *s, const gm_traffic *t)
{
    double a = t->alt_ft < 0 ? 0 : t->alt_ft;
    if (t->on_ground) {
        gm_str_puts(s, "GND");
        return;
    }
    if (a >= 18000.0) {
        gm_str_puts(s, "FL");
        gm_str_zpad(s, (uint64_t)((a + 50.0) / 100.0), 3);
    } else {
        gm_str_puts(s, "A");
        gm_str_zpad(s, (uint64_t)((a + 50.0) / 100.0), 3);
    }
}

static void fmt_latlon(gm_str *s, double lat, double lon)
{
    gm_str_fixed(s, fabs(lat), 4);
    gm_str_putc(s, lat < 0 ? 'S' : 'N');
    gm_str_putc(s, ' ');
    gm_str_fixed(s, fabs(lon), 4);
    gm_str_putc(s, lon < 0 ? 'W' : 'E');
}

static const char *facility_name(uint8_t f)
{
    static const char *const names[] = {"OBS", "FSS", "DEL", "GND", "TWR", "APP", "CTR"};
    return f < sizeof names / sizeof names[0] ? names[f] : "?";
}

static const char *kind_name(uint8_t k)
{
    return k == V2_ROLE_PILOT ? "pilot" : k == V2_ROLE_ATC ? "controller" : k == V2_ROLE_OBSERVER ? "observer" : "?";
}

static struct nk_color traffic_color(const gui *g, const gm_traffic *t)
{
    if (t->session == g->m->selected)
        return C_SEL;
    if (t->kind == V2_ROLE_ATC)
        return C_ATC;
    if (t->kind != V2_ROLE_PILOT)
        return C_OBS;
    return t->on_ground ? C_GROUND : C_AIR;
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
        gm_str_putc(&s, t->vs_fpm > 300.0 ? '^' : t->vs_fpm < -300.0 ? 'v' : ' ');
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

void gui_init(gui *g, gm_model *m)
{
    memset(g, 0, sizeof *g);
    g->m = m;
    g->chat_shown = -1;
    gm_view_init(&g->v, OPENFSD_CENTER_LAT, OPENFSD_CENTER_LON, 60.0, 800.0f, 600.0f);
}

void gui_free(gui *g)
{
    crypto_wipe_mem(g->form.password, sizeof g->form.password);
    free(g->lab);
    free(g->lab_session);
    g->lab = NULL;
    g->lab_session = NULL;
}

void gui_select(gui *g, uint64_t session)
{
    gm_traffic *t;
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

static void open_private(gui *g, uint64_t session)
{
    int ch = gm_chat_channel(g->m, GM_CH_PRIVATE, session, 0);
    if (ch >= 0)
        gm_chat_open(g->m, ch);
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
static int grid_line(gui *g, struct nk_command_buffer *cv, struct nk_rect b, int along, double fixed, double a0,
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
        if (in_rect(b, x, y)) {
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

static void draw_grid(gui *g, struct nk_command_buffer *cv, struct nk_rect b, const struct nk_user_font *f)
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
            nk_draw_text(cv, nk_rect(lx + 3, ly - f->height - 3, 80, f->height + 2), z, (int)s.n, f, C_MAP,
                         C_GRID_TEXT);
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
            nk_draw_text(cv, nk_rect(lx + 3, ly - f->height - 1, 80, f->height + 2), z, (int)s.n, f, C_MAP,
                         C_GRID_TEXT);
        }
    }
}

static void draw_rings(gui *g, struct nk_command_buffer *cv, struct nk_rect b, const struct nk_user_font *f)
{
    double step = gm_ring_step_nm(&g->v), r = gm_view_radius_nm(&g->v), d;
    float cx = b.x + b.w / 2.0f, cy = b.y + b.h / 2.0f;
    int n = 0;
    for (d = step; d <= r * 1.05 && n < 60; d += step, n++) {
        float rp = (float)(d * g->v.ppnm);
        char z[24];
        gm_str s;
        nk_stroke_circle(cv, nk_rect(cx - rp, cy - rp, 2 * rp, 2 * rp), 1.0f, C_RING);
        gm_str_init(&s, z, sizeof z);
        if (step < 1.0)
            gm_str_fixed(&s, d, 1);
        else
            gm_str_u64(&s, (uint64_t)(d + 0.5));
        gm_str_puts(&s, " nm");
        nk_draw_text(cv, nk_rect(cx + 3, cy - rp + 1, 70, f->height + 2), z, (int)s.n, f, C_MAP, C_RING_TEXT);
    }
    nk_stroke_line(cv, cx - 6, cy, cx + 6, cy, 1.0f, C_RING_TEXT);
    nk_stroke_line(cv, cx, cy - 6, cx, cy + 6, 1.0f, C_RING_TEXT);
}

static int reserve_labels(gui *g, size_t n)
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

static void draw_symbol(struct nk_command_buffer *cv, const gm_traffic *t, float x, float y, struct nk_color c)
{
    if (t->kind == V2_ROLE_ATC) {
        nk_stroke_circle(cv, nk_rect(x - 5, y - 5, 10, 10), 1.5f, c);
        nk_fill_circle(cv, nk_rect(x - 1.5f, y - 1.5f, 3, 3), c);
    } else if (t->kind != V2_ROLE_PILOT) {
        nk_stroke_line(cv, x - 4, y - 4, x + 4, y + 4, 1.5f, c);
        nk_stroke_line(cv, x - 4, y + 4, x + 4, y - 4, 1.5f, c);
    } else if (t->on_ground) {
        nk_stroke_rect(cv, nk_rect(x - 3, y - 3, 6, 6), 0, 1.0f, c);
    } else {
        /* a diamond, filled */
        nk_fill_triangle(cv, x, y - 5, x + 5, y, x - 5, y, c);
        nk_fill_triangle(cv, x - 5, y, x + 5, y, x, y + 5, c);
    }
}

static void draw_traffic(gui *g, struct nk_command_buffer *cv, struct nk_rect b, const struct nk_user_font *f)
{
    gm_model *m = g->m;
    size_t i, n = 0;
    float lh = f->height + 1.0f;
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
                    float w = text_w_font(f, lines[k]);
                    if (w > l->w)
                        l->w = w;
                }
                l->w += 6.0f;
                l->h = (float)nl * lh + 2.0f;
                l->prev = t->label_slot;
                g->lab_session[g->nlab++] = t->session;
            }
    }
    gm_place_labels(g->lab, g->nlab, b.x, b.y, b.w, b.h, 6.0f, 5.0f);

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
                nk_stroke_line(cv, t->sx, t->sy, x2, y2, 1.0f, c);
        }
        draw_symbol(cv, t, t->sx, t->sy, c);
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
            nk_stroke_line(cv, t->sx + dx / d * 6.0f, t->sy + dy / d * 6.0f, nx, ny, 1.0f, nk_rgba(c.r, c.g, c.b, 140));
        nk_fill_rect(cv, nk_rect(l->lx, l->ly, l->w, l->h), 2, C_LABEL_BG);
        for (k = 0; k < nl; k++)
            nk_draw_text(cv, nk_rect(l->lx + 3, l->ly + 1 + (float)k * lh, l->w, lh), lines[k], (int)strlen(lines[k]),
                         f, C_LABEL_BG, k == 0 ? c : nk_rgba(c.r, c.g, c.b, 200));
    }
}

static uint64_t pick(gui *g, float x, float y)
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

static void map_input(gui *g, struct nk_context *ctx, struct nk_rect b, const struct nk_rect *blocked)
{
    struct nk_input *in = &ctx->input;
    struct nk_mouse_button *lb = &in->mouse.buttons[NK_BUTTON_LEFT];
    struct nk_mouse_button *rb = &in->mouse.buttons[NK_BUTTON_RIGHT];
    float mx = in->mouse.pos.x, my = in->mouse.pos.y;
    int hover = in_rect(b, mx, my) && (blocked == NULL || !in_rect(*blocked, mx, my));
    if (hover && in->mouse.scroll_delta.y != 0.0f) {
        gm_view_zoom(&g->v, pow(1.25, (double)in->mouse.scroll_delta.y), mx, my);
        in->mouse.scroll_delta = nk_vec2(0, 0);
    }
    if (lb->down && lb->clicked && in_rect(b, lb->clicked_pos.x, lb->clicked_pos.y) &&
        (blocked == NULL || !in_rect(*blocked, lb->clicked_pos.x, lb->clicked_pos.y))) {
        g->drag = 1;
        g->drag_moved = 0;
    }
    if (g->drag && lb->down && (in->mouse.delta.x != 0.0f || in->mouse.delta.y != 0.0f)) {
        gm_view_pan(&g->v, in->mouse.delta.x, in->mouse.delta.y);
        g->drag_moved += fabsf(in->mouse.delta.x) + fabsf(in->mouse.delta.y);
    }
    if (!lb->down && lb->clicked) {
        float x = lb->clicked_pos.x, y = lb->clicked_pos.y;
        int inside = in_rect(b, x, y) && (blocked == NULL || !in_rect(*blocked, x, y));
        if ((g->drag && g->drag_moved < 5.0f) || (!g->drag && inside))
            gui_select(g, pick(g, x, y));
        g->drag = 0;
    }
    if (!lb->down && !lb->clicked)
        g->drag = 0;
    /* right click: centre the map there */
    if (!rb->down && rb->clicked && in_rect(b, rb->clicked_pos.x, rb->clicked_pos.y) &&
        (blocked == NULL || !in_rect(*blocked, rb->clicked_pos.x, rb->clicked_pos.y)))
        gm_view_pan(&g->v, b.x + b.w / 2.0f - rb->clicked_pos.x, b.y + b.h / 2.0f - rb->clicked_pos.y);
}

static void draw_map(gui *g, struct nk_context *ctx, struct nk_rect r, const struct nk_rect *blocked)
{
    struct nk_command_buffer *cv;
    struct nk_rect b;
    const struct nk_user_font *f = ctx->style.font;
    nk_style_push_vec2(ctx, &ctx->style.window.padding, nk_vec2(0, 0));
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
        map_input(g, ctx, b, blocked);
        nk_fill_rect(cv, b, 0, C_MAP);
        nk_push_scissor(cv, b);
        draw_grid(g, cv, b, f);
        draw_rings(g, cv, b, f);
        draw_traffic(g, cv, b, f);
        {
            char z[96];
            gm_str s;
            size_t i, shown = 0;
            gm_str_init(&s, z, sizeof z);
            gm_str_puts(&s, "range ");
            gm_str_u64(&s, (uint64_t)(gm_view_range_nm(&g->v) + 0.5));
            gm_str_puts(&s, " nm   centre ");
            fmt_latlon(&s, g->v.lat0, g->v.lon0);
            nk_draw_text(cv, nk_rect(b.x + 6, b.y + 4, b.w, f->height + 2), z, (int)s.n, f, C_MAP, C_DIM);
            for (i = 0; i < g->m->ntr; i++)
                shown += (size_t)g->m->tr[i].on_screen;
            gm_str_init(&s, z, sizeof z);
            gm_str_u64(&s, (uint64_t)shown);
            gm_str_puts(&s, " on the map, ");
            gm_str_u64(&s, (uint64_t)g->m->ntr);
            gm_str_puts(&s, " in view");
            nk_draw_text(cv, nk_rect(b.x + b.w - text_w(ctx, z) - 8, b.y + 4, b.w, f->height + 2), z, (int)s.n, f,
                         C_MAP, C_DIM);
            if (in_rect(b, ctx->input.mouse.pos.x, ctx->input.mouse.pos.y)) {
                double la, lo;
                gm_unproject(&g->v, ctx->input.mouse.pos.x, ctx->input.mouse.pos.y, &la, &lo);
                gm_str_init(&s, z, sizeof z);
                fmt_latlon(&s, la, lo);
                gm_str_puts(&s, "   ");
                gm_str_u64(&s, (uint64_t)(gm_dist_nm(g->v.lat0, g->v.lon0, la, lo) + 0.5));
                gm_str_puts(&s, " nm from the centre");
                nk_draw_text(cv, nk_rect(b.x + 6, b.y + 6 + f->height, b.w, f->height + 2), z, (int)s.n, f, C_MAP,
                             C_DIM);
            }
            if (g->s != NULL && g->m->st.state != GM_ONLINE) {
                gm_str_init(&s, z, sizeof z);
                gm_str_puts(&s, g->m->st.state == GM_RECONNECTING ? "reconnecting to " : "connecting to ");
                gm_str_puts(&s, g->m->st.server);
                gm_str_puts(&s, " ...");
                nk_draw_text(cv, nk_rect(b.x + b.w / 2 - text_w(ctx, z) / 2, b.y + 30, b.w, f->height + 2), z,
                             (int)s.n, f, C_MAP, C_WARN);
            }
        }
    }
    nk_end(ctx);
    nk_style_pop_vec2(ctx);
}

/* ---- scrolling text ------------------------------------------------------------------- */

typedef int (*line_fn)(gui *g, unsigned i, char *out, size_t cap, struct nk_color *c);

static float wrap_rows(struct nk_context *ctx, const char *z, float avail)
{
    float w = text_w(ctx, z) * 1.12f; /* words wrap before the edge */
    float rows = avail > 20.0f ? ceilf(w / avail) : 1.0f;
    return rows < 1.0f ? 1.0f : rows;
}

/* count lines from fn in a bordered pane of height h; to_end: scroll to
 * the last line. */
static void text_pane(gui *g, struct nk_context *ctx, const char *id, float h, unsigned count, line_fn fn,
                      nk_uint *xo, nk_uint *yo, int to_end)
{
    char z[GM_TEXT_LEN + 64];
    struct nk_color c;
    struct nk_rect cr = nk_window_get_content_region(ctx);
    float avail = cr.w - 2.0f * ctx->style.window.group_padding.x - ctx->style.window.scrollbar_size.x - 6.0f;
    float sp = ctx->style.window.spacing.y, total = 0.0f;
    unsigned i;
    if (to_end) {
        for (i = 0; i < count; i++)
            if (fn(g, i, z, sizeof z, &c) == 0)
                total += wrap_rows(ctx, z, avail) * LINE + sp;
        total += 2.0f * ctx->style.window.group_padding.y + 4.0f;
        *yo = total > h - 6.0f ? (nk_uint)(total - (h - 6.0f)) : 0u;
    }
    nk_layout_row_dynamic(ctx, h, 1);
    if (nk_group_scrolled_offset_begin(ctx, xo, yo, id, NK_WINDOW_BORDER)) {
        for (i = 0; i < count; i++) {
            if (fn(g, i, z, sizeof z, &c) != 0)
                continue;
            nk_layout_row_dynamic(ctx, wrap_rows(ctx, z, avail) * LINE, 1);
            nk_label_colored_wrap(ctx, z, c);
        }
        nk_group_end(ctx);
    }
}

static int chat_line(gui *g, unsigned i, char *out, size_t cap, struct nk_color *c)
{
    const gm_line *l = gm_chat_line(g->m, g->m->active_ch, i);
    gm_str s;
    if (l == NULL)
        return -1;
    gm_str_init(&s, out, cap);
    if (l->who[0]) {
        gm_str_puts(&s, l->who);
        gm_str_puts(&s, ": ");
    }
    gm_str_puts(&s, l->text);
    *c = l->outgoing ? C_OUT : g->m->ch[g->m->active_ch].kind == GM_CH_SERVER ? C_WARN : C_TEXT;
    return 0;
}

static int log_line(gui *g, unsigned i, char *out, size_t cap, struct nk_color *c)
{
    const gm_logline *l = gm_log_at(g->m, i);
    if (l == NULL)
        return -1;
    copy_z(out, cap, l->text);
    *c = l->level >= 2 ? C_ERR : l->level == 1 ? C_WARN : C_DIM;
    return 0;
}

/* ---- traffic list --------------------------------------------------------------------- */

static void centre_on(gui *g, uint64_t session)
{
    gm_traffic *t = gm_find(g->m, session);
    if (t != NULL && t->have_pose) {
        g->v.lat0 = t->lat;
        g->v.lon0 = t->lon;
    }
}

static void draw_list(gui *g, struct nk_context *ctx, struct nk_rect r)
{
    static const float row3[] = {0.2f, 0.52f, 0.28f};
    static const float cols[] = {0.32f, 0.22f, 0.24f, 0.22f};
    gm_model *m = g->m;
    nk_window_set_bounds(ctx, "Traffic", r);
    if (nk_begin(ctx, "Traffic", r, NK_WINDOW_BORDER | NK_WINDOW_TITLE | NK_WINDOW_NO_SCROLLBAR)) {
        struct nk_rect cr = nk_window_get_content_region(ctx);
        float sp = ctx->style.window.spacing.y, used = 0.0f, rest;
        size_t cap = m->ntr ? m->ntr : 1u, n, i;
        size_t *idx = malloc(cap * sizeof *idx);
        char z[64];
        gm_str s;
        nk_flags fl;

        n = idx ? gm_filter(m, g->filter, idx, cap) : 0u;
        nk_layout_row(ctx, NK_DYNAMIC, ROW, 3, row3);
        nk_label_colored(ctx, "Filter", NK_TEXT_LEFT, C_DIM);
        nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD, g->filter, (int)sizeof g->filter, filter_label);
        gm_str_init(&s, z, sizeof z);
        gm_str_u64(&s, (uint64_t)n);
        gm_str_puts(&s, " of ");
        gm_str_u64(&s, (uint64_t)m->ntr);
        nk_label_colored(ctx, z, NK_TEXT_RIGHT, C_DIM);
        used += ROW + sp;

        nk_layout_row(ctx, NK_DYNAMIC, ROW, 3, row3);
        nk_label_colored(ctx, "Network", NK_TEXT_LEFT, C_DIM);
        fl = nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, g->search, (int)sizeof g->search,
                                            filter_label);
        if ((nk_button_label(ctx, "Search") || (fl & NK_EDIT_COMMITED)) && g->search[0] && g->s != NULL) {
            upper(g->search);
            (void)gs_search(g->s, g->search);
        }
        used += ROW + sp;

        if (m->search.state != GM_SEARCH_NONE) {
            size_t k, shown = m->search.count < 4 ? m->search.count : 4u;
            nk_layout_row_dynamic(ctx, LINE, 1);
            gm_str_init(&s, z, sizeof z);
            if (m->search.state == GM_SEARCH_PENDING) {
                gm_str_puts(&s, "searching the network for ");
                gm_str_puts(&s, m->search.label);
            } else {
                gm_str_u64(&s, (uint64_t)m->search.count);
                gm_str_puts(&s, m->search.count == 1 ? " match for " : " matches for ");
                gm_str_puts(&s, m->search.label);
                if (m->search.count)
                    gm_str_puts(&s, " (click: select or message)");
            }
            nk_label_colored(ctx, z, NK_TEXT_LEFT, C_DIM);
            used += LINE + sp;
            for (k = 0; k < shown; k++) {
                const gm_candidate *c = &m->search.c[k];
                gm_str_init(&s, z, sizeof z);
                gm_str_puts(&s, c->label);
                gm_str_puts(&s, "  ");
                gm_str_puts(&s, kind_name(c->kind));
                if (c->distance_dnm != 0xFFFFFFFFu) {
                    gm_str_puts(&s, "  ");
                    gm_str_u64(&s, (uint64_t)((c->distance_dnm + 5u) / 10u));
                    gm_str_puts(&s, " nm");
                }
                if (gm_find(m, c->session) == NULL)
                    gm_str_puts(&s, "  (not in view)");
                nk_layout_row_dynamic(ctx, LINE, 1);
                if (nk_select_label(ctx, z, NK_TEXT_LEFT, c->session == m->selected)) {
                    if (gm_find(m, c->session) != NULL) {
                        gui_select(g, c->session);
                        centre_on(g, c->session);
                    } else {
                        open_private(g, c->session);
                    }
                }
                used += LINE + sp;
            }
        }

        nk_layout_row(ctx, NK_DYNAMIC, LINE, 4, cols);
        nk_label_colored(ctx, "Callsign", NK_TEXT_LEFT, C_DIM);
        nk_label_colored(ctx, "Type", NK_TEXT_LEFT, C_DIM);
        nk_label_colored(ctx, "Alt", NK_TEXT_LEFT, C_DIM);
        nk_label_colored(ctx, "GS", NK_TEXT_LEFT, C_DIM);
        used += LINE + sp;

        rest = cr.h - used - sp;
        if (rest < 40.0f)
            rest = 40.0f;
        nk_layout_row_dynamic(ctx, rest, 1);
        if (nk_group_begin(ctx, "traffic-list", NK_WINDOW_BORDER)) {
            for (i = 0; i < n; i++) {
                gm_traffic *t = &m->tr[idx[i]];
                int sel = t->session == m->selected;
                struct nk_color c = traffic_color(g, t);
                nk_layout_row(ctx, NK_DYNAMIC, LINE, 4, cols);
                if (nk_select_label(ctx, t->label, NK_TEXT_LEFT, sel) != sel) {
                    gui_select(g, sel ? 0 : t->session);
                    if (!sel)
                        centre_on(g, t->session);
                }
                if (t->kind == V2_ROLE_PILOT) {
                    nk_label_colored(ctx, t->aircraft[0] ? t->aircraft : "-", NK_TEXT_LEFT, c);
                    gm_str_init(&s, z, sizeof z);
                    fmt_alt(&s, t);
                    nk_label_colored(ctx, t->have_pose ? z : "-", NK_TEXT_LEFT, c);
                    gm_str_init(&s, z, sizeof z);
                    gm_str_u64(&s, (uint64_t)(t->gs_kt < 0 ? 0 : t->gs_kt + 0.5));
                    nk_label_colored(ctx, t->have_pose ? z : "-", NK_TEXT_LEFT, c);
                } else {
                    nk_label_colored(ctx, t->kind == V2_ROLE_ATC ? facility_name(t->facility) : "OBS", NK_TEXT_LEFT, c);
                    gm_str_init(&s, z, sizeof z);
                    if (t->kind == V2_ROLE_ATC && t->nfreq)
                        gm_fmt_freq(&s, t->freq_khz[0]);
                    nk_label_colored(ctx, z, NK_TEXT_LEFT, c);
                    nk_label(ctx, "", NK_TEXT_LEFT);
                }
            }
            nk_group_end(ctx);
        }
        free(idx);
    }
    nk_end(ctx);
}

/* ---- the selected aircraft ------------------------------------------------------------ */

static void kv(struct nk_context *ctx, const char *k, const char *v)
{
    static const float r[] = {0.34f, 0.66f};
    nk_layout_row(ctx, NK_DYNAMIC, LINE, 2, r);
    nk_label_colored(ctx, k, NK_TEXT_LEFT, C_DIM);
    nk_label(ctx, v, NK_TEXT_LEFT);
}

static void wrapped(struct nk_context *ctx, const char *z, struct nk_color c)
{
    struct nk_rect cr = nk_window_get_content_region(ctx);
    nk_layout_row_dynamic(ctx, wrap_rows(ctx, z, cr.w - 16.0f) * LINE, 1);
    nk_label_colored_wrap(ctx, z, c);
}

static void hhmm(gm_str *s, const char *h, const char *mi)
{
    gm_str_puts(s, h[0] ? h : "0");
    gm_str_puts(s, " h ");
    gm_str_puts(s, mi[0] ? mi : "0");
    gm_str_puts(s, " min");
}

static void draw_plan(gui *g, struct nk_context *ctx, uint64_t session)
{
    gm_plan *p = gm_plan_find(g->m, session);
    char z[160];
    gm_str s;
    nk_layout_row_dynamic(ctx, 6, 1);
    nk_spacing(ctx, 1);
    nk_layout_row_dynamic(ctx, LINE, 1);
    nk_label_colored(ctx, "Flight plan", NK_TEXT_LEFT, C_SEL);
    if (p == NULL || p->state == GM_PLAN_NONE) {
        wrapped(ctx, "not asked for yet", C_DIM);
        return;
    }
    if (p->state == GM_PLAN_ASKED) {
        wrapped(ctx, "asking the server...", C_DIM);
        return;
    }
    if (p->state == GM_PLAN_MISSING) {
        wrapped(ctx, "no flight plan filed", C_DIM);
        return;
    }
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, p->dep[0] ? p->dep : "?");
    gm_str_puts(&s, " -> ");
    gm_str_puts(&s, p->dest[0] ? p->dest : "?");
    if (p->alternate[0]) {
        gm_str_puts(&s, " (alternate ");
        gm_str_puts(&s, p->alternate);
        gm_str_puts(&s, ")");
    }
    kv(ctx, "Route", z);
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, p->rules);
    gm_str_puts(&s, p->rules[0] == 'I' ? " (IFR)" : p->rules[0] == 'V' ? " (VFR)" : "");
    kv(ctx, "Rules", z);
    kv(ctx, "Aircraft", p->aircraft);
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, p->alt);
    gm_str_puts(&s, ", TAS ");
    gm_str_puts(&s, p->tas);
    kv(ctx, "Cruise", z);
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, p->dep_time[0] ? p->dep_time : "-");
    if (p->act_dep_time[0]) {
        gm_str_puts(&s, " (actual ");
        gm_str_puts(&s, p->act_dep_time);
        gm_str_puts(&s, ")");
    }
    kv(ctx, "Departure", z);
    gm_str_init(&s, z, sizeof z);
    hhmm(&s, p->hrs_enroute, p->min_enroute);
    kv(ctx, "En route", z);
    gm_str_init(&s, z, sizeof z);
    hhmm(&s, p->hrs_fuel, p->min_fuel);
    kv(ctx, "Fuel", z);
    nk_layout_row_dynamic(ctx, LINE, 1);
    nk_label_colored(ctx, "Route", NK_TEXT_LEFT, C_DIM);
    wrapped(ctx, p->route[0] ? p->route : "-", C_TEXT);
    if (p->remarks[0]) {
        nk_layout_row_dynamic(ctx, LINE, 1);
        nk_label_colored(ctx, "Remarks", NK_TEXT_LEFT, C_DIM);
        wrapped(ctx, p->remarks, C_TEXT);
    }
}

static void draw_details(gui *g, struct nk_context *ctx, struct nk_rect r)
{
    gm_model *m = g->m;
    nk_window_set_bounds(ctx, "Selected", r);
    if (nk_begin(ctx, "Selected", r, NK_WINDOW_BORDER | NK_WINDOW_TITLE)) {
        gm_traffic *t = m->selected ? gm_find(m, m->selected) : NULL;
        char z[96];
        gm_str s;
        if (m->selected == 0) {
            wrapped(ctx, "Click an aircraft on the map or in the list. Drag to pan, scroll to zoom, right-click to "
                         "centre.",
                    C_DIM);
        } else if (t == NULL) {
            gm_str_init(&s, z, sizeof z);
            gm_name_of(m, m->selected, &s);
            gm_str_puts(&s, " has left the view");
            wrapped(ctx, z, C_DIM);
        } else {
            static const float btn[] = {0.34f, 0.33f, 0.33f};
            nk_layout_row_dynamic(ctx, LINE + 2, 1);
            nk_label_colored(ctx, t->label, NK_TEXT_LEFT, traffic_color(g, t));
            gm_str_init(&s, z, sizeof z);
            gm_str_puts(&s, kind_name(t->kind));
            if (t->kind == V2_ROLE_ATC) {
                gm_str_puts(&s, ", ");
                gm_str_puts(&s, facility_name(t->facility));
            }
            gm_str_puts(&s, ", rating ");
            gm_str_u64(&s, t->rating);
            kv(ctx, "Role", z);
            gm_str_init(&s, z, sizeof z);
            gm_str_hex(&s, t->session, 16);
            kv(ctx, "Session", z);
            gm_str_init(&s, z, sizeof z);
            if (t->cid)
                gm_str_u64(&s, t->cid);
            else
                gm_str_puts(&s, "-");
            kv(ctx, "CID", z);
            if (t->real_name[0])
                kv(ctx, "Name", t->real_name);
            if (t->kind == V2_ROLE_PILOT)
                kv(ctx, "Aircraft", t->aircraft[0] ? t->aircraft : "-");
            if (t->have_pose) {
                gm_str_init(&s, z, sizeof z);
                fmt_latlon(&s, t->lat, t->lon);
                kv(ctx, "Position", z);
            }
            if (t->kind == V2_ROLE_PILOT && t->have_pose) {
                gm_str_init(&s, z, sizeof z);
                gm_str_i64(&s, (int64_t)floor(t->alt_ft + 0.5));
                gm_str_puts(&s, " ft  ");
                fmt_alt(&s, t);
                kv(ctx, "Altitude", z);
                gm_str_init(&s, z, sizeof z);
                gm_str_u64(&s, (uint64_t)(t->gs_kt < 0 ? 0 : t->gs_kt + 0.5));
                gm_str_puts(&s, " kt, track ");
                gm_str_zpad(&s, (uint64_t)fmod(t->trk_deg + 360.5, 360.0), 3);
                kv(ctx, "Speed", z);
                gm_str_init(&s, z, sizeof z);
                gm_str_zpad(&s, (uint64_t)fmod(t->hdg_deg + 360.5, 360.0), 3);
                gm_str_puts(&s, ", ");
                gm_str_i64(&s, (int64_t)floor(t->vs_fpm + 0.5));
                gm_str_puts(&s, " ft/min");
                kv(ctx, "Heading, V/S", z);
                gm_str_init(&s, z, sizeof z);
                gm_str_u64(&s, (uint64_t)((t->squawk >> 9) & 7u));
                gm_str_u64(&s, (uint64_t)((t->squawk >> 6) & 7u));
                gm_str_u64(&s, (uint64_t)((t->squawk >> 3) & 7u));
                gm_str_u64(&s, (uint64_t)(t->squawk & 7u));
                gm_str_puts(&s, t->xpdr_mode == V2_XPDR_IDENT  ? " ident"
                                : t->xpdr_mode == V2_XPDR_MODE_C ? " mode C"
                                                                 : " standby");
                kv(ctx, "Squawk", z);
            }
            if (t->kind == V2_ROLE_ATC) {
                unsigned k;
                gm_str_init(&s, z, sizeof z);
                for (k = 0; k < t->nfreq; k++) {
                    if (k)
                        gm_str_puts(&s, ", ");
                    gm_fmt_freq(&s, t->freq_khz[k]);
                }
                kv(ctx, "Frequencies", t->nfreq ? z : "-");
                gm_str_init(&s, z, sizeof z);
                gm_str_u64(&s, t->range_nm);
                gm_str_puts(&s, " nm");
                kv(ctx, "Range", z);
            }
            nk_layout_row(ctx, NK_DYNAMIC, ROW, 3, btn);
            if (nk_button_label(ctx, "Flight plan") && g->s != NULL)
                (void)gs_query_plan(g->s, t->session);
            if (nk_button_label(ctx, "Message"))
                open_private(g, t->session);
            if (nk_button_label(ctx, "Centre"))
                centre_on(g, t->session);
            if (t->kind == V2_ROLE_PILOT)
                draw_plan(g, ctx, t->session);
        }
    }
    nk_end(ctx);
}

/* ---- chat and log --------------------------------------------------------------------- */

static void draw_chat(gui *g, struct nk_context *ctx, struct nk_rect r)
{
    static const float in_cols[] = {0.58f, 0.12f, 0.16f, 0.14f};
    gm_model *m = g->m;
    nk_window_set_bounds(ctx, "Chat", r);
    if (nk_begin(ctx, "Chat", r, NK_WINDOW_BORDER | NK_WINDOW_TITLE | NK_WINDOW_NO_SCROLLBAR)) {
        struct nk_rect cr = nk_window_get_content_region(ctx);
        float sp = ctx->style.window.spacing.y, h;
        int k, used = 0, active = m->active_ch;
        const gm_channel *ac;
        char titles[GM_CHANNELS][48];
        float x = 0;
        nk_flags fl;
        unsigned count;
        int to_end;

        for (k = 0; k < GM_CHANNELS; k++) {
            gm_str s;
            if (!m->ch[k].used)
                continue;
            gm_str_init(&s, titles[k], sizeof titles[k]);
            gm_str_puts(&s, m->ch[k].title);
            if (m->ch[k].unread && k != active) {
                gm_str_puts(&s, " (");
                gm_str_u64(&s, m->ch[k].unread);
                gm_str_puts(&s, ")");
            }
            used++;
        }
        nk_layout_row_begin(ctx, NK_STATIC, ROW, used);
        for (k = 0; k < GM_CHANNELS; k++) {
            float w;
            if (!m->ch[k].used)
                continue;
            w = text_w(ctx, titles[k]) + 16.0f;
            if (x + w > cr.w)
                w = cr.w - x > 0 ? cr.w - x : 1;
            x += w + ctx->style.window.spacing.x;
            nk_layout_row_push(ctx, w);
            if (nk_select_label(ctx, titles[k], NK_TEXT_CENTERED, k == active) && k != active)
                gm_chat_open(m, k);
        }
        nk_layout_row_end(ctx);

        ac = &m->ch[m->active_ch];
        count = ac->count;
        to_end = count != g->chat_seen || g->chat_shown != m->active_ch;
        g->chat_seen = count;
        g->chat_shown = m->active_ch;
        h = cr.h - 2.0f * (ROW + sp) - sp;
        text_pane(g, ctx, "chat-lines", h < 30.0f ? 30.0f : h, count, chat_line, &g->chat_x, &g->chat_y, to_end);
        if (m->ch[m->active_ch].unread)
            gm_chat_open(m, m->active_ch);

        nk_layout_row(ctx, NK_DYNAMIC, ROW, 4, in_cols);
        fl = nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, g->chat, (int)sizeof g->chat,
                                            nk_filter_default);
        if ((nk_button_label(ctx, "Send") || (fl & NK_EDIT_COMMITED)) && g->chat[0]) {
            if (g->s != NULL && gs_send_text(g->s, m->active_ch, g->chat) == 0)
                g->chat[0] = '\0';
            else
                gm_log(m, 0, 1,
                       ac->kind == GM_CH_SERVER ? "the server channel is read-only: pick or open another channel"
                                                : "not sent: offline");
        }
        fl = nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, g->tune, (int)sizeof g->tune,
                                            filter_freq);
        if (nk_button_label(ctx, "Tune") || (fl & NK_EDIT_COMMITED)) {
            uint32_t khz;
            if (gm_parse_freq(g->tune, &khz) == 0) {
                int ch = gm_chat_channel(m, GM_CH_FREQ, 0, khz);
                if (ch >= 0)
                    gm_chat_open(m, ch);
                g->tune[0] = '\0';
            } else if (g->tune[0]) {
                gm_log(m, 0, 1, "a frequency looks like 122.800");
            }
        }
    }
    nk_end(ctx);
}

static void draw_log(gui *g, struct nk_context *ctx, struct nk_rect r)
{
    nk_window_set_bounds(ctx, "Log", r);
    if (nk_begin(ctx, "Log", r, NK_WINDOW_BORDER | NK_WINDOW_TITLE | NK_WINDOW_NO_SCROLLBAR)) {
        struct nk_rect cr = nk_window_get_content_region(ctx);
        unsigned count = g->m->log_count;
        int to_end = count != g->log_seen || count == GM_LOG_LINES;
        g->log_seen = count;
        text_pane(g, ctx, "log-lines", cr.h - ctx->style.window.spacing.y, count, log_line, &g->log_x, &g->log_y,
                  to_end);
    }
    nk_end(ctx);
}

/* ---- status bar ----------------------------------------------------------------------- */

static int p2p_buttons(gui *g, struct nk_context *ctx)
{
    static const char *const names[] = {"off", "group", "nearby"};
    static const int modes[] = {V2_P2P_OFF, V2_P2P_GROUP, V2_P2P_NEARBY};
    int k, changed = 0;
    for (k = 0; k < 3; k++)
        if (nk_select_label(ctx, names[k], NK_TEXT_CENTERED, g->form.p2p == modes[k]) && g->form.p2p != modes[k]) {
            g->form.p2p = modes[k];
            changed = 1;
        }
    return changed;
}

static void draw_status(gui *g, struct nk_context *ctx, struct nk_rect r)
{
    const gm_status *st = &g->m->st;
    nk_style_push_vec2(ctx, &ctx->style.window.padding, nk_vec2(6, 3));
    nk_window_set_bounds(ctx, "status", r);
    if (nk_begin(ctx, "status", r, NK_WINDOW_NO_SCROLLBAR)) {
        char a[48], z[256];
        gm_str s;
        struct nk_color c;
        float rest;
        gm_str_init(&s, a, sizeof a);
        switch (g->s == NULL ? GM_OFFLINE : st->state) {
        case GM_ONLINE:
            gm_str_puts(&s, "ONLINE");
            c = C_OK;
            break;
        case GM_CONNECTING:
            gm_str_puts(&s, "CONNECTING");
            c = C_WARN;
            break;
        case GM_RECONNECTING:
            gm_str_puts(&s, "RECONNECTING");
            c = C_WARN;
            break;
        case GM_FAILED:
            gm_str_puts(&s, "FAILED");
            c = C_ERR;
            break;
        default:
            gm_str_puts(&s, "OFFLINE");
            c = C_DIM;
            break;
        }
        gm_str_init(&s, z, sizeof z);
        if (g->s != NULL) {
            gm_str_puts(&s, st->label);
            gm_str_puts(&s, " at ");
            gm_str_puts(&s, st->server);
            if (st->state == GM_ONLINE)
                gm_str_puts(&s, st->auth == V2_AUTH_DEVICE ? " (device key)" : " (password)");
            if (st->have_rtt) {
                gm_str_puts(&s, "   RTT ");
                gm_str_fixed(&s, st->rtt_ms, st->rtt_ms < 10.0 ? 1 : 0);
                gm_str_puts(&s, " ms, loss ");
                gm_str_fixed(&s, st->loss_pct, 1);
                gm_str_puts(&s, " %");
            }
            if (st->resumes || st->failovers || st->drops) {
                gm_str_puts(&s, "   drops ");
                gm_str_u64(&s, st->drops);
                gm_str_puts(&s, ", resumed ");
                gm_str_u64(&s, st->resumes);
                gm_str_puts(&s, ", failovers ");
                gm_str_u64(&s, st->failovers);
            }
            if (st->state != GM_ONLINE && st->reason[0]) {
                gm_str_puts(&s, "   ");
                gm_str_puts(&s, st->reason);
            }
            gm_str_puts(&s, "   P2P ");
            gm_str_puts(&s, gset_p2p_name(st->p2p_mode));
            if (st->p2p_mode != V2_P2P_OFF) {
                gm_str_puts(&s, ": ");
                gm_str_u64(&s, (uint64_t)st->p2p_peers);
                gm_str_puts(&s, st->p2p_peers == 1 ? " peer, " : " peers, ");
                gm_str_u64(&s, (uint64_t)st->p2p_direct);
                gm_str_puts(&s, " direct");
            }
        } else {
            gm_str_puts(&s, st->reason[0] ? st->reason : "not connected");
        }
        rest = r.w - 12.0f - 100.0f - 40.0f - 3.0f * 56.0f - 96.0f - 96.0f - 8.0f * ctx->style.window.spacing.x;
        nk_layout_row_begin(ctx, NK_STATIC, ROW, 8);
        nk_layout_row_push(ctx, 100);
        nk_label_colored(ctx, a, NK_TEXT_LEFT, c);
        nk_layout_row_push(ctx, rest > 10.0f ? rest : 10.0f);
        nk_label(ctx, z, NK_TEXT_LEFT);
        nk_layout_row_push(ctx, 40);
        nk_label_colored(ctx, "P2P", NK_TEXT_RIGHT, C_DIM);
        nk_layout_row_push(ctx, 56);
        {
            int k, changed = 0;
            static const char *const names[] = {"off", "group", "nearby"};
            static const int modes[] = {V2_P2P_OFF, V2_P2P_GROUP, V2_P2P_NEARBY};
            for (k = 0; k < 3; k++) {
                if (k)
                    nk_layout_row_push(ctx, 56);
                if (nk_select_label(ctx, names[k], NK_TEXT_CENTERED, g->form.p2p == modes[k]) &&
                    g->form.p2p != modes[k]) {
                    g->form.p2p = modes[k];
                    changed = 1;
                }
            }
            if (changed && g->s != NULL) {
                if (g->form.p2p == V2_P2P_GROUP && g->form.group[0] == '\0')
                    gm_log(g->m, 0, 1, "peer to peer in a group needs a group code (connect form)");
                else
                    (void)gs_set_p2p(g->s, (uint8_t)g->form.p2p, g->form.group);
            }
        }
        nk_layout_row_push(ctx, 96);
        if (nk_button_label(ctx, "Programs"))
            g->prog.open = !g->prog.open;
        nk_layout_row_push(ctx, 96);
        if (g->s != NULL) {
            if (nk_button_label(ctx, "Disconnect"))
                g->request = GUI_REQ_DISCONNECT;
        } else {
            nk_label(ctx, "", NK_TEXT_LEFT);
        }
        nk_layout_row_end(ctx);
    }
    nk_end(ctx);
    nk_style_pop_vec2(ctx);
}

/* ---- connect form --------------------------------------------------------------------- */

/* A password field that shows stars. The text Nuklear edits is all stars;
 * the change tells where characters went in (the first non-star) or came
 * out (at the cursor), and the same change is made to the password. */
static nk_flags edit_password(struct nk_context *ctx, char *pw, size_t cap)
{
    char shown[128];
    int len = (int)strlen(pw), old, i, max = (int)(cap < sizeof shown ? cap : sizeof shown) - 1;
    nk_flags fl;
    if (len > max)
        len = max;
    old = len;
    for (i = 0; i < len; i++)
        shown[i] = '*';
    fl = nk_edit_string(ctx, NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, shown, &len, max, nk_filter_default);
    if (len > old) {
        int k = len - old, p = 0;
        while (p < old && shown[p] == '*')
            p++;
        memmove(pw + p + k, pw + p, (size_t)(old - p));
        memcpy(pw + p, shown + p, (size_t)k);
    } else if (len < old) {
        int d = old - len, p = ctx->text_edit.cursor;
        if (p < 0)
            p = 0;
        if (p > len)
            p = len;
        memmove(pw + p, pw + p + d, (size_t)(old - p - d));
    }
    pw[len] = '\0';
    crypto_wipe_mem(shown, sizeof shown);
    return fl;
}

/* The launcher: the saved networks on the left; on the right the selected
 * one's account, and what it starts (the map here, vPilot beside it). */
static void draw_launcher(gui *g, struct nk_context *ctx, struct nk_rect r)
{
    static const float kvr[] = {0.26f, 0.74f};
    static const float p2pr[] = {0.26f, 0.2466f, 0.2466f, 0.2466f};
    static const float cols[] = {0.30f, 0.70f};
    gui_form *f = &g->form;
    gui_launcher *l = &g->launch;
    nk_window_set_bounds(ctx, "openfsd", r);
    if (nk_begin(ctx, "openfsd", r, NK_WINDOW_BORDER | NK_WINDOW_TITLE | NK_WINDOW_NO_SCROLLBAR)) {
        float body = r.h - ROW - 30.0f;
        nk_layout_row(ctx, NK_DYNAMIC, body > 120.0f ? body : 120.0f, 2, cols);
        /* the networks */
        if (nk_group_begin(ctx, "Networks", NK_WINDOW_BORDER | NK_WINDOW_TITLE)) {
            int i;
            nk_layout_row_dynamic(ctx, ROW, 1);
            for (i = 0; i < l->nnet; i++)
                if (nk_select_label(ctx, l->title[i], NK_TEXT_LEFT, i == l->sel) && i != l->sel) {
                    l->request = GUI_LREQ_SELECT;
                    l->req_index = i;
                }
            if (l->nnet < GUI_NETS && nk_button_label(ctx, "+ Add a network"))
                l->request = GUI_LREQ_ADD;
            nk_group_end(ctx);
        }
        /* the selected network */
        if (nk_group_begin(ctx, "network", 0)) {
            nk_flags fl = 0;
            nk_layout_row(ctx, NK_DYNAMIC, ROW, 2, kvr);
            nk_label(ctx, "Name", NK_TEXT_LEFT);
            (void)nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD, f->title, (int)sizeof f->title,
                                                 nk_filter_default);
            nk_layout_row(ctx, NK_DYNAMIC, ROW, 2, kvr);
            nk_label(ctx, "Join link", NK_TEXT_LEFT);
            fl |= nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, f->link, (int)sizeof f->link,
                                                 nk_filter_ascii);
            nk_layout_row(ctx, NK_DYNAMIC, ROW, 2, kvr);
            nk_label(ctx, "CID", NK_TEXT_LEFT);
            fl |= nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, f->cid, (int)sizeof f->cid,
                                                 nk_filter_decimal);
            nk_layout_row(ctx, NK_DYNAMIC, ROW, 2, kvr);
            nk_label(ctx, "Your name", NK_TEXT_LEFT);
            fl |= nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, f->name, (int)sizeof f->name,
                                                 nk_filter_default);
            nk_layout_row(ctx, NK_DYNAMIC, ROW, 2, kvr);
            nk_label(ctx, "Password", NK_TEXT_LEFT);
            fl |= edit_password(ctx, f->password, sizeof f->password);
            nk_layout_row(ctx, NK_DYNAMIC, ROW, 2, kvr);
            nk_spacing(ctx, 1);
            if (l->store[0]) {
                char z[96];
                gm_str s;
                gm_str_init(&s, z, sizeof z);
                gm_str_puts(&s, "Remember it in ");
                gm_str_puts(&s, l->store);
                nk_checkbox_label(ctx, z, &f->remember);
            } else {
                nk_label_colored(ctx, "No key store on this computer to remember it in", NK_TEXT_LEFT, C_DIM);
            }
            if (l->saved && f->remember && f->password[0] == '\0') {
                static const float fr[] = {0.26f, 0.54f, 0.20f};
                nk_layout_row(ctx, NK_DYNAMIC, ROW, 3, fr);
                nk_spacing(ctx, 1);
                nk_label_colored(ctx, "A password is saved: no need to type it.", NK_TEXT_LEFT, C_OK);
                if (nk_button_label(ctx, "Forget"))
                    l->request = GUI_LREQ_FORGET;
            } else if (f->device_ready && f->password[0] == '\0') {
                nk_layout_row(ctx, NK_DYNAMIC, ROW, 2, kvr);
                nk_spacing(ctx, 1);
                nk_label_colored(ctx, "This computer's key is registered: the map needs no password.", NK_TEXT_LEFT,
                                 C_DIM);
            }
            nk_layout_row(ctx, NK_DYNAMIC, ROW, 4, p2pr);
            nk_label(ctx, "Peer to peer", NK_TEXT_LEFT);
            (void)p2p_buttons(g, ctx);
            if (f->p2p == V2_P2P_GROUP) {
                nk_layout_row(ctx, NK_DYNAMIC, ROW, 2, kvr);
                nk_label(ctx, "Group code", NK_TEXT_LEFT);
                fl |= nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, f->group,
                                                     (int)sizeof f->group, filter_label);
            }
            nk_layout_row_dynamic(ctx, 6, 1);
            nk_spacing(ctx, 1);
            {
                /* what it starts */
                static const float mr[] = {0.34f, 0.16f, 0.50f};
                static const float vr[] = {0.34f, 0.66f};
                nk_layout_row(ctx, NK_DYNAMIC, ROW + 6, 3, mr);
                if (nk_button_label(ctx, "Open the map") || (fl & NK_EDIT_COMMITED))
                    g->request = GUI_REQ_CONNECT;
                nk_label(ctx, "as", NK_TEXT_CENTERED);
                (void)nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD, f->label, (int)sizeof f->label, filter_label);
                upper(f->label);
                if (l->vp != GUI_VP_HIDDEN) {
                    struct nk_color c = l->vp == GUI_VP_ONLINE ? C_OK : l->vp == GUI_VP_FAILED ? C_ERR : C_DIM;
                    nk_layout_row(ctx, NK_DYNAMIC, ROW + 6, 2, vr);
                    if (l->vp == GUI_VP_MISSING) {
                        if (nk_button_label(ctx, "Install vPilot adapter"))
                            l->request = GUI_LREQ_INSTALL;
                    } else if (l->vp == GUI_VP_READY || l->vp == GUI_VP_FAILED) {
                        if (nk_button_label(ctx, "Fly with vPilot"))
                            l->request = GUI_LREQ_VPILOT;
                    } else {
                        nk_label(ctx, "vPilot", NK_TEXT_CENTERED);
                    }
                    nk_label_colored(ctx, l->vp_text, NK_TEXT_LEFT, c);
                }
            }
            if (g->form_error[0])
                wrapped(ctx, g->form_error, C_ERR);
            else if (g->m->st.state == GM_FAILED && g->m->st.reason[0])
                wrapped(ctx, g->m->st.reason, C_ERR);
            if (l->nnet > 0) {
                static const float rr[] = {0.66f, 0.34f};
                nk_layout_row_dynamic(ctx, 6, 1);
                nk_spacing(ctx, 1);
                nk_layout_row(ctx, NK_DYNAMIC, ROW, 2, rr);
                nk_spacing(ctx, 1);
                if (nk_button_label(ctx, "Remove this network"))
                    l->request = GUI_LREQ_REMOVE;
            }
            nk_group_end(ctx);
        }
    }
    nk_end(ctx);
}

/* ---- the update banner ---------------------------------------------------------------- */

/* A strip at the top of the map: a download under way, a release ready to
 * start, or one that could not be had. Nothing while up to date. */
static void draw_update(gui *g, struct nk_context *ctx, struct nk_rect r)
{
    gui_update *u = &g->upd;
    char z[256];
    gm_str s;
    nk_window_set_bounds(ctx, "update", r);
    if (nk_begin(ctx, "update", r, NK_WINDOW_BORDER | NK_WINDOW_NO_SCROLLBAR)) {
        gm_str_init(&s, z, sizeof z);
        if (u->state == GUI_UPD_DOWNLOADING) {
            static const float cols[] = {0.75f, 0.25f};
            gm_str_puts(&s, "Downloading openfsd client ");
            gm_str_puts(&s, u->version);
            gm_str_puts(&s, "...");
            nk_layout_row(ctx, NK_DYNAMIC, ROW, 2, cols);
            nk_label_colored(ctx, z, NK_TEXT_LEFT, C_DIM);
            if (u->percent >= 0) {
                nk_size p = (nk_size)u->percent;
                nk_progress(ctx, &p, 100, NK_FIXED);
            } else {
                nk_spacing(ctx, 1);
            }
        } else if (u->state == GUI_UPD_READY) {
            static const float cols[] = {0.43f, 0.19f, 0.19f, 0.19f};
            gm_str_puts(&s, "openfsd client ");
            gm_str_puts(&s, u->version);
            gm_str_puts(&s, " is ready");
            nk_layout_row(ctx, NK_DYNAMIC, ROW, 4, cols);
            nk_label_colored(ctx, z, NK_TEXT_LEFT, C_OK);
            if (nk_button_label(ctx, "Restart now"))
                u->request = GUI_UREQ_RESTART;
            if (nk_button_label(ctx, "When I quit"))
                u->request = GUI_UREQ_ON_QUIT;
            if (nk_button_label(ctx, "Skip it"))
                u->request = GUI_UREQ_SKIP;
        } else {
            static const float cols[] = {0.62f, 0.19f, 0.19f};
            gm_str_puts(&s, "Could not update to ");
            gm_str_puts(&s, u->version);
            gm_str_puts(&s, ": ");
            gm_str_puts(&s, u->why);
            nk_layout_row(ctx, NK_DYNAMIC, ROW, 3, cols);
            nk_label_colored(ctx, z, NK_TEXT_LEFT, C_WARN);
            if (nk_button_label(ctx, "Download page"))
                u->request = GUI_UREQ_PAGE;
            if (nk_button_label(ctx, "Dismiss"))
                u->request = GUI_UREQ_DISMISS;
        }
    }
    nk_end(ctx);
}

/* ---- the Programs window ------------------------------------------------------------- */

static void program_request(gui *g, int req, const char *id)
{
    g->prog.request = req;
    memcpy(g->prog.req_id, id, strlen(id) + 1u);
}

/* This client and its updates; then each adapter for this computer. */
static void draw_programs(gui *g, struct nk_context *ctx, struct nk_rect r)
{
    gui_programs *p = &g->prog;
    char z[256];
    gm_str s;
    int i;
    nk_window_set_bounds(ctx, "Programs", r);
    if (nk_begin(ctx, "Programs", r, NK_WINDOW_BORDER | NK_WINDOW_TITLE | NK_WINDOW_CLOSABLE)) {
        static const float head[] = {0.70f, 0.30f};
        nk_layout_row(ctx, NK_DYNAMIC, ROW, 2, head);
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, "openfsd client ");
        gm_str_puts(&s, p->version);
        nk_label(ctx, z, NK_TEXT_LEFT);
        if (p->release) {
            if (nk_button_label(ctx, "Check for updates"))
                program_request(g, GUI_PREQ_CHECK, "");
        } else {
            nk_spacing(ctx, 1);
        }
        wrapped(ctx, p->release ? p->note : "A build from source: it does not update itself or install adapters.",
                C_DIM);
        nk_layout_row_dynamic(ctx, 8, 1);
        nk_spacing(ctx, 1);
        nk_layout_row_dynamic(ctx, ROW, 1);
        nk_label_colored(ctx, "Adapters", NK_TEXT_LEFT, C_DIM);
        if (p->nad == 0)
            wrapped(ctx, "There are no adapters for this computer. Adapters let simulator clients on Windows "
                         "(vPilot) use this network directly.",
                    C_DIM);
        for (i = 0; i < p->nad; i++) {
            gui_adapter *a = &p->ad[i];
            static const float row[] = {0.55f, 0.15f, 0.15f, 0.15f};
            int stale = a->installed[0] && p->release && strcmp(a->installed, p->version) != 0;
            nk_layout_row(ctx, NK_DYNAMIC, ROW, 4, row);
            gm_str_init(&s, z, sizeof z);
            gm_str_puts(&s, a->title);
            if (a->installed[0]) {
                gm_str_puts(&s, " ");
                gm_str_puts(&s, a->installed);
            }
            nk_label(ctx, z, NK_TEXT_LEFT);
            if (a->state == GUI_AD_WORKING) {
                nk_size pc = (nk_size)(a->percent < 0 ? 0 : a->percent);
                nk_progress(ctx, &pc, 100, NK_FIXED);
                nk_spacing(ctx, 2);
            } else if (a->installed[0]) {
                if (nk_button_label(ctx, "Start"))
                    program_request(g, GUI_PREQ_LAUNCH, a->id);
                if (stale) {
                    if (nk_button_label(ctx, "Update"))
                        program_request(g, GUI_PREQ_INSTALL, a->id);
                } else {
                    nk_spacing(ctx, 1);
                }
                if (nk_button_label(ctx, "Remove"))
                    program_request(g, GUI_PREQ_REMOVE, a->id);
            } else {
                if (p->release) {
                    if (nk_button_label(ctx, "Install"))
                        program_request(g, GUI_PREQ_INSTALL, a->id);
                } else {
                    nk_spacing(ctx, 1);
                }
                nk_spacing(ctx, 2);
            }
            gm_str_init(&s, z, sizeof z);
            if (a->state == GUI_AD_WORKING) {
                gm_str_puts(&s, "Downloading and checking...");
            } else if (a->state == GUI_AD_FAILED) {
                gm_str_puts(&s, a->why);
            } else {
                gm_str_puts(&s, a->about);
                if (stale)
                    gm_str_puts(&s, ". An update to this client's version is ready to install.");
            }
            wrapped(ctx, z, a->state == GUI_AD_FAILED ? C_WARN : C_DIM);
        }
    } else {
        p->open = 0; /* closed with its button */
    }
    nk_end(ctx);
}

/* ---- the frame ------------------------------------------------------------------------ */

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

void gui_draw(gui *g, struct nk_context *ctx, float w, float h)
{
    float sb = ROW + 8.0f, rp = clampf(w * 0.27f, 250.0f, 380.0f), bp = clampf(h * 0.28f, 150.0f, 280.0f);
    float mw = w - rp, mh = h - sb - bp, ch = mw * 0.6f, lh = (h - sb) * 0.48f;
    float dw = clampf(w - 20.0f, 300.0f, 780.0f), dh = clampf(h - 40.0f, 280.0f, 470.0f);
    struct nk_rect dlg = nk_rect((w - dw) / 2.0f, (h - sb - dh) / 2.0f, dw, dh);
    int show = g->s == NULL;
    if (mh < 100.0f)
        mh = 100.0f;
    draw_map(g, ctx, nk_rect(0, 0, mw, mh), show ? &dlg : NULL);
    draw_list(g, ctx, nk_rect(mw, 0, rp, lh));
    draw_details(g, ctx, nk_rect(mw, lh, rp, h - sb - lh));
    draw_chat(g, ctx, nk_rect(0, mh, ch, h - sb - mh));
    draw_log(g, ctx, nk_rect(ch, mh, mw - ch, h - sb - mh));
    draw_status(g, ctx, nk_rect(0, h - sb, w, sb));
    if (show)
        draw_launcher(g, ctx, dlg);
    if (g->prog.open) {
        float pw = clampf(w - 20.0f, 260.0f, 560.0f), ph = clampf(h - sb - 20.0f, 200.0f, 330.0f);
        draw_programs(g, ctx, nk_rect((w - pw) / 2.0f, (h - sb - ph) / 2.0f, pw, ph));
    }
    if (g->upd.state != GUI_UPD_NONE) {
        float bw = clampf(mw - 16.0f, 200.0f, 640.0f);
        draw_update(g, ctx, nk_rect((mw - bw) / 2.0f, 8.0f, bw, ROW + 14.0f));
    }
}

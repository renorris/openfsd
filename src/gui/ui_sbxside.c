/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab's sides: the list of aircraft, what can be done with the
 * one selected, adding aircraft, and the conversation. See ui_sbxctl.h. */
#include "gui/ui_sbxctl.h"
#include "gui/ui_sbxnav.h"

#include <limits.h>
#include <string.h>

#include "sweatbox/types.h"

#define ROW2_H 38.0f       /* two lines */
#define ROW1_H 24.0f       /* a table */
#define TABLE_W 540.0f     /* the list is a table from this width on */
#define ACT_H 41.0f        /* an action: what it says, and the command */

static const struct nk_color C_NONE = {0, 0, 0, 0};

int ctl_scroll_begin(ctl *t, const char *id, struct nk_rect r, nk_uint *sx, nk_uint *sy, float content, struct nk_color bg,
                     struct nk_vec2 *origin, float *width)
{
    struct nk_context *ctx = t->f->ctx;
    float most = content > r.h ? content - r.h : 0.0f;
    if ((float)*sy > most)
        *sy = (nk_uint)most;
    gw_at(ctx, r);
    gw_push_bg(ctx, bg);
    nk_style_push_vec2(ctx, &ctx->style.window.group_padding, nk_vec2(0, 0));
    nk_style_push_vec2(ctx, &ctx->style.window.spacing, nk_vec2(0, 0));
    if (!nk_group_scrolled_offset_begin(ctx, sx, sy, id, content > r.h ? 0 : NK_WINDOW_NO_SCROLLBAR)) {
        nk_style_pop_vec2(ctx);
        nk_style_pop_vec2(ctx);
        gw_pop_bg(ctx);
        return 0;
    }
    nk_layout_space_begin(ctx, NK_STATIC, content, INT_MAX);
    *origin = nk_layout_space_to_screen(ctx, nk_vec2(0, 0));
    *width = r.w - (content > r.h ? ctx->style.window.scrollbar_size.x + 2.0f : 0.0f);
    return 1;
}

void ctl_scroll_end(ctl *t)
{
    struct nk_context *ctx = t->f->ctx;
    nk_layout_space_end(ctx);
    nk_group_end(ctx);
    nk_style_pop_vec2(ctx);
    nk_style_pop_vec2(ctx);
    gw_pop_bg(ctx);
}

/* ---- the list ------------------------------------------------------------------------------- */

typedef struct {
    int by;
    text_ref name; /* NULL: "!" */
    float w;      /* > 0 units; < 0 a share of what is left */
    int right;    /* against the right edge of its column */
} column;

static const column TABLE[] = {
    {SCT_BY_WAITS, NULL, 20, 0}, {SCT_BY_CALLSIGN, TR(gui_sweatbox_list_callsign), 80, 0}, {SCT_BY_TYPE, TR(gui_sweatbox_list_type), 46, 0},
    {SCT_BY_RULES, TR(gui_sweatbox_list_rules_short), 20, 0}, {SCT_BY_STATUS, TR(gui_sweatbox_list_status), -0.45f, 0},
    {SCT_BY_TODO, TR(gui_sweatbox_list_instruction), -0.55f, 0}, {SCT_BY_ALT, TR(gui_sweatbox_list_altitude), 50, 1},
    {SCT_BY_SPEED, TR(gui_sweatbox_list_speed), 36, 1}, {SCT_BY_HEADING, TR(gui_sweatbox_list_heading), 36, 1},
    {SCT_BY_SQUAWK, TR(gui_sweatbox_list_squawk), 44, 1}};
/* Two lines to an aircraft: the second has what it does. */
static const column SMALL_LIST[] = {
    {SCT_BY_WAITS, NULL, 20, 0}, {SCT_BY_CALLSIGN, TR(gui_sweatbox_list_callsign), 80, 0}, {SCT_BY_TYPE, TR(gui_sweatbox_list_type), 50, 0},
    {SCT_BY_RULES, TR(gui_sweatbox_list_rules), 48, 0}, {-1, NULL, -1.0f, 0}, {SCT_BY_ALT, TR(gui_sweatbox_list_altitude), 50, 1},
    {SCT_BY_SPEED, TR(gui_sweatbox_list_speed), 42, 1}};
#define COLUMNS 10

static int widths(const column *c, int n, float w, float x[COLUMNS + 1])
{
    float left = w;
    int i;
    for (i = 0; i < n; i++)
        left -= c[i].w > 0.0f ? c[i].w : 0.0f;
    left = left > 0.0f ? left : 0.0f;
    x[0] = 0.0f;
    for (i = 0; i < n; i++)
        x[i + 1] = x[i] + (c[i].w > 0.0f ? c[i].w : -c[i].w * left);
    return n;
}

/* A word over the list: a click sorts by it, a second one the other way round. */
static void head(ctl *t, struct nk_rect q, int by, text_ref called, int right)
{
    const char *name = called != NULL ? text_get(text_lang_now, called) : "!";
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const struct nk_user_font *f = t->f->f->small;
    struct nk_style_button b = ctx->style.button;
    int on = t->list.by == by, mark = on && by != SCT_BY_WAITS;
    float w = gw_text_w(f, name) + (mark ? 13.0f : 0.0f), x = right ? q.x + q.w - 4.0f - w : q.x + 5.0f, y = q.y + (q.h - f->height) / 2.0f;
    b.normal = nk_style_item_color(C_NONE);
    b.hover = b.active = nk_style_item_color(GW_HOVER);
    b.border = 0.0f;
    b.rounding = 3.0f;
    gw_at(ctx, q);
    if (nk_button_label_styled(ctx, &b, "")) {
        t->list.down = on ? !t->list.down : by >= SCT_BY_ALT && by <= SCT_BY_SPEED;
        t->list.by = by;
        t->list_y = 0;
        t->list_top = 0;
    }
    gw_text(cv, x, y, name, f, on ? GW_TEXT : GW_DIM);
    if (mark) { /* which way */
        float ax = x + w - 4.0f, ay = q.y + q.h / 2.0f, d = t->list.down ? 2.5f : -2.5f;
        nk_fill_triangle(cv, ax - 4.0f, ay - d, ax + 4.0f, ay - d, ax, ay + d + (d > 0.0f ? 1.0f : -1.0f), GW_TEXT);
    }
}

static void header(ctl *t, struct nk_rect r, const column *c, int n, const float *x)
{
    int i;
    nk_fill_rect(nk_window_get_canvas(t->f->ctx), r, 0.0f, GW_PANEL);
    for (i = 0; i < n; i++)
        if (c[i].by >= 0)
            head(t, nk_rect(r.x + x[i], r.y, x[i + 1] - x[i], r.h > 30.0f && c[i].by != SCT_BY_WAITS ? r.h / 2.0f : r.h), c[i].by, c[i].name,
                 c[i].right);
    if (r.h > 30.0f) { /* as the rows below: what it does is in the second line */
        head(t, nk_rect(r.x + x[1], r.y + r.h / 2.0f, 58.0f, r.h / 2.0f), SCT_BY_STATUS, TR(gui_sweatbox_list_status), 0);
        head(t, nk_rect(r.x + x[1] + 58.0f, r.y + r.h / 2.0f, 84.0f, r.h / 2.0f), SCT_BY_TODO, TR(gui_sweatbox_list_instruction), 0);
    }
}

static void row_text(char *status, size_t cap, const v2_sbx_aircraft *a)
{
    gm_str s;
    gm_str_init(&s, status, cap);
    gm_str_puts(&s, a->status);
    if (a->todo[0] != '\0') {
        gm_str_puts(&s, a->status[0] ? "  \xe2\x80\xa2  " : "");
        gm_str_puts(&s, a->todo);
    }
}

static void draw_row(ctl *t, const sct_row *w, struct nk_rect r, const float *x, int table)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const gui_fonts *f = t->f->f;
    const v2_sbx_aircraft *a = &w->ac;
    const ctl_error *e = ctl_error_of(t, a->session);
    int sel = a->session == t->sel, waits = sct_waits(a), gone = w->gone;
    struct nk_style_button b = ctx->style.button;
    struct nk_color col = gone ? GW_FAINT : GW_TEXT, dim = gone ? nk_rgb(66, 75, 88) : GW_DIM,
                    st = gone ? dim : e != NULL ? GW_ERR : waits == 2 ? GW_WARN : GW_DIM;
    char z[16], text[180];
    b.normal = nk_style_item_color(sel ? GW_ACCENT_DIM : C_NONE);
    b.hover = b.active = nk_style_item_color(sel ? GW_ACCENT_DIM : GW_HOVER);
    b.border = 0.0f;
    b.rounding = 0.0f;
    gw_at(ctx, r);
    if (nk_button_label_styled(ctx, &b, "") && !gone)
        ctl_select(t, a->session, 0);
    if (!gone && (waits == 2 || e != NULL))
        nk_fill_rect(cv, nk_rect(r.x + 6.0f, r.y + 7.0f, 4.0f, r.h - 14.0f), 2.0f, e != NULL ? GW_ERR : GW_WARN);
    row_text(text, sizeof text, a);
    if (table) {
        float y = r.y + 4.0f;
        ctl_text(t, r.x + x[1] + 5.0f, y - 1.0f, x[2] - x[1] - 7.0f, a->callsign, f->bold, col);
        ctl_text(t, r.x + x[2] + 5.0f, y, x[3] - x[2] - 6.0f, a->type, f->small, dim);
        z[0] = a->rules ? (char)a->rules : '-';
        z[1] = '\0';
        ctl_text(t, r.x + x[3] + 5.0f, y, x[4] - x[3], z, f->small, dim);
        ctl_text(t, r.x + x[4] + 5.0f, y, x[5] - x[4] - 8.0f, gone ? T(gui_sweatbox_list_gone) : a->status, f->small, st);
        ctl_text(t, r.x + x[5] + 5.0f, y, x[6] - x[5] - 8.0f, gone ? "" : e != NULL ? e->text : a->todo, f->small, e != NULL ? st : dim);
        if (gone)
            return;
        ctl_num(z, sizeof z, a->alt_ft, 0);
        ctl_text_right(t, r.x + x[7] - 4.0f, y, a->on_ground ? "" : z, f->mono, dim);
        ctl_num(z, sizeof z, a->gs_kt, 0);
        ctl_text_right(t, r.x + x[8] - 4.0f, y, a->gs_kt == 0 ? "" : z, f->mono, dim);
        ctl_num(z, sizeof z, a->hdg == 0 ? 360 : a->hdg, 3);
        ctl_text_right(t, r.x + x[9] - 4.0f, y, z, f->mono, dim);
        ctl_num(z, sizeof z, a->squawk, 4);
        ctl_text_right(t, r.x + x[10] - 4.0f, y, z, f->mono, dim);
        return;
    }
    ctl_text(t, r.x + x[1] + 5.0f, r.y + 3.0f, x[2] - x[1] - 7.0f, a->callsign, f->bold, col);
    gw_copy(z, sizeof z, a->type);
    ctl_text(t, r.x + x[2] + 5.0f, r.y + 5.0f, x[3] - x[2] - 5.0f, z, f->small, dim);
    ctl_text(t, r.x + x[3] + 5.0f, r.y + 5.0f, x[4] - x[3] - 5.0f, a->rules == 'I' ? "IFR" : a->rules == 'V' ? "VFR" : "", f->small, dim);
    ctl_text(t, r.x + x[1] + 5.0f, r.y + 21.0f, r.w - x[1] - 10.0f, gone ? T(gui_sweatbox_list_gone) : e != NULL ? e->text : text, f->small, st);
    if (gone)
        return;
    if (!a->on_ground) {
        ctl_num(z, sizeof z, a->alt_ft, 0);
        ctl_text_right(t, r.x + x[6] - 4.0f, r.y + 5.0f, z, f->mono, dim);
    }
    if (a->gs_kt > 0) {
        ctl_num(z, sizeof z, a->gs_kt, 0);
        ctl_text_right(t, r.x + x[7] - 4.0f, r.y + 5.0f, z, f->mono, dim);
    }
}

void ctl_list(ctl *t, struct nk_rect r)
{
    struct nk_context *ctx = t->f->ctx;
    const gui_fonts *f = t->f->f;
    int table = r.w >= TABLE_W, at, i, n;
    const column *c = table ? TABLE : SMALL_LIST;
    float x[COLUMNS + 1], h = table ? ROW1_H : ROW2_H, hh = table ? 22.0f : 36.0f, width = r.w, y = r.y + 6.0f;
    struct nk_rect body;
    struct nk_vec2 o;
    char z[40];
    gm_str s;
    n = table ? 10 : 7;
    /* the search */
    gm_str_init(&s, z, sizeof z);
    if (t->filter[0] != '\0')
        gm_str_fmt(&s, T(gui_sweatbox_list_matching), (int)t->list.n, (int)t->v->nac);
    else
        gm_str_zpad(&s, t->v->nac, 1);
    gw_at(ctx, nk_rect(r.x + 8.0f, y, r.w - 78.0f, 26.0f));
    (void)sbw_edit(t->f, EDIT_FILTER, t->filter, (int)sizeof t->filter, nk_filter_default, T(gui_sweatbox_list_search),
                   NK_EDIT_FIELD);
    if (t->filter[0] != '\0') {
        gw_at(ctx, nk_rect(r.x + r.w - 98.0f, y + 2.0f, 24.0f, 22.0f));
        if (gw_button_flat(ctx, "x", GW_DIM))
            t->filter[0] = '\0';
    }
    ctl_text_right(t, r.x + r.w - 8.0f, y + 7.0f, z, f->small, GW_DIM);
    y += 32.0f;
    body = nk_rect(r.x, y + hh, r.w, r.y + r.h - y - hh);
    t->list_over = t->f->live && gw_in_rect(body, ctx->input.mouse.pos.x, ctx->input.mouse.pos.y);
    gw_copy(t->list.filter, sizeof t->list.filter, t->filter);
    (void)sct_list_update(&t->list, t->v->ac, t->v->nac, t->list_over);
    /* it stays where it was scrolled to, whatever comes above it */
    if (!t->list_over && t->list_y > 0 && t->list_top != 0 && (at = sct_list_find(&t->list, t->list_top)) >= 0)
        t->list_y = (nk_uint)((float)at * h + t->list_top_off);
    if (t->list_show && (at = sct_list_find(&t->list, t->sel)) >= 0) {
        if ((float)at * h < (float)t->list_y)
            t->list_y = (nk_uint)((float)at * h);
        else if ((float)(at + 1) * h > (float)t->list_y + body.h)
            t->list_y = (nk_uint)((float)(at + 1) * h - body.h + 1.0f);
    }
    t->list_show = 0;
    if ((float)t->list.n * h > body.h)
        width -= ctx->style.window.scrollbar_size.x + 2.0f;
    (void)widths(c, n, width, x);
    header(t, nk_rect(r.x, y, r.w, hh), c, n, x);
    if (t->list.n == 0) {
        const char *none = t->filter[0] ? T(gui_sweatbox_list_no_match) : T(gui_sweatbox_list_empty);
        (void)gw_lines(nk_window_get_canvas(ctx), f->ui, none, r.x + 14.0f, body.y + 16.0f, r.w - 28.0f, GW_FAINT, 1);
        return;
    }
    if (!ctl_scroll_begin(t, "sbx-list", body, &t->list_x, &t->list_y, (float)t->list.n * h, GW_BG, &o, &width))
        return;
    for (i = (int)((float)t->list_y / h); i < (int)t->list.n && (float)i * h < (float)t->list_y + body.h; i++)
        draw_row(t, &t->list.row[i], nk_rect(o.x, o.y + (float)i * h, width, h), x, table);
    ctl_scroll_end(t);
    i = (int)((float)t->list_y / h);
    t->list_top = i < (int)t->list.n ? t->list.row[i].ac.session : 0;
    t->list_top_off = (float)t->list_y - (float)i * h;
}

/* ---- the aircraft selected ------------------------------------------------------------------- */

void ctl_runway_ends(const sbx_apt *a, char names[][SBX_NAME_MAX + 1], int cap, int *n)
{
    size_t i;
    *n = 0;
    for (i = 0; a != NULL && i < a->ns; i++)
        if (a->s[i].kind == SBX_RUNWAY && *n + 2 <= cap) {
            gw_copy(names[(*n)++], SBX_NAME_MAX + 1, a->s[i].name);
            gw_copy(names[(*n)++], SBX_NAME_MAX + 1, a->s[i].name2);
        }
}

/* A row of choices, one of them on: 1 when another was taken. */
/* snug: each as wide as its word wants, for little room. */
static int pick_one(ctl *t, float x, float y, float w, const char *const *name, int n, int *sel, int snug)
{
    struct nk_context *ctx = t->f->ctx;
    int i, hit = 0;
    const struct nk_user_font *f = t->f->f->small;
    float each = (w - 3.0f * (float)(n - 1)) / (float)n, spare = w - 3.0f * (float)(n - 1);
    for (i = 0; i < n && snug; i++)
        spare -= gw_text_w(f, name[i]);
    for (i = 0; i < n; i++) {
        struct nk_style_button b = ctx->style.button;
        float tw = gw_text_w(f, name[i]);
        struct nk_rect r;
        if (snug)
            each = tw + spare / (float)n;
        r = nk_rect(x, y, each, 25.0f);
        x += each + 3.0f;
        b.normal = nk_style_item_color(i == *sel ? GW_ACCENT_DIM : GW_FIELD);
        b.hover = b.active = nk_style_item_color(i == *sel ? GW_ACCENT_DIM : GW_HOVER);
        b.border = 1.0f;
        b.border_color = i == *sel ? GW_ACCENT : GW_LINE;
        b.rounding = 4.0f;
        gw_at(ctx, r);
        if (nk_button_label_styled(ctx, &b, "") && i != *sel) {
            *sel = i;
            hit = 1;
        }
        ctl_text(t, r.x + (tw + 6.0f < each ? (each - tw) / 2.0f : 3.0f), y + 6.0f, each - 5.0f, name[i], f, i == *sel ? GW_TEXT : GW_DIM);
    }
    return hit;
}

int ctl_choices(ctl *t, float x, float y, float w, const char *const *name, int n, int *sel)
{
    return pick_one(t, x, y, w, name, n, sel, 0);
}

/* All runway ends, six in a row: the height it takes. */
float ctl_runways(ctl *t, float x, float y, float w, char names[][SBX_NAME_MAX + 1], int n, int *sel)
{
    int row;
    for (row = 0; row * 6 < n; row++) {
        const char *z[6];
        int i, k = n - row * 6 > 6 ? 6 : n - row * 6, on = *sel - row * 6;
        for (i = 0; i < k; i++)
            z[i] = names[row * 6 + i];
        on = on < 0 || on >= k ? -1 : on;
        if (ctl_choices(t, x, y + 28.0f * (float)row, w * (float)k / 6.0f - (k < 6 ? 1.5f : 0.0f), z, k, &on))
            *sel = row * 6 + on;
    }
    return 28.0f * (float)row;
}

static nk_flags number(ctl *t, int id, struct nk_rect r, const char *label, char *text, int cap, const char *hint, int off)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const struct nk_user_font *f = t->f->f->small;
    nk_flags fl;
    ctl_text(t, r.x + 1.0f, r.y, r.w, label, f, !off ? GW_DIM : nk_rgb(74, 84, 98));
    r.y += 16.0f;
    r.h = 27.0f;
    if (off) {
        nk_stroke_rect(cv, r, 4.0f, 1.0f, nk_rgb(32, 39, 49));
        ctl_text(t, r.x + 9.0f, r.y + 6.0f, r.w - 12.0f, hint, t->f->f->ui, nk_rgb(74, 84, 98));
        ctl_grey(t, r, off);
        return 0;
    }
    gw_at(t->f->ctx, r);
    fl = sbw_edit(t->f, id, text, cap, nk_filter_ascii, hint, (nk_flags)NK_EDIT_FIELD | (nk_flags)NK_EDIT_SIG_ENTER);
    return fl;
}

static void tell(ctl *t, uint64_t ac, const char *cmd, char *value)
{
    char z[40];
    gm_str s;
    if (value[0] == '\0' || !t->can)
        return;
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, cmd);
    gm_str_putc(&s, ' ');
    gm_str_puts(&s, value);
    value[0] = '\0';
    ctl_say(t, ac, z);
}

/* Over a field, "273 -> 120": what it has, and what it was told if that is something else. */
static void now_want(char *out, size_t cap, long long now, long long want, int width)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_zpad(&s, (uint64_t)(now < 0 ? 0 : now), width ? width : 1);
    if (want >= 0 && want != now) {
        gm_str_puts(&s, "\xe2\x86\x92");
        gm_str_zpad(&s, (uint64_t)want, width ? width : 1);
    }
}

static void press(ctl *t, uint64_t ac, const char *line)
{
    if (t->f->now - t->guard_at < PRESS_S) {
        sbw_say(t->w, SBW_WARN, T(gui_sweatbox_aircraft_changed));
        return;
    }
    if (line[0] != '\0' && line[strlen(line) - 1u] == ' ')
        ctl_write(t, line);
    else
        ctl_say(t, ac, line);
}

static float side_aircraft(ctl *t, const v2_sbx_aircraft *a, float x, float y, float w)
{
    const gui_fonts *f = t->f->f;
    sct_action v[SCT_ACTIONS];
    char names[24][SBX_NAME_MAX + 1], z[40];
    int n = 0, ground = sct_flies(a) ? 0 : LOOK_WHY(OFF_GROUND), i, rw = -1, off = ctl_off(t), turn;
    size_t k, na;
    float half = (w - 6.0f) / 2.0f, y0 = y;
    int what = a->st | (a->cleared_takeoff ? 0x100 : 0) | (a->traffic + 1) << 9;
    if (t->guard_ac != a->session || t->guard_st != what) {
        t->guard_ac = a->session;
        t->guard_st = what;
        t->guard_at = t->f->now;
    }
    turn = off ? off : ground ? ground : t->hdg[0] == '\0' ? LOOK_WHY(OFF_HDG) : SCT_PLAIN;
    now_want(z, sizeof z, a->hdg == 0 ? 360 : a->hdg, a->want_hdg == 0 ? 360 : a->want_hdg, 3);
    if (number(t, EDIT_HDG, nk_rect(x, y, 66.0f, 0), z, t->hdg, (int)sizeof t->hdg, T(gui_sweatbox_aircraft_heading), ground) & NK_EDIT_COMMITED)
        tell(t, a->session, "fh", t->hdg);
    if (ctl_button(t, nk_rect(x + 69.0f, y + 16.0f, 27.0f, 27.0f), T(gui_sweatbox_aircraft_left), "", turn))
        tell(t, a->session, "tl", t->hdg);
    if (ctl_button(t, nk_rect(x + 99.0f, y + 16.0f, 27.0f, 27.0f), T(gui_sweatbox_aircraft_right), "", turn))
        tell(t, a->session, "tr", t->hdg);
    now_want(z, sizeof z, a->alt_ft, a->want_alt, 0);
    if (number(t, EDIT_ALT, nk_rect(x + 134.0f, y, 74.0f, 0), z, t->alt, (int)sizeof t->alt, T(gui_sweatbox_aircraft_altitude), ground) & NK_EDIT_COMMITED)
        tell(t, a->session, "cm", t->alt);
    now_want(z, sizeof z, a->gs_kt, a->want_kt, 0);
    if (number(t, EDIT_SPD, nk_rect(x + 214.0f, y, w - 214.0f, 0), z, t->spd, (int)sizeof t->spd, T(gui_sweatbox_aircraft_speed),
               a->st == SBX_ST_TAKEOFF ? ground : 0) & NK_EDIT_COMMITED) /* on the ground: how fast it taxies */
        tell(t, a->session, ground ? "tspd" : "spd", t->spd);
    y += 53.0f;
    if (a->st == SBX_ST_FLYING) {
        ctl_runway_ends(t->apt, names, 24, &n);
        for (i = 0; i < n; i++)
            if (strcmp(names[i], t->runway) == 0)
                rw = i;
        if (rw < 0 && n > 0)
            rw = 0;
        if (n > 0) {
            y += ctl_runways(t, x, y, w, names, n, &rw) + 4.0f;
            gw_copy(t->runway, sizeof t->runway, names[rw]);
        }
    }
    na = sct_actions(a, n > 0 ? t->runway : "", v, SCT_ACTIONS);
    for (k = 0; k < na; k++)
        if (ctl_button(t, nk_rect(x + (k & 1u ? half + 6.0f : 0.0f), y + ACT_H * (float)(k / 2u), half, ACT_H - 4.0f), v[k].label, v[k].line,
                       v[k].kind | off))
            press(t, a->session, v[k].line);
    y += ACT_H * (float)((na + 1u) / 2u) + 6.0f;
    na = sct_landings(a, v);
    if (na > 0) {
        gw_text(nk_window_get_canvas(t->f->ctx), x, y, T(gui_sweatbox_aircraft_landing), f->small, GW_FAINT);
        y += 17.0f;
        for (k = 0; k < na; k++)
            if (ctl_button(t, nk_rect(x + (k & 1u ? half + 6.0f : 0.0f), y + ACT_H * (float)(k / 2u), half, ACT_H - 4.0f), v[k].label, v[k].line,
                           v[k].kind | off))
                press(t, a->session, v[k].line);
        y += 2.0f * ACT_H + 4.0f;
    }
    return y - y0;
}

/* Always at the same place, whatever the aircraft does. */
static void side_foot(ctl *t, const v2_sbx_aircraft *a, float x, float y, float w)
{
    static const struct {
        text_ref label;
        const char *line;
    } B[6] = {{TR(gui_sweatbox_aircraft_ident), "id"}, {TR(gui_sweatbox_aircraft_squawk), "sq "}, {TR(gui_sweatbox_aircraft_say), "say "},
              {TR(gui_sweatbox_aircraft_plan), "fp "}, {TR(gui_sweatbox_aircraft_rename), "rename "}, {TR(gui_sweatbox_aircraft_delete), "del"}};
    float third = (w - 12.0f) / 3.0f;
    int i, off = ctl_off(t);
    for (i = 0; i < 6; i++) {
        const char *line = i == 3 && a->rules != 'I' ? "vp " : B[i].line;
        if (ctl_button(t, nk_rect(x + (third + 6.0f) * (float)(i % 3), y + 32.0f * (float)(i / 3), third, 28.0f), text_get(text_lang_now, B[i].label), line,
                       (i == 5 ? LOOK_DANGER : line[strlen(line) - 1u] == ' ' ? SCT_ASK : SCT_PLAIN) | off)) {
            if (line[strlen(line) - 1u] == ' ')
                ctl_write(t, line);
            else
                ctl_say(t, a->session, line);
        }
    }
}

static const char *kind_of(const v2_sbx_aircraft *a)
{
    return a->engine == 'H' ? T(gui_sweatbox_aircraft_helicopter)
           : a->engine == 'J' ? a->weight == 'H' ? T(gui_sweatbox_aircraft_heavy_jet) : T(gui_sweatbox_aircraft_jet)
           : a->engine == 'T' ? T(gui_sweatbox_aircraft_turboprop) : a->engine == 'P' ? T(gui_sweatbox_aircraft_piston) : "";
}

static void altitude(gm_str *s, uint32_t ft)
{
    if (ft >= 18000u) {
        gm_str_puts(s, "FL");
        gm_str_zpad(s, ft / 100u, 3);
    } else
        gm_str_fmt(s, T(gui_sweatbox_aircraft_feet), (int)ft);
}

static void side_head(ctl *t, const v2_sbx_aircraft *a, float x, float y, float w)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const gui_fonts *f = t->f->f;
    const ctl_error *e = ctl_error_of(t, a->session);
    char z[200], code[8];
    gm_str s;
    float cw = gw_text_w(f->title, a->callsign);
    gw_text(cv, x, y, a->callsign, f->title, GW_TEXT);
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, a->type);
    gm_str_puts(&s, a->rules == 'I' ? "  IFR  " : a->rules == 'V' ? "  VFR  " : "  ");
    gm_str_puts(&s, kind_of(a));
    ctl_text(t, x + cw + 10.0f, y + 7.0f, w - cw - 44.0f, z, f->small, GW_DIM);
    gw_at(ctx, nk_rect(x + w - 26.0f, y - 2.0f, 28.0f, 28.0f));
    if (gw_button_flat(ctx, "x", GW_DIM))
        ctl_select(t, 0, 0);
    y += 28.0f;
    if (e != NULL) { /* in place of the plan, so that nothing moves */
        struct nk_rect r = nk_rect(x - 4.0f, y, w + 8.0f, 38.0f);
        nk_fill_rect(cv, r, 5.0f, nk_rgb(72, 28, 33));
        ctl_text(t, r.x + 8.0f, r.y + 4.0f, r.w - 36.0f, e->line, f->mono, nk_rgb(224, 168, 168));
        ctl_text(t, r.x + 8.0f, r.y + 20.0f, r.w - 16.0f, e->text, f->small, GW_TEXT);
        gw_at(ctx, nk_rect(r.x + r.w - 26.0f, r.y, 24.0f, 20.0f));
        if (gw_button_flat(ctx, "x", GW_TEXT))
            ctl_forgive(t, a->session);
    } else {
        gm_str_init(&s, z, sizeof z);
        if (a->dep[0] || a->arr[0]) {
            gm_str_puts(&s, a->dep[0] ? a->dep : "?");
            gm_str_puts(&s, " \xe2\x86\x92 ");
            gm_str_puts(&s, a->arr[0] ? a->arr : "?");
            gm_str_puts(&s, "  ");
            altitude(&s, a->cruise_ft);
        } else
            gm_str_puts(&s, T(gui_sweatbox_aircraft_no_plan));
        ctl_text(t, x, y + 3.0f, w - 60.0f, z, f->mono, GW_DIM);
        gm_str_init(&s, code, sizeof code);
        gm_str_zpad(&s, a->squawk, 4);
        gm_str_init(&s, z, sizeof z);
        if (a->xpdr == SBX_XPDR_STANDBY)
            gm_str_fmt(&s, T(gui_sweatbox_aircraft_code_standby), code);
        else if (a->xpdr == SBX_XPDR_IDENT)
            gm_str_fmt(&s, T(gui_sweatbox_aircraft_code_ident), code);
        else
            gm_str_puts(&s, code);
        ctl_text_right(t, x + w, y + 3.0f, z, f->mono, a->xpdr == SBX_XPDR_IDENT ? GW_OK : GW_DIM);
        ctl_text(t, x, y + 20.0f, w, a->route[0] ? a->route : a->remarks, f->small, GW_FAINT);
    }
    y += 44.0f;
    ctl_text(t, x, y, w, a->status, f->bold, sct_waits(a) == 2 ? GW_WARN : GW_TEXT);
    ctl_text(t, x, y + 19.0f, w, a->todo, f->small, GW_DIM);
}

/* ---- new aircraft ------------------------------------------------------------------------------- */

void ctl_add_line(const ctl *t, const char *where, char *out, size_t cap)
{
    gm_str s;
    size_t i;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, "add ");
    gm_str_putc(&s, "iv"[t->add_rules]);
    gm_str_putc(&s, ' ');
    gm_str_putc(&s, "smlh"[t->add_weight]);
    gm_str_putc(&s, ' ');
    gm_str_putc(&s, "ptjh"[t->add_engine]);
    gm_str_putc(&s, ' ');
    for (i = 0; where[i] != '\0'; i++)
        gm_str_putc(&s, where[i] >= 'A' && where[i] <= 'Z' ? (char)(where[i] - 'A' + 'a') : where[i]);
    if (t->add_type[0] != '\0') {
        gm_str_putc(&s, ' ');
        gm_str_puts(&s, t->add_type);
    }
}

static void delete_all(void *ud, int answer)
{
    ctl *t = ud;
    if (answer == 0)
        ctl_say(t, 0, "delall");
}

static const char *free_stand(const ctl *t)
{
    size_t i, k;
    for (i = 0; t->apt != NULL && i < t->apt->ns; i++) {
        if (t->apt->s[i].kind != SBX_PARKING)
            continue;
        for (k = 0; k < t->v->nac; k++)
            if (t->v->ac[k].on_ground && strcmp(t->v->ac[k].on, t->apt->s[i].name) == 0)
                break;
        if (k == t->v->nac)
            return t->apt->s[i].name;
    }
    return NULL;
}

static float side_add(ctl *t, float x, float y, float w)
{
    static const char *const rules[] = {"IFR", "VFR"};
    const char *const how[] = {T(gui_sweatbox_add_on_stand), T(gui_sweatbox_add_on_final), T(gui_sweatbox_add_inbound)};
    const char *const weight[] = {T(gui_sweatbox_add_small), T(gui_sweatbox_add_small_plus), T(gui_sweatbox_add_large), T(gui_sweatbox_add_heavy)};
    const char *const engine[] = {T(gui_sweatbox_add_piston), T(gui_sweatbox_add_turboprop), T(gui_sweatbox_add_jet), T(gui_sweatbox_add_helicopter)};
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    char names[24][SBX_NAME_MAX + 1], where[48], line[80];
    float y0 = y, third = (w - 12.0f) / 3.0f;
    int n, off = ctl_off(t), none = 0, fits = sbx_type_combination("SMLH"[t->add_weight], "PTJH"[t->add_engine]);
    gm_str s;
    const char *stand;
    ctl_runway_ends(t->apt, names, 24, &n);
    t->add_runway = t->add_runway < n ? t->add_runway : 0;
    if (n == 0)
        none = LOOK_WHY(t->apt == NULL ? OFF_AIRPORT : OFF_RUNWAY);
    (void)ctl_choices(t, x, y, w, how, 3, &t->add_how);
    y += 33.0f;
    (void)ctl_choices(t, x, y, w * 0.4f, rules, 2, &t->add_rules);
    gw_at(t->f->ctx, nk_rect(x + w * 0.4f + 8.0f, y, w * 0.6f - 8.0f, 25.0f));
    (void)sbw_edit(t->f, EDIT_ADD_TYPE, t->add_type, (int)sizeof t->add_type, gw_filter_label, T(gui_sweatbox_add_type), NK_EDIT_FIELD);
    gw_upper(t->add_type);
    y += 29.0f;
    (void)ctl_choices(t, x, y, w, weight, 4, &t->add_weight);
    y += 28.0f;
    (void)ctl_choices(t, x, y, w, engine, 4, &t->add_engine);
    y += 33.0f;
    /* where: these fields are for the button; on the map a click says it */
    gm_str_init(&s, where, sizeof where);
    if (t->add_how == ADD_STAND) {
        stand = free_stand(t);
        ctl_text(t, x, y + 53.0f, w, stand != NULL ? T(gui_sweatbox_add_click_stand) : T(gui_sweatbox_off_stand), f->small, GW_DIM);
        y += 28.0f;
        if (stand != NULL) {
            gm_str_putc(&s, '@');
            gm_str_puts(&s, stand);
        }
        y += 49.0f; /* as high as the others, so that the button stays where it is */
    } else if (t->add_how == ADD_FINAL) {
        (void)number(t, EDIT_ADD_MILES, nk_rect(x, y, third, 0), T(gui_sweatbox_add_miles), t->add_miles, (int)sizeof t->add_miles, "8", 0);
        ctl_text(t, x + third + 6.0f, y + 23.0f, w - third - 6.0f, T(gui_sweatbox_add_click_final), f->small, GW_DIM);
        y += 77.0f;
        if (n > 0 && t->add_miles[0]) {
            gm_str_puts(&s, names[t->add_runway]);
            gm_str_putc(&s, ' ');
            gm_str_puts(&s, t->add_miles);
        }
    } else {
        (void)number(t, EDIT_ADD_BEARING, nk_rect(x, y, third, 0), T(gui_sweatbox_add_bearing), t->add_bearing, (int)sizeof t->add_bearing, "360", 0);
        (void)number(t, EDIT_ADD_MILES, nk_rect(x + third + 6.0f, y, third, 0), T(gui_sweatbox_add_miles), t->add_miles, (int)sizeof t->add_miles, "8", 0);
        (void)number(t, EDIT_ADD_ALT, nk_rect(x + 2.0f * (third + 6.0f), y, third, 0), T(gui_sweatbox_add_altitude), t->add_alt, (int)sizeof t->add_alt, "2500", 0);
        ctl_text(t, x, y + 53.0f, w, T(gui_sweatbox_add_click_where), f->small, GW_DIM);
        y += 77.0f;
        if (t->add_bearing[0] && t->add_miles[0] && t->add_alt[0]) {
            gm_str_putc(&s, '-');
            gm_str_puts(&s, t->add_bearing);
            gm_str_putc(&s, ' ');
            gm_str_puts(&s, t->add_miles);
            gm_str_putc(&s, ' ');
            gm_str_puts(&s, t->add_alt);
        }
    }
    ctl_add_line(t, where, line, sizeof line);
    if (fits) {
        int why = off ? off : t->apt == NULL ? LOOK_WHY(OFF_AIRPORT) : where[0] != '\0' ? 0
                  : t->add_how == ADD_STAND ? LOOK_WHY(OFF_STAND) : t->add_how != ADD_FINAL ? LOOK_WHY(OFF_WHERE)
                  : none ? none : LOOK_WHY(OFF_MILES);
        if (ctl_button(t, nk_rect(x, y, w, 30.0f), T(gui_sweatbox_add_add), where[0] ? line : "", (why ? why : SCT_FIRST) | LOOK_STAYS))
            ctl_say(t, 0, line);
    } else
        ctl_text(t, x, y + 8.0f, w, T(gui_sweatbox_add_no_type), f->small, GW_WARN);
    y += 40.0f;
    if (n > 0) {
        gw_text(cv, x, y, T(gui_sweatbox_add_runway), f->small, GW_FAINT);
        y += 17.0f;
        y += ctl_runways(t, x, y, w, names, n, &t->add_runway) + 8.0f;
    }
    nk_stroke_line(cv, x, y, x + w, y, 1.0f, GW_LINE);
    y += 10.0f;
    gw_text(cv, x, y, T(gui_sweatbox_add_many), f->small, GW_FAINT);
    y += 19.0f;
    (void)number(t, EDIT_ARR_N, nk_rect(x, y, third, 0), T(gui_sweatbox_add_arrivals), t->arr_n, (int)sizeof t->arr_n, "5", 0);
    (void)number(t, EDIT_ARR_NM, nk_rect(x + third + 6.0f, y, third, 0), T(gui_sweatbox_add_apart), t->arr_nm, (int)sizeof t->arr_nm, "5", 0);
    (void)number(t, EDIT_ARR_MIX, nk_rect(x + 2.0f * (third + 6.0f), y, third, 0), T(gui_sweatbox_add_mix), t->arr_mix, (int)sizeof t->arr_mix, "jjt", 0);
    y += 48.0f;
    gm_str_init(&s, line, sizeof line);
    gm_str_puts(&s, "arrivals ");
    if (n > 0)
        gm_str_puts(&s, names[t->add_runway]);
    gm_str_putc(&s, ' ');
    gm_str_puts(&s, t->arr_n);
    if (t->arr_nm[0]) {
        gm_str_putc(&s, ' ');
        gm_str_puts(&s, t->arr_nm);
    }
    if (t->arr_mix[0]) {
        gm_str_putc(&s, ' ');
        gm_str_puts(&s, t->arr_mix);
    }
    for (n = 0; line[n] != '\0'; n++)
        line[n] = line[n] >= 'A' && line[n] <= 'Z' ? (char)(line[n] - 'A' + 'a') : line[n];
    if (ctl_button(t, nk_rect(x, y, w, 28.0f), T(gui_sweatbox_add_add_arrivals), line,
                   off ? off : none ? none : t->arr_n[0] == '\0' ? LOOK_WHY(OFF_COUNT) : SCT_PLAIN))
        ctl_say(t, 0, line);
    y += 38.0f;
    (void)number(t, EDIT_DEP_N, nk_rect(x, y, third, 0), T(gui_sweatbox_add_departures), t->dep_n, (int)sizeof t->dep_n, "5", 0);
    (void)number(t, EDIT_DEP_MIX, nk_rect(x + third + 6.0f, y, third, 0), T(gui_sweatbox_add_mix), t->dep_mix, (int)sizeof t->dep_mix, "jjt", 0);
    y += 48.0f;
    gm_str_init(&s, line, sizeof line);
    gm_str_puts(&s, "departures ");
    gm_str_puts(&s, t->dep_n);
    if (t->dep_mix[0]) {
        gm_str_putc(&s, ' ');
        gm_str_puts(&s, t->dep_mix);
    }
    if (ctl_button(t, nk_rect(x, y, w, 28.0f), T(gui_sweatbox_add_add_departures), line,
                   off ? off : t->apt == NULL ? LOOK_WHY(OFF_AIRPORT) : t->dep_n[0] == '\0' ? LOOK_WHY(OFF_COUNT) : SCT_PLAIN))
        ctl_say(t, 0, line);
    return y + 34.0f - y0;
}

void ctl_side(ctl *t, struct nk_rect r)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const gui_fonts *f = t->f->f;
    const v2_sbx_aircraft *a = ctl_sel(t);
    float x = r.x + 13.0f, w = r.w - 26.0f, y = r.y + 10.0f, foot = 72.0f, width;
    int plan = 0;
    static float tall = 600.0f; /* what the part in the middle needed last */
    struct nk_rect body;
    struct nk_vec2 o;
    nk_fill_rect(cv, r, 0.0f, GW_PANEL);
    nk_stroke_line(cv, r.x + 0.5f, r.y, r.x + 0.5f, r.y + r.h, 1.0f, GW_LINE);
    if (t->side == SIDE_ADD) {
        gw_text(cv, x, y, T(gui_sweatbox_add_title), f->title, GW_TEXT);
        gw_at(ctx, nk_rect(x + w - 26.0f, y - 2.0f, 28.0f, 28.0f));
        if (gw_button_flat(ctx, "x", GW_DIM))
            t->side = SIDE_AIRCRAFT;
        foot = 40.0f;
        body = nk_rect(r.x + 2.0f, y + 32.0f, r.w - 2.0f, r.h - 42.0f - foot);
        if (ctl_scroll_begin(t, "sbx-side", body, &t->side_x, &t->side_y, tall, GW_PANEL, &o, &width)) {
            tall = side_add(t, x, o.y, width - 24.0f);
            ctl_scroll_end(t);
        }
        y = r.y + r.h - foot;
        nk_stroke_line(cv, r.x + 1.0f, y, r.x + r.w, y, 1.0f, GW_LINE);
        if (ctl_button(t, nk_rect(x, y + 7.0f, (w - 6.0f) / 2.0f, 27.0f), T(gui_sweatbox_add_scenario), "", LOOK_ASK | ctl_off(t)))
            t->desk = DESK_SCENARIOS;
        if (ctl_button(t, nk_rect(x + (w + 6.0f) / 2.0f, y + 7.0f, (w - 6.0f) / 2.0f, 27.0f), T(gui_sweatbox_add_delete_all), "delall",
                       LOOK_DANGER | (ctl_off(t) ? ctl_off(t) : t->v->nac + t->s->waiting > 0 ? 0 : LOOK_WHY(OFF_EMPTY)))) {
            sbw_question q;
            memset(&q, 0, sizeof q);
            q.title = T(gui_sweatbox_add_delete_title);
            q.text = T(gui_sweatbox_add_delete_text);
            q.answer[0] = T(gui_sweatbox_add_delete_yes);
            q.answer[1] = T(gui_sweatbox_add_delete_no);
            q.danger = 0;
            q.done = delete_all;
            q.ud = t;
            sbw_ask(t->w, &q);
        }
        return;
    }
    if (a == NULL) {
        int n = 0;
        size_t i;
        char z[160];
        for (i = 0; i < t->v->nac; i++)
            n += sct_waits(&t->v->ac[i]) == 2;
        gw_text(cv, x, y, T(gui_sweatbox_aircraft_none), f->bold, GW_DIM);
        y += 26.0f;
        y += gw_lines(cv, f->ui, T(gui_sweatbox_aircraft_none_hint), x, y, w, GW_FAINT, 1) + 10.0f;
        (void)text_snprintf(z, sizeof z, TN(gui_sweatbox_aircraft_waiting, n), n);
        ctl_text(t, x, y, w, n == 0 ? T(gui_sweatbox_control_nobody_waits) : z, f->ui, n ? GW_WARN : GW_FAINT);
        y += 24.0f;
        for (i = 0; i < t->v->nac && y + 60.0f < r.y + r.h; i++) {
            const v2_sbx_aircraft *q = &t->v->ac[i];
            if (sct_waits(q) != 2)
                continue;
            if (ctl_button(t, nk_rect(x, y, w, 26.0f), "", "", SCT_PLAIN))
                ctl_select(t, q->session, 1);
            ctl_text(t, x + 10.0f, y + 5.0f, 82.0f, q->callsign, f->ui, GW_TEXT);
            ctl_text(t, x + 96.0f, y + 6.0f, w - 104.0f, q->status, f->small, GW_WARN);
            y += 29.0f;
        }
        if (y + 130.0f < r.y + r.h)
            (void)ctl_nav_offer(t, x, y + 14.0f, w);
        if (t->brief != NULL && ctl_button(t, nk_rect(x, r.y + r.h - 36.0f, w, 27.0f), T(gui_sweatbox_aircraft_briefing), "", SCT_PLAIN))
            t->brief_open = !t->brief_open;
        return;
    }
    side_head(t, a, x, y, w);
    y += 115.0f;
    y += ctl_plan_back(t, a, x, y, w);
    if (ctl_plan_has(t, a)) { /* two views of it: what it is told now, and where it goes */
        const char *view[2];
        int was = t->nav->plan;
        view[0] = T(gui_sweatbox_plan_view_instructions);
        view[1] = T(gui_sweatbox_plan_view_plan);
        if (ctl_choices(t, x, y, w, view, 2, &t->nav->plan) && was != t->nav->plan)
            t->side_y = 0;
        y += 32.0f;
        plan = t->nav->plan;
    }
    body = nk_rect(r.x + 2.0f, y, r.w - 2.0f, r.y + r.h - y - foot);
    if (ctl_scroll_begin(t, "sbx-side", body, &t->side_x, &t->side_y, tall, GW_PANEL, &o, &width)) {
        tall = plan ? ctl_plan_panel(t, a, x, o.y, width - 24.0f) : side_aircraft(t, a, x, o.y, width - 24.0f);
        ctl_scroll_end(t);
        if (plan && t->nav->leg_new && t->nav->leg_open > 0 && t->nav->leg_end > 0.0f) { /* what the click opened, as far down as it goes */
            float under = t->nav->leg_end - (body.y + body.h);
            if (under > 0.0f)
                t->side_y += (nk_uint)(under + 6.0f);
            t->nav->leg_new = 0;
        }
        t->nav->leg_end = 0.0f;
    }
    y = r.y + r.h - foot;
    nk_stroke_line(cv, r.x + 1.0f, y, r.x + r.w, y, 1.0f, GW_LINE);
    side_foot(t, a, x, y + 8.0f, w);
}

/* ---- the conversation --------------------------------------------------------------------------- */

static int log_shows(const ctl *t, const sbxc_line *l)
{
    if (l->kind == V2_SBX_R_OK && l->text[0] == '\0')
        return 0; /* its command has a mark */
    switch (t->log) {
    case LOG_THIS: return t->sel != 0 && l->aircraft == t->sel;
    case LOG_REPORTS: return l->kind == V2_SBX_R_REPORT;
    case LOG_ERRORS: return l->kind == V2_SBX_R_ERROR;
    default: return 1;
    }
}

void ctl_log(ctl *t, struct nk_rect r)
{
    const char *const names[LOG_FILTERS] = {T(gui_sweatbox_conversation_all), T(gui_sweatbox_conversation_this), T(gui_sweatbox_conversation_reports),
                                            T(gui_sweatbox_conversation_errors)};
    static const sbxc_line *l[SBXC_LINES];
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const gui_fonts *f = t->f->f;
    size_t n = sbxc_lines(sbw_box(t->w), 0, l, SBXC_LINES), i, shown = 0;
    struct nk_rect body = nk_rect(r.x, r.y + 30.0f, r.w, r.h - 30.0f);
    float inner = r.w - ctx->style.window.scrollbar_size.x - 2.0f, text_x = 128.0f, total = 6.0f, y, width;
    struct nk_vec2 o;
    nk_fill_rect(cv, r, 0.0f, GW_BG);
    if (pick_one(t, r.x + 8.0f, r.y + 3.0f, r.w - 98.0f < 330.0f ? r.w - 98.0f < 190.0f ? 190.0f : r.w - 98.0f : 330.0f, names, LOG_FILTERS,
                 &t->log, r.w < 430.0f))
        t->log_follow = 1;
    for (i = 0; i < n; i++) {
        size_t k = (size_t)(l[i]->seq % SBXC_LINES);
        if (!log_shows(t, l[i]))
            continue;
        if (t->tall[k].seq != l[i]->seq || t->tall[k].w != inner) {
            t->tall[k].seq = l[i]->seq;
            t->tall[k].w = inner;
            t->tall[k].h = gw_lines(cv, l[i]->kind == 0 ? f->mono : f->small, l[i]->text[0] ? l[i]->text : " ", 0, 0,
                                    inner - text_x - 26.0f, GW_TEXT, 0) + 1.0f;
        }
        total += t->tall[k].h;
        l[shown++] = l[i];
    }
    if (t->log_follow)
        t->log_y = (nk_uint)(total > body.h ? total - body.h + 0.999f : 0.0f);
    else {
        gw_at(ctx, nk_rect(r.x + r.w - 86.0f, r.y + 3.0f, 78.0f, 25.0f));
        nk_style_push_font(ctx, f->small);
        if (gw_button_flat(ctx, T(gui_sweatbox_conversation_newest), GW_ACCENT))
            t->log_follow = 1;
        nk_style_pop_font(ctx);
    }
    if (shown == 0) {
        ctl_text(t, r.x + 14.0f, body.y + 10.0f, r.w - 28.0f,
                 t->log == LOG_THIS && t->sel == 0 ? T(gui_sweatbox_conversation_select)
                 : t->log == LOG_ERRORS ? T(gui_sweatbox_conversation_no_errors) : T(gui_sweatbox_conversation_empty), f->small, GW_FAINT);
        return;
    }
    if (!ctl_scroll_begin(t, "sbx-log", body, &t->log_x, &t->log_y, total, GW_BG, &o, &width))
        return;
    y = 2.0f;
    for (i = 0; i < shown; i++) {
        const sbxc_line *q = l[i];
        float h = t->tall[q->seq % SBXC_LINES].h, sy = o.y + y;
        y += h;
        if (sy + h < body.y || sy > body.y + body.h)
            continue;
        {
            struct nk_color c = q->kind == V2_SBX_R_ERROR ? GW_ERR : q->kind == 0 ? GW_ACCENT : q->kind == V2_SBX_R_NOTICE ? GW_DIM
                                : q->kind == V2_SBX_R_COMMAND ? nk_rgb(150, 170, 200) : GW_TEXT;
            struct nk_style_button b = ctx->style.button;
            char z[16];
            const ctl_stamp *at = &t->stamp[q->seq % SBXC_LINES];
            b.normal = nk_style_item_color(C_NONE);
            b.hover = b.active = nk_style_item_color(q->aircraft != 0 ? nk_rgb(23, 29, 38) : C_NONE);
            b.border = 0.0f;
            b.rounding = 3.0f;
            gw_at(ctx, nk_rect(o.x + 4.0f, sy, width - 6.0f, h));
            if (nk_button_label_styled(ctx, &b, "") && q->aircraft != 0 && sbxc_aircraft(sbw_box(t->w), q->aircraft) != NULL)
                ctl_select(t, q->aircraft, 1);
            if (at->seq == q->seq) {
                ctl_time(z, sizeof z, at->s);
                gw_text(cv, o.x + 10.0f, sy + 2.0f, z, f->small, GW_FAINT);
            }
            ctl_text(t, o.x + 60.0f, sy + 2.0f, 64.0f, q->callsign, f->small, q->aircraft == t->sel && t->sel != 0 ? GW_ACCENT : GW_DIM);
            (void)gw_lines(cv, q->kind == 0 ? f->mono : f->small, q->text, o.x + text_x, sy + 2.0f, inner - text_x - 26.0f, c, 1);
            if (q->kind == 0) { /* done, refused, or on its way */
                int res = t->result[q->cmd % sizeof t->result];
                ctl_text_right(t, o.x + inner - 8.0f, sy + 2.0f, res == 1 ? "\xe2\x9c\x93" : res == 2 ? "x" : "\xe2\x80\xa6", f->small,
                               res == 1 ? GW_OK : res == 2 ? GW_ERR : GW_DIM);
            }
        }
    }
    ctl_scroll_end(t);
    /* wheel and bar: away from the end it stays where it is */
    t->log_follow = (float)t->log_y + body.h >= total - 3.0f;
}

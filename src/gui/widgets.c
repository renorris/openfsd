/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's look and its own widgets (widgets.h). */
#include "gui/widgets.h"

#include <math.h>
#include <string.h>

#include "crypto/aead.h"

/* A dark slate theme with one blue accent. */
const struct nk_color GW_BG = {13, 17, 23, 255};
const struct nk_color GW_PANEL = {20, 26, 34, 255};
const struct nk_color GW_CARD = {26, 33, 43, 250};
const struct nk_color GW_FIELD = {11, 15, 20, 255};
const struct nk_color GW_LINE = {44, 54, 68, 255};
const struct nk_color GW_HOVER = {34, 43, 56, 255};
const struct nk_color GW_TEXT = {226, 232, 240, 255};
const struct nk_color GW_DIM = {145, 157, 172, 255};
const struct nk_color GW_FAINT = {92, 104, 120, 255};
const struct nk_color GW_ACCENT = {64, 140, 255, 255};
const struct nk_color GW_ACCENT_DIM = {30, 58, 98, 255};
const struct nk_color GW_OK = {74, 214, 128, 255};
const struct nk_color GW_WARN = {245, 184, 78, 255};
const struct nk_color GW_ERR = {248, 113, 113, 255};

static struct nk_color mix(struct nk_color a, struct nk_color b, float t)
{
    return nk_rgba((nk_byte)(a.r + (b.r - a.r) * t), (nk_byte)(a.g + (b.g - a.g) * t),
                   (nk_byte)(a.b + (b.b - a.b) * t), (nk_byte)(a.a + (b.a - a.a) * t));
}

void gw_style(struct nk_context *ctx)
{
    struct nk_color t[NK_COLOR_COUNT];
    struct nk_style *s = &ctx->style;
    int i;
    for (i = 0; i < NK_COLOR_COUNT; i++)
        t[i] = GW_PANEL;
    t[NK_COLOR_TEXT] = GW_TEXT;
    t[NK_COLOR_WINDOW] = GW_BG;
    t[NK_COLOR_HEADER] = GW_PANEL;
    t[NK_COLOR_BORDER] = GW_LINE;
    t[NK_COLOR_BUTTON] = GW_PANEL;
    t[NK_COLOR_BUTTON_HOVER] = GW_HOVER;
    t[NK_COLOR_BUTTON_ACTIVE] = mix(GW_HOVER, GW_LINE, 0.5f);
    t[NK_COLOR_TOGGLE] = GW_FIELD;
    t[NK_COLOR_TOGGLE_HOVER] = GW_HOVER;
    t[NK_COLOR_TOGGLE_CURSOR] = GW_ACCENT;
    t[NK_COLOR_SELECT] = GW_PANEL;
    t[NK_COLOR_SELECT_ACTIVE] = GW_ACCENT_DIM;
    t[NK_COLOR_SLIDER] = GW_FIELD;
    t[NK_COLOR_SLIDER_CURSOR] = GW_ACCENT;
    t[NK_COLOR_SLIDER_CURSOR_HOVER] = GW_ACCENT;
    t[NK_COLOR_SLIDER_CURSOR_ACTIVE] = GW_ACCENT;
    t[NK_COLOR_PROPERTY] = GW_FIELD;
    t[NK_COLOR_EDIT] = GW_FIELD;
    t[NK_COLOR_EDIT_CURSOR] = GW_TEXT;
    t[NK_COLOR_COMBO] = GW_FIELD;
    t[NK_COLOR_CHART] = GW_FIELD;
    t[NK_COLOR_CHART_COLOR] = GW_ACCENT;
    t[NK_COLOR_CHART_COLOR_HIGHLIGHT] = GW_WARN;
    t[NK_COLOR_SCROLLBAR] = nk_rgba(0, 0, 0, 0);
    t[NK_COLOR_SCROLLBAR_CURSOR] = GW_LINE;
    t[NK_COLOR_SCROLLBAR_CURSOR_HOVER] = mix(GW_LINE, GW_DIM, 0.3f);
    t[NK_COLOR_SCROLLBAR_CURSOR_ACTIVE] = mix(GW_LINE, GW_DIM, 0.5f);
    t[NK_COLOR_TAB_HEADER] = GW_PANEL;
    t[NK_COLOR_KNOB] = GW_FIELD;
    t[NK_COLOR_KNOB_CURSOR] = GW_ACCENT;
    t[NK_COLOR_KNOB_CURSOR_HOVER] = GW_ACCENT;
    t[NK_COLOR_KNOB_CURSOR_ACTIVE] = GW_ACCENT;
    nk_style_from_table(ctx, t);

    s->window.padding = nk_vec2(12, 10);
    s->window.spacing = nk_vec2(8, 6);
    s->window.group_padding = nk_vec2(8, 6);
    s->window.scrollbar_size = nk_vec2(6, 6);
    s->window.border = 1.0f;
    s->window.group_border = 1.0f;
    s->window.rounding = 0.0f;
    s->window.min_row_height_padding = 4.0f;
    s->window.border_color = GW_LINE;
    s->window.group_border_color = GW_LINE;
    s->window.header.padding = nk_vec2(10, 6);

    s->button.rounding = 6.0f;
    s->button.border = 1.0f;
    s->button.border_color = GW_LINE;
    s->button.padding = nk_vec2(10, 4);
    s->button.text_normal = GW_TEXT;
    s->button.text_hover = GW_TEXT;
    s->button.text_active = GW_TEXT;

    s->edit.rounding = 6.0f;
    s->edit.border = 1.0f;
    s->edit.border_color = GW_LINE;
    s->edit.padding = nk_vec2(8, 6);
    s->edit.normal = nk_style_item_color(GW_FIELD);
    s->edit.hover = nk_style_item_color(GW_FIELD);
    s->edit.active = nk_style_item_color(GW_FIELD);
    s->edit.cursor_normal = GW_TEXT;
    s->edit.cursor_hover = GW_TEXT;
    s->edit.text_normal = GW_TEXT;
    s->edit.text_hover = GW_TEXT;
    s->edit.text_active = GW_TEXT;
    s->edit.selected_normal = GW_ACCENT_DIM;
    s->edit.selected_hover = GW_ACCENT_DIM;
    s->edit.selected_text_normal = GW_TEXT;
    s->edit.selected_text_hover = GW_TEXT;
    s->edit.cursor_size = 1.5f;

    s->selectable.rounding = 6.0f;
    s->selectable.padding = nk_vec2(8, 2);
    s->selectable.normal = nk_style_item_color(nk_rgba(0, 0, 0, 0));
    s->selectable.hover = nk_style_item_color(GW_HOVER);
    s->selectable.pressed = nk_style_item_color(GW_HOVER);
    s->selectable.normal_active = nk_style_item_color(GW_ACCENT_DIM);
    s->selectable.hover_active = nk_style_item_color(GW_ACCENT_DIM);
    s->selectable.pressed_active = nk_style_item_color(GW_ACCENT_DIM);
    s->selectable.text_normal = GW_DIM;
    s->selectable.text_hover = GW_TEXT;
    s->selectable.text_pressed = GW_TEXT;
    s->selectable.text_normal_active = GW_TEXT;
    s->selectable.text_hover_active = GW_TEXT;
    s->selectable.text_pressed_active = GW_TEXT;

    s->checkbox.normal = nk_style_item_color(GW_FIELD);
    s->checkbox.hover = nk_style_item_color(GW_HOVER);
    s->checkbox.active = nk_style_item_color(GW_FIELD);
    s->checkbox.cursor_normal = nk_style_item_color(GW_ACCENT);
    s->checkbox.cursor_hover = nk_style_item_color(GW_ACCENT);
    s->checkbox.border = 1.0f;
    s->checkbox.border_color = GW_LINE;
    s->checkbox.padding = nk_vec2(3, 3);
    s->checkbox.spacing = 8.0f;
    s->checkbox.text_normal = GW_TEXT;
    s->checkbox.text_hover = GW_TEXT;
    s->checkbox.text_active = GW_TEXT;

    s->progress.rounding = 4.0f;
    s->progress.cursor_rounding = 4.0f;
    s->progress.normal = nk_style_item_color(GW_FIELD);
    s->progress.hover = nk_style_item_color(GW_FIELD);
    s->progress.active = nk_style_item_color(GW_FIELD);
    s->progress.cursor_normal = nk_style_item_color(GW_ACCENT);
    s->progress.cursor_hover = nk_style_item_color(GW_ACCENT);
    s->progress.cursor_active = nk_style_item_color(GW_ACCENT);
    s->progress.padding = nk_vec2(0, 0);

    s->combo.rounding = 6.0f;
    s->combo.border = 1.0f;
    s->combo.border_color = GW_LINE;
    s->combo.normal = nk_style_item_color(GW_FIELD);
    s->combo.hover = nk_style_item_color(GW_HOVER);
    s->combo.active = nk_style_item_color(GW_FIELD);
    s->combo.label_normal = GW_TEXT;
    s->combo.label_hover = GW_TEXT;
    s->combo.label_active = GW_TEXT;
    s->combo.content_padding = nk_vec2(8, 4);
    s->combo.button_padding = nk_vec2(6, 11);
    s->combo.button.normal = nk_style_item_color(nk_rgba(0, 0, 0, 0));
    s->combo.button.hover = nk_style_item_color(nk_rgba(0, 0, 0, 0));
    s->combo.button.active = nk_style_item_color(nk_rgba(0, 0, 0, 0));
    s->combo.button.border = 0.0f;
    s->combo.button.text_normal = GW_DIM;
    s->combo.button.text_hover = GW_TEXT;
    s->combo.button.text_active = GW_TEXT;
    s->combo.symbol_normal = GW_DIM;
    s->combo.symbol_hover = GW_TEXT;
    s->combo.symbol_active = GW_TEXT;
    s->contextual_button.padding = nk_vec2(8, 4);

    s->scrollv.rounding = 3.0f;
    s->scrollv.rounding_cursor = 3.0f;
    s->scrollh.rounding = 3.0f;
    s->scrollh.rounding_cursor = 3.0f;

    s->text.color = GW_TEXT;
    s->text.padding = nk_vec2(0, 0);
}

/* ---- text ----------------------------------------------------------------------------- */

float gw_text_w(const struct nk_user_font *f, const char *z)
{
    return f->width(f->userdata, f->height, z, (int)strlen(z));
}

void gw_copy(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (cap == 0)
        return;
    if (n >= cap)
        n = cap - 1u;
    memmove(dst, src, n);
    dst[n] = '\0';
}

int gw_in_rect(struct nk_rect r, float x, float y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }

void gw_upper(char *z)
{
    for (; *z; z++)
        if (*z >= 'a' && *z <= 'z')
            *z = (char)(*z - 'a' + 'A');
}

nk_bool gw_filter_label(const struct nk_text_edit *box, nk_rune r)
{
    (void)box;
    return (r >= 'A' && r <= 'Z') || (r >= 'a' && r <= 'z') || (r >= '0' && r <= '9') || r == '_' || r == '-';
}

nk_bool gw_filter_freq(const struct nk_text_edit *box, nk_rune r)
{
    (void)box;
    return (r >= '0' && r <= '9') || r == '.';
}

void gw_fit(const struct nk_user_font *f, const char *z, float w, char *out, size_t cap)
{
    static const char ell[] = "\xe2\x80\xa6"; /* ... as one glyph */
    size_t n = strlen(z);
    if (cap == 0)
        return;
    gw_copy(out, cap, z);
    if (gw_text_w(f, out) <= w)
        return;
    if (n + 1u > cap)
        n = cap - 1u;
    while (n > 0) {
        n--;
        while (n > 0 && ((unsigned char)z[n] & 0xC0u) == 0x80u)
            n--; /* not in the middle of a UTF-8 sequence */
        if (n + sizeof ell > cap)
            continue;
        memcpy(out, z, n);
        memcpy(out + n, ell, sizeof ell);
        if (gw_text_w(f, out) <= w)
            return;
    }
    gw_copy(out, cap, ell);
}

void gw_text(struct nk_command_buffer *cv, float x, float y, const char *z, const struct nk_user_font *f,
             struct nk_color c)
{
    int n = (int)strlen(z);
    float w = f->width(f->userdata, f->height, z, n);
    nk_draw_text(cv, nk_rect(x, y, w + 2.0f, f->height + 2.0f), z, n, f, nk_rgba(0, 0, 0, 0), c);
}

void gw_label(struct nk_context *ctx, const char *z, const struct nk_user_font *f, struct nk_color c, nk_flags align)
{
    nk_style_push_font(ctx, f);
    nk_label_colored(ctx, z, align, c);
    nk_style_pop_font(ctx);
}

void gw_wrapped(struct nk_context *ctx, const char *z, const struct nk_user_font *f, struct nk_color c)
{
    struct nk_rect cr = nk_window_get_content_region(ctx);
    float avail = cr.w - 4.0f, w = gw_text_w(f, z) * 1.1f, rows;
    rows = avail > 20.0f ? (float)(int)(w / avail + 0.999f) : 1.0f;
    if (rows < 1.0f)
        rows = 1.0f;
    nk_layout_row_dynamic(ctx, rows * (f->height + 5.0f), 1);
    nk_style_push_font(ctx, f);
    nk_label_colored_wrap(ctx, z, c);
    nk_style_pop_font(ctx);
}

void gw_skip(struct nk_context *ctx, int n)
{
    struct nk_rect r;
    while (n-- > 0)
        (void)nk_widget(&r, ctx);
}

void gw_space(struct nk_context *ctx, float h)
{
    nk_layout_row_dynamic(ctx, h, 1);
    gw_skip(ctx, 1);
}

void gw_heading(struct nk_context *ctx, const char *z, const struct nk_user_font *small)
{
    char up[64];
    gw_copy(up, sizeof up, z);
    gw_upper(up);
    nk_layout_row_dynamic(ctx, small->height + 6.0f, 1);
    gw_label(ctx, up, small, GW_FAINT, NK_TEXT_LEFT);
}

/* ---- widgets -------------------------------------------------------------------------- */

int gw_button_primary(struct nk_context *ctx, const char *label, int enabled)
{
    struct nk_style_button b = ctx->style.button;
    if (enabled) {
        b.normal = nk_style_item_color(GW_ACCENT);
        b.hover = nk_style_item_color(mix(GW_ACCENT, nk_rgb(255, 255, 255), 0.12f));
        b.active = nk_style_item_color(mix(GW_ACCENT, nk_rgb(0, 0, 0), 0.15f));
        b.border_color = GW_ACCENT;
        b.text_normal = b.text_hover = b.text_active = nk_rgb(255, 255, 255);
    } else {
        b.normal = b.hover = b.active = nk_style_item_color(GW_ACCENT_DIM);
        b.border_color = GW_ACCENT_DIM;
        b.text_normal = b.text_hover = b.text_active = GW_FAINT;
    }
    return nk_button_label_styled(ctx, &b, label) && enabled;
}

int gw_button(struct nk_context *ctx, const char *label, int enabled)
{
    struct nk_style_button b = ctx->style.button;
    if (!enabled) {
        b.hover = b.active = b.normal;
        b.text_normal = b.text_hover = b.text_active = GW_FAINT;
    }
    return nk_button_label_styled(ctx, &b, label) && enabled;
}

int gw_button_flat(struct nk_context *ctx, const char *label, struct nk_color c)
{
    struct nk_style_button b = ctx->style.button;
    b.normal = nk_style_item_color(nk_rgba(0, 0, 0, 0));
    b.hover = nk_style_item_color(GW_HOVER);
    b.active = nk_style_item_color(GW_HOVER);
    b.border = 0.0f;
    b.text_normal = c;
    b.text_hover = b.text_active = mix(c, nk_rgb(255, 255, 255), 0.25f);
    return nk_button_label_styled(ctx, &b, label);
}

int gw_shut(struct nk_context *ctx, float right, float y, struct nk_color c)
{
    const struct nk_user_font *f = ctx->style.font;
    const float w = gw_text_w(f, "x");
    const struct nk_rect r = nk_rect(right - 13.0f - w / 2.0f, y, 26.0f, 26.0f);
    int hit;
    gw_at(ctx, r);
    hit = gw_button_flat(ctx, "", c);
    gw_text(nk_window_get_canvas(ctx), right - w, y + (r.h - f->height) / 2.0f, "x", f, c);
    return hit;
}

int gw_button_danger(struct nk_context *ctx, const char *label)
{
    struct nk_style_button b = ctx->style.button;
    b.normal = nk_style_item_color(nk_rgba(0, 0, 0, 0));
    b.hover = nk_style_item_color(nk_rgba(GW_ERR.r, GW_ERR.g, GW_ERR.b, 40));
    b.active = nk_style_item_color(nk_rgba(GW_ERR.r, GW_ERR.g, GW_ERR.b, 70));
    b.border_color = nk_rgba(GW_ERR.r, GW_ERR.g, GW_ERR.b, 110);
    b.text_normal = b.text_hover = b.text_active = GW_ERR;
    return nk_button_label_styled(ctx, &b, label);
}

static void hint(struct nk_context *ctx, struct nk_rect r, const char *z, nk_flags fl, const char *text)
{
    const struct nk_user_font *f = ctx->style.font;
    if (z == NULL || z[0] == '\0' || text[0] != '\0' || (fl & NK_EDIT_ACTIVE))
        return;
    gw_text(nk_window_get_canvas(ctx), r.x + ctx->style.edit.padding.x + 2.0f, r.y + (r.h - f->height) / 2.0f, z, f,
            GW_FAINT);
}

nk_flags gw_edit(struct nk_context *ctx, char *text, int cap, nk_plugin_filter filter, const char *z, nk_flags flags)
{
    static const int MOVES[] = {NK_KEY_UP, NK_KEY_DOWN, NK_KEY_TEXT_LINE_START, NK_KEY_TEXT_LINE_END};
    struct nk_rect r = nk_widget_bounds(ctx);
    struct nk_key *keys = ctx->input.keyboard.keys, was[sizeof MOVES / sizeof MOVES[0]];
    struct nk_window *w = ctx->current;
    size_t i, empty = text[0] == '\0';
    nk_flags fl;
    if (w->edit.active && w->edit.name == w->edit.seq) { /* it may have been changed from outside, as by undo, and be shorter */
        int n = nk_utf_len(text, (int)strlen(text));
        w->edit.cursor = w->edit.cursor < n ? w->edit.cursor : n;
        w->edit.sel_start = w->edit.sel_start < n ? w->edit.sel_start : n;
        w->edit.sel_end = w->edit.sel_end < n ? w->edit.sel_end : n;
    }
    for (i = 0; empty && i < sizeof MOVES / sizeof MOVES[0]; i++) { /* it would look for a line where there is no text at all */
        was[i] = keys[MOVES[i]];
        keys[MOVES[i]].down = 0;
        keys[MOVES[i]].clicked = 0;
    }
    fl = nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD | flags, text, cap, filter != NULL ? filter : nk_filter_default);
    for (i = 0; empty && i < sizeof MOVES / sizeof MOVES[0]; i++)
        keys[MOVES[i]] = was[i];
    hint(ctx, r, z, fl, text);
    return fl;
}

void gw_edit_focus(struct nk_context *ctx, const char *text, size_t select)
{
    struct nk_window *w = ctx->current;
    nk_edit_focus(ctx, 0);
    w->edit.cursor = w->edit.sel_start = w->edit.sel_end = nk_utf_len(text, (int)(select ? select : strlen(text)));
    if (select)
        w->edit.sel_start = 0;
}

/* The text Nuklear edits is all stars; the change tells where characters
 * went in (the first non-star) or came out (at the cursor), and the same
 * change is made to the password. */
nk_flags gw_password(struct nk_context *ctx, char *pw, size_t cap, const char *z)
{
    char shown[128];
    struct nk_rect r = nk_widget_bounds(ctx);
    int len = (int)strlen(pw), old, i, max = (int)(cap < sizeof shown ? cap : sizeof shown) - 1;
    nk_flags fl;
    if (len > max)
        len = max;
    old = len;
    for (i = 0; i < len; i++)
        shown[i] = '*';
    fl = nk_edit_string(ctx, (nk_flags)NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, shown, &len, max, nk_filter_default);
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
    hint(ctx, r, z, fl, pw);
    return fl;
}

int gw_segmented(struct nk_context *ctx, const char *const *names, int n, int *sel)
{
    int k, changed = 0;
    struct nk_style_selectable s = ctx->style.selectable;
    s.normal = nk_style_item_color(GW_PANEL);
    s.hover = nk_style_item_color(GW_HOVER);
    s.pressed = nk_style_item_color(GW_HOVER);
    s.rounding = 6.0f;
    s.normal_active = s.hover_active = s.pressed_active = nk_style_item_color(GW_ACCENT_DIM);
    s.text_normal_active = s.text_hover_active = s.text_pressed_active = nk_rgb(255, 255, 255);
    for (k = 0; k < n; k++) {
        nk_bool on = *sel == k;
        struct nk_style_selectable keep = ctx->style.selectable;
        ctx->style.selectable = s;
        if (nk_selectable_label(ctx, names[k], NK_TEXT_CENTERED, &on) && on && *sel != k) {
            *sel = k;
            changed = 1;
        }
        ctx->style.selectable = keep;
    }
    return changed;
}

int gw_slider(struct nk_context *ctx, int *v, int max, int step)
{
    struct nk_style_slider keep = ctx->style.slider, *s = &ctx->style.slider;
    int was = *v;
    s->normal = s->hover = s->active = nk_style_item_color(nk_rgba(0, 0, 0, 0));
    s->border = 0.0f;
    s->bar_normal = s->bar_hover = s->bar_active = GW_LINE;
    s->bar_filled = GW_ACCENT;
    s->bar_height = 4.0f;
    s->rounding = 2.0f;
    s->cursor_size = nk_vec2(14.0f, 14.0f);
    s->cursor_normal = s->cursor_hover = s->cursor_active = nk_style_item_color(GW_TEXT);
    s->show_buttons = nk_false;
    s->padding = nk_vec2(2.0f, 2.0f);
    (void)nk_slider_int(ctx, 0, v, max, step);
    ctx->style.slider = keep;
    return *v != was;
}

int gw_choice(struct nk_context *ctx, const char *(*name)(const void *ud, int i), const void *ud, int n, int *sel)
{
    struct nk_rect b = nk_widget_bounds(ctx);
    const struct nk_user_font *f = ctx->style.font;
    float row = 28.0f, h = row * (float)(n < 8 ? n : 8) + 4.0f * (float)(n < 8 ? n : 8) + 18.0f;
    char fit[256];
    int i, was = *sel;
    gw_fit(f, name(ud, *sel), b.w - 46.0f, fit, sizeof fit);
    if (nk_combo_begin_label(ctx, fit, nk_vec2(b.w, h))) {
        nk_layout_row_dynamic(ctx, row, 1);
        for (i = 0; i < n; i++) {
            gw_fit(f, name(ud, i), b.w - 46.0f, fit, sizeof fit);
            if (nk_combo_item_label(ctx, fit, NK_TEXT_LEFT))
                *sel = i;
        }
        nk_combo_end(ctx);
    }
    return *sel != was;
}

void gw_meter(struct nk_context *ctx, float level, struct nk_color c)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    struct nk_rect r = nk_widget_bounds(ctx);
    gw_skip(ctx, 1);
    r.y += (r.h - 8.0f) / 2.0f;
    r.h = 8.0f;
    nk_fill_rect(cv, r, 4.0f, GW_FIELD);
    nk_stroke_rect(cv, r, 4.0f, 1.0f, GW_LINE);
    r.w *= level < 0.0f ? 0.0f : level > 1.0f ? 1.0f : level;
    if (r.w >= 8.0f)
        nk_fill_rect(cv, r, 4.0f, c);
}

int gw_tab(struct nk_context *ctx, const char *label, int active, unsigned badge, const struct nk_user_font *small)
{
    struct nk_rect r = nk_widget_bounds(ctx);
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    struct nk_style_button b = ctx->style.button;
    int clicked;
    b.normal = nk_style_item_color(nk_rgba(0, 0, 0, 0));
    b.hover = nk_style_item_color(GW_HOVER);
    b.active = nk_style_item_color(GW_HOVER);
    b.border = 0.0f;
    b.rounding = 4.0f;
    b.text_normal = active ? GW_TEXT : GW_DIM;
    b.text_hover = b.text_active = GW_TEXT;
    b.text_alignment = badge ? NK_TEXT_LEFT : NK_TEXT_CENTERED;
    clicked = nk_button_label_styled(ctx, &b, label);
    if (active)
        nk_fill_rect(cv, nk_rect(r.x + 4.0f, r.y + r.h - 2.0f, r.w - 8.0f, 2.0f), 1.0f, GW_ACCENT);
    if (badge) {
        char z[12];
        unsigned v = badge > 99u ? 99u : badge;
        int k = 0;
        char d[4];
        do
            d[k++] = (char)('0' + v % 10u);
        while ((v /= 10u) != 0u);
        {
            int i = 0;
            while (k > 0)
                z[i++] = d[--k];
            z[i] = '\0';
        }
        {
            float pw = gw_text_w(small, z) + 10.0f;
            gw_pill(cv, r.x + r.w - pw - 6.0f, r.y + (r.h - small->height - 4.0f) / 2.0f, z, small, GW_ACCENT,
                    nk_rgb(255, 255, 255));
        }
    }
    return clicked;
}

int gw_row(struct nk_context *ctx, float h, int selected, struct nk_rect *r)
{
    struct nk_style_button b = ctx->style.button;
    nk_layout_row_dynamic(ctx, h, 1);
    *r = nk_widget_bounds(ctx);
    b.normal = nk_style_item_color(selected ? GW_ACCENT_DIM : nk_rgba(0, 0, 0, 0));
    b.hover = nk_style_item_color(selected ? GW_ACCENT_DIM : GW_HOVER);
    b.active = b.hover;
    b.border = 0.0f;
    b.rounding = 5.0f;
    return nk_button_label_styled(ctx, &b, "");
}

void gw_dot(struct nk_command_buffer *cv, float cx, float cy, float r, struct nk_color c)
{
    nk_fill_circle(cv, nk_rect(cx - r, cy - r, 2.0f * r, 2.0f * r), c);
}

#define SPIN_POINTS 25
#define SPIN_TURN_S 0.9

void gw_spinner(struct nk_command_buffer *cv, float cx, float cy, float r, double now, struct nk_color c)
{
    const double turn = now / SPIN_TURN_S;
    const float from = (float)((turn - floor(turn)) * 2.0 * 3.14159265358979), step = 4.712f / (float)(SPIN_POINTS - 1); /* 270 degrees */
    float at[2 * SPIN_POINTS];
    int i;
    for (i = 0; i < SPIN_POINTS; i++) {
        at[2 * i] = cx + r * cosf(from + step * (float)i);
        at[2 * i + 1] = cy + r * sinf(from + step * (float)i);
    }
    nk_stroke_polyline(cv, at, SPIN_POINTS, r < 7.0f ? 1.5f : 2.0f, c);
}

void gw_part(struct nk_command_buffer *cv, struct nk_rect r, int percent, struct nk_color c)
{
    const int part = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    nk_fill_rect(cv, r, r.h / 2.0f, GW_FIELD);
    r.w *= (float)part / 100.0f;
    if (r.w >= r.h)
        nk_fill_rect(cv, r, r.h / 2.0f, c);
}

/* Lines that are longer than the box go on in the next one: the blank there becomes a break, so that every
 * character keeps its place. The break is only for the eye. */
void gw_wrap(const struct nk_user_font *f, char *z, float most)
{
    size_t i = 0, blank = 0;
    float w = 0.0f, after = 0.0f; /* of the line, and of what follows its last blank */
    int have = 0;
    while (z[i]) {
        size_t n = 1;
        float c;
        while (((unsigned char)z[i + n] & 0xc0u) == 0x80u)
            n++;
        if (z[i] == '\n') {
            w = after = 0.0f;
            have = 0;
            i++;
            continue;
        }
        c = f->width(f->userdata, f->height, z + i, (int)n);
        w += c;
        after += c;
        if (z[i] == ' ') {
            blank = i;
            have = 1;
            after = 0.0f;
        }
        if (w > most && have) {
            z[blank] = '\n';
            w = after;
            have = 0;
        }
        i += n;
    }
}

static const char ELLIPSIS[] = "\xe2\x80\xa6"; /* ... as one glyph */

/* What has no room below is not left out without a word: the last line that is seen ends in dots. */
int gw_wrap_cut(const struct nk_user_font *f, char *z, size_t cap, float most, int rows)
{
    char *line = z, *next;
    int i;
    for (i = 1; i < rows && (next = strchr(line, '\n')) != NULL; i++)
        line = next + 1;
    if (i < rows || (next = strchr(line, '\n')) == NULL)
        return 0;
    *next = '\0';
    while (next > line && (gw_text_w(f, line) + gw_text_w(f, ELLIPSIS) > most || (size_t)(next - z) + sizeof ELLIPSIS > cap)) {
        do
            next--;
        while (next > line && ((unsigned char)*next & 0xc0u) == 0x80u);
        *next = '\0';
    }
    if ((size_t)(next - z) + sizeof ELLIPSIS <= cap)
        memcpy(next, ELLIPSIS, sizeof ELLIPSIS);
    return 1;
}

float gw_pill(struct nk_command_buffer *cv, float x, float y, const char *z, const struct nk_user_font *f,
              struct nk_color bg, struct nk_color fg)
{
    float w = gw_text_w(f, z) + 10.0f, h = f->height + 4.0f;
    nk_fill_rect(cv, nk_rect(x, y, w, h), h / 2.0f, bg);
    gw_text(cv, x + 5.0f, y + 2.0f, z, f, fg);
    return w;
}

float gw_lines(struct nk_command_buffer *cv, const struct nk_user_font *f, const char *z, float x, float y, float w,
               struct nk_color c, int draw)
{
    float at = 0.0f;
    while (*z) {
        char l[400];
        size_t n = 0, good = 0;
        while (z[n] && z[n] != '\n' && n + 1u < sizeof l) {
            l[n] = z[n];
            l[n + 1u] = '\0';
            if ((z[n + 1u] == ' ' || z[n + 1u] == '\0' || z[n + 1u] == '\n')) {
                if (gw_text_w(f, l) > w && good > 0)
                    break;
                good = n + 1u;
            }
            n++;
        }
        if (good == 0)
            good = n;
        memcpy(l, z, good);
        l[good] = '\0';
        if (gw_text_w(f, l) > w) { /* one word wider than the line: cut in it */
            while (good > 1u && gw_text_w(f, l) > w)
                l[--good] = '\0';
            while (good > 1u && ((unsigned char)z[good] & 0xC0u) == 0x80u)
                good--;
        }
        memcpy(l, z, good);
        l[good] = '\0';
        if (draw)
            gw_text(cv, x, y + at, l, f, c);
        at += f->height + 5.0f;
        z += good;
        while (*z == ' ' || *z == '\n')
            z++;
    }
    return at;
}

void gw_at(struct nk_context *ctx, struct nk_rect r)
{
    nk_layout_space_push(ctx, nk_layout_space_rect_to_local(ctx, r));
}

int gw_part_begin(struct nk_context *ctx, const char *id, struct nk_rect r, struct nk_color bg, float pad, int scroll)
{
    gw_at(ctx, r);
    gw_push_bg(ctx, bg);
    nk_style_push_vec2(ctx, &ctx->style.window.group_padding, nk_vec2(pad, pad));
    if (nk_group_begin(ctx, id, scroll ? 0 : NK_WINDOW_NO_SCROLLBAR))
        return 1;
    nk_style_pop_vec2(ctx);
    gw_pop_bg(ctx);
    return 0;
}

void gw_part_end(struct nk_context *ctx)
{
    nk_group_end(ctx);
    nk_style_pop_vec2(ctx);
    gw_pop_bg(ctx);
}

void gw_mute_begin(struct nk_context *ctx, gw_mute *m, int all)
{
    struct nk_input *in = &ctx->input;
    int i;
    m->in = *in;
    m->used = 1;
    for (i = 0; i < NK_BUTTON_MAX; i++) {
        in->mouse.buttons[i].down = nk_false;
        in->mouse.buttons[i].clicked = 0;
        in->mouse.buttons[i].clicked_pos = nk_vec2(-1e4f, -1e4f);
    }
    in->mouse.pos = in->mouse.prev = nk_vec2(-1e4f, -1e4f);
    in->mouse.delta = in->mouse.scroll_delta = nk_vec2(0.0f, 0.0f);
    if (!all)
        return;
    for (i = 0; i < NK_KEY_MAX; i++) {
        in->keyboard.keys[i].down = nk_false;
        in->keyboard.keys[i].clicked = 0;
    }
    in->keyboard.text_len = 0;
}

void gw_mute_end(struct nk_context *ctx, gw_mute *m)
{
    if (m->used)
        ctx->input = m->in;
    m->used = 0;
}

void gw_push_bg(struct nk_context *ctx, struct nk_color c)
{
    nk_style_push_style_item(ctx, &ctx->style.window.fixed_background, nk_style_item_color(c));
}

void gw_pop_bg(struct nk_context *ctx) { nk_style_pop_style_item(ctx); }

int gw_card_begin(struct nk_context *ctx, const char *id, float h)
{
    struct nk_rect r;
    nk_layout_row_dynamic(ctx, h, 1);
    r = nk_widget_bounds(ctx);
    nk_fill_rect(nk_window_get_canvas(ctx), r, 8.0f, GW_CARD);
    nk_stroke_rect(nk_window_get_canvas(ctx), r, 8.0f, 1.0f, GW_LINE);
    nk_style_push_style_item(ctx, &ctx->style.window.fixed_background, nk_style_item_color(nk_rgba(0, 0, 0, 0)));
    nk_style_push_vec2(ctx, &ctx->style.window.group_padding, nk_vec2(GW_PAD, GW_PAD - 4.0f));
    if (nk_group_begin(ctx, id, NK_WINDOW_NO_SCROLLBAR))
        return 1;
    nk_style_pop_vec2(ctx);
    nk_style_pop_style_item(ctx);
    return 0;
}

void gw_card_end(struct nk_context *ctx)
{
    nk_group_end(ctx);
    nk_style_pop_vec2(ctx);
    nk_style_pop_style_item(ctx);
}

void gw_input(struct nk_context *ctx, gin *g)
{
    gin_event e;
    while (gin_next(g, &e)) {
        switch (e.kind) {
        case GIN_MOVE: nk_input_motion(ctx, e.x, e.y); break;
        case GIN_BUTTON: nk_input_button(ctx, (enum nk_buttons)e.code, e.x, e.y, e.down != 0); break;
        case GIN_REPEAT: nk_input_key(ctx, (enum nk_keys)e.code, 0); /* fall through */
        case GIN_KEY:
        case GIN_MOD: nk_input_key(ctx, (enum nk_keys)e.code, e.down != 0); break;
        case GIN_TEXT: nk_input_unicode(ctx, (nk_rune)e.code); break;
        case GIN_CHORD: break; /* the window asks for it (gin.chord) */
        }
    }
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the parts of the Control tab share: a part that scrolls, a row of
 * choices, the runway ends. See ui_sbxctl.h. */
#include "gui/ui_sbxctl.h"
#include "gui/ui_sbxnav.h"

#include <limits.h>
#include <string.h>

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

int ctl_choices_snug(ctl *t, float x, float y, float w, const char *const *name, int n, int *sel, int snug)
{
    struct nk_context *ctx = t->f->ctx;
    int i, hit = 0;
    const struct nk_user_font *f = t->f->f->small;
    float each = (w - CTL_GAP * (float)(n - 1)) / (float)n, spare = w - CTL_GAP * (float)(n - 1);
    for (i = 0; i < n; i++)
        snug = snug || gw_text_w(f, name[i]) + 6.0f > each; /* rather than cut a long word */
    for (i = 0; i < n && snug; i++)
        spare -= gw_text_w(f, name[i]);
    for (i = 0; i < n; i++) {
        struct nk_style_button b = ctx->style.button;
        float tw = gw_text_w(f, name[i]);
        struct nk_rect r;
        if (snug)
            each = tw + spare / (float)n;
        r = nk_rect(x, y, each, CTL_CHOICE_H);
        x += each + CTL_GAP;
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
        ctl_text(t, r.x + (tw + 6.0f < each ? (each - tw) / 2.0f : 3.0f), y + (CTL_CHOICE_H - f->height) / 2.0f, each - 5.0f, name[i], f, i == *sel ? GW_TEXT : GW_DIM);
    }
    return hit;
}

int ctl_choices(ctl *t, float x, float y, float w, const char *const *name, int n, int *sel)
{
    return ctl_choices_snug(t, x, y, w, name, n, sel, 0);
}

/* How many in a row, so that all rows are full: 0 where that cannot be. */
static int full_rows(int n, float w)
{
    static const int most[] = {6, 5, 7, 8, 4};
    size_t i;
    if (n <= 6)
        return n;
    for (i = 0; i < sizeof most / sizeof most[0]; i++)
        if (n % most[i] == 0 && (w + CTL_GAP) / (float)most[i] - CTL_GAP >= 28.0f)
            return most[i];
    return 0;
}

int ctl_runway_cols(int n, float w)
{
    int full = full_rows(n, w);
    return full > 0 ? full : 6;
}

/* All runway ends, all rows full where that can be: the height it takes. */
float ctl_runways(ctl *t, float x, float y, float w, char names[][SBX_NAME_MAX + 1], int n, int *sel)
{
    int row, cols = ctl_runway_cols(n, w);
    for (row = 0; row * cols < n; row++) {
        const char *z[8];
        int i, k = n - row * cols > cols ? cols : n - row * cols, on = *sel - row * cols;
        for (i = 0; i < k; i++)
            z[i] = names[row * cols + i];
        on = on < 0 || on >= k ? -1 : on;
        if (ctl_choices(t, x, y + CTL_STEP * (float)row, (w + CTL_GAP) * (float)k / (float)cols - CTL_GAP, z, k, &on))
            *sel = row * cols + on;
    }
    return CTL_STEP * (float)row;
}

nk_flags ctl_number(ctl *t, int id, struct nk_rect r, const char *label, char *text, int cap, const char *hint, int off)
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

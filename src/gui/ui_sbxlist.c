/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab's list of aircraft: who waits for the instructor first, then who moves, then the parked. See ui_sbxctl.h. */
#include "gui/ui_sbxact.h"
#include "gui/ui_sbxctl.h"
#include "gui/ui_sbxnav.h"

#include <string.h>

#define FIND_H 39.0f       /* the row with the search */
#define ROW_H 38.0f        /* callsign, and what it does below it */
#define BUTTON_H 23.0f     /* and below that, over the whole row, the button of one that waits */
#define HEAD_H 27.0f
#define TIME_W 48.0f       /* how long it waits */
#define TYPE_X 96.0f       /* and the type of aircraft */
#define MANY_PARKED 9      /* so many are folded away */

static const struct nk_color C_NONE = {0, 0, 0, 0};

typedef struct {
    int group;               /* a heading: SCT_*; -1: a row */
    int row;                 /* of the list */
    float y, h;
    sca_action act;          /* what it most likely waits for; label "" none */
} part;
#define PARTS (int)(2 * SBX_SIM_MAX_AIRCRAFT + SCT_GROUPS)
static part parts[PARTS];

/* What it does or waits for, in words: "Holding short of 28L", "Held by you". */
static const char *status_of(const v2_sbx_aircraft *a)
{
    return sct_waits(a) == V2_SBX_WAITS_HELD ? T(gui_sweatbox_list_held) : a->status;
}

/* Where everything is, from the top. While the mouse is on it a row stays as high as it was. */
static int lay_out(ctl *t, float *total)
{
    int n = 0, last = -1;
    size_t i;
    float y = 0.0f;
    for (i = 0; i < t->list.n && n + 2 < PARTS; i++) {
        sct_row *q = &t->list.row[i];
        part *p;
        if (t->list.by == SCT_BY_SITUATION && q->group != last && q->group != SCT_NEW) {
            p = &parts[n++];
            memset(p, 0, sizeof *p);
            p->group = q->group;
            p->y = y;
            p->h = HEAD_H;
            y += HEAD_H;
        }
        last = q->group;
        if (q->group == SCT_PARKED && t->folded && t->list.by == SCT_BY_SITUATION)
            continue;
        p = &parts[n++];
        memset(p, 0, sizeof *p);
        p->group = -1;
        p->row = (int)i;
        p->y = y;
        p->h = ROW_H;
        if (!q->gone && sct_waits(&q->ac) == V2_SBX_WAITS_YOU && ctl_first(t, q->ac.session, &p->act))
            p->h = ROW_H + BUTTON_H + 6.0f;
        if (t->list_over && q->h > 0.0f) {
            if (p->h > q->h)
                p->act.label[0] = '\0'; /* its button comes when nothing can move under the mouse */
            p->h = q->h;
        } else
            q->h = p->h;
        y += p->h;
    }
    *total = y;
    return n;
}

static void draw_head(ctl *t, const part *p, struct nk_rect r, float width)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const struct nk_user_font *f = t->f->f->small;
    const text_ref name[] = {TR(gui_sweatbox_list_waiting), TR(gui_sweatbox_list_moving), TR(gui_sweatbox_list_parked)};
    const char *z = text_get(text_lang_now, name[p->group]);
    struct nk_color c = p->group == SCT_WAITING ? GW_WARN : GW_DIM;
    char num[12];
    float x = r.x + GW_EDGE, y = r.y + r.h - 7.0f - f->height;
    int n = 0, over = 0;
    size_t i;
    for (i = 0; i < t->list.n; i++) /* as it is now, also while the rows stay where they are */
        n += !t->list.row[i].gone && !t->list.row[i].out && sct_group(&t->list.row[i].ac) == p->group;
    if (p->group == SCT_PARKED) { /* they can be folded away */
        struct nk_style_button b = ctx->style.button;
        struct nk_rect q = nk_rect(r.x, r.y + 2.0f, width, r.h - 2.0f);
        b.normal = b.hover = b.active = nk_style_item_color(C_NONE);
        b.border = 0.0f;
        gw_at(ctx, q);
        over = nk_widget_is_hovered(ctx);
        if (nk_button_label_styled(ctx, &b, "")) {
            t->fold = t->folded ? FOLD_OPEN : FOLD_SHUT;
            t->folded = !t->folded;
        }
        ctl_arrow(cv, r.x + r.w - GW_EDGE - 4.0f, y + f->height / 2.0f, t->folded ? 2 : 0, over ? GW_TEXT : GW_DIM);
    }
    gw_text(cv, x, y, z, f, over ? GW_TEXT : c);
    ctl_num(num, sizeof num, n, 0);
    gw_text(cv, x + gw_text_w(f, z) + 7.0f, y, num, f, p->group == SCT_WAITING ? GW_WARN : GW_FAINT);
}

/* The callsign and the type, at the right what is to know at a glance; below it what it does, and since when it waits; and below that the
 * button, as wide as the row's text. all: what can be clicked, which ends before the scroll bar. */
static void draw_row(ctl *t, const part *p, struct nk_rect r, struct nk_rect all)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const gui_fonts *f = t->f->f;
    const sct_row *w = &t->list.row[p->row];
    const v2_sbx_aircraft *a = &w->ac;
    int sel = a->session == t->sel, waits = !w->gone && sct_waits(a) == V2_SBX_WAITS_YOU, s = sct_waited(a, t->s->elapsed_s);
    struct nk_style_button b = ctx->style.button;
    struct nk_color col = w->gone ? GW_FAINT : GW_TEXT, dim = w->gone ? nk_rgb(66, 75, 88) : GW_DIM;
    const char *act = t->naming ? "" : p->act.label; /* a click means this aircraft then, wherever on its row it is */
    float x = r.x + GW_EDGE, right = r.x + r.w - GW_EDGE, y = r.y + 4.0f, second = r.y + 21.0f, taken = waits && s >= 0 ? TIME_W : 0.0f;
    const int code = !w->gone && spl_several(t->v); /* which airport it is at has to be said */
    char z[24], q[16];
    gm_str o;
    b.normal = nk_style_item_color(sel ? GW_ACCENT_DIM : C_NONE);
    b.hover = b.active = nk_style_item_color(sel ? GW_ACCENT_DIM : GW_HOVER);
    b.border = 0.0f;
    b.rounding = 0.0f;
    if (act[0] != '\0') { /* before the row: what it takes is not a click on the row */
        struct nk_rect at = nk_rect(x, r.y + ROW_H, right - x, BUTTON_H);
        int hit;
        if (sel || gw_in_rect(r, ctx->input.mouse.pos.x, ctx->input.mouse.pos.y))
            nk_fill_rect(cv, all, 0.0f, sel ? GW_ACCENT_DIM : GW_HOVER);
        if (sel) /* it is a button there, too */
            nk_fill_rect(cv, at, 5.0f, GW_BG);
        t->whom = a->session;
        hit = ctl_button(t, at, act, p->act.line, LOOK_SMALL | LOOK_QUIET | ctl_off(t));
        if (hit)
            ctl_say(t, a->session, p->act.line);
        b.normal = b.hover = b.active = nk_style_item_color(C_NONE);
        if (!hit && !gw_in_rect(at, ctx->input.mouse.pos.x, ctx->input.mouse.pos.y)) {
            gw_at(ctx, all);
            if (nk_button_label_styled(ctx, &b, ""))
                ctl_pick(t, a->session);
        }
    } else {
        gw_at(ctx, all);
        if (nk_button_label_styled(ctx, &b, "") && !w->gone)
            ctl_pick(t, a->session);
    }
    if (waits)
        nk_fill_rect(cv, nk_rect(r.x, r.y + 5.0f, 3.0f, r.h - 10.0f), 1.5f, GW_WARN);
    if (!w->gone && ctl_error_of(t, a->session) != NULL) /* refused: until it is told something else */
        gw_dot(cv, r.x + 6.5f, y + 9.0f, 2.5f, GW_ERR);
    if (waits && s >= 0) {
        ctl_time(q, sizeof q, (unsigned long)s);
        ctl_text_right(t, right, second, s < 600 ? q + 3 : s < 3600 ? q + 2 : q, f->mono, GW_WARN);
    }
    if (!w->gone && !a->on_ground) {
        ctl_num(z, sizeof z, a->gs_kt, 0);
        ctl_text_right(t, right, y + 1.0f, z, f->mono, dim);
        ctl_num(z, sizeof z, a->alt_ft, 0);
        ctl_text_right(t, right - 34.0f, y + 1.0f, z, f->mono, dim);
        right -= 34.0f + gw_text_w(f->mono, z) + 6.0f;
        if (code) { /* below that, where it goes */
            char at[24];
            gw_copy(at, sizeof at, ctl_airport_of(t, a));
            if (strcmp(a->arr, at) == 0)
                (void)text_snprintf(at, sizeof at, T(gui_sweatbox_list_to), a->arr);
            ctl_text_right(t, r.x + r.w - GW_EDGE - taken, second, at, f->small, GW_DIM);
            taken += gw_text_w(f->small, at) + 6.0f;
        }
    } else if (code) {
        ctl_text_right(t, right, y + 1.0f, ctl_airport_of(t, a), f->small, GW_DIM);
        right -= gw_text_w(f->small, ctl_airport_of(t, a)) + 6.0f;
    }
    ctl_text(t, x, y - 1.0f, TYPE_X - GW_EDGE - 4.0f, a->callsign, f->bold, col);
    gm_str_init(&o, z, sizeof z);
    gm_str_puts(&o, a->type);
    if (a->rules == 'V') /* the others are IFR */
        gm_str_puts(&o, "  VFR");
    ctl_text(t, r.x + TYPE_X, y + 1.0f, right - r.x - TYPE_X, z, f->small, dim);
    right = r.x + r.w - GW_EDGE - taken;
    if (t->act->clears && !w->gone && a->clearance == V2_SBX_CLR_WAITS && right - x - gw_text_w(f->small, status_of(a)) > gw_text_w(f->small, T(gui_sweatbox_clearance_none)) + 10.0f)
        ctl_text_right(t, right, second, T(gui_sweatbox_clearance_none), f->small, GW_FAINT);
    ctl_text(t, x, second, right - x, w->gone ? T(gui_sweatbox_list_gone) : status_of(a), f->small, w->gone ? dim : waits ? GW_WARN : GW_DIM);
    if (!w->gone && t->list_over && gw_in_rect(r, ctx->input.mouse.pos.x, ctx->input.mouse.pos.y) && gw_text_w(f->small, status_of(a)) > right - x)
        ctl_tip_words(t, nk_rect(r.x + r.w + 14.0f, second - 13.0f, 1.0f, 1.0f), status_of(a)); /* a narrow list: whole beside it, on its line */
    ctl_row_over(t, a, all);
}

/* The search, and in which order they are. */
static void find(ctl *t, struct nk_rect r)
{
    struct nk_context *ctx = t->f->ctx;
    const gui_fonts *f = t->f->f;
    struct nk_rect sort = nk_rect(r.x + r.w - GW_EDGE - 27.0f, r.y + 6.0f, 27.0f, 27.0f),
                   edit = nk_rect(r.x + GW_EDGE, r.y + 6.0f, sort.x - 6.0f - r.x - GW_EDGE, 27.0f);
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    char z[160];
    int i;
    gw_fit(f->ui, T(gui_sweatbox_list_search), edit.w - 20.0f, z, sizeof z);
    gw_at(ctx, edit);
    (void)sbw_edit(t->f, EDIT_FILTER, t->filter, (int)sizeof t->filter, nk_filter_default, z, NK_EDIT_FIELD);
    if (t->filter[0] != '\0') { /* over the end of the field */
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_list_matching), (int)t->list.n, (int)t->v->nac);
        ctl_text_right(t, edit.x + edit.w - 28.0f, edit.y + 8.0f, z, f->small, GW_DIM);
        gw_at(ctx, nk_rect(edit.x + edit.w - 25.0f, edit.y + 3.0f, 22.0f, 21.0f));
        if (gw_button_flat(ctx, "x", GW_DIM))
            t->filter[0] = '\0';
    }
    if (ctl_button(t, sort, "", "", t->list.by == SCT_BY_SITUATION ? SCT_PLAIN : SCT_ON))
        ctl_drop_open(t, MENU_SORT, sort);
    for (i = 0; i < 3; i++) /* long, shorter, short: "in order" */
        nk_fill_rect(cv, nk_rect(sort.x + 7.5f, sort.y + 8.0f + 4.5f * (float)i, 12.0f - 4.0f * (float)i, 1.6f), 0.0f, GW_DIM);
}

/* Are the parked folded away? Not while one of them is the one selected, or something is looked for. */
static int fold(const ctl *t)
{
    const v2_sbx_aircraft *a = ctl_sel(t);
    size_t i;
    int n = 0;
    if (t->filter[0] != '\0' || t->fold == FOLD_OPEN || (a != NULL && sct_group(a) == SCT_PARKED))
        return 0;
    for (i = 0; i < t->v->nac; i++)
        n += sct_group(&t->v->ac[i]) == SCT_PARKED;
    return n > 0 && (t->fold == FOLD_SHUT || n >= MANY_PARKED);
}

void ctl_list(ctl *t, struct nk_rect r)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_rect body = nk_rect(r.x, r.y + FIND_H, r.w, r.h - FIND_H);
    const struct nk_vec2 *m = &ctx->input.mouse.pos;
    float width, total;
    struct nk_vec2 o;
    int i, n;
    find(t, nk_rect(r.x, r.y, r.w, FIND_H));
    t->list_over = t->f->live && gw_in_rect(body, m->x, m->y);
    gw_copy(t->list.filter, sizeof t->list.filter, t->filter);
    (void)sct_list_update(&t->list, t->v->ac, t->v->nac, t->list_over);
    if (!t->list_over || (t->list_show && ctl_sel(t) != NULL && sct_group(ctl_sel(t)) == SCT_PARKED))
        t->folded = fold(t);
    if (t->list.n == 0) {
        const char *none = t->filter[0] ? T(gui_sweatbox_list_no_match) : T(gui_sweatbox_list_empty);
        (void)gw_lines(nk_window_get_canvas(ctx), t->f->f->ui, none, r.x + GW_EDGE, body.y + 10.0f, r.w - 2.0f * GW_EDGE, GW_FAINT, 1);
        return;
    }
    n = lay_out(t, &total);
    t->act->clears = scl_used(t->v->ac, t->v->nac);
    /* it stays where it was scrolled to, whatever comes above it */
    if (!t->list_over && t->list_y > 0 && t->list_top != 0)
        for (i = 0; i < n; i++)
            if (parts[i].group < 0 && t->list.row[parts[i].row].ac.session == t->list_top)
                t->list_y = (nk_uint)(parts[i].y + t->list_top_off > 0.0f ? parts[i].y + t->list_top_off : 0.0f);
    if (t->list_show)
        for (i = 0; i < n; i++)
            if (parts[i].group < 0 && t->list.row[parts[i].row].ac.session == t->sel) {
                float top = i > 0 && parts[i - 1].group >= 0 ? parts[i - 1].y : parts[i].y, end = parts[i].y + parts[i].h;
                if (top < (float)t->list_y) /* with its heading */
                    t->list_y = (nk_uint)top;
                else if (end > (float)t->list_y + body.h)
                    t->list_y = (nk_uint)(end - body.h + 1.0f);
            }
    t->list_show = 0;
    if (!ctl_scroll_begin(t, "sbx-list", body, &t->list_x, &t->list_y, total, GW_BG, &o, &width))
        return;
    t->list_top = 0;
    for (i = 0; i < n; i++) {
        const part *p = &parts[i];
        struct nk_rect at = nk_rect(o.x, o.y + p->y, r.w, p->h); /* the scroll bar is in the margin at its right */
        if (p->y + p->h <= (float)t->list_y || p->y >= (float)t->list_y + body.h)
            continue;
        if (p->group >= 0)
            draw_head(t, p, at, width);
        else {
            if (t->list_top == 0) {
                t->list_top = t->list.row[p->row].ac.session;
                t->list_top_off = (float)t->list_y - p->y;
            }
            draw_row(t, p, at, nk_rect(at.x, at.y, width, at.h));
        }
    }
    ctl_scroll_end(t);
}

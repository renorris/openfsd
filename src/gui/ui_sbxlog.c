/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab's messages: a strip with the last reports of the aircraft, or, opened, all that was said, sent and
 * refused, with filters. See ui_sbxctl.h. */
#include "gui/ui_sbxctl.h"
#include "gui/ui_sbxnav.h"

#include <limits.h>
#include <string.h>

#define SHUT_W 24.0f       /* the button that opens it */
#define WHO_X 50.0f        /* behind the time: who, */
#define TEXT_X 118.0f      /* and what */

static const struct nk_color C_NONE = {0, 0, 0, 0};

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

/* From three lines to all of it, and back. */
static void open_or_shut(ctl *t, struct nk_rect r)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    int open = t->log_h > STRIP_H;
    struct nk_rect at = nk_rect(r.x + r.w - GW_EDGE - SHUT_W, r.y + 3.0f, SHUT_W, 22.0f);
    char z[16];
    if (t->log_under > r.y + r.h - at.y - at.h) /* half a button is none */
        return;
    if (ctl_button(t, at, "", "", SCT_PLAIN | LOOK_STAYS)) {
        t->log_h = open ? STRIP_H : t->log_full;
        t->log_follow = 1;
        ctl_num(z, sizeof z, (long long)t->log_h, 0);
        sbw_conf_set(t->w, "control.messages", z);
    }
    ctl_arrow(cv, at.x + at.w / 2.0f, at.y + at.h / 2.0f, open ? 0 : 1, GW_DIM);
}

/* Does the strip have it? What aircraft say, and what became of an instruction that waited: nobody else would tell. */
static int strip_shows(const sbxc_line *l)
{
    return l->kind == V2_SBX_R_REPORT || (l->kind == V2_SBX_R_NOTICE && l->aircraft != 0);
}

static void strip(ctl *t, struct nk_rect r)
{
    static const sbxc_line *l[SBXC_LINES];
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const struct nk_user_font *f = t->f->f->small;
    size_t n = sbxc_lines(sbw_box(t->w), 0, l, SBXC_LINES);
    const float seen = r.h - 3.0f - t->log_under; /* what hangs over the command field may lie on it */
    float y = r.y + 3.0f + seen - 18.0f - (t->log_under > 0.0f ? 0.0f : 3.0f), x = r.x + GW_EDGE;
    const int room = seen < 18.0f ? 0 : seen >= 54.0f ? 3 : (int)(seen / 18.0f);
    int left = room, newest = 1;
    for (; n > 0 && left > 0; n--) {
        const sbxc_line *q = l[n - 1u];
        const ctl_stamp *at = &t->stamp[q->seq % SBXC_LINES];
        struct nk_style_button b = ctx->style.button;
        struct nk_rect row = nk_rect(x - 5.0f, y, r.w - 2.0f * GW_EDGE - SHUT_W - 3.0f, 18.0f);
        char z[16];
        if (!strip_shows(q))
            continue;
        b.normal = nk_style_item_color(C_NONE);
        b.hover = b.active = nk_style_item_color(q->aircraft != 0 ? GW_HOVER : C_NONE);
        b.border = 0.0f;
        b.rounding = 3.0f;
        gw_at(ctx, row);
        if (nk_button_label_styled(ctx, &b, "") && q->aircraft != 0 && sbxc_aircraft(sbw_box(t->w), q->aircraft) != NULL)
            ctl_select(t, q->aircraft, 1);
        if (at->seq == q->seq) {
            ctl_time(z, sizeof z, at->s);
            gw_text(cv, x, y + 2.0f, z, f, GW_FAINT);
        }
        ctl_text(t, x + WHO_X, y + 2.0f, 64.0f, q->callsign, f, q->aircraft == t->sel && t->sel != 0 ? GW_ACCENT : GW_DIM);
        /* the newest stands out */
        ctl_text(t, x + TEXT_X, y + 2.0f, row.x + row.w - x - TEXT_X - 4.0f, q->text, f, newest ? GW_TEXT : GW_DIM);
        newest = 0;
        y -= 18.0f;
        left--;
    }
    if (left == room && room > 0)
        ctl_text(t, x, r.y + 9.0f, r.w - 2.0f * GW_EDGE - SHUT_W - 8.0f, T(gui_sweatbox_conversation_no_reports), f, GW_FAINT);
    open_or_shut(t, r);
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
    float inner = r.w - 2.0f * GW_EDGE, wide = inner - TEXT_X - 18.0f, total = 6.0f, y, width;
    struct nk_vec2 o;
    nk_fill_rect(cv, r, 0.0f, GW_BG);
    if (r.h <= STRIP_H) {
        strip(t, r);
        return;
    }
    open_or_shut(t, r);
    if (ctl_choices_snug(t, r.x + GW_EDGE, r.y + 3.0f, r.w - 126.0f < 330.0f ? r.w - 126.0f < 190.0f ? 190.0f : r.w - 126.0f : 330.0f, names, LOG_FILTERS,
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
                                    wide, GW_TEXT, 0) + 1.0f;
        }
        total += t->tall[k].h;
        l[shown++] = l[i];
    }
    if (t->log_follow)
        t->log_y = (nk_uint)(total > body.h ? total - body.h + 0.999f : 0.0f);
    else {
        gw_at(ctx, nk_rect(r.x + r.w - GW_EDGE - SHUT_W - 84.0f, r.y + 2.0f, 78.0f, 25.0f));
        nk_style_push_font(ctx, f->small);
        if (gw_button_flat(ctx, T(gui_sweatbox_conversation_newest), GW_ACCENT))
            t->log_follow = 1;
        nk_style_pop_font(ctx);
    }
    if (shown == 0) {
        ctl_text(t, r.x + GW_EDGE, body.y + 10.0f, inner,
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
            gw_at(ctx, nk_rect(o.x + GW_EDGE - 5.0f, sy, inner + 10.0f, h));
            if (nk_button_label_styled(ctx, &b, "") && q->aircraft != 0 && sbxc_aircraft(sbw_box(t->w), q->aircraft) != NULL)
                ctl_select(t, q->aircraft, 1);
            if (at->seq == q->seq) {
                ctl_time(z, sizeof z, at->s);
                gw_text(cv, o.x + GW_EDGE, sy + 2.0f, z, f->small, GW_FAINT);
            }
            ctl_text(t, o.x + GW_EDGE + WHO_X, sy + 2.0f, 64.0f, q->callsign, f->small, q->aircraft == t->sel && t->sel != 0 ? GW_ACCENT : GW_DIM);
            (void)gw_lines(cv, q->kind == 0 ? f->mono : f->small, q->text, o.x + GW_EDGE + TEXT_X, sy + 2.0f, wide, c, 1);
            if (q->kind == 0) { /* done, refused, or on its way */
                int res = t->result[q->cmd % sizeof t->result];
                ctl_text_right(t, o.x + GW_EDGE + inner, sy + 2.0f, res == 1 ? "\xe2\x9c\x93" : res == 2 ? "x" : "\xe2\x80\xa6", f->small,
                               res == 1 ? GW_OK : res == 2 ? GW_ERR : GW_DIM);
            }
        }
    }
    ctl_scroll_end(t);
    /* wheel and bar: away from the end it stays where it is */
    t->log_follow = (float)t->log_y + body.h >= total - 3.0f;
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The launcher's screen (ui.h). Layout, in logical units:
 *
 *   +--------------+------------------------------------------------+
 *   | openfsd      |  Demo network                                  |
 *   |              |  127.0.0.1:6810                                |
 *   | NETWORKS     |                                                |
 *   | * Demo       |  ACCOUNT    Jane Doe, CID 1000003     Change   |
 *   |   Home       |  YOUR CLIENTS                                  |
 *   | + Add        |    vPilot 3.12.1            [Fly with vPilot]  |
 *   |              |    EuroScope 3.2.14 [Control with EuroScope]   |
 *   +--------------+  TRAFFIC MAP    [OBS1] [Open map]              |
 *   | Voice        |  CONNECTION     peer to peer off      Change   |
 *   | Updates and  |                                                |
 *   | adapters     |                                                |
 *   +--------------+------------------------------------------------+
 *
 * The left bar picks the page: a network, voice (ui_voice.c), or updates
 * and adapters; a clicked join link brings up the page that asks about it. A network page
 * starts with who the user is, because that is all a first start needs, then
 * has what to start. What works folds into one line with a way to change it.
 */
#include "gui/ui.h"

#include <string.h>

#include "core/text.h"
#include "crypto/aead.h"
#include "gui/lang.h"
#include "gui/platform.h"
#include "gui/settings.h"
#include "text/gui.h"

#define NAV_W 248.0f
#define FOOT_H (TEXT_LANGS > 1 ? 156.0f : 120.0f)
#define LABEL_W GUI_LABEL_W

void gui_launcher_init(gui_lwin *g)
{
    memset(g, 0, sizeof *g);
    g->form.p2p = V2_P2P_OFF;
    g->settings_for = -2;
}

void gui_launcher_free(gui_lwin *g)
{
    crypto_wipe_mem(g->form.password, sizeof g->form.password);
    crypto_wipe_mem(g->join.password, sizeof g->join.password);
}

static struct nk_color map_color(int st)
{
    return st == GUI_MAP_ONLINE                                                       ? GW_OK
           : st == GUI_MAP_FAILED                                                     ? GW_ERR
           : st == GUI_MAP_STARTING || st == GUI_MAP_CONNECTING || st == GUI_MAP_RECONNECTING ? GW_WARN
                                                                                      : GW_FAINT;
}

/* A field's label on the left of a two-column row; the caller adds the field. */
void gui_field_row(gui_lwin *g, struct nk_context *ctx, const char *label)
{
    static const float r[] = {LABEL_W, 1.0f - LABEL_W};
    nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 2, r);
    gw_label(ctx, label, g->f.ui, GW_DIM, NK_TEXT_LEFT);
}

/* A note under a field, in the field's column. */
void gui_field_note(gui_lwin *g, struct nk_context *ctx, const char *z, struct nk_color c)
{
    static const float r[] = {LABEL_W, 1.0f - LABEL_W};
    nk_layout_row(ctx, NK_DYNAMIC, g->f.small->height + 6.0f, 2, r);
    gw_skip(ctx, 1);
    gw_label(ctx, z, g->f.small, c, NK_TEXT_LEFT);
}

void gui_separator(struct nk_context *ctx)
{
    struct nk_rect r;
    nk_layout_row_dynamic(ctx, 13.0f, 1);
    r = nk_widget_bounds(ctx);
    gw_skip(ctx, 1);
    nk_stroke_line(nk_window_get_canvas(ctx), r.x, r.y + 6.0f, r.x + r.w, r.y + 6.0f, 1.0f, GW_LINE);
}

/* ---- the left bar --------------------------------------------------------------------- */

static void draw_nav(gui_lwin *g, struct nk_context *ctx, struct nk_rect r)
{
    gui_launcher *l = &g->launch;
    gw_push_bg(ctx, GW_PANEL);
    nk_style_push_vec2(ctx, &ctx->style.window.padding, nk_vec2(12, 16));
    nk_style_push_vec2(ctx, &ctx->style.window.spacing, nk_vec2(4, 2));
    nk_window_set_bounds(ctx, "nav", r);
    if (nk_begin(ctx, "nav", r, NK_WINDOW_NO_SCROLLBAR)) {
        struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
        struct nk_rect b;
        int i;
        nk_layout_row_dynamic(ctx, 34.0f, 1);
        b = nk_widget_bounds(ctx);
        gw_skip(ctx, 1);
        gw_dot(cv, b.x + 12.0f, b.y + b.h / 2.0f, 6.0f, GW_ACCENT);
        gw_dot(cv, b.x + 12.0f, b.y + b.h / 2.0f, 2.5f, GW_PANEL);
        gw_text(cv, b.x + 28.0f, b.y + (b.h - g->f.title->height) / 2.0f - 1.0f, "openfsd", g->f.title, GW_TEXT);
        gw_space(ctx, 14.0f);
        nk_layout_row_dynamic(ctx, g->f.small->height + 8.0f, 1);
        b = nk_widget_bounds(ctx);
        gw_skip(ctx, 1);
        gw_text(cv, b.x + 8.0f, b.y + 2.0f, T(gui_launcher_networks), g->f.small, GW_FAINT);
        for (i = 0; i < l->nnet; i++) {
            struct nk_rect rr;
            char fit[64];
            int sel = i == l->sel && l->page == GUI_PAGE_NET;
            float up = l->where[i][0] ? 8.0f : 0.0f; /* a second line under the title */
            if (gw_row(ctx, 34.0f + 1.5f * up, sel, &rr)) {
                l->page = GUI_PAGE_NET;
                if (i != l->sel) {
                    l->request = GUI_LREQ_SELECT;
                    l->req_index = i;
                }
            }
            cv = nk_window_get_canvas(ctx);
            if (l->win[GUI_WIN_MAP][i] != GUI_MAP_NONE || l->win[GUI_WIN_SWEATBOX][i] != GUI_MAP_NONE)
                gw_dot(cv, rr.x + 14.0f, rr.y + rr.h / 2.0f, 4.0f,
                       map_color(l->win[l->win[GUI_WIN_MAP][i] != GUI_MAP_NONE ? GUI_WIN_MAP : GUI_WIN_SWEATBOX][i]));
            else
                nk_stroke_circle(cv, nk_rect(rr.x + 10.0f, rr.y + rr.h / 2.0f - 4.0f, 8.0f, 8.0f), 1.0f, GW_FAINT);
            gw_fit(g->f.ui, l->title[i][0] ? l->title[i] : T(gui_launcher_untitled), rr.w - 40.0f, fit, sizeof fit);
            gw_text(cv, rr.x + 28.0f, rr.y + (rr.h - g->f.ui->height) / 2.0f - 1.0f - up, fit, g->f.ui,
                    sel ? GW_TEXT : GW_DIM);
            if (l->where[i][0]) {
                gw_fit(g->f.small, l->where[i], rr.w - 40.0f, fit, sizeof fit);
                gw_text(cv, rr.x + 28.0f, rr.y + (rr.h - g->f.small->height) / 2.0f - 1.0f + up, fit, g->f.small,
                        sel ? GW_DIM : GW_FAINT);
            }
        }
        if (l->nnet < GUI_NETS) {
            struct nk_rect rr;
            if (gw_row(ctx, 34.0f, 0, &rr)) {
                l->page = GUI_PAGE_NET;
                l->request = GUI_LREQ_ADD;
            }
            cv = nk_window_get_canvas(ctx);
            gw_text(cv, rr.x + 9.0f, rr.y + (rr.h - g->f.bold->height) / 2.0f - 2.0f, "+", g->f.bold, GW_ACCENT);
            gw_text(cv, rr.x + 28.0f, rr.y + (rr.h - g->f.ui->height) / 2.0f - 1.0f, T(gui_launcher_add), g->f.ui,
                    GW_ACCENT);
        }
    }
    nk_end(ctx);
    nk_style_pop_vec2(ctx);
    nk_style_pop_vec2(ctx);
    gw_pop_bg(ctx);
}

static void draw_nav_foot(gui_lwin *g, struct nk_context *ctx, struct nk_rect r)
{
    gui_launcher *l = &g->launch;
    gw_push_bg(ctx, GW_PANEL);
    nk_style_push_vec2(ctx, &ctx->style.window.padding, nk_vec2(12, 8));
    nk_style_push_vec2(ctx, &ctx->style.window.spacing, nk_vec2(4, 2));
    nk_window_set_bounds(ctx, "nav-foot", r);
    if (nk_begin(ctx, "nav-foot", r, NK_WINDOW_NO_SCROLLBAR)) {
        struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
        struct nk_rect rr;
        char z[200];
        nk_stroke_line(cv, r.x, r.y + 0.5f, r.x + r.w, r.y + 0.5f, 1.0f, GW_LINE);
        if (gw_row(ctx, 34.0f, l->page == GUI_PAGE_VOICE, &rr))
            l->page = GUI_PAGE_VOICE;
        gw_text(nk_window_get_canvas(ctx), rr.x + 10.0f, rr.y + (rr.h - g->f.ui->height) / 2.0f - 1.0f, T(gui_voice_title), g->f.ui,
                l->page == GUI_PAGE_VOICE ? GW_TEXT : GW_DIM);
        if (gw_row(ctx, 34.0f, l->page == GUI_PAGE_PROGRAMS, &rr))
            l->page = GUI_PAGE_PROGRAMS;
        cv = nk_window_get_canvas(ctx);
        gw_text(cv, rr.x + 10.0f, rr.y + (rr.h - g->f.ui->height) / 2.0f - 1.0f, T(gui_launcher_updates), g->f.ui,
                l->page == GUI_PAGE_PROGRAMS ? GW_TEXT : GW_DIM);
        if (g->upd.state == GUI_UPD_READY || g->upd.state == GUI_UPD_FAILED)
            gw_dot(cv, rr.x + rr.w - 14.0f, rr.y + rr.h / 2.0f, 4.0f, g->upd.state == GUI_UPD_READY ? GW_ACCENT : GW_WARN);
        if (TEXT_LANGS > 1) { /* else there is nothing to choose */
            if (gw_row(ctx, 34.0f, l->page == GUI_PAGE_LANGUAGE, &rr))
                l->page = GUI_PAGE_LANGUAGE;
            cv = nk_window_get_canvas(ctx);
            gw_text(cv, rr.x + 10.0f, rr.y + (rr.h - g->f.ui->height) / 2.0f - 1.0f, T(gui_launcher_language_title), g->f.ui,
                    l->page == GUI_PAGE_LANGUAGE ? GW_TEXT : GW_DIM);
        }
        text_snprintf(z, sizeof z, T(gui_launcher_version), g->prog.version);
        nk_layout_row_dynamic(ctx, g->f.small->height + 8.0f, 1);
        rr = nk_widget_bounds(ctx);
        gw_skip(ctx, 1);
        {
            char fit[200];
            gw_fit(g->f.small, z, rr.w - 14.0f, fit, sizeof fit);
            gw_text(cv, rr.x + 10.0f, rr.y + 4.0f, fit, g->f.small, GW_FAINT);
        }
    }
    nk_end(ctx);
    nk_style_pop_vec2(ctx);
    nk_style_pop_vec2(ctx);
    gw_pop_bg(ctx);
}

/* ---- the update banner ---------------------------------------------------------------- */

static void draw_update(gui_lwin *g, struct nk_context *ctx)
{
    gui_update *u = &g->upd;
    char z[600];
    if (u->state == GUI_UPD_NONE)
        return;
    if (!gw_card_begin(ctx, "update", 62.0f))
        return;
    if (u->state == GUI_UPD_DOWNLOADING) {
        static const float cols[] = {0.62f, 0.38f};
        text_snprintf(z, sizeof z, T(gui_launcher_update_downloading), u->version);
        nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 2, cols);
        gw_label(ctx, z, g->f.ui, GW_DIM, NK_TEXT_LEFT);
        if (u->percent >= 0) {
            nk_size p = (nk_size)u->percent;
            nk_progress(ctx, &p, 100, NK_FIXED);
        } else {
            gw_skip(ctx, 1);
        }
    } else if (u->state == GUI_UPD_READY) {
        static const float cols[] = {0.43f, 0.21f, 0.20f, 0.16f};
        text_snprintf(z, sizeof z, T(gui_launcher_update_ready), u->version);
        nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 4, cols);
        gw_label(ctx, z, g->f.bold, GW_TEXT, NK_TEXT_LEFT);
        if (gw_button_primary(ctx, T(gui_launcher_update_restart), 1))
            u->request = GUI_UREQ_RESTART;
        if (gw_button(ctx, T(gui_launcher_update_on_quit), 1))
            u->request = GUI_UREQ_ON_QUIT;
        if (gw_button_flat(ctx, T(gui_launcher_update_skip), GW_DIM))
            u->request = GUI_UREQ_SKIP;
    } else {
        static const float cols[] = {0.60f, 0.24f, 0.16f};
        text_snprintf(z, sizeof z, T(gui_launcher_update_failed), u->version, u->why);
        nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 3, cols);
        {
            char fit[600];
            struct nk_rect b = nk_widget_bounds(ctx);
            gw_fit(g->f.ui, z, b.w, fit, sizeof fit);
            if (nk_widget_is_hovered(ctx))
                nk_tooltip(ctx, z);
            gw_label(ctx, fit, g->f.ui, GW_WARN, NK_TEXT_LEFT);
        }
        if (gw_button(ctx, T(gui_launcher_update_page), 1))
            u->request = GUI_UREQ_PAGE;
        if (gw_button_flat(ctx, T(gui_launcher_update_dismiss), GW_DIM))
            u->request = GUI_UREQ_DISMISS;
    }
    gw_card_end(ctx);
    gw_space(ctx, 8.0f);
}

/* ---- the network page ----------------------------------------------------------------- */

/* The link's host:port, for the header ("" when it has none). */
static void link_host(const char *link, char *out, size_t cap)
{
    const char *p = strstr(link, "://"), *e;
    out[0] = '\0';
    if (p == NULL)
        return;
    p += 3;
    e = strchr(p, '#');
    if (e == NULL)
        e = p + strlen(p);
    if ((size_t)(e - p) + 1u > cap)
        return;
    memcpy(out, p, (size_t)(e - p));
    out[e - p] = '\0';
}

static int link_ok(const char *link)
{
    char net[65];
    return gset_network_of(link, net) == 0;
}

void gui_section(gui_lwin *g, struct nk_context *ctx, const char *title)
{
    nk_layout_row_dynamic(ctx, 22.0f, 1);
    gw_label(ctx, title, g->f.bold, GW_TEXT, NK_TEXT_LEFT);
    gw_space(ctx, 2.0f);
}

static void draw_network_settings(gui_lwin *g, struct nk_context *ctx, nk_flags *fl)
{
    const char *p2p_names[3];
    static const int p2p_modes[] = {V2_P2P_OFF, V2_P2P_GROUP, V2_P2P_NEARBY};
    gui_form *f = &g->form;
    int k, cur = 0;
    p2p_names[0] = T(gui_launcher_connection_p2p_off);
    p2p_names[1] = T(gui_launcher_connection_p2p_group);
    p2p_names[2] = T(gui_launcher_connection_p2p_nearby);
    gui_field_row(g, ctx, T(gui_launcher_connection_link));
    *fl |= gw_edit(ctx, f->link, (int)sizeof f->link, nk_filter_ascii, "openfsd://host:port#key", NK_EDIT_SIG_ENTER);
    if (f->link[0] && !link_ok(f->link))
        gui_field_note(g, ctx, T(gui_launcher_connection_link_wrong), GW_WARN);
    else if (!f->link[0])
        gui_field_note(g, ctx, T(gui_launcher_connection_link_about), GW_FAINT);
    if (!link_ok(f->link))
        return; /* the rest can wait */
    gui_field_row(g, ctx, T(gui_launcher_connection_name));
    (void)gw_edit(ctx, f->title, (int)sizeof f->title, nk_filter_default, T(gui_launcher_connection_name_hint), 0);
    {
        static const float r[] = {LABEL_W, 0.74f / 3.0f, 0.74f / 3.0f, 0.74f / 3.0f};
        nk_layout_row(ctx, NK_DYNAMIC, 28.0f, 4, r);
        gw_label(ctx, T(gui_launcher_connection_p2p), g->f.ui, GW_DIM, NK_TEXT_LEFT);
        for (k = 0; k < 3; k++)
            if (p2p_modes[k] == f->p2p)
                cur = k;
        if (gw_segmented(ctx, p2p_names, 3, &cur))
            f->p2p = p2p_modes[cur];
    }
    if (f->p2p == V2_P2P_GROUP) {
        gui_field_row(g, ctx, T(gui_launcher_connection_group));
        *fl |= gw_edit(ctx, f->group, (int)sizeof f->group, gw_filter_label, T(gui_launcher_connection_group_hint),
                       NK_EDIT_SIG_ENTER);
    }
    gui_field_note(g, ctx,
               g->p2p_there < 0         ? GUI_P2P_NONE
               : f->p2p == V2_P2P_OFF   ? T(gui_launcher_connection_p2p_off_about)
               : f->p2p == V2_P2P_GROUP ? T(gui_launcher_connection_p2p_group_about)
                                        : T(gui_launcher_connection_p2p_nearby_about),
               g->p2p_there < 0 && f->p2p != V2_P2P_OFF ? GW_WARN : GW_FAINT);
}

/* The account's fields, for a network page (f is its form) or the join page. */
/* Account field k (1..3) was drawn: Tab in it goes to the next, Shift+Tab back.
 * It lets go of the keyboard at once: what comes next is for the other field. */
static void tab_from(gui_lwin *g, struct nk_context *ctx, int k, nk_flags fl)
{
    if (!(fl & NK_EDIT_ACTIVE) || !nk_input_is_key_pressed(&ctx->input, NK_KEY_TAB))
        return;
    nk_edit_unfocus(ctx);
    g->tab = nk_input_is_key_down(&ctx->input, NK_KEY_SHIFT) ? (k + 1) % 3 + 1 : k % 3 + 1;
}

static void account_fields(gui_lwin *g, struct nk_context *ctx, gui_form *f, int saved, nk_flags *fl)
{
    gui_launcher *l = &g->launch;
    const char *pw_hint = saved && f->remember ? T(gui_launcher_account_password_saved)
                          : f->device_ready    ? T(gui_launcher_account_password_not_needed)
                                               : "";
    int to = g->tab ? g->tab : !g->focus ? 0 : f->cid[0] == '\0' ? 1 : 2;
    nk_flags e;
    g->focus = g->tab = 0;
    gui_field_row(g, ctx, T(gui_launcher_account_cid));
    if (to == 1)
        nk_edit_focus(ctx, NK_EDIT_FIELD);
    e = gw_edit(ctx, f->cid, (int)sizeof f->cid, nk_filter_decimal, T(gui_launcher_account_cid_hint),
                NK_EDIT_SIG_ENTER);
    tab_from(g, ctx, 1, e);
    *fl |= e;
    gui_field_row(g, ctx, T(gui_launcher_account_password));
    if (to == 2)
        nk_edit_focus(ctx, NK_EDIT_FIELD);
    e = gw_password(ctx, f->password, sizeof f->password, pw_hint);
    tab_from(g, ctx, 2, e);
    *fl |= e;
    gui_field_row(g, ctx, T(gui_launcher_account_name));
    if (to == 3)
        nk_edit_focus(ctx, NK_EDIT_FIELD);
    e = gw_edit(ctx, f->name, (int)sizeof f->name, nk_filter_default, T(gui_launcher_account_name_hint),
                NK_EDIT_SIG_ENTER);
    tab_from(g, ctx, 3, e);
    *fl |= e;
    {
        static const float r[] = {LABEL_W, 1.0f - LABEL_W};
        nk_layout_row(ctx, NK_DYNAMIC, 26.0f, 2, r);
        gw_skip(ctx, 1);
        if (l->store != PLAT_STORE_NONE)
            nk_checkbox_label(ctx,
                              l->store == PLAT_STORE_KEYCHAIN  ? T(gui_launcher_account_remember_keychain)
                              : l->store == PLAT_STORE_WINDOWS ? T(gui_launcher_account_remember_windows)
                                                               : T(gui_launcher_account_remember_keyring),
                              &f->remember);
        else
            gw_label(ctx, T(gui_launcher_account_no_key_store), g->f.small, GW_FAINT, NK_TEXT_LEFT);
    }
}

/* "Title      what it is now                 Change" */
static int folded(gui_lwin *g, struct nk_context *ctx, const char *title, const char *z, struct nk_color dot)
{
    static const float r[] = {0.84f, 0.16f};
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    struct nk_rect b;
    char fit[256];
    float x;
    nk_layout_row(ctx, NK_DYNAMIC, 26.0f, 2, r);
    b = nk_widget_bounds(ctx);
    gw_skip(ctx, 1);
    gw_text(cv, b.x, b.y + (b.h - g->f.bold->height) / 2.0f - 1.0f, title, g->f.bold, GW_TEXT);
    x = b.x + b.w * LABEL_W / 0.84f;
    if (dot.a) {
        gw_dot(cv, x + 4.0f, b.y + b.h / 2.0f, 3.5f, dot);
        x += 16.0f;
    }
    gw_fit(g->f.ui, z, b.x + b.w - x, fit, sizeof fit);
    gw_text(cv, x, b.y + (b.h - g->f.ui->height) / 2.0f - 1.0f, fit, g->f.ui, GW_DIM);
    return gw_button_flat(ctx, T(gui_launcher_change), GW_ACCENT);
}

static void state_line(gui_lwin *g, struct nk_context *ctx, const char *z, struct nk_color c)
{
    struct nk_rect r;
    char fit[400];
    if (z[0] == '\0')
        return;
    nk_layout_row_dynamic(ctx, g->f.small->height + 8.0f, 1);
    r = nk_widget_bounds(ctx);
    gw_skip(ctx, 1);
    gw_fit(g->f.small, z, r.w - 14.0f, fit, sizeof fit);
    gw_dot(nk_window_get_canvas(ctx), r.x + 4.0f, r.y + r.h / 2.0f, 3.5f, c);
    gw_text(nk_window_get_canvas(ctx), r.x + 14.0f, r.y + 3.0f, fit, g->f.small,
            c.r == GW_FAINT.r && c.g == GW_FAINT.g && c.b == GW_FAINT.b ? GW_DIM : c);
}

/* What window w of ours does. Its line is always there, so that nothing below it moves when the window opens. */
static void window_line(gui_lwin *g, struct nk_context *ctx, int w, int state)
{
    const char *z = g->launch.win_text[w];
    if (z[0] == '\0')
        gw_space(ctx, g->f.small->height + 8.0f);
    else
        state_line(g, ctx, z, map_color(state));
}

static void draw_account(gui_lwin *g, struct nk_context *ctx, int configured)
{
    gui_form *f = &g->form;
    gui_launcher *l = &g->launch;
    nk_flags fl = 0;
    if (l->sign == GUI_SIGN_OK && !g->account_open) {
        char z[300];
        if (f->name[0])
            text_snprintf(z, sizeof z, T(gui_launcher_account_signed_in_name), f->name, f->cid);
        else
            text_snprintf(z, sizeof z, T(gui_launcher_account_signed_in), f->cid);
        if (folded(g, ctx, T(gui_launcher_account_title), z, GW_OK))
            g->account_open = g->focus = 1;
        return;
    }
    gui_section(g, ctx, T(gui_launcher_account_title));
    account_fields(g, ctx, f, l->saved, &fl);
    {
        static const float r[] = {LABEL_W, 0.28f, 0.28f, 0.18f};
        int busy = l->sign == GUI_SIGN_CHECKING;
        nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 4, r);
        gw_skip(ctx, 1);
        if (gw_button_primary(ctx, busy ? T(gui_launcher_account_signing_in) : T(gui_launcher_account_sign_in),
                              configured && f->cid[0] && !busy) ||
            (configured && f->cid[0] && !busy && (fl & NK_EDIT_COMMITED)))
            l->request = GUI_LREQ_SIGNIN;
        if (l->saved) {
            if (gw_button_flat(ctx, T(gui_launcher_account_forget), GW_DIM))
                l->request = GUI_LREQ_FORGET;
        } else {
            gw_skip(ctx, 1);
        }
        gw_skip(ctx, 1);
    }
    if (l->sign == GUI_SIGN_FAILED && l->sign_text[0]) {
        gw_space(ctx, 2.0f);
        gw_wrapped(ctx, l->sign_text, g->f.ui, GW_ERR);
    }
}

/* ---- the user's clients ---- */

static struct nk_color client_color(int st)
{
    switch (st) {
    case GCS_ONLINE: return GW_OK;
    case GCS_WORKING:
    case GCS_STARTING:
    case GCS_PREPARING:
    case GCS_RUNNING:
    case GCS_UNSUPPORTED: return GW_WARN;
    case GCS_FAILED: return GW_ERR;
    default: return GW_FAINT;
    }
}

/* Where a client is, typed by the user: a field and two buttons. */
static void draw_dir(gui_lwin *g, struct nk_context *ctx, int i)
{
    static const float r[] = {0.64f, 0.18f, 0.18f};
    gui_launcher *l = &g->launch;
    nk_flags fl;
    nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 3, r);
    fl = gw_edit(ctx, l->dir_text, (int)sizeof l->dir_text, nk_filter_default, T(gui_launcher_clients_folder_hint),
                 NK_EDIT_SIG_ENTER);
    if (gw_button(ctx, T(gui_launcher_clients_use_folder), 1) || (fl & NK_EDIT_COMMITED)) {
        l->request = GUI_LREQ_DIR;
        l->req_index = i;
    }
    if (gw_button_flat(ctx, T(gui_common_cancel), GW_DIM))
        l->dir_for = 0;
}

static void draw_client(gui_lwin *g, struct nk_context *ctx, int i, int ready)
{
    static const float r[] = {0.62f, 0.38f};
    gui_launcher *l = &g->launch;
    const gui_client *c = &l->cl[i];
    const gad_info *a = gad_at((size_t)i);
    struct nk_command_buffer *cv;
    struct nk_rect b;
    char fit[200];
    float x;
    gw_space(ctx, 6.0f);
    nk_layout_row(ctx, NK_DYNAMIC, 38.0f, 2, r);
    cv = nk_window_get_canvas(ctx);
    b = nk_widget_bounds(ctx);
    gw_skip(ctx, 1);
    gw_text(cv, b.x, b.y + 1.0f, a->name, g->f.bold, c->found ? GW_TEXT : GW_DIM);
    x = b.x + gw_text_w(g->f.bold, a->name) + 8.0f;
    if (c->version[0])
        gw_text(cv, x, b.y + 3.0f, c->version, g->f.small, GW_FAINT);
    gw_fit(g->f.small, text_get(text_lang_now, a->about), b.w, fit, sizeof fit);
    gw_text(cv, b.x, b.y + 20.0f, fit, g->f.small, GW_DIM);
    if (c->found) {
        int go = c->st.state == GCS_READY || c->st.state == GCS_FAILED || c->st.state == GCS_UNSUPPORTED;
        if (go && c->st.enabled ? gw_button_primary(ctx, c->st.button, ready) : gw_button(ctx, c->st.button, 0)) {
            l->request = GUI_LREQ_CLIENT;
            l->req_index = i;
        }
    } else if (gw_button(ctx, T(gui_launcher_clients_choose_folder), l->dir_for != i + 1)) {
        l->dir_for = i + 1;
        l->dir_text[0] = '\0';
    }
    if (c->st.text[0]) {
        struct nk_color col = c->st.warn ? GW_WARN : client_color(c->st.state);
        if (gw_text_w(g->f.small, c->st.text) > b.w / 0.62f - 20.0f) /* more than a line */
            gw_wrapped(ctx, c->st.text, g->f.small, col.r == GW_FAINT.r ? GW_DIM : col);
        else
            state_line(g, ctx, c->st.text, col);
    }
    if (c->found && l->show_all && l->dir_for != i + 1) {
        static const float w[] = {0.78f, 0.22f};
        nk_layout_row(ctx, NK_DYNAMIC, 22.0f, 2, w);
        gw_fit(g->f.small, c->dir, b.w / 0.62f * 0.76f, fit, sizeof fit);
        gw_label(ctx, fit, g->f.small, GW_FAINT, NK_TEXT_LEFT);
        if (gw_button_flat(ctx, T(gui_launcher_clients_other_folder), GW_DIM)) {
            l->dir_for = i + 1;
            gw_copy(l->dir_text, sizeof l->dir_text, c->dir);
        }
    }
    if (l->dir_for == i + 1)
        draw_dir(g, ctx, i);
}

static void draw_clients(gui_lwin *g, struct nk_context *ctx, int ready)
{
    static const float head[] = {0.74f, 0.26f};
    gui_launcher *l = &g->launch;
    int i, n = 0, here = 0;
    for (i = 0; i < GAD_COUNT; i++)
        n += l->cl[i].found;
    nk_layout_row(ctx, NK_DYNAMIC, 24.0f, 2, head);
    gw_label(ctx, T(gui_launcher_clients_title), g->f.bold, GW_TEXT, NK_TEXT_LEFT);
    if (n < GAD_COUNT) {
        if (gw_button_flat(ctx, l->show_all ? T(gui_launcher_clients_show_fewer) : T(gui_launcher_clients_show_all),
                           GW_ACCENT)) {
            l->show_all = !l->show_all;
            l->dir_for = 0;
        }
    } else {
        gw_skip(ctx, 1);
    }
    if (n > 0)
        gw_wrapped(ctx, T(gui_launcher_clients_about), g->f.small, GW_DIM);
    else
        gw_wrapped(ctx, T(gui_launcher_clients_none_found), g->f.small, GW_DIM);
    for (i = 0; i < GAD_COUNT; i++) {
        if (l->cl[i].found) {
            draw_client(g, ctx, i, ready);
            here++;
        }
    }
    if (l->show_all) {
        if (here < GAD_COUNT) {
            gw_space(ctx, 8.0f);
            nk_layout_row_dynamic(ctx, 20.0f, 1);
            gw_label(ctx, T(gui_launcher_clients_absent), g->f.small, GW_FAINT, NK_TEXT_LEFT);
        }
        for (i = 0; i < GAD_COUNT; i++)
            if (!l->cl[i].found)
                draw_client(g, ctx, i, ready);
    }
}

void gui_map_label(const char *cid, char out[V2_LABEL_MAX + 1u])
{
    size_t n = strlen(cid), most = V2_LABEL_MAX - 3u;
    gm_str s;
    gm_str_init(&s, out, V2_LABEL_MAX + 1u);
    gm_str_puts(&s, "OBS");
    gm_str_puts(&s, n == 0 ? "1" : n > most ? cid + (n - most) : cid);
}

static void ask_window(gui_launcher *l, int request, int window)
{
    l->request = request;
    l->req_index = window;
}

static void draw_map(gui_lwin *g, struct nk_context *ctx, int ready)
{
    gui_form *f = &g->form;
    gui_launcher *l = &g->launch;
    int sel = l->sel >= 0 && l->sel < l->nnet ? l->sel : -1;
    int map = sel >= 0 ? l->win[GUI_WIN_MAP][sel] : GUI_MAP_NONE;
    static const float r[] = {0.44f, 0.18f, 0.38f};
    char label[V2_LABEL_MAX + 1u];
    gui_map_label(f->cid, label);

    nk_layout_row(ctx, NK_DYNAMIC, 20.0f, 3, r);
    gw_label(ctx, T(gui_launcher_windows_map), g->f.bold, GW_TEXT, NK_TEXT_LEFT);
    gw_label(ctx, T(gui_launcher_windows_map_callsign), g->f.small, GW_FAINT, NK_TEXT_LEFT);
    gw_skip(ctx, 1);
    if (map == GUI_MAP_NONE || map == GUI_MAP_FAILED) {
        nk_flags fl;
        nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 3, r);
        gw_label(ctx, T(gui_launcher_windows_map_about), g->f.small, GW_DIM, NK_TEXT_LEFT);
        fl = gw_edit(ctx, f->label, (int)sizeof f->label, gw_filter_label, label, NK_EDIT_SIG_ENTER);
        gw_upper(f->label);
        if (gw_button(ctx, T(gui_launcher_windows_open_map), ready) || (ready && (fl & NK_EDIT_COMMITED)))
            ask_window(l, GUI_LREQ_OPEN, GUI_WIN_MAP);
    } else {
        /* its window is open: bring it up, or close it */
        static const float rr[] = {0.44f, 0.18f, 0.19f, 0.19f};
        nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 4, rr);
        gw_label(ctx, T(gui_launcher_windows_map_about), g->f.small, GW_DIM, NK_TEXT_LEFT);
        gw_label(ctx, f->label[0] ? f->label : label, g->f.bold, GW_TEXT, NK_TEXT_LEFT);
        if (gw_button(ctx, T(gui_launcher_windows_show), 1))
            ask_window(l, GUI_LREQ_SHOW, GUI_WIN_MAP);
        if (gw_button(ctx, T(gui_common_close), 1))
            ask_window(l, GUI_LREQ_CLOSE, GUI_WIN_MAP);
    }
    window_line(g, ctx, GUI_WIN_MAP, map);
}

static void draw_sweatbox(gui_lwin *g, struct nk_context *ctx, int ready)
{
    static const float r[] = {0.44f, 0.18f, 0.38f}, rr[] = {0.44f, 0.18f, 0.19f, 0.19f}; /* the map's columns */
    gui_launcher *l = &g->launch;
    struct nk_rect b, end;
    int st = l->sel >= 0 && l->sel < l->nnet ? l->win[GUI_WIN_SWEATBOX][l->sel] : GUI_MAP_NONE;
    int open = st != GUI_MAP_NONE && st != GUI_MAP_FAILED, none = g->sbx_there < 0;
    char z[300];
    nk_layout_row_dynamic(ctx, 20.0f, 1);
    gw_label(ctx, T(gui_launcher_windows_sweatbox), g->f.bold, GW_TEXT, NK_TEXT_LEFT);
    nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, open ? 4 : 3, open ? rr : r);
    b = nk_widget_bounds(ctx);
    gw_skip(ctx, 1);
    end = nk_widget_bounds(ctx);
    gw_skip(ctx, 1);
    gw_fit(g->f.small, none ? T(gui_launcher_windows_sweatbox_none) : T(gui_launcher_windows_sweatbox_about),
           end.x + end.w - b.x, z, sizeof z);
    gw_text(nk_window_get_canvas(ctx), b.x, b.y + (b.h - g->f.small->height) / 2.0f, z, g->f.small, GW_DIM);
    if (!open) {
        if (gw_button(ctx, none ? T(gui_launcher_windows_open_editors) : T(gui_launcher_windows_open_sweatbox), ready))
            ask_window(l, GUI_LREQ_OPEN, GUI_WIN_SWEATBOX);
    } else {
        if (gw_button(ctx, T(gui_launcher_windows_show), 1))
            ask_window(l, GUI_LREQ_SHOW, GUI_WIN_SWEATBOX);
        if (gw_button(ctx, T(gui_common_close), 1))
            ask_window(l, GUI_LREQ_CLOSE, GUI_WIN_SWEATBOX);
    }
    window_line(g, ctx, GUI_WIN_SWEATBOX, st);
}

/* What the connection's settings are now. */
static void connection_line(const gui_form *f, int p2p_there, char *z, size_t cap)
{
    int none = p2p_there < 0;
    if (f->p2p == V2_P2P_GROUP && f->group[0])
        text_snprintf(z, cap,
                      none ? T(gui_launcher_connection_is_group_code_none) : T(gui_launcher_connection_is_group_code),
                      f->group);
    else
        gw_copy(z, cap,
                f->p2p == V2_P2P_GROUP
                    ? none ? T(gui_launcher_connection_is_group_none) : T(gui_launcher_connection_is_group)
                : f->p2p == V2_P2P_NEARBY
                    ? none ? T(gui_launcher_connection_is_nearby_none) : T(gui_launcher_connection_is_nearby)
                    : T(gui_launcher_connection_is_off));
}

static void draw_connection(gui_lwin *g, struct nk_context *ctx, int configured)
{
    static const struct nk_color none = {0, 0, 0, 0};
    gui_form *f = &g->form;
    nk_flags fl = 0;
    if (configured && !g->settings_open) {
        char z[300];
        connection_line(f, g->p2p_there, z, sizeof z);
        if (folded(g, ctx, T(gui_launcher_connection_title), z, none))
            g->settings_open = 1;
        return;
    }
    if (configured)
        gui_section(g, ctx, T(gui_launcher_connection_title));
    draw_network_settings(g, ctx, &fl);
    if (configured) {
        static const float r[] = {0.84f, 0.16f};
        nk_layout_row(ctx, NK_DYNAMIC, 26.0f, 2, r);
        gw_skip(ctx, 1);
        if (gw_button_flat(ctx, T(gui_launcher_connection_done), GW_ACCENT) || (fl & NK_EDIT_COMMITED))
            g->settings_open = 0;
    }
}

static void draw_network(gui_lwin *g, struct nk_context *ctx)
{
    gui_form *f = &g->form;
    gui_launcher *l = &g->launch;
    int configured = link_ok(f->link), ready;
    char host[200];
    if (g->settings_for != l->sel) {
        /* another network: what works starts folded */
        g->settings_for = l->sel;
        g->settings_open = !configured;
        g->account_open = 0;
        g->focus = configured && l->sign != GUI_SIGN_OK;
    }
    /* header */
    link_host(f->link, host, sizeof host);
    nk_layout_row_dynamic(ctx, 30.0f, 1);
    gw_label(ctx, !configured ? T(gui_launcher_add) : f->title[0] ? f->title : host, g->f.title, GW_TEXT, NK_TEXT_LEFT);
    nk_layout_row_dynamic(ctx, 20.0f, 1);
    if (!configured)
        gw_label(ctx, T(gui_launcher_add_how), g->f.ui, GW_DIM, NK_TEXT_LEFT);
    else
        gw_label(ctx, host, g->f.ui, GW_DIM, NK_TEXT_LEFT);
    if (g->form_error[0]) {
        gw_space(ctx, 4.0f);
        gw_wrapped(ctx, g->form_error, g->f.ui, GW_ERR);
    }
    gw_space(ctx, 6.0f);

    if (!configured || (g->settings_open && !link_ok(f->link))) {
        gui_separator(ctx);
        draw_connection(g, ctx, 0);
        return;
    }
    gui_separator(ctx);
    draw_account(g, ctx, configured);

    ready = f->cid[0] != '\0' && l->sign != GUI_SIGN_CHECKING;
    gui_separator(ctx);
    draw_clients(g, ctx, ready);
    gw_space(ctx, 6.0f);
    gui_separator(ctx);
    draw_map(g, ctx, ready);
    draw_sweatbox(g, ctx, ready);
    gui_separator(ctx);
    draw_connection(g, ctx, 1);

    if (l->nnet > 0 && l->sel >= 0) {
        static const float r[] = {0.70f, 0.30f};
        gui_separator(ctx);
        nk_layout_row(ctx, NK_DYNAMIC, 28.0f, 2, r);
        gw_skip(ctx, 1);
        if (gw_button_danger(ctx, T(gui_launcher_remove)))
            l->request = GUI_LREQ_REMOVE;
    }
}

/* ---- a clicked join link --------------------------------------------------------------- */

static void draw_join(gui_lwin *g, struct nk_context *ctx)
{
    static const float two[] = {LABEL_W, 0.30f, 0.22f, 0.22f};
    gui_form *f = &g->join;
    gui_launcher *l = &g->launch;
    nk_flags fl = 0;
    char host[200], z[1000];
    int yes, ok = 1;
    link_host(f->link, host, sizeof host);
    nk_layout_row_dynamic(ctx, 30.0f, 1);
    if (l->join_kind == GUI_JOIN_BAD || l->join_kind == GUI_JOIN_FULL) {
        static const float one[] = {0.24f, 0.76f};
        gw_label(ctx, l->join_kind == GUI_JOIN_BAD ? T(gui_launcher_join_bad) : T(gui_launcher_join_full),
                 g->f.title, GW_TEXT, NK_TEXT_LEFT);
        gw_wrapped(ctx, l->join_kind == GUI_JOIN_BAD ? T(gui_launcher_join_bad_about) : T(gui_launcher_join_full_about),
                   g->f.ui, GW_DIM);
        gw_space(ctx, 8.0f);
        nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 2, one);
        if (gw_button(ctx, T(gui_common_ok), 1))
            l->request = GUI_LREQ_JOIN_NO;
        gw_skip(ctx, 1);
        return;
    }
    if (l->join_kind == GUI_JOIN_MOVED)
        text_snprintf(z, sizeof z, T(gui_launcher_join_moved), l->join_name);
    else
        text_snprintf(z, sizeof z, T(gui_launcher_join_new), host);
    gw_label(ctx, z, g->f.title, GW_TEXT, NK_TEXT_LEFT);
    if (l->join_kind == GUI_JOIN_MOVED)
        text_snprintf(z, sizeof z, T(gui_launcher_join_moved_about), host, l->join_was);
    gw_wrapped(ctx, l->join_kind == GUI_JOIN_MOVED ? z : T(gui_launcher_join_new_about), g->f.ui, GW_DIM);
    gw_space(ctx, 4.0f);
    gui_field_row(g, ctx, T(gui_launcher_join_server));
    gw_label(ctx, host, g->f.ui, GW_TEXT, NK_TEXT_LEFT);
    gui_field_row(g, ctx, T(gui_launcher_join_key));
    gw_label(ctx, l->join_key, g->f.mono, GW_DIM, NK_TEXT_LEFT);
    if (l->join_kind == GUI_JOIN_NEW) {
        gui_separator(ctx);
        gui_section(g, ctx, T(gui_launcher_join_account));
        account_fields(g, ctx, f, 0, &fl);
        ok = f->cid[0] != '\0' && f->password[0] != '\0';
    }
    gw_space(ctx, 6.0f);
    nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 4, two);
    gw_skip(ctx, 1);
    yes = gw_button_primary(
        ctx, l->join_kind == GUI_JOIN_MOVED ? T(gui_launcher_join_use_address) : T(gui_launcher_join_join), ok);
    if (yes || (ok && (fl & NK_EDIT_COMMITED)))
        l->request = GUI_LREQ_JOIN;
    if (gw_button_flat(ctx, T(gui_launcher_join_not_now), GW_DIM))
        l->request = GUI_LREQ_JOIN_NO;
    gw_skip(ctx, 1);
}

/* ---- the updates and adapters page ---------------------------------------------------- */

static void program_request(gui_lwin *g, int req, const char *id)
{
    g->prog.request = req;
    gw_copy(g->prog.req_id, sizeof g->prog.req_id, id);
}

static void draw_programs(gui_lwin *g, struct nk_context *ctx)
{
    gui_programs *p = &g->prog;
    char z[300];
    int i;
    static const float head[] = {0.66f, 0.34f};
    nk_layout_row_dynamic(ctx, 30.0f, 1);
    gw_label(ctx, T(gui_launcher_updates), g->f.title, GW_TEXT, NK_TEXT_LEFT);
    nk_layout_row_dynamic(ctx, 20.0f, 1);
    gw_label(ctx, T(gui_launcher_programs_about), g->f.ui, GW_DIM, NK_TEXT_LEFT);
    gw_space(ctx, 6.0f);
    gui_separator(ctx);

    gui_section(g, ctx, T(gui_launcher_programs_client));
    nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 2, head);
    text_snprintf(z, sizeof z, T(gui_launcher_version), p->version);
    gw_label(ctx, z, g->f.ui, GW_TEXT, NK_TEXT_LEFT);
    if (gw_button(ctx, T(gui_launcher_programs_check), p->release))
        program_request(g, GUI_PREQ_CHECK, "");
    gw_wrapped(ctx,
               !p->release  ? T(gui_launcher_programs_from_source)
               : p->note[0] ? p->note
                            : T(gui_launcher_programs_up_to_date),
               g->f.small, GW_DIM);

    gui_separator(ctx);
    gui_section(g, ctx, T(gui_launcher_programs_adapters));
    gw_wrapped(ctx, T(gui_launcher_programs_adapters_about), g->f.small, GW_DIM);
    if (p->nad == 0) {
        gw_space(ctx, 4.0f);
        gw_wrapped(ctx, T(gui_launcher_programs_none), g->f.ui, GW_FAINT);
    }
    for (i = 0; i < p->nad; i++) {
        gui_adapter *a = &p->ad[i];
        static const float row[] = {0.82f, 0.18f};
        gw_space(ctx, 6.0f);
        nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 2, row);
        text_snprintf(z, sizeof z, T(gui_launcher_programs_adapter), a->title, a->installed);
        gw_label(ctx, z, g->f.bold, GW_TEXT, NK_TEXT_LEFT);
        if (gw_button_flat(ctx, T(gui_launcher_programs_remove), GW_ERR))
            program_request(g, GUI_PREQ_REMOVE, a->id);
        if (a->about[0])
            gw_wrapped(ctx, a->about, g->f.small, GW_DIM);
    }
}

/* ---- the language page ----------------------------------------------------------------- */

/* Choice 0 is automatic, then every language by its own name. */
static const char *language_name(const void *automatic, int i)
{
    return i == 0 ? automatic : text_langs[i - 1].name;
}

static void draw_language(gui_lwin *g, struct nk_context *ctx)
{
    static const float r[] = {0.5f, 0.5f};
    gui_launcher *l = &g->launch;
    char automatic[200];
    int sel = l->language + 1;
    nk_layout_row_dynamic(ctx, 30.0f, 1);
    gw_label(ctx, T(gui_launcher_language_title), g->f.title, GW_TEXT, NK_TEXT_LEFT);
    gw_wrapped(ctx, T(gui_launcher_language_about), g->f.ui, GW_DIM);
    gw_space(ctx, 6.0f);
    nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 2, r);
    text_snprintf(automatic, sizeof automatic, T(gui_launcher_language_automatic), text_langs[glang_automatic()].name);
    if (gw_choice(ctx, language_name, automatic, TEXT_LANGS + 1, &sel)) {
        l->request = GUI_LREQ_LANGUAGE;
        l->req_index = sel - 1;
    }
    gw_skip(ctx, 1);
    gw_space(ctx, 4.0f);
    gw_wrapped(ctx, T(gui_launcher_language_automatic_about), g->f.small, GW_DIM);
    gw_wrapped(ctx, T(gui_launcher_language_open_windows), g->f.small, GW_DIM);
}

/* ---- the frame ------------------------------------------------------------------------ */

void gui_launcher_draw(gui_lwin *g, struct nk_context *ctx, float w, float h)
{
    struct nk_rect page = nk_rect(NAV_W, 0, w - NAV_W, h);
    float pw = page.w > 760.0f ? 680.0f : page.w - 56.0f, pad = (page.w - pw) / 2.0f;
    draw_nav(g, ctx, nk_rect(0, 0, NAV_W, h - FOOT_H));
    draw_nav_foot(g, ctx, nk_rect(0, h - FOOT_H, NAV_W, FOOT_H));
    gw_push_bg(ctx, GW_BG);
    nk_style_push_vec2(ctx, &ctx->style.window.padding, nk_vec2(pad, 28));
    nk_style_push_float(ctx, &ctx->style.window.border, 0.0f);
    nk_window_set_bounds(ctx, "page", page);
    if (nk_begin(ctx, "page", page, 0)) {
        draw_update(g, ctx);
        if (g->launch.page == GUI_PAGE_PROGRAMS)
            draw_programs(g, ctx);
        else if (g->launch.page == GUI_PAGE_VOICE)
            gui_voice_draw(g, ctx);
        else if (g->launch.page == GUI_PAGE_LANGUAGE)
            draw_language(g, ctx);
        else if (g->launch.page == GUI_PAGE_JOIN)
            draw_join(g, ctx);
        else
            draw_network(g, ctx);
        gw_space(ctx, 20.0f);
    }
    nk_end(ctx);
    nk_style_pop_float(ctx);
    nk_style_pop_vec2(ctx);
    gw_pop_bg(ctx);
}

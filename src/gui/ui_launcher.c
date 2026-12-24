/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The launcher's screen (ui.h). Layout, in logical units:
 *
 *   +--------------+------------------------------------------------+
 *   | openfsd      |  Demo network                                  |
 *   |              |  127.0.0.1:6810                                |
 *   | NETWORKS     |                                                |
 *   | * Demo       |  NETWORK    join link, name, peer to peer      |
 *   |   Home       |  ACCOUNT    CID, your name, password           |
 *   | + Add        |  START      [OBS1] [Open map]                  |
 *   |              |             [Fly with vPilot]                  |
 *   +--------------+                                                |
 *   | Updates and  |                         [Remove this network]  |
 *   | adapters     |                                                |
 *   +--------------+------------------------------------------------+
 *
 * The left bar picks the page: a network, or updates and adapters. The
 * network page reads top to bottom the way a first start goes: where (the
 * join link), who (the account), then what to start. Once a network works
 * its connection settings fold into one line.
 */
#include "gui/ui.h"

#include <string.h>

#include "crypto/aead.h"
#include "gui/settings.h"

#define NAV_W 248.0f
#define FOOT_H 84.0f
#define LABEL_W 0.26f

void gui_launcher_init(gui_lwin *g)
{
    memset(g, 0, sizeof *g);
    g->form.p2p = V2_P2P_OFF;
    g->settings_for = -2;
}

void gui_launcher_free(gui_lwin *g) { crypto_wipe_mem(g->form.password, sizeof g->form.password); }

static struct nk_color map_color(int st)
{
    return st == GUI_MAP_ONLINE                                                       ? GW_OK
           : st == GUI_MAP_FAILED                                                     ? GW_ERR
           : st == GUI_MAP_STARTING || st == GUI_MAP_CONNECTING || st == GUI_MAP_RECONNECTING ? GW_WARN
                                                                                      : GW_FAINT;
}

/* A field's label on the left of a two-column row; the caller adds the field. */
static void field_row(gui_lwin *g, struct nk_context *ctx, const char *label)
{
    static const float r[] = {LABEL_W, 1.0f - LABEL_W};
    nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 2, r);
    gw_label(ctx, label, g->f.ui, GW_DIM, NK_TEXT_LEFT);
}

/* A note under a field, in the field's column. */
static void field_note(gui_lwin *g, struct nk_context *ctx, const char *z, struct nk_color c)
{
    static const float r[] = {LABEL_W, 1.0f - LABEL_W};
    nk_layout_row(ctx, NK_DYNAMIC, g->f.small->height + 6.0f, 2, r);
    gw_skip(ctx, 1);
    gw_label(ctx, z, g->f.small, c, NK_TEXT_LEFT);
}

static void separator(struct nk_context *ctx)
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
        gw_text(cv, b.x + 8.0f, b.y + 2.0f, "NETWORKS", g->f.small, GW_FAINT);
        for (i = 0; i < l->nnet; i++) {
            struct nk_rect rr;
            char fit[64];
            int sel = i == l->sel && l->page == 0;
            if (gw_row(ctx, 34.0f, sel, &rr)) {
                l->page = 0;
                if (i != l->sel) {
                    l->request = GUI_LREQ_SELECT;
                    l->req_index = i;
                }
            }
            cv = nk_window_get_canvas(ctx);
            if (l->map[i] != GUI_MAP_NONE)
                gw_dot(cv, rr.x + 14.0f, rr.y + rr.h / 2.0f, 4.0f, map_color(l->map[i]));
            else
                nk_stroke_circle(cv, nk_rect(rr.x + 10.0f, rr.y + rr.h / 2.0f - 4.0f, 8.0f, 8.0f), 1.0f, GW_FAINT);
            gw_fit(g->f.ui, l->title[i][0] ? l->title[i] : "Untitled network", rr.w - 40.0f, fit, sizeof fit);
            gw_text(cv, rr.x + 28.0f, rr.y + (rr.h - g->f.ui->height) / 2.0f - 1.0f, fit, g->f.ui,
                    sel ? GW_TEXT : GW_DIM);
        }
        if (l->nnet < GUI_NETS) {
            struct nk_rect rr;
            if (gw_row(ctx, 34.0f, 0, &rr)) {
                l->page = 0;
                l->request = GUI_LREQ_ADD;
            }
            cv = nk_window_get_canvas(ctx);
            gw_text(cv, rr.x + 9.0f, rr.y + (rr.h - g->f.bold->height) / 2.0f - 2.0f, "+", g->f.bold, GW_ACCENT);
            gw_text(cv, rr.x + 28.0f, rr.y + (rr.h - g->f.ui->height) / 2.0f - 1.0f, "Add a network", g->f.ui,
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
        char z[96];
        size_t n;
        nk_stroke_line(cv, r.x, r.y + 0.5f, r.x + r.w, r.y + 0.5f, 1.0f, GW_LINE);
        if (gw_row(ctx, 34.0f, l->page == 1, &rr))
            l->page = 1;
        cv = nk_window_get_canvas(ctx);
        gw_text(cv, rr.x + 10.0f, rr.y + (rr.h - g->f.ui->height) / 2.0f - 1.0f, "Updates and adapters", g->f.ui,
                l->page == 1 ? GW_TEXT : GW_DIM);
        if (g->upd.state == GUI_UPD_READY || g->upd.state == GUI_UPD_FAILED)
            gw_dot(cv, rr.x + rr.w - 14.0f, rr.y + rr.h / 2.0f, 4.0f, g->upd.state == GUI_UPD_READY ? GW_ACCENT : GW_WARN);
        memcpy(z, "openfsd client ", 16u);
        n = strlen(g->prog.version);
        if (n > sizeof z - 16u)
            n = sizeof z - 16u;
        memcpy(z + 15, g->prog.version, n);
        z[15 + n] = '\0';
        nk_layout_row_dynamic(ctx, g->f.small->height + 8.0f, 1);
        rr = nk_widget_bounds(ctx);
        gw_skip(ctx, 1);
        {
            char fit[96];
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
    char z[256];
    gm_str s;
    if (u->state == GUI_UPD_NONE)
        return;
    if (!gw_card_begin(ctx, "update", 62.0f))
        return;
    gm_str_init(&s, z, sizeof z);
    if (u->state == GUI_UPD_DOWNLOADING) {
        static const float cols[] = {0.62f, 0.38f};
        gm_str_puts(&s, "Downloading openfsd client ");
        gm_str_puts(&s, u->version);
        gm_str_puts(&s, "\xe2\x80\xa6");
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
        gm_str_puts(&s, "Version ");
        gm_str_puts(&s, u->version);
        gm_str_puts(&s, " is ready");
        nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 4, cols);
        gw_label(ctx, z, g->f.bold, GW_TEXT, NK_TEXT_LEFT);
        if (gw_button_primary(ctx, "Restart now", 1))
            u->request = GUI_UREQ_RESTART;
        if (gw_button(ctx, "When I quit", 1))
            u->request = GUI_UREQ_ON_QUIT;
        if (gw_button_flat(ctx, "Skip it", GW_DIM))
            u->request = GUI_UREQ_SKIP;
    } else {
        static const float cols[] = {0.60f, 0.24f, 0.16f};
        gm_str_puts(&s, "Couldn't update to ");
        gm_str_puts(&s, u->version);
        gm_str_puts(&s, ": ");
        gm_str_puts(&s, u->why);
        nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 3, cols);
        {
            char fit[256];
            struct nk_rect b = nk_widget_bounds(ctx);
            gw_fit(g->f.ui, z, b.w, fit, sizeof fit);
            if (nk_widget_is_hovered(ctx))
                nk_tooltip(ctx, z);
            gw_label(ctx, fit, g->f.ui, GW_WARN, NK_TEXT_LEFT);
        }
        if (gw_button(ctx, "Download page", 1))
            u->request = GUI_UREQ_PAGE;
        if (gw_button_flat(ctx, "Dismiss", GW_DIM))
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

static void section(gui_lwin *g, struct nk_context *ctx, const char *title)
{
    nk_layout_row_dynamic(ctx, 22.0f, 1);
    gw_label(ctx, title, g->f.bold, GW_TEXT, NK_TEXT_LEFT);
    gw_space(ctx, 2.0f);
}

static void draw_network_settings(gui_lwin *g, struct nk_context *ctx, nk_flags *fl)
{
    static const char *const p2p_names[] = {"Off", "Group", "Nearby"};
    static const int p2p_modes[] = {V2_P2P_OFF, V2_P2P_GROUP, V2_P2P_NEARBY};
    gui_form *f = &g->form;
    int k, cur = 0;
    field_row(g, ctx, "Join link");
    *fl |= gw_edit(ctx, f->link, (int)sizeof f->link, nk_filter_ascii, "openfsd://host:port#key", NK_EDIT_SIG_ENTER);
    if (f->link[0] && !link_ok(f->link))
        field_note(g, ctx, "A join link looks like openfsd://host:port#key", GW_WARN);
    else if (!f->link[0])
        field_note(g, ctx, "Your network publishes it. It names the server and its key.", GW_FAINT);
    field_row(g, ctx, "Name");
    (void)gw_edit(ctx, f->title, (int)sizeof f->title, nk_filter_default, "What to call it here", 0);
    {
        static const float r[] = {LABEL_W, 0.74f / 3.0f, 0.74f / 3.0f, 0.74f / 3.0f};
        nk_layout_row(ctx, NK_DYNAMIC, 28.0f, 4, r);
        gw_label(ctx, "Peer to peer", g->f.ui, GW_DIM, NK_TEXT_LEFT);
        for (k = 0; k < 3; k++)
            if (p2p_modes[k] == f->p2p)
                cur = k;
        if (gw_segmented(ctx, p2p_names, 3, &cur))
            f->p2p = p2p_modes[cur];
    }
    if (f->p2p == V2_P2P_GROUP) {
        field_row(g, ctx, "Group code");
        *fl |= gw_edit(ctx, f->group, (int)sizeof f->group, gw_filter_label, "Shared by your group", NK_EDIT_SIG_ENTER);
    }
    field_note(g, ctx,
               f->p2p == V2_P2P_OFF      ? "Everything goes through the server."
               : f->p2p == V2_P2P_GROUP ? "Direct links to others with the same code."
                                        : "Direct links to traffic near you.",
               GW_FAINT);
}

static void draw_account(gui_lwin *g, struct nk_context *ctx, nk_flags *fl)
{
    gui_form *f = &g->form;
    gui_launcher *l = &g->launch;
    const char *pw_hint = l->saved && f->remember ? "Saved: no need to type it"
                          : f->device_ready      ? "Not needed on this computer"
                                                 : "Needed the first time";
    field_row(g, ctx, "CID");
    *fl |= gw_edit(ctx, f->cid, (int)sizeof f->cid, nk_filter_decimal, "Your account number", NK_EDIT_SIG_ENTER);
    field_row(g, ctx, "Your name");
    *fl |= gw_edit(ctx, f->name, (int)sizeof f->name, nk_filter_default, "Shown to others", NK_EDIT_SIG_ENTER);
    field_row(g, ctx, "Password");
    *fl |= gw_password(ctx, f->password, sizeof f->password, pw_hint);
    {
        static const float r[] = {LABEL_W, 1.0f - LABEL_W};
        nk_layout_row(ctx, NK_DYNAMIC, 26.0f, 2, r);
        gw_skip(ctx, 1);
        if (l->store[0]) {
            char z[96];
            gm_str s;
            gm_str_init(&s, z, sizeof z);
            gm_str_puts(&s, "Remember it in ");
            gm_str_puts(&s, l->store);
            nk_checkbox_label(ctx, z, &f->remember);
        } else {
            gw_label(ctx, "This computer has no key store to remember it in.", g->f.small, GW_FAINT, NK_TEXT_LEFT);
        }
    }
    if (l->saved && f->remember && f->password[0] == '\0') {
        static const float r[] = {LABEL_W, 0.50f, 0.24f};
        nk_layout_row(ctx, NK_DYNAMIC, 24.0f, 3, r);
        gw_skip(ctx, 1);
        gw_label(ctx, "\xe2\x9c\x93  Your password is saved.", g->f.small, GW_OK, NK_TEXT_LEFT);
        if (gw_button_flat(ctx, "Forget it", GW_DIM))
            l->request = GUI_LREQ_FORGET;
    } else if (f->device_ready && f->password[0] == '\0') {
        field_note(g, ctx, "\xe2\x9c\x93  This computer is registered: the map signs in without a password.", GW_OK);
    }
}

/* One thing to start: its name and what it does on the left, its controls
 * on the right, its state below. */
static void start_head(gui_lwin *g, struct nk_context *ctx, const char *title, const char *above_field)
{
    static const float r[] = {0.44f, 0.22f, 0.34f};
    nk_layout_row(ctx, NK_DYNAMIC, 20.0f, 3, r);
    gw_label(ctx, title, g->f.bold, GW_TEXT, NK_TEXT_LEFT);
    gw_label(ctx, above_field, g->f.small, GW_FAINT, NK_TEXT_LEFT);
    gw_skip(ctx, 1);
}

static void state_line(gui_lwin *g, struct nk_context *ctx, const char *z, struct nk_color c)
{
    struct nk_rect r;
    if (z[0] == '\0')
        return;
    nk_layout_row_dynamic(ctx, g->f.small->height + 8.0f, 1);
    r = nk_widget_bounds(ctx);
    gw_skip(ctx, 1);
    gw_dot(nk_window_get_canvas(ctx), r.x + 4.0f, r.y + r.h / 2.0f, 3.5f, c);
    gw_text(nk_window_get_canvas(ctx), r.x + 14.0f, r.y + 3.0f, z, g->f.small,
            c.r == GW_FAINT.r && c.g == GW_FAINT.g && c.b == GW_FAINT.b ? GW_DIM : c);
}

static void draw_start(gui_lwin *g, struct nk_context *ctx, int ready, nk_flags fl)
{
    gui_form *f = &g->form;
    gui_launcher *l = &g->launch;
    int sel = l->sel >= 0 && l->sel < l->nnet ? l->sel : -1;
    int map = sel >= 0 ? l->map[sel] : GUI_MAP_NONE;
    static const float r[] = {0.44f, 0.22f, 0.34f};

    start_head(g, ctx, "Traffic map", "Callsign");
    if (map == GUI_MAP_NONE || map == GUI_MAP_FAILED) {
        nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 3, r);
        gw_label(ctx, "Watch the network live, as an observer", g->f.small, GW_DIM, NK_TEXT_LEFT);
        (void)gw_edit(ctx, f->label, (int)sizeof f->label, gw_filter_label, "OBS1", 0);
        gw_upper(f->label);
        if (gw_button_primary(ctx, "Open map", ready) || (ready && (fl & NK_EDIT_COMMITED)))
            l->request = GUI_LREQ_MAP;
    } else {
        /* its window is open: bring it up, or close it */
        static const float rr[] = {0.44f, 0.22f, 0.17f, 0.17f};
        nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 4, rr);
        gw_label(ctx, "Watch the network live, as an observer", g->f.small, GW_DIM, NK_TEXT_LEFT);
        gw_label(ctx, f->label, g->f.bold, GW_TEXT, NK_TEXT_LEFT);
        if (gw_button_primary(ctx, "Show", 1))
            l->request = GUI_LREQ_MAP_SHOW;
        if (gw_button(ctx, "Close", 1))
            l->request = GUI_LREQ_MAP_CLOSE;
    }
    state_line(g, ctx, l->map_text, map_color(map));

    if (l->vp != GUI_VP_HIDDEN) {
        struct nk_color c = l->vp == GUI_VP_ONLINE                                       ? GW_OK
                            : l->vp == GUI_VP_FAILED                                     ? GW_ERR
                            : l->vp == GUI_VP_STARTING || l->vp == GUI_VP_RUNNING ||
                                      l->vp == GUI_VP_INSTALLING                         ? GW_WARN
                                                                                         : GW_FAINT;
        gw_space(ctx, 10.0f);
        start_head(g, ctx, "vPilot", "");
        nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 3, r);
        gw_label(ctx, "Fly on this network with vPilot", g->f.small, GW_DIM, NK_TEXT_LEFT);
        gw_skip(ctx, 1);
        if (l->vp == GUI_VP_MISSING) {
            if (gw_button(ctx, "Install adapter", 1))
                l->request = GUI_LREQ_INSTALL;
        } else if (l->vp == GUI_VP_READY || l->vp == GUI_VP_FAILED) {
            if (gw_button_primary(ctx, "Fly with vPilot", ready))
                l->request = GUI_LREQ_VPILOT;
        } else {
            (void)gw_button(ctx, "Fly with vPilot", 0);
        }
        state_line(g, ctx, l->vp_text, c);
    }
}

static void draw_network(gui_lwin *g, struct nk_context *ctx)
{
    gui_form *f = &g->form;
    gui_launcher *l = &g->launch;
    nk_flags fl = 0;
    int configured = link_ok(f->link), have_cid = f->cid[0] != '\0';
    char host[200];
    if (g->settings_for != l->sel) {
        /* another network: its settings start folded once it works */
        g->settings_for = l->sel;
        g->settings_open = !configured;
    }
    /* header */
    link_host(f->link, host, sizeof host);
    nk_layout_row_dynamic(ctx, 30.0f, 1);
    gw_label(ctx, !configured ? "Add a network" : f->title[0] ? f->title : host, g->f.title, GW_TEXT, NK_TEXT_LEFT);
    nk_layout_row_dynamic(ctx, 20.0f, 1);
    if (!configured)
        gw_label(ctx, "Paste the join link your network gave you, then your account. Each network keeps its own.",
                 g->f.ui, GW_DIM, NK_TEXT_LEFT);
    else
        gw_label(ctx, host, g->f.ui, GW_DIM, NK_TEXT_LEFT);
    gw_space(ctx, 6.0f);

    /* where */
    separator(ctx);
    if (configured && !g->settings_open) {
        static const float r[] = {0.80f, 0.20f};
        char z[256];
        gm_str s;
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, "Peer to peer ");
        gm_str_puts(&s, gset_p2p_name(f->p2p));
        if (f->p2p == V2_P2P_GROUP && f->group[0]) {
            gm_str_puts(&s, ", group ");
            gm_str_puts(&s, f->group);
        }
        nk_layout_row(ctx, NK_DYNAMIC, 26.0f, 2, r);
        {
            struct nk_rect b = nk_widget_bounds(ctx);
            struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
            gw_skip(ctx, 1);
            gw_text(cv, b.x, b.y + (b.h - g->f.bold->height) / 2.0f - 1.0f, "Network", g->f.bold, GW_TEXT);
            gw_text(cv, b.x + b.w * LABEL_W / 0.80f, b.y + (b.h - g->f.ui->height) / 2.0f - 1.0f, z, g->f.ui, GW_DIM);
        }
        if (gw_button_flat(ctx, "Change", GW_ACCENT))
            g->settings_open = 1;
    } else {
        section(g, ctx, "Network");
        draw_network_settings(g, ctx, &fl);
        if (configured) {
            static const float r[] = {0.80f, 0.20f};
            nk_layout_row(ctx, NK_DYNAMIC, 26.0f, 2, r);
            gw_skip(ctx, 1);
            if (gw_button_flat(ctx, "Done", GW_ACCENT))
                g->settings_open = 0;
        }
    }

    /* who */
    separator(ctx);
    section(g, ctx, "Account");
    draw_account(g, ctx, &fl);

    /* what */
    separator(ctx);
    section(g, ctx, "Start");
    draw_start(g, ctx, configured && have_cid, fl);
    if (!configured || !have_cid) {
        gw_space(ctx, 2.0f);
        gw_wrapped(ctx, !configured ? "Add the join link above to start anything." : "Add your CID to start.",
                   g->f.small, GW_FAINT);
    }

    if (g->form_error[0]) {
        gw_space(ctx, 6.0f);
        gw_wrapped(ctx, g->form_error, g->f.ui, GW_ERR);
    }

    if (l->nnet > 0 && l->sel >= 0) {
        static const float r[] = {0.70f, 0.30f};
        gw_space(ctx, 10.0f);
        separator(ctx);
        nk_layout_row(ctx, NK_DYNAMIC, 28.0f, 2, r);
        gw_skip(ctx, 1);
        if (gw_button_danger(ctx, "Remove this network"))
            l->request = GUI_LREQ_REMOVE;
    }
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
    char z[256];
    gm_str s;
    int i;
    static const float head[] = {0.66f, 0.34f};
    nk_layout_row_dynamic(ctx, 30.0f, 1);
    gw_label(ctx, "Updates and adapters", g->f.title, GW_TEXT, NK_TEXT_LEFT);
    nk_layout_row_dynamic(ctx, 20.0f, 1);
    gw_label(ctx, "This client keeps itself and its adapters up to date.", g->f.ui, GW_DIM, NK_TEXT_LEFT);
    gw_space(ctx, 6.0f);
    separator(ctx);

    section(g, ctx, "This client");
    nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 2, head);
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, "openfsd client ");
    gm_str_puts(&s, p->version);
    gw_label(ctx, z, g->f.ui, GW_TEXT, NK_TEXT_LEFT);
    if (gw_button(ctx, "Check for updates", p->release))
        program_request(g, GUI_PREQ_CHECK, "");
    gw_wrapped(ctx,
               p->release ? (p->note[0] ? p->note : "Up to date.")
                          : "A build from source: it does not update itself or install adapters.",
               g->f.small, GW_DIM);

    separator(ctx);
    section(g, ctx, "Adapters");
    gw_wrapped(ctx, "Adapters let a pilot client use this network directly, without a separate program.", g->f.small,
               GW_DIM);
    if (p->nad == 0)
        gw_wrapped(ctx, "There are no adapters for this computer.", g->f.ui, GW_FAINT);
    for (i = 0; i < p->nad; i++) {
        gui_adapter *a = &p->ad[i];
        static const float row[] = {0.46f, 0.18f, 0.18f, 0.18f};
        int stale = a->installed[0] && p->release && strcmp(a->installed, p->version) != 0;
        gw_space(ctx, 6.0f);
        nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 4, row);
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, a->title);
        if (a->installed[0]) {
            gm_str_puts(&s, "  ");
            gm_str_puts(&s, a->installed);
        }
        gw_label(ctx, z, g->f.bold, GW_TEXT, NK_TEXT_LEFT);
        if (a->state == GUI_AD_WORKING) {
            nk_size pc = (nk_size)(a->percent < 0 ? 0 : a->percent);
            nk_progress(ctx, &pc, 100, NK_FIXED);
            gw_skip(ctx, 2);
        } else if (a->installed[0]) {
            if (gw_button(ctx, "Start", 1))
                program_request(g, GUI_PREQ_LAUNCH, a->id);
            if (stale) {
                if (gw_button_primary(ctx, "Update", 1))
                    program_request(g, GUI_PREQ_INSTALL, a->id);
            } else {
                gw_skip(ctx, 1);
            }
            if (gw_button_flat(ctx, "Remove", GW_ERR))
                program_request(g, GUI_PREQ_REMOVE, a->id);
        } else {
            if (gw_button_primary(ctx, "Install", p->release))
                program_request(g, GUI_PREQ_INSTALL, a->id);
            gw_skip(ctx, 2);
        }
        gm_str_init(&s, z, sizeof z);
        if (a->state == GUI_AD_WORKING) {
            gm_str_puts(&s, "Downloading and checking\xe2\x80\xa6");
        } else if (a->state == GUI_AD_FAILED) {
            gm_str_puts(&s, a->why);
        } else {
            gm_str_puts(&s, a->about);
            if (stale)
                gm_str_puts(&s, ". An update to this client's version is ready to install.");
        }
        gw_wrapped(ctx, z, g->f.small, a->state == GUI_AD_FAILED ? GW_WARN : GW_DIM);
    }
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
        if (g->launch.page == 1)
            draw_programs(g, ctx);
        else
            draw_network(g, ctx);
        gw_space(ctx, 20.0f);
    }
    nk_end(ctx);
    nk_style_pop_float(ctx);
    nk_style_pop_vec2(ctx);
    gw_pop_bg(ctx);
}

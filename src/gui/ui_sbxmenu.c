/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The menu with every instruction for an aircraft as it is now, by group, each
 * with its command. What is typed narrows it; up, down and Enter choose. It opens
 * beside the panel ("More"), or at the mouse, and then has the panel's buttons on
 * top. See ui_sbxact.h. */
#include "gui/ui_sbxact.h"
#include "gui/ui_sbxnav.h"

#include <string.h>

#define MENU_W 340.0f
#define MENU_H 560.0f
#define ITEM_H 23.0f
#define GROUP_H 24.0f
#define FIND_H 34.0f

typedef struct {
    int head;                /* 1: only the name of the group that begins here */
    sca_action a;
} entry;
#define ENTRIES (SCA_ALL + SCA_BUTTONS + SCA_GROUPS + 2u)

/* Is it wanted by what is typed? by_group: the words of its group do, too, "pattern" for all of the traffic circuit. */
static int wanted(const ctl *t, const sca_action *a, int by_group)
{
    sca_action g;
    if (sca_match(a, t->act->find))
        return 1;
    memset(&g, 0, sizeof g);
    gw_copy(g.label, sizeof g.label, sca_group_name(a->group));
    return by_group && sca_match(&g, t->act->find);
}

/* What it has now. Returns how many, *items of them can be chosen. */
static size_t gather(ctl *t, entry *e, size_t *items, int by_group)
{
    static const unsigned char AIR[SCA_GROUPS] = {SCA_G_TURN, SCA_G_LEVEL, SCA_G_LAND, SCA_G_PATTERN, SCA_G_GROUND, SCA_G_RADIO, SCA_G_SELF},
                               GROUND[SCA_GROUPS] = {SCA_G_GROUND, SCA_G_TURN, SCA_G_LEVEL, SCA_G_LAND, SCA_G_PATTERN, SCA_G_RADIO, SCA_G_SELF};
    static sca_action all[SCA_ALL];
    const v2_sbx_aircraft *a = ctl_sel(t);
    sca_action top[SCA_BUTTONS + 1u];
    sca_seen s;
    size_t n = 0, i, j, ntop = 0, nall;
    int g;
    *items = 0;
    if (a == NULL)
        return 0;
    ctl_seen(t, a, &s);
    nall = sca_all(&s, all, SCA_ALL);
    if (t->act->at_mouse) {
        ntop = sca_actions(&s, top);
        for (i = j = 0; i < ntop; i++) /* the form for the circuit is the panel's; its ways in are in the group */
            if (top[i].what != SCA_ENTERS)
                top[j++] = top[i];
        ntop = j + (size_t)sca_go_around(&s, &top[j]);
        for (i = 0; i < ntop; i++)
            if (wanted(t, &top[i], by_group)) {
                e[n].head = 0;
                e[n++].a = top[i];
            }
    }
    *items = n;
    for (g = 0; g < SCA_GROUPS; g++) {
        int group = a->on_ground ? GROUND[g] : AIR[g], begun = 0;
        for (i = 0; i < nall; i++) {
            if (all[i].group != group || !wanted(t, &all[i], by_group))
                continue;
            for (j = 0; j < ntop && strcmp(top[j].line, all[i].line) != 0; j++) {}
            if (j < ntop)
                continue;
            if (!begun) {
                memset(&e[n], 0, sizeof e[n]);
                e[n].head = 1;
                gw_copy(e[n++].a.label, sizeof e[0].a.label, sca_group_name(group));
                begun = 1;
            }
            e[n].head = 0;
            e[n++].a = all[i];
            ++*items;
        }
    }
    return n;
}

static size_t entries(ctl *t, entry *e, size_t *items)
{
    size_t n = gather(t, e, items, 0);
    return *items > 0 ? n : gather(t, e, items, 1); /* no instruction is called so: a group may be */
}

/* The one that is most likely meant by what is typed, from 0. */
static int likeliest(const ctl *t, const entry *e, size_t n)
{
    size_t i;
    int k = 0, best = -1, at = 0;
    for (i = 0; i < n; i++) {
        int is;
        if (e[i].head)
            continue;
        is = sca_meant(&e[i].a, t->act->find);
        if (is > best) {
            best = is;
            at = k;
        }
        k++;
    }
    return at;
}

/* What it is known by: its command, or its words when it has none. */
static const char *named(const sca_action *a) { return a->line[0] != '\0' ? a->line : a->label; }

static const sca_action *nth(const entry *e, size_t n, int row)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (!e[i].head && row-- == 0)
            return &e[i].a;
    return NULL;
}

/* Somebody chose this row. */
static void row_is(ctl *t, int row, const sca_action *a)
{
    t->act->row = row;
    t->act->row_since = -1.0;
    gw_copy(t->act->row_line, sizeof t->act->row_line, a != NULL ? named(a) : "");
    gw_copy(t->act->row_label, sizeof t->act->row_label, a != NULL ? a->label : "");
}

/* The aircraft does something else now, and other things can be said: the one that was chosen stays chosen, where it is now. When it cannot
 * be said any more another one is, and Enter gives that only after a moment. */
static void row_stays(ctl *t, const entry *e, size_t n)
{
    ctl_act *p = t->act;
    const sca_action *a = nth(e, n, p->row);
    int k;
    if (a != NULL && strcmp(named(a), p->row_line) == 0)
        return;
    for (k = 0; (a = nth(e, n, k)) != NULL; k++)
        if (strcmp(named(a), p->row_line) == 0) {
            p->row = k;
            return;
        }
    gw_copy(p->row_was, sizeof p->row_was, p->row_label);
    row_is(t, likeliest(t, e, n), nth(e, n, likeliest(t, e, n)));
    p->row_show = 1;
    p->row_since = t->f->now;
}

void ctl_menu_open(ctl *t, uint64_t ac, float x, float y)
{
    ctl_act *p = t->act;
    if (sbxc_aircraft(sbw_box(t->w), ac) == NULL)
        return;
    if (ac != t->sel)
        ctl_select(t, ac, 1);
    t->side = SIDE_AIRCRAFT;
    p->menu = 2;
    p->menu_ac = ac;
    p->at_mouse = x >= 0.0f;
    p->menu_x = x;
    p->menu_y = y;
    p->find[0] = '\0';
    p->row = 0;
    p->row_show = 1;
    p->menu_sx = p->menu_sy = 0;
}

static int key_taken(struct nk_context *ctx, enum nk_keys k)
{
    struct nk_key *q = &ctx->input.keyboard.keys[k];
    if (!nk_input_is_key_pressed(&ctx->input, k))
        return 0;
    q->clicked = 0;
    q->down = nk_false;
    return 1;
}

/* It with the numbers of the panel that go along. Returns those. */
static int with_numbers(ctl *t, const sca_action *a, sca_action *out)
{
    const v2_sbx_aircraft *ac = ctl_sel(t);
    sca_numbers num;
    sca_seen s;
    ctl_numbers(t, &num);
    *out = *a;
    if (a->takes == 0 || ac == NULL || sca_filled(&num) == 0)
        return 0;
    ctl_seen(t, ac, &s);
    return sca_with(&s, a, &num, out);
}

static void choose(ctl *t, const sca_action *a)
{
    sca_action with;
    int used = with_numbers(t, a, &with);
    t->act->menu = 0;
    if (ctl_off(t))
        return;
    ctl_do(t, t->sel, &with);
    ctl_numbers_said(t, used);
}

int ctl_menu_begin(ctl *t, struct nk_rect area)
{
    static entry e[ENTRIES];
    ctl_act *p = t->act;
    struct nk_context *ctx = t->f->ctx;
    struct nk_input *in = &ctx->input;
    size_t n, items, i, len;
    float tall = 0.0f, x, y, h;
    int k, by, typed = p->menu == 2;
    if (!p->menu)
        return 0;
    if (ctl_sel(t) == NULL || t->sel != p->menu_ac /* the keys have gone on to the next one */ || t->side != SIDE_AIRCRAFT || t->desk) {
        p->menu = 0;
        return 0;
    }
    if (t->f->live && !in->keyboard.keys[NK_KEY_CTRL].down) { /* all keys are the menu's */
        len = strlen(p->find);
        for (k = 0; k < in->keyboard.text_len && len + 1u < sizeof p->find; k++) {
            unsigned char c = (unsigned char)in->keyboard.text[k];
            if (c < 0x20u || c == 0x7fu || (c == ' ' && len == 0))
                continue;
            p->find[len++] = (char)c;
            p->find[len] = '\0';
            typed = 1;
        }
        in->keyboard.text_len = 0;
        if (key_taken(ctx, NK_KEY_BACKSPACE) && len > 0) {
            do
                p->find[--len] = '\0';
            while (len > 0 && ((unsigned char)p->find[len] & 0xc0u) == 0x80u);
            while (len > 0 && ((unsigned char)p->find[len - 1u] & 0xc0u) == 0x80u)
                p->find[--len] = '\0';
            typed = 1;
        }
    }
    n = entries(t, e, &items);
    if (typed) {
        k = likeliest(t, e, n);
        row_is(t, k, nth(e, n, k));
        p->row_show = 1;
    } else
        row_stays(t, e, n);
    if (t->f->live) {
        const sca_action *a;
        by = key_taken(ctx, NK_KEY_DOWN) ? 1 : key_taken(ctx, NK_KEY_UP) ? -1 : 0;
        if (by != 0 && items > 0) {
            k = (p->row + by + (int)items) % (int)items;
            row_is(t, k, nth(e, n, k));
            p->row_show = 1;
        }
        (void)key_taken(ctx, NK_KEY_TAB);
        if (key_taken(ctx, NK_KEY_ENTER) && (a = nth(e, n, p->row)) != NULL) {
            if (p->row_since < 0.0 || t->f->now - p->row_since >= PRESS_S + t->lag) {
                choose(t, a);
                return 0;
            }
            ctl_changed(t, p->row_was, a->label); /* Enter was for the one that was there before */
        }
    }
    for (i = 0; i < n; i++)
        tall += e[i].head ? GROUP_H : ITEM_H;
    p->menu_tall = tall + 8.0f;
    /* as large as it was when it opened: it does not jump about while something is typed */
    if (p->menu == 2) {
        h = FIND_H + p->menu_tall;
        h = h > MENU_H ? MENU_H : h;
        h = h > area.h - 12.0f ? area.h - 12.0f : h;
        x = p->at_mouse ? p->menu_x + 2.0f : p->menu_x - MENU_W - 6.0f;
        y = p->at_mouse ? p->menu_y + 2.0f : p->menu_y - h - 6.0f;
        x = x + MENU_W > area.x + area.w - 6.0f ? (p->at_mouse ? p->menu_x - MENU_W - 2.0f : area.x + area.w - MENU_W - 6.0f) : x;
        y = y + h > area.y + area.h - 6.0f ? area.y + area.h - h - 6.0f : y;
        p->menu_box = nk_rect(x < area.x + 6.0f ? area.x + 6.0f : x, y < area.y + 6.0f ? area.y + 6.0f : y, MENU_W, h);
        p->mouse_x = in->mouse.pos.x; /* only a mouse that moves chooses a row */
        p->mouse_y = in->mouse.pos.y;
        p->menu = 1;
    } else if (nk_input_is_mouse_pressed(in, NK_BUTTON_LEFT) || nk_input_is_mouse_pressed(in, NK_BUTTON_RIGHT)) {
        if (!gw_in_rect(p->menu_box, in->mouse.pos.x, in->mouse.pos.y))
            p->menu = 0; /* a press beside it only closes it */
    }
    sbc_block(t->c, p->menu_box);
    return 1;
}

void ctl_menu(ctl *t)
{
    static entry e[ENTRIES];
    ctl_act *p = t->act;
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const gui_fonts *f = t->f->f;
    struct nk_rect b = p->menu_box, body = nk_rect(b.x + 1.0f, b.y + FIND_H, b.w - 2.0f, b.h - FIND_H - 1.0f);
    struct nk_vec2 o, m = ctx->input.mouse.pos;
    size_t n, items, i;
    int k = 0, moved = m.x < p->mouse_x || m.x > p->mouse_x || m.y < p->mouse_y || m.y > p->mouse_y, off = ctl_off(t);
    float width, y, tw;
    char z[80], cmd[sizeof e->a.line];
    n = entries(t, e, &items);
    nk_fill_rect(cv, b, 7.0f, nk_rgba(16, 21, 29, 250));
    nk_stroke_rect(cv, b, 7.0f, 1.0f, GW_LINE);
    ctl_text(t, b.x + 12.0f, b.y + 9.0f, 90.0f, t->sel_cs, f->bold, GW_TEXT);
    tw = gw_text_w(f->bold, t->sel_cs) + 24.0f;
    if (p->find[0] != '\0') { /* with a cursor behind it */
        gw_copy(z, sizeof z, p->find);
        ctl_text(t, b.x + tw, b.y + 9.0f, b.w - tw - 14.0f, z, f->ui, GW_TEXT);
        nk_fill_rect(cv, nk_rect(b.x + tw + gw_text_w(f->ui, z) + 1.0f, b.y + 9.0f, 1.5f, 16.0f), 0.0f, GW_ACCENT);
    } else
        ctl_text(t, b.x + tw, b.y + 10.0f, b.w - tw - 14.0f, T(gui_sweatbox_aircraft_find), f->small, GW_FAINT);
    nk_stroke_line(cv, b.x + 1.0f, b.y + FIND_H - 0.5f, b.x + b.w - 1.0f, b.y + FIND_H - 0.5f, 1.0f, GW_LINE);
    if (items == 0) {
        ctl_text(t, b.x + 12.0f, body.y + 10.0f, b.w - 24.0f, T(gui_sweatbox_aircraft_find_none), f->small, GW_WARN);
        return;
    }
    if (p->row >= (int)items)
        p->row = (int)items - 1;
    if (p->row_show) { /* what the keys chose */
        float at = 4.0f;
        for (i = 0; i < n && (e[i].head || k++ != p->row); i++)
            at += e[i].head ? GROUP_H : ITEM_H;
        if (i > 0 && e[i - 1u].head)
            at -= GROUP_H; /* with the name of its group */
        if (at < (float)p->menu_sy)
            p->menu_sy = (nk_uint)at;
        if (at + GROUP_H + ITEM_H + 4.0f > (float)p->menu_sy + body.h)
            p->menu_sy = (nk_uint)(at + GROUP_H + ITEM_H + 4.0f - body.h);
        p->row_show = 0;
        k = 0;
    }
    if (!ctl_scroll_begin(t, "sbx-menu", body, &p->menu_sx, &p->menu_sy, p->menu_tall, nk_rgb(16, 21, 29), &o, &width))
        return;
    cv = nk_window_get_canvas(ctx);
    y = o.y + 4.0f;
    for (i = 0; i < n; i++) {
        struct nk_rect r = nk_rect(b.x + 5.0f, y, width - 9.0f, ITEM_H);
        struct nk_style_button st = ctx->style.button;
        const sca_action *a = &e[i].a;
        sca_action with;
        int here, used;
        float cw, room;
        if (e[i].head) {
            ctl_text(t, r.x + 7.0f, y + 7.0f, r.w, a->label, f->small, GW_FAINT);
            y += GROUP_H;
            continue;
        }
        if (moved && gw_in_rect(r, m.x, m.y) && gw_in_rect(body, m.x, m.y))
            row_is(t, k, a);
        here = p->row == k++;
        st.normal = st.hover = st.active = nk_style_item_color(here ? GW_ACCENT_DIM : nk_rgba(0, 0, 0, 0));
        st.border = 0.0f;
        st.rounding = 4.0f;
        gw_at(ctx, r);
        if (ctl_meant(t, r, a->label, named(a), nk_button_label_styled(ctx, &st, "")) && !off) {
            choose(t, a);
            break;
        }
        if (here && a->line[0] != '\0') /* what it is for: not what the numbers are for */
            ctl_tip(t, r, a->line);
        used = with_numbers(t, a, &with);
        a = &with; /* what a click says */
        gw_copy(cmd, sizeof cmd, a->line);
        cmd[strlen(cmd) - (size_t)(a->line[0] != '\0' && a->line[strlen(a->line) - 1u] == ' ')] = '\0';
        room = used ? r.w - gw_text_w(f->ui, a->label) - 38.0f : 130.0f; /* the numbers are in the words: those are not cut for the command */
        gw_fit(f->mono, cmd, room < 0.0f ? 0.0f : room > 130.0f ? 130.0f : room, z, sizeof z);
        cw = gw_text_w(f->mono, z);
        ctl_text_right(t, r.x + r.w - 8.0f, y + 5.0f, z, f->mono, here ? nk_rgb(150, 178, 214) : GW_FAINT);
        {
            char label[120];
            gm_str s;
            gm_str_init(&s, label, sizeof label);
            gm_str_puts(&s, a->label);
            gm_str_puts(&s, a->line[0] != '\0' && a->line[strlen(a->line) - 1u] == ' ' ? "\xe2\x80\xa6" : "");
            ctl_text(t, r.x + 7.0f, y + 3.0f, r.w - cw - 26.0f, label, f->ui, off ? GW_FAINT : strcmp(a->line, "del") == 0 ? GW_ERR : GW_TEXT);
        }
        y += ITEM_H;
    }
    ctl_scroll_end(t);
    if (moved) {
        p->mouse_x = m.x;
        p->mouse_y = m.y;
    }
}

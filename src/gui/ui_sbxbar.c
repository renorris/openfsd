/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab: the row at the top of the window, right of the tabs, and the small menus. See ui_sbxctl.h. */
#include "gui/ui_sbxctl.h"
#include "gui/ui_sbxnav.h"

#include <string.h>

#define ITEM_H 27.0f
#define HEAD_H 22.0f
#define BACK_S 30          /* what the button goes back; the menu beside it has the others */

static const struct nk_color C_NONE = {0, 0, 0, 0};

void ctl_card(struct nk_command_buffer *cv, struct nk_rect r)
{
    nk_fill_rect(cv, nk_rect(r.x + 1.0f, r.y + 3.0f, r.w, r.h), 6.0f, nk_rgba(0, 0, 0, 90));
    nk_fill_rect(cv, r, 6.0f, nk_rgb(26, 33, 43));
    nk_stroke_rect(cv, r, 6.0f, 1.0f, nk_rgb(58, 70, 86));
}

void ctl_arrow(struct nk_command_buffer *cv, float x, float y, int dir, struct nk_color c)
{
    if (dir == 2)
        nk_fill_triangle(cv, x - 2.5f, y - 4.0f, x - 2.5f, y + 4.0f, x + 2.5f, y, c);
    else {
        float d = dir == 1 ? -2.5f : 2.5f;
        nk_fill_triangle(cv, x - 4.0f, y - d, x + 4.0f, y - d, x, y + d, c);
    }
}

/* ---- the row at the top -------------------------------------------------------------------- */

static float wide_as(const ctl *t, const char *z) { return gw_text_w(t->f->f->ui, z) + 22.0f; }

/* A fact in the middle of the row, if there is room for all of it. */
static float fact(ctl *t, float x, float right, float mid, const char *z, const struct nk_user_font *f, struct nk_color c)
{
    float w = gw_text_w(f, z);
    if (z[0] == '\0' || x + w > right)
        return x;
    gw_text(nk_window_get_canvas(t->f->ctx), x, mid - f->height / 2.0f, z, f, c);
    return x + w + 14.0f;
}

/* From the left what is so, from the right what one can do. In a narrow window first the numbers go, then the session's name. */
void ctl_row(ctl *t, struct nk_rect r)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    const v2_sbx_session *s = t->s;
    const char *pause = T(gui_sweatbox_control_pause), *go_on = T(gui_sweatbox_control_go_on);
    float x = r.x + GW_EDGE, right = r.x + r.w, y = r.y + 6.0f, h = r.h - 12.0f, mid = r.y + r.h / 2.0f, w;
    char z[160], q[24], line[16];
    const char *wind;
    float wind_w;
    gm_str o;
    int off = ctl_off(t), lost = ctl_off_net(t);
    nk_stroke_line(cv, r.x + 0.5f, r.y + 11.0f, r.x + 0.5f, r.y + r.h - 11.0f, 1.0f, GW_LINE);
    w = NK_MAX(wide_as(t, pause), wide_as(t, go_on)); /* nothing moves when it is the other one */
    if (ctl_button(t, nk_rect(x, y, w, h), s->paused ? go_on : pause, s->paused ? "un" : "p",
                   (s->paused ? SCT_FIRST : SCT_PLAIN) | LOOK_STAYS | LOOK_QUIET | off))
        ctl_say(t, 0, s->paused ? "un" : "p");
    x += w + 12.0f;
    ctl_time(z, sizeof z, s->elapsed_s);
    gw_text(cv, x, mid - f->title->height / 2.0f, z, f->title, s->paused ? GW_WARN : GW_TEXT);
    x += gw_text_w(f->title, s->elapsed_s < 36000u ? "0:00:00" : "00:00:00") + 14.0f;

    w = wide_as(t, T(gui_sweatbox_control_session)) + CTL_DROP_W;
    right -= w;
    if (ctl_button(t, nk_rect(right, y, w, h), T(gui_sweatbox_control_session), "", (t->desk ? SCT_ON : SCT_PLAIN) | LOOK_STAYS | LOOK_DROP))
        ctl_drop_open(t, MENU_SESSION, nk_rect(right, y, w, h));
    w = wide_as(t, T(gui_sweatbox_control_add));
    if (lost && right - w - 8.0f < x - 10.0f) /* the network's state is written out, and nothing can be sent */
        return;
    right -= w + 8.0f;
    if (ctl_button(t, nk_rect(right, y, w, h), T(gui_sweatbox_control_add), "add",
                   (t->side == SIDE_ADD && !t->desk ? SCT_ON : SCT_PLAIN) | LOOK_STAYS | LOOK_QUIET | lost)) {
        t->side = t->side == SIDE_ADD && !t->desk ? SIDE_AIRCRAFT : SIDE_ADD;
        t->desk = DESK_SHUT;
        t->side_y = 0;
    }
    off = off ? off : s->rewind_s >= 10u ? 0 : LOOK_WHY(OFF_BACK);
    (void)text_snprintf(z, sizeof z, T(gui_sweatbox_control_back), BACK_S);
    w = wide_as(t, z);
    if (right - 32.0f - w < x - 10.0f) { /* a long language in a small window: only the menu, which has these seconds, too */
        w = wide_as(t, T(gui_sweatbox_menu_back)) + CTL_DROP_W;
        if (lost && right - w - 8.0f < x - 10.0f)
            return;
        right -= w + 8.0f;
        if (ctl_button(t, nk_rect(right, y, w, h), T(gui_sweatbox_menu_back), "", SCT_PLAIN | LOOK_STAYS | LOOK_DROP | ctl_off(t)))
            ctl_drop_open(t, MENU_BACK, nk_rect(right, y, w, h));
    } else {
        right -= 24.0f + 8.0f;
        if (ctl_button(t, nk_rect(right, y, 24.0f, h), "", "", SCT_PLAIN | LOOK_STAYS | ctl_off(t)))
            ctl_drop_open(t, MENU_BACK, nk_rect(right, y, 24.0f, h));
        ctl_arrow(cv, right + 12.0f, mid, 0, ctl_off(t) ? nk_rgb(74, 84, 98) : GW_DIM);
        gm_str_init(&o, line, sizeof line);
        gm_str_puts(&o, "back ");
        gm_str_zpad(&o, BACK_S, 1);
        right -= w - 1.0f; /* the two are one */
        if (ctl_button(t, nk_rect(right, y, w, h), z, line, LOOK_STAYS | LOOK_QUIET | off))
            ctl_say(t, 0, line);
    }
    right -= 14.0f;

    /* the session, then what comes, then what there was: as much as there is room for */
    w = x;
    wind = s->wind[0] != '\0' ? s->wind : T(gui_sweatbox_wind_calm);
    wind_w = s->icao[0] != '\0' && s->wind_base != 0 ? wide_as(t, wind) + CTL_DROP_W : 0.0f; /* it is a button: the session's name goes first */
    x = fact(t, x, right - gw_text_w(f->ui, s->icao) - 10.0f - wind_w, mid, s->name, f->bold, GW_TEXT);
    x = x > w ? x - 6.0f : x;
    if (strcmp(s->name, s->icao) != 0 || x <= w)
        x = fact(t, x, right, mid, s->icao[0] ? s->icao : T(gui_sweatbox_control_no_airport), f->ui, GW_DIM);
    if (wind_w > 0.0f && x - 4.0f + wind_w <= right) {
        x -= 4.0f;
        if (ctl_button(t, nk_rect(x, y, wind_w, h), wind, "", (t->menu == MENU_WIND ? SCT_ON : SCT_PLAIN) | LOOK_STAYS | LOOK_DROP)) {
            ctl_drop_open(t, MENU_WIND, nk_rect(x, y, wind_w, h));
            ctl_wind_open(t);
        }
        x += wind_w + 14.0f;
    } else if (s->icao[0] != '\0' && s->wind_base == 0)
        x = fact(t, x, right, mid, s->wind, f->mono, GW_DIM);
    if (s->waiting > 0) {
        ctl_time(q, sizeof q, s->next_s);
        (void)text_snprintf(z, sizeof z, TN(gui_sweatbox_control_to_come, s->waiting), (int)s->waiting, s->next_s < 600u ? q + 3 : q + 2);
        x = fact(t, x + 4.0f, right, mid, z, f->small, GW_DIM);
    }
    if (s->arrivals > 0 || s->departures > 0) {
        gm_str_init(&o, z, sizeof z);
        gm_str_fmt(&o, TN(gui_sweatbox_control_arrivals, s->arrivals), (int)s->arrivals);
        gm_str_puts(&o, "   ");
        gm_str_fmt(&o, TN(gui_sweatbox_control_departures, s->departures), (int)s->departures);
        (void)fact(t, x + 4.0f, right, mid, z, f->small, GW_DIM);
    }
}

/* ---- the menus ----------------------------------------------------------------------------- */

typedef struct {
    char label[80];
    char line[16];           /* what it sends, "" nothing */
    const char *key;         /* beside it: the key that does the same, NULL none */
    int head;                /* 1: a heading, 2: a line above it */
    int on;                  /* it is so now */
    int what;                /* for who made it */
} item;
#define ITEMS 16

static item *add(item *v, int *n, int head, const char *label, int what)
{
    item *q = &v[*n];
    memset(q, 0, sizeof *q);
    gw_copy(q->label, sizeof q->label, label);
    q->head = head;
    q->what = what;
    ++*n;
    return q;
}

static void times(item *v, int *n, const char *cmd, const int *s, int count)
{
    int i;
    for (i = 0; i < count; i++) {
        item *q = add(v, n, 0, "", 0);
        gm_str o;
        if (s[i] < 60)
            (void)text_snprintf(q->label, sizeof q->label, T(gui_sweatbox_menu_seconds), s[i]);
        else
            (void)text_snprintf(q->label, sizeof q->label, T(gui_sweatbox_menu_minutes), s[i] / 60);
        gm_str_init(&o, q->line, sizeof q->line);
        gm_str_puts(&o, cmd);
        gm_str_putc(&o, ' ');
        gm_str_zpad(&o, (uint64_t)s[i], 1);
    }
}

#define HELP (-1)
#define BRIEFING (-2)

static int items(const ctl *t, item *v)
{
    static const int BACK[] = {15, 30, 60, 300}, AHEAD[] = {30, 60, 300};
    static const struct {
        int by;
        text_ref name;
    } SORT[] = {{SCT_BY_SITUATION, TR(gui_sweatbox_menu_by_situation)}, {SCT_BY_CALLSIGN, TR(gui_sweatbox_menu_by_callsign)},
                {SCT_BY_ALT, TR(gui_sweatbox_menu_by_altitude)}, {SCT_BY_SPEED, TR(gui_sweatbox_menu_by_speed)},
                {SCT_BY_TYPE, TR(gui_sweatbox_menu_by_type)}};
    static const struct {
        int desk;
        text_ref name;
    } PAGE[] = {{DESK_SESSIONS, TR(gui_sweatbox_desk_nav_sessions)},   {DESK_AIRPORTS, TR(gui_sweatbox_desk_nav_airports)},
                {DESK_NAVDATA, TR(gui_sweatbox_desk_nav_navdata)},     {DESK_SCENARIOS, TR(gui_sweatbox_desk_nav_scenarios)},
                {DESK_SAVED, TR(gui_sweatbox_desk_nav_saved)},         {DESK_SETTINGS, TR(gui_sweatbox_desk_nav_settings)},
                {DESK_COMMANDS, TR(gui_sweatbox_desk_nav_commands)}};
    int n = 0;
    size_t i;
    switch (t->menu) {
    case MENU_BACK:
        (void)add(v, &n, 1, T(gui_sweatbox_menu_back), 0);
        times(v, &n, "back", BACK, 4);
        (void)add(v, &n, 1, T(gui_sweatbox_menu_forward), 0);
        times(v, &n, "skip", AHEAD, 3);
        break;
    case MENU_SORT:
        for (i = 0; i < sizeof SORT / sizeof SORT[0]; i++)
            add(v, &n, 0, text_get(text_lang_now, SORT[i].name), SORT[i].by)->on = t->list.by == SORT[i].by;
        break;
    case MENU_SESSION:
        for (i = 0; i < sizeof PAGE / sizeof PAGE[0]; i++)
            add(v, &n, 0, text_get(text_lang_now, PAGE[i].name), PAGE[i].desk)->on = t->desk == PAGE[i].desk;
        if (t->brief != NULL)
            add(v, &n, 2, T(gui_sweatbox_menu_briefing), BRIEFING)->on = t->brief_open && !t->desk;
        add(v, &n, t->brief != NULL ? 0 : 2, T(gui_sweatbox_menu_help), HELP)->key = "F1";
        break;
    default: break;
    }
    return n;
}

void ctl_drop_open(ctl *t, int menu, struct nk_rect under)
{
    t->menu = menu;
    t->menu_at = under;
    t->menu_on = -1;
}

/* Why it cannot be had now: 0, or LOOK_WHY. */
static int off_of(const ctl *t, const item *q)
{
    return q->line[0] == '\0' ? 0 : ctl_off(t) ? ctl_off(t) : q->line[0] == 'b' && t->s != NULL && t->s->rewind_s < 10u ? LOOK_WHY(OFF_BACK) : 0;
}

static void chosen(ctl *t, const item *q)
{
    int menu = t->menu;
    t->menu = MENU_SHUT;
    if (menu == MENU_BACK)
        ctl_say(t, 0, q->line);
    else if (menu == MENU_SORT) {
        char z[8];
        t->list.by = q->what;
        t->list.down = q->what == SCT_BY_ALT || q->what == SCT_BY_SPEED; /* the highest and the fastest first */
        t->list_y = 0;
        t->list_top = 0;
        ctl_num(z, sizeof z, q->what, 0);
        sbw_conf_set(t->w, "control.sort", z);
    } else if (q->what == HELP)
        sbw_help(t->w);
    else if (q->what == BRIEFING) {
        t->brief_open = t->desk ? 1 : !t->brief_open;
        t->desk = DESK_SHUT;
    } else {
        ctl_desk_go(t, q->what);
    }
}

int ctl_key_taken(struct nk_context *ctx, enum nk_keys k)
{
    struct nk_key *q = &ctx->input.keyboard.keys[k];
    if (!nk_input_is_key_pressed(&ctx->input, k))
        return 0;
    q->clicked = 0;
    q->down = nk_false;
    return 1;
}

void ctl_drop_keys(ctl *t)
{
    struct nk_context *ctx = t->f->ctx;
    item v[ITEMS];
    int n, by;
    if (!t->menu || !t->f->live)
        return;
    if (t->menu == MENU_WIND) {
        t->menu = ctl_wind_keys(t) ? t->menu : MENU_SHUT;
        return;
    }
    if (ctx->input.keyboard.text_len > 0) { /* it is written on, in the command field */
        t->menu = MENU_SHUT;
        return;
    }
    n = items(t, v);
    by = ctl_key_taken(ctx, NK_KEY_DOWN) ? 1 : ctl_key_taken(ctx, NK_KEY_UP) ? -1 : 0;
    if (by != 0) {
        int i, at = t->menu_on < 0 ? (by > 0 ? -1 : n) : t->menu_on;
        for (i = 0; i < n; i++) {
            at = (at + by + n) % n;
            if (v[at].head != 1)
                break;
        }
        t->menu_on = at;
    }
    if (ctl_key_taken(ctx, NK_KEY_ENTER) && t->menu_on >= 0 && t->menu_on < n && !off_of(t, &v[t->menu_on]))
        chosen(t, &v[t->menu_on]);
}

void ctl_drop_draw(ctl *t)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const struct nk_input *in = &ctx->input;
    const gui_fonts *f = t->f->f;
    const struct nk_rect *a = &t->f->area, *u = &t->menu_at;
    item v[ITEMS];
    int n = items(t, v), i, marks = 0;
    float w = 0.0f, h = 10.0f, y;
    struct nk_rect r;
    if (t->menu == MENU_WIND)
        ctl_wind_draw(t);
    if (n == 0)
        return;
    for (i = 0; i < n; i++) {
        float is = gw_text_w(v[i].head == 1 ? f->small : f->ui, v[i].label) + (v[i].key != NULL ? gw_text_w(f->small, v[i].key) + 30.0f : 0.0f);
        w = is > w ? is : w;
        h += v[i].head == 1 ? HEAD_H : v[i].head == 2 ? ITEM_H + 9.0f : ITEM_H;
        marks |= v[i].on;
    }
    w += marks ? 50.0f : 32.0f;
    w = w < 120.0f ? 120.0f : w;
    r = nk_rect(u->x + w > a->x + a->w - 6.0f ? u->x + u->w - w : u->x, u->y + u->h + 4.0f, w, h);
    ctl_card(cv, r);
    y = r.y + 5.0f;
    for (i = 0; i < n; i++) {
        struct nk_style_button b = ctx->style.button;
        struct nk_rect q;
        int off = off_of(t, &v[i]), over;
        float x = r.x + (marks ? 28.0f : 14.0f);
        if (v[i].head == 1) {
            gw_text(cv, r.x + 14.0f, y + 6.0f, v[i].label, f->small, GW_FAINT);
            y += HEAD_H;
            continue;
        }
        if (v[i].head == 2) {
            nk_stroke_line(cv, r.x + 10.0f, y + 4.5f, r.x + r.w - 10.0f, y + 4.5f, 1.0f, nk_rgb(46, 56, 69));
            y += 9.0f;
        }
        q = nk_rect(r.x + 5.0f, y, r.w - 10.0f, ITEM_H);
        over = gw_in_rect(q, in->mouse.pos.x, in->mouse.pos.y);
        if (over && (in->mouse.delta.x != 0.0f || in->mouse.delta.y != 0.0f))
            t->menu_on = -1; /* the mouse chooses again */
        b.normal = nk_style_item_color(t->menu_on == i ? GW_ACCENT_DIM : C_NONE);
        b.hover = b.active = nk_style_item_color(off ? C_NONE : t->menu_on >= 0 && t->menu_on != i ? C_NONE : GW_ACCENT_DIM);
        b.border = 0.0f;
        b.rounding = 4.0f;
        gw_at(ctx, q);
        if (nk_button_label_styled(ctx, &b, "") && !off) {
            chosen(t, &v[i]);
            return;
        }
        if (off)
            ctl_grey(t, q, off);
        if (v[i].on)
            gw_dot(cv, r.x + 17.0f, y + ITEM_H / 2.0f, 3.0f, GW_ACCENT);
        gw_text(cv, x, y + (ITEM_H - f->ui->height) / 2.0f, v[i].label, f->ui, off ? nk_rgb(74, 84, 98) : GW_TEXT);
        if (v[i].key != NULL)
            ctl_text_right(t, r.x + r.w - 14.0f, y + (ITEM_H - f->small->height) / 2.0f, v[i].key, f->small, GW_FAINT);
        y += ITEM_H;
    }
    if (nk_input_is_mouse_pressed(in, NK_BUTTON_LEFT) && !gw_in_rect(r, in->mouse.pos.x, in->mouse.pos.y))
        t->menu = MENU_SHUT;
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab: the row at the top of the window, and the small menus. See ui_sbxctl.h. */
#include "gui/ui_sbxctl.h"
#include "gui/ui_sbxnav.h"

#include <string.h>

#define ITEM_H 27.0f
#define HEAD_H 22.0f
#define BAR_GAP 8.0f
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

/* The parts of the row have the edges of what is under them: the list, the map, the panel. */
typedef struct {
    float list, map, panel;  /* where their insides begin, */
    float list_w, map_w, panel_w; /* and how wide those are */
    float y, h, mid;
} cut;

static cut cut_of(const ctl *t, struct nk_rect r)
{
    cut c;
    c.list = r.x + GW_EDGE;
    c.list_w = t->col_list - 2.0f * GW_EDGE;
    c.panel = r.x + r.w - t->col_side + GW_EDGE;
    c.panel_w = t->col_side - 2.0f * GW_EDGE;
    c.map = r.x + t->col_list + GW_EDGE;
    c.map_w = r.w - t->col_list - t->col_side - 2.0f * GW_EDGE;
    c.y = r.y + 6.0f;
    c.h = r.h - 12.0f;
    c.mid = r.y + r.h / 2.0f;
    return c;
}

/* The i-th third of the panel's part, on whole pixels: the two outer ones are as wide as each other. */
static struct nk_rect third(const cut *c, int i)
{
    const float each = (float)(int)((c->panel_w - 2.0f * BAR_GAP) / 3.0f + 0.5f);
    return i == 1 ? nk_rect(c->panel + each + BAR_GAP, c->y, c->panel_w - 2.0f * (each + BAR_GAP), c->h)
                  : nk_rect(i == 0 ? c->panel : c->panel + c->panel_w - each, c->y, each, c->h);
}

/* On a line of its own: who made the airport, and what its licence is. The licence of X-Plane's airports wants that said. */
static void made_by(const ctl *t, const char *code, char *z, size_t cap)
{
    uint32_t gen;
    const sbx_apt *a = code[0] != '\0' ? sbw_airport(t->w, code, &gen) : NULL;
    size_t n = strlen(z);
    if (a == NULL || (a->credits.source[0] == '\0' && a->credits.authors[0] == '\0') || n + 2u >= cap)
        return;
    z[n] = '\n';
    sbx_credits_text(&a->credits, text_lang_now, z + n + 1u, cap - n - 1u);
}

/* Which airport the map is at, and the way to another one. */
static void airport(ctl *t, struct nk_rect r)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    const char *code = t->ground.at, *name = code[0] != '\0' ? ctl_airport_name(t, code) : T(gui_sweatbox_place_choose);
    float x = r.x + CTL_IN + 2.0f, y = r.y + r.h / 2.0f, room, wide = gw_text_w(f->ui, name);
    char z[sizeof t->tip_next];
    t->airport_at = r;
    if (ctl_button(t, r, "", "", (t->menu == MENU_PLACES ? SCT_ON : code[0] != '\0' ? SCT_PLAIN : SCT_FIRST) | LOOK_STAYS)) {
        if (t->menu == MENU_PLACES)
            t->menu = MENU_SHUT;
        else
            ctl_places_open(t, r);
    }
    ctl_text(t, x, y - f->bold->height / 2.0f, r.x + r.w - 24.0f - x, code, f->bold, GW_TEXT);
    x += code[0] != '\0' ? gw_text_w(f->bold, code) + 9.0f : 0.0f;
    room = r.x + r.w - 24.0f - x;
    if (wide <= room || room >= 60.0f || code[0] == '\0') /* less of it says nothing */
        ctl_text(t, x, y - f->ui->height / 2.0f, room, name, f->ui, code[0] != '\0' ? GW_DIM : GW_TEXT);
    ctl_arrow(cv, r.x + r.w - 13.0f, y, 0, GW_DIM);
    if (gw_in_rect(r, t->f->ctx->input.mouse.pos.x, t->f->ctx->input.mouse.pos.y) && !t->menu) { /* the session has no other place here */
        if (wide > room && code[0] != '\0')
            (void)text_snprintf(z, sizeof z, T(gui_sweatbox_place_tip_name), name, t->s->name);
        else
            (void)text_snprintf(z, sizeof z, T(gui_sweatbox_place_tip), t->s->name);
        made_by(t, code, z, sizeof z);
        ctl_tip_words(t, r, z);
    }
}

/* Back, and the times beside it: two that are one. In a small window with a long language only the menu, which has these seconds, too. */
static void back(ctl *t, struct nk_rect r)
{
    const float arrow = 20.0f;
    float wide;
    char z[80], line[16];
    gm_str o;
    int off = ctl_off(t);
    (void)text_snprintf(z, sizeof z, T(gui_sweatbox_control_back), BACK_S);
    if (gw_text_w(t->f->f->small, z) + 8.0f > r.w - arrow) {
        if (ctl_button(t, r, T(gui_sweatbox_menu_back), "", SCT_PLAIN | LOOK_STAYS | LOOK_DROP | LOOK_QUIET | off))
            ctl_drop_open(t, MENU_BACK, r);
        return;
    }
    if (ctl_button(t, nk_rect(r.x + r.w - arrow, r.y, arrow, r.h), "", "", SCT_PLAIN | LOOK_STAYS | off))
        ctl_drop_open(t, MENU_BACK, r);
    ctl_arrow(nk_window_get_canvas(t->f->ctx), r.x + r.w - arrow / 2.0f, r.y + r.h / 2.0f, 0, off ? nk_rgb(74, 84, 98) : GW_DIM);
    gm_str_init(&o, line, sizeof line);
    gm_str_puts(&o, "back ");
    gm_str_zpad(&o, BACK_S, 1);
    off = off ? off : t->s->rewind_s >= 10u ? 0 : LOOK_WHY(OFF_BACK);
    r.w -= arrow - 1.0f;
    wide = gw_text_w(t->f->f->small, z);
    if (ctl_button(t, r, wide + 2.0f * CTL_IN <= r.w ? z : "", line, LOOK_STAYS | LOOK_QUIET | off))
        ctl_say(t, 0, line);
    if (wide + 2.0f * CTL_IN > r.w) /* in a small window from edge to edge */
        ctl_text(t, r.x + (r.w - wide) / 2.0f, r.y + (r.h - t->f->f->small->height) / 2.0f, wide + 2.0f, z, t->f->f->small, off ? nk_rgb(74, 84, 98) : GW_TEXT);
}

/* What the wind's button takes: as much as the longest one, so that nothing moves when it turns. */
static float wind_w(const ctl *t, int runway)
{
    static const char LONGEST[] = "360/88G88";
    char z[80];
    (void)text_snprintf(z, sizeof z, T(gui_sweatbox_wind_runway), "88R", LONGEST);
    return NK_MAX(wide_as(t, runway ? z : LONGEST), wide_as(t, T(gui_sweatbox_wind_calm))) + CTL_DROP_W;
}

/* Is there room for the active runway in front of the wind? The airport's code always stays, and most of its name. */
static float room_w(const ctl *t, const cut *c, int runway)
{
    char z[160];
    (void)text_snprintf(z, sizeof z, TN(gui_sweatbox_control_to_come, 10), 10, "0:00");
    return c->map_w - 2.0f * BAR_GAP - wind_w(t, runway) - 6.0f - gw_text_w(t->f->f->small, z) - 26.0f;
}

static int shows_runway(const ctl *t, const cut *c) { return room_w(t, c, 1) >= 150.0f; }

/* The same in a window all the time. In a small one the airport's name makes room for the wind and for what comes, its code never does. */
static float airport_w(const ctl *t, const cut *c)
{
    const float most = NK_MIN(300.0f, (float)(int)(c->map_w * 0.55f));
    if (t->s->icao[0] == '\0' || t->s->wind_base == 0)
        return most;
    return NK_MAX(76.0f, NK_MIN(most, (float)(int)room_w(t, c, shows_runway(t, c))));
}

/* The active runway and the wind, beside the airport where they are. Returns where the next thing begins. */
static float wind(ctl *t, float x, float right, const cut *c)
{
    const v2_sbx_session *s = t->s;
    const char *blows = ctl_wind_at(t, t->ground.at);
    const int runway = shows_runway(t, c);
    const float w = wind_w(t, runway);
    char rw[SBX_NAME_MAX + 1], z[80];
    if (s->icao[0] == '\0')
        return x;
    if (s->wind_base == 0) /* an older server */
        return fact(t, x + 6.0f, right, c->mid, s->wind, t->f->f->mono, GW_DIM) - 6.0f;
    if (x + w > right)
        return x;
    blows = blows[0] != '\0' ? blows : T(gui_sweatbox_wind_calm);
    ctl_active(t, t->ground.at, rw);
    if (runway && rw[0] != '\0') {
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_wind_runway), rw, blows);
        blows = z;
    }
    if (ctl_button(t, nk_rect(x, c->y, w, c->h), blows, "", (t->menu == MENU_WIND ? SCT_ON : SCT_PLAIN) | LOOK_STAYS | LOOK_DROP)) {
        ctl_drop_open(t, MENU_WIND, nk_rect(x, c->y, w, c->h));
        ctl_wind_open(t);
    }
    return x + w + BAR_GAP;
}

void ctl_row(ctl *t, struct nk_rect r)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    const v2_sbx_session *s = t->s;
    const cut c = cut_of(t, r);
    const float half = (c.list_w - BAR_GAP) / 2.0f;
    const char *pause = T(gui_sweatbox_control_pause), *go_on = T(gui_sweatbox_control_go_on);
    const sbxc_airport *at;
    float x, right, wide;
    char z[160], q[24];
    if (s == NULL || t->col_list <= 0.0f) {
        (void)sbw_net_state(t->f, third(&c, 2).x - 14.0f, r.w / 2.0f);
        return;
    }
    nk_stroke_line(cv, r.x + t->col_list - 0.5f, r.y, r.x + t->col_list - 0.5f, r.y + r.h, 1.0f, GW_LINE);
    nk_stroke_line(cv, c.panel - GW_EDGE + 0.5f, r.y, c.panel - GW_EDGE + 0.5f, r.y + r.h, 1.0f, GW_LINE);
    if (ctl_button(t, nk_rect(c.list, c.y, half, c.h), s->paused ? go_on : pause, s->paused ? "un" : "p",
                   (s->paused ? SCT_FIRST : SCT_PLAIN) | LOOK_STAYS | LOOK_QUIET | ctl_off(t)))
        ctl_say(t, 0, s->paused ? "un" : "p");
    ctl_time(z, sizeof z, s->elapsed_s);
    gw_text(cv, c.list + half + BAR_GAP + 6.0f, c.mid - f->title->height / 2.0f, z, f->title, s->paused ? GW_WARN : GW_TEXT);

    wide = airport_w(t, &c);
    airport(t, nk_rect(c.map, c.y, wide, c.h));
    right = sbw_net_state(t->f, c.map + c.map_w, c.map_w - wide - 12.0f) - 12.0f;
    x = wind(t, c.map + wide + BAR_GAP, right, &c);
    at = sbxc_airport_of(sbw_box(t->w), t->ground.at);
    if (at != NULL && !at->r.worked && !at->r.primary && ctl_airports_known(t)) {
        const float w = wide_as(t, T(gui_sweatbox_place_work_here));
        gm_str o;
        gm_str_init(&o, q, sizeof q);
        gm_str_puts(&o, "airport ");
        gm_str_puts(&o, at->r.icao);
        if (x + w < right) {
            if (ctl_button(t, nk_rect(x, c.y, w, c.h), T(gui_sweatbox_place_work_here), q, SCT_PLAIN | LOOK_QUIET | ctl_off(t)))
                ctl_say(t, 0, q);
            x += w + BAR_GAP;
        }
    }
    if (s->waiting > 0) {
        ctl_time(q, sizeof q, s->next_s);
        (void)text_snprintf(z, sizeof z, TN(gui_sweatbox_control_to_come, s->waiting), (int)s->waiting, s->next_s < 600u ? q + 3 : q + 2);
        (void)fact(t, x + 6.0f, right, c.mid, z, f->small, GW_DIM);
    }

    back(t, third(&c, 0));
    if (ctl_button(t, third(&c, 1), T(gui_sweatbox_control_add), "add",
                   (t->side == SIDE_ADD && !t->desk ? SCT_ON : SCT_PLAIN) | LOOK_STAYS | LOOK_QUIET | ctl_off_net(t))) {
        t->side = t->side == SIDE_ADD && !t->desk ? SIDE_AIRCRAFT : SIDE_ADD;
        t->desk = DESK_SHUT;
        t->side_y = 0;
    }
}

/* Is something in an editor not saved, or left there by a crash: sbw_marked. */
static int marked(const ctl *t) { return NK_MAX(sbw_marked(t->w, SBW_SCENARIO), sbw_marked(t->w, SBW_AIRPORT)); }

static void dot(struct nk_command_buffer *cv, float x, float y, int is)
{
    if (is)
        gw_dot(cv, x, y, 3.0f, is == 2 ? GW_ERR : GW_WARN);
}

void ctl_row_session(ctl *t, struct nk_rect r)
{
    const cut c = cut_of(t, r);
    const struct nk_rect b = third(&c, 2);
    if (ctl_button(t, b, T(gui_sweatbox_control_session), "", (t->desk && t->s != NULL ? SCT_ON : SCT_PLAIN) | LOOK_STAYS | LOOK_DROP | LOOK_QUIET))
        ctl_drop_open(t, MENU_SESSION, b);
    dot(nk_window_get_canvas(t->f->ctx), b.x + 7.0f, b.y + 7.0f, marked(t));
}

/* ---- the menus ----------------------------------------------------------------------------- */

typedef struct {
    char label[80];
    char line[16];           /* what it sends, "" nothing */
    const char *key;         /* beside it: the key that does the same, "Ctrl+2", NULL none */
    int head;                /* 1: a heading, 2: a line above it */
    int mark;                /* sbw_marked */
    int off;                 /* it needs the server, and that is not there: LOOK_WHY */
    int on;                  /* it is so now */
    int what;                /* for who made it */
} item;
#define ITEMS 20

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

enum { HELP = -1, BRIEFING = -2, SAVE = -3, SCENARIO = -4, AIRPORT = -5 }; /* what is no page */

static int items(const ctl *t, item *v)
{
    static const int BACK[] = {15, 30, 60, 300}, AHEAD[] = {30, 60, 300};
    static const struct {
        int by;
        text_ref name;
    } SORT[] = {{SCT_BY_SITUATION, TR(gui_sweatbox_menu_by_situation)}, {SCT_BY_CALLSIGN, TR(gui_sweatbox_menu_by_callsign)},
                {SCT_BY_ALT, TR(gui_sweatbox_menu_by_altitude)}, {SCT_BY_SPEED, TR(gui_sweatbox_menu_by_speed)},
                {SCT_BY_TYPE, TR(gui_sweatbox_menu_by_type)},       {SCT_BY_AIRPORT, TR(gui_sweatbox_menu_by_airport)}};
    static const struct {
        int desk;
        text_ref name;
    } PAGE[] = {{DESK_SESSIONS, TR(gui_sweatbox_desk_nav_sessions)}, {DESK_SCENARIOS, TR(gui_sweatbox_desk_nav_scenarios)},
                {DESK_SAVED, TR(gui_sweatbox_desk_nav_saved)},       {SAVE, TR(gui_sweatbox_menu_save)},
                {DESK_NAVDATA, TR(gui_sweatbox_desk_nav_navdata)},   {DESK_SETTINGS, TR(gui_sweatbox_desk_nav_settings)}};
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
            if (SORT[i].by != SCT_BY_AIRPORT || spl_several(t->v))
                add(v, &n, 0, text_get(text_lang_now, SORT[i].name), SORT[i].by)->on = t->list.by == SORT[i].by;
        break;
    case MENU_SESSION:
        if (t->s != NULL)
            (void)add(v, &n, 1, t->s->name, 0);
        for (i = 0; i < sizeof PAGE / sizeof PAGE[0]; i++)
            if (PAGE[i].desk != SAVE || t->s != NULL) {
                item *q = add(v, &n, 0, text_get(text_lang_now, PAGE[i].name), PAGE[i].desk);
                q->on = t->desk == PAGE[i].desk && t->s != NULL;
                q->off = PAGE[i].desk == SAVE ? ctl_off(t) : ctl_off_net(t);
                q->key = PAGE[i].desk == DESK_SESSIONS && t->s != NULL ? "Ctrl+D" : NULL;
            }
        if (t->brief != NULL && t->s != NULL)
            add(v, &n, 0, T(gui_sweatbox_menu_briefing), BRIEFING)->on = t->brief_open && !t->desk;
        for (i = 0; i < 2u; i++) {
            item *q = add(v, &n, i == 0 ? 2 : 0, i == 0 ? T(gui_sweatbox_tab_scenario) : T(gui_sweatbox_tab_airport), i == 0 ? SCENARIO : AIRPORT);
            q->key = i == 0 ? "Ctrl+2" : "Ctrl+3";
            q->mark = sbw_marked(t->w, i == 0 ? SBW_SCENARIO : SBW_AIRPORT);
        }
        add(v, &n, 2, T(gui_sweatbox_desk_nav_commands), DESK_COMMANDS)->on = t->desk == DESK_COMMANDS;
        add(v, &n, 0, T(gui_sweatbox_menu_help), HELP)->key = "F1";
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
    return q->line[0] == '\0' ? q->off : ctl_off(t) ? ctl_off(t) : q->line[0] == 'b' && t->s != NULL && t->s->rewind_s < 10u ? LOOK_WHY(OFF_BACK) : 0;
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
    else if (q->what == SCENARIO || q->what == AIRPORT)
        sbw_editor(t->w, q->what == SCENARIO ? SBW_SCENARIO : SBW_AIRPORT);
    else if (q->what == SAVE) {
        ctl_desk_go(t, DESK_SAVED);
        sbw_focus(t->w, EDIT_SAVE_NAME, 1);
    } else if (q->what == BRIEFING) {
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
    if (!t->menu || t->menu == MENU_PLACES || !t->f->live) /* that one has a field, and its own keys */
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
    char key[16];
    if (t->menu == MENU_PLACES) {
        ctl_places_draw(t);
        return;
    }
    if (t->menu == MENU_WIND) {
        ctl_wind_draw(t);
        return;
    }
    if (n == 0)
        return;
    for (i = 0; i < n; i++) {
        float is = gw_text_w(v[i].head == 1 ? f->small : f->ui, v[i].label);
        if (v[i].key != NULL) {
            sbw_key(v[i].key, key, sizeof key);
            is += gw_text_w(f->small, key) + 30.0f;
        }
        w = is > w ? is : w;
        h += v[i].head == 1 ? HEAD_H : v[i].head == 2 ? ITEM_H + 9.0f : ITEM_H;
        marks |= v[i].on || v[i].mark;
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
        dot(cv, r.x + 17.0f, y + ITEM_H / 2.0f, v[i].mark);
        if (v[i].key != NULL) {
            sbw_key(v[i].key, key, sizeof key);
            ctl_text_right(t, r.x + r.w - 14.0f, y + (ITEM_H - f->small->height) / 2.0f, key, f->small, GW_FAINT);
        }
        y += ITEM_H;
    }
    if (nk_input_is_mouse_pressed(in, NK_BUTTON_LEFT) && !gw_in_rect(r, in->mouse.pos.x, in->mouse.pos.y))
        t->menu = MENU_SHUT;
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab of the sweatbox window: see ui_sbxctl.h. This file has the
 * tab itself, what was sent and answered, the command field and what hangs over it. */
#include "gui/ui_sbxctl.h"
#include "gui/edkit.h"
#include "gui/ui_sbxact.h"
#include "gui/ui_sbxnav.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CMD_H 40.0f
#define NARROW_W 1100.0f   /* a window less wide has a narrower list and panel */
#define LIST_MIN 220.0f
#define LIST_MAX 420.0f
#define LOG_MIN 130.0f     /* the messages when they are open: less is the strip of three lines */
#define MAP_MIN_W 300.0f
#define MAP_MIN_H 150.0f
#define IN_VIEW 60.0f      /* an aircraft that is brought into view on the map is so far from its edge */
#define CHIP_W 92.0f       /* whom the command is for, at the left of its field, */
#define SEND_W CHIP_W      /* and what sends it, at the right */
#define TOLD_H 24.0f       /* a line over the command field */
#define GONE_S 1.0          /* so long an aircraft may be missing before it counts as gone */
#define OFFER_H 22.0f
#define OFFERS_SHOWN 9

static const struct nk_color C_NONE = {0, 0, 0, 0};

/* ---- small things ------------------------------------------------------------------------ */

void ctl_text(ctl *t, float x, float y, float w, const char *z, const struct nk_user_font *f, struct nk_color c)
{
    char o[400];
    if (w < 8.0f)
        return;
    gw_fit(f, z, w, o, sizeof o);
    gw_text(nk_window_get_canvas(t->f->ctx), x, y, o, f, c);
}

void ctl_text_right(ctl *t, float right, float y, const char *z, const struct nk_user_font *f, struct nk_color c)
{
    gw_text(nk_window_get_canvas(t->f->ctx), right - gw_text_w(f, z), y, z, f, c);
}

void ctl_num(char *out, size_t cap, long long v, int width)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    if (v < 0) {
        gm_str_putc(&s, '-');
        v = -v;
    }
    gm_str_zpad(&s, (uint64_t)v, width);
}

void ctl_time(char *out, size_t cap, unsigned long sec)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_zpad(&s, sec / 3600u, 1);
    gm_str_putc(&s, ':');
    gm_str_zpad(&s, sec / 60u % 60u, 2);
    gm_str_putc(&s, ':');
    gm_str_zpad(&s, sec % 60u, 2);
}

static const text_ref why_off[OFF_REASONS] = {
    NULL,
    TR(gui_sweatbox_off_net),
    TR(gui_sweatbox_off_join),
    TR(gui_sweatbox_off_watch),
    TR(gui_sweatbox_off_heading),
    TR(gui_sweatbox_off_line),
    TR(gui_sweatbox_off_back),
    TR(gui_sweatbox_off_name),
    TR(gui_sweatbox_off_bad_name),
    TR(gui_sweatbox_off_owner),
    TR(gui_sweatbox_off_value),
    TR(gui_sweatbox_off_airport),
    TR(gui_sweatbox_off_runway),
    TR(gui_sweatbox_off_stand),
    TR(gui_sweatbox_off_altitude),
    TR(gui_sweatbox_off_empty),
    TR(gui_sweatbox_off_busy), TR(gui_sweatbox_off_sending),
    TR(gui_sweatbox_off_old_server),
    TR(gui_sweatbox_off_other_airport),
    TR(gui_sweatbox_off_plan_route),
    TR(gui_sweatbox_off_plan_level),
    TR(gui_sweatbox_off_plan_type),
    TR(gui_sweatbox_off_plan_long),
    TR(gui_sweatbox_off_plan_same),
    TR(gui_sweatbox_off_add_wrong),
    TR(gui_sweatbox_place_none),
    TR(gui_sweatbox_off_wind),
    TR(gui_sweatbox_off_clearance), TR(gui_sweatbox_off_cleared),
    TR(gui_sweatbox_off_loading),
    TR(gui_sweatbox_off_destination), TR(gui_sweatbox_off_approaches),
};

int ctl_off_net(const ctl *t) { return sbw_can_send(t->w) ? 0 : LOOK_WHY(OFF_NET); }

int ctl_off(const ctl *t)
{
    return !sbw_can_send(t->w) ? LOOK_WHY(OFF_NET) : t->s == NULL ? LOOK_WHY(OFF_JOIN) : !t->s->mine ? LOOK_WHY(OFF_WATCH) : 0;
}

void ctl_grey(ctl *t, struct nk_rect r, int look)
{
    const struct nk_input *in = &t->f->ctx->input;
    struct nk_rect c = nk_window_get_canvas(t->f->ctx)->clip;
    int why = look >> 8 & 255;
    if (why <= OFF_NOTHING || why >= OFF_REASONS) {
        t->unsaid++;
        return;
    }
    /* nk_widget: whatever lies over it, or has the mouse, takes it from here, too */
    if (!nk_input_is_mouse_hovering_rect(in, r) || !gw_in_rect(c, in->mouse.pos.x, in->mouse.pos.y))
        return;
    t->why_next = why;
    t->why_at_next = r;
    if (nk_input_is_mouse_pressed(in, NK_BUTTON_LEFT) && nk_input_has_mouse_click_in_rect(in, NK_BUTTON_LEFT, r)) {
        sbw_say(t->w, SBW_NOTE, text_get(text_lang_now, why_off[why]));
        if (why == OFF_LOADING)
            t->wait.said = sbw_say_no(t->w);
    }
}

const char *ctl_reason(int look)
{
    int why = look >> 8 & 255;
    return why <= OFF_NOTHING || why >= OFF_REASONS ? "" : text_get(text_lang_now, why_off[why]);
}

/* ---- what a press was for ----
 * News come while somebody reads, and the button under their mouse becomes another one: "Hold position" was there, and now it is "Cleared
 * for take-off". The finger is on its way, and they have not seen that yet. So a press counts for what was on the screen at that place
 * PRESS_S ago: when that was another command, or none, nothing is sent. What the person did themselves is no such change: they selected
 * another aircraft, opened or typed something, and look at what comes of it. The words of a button may change, and it may move, as long as
 * the same command is under the mouse. */

static uint32_t word_is(uint32_t h, const char *z)
{
    for (; *z != '\0'; z++)
        h = (h ^ (unsigned char)*z) * 16777619u;
    return h * 16777619u;
}

/* What a button is: its command, else its words, else its place; and for whom. */
static uint32_t button_is(const ctl *t, struct nk_rect r, const char *label, const char *cmd, int look)
{
    const char *z = cmd[0] != '\0' ? cmd : label;
    uint64_t whom = t->whom != 0 ? t->whom : t->sel;
    uint32_t h = word_is(2166136261u, z);
    if (z[0] == '\0' || (look & LOOK_STAYS))
        return 1u + (uint32_t)(r.x * 4.0f) * 65536u + (uint32_t)(r.y * 4.0f);
    for (; whom != 0; whom >>= 8)
        h = (h ^ (uint32_t)(whom & 255u)) * 16777619u;
    return h != 0 ? h : 1u;
}

static int same_places(const ctl_shown *a, const ctl_shown *b)
{
    int i;
    for (i = 0; i < a->n && a->n == b->n; i++) {
        const struct nk_rect *p = &a->at[i].r, *q = &b->at[i].r;
        if (a->at[i].is != b->at[i].is || fabsf(p->x - q->x) + fabsf(p->y - q->y) + fabsf(p->w - q->w) + fabsf(p->h - q->h) > 0.5f)
            return 0;
    }
    return a->n == b->n;
}

/* Once for each frame, before the buttons. */
static void buttons_begin(ctl *t)
{
    ctl_shown *q = t->shown;
    const struct nk_vec2 m = t->f->ctx->input.mouse.pos;
    const uint32_t open = (uint32_t)t->act->cell * 16u + (t->act->form != 0) * 2u + (t->act->menu != 0) + (uint32_t)t->menu * 977u +
                          word_is(word_is(word_is(word_is(1u, t->hdg), t->alt), t->spd), t->places.find);
    const int other = t->sel != t->shown_sel || (open != t->shown_open && t->hit_at < t->drawn_at), /* not what a command has shut */
        same = same_places(&q[0], &q[1]);
    const double gap = t->f->now - t->drawn_at;
    if (fabsf(m.x - t->hit_x) + fabsf(m.y - t->hit_y) > 4.0f)
        t->hit_x = -100.0f; /* another press there is no double click */
    q[0].own |= other || t->other;
    if (!same)
        memmove(&q[1], &q[0], (SHOWN - 1) * sizeof *q);
    q[0].n = 0;
    q[0].from = t->f->now;
    q[0].own = t->v->gen == t->shown_gen || t->away;
    t->shown_gen = t->v->gen;
    t->shown_sel = t->sel;
    t->shown_open = open;
    t->other = other && same; /* it shows in the next frame only */
    t->away = 0;
    t->lag = gap < t->lag ? gap : NK_MIN(gap, NK_MIN(t->lag + 0.02, 0.2)); /* few frames because nothing happens are not a slow machine */
    t->drawn_at = t->f->now;
}

/* It can be pressed in this frame, as far as it is in view. */
static const ctl_place *place(ctl *t, struct nk_rect r, const char *label, const char *cmd, int look)
{
    const struct nk_rect c = nk_window_get_canvas(t->f->ctx)->clip;
    const v2_sbx_aircraft *a = t->whom != 0 ? sbxc_aircraft(sbw_box(t->w), t->whom) : NULL;
    ctl_shown *q = &t->shown[0];
    ctl_place *p = &q->at[q->n];
    float x = NK_MAX(r.x, c.x), y = NK_MAX(r.y, c.y);
    gm_str s;
    p->r = nk_rect(x, y, NK_MIN(r.x + r.w, c.x + c.w) - x, NK_MIN(r.y + r.h, c.y + c.h) - y);
    p->is = button_is(t, r, label, cmd, look);
    gm_str_init(&s, p->label, sizeof p->label);
    if (a != NULL) { /* two rows can have the same words */
        gm_str_puts(&s, a->callsign);
        gm_str_puts(&s, ": ");
    }
    gm_str_puts(&s, label);
    if (p->r.w > 0.0f && p->r.h > 0.0f && q->n + 1 < (int)(sizeof q->at / sizeof q->at[0]))
        q->n++;
    return p;
}

void ctl_changed(ctl *t, const char *before, const char *now)
{
    char z[300];
    if (before[0] != '\0')
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_aircraft_changed), before, now);
    else
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_aircraft_came), now);
    sbw_say(t->w, SBW_WARN, z);
}

/* What was on that screen under the mouse, NULL nothing. */
static const ctl_place *under(const ctl *t, const ctl_shown *q)
{
    int i;
    for (i = q->n; i-- > 0;) /* the last one is on top */
        if (gw_in_rect(q->at[i].r, t->f->ctx->input.mouse.pos.x, t->f->ctx->input.mouse.pos.y))
            return &q->at[i];
    return NULL;
}

/* A press at the place of the last one, with the mouse at rest: the second one of a double click does nothing. It may open the same again. */
static int twice(const ctl *t, const ctl_place *p, const char *cmd)
{
    const double ago = t->f->now - t->hit_at;
    size_t n = strlen(cmd);
    if (t->hit_x < 0.0f || ago >= DOUBLE_S)
        return 0;
    return p->is != t->hit || (n > 0 && cmd[n - 1u] != ' ' && ago < PRESS_S + t->lag);
}

/* Somebody pressed p. 1: and that is what they had read there. */
static int meant(ctl *t, const ctl_place *p, const char *cmd, int look)
{
    const double long_ago = t->f->now - t->lag - PRESS_S;
    const ctl_shown *q = &t->shown[1];
    const ctl_place *was = under(t, q), *older;
    int ok;
    if (look & LOOK_STAYS)
        return 1;
    if (twice(t, p, cmd))
        return 0;
    for (; q < &t->shown[SHOWN - 1] && q->from > long_ago; q++, was = older) {
        older = under(t, q + 1);
        if (q->own && (was != NULL ? was->is : 0u) != (older != NULL ? older->is : 0u))
            break; /* they have changed it themselves */
    }
    ok = (was != NULL && was->is == p->is) || p->label[0] == '\0';
    if (!ok)
        ctl_changed(t, was != NULL ? was->label : "", p->label);
    t->hit_at = t->f->now;
    t->hit_x = t->f->ctx->input.mouse.pos.x;
    t->hit_y = t->f->ctx->input.mouse.pos.y;
    t->hit = ok ? p->is : 0u;
    return ok;
}

void ctl_tip(ctl *t, struct nk_rect r, const char *cmd)
{
    gw_copy(t->tip_next, sizeof t->tip_next, cmd);
    t->tip_at_next = r;
    t->tip_whole = 0;
}

void ctl_tip_words(ctl *t, struct nk_rect r, const char *z)
{
    ctl_tip(t, r, z);
    t->tip_whole = 1;
}

int ctl_meant(ctl *t, struct nk_rect r, const char *label, const char *cmd, int hit)
{
    const ctl_place *p = place(t, r, label, cmd, 0);
    return hit && meant(t, p, cmd, 0);
}

int ctl_button(ctl *t, struct nk_rect r, const char *label, const char *cmd, int look)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const struct nk_user_font *ui = look & LOOK_SMALL ? t->f->f->small : t->f->f->ui, *mono = t->f->f->mono;
    const char *shown = look & LOOK_QUIET ? "" : cmd;
    struct nk_style_button b = ctx->style.button;
    int kind = look & 7, hit = 0;
    const ctl_place *at;
    struct nk_color text = GW_TEXT, dim = GW_FAINT, fill = C_NONE, over = GW_HOVER, edge = GW_LINE;
    float lw, cw, room, tail = look & LOOK_DROP ? CTL_DROP_W : 0.0f, left;
    char z[160], q[80];
    gm_str s;
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, label);
    if (kind == SCT_ASK || (look & LOOK_ASK) || (cmd[0] != '\0' && cmd[strlen(cmd) - 1u] == ' '))
        gm_str_puts(&s, "\xe2\x80\xa6");
    if (kind == SCT_FIRST) {
        fill = GW_ACCENT_DIM;
        over = nk_rgb(40, 76, 126);
        edge = GW_ACCENT;
        dim = nk_rgb(150, 178, 214);
    } else if (kind == SCT_ON) {
        fill = nk_rgb(28, 48, 44);
        edge = nk_rgb(60, 120, 92);
        text = nk_rgb(150, 224, 178);
        dim = nk_rgb(96, 150, 120);
    }
    if (look & LOOK_DANGER) {
        text = GW_ERR;
        over = nk_rgb(66, 32, 36);
    }
    room = r.w - 2.0f * CTL_IN - tail;
    if ((look & LOOK_QUIET) && gw_text_w(ui, z) > room)
        ui = t->f->f->small;
    lw = gw_text_w(ui, z);
    cw = gw_text_w(mono, shown);
    gw_at(ctx, r);
    if (r.w < 46.0f) { /* a letter: in the middle */
        cw = 0.0f;
        room = r.w - 4.0f;
    }
    left = r.w < 46.0f || (shown[0] == '\0' && lw < room) ? r.x + (r.w - lw - tail) / 2.0f : r.x + CTL_IN; /* in the middle */
    if (look & LOOK_WAIT) {
        struct nk_rect x;
        (void)nk_widget(&x, ctx);
        nk_fill_rect(cv, r, 5.0f, GW_ACCENT_DIM);
        nk_stroke_rect(cv, r, 5.0f, 1.0f, GW_ACCENT);
        ctl_spinner(t, r.x + r.w / 2.0f, r.y + r.h / 2.0f, 6.5f, GW_TEXT);
        t->whom = 0;
        return 0;
    }
    if (look & LOOK_OFF) {
        struct nk_rect x;
        (void)nk_widget(&x, ctx);
        nk_stroke_rect(cv, r, 5.0f, 1.0f, nk_rgb(32, 39, 49));
        ctl_text(t, left, r.y + (r.h - ui->height) / 2.0f, room, z, ui, nk_rgb(74, 84, 98));
        if (tail > 0.0f)
            ctl_arrow(cv, left + fminf(lw, room) + tail - 4.0f, r.y + r.h / 2.0f, 0, nk_rgb(74, 84, 98));
        ctl_grey(t, r, look);
        t->whom = 0;
        return 0;
    }
    if (nk_widget_is_hovered(ctx) && cmd[0] != '\0')
        ctl_tip(t, r, cmd);
    b.normal = nk_style_item_color(fill);
    b.hover = b.active = nk_style_item_color(over);
    b.border_color = edge;
    b.border = 1.0f;
    b.rounding = 5.0f;
    at = place(t, r, label, cmd, look);
    t->whom = 0;
    hit = nk_button_label_styled(ctx, &b, "") && meant(t, at, cmd, look);
    if (r.h >= 36.0f && shown[0] != '\0') { /* two lines: there is room for all of the command */
        ctl_text(t, r.x + CTL_IN, r.y + 4.0f, room, z, ui, text);
        ctl_text(t, r.x + CTL_IN, r.y + 21.0f, room, shown, mono, dim);
        return hit;
    }
    ctl_text(t, left, r.y + (r.h - ui->height) / 2.0f, room, z, ui, text);
    if (tail > 0.0f)
        ctl_arrow(cv, left + fminf(lw, room) + tail - 4.0f, r.y + r.h / 2.0f, 0, GW_DIM);
    room -= lw + 10.0f;
    if (cw > 0.0f && (room >= cw || room >= 80.0f)) { /* cut only when much of it is there */
        gw_fit(mono, shown, room, q, sizeof q);
        ctl_text_right(t, r.x + r.w - CTL_IN, r.y + (r.h - mono->height) / 2.0f, q, mono, dim);
    }
    return hit;
}

/* ---- what was sent and what came back ----------------------------------------------------- */

const v2_sbx_aircraft *ctl_sel(const ctl *t) { return t->sel != 0 ? sbxc_aircraft(sbw_box(t->w), t->sel) : NULL; }

const ctl_error *ctl_error_of(const ctl *t, uint64_t ac)
{
    int i;
    for (i = 0; i < t->nerr && ac != 0; i++)
        if (t->err[i].ac == ac)
            return &t->err[i];
    return NULL;
}

void ctl_forgive(ctl *t, uint64_t ac)
{
    int i;
    if (t->toast_on && t->toast.ac == ac)
        t->toast_on = 0;
    for (i = 0; i < t->nerr; i++)
        if (t->err[i].ac == ac) {
            memmove(&t->err[i], &t->err[i + 1], (size_t)(t->nerr - i - 1) * sizeof t->err[0]);
            t->nerr--;
            return;
        }
}

/* ---- lines that were begun, and the last ones ---- */

static void remember(ctl *t, const char *line)
{
    char *z;
    size_t n = strlen(line) + 1u;
    if (t->nhist > 0 && strcmp(t->hist[t->nhist - 1], line) == 0) {
        t->hist_at = t->nhist;
        return;
    }
    if ((z = malloc(n)) == NULL)
        return;
    memcpy(z, line, n);
    if (t->nhist == (int)(sizeof t->hist / sizeof t->hist[0])) {
        free(t->hist[0]);
        memmove(&t->hist[0], &t->hist[1], (size_t)--t->nhist * sizeof t->hist[0]);
    }
    t->hist[t->nhist++] = z;
    t->hist_at = t->nhist;
}

/* What was begun for this aircraft goes into its place, or "" out of it. The oldest go when there are too many. */
static void keep(ctl *t, uint64_t ac, const char *line)
{
    int i;
    size_t n = strlen(line) + 1u;
    for (i = 0; i < t->nkept && t->kept[i].ac != ac; i++) {}
    if (i < t->nkept || (line[0] != '\0' && i == DRAFTS_MAX)) {
        i = i < t->nkept ? i : 0;
        free(t->kept[i].line);
        memmove(&t->kept[i], &t->kept[i + 1], (size_t)(t->nkept - i - 1) * sizeof t->kept[0]);
        t->nkept--;
    }
    if (line[0] == '\0' || (t->kept[t->nkept].line = malloc(n)) == NULL)
        return;
    memcpy(t->kept[t->nkept].line, line, n);
    t->kept[t->nkept++].ac = ac;
}

static const char *begun(const ctl *t, uint64_t ac)
{
    int i;
    for (i = 0; i < t->nkept; i++)
        if (t->kept[i].ac == ac)
            return t->kept[i].line;
    return "";
}

static void drop_kept(ctl *t)
{
    while (t->nkept > 0)
        free(t->kept[--t->nkept].line);
}

/* A line that was refused comes back to be corrected: into the field when that is empty and the aircraft still the one
 * selected, all of it selected, so that something else can be typed at once. Otherwise it waits for its aircraft. */
static void give_back(ctl *t, uint64_t ac, uint64_t whose, const char *line)
{
    int front = sbw_tab_shown(t->w) == SBW_CONTROL;
    if (line[0] == '\0')
        return;
    if (whose != t->sel) {
        if (whose != 0 && begun(t, whose)[0] == '\0')
            keep(t, whose, line);
        return;
    }
    if (t->line[0] == '\0')
        gw_copy(t->line, sizeof t->line, line);
    else if (t->bad[0] != '\0' && strcmp(t->line, t->bad) == 0 && strlen(t->line) + strlen(line) + 3u < sizeof t->line) {
        gm_str s; /* two of one line were refused */
        gm_str_init(&s, t->line, sizeof t->line);
        gm_str_puts(&s, t->bad);
        gm_str_puts(&s, "; ");
        gm_str_puts(&s, line);
    } else
        return;
    gw_copy(t->bad, sizeof t->bad, t->line);
    t->bad_ac = ac;
    t->hist_at = t->nhist;
    t->offer_shut = t->put = 1;
    if (front && (sbw_focused(t->w) == EDIT_CMD || sbw_focused(t->w) == 0)) /* it is not taken from another field */
        sbw_focus(t->w, EDIT_CMD, 1);
}

/* from: the aircraft that was selected for it. */
static void refused(ctl *t, uint64_t ac, uint64_t from, const char *who, const char *text, const char *line)
{
    ctl_error e;
    int first = !t->toast_on || t->toast.ac != ac; /* of several commands in one line the first is what to look at */
    memset(&e, 0, sizeof e);
    e.ac = ac;
    gw_copy(e.who, sizeof e.who, who);
    gw_copy(e.text, sizeof e.text, text);
    gw_copy(e.line, sizeof e.line, line);
    if (!ctl_filed_refused(t, ac != 0 ? ac : from, line) && !ctl_clear_refused(t, ac != 0 ? ac : from, line))
        give_back(t, ac, ac != 0 ? ac : from, line);
    if (first) {
        t->toast = e;
        t->toast_on = 1;
    }
    if (ac == 0 || ctl_error_of(t, ac) != NULL)
        return;
    if (t->nerr == ERRORS_MAX)
        memmove(&t->err[0], &t->err[1], (size_t)--t->nerr * sizeof t->err[0]);
    t->err[t->nerr++] = e;
}

uint32_t ctl_send(ctl *t, uint64_t ac, const char *line, int why, int file, const char *name)
{
    ctl_sent *s;
    uint32_t n;
    if (why == FOR_BRIEFING || why == FOR_EDIT)
        n = sbw_download(t->w, file, name);
    else
        n = sbw_send(t->w, ac, line);
    if (n == 0)
        return 0;
    if (why == FOR_NOTHING) { /* the next instruction: what was refused before is over */
        ctl_forgive(t, ac);
        if (t->bad[0] != '\0' && strcmp(t->line, t->bad) == 0 && (ac == t->sel || ac == t->bad_ac))
            ctl_write(t, "");
    }
    t->result[n % sizeof t->result] = 0;
    s = &t->sent[t->sent_at];
    t->sent_at = (t->sent_at + 1) % SENT_MAX;
    memset(s, 0, sizeof *s);
    s->cmd = n;
    s->ac = ac;
    s->from = t->say_from;
    s->why = why;
    s->file = file;
    s->say = t->say;
    s->at = t->now;
    t->wait.spins = 1; /* the next frame shows that it is waited for */
    gw_copy(s->line, sizeof s->line, why == FOR_NOTHING ? line : name);
    if (why == FOR_NOTHING && ac == 0)
        ctl_ground_told(t, line);
    return n;
}

#define QUIET 4 /* ctl.result: nobody typed it */

uint32_t ctl_quietly(ctl *t, const char *line)
{
    const uint32_t n = sbw_send(t->w, 0, line);
    if (n != 0)
        t->result[n % sizeof t->result] = QUIET;
    return n;
}

int ctl_quiet(const ctl *t, uint32_t cmd) { return cmd != 0 && t->result[cmd % sizeof t->result] == QUIET; }

/* "airport KSFO": of what is refused with it the map does not wait any longer. */
static int goes_elsewhere(const char *line) { return strncmp(line, "airport ", 8) == 0 || strncmp(line, "center ", 7) == 0; }

void ctl_say(ctl *t, uint64_t ac, const char *line)
{
    const v2_sbx_aircraft *a = ac != 0 ? sbxc_aircraft(sbw_box(t->w), ac) : NULL;
    const char *at = line;
    char to[16], cmd[V2_SBX_LINE_MAX + 1], err[480];
    int r;
    gw_copy(to, sizeof to, a != NULL ? a->callsign : "");
    if (ac != 0 && ac == t->sel && ctl_naming(t)) /* it is told something else than what was begun */
        ctl_write(t, "");
    t->say_from = ac;
    t->say++;
    while ((r = sct_next(&at, to, cmd, sizeof cmd, err, sizeof err)) == 1) {
        a = to[0] != '\0' ? sbxc_by_callsign(sbw_box(t->w), to) : NULL;
        if (a == NULL && to[0] != '\0') {
            (void)text_snprintf(err, sizeof err, T(gui_sweatbox_line_not_here), to);
            r = -1;
            break;
        }
        if (ctl_send(t, sct_for_aircraft(cmd) && a != NULL ? a->session : 0, cmd, FOR_NOTHING, 0, "") == 0)
            return; /* the window said why */
    }
    if (r < 0) {
        if (t->toast_on && t->toast.ac == 0)
            t->toast_on = 0;
        refused(t, 0, ac, "", err, line);
    }
}

/* The scenario that was just loaded is fetched, for what its author wrote for the instructor. */
static void briefing_of(ctl *t, const char *line)
{
    const char *name = line + strcspn(line, " ");
    size_t i;
    name += strspn(name, " ");
    for (i = 0; name[0] != '\0' && i < t->v->nfiles; i++)
        if (t->v->files[i].kind == V2_SBX_F_SCENARIO && strcmp(t->v->files[i].name, name) == 0)
            (void)ctl_send(t, 0, "", FOR_BRIEFING, V2_SBX_F_SCENARIO, name);
}

/* Lines that came since the last time. Also while another tab is in front. */
static void news(ctl *t)
{
    const sbxc_line *l[64];
    size_t n, i;
    int k;
    while ((n = sbxc_lines(sbw_box(t->w), t->seen_line, l, 64)) > 0)
        for (i = 0; i < n; i++) {
            const sbxc_line *q = l[i];
            ctl_sent s;
            t->seen_line = q->seq;
            t->stamp[q->seq % SBXC_LINES].seq = q->seq;
            t->stamp[q->seq % SBXC_LINES].s = t->s != NULL ? t->s->elapsed_s : 0;
            if (q->kind == V2_SBX_R_ERROR && ctl_quiet(t, q->cmd))
                ctl_ground_refused(t, q->cmd, q->text);
            if ((q->kind != V2_SBX_R_OK && q->kind != V2_SBX_R_ERROR) || ctl_quiet(t, q->cmd))
                continue;
            memset(&s, 0, sizeof s);
            for (k = 0; k < SENT_MAX && q->cmd != 0; k++)
                if (t->sent[k].cmd == q->cmd) {
                    s = t->sent[k];
                    t->sent[k].cmd = 0;
                }
            if (q->cmd != 0)
                t->result[q->cmd % sizeof t->result] = q->kind == V2_SBX_R_OK ? 1 : 2;
            if (q->kind == V2_SBX_R_ERROR) {
                int away = sbw_tab_shown(t->w) != SBW_CONTROL;
                if (goes_elsewhere(s.line))
                    t->ground.go[0] = t->first_at[0] = '\0';
                if (away && s.cmd == 0 && q->cmd != 0)
                    continue; /* another tab's: it says so itself */
                if (away && s.why != FOR_BRIEFING) {
                    char z[320];
                    gm_str o;
                    gm_str_init(&o, z, sizeof z);
                    gm_str_puts(&o, q->callsign);
                    gm_str_puts(&o, q->callsign[0] != '\0' ? ": " : "");
                    gm_str_puts(&o, q->text);
                    sbw_say(t->w, SBW_ERROR, z);
                }
                if (s.why != FOR_BRIEFING)
                    refused(t, q->aircraft != 0 ? q->aircraft : s.ac, s.from, q->callsign, q->text, s.why == FOR_NOTHING ? s.line : "");
                continue;
            }
            if (s.cmd == 0)
                continue;
            if (s.why == FOR_NOTHING) {
                const sbx_cmd *c = sbx_cmd_find(s.line, strcspn(s.line, " "));
                const int begins = sbxc_current(sbw_box(t->w)) == NULL; /* the page goes when the session is here */
                if (s.ac != 0)
                    ctl_was_told(t, s.ac, s.line, s.say);
                if (c != NULL && strcmp(c->name, "scenario") == 0) {
                    briefing_of(t, s.line);
                    if (t->desk == DESK_SCENARIOS && !begins) /* the aircraft and the briefing are on the map */
                        t->desk = DESK_SHUT;
                } else if (c != NULL && strcmp(c->name, "resume") == 0 && t->desk == DESK_SAVED && !begins)
                    t->desk = DESK_SHUT;
            } else
                ctl_fetched(t, &s);
        }
}

void ctl_select(ctl *t, uint64_t ac, int show)
{
    const v2_sbx_aircraft *a;
    const ctl_error *e;
    if (ac != t->sel) {
        const char *line = t->hist_at == t->nhist ? t->line : t->draft; /* one of the last commands was not begun for it */
        t->hdg[0] = t->alt[0] = t->spd[0] = '\0';
        t->act->cell = 0; /* nor is one of its numbers being changed */
        if (sbw_focused(t->w) >= EDIT_HDG && sbw_focused(t->w) <= EDIT_KIND)
            sbw_focus(t->w, 0, 0);
        t->side_y = 0;
        if (t->sel != 0) { /* what was begun for one is never sent to another */
            keep(t, t->sel, line);
            gw_copy(t->line, sizeof t->line, begun(t, ac));
        } else if (line[0] == '\0')
            gw_copy(t->line, sizeof t->line, begun(t, ac));
        else if (begun(t, ac)[0] != '\0')
            remember(t, begun(t, ac)); /* begun for none, and now it is for this one: what this one had is under Up */
        keep(t, ac, "");
        t->draft[0] = '\0';
        t->hist_at = t->nhist;
        t->offer = 0;
        t->offer_shut = t->put = 1;
        t->click_ok = t->nav->click_ok = 0; /* a double click that selects it does not send what was clicked for it earlier */
        t->sel = ac;
        e = ctl_error_of(t, ac);
        gw_copy(t->bad, sizeof t->bad, e != NULL && strcmp(e->line, t->line) == 0 ? t->line : "");
        t->bad_ac = ac;
        t->hint_cursor = (size_t)-1; /* the same words can mean something else for this one */
        if (e != NULL)
            t->toast = *e;
        t->toast_on = e != NULL; /* another one's is marked in the list */
        if (sbw_focused(t->w) == EDIT_CMD || (sbw_focused(t->w) == 0 && t->line[0] != '\0'))
            sbw_focus(t->w, EDIT_CMD, t->bad[0] != '\0');
        t->bring = BRING_CLEAR;
    }
    a = ctl_sel(t);
    gw_copy(t->sel_cs, sizeof t->sel_cs, a != NULL ? a->callsign : "");
    if (a != NULL) {
        t->side = SIDE_AIRCRAFT;
        t->list_show = show;
        if (a->runway[0] != '\0')
            gw_copy(t->runway, sizeof t->runway, a->runway);
    }
}

/* ---- the command line ---------------------------------------------------------------------- */

void ctl_write(ctl *t, const char *line)
{
    gw_copy(t->line, sizeof t->line, line);
    t->bad[0] = '\0';
    t->hist_at = t->nhist;
    t->offer = 0;
    t->offer_shut = ctl_taxiing(t) || ctl_pushing(t) || ctl_exiting(t) || ctl_crossing(t) || ctl_naming(t) || (t->sel != 0 && sbn_begins(line)); /* it is clicked on the map, and the list would hang over that */
    t->put = 1;
    sbw_focus(t->w, EDIT_CMD, 0);
}

const char *ctl_way_line(const ctl *t) { return t->line + sct_way_at(t->line); }

void ctl_begin(ctl *t, const char *line)
{
    size_t n = strlen(t->line);
    if (n > 0 && t->line[n - 1u] != ' ' && t->hist_at == t->nhist && strcmp(t->line, t->route.line) != 0)
        remember(t, t->line); /* somebody wrote it: it is under Up */
    ctl_write(t, line);
}

static int line_is(const ctl *t, const char *cmd, int air)
{
    const v2_sbx_aircraft *a = ctl_sel(t);
    const char *line = ctl_way_line(t);
    size_t n = strlen(cmd);
    return a != NULL && ((air && line == t->line) || a->on_ground) && strncmp(line, cmd, n) == 0 && (line[n] == ' ' || line[n] == '\0') &&
           strchr(line, ';') == NULL;
}

/* On final it can be told already where to taxi after the landing. */
int ctl_taxiing(const ctl *t) { return line_is(t, "taxi", ctl_sel(t) != NULL && ctl_sel(t)->st == SBX_ST_FINAL); }
int ctl_pushing(const ctl *t) { return line_is(t, "push", 0); }
int ctl_exiting(const ctl *t) { return line_is(t, "exit", 1); }
int ctl_crossing(const ctl *t) { return line_is(t, "cross", 0); }

int ctl_naming(const ctl *t)
{
    const v2_sbx_aircraft *a = ctl_sel(t);
    sct_other o;
    if (a == NULL)
        return SCT_NO_OTHER;
    sct_names_other(t->line, &o);
    return o.way != 0 || (o.what == SCT_GIVES_WAY && !a->on_ground) || (o.what == SCT_BEHIND && a->on_ground) ? SCT_NO_OTHER : o.what;
}

static void send_now(ctl *t)
{
    char line[V2_SBX_LINE_MAX + 1];
    if (t->line[strspn(t->line, " ")] == '\0')
        return;
    gw_copy(line, sizeof line, t->line);
    remember(t, line);
    ctl_plan(t);
    ctl_write(t, "");
    ctl_say(t, t->sel, line);
    ctl_way_sent(t);
}

void ctl_send_line(ctl *t)
{
    if (sbw_can_send(t->w) || t->line[0] == '\0')
        send_now(t);
    else {
        sbw_say(t->w, SBW_ERROR, T(gui_sweatbox_not_connected));
        sbw_focus(t->w, EDIT_CMD, 0);
    }
}

static void history(ctl *t, int by)
{
    int to = t->hist_at + by;
    char keep[V2_SBX_LINE_MAX + 1];
    if (to < 0 || to > t->nhist || t->nhist == 0)
        return;
    if (t->hist_at == t->nhist)
        gw_copy(t->draft, sizeof t->draft, t->line);
    gw_copy(keep, sizeof keep, to == t->nhist ? t->draft : t->hist[to]);
    ctl_write(t, keep);
    t->hist_at = to;
    t->offer_shut = 1;
}

static size_t cursor_of(const ctl *t)
{
    size_t at = 0;
    int n;
    if (sbw_focused(t->w) != EDIT_CMD)
        return strlen(t->line);
    for (n = t->f->ctx->current->edit.cursor; n > 0 && t->line[at] != '\0'; n--)
        for (at++; ((unsigned char)t->line[at] & 0xC0u) == 0x80u; at++) {}
    return at;
}

static void hints(ctl *t)
{
    size_t at = cursor_of(t);
    int put = t->put, typed = 0;
    t->put = 0;
    if (strcmp(t->line, t->hint_line) == 0 && at == t->hint_cursor && t->seen_gen == t->v->gen)
        return;
    if (strcmp(t->line, t->hint_line) != 0) {
        t->offer = 0;
        typed = t->hist_at == t->nhist && !put;
    }
    {
        sct_names x;
        x.apt = t->apt;
        x.v = t->v;
        x.mine = t->sel_cs;
        x.nav = t->nav->set;
        x.fms = t->sel != 0 ? sbxc_fms(sbw_box(t->w), t->sel) : NULL;
        sct_complete(t->line, at, &x, &t->hint);
    }
    if (typed) /* the map shows the ways off the runway: without a letter of its name none has to be looked for in a list over that */
        t->offer_shut = ctl_exiting(t) && t->hint.from == t->hint.to;
    gw_copy(t->hint_line, sizeof t->hint_line, t->line);
    t->hint_cursor = at;
    t->seen_gen = t->v->gen;
    if (t->offer >= (int)t->hint.n)
        t->offer = t->hint.n > 0 ? (int)t->hint.n - 1 : 0;
}

/* Is there something worth showing above the command line? */
static int offers_open(const ctl *t)
{
    const sct_hint *h = &t->hint;
    if (sbw_focused(t->w) != EDIT_CMD || t->offer_shut || h->n == 0 || t->line[0] == '\0' || !t->f->live)
        return 0;
    if (h->n == 1u && h->to - h->from > 0) { /* it is there already */
        size_t n = strlen(h->v[0].text);
        while (n > 0 && h->v[0].text[n - 1u] == ' ')
            n--;
        if (n == h->to - h->from && memcmp(h->v[0].text, t->line + h->from, n) == 0)
            return 0;
    }
    return 1;
}

/* So many are seen at once: few over the map where one of them can be clicked, too. */
static int offers_most(const ctl *t)
{
    const int most = ctl_exiting(t) ? OFFERS_SHOWN / 2 : OFFERS_SHOWN;
    return (int)t->hint.n > most ? most : (int)t->hint.n;
}

static float offers_h(const ctl *t)
{
    int n = offers_most(t);
    return OFFER_H * (float)n + (t->hint.more > 0 || (int)t->hint.n > n ? 30.0f : 10.0f);
}

static void take_offer(ctl *t, int i)
{
    size_t at = sct_take(t->line, sizeof t->line, &t->hint, (size_t)i);
    if (at == 0)
        return;
    t->offer = 0;
    t->offer_shut = 0;
    sbw_focus_at(t->w, EDIT_CMD, at);
}

static void draw_offers(ctl *t, struct nk_rect p)
{
    struct nk_context *ctx = t->f->ctx;
    int i, first, shown = offers_most(t);
    char z[200];
    float wide = 90.0f;
    first = t->offer >= shown ? t->offer - shown + 1 : 0;
    for (i = 0; i < (int)t->hint.n; i++) {
        float w = gw_text_w(t->f->f->mono, t->hint.v[i].text) + 24.0f;
        wide = w > wide ? w : wide;
    }
    wide = wide > p.w * 0.5f ? p.w * 0.5f : wide;
    for (i = first; i < first + shown; i++) {
        struct nk_rect r = nk_rect(p.x + 4.0f, p.y + 5.0f + OFFER_H * (float)(i - first), p.w - 8.0f, OFFER_H);
        struct nk_style_button b = ctx->style.button;
        b.normal = nk_style_item_color(i == t->offer ? GW_ACCENT_DIM : C_NONE);
        b.hover = b.active = nk_style_item_color(i == t->offer ? GW_ACCENT_DIM : GW_HOVER);
        b.border = 0.0f;
        b.rounding = 4.0f;
        gw_at(ctx, r);
        if (nk_button_label_styled(ctx, &b, "")) {
            take_offer(t, i);
            return;
        }
        ctl_text(t, r.x + 8.0f, r.y + 5.0f, wide - 12.0f, t->hint.v[i].text, t->f->f->mono, GW_TEXT);
        ctl_text(t, r.x + wide, r.y + 5.0f, r.w - wide - 8.0f, t->hint.v[i].note, t->f->f->small, GW_DIM);
    }
    if (t->hint.more > 0 || (int)t->hint.n > shown) {
        int more = (int)(t->hint.more + t->hint.n - (size_t)shown);
        (void)text_snprintf(z, sizeof z, TN(gui_sweatbox_offer_more, more), more);
        ctl_text(t, p.x + 12.0f, p.y + p.h - 20.0f, p.w - 24.0f, z, t->f->f->small, GW_FAINT);
    }
}

/* What is said over the field while something is in it: the command that is being written, what comes next in it standing
 * out. */
static void hint_line(ctl *t, struct nk_rect r)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const struct nk_user_font *mono = t->f->f->mono, *thin = t->f->f->small;
    float x = r.x + 12.0f, y = r.y + 6.0f, right = r.x + r.w - 12.0f;
    const sbx_cmd *c = t->hint.cmd;
    char z[80];
    if (t->hint.unknown && t->line[0] != '\0') {
        gw_dot(cv, x + 4.0f, y + 7.0f, 3.5f, GW_WARN);
        ctl_text(t, x + 14.0f, y, right - x - 14.0f, T(gui_sweatbox_control_unknown), thin, GW_TEXT);
        return;
    }
    if (c == NULL)
        return;
    ctl_text(t, x, y, right - x, c->name, mono, GW_TEXT);
    x += gw_text_w(mono, c->name) + 8.0f;
    if (c->params[0] != '\0' && right - x > 60.0f) {
        size_t cut[4];
        int i;
        cut[0] = 0;
        cut[1] = t->hint.p0;
        cut[2] = t->hint.p1;
        cut[3] = strlen(c->params);
        for (i = 0; i < 3 && right - x > 8.0f; i++) {
            size_t n = cut[i + 1] > cut[i] ? cut[i + 1] - cut[i] : 0;
            if (n == 0 || n >= sizeof z)
                continue;
            memcpy(z, c->params + cut[i], n);
            z[n] = '\0';
            ctl_text(t, x, y, right - x, z, mono, i == 1 ? GW_WARN : GW_DIM);
            x += gw_text_w(mono, z);
        }
        x += 14.0f;
    }
    if (right - x > 80.0f)
        ctl_text(t, x, y, right - x, sbx_cmd_what(c, text_lang_now), thin, GW_DIM);
}

/* What hangs over the command field: from below a refusal, or what is said, or what the line means; above it the words that
 * could follow. */
enum { TOLD_NOTHING = 0, TOLD_REFUSED, TOLD_SAID, TOLD_HINT };
typedef struct {
    int told, offers;
    struct nk_rect all, told_at, offers_at; /* w == 0: nothing */
} hanging;

/* Is the refused line still in the field, as it was? */
static int to_correct(const ctl *t) { return t->bad[0] != '\0' && strcmp(t->line, t->bad) == 0; }
static const char *who_of(const ctl *t) { return t->toast.ac != t->sel ? t->toast.who : ""; }

/* Does the line explain itself? Then there is nothing to say. */
static int hinted(const ctl *t)
{
    return t->line[strspn(t->line, " ")] != '\0' &&
           (((ctl_taxiing(t) || ctl_pushing(t)) && t->planned != 0) || t->hint.unknown || t->hint.cmd != NULL);
}

/* As wide as the words that are offered, so that the map can be seen beside them. */
static float offers_w(const ctl *t)
{
    float first = 90.0f, note = 0.0f;
    size_t i;
    for (i = 0; i < t->hint.n; i++) {
        first = NK_MAX(first, gw_text_w(t->f->f->mono, t->hint.v[i].text) + 24.0f);
        note = NK_MAX(note, gw_text_w(t->f->f->small, t->hint.v[i].note));
    }
    return NK_MAX(first + note + 28.0f, 240.0f);
}

/* cmd: the field's row; its lower edge when there is none. from, to: between the list and the panel, or from edge to edge. */
static hanging over_at(ctl *t, struct nk_rect cmd, float from, float to)
{
    hanging o;
    float w = NK_MIN(to - from - 2.0f * GW_EDGE, 760.0f);
    const float x = t->desk != DESK_SHUT ? from + (to - from - w) / 2.0f : from + GW_EDGE, /* under a page, in the middle as the page */
        most = cmd.x + cmd.w - GW_EDGE - x; /* what is written may lie over the panel while it is written */
    float wide = NK_MIN(most, NK_MAX(w, 560.0f)), h = 0.0f;
    int level = SBW_NOTE;
    const char *said = sbw_said(t->w, &level);
    memset(&o, 0, sizeof o);
    if (t->toast_on) {
        const struct nk_user_font *ui = t->f->f->ui;
        float room = w - 76.0f - (who_of(t)[0] != '\0' ? gw_text_w(t->f->f->bold, who_of(t)) + 10.0f : 0.0f);
        if (t->toast.line[0] != '\0' && !to_correct(t))
            room -= gw_text_w(ui, T(gui_sweatbox_control_edit_again)) + 34.0f;
        o.told = TOLD_REFUSED;
        h = gw_lines(nk_window_get_canvas(t->f->ctx), ui, t->toast.text, 0, 0, room, GW_TEXT, 0) + 16.0f;
    } else if (said != NULL && (level >= SBW_WARN || !hinted(t))) {
        o.told = TOLD_SAID;
        h = gw_lines(nk_window_get_canvas(t->f->ctx), t->f->f->small, said, 0, 0, w - 66.0f, GW_TEXT, 0) + 14.0f;
    } else if (hinted(t) && ctl_map_mode(t) == MAP_SELECTS && /* else the map says what to do */
               !(offers_open(t) && t->hint.cmd != NULL && t->hint.from == t->hint.word)) { /* the words there say it already */
        o.told = TOLD_HINT;
        h = TOLD_H;
    }
    o.offers = offers_open(t);
    if (o.told)
        o.told_at = nk_rect(x, cmd.y - h - 4.0f, o.told == TOLD_HINT ? wide : w, h);
    if (o.offers) { /* over what is said */
        float oh = offers_h(t);
        o.offers_at = nk_rect(x, cmd.y - h - oh - 4.0f - (o.told ? 4.0f : 0.0f), NK_MIN(wide, offers_w(t)), oh);
    }
    o.all = o.offers ? o.offers_at : o.told_at;
    o.all.h = o.all.w > 0.0f ? cmd.y - o.all.y : 0.0f;
    return o;
}

static void draw_refusal(ctl *t, struct nk_rect r)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const gui_fonts *f = t->f->f;
    float x = r.x + 30.0f, right = r.x + r.w - 34.0f;
    const char *who = who_of(t), *again = T(gui_sweatbox_control_edit_again);
    ctl_card(cv, r);
    nk_fill_rect(cv, r, 6.0f, nk_rgb(58, 28, 33));
    nk_stroke_rect(cv, r, 6.0f, 1.0f, nk_rgb(122, 52, 58));
    gw_dot(cv, r.x + 16.0f, r.y + 17.0f, 4.0f, GW_ERR);
    if (gw_shut(ctx, r.x + r.w - GW_EDGE, r.y + 4.0f, GW_TEXT)) {
        ctl_forgive(t, t->toast.ac);
        return;
    }
    if (t->toast.line[0] != '\0' && !to_correct(t)) {
        float w = gw_text_w(f->ui, again) + 22.0f;
        right -= w + 6.0f;
        if (ctl_button(t, nk_rect(right, r.y + 5.0f, w, 25.0f), again, "", SCT_PLAIN)) {
            ctl_error e = t->toast;
            if (e.ac != 0 && sbxc_aircraft(sbw_box(t->w), e.ac) != NULL)
                ctl_select(t, e.ac, 1);
            ctl_write(t, "");
            give_back(t, e.ac, t->sel, e.line);
            t->toast = e;
            t->toast_on = 1;
            return;
        }
    }
    if (who[0] != '\0') {
        gw_text(cv, x, r.y + 8.0f, who, f->bold, GW_TEXT);
        x += gw_text_w(f->bold, who) + 10.0f;
    }
    (void)gw_lines(cv, f->ui, t->toast.text, x, r.y + 8.0f, right - x - 8.0f, GW_TEXT, 1);
}

static void draw_said(ctl *t, struct nk_rect r)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    int level;
    const char *z = sbw_said(t->w, &level);
    ctl_card(cv, r);
    if (z == NULL)
        return;
    gw_dot(cv, r.x + 16.0f, r.y + 14.0f, 3.5f, level == SBW_ERROR ? GW_ERR : level == SBW_WARN ? GW_WARN : level == SBW_GOOD ? GW_OK : GW_FAINT);
    (void)gw_lines(cv, t->f->f->small, z, r.x + 30.0f, r.y + 7.0f, r.w - 66.0f, GW_TEXT, 1);
    if (gw_shut(ctx, r.x + r.w - GW_EDGE, r.y, GW_DIM))
        sbw_unsay(t->w);
}

static void draw_over(ctl *t, const hanging *o)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    if (o->offers)
        ctl_card(cv, o->offers_at);
    if (o->told == TOLD_REFUSED)
        draw_refusal(t, o->told_at);
    else if (o->told == TOLD_SAID)
        draw_said(t, o->told_at);
    else if (o->told == TOLD_HINT) {
        ctl_card(cv, o->told_at);
        hint_line(t, o->told_at);
    }
    if (o->offers && offers_open(t))
        draw_offers(t, o->offers_at);
}

static void command_line(ctl *t, struct nk_rect r)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const gui_fonts *f = t->f->f;
    float x = r.x + GW_EDGE, y = r.y + 6.0f, w;
    char who[24], z[16];
    static char was[sizeof t->line];
    const char *rest;
    int mine = sbx_cmd_address(t->line, z, sizeof z, &rest), here = sbw_focused(t->w) == EDIT_CMD, free_keys = sbw_focused(t->w) == 0;
    struct nk_rect edit;
    nk_flags fl;
    nk_fill_rect(cv, r, 0.0f, GW_PANEL);
    nk_stroke_line(cv, r.x, r.y + 0.5f, r.x + r.w, r.y + 0.5f, 1.0f, GW_LINE);
    /* writing without a field goes here */
    if (free_keys && t->f->live && ctx->input.keyboard.text_len > 0 && ctx->input.keyboard.text[0] != ' ') {
        sbw_focus(t->w, EDIT_CMD, to_correct(t)); /* it takes the place of a refused line */
        here = 1;
    }
    if ((here || free_keys) && t->f->live && !ctx->input.keyboard.keys[NK_KEY_CTRL].down) {
        int open = offers_open(t);
        if (ctl_key_taken(ctx, NK_KEY_UP)) {
            if (open)
                t->offer = t->offer > 0 ? t->offer - 1 : 0;
            else
                history(t, -1);
        } else if (ctl_key_taken(ctx, NK_KEY_DOWN)) {
            if (open)
                t->offer = t->offer + 1 < (int)t->hint.n ? t->offer + 1 : t->offer;
            else
                history(t, 1);
        }
        if (free_keys && !here && t->line[0] != '\0' && ctl_key_taken(ctx, NK_KEY_ENTER))
            ctl_send_line(t); /* a click beside the field, on the map, has taken the keyboard from it: "Enter sends it" stays true */
        if ((ctl_taxiing(t) ? t->route.n > 0 : ctl_pushing(t) && sbr_can_undo(&t->route)) && strcmp(ctl_way_line(t), t->route.line) == 0 &&
            ctx->current->edit.sel_start == ctx->current->edit.sel_end && ctx->current->edit.cursor == (int)strlen(t->line) &&
            ctl_key_taken(ctx, NK_KEY_BACKSPACE))
            (void)ctl_way_back(t); /* what was clicked goes as it came: a place at a time */
        if (ctl_key_taken(ctx, NK_KEY_TAB)) {
            if (here && t->hint.n > 0 && t->line[0] != '\0') {
                if (t->offer_shut) /* to see them first */
                    t->offer_shut = 0;
                else
                    take_offer(t, t->offer);
            }
            else
                sbw_focus(t->w, EDIT_CMD, 0);
        }
    }
    /* whom it is for; with none selected the field says it, or the line itself */
    if (t->sel_cs[0] != '\0') {
        gw_copy(who, sizeof who, mine ? z : t->sel_cs);
        nk_fill_rect(cv, nk_rect(x, y, CHIP_W, 28.0f), 5.0f, GW_ACCENT_DIM);
        ctl_text(t, x + CTL_IN, y + 6.0f, CHIP_W - 2.0f * CTL_IN, who, f->bold, GW_TEXT);
        x += CHIP_W + 6.0f;
    }
    w = r.x + r.w - GW_EDGE - SEND_W - 6.0f - x;
    edit = nk_rect(x, y, w, 28.0f);
    gw_copy(was, sizeof was, t->line);
    gw_at(ctx, edit);
    nk_style_push_font(ctx, f->mono);
    fl = sbw_edit(t->f, EDIT_CMD, t->line, (int)sizeof t->line, nk_filter_default,
                  t->sel_cs[0] ? T(gui_sweatbox_control_hint_selected) : T(gui_sweatbox_control_hint), (nk_flags)NK_EDIT_FIELD | (nk_flags)NK_EDIT_SIG_ENTER);
    nk_style_pop_font(ctx);
    if (strcmp(t->line, was) != 0)
        sbw_unsay(t->w); /* the user went on */
    if (strcmp(t->line, t->hint_line) != 0 && t->hist_at < t->nhist && strcmp(t->line, t->hist[t->hist_at]) != 0)
        t->hist_at = t->nhist; /* changed: it is a line of its own now */
    if (ctl_button(t, nk_rect(r.x + r.w - GW_EDGE - SEND_W, y, SEND_W, 28.0f), T(gui_sweatbox_control_send), "",
                   ctl_off_net(t) ? ctl_off_net(t) : t->line[0] == '\0' ? LOOK_WHY(OFF_LINE) : SCT_FIRST) || (fl & NK_EDIT_COMMITED)) {
        ctl_send_line(t);
    }
}

/* ---- the tab ------------------------------------------------------------------------------- */

static void *ctl_open(sbw *w)
{
    ctl *t = calloc(1, sizeof *t);
    double v;
    if (t == NULL)
        return NULL;
    t->w = w;
    t->c = sbc_new();
    if (t->c == NULL || ctl_act_open(t) != 0 || ctl_nav_open(t) != 0) {
        ctl_act_close(t);
        sbc_free(t->c);
        free(t);
        return NULL;
    }
    t->sel_miss = -1.0;
    t->log_follow = 1;
    t->list_w = slice_to_double(slice_cstr(sbw_conf(w, "control.list")), &v) == 0 && v >= 100.0 && v <= 2000.0 ? (float)v : 0.0f;
    t->log_h = slice_to_double(slice_cstr(sbw_conf(w, "control.messages")), &v) == 0 && v >= 50.0 && v <= 2000.0 ? (float)v : STRIP_H;
    t->log_full = t->log_h > STRIP_H ? t->log_h : 200.0f;
    t->list.by = slice_to_double(slice_cstr(sbw_conf(w, "control.sort")), &v) == 0 && v >= 0.0 && v < (double)SCT_BY_COUNT ? (int)v : SCT_BY_SITUATION;
    t->list.down = t->list.by == SCT_BY_ALT || t->list.by == SCT_BY_SPEED;
    t->menu_on = -1;
    t->act->folded = strcmp(sbw_conf(w, "control.plan"), "closed") == 0;
    return t;
}

static void ctl_close(void *p)
{
    ctl *t = p;
    int i;
    ctl_nav_close(t);
    ctl_act_close(t);
    ctl_dots_free(t);
    sbc_free(t->c);
    sct_list_free(&t->list);
    drop_kept(t);
    ctl_way_free(t);
    sbx_route_free(&t->plan);
    for (i = 0; i < t->nhist; i++)
        free(t->hist[i]);
    free(t->brief);
    free(t->up_text);
    free(t->edit_text);
    free(t);
}

/* Of two that wait: is a before b, the one who waits longest first? */
static int waits_before(const v2_sbx_aircraft *a, const v2_sbx_aircraft *b)
{
    return a->waits_s != b->waits_s ? a->waits_s < b->waits_s : strcmp(a->callsign, b->callsign) < 0;
}

/* F2: the next one that waits for the instructor. One after the other from who waits longest, and then again. */
static void next_waiting(ctl *t)
{
    const v2_sbx_aircraft *sel = ctl_sel(t), *first = NULL, *next = NULL;
    size_t i;
    if (sel != NULL && sct_waits(sel) != V2_SBX_WAITS_YOU)
        sel = NULL;
    for (i = 0; i < t->v->nac; i++) {
        const v2_sbx_aircraft *a = &t->v->ac[i];
        if (sct_waits(a) != V2_SBX_WAITS_YOU)
            continue;
        if (first == NULL || waits_before(a, first))
            first = a;
        if (sel != NULL && waits_before(sel, a) && (next == NULL || waits_before(a, next)))
            next = a;
    }
    if (first == NULL) {
        sbw_say(t->w, SBW_NOTE, T(gui_sweatbox_control_nobody_waits));
        return;
    }
    ctl_select(t, next != NULL ? next->session : first->session, 1);
    t->bring = BRING_VIEW;
}

/* F3: round the airports that somebody works. */
static void next_airport(ctl *t)
{
    const sbxc_airport *a = spl_next(t->v, t->ground.at);
    if (a != NULL)
        ctl_ground_go(t, a->r.icao);
    else
        ctl_ground_fit(t); /* there is no other: back to this one */
}

static void shortcuts(ctl *t)
{
    struct nk_context *ctx = t->f->ctx;
    int cmd = t->f->mods & GK_MOD_CMD;
    switch (t->f->chord) {
    case GK_ESC:
        if (t->menu) {
            if (t->menu == MENU_WIND)
                ctl_wind_esc(t);
            else
                sbw_focus(t->w, sbw_focused(t->w) == EDIT_PLACE ? 0 : sbw_focused(t->w), 0);
            t->menu = MENU_SHUT;
        }
        else if (ctl_desk_esc(t) || ctl_filed_esc(t) || ctl_clear_esc(t) || ctl_act_esc(t) || ctl_nav_esc(t)) {
        } else if (offers_open(t))
            t->offer_shut = 1;
        else if (sbw_focused(t->w) > EDIT_CMD)
            sbw_focus(t->w, EDIT_CMD, 0);
        else if (t->toast_on && t->line[0] != '\0' && !to_correct(t)) /* it is not about what is being written */
            ctl_forgive(t, t->toast.ac);
        else if (t->line[0] != '\0' || t->toast_on) { /* a refused line and why it was: together */
            if (t->toast_on)
                ctl_forgive(t, t->toast.ac);
            ctl_write(t, "");
        }
        else if (t->side == SIDE_ADD)
            t->side = SIDE_AIRCRAFT;
        else
            ctl_select(t, 0, 0);
        break;
    case GK_PAUSE:
    case 'P':
        if ((t->f->chord == GK_PAUSE || cmd) && t->can && t->s != NULL)
            ctl_say(t, 0, t->s->paused ? "un" : "p");
        break;
    case 'T':
        if (cmd && ctl_sel(t) != NULL)
            ctl_write(t, "taxi ");
        break;
    case 'E':
        if (cmd && ctl_sel(t) != NULL && !t->desk)
            ctl_filed_begin(t, t->sel);
        break;
    case 'L':
        if (cmd && ctl_sel(t) != NULL && !t->desk)
            ctl_clear_begin(t, t->sel);
        break;
    case 'G':
        if (cmd)
            ctl_look(t);
        break;
    case 'F':
        if (cmd)
            sbw_focus(t->w, EDIT_FILTER, 1);
        break;
    case GK_INSERT:
    case 'N':
        if (t->f->chord == GK_INSERT || cmd)
            t->side = t->side == SIDE_ADD ? SIDE_AIRCRAFT : SIDE_ADD;
        break;
    case 'D':
        if (cmd)
            ctl_desk_go(t, t->desk ? DESK_SHUT : DESK_SESSIONS);
        break;
    case 'K':
        if (cmd && t->s != NULL)
            ctl_places_open(t, t->airport_at);
        else if (cmd)
            sbw_focus(t->w, EDIT_PLACE, 1);
        break;
    case '0':
        if (cmd)
            ctl_ground_fit(t);
        break;
    case '9':
        if (cmd)
            ctl_fit_all(t, 0);
        break;
    case GK_F1 + 1: next_waiting(t); break;
    case GK_F1 + 2: next_airport(t); break;
    default: break;
    }
    if (t->f->live && ctx->input.keyboard.keys[NK_KEY_CTRL].down && t->list.n > 0) { /* the next one on the list */
        int by = ctl_key_taken(ctx, NK_KEY_DOWN) ? 1 : ctl_key_taken(ctx, NK_KEY_UP) ? -1 : 0, n = (int)t->list.n, i,
            at = by != 0 ? sct_list_find(&t->list, t->sel) : 0;
        at = at < 0 && by < 0 ? n : at;
        for (i = 0; by != 0 && i < n; i++) {
            at = (at + by + n) % n;
            if (!t->folded || t->list.row[at].group != SCT_PARKED) { /* not those that are folded away */
                ctl_select(t, t->list.row[at].ac.session, 1);
                break;
            }
        }
    }
}

/* The edges between the parts, which can be dragged. */
static void edges(ctl *t, struct nk_rect list, struct nk_rect log, float most_list, float most_log)
{
    const struct nk_input *in = &t->f->ctx->input;
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    float mx = in->mouse.pos.x, my = in->mouse.pos.y;
    struct nk_rect e1 = nk_rect(list.x + list.w - 3.0f, list.y, 6.0f, list.h), e2 = nk_rect(log.x, log.y - 3.0f, log.w, 6.0f);
    int down = in->mouse.buttons[NK_BUTTON_LEFT].down, hit = down && in->mouse.buttons[NK_BUTTON_LEFT].clicked,
        on = gw_in_rect(e1, mx, my) ? 1 : gw_in_rect(e2, mx, my) ? 2 : 0;
    char z[16];
    if (!t->f->live || !down) {
        if (t->split) {
            ctl_num(z, sizeof z, (long long)(t->split == 1 ? t->list_w : t->log_h), 0);
            sbw_conf_set(t->w, t->split == 1 ? "control.list" : "control.messages", z);
        }
        t->split = 0;
    }
    if (hit && on) {
        t->split = on;
        t->split_from = on == 1 ? mx : my;
        t->split_was = on == 1 ? list.w : log.h;
    }
    if (t->split == 1) {
        t->list_w = t->split_was + mx - t->split_from;
        t->list_w = t->list_w < LIST_MIN ? LIST_MIN : t->list_w > most_list ? most_list : t->list_w;
    } else if (t->split == 2 && my != t->split_from) {
        float h = t->split_was - my + t->split_from;
        t->log_h = h < (STRIP_H + LOG_MIN) / 2.0f ? STRIP_H : h < LOG_MIN ? LOG_MIN : h > most_log ? most_log : h;
        t->log_full = t->log_h > STRIP_H ? t->log_h : t->log_full;
        t->log_follow = 1;
    }
    nk_fill_rect(cv, nk_rect(list.x + list.w - 1.0f, list.y, 1.0f, list.h), 0.0f, GW_LINE);
    nk_fill_rect(cv, nk_rect(log.x, log.y, log.w, 1.0f), 0.0f, GW_LINE);
    if ((t->split ? t->split : on) == 1)
        nk_fill_rect(cv, nk_rect(list.x + list.w - 2.0f, list.y, 3.0f, list.h), 0.0f, GW_ACCENT);
    if ((t->split ? t->split : on) == 2)
        nk_fill_rect(cv, nk_rect(log.x, log.y - 1.0f, log.w, 3.0f), 0.0f, GW_ACCENT);
}

/* The aircraft selected comes into the part of the map that is seen (BRING_*). map: that part; under: how much of the map the
 * panel covers. */
static void bring(ctl *t, struct nk_rect map, float under)
{
    const ctl_pose *p = ctl_pose_of(t, t->sel);
    double x, y;
    if (t->bring && p != NULL) {
        sbv_screen(sbc_view(t->c), sbc_xy(t->c, p->at), &x, &y);
        if (t->bring != BRING_MIDDLE && ctl_ground_bring(t, ctl_sel(t), x > (double)map.x && x < (double)(map.x + map.w) && y > (double)map.y && y < (double)(map.y + map.h)))
            ;
        else if (t->bring == BRING_MIDDLE)
            ctl_middle(t);
        else if (t->bring == BRING_VIEW || (x > (double)(map.x + map.w) - 20.0 && x < (double)(map.x + map.w + under) && y > (double)map.y && y < (double)(map.y + map.h)))
            sbc_glide(t->c, p->at, IN_VIEW);
        t->bring = BRING_NOT;
    }
    t->moving |= sbc_gliding(t->c) || t->ground.fit || t->ground.more;
}

static void ctl_poll(void *p)
{
    ctl *t = p;
    t->v = sbxc_get(sbw_box(t->w));
    t->s = sbxc_current(sbw_box(t->w));
    t->away |= sbw_tab_shown(t->w) != SBW_CONTROL;
    news(t);
    ctl_nav_poll(t);
}

/* A page instead of the map. It has no command field: what there is to say stands at its lower edge. */
static void page(ctl *t, struct nk_rect a)
{
    const struct nk_input *in = &t->f->ctx->input;
    const hanging o = over_at(t, nk_rect(a.x, a.y + a.h, a.w, 0.0f), a.x + (t->desk_nav > 0.0f ? t->desk_nav : DESK_NAV_W), a.x + a.w);
    gw_mute m;
    m.used = 0;
    if (o.told == TOLD_SAID && gw_in_rect(o.told_at, in->mouse.pos.x, in->mouse.pos.y))
        gw_mute_begin(t->f->ctx, &m, 0);
    ctl_desk(t, a); /* a refusal it shows itself */
    gw_mute_end(t->f->ctx, &m);
    if (o.told == TOLD_SAID)
        draw_said(t, o.told_at);
}

/* What lies over the parts: the menu that is open; and while there is no connection, a card, and Session, which has the editors. */
static void finish(ctl *t, struct nk_rect a, int lost, int menu, gw_mute *off, gw_mute *menus)
{
    struct nk_context *ctx = t->f->ctx;
    gw_mute_end(ctx, menus);
    if (lost) {
        gw_mute_end(ctx, off);
        if (menu && t->menu)
            gw_mute_begin(ctx, menus, 0);
        ctl_lost(t, a);
        ctl_row_session(t, t->f->row);
        gw_mute_end(ctx, menus);
    }
    if (menu && t->menu)
        ctl_drop_draw(t);
}

static void parts(ctl *t, const sbw_frame *f)
{
    struct nk_rect a = f->area, list, map, log, side, cmd;
    const struct nk_input *in = &f->ctx->input;
    float most_list, most_log, mid, side_w = a.w < NARROW_W ? 270.0f : 300.0f, list_w, from, to;
    gw_mute m, off, menus, over;
    hanging o;
    int lost, menu = t->menu, panel, all, open_places = 0;
    m.used = off.used = menus.used = over.used = 0;
    t->f = f;
    t->now = f->now;
    t->naming = t->act->follows = 0; /* ctl_map says it, when there is a map */
    t->v = sbxc_get(sbw_box(t->w));
    t->s = sbxc_current(sbw_box(t->w));
    t->can = sbw_can_send(t->w) && t->s != NULL && t->s->mine;
    ctl_ground_frame(t);
    ctl_wait_frame(t);
    if (t->s != NULL && t->s->id != t->kept_of) { /* another session: other aircraft */
        t->kept_of = t->s->id;
        drop_kept(t);
    }
    ctl_told_frame(t);
    ctl_nav_frame(t);
    ctl_add_frame(t);
    ctl_brief_frame(t);
    if (f->live)
        ctl_edit(t);
    lost = t->s != NULL && (sbw_net(t->w, NULL) != SBW_ONLINE || t->v->state == SBXC_UNKNOWN);
    if (ctl_sel(t) != NULL) {
        gw_copy(t->sel_cs, sizeof t->sel_cs, ctl_sel(t)->callsign);
        t->sel_miss = -1.0;
    } else if (t->sel != 0) { /* after a reconnect or going back in time all of them come again, a moment later */
        if (t->sel_miss < 0.0 || lost || sbw_net(t->w, NULL) != SBW_ONLINE)
            t->sel_miss = f->now;
        if (f->now - t->sel_miss > GONE_S) { /* it is gone: nothing else takes its place */
            if (t->line[0] != '\0' && t->hist_at == t->nhist)
                remember(t, t->line); /* what was begun for it is under Up, and not in the field for somebody else */
            ctl_write(t, "");
            ctl_select(t, 0, 0);
        }
    }
    gw_copy(t->tip, sizeof t->tip, t->tip_next);
    t->tip_next[0] = '\0';
    buttons_begin(t);
    t->why_next = t->unsaid = 0;
    t->moving = 0;
    most_list = a.w - side_w - MAP_MIN_W;
    most_list = most_list > LIST_MAX ? LIST_MAX : most_list < LIST_MIN ? LIST_MIN : most_list;
    list_w = t->list_w > 0.0f ? t->list_w : a.w < NARROW_W ? 240.0f : 300.0f;
    t->col_list = list_w > most_list ? most_list : list_w < LIST_MIN ? LIST_MIN : list_w;
    t->col_side = side_w;
    if (menu && menu != MENU_SESSION && (t->s == NULL || lost)) /* that one has what can be done without a server, too */
        menu = t->menu = MENU_SHUT;
    if (menu && (t->s == NULL || lost)) {
        ctl_drop_keys(t);
        gw_mute_begin(f->ctx, &menus, 0);
    }
    if (ctl_nothing(t, a)) {
        t->menu = f->chord == GK_ESC ? MENU_SHUT : t->menu;
        t->why = 0;
        o = over_at(t, nk_rect(a.x, a.y + a.h, a.w, 0.0f), a.x, a.x + a.w);
        if (o.told == TOLD_SAID)
            draw_said(t, o.told_at);
        ctl_row(t, f->row);
        ctl_row_session(t, f->row);
        gw_mute_end(f->ctx, &menus);
        if (menu && t->menu)
            ctl_drop_draw(t);
        return;
    }
    if (lost) {
        t->menu = f->chord == GK_ESC ? MENU_SHUT : t->menu;
        gw_mute_end(f->ctx, &menus);
        gw_mute_begin(f->ctx, &off, 1);
    } else {
        if (t->s != NULL)
            ctl_drop_keys(t);
        shortcuts(t);
        if (menu && t->s != NULL) /* the mouse is the menu's: elsewhere a click only shuts it */
            gw_mute_begin(f->ctx, &menus, 0);
    }
    hints(t);
    ctl_plan(t);
    cmd = nk_rect(a.x, a.y + a.h - CMD_H, a.w, CMD_H);
    mid = a.h - CMD_H;
    if (t->s == NULL) { /* a session is joined or opened first */
        t->desk = t->desk == DESK_SHUT ? DESK_SESSIONS : t->desk;
        t->desk_auto = 1;
        ctl_row(t, f->row);
        ctl_row_session(t, f->row);
        page(t, a);
        gw_mute_end(f->ctx, &menus);
        if (menu && t->menu)
            ctl_drop_draw(t);
        return;
    }
    if (t->desk_auto) { /* joined: to the map; a new session chooses its airport there */
        t->desk_auto = 0;
        t->desk = DESK_SHUT;
        t->desk_y = 0;
        open_places = t->s->icao[0] == '\0' && t->s->mine && !t->starting;
        t->starting = 0;
    }
    ctl_row(t, f->row);
    if (!lost)
        ctl_row_session(t, f->row);
    if (open_places) /* it hangs from the button that was just drawn */
        ctl_places_open(t, t->airport_at);
    if (t->desk) {
        t->act->menu = 0;
        page(t, a);
        finish(t, a, lost, menu, &off, &menus);
        return;
    }
    panel = t->sel != 0 || t->side == SIDE_ADD;
    list = nk_rect(a.x, a.y, t->col_list, mid);
    from = list.x + list.w;
    to = a.x + a.w - (panel ? side_w : 0.0f);
    all = ctl_menu_begin(t, nk_rect(a.x, a.y, a.w, mid)); /* every instruction for one: the mouse is that menu's */
    if (all)
        gw_mute_begin(f->ctx, &over, 0);
    o = over_at(t, cmd, from, to);
    if (o.all.h > 0.0f && (gw_in_rect(o.all, in->mouse.pos.x, in->mouse.pos.y) || gw_in_rect(o.told_at, in->mouse.pos.x, in->mouse.pos.y)))
        gw_mute_begin(f->ctx, &m, 0); /* what hangs over the other parts takes the mouse there */
    if (panel != t->panel)
        sbc_keep(t->c); /* it lies over the map: what is seen beside it stays where it is */
    t->panel = panel;
    most_log = mid - MAP_MIN_H;
    side = t->side_at = nk_rect(a.x + a.w - side_w, a.y, side_w, mid);
    log = nk_rect(list.x + list.w, 0, a.w - list.w - (panel ? side_w : 0.0f), t->log_h > most_log ? most_log : t->log_h);
    log.y = a.y + mid - log.h;
    map = nk_rect(log.x, a.y, log.w, mid - log.h);
    ctl_poses(t);
    sbc_block(t->c, nk_rect(map.x, map.y, 4.0f, map.h)); /* the edges to drag */
    sbc_block(t->c, nk_rect(map.x, map.y + map.h - 4.0f, map.w, 4.0f));
    if (o.all.h > 0.0f && o.all.y < map.y + map.h) {
        sbc_block(t->c, o.all);
        sbc_block(t->c, o.told_at);
    }
    if (t->brief_open && t->brief != NULL)
        sbc_block(t->c, ctl_briefing_at(t, map));
    edges(t, list, log, most_list, most_log);
    ctl_map(t, map);
    bring(t, map, panel ? side_w : 0.0f);
    if (t->brief_open && t->brief != NULL)
        ctl_briefing(t, ctl_briefing_at(t, map));
    ctl_list(t, nk_rect(list.x, list.y, list.w - 1.0f, list.h)); /* up to the line at its edge */
    t->log_under = o.all.h > 0.0f ? NK_MIN(o.all.h, log.h) : 0.0f;
    ctl_log(t, nk_rect(log.x, log.y + 1.0f, log.w, log.h - 1.0f));
    if (panel && (t->side == SIDE_ADD || ctl_sel(t) != NULL))
        ctl_side(t, side);
    else if (panel) { /* it is coming again: see sel_miss */
        nk_fill_rect(nk_window_get_canvas(f->ctx), side, 0.0f, GW_PANEL);
        ctl_text(t, side.x + GW_EDGE, side.y + 10.0f, side.w - 2.0f * GW_EDGE, t->sel_cs, f->f->title, GW_DIM);
    }
    gw_mute_end(f->ctx, &m);
    command_line(t, cmd);
    if (!lost) {
        const hanging now = over_at(t, cmd, from, to); /* a click or a key can have taken it away */
        o.offers = o.offers && now.offers;
        o.told = o.told == now.told ? o.told : TOLD_NOTHING;
        draw_over(t, &o);
    }
    gw_mute_end(f->ctx, &over);
    finish(t, a, lost, menu, &off, &menus);
    if (!lost && all && t->act->menu)
        ctl_menu(t);
}

/* What is written beside r. For the panel and the menu that is over the map: under it there is the next button. */
static void card(const ctl *t, struct nk_command_buffer *cv, struct nk_rect all, struct nk_rect r, const char *z)
{
    const struct nk_rect a = t->f->area;
    int left = t->panel && !t->desk && r.x >= t->side_at.x && r.y >= t->side_at.y && r.y < t->side_at.y + t->side_at.h;
    if (t->act->menu && !t->desk) { /* nor over the menu's other rows */
        left = 1;
        r = nk_rect(t->act->menu_box.x, r.y, t->act->menu_box.w, r.h);
        if (r.x - a.x < 330.0f) /* no room there: at its other side */
            r.x += r.w + 330.0f;
    } else if (left)
        r = nk_rect(t->side_at.x, r.y, a.x + a.w - t->side_at.x, r.h);
    edk_card(cv, t->f->f->small, all, r, z, GW_LINE, left ? EDK_LEFT : 0);
}

static void ctl_frame(void *p, const sbw_frame *f)
{
    ctl *t = p;
    const struct nk_mouse_button *left = &f->ctx->input.mouse.buttons[NK_BUTTON_LEFT];
    const struct nk_rect a = t->why_at, b = t->why_at_next;
    struct nk_command_buffer *cv;
    struct nk_rect all = f->area;
    int pressed = nk_input_is_mouse_pressed(&f->ctx->input, NK_BUTTON_LEFT);
    parts(t, f);
    all.y -= f->row.h; /* the row at the top, too */
    all.h += f->row.h;
    if (t->why_next != t->why || (t->why && (a.x != b.x || a.y != b.y)) || pressed)
        t->why_since = f->now;
    t->why = t->why_next;
    t->why_at = t->why_at_next;
    if (strcmp(t->tip, t->tip_next) != 0) {
        t->tip_since = f->now;
        t->tip_done = 0;
    }
    t->tip_done |= pressed; /* it was clicked: who does that knows it, and now looks at the map */
    t->tip_at = t->tip_at_next;
    if (left->down)
        return;
    cv = nk_window_get_canvas(f->ctx);
    if (t->why != OFF_NOTHING && f->now - t->why_since >= EDK_TIP_S) {
        nk_push_scissor(cv, all);
        card(t, cv, all, t->why_at, text_get(text_lang_now, why_off[t->why]));
    } else if (t->tip_next[0] != '\0' && !t->tip_done && f->now - t->tip_since >= EDK_TIP_S) { /* which command the button is */
        const sbx_cmd *c = sbx_cmd_find(t->tip_next, strcspn(t->tip_next, " "));
        char z[1000], cmd[sizeof t->tip_next];
        size_t n;
        gw_copy(cmd, sizeof cmd, t->tip_next);
        for (n = strlen(cmd); n > 0 && cmd[n - 1u] == ' '; n--) /* of one that needs a word: "dct: fly direct..." */
            cmd[n - 1u] = '\0';
        if (t->tip_whole)
            gw_copy(z, sizeof z, t->tip_next);
        else
            (void)text_snprintf(z, sizeof z, T(gui_sweatbox_control_tip), cmd, c != NULL ? sbx_cmd_what(c, text_lang_now) : "");
        nk_push_scissor(cv, all);
        card(t, cv, all, t->tip_at, z);
    }
}

static double ctl_next(void *p, double now)
{
    const ctl *t = p;
    double at = t->moving ? now + 1.0 / 60.0 : t->wait.spins ? now + GW_SPIN_S : ctl_nav_busy(t) ? now + 0.1 : t->s != NULL ? now + 0.5 : -1.0;
    if (t->why != OFF_NOTHING && now - t->why_since < EDK_TIP_S && (at < 0.0 || t->why_since + EDK_TIP_S < at))
        at = t->why_since + EDK_TIP_S;
    if (t->tip_next[0] != '\0' && now - t->tip_since < EDK_TIP_S && (at < 0.0 || t->tip_since + EDK_TIP_S < at))
        at = t->tip_since + EDK_TIP_S;
    if (t->wait.wake > 0.0 && (at < 0.0 || t->wait.wake < at))
        at = NK_MAX(t->wait.wake, now);
    return at;
}

static int ctl_named(void *p, char *name, size_t cap)
{
    const v2_sbx_session *s = sbxc_current(sbw_box(((ctl *)p)->w));
    if (s == NULL)
        return 0;
    sct_session_title(name, cap, s->name, s->icao);
    return 1;
}

static const text_ref help[] = {
    TR(gui_sweatbox_key_type), TR(gui_sweatbox_help_control_type),
    TR(gui_sweatbox_key_enter), TR(gui_sweatbox_help_control_enter),
    TR(gui_sweatbox_key_tab), TR(gui_sweatbox_help_control_tab),
    TR(gui_sweatbox_key_esc), TR(gui_sweatbox_help_control_esc),
    TR(gui_sweatbox_key_ctrl_up_down), TR(gui_sweatbox_help_control_next),
    TR(gui_sweatbox_key_f2), TR(gui_sweatbox_help_control_waits),
    TR(gui_sweatbox_key_ctrl_k), TR(gui_sweatbox_help_control_place),
    TR(gui_sweatbox_key_f3), TR(gui_sweatbox_help_control_next_airport),
    TR(gui_sweatbox_key_ctrl_p), TR(gui_sweatbox_help_control_pause),
    TR(gui_sweatbox_key_ctrl_t), TR(gui_sweatbox_help_control_taxi),
    TR(gui_sweatbox_key_ctrl_l), TR(gui_sweatbox_help_control_clearance),
    TR(gui_sweatbox_key_ctrl_e), TR(gui_sweatbox_help_control_plan),
    TR(gui_sweatbox_key_backspace), TR(gui_sweatbox_help_control_back),
    TR(gui_sweatbox_key_shift_click), TR(gui_sweatbox_help_control_point),
    TR(gui_sweatbox_key_ctrl_n_insert), TR(gui_sweatbox_help_control_add),
    TR(gui_sweatbox_key_ctrl_f), TR(gui_sweatbox_help_control_find),
    TR(gui_sweatbox_key_ctrl_d), TR(gui_sweatbox_help_control_desk),
    TR(gui_sweatbox_key_ctrl_g), TR(gui_sweatbox_help_control_look),
    TR(gui_sweatbox_key_ctrl_0_9), TR(gui_sweatbox_help_control_fit),
    TR(gui_sweatbox_key_plus_minus), TR(gui_sweatbox_help_control_zoom),
    NULL};

const sbw_tab sbx_tab_control = {TR(gui_sweatbox_tab_control), ctl_open, ctl_close, ctl_frame, ctl_next, NULL, NULL, NULL, help, ctl_poll, NULL, ctl_named, ctl_nav_drop, 1};

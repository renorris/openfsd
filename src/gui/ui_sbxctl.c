/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab of the sweatbox window: see ui_sbxctl.h. This file has the
 * tab itself, what was sent and answered, the session's bar and the command line. */
#include "gui/ui_sbxctl.h"
#include "gui/edkit.h"
#include "gui/ui_sbxnav.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define BAR_H 46.0f
#define CMD_H 62.0f        /* the hint line, then the field */
#define LIST_MIN 230.0f
#define LIST_MAX 760.0f
#define SIDE_W 300.0f
#define LOG_MIN 84.0f
#define MAP_MIN_W 260.0f
#define MAP_MIN_H 150.0f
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
    TR(gui_sweatbox_off_on_ground),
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
    TR(gui_sweatbox_off_miles),
    TR(gui_sweatbox_off_where),
    TR(gui_sweatbox_off_count),
    TR(gui_sweatbox_off_empty),
    TR(gui_sweatbox_off_source),
    TR(gui_sweatbox_off_busy),
    TR(gui_sweatbox_off_old_server),
    TR(gui_sweatbox_off_other_airport),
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
    int why = look >> 8;
    if (why <= OFF_NOTHING || why >= OFF_REASONS) {
        t->unsaid++;
        return;
    }
    /* nk_widget: whatever lies over it, or has the mouse, takes it from here, too */
    if (!nk_input_is_mouse_hovering_rect(in, r) || !gw_in_rect(c, in->mouse.pos.x, in->mouse.pos.y))
        return;
    t->why_next = why;
    t->why_at_next = r;
    if (nk_input_is_mouse_pressed(in, NK_BUTTON_LEFT) && nk_input_has_mouse_click_in_rect(in, NK_BUTTON_LEFT, r))
        sbw_say(t->w, SBW_NOTE, text_get(text_lang_now, why_off[why]));
}

/* What a button is: its command, else its words, else its place. */
static uint32_t button_is(struct nk_rect r, const char *label, const char *cmd, int look)
{
    const char *z = cmd[0] != '\0' ? cmd : label;
    uint32_t h = 2166136261u;
    if (z[0] == '\0' || (look & LOOK_STAYS))
        return 1u + (uint32_t)(r.x * 4.0f) * 65536u + (uint32_t)(r.y * 4.0f);
    for (; *z != '\0'; z++)
        h = (h ^ (unsigned char)*z) * 16777619u;
    return h != 0 ? h : 1u;
}

/* Once for each frame, before the buttons. */
static void buttons_begin(ctl *t)
{
    const struct nk_input *in = &t->f->ctx->input;
    if (t->under_next != t->under) /* it came to the mouse, or the mouse to it */
        t->under_at = t->under_still ? t->f->now : -10.0;
    t->under_still = fabsf(in->mouse.pos.x - t->under_x) + fabsf(in->mouse.pos.y - t->under_y) < 4.0f;
    if (!t->under_still)
        t->under_at = -10.0;
    t->under = t->under_next;
    t->under_next = 0;
    t->under_x = in->mouse.pos.x;
    t->under_y = in->mouse.pos.y;
}

/* A press on it is meant for it: not when it has only just come to where the mouse is, as with the second press of a double
 * click, or when the aircraft did something at that moment. */
static int meant(ctl *t, uint32_t is)
{
    double before = t->hit_at;
    t->hit_at = t->f->now;
    if (!t->under_still || (is == t->under && t->f->now - t->under_at >= PRESS_S))
        return 1;
    if (t->f->now - before >= 2.0 * PRESS_S) /* else it was a double click, and the first one did it */
        sbw_say(t->w, SBW_WARN, T(gui_sweatbox_aircraft_changed));
    return 0;
}

int ctl_button(ctl *t, struct nk_rect r, const char *label, const char *cmd, int look)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const struct nk_user_font *ui = t->f->f->ui, *mono = t->f->f->mono;
    struct nk_style_button b = ctx->style.button;
    int kind = look & 7, hit = 0;
    struct nk_color text = GW_TEXT, dim = GW_FAINT, fill = C_NONE, over = GW_HOVER, edge = GW_LINE;
    float lw, cw, room;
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
    lw = gw_text_w(ui, z);
    cw = gw_text_w(mono, cmd);
    room = r.w - 20.0f;
    gw_at(ctx, r);
    if (r.w < 46.0f) { /* a letter: in the middle */
        cw = 0.0f;
        room = r.w - 4.0f;
    }
    if (look & LOOK_OFF) {
        struct nk_rect x;
        (void)nk_widget(&x, ctx);
        nk_stroke_rect(cv, r, 5.0f, 1.0f, nk_rgb(32, 39, 49));
        ctl_text(t, r.w < 46.0f ? r.x + (r.w - lw) / 2.0f : r.x + 10.0f, r.y + (r.h - ui->height) / 2.0f, room, z, ui,
                 nk_rgb(74, 84, 98));
        ctl_grey(t, r, look);
        return 0;
    }
    if (nk_widget_is_hovered(ctx) && cmd[0] != '\0')
        gw_copy(t->tip_next, sizeof t->tip_next, cmd);
    b.normal = nk_style_item_color(fill);
    b.hover = b.active = nk_style_item_color(over);
    b.border_color = edge;
    b.border = 1.0f;
    b.rounding = 5.0f;
    if (gw_in_rect(r, ctx->input.mouse.pos.x, ctx->input.mouse.pos.y))
        t->under_next = button_is(r, label, cmd, look);
    hit = nk_button_label_styled(ctx, &b, "") && meant(t, button_is(r, label, cmd, look));
    if (r.h >= 36.0f && cmd[0] != '\0') { /* two lines: there is room for all of the command */
        ctl_text(t, r.x + 10.0f, r.y + 4.0f, room, z, ui, text);
        ctl_text(t, r.x + 10.0f, r.y + 21.0f, room, cmd, mono, dim);
        return hit;
    }
    ctl_text(t, r.w < 46.0f ? r.x + (r.w - lw) / 2.0f : r.x + 10.0f, r.y + (r.h - ui->height) / 2.0f, room, z, ui, text);
    room -= lw + 10.0f;
    if (cw > 0.0f && (room >= cw || room >= 80.0f)) { /* cut only when much of it is there */
        gw_fit(mono, cmd, room, q, sizeof q);
        ctl_text_right(t, r.x + r.w - 9.0f, r.y + (r.h - mono->height) / 2.0f, q, mono, dim);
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
    for (i = 0; i < t->nerr; i++)
        if (t->err[i].ac == ac) {
            memmove(&t->err[i], &t->err[i + 1], (size_t)(t->nerr - i - 1) * sizeof t->err[0]);
            t->nerr--;
            return;
        }
}

static void refused(ctl *t, uint64_t ac, const char *who, const char *text, const char *line)
{
    ctl_error e;
    memset(&e, 0, sizeof e);
    e.ac = ac;
    gw_copy(e.who, sizeof e.who, who);
    gw_copy(e.text, sizeof e.text, text);
    gw_copy(e.line, sizeof e.line, line);
    t->toast = e;
    t->toast_on = 1;
    if (ac == 0)
        return;
    ctl_forgive(t, ac);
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
    t->result[n % sizeof t->result] = 0;
    s = &t->sent[t->sent_at];
    t->sent_at = (t->sent_at + 1) % SENT_MAX;
    memset(s, 0, sizeof *s);
    s->cmd = n;
    s->ac = ac;
    s->why = why;
    s->file = file;
    gw_copy(s->line, sizeof s->line, why == FOR_NOTHING ? line : name);
    return n;
}

void ctl_say(ctl *t, uint64_t ac, const char *line)
{
    const v2_sbx_aircraft *a = ac != 0 ? sbxc_aircraft(sbw_box(t->w), ac) : NULL;
    const char *at = line;
    char to[16], cmd[V2_SBX_LINE_MAX + 1], err[480];
    int r;
    gw_copy(to, sizeof to, a != NULL ? a->callsign : "");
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
    if (r < 0)
        refused(t, 0, "", err, line);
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
            if (q->kind != V2_SBX_R_OK && q->kind != V2_SBX_R_ERROR)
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
                    refused(t, q->aircraft != 0 ? q->aircraft : s.ac, q->callsign, q->text, s.why == FOR_NOTHING ? s.line : "");
                continue;
            }
            if (s.cmd == 0)
                continue;
            if (s.ac != 0)
                ctl_forgive(t, s.ac);
            if (t->toast_on && t->toast.ac == s.ac)
                t->toast_on = 0; /* it was put right */
            if (s.why == FOR_NOTHING) {
                const sbx_cmd *c = sbx_cmd_find(s.line, strcspn(s.line, " "));
                if (c != NULL && strcmp(c->name, "scenario") == 0) {
                    briefing_of(t, s.line);
                    if (t->desk == DESK_SCENARIOS) /* the aircraft and the briefing are on the map */
                        t->desk = DESK_SHUT;
                } else if (c != NULL && strcmp(c->name, "resume") == 0 && t->desk == DESK_SAVED)
                    t->desk = DESK_SHUT;
            } else
                ctl_fetched(t, &s);
        }
}

void ctl_select(ctl *t, uint64_t ac, int show)
{
    const v2_sbx_aircraft *a;
    if (ac != t->sel) {
        t->hdg[0] = t->alt[0] = t->spd[0] = '\0';
        t->side_y = 0;
    }
    t->sel = ac;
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
    t->hist_at = t->nhist;
    t->offer = 0;
    t->offer_shut = ctl_taxiing(t) || ctl_pushing(t) || (t->sel != 0 && sbn_begins(line)); /* it is clicked on the map, and the list would hang over that */
    t->put = 1;
    sbw_focus(t->w, EDIT_CMD, 0);
}

static int line_is(const ctl *t, const char *cmd, int air)
{
    const v2_sbx_aircraft *a = ctl_sel(t);
    size_t n = strlen(cmd);
    return a != NULL && (air || a->on_ground) && strncmp(t->line, cmd, n) == 0 && (t->line[n] == ' ' || t->line[n] == '\0') &&
           strchr(t->line, ';') == NULL;
}

/* On final it can be told already where to taxi after the landing. */
int ctl_taxiing(const ctl *t) { return line_is(t, "taxi", ctl_sel(t) != NULL && ctl_sel(t)->st == SBX_ST_FINAL); }
int ctl_pushing(const ctl *t) { return line_is(t, "push", 0); }
int ctl_exiting(const ctl *t) { return line_is(t, "exit", 1); }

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

static void send_now(ctl *t)
{
    char line[V2_SBX_LINE_MAX + 1];
    if (t->line[strspn(t->line, " ")] == '\0')
        return;
    gw_copy(line, sizeof line, t->line);
    remember(t, line);
    ctl_write(t, "");
    ctl_say(t, t->sel, line);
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
    int put = t->put;
    t->put = 0;
    if (strcmp(t->line, t->hint_line) == 0 && at == t->hint_cursor && t->seen_gen == t->v->gen)
        return;
    if (strcmp(t->line, t->hint_line) != 0) {
        t->offer = 0;
        if (t->hist_at == t->nhist && !put)
            t->offer_shut = 0;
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

static struct nk_rect offers_at(const ctl *t, struct nk_rect r)
{
    int n = (int)t->hint.n > OFFERS_SHOWN ? OFFERS_SHOWN : (int)t->hint.n;
    float h = OFFER_H * (float)n + (t->hint.more > 0 || (int)t->hint.n > n ? 30.0f : 10.0f), w = r.w - 20.0f < 760.0f ? r.w - 20.0f : 760.0f;
    return nk_rect(r.x + 10.0f, r.y - h + 2.0f, w, h);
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
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    int i, first, shown = (int)t->hint.n > OFFERS_SHOWN ? OFFERS_SHOWN : (int)t->hint.n;
    char z[200];
    float wide = 90.0f;
    first = t->offer >= shown ? t->offer - shown + 1 : 0;
    nk_fill_rect(cv, nk_rect(p.x + 2, p.y + 3, p.w, p.h), 6.0f, nk_rgba(0, 0, 0, 90));
    nk_fill_rect(cv, p, 6.0f, nk_rgb(26, 33, 43));
    nk_stroke_rect(cv, p, 6.0f, 1.0f, nk_rgb(58, 70, 86));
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
        ctl_text(t, r.x + wide, r.y + 5.0f, r.w - wide - 6.0f, t->hint.v[i].note, t->f->f->small, GW_DIM);
    }
    if (t->hint.more > 0 || (int)t->hint.n > shown) {
        int more = (int)(t->hint.more + t->hint.n - (size_t)shown);
        (void)text_snprintf(z, sizeof z, TN(gui_sweatbox_offer_more, more), more);
        ctl_text(t, p.x + 12.0f, p.y + p.h - 20.0f, p.w - 24.0f, z, t->f->f->small, GW_FAINT);
    }
}

/* What the line above the field says: the button under the mouse, else the
 * command that is being written, what comes next in it standing out. */
static void hint_line(ctl *t, struct nk_rect r)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const struct nk_user_font *mono = t->f->f->mono, *thin = t->f->f->small;
    float x = r.x + 12.0f, y = r.y + 5.0f, right = r.x + r.w - 12.0f;
    const sbx_cmd *c = t->hint.cmd;
    char z[80];
    if (t->tip[0] != '\0') {
        const sbx_cmd *b = sbx_cmd_find(t->tip, strcspn(t->tip, " "));
        ctl_text(t, x, y, right - x, t->tip, mono, GW_ACCENT);
        x += gw_text_w(mono, t->tip) + 14.0f;
        if (b != NULL)
            ctl_text(t, x, y, right - x, sbx_cmd_what(b, text_lang_now), thin, GW_DIM);
        return;
    }
    if ((ctl_taxiing(t) || ctl_pushing(t)) && t->planned != 0) {
        if (t->planned < 0) {
            gw_dot(cv, x + 4.0f, y + 7.0f, 3.5f, GW_ERR);
            ctl_text(t, x + 14.0f, y, right - x - 14.0f, t->plan_err, thin, GW_TEXT);
            return;
        }
        if (ctl_pushing(t) || t->plan.note[0] != '\0') {
            const char *what = t->plan.note[0] != '\0' ? t->plan.note : t->plan.todo;
            float keys = gw_text_w(thin, T(gui_sweatbox_control_push_keys)), room = right - x - keys - 14.0f,
                  wide = gw_text_w(thin, what);
            wide = wide < room ? wide : NK_MAX(room, 0.0f);
            ctl_text(t, x, y, wide + 1.0f, what, thin, GW_DIM); /* with a full stop at its end or without: another text beside it */
            ctl_text(t, x + wide + 14.0f, y, keys + 2.0f, T(gui_sweatbox_control_push_keys), thin, GW_FAINT);
            return;
        }
        {
            gm_str s;
            size_t i;
            char big[800], names[SBX_MAX_HOLDS * (SBX_NAME_MAX + 2u) + 1u];
            int feet = (int)(t->plan.length_ft + 0.5);
            gm_str_init(&s, names, sizeof names);
            for (i = 0; i < t->plan.nhold; i++) {
                gm_str_puts(&s, i == 0 ? "" : ", ");
                gm_str_puts(&s, t->plan.hold[i].name);
            }
            gm_str_init(&s, big, sizeof big);
            if (names[0] != '\0')
                gm_str_fmt(&s, T(gui_sweatbox_control_way_holds), feet, names);
            else
                gm_str_fmt(&s, T(gui_sweatbox_control_way), feet);
            gm_str_puts(&s, "  ");
            gm_str_puts(&s, t->points ? T(gui_sweatbox_control_way_keys_points) : T(gui_sweatbox_control_way_keys));
            ctl_text(t, x, y, right - x, big, thin, GW_DIM);
            return;
        }
    }
    if (t->hint.unknown && t->line[0] != '\0') {
        gw_dot(cv, x + 4.0f, y + 7.0f, 3.5f, GW_WARN);
        ctl_text(t, x + 14.0f, y, right - x - 14.0f, T(gui_sweatbox_control_unknown), thin, GW_TEXT);
        return;
    }
    if (c == NULL || t->line[0] == '\0') {
        ctl_text(t, x, y, right - x, t->sel != 0 ? T(gui_sweatbox_control_begin_selected) : T(gui_sweatbox_control_begin), thin, GW_FAINT);
        return;
    }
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

static int key_taken(struct nk_context *ctx, enum nk_keys k)
{
    struct nk_key *q = &ctx->input.keyboard.keys[k];
    if (!nk_input_is_key_pressed(&ctx->input, k))
        return 0;
    q->clicked = 0;
    q->down = nk_false;
    return 1;
}

static void command_line(ctl *t, struct nk_rect r)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const gui_fonts *f = t->f->f;
    float x = r.x + 10.0f, y = r.y + 25.0f, w;
    char who[24], z[16];
    const char *rest;
    int mine = sbx_cmd_address(t->line, z, sizeof z, &rest), here = sbw_focused(t->w) == EDIT_CMD, free_keys = sbw_focused(t->w) == 0;
    struct nk_rect edit;
    nk_flags fl;
    nk_fill_rect(cv, r, 0.0f, GW_PANEL);
    nk_stroke_line(cv, r.x, r.y + 0.5f, r.x + r.w, r.y + 0.5f, 1.0f, GW_LINE);
    /* writing without a field goes here */
    if (free_keys && t->f->live && ctx->input.keyboard.text_len > 0 && ctx->input.keyboard.text[0] != ' ') {
        sbw_focus(t->w, EDIT_CMD, 0);
        here = 1;
    }
    if ((here || free_keys) && t->f->live && !ctx->input.keyboard.keys[NK_KEY_CTRL].down) {
        int open = offers_open(t);
        if (key_taken(ctx, NK_KEY_UP)) {
            if (open)
                t->offer = t->offer > 0 ? t->offer - 1 : 0;
            else
                history(t, -1);
        } else if (key_taken(ctx, NK_KEY_DOWN)) {
            if (open)
                t->offer = t->offer + 1 < (int)t->hint.n ? t->offer + 1 : t->offer;
            else
                history(t, 1);
        }
        if (ctl_taxiing(t) && strcmp(t->line, t->route.line) == 0 && t->route.n > 0 && ctx->current->edit.sel_start == ctx->current->edit.sel_end &&
            ctx->current->edit.cursor == (int)strlen(t->line) && key_taken(ctx, NK_KEY_BACKSPACE))
            (void)ctl_way_back(t); /* what was clicked goes as it came: a place at a time */
        if (key_taken(ctx, NK_KEY_TAB)) {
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
    hint_line(t, nk_rect(r.x, r.y, r.w, 22.0f));
    /* whom it is for */
    gw_copy(who, sizeof who, mine ? z : t->sel_cs[0] ? t->sel_cs : T(gui_sweatbox_control_for_session));
    w = 92.0f;
    nk_fill_rect(cv, nk_rect(x, y, w, 28.0f), 5.0f, mine || t->sel_cs[0] ? GW_ACCENT_DIM : nk_rgb(32, 40, 51));
    ctl_text(t, x + 9.0f, y + 6.0f, w - 14.0f, who, mine || t->sel_cs[0] ? f->bold : f->ui, mine || t->sel_cs[0] ? GW_TEXT : GW_DIM);
    x += w + 6.0f;
    w = r.x + r.w - 10.0f - x - 86.0f;
    edit = nk_rect(x, y, w, 28.0f);
    gw_at(ctx, edit);
    nk_style_push_font(ctx, f->mono);
    fl = sbw_edit(t->f, EDIT_CMD, t->line, (int)sizeof t->line, nk_filter_default,
                  t->sel_cs[0] ? T(gui_sweatbox_control_hint_selected) : T(gui_sweatbox_control_hint), (nk_flags)NK_EDIT_FIELD | (nk_flags)NK_EDIT_SIG_ENTER);
    nk_style_pop_font(ctx);
    if (strcmp(t->line, t->hint_line) != 0 && t->hist_at < t->nhist && strcmp(t->line, t->hist[t->hist_at]) != 0)
        t->hist_at = t->nhist; /* changed: it is a line of its own now */
    if (ctl_button(t, nk_rect(r.x + r.w - 88.0f, y, 78.0f, 28.0f), T(gui_sweatbox_control_send), "",
                   ctl_off_net(t) ? ctl_off_net(t) : t->line[0] == '\0' ? LOOK_WHY(OFF_LINE) : SCT_FIRST) || (fl & NK_EDIT_COMMITED)) {
        ctl_send_line(t);
    }
}

/* ---- the session's bar --------------------------------------------------------------------- */

static void session_bar(ctl *t, struct nk_rect r)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    const v2_sbx_session *s = t->s;
    float x = r.x + 10.0f, y = r.y + 8.0f, right = r.x + r.w - 10.0f, w;
    char z[320], q[24];
    gm_str o;
    int off = ctl_off(t), lost = sbw_net(t->w, NULL) != SBW_ONLINE ? LOOK_WHY(OFF_NET) : 0;
    nk_fill_rect(cv, r, 0.0f, s->paused ? nk_rgb(50, 40, 20) : GW_PANEL);
    nk_stroke_line(cv, r.x, r.y + r.h - 0.5f, r.x + r.w, r.y + r.h - 0.5f, 1.0f, s->paused ? nk_rgb(120, 92, 36) : GW_LINE);
    if (ctl_button(t, nk_rect(x, y, 128.0f, 30.0f), s->paused ? T(gui_sweatbox_control_go_on) : T(gui_sweatbox_control_pause), s->paused ? "un" : "p",
                   (s->paused ? SCT_FIRST : SCT_PLAIN) | LOOK_STAYS | off))
        ctl_say(t, 0, s->paused ? "un" : "p");
    x += 140.0f;
    ctl_time(z, sizeof z, s->elapsed_s);
    gw_text(cv, x, r.y + 13.0f, z, f->title, s->paused ? GW_WARN : GW_TEXT);
    x += 92.0f; /* the same with 10 hours as with none */
    if (s->paused)
        (void)gw_pill(cv, x, r.y + 14.0f, T(gui_sweatbox_control_paused), f->small, GW_WARN, nk_rgb(30, 24, 8));
    x += 66.0f;
    w = 92.0f;
    right -= w;
    if (ctl_button(t, nk_rect(right, y, w, 30.0f), T(gui_sweatbox_control_session), "", (t->desk ? SCT_ON : SCT_PLAIN) | lost))
        t->desk = t->desk ? DESK_SHUT : DESK_SESSIONS;
    w = 72.0f;
    right -= w + 6.0f;
    if (ctl_button(t, nk_rect(right, y, w, 30.0f), T(gui_sweatbox_control_add), "add", (t->side == SIDE_ADD ? SCT_ON : SCT_PLAIN) | lost)) {
        t->side = t->side == SIDE_ADD ? SIDE_AIRCRAFT : SIDE_ADD;
        t->side_y = 0;
    }
    w = r.w > 1100.0f ? 128.0f : 78.0f;
    right -= w + 14.0f;
    if (ctl_button(t, nk_rect(right, y, w, 30.0f), T(gui_sweatbox_control_forward), "skip 60", off))
        ctl_say(t, 0, "skip 60");
    right -= w + 6.0f;
    if (ctl_button(t, nk_rect(right, y, w, 30.0f), T(gui_sweatbox_control_back), "back 60", off ? off : s->rewind_s >= 10u ? 0 : LOOK_WHY(OFF_BACK)))
        ctl_say(t, 0, "back 60");
    right -= 14.0f;
    /* what it is, and how much there was to do */
    ctl_text(t, x, r.y + 7.0f, right - x, s->name, f->bold, GW_TEXT);
    gm_str_init(&o, z, sizeof z);
    gm_str_puts(&o, s->icao[0] ? s->icao : T(gui_sweatbox_control_no_airport));
    gm_str_puts(&o, "   ");
    gm_str_fmt(&o, TN(gui_sweatbox_control_aircraft, t->v->nac), (int)t->v->nac);
    gm_str_puts(&o, "   ");
    gm_str_fmt(&o, TN(gui_sweatbox_control_arrivals, s->arrivals), (int)s->arrivals);
    gm_str_puts(&o, "  ");
    gm_str_fmt(&o, TN(gui_sweatbox_control_departures, s->departures), (int)s->departures);
    if (s->waiting > 0) {
        gm_str_puts(&o, "   ");
        ctl_time(q, sizeof q, s->next_s);
        gm_str_fmt(&o, TN(gui_sweatbox_control_to_come, s->waiting), (int)s->waiting, s->next_s < 600u ? q + 3 : q + 2);
    }
    ctl_text(t, x, r.y + 25.0f, right - x, z, f->small, GW_DIM);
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
    if (t->c == NULL || ctl_nav_open(t) != 0) {
        sbc_free(t->c);
        free(t);
        return NULL;
    }
    t->sel_miss = -1.0;
    t->log_follow = 1;
    t->list_w = slice_to_double(slice_cstr(sbw_conf(w, "control.list")), &v) == 0 && v >= 100.0 && v <= 2000.0 ? (float)v : 320.0f;
    t->log_h = slice_to_double(slice_cstr(sbw_conf(w, "control.log")), &v) == 0 && v >= 50.0 && v <= 2000.0 ? (float)v : 170.0f;
    t->add_weight = 2;
    t->add_engine = 2;
    gw_copy(t->add_miles, sizeof t->add_miles, "8");
    gw_copy(t->add_bearing, sizeof t->add_bearing, "360");
    gw_copy(t->add_alt, sizeof t->add_alt, "2500");
    gw_copy(t->arr_n, sizeof t->arr_n, "5");
    gw_copy(t->arr_nm, sizeof t->arr_nm, "5");
    gw_copy(t->arr_mix, sizeof t->arr_mix, "jjt");
    gw_copy(t->dep_n, sizeof t->dep_n, "5");
    gw_copy(t->dep_mix, sizeof t->dep_mix, "jjt");
    return t;
}

static void ctl_close(void *p)
{
    ctl *t = p;
    int i;
    ctl_nav_close(t);
    sbc_free(t->c);
    sct_list_free(&t->list);
    ctl_way_free(t);
    sbx_route_free(&t->plan);
    for (i = 0; i < t->nhist; i++)
        free(t->hist[i]);
    free(t->brief);
    free(t->up_text);
    free(t->edit_text);
    free(t);
}

static void next_waiting(ctl *t)
{
    size_t i, n = t->v->nac, from = 0;
    for (i = 0; i < n; i++)
        if (t->v->ac[i].session == t->sel)
            from = i + 1u;
    for (i = 0; i < n; i++) {
        const v2_sbx_aircraft *a = &t->v->ac[(from + i) % n];
        if (sct_waits(a) == 2) {
            ctl_select(t, a->session, 1);
            return;
        }
    }
    sbw_say(t->w, SBW_NOTE, T(gui_sweatbox_control_nobody_waits));
}

static void shortcuts(ctl *t)
{
    struct nk_context *ctx = t->f->ctx;
    int cmd = t->f->mods & GK_MOD_CMD;
    switch (t->f->chord) {
    case GK_ESC:
        if (ctl_nav_esc(t)) {
        } else if (offers_open(t))
            t->offer_shut = 1;
        else if (sbw_focused(t->w) > EDIT_CMD)
            sbw_focus(t->w, EDIT_CMD, 0);
        else if (t->line[0] != '\0')
            ctl_write(t, "");
        else if (t->toast_on)
            t->toast_on = 0;
        else if (t->desk)
            t->desk = DESK_SHUT;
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
            t->desk = t->desk ? DESK_SHUT : DESK_SESSIONS;
        break;
    case '0':
        if (cmd)
            sbc_fit_airport(t->c);
        break;
    case '9':
        if (cmd)
            ctl_fit_all(t);
        break;
    case GK_F1 + 1: next_waiting(t); break;
    default: break;
    }
    if (t->f->live && ctx->input.keyboard.keys[NK_KEY_CTRL].down && t->list.n > 0) { /* the next one on the list */
        int by = key_taken(ctx, NK_KEY_DOWN) ? 1 : key_taken(ctx, NK_KEY_UP) ? -1 : 0, at = sct_list_find(&t->list, t->sel),
            n = (int)t->list.n;
        if (by != 0)
            ctl_select(t, t->list.row[at < 0 ? (by > 0 ? 0 : n - 1) : (at + by + n) % n].ac.session, 1);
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
            sbw_conf_set(t->w, t->split == 1 ? "control.list" : "control.log", z);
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
    } else if (t->split == 2) {
        t->log_h = t->split_was - my + t->split_from;
        t->log_h = t->log_h < LOG_MIN ? LOG_MIN : t->log_h > most_log ? most_log : t->log_h;
    }
    nk_fill_rect(cv, nk_rect(list.x + list.w - 1.0f, list.y, 1.0f, list.h), 0.0f, GW_LINE);
    nk_fill_rect(cv, nk_rect(log.x, log.y, log.w, 1.0f), 0.0f, GW_LINE);
    if ((t->split ? t->split : on) == 1)
        nk_fill_rect(cv, nk_rect(list.x + list.w - 2.0f, list.y, 3.0f, list.h), 0.0f, GW_ACCENT);
    if ((t->split ? t->split : on) == 2)
        nk_fill_rect(cv, nk_rect(log.x, log.y - 1.0f, log.w, 3.0f), 0.0f, GW_ACCENT);
}

/* The newest error, over the lower edge of the map, until it is dismissed. */
/* As high as what it says, over the lower edge of the map. */
static struct nk_rect toast_at(const ctl *t, struct nk_rect map)
{
    float w = map.w - 20.0f, h = 46.0f + gw_lines(nk_window_get_canvas(t->f->ctx), t->f->f->ui, t->toast.text, 0, 0, w - 28.0f, GW_TEXT, 0);
    h = h > map.h - 20.0f ? map.h - 20.0f : h;
    return nk_rect(map.x + 10.0f, map.y + map.h - 10.0f - h, w, h);
}

static void toast(ctl *t, struct nk_rect map)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const gui_fonts *f = t->f->f;
    struct nk_rect r = toast_at(t, map), clip = cv->clip;
    float x = r.x + 14.0f, right = r.x + r.w - 10.0f;
    nk_fill_rect(cv, r, 6.0f, nk_rgb(72, 28, 33));
    nk_stroke_rect(cv, r, 6.0f, 1.0f, GW_ERR);
    right -= 30.0f;
    gw_at(ctx, nk_rect(right, r.y + 5.0f, 28.0f, 28.0f));
    if (gw_button_flat(ctx, "x", GW_TEXT))
        t->toast_on = 0;
    if (t->toast.line[0] != '\0') {
        right -= 92.0f;
        if (ctl_button(t, nk_rect(right, r.y + 6.0f, 86.0f, 27.0f), T(gui_sweatbox_control_edit_again), "", SCT_PLAIN)) {
            if (t->toast.ac != 0 && sbxc_aircraft(sbw_box(t->w), t->toast.ac) != NULL)
                ctl_select(t, t->toast.ac, 1);
            ctl_write(t, t->toast.line);
            t->toast_on = 0;
        }
    }
    if (t->toast.who[0] != '\0') {
        gw_text(cv, x, r.y + 9.0f, t->toast.who, f->bold, GW_TEXT);
        x += gw_text_w(f->bold, t->toast.who) + 10.0f;
    }
    ctl_text(t, x, r.y + 11.0f, right - x - 8.0f, t->toast.line[0] ? t->toast.line : T(gui_sweatbox_control_not_done), f->mono, nk_rgb(224, 168, 168));
    nk_push_scissor(cv, r);
    (void)gw_lines(cv, f->ui, t->toast.text, r.x + 14.0f, r.y + 36.0f, r.w - 28.0f, GW_TEXT, 1);
    nk_push_scissor(cv, clip);
}

static void ctl_poll(void *p)
{
    ctl *t = p;
    t->v = sbxc_get(sbw_box(t->w));
    t->s = sbxc_current(sbw_box(t->w));
    news(t);
    ctl_nav_poll(t);
}

static void parts(ctl *t, const sbw_frame *f)
{
    uint32_t gen;
    struct nk_rect a = f->area, list, map, log, side, cmd, pop = {0, 0, 0, 0};
    const struct nk_input *in = &f->ctx->input;
    float most_list, most_log, mid;
    gw_mute m, off;
    int open, lost;
    m.used = off.used = 0;
    t->f = f;
    t->v = sbxc_get(sbw_box(t->w));
    t->s = sbxc_current(sbw_box(t->w));
    t->can = sbw_can_send(t->w) && t->s != NULL && t->s->mine;
    t->apt = sbw_apt(t->w, SBW_APT_SESSION, &gen);
    if (gen != t->apt_gen) {
        t->apt_gen = gen;
        (void)sbc_airport(t->c, t->apt);
        ctl_way_free(t);
        t->plan_line[0] = '\0';
        t->planned = 0;
        t->marks_gen = 0;
    }
    ctl_nav_frame(t);
    if (f->live)
        ctl_edit(t);
    lost = t->s != NULL && (sbw_net(t->w, NULL) != SBW_ONLINE || t->v->state == SBXC_UNKNOWN);
    if (ctl_sel(t) != NULL) {
        gw_copy(t->sel_cs, sizeof t->sel_cs, ctl_sel(t)->callsign);
        t->sel_miss = -1.0;
    } else if (t->sel != 0) { /* after a reconnect or going back in time all of them come again, a moment later */
        if (t->sel_miss < 0.0 || lost || sbw_net(t->w, NULL) != SBW_ONLINE)
            t->sel_miss = f->now;
        if (f->now - t->sel_miss > GONE_S)
            ctl_select(t, 0, 0); /* it is gone: nothing else takes its place */
    }
    gw_copy(t->tip, sizeof t->tip, t->tip_next);
    t->tip_next[0] = '\0';
    buttons_begin(t);
    t->why_next = t->unsaid = 0;
    t->moving = 0;
    if (ctl_nothing(t, a)) {
        t->why = 0;
        return;
    }
    if (lost)
        gw_mute_begin(f->ctx, &off, 1);
    else
        shortcuts(t);
    hints(t);
    ctl_plan(t);
    cmd = nk_rect(a.x, a.y + a.h - CMD_H, a.w, CMD_H);
    mid = a.h - BAR_H - CMD_H;
    if (t->s == NULL) { /* a session is joined or opened first */
        t->desk = t->desk == DESK_SHUT ? DESK_SESSIONS : t->desk;
        t->desk_auto = 1;
        ctl_desk(t, nk_rect(a.x, a.y, a.w, a.h - CMD_H));
        command_line(t, cmd);
        return;
    }
    if (t->desk_auto) { /* joined: to the map, or to what a new session needs first */
        t->desk_auto = 0;
        t->desk = t->s->icao[0] == '\0' && t->s->mine ? DESK_AIRPORTS : DESK_SHUT;
        t->desk_y = 0;
    }
    session_bar(t, nk_rect(a.x, a.y, a.w, BAR_H));
    if (t->desk) {
        ctl_desk(t, nk_rect(a.x, a.y + BAR_H, a.w, mid));
        command_line(t, cmd);
        if (lost) {
            gw_mute_end(f->ctx, &off);
            ctl_lost(t, a);
        }
        return;
    }
    most_list = a.w - SIDE_W - MAP_MIN_W;
    most_list = most_list > LIST_MAX ? LIST_MAX : most_list;
    most_log = mid - MAP_MIN_H;
    list = nk_rect(a.x, a.y + BAR_H, t->list_w > most_list ? most_list : t->list_w < LIST_MIN ? LIST_MIN : t->list_w, mid);
    side = nk_rect(a.x + a.w - SIDE_W, a.y + BAR_H, SIDE_W, mid);
    log = nk_rect(list.x + list.w, 0, a.w - list.w - side.w, t->log_h > most_log ? most_log : t->log_h);
    log.y = a.y + BAR_H + mid - log.h;
    map = nk_rect(log.x, a.y + BAR_H, log.w, mid - log.h);
    open = offers_open(t);
    if (open) { /* what hangs over the other parts takes the mouse there */
        pop = offers_at(t, cmd);
        if (gw_in_rect(pop, in->mouse.pos.x, in->mouse.pos.y))
            gw_mute_begin(f->ctx, &m, 0);
    }
    ctl_poses(t);
    sbc_block(t->c, nk_rect(map.x, map.y, 4.0f, map.h)); /* the edges to drag */
    sbc_block(t->c, nk_rect(map.x, map.y + map.h - 4.0f, map.w, 4.0f));
    if (t->toast_on)
        sbc_block(t->c, toast_at(t, map));
    if (t->brief_open && t->brief != NULL)
        sbc_block(t->c, ctl_briefing_at(t, map));
    edges(t, list, log, most_list, most_log);
    ctl_map(t, map);
    if (t->brief_open && t->brief != NULL)
        ctl_briefing(t, ctl_briefing_at(t, map));
    if (t->toast_on)
        toast(t, map);
    ctl_list(t, nk_rect(list.x, list.y, list.w - 2.0f, list.h));
    ctl_log(t, nk_rect(log.x, log.y + 2.0f, log.w, log.h - 2.0f));
    ctl_side(t, side);
    gw_mute_end(f->ctx, &m);
    command_line(t, cmd);
    if (lost) {
        gw_mute_end(f->ctx, &off);
        ctl_lost(t, a);
    } else if (open && offers_open(t))
        draw_offers(t, pop);
}

static void ctl_frame(void *p, const sbw_frame *f)
{
    ctl *t = p;
    const struct nk_mouse_button *left = &f->ctx->input.mouse.buttons[NK_BUTTON_LEFT];
    const struct nk_rect a = t->why_at, b = t->why_at_next;
    struct nk_command_buffer *cv;
    parts(t, f);
    if (t->why_next != t->why || (t->why && (a.x != b.x || a.y != b.y)) || nk_input_is_mouse_pressed(&f->ctx->input, NK_BUTTON_LEFT))
        t->why_since = f->now;
    t->why = t->why_next;
    t->why_at = t->why_at_next;
    if (t->why == OFF_NOTHING || left->down || f->now - t->why_since < EDK_TIP_S)
        return;
    cv = nk_window_get_canvas(f->ctx);
    nk_push_scissor(cv, f->area);
    edk_card(cv, f->f->small, f->area, t->why_at, text_get(text_lang_now, why_off[t->why]), GW_LINE, 0);
}

static double ctl_next(void *p, double now)
{
    const ctl *t = p;
    double at = t->moving ? now + 1.0 / 60.0 : ctl_nav_busy(t) ? now + 0.1 : t->s != NULL ? now + 0.5 : -1.0;
    if (t->why != OFF_NOTHING && now - t->why_since < EDK_TIP_S && (at < 0.0 || t->why_since + EDK_TIP_S < at))
        at = t->why_since + EDK_TIP_S;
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
    TR(gui_sweatbox_key_ctrl_p), TR(gui_sweatbox_help_control_pause),
    TR(gui_sweatbox_key_ctrl_t), TR(gui_sweatbox_help_control_taxi),
    TR(gui_sweatbox_key_backspace), TR(gui_sweatbox_help_control_back),
    TR(gui_sweatbox_key_shift_click), TR(gui_sweatbox_help_control_point),
    TR(gui_sweatbox_key_ctrl_n_insert), TR(gui_sweatbox_help_control_add),
    TR(gui_sweatbox_key_ctrl_f), TR(gui_sweatbox_help_control_find),
    TR(gui_sweatbox_key_ctrl_d), TR(gui_sweatbox_help_control_desk),
    TR(gui_sweatbox_key_ctrl_g), TR(gui_sweatbox_help_control_look),
    TR(gui_sweatbox_key_ctrl_0_9), TR(gui_sweatbox_help_control_fit),
    NULL};

const sbw_tab sbx_tab_control = {TR(gui_sweatbox_tab_control), ctl_open, ctl_close, ctl_frame, ctl_next, NULL, NULL, NULL, help, ctl_poll, NULL, ctl_named, ctl_nav_drop};

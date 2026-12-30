/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The IFR clearance of the aircraft selected: a button in its panel while it has none, a line that says what it is cleared for as soon
 * as it has one, and the form behind both. The form has the place of the numbers and buttons while it is open. It is filled in while
 * the controller speaks: Tab goes from field to field in the order in which a clearance is spoken, Enter gives it, Esc closes it, and
 * what was begun for an aircraft is kept. Below, what the aircraft will do and how the instructor reads it back. The texts of the form
 * and the command that is made of them: sbxclear.h. */
#include "gui/ui_sbxact.h"
#include "gui/ui_sbxnav.h"

#include <string.h>

#include "gui/model.h"

#define FIELD_H 43.0f        /* with its label */
#define BOX_H 27.0f          /* without */
#define BUTTON_H 30.0f
#define QUIET_H 20.0f
#define ROW_H 26.0f          /* of the list of SIDs */
#define ROWS 8
#define ANSWER_S 4.0         /* so long what was sent stays, until the server has it */
#define SIDS 160

static int over(const ctl *t, struct nk_rect r)
{
    const struct nk_input *in = &t->f->ctx->input;
    return t->f->live && gw_in_rect(r, in->mouse.pos.x, in->mouse.pos.y);
}

/* ---- what was begun ------------------------------------------------------------------------------ */

static ctl_clearing *draft_of(const ctl *t, uint64_t ac)
{
    int i;
    for (i = 0; i < DRAFTS; i++)
        if (t->act->clearing[i].ac == ac && ac != 0)
            return &t->act->clearing[i];
    return NULL;
}

/* A new one takes the place of the one that was used longest ago. */
static ctl_clearing *begin(ctl *t, uint64_t ac)
{
    ctl_clearing *d = &t->act->clearing[0];
    int i;
    for (i = 1; i < DRAFTS; i++)
        if (d->ac != 0 && (t->act->clearing[i].ac == 0 || t->act->clearing[i].used < d->used))
            d = &t->act->clearing[i];
    memset(d, 0, sizeof *d);
    d->ac = ac;
    return d;
}

static int ours(int id) { return id >= EDIT_CLEARANCE && id < EDIT_CLEARANCE + SCL_FIELDS; }

static void close_it(ctl *t, ctl_clearing *d)
{
    d->open = d->list = 0;
    if (ours(sbw_focused(t->w)))
        sbw_focus(t->w, 0, 0); /* what is typed now is a command again */
}

static void look(const ctl *t, const v2_sbx_aircraft *a, scl_seen *s)
{
    s->a = a;
    s->f = a->fms != 0 ? sbxc_fms(sbw_box(t->w), a->session) : NULL;
    s->here = t->s != NULL ? t->s->icao : "";
    s->set = t->nav->set;
    s->no_data = t->s != NULL && !sbxc_has_nav(t->s);
    s->trans_ft = t->nav->set != NULL ? sbn_trans_ft(t->nav->set, scl_airport(s)) : sbx_clr_trans_ft(scl_airport(s));
}

int ctl_clear_open(const ctl *t, uint64_t ac)
{
    const ctl_clearing *d = draft_of(t, ac);
    const v2_sbx_aircraft *a = sbxc_aircraft(sbw_box(t->w), ac);
    return d != NULL && d->open && a != NULL && scl_may(a);
}

void ctl_clear_begin(ctl *t, uint64_t ac)
{
    const v2_sbx_aircraft *a;
    ctl_clearing *d;
    scl_seen s;
    if (ac != t->sel)
        ctl_select(t, ac, 1);
    a = ctl_sel(t);
    if (a == NULL)
        return;
    t->side = SIDE_AIRCRAFT;
    if (ctl_off(t) || !scl_may(a)) {
        sbw_say(t->w, SBW_NOTE, ctl_off(t) ? ctl_reason(ctl_off(t)) : a->clearance == V2_SBX_CLR_OLD ? T(gui_sweatbox_clearance_old_server) : T(gui_sweatbox_clearance_not_now));
        return;
    }
    d = draft_of(t, ac);
    if (d == NULL || d->sent > 0.0) {
        look(t, a, &s);
        if (d == NULL)
            d = begin(t, ac);
        scl_of(&s, &d->was);
        d->now = d->was;
        d->sent = 0.0;
        d->more = d->now.no_alts[0] != '\0' || d->now.no_speeds[0] != '\0';
    }
    d->open = 1;
    d->list = 0;
    d->used = t->now;
    sbw_focus(t->w, EDIT_CLEARANCE + SCL_ALTITUDE, 1);
}

int ctl_clear_esc(ctl *t)
{
    ctl_clearing *d = draft_of(t, t->sel);
    if (d == NULL || !d->open || t->side != SIDE_AIRCRAFT || (!ours(sbw_focused(t->w)) && sbw_focused(t->w) != 0))
        return 0;
    if (d->list)
        d->list = 0;
    else
        close_it(t, d);
    return 1;
}

void ctl_clear_shut(ctl *t)
{
    ctl_clearing *d = draft_of(t, t->sel);
    if (d != NULL && d->open)
        close_it(t, d);
}

int ctl_clear_refused(ctl *t, uint64_t ac, const char *line)
{
    ctl_clearing *d = draft_of(t, ac);
    if (d == NULL || d->sent <= 0.0 || strcmp(d->line, line) != 0)
        return 0;
    d->sent = 0.0;
    d->open = 1; /* it is there again, to be corrected */
    if (ac == t->sel && sbw_focused(t->w) == 0)
        sbw_focus(t->w, EDIT_CLEARANCE + SCL_ALTITUDE, 1);
    return 1;
}

/* What nobody has changed is as the server says it now; and one that was sent is over when the server has it. */
static void keep_up(ctl *t, ctl_clearing *d, const scl_seen *s)
{
    scl_form is;
    if (d->sent > 0.0) {
        if (strcmp(d->clr, s->a->clr) != 0 || t->now - d->sent > ANSWER_S || t->now < d->sent)
            memset(d, 0, sizeof *d);
        return;
    }
    scl_of(s, &is);
    if (scl_same(&is, &d->was))
        return;
    scl_follow(&d->now, &d->was, &is);
    d->was = is;
}

/* ---- the SIDs of its runway --------------------------------------------------------------------------- */

typedef struct {
    char id[16];             /* "LUMI1A", "LUMI1A.LUMIX" */
    const char *way;         /* behind the '.', or NULL */
} sid_row;

static int sids(const ctl *t, const scl_seen *s, const scl_form *f, sid_row *out)
{
    static sbn_proc proc[NAV_PROCS];
    static char way[32][8];
    const char *apt = scl_airport(s), *rw = scl_runway(f, s);
    char runway[SBX_NAME_MAX + 1];
    size_t i, k, n, ways;
    int rows = 0;
    if (t->nav->set == NULL)
        return 0;
    gw_copy(runway, sizeof runway, rw);
    gw_upper(runway);
    n = sbn_procs(t->nav->set, apt, SBX_NP_SID, runway, proc, NAV_PROCS);
    for (i = 0; i < n && rows < SIDS; i++) {
        gw_copy(out[rows].id, sizeof out[rows].id, proc[i].id);
        out[rows++].way = NULL;
        ways = sbn_transitions(t->nav->set, apt, SBX_NP_SID, proc[i].id, way, 32);
        for (k = 0; k < ways && rows < SIDS; k++) {
            gm_str z;
            gm_str_init(&z, out[rows].id, sizeof out[rows].id);
            gm_str_puts(&z, proc[i].id);
            gm_str_puts(&z, ".");
            gm_str_puts(&z, way[k]);
            out[rows].way = out[rows].id + strlen(proc[i].id) + 1u;
            rows++;
        }
    }
    return rows;
}

static int same_sid(const char *a, const char *b)
{
    char x[16], y[16];
    gw_copy(x, sizeof x, a);
    gw_copy(y, sizeof y, b);
    gw_upper(x);
    gw_upper(y);
    return strcmp(x, y) == 0;
}

/* The next one up or down, in the field. */
static void next_sid(ctl *t, const scl_seen *s, scl_form *f, int by)
{
    static sid_row row[SIDS];
    int n = sids(t, s, f, row), i, at = -1;
    for (i = 0; i < n; i++)
        at = same_sid(row[i].id, f->departure[SCL_SID]) ? i : at;
    if (n == 0)
        return;
    at = at < 0 ? (by > 0 ? 0 : n - 1) : (at + by + n) % n;
    f->by = SCL_SID;
    gw_copy(f->departure[SCL_SID], sizeof f->departure[SCL_SID], row[at].id);
}

static void hang(ctl *t, const scl_seen *s, ctl_clearing *d, struct nk_rect at, float most)
{
    static sid_row row[SIDS];
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    struct nk_style_button b = ctx->style.button;
    struct nk_rect o, body;
    struct nk_vec2 p;
    float w, tall;
    int i, n = sids(t, s, &d->now, row);
    tall = ROW_H * (float)(n > 0 ? n : 1);
    o = nk_rect(at.x, at.y + at.h + 3.0f, at.w, (tall < ROW_H * (float)ROWS ? tall : ROW_H * (float)ROWS) + 8.0f);
    o.h = o.y + o.h > most ? most - o.y : o.h;
    if (t->act->clear_over.w > 0.0f && nk_input_is_mouse_pressed(&ctx->input, NK_BUTTON_LEFT) && !gw_in_rect(o, ctx->input.mouse.pos.x, ctx->input.mouse.pos.y)) {
        d->list = 0; /* a press beside it */
        return;
    }
    t->act->clear_over = o;
    ctl_card(cv, o);
    body = nk_rect(o.x + 1.0f, o.y + 4.0f, o.w - 2.0f, o.h - 8.0f);
    if (n == 0) {
        ctl_text(t, o.x + 13.0f, body.y + 5.0f, o.w - 26.0f, T(gui_sweatbox_plan_no_procedures), t->f->f->small, GW_DIM);
        return;
    }
    if (!ctl_scroll_begin(t, "sbx-clear-sids", body, &t->act->clear_x, &t->act->clear_y, tall, GW_CARD, &p, &w))
        return;
    b.normal = nk_style_item_color(GW_CARD);
    b.hover = b.active = nk_style_item_color(GW_HOVER);
    b.border = 0.0f;
    b.rounding = 4.0f;
    for (i = 0; i < n; i++) {
        struct nk_rect k = nk_rect(p.x + 5.0f, p.y + ROW_H * (float)i, w - 10.0f, ROW_H);
        int on = same_sid(row[i].id, d->now.departure[SCL_SID]);
        if (k.y + k.h < body.y || k.y > body.y + body.h)
            continue;
        gw_at(ctx, k);
        if (nk_button_label_styled(ctx, &b, "")) {
            d->now.by = SCL_SID;
            gw_copy(d->now.departure[SCL_SID], sizeof d->now.departure[SCL_SID], row[i].id);
            d->list = 0;
        }
        ctl_text(t, k.x + (row[i].way != NULL ? 24.0f : 8.0f), k.y + 5.0f, k.w - 30.0f, row[i].way != NULL ? row[i].way : row[i].id, t->f->f->ui,
                 on ? GW_ACCENT : row[i].way != NULL ? GW_DIM : GW_TEXT);
    }
    ctl_scroll_end(t);
}

/* ---- the form -------------------------------------------------------------------------------------------- */

typedef struct {
    ctl *t;
    ctl_clearing *d;
    int bad;                 /* the field that is no part of a clearance, -1 */
    int enter;
} drawing;

/* A field; label NULL: its hint says what it is. */
static void field(drawing *q, int which, struct nk_rect r, const char *label, const char *hint)
{
    ctl *t = q->t;
    struct nk_context *ctx = t->f->ctx;
    struct nk_color was = ctx->style.edit.border_color;
    size_t cap;
    char *text = scl_text(&q->d->now, which, &cap);
    int id = EDIT_CLEARANCE + which;
    nk_flags fl;
    ctx->style.edit.border_color = q->bad == which ? GW_ERR : sbw_focused(t->w) == id ? GW_ACCENT : was;
    if (label != NULL)
        fl = ctl_number(t, id, r, label, text, (int)cap, hint, 0);
    else {
        gw_at(ctx, r);
        fl = sbw_edit(t->f, id, text, (int)cap, nk_filter_ascii, hint, (nk_flags)NK_EDIT_FIELD | (nk_flags)NK_EDIT_SIG_ENTER);
    }
    ctx->style.edit.border_color = was;
    gw_upper(text);
    ctl_count(t, 1);
    q->enter |= (fl & NK_EDIT_COMMITED) != 0;
}

/* Is it on the screen now? */
static int shown(const ctl_clearing *d, int which)
{
    if (which == SCL_UNTIL)
        return d->now.to[strspn(d->now.to, " ")] != '\0';
    if (which == SCL_NO_ALTS)
        return d->more && scl_up(&d->now) == SCL_VIA;
    if (which == SCL_NO_SPEEDS)
        return d->more && scl_by(&d->now) == SCL_SID && scl_up(&d->now) != SCL_UNRESTRICTED;
    return 1;
}

/* The order of the fields, which is the one in which a clearance is spoken: with ICAO's words the code comes right after the altitude,
 * in the USA at the end. The six from the altitude on are two rows. */
static const signed char ORDER[2][SCL_FIELDS] = {
    /* SBX_CLR_ICAO */ {SCL_TO, SCL_UNTIL, SCL_RUNWAY, SCL_DEPARTURE, SCL_ROUTE, SCL_ALTITUDE, SCL_SQUAWK, SCL_EXPECT, SCL_MINUTES, SCL_FREQUENCY, SCL_NO_ALTS, SCL_NO_SPEEDS},
    /* SBX_CLR_US */ {SCL_TO, SCL_UNTIL, SCL_RUNWAY, SCL_DEPARTURE, SCL_ROUTE, SCL_ALTITUDE, SCL_EXPECT, SCL_MINUTES, SCL_FREQUENCY, SCL_SQUAWK, SCL_NO_ALTS, SCL_NO_SPEEDS}};

/* Tab, Enter and the arrows, before the fields see them. */
static void keys(drawing *q, const scl_seen *s, const signed char *order)
{
    struct nk_context *ctx = q->t->f->ctx;
    int which = sbw_focused(q->t->w) - EDIT_CLEARANCE, by, at = 0;
    if (which < 0 || which >= SCL_FIELDS || !q->t->f->live)
        return;
    q->d->used = q->t->now;
    q->enter = ctl_key_taken(ctx, NK_KEY_ENTER);
    if (ctl_key_taken(ctx, NK_KEY_TAB)) {
        int on = ctx->input.keyboard.keys[NK_KEY_SHIFT].down ? SCL_FIELDS - 1 : 1;
        while (order[at] != which)
            at++;
        do
            at = (at + on) % SCL_FIELDS;
        while (!shown(q->d, order[at]));
        sbw_focus(q->t->w, EDIT_CLEARANCE + order[at], 1);
        return;
    }
    if (which != SCL_DEPARTURE && which != SCL_ALTITUDE)
        return;
    if (ctx->input.keyboard.keys[NK_KEY_CTRL].down) /* the next aircraft on the list */
        return;
    by = ctl_key_taken(ctx, NK_KEY_UP) ? 1 : ctl_key_taken(ctx, NK_KEY_DOWN) ? -1 : 0;
    if (by == 0)
        return;
    if (which == SCL_ALTITUDE)
        scl_step(&q->d->now, s, by);
    else
        next_sid(q->t, s, &q->d->now, -by);
    sbw_focus(q->t->w, EDIT_CLEARANCE + which, 0);
}

/* The labels of the six from the altitude on. */
static const text_ref NAME[SCL_FIELDS] = {
    [SCL_ALTITUDE] = TR(gui_sweatbox_clearance_altitude), [SCL_SQUAWK] = TR(gui_sweatbox_clearance_squawk),
    [SCL_EXPECT] = TR(gui_sweatbox_clearance_expect), [SCL_MINUTES] = TR(gui_sweatbox_clearance_minutes),
    [SCL_FREQUENCY] = TR(gui_sweatbox_clearance_frequency),
};

static void wheel(ctl *t, const scl_seen *s, ctl_clearing *d, struct nk_rect r)
{
    struct nk_vec2 *by = &t->f->ctx->input.mouse.scroll_delta;
    if (!over(t, r) || !(by->y > 0.0f || by->y < 0.0f))
        return;
    scl_step(&d->now, s, by->y > 0.0f ? 1 : -1);
    by->y = 0.0f;
}

/* Choices in a row, none of them on while nobody has said it. */
static int choose(ctl *t, float x, float y, float w, const char *a, const char *b, const char *c, int on)
{
    const char *name[3];
    name[0] = a;
    name[1] = b;
    name[2] = c;
    ctl_count(t, 3);
    (void)ctl_choices(t, x, y, w, name, 3, &on);
    return on;
}

/* The departure: a field, and at its end what the list of SIDs hangs from. */
static struct nk_rect departure(drawing *q, float x, float y, float w)
{
    ctl *t = q->t;
    ctl_clearing *d = q->d;
    int by = scl_by(&d->now), list = t->nav->set != NULL && by != SCL_VECTORS && by != SCL_DIRECT;
    struct nk_rect r = nk_rect(x, y, list ? w - BOX_H - CTL_GAP : w, BOX_H), k = nk_rect(x + w - BOX_H, y, BOX_H, BOX_H);
    field(q, SCL_DEPARTURE, r, NULL, d->now.by == SCL_VECTORS ? T(gui_sweatbox_clearance_vectors_none) : d->now.by == SCL_DIRECT ? T(gui_sweatbox_clearance_direct_none) : T(gui_sweatbox_clearance_sid_none));
    if (!list) {
        d->list = 0;
        return nk_rect(x, y, w, BOX_H);
    }
    ctl_count(t, 1);
    if (ctl_button(t, k, "", "", (d->list ? SCT_ON : SCT_PLAIN) | LOOK_QUIET | LOOK_STAYS)) {
        d->list = !d->list;
        t->act->clear_y = 0;
        t->act->clear_over = nk_rect(0, 0, 0, 0);
    }
    ctl_arrow(nk_window_get_canvas(t->f->ctx), k.x + BOX_H / 2.0f, y + BOX_H / 2.0f, d->list ? 1 : 0, GW_DIM);
    return nk_rect(x, y, w, BOX_H);
}

/* A quiet line with more behind it, or something else to press that is only words. */
static int quiet(ctl *t, struct nk_rect r, const char *z, struct nk_color c, int arrow)
{
    const struct nk_user_font *q = t->f->f->small;
    struct nk_style_button b = t->f->ctx->style.button;
    b.normal = b.hover = b.active = nk_style_item_color(nk_rgba(0, 0, 0, 0));
    b.border = 0.0f;
    ctl_count(t, 1);
    gw_at(t->f->ctx, r);
    ctl_text(t, r.x + 1.0f, r.y + (r.h - q->height) / 2.0f, r.w, z, q, over(t, r) ? GW_TEXT : c);
    if (arrow >= 0)
        ctl_arrow(nk_window_get_canvas(t->f->ctx), r.x + gw_text_w(q, z) + 9.0f, r.y + r.h / 2.0f + 1.0f, arrow, c);
    return nk_button_label_styled(t->f->ctx, &b, "");
}

/* A code that nobody has, and that no controller has entered for somebody. */
static void free_code(ctl *t, scl_form *f)
{
    static int used[2u * CTL_POSES];
    size_t i, n = 0;
    gm_str z;
    for (i = 0; i < t->v->nac && n + 2u <= sizeof used / sizeof used[0]; i++) {
        used[n++] = (int)t->v->ac[i].squawk;
        used[n++] = (int)t->v->ac[i].atc_squawk;
    }
    gm_str_init(&z, f->squawk, sizeof f->squawk);
    gm_str_zpad(&z, (uint64_t)sbx_code_free(used, n, ++t->act->clear_seed + (t->s != NULL ? t->s->elapsed_s : 0u)), 4);
}

static int words_of(const ctl *t, const scl_seen *s)
{
    const char *z = sbw_conf(t->w, "clearance.words"); /* what somebody chose, else as at the airport */
    return strcmp(z, "us") == 0 ? SBX_CLR_US : strcmp(z, "icao") == 0 ? SBX_CLR_ICAO : sbx_clr_words(scl_airport(s));
}

/* One below the other, as far as there is room: what the aircraft does with it, and how the instructor reads it back. */
static float comes(ctl *t, const scl_seen *s, const ctl_clearing *d, const sbx_clearance *says, int words, float x, float y, float w, float room)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const struct nk_user_font *f = t->f->f->small;
    char z[600], line[2][700] = {"", ""};
    float y0 = y, h;
    sbx_clearance all;
    int i, first = s->a->clr[0] == '\0' && s->a->on_ground;
    scl_does(&d->now, s, line[0], sizeof line[0]);
    if (says->has == 0 && sbx_clr_read(s->a->clr, &all, NULL) == 0) /* nothing is changed: all of what it is cleared for, once more */
        says = &all;
    sbx_clr_say(text_lang_now, says, words, s->trans_ft, first ? s->a->arr : "", first, d->now.by == SBX_CLR_BY_SID, z, sizeof z);
    if (z[0] != '\0' && (s->a->on_ground || line[0][0] != '\0' || says->alt.ft == 0)) /* "climb to" would be wrong for one that has to descend */
        (void)text_snprintf(line[1], sizeof line[1], T(gui_sweatbox_clearance_reads_back), z);
    for (i = 0; i < 2; i++) {
        h = line[i][0] == '\0' ? 0.0f : gw_lines(cv, f, line[i], x, y, w, GW_TEXT, 0);
        if (i == 0 && line[1][0] != '\0') { /* the second one is needed more */
            float then = gw_lines(cv, f, line[1], x, y, w, GW_TEXT, 0);
            if (then <= room && then + h + 5.0f > room)
                continue;
        }
        if (h <= 0.0f || y - y0 + h > room)
            continue;
        (void)gw_lines(cv, f, line[i], x, y, w, i == 0 ? GW_DIM : GW_TEXT, 1);
        y += h + 5.0f;
    }
    return y - y0;
}

static void give(ctl *t, ctl_clearing *d, const scl_seen *s, int rc, const char *line, int which)
{
    if (rc == SCL_NOTHING) { /* it is cleared for that */
        close_it(t, d);
        return;
    }
    if (rc == SCL_WRONG) {
        d->tried = 1;
        sbw_focus(t->w, EDIT_CLEARANCE + which, 1);
        return;
    }
    if (ctl_off(t))
        return;
    gw_copy(d->line, sizeof d->line, line);
    gw_copy(d->clr, sizeof d->clr, s->a->clr);
    d->sent = t->now;
    ctl_say(t, d->ac, line);
    close_it(t, d);
}

float ctl_clear_form(ctl *t, const v2_sbx_aircraft *a, float x, float y, float w, float room)
{
    ctl_clearing *d = draft_of(t, a->session);
    const float third = (w - 2.0f * CTL_GAP) / 3.0f, half = (w - CTL_GAP) / 2.0f, col = third + CTL_GAP;
    struct nk_context *ctx = t->f->ctx;
    struct nk_rect hung;
    drawing q;
    scl_seen s;
    scl_form was;
    sbx_clearance says;
    sbx_clr_bad bad;
    char line[SBX_LINE_MAX + 1u], z[120], hint[24];
    gm_str g;
    float y0 = y, right;
    int rc, which, by, up, i, words;
    gw_mute m;
    if (d == NULL)
        return 0.0f;
    look(t, a, &s);
    words = words_of(t, &s);
    keep_up(t, d, &s);
    q.t = t;
    q.d = d;
    q.enter = 0;
    if (!d->list)
        keys(&q, &s, ORDER[words]);
    was = d->now;
    rc = scl_line(&d->now, &d->was, &s, line, sizeof line, &says, &bad, &which);
    q.bad = rc == SCL_WRONG && (d->tried || sbw_focused(t->w) != EDIT_CLEARANCE + which) ? which : -1; /* not while it is typed */
    m.used = 0;
    if (d->list && gw_in_rect(t->act->clear_over, ctx->input.mouse.pos.x, ctx->input.mouse.pos.y))
        gw_mute_begin(ctx, &m, 0); /* it hangs over them */
    /* how far, and from where */
    if (shown(d, SCL_UNTIL)) {
        field(&q, SCL_TO, nk_rect(x, y, third, FIELD_H), T(gui_sweatbox_clearance_to), a->arr);
        field(&q, SCL_UNTIL, nk_rect(x + col, y, third, FIELD_H), T(gui_sweatbox_clearance_until), T(gui_sweatbox_clearance_until_none));
    } else
        field(&q, SCL_TO, nk_rect(x, y, third + col, FIELD_H), T(gui_sweatbox_clearance_to), a->arr);
    field(&q, SCL_RUNWAY, nk_rect(x + 2.0f * col, y, third, FIELD_H), T(gui_sweatbox_clearance_runway), a->on_ground ? scl_runway(&d->now, &s) : "");
    y += FIELD_H + CTL_GAP;
    /* which way */
    by = scl_by(&d->now);
    up = choose(t, x, y, w, T(gui_sweatbox_clearance_by_sid), T(gui_sweatbox_clearance_by_vectors), T(gui_sweatbox_clearance_by_direct), by);
    if (up != by) {
        d->now.by = up;
        sbw_focus(t->w, EDIT_CLEARANCE + SCL_DEPARTURE, 1);
    }
    y += CTL_STEP;
    hung = departure(&q, x, y, w);
    y += CTL_STEP;
    field(&q, SCL_ROUTE, nk_rect(x, y, w, BOX_H), NULL, T(gui_sweatbox_clearance_route_none));
    y += CTL_STEP;
    /* how high */
    by = scl_up(&d->now);
    up = choose(t, x, y, w, T(gui_sweatbox_clearance_via), T(gui_sweatbox_clearance_maintain), T(gui_sweatbox_clearance_unrestricted), by);
    if (up != by) {
        d->now.up = up;
        if (up == SCL_VIA && scl_by(&d->now) != SCL_SID) { /* then it needs one */
            d->now.by = SCL_SID;
            sbw_focus(t->w, EDIT_CLEARANCE + SCL_DEPARTURE, 1);
        } else
            sbw_focus(t->w, EDIT_CLEARANCE + SCL_ALTITUDE, 1);
    }
    y += CTL_STEP;
    for (i = 0; i < 6; i++) {
        struct nk_rect r = nk_rect(x + col * (float)(i % 3), y + (FIELD_H + CTL_GAP) * (float)(i / 3), third, FIELD_H);
        which = i == (words == SBX_CLR_US ? 5 : 2) ? -1 : ORDER[words][SCL_ALTITUDE + i - (words != SBX_CLR_US && i > 2)];
        gm_str_init(&g, hint, sizeof hint);
        if (which < 0) { /* beside the code */
            ctl_count(t, 1);
            if (ctl_button(t, nk_rect(r.x, r.y + FIELD_H - BOX_H, third, BOX_H), T(gui_sweatbox_clearance_free_code), "", SCT_PLAIN | LOOK_QUIET | LOOK_SMALL | LOOK_STAYS)) {
                free_code(t, &d->now);
                sbw_focus(t->w, EDIT_CLEARANCE + SCL_SQUAWK, 0);
            }
            continue;
        }
        if (which == SCL_ALTITUDE) {
            wheel(t, &s, d, r);
            if (scl_up(&d->now) == SCL_VIA && a->sid_top > 0)
                gm_str_u64(&g, a->sid_top);
        } else if (which == SCL_EXPECT && d->now.minutes[0] != '\0' && a->cruise_ft > 0) { /* what the minutes alone say */
            gm_str_puts(&g, a->cruise_ft >= 10000u ? "FL" : "");
            gm_str_u64(&g, a->cruise_ft >= 10000u ? a->cruise_ft / 100u : a->cruise_ft);
        }
        field(&q, which, r, text_get(text_lang_now, NAME[which]), hint);
    }
    y += 2.0f * (FIELD_H + CTL_GAP) - 3.0f;
    /* two quiet things: what the SID no longer says; and whose words these are */
    if (scl_by(&d->now) == SCL_SID && scl_up(&d->now) != SCL_UNRESTRICTED &&
        quiet(t, nk_rect(x, y, gw_text_w(t->f->f->small, T(gui_sweatbox_clearance_cancel)) + 16.0f, QUIET_H), T(gui_sweatbox_clearance_cancel), GW_FAINT, d->more ? 0 : 2)) {
        d->more = !d->more;
        if (d->more)
            sbw_focus(t->w, EDIT_CLEARANCE + (scl_up(&d->now) == SCL_VIA ? SCL_NO_ALTS : SCL_NO_SPEEDS), 1);
    }
    for (i = 0, right = x + w; i < 2; i++) {
        const char *name = i == 0 ? T(gui_sweatbox_clearance_words_us) : T(gui_sweatbox_clearance_words_icao);
        const int is = i == 0 ? SBX_CLR_US : SBX_CLR_ICAO;
        right -= gw_text_w(t->f->f->small, name) + 2.0f;
        if (quiet(t, nk_rect(right, y, gw_text_w(t->f->f->small, name) + 2.0f, QUIET_H), name, words == is ? GW_TEXT : GW_FAINT, -1) && words != is) {
            sbw_conf_set(t->w, "clearance.words", is == SBX_CLR_US ? "us" : "icao");
            words = is;
        }
        right -= 10.0f;
    }
    y += QUIET_H + 3.0f;
    if (shown(d, SCL_NO_ALTS))
        field(&q, SCL_NO_ALTS, nk_rect(x, y, half, FIELD_H), T(gui_sweatbox_clearance_no_altitudes), T(gui_sweatbox_clearance_cancel_none));
    if (shown(d, SCL_NO_SPEEDS)) {
        field(&q, SCL_NO_SPEEDS, nk_rect(shown(d, SCL_NO_ALTS) ? x + half + CTL_GAP : x, y, shown(d, SCL_NO_ALTS) ? half : w, FIELD_H), T(gui_sweatbox_clearance_no_speeds), T(gui_sweatbox_clearance_cancel_none));
        y += FIELD_H + CTL_GAP;
    }
    if (!scl_same(&was, &d->now)) { /* what was wrong with it, or why it was refused, is over */
        d->tried = 0;
        ctl_forgive(t, a->session);
    }
    rc = scl_line(&d->now, &d->was, &s, line, sizeof line, &says, &bad, &which);
    ctl_count(t, 2);
    if (ctl_button(t, nk_rect(x, y, half, BUTTON_H), a->clr[0] != '\0' ? T(gui_sweatbox_clearance_amend) : T(gui_sweatbox_clearance_give), line,
                   (ctl_off(t) ? ctl_off(t) : rc == SCL_WRONG ? LOOK_WHY(OFF_CLEARANCE) : rc == SCL_NOTHING ? LOOK_WHY(OFF_CLEARED) : SCT_FIRST) | LOOK_QUIET | LOOK_STAYS))
        q.enter = 1;
    if (ctl_button(t, nk_rect(x + half + CTL_GAP, y, half, BUTTON_H), T(gui_sweatbox_clearance_close), "", SCT_PLAIN | LOOK_QUIET | LOOK_STAYS)) {
        q.enter = 0;
        close_it(t, d);
    }
    y += BUTTON_H + CTL_GAP;
    {
        char entered[80];
        scl_differs(&d->now, &s, entered, sizeof entered);
        if (entered[0] != '\0') {
            (void)text_snprintf(z, sizeof z, T(gui_sweatbox_clearance_differs), entered);
            if (quiet(t, nk_rect(x - 1.0f, y - 2.0f, w, QUIET_H), z, GW_WARN, -1))
                scl_take(&d->now, &s);
            y += QUIET_H;
        }
    }
    if (rc == SCL_WRONG && q.bad == which) {
        char why[300];
        sbx_clr_why(text_lang_now, &bad, why, sizeof why);
        y += gw_lines(nk_window_get_canvas(ctx), t->f->f->small, why, x, y, w, GW_ERR, 1) + 5.0f;
    } else if (rc != SCL_WRONG)
        y += comes(t, &s, d, &says, words, x, y, w, y0 + room - y);
    gw_mute_end(ctx, &m);
    if (q.enter)
        give(t, d, &s, rc, line, which);
    if (d->list)
        hang(t, &s, d, hung, y0 + room);
    return y - y0;
}

/* ---- while it is closed ---------------------------------------------------------------------------------------- */

/* As high as a button, whatever it is, so that nothing below moves when the clearance is given. */
float ctl_clear_row(ctl *t, const v2_sbx_aircraft *a, float x, float y, float w)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const struct nk_user_font *f = t->f->f->small;
    struct nk_rect r = nk_rect(x, y, w, BUTTON_H);
    ctl_clearing *d = draft_of(t, a->session);
    struct nk_style_button b = t->f->ctx->style.button;
    char z[200], line[300], entered[80], cut[300];
    sbx_clearance c;
    scl_form is;
    scl_seen s;
    struct nk_color col;
    float wide;
    look(t, a, &s);
    if (d != NULL)
        keep_up(t, d, &s);
    if (!a->on_ground)
        return 0.0f;
    if (a->clearance == V2_SBX_CLR_WAITS) {
        ctl_count(t, 1);
        if (ctl_button(t, r, T(gui_sweatbox_clearance_open), "clr", SCT_PLAIN | LOOK_QUIET | LOOK_ASK | ctl_off(t)))
            ctl_clear_begin(t, a->session);
        return BUTTON_H + CTL_GAP;
    }
    if (a->clearance != V2_SBX_CLR_GIVEN || sbx_clr_read(a->clr, &c, NULL) != 0)
        return 0.0f;
    sbx_clr_short(text_lang_now, &c, s.trans_ft, z, sizeof z);
    (void)text_snprintf(line, sizeof line, T(gui_sweatbox_clearance_cleared), z);
    scl_of(&s, &is);
    scl_differs(&is, &s, entered, sizeof entered);
    b.normal = b.active = b.hover = nk_style_item_color(nk_rgba(0, 0, 0, 0));
    b.border = 0.0f;
    ctl_count(t, 1);
    gw_at(t->f->ctx, r);
    if (nk_button_label_styled(t->f->ctx, &b, ""))
        ctl_clear_begin(t, a->session);
    if (over(t, r))
        ctl_tip(t, r, a->clr);
    col = over(t, r) ? GW_TEXT : GW_DIM;
    if (entered[0] == '\0' && gw_lines(cv, f, line, x, y, w - 14.0f, col, 0) > f->height * 1.7f) { /* long: two lines of it */
        (void)gw_lines(cv, f, line, x, y - 1.0f, w - 14.0f, col, 1);
        return BUTTON_H + CTL_GAP;
    }
    gw_fit(f, line, w - 14.0f, cut, sizeof cut);
    wide = gw_text_w(f, cut);
    y += entered[0] == '\0' ? (BUTTON_H - f->height) / 2.0f : -1.0f;
    gw_text(cv, x, y, cut, f, col);
    ctl_arrow(cv, x + wide + 9.0f, y + f->height / 2.0f, 2, GW_FAINT);
    if (entered[0] != '\0') {
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_clearance_differs), entered);
        ctl_text(t, x, y + 16.0f, w, z, f, GW_WARN);
    }
    return BUTTON_H + CTL_GAP;
}

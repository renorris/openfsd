/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The flight plan of the aircraft selected as a text to write in, at the top of its part of the panel: a click, and the route can be
 * changed like any other text; Enter files it, and an aircraft that follows its plan flies it from then on. While it is being
 * changed the map shows what would come of it. What was begun for an aircraft is kept while another one is selected. The text, and
 * the command that is made of it: sbxfiled.h. */
#include "gui/ui_sbxact.h"
#include "gui/ui_sbxnav.h"

#include <string.h>

#include "gui/model.h"

#define ROWS_IDLE 3
#define ROWS_OPEN 6
#define FIELD_H 43.0f        /* with its label */
#define BUTTON_H 30.0f
#define LEGS_H 210.0f       /* what is below it wants so much, in a low window */
#define ANSWER_S 4.0         /* so long what was sent stays, until the server has it */

static ctl_filing *draft_of(const ctl *t, uint64_t ac)
{
    int i;
    for (i = 0; i < DRAFTS; i++)
        if (t->act->draft[i].ac == ac && ac != 0)
            return &t->act->draft[i];
    return NULL;
}

/* A new one takes the place of the one that was used longest ago. */
static ctl_filing *begin(ctl *t, uint64_t ac, const sbf_plan *is)
{
    ctl_filing *d = &t->act->draft[0];
    int i;
    for (i = 1; i < DRAFTS; i++)
        if (d->ac != 0 && (t->act->draft[i].ac == 0 || t->act->draft[i].used < d->used))
            d = &t->act->draft[i];
    memset(d, 0, sizeof *d);
    d->ac = ac;
    d->used = t->now;
    d->was = d->now = *is;
    return d;
}

static void forget(ctl *t, ctl_filing *d)
{
    if (sbw_focused(t->w) >= EDIT_ROUTE && sbw_focused(t->w) <= EDIT_KIND)
        sbw_focus(t->w, 0, 0);
    memset(d, 0, sizeof *d);
}

int ctl_filed_open(const ctl *t, uint64_t ac)
{
    const ctl_filing *d = draft_of(t, ac);
    return d != NULL && d->sent <= 0.0;
}

void ctl_filed_begin(ctl *t, uint64_t ac)
{
    const v2_sbx_aircraft *a;
    sbf_plan is;
    ctl_filing *d;
    if (ac != t->sel)
        ctl_select(t, ac, 1);
    a = ctl_sel(t);
    if (a == NULL)
        return;
    t->side = SIDE_AIRCRAFT;
    if (ctl_off(t)) {
        sbw_say(t->w, SBW_NOTE, ctl_reason(ctl_off(t)));
        return;
    }
    t->act->folded = 0;
    ctl_clear_shut(t);
    d = draft_of(t, ac);
    if (d == NULL || d->sent > 0.0) {
        sbf_of(a, sbxc_fms(sbw_box(t->w), ac), &is);
        if (d != NULL)
            memset(d, 0, sizeof *d);
        d = begin(t, ac, &is);
    }
    d->away = -10; /* its field is not there yet */
    sbw_focus(t->w, EDIT_ROUTE, 0);
}

int ctl_filed_esc(ctl *t)
{
    ctl_filing *d = draft_of(t, t->sel);
    int in = sbw_focused(t->w) >= EDIT_ROUTE && sbw_focused(t->w) <= EDIT_KIND;
    if (d == NULL || d->sent > 0.0 || t->side != SIDE_AIRCRAFT || t->act->folded)
        return 0;
    if (!in && sbw_focused(t->w) != 0) /* another field's */
        return 0;
    forget(t, d);
    return 1;
}

int ctl_filed_refused(ctl *t, uint64_t ac, const char *line)
{
    ctl_filing *d = draft_of(t, ac);
    if (d == NULL || d->sent <= 0.0 || strcmp(d->line, line) != 0)
        return 0;
    d->sent = 0.0; /* it is in the field again, to be corrected */
    return 1;
}

/* What is wrong with it, as the reason of a grey button. */
static int wrong(int rc)
{
    return rc == SBF_LEVEL ? LOOK_WHY(OFF_LEVEL) : rc == SBF_TYPE ? LOOK_WHY(OFF_TYPE) : rc == SBF_LONG ? LOOK_WHY(OFF_LONG) : rc != SBF_OK ? LOOK_WHY(OFF_ROUTE) : 0;
}

/* ---- the field --------------------------------------------------------------------------------------- */

/* What is copied out of it has blanks where its lines break. */
static struct nk_clipboard clip_was;

static void copy_out(nk_handle h, const char *z, int n)
{
    static char out[SBF_ROUTE + 1u];
    int i;
    (void)h;
    if (n > (int)SBF_ROUTE)
        n = (int)SBF_ROUTE;
    for (i = 0; i < n; i++)
        out[i] = z[i] == '\n' ? ' ' : z[i];
    out[i] = '\0';
    clip_was.copy(clip_was.userdata, out, n);
}

static void paste_in(nk_handle h, struct nk_text_edit *e)
{
    (void)h;
    clip_was.paste(clip_was.userdata, e);
}

static float row_h(const ctl *t) { return t->f->f->mono->height + t->f->ctx->style.edit.row_padding; }

static int rows_of(const char *z)
{
    int n = 1;
    while ((z = strchr(z, '\n')) != NULL) {
        n++;
        z++;
    }
    return n;
}

static float line_w(const ctl *t, float w)
{
    const struct nk_style_edit *e = &t->f->ctx->style.edit;
    return w - 2.0f * (e->padding.x + e->border) - e->scrollbar_size.x - 9.0f;
}

/* text: it, and what was made of it. flags: Nuklear's. */
float ctl_route_field(ctl *t, int id, char *text, size_t cap, const char *hint, int open, int bad, float x, float y, float w, int least, int most, nk_flags *flags)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_style_edit was = ctx->style.edit;
    const struct nk_user_font *f = t->f->f->mono;
    static char z[SBF_ROUTE + 8u], shown[SBF_ROUTE + 8u];
    struct nk_rect r;
    float wide = line_w(t, w);
    int rows;
    size_t i;
    gw_copy(z, sizeof z, text);
    gw_wrap(f, z, wide);
    rows = rows_of(z);
    rows = rows > most ? most : rows < least ? least : rows;
    if (!open)
        (void)gw_wrap_cut(f, z, sizeof z, wide, rows);
    gw_copy(shown, sizeof shown, z);
    r = nk_rect(x, y, w, (float)rows * row_h(t) + 14.0f);
    ctx->style.edit.padding.y = 6.0f;
    ctx->style.edit.border_color = bad ? GW_ERR : open ? GW_ACCENT : gw_in_rect(r, ctx->input.mouse.pos.x, ctx->input.mouse.pos.y) ? GW_FAINT : GW_LINE;
    if (!open)
        ctx->style.edit.text_normal = ctx->style.edit.text_hover = GW_DIM;
    clip_was = ctx->clip;
    ctx->clip.copy = clip_was.copy != NULL ? copy_out : NULL;
    ctx->clip.paste = clip_was.paste != NULL ? paste_in : NULL;
    nk_style_push_font(ctx, f);
    gw_at(ctx, r);
    *flags = sbw_edit(t->f, id, z, (int)(cap < sizeof z ? cap : sizeof z), nk_filter_ascii, hint,
                      (nk_flags)NK_EDIT_MULTILINE | (nk_flags)(ctl_off(t) ? NK_EDIT_READ_ONLY : 0));
    nk_style_pop_font(ctx);
    ctx->clip = clip_was;
    ctx->style.edit = was;
    ctl_count(t, 1);
    if (open && strcmp(z, shown) != 0) {
        for (i = 0; z[i] != '\0'; i++)
            z[i] = (unsigned char)z[i] < ' ' ? ' ' : z[i];
        gw_upper(z);
        gw_copy(text, cap, z);
    }
    return r.h;
}

/* A short one beside it: its level, its type. 1: Enter. */
static int small(ctl *t, int id, struct nk_rect r, const char *label, char *text, size_t cap, const char *hint, int bad)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_color was = ctx->style.edit.border_color;
    nk_flags fl;
    ctx->style.edit.border_color = bad ? GW_ERR : sbw_focused(t->w) == id ? GW_ACCENT : was;
    fl = ctl_number(t, id, r, label, text, (int)cap, hint, 0);
    ctx->style.edit.border_color = was;
    gw_upper(text);
    ctl_count(t, 1);
    return (fl & NK_EDIT_COMMITED) != 0;
}

static void file(ctl *t, ctl_filing *d, int rc, const char *line)
{
    if (sbf_same(&d->was, &d->now)) { /* it is filed like that */
        forget(t, d);
        return;
    }
    if (rc != SBF_OK) {
        sbw_say(t->w, SBW_WARN, ctl_reason(wrong(rc)));
        return;
    }
    gw_copy(d->line, sizeof d->line, line);
    d->sent = t->now;
    ctl_say(t, d->ac, line);
    sbw_focus(t->w, 0, 0); /* what is typed now is a command again */
}

float ctl_filed(ctl *t, const v2_sbx_aircraft *a, const v2_sbx_fms *f, float x, float y, float w, float room)
{
    struct nk_context *ctx = t->f->ctx;
    ctl_filing *d = draft_of(t, a->session);
    const char *here = t->s != NULL ? t->s->icao : "", *rules[2];
    int id = sbw_focused(t->w), in = id >= EDIT_ROUTE && id <= EDIT_KIND, open, enter = 0, rc = SBF_OK, most, vfr;
    float y0 = y, wide = (w - 2.0f * CTL_GAP) / 3.0f, half = (w - CTL_GAP) / 2.0f;
    char line[SBX_LINE_MAX + 1u] = "";
    static sbf_plan is, before;
    sbf_plan *p = &is;
    nk_flags fl;
    sbf_of(a, f, &is);
    if (d != NULL && d->sent > 0.0) {
        (void)sbf_line(&is, a, t->nav->set, here, line, sizeof line); /* the same can be written in other words, without an airport */
        if (strcmp(line, d->line) == 0 || t->now - d->sent > ANSWER_S || t->now < d->sent) {
            memset(d, 0, sizeof *d);
            d = NULL;
        }
    }
    if (d != NULL && d->sent <= 0.0) {
        d->away = in ? 0 : d->away + 1;
        if (d->away > 2 && sbf_same(&d->was, &d->now) && !ctx->input.mouse.buttons[NK_BUTTON_LEFT].down) { /* a look only */
            memset(d, 0, sizeof *d);
            d = NULL;
        }
    }
    if (d != NULL)
        p = &d->now;
    open = d != NULL && d->sent <= 0.0;
    before = *p;
    if (open && in) {
        enter = ctl_key_taken(ctx, NK_KEY_ENTER);
        if (ctl_key_taken(ctx, NK_KEY_TAB))
            sbw_focus(t->w, id == EDIT_KIND ? EDIT_ROUTE : id + 1, id != EDIT_KIND);
        d->used = t->now;
    }
    if (open)
        rc = sbf_line(p, a, t->nav->set, here, line, sizeof line);
    most = (int)((room - 14.0f - (open ? 3.0f * CTL_GAP + FIELD_H + BUTTON_H + 20.0f : LEGS_H)) / row_h(t));
    most = most < 1 ? 1 : most > (open ? ROWS_OPEN : ROWS_IDLE) ? (open ? ROWS_OPEN : ROWS_IDLE) : most;
    y += ctl_route_field(t, EDIT_ROUTE, p->route, sizeof p->route, T(gui_sweatbox_plan_write), open, open && (rc == SBF_EMPTY || rc == SBF_LONG), x, y, w, 1,
                         most, &fl) + CTL_GAP;
    if (!open) {
        if ((fl & NK_EDIT_ACTIVE) && !ctl_off(t)) {
            if (d != NULL)
                memset(d, 0, sizeof *d);
            (void)begin(t, a->session, &is);
        }
        return y - y0;
    }
    enter |= small(t, EDIT_LEVEL, nk_rect(x, y, wide, FIELD_H), T(gui_sweatbox_plan_level), p->level, sizeof p->level, "FL340", rc == SBF_LEVEL);
    enter |= small(t, EDIT_KIND, nk_rect(x + wide + CTL_GAP, y, wide, FIELD_H), T(gui_sweatbox_plan_type), p->type, sizeof p->type, "A320", rc == SBF_TYPE);
    rules[0] = "IFR";
    rules[1] = "VFR";
    vfr = p->vfr != 0;
    (void)ctl_choices(t, x + 2.0f * (wide + CTL_GAP), y + FIELD_H - CTL_CHOICE_H, wide, rules, 2, &vfr);
    p->vfr = vfr;
    if (!sbf_same(p, &before)) /* what was wrong with it, or why it was refused, is over */
        sbw_unsay(t->w);
    ctl_count(t, 2);
    y += FIELD_H + CTL_GAP;
    if (t->nav->set != NULL && t->s != NULL && sbxc_has_nav(t->s)) {
        char dep[8], arr[8];
        sbf_ends(p, a, t->nav->set, here, dep, arr);
        y += ctl_plan_unknown(t, p->route, dep, arr, f, x, y - 4.0f, w);
    }
    rc = sbf_line(p, a, t->nav->set, here, line, sizeof line);
    if (rc == SBF_OK && !sbf_same(&d->was, &d->now) && t->nav->preview_next[0] == '\0') { /* what is under the mouse comes first */
        gw_copy(t->nav->preview_next, sizeof t->nav->preview_next, line);
        t->nav->preview_kind_next = PICK_NONE;
        t->nav->preview_id_next[0] = '\0';
    }
    ctl_count(t, 2);
    if (ctl_button(t, nk_rect(x, y, half, BUTTON_H), T(gui_sweatbox_plan_file), line,
                   (ctl_off(t) ? ctl_off(t) : wrong(rc) ? wrong(rc) : sbf_same(&d->was, &d->now) ? LOOK_WHY(OFF_SAME) : SCT_FIRST) | LOOK_QUIET | LOOK_STAYS))
        enter = 1;
    if (ctl_button(t, nk_rect(x + half + CTL_GAP, y, half, BUTTON_H), T(gui_sweatbox_plan_cancel), "", SCT_PLAIN | LOOK_QUIET | LOOK_STAYS))
        forget(t, d);
    else if (enter)
        file(t, d, rc, line);
    y += BUTTON_H + CTL_GAP;
    return y - y0;
}

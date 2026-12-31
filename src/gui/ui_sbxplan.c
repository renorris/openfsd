/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The flight plan in the Control tab's panel: its procedures in the words of a
 * clearance, each to choose another, and its legs, with the symbols, colours and
 * limits that they have on the map. While the mouse is on a procedure, the map
 * shows what would come of it (ui_sbxnavmap.c). See ui_sbxnav.h; what is said to
 * the aircraft otherwise is above it (ui_sbxpanel.c).
 */
#include "gui/ui_sbxact.h"
#include "gui/ui_sbxnav.h"

#include <string.h>

#include "gui/model.h"
#include "sweatbox/air.h"
#include "sweatbox/cmd.h"

#define LEG_H 24.0f
#define HEAD_H 23.0f
#define SMALL_H CTL_CHOICE_H
#define TRANS_MAX 40
#define RUNWAYS 24

/* The values of v2_sbx_aircraft.lnav and .vnav (sweatbox/fmstype.h, which is the simulation's own). */
enum { ON_HEADING = 0, ON_PLAN, JOINING, IN_HOLD };
enum { VIA = 1 };

static int over(const ctl *t, struct nk_rect r)
{
    const struct nk_input *in = &t->f->ctx->input;
    return t->f->live && gw_in_rect(r, in->mouse.pos.x, in->mouse.pos.y);
}

/* The map shows this in the next frame: a command, and the procedure it is about (PICK_NONE: none). */
static void show(ctl *t, const char *line, int kind, const char *id)
{
    ctl_nav *n = t->nav;
    gw_copy(n->preview_next, sizeof n->preview_next, line);
    n->preview_kind_next = kind;
    gw_copy(n->preview_id_next, sizeof n->preview_id_next, id);
}

/* ---- what it does now ----------------------------------------------------------------------- */

/* A click closes the flight plan, or opens it; that is remembered. */
static float title(ctl *t, const v2_sbx_aircraft *a, const v2_sbx_fms *f, float x, float y, float w)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const struct nk_user_font *q = t->f->f->small;
    struct nk_style_button b = t->f->ctx->style.button;
    struct nk_rect r = nk_rect(x - 5.0f, y, w + 10.0f, HEAD_H);
    int lands = sbn_lands(a, f, t->icao), shut = t->act->folded;
    const char *name = T(gui_sweatbox_plan_title),
               *what = a->fms == 0 ? T(gui_sweatbox_plan_none) : a->on_ground ? T(gui_sweatbox_plan_on_ground)
                       : a->lnav == ON_PLAN || lands ? T(gui_sweatbox_plan_on_plan)
                       : a->lnav == JOINING ? T(gui_sweatbox_plan_joining)
                       : a->lnav == IN_HOLD ? T(gui_sweatbox_plan_holding) : T(gui_sweatbox_plan_on_heading);
    float at = x + gw_text_w(q, name) + 10.0f, my = y + HEAD_H / 2.0f + 1.0f;
    b.normal = b.active = nk_style_item_color(nk_rgba(0, 0, 0, 0));
    b.hover = nk_style_item_color(GW_HOVER);
    b.border = 0.0f;
    b.rounding = 4.0f;
    gw_at(t->f->ctx, r);
    ctl_count(t, 1);
    if (nk_button_label_styled(t->f->ctx, &b, "")) {
        t->act->folded = !shut;
        sbw_conf_set(t->w, "control.plan", shut ? "open" : "closed");
    }
    ctl_text(t, x, y + (HEAD_H - q->height) / 2.0f, w, name, q, GW_FAINT);
    ctl_arrow(cv, at, my, shut ? 2 : 0, GW_FAINT);
    ctl_text_right(t, x + w, y + (HEAD_H - q->height) / 2.0f, what, q, sbn_off(a, f, t->icao) ? GW_WARN : GW_FAINT);
    return HEAD_H + 5.0f;
}

/* ---- departure, arrival, approach --------------------------------------------------------------- */

static int kind_of(int pick) { return pick == PICK_SID ? SBX_NP_SID : pick == PICK_STAR ? SBX_NP_STAR : SBX_NP_APPROACH; }

/* The airport whose procedures are for it: the one that the plan leads to, as for the commands. */
static const char *airport_for(const ctl *t, const v2_sbx_fms *f, int pick) { return pick != PICK_SID && f != NULL && f->arr[0] != '\0' ? f->arr : t->icao; }

/* Before the departure an approach can be chosen when there is a destination, and the data knows how to land there. 0, or why not. */
static int no_approach_yet(const ctl *t, const v2_sbx_aircraft *a, const v2_sbx_fms *f)
{
    char rw[1][4];
    if (!a->on_ground)
        return 0;
    if (f == NULL || f->arr[0] == '\0')
        return a->arr[0] != '\0' && f == NULL ? LOOK_WHY(OFF_ROUTE) : LOOK_WHY(OFF_DESTINATION); /* or its route leads nowhere */
    return t->nav->set != NULL && sbn_app_runways(t->nav->set, f->arr, rw, 1) == 0 ? LOOK_WHY(OFF_APPROACHES) : 0;
}

/* The same for an arrival; many airports have none, and then nothing is said of it. */
static int may_arrive(const ctl *t, const v2_sbx_fms *f)
{
    sbn_proc p[1];
    return f != NULL && f->arr[0] != '\0' && (f->star[0] != '\0' || t->nav->set == NULL || sbn_procs(t->nav->set, f->arr, SBX_NP_STAR, "", p, 1) > 0);
}

/* An aircraft that was to land elsewhere comes back to this airport with one command of its own. */
static int comes_back(const ctl *t, const v2_sbx_fms *f)
{
    return t->nav->pick == PICK_APPROACH && f != NULL && f->arr[0] != '\0' && strcmp(f->arr, t->icao) != 0 && strcmp(t->nav->pick_apt, t->icao) == 0;
}

/* "star lumi2r.lumix 28l", "expect i28l gerpa", "app i28l vectors", "return i28l": the instruction for this procedure, with those numbers
 * of the panel that go along. way NULL: without one. Returns the numbers. */
static int command(const ctl *t, const sca_seen *s, const sbn_proc *p, const char *way, const sca_numbers *num, sca_action *out)
{
    const ctl_nav *n = t->nav;
    char id[12], from[12] = "", rw[8] = "", said[64];
    sbn_low(p->id, id, sizeof id);
    if (way != NULL)
        sbn_low(way, from, sizeof from);
    if (n->pick != PICK_APPROACH)
        sbn_low(n->pick_rwy, rw, sizeof rw);
    if (way == NULL || strcmp(from, "vectors") == 0)
        gw_copy(said, sizeof said, p->name);
    else
        (void)text_snprintf(said, sizeof said, n->pick == PICK_SID ? T(gui_sweatbox_plan_sid_to) : n->pick == PICK_STAR ? T(gui_sweatbox_plan_star_from) : T(gui_sweatbox_plan_approach_via),
                            p->name, way);
    return sca_procedure(s, n->pick == PICK_SID ? "sid" : n->pick == PICK_STAR ? "star" : comes_back(t, s->f) ? "return" : n->pick_clear && !s->a->on_ground ? "app" : "expect", id, from, rw, said, num, out);
}

/* So many of those that are left stand beside each other: three, or two so that none is alone in the last row. */
static size_t in_row(size_t left) { return left == 4u ? 2u : left > 3u ? 3u : left; }

/* The first of them, that has no name: an approach by vectors; or, before the departure, from where it fits the route. */
static const char *first_way(const ctl_nav *n, const sca_seen *s) { return n->pick == PICK_APPROACH && !s->a->on_ground ? "vectors" : NULL; }

/* The ways into a procedure (or out of it), in full rows; those that take numbers along have a row each, with all that they say. A click
 * gives it. Returns the height. */
static float ways(ctl *t, const sca_seen *s, const sbn_proc *p, float x, float y, float w)
{
    ctl_nav *n = t->nav;
    char trans[TRANS_MAX][8];
    size_t i, k = sbn_transitions(n->set, n->pick_apt, kind_of(n->pick), p->id, trans, TRANS_MAX), col = 0, cols = 0;
    float y0 = y;
    const char *first = first_way(n, s);
    int off = ctl_off(t), size = 0;
    sca_numbers num, none;
    ctl_numbers(t, &num);
    memset(&none, 0, sizeof none);
    for (i = 0; i <= k; i++) { /* one that is too long for the row in the usual letters: then all of them are in the small ones */
        sca_action a;
        if (command(t, s, p, i > 0 ? trans[i - 1u] : first, &num, &a) &&
            gw_text_w(t->f->f->ui, a.label) > w - 2.0f * CTL_IN)
            size = LOOK_SMALL;
    }
    for (i = 0; i <= k; i++) {
        const char *from = i > 0 ? trans[i - 1u] : first;
        sca_action a, bare;
        int used = command(t, s, p, from, &num, &a);
        struct nk_rect r;
        float each;
        if (i > 0 && (col == cols || used)) {
            y += SMALL_H + CTL_GAP;
            col = 0;
        }
        if (col == 0)
            cols = used ? 1u : in_row(k + 1u - i);
        each = (w - CTL_GAP * (float)(cols - 1u)) / (float)cols;
        r = nk_rect(x + (each + CTL_GAP) * (float)col++, y, each, SMALL_H);
        if (over(t, r)) {
            (void)command(t, s, p, from, &none, &bare); /* the map shows the way, not the numbers */
            show(t, bare.line, n->pick, p->id);
        }
        if (ctl_button(t, r, used ? a.label : i > 0 ? trans[i - 1u] : first != NULL ? T(gui_sweatbox_plan_vectors) : n->pick == PICK_APPROACH ? T(gui_sweatbox_plan_any_way) : T(gui_sweatbox_plan_no_transition), a.line,
                       SCT_PLAIN | LOOK_QUIET | size | off)) {
            ctl_say(t, t->sel, a.line);
            ctl_numbers_said(t, used);
            n->pick = PICK_NONE;
        }
    }
    return y - y0 + SMALL_H + 2.0f * CTL_GAP;
}

/* The runway that the list opens with: what the plan has, what the aircraft lands on or takes off from, the one in use. */
static int likely(const ctl *t, const sca_seen *s, char names[][SBX_NAME_MAX + 1], int n)
{
    char own[SBX_NAME_MAX + 1], active[SBX_NAME_MAX + 1];
    const char *want[4];
    int i, k;
    sca_runway(s, own);
    ctl_active(t, t->nav->pick_apt, active);
    want[0] = t->nav->pick_rwy;
    want[1] = strcmp(t->nav->pick_apt, t->icao) == 0 ? own : "";
    want[2] = strcmp(t->nav->pick_apt, t->icao) == 0 ? s->runway : "";
    want[3] = active;
    for (k = 0; k < 4; k++)
        for (i = 0; i < n; i++)
            if (want[k][0] != '\0' && strcmp(names[i], want[k]) == 0)
                return i;
    return n > 0 ? 0 : -1;
}

/* How high aircraft climb on the departure that this one has, and why: a field, and Enter sets it for all that are on it. Empty: as it
 * was at first. */
static float top_altitude(ctl *t, const v2_sbx_aircraft *ac, const v2_sbx_fms *f, float x, float y, float w)
{
    ctl_nav *n = t->nav;
    const gui_fonts *q = t->f->f;
    const float half = (w - CTL_GAP) / 2.0f;
    struct nk_rect r = nk_rect(x + w - half, y, half, SMALL_H);
    char now[12], sid[SBX_SID_STEM + 1], tip[240];
    const char *from;
    int off = ctl_off(t), typing = sbw_focused(t->w) == EDIT_TOP;
    float room;
    nk_flags fl;
    if (f == NULL || f->sid[0] == '\0' || ac->sid_top_by < V2_SBX_TOP_TOLD || ac->sid_top_by > V2_SBX_TOP_AIRPORT)
        return 0.0f; /* none ahead, or an older server */
    sbx_sid_stem(f->sid, sid);
    ctl_num(now, sizeof now, ac->sid_top, 0);
    if (!typing && (t->f->now > n->top_said + 2.0 || ac->sid_top != n->top_ft || ac->sid_top_by != n->top_by))
        gw_copy(n->top, sizeof n->top, now);
    switch (ac->sid_top_by) {
    case V2_SBX_TOP_TOLD:
        from = T(gui_sweatbox_plan_top_told);
        (void)text_snprintf(tip, sizeof tip, T(gui_sweatbox_plan_top_told_tip), sid);
        break;
    case V2_SBX_TOP_SET:
        from = T(gui_sweatbox_plan_top_set);
        (void)text_snprintf(tip, sizeof tip, T(gui_sweatbox_plan_top_set_tip), sid);
        break;
    case V2_SBX_TOP_PATH:
        from = T(gui_sweatbox_plan_top_path);
        (void)text_snprintf(tip, sizeof tip, T(gui_sweatbox_plan_top_path_tip), sid);
        break;
    default:
        from = T(gui_sweatbox_plan_top_airport);
        (void)text_snprintf(tip, sizeof tip, T(gui_sweatbox_plan_top_airport_tip), sid);
        break;
    }
    ctl_text(t, x, y + (SMALL_H - q->ui->height) / 2.0f, half, T(gui_sweatbox_plan_top), q->ui, GW_DIM);
    ctl_count(t, 1);
    if (off) {
        nk_stroke_rect(nk_window_get_canvas(t->f->ctx), r, 4.0f, 1.0f, GW_LINE);
        ctl_text(t, r.x + CTL_IN, y + (SMALL_H - q->ui->height) / 2.0f, half, now, q->ui, GW_FAINT);
        ctl_grey(t, r, off);
        return CTL_STEP;
    }
    gw_at(t->f->ctx, r);
    fl = sbw_edit(t->f, EDIT_TOP, n->top, (int)sizeof n->top, nk_filter_ascii, "",
                  (nk_flags)NK_EDIT_FIELD | (nk_flags)NK_EDIT_SIG_ENTER | (nk_flags)NK_EDIT_AUTO_SELECT);
    room = r.w - 2.0f * CTL_IN - gw_text_w(q->ui, now) - 8.0f;
    if (!typing && gw_text_w(q->small, from) <= room) /* beside the number; the tip says all of it */
        ctl_text_right(t, r.x + r.w - CTL_IN, y + (SMALL_H - q->small->height) / 2.0f, from, q->small, GW_FAINT);
    if (!typing && over(t, r))
        ctl_tip_words(t, r, tip);
    if (fl & NK_EDIT_COMMITED) {
        char line[40], low[12], its[SBX_SID_STEM + 1];
        gm_str z;
        if (n->top[0] != '\0' && !sca_number_ok(SCA_ALT, n->top)) {
            sbw_say(t->w, SBW_WARN, T(gui_sweatbox_aircraft_bad_altitude));
            return CTL_STEP;
        }
        sbn_low(sid, its, sizeof its);
        sbn_low(n->top[0] != '\0' ? n->top : "off", low, sizeof low);
        gm_str_init(&z, line, sizeof line);
        gm_str_puts(&z, "topalt ");
        gm_str_puts(&z, its);
        gm_str_puts(&z, " ");
        gm_str_puts(&z, low);
        if (strcmp(n->top, now) != 0 && (n->top[0] != '\0' || ac->sid_top_by == V2_SBX_TOP_SET)) {
            ctl_say(t, 0, line); /* it is about the departure, not about this aircraft alone */
            n->top_said = t->f->now;
            n->top_ft = ac->sid_top;
            n->top_by = ac->sid_top_by;
        }
        sbw_focus(t->w, 0, 0); /* what is typed now is a command again */
    }
    return CTL_STEP;
}

static float chooser(ctl *t, const v2_sbx_aircraft *ac, const sca_seen *s, const v2_sbx_fms *f, float x, float y, float w)
{
    ctl_nav *n = t->nav;
    char names[RUNWAYS][SBX_NAME_MAX + 1], app[RUNWAYS][4];
    int nr = 0, on = -1, was;
    size_t k, got;
    float y0 = y;
    if (n->pick == PICK_SID)
        y += top_altitude(t, ac, f, x, y, w);
    if (n->pick == PICK_APPROACH && f != NULL && f->arr[0] != '\0' && strcmp(f->arr, t->icao) != 0 && sca_can(s, "return")) {
        const char *apt[2]; /* this airport first, then the one that it has filed */
        apt[0] = t->icao;
        apt[1] = f->arr;
        was = on = strcmp(n->pick_apt, f->arr) == 0;
        (void)ctl_choices(t, x, y, w, apt, 2, &on);
        ctl_count(t, 2);
        if (on != was) {
            gw_copy(n->pick_apt, sizeof n->pick_apt, apt[on]);
            n->pick_rwy[0] = '\0';
            n->pick_open = 0;
        }
        y += CTL_STEP;
    }
    if (n->pick == PICK_APPROACH && !ac->on_ground && !comes_back(t, f)) { /* what a click says */
        const char *how[2];
        how[0] = T(gui_sweatbox_plan_expect);
        how[1] = T(gui_sweatbox_plan_clear);
        (void)ctl_choices(t, x, y, w, how, 2, &n->pick_clear);
        ctl_count(t, 2);
        y += CTL_STEP;
    }
    if (n->pick == PICK_APPROACH || strcmp(n->pick_apt, t->icao) != 0) { /* only runways that have an approach */
        got = sbn_app_runways(n->set, n->pick_apt, app, RUNWAYS);
        for (k = 0; k < got; k++)
            if (app[k][0] != '\0')
                gw_copy(names[nr++], sizeof names[0], app[k]);
    } else
        ctl_runway_ends(t->apt, names, RUNWAYS, &nr);
    on = likely(t, s, names, nr);
    if (on >= 0) {
        gw_copy(n->pick_rwy, sizeof n->pick_rwy, names[on]);
        was = on;
        y += ctl_runways(t, x, y, w, names, nr, &on);
        ctl_count(t, nr);
        if (on != was) {
            gw_copy(n->pick_rwy, sizeof n->pick_rwy, names[on]);
            n->pick_open = 0;
        }
    }
    n->nproc = sbn_procs(n->set, n->pick_apt, kind_of(n->pick), n->pick_rwy, n->proc, NAV_PROCS);
    for (k = 0; k < n->nproc; k++) {
        const sbn_proc *p = &n->proc[k];
        struct nk_rect r = nk_rect(x, y, w, SMALL_H);
        int open = n->pick_open == (int)k + 1;
        if (over(t, r)) {
            sca_action a;
            sca_numbers none;
            memset(&none, 0, sizeof none);
            (void)command(t, s, p, NULL, &none, &a);
            show(t, a.line, n->pick, p->id);
        }
        ctl_count(t, 1);
        if (ctl_button(t, r, "", "", open ? SCT_ON : SCT_PLAIN))
            n->pick_open = open ? 0 : (int)k + 1;
        ctl_text(t, x + CTL_IN, y + 5.0f, w - 80.0f, p->name, t->f->f->ui, GW_TEXT);
        if (n->pick == PICK_APPROACH)
            ctl_text_right(t, x + w - CTL_IN, y + 6.0f, p->id, t->f->f->mono, GW_FAINT);
        y += SMALL_H + CTL_GAP;
        if (open)
            y += ways(t, s, p, x, y, w);
    }
    if (n->pick == PICK_APPROACH && strcmp(n->pick_apt, t->icao) == 0 && !comes_back(t, f)) { /* by sight there is one to every runway */
        sca_action a, with;
        sca_numbers num;
        char low[8];
        gm_str z;
        memset(&a, 0, sizeof a);
        sbn_low(n->pick_rwy, low, sizeof low);
        gm_str_init(&z, a.line, sizeof a.line);
        gm_str_puts(&z, "visual ");
        gm_str_puts(&z, low);
        (void)text_snprintf(a.label, sizeof a.label, T(gui_sweatbox_action_visual), n->pick_rwy);
        if (low[0] != '\0' && sca_can(s, a.line)) {
            int used;
            ctl_numbers(t, &num);
            a.takes = SCA_SPD;
            used = sca_with(s, &a, &num, &with);
            if (ctl_say_button(t, nk_rect(x, y, w, SMALL_H), &with, 0)) {
                ctl_say(t, t->sel, with.line);
                ctl_numbers_said(t, used);
                n->pick = PICK_NONE;
            }
            return y - y0 + 33.0f;
        }
    }
    if (n->nproc == 0) {
        ctl_text(t, x, y + 4.0f, w, T(gui_sweatbox_plan_no_procedures), t->f->f->small, GW_FAINT);
        return y - y0 + 26.0f;
    }
    return y - y0 + 4.0f;
}

/* So wide is the button of a procedure. */
static float part_w(ctl *t, const char *words, const char *apt)
{
    return gw_text_w(t->f->f->ui, words) + (strcmp(apt, t->icao) != 0 ? gw_text_w(t->f->f->mono, apt) + 8.0f : 0.0f) + CTL_DROP_W + 2.0f * CTL_IN;
}

/* One of its procedures in the words of a clearance, "LUMI2R from LUMIX"; a click opens the list to choose another. why: that cannot be
 * yet. comes: it is in the air, and can land here whatever its destination is. */
static void part(ctl *t, int pick, const char *apt, const char *words, struct nk_color col, const char *rwy, int why, int comes, float x, float y, float all)
{
    ctl_nav *n = t->nav;
    const struct nk_user_font *ui = t->f->f->ui, *mono = t->f->f->mono;
    int open = n->pick == pick, off = ctl_off(t) ? ctl_off(t) : why, other = strcmp(apt, t->icao) != 0, /* not the airport that everybody looks at */
        named = other && part_w(t, words, apt) <= all;
    float aw = named ? gw_text_w(mono, apt) + 8.0f : 0.0f, room = all - 2.0f * CTL_IN - CTL_DROP_W - aw;
    const char *write = pick == PICK_SID ? "sid " : pick == PICK_STAR ? "star " : "expect ";
    ctl_count(t, 1);
    if (ctl_button(t, nk_rect(x, y, all, SMALL_H), "", "", off ? off : open ? SCT_ON : SCT_PLAIN)) {
        if (n->set == NULL)
            ctl_write(t, write); /* its names have to be known then: the data belongs to somebody else */
        else {
            n->pick = open ? PICK_NONE : pick;
            n->pick_open = 0;
            n->leg_open = 0;
            gw_copy(n->pick_apt, sizeof n->pick_apt, apt);
            gw_copy(n->pick_rwy, sizeof n->pick_rwy, rwy); /* "": see likely */
            if (pick == PICK_APPROACH && comes && other && t->act != NULL && sbx_cmd_find("return", 6) != NULL) { /* a runway of this airport, not of that */
                gw_copy(n->pick_apt, sizeof n->pick_apt, t->icao);
                n->pick_rwy[0] = '\0';
            }
        }
    }
    ctl_text(t, x + CTL_IN, y + (SMALL_H - ui->height) / 2.0f, room, words, ui, col);
    if (named)
        ctl_text(t, x + CTL_IN + room + 8.0f, y + (SMALL_H - mono->height) / 2.0f, aw, apt, mono, GW_FAINT);
    ctl_arrow(nk_window_get_canvas(t->f->ctx), x + all - CTL_IN - 4.0f, y + SMALL_H / 2.0f, open ? 1 : 0, GW_DIM);
}

/* "LUMI2R from LUMIX", "ILS 28L via NOLDA"; brief: only "LUMI2R". */
static const char *said_as(int kind, const v2_sbx_fms *f, int brief, char *z, size_t cap)
{
    char words[24];
    const char *id = kind == PICK_SID ? f->sid : kind == PICK_STAR ? f->star : f->app,
               *way_in = kind == PICK_SID ? f->sid_trans : kind == PICK_STAR ? f->star_trans : f->app_trans;
    if (kind == PICK_APPROACH && id[0] != '\0') {
        sbx_app_words(words, sizeof words, id[0], id, f->rwy_arr);
        id = words;
    }
    if (id[0] == '\0' || way_in[0] == '\0' || brief)
        gw_copy(z, cap, id);
    else
        (void)text_snprintf(z, cap, kind == PICK_SID ? T(gui_sweatbox_plan_sid_to) : kind == PICK_STAR ? T(gui_sweatbox_plan_star_from) : T(gui_sweatbox_plan_approach_via), id,
                            way_in);
    return z;
}

static const char *spoken(int kind, const v2_sbx_fms *f, char *z, size_t cap) { return said_as(kind, f, 0, z, cap); }

static int names_one(int kind, const v2_sbx_fms *f) { return f != NULL && (kind == PICK_SID ? f->sid[0] : kind == PICK_STAR ? f->star[0] : f->app[0]) != '\0'; }

/* Those that matter now: the departure until it has left, the arrival while it follows it or is still far out, the
 * approach until it is on final. While its flight is planned, before the departure, all three. */
static float procedures(ctl *t, const v2_sbx_aircraft *a, const sca_seen *s, float x, float y, float w)
{
    const v2_sbx_fms *f = s->f;
    ctl_nav *n = t->nav;
    const char *here = t->icao, *const none[] = {"", T(gui_sweatbox_plan_no_departure), T(gui_sweatbox_plan_no_arrival), T(gui_sweatbox_plan_no_approach)};
    int away = a->arr[0] != '\0' && strcmp(a->arr, here) != 0, /* the arrivals of another airport are for its controllers */
        leaves = a->on_ground || (strcmp(a->dep, here) == 0 && strcmp(a->arr, here) != 0), climbs = 0, arrives = 0, comes, k, last = 0, col = 0, show_it[PICK_APPROACH + 1] = {0};
    float y0 = y, half = (w - 6.0f) / 2.0f;
    char z[80];
    size_t i;
    for (i = 0; f != NULL && i < f->nleg; i++)
        if (!(f->leg[i].flags & V2_SBX_L_DONE)) {
            climbs |= f->leg[i].sec == 1;
            arrives |= f->leg[i].sec == 2;
        }
    comes = !a->on_ground && a->st != SBX_ST_FINAL;
    for (k = PICK_SID; k <= PICK_APPROACH; k++) {
        if (a->on_ground     ? k == PICK_STAR && !may_arrive(t, f)
            : k == PICK_SID  ? !(climbs || (leaves && a->st == SBX_ST_DEPARTING))
            : k == PICK_STAR ? !comes || climbs || a->app_cleared || a->missed || leaves || (away && !names_one(k, f)) || (arrives ? a->lnav == ON_HEADING : f != NULL && f->star[0] != '\0' ? 1 : sca_miles(s) < 25.0)
                             : !comes || (climbs && strcmp(a->arr, here) != 0 && sbx_cmd_find("return", 6) == NULL)) {
            if (n->pick == k)
                n->pick = PICK_NONE;
            continue;
        }
        show_it[k] = 1;
        last = k;
    }
    n->named = 0;
    for (k = PICK_SID; k <= PICK_APPROACH; k++)
        if (show_it[k]) { /* halves; one that is alone in its row takes all of it */
            const char *apt = airport_for(t, f, k);
            int has = names_one(k, f), brief, why = k == PICK_APPROACH ? no_approach_yet(t, a, f) : 0;
            float wide = k == last && col == 0 ? w : half;
            brief = has && part_w(t, spoken(k, f, z, sizeof z), apt) > wide; /* where it begins is in the list below, too */
            n->named |= 1u << k;
            if (why && n->pick == k)
                n->pick = PICK_NONE;
            part(t, k, apt, has ? said_as(k, f, brief, z, sizeof z) : none[k], !has ? GW_FAINT : k == PICK_APPROACH && a->app_cleared ? GW_OK : GW_TEXT,
                 f == NULL ? "" : k == PICK_SID ? f->rwy_dep : f->rwy_arr, why, comes, x + (half + 6.0f) * (float)col, y, wide);
            if (k == last || col == 1)
                y += 32.0f;
            col = !col;
        }
    return y - y0;
}

/* ---- the legs ------------------------------------------------------------------------------------------ */

#define SEC_MISSED 4u

/* The name of a procedure where the list comes to it; NULL: it is said above, by its button or by what the aircraft does now. */
static const char *part_of(const ctl *t, const v2_sbx_aircraft *a, const v2_sbx_fms *f, const v2_sbx_leg *l, char *z, size_t cap)
{
    int kind = l->sec == 1 ? PICK_SID : l->sec == 2 ? PICK_STAR : l->sec == 3 ? PICK_APPROACH : PICK_NONE, now = a->fms_leg;
    if (kind == PICK_NONE || (t->nav->named & 1u << kind))
        return NULL;
    if (a->st != SBX_ST_FINAL && ((kind == PICK_APPROACH && a->app_cleared) || (now >= 0 && (uint32_t)now < f->nleg && f->leg[now].sec == l->sec)))
        return NULL;
    return spoken(kind, f, z, cap);
}

/* The list has the same line at its left as the map: from the symbol of one leg to that of the next. */
enum { WAY_NOW = 0, WAY_NEXT, WAY_EXPECTED, WAY_MISSED, WAY_FLOWN, WAY_GAP };
#define LINE_X 6.0f
#define NAME_X 22.0f
#define LIMIT_X 82.0f
#define MILES_W 40.0f /* from the right: the minutes, and before them the miles */

static struct nk_color way_col(int how)
{
    return how == WAY_GAP ? ctl_nav_mix(NAV_VECTORS, GW_PANEL, 0.75f)
                          : ctl_nav_mix(NAV_GIVEN, GW_PANEL, how == WAY_NOW ? 1.0f : how == WAY_NEXT ? NAV_NEXT : how == WAY_EXPECTED ? NAV_EXPECTED : how == WAY_MISSED ? NAV_MISSED : NAV_OLD);
}

static void line_down(ctl *t, float x, float y0, float y1, int how)
{
    static const struct {
        float width, dash, gap;
    } L[] = {{3.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, {1.6f, 6.0f, 4.0f}, {1.2f, 3.0f, 3.0f}, {1.4f, 0.0f, 0.0f}, {2.0f, 2.0f, 4.0f}};
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    float y = y0;
    if (L[how].dash <= 0.0f)
        nk_stroke_line(cv, x, y0, x, y1, L[how].width, way_col(how));
    else
        for (; y < y1; y += L[how].dash + L[how].gap)
            nk_stroke_line(cv, x, y, x, y + L[how].dash < y1 ? y + L[how].dash : y1, L[how].width, way_col(how));
}

static void sign(ctl *t, float x, float y, int what, float r, float dir, struct nk_color line, struct nk_color fill)
{
    ctl_nav *n = t->nav;
    sgn *s;
    if (n->nsign == NAV_SIGNS)
        return;
    s = &n->sign[n->nsign++];
    s->sign = what;
    s->x = x;
    s->y = y;
    if (what == SBN_SIGN_HOLD_RIGHT || what == SBN_SIGN_HOLD_LEFT) { /* its fix is at an end of it: here it is in the middle */
        s->x -= what == SBN_SIGN_HOLD_RIGHT ? 0.62f * r : -0.62f * r;
        s->y -= 0.95f * r;
    }
    s->r = r;
    s->dir = dir;
    s->width = 1.3f;
    s->line = line;
    s->fill = fill;
    sgn_put(nk_window_get_canvas(t->f->ctx), s);
}

/* Limits as charts have them, in one row: a line under a number is "at or above", over it "at or below". */
static void chart_limits(ctl *t, const sbn_chart *k, float x, float y, struct nk_color col)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const struct nk_user_font *q = t->f->f->small;
    int i;
    for (i = 0; i < k->n; i++) {
        float w = gw_text_w(q, k->alt[i]);
        ctl_text(t, x, y, w + 4.0f, k->alt[i], q, col);
        if (k->bar[i] & SBN_OVER)
            nk_stroke_line(cv, x, y - 0.5f, x + w, y - 0.5f, 1.0f, col);
        if (k->bar[i] & SBN_UNDER)
            nk_stroke_line(cv, x, y + q->height + 0.5f, x + w, y + q->height + 0.5f, 1.0f, col);
        x += w + 8.0f;
    }
    if (k->spd[0] != '\0')
        ctl_text(t, x, y, 60.0f, k->spd, q, ctl_nav_mix(col, GW_PANEL, 0.72f));
}

/* An end of the route: the airport, and the runway if that is known. */
static float end_row(ctl *t, const char *apt, const char *rwy, float x, float y, float w, int over_it)
{
    if (apt[0] == '\0')
        return 0.0f;
    sign(t, x + LINE_X, y + LEG_H / 2.0f, SBN_SIGN_DOT, 6.0f, 0.0f, way_col(over_it ? WAY_FLOWN : WAY_NEXT), GW_PANEL);
    ctl_text(t, x + NAME_X, y + 4.0f, LIMIT_X - NAME_X, apt, t->f->f->mono, over_it ? GW_FAINT : GW_TEXT);
    ctl_text(t, x + LIMIT_X, y + 4.0f, w - LIMIT_X, rwy, t->f->f->mono, over_it ? GW_FAINT : GW_DIM);
    return LEG_H;
}

/* The words of the filed route that nothing is known of. */
float ctl_plan_unknown(ctl *t, const char *route, const char *dep, const char *arr, const v2_sbx_fms *f, float x, float y, float w)
{
    char name[12][12], list[160], z[300];
    size_t i, k = sbn_unknown(t->nav->set, route, dep, arr, f, name, sizeof name / sizeof name[0]);
    gm_str s;
    if (k == 0)
        return 0.0f;
    gm_str_init(&s, list, sizeof list);
    for (i = 0; i < k; i++) {
        gm_str_puts(&s, i > 0 ? ", " : "");
        gm_str_puts(&s, name[i]);
    }
    (void)text_snprintf(z, sizeof z, T(gui_sweatbox_plan_missing), list);
    return gw_lines(nk_window_get_canvas(t->f->ctx), t->f->f->small, z, x + 2.0f, y + 4.0f, w - 4.0f, GW_WARN, 1) + 8.0f;
}

static float unknown(ctl *t, const v2_sbx_aircraft *a, const v2_sbx_fms *f, float x, float y, float w)
{
    char filed[SBF_ROUTE];
    if (ctl_filed_open(t, a->session)) /* it is said below the field, of what is written there */
        return 0.0f;
    sbf_route(a, filed, sizeof filed);
    return ctl_plan_unknown(t, filed, a->dep, a->arr, f, x, y, w);
}

/* A quiet line of the list with more behind it: a click opens or closes that. */
static int quiet(ctl *t, const char *name, int open, float x, float y, float w)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const struct nk_user_font *q = t->f->f->small;
    struct nk_rect r = nk_rect(x + NAME_X - 6.0f, y, w - NAME_X + 10.0f, HEAD_H);
    struct nk_style_button b = t->f->ctx->style.button;
    float at = x + NAME_X + gw_text_w(q, name) + 10.0f, my = y + HEAD_H / 2.0f + 1.0f;
    b.normal = b.hover = b.active = nk_style_item_color(nk_rgba(0, 0, 0, 0));
    b.border = 0.0f;
    gw_at(t->f->ctx, r);
    ctl_text(t, x + NAME_X, y + (HEAD_H - q->height) / 2.0f + 1.0f, w - NAME_X - 20.0f, name, q, over(t, r) ? GW_TEXT : GW_FAINT);
    ctl_arrow(cv, at, my, open ? 0 : 2, GW_FAINT);
    return nk_button_label_styled(t->f->ctx, &b, "");
}

/* So far it is from the aircraft to there, and how long that takes as fast as it is now. */
static void miles_to(ctl *t, const v2_sbx_aircraft *a, double nm, float x, float y, float w, struct nk_color col)
{
    char z[16];
    gm_str s;
    gm_str_init(&s, z, sizeof z);
    gm_str_fixed(&s, nm, nm < 9.95 ? 1 : 0);
    ctl_text_right(t, x + w - MILES_W, y, z, t->f->f->small, col);
    if (a->gs_kt < 30u)
        return;
    gm_str_init(&s, z, sizeof z);
    gm_str_fixed(&s, nm / (double)a->gs_kt * 60.0, 0);
    ctl_text_right(t, x + w, y, z, t->f->f->small, col);
}

/* The whole route: from the departure on what is flown, dim, the leg it is on, and what is to come. */
static float legs(ctl *t, const v2_sbx_aircraft *a, const v2_sbx_fms *f, float x, float y, float w)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const gui_fonts *q = t->f->f;
    ctl_nav *n = t->nav;
    float y0 = y, from = y + LEG_H / 2.0f; /* the symbol before */
    char z[80];
    size_t i, flown = 0, last = 0, ahead = sbn_over(f); /* what is behind that is left out */
    unsigned sec = 0;
    int ends, gap = 0, known = 1, off = sbn_off(a, f, t->icao), cleared = a->app_cleared || sbn_lands(a, f, t->icao);
    double nm = 0.0, top = a->tod_nm10 > 0 ? a->tod_nm10 / 10.0 : 1e9;
    if (n->leg_fms != f->fms) { /* another plan: what was open is not the same leg any more */
        n->leg_fms = f->fms;
        n->leg_open = 0;
        n->flown_open = 0;
    }
    while (flown < f->nleg && (f->leg[flown].flags & V2_SBX_L_DONE))
        flown++;
    for (i = 0; i < f->nleg; i++)
        if (f->leg[i].sec != 4)
            last = i;
    ends = f->nleg > 0 && f->leg[last].sec == 3; /* at the runway */
    if (!a->on_ground)
        ctl_text_right(t, x + w - MILES_W, y + 5.0f, T(gui_sweatbox_plan_miles), q->small, GW_FAINT);
    if (a->gs_kt >= 30u)
        ctl_text_right(t, x + w, y + 5.0f, T(gui_sweatbox_plan_minutes), q->small, GW_FAINT);
    if (flown > 0) { /* what is behind it is behind one line */
        (void)text_snprintf(z, sizeof z, TN(gui_sweatbox_plan_flown, flown), (int)flown);
        if (quiet(t, z, n->flown_open, x, y, w - 2.0f * MILES_W))
            n->flown_open = !n->flown_open;
        from = y + HEAD_H / 2.0f;
        sign(t, x + LINE_X, from, SBN_SIGN_DOT, 4.0f, 0.0f, way_col(WAY_FLOWN), GW_PANEL);
        y += LEG_H;
    }
    if (f->dep[0] != '\0' && (flown == 0 || n->flown_open)) {
        if (flown > 0)
            line_down(t, x + LINE_X, from, y + LEG_H / 2.0f, WAY_FLOWN);
        from = y + LEG_H / 2.0f;
        y += end_row(t, f->dep, f->rwy_dep, x, y, w, !a->on_ground);
    } else if (flown == 0) {
        y += LEG_H - 4.0f;
        from = y;
    }
    for (i = n->flown_open ? 0 : flown; i < f->nleg; i++) {
        const v2_sbx_leg *l = &f->leg[i];
        int active = (l->flags & V2_SBX_L_ACTIVE) != 0 || (i == flown && sbn_lands(a, f, t->icao)), open = n->leg_open == (int)i + 1, named = sbn_named(l), done = i < flown,
            what = l->flags & V2_SBX_L_HOLD ? sbn_hold_sign(n->set, l) : sbn_leg_sign(n->set, l), lit,
            left = i >= ahead, how = done ? WAY_FLOWN : left ? WAY_MISSED : gap ? WAY_GAP : active ? WAY_NOW : l->sec == 4 && !n->now.around ? WAY_MISSED : (l->sec == 3 && !cleared && !n->now.around) || off ? WAY_EXPECTED : WAY_NEXT;
        struct nk_rect r;
        struct nk_color col = done || left ? GW_FAINT : l->sec == 4 && !active && !n->now.around ? GW_DIM : active ? GW_TEXT : named ? nk_rgb(196, 206, 220) : GW_DIM, own = way_col(how == WAY_GAP ? WAY_NEXT : how);
        sbn_chart k;
        known &= (l->sec != 4 || n->now.around) && !gap && !left; /* how far it is behind a gap is the controller's; and a missed approach comes only then */
        if (l->sec != sec) {
            const char *name = l->sec == SEC_MISSED ? T(gui_sweatbox_plan_missed) : part_of(t, a, f, l, z, sizeof z);
            sec = l->sec;
            if (sec == SEC_MISSED) {
                if (!n->now.around) /* the way ends at the runway */
                    from = y + HEAD_H;
                if (quiet(t, name, !n->missed_shut, x, y, w))
                    n->missed_shut = !n->missed_shut;
                y += HEAD_H;
            } else if (name != NULL) {
                ctl_text(t, x + NAME_X, y + (HEAD_H - q->small->height) / 2.0f + 1.0f, w - NAME_X, name, q->small, GW_FAINT);
                y += HEAD_H;
            }
        }
        if (i == flown && !active) /* it is not on its way there: as the crow flies */
            nm = gm_dist_nm(a->lat_e7 * 1e-7, a->lon_e7 * 1e-7, l->pos.lat_e7 * 1e-7, l->pos.lon_e7 * 1e-7);
        else if (active && a->next_nm10 >= 0) /* also of one that has no length, because nothing is in front of it */
            nm = a->next_nm10 / 10.0;
        else if (!done && !(l->flags & V2_SBX_L_HOLD))
            nm += l->nm10 / 10.0;
        if (!done && known && top <= nm) { /* before that point it leaves its cruising altitude */
            const struct nk_color c = sca_wants_down(a) ? GW_WARN : NAV_GIVEN;
            line_down(t, x + LINE_X, from, y + LEG_H / 2.0f, how);
            from = y + LEG_H / 2.0f;
            nk_fill_circle(cv, nk_rect(x + LINE_X - 4.0f, from - 4.0f, 8.0f, 8.0f), GW_PANEL);
            nk_stroke_circle(cv, nk_rect(x + LINE_X - 4.0f, from - 4.0f, 8.0f, 8.0f), 1.8f, c);
            ctl_text(t, x + NAME_X, y + 4.0f, LIMIT_X - NAME_X - 2.0f, T(gui_sweatbox_navigation_top_of_descent), q->mono, c);
            miles_to(t, a, top, x, y + 5.0f, w, GW_DIM);
            y += LEG_H;
            top = 1e9;
        }
        if (sec != SEC_MISSED || !n->missed_shut || active) {
            r = nk_rect(x + NAME_X - 6.0f, y, w - NAME_X + 11.0f, LEG_H);
            lit = named && (n->on[0] != '\0' ? strcmp(n->on, l->name) == 0 : over(t, r));
            if (lit && over(t, r))
                n->hot_next = (int)i + 1;
            {
                struct nk_style_button b = ctx->style.button;
                b.normal = nk_style_item_color(open || lit ? nk_rgb(28, 38, 52) : nk_rgba(0, 0, 0, 0));
                b.hover = b.active = nk_style_item_color(named ? nk_rgb(28, 38, 52) : nk_rgba(0, 0, 0, 0));
                b.border = 0.0f;
                b.rounding = 4.0f;
                gw_at(ctx, r);
                if (nk_button_label_styled(ctx, &b, "") && named) {
                    n->leg_open = open ? 0 : (int)i + 1;
                    n->leg_new = !open;
                    n->pick = PICK_NONE;
                }
            }
            if (y + LEG_H / 2.0f > from)
                line_down(t, x + LINE_X, from, y + LEG_H / 2.0f, how);
            from = y + LEG_H / 2.0f;
            if (active)
                nk_fill_rect(cv, nk_rect(x - GW_EDGE + 2.0f, y + 3.0f, 3.0f, LEG_H - 6.0f), 1.5f, NAV_GIVEN); /* at the panel's edge, as in the list */
            sign(t, x + LINE_X, from, what, active ? 5.5f : what == SBN_SIGN_DOT ? 5.0f : 4.4f, 0.0f, own, active ? own : GW_PANEL);
            ctl_text(t, x + NAME_X, y + 4.0f, LIMIT_X - NAME_X - 2.0f, l->name, q->mono, col);
            sbn_chart_of(l, n->trans_ft > 0 ? n->trans_ft : 18000, &k);
            if (l->name[0] == '(' && l->name[1] >= '0' && l->name[1] <= '9') /* an altitude: its name says it */
                k.n = 0;
            if (l->flags & V2_SBX_L_HOLD && k.n == 0 && k.spd[0] == '\0')
                ctl_text(t, x + LIMIT_X, y + 5.0f, 90.0f, T(gui_sweatbox_navigation_hold), q->small, done || left ? GW_FAINT : GW_DIM);
            else if (k.n == 0 && k.spd[0] == '\0' && l->sec == 0) /* the airway to it */
                ctl_text(t, x + LIMIT_X, y + 5.0f, w - LIMIT_X - 2.0f * MILES_W, l->via, q->small, GW_FAINT);
            else
                chart_limits(t, &k, x + LIMIT_X, y + 5.0f, done || left ? GW_FAINT : l->flags & V2_SBX_L_TOLD ? NAV_TOLD : l->sec == 4 ? GW_DIM : NAV_LIMIT);
            if (!done && known && l->name[0] != '(' && !a->on_ground)
                miles_to(t, a, nm, x, y + 5.0f, w, active ? GW_TEXT : GW_DIM);
            y += LEG_H;
            if (open) { /* the line goes on beside it */
                float h = ctl_nav_actions(t, 0, 0, w - NAME_X - 1.0f, l->name, l, 0), up = 6.0f;
                nk_fill_rect(cv, nk_rect(x + NAME_X - 6.0f, y, w - NAME_X + 11.0f, h + (l->crs >= 0 && l->nm10 > 0 ? 30.0f : 10.0f)), 5.0f, nk_rgb(19, 27, 38));
                if (l->crs >= 0 && l->nm10 > 0) {
                    char crs[8], far_nm[16];
                    gm_str s;
                    gm_str_init(&s, crs, sizeof crs);
                    gm_str_zpad(&s, (uint64_t)(l->crs == 0 ? 360 : l->crs), 3);
                    gm_str_init(&s, far_nm, sizeof far_nm);
                    gm_str_fixed(&s, l->nm10 / 10.0, 1);
                    (void)text_snprintf(z, sizeof z, T(gui_sweatbox_plan_leg), crs, far_nm);
                    ctl_text(t, x + NAME_X, y + 6.0f, w - NAME_X, z, q->small, GW_DIM);
                    up += 20.0f;
                }
                y += up + ctl_nav_actions(t, x + NAME_X, y + up, w - NAME_X - 1.0f, l->name, l, 1) + 6.0f;
                n->leg_end = y;
            }
        }
        gap = !done && sbn_vectors(l) && i + 1u < f->nleg && f->leg[i + 1u].sec != 4;
        if (gap) { /* nothing leads on from here */
            ctl_text(t, x + NAME_X, y + 3.0f, w - NAME_X, i + 1u == ahead ? T(gui_sweatbox_plan_over) : T(gui_sweatbox_plan_gap), q->small,
                     i + 1u == ahead ? GW_DIM : ctl_nav_mix(NAV_VECTORS, GW_PANEL, 0.8f));
            y += 21.0f;
        }
        if (i == last) { /* here the route is over; what follows is only if the approach is broken off */
            y += unknown(t, a, f, x + NAME_X, y, w - NAME_X);
            if (!ends && f->arr[0] != '\0') {
                line_down(t, x + LINE_X, from, y + LEG_H / 2.0f, WAY_EXPECTED);
                from = y + LEG_H / 2.0f;
                y += end_row(t, f->arr, f->rwy_arr, x, y, w, 0);
            }
        }
    }
    return y - y0;
}

/* Is there a flight that it plans, or flies, by navigation data? Not after the landing, and not for who flies by sight without a plan. */
static int has_part(const ctl *t, const v2_sbx_aircraft *a, const v2_sbx_fms *f)
{
    if (t->s == NULL || (a->fms == 0 && (a->rules == 'V' || !sbxc_has_nav(t->s))))
        return 0;
    if (!a->on_ground)
        return 1;
    return a->st != SBX_ST_LANDING && a->st < SBX_ST_STOPPED &&
           (f != NULL && f->dep[0] != '\0' ? strcmp(f->dep, t->icao) == 0 : a->dep[0] == '\0' || strcmp(a->dep, t->icao) == 0);
}

void ctl_plan_part(ctl *t, const v2_sbx_aircraft *a, const sca_seen *s, struct nk_rect r)
{
    ctl_nav *n = t->nav;
    const v2_sbx_fms *f = s->f;
    float x = r.x + GW_EDGE, w = r.w - 2.0f * GW_EDGE, y = r.y, width; /* the scroll bar is in the margin */
    static float tall = 600.0f; /* what the part that scrolls needed last */
    struct nk_rect body;
    struct nk_vec2 o;
    if (n->panel_ac != a->session) { /* what was open was for another aircraft */
        n->panel_ac = a->session;
        n->pick = PICK_NONE;
        n->top_said = -2.0;
        n->pick_clear = 0; /* "Clear for it" was said of that one */
        n->leg_open = 0;
        n->missed_shut = 1; /* until it matters */
        n->flown_open = 0;
        n->around = 0;
    }
    if (n->now.around != n->around) { /* now it does; and who closes it then, has it closed */
        n->around = n->now.around;
        n->missed_shut = !n->around;
    }
    n->nsign = 0;
    if (r.h < HEAD_H + 10.0f)
        return;
    nk_stroke_line(nk_window_get_canvas(t->f->ctx), r.x + 1.0f, y + 0.5f, r.x + r.w, y + 0.5f, 1.0f, GW_LINE);
    y += 7.0f;
    y += title(t, a, f, x, y, w);
    if (!t->act->folded && !(t->act->choosing && n->pick != PICK_NONE && !ctl_filed_open(t, a->session)))
        y += ctl_filed(t, a, f, x, y, w, r.y + r.h - y);
    if (t->act->folded || !has_part(t, a, f)) {
        n->pick = PICK_NONE;
        return;
    }
    if (r.y + r.h - y < 40.0f)
        return;
    y += procedures(t, a, s, x, y, w);
    body = nk_rect(r.x + 2.0f, y, r.w - 2.0f, r.y + r.h - y);
    if (body.h < 2.5f * LEG_H) /* half a line of it says nothing */
        return;
    if (ctl_scroll_begin(t, "sbx-side", body, &t->side_x, &t->side_y, tall, GW_PANEL, &o, &width)) {
        y = o.y;
        if (n->pick != PICK_NONE && n->set != NULL) /* the list is in place of the legs */
            y += chooser(t, a, s, f, x, y, w);
        else
            y += f != NULL ? legs(t, a, f, x, y, w) : unknown(t, a, NULL, x, y, w);
        tall = y - o.y + 4.0f;
        ctl_scroll_end(t);
        if (n->leg_new && n->leg_open > 0 && n->leg_end > 0.0f) { /* what the click opened, as far down as it goes */
            float under = n->leg_end - (body.y + body.h);
            if (under > 0.0f)
                t->side_y += (nk_uint)(under + 6.0f);
            n->leg_new = 0;
        }
        n->leg_end = 0.0f;
    }
}

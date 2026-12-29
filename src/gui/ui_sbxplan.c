/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The flight plan panel in the Control tab's side: its procedures in the words
 * of a clearance, each to choose another; the few instructions that matter now;
 * and above all its legs, with the symbols, colours and limits that they have on
 * the map. While the mouse is on a procedure or a button, the map shows what
 * would come of it (ui_sbxnavmap.c). See ui_sbxnav.h.
 */
#include "gui/ui_sbxnav.h"

#include <string.h>

#include "gui/model.h"
#include "sweatbox/cmd.h"

#define LEG_H 24.0f
#define HEAD_H 23.0f
#define SMALL_H 26.0f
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

int ctl_plan_has(const ctl *t, const v2_sbx_aircraft *a)
{
    return t->s != NULL && (a->fms != 0 || sbxc_has_nav(t->s));
}

/* "On course" is worth a large button: it is off its plan, or was told to fly to a fix and no further. */
int ctl_plan_off(const ctl *t, const v2_sbx_aircraft *a, const v2_sbx_fms *f)
{
    return sbn_off(a, f, t->s->icao) || (a->fms != 0 && !a->on_ground && a->lnav == ON_PLAN && f != NULL && sbn_over(f) < f->nleg);
}

float ctl_plan_back(ctl *t, const v2_sbx_aircraft *a, float x, float y, float w)
{
    static const char *const LINE[] = {"rejoin", "asfiled"};
    const char *const label[] = {T(gui_sweatbox_plan_on_course), T(gui_sweatbox_plan_as_filed)};
    int i, off = ctl_off(t), n = sbx_cmd_find(LINE[1], strlen(LINE[1])) != NULL ? 2 : 1;
    float each = (w - 6.0f * (float)(n - 1)) / (float)n;
    if (!ctl_plan_off(t, a, sbxc_fms(sbw_box(t->w), a->session)))
        return 0.0f;
    for (i = 0; i < n; i++) {
        struct nk_rect r = nk_rect(x + (each + 6.0f) * (float)i, y, each, 30.0f);
        if (!off && over(t, r))
            show(t, LINE[i], PICK_NONE, "");
        if (ctl_button(t, r, label[i], LINE[i], (i == 0 ? SCT_FIRST : SCT_PLAIN) | off))
            ctl_say(t, a->session, LINE[i]);
    }
    return 38.0f;
}

/* ---- what it does now ----------------------------------------------------------------------- */

static float now(ctl *t, const v2_sbx_aircraft *a, const v2_sbx_fms *f, float x, float y, float w)
{
    int lands = sbn_lands(a, f, t->s->icao);
    const char *what = a->on_ground ? T(gui_sweatbox_plan_on_ground)
                       : a->lnav == ON_PLAN || lands ? T(gui_sweatbox_plan_on_plan)
                       : a->lnav == JOINING ? T(gui_sweatbox_plan_joining)
                       : a->lnav == IN_HOLD ? T(gui_sweatbox_plan_holding) : T(gui_sweatbox_plan_on_heading);
    ctl_text(t, x, y, w, a->fms == 0 ? T(gui_sweatbox_plan_none) : what, t->f->f->small,
             sbn_off(a, f, t->s->icao) ? GW_WARN : GW_DIM);
    return 22.0f;
}

/* ---- departure, arrival, approach --------------------------------------------------------------- */

static int kind_of(int pick) { return pick == PICK_SID ? SBX_NP_SID : pick == PICK_STAR ? SBX_NP_STAR : SBX_NP_APPROACH; }

/* The airport whose procedures are for it. In the air that is the one the plan leads to, as for the commands. */
static const char *airport_for(const ctl *t, const v2_sbx_aircraft *a, const v2_sbx_fms *f, int pick)
{
    return pick != PICK_SID && !a->on_ground && f != NULL && f->arr[0] != '\0' ? f->arr : t->s->icao;
}

/* "star lumi2r.lumix 28l", "expect i28l gerpa", "app i28l vectors". way NULL: without one. */
static void command(const ctl *t, const char *id, const char *way, char *out, size_t cap)
{
    const ctl_nav *n = t->nav;
    char low[24];
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, n->pick == PICK_SID ? "sid " : n->pick == PICK_STAR ? "star " : n->pick_clear ? "app " : "expect ");
    sbn_low(id, low, sizeof low);
    gm_str_puts(&s, low);
    if (way != NULL) {
        gm_str_putc(&s, n->pick == PICK_APPROACH ? ' ' : '.');
        sbn_low(way, low, sizeof low);
        gm_str_puts(&s, low);
    }
    if (n->pick != PICK_APPROACH && n->pick_rwy[0] != '\0') {
        gm_str_putc(&s, ' ');
        sbn_low(n->pick_rwy, low, sizeof low);
        gm_str_puts(&s, low);
    }
}

/* One of the ways into a procedure (or out of it); a click gives it. */
static void way(ctl *t, struct nk_rect r, const char *id, const char *trans, const char *label, int first)
{
    char line[64];
    int off = ctl_off(t);
    command(t, id, trans, line, sizeof line);
    if (over(t, r))
        show(t, line, t->nav->pick, id);
    if (ctl_button(t, r, label, line, (first ? SCT_FIRST : SCT_PLAIN) | off)) {
        ctl_say(t, t->sel, line);
        t->nav->pick = PICK_NONE;
    }
}

/* Ways in rows of three. Returns the height. */
static float ways(ctl *t, const sbn_proc *p, float x, float y, float w)
{
    ctl_nav *n = t->nav;
    char trans[TRANS_MAX][8];
    size_t i, k = sbn_transitions(n->set, n->pick_apt, kind_of(n->pick), p->id, trans, TRANS_MAX), at = 0;
    float each = (w - 8.0f) / 3.0f;
    way(t, nk_rect(x, y, each, SMALL_H), p->id, n->pick == PICK_APPROACH ? "vectors" : NULL,
        n->pick == PICK_APPROACH ? T(gui_sweatbox_plan_vectors) : T(gui_sweatbox_plan_no_transition), 0);
    at = 1;
    for (i = 0; i < k; i++, at++)
        way(t, nk_rect(x + (each + 4.0f) * (float)(at % 3u), y + 30.0f * (float)(at / 3u), each, SMALL_H), p->id, trans[i], trans[i], 0);
    return 30.0f * (float)((at + 2u) / 3u) + 4.0f;
}

static float chooser(ctl *t, float x, float y, float w)
{
    ctl_nav *n = t->nav;
    char names[RUNWAYS][SBX_NAME_MAX + 1], app[RUNWAYS][4], line[64];
    int nr = 0, on = -1, i;
    size_t k, got;
    float y0 = y;
    if (n->pick == PICK_APPROACH) { /* what a click says */
        const char *how[2];
        how[0] = T(gui_sweatbox_plan_expect);
        how[1] = T(gui_sweatbox_plan_clear);
        (void)ctl_choices(t, x, y, w, how, 2, &n->pick_clear);
        y += 31.0f;
    }
    if (n->pick == PICK_APPROACH || strcmp(n->pick_apt, t->s->icao) != 0) { /* only runways that have an approach */
        got = sbn_app_runways(n->set, n->pick_apt, app, RUNWAYS);
        for (k = 0; k < got; k++)
            if (app[k][0] != '\0')
                gw_copy(names[nr++], sizeof names[0], app[k]);
    } else
        ctl_runway_ends(t->apt, names, RUNWAYS, &nr);
    for (i = 0; i < nr; i++)
        if (strcmp(names[i], n->pick_rwy) == 0)
            on = i;
    if (on < 0 && nr > 0) {
        on = 0;
        gw_copy(n->pick_rwy, sizeof n->pick_rwy, names[0]);
    }
    if (nr > 0) {
        int was = on;
        y += ctl_runways(t, x, y, w, names, nr, &on) + 3.0f;
        if (on != was) {
            gw_copy(n->pick_rwy, sizeof n->pick_rwy, names[on]);
            n->pick_open = 0;
        }
    }
    n->nproc = sbn_procs(n->set, n->pick_apt, kind_of(n->pick), n->pick_rwy, n->proc, NAV_PROCS);
    if (n->nproc == 0) {
        ctl_text(t, x, y + 4.0f, w, T(gui_sweatbox_plan_no_procedures), t->f->f->small, GW_FAINT);
        return y - y0 + 26.0f;
    }
    for (k = 0; k < n->nproc; k++) {
        const sbn_proc *p = &n->proc[k];
        struct nk_rect r = nk_rect(x, y, w, SMALL_H);
        int open = n->pick_open == (int)k + 1;
        if (over(t, r)) {
            command(t, p->id, NULL, line, sizeof line);
            show(t, line, n->pick, p->id);
        }
        if (ctl_button(t, r, "", "", open ? SCT_ON : SCT_PLAIN))
            n->pick_open = open ? 0 : (int)k + 1;
        ctl_text(t, x + 10.0f, y + 5.0f, w - 80.0f, p->name, t->f->f->ui, GW_TEXT);
        if (n->pick == PICK_APPROACH)
            ctl_text_right(t, x + w - 10.0f, y + 6.0f, p->id, t->f->f->mono, GW_FAINT);
        y += 29.0f;
        if (open)
            y += ways(t, p, x + 8.0f, y, w - 8.0f);
    }
    return y - y0 + 4.0f;
}

/* One of its procedures in the words of a clearance, "LUMI2R from LUMIX"; a click opens the list to choose another. As wide as its
 * words are; *x moves on, and to the next row where there is no room for it. */
static void part(ctl *t, int pick, const char *apt, const char *words, struct nk_color col, const char *rwy, float x0, float *x, float *y, float w)
{
    ctl_nav *n = t->nav;
    const struct nk_user_font *ui = t->f->f->ui, *mono = t->f->f->mono;
    int open = n->pick == pick, off = ctl_off(t), other = strcmp(apt, t->s->icao) != 0; /* not the airport that everybody looks at */
    float tw = gw_text_w(ui, words), aw = other ? gw_text_w(mono, apt) + 8.0f : 0.0f, all = 12.0f + tw + aw + 20.0f, k;
    const char *write = pick == PICK_SID ? "sid " : pick == PICK_STAR ? "star " : "expect ";
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    if (all > w)
        all = w;
    if (*x > x0 && *x + all > x0 + w) {
        *x = x0;
        *y += 30.0f;
    }
    if (ctl_button(t, nk_rect(*x, *y, all, SMALL_H), "", "", off ? off : open ? SCT_ON : SCT_PLAIN)) {
        if (n->set == NULL)
            ctl_write(t, write); /* its names have to be known then: the data belongs to somebody else */
        else {
            n->pick = open ? PICK_NONE : pick;
            n->pick_open = 0;
            n->leg_open = 0;
            gw_copy(n->pick_apt, sizeof n->pick_apt, apt);
            if (rwy[0] != '\0') /* else the one that was chosen the last time */
                gw_copy(n->pick_rwy, sizeof n->pick_rwy, rwy);
        }
    }
    ctl_text(t, *x + 10.0f, *y + (SMALL_H - ui->height) / 2.0f, all - 30.0f - aw, words, ui, col);
    if (other)
        ctl_text(t, *x + all - 20.0f - aw + 8.0f, *y + (SMALL_H - mono->height) / 2.0f, aw, apt, mono, GW_FAINT);
    k = open ? -2.5f : 2.5f;
    nk_stroke_line(cv, *x + all - 15.0f, *y + 13.0f - k / 2.0f, *x + all - 11.0f, *y + 13.0f + k / 2.0f + k / 2.0f, 1.3f, GW_FAINT);
    nk_stroke_line(cv, *x + all - 11.0f, *y + 13.0f + k / 2.0f + k / 2.0f, *x + all - 7.0f, *y + 13.0f - k / 2.0f, 1.3f, GW_FAINT);
    *x += all + 6.0f;
}

/* "LUMI2R from LUMIX", "ILS 28L via NOLDA". out has to be used before the next call. */
static const char *spoken(int kind, const v2_sbx_fms *f, char *z, size_t cap)
{
    char words[24];
    const char *id = kind == PICK_SID ? f->sid : kind == PICK_STAR ? f->star : f->app,
               *way_in = kind == PICK_SID ? f->sid_trans : kind == PICK_STAR ? f->star_trans : f->app_trans;
    if (kind == PICK_APPROACH && id[0] != '\0') {
        sbx_app_words(words, sizeof words, id[0], id, f->rwy_arr);
        id = words;
    }
    if (id[0] == '\0' || way_in[0] == '\0')
        gw_copy(z, cap, id);
    else
        (void)text_snprintf(z, cap, kind == PICK_SID ? T(gui_sweatbox_plan_sid_to) : kind == PICK_STAR ? T(gui_sweatbox_plan_star_from) : T(gui_sweatbox_plan_approach_via), id,
                            way_in);
    return z;
}

static float procedures(ctl *t, const v2_sbx_aircraft *a, const v2_sbx_fms *f, float x, float y, float w)
{
    ctl_nav *n = t->nav;
    const char *here = t->s->icao, *const none[] = {"", T(gui_sweatbox_plan_no_departure), T(gui_sweatbox_plan_no_arrival), T(gui_sweatbox_plan_no_approach)};
    int leaves = a->on_ground || (strcmp(a->dep, here) == 0 && strcmp(a->arr, here) != 0), climbs = 0, arrives, k, shown = 0;
    float y0 = y, at = x;
    char z[80];
    size_t i;
    for (i = 0; f != NULL && i < f->nleg; i++)
        climbs |= f->leg[i].sec == 1 && !(f->leg[i].flags & V2_SBX_L_DONE);
    arrives = !leaves || strcmp(a->arr, here) == 0 || (f != NULL && (f->star[0] || f->app[0] || (!a->on_ground && f->arr[0])));
    for (k = PICK_SID; k <= PICK_APPROACH; k++) {
        const char *rwy = f == NULL ? "" : k == PICK_SID ? f->rwy_dep : f->rwy_arr;
        int has;
        if (k == PICK_SID ? !leaves && !climbs : !arrives && (k == PICK_STAR || a->on_ground)) { /* in the air it can always come back */
            if (n->pick == k)
                n->pick = PICK_NONE;
            continue;
        }
        has = f != NULL && (k == PICK_SID ? f->sid[0] : k == PICK_STAR ? f->star[0] : f->app[0]) != '\0';
        part(t, k, airport_for(t, a, f, k), has ? spoken(k, f, z, sizeof z) : none[k], !has ? GW_FAINT : k == PICK_APPROACH && a->app_cleared ? GW_OK : GW_TEXT, rwy, x, &at, &y,
             w);
        shown = 1;
    }
    y += shown ? 32.0f : 0.0f;
    if (n->pick != PICK_NONE && n->set != NULL)
        y += chooser(t, x, y, w) + 4.0f;
    return y - y0;
}

/* ---- instructions ------------------------------------------------------------------------------------ */

/* What the aircraft's record and plan say, for sct_nav_actions. */
static void flight_of(const ctl *t, const v2_sbx_aircraft *a, const v2_sbx_fms *f, sct_flight *o)
{
    size_t i;
    memset(o, 0, sizeof *o);
    o->data = sbxc_has_nav(t->s);
    o->plan = a->fms != 0;
    o->along = a->lnav == ON_PLAN || a->lnav == IN_HOLD || sbn_lands(a, f, t->s->icao);
    o->holding = a->lnav == IN_HOLD;
    o->via = a->vnav == VIA;
    o->cleared = a->app_cleared != 0;
    gw_copy(o->next, sizeof o->next, a->next);
    for (i = 0; f != NULL && i < f->nleg; i++) /* what is behind it is over */
        if (!(f->leg[i].flags & V2_SBX_L_DONE)) {
            if (f->leg[i].sec == 1)
                gw_copy(o->sid, sizeof o->sid, f->sid);
            else if (f->leg[i].sec == 2)
                gw_copy(o->star, sizeof o->star, f->star);
            else if (f->leg[i].sec == 3)
                gw_copy(o->app, sizeof o->app, f->app);
        }
}

/* How much an instruction matters now, the lowest the most. */
static int weight(const sct_action *v, const v2_sbx_aircraft *a)
{
    static const char *const CMD[] = {"xhold", "app", "cvia", "dvia", "missed", "dct ", "fh ", "capp", "rte "};
    int i;
    for (i = 0; i < (int)(sizeof CMD / sizeof CMD[0]) && strcmp(CMD[i], v->line) != 0; i++) {}
    if (v->kind == SCT_ON) /* it does that already */
        return 30;
    if (a->on_ground)
        return 0;
    return i;
}

#define MAIN 4 /* so many are always in view; the last of them opens the others */

static float instructions(ctl *t, const v2_sbx_aircraft *a, const v2_sbx_fms *f, float x, float y, float w)
{
    sct_action v[SCT_ACTIONS + 3], one;
    sct_flight what;
    size_t i, j, n = 0, shown;
    float half = (w - 6.0f) / 2.0f;
    int off = ctl_off(t);
    const char *const own[] = {"dct ", "fh ", "rte "}; /* what is always there */
    const char *const label[] = {T(gui_sweatbox_action_direct), T(gui_sweatbox_plan_do_heading), T(gui_sweatbox_plan_do_route)};
    for (i = a->on_ground ? 2 : 0; i < 3; i++) {
        gw_copy(v[n].label, sizeof v[n].label, label[i]);
        gw_copy(v[n].line, sizeof v[n].line, own[i]);
        v[n++].kind = SCT_ASK;
    }
    flight_of(t, a, f, &what);
    n += sct_nav_actions(a, &what, "", v + n, SCT_ACTIONS);
    for (i = 0; ctl_plan_off(t, a, f) && i < n; i++) /* these are above, larger */
        if (strcmp(v[i].line, "rejoin") == 0 || strcmp(v[i].line, "asfiled") == 0) {
            memmove(&v[i], &v[i + 1u], (n - i - 1u) * sizeof v[0]);
            n--;
            i--;
        }
    for (i = 1; i < n; i++) /* those of one weight stay in their order */
        for (j = i; j > 0 && weight(&v[j], a) < weight(&v[j - 1u], a); j--) {
            one = v[j];
            v[j] = v[j - 1u];
            v[j - 1u] = one;
        }
    if (n > MAIN) {
        memmove(&v[MAIN], &v[MAIN - 1], (n - (MAIN - 1)) * sizeof v[0]);
        gw_copy(v[MAIN - 1].label, sizeof v[0].label, t->nav->more ? T(gui_sweatbox_plan_do_fewer) : T(gui_sweatbox_plan_do_more));
        v[MAIN - 1].line[0] = '\0';
        v[MAIN - 1].kind = SCT_PLAIN;
        n++;
    }
    shown = n > MAIN && !t->nav->more ? MAIN : n;
    for (i = 0; i < shown; i++) {
        struct nk_rect r = nk_rect(x + (i & 1u ? half + 6.0f : 0.0f), y + 30.0f * (float)(i / 2u), half, SMALL_H);
        int opens = v[i].line[0] == '\0', asks = !opens && v[i].line[strlen(v[i].line) - 1u] == ' ';
        if (!asks && !opens && !off && over(t, r))
            show(t, v[i].line, PICK_NONE, "");
        if (ctl_button(t, r, v[i].label, v[i].line, opens ? SCT_PLAIN : v[i].kind | off)) {
            if (opens)
                t->nav->more = !t->nav->more;
            else if (asks)
                ctl_write(t, v[i].line);
            else
                ctl_say(t, a->session, v[i].line);
        }
    }
    return 30.0f * (float)((shown + 1u) / 2u) + 8.0f;
}

/* ---- the legs ------------------------------------------------------------------------------------------ */

/* What a section of the list is called. Legs along an airway have its name. */
static const char *part_of(const v2_sbx_fms *f, const v2_sbx_leg *l, char *z, size_t cap)
{
    switch (l->sec) {
    case 1: return spoken(PICK_SID, f, z, cap);
    case 2: return spoken(PICK_STAR, f, z, cap);
    case 3: return spoken(PICK_APPROACH, f, z, cap);
    case 4: return T(gui_sweatbox_plan_missed);
    default: return l->via[0] != '\0' ? l->via : T(gui_sweatbox_plan_en_route);
    }
}

#define SEC_MISSED 4u
static uint64_t bit_of(const v2_sbx_leg *l)
{
    unsigned h = 5u;
    const char *z;
    if (l->sec != 0)
        return 1ull << l->sec;
    for (z = l->via; *z != '\0'; z++)
        h = h * 31u + (unsigned char)*z;
    return 1ull << (5u + h % 59u);
}

/* The list has the same line at its left as the map: from the symbol of one leg to that of the next. */
enum { WAY_NOW = 0, WAY_NEXT, WAY_EXPECTED, WAY_MISSED, WAY_FLOWN, WAY_GAP };
#define LINE_X 7.0f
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
static float unknown(ctl *t, const v2_sbx_aircraft *a, const v2_sbx_fms *f, float x, float y, float w)
{
    char name[12][12], list[160], z[300];
    size_t i, k = sbn_unknown(t->nav->set, a->route, a->dep, a->arr, f, name, sizeof name / sizeof name[0]);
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

#define FLOWN 3            /* so many legs that are flown stay in the list */

/* The head of a section: a click closes or opens it. */
static void head(ctl *t, const char *name, uint64_t bit, float x, float y, float w, int over_it)
{
    ctl_nav *n = t->nav;
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const struct nk_user_font *q = t->f->f->small;
    struct nk_rect r = nk_rect(x + NAME_X - 4.0f, y, w - NAME_X + 4.0f, HEAD_H);
    struct nk_style_button b = t->f->ctx->style.button;
    struct nk_color col = over_it ? GW_FAINT : over(t, r) ? GW_TEXT : GW_DIM;
    float at = x + NAME_X + gw_text_w(q, name) + 10.0f, my = y + HEAD_H / 2.0f + 1.0f, k = 2.5f;
    b.normal = b.hover = b.active = nk_style_item_color(nk_rgba(0, 0, 0, 0));
    b.border = 0.0f;
    gw_at(t->f->ctx, r);
    if (nk_button_label_styled(t->f->ctx, &b, ""))
        n->folded ^= bit;
    ctl_text(t, x + NAME_X, y + (HEAD_H - q->height) / 2.0f + 1.0f, w - NAME_X - 20.0f, name, q, col);
    if (n->folded & bit) { /* ">" closed, "v" open */
        nk_stroke_line(cv, at - k / 2.0f, my - 2.0f * k + 1.0f, at + k / 2.0f + 0.5f, my, 1.2f, GW_FAINT);
        nk_stroke_line(cv, at + k / 2.0f + 0.5f, my, at - k / 2.0f, my + 2.0f * k - 1.0f, 1.2f, GW_FAINT);
    } else {
        nk_stroke_line(cv, at - 2.0f * k + 1.0f, my - k / 2.0f, at, my + k / 2.0f + 0.5f, 1.2f, GW_FAINT);
        nk_stroke_line(cv, at, my + k / 2.0f + 0.5f, at + 2.0f * k - 1.0f, my - k / 2.0f, 1.2f, GW_FAINT);
    }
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
    ctl_text_right(t, x + w - 2.0f, y, z, t->f->f->small, col);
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
    size_t i, flown = 0, skip, last = 0, ahead = sbn_over(f); /* what is behind that is left out */
    uint64_t sec = 0;
    int ends, gap = 0, known = 1, off = sbn_off(a, f, t->s->icao), cleared = a->app_cleared || sbn_lands(a, f, t->s->icao);
    double nm = 0.0;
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
    skip = flown > FLOWN && !n->flown_open ? flown - FLOWN : 0;
    if (!a->on_ground)
        ctl_text_right(t, x + w - MILES_W, y + 5.0f, T(gui_sweatbox_plan_miles), q->small, GW_FAINT);
    if (a->gs_kt >= 30u)
        ctl_text_right(t, x + w - 2.0f, y + 5.0f, T(gui_sweatbox_plan_minutes), q->small, GW_FAINT);
    if (f->dep[0] != '\0')
        y += end_row(t, f->dep, f->rwy_dep, x, y, w, !a->on_ground);
    else {
        y += LEG_H - 4.0f;
        from = y;
    }
    if (skip > 0) {
        struct nk_style_button b = ctx->style.button;
        b.normal = nk_style_item_color(nk_rgba(0, 0, 0, 0));
        b.hover = b.active = nk_style_item_color(GW_HOVER);
        b.border = 0.0f;
        gw_at(ctx, nk_rect(x + NAME_X - 4.0f, y, w - NAME_X + 8.0f, LEG_H));
        if (nk_button_label_styled(ctx, &b, ""))
            n->flown_open = 1;
        (void)text_snprintf(z, sizeof z, TN(gui_sweatbox_plan_flown, skip), (int)skip);
        ctl_text(t, x + NAME_X, y + 5.0f, w, z, q->small, GW_FAINT);
        y += LEG_H;
    }
    for (i = skip; i < f->nleg; i++) {
        const v2_sbx_leg *l = &f->leg[i];
        int active = (l->flags & V2_SBX_L_ACTIVE) != 0 || (i == flown && sbn_lands(a, f, t->s->icao)), open = n->leg_open == (int)i + 1, named = sbn_named(l), done = i < flown,
            what = l->flags & V2_SBX_L_HOLD ? sbn_hold_sign(n->set, l) : sbn_leg_sign(n->set, l), lit,
            left = i >= ahead, how = done ? WAY_FLOWN : left ? WAY_MISSED : gap ? WAY_GAP : active ? WAY_NOW : l->sec == 4 && !n->now.around ? WAY_MISSED : (l->sec == 3 && !cleared && !n->now.around) || off ? WAY_EXPECTED : WAY_NEXT;
        struct nk_rect r;
        struct nk_color col = done || left ? GW_FAINT : l->sec == 4 && !active && !n->now.around ? GW_DIM : active ? GW_TEXT : named ? nk_rgb(196, 206, 220) : GW_DIM, own = way_col(how == WAY_GAP ? WAY_NEXT : how);
        sbn_chart k;
        known &= (l->sec != 4 || n->now.around) && !gap && !left; /* how far it is behind a gap is the controller's; and a missed approach comes only then */
        if (bit_of(l) != sec) {
            sec = bit_of(l);
            if (l->sec == 4 && !n->now.around) /* the way ends at the runway */
                from = y + HEAD_H;
            head(t, part_of(f, l, z, sizeof z), sec, x, y, w, done);
            y += HEAD_H;
        }
        if (i == flown && !active) /* it is not on its way there: as the crow flies */
            nm = gm_dist_nm(a->lat_e7 * 1e-7, a->lon_e7 * 1e-7, l->pos.lat_e7 * 1e-7, l->pos.lon_e7 * 1e-7);
        else if (active && a->next_nm10 >= 0) /* also of one that has no length, because nothing is in front of it */
            nm = a->next_nm10 / 10.0;
        else if (!done && !(l->flags & V2_SBX_L_HOLD))
            nm += l->nm10 / 10.0;
        if (!(n->folded & sec) || active) {
            r = nk_rect(x + NAME_X - 6.0f, y, w - NAME_X + 10.0f, LEG_H);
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
                nk_fill_rect(cv, nk_rect(x - 6.0f, y + 3.0f, 2.0f, LEG_H - 6.0f), 1.0f, NAV_GIVEN);
            sign(t, x + LINE_X, from, what, active ? 5.5f : what == SBN_SIGN_DOT ? 5.0f : 4.4f, 0.0f, own, active ? own : GW_PANEL);
            ctl_text(t, x + NAME_X, y + 4.0f, LIMIT_X - NAME_X - 2.0f, l->name, q->mono, col);
            sbn_chart_of(l, n->trans_ft > 0 ? n->trans_ft : 18000, &k);
            if (l->name[0] == '(' && l->name[1] >= '0' && l->name[1] <= '9') /* an altitude: its name says it */
                k.n = 0;
            if (l->flags & V2_SBX_L_HOLD && k.n == 0 && k.spd[0] == '\0')
                ctl_text(t, x + LIMIT_X, y + 5.0f, 90.0f, T(gui_sweatbox_navigation_hold), q->small, done || left ? GW_FAINT : GW_DIM);
            else
                chart_limits(t, &k, x + LIMIT_X, y + 5.0f, done || left ? GW_FAINT : l->flags & V2_SBX_L_TOLD ? NAV_TOLD : l->sec == 4 ? GW_DIM : NAV_LIMIT);
            if (!done && known && l->name[0] != '(' && !a->on_ground)
                miles_to(t, a, nm, x, y + 5.0f, w, active ? GW_TEXT : GW_DIM);
            y += LEG_H;
            if (open) { /* the line goes on beside it */
                float h = ctl_nav_actions(t, 0, 0, w - NAME_X - 6.0f, l->name, l, 0), up = 6.0f;
                nk_fill_rect(cv, nk_rect(x + NAME_X - 6.0f, y, w - NAME_X + 10.0f, h + (l->crs >= 0 && l->nm10 > 0 ? 30.0f : 10.0f)), 5.0f, nk_rgb(19, 27, 38));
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
                y += up + ctl_nav_actions(t, x + NAME_X, y + up, w - NAME_X - 2.0f, l->name, l, 1) + 6.0f;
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

float ctl_plan_panel(ctl *t, const v2_sbx_aircraft *a, float x, float y, float w)
{
    ctl_nav *n = t->nav;
    const v2_sbx_fms *f = a->fms != 0 ? sbxc_fms(sbw_box(t->w), a->session) : NULL;
    float y0 = y;
    if (n->panel_ac != a->session) { /* what was open was for another aircraft */
        n->panel_ac = a->session;
        n->pick = PICK_NONE;
        n->leg_open = 0;
        n->more = 0;
        n->folded = 1ull << SEC_MISSED; /* until it matters */
        n->around = 0;
    }
    if (n->now.around != n->around) { /* now it does; and who closes it then, has it closed */
        n->around = n->now.around;
        n->folded = n->around ? n->folded & ~(1ull << SEC_MISSED) : n->folded | 1ull << SEC_MISSED;
    }
    n->nsign = 0;
    y += now(t, a, f, x, y, w);
    y += procedures(t, a, f, x, y, w);
    y += instructions(t, a, f, x, y, w);
    y += f != NULL ? legs(t, a, f, x, y, w) : unknown(t, a, NULL, x, y, w);
    return y - y0 + 10.0f;
}

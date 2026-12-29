/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab's panel: the aircraft selected. From the top: what it is; what
 * it does and what it was told; its three numbers, to be changed; the few
 * instructions that matter now; its flight plan (ui_sbxplan.c); and at the bottom,
 * always at the same place, "Go around" and the menu with everything else
 * (ui_sbxmenu.c). What can be said is not decided here: sbxact.h. */
#include "gui/ui_sbxact.h"
#include "gui/ui_sbxnav.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PAD 13.0f          /* at both sides */
#define GAP 6.0f           /* between buttons */
#define PART_GAP 12.0f     /* between the parts of the panel */
#define ACT_H 30.0f
#define CELL_H 60.0f
#define ROW_H 26.0f

/* ---- what the others take from here ------------------------------------------------------------ */

int ctl_act_open(ctl *t)
{
    t->act = calloc(1, sizeof *t->act);
    if (t->act == NULL)
        return -1;
    t->act->in_use_at = -1.0;
    return 0;
}

void ctl_act_close(ctl *t)
{
    free(t->act);
    t->act = NULL;
}

void ctl_count(ctl *t, int singles)
{
    t->act->controls++;
    t->act->singles += singles;
}

static ctl_told *told_at(const ctl *t, uint64_t ac)
{
    size_t i, h = (size_t)(ac * 2654435761u) % TOLD_MAX;
    for (i = 0; i < TOLD_MAX; i++) {
        ctl_told *q = &t->act->told[(h + i) % TOLD_MAX];
        if (q->ac == ac || q->ac == 0)
            return q;
    }
    return NULL;
}

/* What only asks, or is about the aircraft and not its flight, is no instruction to come back to. */
static int instructs(const char *line)
{
    const sbx_cmd *c = sbx_cmd_find(line, strcspn(line, " "));
    return c != NULL && (c->flags & SBX_C_AIRCRAFT) && !(c->flags & (SBX_C_LOOKS | SBX_C_DESK)) && strcmp(c->name, "del") != 0 && strcmp(c->name, "say") != 0;
}

/* Only what was said up to `now`; there: and only to those that are still there. Each is found from its number on (told_at), so that one
 * cannot just be taken out. */
static void told_again(ctl *t, uint32_t now, int there)
{
    static ctl_told all[TOLD_MAX];
    size_t i;
    memcpy(all, t->act->told, sizeof all);
    memset(t->act->told, 0, sizeof t->act->told);
    for (i = 0; i < TOLD_MAX; i++)
        if (all[i].ac != 0 && all[i].s <= now && (!there || sbxc_aircraft(sbw_box(t->w), all[i].ac) != NULL))
            *told_at(t, all[i].ac) = all[i];
}

void ctl_told_frame(ctl *t)
{
    ctl_act *p = t->act;
    if (t->s == NULL)
        return;
    if (p->told_of != t->s->id) {
        memset(p->told, 0, sizeof p->told);
        p->nlanding = 0;
    } else if (t->s->elapsed_s < p->told_s) {
        told_again(t, t->s->elapsed_s, 0); /* the aircraft come again a moment later */
        while (p->nlanding > 0 && p->landing[p->nlanding - 1].s > t->s->elapsed_s)
            p->nlanding--;
    }
    p->told_of = t->s->id;
    p->told_s = t->s->elapsed_s;
}

/* Does this line say where it lands? Then the next one is likely to land there, too. */
static void landing_is(ctl *t, uint64_t ac, const char *line)
{
    ctl_act *p = t->act;
    const v2_sbx_aircraft *a = sbxc_aircraft(sbw_box(t->w), ac);
    ctl_landing *l;
    char rw[SBX_NAME_MAX + 1];
    if (a == NULL || t->s == NULL || !sca_lands_on(line, a, t->apt, t->s->icao, rw))
        return;
    if (p->nlanding == LANDINGS)
        memmove(p->landing, p->landing + 1, (size_t)--p->nlanding * sizeof *p->landing);
    l = &p->landing[p->nlanding++];
    gw_copy(l->rw, sizeof l->rw, rw);
    l->s = t->s->elapsed_s;
    l->small = a->weight == 'S';
}

/* The runway that arrivals are for: what the instructor told one like this last, else what the aircraft themselves say. */
static void runway_in_use(const ctl *t, int small, char out[SBX_NAME_MAX + 1])
{
    const ctl_act *p = t->act;
    sbx_runway r;
    int i;
    for (i = p->nlanding; i-- > 0;)
        if (p->landing[i].small == small && t->apt != NULL && sbx_apt_runway(t->apt, p->landing[i].rw, &r) == 0) {
            gw_copy(out, SBX_NAME_MAX + 1u, p->landing[i].rw);
            return;
        }
    sca_in_use(t->v->ac, t->v->nac, sbw_box(t->w), sbxc_fms, t->s != NULL ? t->s->icao : "", 0, small, out);
}

void ctl_was_told(ctl *t, uint64_t ac, const char *line, uint32_t say)
{
    ctl_told *q = instructs(line) ? told_at(t, ac) : NULL;
    gm_str s;
    char was[sizeof q->line];
    landing_is(t, ac, line);
    if (q == NULL && instructs(line)) { /* full: of aircraft that are long gone */
        told_again(t, UINT32_MAX, 1);
        q = told_at(t, ac);
    }
    if (q == NULL)
        return;
    gw_copy(was, sizeof was, q->ac == ac && q->say == say ? q->line : "");
    q->ac = ac;
    q->say = say;
    q->s = t->s != NULL ? t->s->elapsed_s : 0;
    gm_str_init(&s, q->line, sizeof q->line);
    gm_str_puts(&s, was);
    gm_str_puts(&s, was[0] != '\0' ? "; " : "");
    gm_str_puts(&s, line);
}

const ctl_told *ctl_told_of(const ctl *t, uint64_t ac)
{
    const ctl_told *q = told_at(t, ac);
    return q != NULL && q->ac == ac && t->s != NULL && q->s <= t->s->elapsed_s ? q : NULL; /* later than now: it went back in time */
}

void ctl_seen(ctl *t, const v2_sbx_aircraft *a, sca_seen *s)
{
    ctl_act *p = t->act;
    const ctl_told *q = ctl_told_of(t, a->session);
    memset(s, 0, sizeof *s);
    s->a = a;
    s->f = a->fms != 0 ? sbxc_fms(sbw_box(t->w), a->session) : NULL;
    s->r = a->way != 0 ? sbxc_route(sbw_box(t->w), a->session) : NULL;
    s->apt = t->apt;
    s->nav = t->nav->set;
    s->data = t->s != NULL && sbxc_has_nav(t->s);
    if (p->in_use_at < 0.0 || p->in_use_at > t->now || p->in_use_at < t->now) {
        p->in_use_at = t->now;
        runway_in_use(t, 0, p->in_use[0]);
        runway_in_use(t, 1, p->in_use[1]);
    }
    s->runway = p->in_use[a->weight == 'S'];
    s->others = t->v->nac > 1u;
    s->ac = t->v->ac;
    s->nac = t->v->nac;
    s->told = q != NULL ? q->line : "";
    s->told_s = q != NULL ? (double)(t->s->elapsed_s - q->s) : 0.0;
}

int ctl_first(ctl *t, uint64_t ac, sca_action *out)
{
    const v2_sbx_aircraft *a = sbxc_aircraft(sbw_box(t->w), ac);
    sca_action v[SCA_BUTTONS];
    sca_seen s;
    if (a == NULL)
        return 0;
    ctl_seen(t, a, &s);
    if (sca_actions(&s, v) == 0 || v[0].kind != SCT_FIRST || v[0].line[0] == '\0' || v[0].line[strlen(v[0].line) - 1u] == ' ')
        return 0;
    *out = v[0];
    return 1;
}

static int asks(const char *line) { return line[0] != '\0' && line[strlen(line) - 1u] == ' '; }

void ctl_do(ctl *t, uint64_t ac, const sca_action *a)
{
    if (a->what == SCA_PLAN) {
        ctl_filed_begin(t, ac);
        return;
    }
    if (a->what == SCA_ENTERS || asks(a->line)) {
        if (ac != t->sel)
            ctl_select(t, ac, 1);
        if (a->what != SCA_ENTERS)
            ctl_begin(t, a->line);
        else {
            t->act->form = 1;
            if (ctl_naming(t)) /* that was not meant after all */
                ctl_write(t, "");
            t->act->form_ac = 0;
        }
        return;
    }
    ctl_say(t, ac, a->line);
}

int ctl_act_esc(ctl *t)
{
    ctl_act *p = t->act;
    if (p->menu)
        p->menu = 0;
    else if (t->sel != 0 && t->side == SIDE_AIRCRAFT &&
             (t->hdg[0] != '\0' || t->alt[0] != '\0' || t->spd[0] != '\0' || (sbw_focused(t->w) >= EDIT_HDG && sbw_focused(t->w) <= EDIT_SPD))) {
        t->hdg[0] = t->alt[0] = t->spd[0] = '\0';
        p->cell = 0;
        sbw_focus(t->w, 0, 0);
    } else if (p->form)
        p->form = 0;
    else
        return 0;
    return 1;
}

/* ---- buttons -------------------------------------------------------------------------------------- */

static int over(const ctl *t, struct nk_rect r)
{
    const struct nk_input *in = &t->f->ctx->input;
    return t->f->live && gw_in_rect(r, in->mouse.pos.x, in->mouse.pos.y);
}

/* The map shows what would come of it, while the mouse is on it. */
static void show_on_map(ctl *t, struct nk_rect r, const char *line)
{
    if (over(t, r) && line[0] != '\0' && !asks(line) && t->s != NULL && sbxc_has_nav(t->s) && ctl_sel(t) != NULL && !ctl_sel(t)->on_ground) {
        gw_copy(t->nav->preview_next, sizeof t->nav->preview_next, line);
        t->nav->preview_kind_next = PICK_NONE;
        t->nav->preview_id_next[0] = '\0';
    }
}

int ctl_say_button(ctl *t, struct nk_rect r, const sca_action *a, int look)
{
    int off = ctl_off(t);
    ctl_count(t, 1);
    if (!off)
        show_on_map(t, r, a->line);
    return ctl_button(t, r, a->label, a->line, a->kind | look | LOOK_QUIET | (a->what == SCA_ENTERS || a->what == SCA_PLAN ? LOOK_ASK : 0) | off);
}

/* Before the panel is drawn: what was not there in the last frame is new when it comes back, and so is all of another aircraft. */
static void spots_begin(ctl *t, uint64_t ac)
{
    ctl_act *p = t->act;
    size_t i;
    for (i = 0; i < sizeof p->spot / sizeof *p->spot; i++) {
        if (!p->spot[i].here || p->spot_ac != ac)
            p->spot[i].is = 0;
        p->spot[i].here = 0;
    }
    p->spot_ac = ac;
}

/* This is what a press here says. 1: it has only just come here, so that a press would be meant for what was here before. */
static int just_came(ctl *t, struct nk_rect r, const char *line)
{
    ctl_act *p = t->act;
    uint32_t h = 2166136261u;
    size_t i, at = SIZE_MAX;
    for (; *line != '\0'; line++)
        h = (h ^ (unsigned char)*line) * 16777619u;
    h = h != 0 ? h : 1u;
    for (i = 0; i < sizeof p->spot / sizeof *p->spot; i++) {
        if (p->spot[i].is != 0 && fabsf(p->spot[i].x - r.x) + fabsf(p->spot[i].y - r.y) < 1.0f) {
            at = i;
            break;
        }
        if (p->spot[i].is == 0 && !p->spot[i].here && at == SIZE_MAX)
            at = i;
    }
    if (at == SIZE_MAX)
        return 0;
    if (p->spot[at].is != h) {
        p->spot[at].x = r.x;
        p->spot[at].y = r.y;
        p->spot[at].is = h;
        p->spot[at].since = t->f->now;
    }
    p->spot[at].here = 1;
    return t->f->now - p->spot[at].since < PRESS_S;
}

static int too_soon(ctl *t, int came)
{
    if (came)
        sbw_say(t->w, SBW_WARN, T(gui_sweatbox_aircraft_changed));
    return came;
}

/* ---- what it is, what it does ------------------------------------------------------------------------- */

/* Words that can be pressed: no box, only a colour when the mouse is on them. */
static int words(ctl *t, struct nk_rect r, const char *z, const struct nk_user_font *f, struct nk_color c, const char *tip)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_style_button b = ctx->style.button;
    int hit;
    b.normal = b.active = nk_style_item_color(nk_rgba(0, 0, 0, 0));
    b.hover = nk_style_item_color(GW_HOVER);
    b.border = 0.0f;
    b.rounding = 4.0f;
    gw_at(ctx, nk_rect(r.x - 5.0f, r.y, r.w + 10.0f, r.h));
    hit = nk_button_label_styled(ctx, &b, "");
    if (over(t, r) && tip[0] != '\0')
        ctl_tip(t, r, tip);
    if (z[0] != '\0')
        ctl_text(t, r.x, r.y + (r.h - f->height) / 2.0f, r.w, z, f, over(t, r) ? GW_TEXT : c);
    t->act->words++;
    return hit;
}

static float head(ctl *t, const v2_sbx_aircraft *a, float x, float y, float w)
{
    struct nk_context *ctx = t->f->ctx;
    const gui_fonts *f = t->f->f;
    float cw = gw_text_w(f->title, a->callsign), sw;
    char z[60], code[8];
    gm_str s;
    gw_text(nk_window_get_canvas(ctx), x, y, a->callsign, f->title, GW_TEXT);
    gm_str_init(&s, code, sizeof code);
    gm_str_zpad(&s, a->squawk, 4);
    if (a->xpdr == SBX_XPDR_NORMAL)
        gw_copy(z, sizeof z, code);
    else
        (void)text_snprintf(z, sizeof z, a->xpdr == SBX_XPDR_STANDBY ? T(gui_sweatbox_aircraft_code_standby) : T(gui_sweatbox_aircraft_code_ident), code);
    sw = gw_text_w(f->mono, z);
    if (words(t, nk_rect(x + w - 32.0f - sw, y + 2.0f, sw, 22.0f), z, f->mono, a->xpdr == SBX_XPDR_IDENT ? GW_OK : GW_DIM, "sq ") && !ctl_off(t))
        ctl_begin(t, "sq ");
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, a->type);
    gm_str_puts(&s, a->rules == 'V' ? "  VFR" : "");
    ctl_text(t, x + cw + 10.0f, y + 7.0f, w - cw - sw - 56.0f, z, f->small, GW_DIM);
    gw_at(ctx, nk_rect(x + w - 20.0f, y - 1.0f, 26.0f, 26.0f));
    ctl_count(t, 1);
    if (gw_button_flat(ctx, "x", GW_DIM))
        ctl_select(t, 0, 0);
    return 32.0f;
}

/* What it does, large, in two lines when it is long ("... cleared to land" is the end of it); what it was told, as the server says it, up
 * to four lines; and the last instruction, to be said again. The place for two lines more is always there, so that nothing below moves
 * when there is only one. */
static float doing(ctl *t, const v2_sbx_aircraft *a, float x, float y, float w, int lines)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    const ctl_told *q = ctl_told_of(t, a->session);
    float y0 = y, h, tw, line = gw_lines(cv, f->small, "X", 0, 0, w, GW_DIM, 0),
          more = gw_lines(cv, f->bold, a->status, x, y, w, sct_waits(a) == V2_SBX_WAITS_YOU ? GW_WARN : GW_TEXT, 1) - gw_lines(cv, f->bold, "X", 0, 0, w, GW_DIM, 0);
    char z[16], cut[sizeof q->line];
    const char *said = q != NULL ? q->line : "";
    y += 21.0f + more;
    h = gw_lines(cv, f->small, a->todo, x, y, w, GW_DIM, 1);
    y += fmaxf(h, (float)lines * line - more) + 3.0f; /* what is below stays where it is when this gets longer */
    if (q != NULL) {
        struct nk_rect r;
        ctl_time(z, sizeof z, q->s);
        tw = gw_text_w(f->small, z) + 8.0f;
        if (strncmp(said, "fp ", 3) == 0 || strncmp(said, "vp ", 3) == 0) { /* all of it is in the field for the flight plan */
            gw_fit(f->mono, said, w - tw, cut, sizeof cut);
            said = cut;
        }
        h = gw_lines(cv, f->mono, said, 0, 0, w - tw, GW_DIM, 0);
        r = nk_rect(x, y - 2.0f, w, h + 4.0f);
        if (words(t, r, "", f->mono, GW_DIM, ""))
            ctl_begin(t, q->line);
        gw_text(cv, x, y + 0.5f, z, f->small, GW_FAINT);
        (void)gw_lines(cv, f->mono, said, x + tw, y, w - tw, over(t, r) ? GW_TEXT : GW_DIM, 1);
        y += h;
    } else
        y += line;
    return y - y0 + PART_GAP;
}

/* ---- the three numbers ----------------------------------------------------------------------------------- */

static const struct {
    int which, id;
    text_ref name;
} CELL[3] = {{SCA_HDG, EDIT_HDG, TR(gui_sweatbox_aircraft_heading)}, {SCA_ALT, EDIT_ALT, TR(gui_sweatbox_aircraft_altitude)}, {SCA_SPD, EDIT_SPD, TR(gui_sweatbox_aircraft_speed)}};

static char *cell_text(ctl *t, int i) { return i == 0 ? t->hdg : i == 1 ? t->alt : t->spd; }

void ctl_numbers(const ctl *t, sca_numbers *n)
{
    gw_copy(n->hdg, sizeof n->hdg, t->hdg);
    gw_copy(n->alt, sizeof n->alt, t->alt);
    gw_copy(n->spd, sizeof n->spd, t->spd);
}

void ctl_numbers_said(ctl *t, int which)
{
    int i;
    for (i = 0; i < 3; i++)
        if (which & CELL[i].which)
            cell_text(t, i)[0] = '\0';
    if (t->hdg[0] == '\0' && t->alt[0] == '\0' && t->spd[0] == '\0') {
        t->act->cell = 0;
        if (sbw_focused(t->w) >= EDIT_HDG && sbw_focused(t->w) <= EDIT_SPD)
            sbw_focus(t->w, 0, 0); /* what is typed now is a command again */
    }
}

/* One that is no number of its kind: then Enter says what is, and sends none of them. */
static int wrong_number(ctl *t, const sca_numbers *n)
{
    static const text_ref BAD[3] = {TR(gui_sweatbox_aircraft_bad_heading), TR(gui_sweatbox_aircraft_bad_altitude), TR(gui_sweatbox_aircraft_bad_speed)};
    int i;
    for (i = 0; i < 3; i++)
        if (cell_text(t, i)[0] != '\0' && !(sca_filled(n) & CELL[i].which)) {
            sbw_say(t->w, SBW_WARN, text_get(text_lang_now, BAD[i]));
            return 1;
        }
    return 0;
}

static void send_numbers(ctl *t, const sca_seen *s, int turn)
{
    sca_action a;
    sca_numbers n;
    int which;
    ctl_numbers(t, &n);
    if (wrong_number(t, &n))
        return;
    which = sca_say_numbers(s, &n, turn, &a);
    if (which == 0 || !t->can)
        return;
    ctl_say(t, s->a->session, a.line);
    ctl_numbers_said(t, which);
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

static void open_cell(ctl *t, int i, int select)
{
    t->act->cell = CELL[i].which;
    t->act->cell_new = 3;
    sbw_focus(t->w, CELL[i].id, select);
}

/* One of them: what it is, large; under it in green what it was assigned, with a cross that takes it back. While it is changed there
 * is a field in place of the large number. */
static void cell(ctl *t, const sca_seen *s, int i, struct nk_rect r, int shown)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const gui_fonts *f = t->f->f;
    const v2_sbx_aircraft *a = s->a;
    char *text = cell_text(t, i), z[24], back[24];
    int which = CELL[i].which, focused = sbw_focused(t->w) == CELL[i].id, open = focused || text[0] != '\0' || t->act->cell == which, off = ctl_off(t), by = 0, came,
        is = i == 0 ? (int)(a->hdg == 0 ? 360 : a->hdg) : i == 1 ? a->alt_ft : (int)a->gs_kt, want = sca_assigned(s, which, back);
    struct nk_rect field = nk_rect(r.x + 3.0f, r.y + 19.0f, r.w - 6.0f, 24.0f);
    ctl_count(t, 1);
    if (want == 0 && i == 0)
        want = 360;
    nk_fill_rect(cv, r, 5.0f, open || (over(t, r) && !off) ? GW_HOVER : GW_FIELD);
    if (t->f->live && !off) {
        struct nk_vec2 *wheel = &ctx->input.mouse.scroll_delta;
        if (over(t, r) && (wheel->y > 0.0f || wheel->y < 0.0f)) {
            by = wheel->y > 0.0f ? 1 : -1;
            wheel->y = 0.0f;
        } else if (focused)
            by = key_taken(ctx, NK_KEY_UP) ? 1 : key_taken(ctx, NK_KEY_DOWN) ? -1 : 0;
        if (focused && key_taken(ctx, NK_KEY_TAB)) {
            int k = i, back_to = ctx->input.keyboard.keys[NK_KEY_SHIFT].down ? 2 : 1;
            do
                k = (k + back_to) % 3;
            while (!(shown & CELL[k].which));
            open_cell(t, k, 1);
        }
    }
    if (by != 0) {
        sca_numbers n;
        int64_t v;
        ctl_numbers(t, &n);
        if (!(sca_filled(&n) & which) || slice_to_i64(slice_cstr(text), &v) != 0) /* "fl120" goes on from where it was assigned, too */
            v = want >= 0 ? want : is;
        ctl_num(text, 7, sca_step(which, (int)v, by), i == 0 ? 3 : 0);
        open_cell(t, i, 0);
        open = 1;
    }
    ctl_text(t, r.x + 9.0f, r.y + 5.0f, r.w, text_get(text_lang_now, CELL[i].name), f->small, GW_FAINT);
    ctl_num(z, sizeof z, is, i == 0 ? 3 : 0);
    if (open) {
        nk_flags fl;
        sca_numbers n;
        ctl_text_right(t, r.x + r.w - 8.0f, r.y + 5.0f, z, f->small, GW_DIM);
        gw_at(ctx, field);
        fl = sbw_edit(t->f, CELL[i].id, text, 7, nk_filter_ascii, "", (nk_flags)NK_EDIT_FIELD | (nk_flags)NK_EDIT_SIG_ENTER);
        if ((fl & NK_EDIT_ACTIVE) && t->act->cell_new == 0) /* else another was just opened */
            t->act->cell = which;
        if (fl & NK_EDIT_COMMITED)
            send_numbers(t, s, 0);
        ctl_numbers(t, &n);
        if (text[0] != '\0' && !(sca_filled(&n) & which)) /* no number of that kind, or not yet */
            nk_stroke_rect(cv, field, 4.0f, 1.0f, GW_WARN);
    } else {
        gw_text(cv, r.x + 9.0f, r.y + 20.0f, z, f->title, off ? GW_DIM : GW_TEXT);
        gw_at(ctx, nk_rect(r.x, r.y, r.w, CELL_H - 18.0f));
        if (off)
            ctl_grey(t, r, off);
        else {
            struct nk_style_button b = ctx->style.button;
            b.normal = b.hover = b.active = nk_style_item_color(nk_rgba(0, 0, 0, 0));
            b.border = 0.0f;
            if (nk_button_label_styled(ctx, &b, ""))
                open_cell(t, i, 1);
        }
    }
    if (want < 0)
        return;
    ctl_num(z, sizeof z, want, i == 0 ? 3 : 0);
    ctl_text(t, r.x + 9.0f, r.y + r.h - 15.0f, r.w - 30.0f, z, f->small, GW_OK);
    if (back[0] != '\0' && !off) {
        struct nk_rect c = nk_rect(r.x + r.w - 21.0f, r.y + r.h - 19.0f, 18.0f, 18.0f);
        struct nk_color col = over(t, c) ? GW_TEXT : GW_FAINT;
        struct nk_style_button b = ctx->style.button;
        b.normal = b.active = nk_style_item_color(nk_rgba(0, 0, 0, 0));
        b.hover = nk_style_item_color(nk_rgb(52, 64, 82));
        b.border = 0.0f;
        b.rounding = 4.0f;
        gw_at(ctx, c);
        if (over(t, c))
            ctl_tip(t, c, back);
        show_on_map(t, c, back);
        t->act->singles++; /* the number and its cross are one thing */
        came = just_came(t, c, back);
        if (nk_button_label_styled(ctx, &b, "") && !too_soon(t, came))
            ctl_say(t, a->session, back);
        nk_stroke_line(cv, c.x + 6.0f, c.y + 6.0f, c.x + 12.0f, c.y + 12.0f, 1.3f, col);
        nk_stroke_line(cv, c.x + 12.0f, c.y + 6.0f, c.x + 6.0f, c.y + 12.0f, 1.3f, col);
    }
}

/* What else can be said about the number that is being changed. */
static float cell_row(ctl *t, const sca_seen *s, float x, float y, float w)
{
    static const struct {
        int which;
        text_ref label;
        const char *line;    /* "": the numbers, with a turn */
        int turn;
    } R[] = {{SCA_HDG, TR(gui_sweatbox_aircraft_left), "", -1}, {SCA_HDG, TR(gui_sweatbox_aircraft_right), "", 1},
             {SCA_HDG, TR(gui_sweatbox_aircraft_present), "fph", 0}, {SCA_HDG, TR(gui_sweatbox_aircraft_on_course), "rejoin", 0},
             {SCA_ALT, TR(gui_sweatbox_aircraft_climb_via), "cvia", 0}, {SCA_ALT, TR(gui_sweatbox_aircraft_descend_via), "dvia", 0},
             {SCA_ALT, TR(gui_sweatbox_aircraft_stop_here), "level", 0}, {SCA_ALT, TR(gui_sweatbox_aircraft_expedite), "exp", 0},
             {SCA_SPD, TR(gui_sweatbox_aircraft_normal), "rns", 0}, {SCA_SPD, TR(gui_sweatbox_aircraft_slowest), "slowest", 0},
             {SCA_SPD, TR(gui_sweatbox_aircraft_final_speed), "fas", 0}};
    const struct nk_user_font *f = t->f->f->small;
    int on[4], n = 0, off = ctl_off(t);
    size_t i;
    float all = 0.0f, spare;
    sca_numbers v;
    char back[24];
    ctl_numbers(t, &v);
    for (i = 0; i < sizeof R / sizeof *R && n < 4; i++) {
        if (R[i].which != t->act->cell || (R[i].line[0] != '\0' && !sca_can(s, R[i].line)))
            continue;
        if (strcmp(R[i].line, "rejoin") == 0 && sca_assigned(s, SCA_HDG, back) < 0)
            continue;
        all += gw_text_w(f, text_get(text_lang_now, R[i].label));
        on[n++] = (int)i;
    }
    if (n == 0)
        return 0.0f;
    spare = (w - GAP * (float)(n - 1) - all) / (float)n;
    spare = spare > 26.0f ? 26.0f : spare;
    for (i = 0; i < (size_t)n; i++) {
        const char *label = text_get(text_lang_now, R[on[i]].label);
        float bw = gw_text_w(f, label) + spare;
        struct nk_rect r = nk_rect(x, y, bw, ROW_H);
        int turn = R[on[i]].turn, grey = off ? off : turn != 0 && !(sca_filled(&v) & SCA_HDG) ? LOOK_WHY(OFF_HDG) : 0;
        sca_action a;
        ctl_count(t, 1);
        if (turn != 0)
            (void)sca_say_numbers(s, &v, turn, &a);
        if (ctl_button(t, r, "", turn != 0 ? a.line : R[on[i]].line, SCT_PLAIN | LOOK_QUIET | grey) && !grey) {
            if (turn != 0)
                send_numbers(t, s, turn);
            else {
                ctl_say(t, s->a->session, R[on[i]].line);
                ctl_numbers_said(t, R[on[i]].which);
                t->act->cell = 0;
                sbw_focus(t->w, 0, 0);
            }
        }
        ctl_text(t, x + spare / 2.0f, y + (ROW_H - f->height) / 2.0f, bw, label, f, grey ? nk_rgb(74, 84, 98) : GW_TEXT);
        x += bw + GAP;
    }
    return ROW_H + GAP;
}

/* At the runway a heading goes along with the take-off: a line with a field, the other numbers mean nothing yet. */
static float take_off_heading(ctl *t, const sca_seen *s, float x, float y, float w)
{
    int off = ctl_off(t);
    char back[24];
    int want = sca_assigned(s, SCA_HDG, back);
    nk_flags fl;
    struct nk_rect r = nk_rect(x + w - 64.0f, y, 64.0f, 27.0f);
    char z[8] = "";
    ctl_count(t, 1);
    ctl_text(t, x, y + 6.0f, w - 70.0f, T(gui_sweatbox_aircraft_heading_after), t->f->f->small, GW_DIM);
    if (want >= 0)
        ctl_num(z, sizeof z, want == 0 ? 360 : want, 3);
    if (off) {
        ctl_text_right(t, x + w, y + 6.0f, z, t->f->f->small, GW_OK);
        return 27.0f + PART_GAP;
    }
    gw_at(t->f->ctx, r);
    fl = sbw_edit(t->f, EDIT_HDG, t->hdg, 7, nk_filter_ascii, z, (nk_flags)NK_EDIT_FIELD | (nk_flags)NK_EDIT_SIG_ENTER);
    if (fl & NK_EDIT_ACTIVE)
        t->act->cell = SCA_HDG;
    t->act->take_off = (fl & NK_EDIT_COMMITED) != 0;
    return 27.0f + PART_GAP;
}

static float numbers(ctl *t, const sca_seen *s, float x, float y, float w)
{
    int shown = sca_cells(s), i, k = 0;
    float each = (w - 2.0f * GAP) / 3.0f, y0 = y;
    sca_numbers n;
    sca_action a;
    if (shown == 0) {
        t->act->cell = 0;
        return 0.0f;
    }
    if (t->act->cell_new > 0)
        t->act->cell_new--;
    else if (sbw_focused(t->w) < EDIT_HDG || sbw_focused(t->w) > EDIT_SPD)
        if (t->hdg[0] == '\0' && t->alt[0] == '\0' && t->spd[0] == '\0')
            t->act->cell = 0;
    if (shown == SCA_HDG)
        return take_off_heading(t, s, x, y, w);
    for (i = 0; i < 3; i++)
        if (shown & CELL[i].which)
            cell(t, s, i, nk_rect(x + (each + GAP) * (float)k++, y, each, CELL_H), shown);
    y += CELL_H + GAP;
    if (t->act->cell != 0)
        y += cell_row(t, s, x, y, w);
    ctl_numbers(t, &n);
    if (sca_say_numbers(s, &n, 0, &a) != 0) { /* alone, by mouse; Enter does the same */
        if (ctl_say_button(t, nk_rect(x, y, w, ACT_H), &a, 0))
            send_numbers(t, s, 0);
        y += ACT_H + GAP;
    }
    return y - y0 + PART_GAP - GAP;
}

/* ---- the instructions -------------------------------------------------------------------------------------- */

static float label_w(const ctl *t, const sca_action *a)
{
    return gw_text_w(t->f->f->ui, a->label) + (asks(a->line) || a->what == SCA_ENTERS ? gw_text_w(t->f->f->ui, "\xe2\x80\xa6") : 0.0f) + 20.0f;
}

static void press(ctl *t, const sca_seen *s, const sca_action *a, int used, int came)
{
    if (too_soon(t, came))
        return;
    ctl_do(t, s->a->session, a);
    ctl_numbers_said(t, used);
}

/* Two in a row where both fit: halves, or as wide as each needs; else one alone, and the last one is no wider than half. Those that would
 * come below `end`, in a window as low as it can be and a longer language, are in "More..." only. */
static float buttons(ctl *t, const sca_seen *s, const sca_action *v, size_t n, float x, float y, float w, float end)
{
    float y0 = y;
    size_t i = 0;
    int k;
    sca_numbers num;
    ctl_numbers(t, &num);
    while (i < n && (i == 0 || y + ACT_H <= end)) {
        sca_action a[2];
        int used[2] = {0, 0}, two = i + 1u < n && v[i].kind != SCT_FIRST;
        float left = w, l0, l1 = 0.0f;
        used[0] = sca_with(s, &v[i], &num, &a[0]);
        l0 = label_w(t, &a[0]);
        if (two) {
            used[1] = sca_with(s, &v[i + 1u], &num, &a[1]);
            l1 = label_w(t, &a[1]);
            two = l0 + l1 <= w - GAP;
            left = !two ? w : l0 <= (w - GAP) / 2.0f && l1 <= (w - GAP) / 2.0f ? (w - GAP) / 2.0f : l0 + (w - GAP - l0 - l1) / 2.0f;
        }
        if (!two && i + 1u == n && i > 0 && v[i].kind != SCT_FIRST && l0 <= (w - GAP) / 2.0f)
            left = (w - GAP) / 2.0f; /* the last one, alone: no wider than those above */
        for (k = 0; k <= two; k++) {
            struct nk_rect r = k == 0 ? nk_rect(x, y, left, ACT_H) : nk_rect(x + left + GAP, y, w - left - GAP, ACT_H);
            int came = just_came(t, r, v[i + (size_t)k].line); /* without the numbers: those were typed */
            if (ctl_say_button(t, r, &a[k], 0))
                press(t, s, &a[k], used[k], came);
        }
        y += ACT_H + GAP;
        i += two ? 2u : 1u;
    }
    return y - y0;
}

/* Do they need two rows? */
static int two_rows(const ctl *t, float w, const char *const *name, int n)
{
    float spare = w - 3.0f * (float)(n - 1);
    int i;
    for (i = 0; i < n; i++)
        spare -= gw_text_w(t->f->f->small, name[i]);
    return n > 2 && spare < 6.0f * (float)n;
}

/* Up to four choices in one row, each as wide as its text needs; or two and two where they do not fit (a longer language). line: the command
 * of each, for the line at the bottom, or NULL. Returns the height it takes. */
static float four(ctl *t, float x, float y, float w, const char *const *name, const char *const *line, int n, int *on)
{
    const struct nk_user_font *f = t->f->f->small;
    float spare = w - 3.0f * (float)(n - 1), half = (w - 3.0f) / 2.0f, x1 = x;
    int i, two = two_rows(t, w, name, n);
    ctl_count(t, n);
    for (i = 0; i < n; i++)
        spare -= gw_text_w(f, name[i]);
    for (i = 0; i < n && line != NULL; i++) {
        float each = gw_text_w(f, name[i]) + spare / (float)n;
        struct nk_rect r = two ? nk_rect(x + (half + 3.0f) * (float)(i % 2), y + 28.0f * (float)(i / 2), half, 25.0f) : nk_rect(x1, y, each, 25.0f);
        x1 += each + 3.0f;
        if (over(t, r))
            ctl_tip(t, r, line[i]);
    }
    if (two) {
        int a = *on < 2 ? *on : -1, b = *on >= 2 ? *on - 2 : -1, wa = a, wb = b;
        (void)ctl_choices(t, x, y, w, name, 2, &a);
        (void)ctl_choices(t, x, y + 28.0f, n > 3 ? w : half, name + 2, n - 2, &b);
        *on = a != wa ? a : b != wb ? b + 2 : *on;
    } else
        (void)ctl_choices_snug(t, x, y, w, name, n, on, 1);
    return two ? 56.0f : 28.0f;
}

/* How it lands, in small choices of which one is on: the height it will take, and drawing it. */
static float landings_h(const ctl *t, const sca_seen *s, float w)
{
    sca_action v[4];
    const char *name[4];
    int i, n = (int)sca_landings(s, v);
    for (i = 0; i < n; i++)
        name[i] = v[i].label;
    return n == 0 ? 0.0f : two_rows(t, w, name, n) ? 59.0f : 31.0f;
}

static float landings(ctl *t, const sca_seen *s, float x, float y, float w)
{
    sca_action v[4];
    const char *name[4], *line[4];
    float h;
    int i, on = 0, n = (int)sca_landings(s, v), was, came, off = ctl_off(t);
    if (n == 0)
        return 0.0f;
    for (i = 0; i < n; i++) {
        name[i] = v[i].label;
        line[i] = v[i].line;
        on = v[i].kind == SCT_ON ? i : on;
    }
    was = on;
    y += 3.0f;
    came = just_came(t, nk_rect(x, y, w, 25.0f), v[0].line);
    if (off) {
        ctl_count(t, n);
        ctl_text(t, x, y + 5.0f, w, v[on].label, t->f->f->small, GW_DIM);
        return 28.0f;
    }
    h = four(t, x, y, w, name, line, n, &on);
    if (on != was && !too_soon(t, came))
        ctl_say(t, s->a->session, v[on].line);
    return h + 3.0f;
}

/* Into the circuit: the runway, the side, where it begins; and the button that says it. */
static float pattern_form(ctl *t, const sca_seen *s, float x, float y, float w)
{
    ctl_act *p = t->act;
    char names[24][SBX_NAME_MAX + 1];
    const char *side[2], *part[SCA_PARTS];
    float y0 = y;
    int n = 0, i, rw = 0, right;
    sca_action a, with;
    sca_numbers num;
    if (p->form_ac != s->a->session) { /* as it would come from where it is */
        p->form_ac = s->a->session;
        sca_runway(s, p->form_rwy);
        p->form_part = sca_joins(s, &p->form_side);
    }
    ctl_runway_ends(t->apt, names, 24, &n);
    for (i = 0; i < n; i++)
        rw = strcmp(names[i], p->form_rwy) == 0 ? i : rw;
    ctl_text(t, x, y + 4.0f, w - 40.0f, T(gui_sweatbox_action_enter_pattern), t->f->f->small, GW_DIM);
    gw_at(t->f->ctx, nk_rect(x + w - 20.0f, y - 2.0f, 26.0f, 26.0f));
    ctl_count(t, 1);
    if (gw_button_flat(t->f->ctx, "x", GW_DIM))
        p->form = 0;
    y += 26.0f;
    y += ctl_runways(t, x, y, w, names, n, &rw) + 3.0f;
    ctl_count(t, n);
    if (n > 0)
        gw_copy(p->form_rwy, sizeof p->form_rwy, names[rw]);
    part[SCA_CROSSWIND_LEG] = T(gui_sweatbox_aircraft_part_crosswind);
    part[SCA_DOWNWIND_LEG] = T(gui_sweatbox_aircraft_part_downwind);
    part[SCA_BASE_LEG] = T(gui_sweatbox_aircraft_part_base);
    part[SCA_STRAIGHT_IN] = T(gui_sweatbox_aircraft_part_final);
    y += four(t, x, y, w, part, NULL, SCA_PARTS, &p->form_part) + 3.0f;
    if (p->form_part != SCA_STRAIGHT_IN) {
        side[0] = T(gui_sweatbox_aircraft_side_left);
        side[1] = T(gui_sweatbox_aircraft_side_right);
        right = p->form_side > 0;
        (void)ctl_choices(t, x, y, w, side, 2, &right);
        p->form_side = right ? 1 : -1;
        ctl_count(t, 2);
        y += 31.0f;
    }
    y += 3.0f;
    if (sca_join(s, p->form_rwy, p->form_side, p->form_part, &a)) {
        int used;
        ctl_numbers(t, &num);
        used = sca_with(s, &a, &num, &with);
        if (ctl_say_button(t, nk_rect(x, y, w, ACT_H), &with, 0)) {
            ctl_say(t, s->a->session, with.line);
            ctl_numbers_said(t, used);
            p->form = 0;
        }
        y += ACT_H + GAP;
    }
    return y - y0;
}

/* ---- the whole ------------------------------------------------------------------------------------------------ */

void ctl_side(ctl *t, struct nk_rect r)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const v2_sbx_aircraft *a = ctl_sel(t);
    ctl_act *p = t->act;
    float x = r.x + PAD, w = r.w - 2.0f * PAD, y = r.y + 10.0f, foot, bottom = r.y + r.h - 10.0f;
    sca_action v[SCA_BUTTONS], around, more, with;
    sca_numbers num;
    sca_seen s;
    size_t n;
    int goes, choosing;
    p->controls = p->singles = p->words = p->take_off = 0;
    nk_fill_rect(cv, r, 0.0f, GW_PANEL);
    nk_stroke_line(cv, r.x + 0.5f, r.y, r.x + 0.5f, r.y + r.h, 1.0f, GW_LINE);
    if (t->side == SIDE_ADD) {
        ctl_add_side(t, r);
        return;
    }
    if (a == NULL) /* the panel is only there for one, or while some are added */
        return;
    ctl_seen(t, a, &s);
    n = sca_actions(&s, v);
    goes = sca_go_around(&s, &around);
    if (p->form && p->form_ac != 0 && p->form_ac != a->session) /* it was opened for another one */
        p->form = 0;
    spots_begin(t, a->session);
    y += head(t, a, x, y, w);
    y += doing(t, a, x, y, w, r.h < 460.0f ? 1 : 2);
    foot = bottom - (goes ? 2.0f * ACT_H + GAP : ACT_H);
    /* in a low window the list of approaches, and the flight plan while it is being changed, has the place of the numbers and buttons until one is chosen: those with numbers in them need more */
    ctl_numbers(t, &num);
    choosing = !p->folded && ((r.h < (sca_filled(&num) ? 680.0f : 560.0f) && t->nav->pick != PICK_NONE && t->nav->panel_ac == a->session) ||
                              (r.h < 640.0f && ctl_filed_open(t, a->session)));
    p->choosing = choosing;
    if (!choosing)
        y += numbers(t, &s, x, y, w);
    if (p->form && (n == 0 || !sca_can(&s, "ef "))) /* it went where there is no circuit to enter */
        p->form = 0;
    if (choosing) {
        y -= GAP; /* nothing of it is here */
    } else if (p->form)
        y += pattern_form(t, &s, x, y, w);
    else {
        y += buttons(t, &s, v, n, x, y, w, foot - GAP - landings_h(t, &s, w));
        y += landings(t, &s, x, y, w);
    }
    y += GAP;
    if (p->take_off) { /* Enter says what the button says, "Heading 250, cleared for take-off 28L" */
        size_t i;
        ctl_numbers(t, &num);
        for (i = 0; i < n && v[i].what != SCA_TAKEOFF; i++) {}
        if (i < n && !wrong_number(t, &num) && (goes = sca_with(&s, &v[i], &num, &with)) != 0)
            press(t, &s, &with, goes, 0);
        goes = 0;
    }
    /* at the bottom, always at the same place */
    foot = bottom - ACT_H;
    memset(&more, 0, sizeof more);
    gw_copy(more.label, sizeof more.label, T(gui_sweatbox_aircraft_more));
    ctl_count(t, 1);
    if (ctl_button(t, nk_rect(x, foot, w, ACT_H), more.label, "", SCT_PLAIN | LOOK_ASK | LOOK_QUIET)) {
        ctl_menu_open(t, a->session, -1.0f, 0.0f);
        p->menu_x = r.x;
        p->menu_y = r.y + r.h;
    }
    if (goes) {
        int used, came;
        foot -= ACT_H + GAP;
        ctl_numbers(t, &num);
        used = sca_with(&s, &around, &num, &with);
        came = just_came(t, nk_rect(x, foot, w, ACT_H), around.line);
        if (ctl_say_button(t, nk_rect(x, foot, w, ACT_H), &with, 0))
            press(t, &s, &with, used, came);
    }
    ctl_plan_part(t, a, &s, nk_rect(r.x, y, r.w, foot - 10.0f - y), PAD);
}

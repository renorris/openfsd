/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab: the airports that one can go to. The list under the airport button, and the field that a session begins with: the
 * same rows, keys and meaning of Enter. Which airports there are is in sbxplace.h, where the map goes in ui_sbxground.c. See
 * ui_sbxctl.h. */
#include "gui/ui_sbxctl.h"

#include <string.h>

#define LIST_W 400.0f
#define ROW_H 28.0f
#define HEAD_H 26.0f
#define ROWS_H 316.0f        /* the rows of the list: it does not grow and shrink while one types */
#define START_ROWS 7         /* as many under the field of the first page */
#define CODE_W 58.0f

static const struct nk_color C_NONE = {0, 0, 0, 0};

void ctl_airport_facts(uint32_t aircraft, uint32_t waiting, int worked, char *out, size_t cap)
{
    if (waiting > 0)
        (void)text_snprintf(out, cap, T(gui_sweatbox_place_waiting), (int)aircraft, (int)waiting);
    else if (!worked && aircraft == 0)
        gw_copy(out, cap, T(gui_sweatbox_place_alone));
    else
        (void)text_snprintf(out, cap, TN(gui_sweatbox_desk_aircraft, aircraft), (int)aircraft);
}

/* ---- what is found ------------------------------------------------------------------------- */

/* Another text, other airports or another answer of the server: look again. The row that the keys are at stays that airport. */
static void search(ctl *t)
{
    ctl_places *p = &t->places;
    const v2_sbx_found *x;
    const char *of = "";
    const int same = strcmp(p->find, p->searched) == 0;
    char at[8] = "";
    int i;
    sbw_find(t->w, SBW_FIND_GO, p->find);
    if (!p->fresh && same && p->gen == t->v->gen)
        return;
    if (same && p->on >= 0 && p->on < p->n)
        gw_copy(at, sizeof at, p->row[p->on].icao);
    if (!same || p->fresh)
        p->asked = t->now;
    gw_copy(p->searched, sizeof p->searched, p->find);
    p->gen = t->v->gen;
    x = sbxc_found(sbw_box(t->w), SBW_FIND_GO, &of);
    p->n = (int)spl_find(p->find, t->v, x, of, p->row, PLACES_MAX);
    p->on = -1;
    for (i = 0; at[0] != '\0' && i < p->n; i++)
        if (strcmp(p->row[i].icao, at) == 0)
            p->on = i;
    if (!same)
        p->y = 0;
    p->fresh = 0;
}

/* Why there are not all airports: the server has them from X-Plane, once an administrator has added them. NULL: they are there. */
const char *ctl_source_lack(const ctl *t, char *z, size_t cap)
{
    const v2_sbx_source *s = &t->v->source;
    if (s->state == V2_SBX_SOURCE_OFF)
        return T(gui_sweatbox_place_source_off);
    if (s->state == V2_SBX_SOURCE_FAILED)
        return T(gui_sweatbox_place_source_failed);
    if (s->state != V2_SBX_SOURCE_COMING)
        return NULL;
    (void)text_snprintf(z, cap, T(gui_sweatbox_place_source_coming), (int)NK_MIN(s->percent, 100));
    return z;
}

/* The row that Enter means, -1 none. */
static int meant(const ctl *t)
{
    const ctl_places *p = &t->places;
    if (p->on >= 0 && p->on < p->n)
        return p->on;
    return p->find[0] != '\0' && p->n > 0 ? (int)spl_best(p->find, p->row, (size_t)p->n) : -1;
}

/* Why this one cannot be chosen: 0, or LOOK_WHY. The map goes to one of the session without asking anybody. */
static int off(const ctl *t, const spl_row *r) { return r->here && r->worked ? 0 : t->s == NULL ? ctl_off_load(t) : ctl_off(t); }

/* Go there. look: only that, nobody works it because of this. */
static void choose(ctl *t, const spl_row *r, int look)
{
    char line[V2_SBX_FILENAME_MAX + 16];
    const spl_row to = *r; /* the rows can be others after what follows */
    const char *name = to.file[0] != '\0' ? to.file : to.icao;
    if (off(t, &to))
        return;
    look = look && t->s != NULL && ctl_airports_known(t);
    t->menu = MENU_SHUT;
    if (t->s != NULL) {
        sbw_focus(t->w, 0, 0);
        ctl_desk_go(t, DESK_SHUT);
    } else { /* the page stays until the session is here, and says what is loaded; if that is refused, something else can be typed */
        gw_copy(t->places.find, sizeof t->places.find, name);
        gw_copy(t->places.put, sizeof t->places.put, name);
        sbw_focus(t->w, EDIT_PLACE, 1);
    }
    if (to.here && (to.worked || look)) {
        ctl_ground_go(t, to.icao);
        return;
    }
    if (!look) {
        sbw_conf_set(t->w, CTL_CONF_AIRPORT, name);
        gw_copy(t->first_at, sizeof t->first_at, name); /* the form for its first aircraft follows, if there are none */
    }
    t->starting = t->s == NULL;
    if (spl_line(&to, look, line, sizeof line))
        ctl_say(t, 0, line);
    ctl_ground_go(t, name);
}

static void move(ctl *t, int by, float seen)
{
    ctl_places *p = &t->places;
    float top = 0.0f;
    int i, at = p->on < 0 ? (by > 0 ? meant(t) : p->n) : p->on;
    if (p->n == 0)
        return;
    if (p->on < 0 && by > 0 && at >= 0 && p->find[0] == '\0')
        at = -1;
    p->on = at + by < 0 ? 0 : at + by >= p->n ? p->n - 1 : at + by;
    for (i = 0; i < p->on; i++)
        top += ROW_H + (i == 0 || p->row[i].here != p->row[i - 1].here ? HEAD_H : 0.0f);
    if (p->on == 0)
        p->y = 0;
    else if (top < (float)p->y)
        p->y = (nk_uint)top;
    else if (top + ROW_H + HEAD_H > (float)p->y + seen)
        p->y = (nk_uint)(top + ROW_H + HEAD_H - seen);
}

/* The arrows are the list's while its field has the keyboard. */
static void keys(ctl *t, float seen)
{
    struct nk_context *ctx = t->f->ctx;
    if (ctl_key_taken(ctx, NK_KEY_DOWN))
        move(t, 1, seen);
    else if (ctl_key_taken(ctx, NK_KEY_UP))
        move(t, -1, seen);
}

/* The server has not answered yet what is typed now. */
static int looking(const ctl *t)
{
    const char *of = "";
    return ctl_airports_known(t) && !ctl_off_net(t) && (sbxc_found(sbw_box(t->w), SBW_FIND_GO, &of) == NULL || strcmp(of, t->places.find) != 0);
}

/* ... and that has been so for a while: it is shown in its field. */
static int looks_long(ctl *t, struct nk_rect at)
{
    if (t->places.find[0] == '\0' || !looking(t) || !ctl_wait_shown(t, t->places.asked))
        return 0;
    ctl_spinner(t, at.x + at.w - 18.0f, at.y + at.h / 2.0f, 5.5f, GW_DIM);
    return 1;
}

/* How high that is under a list so wide, 0: there is nothing to say. */
static float source_h(const ctl *t, float w, const char *lack)
{
    const float bar = t->f->ctx->style.window.scrollbar_size.x;
    return lack != NULL ? gw_lines(nk_window_get_canvas(t->f->ctx), t->f->f->small, lack, 0, 0, w - 2.0f * GW_EDGE - bar, GW_DIM, 0) + 14.0f : 0.0f;
}

/* The rows, in `body`: 1 when one was chosen. */
static int rows(ctl *t, struct nk_rect body, struct nk_color ground)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv;
    const struct nk_input *in = &ctx->input;
    const gui_fonts *f = t->f->f;
    ctl_places *p = &t->places;
    const int enter = meant(t), look = in->keyboard.keys[NK_KEY_SHIFT].down;
    const int heads = p->n == 0 ? 0 : p->row[0].here && !p->row[p->n - 1].here ? 2 : 1;
    char why_not[300];
    const char *lack = ctl_source_lack(t, why_not, sizeof why_not);
    const float tall = ROW_H * (float)(p->n > 0 ? p->n : 1) + HEAD_H * (float)heads + 6.0f + source_h(t, body.w, lack);
    struct nk_vec2 o;
    float w, y;
    int i, hit = -1;
    if (!ctl_scroll_begin(t, "sbx-places", body, &p->x, &p->y, tall, ground, &o, &w))
        return 0;
    cv = nk_window_get_canvas(ctx);
    y = o.y;
    if (p->n == 0) {
        ctl_text(t, o.x + GW_EDGE, y + 6.0f, w - 2.0f * GW_EDGE, p->find[0] == '\0' ? T(gui_sweatbox_place_empty) : looking(t) ? T(gui_sweatbox_place_looking) : T(gui_sweatbox_place_none), f->ui, GW_DIM);
        y += ROW_H + 6.0f;
    }
    for (i = 0; i < p->n; i++) {
        const spl_row *r = &p->row[i];
        struct nk_style_button b = ctx->style.button;
        struct nk_rect k;
        const int why = off(t, r);
        char z[96] = "", line[V2_SBX_FILENAME_MAX + 16];
        float fw;
        int press;
        if (i == 0 || r->here != p->row[i - 1].here) {
            gw_text(cv, o.x + GW_EDGE, y + 8.0f, r->here ? T(gui_sweatbox_place_here) : p->find[0] != '\0' ? T(gui_sweatbox_place_all) : T(gui_sweatbox_place_library), f->small, GW_FAINT);
            y += HEAD_H;
        }
        k = nk_rect(o.x + 5.0f, y, w - 10.0f, ROW_H);
        y += ROW_H;
        if (k.y + k.h < body.y || k.y > body.y + body.h)
            continue;
        b.normal = nk_style_item_color(i == enter ? GW_ACCENT_DIM : C_NONE);
        b.hover = b.active = nk_style_item_color(why ? C_NONE : i == enter ? GW_ACCENT_DIM : GW_HOVER);
        b.border = 0.0f;
        b.rounding = 4.0f;
        gw_at(ctx, k);
        press = nk_button_label_styled(ctx, &b, "");
        (void)spl_line(r, 0, line, sizeof line);
        if (ctl_meant(t, k, r->icao, line, press && !why))
            hit = i;
        if (why)
            ctl_grey(t, k, why);
        if (r->here)
            ctl_airport_facts(r->aircraft, r->waiting, r->worked, z, sizeof z);
        fw = z[0] != '\0' ? gw_text_w(f->small, z) + 10.0f : 0.0f;
        ctl_text(t, k.x + GW_EDGE - 5.0f, k.y + 6.0f, CODE_W, r->icao, f->bold, why ? nk_rgb(74, 84, 98) : GW_TEXT);
        ctl_text(t, k.x + GW_EDGE - 5.0f + CODE_W, k.y + 6.0f, k.w - CODE_W - GW_EDGE - fw, r->guess ? T(gui_sweatbox_place_guess) : r->name, f->ui, why ? nk_rgb(74, 84, 98) : GW_DIM);
        ctl_text_right(t, k.x + k.w - GW_EDGE + 5.0f, k.y + 7.0f, z, f->small, r->waiting > 0 ? GW_WARN : GW_FAINT);
    }
    if (lack != NULL)
        (void)gw_lines(cv, f->small, lack, o.x + GW_EDGE, y + 8.0f, w - 2.0f * GW_EDGE, GW_DIM, 1);
    ctl_scroll_end(t);
    if (hit >= 0)
        choose(t, &p->row[hit], look);
    return hit >= 0;
}

/* The field: 1 when Enter was pressed in it. */
static int field(ctl *t, struct nk_rect r, const char *hint)
{
    return (ctl_find(t, r, EDIT_PLACE, t->places.find, (int)sizeof t->places.find, hint, NK_EDIT_SIG_ENTER) & NK_EDIT_COMMITED) != 0;
}

/* ---- the list under the airport button --------------------------------------------------------- */

void ctl_places_open(ctl *t, struct nk_rect under)
{
    ctl_places *p = &t->places;
    ctl_drop_open(t, MENU_PLACES, under);
    p->find[0] = '\0';
    p->fresh = 1;
    p->on = -1;
    p->y = 0;
    sbw_focus(t->w, EDIT_PLACE, 0);
}

/* The airport that the map is at runs by itself from now on, or is worked again. */
static void foot(ctl *t, struct nk_rect r)
{
    const sbxc_airport *a = sbxc_airport_of(sbw_box(t->w), t->ground.at);
    const float each = (r.w - 8.0f) / 2.0f;
    const int works = a != NULL && (a->r.worked || a->r.primary), old = !ctl_airports_known(t);
    char z[96], line[24];
    gm_str s;
    if (ctl_button(t, nk_rect(r.x, r.y, each, r.h), T(gui_sweatbox_place_whole), "", SCT_PLAIN)) {
        t->menu = MENU_SHUT;
        sbw_focus(t->w, 0, 0);
        ctl_desk_go(t, DESK_SHUT);
        ctl_fit_all(t, 1);
    }
    if (a == NULL || old)
        return;
    (void)text_snprintf(z, sizeof z, works ? T(gui_sweatbox_place_let_alone) : T(gui_sweatbox_place_work), a->r.icao);
    gm_str_init(&s, line, sizeof line);
    gm_str_puts(&s, "airport ");
    gm_str_puts(&s, a->r.icao);
    gm_str_puts(&s, works ? " off" : "");
    if (ctl_button(t, nk_rect(r.x + each + 8.0f, r.y, each, r.h), z, line, SCT_PLAIN | LOOK_QUIET | ctl_off(t))) {
        t->menu = MENU_SHUT;
        sbw_focus(t->w, 0, 0);
        ctl_say(t, 0, line);
    }
}

void ctl_places_draw(ctl *t)
{
    struct nk_context *ctx = t->f->ctx;
    const struct nk_input *in = &ctx->input;
    const struct nk_rect *a = &t->f->area, *u = &t->menu_at;
    ctl_places *p = &t->places;
    const int several = t->v->nairports > 1;
    const float under = several ? 28.0f + 2.0f * GW_EDGE : 0.0f, wide = NK_MIN(LIST_W, a->w - 12.0f);
    float h = 48.0f + ROWS_H + under;
    struct nk_rect r;
    int enter;
    h = NK_MIN(h, a->h - 12.0f);
    r = nk_rect(NK_MIN(u->x, a->x + a->w - 6.0f - wide), u->y + u->h + 4.0f, wide, h);
    ctl_card(nk_window_get_canvas(ctx), r);
    if (t->f->live)
        keys(t, h - 48.0f - under);
    enter = field(t, nk_rect(r.x + GW_EDGE, r.y + 10.0f, r.w - 2.0f * GW_EDGE, 28.0f), T(gui_sweatbox_place_find));
    search(t);
    (void)looks_long(t, nk_rect(r.x + GW_EDGE, r.y + 10.0f, r.w - 2.0f * GW_EDGE, 28.0f));
    if (enter && meant(t) >= 0) {
        choose(t, &p->row[meant(t)], in->keyboard.keys[NK_KEY_SHIFT].down);
        return;
    }
    if (enter) /* it stays: something else may be typed */
        sbw_focus(t->w, EDIT_PLACE, 1);
    if (rows(t, nk_rect(r.x + 1.0f, r.y + 46.0f, r.w - 2.0f, h - 48.0f - under), nk_rgb(26, 33, 43)))
        return;
    if (several) {
        nk_stroke_line(nk_window_get_canvas(ctx), r.x + GW_EDGE, r.y + h - under + 0.5f, r.x + r.w - GW_EDGE, r.y + h - under + 0.5f, 1.0f, nk_rgb(46, 56, 69));
        foot(t, nk_rect(r.x + GW_EDGE, r.y + h - under + GW_EDGE, r.w - 2.0f * GW_EDGE, 28.0f));
    }
    if (t->menu == MENU_PLACES && nk_input_is_mouse_pressed(in, NK_BUTTON_LEFT) && !gw_in_rect(r, in->mouse.pos.x, in->mouse.pos.y)) {
        t->menu = MENU_SHUT;
        sbw_focus(t->w, 0, 0);
    }
}

/* ---- the page that a session begins with ------------------------------------------------------------ */

/* The airport of the last time, or one that this server has, stands in the field until something is typed. */
static void propose(ctl *t)
{
    ctl_places *p = &t->places;
    const char *last = sbw_conf(t->w, CTL_CONF_AIRPORT);
    size_t i;
    if (p->put[0] != '\0' || p->find[0] != '\0')
        return;
    for (i = 0; last[0] == '\0' && i < t->v->nfiles; i++)
        if (t->v->files[i].kind == V2_SBX_F_AIRPORT)
            last = t->v->files[i].name;
    if (last[0] == '\0')
        return;
    gw_copy(p->put, sizeof p->put, last);
    gw_copy(p->find, sizeof p->find, last);
    p->fresh = 1;
    if (sbw_focused(t->w) == EDIT_PLACE)
        sbw_focus(t->w, EDIT_PLACE, 1); /* what is typed takes its place */
}

void ctl_start_shown(ctl *t)
{
    ctl_places *p = &t->places;
    memset(p, 0, sizeof *p);
    p->fresh = 1;
    p->on = -1;
    sbw_focus(t->w, EDIT_PLACE, 1);
}

int ctl_start_listed(const ctl *t)
{
    const ctl_places *p = &t->places;
    return sbw_focused(t->w) == EDIT_PLACE && p->find[0] != '\0' && strcmp(p->find, p->put) != 0;
}

struct nk_rect ctl_start_field(ctl *t, float x, float *y, float w)
{
    const gui_fonts *f = t->f->f;
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    ctl_places *p = &t->places;
    const float bw = ctl_row_button_w(t);
    const struct nk_rect at = nk_rect(x, *y, w - bw - 8.0f, 36.0f);
    const char *about;
    const spl_row *r;
    char z[300], waits[300];
    const int off_load = ctl_off_load(t), pressed = t->wait.what == WAIT_AIRPORT || t->wait.what == WAIT_OPEN;
    int enter, i, looks;
    float h;
    propose(t);
    if (t->f->live && sbw_focused(t->w) == EDIT_PLACE)
        keys(t, ROW_H * (float)START_ROWS);
    enter = field(t, at, T(gui_sweatbox_place_start_hint));
    search(t);
    looks = looks_long(t, at);
    i = meant(t);
    r = i >= 0 ? &p->row[i] : NULL;
    if (r != NULL && !ctl_start_listed(t) && r->name[0] != '\0' && !slice_eq(slice_cstr(r->name), slice_cstr(p->find))) { /* what that is */
        const float from = at.x + 14.0f + gw_text_w(f->ui, p->find) + 14.0f;
        ctl_text(t, from, at.y + (at.h - f->ui->height) / 2.0f, at.x + at.w - (looks ? 32.0f : 10.0f) - from, r->name, f->ui, GW_DIM);
    }
    if ((ctl_button(t, nk_rect(x + w - bw, *y, bw, 36.0f), T(gui_sweatbox_desk_start), "", (pressed ? LOOK_WAIT : off_load ? off_load : p->find[0] != '\0' && i < 0 ? LOOK_WHY(OFF_CODE) : SCT_FIRST) | LOOK_STAYS)) ||
        (enter && !off_load)) {
        if (r != NULL)
            choose(t, r, 0);
        else if (p->find[0] == '\0') { /* a session whose airport comes later */
            t->starting = 0;
            ctl_say(t, 0, "open");
        } else
            sbw_focus(t->w, EDIT_PLACE, 1);
    }
    *y += 36.0f + 10.0f;
    about = ctl_source_lack(t, z, sizeof z);
    if (about == NULL)
        about = t->v->source.state == V2_SBX_SOURCE_READY ? T(gui_sweatbox_place_start_text) : T(gui_sweatbox_place_start_library);
    h = gw_lines(cv, f->ui, about, x, *y, w, GW_DIM, t->wait.what == WAIT_NOTHING);
    if (t->wait.what != WAIT_NOTHING) { /* in the place of that, so that nothing below it moves */
        ctl_wait_words(t, waits, sizeof waits);
        h = NK_MAX(h, gw_lines(cv, f->ui, waits, x, *y, w, GW_TEXT, 1));
    }
    *y += h;
    return at;
}

void ctl_start_list(ctl *t, struct nk_rect at)
{
    const ctl_places *p = &t->places;
    char z[300];
    const float h = p->n == 0 ? ROW_H : ROW_H * (float)NK_MIN(p->n, START_ROWS) + HEAD_H;
    const struct nk_rect r = nk_rect(at.x, at.y + at.h + 4.0f, at.w, h + 10.0f + source_h(t, at.w - 2.0f, ctl_source_lack(t, z, sizeof z)));
    if (!ctl_start_listed(t))
        return;
    ctl_card(nk_window_get_canvas(t->f->ctx), r);
    (void)rows(t, nk_rect(r.x + 1.0f, r.y + 2.0f, r.w - 2.0f, r.h - 4.0f), nk_rgb(26, 33, 43));
}

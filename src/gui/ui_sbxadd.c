/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab: the form for new aircraft. It asks where, what and how many, in lists that hang down; the rest is folded.
 * "Add" closes it and selects what is new; a click on the map (ui_sbxmap.c) adds one and leaves it open for the next. What it
 * knows without a window is in sbxadd.h; see ui_sbxctl.h. */
#include "gui/ui_sbxctl.h"

#include <math.h>
#include <string.h>

#include "sweatbox/types.h"

#define LABEL_W 84.0f     /* the labels before the lists, at least and at most */
#define LABEL_MOST 124.0f
#define FIELD_H 28.0f
#define STEP 36.0f         /* from one row of the form to the next */
#define ROW_H 26.0f        /* in a list */
#define ROWS_MAX 640
#define WAIT_S 2.0         /* so long after the answer the new aircraft may take to come */

/* ---- lists that hang down -------------------------------------------------------------------- */

enum { L_NONE = 0, L_PLACE, L_KIND, L_COUNT, L_FAR, L_RULES };

typedef struct {
    char name[28], note[28]; /* the note at the right */
    char value[SBX_NAME_MAX + 1];
    int id;                  /* a kind, a number; -1: the value counts */
    int on;                  /* it is the one that is chosen */
} choice;

static const text_ref COMPASS[8] = {TR(gui_sweatbox_add_north), TR(gui_sweatbox_add_north_east), TR(gui_sweatbox_add_east), TR(gui_sweatbox_add_south_east),
                                    TR(gui_sweatbox_add_south), TR(gui_sweatbox_add_south_west), TR(gui_sweatbox_add_west), TR(gui_sweatbox_add_north_west)};

static void number(char *out, size_t cap, double v)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_fixed(&s, v, v == floor(v) ? 0 : 1);
}

static void miles(char *out, size_t cap, double nm)
{
    char z[16];
    number(z, sizeof z, nm);
    (void)text_snprintf(out, cap, T(gui_sweatbox_add_miles), z);
}

static void degrees(char *out, size_t cap, int v)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_zpad(&s, (uint64_t)v, 3);
    gm_str_puts(&s, "\xc2\xb0");
}

static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

/* 2: it begins with that, 1: it has it, 0: not. */
static int fits(const char *z, const char *find)
{
    size_t i, k;
    for (i = 0; ; i++) {
        for (k = 0; find[k] != '\0' && low(z[i + k]) == low(find[k]); k++) {}
        if (find[k] == '\0')
            return i == 0 ? 2 : 1;
        if (z[i] == '\0')
            return 0;
    }
}

static int typed(const ctl *t, double least, double most, double *v)
{
    return slice_to_double(slice_cstr(t->adding.find), v) == 0 && *v >= least && *v <= most;
}

static choice *put(choice *c, int *n, const char *name, const char *note, const char *value, int id, int on)
{
    if (*n == ROWS_MAX)
        return NULL;
    c += (*n)++;
    gw_copy(c->name, sizeof c->name, name);
    gw_copy(c->note, sizeof c->note, note);
    gw_copy(c->value, sizeof c->value, value);
    c->id = id;
    c->on = on;
    return c;
}

/* Where the next arrival goes: to the others, or where the scenario lets them come later. */
static int runway_used(const ctl *t, char out[SBX_NAME_MAX + 1])
{
    char r = sba_rules(&t->add);
    const char *later = t->air_to[r == 'I'];
    int by = sba_runway(t->apt, t->v->ac, t->v->nac, 1, r, out);
    if (by < 2 && t->s != NULL && t->air_session == t->s->id && later[0] != '\0' && sbx_apt_find(t->apt, SBX_RUNWAY, later, NULL) >= 0) {
        gw_copy(out, SBX_NAME_MAX + 1, later);
        by = 2;
    }
    return by;
}

/* What a list has for the letters typed: how many rows. The numbers say what may be typed there, 0: any name. */
static int rows_of(const ctl *t, int list, choice *c, int *least, int *most)
{
    static const int COUNTS[] = {1, 2, 3, 4, 5, 6, 8, 10, 15, 20}, GAPS[] = {3, 4, 5, 6, 8, 10, 15, 20}, MILES[] = {2, 4, 6, 8, 10, 12, 15, 20, 30, 40};
    const sba_form *f = &t->add;
    const char *find = t->adding.find;
    char z[32], q[32];
    int n = 0, i, pass;
    size_t k;
    double v;
    *least = *most = 0;
    if (list == L_KIND) {
        for (i = 0; i < SBA_KINDS; i++) {
            sba_kind_like(i, z, sizeof z);
            if (find[0] == '\0' || fits(sba_kind_name(i), find) == 2)
                (void)put(c, &n, sba_kind_name(i), i == SBA_MIXED ? T(gui_sweatbox_add_mixed_like) : z, "", i, f->type[0] == '\0' && f->kind == i);
        }
        for (pass = 2; pass > 0 && find[0] != '\0'; pass--)
            for (k = 0; k < sbx_type_count(); k++) {
                const sbx_type *y = sbx_type_at(k);
                if (fits(y->icao, find) == pass && sba_kind_of(y->icao) >= 0)
                    (void)put(c, &n, y->icao, sba_kind_name(sba_kind_of(y->icao)), y->icao, -1, strcmp(y->icao, f->type) == 0);
            }
    } else if (list == L_PLACE && t->add_how == ADD_STAND) {
        if (find[0] == '\0')
            (void)put(c, &n, T(gui_sweatbox_add_any_stand), f->count == 1 ? sba_next_stand(f, t->apt, t->v->ac, t->v->nac) : "", "", -1, f->stand[0] == '\0');
        for (pass = 2; pass > 0; pass--)
            for (k = 0; t->apt != NULL && k < t->apt->ns; k++)
                if (t->apt->s[k].kind == SBX_PARKING && fits(t->apt->s[k].name, find) == pass && sba_stand_free(t->apt, t->v->ac, t->v->nac, k))
                    (void)put(c, &n, t->apt->s[k].name, "", t->apt->s[k].name, -1, strcmp(t->apt->s[k].name, f->stand) == 0);
    } else if (list == L_PLACE && t->add_how == ADD_FINAL) {
        char used[SBX_NAME_MAX + 1];
        int any = runway_used(t, used);
        for (k = 0; t->apt != NULL && k < t->apt->ns; k++)
            for (i = 0; i < 2 && t->apt->s[k].kind == SBX_RUNWAY; i++) {
                const char *end = i ? t->apt->s[k].name2 : t->apt->s[k].name;
                if (end[0] != '\0' && fits(end, find))
                    (void)put(c, &n, end, any && strcmp(end, used) == 0 ? T(gui_sweatbox_add_in_use) : "", end, -1, strcmp(end, f->runway) == 0);
            }
    } else if (list == L_PLACE) {
        *least = 1;
        *most = 360;
        if (typed(t, 1.0, 360.0, &v)) {
            degrees(z, sizeof z, (int)v);
            (void)put(c, &n, z, "", "", (int)v, (int)v == f->bearing);
        } else
            for (i = 0; i < 8; i++) {
                degrees(z, sizeof z, i ? i * 45 : 360);
                if (find[0] == '\0' || fits(text_get(text_lang_now, COMPASS[i]), find) == 2)
                    (void)put(c, &n, text_get(text_lang_now, COMPASS[i]), z, "", i ? i * 45 : 360, (i ? i * 45 : 360) == f->bearing);
            }
    } else if (list == L_COUNT) {
        *least = 1;
        *most = SBA_MOST;
        if (typed(t, 1.0, SBA_MOST, &v)) {
            number(z, sizeof z, floor(v));
            (void)put(c, &n, z, "", "", (int)v, (int)v == f->count);
        } else
            for (i = 0; i < (int)(sizeof COUNTS / sizeof COUNTS[0]) && find[0] == '\0'; i++) {
                number(z, sizeof z, COUNTS[i]);
                (void)put(c, &n, z, "", "", COUNTS[i], COUNTS[i] == f->count);
            }
    } else if (list == L_RULES) {
        if (fits("IFR", find))
            (void)put(c, &n, "IFR", "", "", 'I', sba_rules(f) == 'I');
        if (fits("VFR", find))
            (void)put(c, &n, "VFR", "", "", 'V', sba_rules(f) == 'V');
    } else if (list == L_FAR) {
        int gap = f->count > 1, m = gap ? (int)(sizeof GAPS / sizeof GAPS[0]) : (int)(sizeof MILES / sizeof MILES[0]);
        *least = gap ? 2 : 1;
        *most = gap ? 50 : 60;
        if (typed(t, *least, *most, &v)) {
            v = floor(v * 2.0 + 0.5) / 2.0;
            miles(z, sizeof z, v);
            number(q, sizeof q, v);
            (void)put(c, &n, z, "", q, -1, 0);
        } else if (find[0] == '\0') {
            if (!gap && t->add_how == ADD_FINAL) {
                sba_form next = *f;
                next.miles = 0.0;
                miles(z, sizeof z, sba_first(&next, t->apt, t->v->ac, t->v->nac));
                (void)put(c, &n, z, T(gui_sweatbox_add_last), "0", -1, f->miles <= 0.0);
            }
            for (i = 0; i < m; i++) {
                v = gap ? GAPS[i] : MILES[i];
                miles(z, sizeof z, v);
                number(q, sizeof q, v);
                (void)put(c, &n, z, "", q, -1, gap ? v == f->gap : v == (t->add_how == ADD_FINAL ? f->miles : sba_first(f, t->apt, t->v->ac, t->v->nac)));
            }
        }
    }
    return n;
}

static void take(ctl *t, int list, const choice *c)
{
    sba_form *f = &t->add;
    double v = 0.0;
    if (list == L_KIND) {
        gw_copy(f->type, sizeof f->type, c->value);
        f->kind = c->id >= 0 ? c->id : sba_kind_of(c->value);
        f->rules = 0;
    } else if (list == L_COUNT)
        f->count = c->id;
    else if (list == L_RULES)
        f->rules = (char)c->id;
    else if (list == L_FAR) {
        (void)slice_to_double(slice_cstr(c->value), &v);
        if (f->count > 1)
            f->gap = v;
        else
            f->miles = v;
    } else if (t->add_how == ADD_STAND)
        gw_copy(f->stand, sizeof f->stand, c->value);
    else if (t->add_how == ADD_FINAL) {
        gw_copy(f->runway, sizeof f->runway, c->value);
        t->adding.own_runway = 1;
    } else
        f->bearing = c->id;
    t->adding.list = L_NONE;
}

static void hang(ctl *t, struct nk_rect at, struct nk_rect r)
{
    static choice c[ROWS_MAX];
    ctl_adding *a = &t->adding;
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const struct nk_input *in = &ctx->input;
    char was[sizeof a->find], z[80];
    struct nk_rect o, body;
    struct nk_vec2 at0;
    struct nk_style_button b = ctx->style.button;
    float w, tall;
    int i, n, least, most, list = a->list, by = 0;
    const char *hint;
    n = rows_of(t, list, c, &least, &most);
    hint = list == L_KIND ? T(gui_sweatbox_add_find_kind) : most == 360 ? T(gui_sweatbox_add_find_degrees) : most > 0 ? T(gui_sweatbox_add_find_number)
           : T(gui_sweatbox_add_find);
    tall = ROW_H * (float)(n > 0 ? n : 1);
    o = nk_rect(r.x + 13.0f, at.y + at.h + 3.0f, r.w - 26.0f, tall + 42.0f);
    if (o.y + o.h > r.y + r.h - 8.0f && o.h > 42.0f + 6.0f * ROW_H) /* it scrolls, or begins higher up */
        o.h = r.y + r.h - 8.0f - o.y > 42.0f + 6.0f * ROW_H ? r.y + r.h - 8.0f - o.y : 42.0f + 6.0f * ROW_H;
    if (o.y + o.h > r.y + r.h - 8.0f)
        o.y = r.y + r.h - 8.0f - o.h;
    i = a->over.w > 0.0f && nk_input_is_mouse_pressed(in, NK_BUTTON_LEFT) ? gw_in_rect(a->over, in->mouse.pos.x, in->mouse.pos.y) ? 1 : -1 : 0;
    if (i < 0 || (a->typing && sbw_focused(t->w) != EDIT_ADD_FIND)) {
        a->list = L_NONE; /* a press beside it, or Esc */
        return;
    }
    a->typing = sbw_focused(t->w) == EDIT_ADD_FIND;
    if (i > 0) { /* the bar at its side is not what one types into */
        a->typing = 0;
        sbw_focus(t->w, EDIT_ADD_FIND, 0);
    }
    a->over = o;
    nk_fill_rect(cv, nk_rect(o.x + 2.0f, o.y + 4.0f, o.w, o.h), 6.0f, nk_rgba(0, 0, 0, 110));
    nk_fill_rect(cv, o, 6.0f, GW_CARD);
    nk_stroke_rect(cv, o, 6.0f, 1.0f, nk_rgb(66, 80, 98));
    gw_copy(was, sizeof was, a->find);
    if (ctl_find(t, nk_rect(o.x + 6.0f, o.y + 6.0f, o.w - 12.0f, 27.0f), EDIT_ADD_FIND, a->find, (int)sizeof a->find, hint, NK_EDIT_SIG_ENTER) & NK_EDIT_COMMITED)
        by = 2;
    if (strcmp(was, a->find) != 0) {
        n = rows_of(t, list, c, &least, &most);
        a->row = 0;
        a->y = 0;
        tall = ROW_H * (float)(n > 0 ? n : 1);
    }
    for (i = 0; i < n && a->row < 0; i++)
        if (c[i].on) {
            a->row = i;
            by = 3; /* bring it into view */
        }
    a->row = a->row < 0 ? 0 : a->row;
    if (nk_input_is_key_pressed(in, NK_KEY_DOWN) && a->row + 1 < n)
        a->row += by = 1;
    else if (nk_input_is_key_pressed(in, NK_KEY_UP) && a->row > 0) {
        a->row--;
        by = 1;
    }
    a->row = a->row < n ? a->row : n > 0 ? n - 1 : 0;
    if (by == 2 && n > 0) {
        take(t, list, &c[a->row]);
        return;
    }
    if (by == 2) { /* nothing has this name: something else may be typed */
        a->typing = 0;
        sbw_focus(t->w, EDIT_ADD_FIND, 1);
    }
    body = nk_rect(o.x + 1.0f, o.y + 38.0f, o.w - 2.0f, o.h - 42.0f);
    if (n == 0) {
        if (most > 0)
            (void)text_snprintf(z, sizeof z, T(gui_sweatbox_add_no_number), least, most);
        ctl_text(t, o.x + 13.0f, body.y + 5.0f, o.w - 26.0f, most > 0 ? z : T(gui_sweatbox_add_nothing), t->f->f->ui, GW_DIM);
        return;
    }
    if (by == 1 || by == 3) {
        float top = ROW_H * (float)a->row;
        if (top < (float)a->y)
            a->y = (nk_uint)top;
        else if (top + ROW_H > (float)a->y + body.h)
            a->y = (nk_uint)(top + ROW_H - body.h);
    }
    if (!ctl_scroll_begin(t, "sbx-add-list", body, &a->x, &a->y, tall, GW_CARD, &at0, &w))
        return;
    b.hover = b.active = nk_style_item_color(GW_HOVER);
    b.border = 0.0f;
    b.rounding = 4.0f;
    for (i = 0; i < n; i++) {
        struct nk_rect k = nk_rect(at0.x + 5.0f, at0.y + ROW_H * (float)i, w - 10.0f, ROW_H);
        float nw = gw_text_w(t->f->f->small, c[i].note);
        if (k.y + k.h < body.y || k.y > body.y + body.h)
            continue;
        b.normal = nk_style_item_color(i == a->row ? GW_HOVER : GW_CARD);
        gw_at(ctx, k);
        if (nk_button_label_styled(ctx, &b, "") && a->list != L_NONE)
            take(t, list, &c[i]);
        ctl_text(t, k.x + 8.0f, k.y + 5.0f, k.w - 20.0f - nw, c[i].name, t->f->f->ui, c[i].on ? GW_ACCENT : GW_TEXT);
        ctl_text_right(t, k.x + k.w - 8.0f, k.y + 6.0f, c[i].note, t->f->f->small, GW_DIM);
    }
    ctl_scroll_end(t);
}

/* ---- the form -------------------------------------------------------------------------------- */

/* All labels are as wide as the longest one: the lists stand in one line, and stay there when the rest folds out. */
static float label_w(const gui_fonts *f)
{
    static const text_ref label[] = {TR(gui_sweatbox_add_stand), TR(gui_sweatbox_add_runway), TR(gui_sweatbox_add_from),
                                     TR(gui_sweatbox_add_kind), TR(gui_sweatbox_add_count), TR(gui_sweatbox_add_distance),
                                     TR(gui_sweatbox_add_apart), TR(gui_sweatbox_add_rules), TR(gui_sweatbox_add_altitude)};
    float w = LABEL_W, k;
    size_t i;
    for (i = 0; i < sizeof label / sizeof label[0]; i++) {
        k = gw_text_w(f->ui, text_get(text_lang_now, label[i])) + 10.0f;
        w = k > w ? k : w;
    }
    return w < LABEL_MOST ? w : LABEL_MOST;
}

/* A label and the button that its list hangs from. */
static void line_of(ctl *t, struct nk_rect r, int list, const char *label, const char *value, const char *note, int why)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const gui_fonts *f = t->f->f;
    struct nk_style_button b = ctx->style.button;
    float lw = label_w(f);
    struct nk_rect at = nk_rect(r.x + lw, r.y, r.w - lw, FIELD_H);
    float nw = gw_text_w(f->small, note), x = at.x + at.w - 14.0f, y = at.y + FIELD_H / 2.0f;
    int open = t->adding.list == list;
    if (gw_text_w(f->ui, value) + nw + 46.0f > at.w) { /* no room for both: the list has it */
        note = "";
        nw = 0.0f;
    }
    ctl_text(t, r.x, r.y + 6.0f, lw - 6.0f, label, f->ui, why ? nk_rgb(74, 84, 98) : GW_DIM);
    if (why) {
        nk_stroke_rect(cv, at, 4.0f, 1.0f, nk_rgb(32, 39, 49));
        ctl_grey(t, at, why);
        return;
    }
    b.normal = nk_style_item_color(GW_FIELD);
    b.hover = b.active = nk_style_item_color(GW_HOVER);
    b.border = 1.0f;
    b.border_color = open ? GW_ACCENT : GW_LINE;
    b.rounding = 4.0f;
    gw_at(ctx, at);
    if (nk_button_label_styled(ctx, &b, "")) {
        t->adding.list = open ? L_NONE : list;
        t->adding.find[0] = '\0';
        t->adding.row = -1;
        t->adding.y = 0;
        t->adding.over = nk_rect(0, 0, 0, 0);
        t->adding.typing = 0;
        if (!open)
            sbw_focus(t->w, EDIT_ADD_FIND, 0);
    }
    if (t->adding.list == list)
        t->adding.at = at;
    ctl_text(t, at.x + 9.0f, at.y + 6.0f, at.w - 40.0f - (nw > 0.0f ? nw + 8.0f : 0.0f), value, f->ui, GW_TEXT);
    ctl_text_right(t, x - 12.0f, at.y + 7.0f, note, f->small, GW_DIM);
    nk_stroke_line(cv, x - 4.0f, y - 2.0f, x, y + 2.0f, 1.5f, GW_DIM);
    nk_stroke_line(cv, x, y + 2.0f, x + 4.0f, y - 2.0f, 1.5f, GW_DIM);
}

static void usual(ctl *t)
{
    double nm;
    int alt;
    if (t->adding.own_alt || sbw_focused(t->w) == EDIT_ADD_ALT)
        return;
    sba_usual_inbound(t->apt, sba_rules(&t->add), &nm, &alt);
    ctl_num(t->add_alt, sizeof t->add_alt, alt, 0);
}

/* It was opened: what is likely now, and what was chosen the last time. */
static void begin(ctl *t)
{
    sba_form *f = &t->add;
    ctl_adding *a = &t->adding;
    char used[SBX_NAME_MAX + 1], chosen[SBX_NAME_MAX + 1];
    int any, own = 0;
    size_t i;
    if (!a->used || a->session != t->s->id || t->apt == NULL) {
        memset(f, 0, sizeof *f);
        f->bearing = 360;
        f->gap = 5.0;
        f->kind = sba_usual_kind(t->apt);
        a->own_runway = a->own_alt = 0;
        if (!a->used || a->session != t->s->id)
            t->add_how = t->v->nac > 0 ? ADD_FINAL : ADD_STAND;
        a->used = t->apt != NULL;
        a->session = t->s->id;
    }
    a->shown = 1;
    a->list = L_NONE;
    f->count = 1;
    f->miles = 0.0;
    f->stand[0] = '\0';
    gw_copy(chosen, sizeof chosen, f->runway);
    any = runway_used(t, used);
    for (i = 0; i < t->v->nac && a->own_runway; i++)
        own |= strcmp(t->v->ac[i].runway, chosen) == 0;
    /* the one in use by the others, but the one chosen by hand as long as somebody uses that too */
    if (chosen[0] == '\0' || sbx_apt_find(t->apt, SBX_RUNWAY, chosen, NULL) < 0 || (any && !own))
        gw_copy(f->runway, sizeof f->runway, used);
    usual(t);
}

void ctl_add_line(const ctl *t, const char *where, char *out, size_t cap) { sba_one(&t->add, where, out, cap); }

static float form(ctl *t, float x, float y, float w)
{
    const char *const how[] = {T(gui_sweatbox_add_on_stand), T(gui_sweatbox_add_on_final), T(gui_sweatbox_add_inbound)};
    const gui_fonts *fo = t->f->f;
    sba_form *f = &t->add;
    ctl_adding *a = &t->adding;
    struct nk_context *ctx = t->f->ctx;
    struct nk_rect r;
    char lines[SBA_LINES], value[48], note[48];
    float y0 = y;
    int why = ctl_off(t), no_apt = t->apt == NULL ? LOOK_WHY(OFF_AIRPORT) : 0, place = no_apt, i, k, alt = 0;
    if (ctl_choices(t, x, y, w, how, 3, &t->add_how))
        a->list = L_NONE;
    f->how = t->add_how == ADD_STAND ? SBA_STAND : t->add_how == ADD_FINAL ? SBA_FINAL : SBA_INBOUND;
    usual(t);
    f->alt = slice_to_int(slice_cstr(t->add_alt), 0, 60000, &alt) == 0 ? alt : -1;
    y += 38.0f;
    r = nk_rect(x, y, w, FIELD_H);
    note[0] = '\0';
    if (t->add_how == ADD_STAND) {
        if (f->stand[0] == '\0' && f->count == 1)
            gw_copy(note, sizeof note, sba_next_stand(f, t->apt, t->v->ac, t->v->nac));
        line_of(t, r, L_PLACE, T(gui_sweatbox_add_stand), f->stand[0] ? f->stand : T(gui_sweatbox_add_any_stand), note, place);
    } else if (t->add_how == ADD_FINAL) {
        place = place ? place : f->runway[0] == '\0' ? LOOK_WHY(OFF_RUNWAY) : 0;
        line_of(t, r, L_PLACE, T(gui_sweatbox_add_runway), f->runway, "", place);
    } else {
        degrees(value, sizeof value, f->bearing);
        if (f->bearing % 45 == 0) {
            gw_copy(note, sizeof note, value);
            gw_copy(value, sizeof value, text_get(text_lang_now, COMPASS[f->bearing / 45 % 8]));
        }
        line_of(t, r, L_PLACE, T(gui_sweatbox_add_from), value, note, place);
    }
    y += STEP;
    sba_kind_like(f->kind, note, sizeof note);
    line_of(t, nk_rect(x, y, w, FIELD_H), L_KIND, T(gui_sweatbox_add_kind), f->type[0] ? f->type : sba_kind_name(f->kind),
            f->type[0] ? sba_kind_name(f->kind) : f->kind == SBA_MIXED ? T(gui_sweatbox_add_mixed_like) : note, 0);
    y += STEP;
    number(value, sizeof value, f->count);
    line_of(t, nk_rect(x, y, w, FIELD_H), L_COUNT, T(gui_sweatbox_add_count), value, "", 0);
    y += STEP;
    if (t->add_how != ADD_STAND) {
        double nm = f->count > 1 ? f->gap : sba_first(f, t->apt, t->v->ac, t->v->nac);
        sba_form alone = *f;
        miles(value, sizeof value, nm);
        alone.gap = 0.0;
        /* somebody is there already: the distance is behind that one */
        k = f->count == 1 && t->add_how == ADD_FINAL && f->miles <= 0.0 && sba_first(&alone, t->apt, t->v->ac, t->v->nac) < nm;
        line_of(t, nk_rect(x, y, w, FIELD_H), L_FAR, f->count > 1 ? T(gui_sweatbox_add_apart) : T(gui_sweatbox_add_distance), value,
                k ? T(gui_sweatbox_add_last) : "", place);
        y += STEP;
    }
    if (a->more) {
        line_of(t, nk_rect(x, y, w, FIELD_H), L_RULES, T(gui_sweatbox_add_rules), sba_rules(f) == 'I' ? "IFR" : "VFR", "", 0);
        y += STEP;
        if (t->add_how == ADD_RADIAL) {
            char was[sizeof t->add_alt];
            gw_copy(was, sizeof was, t->add_alt);
            ctl_text(t, x, y + 6.0f, label_w(fo) - 6.0f, T(gui_sweatbox_add_altitude), fo->ui, GW_DIM);
            gw_at(ctx, nk_rect(x + label_w(fo), y, w - label_w(fo), FIELD_H));
            (void)sbw_edit(t->f, EDIT_ADD_ALT, t->add_alt, (int)sizeof t->add_alt, nk_filter_decimal, "5000", NK_EDIT_FIELD);
            a->own_alt |= strcmp(was, t->add_alt) != 0;
            y += STEP;
        }
    }
    y += 6.0f;
    k = t->apt != NULL ? sba_lines(f, t->apt, t->v->ac, t->v->nac, lines, sizeof lines) : 0;
    if (!why)
        why = no_apt ? no_apt : place ? place : t->add_how == ADD_RADIAL && f->alt < 0 ? LOOK_WHY(OFF_ALTITUDE) : k == 0 ? LOOK_WHY(OFF_STAND) : 0;
    (void)text_snprintf(value, sizeof value, TN(gui_sweatbox_add_add_many, f->count), f->count);
    r = nk_rect(x, y, w, 34.0f);
    if (ctl_button(t, r, f->count > 1 ? value : T(gui_sweatbox_add_add), "", (why ? why : SCT_FIRST) | LOOK_STAYS)) {
        a->by_button = 1;
        ctl_say(t, 0, lines);
    }
    if (!why && gw_in_rect(r, ctx->input.mouse.pos.x, ctx->input.mouse.pos.y))
        ctl_tip(t, r, lines); /* what it stands for */
    y += 42.0f;
    i = (int)gw_text_w(fo->ui, a->more ? T(gui_sweatbox_add_less) : T(gui_sweatbox_add_more)) + 32;
    gw_at(ctx, nk_rect(x - 16.0f, y, (float)i, FIELD_H));
    if (gw_button_flat(ctx, a->more ? T(gui_sweatbox_add_less) : T(gui_sweatbox_add_more), GW_ACCENT))
        a->more = !a->more;
    return y + STEP - y0;
}

/* What was sent in this frame, by a click on the map or by the button: its answers say what is new. */
static void follow(ctl *t)
{
    ctl_adding *a = &t->adding;
    int was = a->ncmd;
    for (; a->sent_at != t->sent_at; a->sent_at = (a->sent_at + 1) % SENT_MAX) {
        const ctl_sent *s = &t->sent[a->sent_at];
        const sbx_cmd *c = s->why == FOR_NOTHING ? sbx_cmd_find(s->line, strcspn(s->line, " ")) : NULL;
        if (s->cmd == 0 || c == NULL || c->group != SBX_G_ADD)
            continue;
        if (was > 0) /* one after another by clicks: the newest counts */
            a->ncmd = was = 0;
        if (a->ncmd == 0) {
            a->sel = t->sel;
            a->since = -1.0;
        }
        if (a->ncmd < SBA_MOST)
            a->cmd[a->ncmd++] = s->cmd;
    }
}

void ctl_add_side(ctl *t, struct nk_rect r)
{
    struct nk_context *ctx = t->f->ctx;
    const struct nk_vec2 mouse = ctx->input.mouse.pos;
    ctl_adding *a = &t->adding;
    static float tall = 380.0f; /* what the form needed last */
    float width;
    struct nk_vec2 o;
    gw_mute m;
    m.used = 0;
    if (!a->shown)
        begin(t);
    follow(t);
    gw_text(nk_window_get_canvas(ctx), r.x + 13.0f, r.y + 10.0f, T(gui_sweatbox_add_title), t->f->f->title, GW_TEXT);
    if (a->list != L_NONE && gw_in_rect(a->over, mouse.x, mouse.y))
        gw_mute_begin(ctx, &m, 0); /* it hangs over them */
    gw_at(ctx, nk_rect(r.x + r.w - 39.0f, r.y + 8.0f, 28.0f, 28.0f));
    if (gw_button_flat(ctx, "x", GW_DIM))
        t->side = SIDE_AIRCRAFT;
    if (ctl_scroll_begin(t, "sbx-side", nk_rect(r.x + 2.0f, r.y + 46.0f, r.w - 2.0f, r.h - 46.0f), &t->side_x, &t->side_y, tall, GW_PANEL, &o, &width)) {
        tall = form(t, o.x + 11.0f, o.y, width - 24.0f);
        ctl_scroll_end(t);
    }
    gw_mute_end(ctx, &m);
    if (a->list != L_NONE)
        hang(t, a->at, r);
    follow(t);
}

/* ---- what was added ---------------------------------------------------------------------------- */

/* The aircraft that the answers to these commands name first. */
static const v2_sbx_aircraft *added(const ctl *t)
{
    const ctl_adding *a = &t->adding;
    const sbxc_line *l[64];
    uint64_t seq = a->seq;
    size_t n, i, k;
    int c;
    while ((n = sbxc_lines(sbw_box(t->w), seq, l, 64)) > 0)
        for (i = 0; i < n; i++) {
            const v2_sbx_aircraft *first = NULL;
            long at, best = -1;
            seq = l[i]->seq;
            for (c = 0; c < a->ncmd && a->cmd[c] != l[i]->cmd; c++) {}
            if (c == a->ncmd || l[i]->kind == 0 || l[i]->kind == V2_SBX_R_ERROR)
                continue;
            for (k = 0; k < t->v->nac; k++)
                if ((at = sba_named(l[i]->text, t->v->ac[k].callsign)) >= 0 && (best < 0 || at < best)) {
                    best = at;
                    first = &t->v->ac[k];
                }
            if (first != NULL)
                return first;
        }
    return NULL;
}

void ctl_add_frame(ctl *t)
{
    ctl_adding *a = &t->adding;
    const v2_sbx_aircraft *new_one;
    int open = t->s != NULL && t->side == SIDE_ADD && t->desk == DESK_SHUT, i, done = 0, no = 0;
    a->sent_at = t->sent_at; /* what was typed is not followed: more may be typed for whoever is selected */
    if (t->desk == DESK_SHUT)
        t->desk_was = DESK_SHUT;
    if (t->first_at[0] != '\0' && t->desk == DESK_SHUT && t->s != NULL && t->apt != NULL && strcmp(t->s->airport, t->first_at) == 0) {
        t->first_at[0] = '\0'; /* the airport is there: now its first aircraft */
        if (t->s->mine && t->s->aircraft + t->s->waiting == 0 && t->sel == 0)
            t->side = SIDE_ADD;
    }
    if (!open) {
        a->shown = 0;
        a->list = L_NONE;
    } else if (a->list != L_NONE)
        sbc_block(t->c, t->f->area); /* a click beside the list only closes it */
    if (a->ncmd == 0) {
        const sbxc_line *l[64];
        size_t n;
        while ((n = sbxc_lines(sbw_box(t->w), a->seq, l, 64)) > 0)
            a->seq = l[n - 1u]->seq;
        return;
    }
    for (i = 0; i < a->ncmd; i++) {
        unsigned char r = t->result[a->cmd[i] % sizeof t->result];
        done += r != 0;
        no += r == 2;
    }
    if (done < a->ncmd)
        return;
    a->since = a->since < 0.0 ? t->f->now : a->since;
    new_one = added(t);
    if (new_one == NULL && no < a->ncmd && t->f->now - a->since < WAIT_S)
        return;
    if (new_one != NULL && t->sel == a->sel && t->line[0] == '\0') /* else another one was selected meanwhile, or there is a command for it */
        ctl_select(t, new_one->session, 1);
    if (open)
        t->side = a->by_button && no == 0 ? SIDE_AIRCRAFT : SIDE_ADD;
    a->ncmd = a->by_button = 0;
}

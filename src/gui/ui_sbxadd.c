/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab: the form for new aircraft. It asks where, what and how many, in lists that hang down; the rest is folded.
 * "Add" closes it and selects what is new; a click on the map (ui_sbxmap.c) adds one and leaves it open for the next. One on a
 * route is on the map before it is added, and a click there says where it begins: ui_sbxalong.c. What the form knows without a
 * window is in sbxadd.h; see ui_sbxctl.h. */
#include "gui/sbxfiled.h"
#include "gui/ui_sbxact.h"
#include "gui/ui_sbxnav.h"

#include <math.h>
#include <string.h>

#include "sweatbox/types.h"

#define LABEL_W 84.0f     /* the labels before the lists, at least and at most */
#define LABEL_MOST 124.0f
#define FIELD_H 28.0f
#define STEP 36.0f         /* from one row of the form to the next */
#define ROW_H 26.0f        /* in a list */
#define ROWS_MAX 640
#define ROWS_AIRPORT 80
#define WAIT_S 2.0         /* so long after the answer the new aircraft may take to come */

/* ---- lists that hang down -------------------------------------------------------------------- */

enum { L_NONE = 0, L_PLACE, L_KIND, L_COUNT, L_FAR, L_RULES, L_USED, L_AIRPORT };
#define ANY_FITS (-2)      /* choice.id: any type that fits the route */

typedef struct {
    char name[40], note[40]; /* the note at the right */
    char value[V2_SBX_FILENAME_MAX + 1];
    int id;                  /* a kind, a number; -1: the value counts; an airport: 1: the session has it */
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
    int from;
    const char *use = ctl_in_use(t, t->icao, &from);
    int by = sba_runway(t->apt, t->v->ac, t->v->nac, 1, r, out);
    if (by < 2 && t->s != NULL && t->air_session == t->s->id && later[0] != '\0' && sbx_apt_find(t->apt, SBX_RUNWAY, later, NULL) >= 0) {
        gw_copy(out, SBX_NAME_MAX + 1, later);
        by = 2;
    }
    if (from != 0 && (from == V2_SBX_RUNWAY_HAND || by == 0 || !sct_in_use(use, out))) { /* the active one */
        ctl_active(t, t->icao, out);
        by = 2;
    }
    return by;
}

/* Where it can begin on its route: where one mostly wants it, what is typed, "LUMIX-20", and the fixes. */
static int places_of(const ctl *t, choice *c)
{
    const sba_form *f = &t->add;
    const nav_along *a = &t->nav->along;
    const sbx_along *w = &a->adds.way;
    const char *find = t->adding.find;
    char z[40], q[40], place[SBA_PLACE], name[12];
    double nm;
    int n = 0, pass;
    size_t i, k;
    if (find[0] == '\0' && f->place[0] == '\0' && a->shows && sba_place_at(w, w->at, place) == 0) {
        ctl_along_words(place, z, sizeof z);
        (void)put(c, &n, z, T(gui_sweatbox_add_suggested), "", -1, 1);
    } else if (find[0] == '\0')
        (void)put(c, &n, T(gui_sweatbox_add_usual), "", "", -1, f->place[0] == '\0');
    if (sba_place_read(find, place) && strpbrk(place, "-+%") != NULL && sba_place_parts(place, name, &nm)) {
        for (i = 0; i < w->n && name[0] != '\0' && strcmp(w->p[i].name, name) != 0; i++) {}
        if (i < w->n || strcmp(name, a->plan.arr) == 0 || strcmp(name, a->plan.star) == 0) {
            ctl_along_words(place, z, sizeof z);
            (void)put(c, &n, z, "", place, -1, 0);
        }
        return n;
    }
    for (pass = 2; pass > 0; pass--)
        for (i = 0; i < w->n; i++) {
            if (w->p[i].name[0] == '\0' || w->p[i].nm < w->least || w->p[i].nm > w->most || fits(w->p[i].name, find) != pass || !sba_place_read(w->p[i].name, place))
                continue;
            for (k = 0; k < i && strcmp(w->p[k].name, w->p[i].name) != 0; k++) {} /* one that comes twice is the first of them */
            if (k < i)
                continue;
            ctl_along_words(place, z, sizeof z);
            (void)text_snprintf(q, sizeof q, T(gui_sweatbox_add_to_go), w->all - w->p[i].nm);
            (void)put(c, &n, z, q, place, -1, strcmp(place, f->place) == 0);
        }
    return n;
}

/* The airports, those of the session first. */
static int airports_of(const ctl *t, choice *c)
{
    static spl_row row[ROWS_AIRPORT];
    char z[48];
    int n = 0;
    const char *of = "";
    const v2_sbx_found *x;
    size_t i, found;
    sbw_find(t->w, SBW_FIND_ROUTE, t->adding.find);
    x = sbxc_found(sbw_box(t->w), SBW_FIND_ROUTE, &of);
    found = spl_find(t->adding.find, t->v, x, of, row, ROWS_AIRPORT);
    for (i = 0; i < found; i++) {
        gw_copy(z, sizeof c->name, row[i].icao);
        (void)put(c, &n, z, row[i].name, row[i].file[0] != '\0' ? row[i].file : row[i].icao, row[i].here && row[i].worked ? 1 : 0, strcmp(row[i].icao, t->icao) == 0);
    }
    return n;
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
        const int route = t->add_how == ADD_ROUTE, any = route && f->fits;
        if (route && find[0] == '\0')
            (void)put(c, &n, T(gui_sweatbox_add_any_fits), T(gui_sweatbox_add_by_route), "", ANY_FITS, any);
        for (i = 0; i < SBA_KINDS; i++) {
            sba_kind_like(i, z, sizeof z);
            if ((find[0] == '\0' || fits(sba_kind_name(i), find) == 2) && !(route && i == SBA_MIXED))
                (void)put(c, &n, sba_kind_name(i), i == SBA_MIXED ? T(gui_sweatbox_add_mixed_like) : z, "", i, !any && f->type[0] == '\0' && f->kind == i);
        }
        for (pass = 2; pass > 0 && find[0] != '\0'; pass--)
            for (k = 0; k < sbx_type_count(); k++) {
                const sbx_type *y = sbx_type_at(k);
                if (fits(y->icao, find) == pass && sba_kind_of(y->icao) >= 0)
                    (void)put(c, &n, y->icao, sba_kind_name(sba_kind_of(y->icao)), y->icao, -1, strcmp(y->icao, f->type) == 0);
            }
    } else if (list == L_USED) {
        char route[SBA_WAY];
        for (i = 0; ctl_along_used(t, i, route, sizeof route); i++) {
            char name[sizeof c->name], middle[sizeof c->note];
            sba_route_name(route, name, sizeof name, middle, sizeof middle);
            if (fits(route, find))
                (void)put(c, &n, name, middle, "", i, strcmp(route, f->route) == 0);
        }
    } else if (list == L_AIRPORT)
        n = airports_of(t, c);
    else if (list == L_PLACE && t->add_how == ADD_ROUTE)
        n = places_of(t, c);
    else if (list == L_PLACE && t->add_how == ADD_STAND) {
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
    if (list == L_AIRPORT) {
        gw_copy(t->ground.form, sizeof t->ground.form, c->id ? c->value : "");
        if (c->id) /* the map goes there, too: its stands and finals can be clicked then */
            ctl_ground_go(t, c->value);
        else { /* it comes into the session first */
            char line[V2_SBX_FILENAME_MAX + 16];
            gm_str s;
            gm_str_init(&s, line, sizeof line);
            gm_str_puts(&s, "airport ");
            gm_str_puts(&s, c->value);
            ctl_say(t, 0, line);
        }
    } else if (list == L_KIND) {
        gw_copy(f->type, sizeof f->type, c->value);
        f->fits = c->id == ANY_FITS;
        f->kind = c->id >= 0 ? c->id : f->fits ? f->kind : sba_kind_of(c->value);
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
    } else if (list == L_USED) {
        (void)ctl_along_used(t, c->id, f->route, sizeof f->route);
        f->place[0] = t->adding.level[0] = '\0';
    } else if (t->add_how == ADD_ROUTE)
        gw_copy(f->place, sizeof f->place, c->value);
    else if (t->add_how == ADD_STAND)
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
    hint = list == L_KIND ? T(gui_sweatbox_add_find_kind) : list == L_PLACE && t->add_how == ADD_ROUTE ? T(gui_sweatbox_add_find_place) : list == L_AIRPORT ? T(gui_sweatbox_place_start_hint) : most == 360 ? T(gui_sweatbox_add_find_degrees) : most > 0 ? T(gui_sweatbox_add_find_number)
           : T(gui_sweatbox_add_find);
    tall = ROW_H * (float)(n > 0 ? n : 1);
    o = nk_rect(r.x + GW_EDGE, at.y + at.h + 3.0f, r.w - 2.0f * GW_EDGE, tall + 42.0f);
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
    static const text_ref label[] = {TR(gui_sweatbox_add_airport), TR(gui_sweatbox_add_stand), TR(gui_sweatbox_add_runway), TR(gui_sweatbox_add_from),
                                     TR(gui_sweatbox_add_kind), TR(gui_sweatbox_add_count), TR(gui_sweatbox_add_distance),
                                     TR(gui_sweatbox_add_apart), TR(gui_sweatbox_add_rules), TR(gui_sweatbox_add_altitude),
                                     TR(gui_sweatbox_add_route), TR(gui_sweatbox_add_where), TR(gui_sweatbox_add_level)};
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
    if (gw_text_w(f->ui, value) + nw + 50.0f > at.w) { /* no room for both: the list has it */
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
    ctl_arrow(cv, x, y, open ? 1 : 0, GW_DIM);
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

/* It is about another airport from now on, whose names are others. */
static void elsewhere(ctl *t)
{
    sba_form *f = &t->add;
    char used[SBX_NAME_MAX + 1];
    gw_copy(t->adding.at_icao, sizeof t->adding.at_icao, t->apt != NULL ? t->icao : "");
    t->adding.own_runway = t->adding.own_alt = 0;
    f->miles = 0.0;
    f->stand[0] = '\0';
    (void)runway_used(t, used);
    gw_copy(f->runway, sizeof f->runway, used);
    usual(t);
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
        f->fits = 1;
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
    f->stand[0] = f->place[0] = a->level[0] = '\0';
    if (t->add_how == ADD_ROUTE && f->route[0] == '\0')
        sbw_focus(t->w, EDIT_ADD_ROUTE, 0);
    gw_copy(chosen, sizeof chosen, f->runway);
    any = runway_used(t, used);
    for (i = 0; i < t->v->nac && a->own_runway; i++)
        own |= strcmp(t->v->ac[i].runway, chosen) == 0;
    /* the one in use by the others, but the one chosen by hand as long as somebody uses that too */
    if (chosen[0] == '\0' || sbx_apt_find(t->apt, SBX_RUNWAY, chosen, NULL) < 0 || (any && !own))
        gw_copy(f->runway, sizeof f->runway, used);
    gw_copy(a->at_icao, sizeof a->at_icao, t->apt != NULL ? t->icao : "");
    usual(t);
}

void ctl_add_line(const ctl *t, const char *icao, const char *where, char *out, size_t cap)
{
    sba_form f = t->add;
    gw_copy(f.airport, sizeof f.airport, t->v->nairports > 1 ? icao : "");
    sba_one(&f, where, out, cap);
}

/* Where it begins: in one row, or two in a row where the words of a language are too long for that. 1 when another one was taken; *y: that of
 * the last row. */
static int choices(ctl *t, float x, float *y, float w)
{
    const char *const how[] = {T(gui_sweatbox_add_on_stand), T(gui_sweatbox_add_on_final), T(gui_sweatbox_add_inbound), T(gui_sweatbox_add_on_route)};
    const int n = (int)(sizeof how / sizeof how[0]);
    int cols = n, i, hit = 0;
    for (i = 0; i < n; i++)
        cols = gw_text_w(t->f->f->small, how[i]) + 6.0f > (w - CTL_GAP * (float)(n - 1)) / (float)n ? 2 : cols;
    for (i = 0; i < n; i += cols) {
        int on = t->add_how - i;
        *y += i > 0 ? CTL_STEP : 0.0f;
        if (!ctl_choices(t, x, *y, w, how + i, cols, &on))
            continue;
        t->add_how = i + on;
        hit = 1;
    }
    return hit;
}

/* Several lines under the route: what is wrong, or what is worth to know. Returns the height. */
static float note_at(ctl *t, const char *z, float x, float y, float w, struct nk_color col)
{
    return z[0] == '\0' ? 0.0f : gw_lines(nk_window_get_canvas(t->f->ctx), t->f->f->small, z, x + 1.0f, y, w - 2.0f, col, 1) + 8.0f;
}

/* The altitude, which its flight plan gives it there unless somebody types another one. */
static void level_row(ctl *t, float x, float y, float w, int why)
{
    const gui_fonts *fo = t->f->f;
    ctl_adding *a = &t->adding;
    const nav_along *n = &t->nav->along;
    const float lw = label_w(fo);
    struct nk_rect r = nk_rect(x + lw, y, w - lw, FIELD_H);
    char is[16] = "", was[sizeof a->level];
    if (n->shows && a->level[0] == '\0') {
        const long ft = (long)(n->adds.ac[0].alt_ft / 100.0 + 0.5) * 100;
        gm_str s;
        gm_str_init(&s, is, sizeof is);
        gm_str_puts(&s, ft >= 18000 ? "FL" : "");
        gm_str_u64(&s, (uint64_t)(ft >= 18000 ? ft / 100 : ft > 0 ? ft : 0));
    }
    ctl_text(t, x, y + 6.0f, lw - 6.0f, T(gui_sweatbox_add_level), fo->ui, why ? nk_rgb(74, 84, 98) : GW_DIM);
    if (why) {
        nk_stroke_rect(nk_window_get_canvas(t->f->ctx), r, 4.0f, 1.0f, nk_rgb(32, 39, 49));
        ctl_grey(t, r, why);
        return;
    }
    gw_at(t->f->ctx, r);
    gw_copy(was, sizeof was, a->level);
    (void)sbw_edit(t->f, EDIT_ADD_LEVEL, a->level, (int)sizeof a->level, nk_filter_ascii, is, NK_EDIT_FIELD);
    if (strcmp(was, a->level) != 0)
        sbw_unsay(t->w); /* what was wrong with the last one is over */
    if (a->level[0] == '\0' && sbw_focused(t->w) != EDIT_ADD_LEVEL)
        ctl_text_right(t, r.x + r.w - 26.0f, r.y + 7.0f, T(gui_sweatbox_add_by_route), fo->small, GW_DIM);
}

/* The form for one that is on its way already. */
static float route_form(ctl *t, float x, float y, float w)
{
    const gui_fonts *fo = t->f->f;
    sba_form *f = &t->add;
    ctl_adding *a = &t->adding;
    nav_along *n = &t->nav->along;
    char value[48], note[48], used[SBA_WAY], was[SBA_WAY];
    const int writes = sbw_focused(t->w) == EDIT_ADD_ROUTE;
    int why = ctl_off(t), rest, is, enter = 0;
    float y0 = y, h;
    long ft;
    struct nk_rect r;
    nk_flags fl;
    if (t->s != NULL && !sbxc_has_nav(t->s)) { /* nothing goes without it: what to do about that */
        n->shows = 0;
        if (ctl_nav_offer_h(t, w) > 0.0f)
            return y + ctl_nav_offer(t, x, y, w) - y0;
        return y + note_at(t, T(gui_sweatbox_navigation_banner_none_why), x, y, w, GW_DIM) - y0;
    }
    if (ctl_along_used(t, 0, used, sizeof used)) {
        line_of(t, nk_rect(x, y, w, FIELD_H), L_USED, T(gui_sweatbox_add_route), T(gui_sweatbox_add_used), "", 0);
        y += STEP - 2.0f;
    } else {
        ctl_text(t, x, y, w, T(gui_sweatbox_add_route), fo->ui, GW_DIM);
        y += 21.0f;
    }
    if (writes)
        enter = ctl_key_taken(t->f->ctx, NK_KEY_ENTER);
    gw_copy(was, sizeof was, f->route);
    is = n->is;
    y += ctl_route_field(t, EDIT_ADD_ROUTE, f->route, sizeof f->route, T(gui_sweatbox_add_route_hint), 1, f->route[0] != '\0' && (is == 0 || is == -2), x, y, w, 3, 6, &fl) + 6.0f;
    if (strcmp(was, f->route) != 0) { /* another route: another place on it */
        f->place[0] = a->level[0] = '\0';
        a->list = L_NONE;
        sbw_unsay(t->w); /* what was wrong with the last one is over */
    }
    f->alt = -1;
    ft = a->level[0] != '\0' ? sbf_feet(a->level) : -1;
    if (ft >= 0)
        f->alt = (int)ft;
    is = ctl_along(t);
    ctl_along_look(t);
    if (f->route[0] == '\0')
        y += note_at(t, T(gui_sweatbox_add_route_text), x, y, w, GW_DIM);
    else if (is == -1)
        y += note_at(t, T(gui_sweatbox_add_no_map), x, y, w, GW_DIM);
    else if (is >= 0)
        y += note_at(t, n->adds.note, x, y, w, is > 0 ? GW_WARN : GW_ERR);
    y += 2.0f;
    rest = f->route[0] == '\0' ? LOOK_WHY(OFF_ROUTE) : is == -2 ? LOOK_WHY(OFF_LONG) : is == 0 && f->place[0] == '\0' && f->alt < 0 ? LOOK_WHY(OFF_WRONG) : 0;
    value[0] = note[0] = '\0';
    if (f->place[0] != '\0')
        ctl_along_words(f->place, value, sizeof value);
    else if (n->shows) {
        char place[SBA_PLACE];
        if (sba_place_at(&n->adds.way, n->adds.way.at, place) == 0)
            ctl_along_words(place, value, sizeof value);
    } else
        gw_copy(value, sizeof value, T(gui_sweatbox_add_usual));
    line_of(t, nk_rect(x, y, w, FIELD_H), L_PLACE, T(gui_sweatbox_add_where), value, "", rest);
    y += STEP;
    level_row(t, x, y, w, rest);
    y += STEP;
    if (f->alt >= 0 && n->shows)
        y += note_at(t, T(gui_sweatbox_add_keeps), x, y - 4.0f, w, GW_DIM) - 4.0f;
    if (f->fits) {
        gw_copy(value, sizeof value, T(gui_sweatbox_add_any_fits));
        gw_copy(note, sizeof note, n->shows && f->count == 1 ? n->adds.ac[0].type : "");
    } else {
        gw_copy(value, sizeof value, f->type[0] ? f->type : sba_kind_name(f->kind));
        if (f->type[0])
            gw_copy(note, sizeof note, sba_kind_name(f->kind));
        else
            sba_kind_like(f->kind, note, sizeof note);
    }
    line_of(t, nk_rect(x, y, w, FIELD_H), L_KIND, T(gui_sweatbox_add_kind), value, note, 0);
    y += STEP;
    number(value, sizeof value, f->count);
    line_of(t, nk_rect(x, y, w, FIELD_H), L_COUNT, T(gui_sweatbox_add_count), value, "", 0);
    y += STEP;
    if (f->count > 1) {
        miles(value, sizeof value, f->gap);
        line_of(t, nk_rect(x, y, w, FIELD_H), L_FAR, T(gui_sweatbox_add_apart), value, "", 0);
        y += STEP;
    }
    y += 6.0f;
    if (!why)
        why = rest ? rest : is == -2 ? LOOK_WHY(OFF_LONG) : a->level[0] != '\0' && ft < 0 ? LOOK_WHY(OFF_ALTITUDE) : is == 0 ? LOOK_WHY(OFF_WRONG) : 0;
    (void)text_snprintf(value, sizeof value, TN(gui_sweatbox_add_add_many, f->count), f->count);
    r = nk_rect(x, y, w, 34.0f);
    h = 42.0f;
    if (ctl_button(t, r, f->count > 1 ? value : T(gui_sweatbox_add_add), "", (why ? why : SCT_FIRST) | LOOK_STAYS) || (enter && !why)) {
        a->by_button = 1;
        ctl_say(t, 0, n->command);
        ctl_along_keep(t);
        ctl_along_new(t);
        sbw_focus(t->w, 0, 0);
    } else if (enter && why)
        sbw_say(t->w, SBW_WARN, ctl_reason(why));
    if (!why && gw_in_rect(r, t->f->ctx->input.mouse.pos.x, t->f->ctx->input.mouse.pos.y))
        ctl_tip(t, r, n->command); /* what it stands for */
    return y + h - y0;
}

static float form(ctl *t, float x, float y, float w)
{
    const gui_fonts *fo = t->f->f;
    sba_form *f = &t->add;
    ctl_adding *a = &t->adding;
    struct nk_context *ctx = t->f->ctx;
    struct nk_rect r;
    char lines[SBA_LINES], value[48], note[48];
    float y0 = y;
    int why = ctl_off(t), no_apt = t->apt == NULL ? LOOK_WHY(OFF_AIRPORT) : 0, place = no_apt, k, alt = 0;
    if (choices(t, x, &y, w)) {
        a->list = L_NONE;
        if (t->add_how == ADD_ROUTE && f->route[0] == '\0')
            sbw_focus(t->w, EDIT_ADD_ROUTE, 0);
    }
    gw_copy(f->airport, sizeof f->airport, t->v->nairports > 1 ? t->icao : "");
    f->how = t->add_how == ADD_STAND ? SBA_STAND : t->add_how == ADD_FINAL ? SBA_FINAL : t->add_how == ADD_ROUTE ? SBA_ROUTE : SBA_INBOUND;
    if (f->how == SBA_ROUTE)
        return y + 38.0f - y0 + route_form(t, x, y + 38.0f, w);
    usual(t);
    f->alt = slice_to_int(slice_cstr(t->add_alt), 0, 60000, &alt) == 0 ? alt : -1;
    y += 38.0f;
    if (t->v->nairports > 1) { /* which one: else there is no question */
        line_of(t, nk_rect(x, y, w, FIELD_H), L_AIRPORT, T(gui_sweatbox_add_airport), t->icao, "", 0);
        y += STEP;
    }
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
    y += 34.0f + CTL_GAP;
    if (ctl_button(t, nk_rect(x, y, w, FIELD_H), a->more ? T(gui_sweatbox_add_less) : T(gui_sweatbox_add_more), "", SCT_PLAIN | LOOK_QUIET))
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
    else if (strcmp(a->at_icao, t->apt != NULL ? t->icao : "") != 0)
        elsewhere(t);
    follow(t);
    gw_text(nk_window_get_canvas(ctx), r.x + GW_EDGE, r.y + 10.0f, T(gui_sweatbox_add_title), t->f->f->title, GW_TEXT);
    if (a->list != L_NONE && gw_in_rect(a->over, mouse.x, mouse.y))
        gw_mute_begin(ctx, &m, 0); /* it hangs over them */
    if (gw_shut(ctx, r.x + r.w - GW_EDGE, r.y + 9.0f, GW_DIM))
        t->side = SIDE_AIRCRAFT;
    if (ctl_scroll_begin(t, "sbx-side", nk_rect(r.x + 1.0f, r.y + 46.0f, r.w - 1.0f, r.h - 46.0f), &t->side_x, &t->side_y, tall, GW_PANEL, &o, &width)) {
        tall = form(t, r.x + GW_EDGE, o.y, r.w - 2.0f * GW_EDGE); /* the scroll bar is in the margin */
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
    char given[V2_SBX_FILENAME_MAX + 1];
    a->sent_at = t->sent_at; /* what was typed is not followed: more may be typed for whoever is selected */
    if (t->desk == DESK_SHUT)
        t->desk_was = DESK_SHUT;
    sbw_given(t->w, given, sizeof given);
    if (given[0] != '\0') {
        gw_copy(t->first_at, sizeof t->first_at, given);
        ctl_ground_go(t, given);
    }
    if (t->first_at[0] != '\0' && t->desk == DESK_SHUT && t->s != NULL && t->apt != NULL && ctl_airport_here(t, t->first_at)) {
        t->first_at[0] = '\0'; /* the airport is there: now its first aircraft */
        if (t->s->mine && t->s->aircraft + t->s->waiting == 0 && t->sel == 0)
            t->side = SIDE_ADD;
    }
    if (!open) {
        a->shown = 0;
        a->list = L_NONE;
        a->by_button = 0; /* opened again before the answer came, it stays */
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
